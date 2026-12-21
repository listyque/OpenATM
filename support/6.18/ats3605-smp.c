// SPDX-License-Identifier: GPL-2.0
/* ATS3605 secondary start using the source-built high SRAM reset vector. */
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/of_address.h>
#include <linux/smp.h>
#include <asm/smp_plat.h>
#include <asm/smp_scu.h>

extern const u32 xgb35_reset_vector[128];
extern void secondary_startup(void);

static void __iomem *ats3605_sps;
static void __iomem *ats3605_timer;
static void __iomem *boot_trace;
static unsigned int ats3605_cores;

static void __iomem * __init map_compatible(const char *compatible)
{
	struct device_node *node;
	void __iomem *base;

	node = of_find_compatible_node(NULL, NULL, compatible);
	if (!node)
		return NULL;
	base = of_iomap(node, 0);
	of_node_put(node);
	return base;
}

static int __init install_reset_vector(void)
{
	void __iomem *remap = ioremap(0xb0200000, 4);
	void __iomem *sram = ioremap(0xffff8000, sizeof(xgb35_reset_vector));
	void __iomem *high = ioremap(0xffff0000, sizeof(xgb35_reset_vector));
	u32 saved;
	unsigned int i;
	int ret = -ENODEV;

	if (!remap || !sram || !high)
		goto out;
	saved = readl(remap);
	if ((saved & BIT(18)) || ((readl(ats3605_sps) | readl(ats3605_sps + 4)) & 0x103))
		goto out;
	for (i = 0; i < ARRAY_SIZE(xgb35_reset_vector); ++i)
		writel_relaxed(xgb35_reset_vector[i], sram + i * 4);
	dsb(sy);
	for (i = 0; i < ARRAY_SIZE(xgb35_reset_vector); ++i)
		if (readl_relaxed(sram + i * 4) != xgb35_reset_vector[i])
			goto out;
	writel(saved | BIT(18), remap);
	dsb(sy);
	readl(high);
	for (i = 0; i < ARRAY_SIZE(xgb35_reset_vector); ++i)
		if (readl_relaxed(high + i * 4) != xgb35_reset_vector[i])
			goto restore;
	if (!(readl(remap) & BIT(18)))
		goto restore;
	ret = 0;
	goto out;
restore:
	writel(saved, remap);
	dsb(sy);
out:
	if (high)
		iounmap(high);
	if (sram)
		iounmap(sram);
	if (remap)
		iounmap(remap);
	return ret;
}

static void __init ats3605_prepare_cpus(unsigned int max_cpus)
{
	void __iomem *scu = map_compatible("arm,cortex-a5-scu");

	ats3605_sps = map_compatible("actions,ats3605-smp-power");
	ats3605_timer = map_compatible("actions,atm7051-timer");
	boot_trace = ioremap(0xb406d8c0, 4);
	if (boot_trace)
		writel(0x06186502, boot_trace);
	if (!scu)
		return;
	scu_enable(scu);
	if (ats3605_sps && ats3605_timer && !install_reset_vector())
		ats3605_cores = min_t(unsigned int, 4, scu_get_core_count(scu));
	if (boot_trace)
		writel(0x06186504, boot_trace);
	iounmap(scu);
	pr_info("ATS3605 SMP: source reset vector, %u cores\n", ats3605_cores);
}

static void __iomem *mailbox(unsigned int cpu)
{
	return ats3605_timer + 0x50 + 8 * (cpu - 1);
}

static int ats3605_boot_secondary(unsigned int cpu, struct task_struct *idle)
{
	static const u32 gates[] = { BIT(0), BIT(1), BIT(8) };
	void __iomem *entry;
	u32 gate, original;
	unsigned int tries;

	if (!cpu || cpu >= ats3605_cores)
		return -ENODEV;
	if (boot_trace)
		writel(0x06186530 | cpu, boot_trace);
	entry = mailbox(cpu);
	gate = gates[cpu - 1];
	original = readl(ats3605_sps);
	writel(original | gate, ats3605_sps);
	for (tries = 0; tries < 1000; tries++) {
		if ((readl(ats3605_sps + 4) & gate) && readl(entry + 4) == 0x2222) {
			writel(__pa_symbol(secondary_startup), entry);
			writel(0x55aa, entry + 4);
			if (boot_trace)
				writel(0x06186540 | cpu, boot_trace);
			dsb_sev();
			arch_send_wakeup_ipi_mask(cpumask_of(cpu));
			return 0;
		}
		udelay(10);
	}
	pr_err("ATS3605 CPU%u startup timeout: power=%x flag=%x\n",
	       cpu, readl(ats3605_sps + 4), readl(entry + 4));
	if (!(original & gate))
		writel(readl(ats3605_sps) & ~gate, ats3605_sps);
	return -ETIMEDOUT;
}

static void ats3605_secondary_init(unsigned int cpu)
{
	writel(0, mailbox(cpu) + 4);
	writel(0, mailbox(cpu));
	if (boot_trace)
		writel(0x06186550 | cpu, boot_trace);
}

static const struct smp_operations ats3605_smp_ops __initconst = {
	.smp_prepare_cpus = ats3605_prepare_cpus,
	.smp_boot_secondary = ats3605_boot_secondary,
	.smp_secondary_init = ats3605_secondary_init,
};
CPU_METHOD_OF_DECLARE(ats3605_smp, "actions,ats3605-smp", &ats3605_smp_ops);
