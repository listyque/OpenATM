/* GPL-2.0. ATS3605 clock IDs and register fields from the stock CMU tables. */
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/reset-controller.h>
#include <linux/slab.h>

static void __iomem *cmu;
static DEFINE_SPINLOCK(cmu_lock);
static struct clk_hw core_pll;
static unsigned long core_max_mult = 75;

static void core_project_x_limit(void)
{
	struct device_node *cpu = of_find_node_by_path("/cpus/cpu@0");
	const __be32 *opps;
	int len, i;

	if (!cpu)
		return;
	opps = of_get_property(cpu, "operating-points", &len);
	for (i = 0; opps && i + 2 * sizeof(*opps) <= len; i += 2 * sizeof(*opps)) {
		unsigned long khz = be32_to_cpu(opps[i / sizeof(*opps)]);

		if (khz >= 900000 && khz <= 1200000 && !(khz % 12000))
			core_max_mult = max(core_max_mult, khz / 12000);
	}
	of_node_put(cpu);
}
static unsigned long core_rate(struct clk_hw *hw, unsigned long parent)
{
	return 12000000UL * (readl(cmu) & 0x7f);
}

static long core_round(struct clk_hw *hw, unsigned long rate, unsigned long *parent)
{
	return clamp_t(unsigned long, DIV_ROUND_CLOSEST(rate, 12000000UL), 50, core_max_mult) * 12000000UL;
}

static int core_set(struct clk_hw *hw, unsigned long rate, unsigned long parent)
{
	unsigned long flags;
	if (rate != core_round(hw, rate, &parent) || (readl(cmu + 0x1c) & 3) != 2 ||
	    (core_max_mult == 75 && rate != 600000000 && rate != 900000000))
		return -EINVAL;
	spin_lock_irqsave(&cmu_lock, flags);
	writel((readl(cmu) & ~0x7f) | (rate / 12000000UL), cmu);
	spin_unlock_irqrestore(&cmu_lock, flags);
	return core_rate(hw, parent) == rate ? 0 : -EIO;
}

static const struct clk_ops core_ops = {
	.recalc_rate = core_rate, .round_rate = core_round, .set_rate = core_set,
};
static struct clk_hw audio_pll;
static unsigned long audio_rate(struct clk_hw *hw, unsigned long parent)
{
	return readl(cmu + 0x14) & 1 ? 49152000 : 45158400;
}
static long audio_round(struct clk_hw *hw, unsigned long rate, unsigned long *parent)
{
	return rate >= 47155200 ? 49152000 : 45158400;
}
static int audio_set(struct clk_hw *hw, unsigned long rate, unsigned long parent)
{
	unsigned long flags;
	u32 v;
	if (rate != 45158400 && rate != 49152000)
		return -EINVAL;
	spin_lock_irqsave(&cmu_lock, flags);
	v = readl(cmu + 0x14);
	writel((v & ~1U) | (rate == 49152000), cmu + 0x14);
	spin_unlock_irqrestore(&cmu_lock, flags);
	return 0;
}
static const struct clk_ops audio_ops = {
	.recalc_rate = audio_rate, .round_rate = audio_round, .set_rate = audio_set,
};
static const struct clk_div_table audio_divs[] = {
	{0,1},{1,2},{2,3},{3,4},{4,6},{5,8},{6,12},{7,16},{8,24},{}
};
static struct clk *clocks[0x55];
static struct clk_onecell_data clock_data = {
	.clks = clocks, .clk_num = ARRAY_SIZE(clocks),
};

struct xgb35_uart_clock {
	struct clk_hw hw;
	u8 reg;
};

static struct xgb35_uart_clock uart_clocks[] = {
	{ .reg = 0x5c }, { .reg = 0x60 }, { .reg = 0x64 },
	{ .reg = 0xb0 }, { .reg = 0xb4 }, { .reg = 0xb8 },
};

static unsigned long uart_rate(struct clk_hw *hw, unsigned long parent)
{
	struct xgb35_uart_clock *c = container_of(hw, struct xgb35_uart_clock, hw);
	u32 v = readl(cmu + c->reg);

	if (v & BIT(16))
		parent = 6000000UL * (readl(cmu + 4) & 0x7f);
	return parent / ((v & 0x1ff) + 1);
}

static long uart_round(struct clk_hw *hw, unsigned long rate, unsigned long *parent)
{
	return *parent / clamp_t(unsigned long, DIV_ROUND_CLOSEST(*parent, max(rate, 1UL)), 1, 512);
}

static int uart_set(struct clk_hw *hw, unsigned long rate, unsigned long parent)
{
	struct xgb35_uart_clock *c = container_of(hw, struct xgb35_uart_clock, hw);
	unsigned long flags, div;
	u32 v;

	if (!rate)
		return -EINVAL;
	div = clamp_t(unsigned long, DIV_ROUND_CLOSEST(parent, rate), 1, 512);
	spin_lock_irqsave(&cmu_lock, flags);
	v = readl(cmu + c->reg);
	writel((v & ~(BIT(16) | 0x1ff)) | (div - 1), cmu + c->reg);
	spin_unlock_irqrestore(&cmu_lock, flags);
	return 0;
}

static const struct clk_ops uart_ops = {
	.recalc_rate = uart_rate, .round_rate = uart_round, .set_rate = uart_set,
};

static void __init xgb35_clock_init(struct device_node *np)
{
	static const struct {
		u8 id, reg, bit;
		const char *name, *parent;
	} gates[] = {
		{26, 0xa4, 27, "timer", "hosc"},
		{27, 0xa0, 4, "nand0"},
		{52, 0xa4, 14, "i2c0", "hosc"}, {53, 0xa4, 15, "i2c1", "hosc"},
		{54, 0xa4, 30, "i2c2", "hosc"},
		{75, 0x80, 12, "usb2h0_pllen"}, {76, 0x80, 10, "usb2h0_phy"},
		{77, 0x80, 8, "usb2h0_cce"}, {78, 0x80, 13, "usb2h1_pllen"},
		{79, 0x80, 11, "usb2h1_phy"}, {80, 0x80, 9, "usb2h1_cce"},
		{81, 0x80, 14, "usb2h_cce"}, {82, 0xa4, 3, "hdmi_dev"},
		{44, 0xa0, 30, "gpu"},
		{20, 0xa0, 1, "dmac", "hosc"},
		{70, 0xa0, 21, "i2srx", "i2srx_div"},
		{71, 0xa0, 20, "i2stx", "i2stx_div"},
	};
	static const u8 uart_gate[] = {6, 7, 8, 19, 20, 21};
	const char *hosc = "hosc";
	unsigned int i;

	cmu = of_iomap(np, 0);
	if (!cmu)
		panic("ATS3605 CMU mapping failed");
	for (i = 0; i < ARRAY_SIZE(clocks); i++)
		clocks[i] = ERR_PTR(-ENOENT);
	clocks[1] = clk_register_fixed_rate(NULL, "losc", NULL, CLK_IS_ROOT, 32768);
	clocks[2] = clk_register_fixed_rate(NULL, hosc, NULL, CLK_IS_ROOT, 24000000);
	/* In RAM the bootloader selects COREPLL. The stock TWD clock is CPU/2. */
	if ((readl(cmu + 0x1c) & 3) == 2) {
		struct clk_init_data init = { .name = "core_pll", .ops = &core_ops,
			.flags = CLK_IS_ROOT };
		if (of_machine_is_compatible("openatm,project-x"))
			core_project_x_limit();
		core_pll.init = &init;
		clocks[4] = clk_register(NULL, &core_pll);
		clocks[13] = clk_register_fixed_factor(NULL, "cpu_clk", "core_pll", CLK_SET_RATE_PARENT, 1, 1);
		clocks[23] = clk_register_fixed_factor(NULL, "smp_twd", "cpu_clk", 0, 1, 2);
	}
	{
		struct clk_init_data init = { .name = "audio_pll_rate", .ops = &audio_ops,
			.flags = CLK_IS_ROOT | CLK_GET_RATE_NOCACHE };
		audio_pll.init = &init;
		clk_register(NULL, &audio_pll);
		clocks[11] = clk_register_gate(NULL, "audio_pll", "audio_pll_rate",
			CLK_SET_RATE_PARENT, cmu + 0x14, 4, 0, &cmu_lock);
		clk_register_divider_table(NULL, "i2stx_div", "audio_pll", 0,
			cmu + 0x14, 16, 4, 0, audio_divs, &cmu_lock);
		clk_register_divider_table(NULL, "i2srx_div", "audio_pll", 0,
			cmu + 0x14, 20, 4, 0, audio_divs, &cmu_lock);
	}
	for (i = 0; i < ARRAY_SIZE(gates); i++)
		clocks[gates[i].id] = clk_register_gate(NULL, gates[i].name,
			gates[i].parent, CLK_IGNORE_UNUSED |
			((gates[i].id == 70 || gates[i].id == 71) ? CLK_SET_RATE_PARENT : 0), cmu + gates[i].reg,
			gates[i].bit, 0, &cmu_lock);
	for (i = 0; i < ARRAY_SIZE(uart_clocks); i++) {
		char div[16], gate[16];
		struct clk_init_data init = { .ops = &uart_ops, .parent_names = &hosc,
			.num_parents = 1, .flags = CLK_GET_RATE_NOCACHE };
		snprintf(div, sizeof(div), "uart%u_div", i);
		snprintf(gate, sizeof(gate), "uart%u", i);
		init.name = div;
		uart_clocks[i].hw.init = &init;
		if (!IS_ERR(clk_register(NULL, &uart_clocks[i].hw)))
			clocks[38+i] = clk_register_gate(NULL, gate, div,
				CLK_SET_RATE_PARENT | CLK_IGNORE_UNUSED, cmu + 0xa4,
				uart_gate[i], 0, &cmu_lock);
	}
	if (of_clk_add_provider(np, of_clk_src_onecell_get, &clock_data))
		panic("ATS3605 clock provider registration failed");
}
CLK_OF_DECLARE(ats3605, "actions,ats3605-clock", xgb35_clock_init);

static void __iomem *reset_regs;
static int xgb35_reset_set(unsigned long id, bool released)
{
	void __iomem *r = reset_regs + (id / 32) * 4;
	u32 bit = BIT(id % 32);
	unsigned long flags;
	u32 v;

	if (id >= 64)
		return -EINVAL;
	spin_lock_irqsave(&cmu_lock, flags);
	v = readl(r);
	writel(released ? v | bit : v & ~bit, r);
	spin_unlock_irqrestore(&cmu_lock, flags);
	return 0;
}

static int xgb35_assert(struct reset_controller_dev *rc, unsigned long id)
{
	return xgb35_reset_set(id, false);
}

static int xgb35_deassert(struct reset_controller_dev *rc, unsigned long id)
{
	return xgb35_reset_set(id, true);
}

static struct reset_control_ops reset_ops = { .assert = xgb35_assert, .deassert = xgb35_deassert };
static struct reset_controller_dev resets = { .ops = &reset_ops, .nr_resets = 64 };
static int __init xgb35_reset_init(void)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, "actions,ats3605-reset");
	if (!np)
		return 0;
	reset_regs = of_iomap(np, 0);
	if (!reset_regs) {
		of_node_put(np);
		return -ENOMEM;
	}
	resets.of_node = np;
	return reset_controller_register(&resets);
}
postcore_initcall(xgb35_reset_init);
