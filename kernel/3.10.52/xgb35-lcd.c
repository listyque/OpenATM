/* XGB35 fixed 320x480 RGB565 scanout. xgb35_map_io maps the ATS3605 registers. */
#include <linux/delay.h>
#include <linux/async.h>
#include <linux/completion.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/fb.h>
#include <linux/ktime.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/of_address.h>
#include "openatm-lcd.h"

#define CMU  ((void __iomem *)0xf8150000)
#define GPIO ((void __iomem *)0xf81c0000)
#define SPS  ((void __iomem *)0xf8200000)
#define LCD  ((void __iomem *)0xf82a0000)
#define DE   ((void __iomem *)0xf82f0000)

#define LCD_FRAME_BYTES (640 * 480)
#define PANEL_COMPATIBLE "openatm,st7796s-simplefb"
#define LEGACY_PANEL_COMPATIBLE "xgb35,st7796s-simplefb"
#define VBLANK BIT(9)
#define PATH_CTL      (DE + 0x140)
#define PATH_LATCH    (DE + 0x144)
#define PATH_COOR     (DE + 0x154)
#define PATH_GAMMA    (DE + 0x168)
#define PATH_GAMMA_DATA (DE + 0x16c)
#define GAMMA_ENABLE  BIT(6)
#define GAMMA_WRITE   BIT(12)
#define GAMMA_BUSY    BIT(14)
#define ML1_CONFIG    (DE + 0x2a0)
#define ML1_SATURATION_MASK (0xf << 8)
#define ML1_INPUT     (DE + 0x2a4)
#define ML1_OUTPUT    (DE + 0x2a8)
#define ML1_RATIO     (DE + 0x2ac)
#define ML1_COEFF     (DE + 0x2b0)
#define ML1_ADDRESS   (DE + 0x2d0)
#define ML1_STRIDE    (DE + 0x2e8)
#define NATIVE_SIZE   ((479 << 16) | 319)
#define GAME_WIDTH    OPENATM_LCD_VIEW_H
#define GAME_HEIGHT   OPENATM_LCD_VIEW_W

static const u32 lcd_cubic[] = {
	0x4000, 0xff073efc, 0xfe1038fa, 0xfc1b30f9,
	0xfa2626fa, 0xf9301bfc, 0xfa3810fe, 0xfc3e07ff,
};
static const u32 lcd_downscale[] = {
	0x00102010, 0x02121e0e, 0x04141c0c, 0x06161a0a,
	0x08181808, 0x0a1a1606, 0x0c1c1404, 0x0e1e1202,
};

static DEFINE_MUTEX(lcd_lock);
static struct file *lcd_game;
static u32 native_address;
static bool flip_ready;
static DECLARE_COMPLETION(panel_ready);
static resource_size_t scanout_address __initdata;
enum { PANEL_CLK, PANEL_DATA, PANEL_CS, PANEL_RESET, PANEL_INPUT, PANEL_PINS };
static u32 panel_pins[PANEL_PINS][2] __initdata;
static u32 panel_pads[4] __initdata;

/* DE path 1 exposes the live vertical blank level even when IRQ33 is quiet. */
static int xgb35_wait_level(void __iomem *reg, u32 mask, bool level, ktime_t end, bool interruptible)
{
	while (!!(readl(reg) & mask) != level) {
		if (interruptible && signal_pending(current))
			return -ERESTARTSYS;
		if (ktime_compare(ktime_get(), end) >= 0)
			return -ETIMEDOUT;
		usleep_range(150, 300);
	}
	return 0;
}

static int lcd_latch_wait(void)
{
	return xgb35_wait_level(PATH_LATCH, 1, false,
				ktime_add_ns(ktime_get(), 100 * NSEC_PER_MSEC), false);
}

static int lcd_wait_vblank(bool level, bool interruptible)
{
	return xgb35_wait_level(DE + 4, VBLANK, level,
				ktime_add_ns(ktime_get(), 100 * NSEC_PER_MSEC), interruptible);
}

static void lcd_filter(const u32 *coeff)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(lcd_cubic); i++)
		writel(coeff[i], ML1_COEFF + 4 * i);
}

static int lcd_colors(unsigned int cmd, void __user *arg)
{
	struct openatm_lcd_calibration c = { .saturation = OPENATM_LCD_SATURATION_NEUTRAL };
	u8 curve[256];
	u32 ctl, word, layer;
	ktime_t end;
	bool tone;
	int i, value, rc;

	if (cmd == OPENATM_LCD_COLORS) {
		struct openatm_lcd_colors legacy;

		if (copy_from_user(&legacy, arg, sizeof(legacy)))
			return -EFAULT;
		c.gamma = legacy.gamma;
		c.contrast = legacy.contrast;
	} else if (copy_from_user(&c, arg, sizeof(c))) {
		return -EFAULT;
	}
	if (c.gamma < 50 || c.gamma > 150 || c.contrast < 50 || c.contrast > 150 ||
	    c.brightness < -OPENATM_LCD_TONE_LIMIT || c.brightness > OPENATM_LCD_TONE_LIMIT ||
	    c.lift < -OPENATM_LCD_TONE_LIMIT || c.lift > OPENATM_LCD_TONE_LIMIT ||
	    c.saturation < 0 || c.saturation > OPENATM_LCD_SATURATION_MAX)
		return -EINVAL;
	tone = c.gamma != 100 || c.contrast != 100 || c.brightness || c.lift;
	for (i = 0; i < 256; i++) {
		value = i + c.lift * (255 - i) / 100;
		value = 128 + ((value - 128) * c.contrast) / 100;
		value = clamp(value, 0, 255);
		value += (c.gamma - 100) * value * (255 - value) / 25500;
		value += c.brightness * 255 / 100;
		curve[i] = clamp(value, 0, 255);
	}
	wait_for_completion(&panel_ready);
	mutex_lock(&lcd_lock);
	rc = lcd_latch_wait();
	if (rc)
		goto out;
	ctl = readl(PATH_CTL);
	if (ctl & GAMMA_ENABLE) {
		ctl &= ~GAMMA_ENABLE;
		writel(ctl, PATH_CTL);
		writel(1, PATH_LATCH);
		rc = lcd_wait_vblank(true, false);
		if (rc)
			goto out;
	}
	if (tone) {
		end = ktime_add_ns(ktime_get(), 20 * NSEC_PER_MSEC);
		/* The LUT has 768 byte addresses, with one 32-bit write per four entries. */
		for (i = 0; i < 192; i++) {
			const u8 *p = curve + (i % 64) * 4;

			word = (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
			writel(GAMMA_WRITE | i * sizeof(word), PATH_GAMMA);
			writel(word, PATH_GAMMA_DATA);
			rc = xgb35_wait_level(PATH_GAMMA, GAMMA_BUSY, false, end, false);
			if (rc)
				break;
		}
		writel(0, PATH_GAMMA);
		if (rc)
			goto out;
		ctl |= GAMMA_ENABLE;
	}
	if (cmd == OPENATM_LCD_CALIBRATE) {
		layer = (readl(ML1_CONFIG) & ~ML1_SATURATION_MASK) | (c.saturation << 8);
		writel(layer, ML1_CONFIG);
	}
	writel(ctl, PATH_CTL);
	writel(1, PATH_LATCH);
	rc = lcd_latch_wait();
out:
	mutex_unlock(&lcd_lock);
	return rc;
}

static int xgb35_fb_ioctl(struct fb_info *info, unsigned int cmd, unsigned long arg)
{
	u32 crtc;
	ktime_t end;
	int rc;
	if (cmd == OPENATM_LCD_COLORS || cmd == OPENATM_LCD_CALIBRATE)
		return lcd_colors(cmd, (void __user *)arg);
	if (cmd != FBIO_WAITFORVSYNC)
		return -ENOTTY;
	if (get_user(crtc, (u32 __user *)arg))
		return -EFAULT;
	if (crtc)
		return -EINVAL;
	wait_for_completion(&panel_ready);
	end = ktime_add_ns(ktime_get(), 100 * NSEC_PER_MSEC);
	rc = xgb35_wait_level(DE + 4, VBLANK, false, end, true);
	return rc ? rc : xgb35_wait_level(DE + 4, VBLANK, true, end, true);
}

static int xgb35_fb_pan(struct fb_var_screeninfo *v, struct fb_info *info)
{
	unsigned long addr = info->fix.smem_start;
	int rc = 0;
	if (v->xoffset || (v->yoffset != 0 && v->yoffset != 480) ||
	    (v->vmode & FB_VMODE_YWRAP))
		return -EINVAL;
	wait_for_completion(&panel_ready);
	mutex_lock(&lcd_lock);
	if (lcd_game || (readl(PATH_LATCH) & 1)) {
		rc = -EBUSY;
		goto out;
	}
	wmb();
	native_address = addr + v->yoffset * info->fix.line_length;
	writel(native_address, ML1_ADDRESS);
	writel(1, PATH_LATCH);
	if (v->activate & FB_ACTIVATE_VBL)
		rc = lcd_latch_wait();
out:
	mutex_unlock(&lcd_lock);
	return rc;
}

struct lcd_buffers {
	struct openatm_lcd_mode mode;
	void *pixels;
	dma_addr_t phys;
	bool pixel_exact;
	unsigned int refs;
	struct lcd_buffers *observed;
};

static struct miscdevice lcd_device;
static u64 lcd_dma_mask = DMA_BIT_MASK(32);

static int lcd_open(struct inode *inode, struct file *file)
{
	struct lcd_buffers *b = kzalloc(sizeof(*b), GFP_KERNEL);
	if (!b)
		return -ENOMEM;
	b->refs = 1;
	file->private_data = b;
	return nonseekable_open(inode, file);
}

static long lcd_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct lcd_buffers *b = file->private_data;
	struct openatm_lcd_mode mode;
	struct openatm_lcd_flip flip;
	void __user *user = (void __user *)arg;
	u32 width, height, ratio_x, ratio_y;
	int rc = 0;

	mutex_lock(&lcd_lock);
	switch (cmd) {
	case OPENATM_LCD_ACTIVE: {
		struct lcd_buffers *current_fb = lcd_game ? lcd_game->private_data : NULL;
		struct openatm_lcd_active active;

		if (!current_fb || !current_fb->pixels) {
			rc = -ENODATA;
			break;
		}
		if (b->pixels || b->observed || current_fb == b) {
			rc = -EBUSY;
			break;
		}
		active.mode = current_fb->mode;
		active.base = current_fb->phys;
		if (copy_to_user(user, &active, sizeof(active))) {
			rc = -EFAULT;
			break;
		}
		++current_fb->refs;
		b->observed = current_fb;
		break;
	}
	case OPENATM_LCD_MODE:
		if (b->pixels || b->observed) {
			rc = -EBUSY;
			break;
		}
		if (copy_from_user(&mode, user, sizeof(mode))) {
			rc = -EFAULT;
			break;
		}
		if (mode.width < GAME_WIDTH / 2 || mode.width > GAME_WIDTH * 2 ||
		    mode.height < GAME_HEIGHT / 2 || mode.height > GAME_HEIGHT * 2) {
			rc = -EINVAL;
			break;
		}
		mode.stride = ALIGN(mode.width * 2, 64);
		mode.page_bytes = PAGE_ALIGN(mode.stride * mode.height);
		if (copy_to_user(user, &mode, sizeof(mode))) {
			rc = -EFAULT;
			break;
		}
		b->pixels = dma_alloc_writecombine(lcd_device.this_device, 2 * mode.page_bytes,
						  &b->phys, GFP_KERNEL);
		if (!b->pixels) {
			rc = -ENOMEM;
			break;
		}
		b->mode = mode;
		break;
	case OPENATM_LCD_FLIP:
		if (!b->pixels || (lcd_game && lcd_game != file)) {
			rc = b->pixels ? -EBUSY : -EINVAL;
			break;
		}
		if (copy_from_user(&flip, user, sizeof(flip))) {
			rc = -EFAULT;
			break;
		}
		if (flip.page > 1 || flip.pixel_exact > 1 ||
		    (flip.pixel_exact && (b->mode.width < GAME_WIDTH || b->mode.height < GAME_HEIGHT))) {
			rc = -EINVAL;
			break;
		}
		rc = lcd_wait_vblank(false, true);
		if (rc)
			break;
		if (!lcd_game || b->pixel_exact != flip.pixel_exact) {
			lcd_game = file;
			b->pixel_exact = flip.pixel_exact;
			width = flip.pixel_exact ? GAME_WIDTH : b->mode.width;
			height = flip.pixel_exact ? GAME_HEIGHT : b->mode.height;
			ratio_x = DIV_ROUND_UP(width << 13, GAME_WIDTH);
			ratio_y = DIV_ROUND_UP(height << 13, GAME_HEIGHT);
			writel((28 << 16) | 1, PATH_COOR);
			writel(((height - 1) << 16) | (width - 1), ML1_INPUT);
			writel(((GAME_HEIGHT - 1) << 16) | (GAME_WIDTH - 1), ML1_OUTPUT);
			writel((ratio_y << 16) | ratio_x, ML1_RATIO);
			writel(b->mode.stride / 8, ML1_STRIDE);
			lcd_filter(width * height > 2 * GAME_WIDTH * GAME_HEIGHT ?
				   lcd_downscale : lcd_cubic);
		}
		wmb();
		writel(b->phys + flip.page * b->mode.page_bytes, ML1_ADDRESS);
		writel(1, PATH_LATCH);
		/* FCR may read zero before the old front buffer stops scanning. */
		rc = lcd_wait_vblank(true, false);
		break;
	default:
		rc = -ENOTTY;
	}
	mutex_unlock(&lcd_lock);
	return rc;
}

static int lcd_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct lcd_buffers *b = file->private_data;
	int rc = -EINVAL;

	mutex_lock(&lcd_lock);
	if (b->observed)
		b = b->observed;
	if (b->pixels && !vma->vm_pgoff && vma->vm_end - vma->vm_start == 2 * b->mode.page_bytes)
		rc = dma_mmap_writecombine(lcd_device.this_device, vma, b->pixels,
					   b->phys, 2 * b->mode.page_bytes);
	mutex_unlock(&lcd_lock);
	return rc;
}

static void lcd_put_buffers(struct lcd_buffers *b)
{
	if (--b->refs)
		return;
	if (b->pixels)
		dma_free_writecombine(lcd_device.this_device, 2 * b->mode.page_bytes, b->pixels, b->phys);
	kfree(b);
}

static int lcd_close(struct inode *inode, struct file *file)
{
	struct lcd_buffers *b = file->private_data;
	int rc;

	mutex_lock(&lcd_lock);
	if (lcd_game == file) {
		lcd_wait_vblank(false, false);
		writel(0, PATH_COOR);
		writel(NATIVE_SIZE, ML1_INPUT);
		writel(NATIVE_SIZE, ML1_OUTPUT);
		writel(0x20002000, ML1_RATIO);
		writel(80, ML1_STRIDE);
		lcd_filter(lcd_cubic);
		writel(native_address, ML1_ADDRESS);
		writel(1, PATH_LATCH);
		/* release also runs when a dying process still has signals pending. */
		rc = lcd_wait_vblank(true, false);
		lcd_game = NULL;
		if (rc && b->pixels) {
			/* The controller might still be scanning the last frame. */
			pr_err("OpenATM LCD: native scanout did not latch\n");
			b->pixels = NULL;
		}
	}
	if (b->observed)
		lcd_put_buffers(b->observed);
	lcd_put_buffers(b);
	mutex_unlock(&lcd_lock);
	return 0;
}

static const struct file_operations lcd_fops = {
	.open = lcd_open,
	.release = lcd_close,
	.unlocked_ioctl = lcd_ioctl,
	.mmap = lcd_mmap,
	.llseek = no_llseek,
};

static struct miscdevice lcd_device = {
	.minor = MISC_DYNAMIC_MINOR, .name = "openatm-lcd", .fops = &lcd_fops, .mode = 0600,
};

static int __init lcd_game_init(void)
{
	int rc;

	if (!flip_ready)
		return 0;
	rc = misc_register(&lcd_device);
	if (!rc) {
		lcd_device.this_device->dma_mask = &lcd_dma_mask;
		lcd_device.this_device->coherent_dma_mask = DMA_BIT_MASK(32);
	}
	return rc;
}
device_initcall(lcd_game_init);

/* simplefb keeps its existing pixel operations and fbcon registration. */
void xgb35_lcd_attach_fb(struct fb_info *info)
{
	static struct fb_ops ops;
	struct device_node *node = info->device->of_node;

	if (!flip_ready || info->fix.smem_len != 2 * LCD_FRAME_BYTES ||
	    (!of_device_is_compatible(node, PANEL_COMPATIBLE) &&
	     !of_device_is_compatible(node, LEGACY_PANEL_COMPATIBLE)))
		return;
	ops = *info->fbops;
	ops.fb_pan_display = xgb35_fb_pan;
	ops.fb_ioctl = xgb35_fb_ioctl;
	info->fbops = &ops;
	info->fix.ypanstep = 480;
	info->var.yres_virtual = 960;
}

static void __init update(void __iomem *reg, u32 clear, u32 set)
{
	writel((readl(reg) & ~clear) | set, reg);
}

static void __init panel_gpio(unsigned int pin, unsigned int reg, bool high)
{
	u32 mask = BIT(panel_pins[pin][1]);

	update(GPIO + 12 * panel_pins[pin][0] + reg, mask, high ? mask : 0);
}

static const u8 panel_seq[] __initconst = {
#include "st7796s-sequence.inc"
};

static void __init panel_byte(bool data, u8 byte)
{
	unsigned int mask, word = (data << 8) | byte;
	panel_gpio(PANEL_CS, 8, false);
	udelay(1);
	for (mask = 256; mask; mask >>= 1) {
		panel_gpio(PANEL_CLK, 8, false);
		panel_gpio(PANEL_DATA, 8, word & mask);
		udelay(1);
		panel_gpio(PANEL_CLK, 8, true);
		udelay(1);
	}
	panel_gpio(PANEL_CS, 8, true);
	udelay(1);
}

static void __init panel_start(void)
{
	unsigned int i = 0, n;

	panel_gpio(PANEL_CS, 8, true);
	panel_gpio(PANEL_CS, 0, true);
	panel_gpio(PANEL_CLK, 8, false);
	panel_gpio(PANEL_DATA, 8, false);
	panel_gpio(PANEL_CLK, 0, true);
	panel_gpio(PANEL_DATA, 0, true);
	while ((n = panel_seq[i++]) != 0) {
		if (n & 0x80) {
			msleep((n & 0x7f) * 10);
			continue;
		}
		panel_byte(false, panel_seq[i++]);
		while (--n)
			panel_byte(true, panel_seq[i++]);
	}
}

static void draw_boot_logo(void __iomem *fb)
{
	static const u8 wordmark[][5] = {
		{ 0x3e, 0x41, 0x41, 0x41, 0x3e }, /* O */
		{ 0x7c, 0x14, 0x14, 0x14, 0x08 }, /* p */
		{ 0x38, 0x54, 0x54, 0x54, 0x18 }, /* e */
		{ 0x7c, 0x08, 0x04, 0x04, 0x78 }, /* n */
		{ 0x7e, 0x09, 0x09, 0x09, 0x7e }, /* A */
		{ 0x01, 0x01, 0x7f, 0x01, 0x01 }, /* T */
		{ 0x7f, 0x02, 0x0c, 0x02, 0x7f }, /* M */
	};
	const unsigned int scale = 5, width = (ARRAY_SIZE(wordmark) * 6 - 1) * scale;
	const unsigned int left = (480 - width) / 2, top = (320 - 7 * scale) / 2;
	unsigned int i, c, r, x, y;

	for (i = 0; i < LCD_FRAME_BYTES; i += 4)
		writel_relaxed(0x10841084, fb + i);

	/* Pixels are scanned in portrait order. Draw directly into that layout. */
	for (i = 0; i < ARRAY_SIZE(wordmark); i++)
		for (c = 0; c < ARRAY_SIZE(wordmark[0]); c++)
			for (r = 0; r < 7; r++) {
				if (!(wordmark[i][c] & BIT(r)))
					continue;
				for (x = left + (i * 6 + c) * scale;
				     x < left + (i * 6 + c + 1) * scale; x++)
					for (y = top + r * scale; y < top + (r + 1) * scale; y++)
						writew_relaxed(0xdfdf, fb + 2 * (x * 320 + 319 - y));
			}
}

void xgb35_lcd_boot_logo(struct fb_info *info)
{
	struct device_node *node = info->device->of_node;

	/* An initial fbcon takeover can clear the framebuffer on registration. */
	if (system_state != SYSTEM_BOOTING || !flip_ready ||
	    !of_property_read_bool(of_chosen, "openatm,boot-logo") ||
	    (!of_device_is_compatible(node, PANEL_COMPATIBLE) &&
	     !of_device_is_compatible(node, LEGACY_PANEL_COMPATIBLE)))
		return;
	draw_boot_logo(info->screen_base);
	wmb();
	pr_info("OpenATM LCD: boot logo ready\n");
}

static void __init xgb35_panel_worker(void *arg, async_cookie_t cookie);

static int __init xgb35_lcd_start(void)
{
	struct device_node *fb;
	struct resource mem;
	u32 width, height, stride, backlight_clock;
	unsigned int pin;
	bool valid;

	if (!of_machine_is_compatible("actions,ats3605"))
		return 0;
	fb = of_find_compatible_node(NULL, NULL, PANEL_COMPATIBLE);
	if (!fb)
		fb = of_find_compatible_node(NULL, NULL, LEGACY_PANEL_COMPATIBLE);
	if (!fb)
		return 0;
	valid = of_device_is_available(fb) && !of_address_to_resource(fb, 0, &mem)
		&& (resource_size(&mem) == LCD_FRAME_BYTES || resource_size(&mem) == 2 * LCD_FRAME_BYTES)
		&& !of_property_read_u32(fb, "width", &width) && width == 320
		&& !of_property_read_u32(fb, "height", &height) && height == 480
		&& !of_property_read_u32(fb, "stride", &stride) && stride == 640
		&& of_property_match_string(fb, "format", "r5g6b5") == 0;
	of_node_put(fb);
	if (!valid)
		return -EINVAL;
	if (of_property_read_u32_array(of_chosen, "openatm,panel-gpio-pins",
				       panel_pins[0], PANEL_PINS * 2) ||
	    of_property_read_u32_array(of_chosen, "openatm,panel-pad-config",
				       panel_pads, ARRAY_SIZE(panel_pads)) ||
	    of_property_read_u32(of_chosen, "openatm,backlight-clock-config",
				 &backlight_clock)) {
		pr_err("OpenATM LCD: board wiring is missing\n");
		return -EINVAL;
	}
	for (pin = 0; pin < PANEL_PINS; pin++)
		if (panel_pins[pin][0] > 3 || panel_pins[pin][1] > 31)
			return -EINVAL;

	update(CMU + 0xa0, 0, 0x40300);
	update(CMU + 0xa4, 0, 0x08800000);
	update(CMU + 0xa8, 0x100, 0x80);
	update(CMU + 0xac, 0, 0x08800000);
	writel(0x108, CMU + 0x10);
	msleep(5);
	writel(3, CMU + 0x24);
	writel(0x1111, CMU + 0x30);
	update(SPS + 4, 0, 1);
	msleep(50);
	update(CMU + 0xa8, 0, 0x100);
	msleep(20);

	writel(backlight_clock, CMU + 0x70);
	writel(panel_pads[0], GPIO + 0x40);
	update(GPIO + 0x44, panel_pads[1], panel_pads[2]);
	panel_gpio(PANEL_RESET, 4, false);
	panel_gpio(PANEL_INPUT, 4, true);
	panel_gpio(PANEL_INPUT, 0, false);
	panel_gpio(PANEL_RESET, 0, true);
	panel_gpio(PANEL_CLK, 4, false);
	panel_gpio(PANEL_DATA, 4, false);
	panel_gpio(PANEL_CS, 4, false);
	panel_gpio(PANEL_RESET, 8, false);
	scanout_address = mem.start;
	flip_ready = resource_size(&mem) == 2 * LCD_FRAME_BYTES;
	async_schedule(xgb35_panel_worker, NULL);
	return 0;
}
arch_initcall_sync(xgb35_lcd_start);

/* The panel's reset and sleep-out delays can overlap initramfs unpacking. */
static void __init xgb35_panel_worker(void *arg, async_cookie_t cookie)
{
	const u32 size = NATIVE_SIZE;

	msleep(150);
	panel_gpio(PANEL_RESET, 8, true);
	msleep(300);

	writel(size, LCD + 4);
	writel(0x2000, LCD + 0x0c);
	writel(0x00502403, LCD + 0x10);
	writel(0x4800, LCD + 0x14);
	writel(0xff, LCD + 0x18);
	writel(319 << 16, LCD + 0x2c);
	writel(479 << 16, LCD + 0x30);
	writel(0x12, DE);
	writel(0x12, DE + 4);
	writel(size, DE + 0x150);
	writel(0x04080770, ML1_CONFIG);
	writel(size, DE + 0x2a4);
	writel(size, DE + 0x2a8);
	writel(0x20002000, DE + 0x2ac);
	lcd_filter(lcd_cubic);
	native_address = scanout_address;
	writel(native_address, ML1_ADDRESS);
	writel(640 / 8, DE + 0x2e8);
	writel(0x2021, DE + 0x140);
	writel(0x20081, LCD);
	writel(1, DE + 0x148);
	writel(1, DE + 0x144);
	panel_start();
	writel(panel_pads[3], GPIO + 0x50);
	complete_all(&panel_ready);
	pr_info("XGB35 LCD: scanout ready at %pa\n", &scanout_address);
}

/* Optical checkpoint requested only by the diagnostic DT, after fbcon binds. */
static int __init xgb35_lcd_checkpoint(void)
{
	const char *id;

	if (!of_property_read_string(of_chosen, "xgb35,lcd-test-id", &id)) {
		pr_info("KERNEL LCD %s\n", id);
		if (of_machine_is_compatible("actions,ats3605"))
			msleep(15000);
	}
	return 0;
}
late_initcall_sync(xgb35_lcd_checkpoint);
