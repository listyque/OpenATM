// SPDX-License-Identifier: GPL-2.0-only
#include <linux/clk.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/moduleparam.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/reset.h>

#define SPS_PG_CTL 0x00
#define SPS_PG_ACK 0x04
#define GPU_PG BIT(2)
#define GPU_CLK_MASK 0x37370037
#define GPU_CLK_DDR_DIV_6 0x36360036
#define GPU_CLK_DDR_DIV_2 0x32320032

static unsigned int gpu_mhz = 360;
module_param(gpu_mhz, uint, 0644);
MODULE_PARM_DESC(gpu_mhz, "XGB35 GPU clock in MHz (120 or 360)");

struct ats3605_sgx_power {
	void __iomem *sps;
	void __iomem *cmu;
	struct reset_control *reset;
	struct clk *gate;
	u32 prior_clock;
};

static int ats3605_sgx_power_off(struct ats3605_sgx_power *power)
{
	u32 ack;
	int ret;

	writel(readl(power->sps + SPS_PG_CTL) & ~GPU_PG, power->sps + SPS_PG_CTL);
	ret = readl_poll_timeout(power->sps + SPS_PG_ACK, ack, !(ack & GPU_PG), 25, 125000);
	writel(power->prior_clock, power->cmu);
	return ret;
}

static int ats3605_sgx_resume(struct device *dev)
{
	struct ats3605_sgx_power *power = dev_get_drvdata(dev);
	u32 ctl = readl(power->sps + SPS_PG_CTL);
	u32 ack, clk_div;
	int ret;

	if (gpu_mhz == 360)
		clk_div = GPU_CLK_DDR_DIV_2;
	else if (gpu_mhz == 120)
		clk_div = GPU_CLK_DDR_DIV_6;
	else
		return -EINVAL;

	if (ctl & GPU_PG || readl(power->sps + SPS_PG_ACK) & GPU_PG)
		return dev_err_probe(dev, -EBUSY, "GPU domain already on\n");
	ret = reset_control_assert(power->reset);
	if (ret)
		return ret;

	power->prior_clock = readl(power->cmu);
	writel((power->prior_clock & ~GPU_CLK_MASK) | clk_div, power->cmu);
	writel(ctl | GPU_PG, power->sps + SPS_PG_CTL);
	ret = readl_poll_timeout(power->sps + SPS_PG_ACK, ack, ack & GPU_PG, 25, 125000);
	if (ret)
		goto power_off;
	ret = clk_prepare_enable(power->gate);
	if (ret)
		goto power_off;
	ret = reset_control_deassert(power->reset);
	if (!ret) {
		dev_info(dev, "XGB35_SGX_PROBE_POWER_ON gpu_mhz=%u cmu48=0x%08x\n",
			 gpu_mhz, readl(power->cmu));
		return 0;
	}
	clk_disable_unprepare(power->gate);

power_off:
	if (ats3605_sgx_power_off(power))
		dev_err(dev, "GPU failed to power down after resume error\n");
	return ret;
}

static int ats3605_sgx_suspend(struct device *dev)
{
	struct ats3605_sgx_power *power = dev_get_drvdata(dev);
	int ret;

	ret = reset_control_assert(power->reset);
	if (ret)
		return ret;
	clk_disable_unprepare(power->gate);
	ret = ats3605_sgx_power_off(power);
	if (!ret)
		dev_info(dev, "XGB35_SGX_PROBE_POWER_OFF\n");
	return ret;
}

static int ats3605_sgx_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct ats3605_sgx_power *power;
	struct resource *cmu;
	int ret;

	power = devm_kzalloc(dev, sizeof(*power), GFP_KERNEL);
	if (!power)
		return -ENOMEM;
	power->sps = devm_platform_ioremap_resource_byname(pdev, "sps");
	if (IS_ERR(power->sps))
		return PTR_ERR(power->sps);
	cmu = platform_get_resource_byname(pdev, IORESOURCE_MEM, "cmu");
	if (!cmu)
		return -ENODEV;
	/* This register is in the existing ATS3605 clock controller window. */
	power->cmu = devm_ioremap(dev, cmu->start, resource_size(cmu));
	if (!power->cmu)
		return -ENOMEM;
	power->gate = devm_clk_get(dev, NULL);
	if (IS_ERR(power->gate))
		return dev_err_probe(dev, PTR_ERR(power->gate), "GPU clock\n");
	power->reset = devm_reset_control_get_exclusive(dev, NULL);
	if (IS_ERR(power->reset))
		return dev_err_probe(dev, PTR_ERR(power->reset), "GPU reset\n");

	platform_set_drvdata(pdev, power);
	ret = devm_pm_runtime_enable(dev);
	if (ret)
		return ret;
	return devm_of_platform_populate(dev);
}

static const struct of_device_id ats3605_sgx_power_ids[] = {
	{ .compatible = "openatm,xgb35-sgx-power" },
	{ }
};

static DEFINE_RUNTIME_DEV_PM_OPS(ats3605_sgx_pm, ats3605_sgx_suspend,
				 ats3605_sgx_resume, NULL);

static struct platform_driver ats3605_sgx_power_driver = {
	.probe = ats3605_sgx_probe,
	.driver = {
		.name = "ats3605-sgx-power",
		.of_match_table = ats3605_sgx_power_ids,
		.pm = pm_ptr(&ats3605_sgx_pm),
	},
};
builtin_platform_driver(ats3605_sgx_power_driver);
