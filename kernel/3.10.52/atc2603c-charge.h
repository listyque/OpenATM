/* ATC2603C internal charger sequence for the XGB35 USB power profile. */
#ifndef OPENATM_ATC2603C_CHARGE_H
#define OPENATM_ATC2603C_CHARGE_H

#define ATC_CHG_ENABLE		BIT(15)
#define ATC_CHG_TIMER_MASK	(BIT(14) | BIT(13) | BIT(12))
#define ATC_CHG_TIMER_12H	ATC_CHG_TIMER_MASK
#define ATC_CHG_TRICKLE		BIT(9)
#define ATC_CHG_SYSPWR_LOOP	BIT(6)
#define ATC_CHG_SYSPWR_MASK	(BIT(5) | BIT(4))
#define ATC_CHG_SYSPWR_3960	BIT(4)
#define ATC_CHG_TEMP_LIMIT	BIT(3)
#define ATC_CHG_HEADROOM_MASK	(BIT(2) | BIT(1))
#define ATC_CHG_AUTOSTOP	BIT(0)
#define ATC_CHG_POWER_OK	BIT(12)
#define ATC_CHG_BAT_PRESENT	BIT(10)
#define ATC_CHG_BAT_VALID	BIT(9)
#define ATC_CHG_OCV_4180	BIT(7)
#define ATC_CHG_SOFT_START	BIT(6)
#define ATC_CHG_BAT_DETECT	BIT(5)
#define ATC_CHG_AUTO_CLOSE	BIT(4)
#define ATC_CHG_CURRENT_MASK	0xf
#define ATC_CHG_CURRENT_200MA	0x2
#define ATC_CHG_TRICKLE_MASK	(BIT(5) | BIT(4))
#define ATC_CHG_TRICKLE_200MA	BIT(5)
#define ATC_CHG_CV_MASK		(BIT(3) | BIT(2))
#define ATC_APDS_USB_ENABLE	BIT(15)
#define ATC_APDS_USB_CURRENT	BIT(14)
#define ATC_APDS_USB_LIMIT	(BIT(13) | BIT(12))
#define ATC_APDS_USB_300MA	BIT(12)
#define ATC_APDS_USB_OTG	BIT(9)

static int atc2603c_charge_start(struct regmap *map)
{
	unsigned int status;
	int ret, clear;

	ret = regmap_update_bits(map, ATC2603C_PMU_CHARGER_CTL0,
				 ATC_CHG_ENABLE | ATC_CHG_TIMER_MASK | ATC_CHG_TRICKLE |
				 ATC_CHG_SYSPWR_MASK | ATC_CHG_SYSPWR_LOOP |
				 ATC_CHG_HEADROOM_MASK | ATC_CHG_TEMP_LIMIT |
				 ATC_CHG_AUTOSTOP,
				 ATC_CHG_TIMER_12H | ATC_CHG_TRICKLE |
				 ATC_CHG_SYSPWR_3960 | ATC_CHG_SYSPWR_LOOP |
				 ATC_CHG_TEMP_LIMIT | ATC_CHG_AUTOSTOP);
	if (ret)
		return ret;
	ret = regmap_update_bits(map, ATC2603C_PMU_APDS_CTL,
				 ATC_APDS_USB_ENABLE | ATC_APDS_USB_CURRENT |
				 ATC_APDS_USB_LIMIT,
				 ATC_APDS_USB_ENABLE | ATC_APDS_USB_CURRENT |
				 ATC_APDS_USB_300MA);
	if (ret)
		return ret;
	ret = regmap_update_bits(map, ATC2603C_PMU_CHARGER_CTL2,
				 ATC_CHG_TRICKLE_MASK | ATC_CHG_CV_MASK,
				 ATC_CHG_TRICKLE_200MA);
	if (ret)
		return ret;
	ret = regmap_update_bits(map, ATC2603C_PMU_CHARGER_CTL1,
				 ATC_CHG_BAT_DETECT, ATC_CHG_BAT_DETECT);
	if (ret)
		return ret;
	msleep(70);
	ret = regmap_read(map, ATC2603C_PMU_CHARGER_CTL1, &status);
	/* Finish the detection cycle before enabling the charge circuit. */
	clear = regmap_update_bits(map, ATC2603C_PMU_CHARGER_CTL1,
				   ATC_CHG_BAT_DETECT | ATC_CHG_OCV_4180 |
				   ATC_CHG_SOFT_START | ATC_CHG_AUTO_CLOSE |
				   ATC_CHG_CURRENT_MASK,
				   ATC_CHG_OCV_4180 | ATC_CHG_SOFT_START |
				   ATC_CHG_AUTO_CLOSE | ATC_CHG_CURRENT_200MA);
	if (ret || clear)
		return ret ? ret : clear;
	if ((status & (ATC_CHG_POWER_OK | ATC_CHG_BAT_VALID | ATC_CHG_BAT_PRESENT)) !=
	    (ATC_CHG_POWER_OK | ATC_CHG_BAT_VALID | ATC_CHG_BAT_PRESENT))
		return -ENODATA;
	return regmap_update_bits(map, ATC2603C_PMU_CHARGER_CTL0,
				  ATC_CHG_ENABLE, ATC_CHG_ENABLE);
}
#endif
