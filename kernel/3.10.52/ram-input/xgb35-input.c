/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Open keypad & dual-analog-stick driver for XGB35 / ATS3605 + ATC2603C.
 * Replaces binary owl_gpio_matrix_adcjoystick.ko cleanly with:
 *   - 4+1 column GPIO matrix scan (Col 0 = direct-to-GND rows, Cols 1..4 = col_gpios[0..3])
 *   - Edge-triggered GPIO IRQ verification + 2-scan contact debounce
 *   - 4-channel ATC2603C AUXADC dual analog sticks (ABS_RX, ABS_RY, ABS_X, ABS_Y)
 *   - Compatible sysfs attributes (debug_adckey, key_mode)
 */
#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/input-polldev.h>
#include <linux/interrupt.h>
#include <linux/mfd/atc260x/atc260x.h>
#include <linux/mfd/atc260x/regs_map_atc2603c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/slab.h>

#define XGB_MAX_ROWS	8
#define XGB_MAX_COLS	8
#define XGB_ADC_CHANS	4
#define XGB_MATRIX_KEYS	32

static int tiny_mode;
module_param(tiny_mode, int, 0644);
static char *tiny_name = "";
module_param(tiny_name, charp, 0644);

struct xgb_axis {
	int chan;
	int raw;
	int center;
	int deadzone;
	bool calibrated;
	u32 code;
};

struct xgb_input {
	struct device *dev;
	struct atc260x_dev *pmic;
	struct regmap *regmap;
	struct input_polled_dev *poll;
	bool pwr_prev;
	bool pwr_confirmed;
	unsigned int pmu_sys_ctl2;

	int row_gpios[XGB_MAX_ROWS];
	int row_irqs[XGB_MAX_ROWS];
	unsigned int num_rows;

	int col_gpios[XGB_MAX_COLS];
	unsigned int num_cols;
	bool active_low;
	u32 scan_delay_us;
	u32 poll_ms;

	/* Col 0 = all col_gpios inactive (direct GND keys), Cols 1..num_cols = single active col */
	unsigned int matrix_cols;
	unsigned short keymap[XGB_MATRIX_KEYS];
	unsigned short active_keys[XGB_MATRIX_KEYS];
	unsigned short next_keys[XGB_MATRIX_KEYS];
	struct mutex bindings_lock;
	bool bindings_pending;
	u32 raw_prev;
	u32 confirmed;

	struct xgb_axis axes[XGB_ADC_CHANS];
	int key_mode;
};

static irqreturn_t xgb_input_row_irq(int irq, void *data)
{
	return IRQ_HANDLED;
}

static void set_all_cols(struct xgb_input *xi, bool active)
{
	int level = xi->active_low ? (active ? 0 : 1) : (active ? 1 : 0);
	unsigned int i;

	for (i = 0; i < xi->num_cols; i++) {
		if (active) {
			gpio_direction_output(xi->col_gpios[i], level);
		} else {
			gpio_direction_output(xi->col_gpios[i], level);
			gpio_direction_input(xi->col_gpios[i]);
		}
	}
}

static void set_single_col(struct xgb_input *xi, unsigned int idx, bool active)
{
	int gpio = xi->col_gpios[idx];
	int level = xi->active_low ? (active ? 0 : 1) : (active ? 1 : 0);

	if (active) {
		gpio_direction_output(gpio, level);
	} else {
		gpio_direction_output(gpio, level);
		gpio_direction_input(gpio);
	}
}

static bool row_is_active(const struct xgb_input *xi, unsigned int r)
{
	int v = gpio_get_value(xi->row_gpios[r]);
	return xi->active_low ? (v == 0) : (v != 0);
}

static u32 scan_matrix(struct xgb_input *xi)
{
	u32 mask = 0;
	unsigned int r, c;

	for (r = 0; r < xi->num_rows; r++)
		if (xi->row_irqs[r] > 0)
			disable_irq_nosync(xi->row_irqs[r]);

	/* Col 0: deactivate all columns so direct-to-GND keys read cleanly alone. */
	set_all_cols(xi, false);
	if (xi->scan_delay_us)
		udelay(xi->scan_delay_us);
	for (r = 0; r < xi->num_rows; r++) {
		if (row_is_active(xi, r))
			mask |= BIT(r);
	}

	/* Only probe matrix columns 1..num_cols when no direct-to-GND row is held. */
	if (!mask) {
		for (c = 0; c < xi->num_cols; c++) {
			set_single_col(xi, c, true);
			if (xi->scan_delay_us)
				udelay(xi->scan_delay_us);
			for (r = 0; r < xi->num_rows; r++) {
				if (row_is_active(xi, r))
					mask |= BIT((c + 1) * xi->num_rows + r);
			}
			set_single_col(xi, c, false);
		}
	}

	/* Rest idle with all columns active so any matrix press pulls a row IRQ line. */
	set_all_cols(xi, true);

	for (r = 0; r < xi->num_rows; r++)
		if (xi->row_irqs[r] > 0)
			enable_irq(xi->row_irqs[r]);

	return mask;
}

static int scale_axis(struct xgb_axis *ax, int raw)
{
	int d;

	ax->raw = raw;
	if (!ax->calibrated) {
		ax->center = (raw >= 250 && raw <= 780) ? raw : 512;
		ax->calibrated = true;
	}
	d = raw - ax->center;
	if (d > -ax->deadzone && d < ax->deadzone)
		return 0;
	d = (d > 0) ? (d - ax->deadzone) : (d + ax->deadzone);
	d = (d * 128) / 380;
	return clamp(d, -128, 127);
}

static void xgb_input_poll(struct input_polled_dev *poll)
{
	struct xgb_input *xi = poll->private;
	struct input_dev *idev = poll->input;
	u32 raw_mask, changed;
	unsigned int i, total;
	bool sync = false;

	raw_mask = scan_matrix(xi);
	if (raw_mask == xi->raw_prev && raw_mask != xi->confirmed) {
		changed = raw_mask ^ xi->confirmed;
		xi->confirmed = raw_mask;
		total = xi->num_rows * xi->matrix_cols;
		for (i = 0; i < total; i++) {
			if (!(changed & BIT(i)) || !xi->active_keys[i])
				continue;
			input_report_key(idev, xi->active_keys[i], !!(raw_mask & BIT(i)));
			sync = true;
		}
	}
	xi->raw_prev = raw_mask;
	/* Switch only between gestures, so every release uses its press's code. */
	if (!raw_mask && !xi->confirmed) {
		mutex_lock(&xi->bindings_lock);
		if (xi->bindings_pending) {
			memcpy(xi->active_keys, xi->next_keys, sizeof(xi->active_keys));
			xi->bindings_pending = false;
		}
		mutex_unlock(&xi->bindings_lock);
	}

	for (i = 0; i < XGB_ADC_CHANS; i++) {
		s32 val = 512;
		if (xi->axes[i].chan >= 0 &&
		    atc260x_auxadc_get_translated(xi->pmic, xi->axes[i].chan, &val) == 0) {
			input_report_abs(idev, xi->axes[i].code, scale_axis(&xi->axes[i], val));
			sync = true;
		}
	}

	if (xi->regmap) {
		unsigned int ctl2 = 0;

		if (regmap_read(xi->regmap, ATC2603C_PMU_SYS_CTL2, &ctl2) == 0) {
			bool pwr = !!(ctl2 & BIT(15));

			xi->pmu_sys_ctl2 = ctl2;
			if (pwr == xi->pwr_prev && pwr != xi->pwr_confirmed) {
				xi->pwr_confirmed = pwr;
				input_report_key(idev, KEY_POWER, pwr);
				sync = true;
			}
			xi->pwr_prev = pwr;
		}
	}

	if (sync)
		input_sync(idev);
}

static struct xgb_input *xgb_input_from_dev(struct device *dev)
{
	struct input_polled_dev *poll = dev_get_drvdata(dev);

	return poll ? poll->private : NULL;
}

static ssize_t debug_adckey_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct xgb_input *xi = xgb_input_from_dev(dev);

	if (!xi)
		return -ENODEV;
	return scnprintf(buf, PAGE_SIZE, "%d %d %d %d\n",
			 xi->axes[0].raw, xi->axes[1].raw,
			 xi->axes[2].raw, xi->axes[3].raw);
}

static ssize_t key_mode_show(struct device *dev,
			     struct device_attribute *attr, char *buf)
{
	struct xgb_input *xi = xgb_input_from_dev(dev);

	if (!xi)
		return -ENODEV;
	return scnprintf(buf, PAGE_SIZE, "%d\n", xi->key_mode);
}

static ssize_t key_mode_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct xgb_input *xi = xgb_input_from_dev(dev);
	int val;

	if (!xi)
		return -ENODEV;
	if (kstrtoint(buf, 0, &val) == 0)
		xi->key_mode = val;
	return count;
}

static ssize_t powerkey_status_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct xgb_input *xi = xgb_input_from_dev(dev);

	if (!xi)
		return -ENODEV;
	return scnprintf(buf, PAGE_SIZE, "%d\n", xi->pwr_confirmed ? 1 : 0);
}

static ssize_t pmu_sys_ctl2_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct xgb_input *xi = xgb_input_from_dev(dev);

	if (!xi)
		return -ENODEV;
	return scnprintf(buf, PAGE_SIZE, "0x%04x\n", xi->pmu_sys_ctl2);
}

static DEVICE_ATTR(debug_adckey, S_IRUGO, debug_adckey_show, NULL);
static DEVICE_ATTR(key_mode, S_IRUGO | S_IWUSR, key_mode_show, key_mode_store);
static DEVICE_ATTR(powerkey_status, S_IRUGO, powerkey_status_show, NULL);
static DEVICE_ATTR(pmu_sys_ctl2, S_IRUGO, pmu_sys_ctl2_show, NULL);

static bool bindable(unsigned short code)
{
	switch (code) {
	case KEY_UP: case KEY_DOWN: case KEY_LEFT: case KEY_RIGHT:
	case KEY_BACK: case KEY_OK: case KEY_MENU: case BTN_Y:
	case BTN_TL2: case BTN_TR2: case BTN_SELECT: case BTN_START:
	case BTN_THUMBL: case BTN_THUMBR: case KEY_PREVIOUS: case KEY_NEXT:
		return true;
	default:
		return false;
	}
}

static ssize_t openatm_bindings_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct xgb_input *xi = xgb_input_from_dev(dev);
	unsigned int i;
	size_t len = 0;

	if (!xi)
		return -ENODEV;
	mutex_lock(&xi->bindings_lock);
	for (i = 0; i < XGB_MATRIX_KEYS; i++)
		if (bindable(xi->keymap[i]))
			len += scnprintf(buf + len, PAGE_SIZE - len, "%u:%u ",
					 xi->keymap[i], xi->next_keys[i]);
	mutex_unlock(&xi->bindings_lock);
	buf[len++] = '\n';
	return len;
}

static ssize_t openatm_bindings_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t count)
{
	struct xgb_input *xi = xgb_input_from_dev(dev);
	DECLARE_BITMAP(available, KEY_CNT);
	unsigned short map[XGB_MATRIX_KEYS], from, to;
	char values[384], *next, *pair, *target;
	unsigned int i;

	if (!xi)
		return -ENODEV;
	if (count >= sizeof(values) || memchr(buf, 0, count))
		return -EINVAL;
	memcpy(values, buf, count);
	values[count] = 0;
	next = strim(values);
	bitmap_zero(available, KEY_CNT);
	memcpy(map, xi->keymap, sizeof(map));
	for (i = 0; i < XGB_MATRIX_KEYS; i++)
		if (bindable(map[i]))
			__set_bit(map[i], available);
	for (i = 0; i < XGB_MATRIX_KEYS; i++) {
		if (!bindable(map[i]))
			continue;
		pair = strsep(&next, " ");
		if (!pair)
			return -EINVAL;
		target = strchr(pair, ':');
		if (!target)
			return -EINVAL;
		*target++ = 0;
		if (kstrtou16(pair, 10, &from) || from != map[i] ||
		    kstrtou16(target, 10, &to) || to >= KEY_CNT ||
		    !test_and_clear_bit(to, available))
			return -EINVAL;
		map[i] = to;
	}
	if (next && *next)
		return -EINVAL;
	mutex_lock(&xi->bindings_lock);
	memcpy(xi->next_keys, map, sizeof(map));
	xi->bindings_pending = true;
	mutex_unlock(&xi->bindings_lock);
	return count;
}

static DEVICE_ATTR(openatm_bindings, S_IRUGO | S_IWUSR,
		   openatm_bindings_show, openatm_bindings_store);

static struct attribute *xgb_input_attrs[] = {
	&dev_attr_debug_adckey.attr,
	&dev_attr_key_mode.attr,
	&dev_attr_powerkey_status.attr,
	&dev_attr_pmu_sys_ctl2.attr,
	&dev_attr_openatm_bindings.attr,
	NULL,
};

static const struct attribute_group xgb_input_attr_group = {
	.attrs = xgb_input_attrs,
};

static int parse_dt(struct xgb_input *xi, struct device_node *np)
{
	static const u32 axis_codes[XGB_ADC_CHANS] = { ABS_RX, ABS_RY, ABS_X, ABS_Y };
	static const char * const axis_props[XGB_ADC_CHANS] = {
		"abs_rx_info", "abs_ry_info", "abs_x_info", "abs_y_info"
	};
	const __be32 *km;
	int km_len, nr_rows, nr_cols;
	unsigned int i;
	enum of_gpio_flags flags;

	nr_rows = of_gpio_named_count(np, "row-gpios");
	nr_cols = of_gpio_named_count(np, "col-gpios");
	if (nr_rows <= 0 || nr_rows > XGB_MAX_ROWS ||
	    nr_cols <= 0 || nr_cols > XGB_MAX_COLS ||
	    nr_rows * (nr_cols + 1) > XGB_MATRIX_KEYS)
		return -EINVAL;

	xi->num_rows = nr_rows;
	xi->num_cols = nr_cols;
	xi->matrix_cols = xi->num_cols + 1;
	xi->active_low = of_property_read_bool(np, "gpio-activelow");

	if (of_property_read_u32(np, "poll_interval", &xi->poll_ms) || xi->poll_ms < 10)
		xi->poll_ms = 30;
	if (of_property_read_u32(np, "col-scan-delay-us", &xi->scan_delay_us) || !xi->scan_delay_us)
		xi->scan_delay_us = 20;

	for (i = 0; i < xi->num_rows; i++) {
		xi->row_gpios[i] = of_get_named_gpio_flags(np, "row-gpios", i, &flags);
		if (!gpio_is_valid(xi->row_gpios[i]))
			return -EINVAL;
		if (devm_gpio_request_one(xi->dev, xi->row_gpios[i], GPIOF_IN, "xgb35-row"))
			return -EBUSY;
	}
	for (i = 0; i < xi->num_cols; i++) {
		xi->col_gpios[i] = of_get_named_gpio_flags(np, "col-gpios", i, &flags);
		if (!gpio_is_valid(xi->col_gpios[i]))
			return -EINVAL;
		if (devm_gpio_request_one(xi->dev, xi->col_gpios[i], GPIOF_IN, "xgb35-col"))
			return -EBUSY;
	}

	km = of_get_property(np, "linux,keymap", &km_len);
	if (!km || (km_len % sizeof(u32)))
		return -EINVAL;
	for (i = 0; i < km_len / sizeof(u32); i++) {
		u32 entry = be32_to_cpup(&km[i]);
		u32 row = (entry >> 24) & 0xff;
		u32 col = (entry >> 16) & 0xff;
		u16 code = entry & 0xffff;

		if (row < xi->num_rows && col < xi->matrix_cols && code <= KEY_MAX)
			xi->keymap[col * xi->num_rows + row] = code;
	}

	for (i = 0; i < XGB_ADC_CHANS; i++) {
		const char *ch_name = NULL;
		u32 info[5] = { 0 };

		xi->axes[i].code = axis_codes[i];
		xi->axes[i].raw = 512;
		xi->axes[i].deadzone = 30;
		xi->axes[i].chan = -1;

		if (of_property_read_string_index(np, "adc_channel_name", i, &ch_name) == 0 && ch_name)
			xi->axes[i].chan = atc260x_auxadc_find_chan(xi->pmic, ch_name);
		if (of_property_read_u32_array(np, axis_props[i], info, ARRAY_SIZE(info)) == 0 &&
		    info[2] > 0 && info[2] < 200)
			xi->axes[i].deadzone = max_t(int, 20, info[2] / 2);
	}
	return 0;
}

static int xgb_input_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct xgb_input *xi;
	struct input_polled_dev *poll;
	struct input_dev *idev;
	unsigned int i, total;
	int rc;

	xi = devm_kzalloc(dev, sizeof(*xi), GFP_KERNEL);
	if (!xi)
		return -ENOMEM;
	xi->dev = dev;
	xi->key_mode = 1;
	xi->pmic = atc260x_get_parent_dev(dev);
	if (!xi->pmic)
		return -EPROBE_DEFER;
	xi->regmap = dev_get_regmap(dev->parent, NULL);
	if (!dev->of_node)
		return -ENODEV;

	rc = parse_dt(xi, dev->of_node);
	if (rc)
		return rc;
	mutex_init(&xi->bindings_lock);
	memcpy(xi->active_keys, xi->keymap, sizeof(xi->active_keys));
	memcpy(xi->next_keys, xi->keymap, sizeof(xi->next_keys));
	/* Arm the ATC2603C ONOFF detector after BootROM defaults. Pending
	 * short/long/edge bits are W1C. The input polling path reads bit 15. */
	if (xi->regmap) {
		rc = regmap_update_bits(xi->regmap, ATC2603C_PMU_SYS_CTL2,
					BIT(14) | BIT(13) | BIT(12) | BIT(2) | BIT(1),
					BIT(14) | BIT(13) | BIT(12) | BIT(2) | BIT(1));
		if (rc)
			return rc;
	}

	for (i = 0; i < xi->num_rows; i++) {
		int irq = gpio_to_irq(xi->row_gpios[i]);
		if (irq > 0 &&
		    devm_request_threaded_irq(dev, irq, NULL, xgb_input_row_irq,
					      IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
					      "xgb35-input", xi) == 0)
			xi->row_irqs[i] = irq;
	}
	pr_info(" request_irq() over\n");

	poll = input_allocate_polled_device();
	if (!poll)
		return -ENOMEM;
	xi->poll = poll;
	poll->private = xi;
	poll->poll = xgb_input_poll;
	poll->poll_interval = xi->poll_ms;

	idev = poll->input;
	idev->name = "atc2603c-adckeypad";
	idev->phys = "atc260x_adckeypad/input0";
	idev->dev.parent = dev;
	idev->id.bustype = BUS_HOST;
	idev->id.vendor = 0x0001;
	idev->id.product = 0x0001;
	idev->id.version = 0x0100;

	set_bit(EV_KEY, idev->evbit);
	set_bit(EV_REP, idev->evbit);
	set_bit(EV_ABS, idev->evbit);

	total = xi->num_rows * xi->matrix_cols;
	for (i = 0; i < total; i++) {
		if (xi->keymap[i])
			input_set_capability(idev, EV_KEY, xi->keymap[i]);
	}
	if (xi->regmap)
		input_set_capability(idev, EV_KEY, KEY_POWER);
	for (i = 0; i < XGB_ADC_CHANS; i++)
		input_set_abs_params(idev, xi->axes[i].code, -128, 127, 4, 8);

	/* input_register_polled_device() stores poll in idev->dev drvdata. */
	rc = input_register_polled_device(poll);
	if (rc) {
		input_free_polled_device(poll);
		return rc;
	}

	rc = sysfs_create_group(&idev->dev.kobj, &xgb_input_attr_group);
	if (rc) {
		input_unregister_polled_device(poll);
		input_free_polled_device(poll);
		return rc;
	}

	set_all_cols(xi, true);
	platform_set_drvdata(pdev, xi);
	dev_info(dev, "XGB35 open input (%ux%u matrix + %d AUXADC sticks, poll=%ums)\n",
		 xi->num_rows, xi->matrix_cols, XGB_ADC_CHANS, xi->poll_ms);
	return 0;
}

static int xgb_input_remove(struct platform_device *pdev)
{
	struct xgb_input *xi = platform_get_drvdata(pdev);

	sysfs_remove_group(&xi->poll->input->dev.kobj, &xgb_input_attr_group);
	input_unregister_polled_device(xi->poll);
	input_free_polled_device(xi->poll);
	return 0;
}

static const struct of_device_id xgb_input_of[] = {
	{ .compatible = "actions,atc2603c-adckeypad" },
	{ }
};
MODULE_DEVICE_TABLE(of, xgb_input_of);

static struct platform_driver xgb_input_driver = {
	.probe = xgb_input_probe,
	.remove = xgb_input_remove,
	.driver = {
		.name = "atc260x-adckeypad",
		.owner = THIS_MODULE,
		.of_match_table = xgb_input_of,
	},
};
module_platform_driver(xgb_input_driver);

MODULE_DESCRIPTION("Open GPIO matrix + ATC2603C AUXADC joystick driver for XGB35");
MODULE_LICENSE("GPL");
