// SPDX-License-Identifier: GPL-2.0
/* ATM7051H RAM bring-up: independent 720p60 output on DE0/OVL0. */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of_address.h>
#include <linux/clk.h>
#include <linux/reset.h>
#include <linux/fb.h>
#include <linux/dma-mapping.h>
#include <linux/delay.h>
#include <linux/workqueue.h>

#define WIDTH 1280
#define HEIGHT 720
#define STRIDE (2 * WIDTH)
#define BYTES (HEIGHT * STRIDE)
#define HDMI_CR 0x54
#define TX1 0x154
#define TX2 0x158
#define HPD BIT(29)
struct xgb_hdmi {
	void __iomem *tx, *cmu, *de;
	struct clk *clk;
	struct fb_info *fb;
	struct delayed_work poll;
	dma_addr_t phys;
	u32 palette[16], old_pll, old_ec, old_f0;
	bool active;
};

static void change(void __iomem *addr, u32 mask, u32 bits)
{
	writel((readl(addr) & ~mask) | bits, addr);
}

/* Stock ip_sx00_video_enable, case VIC 4, ATS3605 descriptor. */
static void video_on(struct xgb_hdmi *h)
{
	void __iomem *tx = h->tx, *de = h->de;
	const u32 size = ((HEIGHT - 1) << 16) | (WIDTH - 1);
	static const u32 coeff[] = {0x4000, 0x83800, 0x103000, 0x182800,
				    0x202000, 0x281800, 0x301000, 0x380800};
	int i;
	h->old_pll = readl(h->cmu + 0x18);
	h->old_ec = readl(h->cmu + 0xec);
	h->old_f0 = readl(h->cmu + 0xf0);
	writel(0x1df800c1, tx + TX2);
	usleep_range(500, 1000);
	change(tx + 0xc0, 0, BIT(31));
	writel(0x918ae90a, tx + TX1);
	msleep(1);
	writel(0x80019, h->cmu + 0x18);
	msleep(1);
	writel(0, h->cmu + 0xec);
	writel(0, h->cmu + 0xf0);
	msleep(12);
	writel(0x06712ed0, tx);
	writel(0, tx + 4);
	writel(0x042ed027, tx + 8);
	writel(0x002e8018, tx + 0xc);
	writel(0, tx + 0x10);
	writel(0x06030103, tx + 0x14);
	/* ICR bit 24 selects the internal solid-colour generator. */
	change(tx + 0x5c, BIT(24), 0);
	writel(0x80000002, tx + 0xe4);

	/* YCbCr444 BT.709, VIC 4 AVI packet, as in xgbdisplay mirror-hdmi setup. */
	writel(0x1107, tx + 0xf4);
	writel(0x17e, tx + 0xf0); /* Slot 0, first packet RAM address 0x7e. */
	writel(0x000d0282, tx + 0xf8);
	writel(0x006840c3, tx + 0xfc);
	writel(4, tx + 0x100);
	for (i = 0x104; i <= 0x118; i += 4)
		writel(0, tx + i);
	writel(0x8000017e, tx + 0xf0);
	for (i = 0; i < 100 && (readl(tx + 0xf0) & BIT(31)); i++)
		udelay(10);
	writel(0x101, tx + 0xe8); /* Send AVI slot 0 every frame. */
	writel(0x08000021, tx + 0x58);
	change(tx + HDMI_CR, BIT(30), 1);
	writel(0x1dfa0fc1, tx + TX2);

	writel(size, de + 0x110);
	writel(0, de + 0x114);
	writel(0x04080770, de + 0x220);
	writel(size, de + 0x224);
	writel(size, de + 0x228);
	writel(0x20002000, de + 0x22c);
	for (i = 0; i < ARRAY_SIZE(coeff); i++)
		writel(coeff[i], de + 0x230 + 4*i);
	writel(h->phys, de + 0x250);
	writel(STRIDE / 8, de + 0x268);
	writel(1, de + 0x100);
	writel(1, de + 0x108);
	writel(1, de + 0x104);
	h->active = true;
}

static void video_off(struct xgb_hdmi *h)
{
	writel(0, h->de + 0x100);
	writel(1, h->de + 0x104);
	writel(0, h->de + 0x108);
	change(h->tx + TX2, 0x20f00, 0);
	change(h->tx + HDMI_CR, BIT(30) | 1, 0);
	change(h->tx + 0xc0, BIT(31), 0);
	writel(h->old_pll, h->cmu + 0x18);
	writel(h->old_ec, h->cmu + 0xec);
	writel(h->old_f0, h->cmu + 0xf0);
	h->active = false;
}

static void cable_poll(struct work_struct *work)
{
	struct xgb_hdmi *h = container_of(to_delayed_work(work), struct xgb_hdmi, poll);
	bool present = !!(readl(h->tx + HDMI_CR) & HPD);
	if (present != h->active) {
		if (present)
			video_on(h);
		else
			video_off(h);
		dev_info(h->fb->device, "HDMI %s\n", present ? "720p60 enabled" : "disconnected");
		kobject_uevent(&h->fb->dev->kobj, KOBJ_CHANGE);
	}
	schedule_delayed_work(&h->poll, msecs_to_jiffies(250));
}

static ssize_t connected_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct xgb_hdmi *h = dev_get_drvdata(dev);
	return sprintf(buf, "%u\n", !!(readl(h->tx + HDMI_CR) & HPD));
}
static DEVICE_ATTR(connected, 0444, connected_show, NULL);

static int fixed_mode(struct fb_var_screeninfo *v, struct fb_info *info)
{
	if (v->xres != WIDTH || v->yres != HEIGHT ||
	    v->xres_virtual != WIDTH || v->yres_virtual != HEIGHT ||
	    v->bits_per_pixel != 16 || v->xoffset || v->yoffset)
		return -EINVAL;
	*v = info->var;
	return 0;
}

static int map_fb(struct fb_info *info, struct vm_area_struct *vma)
{
	struct xgb_hdmi *h = info->par;
	return dma_mmap_writecombine(info->device, vma, info->screen_base, h->phys, BYTES);
}

static struct fb_ops ops = {
	.owner = THIS_MODULE, .fb_check_var = fixed_mode, .fb_mmap = map_fb,
	.fb_fillrect = cfb_fillrect, .fb_copyarea = cfb_copyarea, .fb_imageblit = cfb_imageblit,
};

static int probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np;
	struct fb_info *fb;
	struct xgb_hdmi *h;
	struct reset_control *reset;
	int x, y, rc;
	static const u16 colors[] = {0xffff,0xffe0,0x07ff,0x07e0,0xf81f,0xf800,0x001f,0};
	fb = framebuffer_alloc(sizeof(*h), dev);
	if (!fb) return -ENOMEM;
	h = fb->par;
	h->fb = fb;
	h->tx = devm_ioremap_resource(dev, platform_get_resource_byname(pdev, IORESOURCE_MEM, "regs"));
	if (IS_ERR(h->tx)) { rc = PTR_ERR(h->tx); goto free_fb; }
	h->cmu = of_iomap(dev->of_node, 1);
	np = of_find_compatible_node(NULL, NULL, "actions,ats3605-de");
	h->de = np ? of_iomap(np, 0) : NULL;
	of_node_put(np);
	if (!h->cmu || !h->de) { rc = -ENOMEM; goto unmap; }
	if (readl(h->de + 0x108) & 1) { rc = -EBUSY; goto unmap; }
	h->clk = devm_clk_get(dev, "hdmi_dev");
	if (IS_ERR(h->clk)) { rc = PTR_ERR(h->clk); goto unmap; }
	reset = devm_reset_control_get(dev, "hdmi");
	if (IS_ERR(reset)) { rc = PTR_ERR(reset); goto unmap; }
	rc = clk_prepare_enable(h->clk);
	if (rc) goto unmap;
	rc = reset_control_deassert(reset);
	if (rc) goto disable;
	fb->screen_base = dma_alloc_writecombine(dev, BYTES, &h->phys, GFP_KERNEL);
	if (!fb->screen_base) { rc = -ENOMEM; goto disable; }
	fb->screen_size = BYTES;
	fb->fbops = &ops;
	fb->flags = FBINFO_DEFAULT;
	fb->pseudo_palette = h->palette;
	fb->fix = (struct fb_fix_screeninfo){.id="OpenATM HDMI", .smem_start=h->phys,
		.smem_len=BYTES, .type=FB_TYPE_PACKED_PIXELS, .visual=FB_VISUAL_TRUECOLOR,
		.line_length=STRIDE};
	fb->var = (struct fb_var_screeninfo){.xres=WIDTH,.xres_virtual=WIDTH,
		.yres=HEIGHT,.yres_virtual=HEIGHT,.bits_per_pixel=16,
		.red={11,5},.green={5,6},.blue={0,5},.pixclock=13468,
		.left_margin=220,.right_margin=110,.upper_margin=20,.lower_margin=5,
		.hsync_len=40,.vsync_len=5,.sync=FB_SYNC_HOR_HIGH_ACT|FB_SYNC_VERT_HIGH_ACT};
	for (y=0; y<HEIGHT; y++)
		for (x=0; x<WIDTH; x++)
			((u16 *)fb->screen_base)[y*WIDTH+x] = colors[x/(WIDTH/8)];
	wmb();
	rc = register_framebuffer(fb);
	if (rc) goto free_dma;
	platform_set_drvdata(pdev, h);
	rc = device_create_file(dev, &dev_attr_connected);
	if (rc) {
		unregister_framebuffer(fb);
		goto free_dma;
	}
	/* Poll raw HPD (bit 29). Enable the hardware debounce field without unmasking IRQ. */
	change(h->tx + HDMI_CR, BIT(30)|BIT(31)|0x1f000000, 0x1f000000);
	INIT_DELAYED_WORK(&h->poll, cable_poll);
	schedule_delayed_work(&h->poll, 0);
	return 0;
free_dma:
	dma_free_writecombine(dev,BYTES,fb->screen_base,h->phys);
disable:
	clk_disable_unprepare(h->clk);
unmap:
	if (h->de) iounmap(h->de);
	if (h->cmu) iounmap(h->cmu);
free_fb:
	framebuffer_release(fb);
	return rc;
}

static int remove_hdmi(struct platform_device *pdev)
{
	struct xgb_hdmi *h = platform_get_drvdata(pdev);
	device_remove_file(&pdev->dev, &dev_attr_connected);
	cancel_delayed_work_sync(&h->poll);
	if (h->active) video_off(h);
	unregister_framebuffer(h->fb);
	dma_free_writecombine(&pdev->dev,BYTES,h->fb->screen_base,h->phys);
	clk_disable_unprepare(h->clk);
	iounmap(h->de);
	iounmap(h->cmu);
	framebuffer_release(h->fb);
	return 0;
}

static const struct of_device_id ids[] = {{.compatible="actions,ats3605-hdmi"}, {}};
MODULE_DEVICE_TABLE(of, ids);
static struct platform_driver xgb_hdmi_driver = {
	.probe=probe, .remove=remove_hdmi,
	.driver={.name="openatm-hdmi", .owner=THIS_MODULE, .of_match_table=ids},
};
module_platform_driver(xgb_hdmi_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("OpenATM ATS3605 independent HDMI 720p framebuffer");
