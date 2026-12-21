/* GPL-2.0. ATS3605 SGX540 platform glue for the DDK 1.8 pvrsrvkm module.
 * GPU clock fields come from the stock CMU table, the SPS power domain from
 * owl_pm_domain_gpu (PG_CTL/ACK bit 2) and the reset from the stock DTB. */
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/clkdev.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/reset.h>
#include <linux/slab.h>

#define CMU_DDRPLL	0x08
#define CMU_GPU3DCLK	0x48
#define SPS_PG_CTL	0x00
#define SPS_PG_ACK	0x04
#define GPU_PG		BIT(2)
#define DDR_SEL		3

static void __iomem *cmu, *sps;
static DEFINE_SPINLOCK(gpu_lock);
static struct reset_control *gpu_reset;
static struct clk *gpu_gate;

/* Stock divider table: field value -> rate = parent * mul / div. */
static const u8 gpu_div[8][2] = {
	{1, 1}, {2, 3}, {1, 2}, {2, 5}, {1, 3}, {1, 4}, {1, 6}, {1, 8},
};

struct gpu_clk {
	struct clk_hw hw;
	u8 sel_shift, div_shift;
};

static unsigned long ddr_rate(struct clk_hw *hw, unsigned long parent)
{
	return 12000000UL * (readl(cmu + CMU_DDRPLL) & 0x7f);
}

static const struct clk_ops ddr_ops = { .recalc_rate = ddr_rate };

static unsigned long gpu_rate(struct clk_hw *hw, unsigned long parent)
{
	struct gpu_clk *c = container_of(hw, struct gpu_clk, hw);
	u32 v = readl(cmu + CMU_GPU3DCLK);
	unsigned int d = (v >> c->div_shift) & 7;

	/* Init and set_rate always select DDRPLL; other sources are not modelled. */
	if (((v >> c->sel_shift) & 3) != DDR_SEL)
		return 0;
	return parent / gpu_div[d][1] * gpu_div[d][0];
}

static int gpu_pick(unsigned long rate, unsigned long parent)
{
	int i;

	for (i = 0; i < 7; i++)
		if (parent / gpu_div[i][1] * gpu_div[i][0] <= rate)
			return i;
	return 7;
}

static long gpu_round(struct clk_hw *hw, unsigned long rate, unsigned long *parent)
{
	int i = gpu_pick(rate, *parent);

	return *parent / gpu_div[i][1] * gpu_div[i][0];
}

static int gpu_set(struct clk_hw *hw, unsigned long rate, unsigned long parent)
{
	struct gpu_clk *c = container_of(hw, struct gpu_clk, hw);
	unsigned long flags;
	u32 v;

	spin_lock_irqsave(&gpu_lock, flags);
	v = readl(cmu + CMU_GPU3DCLK);
	v &= ~((3 << c->sel_shift) | (7 << c->div_shift));
	v |= (DDR_SEL << c->sel_shift) | (gpu_pick(rate, parent) << c->div_shift);
	writel(v, cmu + CMU_GPU3DCLK);
	spin_unlock_irqrestore(&gpu_lock, flags);
	return 0;
}

static const struct clk_ops gpu_ops = {
	.recalc_rate = gpu_rate, .round_rate = gpu_round, .set_rate = gpu_set,
};

static struct gpu_clk gpu_clks[] = {
	{ .sel_shift = 4, .div_shift = 0 },	/* gpu_core */
	{ .sel_shift = 20, .div_shift = 16 },	/* gpu_mem */
	{ .sel_shift = 28, .div_shift = 24 },	/* gpu_sys */
};
static const char * const gpu_names[] = { "gpu_core", "gpu_mem", "gpu_sys" };

static int gpu_power(bool on)
{
	unsigned long flags;
	int i, ret = 0;

	/* Stock owl_pd_power order: hold reset, switch the domain, wait for ACK. */
	reset_control_assert(gpu_reset);
	spin_lock_irqsave(&gpu_lock, flags);
	writel(on ? readl(sps + SPS_PG_CTL) | GPU_PG : readl(sps + SPS_PG_CTL) & ~GPU_PG,
	       sps + SPS_PG_CTL);
	spin_unlock_irqrestore(&gpu_lock, flags);
	for (i = 0; i < 5000; i++) {
		if (!!(readl(sps + SPS_PG_ACK) & GPU_PG) == on)
			break;
		udelay(25);
	}
	if (i == 5000) {
		pr_err("xgb35-gpu: power %s ACK timeout\n", on ? "on" : "off");
		return -ETIMEDOUT;
	}
	if (on) {
		/* The stock domain releases reset with the GPU clock running. */
		ret = clk_prepare_enable(gpu_gate);
		if (ret)
			return ret;
		reset_control_deassert(gpu_reset);
		clk_disable_unprepare(gpu_gate);
	}
	return 0;
}

static int gpu_runtime_suspend(struct device *dev)
{
	int ret = pm_generic_runtime_suspend(dev);

	return ret ? ret : gpu_power(false);
}

static int gpu_runtime_resume(struct device *dev)
{
	int ret = gpu_power(true);

	return ret ? ret : pm_generic_runtime_resume(dev);
}

static struct dev_pm_domain gpu_domain = {
	.ops = {
		SET_RUNTIME_PM_OPS(gpu_runtime_suspend, gpu_runtime_resume, NULL)
		USE_PLATFORM_PM_SLEEP_OPS
	},
};

static struct device *gpu_dev;

/* pvrsrvkm disables runtime PM while active on unload; drop the domain here instead. */
static int gpu_unbound(struct notifier_block *nb, unsigned long action, void *data)
{
	if (data == gpu_dev && action == BUS_NOTIFY_UNBOUND_DRIVER &&
	    !__pm_runtime_set_status(gpu_dev, RPM_SUSPENDED))
		gpu_power(false);
	return NOTIFY_DONE;
}

static struct notifier_block gpu_nb = { .notifier_call = gpu_unbound };

static int __init xgb35_gpu_init(void)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, "actions,ats3605-gpu");
	struct device_node *cn, *pn;
	struct platform_device *pdev;
	struct clk_init_data init = { .name = "ddr_pll", .ops = &ddr_ops,
		.flags = CLK_IS_ROOT | CLK_GET_RATE_NOCACHE };
	static struct clk_hw ddr;
	const char *parent = "ddr_pll";
	struct clk *clk;
	unsigned int i;
	u32 v;

	if (!np || !of_device_is_available(np))
		return 0;
	pdev = of_find_device_by_node(np);
	cn = of_find_compatible_node(NULL, NULL, "actions,ats3605-clock");
	pn = of_find_compatible_node(NULL, NULL, "actions,ats3605-pm-domains");
	of_node_put(np);
	if (!pdev || !cn || !pn)
		return -ENODEV;
	cmu = of_iomap(cn, 0);
	sps = of_iomap(pn, 0);
	of_node_put(cn);
	of_node_put(pn);
	if (!cmu || !sps)
		return -ENOMEM;

	ddr.init = &init;
	clk = clk_register(NULL, &ddr);
	if (IS_ERR(clk))
		return PTR_ERR(clk);
	clk_register_clkdev(clk, "ddr_pll", NULL);

	/* Start gated at DDRPLL/6 (120 MHz) so the driver's first OPP lookup is valid. */
	v = readl(cmu + CMU_GPU3DCLK);
	for (i = 0; i < ARRAY_SIZE(gpu_clks); i++) {
		v &= ~((3 << gpu_clks[i].sel_shift) | (7 << gpu_clks[i].div_shift));
		v |= (DDR_SEL << gpu_clks[i].sel_shift) | (6 << gpu_clks[i].div_shift);
	}
	writel(v, cmu + CMU_GPU3DCLK);
	for (i = 0; i < ARRAY_SIZE(gpu_clks); i++) {
		struct clk_init_data gi = { .name = gpu_names[i], .ops = &gpu_ops,
			.parent_names = &parent, .num_parents = 1,
			.flags = CLK_GET_RATE_NOCACHE };

		gpu_clks[i].hw.init = &gi;
		clk = clk_register(NULL, &gpu_clks[i].hw);
		if (IS_ERR(clk))
			return PTR_ERR(clk);
		clk_register_clkdev(clk, gpu_names[i], dev_name(&pdev->dev));
	}

	gpu_gate = clk_get(&pdev->dev, "gpu");
	gpu_reset = reset_control_get(&pdev->dev, "gpu");
	if (IS_ERR(gpu_gate) || IS_ERR(gpu_reset))
		return -ENODEV;
	pdev->dev.pm_domain = &gpu_domain;
	gpu_dev = &pdev->dev;
	bus_register_notifier(&platform_bus_type, &gpu_nb);
	dev_info(&pdev->dev, "XGB35 GPU domain ready, CMU 0x%08x, DDRPLL %lu Hz\n",
		 readl(cmu + CMU_GPU3DCLK), ddr_rate(NULL, 0));
	return 0;
}
device_initcall(xgb35_gpu_init);
