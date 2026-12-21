/* XGB35 ATC2603C normal I2C access and the firmware ADC keypad child. GPL-2.0 */
#include <linux/i2c.h>
#include <linux/of_platform.h>
#include <linux/regmap.h>
#include <linux/power_supply.h>
#include <linux/rtc.h>
#include <linux/delay.h>
#include <linux/pm.h>
#include <linux/workqueue.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/machine.h>
#include <linux/regulator/of_regulator.h>
#include "atc260x-core.h"
#include "atc2603c-charge.h"

static struct i2c_driver xgb_pmic_driver;

struct atc260x_dev *atc260x_get_parent_dev(struct device *child)
{
	if (!child || !child->parent ||
	    child->parent->driver != &xgb_pmic_driver.driver)
		return NULL;
	return dev_get_drvdata(child->parent);
}
EXPORT_SYMBOL_GPL(atc260x_get_parent_dev);

uint atc260x_get_ic_ver(struct atc260x_dev *pmic)
{
	return pmic->ic_ver;
}

int atc260x_reg_read(struct atc260x_dev *pmic, uint reg)
{
	unsigned int value;
	int ret = regmap_read(pmic->regmap, reg, &value);
	return ret ? ret : (int)value;
}

int atc260x_reg_write(struct atc260x_dev *pmic, uint reg, u16 value)
{
	return regmap_write(pmic->regmap, reg, value);
}

int atc260x_reg_setbits(struct atc260x_dev *pmic, uint reg, u16 mask, u16 value)
{
	return regmap_update_bits(pmic->regmap, reg, mask, value);
}
EXPORT_SYMBOL_GPL(atc260x_reg_setbits);

static const struct regmap_config pmic_map = {
	.reg_bits = 8, .val_bits = 16, .max_register = ATC2603C_CHIP_VER,
	.val_format_endian = REGMAP_ENDIAN_BIG,
};

struct xgb_pmic {
	struct atc260x_dev chip;
	struct platform_device *keypad;
	struct power_supply battery;
	struct regulator_dev *dcdc1;
	struct platform_device *cpufreq;
	int batv;
	bool battery_registered;
	struct delayed_work charge_work;
	int usbv, wallv, chip_temp;
	bool charge_profile, charge_attempted, charge_enabled;
};

static struct atc260x_dev *power_controller;

static bool usb_supply_ok(s32 mv)
{
	/* The APDS drops the measured input under load. */
	return mv >= 4400 && mv <= 5250;
}

static void xgb_charge_work(struct work_struct *work)
{
	struct xgb_pmic *p = container_of(to_delayed_work(work), struct xgb_pmic,
					 charge_work);
	struct atc260x_dev *chip = &p->chip;
	s32 usb, wall, bat, temp;
	int apds, ret;
	bool external;

	if (atc260x_auxadc_get_translated(chip, p->usbv, &usb) ||
	    atc260x_auxadc_get_translated(chip, p->wallv, &wall))
		goto reschedule;
	apds = atc260x_reg_read(chip, ATC2603C_PMU_APDS_CTL);
	if (apds < 0)
		goto reschedule;
	external = !(apds & ATC_APDS_USB_OTG) &&
		   (usb_supply_ok(usb) || usb_supply_ok(wall)) &&
		   usb <= 5250 && wall <= 5250;
	if (external && !atc260x_auxadc_get_translated(chip, p->batv, &bat) &&
	    !atc260x_auxadc_get_translated(chip, p->chip_temp, &temp) &&
	    bat >= 3000 && bat <= 4220 && temp >= 0 && temp <= 65000) {
		if (p->charge_attempted)
			goto reschedule;
		if (bat >= 4180)
			goto stop;
		ret = atc2603c_charge_start(chip->regmap);
		if (ret) {
			dev_warn_ratelimited(chip->dev, "Cannot start USB charging: %d\n", ret);
			goto reschedule;
		}
		p->charge_attempted = true;
		p->charge_enabled = true;
		dev_info(chip->dev, "USB charger enabled (200 mA)\n");
		goto reschedule;
	}
stop:
	if (atc260x_reg_setbits(chip, ATC2603C_PMU_CHARGER_CTL0,
				ATC_CHG_ENABLE, 0))
		goto reschedule;
	p->charge_enabled = false;
	/* Keep the hardware timeout and termination intact until unplug. */
	if (usb < 1000 && wall < 1000)
		p->charge_attempted = false;
reschedule:
	queue_delayed_work(system_freezable_wq, &p->charge_work, 2 * HZ);
}

static void xgb_charge_probe(struct xgb_pmic *p)
{
	struct device_node *node;
	u32 current_ma, external;
	int ret;

	if (!p->battery_registered || !of_machine_is_compatible("openatm,xgb35"))
		return;
	node = of_get_child_by_name(p->chip.dev->of_node, "atc260x-charger");
	if (!node)
		return;
	ret = of_property_read_u32(node, "bl_on_current_usb_pc", &current_ma);
	ret |= of_property_read_u32(node, "ext_charger", &external);
	of_node_put(node);
	if (ret || current_ma != 200 || external)
		return;
	p->usbv = atc260x_auxadc_find_chan(&p->chip, "VBUSV");
	p->wallv = atc260x_auxadc_find_chan(&p->chip, "WALLV");
	p->chip_temp = atc260x_auxadc_find_chan(&p->chip, "ICTEMP");
	if (p->usbv < 0 || p->wallv < 0 || p->chip_temp < 0)
		return;
	p->charge_profile = true;
	INIT_DELAYED_WORK(&p->charge_work, xgb_charge_work);
	queue_delayed_work(system_freezable_wq, &p->charge_work, HZ);
}

/* The Owl I2C controller needs interrupts for transfers. Complete the PMIC
 * transaction in the sleepable prepare hook, before syscore_shutdown(). */
static void xgb_poweroff_prepare(void)
{
	struct atc260x_dev *p = power_controller;
	struct xgb_pmic *pmic = container_of(p, struct xgb_pmic, chip);
	s32 usb_mv, wall_mv;
	int usb = atc260x_auxadc_find_chan(p, "VBUSV");
	int wall = atc260x_auxadc_find_chan(p, "WALLV");
	bool s4 = usb >= 0 && wall >= 0 &&
		!atc260x_auxadc_get_translated(p, usb, &usb_mv) &&
		!atc260x_auxadc_get_translated(p, wall, &wall_mv) &&
		usb_mv < 1000 && wall_mv < 1000;
	int rc;

	if (pmic->charge_profile)
		cancel_delayed_work_sync(&pmic->charge_work);
	/* ATC2603C S4 is available on battery. Preserve both ONOFF wake
	 * sources and the XGB35 hardware reset button. */
	rc = atc260x_reg_setbits(p, ATC2603C_PMU_SYS_CTL0, 0xfbe0,
				 BIT(13) | BIT(12) | BIT(6));
	if (!rc)
		rc = atc260x_reg_setbits(p, ATC2603C_PMU_SYS_CTL3,
					 BIT(15) | BIT(14), s4 ? 0 : BIT(14));
	if (!rc) {
		dev_info(p->dev, "Power off via ATC2603C S%d\n", s4 ? 4 : 3);
		rc = atc260x_reg_setbits(p, ATC2603C_PMU_SYS_CTL1, BIT(0), 0);
	}
	if (rc)
		dev_err(p->dev, "Power off failed: %d\n", rc);
	else
		mdelay(200);
}

static void xgb_poweroff_failed(void)
{
	pr_emerg("ATC2603C did not switch off the system\n");
}

static int set_dcdc1_sel(struct regulator_dev *rdev, unsigned int sel)
{
	int ret = regulator_set_voltage_sel_regmap(rdev, sel);
	if (!ret)
		usleep_range(8000, 9000);
	return ret;
}

static struct regulator_ops dcdc1_ops = {
	.list_voltage = regulator_list_voltage_linear,
	.get_voltage_sel = regulator_get_voltage_sel_regmap,
	.set_voltage_sel = set_dcdc1_sel,
};
static const struct regulator_desc dcdc1_desc = {
	.name = "dcdc1", .type = REGULATOR_VOLTAGE, .owner = THIS_MODULE,
	.ops = &dcdc1_ops, .min_uV = 700000, .uV_step = 25000, .n_voltages = 29,
	.vsel_reg = ATC2603C_PMU_DC1_CTL0, .vsel_mask = 0x0f80,
};

static int xgb_rtc_read(struct device *dev, struct rtc_time *tm)
{
	struct atc260x_dev *p = dev_get_drvdata(dev);
	int ms, end, ymd, h, dc, century, i;
	for (i = 0; i < 3; i++) {
		ms = atc260x_reg_read(p, ATC2603C_RTC_MS);
		h = atc260x_reg_read(p, ATC2603C_RTC_H);
		ymd = atc260x_reg_read(p, ATC2603C_RTC_YMD);
		dc = atc260x_reg_read(p, ATC2603C_RTC_DC);
		end = atc260x_reg_read(p, ATC2603C_RTC_MS);
		if (min(min(ms, end), min(h, min(ymd, dc))) < 0)
			return -EIO;
		if (ms == end)
			break;
	}
	if (i == 3)
		return -EAGAIN;
	century = dc & 127;
	tm->tm_year = (century < 19 ? 2011 : century * 100) - 1900 + (ymd >> 9);
	tm->tm_mon = ((ymd >> 5) & 15) - 1;
	tm->tm_mday = ymd & 31;
	tm->tm_hour = h & 31;
	tm->tm_min = (ms >> 6) & 63;
	tm->tm_sec = ms & 63;
	tm->tm_wday = (dc >> 7) & 7;
	return rtc_valid_tm(tm);
}

static const struct rtc_class_ops xgb_rtc_ops = { .read_time = xgb_rtc_read };
static enum power_supply_property battery_properties[] = {
	POWER_SUPPLY_PROP_VOLTAGE_NOW, POWER_SUPPLY_PROP_STATUS,
};

static int battery_get(struct power_supply *s, enum power_supply_property prop,
		       union power_supply_propval *value)
{
	struct xgb_pmic *p = container_of(s, struct xgb_pmic, battery);
	s32 mv;
	int ret, ctl;
	if (prop == POWER_SUPPLY_PROP_STATUS) {
		int usb = atc260x_auxadc_find_chan(&p->chip, "VBUSV");
		int wall = atc260x_auxadc_find_chan(&p->chip, "WALLV");
		s32 usb_mv, wall_mv;
		if (usb >= 0 && wall >= 0 &&
		    !atc260x_auxadc_get_translated(&p->chip, usb, &usb_mv) &&
		    !atc260x_auxadc_get_translated(&p->chip, wall, &wall_mv) &&
		    usb_mv < 1000 && wall_mv < 1000) {
			value->intval = POWER_SUPPLY_STATUS_DISCHARGING;
			return 0;
		}
		ret = atc260x_reg_read(&p->chip, ATC2603C_PMU_CHARGER_CTL0);
		if (ret < 0)
			return ret;
		ctl = atc260x_reg_read(&p->chip, ATC2603C_PMU_CHARGER_CTL1);
		if (ctl < 0)
			return ctl;
		if (ctl & BIT(15))
			value->intval = POWER_SUPPLY_STATUS_FULL;
		else if ((ret & BIT(15)) && (ctl & (BIT(14) | BIT(13))))
			value->intval = POWER_SUPPLY_STATUS_CHARGING;
		else
			value->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
		return 0;
	}
	if (prop != POWER_SUPPLY_PROP_VOLTAGE_NOW)
		return -EINVAL;
	ret = atc260x_auxadc_get_translated(&p->chip, p->batv, &mv);
	if (!ret)
		value->intval = mv * 1000;
	return ret;
}

static ssize_t chip_version_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct atc260x_dev *chip = dev_get_drvdata(dev);

	return scnprintf(buf, PAGE_SIZE, "%u\n", chip->ic_ver);
}
static DEVICE_ATTR(chip_version, 0444, chip_version_show, NULL);

static int xgb_pmic_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
	struct device *dev = &client->dev;
	struct device_node *child;
	struct xgb_pmic *p;
	int ret;

	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->chip.dev = dev;
	p->chip.i2c_client = client;
	p->chip.regmap = devm_regmap_init_i2c(client, &pmic_map);
	if (IS_ERR(p->chip.regmap))
		return PTR_ERR(p->chip.regmap);
	ret = atc260x_reg_read(&p->chip, ATC2603C_CHIP_VER);
	if (ret < 0 || ret > 31)
		return ret < 0 ? ret : -ENODEV;
	p->chip.ic_ver = __ffs(ret + 1U);
	p->chip.ic_type = ATC260X_ICTYPE_2603C;
	p->chip._obj_type_id = ATC260x_PARENT_OBJ_TYPE_ID;
	ret = atc260x_auxadc_dev_init(&p->chip);
	if (ret)
		return ret;
	i2c_set_clientdata(client, &p->chip);
	if (!dev->of_node)
		return 0;
	for_each_available_child_of_node(dev->of_node, child) {
		if (!of_device_is_compatible(child, "actions,atc2603c-adckeypad"))
			continue;
		p->keypad = of_platform_device_create(child, "atc2603c-adckeypad", dev);
		of_node_put(child);
		if (!p->keypad) {
			atc260x_auxadc_dev_exit(&p->chip);
			i2c_set_clientdata(client, NULL);
			return -ENODEV;
		}
		break;
	}
	for_each_available_child_of_node(dev->of_node, child) {
		if (of_device_is_compatible(child, "actions,atc2603c-rtc")) {
			struct rtc_device *rtc = devm_rtc_device_register(dev, "atc2603c",
								&xgb_rtc_ops, THIS_MODULE);
			if (IS_ERR(rtc))
				dev_warn(dev, "RTC registration failed: %ld\n", PTR_ERR(rtc));
		} else if (of_device_is_compatible(child, "actions,atc2603c-battery")) {
			p->batv = atc260x_auxadc_find_chan(&p->chip, "BATV");
			p->battery.name = "battery";
			p->battery.type = POWER_SUPPLY_TYPE_BATTERY;
			p->battery.properties = battery_properties;
			p->battery.num_properties = ARRAY_SIZE(battery_properties);
			p->battery.get_property = battery_get;
			ret = p->batv < 0 ? p->batv : power_supply_register(dev, &p->battery);
			if (ret)
				dev_warn(dev, "BATV registration failed: %d\n", ret);
			else
				p->battery_registered = true;
		}
	}
	child = of_find_node_by_path("/cpus/cpu@0");
	if (child && of_find_property(child, "operating-points", NULL)) {
		struct device_node *rail = of_parse_phandle(child, "cpu0-supply", 0);
		if (rail && of_device_is_compatible(rail, "actions,atc2603c-dcdc1")) {
			struct regulator_init_data *init_data = of_get_regulator_init_data(dev, rail);
			struct regulator_config cfg = { .dev = dev, .of_node = rail,
				.regmap = p->chip.regmap, .ena_gpio = -EINVAL, .init_data = init_data };
			if (init_data) {
				/* Apply the fixed rail at probe and let CPU/SGX vote within it. */
				if (init_data->constraints.apply_uV)
					init_data->constraints.valid_ops_mask |= REGULATOR_CHANGE_VOLTAGE;
				p->dcdc1 = regulator_register(&dcdc1_desc, &cfg);
				if (IS_ERR(p->dcdc1)) {
					dev_warn(dev, "DCDC1 registration failed: %ld\n", PTR_ERR(p->dcdc1));
					p->dcdc1 = NULL;
				} else {
					p->cpufreq = platform_device_register_simple("cpufreq-cpu0", -1, NULL, 0);
					if (IS_ERR(p->cpufreq)) {
						dev_warn(dev, "cpufreq registration failed: %ld\n", PTR_ERR(p->cpufreq));
						p->cpufreq = NULL;
					}
				}
			}
		}
		of_node_put(rail);
	}
	of_node_put(child);
	if (!pm_power_off && !pm_power_off_prepare) {
		power_controller = &p->chip;
		pm_power_off_prepare = xgb_poweroff_prepare;
		pm_power_off = xgb_poweroff_failed;
	}
	if (device_create_file(dev, &dev_attr_chip_version))
		dev_warn(dev, "Could not expose PMIC revision\n");
	xgb_charge_probe(p);
	return 0;
}

static int xgb_pmic_remove(struct i2c_client *client)
{
	struct atc260x_dev *pmic = i2c_get_clientdata(client);
	struct xgb_pmic *p = container_of(pmic, struct xgb_pmic, chip);

	if (p->charge_profile) {
		cancel_delayed_work_sync(&p->charge_work);
		if (p->charge_enabled)
			atc260x_reg_setbits(pmic, ATC2603C_PMU_CHARGER_CTL0,
					   ATC_CHG_ENABLE, 0);
	}
	device_remove_file(&client->dev, &dev_attr_chip_version);
	if (power_controller == pmic) {
		pm_power_off_prepare = NULL;
		pm_power_off = NULL;
		power_controller = NULL;
	}
	if (p->cpufreq)
		platform_device_unregister(p->cpufreq);
	if (p->dcdc1)
		regulator_unregister(p->dcdc1);
	if (p->battery_registered)
		power_supply_unregister(&p->battery);
	if (p->keypad)
		platform_device_unregister(p->keypad);
	atc260x_auxadc_dev_exit(pmic);
	return 0;
}

static const struct of_device_id xgb_pmic_of[] = {
	{ .compatible = "actions,atc2603c" }, {}
};
static const struct i2c_device_id xgb_pmic_ids[] = {
	{ "atc2603c", 0 }, {}
};
static struct i2c_driver xgb_pmic_driver = {
	.driver = { .name = "xgb-atc2603c", .owner = THIS_MODULE, .of_match_table = xgb_pmic_of },
	.probe = xgb_pmic_probe, .remove = xgb_pmic_remove, .id_table = xgb_pmic_ids,
};
module_i2c_driver(xgb_pmic_driver);
