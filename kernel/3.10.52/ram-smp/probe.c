/* XGB35 RAM diagnostic. Exercise the same cold-entry protocol as the stock ROM
 * independently of Linux nr_cpu_ids. Return each initially-off domain to off. */
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/smp.h>
#include <asm/barrier.h>

extern const u8 xgb_probe_entry[], xgb_probe_result[], xgb_probe_end[];
static void __iomem *const sps = (void __iomem *)0xf81c0100;
static void __iomem *const timer = (void __iomem *)0xf8158000;
static void __iomem *const scu = (void __iomem *)0xf8020000;

static bool wait_gate(u32 mask, bool on)
{
	unsigned i;
	for (i = 0; i < 200; i++) {
		if (!!(readl(sps+4) & mask) == on)
			return true;
		udelay(5);
	}
	return false;
}

static int __init test_start(void)
{
	static const unsigned offsets[] = { 0x80, 0x88 };
	static const unsigned gates[] = { BIT(1), BIT(8) };
	u32 *result;
	void *ram;
	dma_addr_t phys;
	unsigned i, j;
	if (!of_machine_is_compatible("actions,ats3605") || nr_cpu_ids != 2 ||
	    num_online_cpus() != 2 || (readl(scu+4) & 3) != 3)
		return -ENODEV;
	ram = dma_alloc_coherent(NULL, PAGE_SIZE, &phys, GFP_KERNEL);
	if (!ram)
		return -ENOMEM;
	memcpy(ram, xgb_probe_entry, xgb_probe_end - xgb_probe_entry);
	result = ram + (xgb_probe_result - xgb_probe_entry);
	for (i = 0; i < ARRAY_SIZE(gates); i++) {
		void __iomem *entry = timer + offsets[i];
		u32 gate = gates[i], ready = 0, entry_echo = 0, flag_echo = 0;
		u32 ack, status, mpidr, idle_status;
		if (((readl(sps) | readl(sps+4)) & gate) ||
		    readl(entry) || readl(entry+4))
			continue;
		ACCESS_ONCE(*result) = ~0U;
		wmb();
		idle_status = readl(scu+8);
		writel(readl(sps) | gate, sps);
		if (wait_gate(gate, true)) {
			udelay(200);
			/* The factory kernel still publishes the entry on ROM-ready timeout. */
			for (j = 0; j < 1000; j++) {
				ready = readl(entry+4);
				if (ready == 0x2222)
					break;
				udelay(10);
			}
			/* With no published entry, neither pattern can dispatch code.
			 * Read before SEV to distinguish flag storage from consumption. */
			if (!ready && !readl(entry)) {
				u32 echo1, echo2;
				writel(0x1357, entry+4);
				echo1 = readl(entry+4);
				writel(0x24a8, entry+4);
				echo2 = readl(entry+4);
				writel(0, entry+4);
				pr_info("XGB35 SMP CPU%u no_entry ack=%08x scu_before=%08x scu_now=%08x echo1357=%08x echo24a8=%08x\n",
					i+2, readl(sps+4), idle_status, readl(scu+8), echo1, echo2);
			}
			writel((u32)phys, entry);
			writel(0x55aa, entry+4);
			dsb_sev();
			entry_echo = readl(entry);
			flag_echo = readl(entry+4);
			for (j = 0; j < 400 && ACCESS_ONCE(*result) == ~0U; j++) {
				dsb_sev();
				udelay(5);
			}
		}
		ack = readl(sps+4);
		status = readl(scu+8);
		mpidr = ACCESS_ONCE(*result);
		writel(0, entry+4);
		writel(0, entry);
		writel(readl(sps) & ~gate, sps);
		pr_info("XGB35 SMP CPU%u ack=%08x ready=%08x sent=%08x entry=%08x flag=%08x mpidr=%08x scu=%08x\n",
			i+2, ack, ready, (u32)phys, entry_echo, flag_echo, mpidr, status);
		if (!wait_gate(gate, false)) {
			/* A late core may still fetch the small parking loop. */
			pr_err("XGB35 SMP CPU%u gate still on; keeping its RAM page\n", i+2);
			return -ETIMEDOUT;
		}
		pr_info("XGB35 SMP CPU%u restored ack=%08x scu=%08x\n",
			i+2, readl(sps+4), readl(scu+8));
	}
	dma_free_coherent(NULL, PAGE_SIZE, ram, phys);
	return 0;
}
static void __exit test_end(void) {}
module_init(test_start);
module_exit(test_end);
MODULE_LICENSE("GPL");
