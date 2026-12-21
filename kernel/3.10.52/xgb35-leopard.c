/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Timer adapted from arch/arm/mach-leopard/timer.c, Copyright 2012 Actions
 * Semi Inc., ivoszbg/linux-atm7051-3.4 @ 02c6a503e12ab1087aceffcaaf0ab67b85b5f431.
 * The device mapping and interrupt resource follow the XGB35 stock kernel.
 */
#include <linux/clk.h>
#include <linux/console.h>
#include <linux/clk-provider.h>
#include <linux/clockchips.h>
#include <linux/clocksource.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/irqchip.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/reboot.h>
#include <asm/mach/arch.h>
#include <asm/mach/map.h>
#include <asm/sched_clock.h>
#include <asm/system_misc.h>
#include <asm/smp_scu.h>

/* Some factory modules access peripherals through literal virtual addresses. */
static struct map_desc xgb35_io_desc __initdata = {
	.virtual = 0xf8000000, .pfn = __phys_to_pfn(0xb0000000),
	.length = 0x600000, .type = MT_DEVICE,
};

static void __init xgb35_map_io(void)
{
	iotable_init(&xgb35_io_desc, 1);
}

/* The boot console only uses a live, enabled UART inherited from firmware.
 * A RAM boot without serial wiring still reaches tty0. */
static void xgb35_boot_write(struct console *con, const char *s, unsigned int n)
{
	void __iomem *uart = (void __iomem *)0xf816a000;
	unsigned int timeout;

	while (n--) {
		if (*s == '\n') {
			for (timeout = 4096; timeout && (readl(uart + 12) & BIT(6)); timeout--)
				cpu_relax();
			if (!timeout)
				return;
			writel('\r', uart + 8);
		}
		for (timeout = 4096; timeout && (readl(uart + 12) & BIT(6)); timeout--)
			cpu_relax();
		if (!timeout)
			return;
		writel(*s++, uart + 8);
	}
}

static struct console xgb35_boot_console = {
	.name = "xgbearly", .index = -1, .flags = CON_BOOT | CON_PRINTBUFFER,
	.write = xgb35_boot_write,
};

extern void xgb35_adfu_entry(void);
static void xgb35_restart_adfu(char mode, const char *cmd)
{
	soft_restart(virt_to_phys(xgb35_adfu_entry));
}

static int xgb35_reboot_request(struct notifier_block *nb, unsigned long event, void *cmd)
{
	if (event == SYS_RESTART && cmd && !strcmp(cmd, "adfu"))
		arm_pm_restart = xgb35_restart_adfu;
	return NOTIFY_DONE;
}
static struct notifier_block xgb35_adfu_notifier = { .notifier_call = xgb35_reboot_request };
static int __init xgb35_adfu_init(void)
{
	if (of_machine_is_compatible("actions,ats3605") &&
	    of_property_read_bool(of_chosen, "openatm,adfu-restart"))
		return register_reboot_notifier(&xgb35_adfu_notifier);
	return 0;
}
device_initcall(xgb35_adfu_init);

/* Only the RAM diagnostic host installs the ROM-return stub at this address. */
static void xgb35_ram_report_restart(char mode, const char *cmd)
{
	soft_restart(0xb406d400);
}

static void __init xgb35_init_early(void)
{
	void __iomem *cmu = (void __iomem *)0xf8150000;
	if (of_property_read_bool(of_chosen, "xgb35,ram-boot-report") &&
	    (!of_property_read_bool(of_chosen, "xgb35,mbrec-secondary-reset") ||
	     (readl((void __iomem *)0xf8200000) & BIT(18)))) {
		arm_pm_restart = xgb35_ram_report_restart;
		return;
	}
	if ((readl(cmu + 0xa4) & BIT(21)) && (readl(cmu + 0xac) & BIT(17)) &&
	    (readl((void __iomem *)0xf816a000) & BIT(15)))
		register_console(&xgb35_boot_console);
}

enum {
	T0_CTL = 0x08, T0_CMP = 0x0c, T0_VAL = 0x10,
	T1_CTL = 0x14, T1_CMP = 0x18, T1_VAL = 0x1c,
	TIMER_PENDING = BIT(0), TIMER_IRQ_ENABLE = BIT(1), TIMER_RUN = BIT(2),
};
static void __iomem *timer_regs;

static u32 notrace xgb35_read_cycles(void)
{
	return readl_relaxed(timer_regs + T0_VAL);
}

static void xgb35_timer_mode(enum clock_event_mode mode,
			     struct clock_event_device *event)
{
	switch (mode) {
	case CLOCK_EVT_MODE_ONESHOT:
		writel(0, timer_regs + T1_CTL);
		writel(0, timer_regs + T1_VAL);
		writel(0, timer_regs + T1_CMP);
		break;
	case CLOCK_EVT_MODE_UNUSED:
	case CLOCK_EVT_MODE_SHUTDOWN:
		writel(0, timer_regs + T1_CTL);
		break;
	default:
		break;
	}
}

static int xgb35_timer_next(unsigned long delta, struct clock_event_device *event)
{
	writel(0, timer_regs + T1_CTL);
	writel(0, timer_regs + T1_VAL);
	writel(delta, timer_regs + T1_CMP);
	writel(TIMER_RUN | TIMER_IRQ_ENABLE, timer_regs + T1_CTL);
	return 0;
}

static irqreturn_t xgb35_timer_interrupt(int irq, void *data)
{
	struct clock_event_device *event = data;

	writel(TIMER_PENDING, timer_regs + T1_CTL);
	event->event_handler(event);
	return IRQ_HANDLED;
}

static struct clock_event_device xgb35_event = {
	.name = "ats3605-timer1", .rating = 200, .features = CLOCK_EVT_FEAT_ONESHOT,
	.set_next_event = xgb35_timer_next, .set_mode = xgb35_timer_mode,
};

static struct irqaction xgb35_timer_irq = {
	.name = "ats3605-timer1", .flags = IRQF_TIMER | IRQF_IRQPOLL,
	.handler = xgb35_timer_interrupt, .dev_id = &xgb35_event,
};

static void __init xgb35_time_init(void)
{
	struct device_node *np;
	struct clk *clk;
	unsigned long rate;
	unsigned int irq, i;
	u32 start;

	of_clk_init(NULL);
	np = of_find_compatible_node(NULL, NULL, "actions,ats3605-timer");
	if (!np || !of_device_is_available(np))
		panic("ATS3605 timer missing from device tree");
	timer_regs = of_iomap(np, 0);
	irq = irq_of_parse_and_map(np, 0);
	clk = of_clk_get(np, 0);
	of_node_put(np);
	if (!timer_regs || !irq)
		panic("ATS3605 timer has no registers or IRQ");
	if (IS_ERR(clk)) {
		/* Our block0 loader leaves this peripheral clock on at 24 MHz. */
		rate = 24000000;
		pr_info("ATS3605 timer using 24 MHz boot clock\n");
	} else {
		if (clk_prepare_enable(clk))
			panic("ATS3605 timer clock enable failed");
		rate = clk_get_rate(clk);
	}
	if (!rate)
		panic("ATS3605 timer clock has no rate");

	writel(0, timer_regs + T0_CTL);
	writel(0, timer_regs + T0_VAL);
	writel(0, timer_regs + T0_CMP);
	writel(TIMER_RUN, timer_regs + T0_CTL);
	start = xgb35_read_cycles();
	for (i = 0; i < 1024 && start == xgb35_read_cycles(); i++)
		cpu_relax();
	if (start == xgb35_read_cycles())
		panic("ATS3605 timer clock is stopped");
	setup_sched_clock(xgb35_read_cycles, 32, rate);
	if (clocksource_mmio_init(timer_regs + T0_VAL, "ats3605-timer0", rate,
				  200, 32, clocksource_mmio_readl_up))
		panic("ATS3605 timer0 registration failed");
	xgb35_timer_mode(CLOCK_EVT_MODE_ONESHOT, &xgb35_event);
	if (setup_irq(irq, &xgb35_timer_irq))
		panic("ATS3605 timer1 IRQ registration failed");
	xgb35_event.cpumask = cpumask_of(0);
	xgb35_event.irq = irq;
	clockevents_config_and_register(&xgb35_event, rate, 0xf, 0xffffffff);
	if (setup_max_cpus > 1)
		clocksource_of_init();
}

static const char *const xgb35_compat[] __initconst = { "actions,ats3605", NULL };

#ifdef CONFIG_SMP
extern void secondary_startup(void);
/* Mailbox locations from the XGB35 BootROM's CPU1/2/3 reset paths. */
static const u8 cpu_mailboxes[] = { 0x50, 0x80, 0x88 };
static bool mbrec_reset;
extern const u32 xgb35_reset_vector[128];

/* The NAND loader enters the Image with ROM mapped at the high vectors.
 * The RAM launcher already installs this same 512-byte reset stub. */
static bool __init xgb35_prepare_vector(void)
{
	void __iomem *remap = (void __iomem *)0xf8200000;
	void __iomem *power = (void __iomem *)0xf81c0100;
	u32 saved = readl(remap);
	void __iomem *sram, *high;
	unsigned int i;
	bool ok = false;

	if (saved & BIT(18))
		return true;
	if ((readl(power) | readl(power + 4)) & 0x103)
		return false;
	sram = ioremap(0xffff8000, sizeof(xgb35_reset_vector));
	high = ioremap(0xffff0000, sizeof(xgb35_reset_vector));
	if (!sram || !high)
		goto out;
	for (i = 0; i < ARRAY_SIZE(xgb35_reset_vector); ++i)
		writel_relaxed(xgb35_reset_vector[i], sram + 4 * i);
	dsb();
	for (i = 0; i < ARRAY_SIZE(xgb35_reset_vector); ++i)
		if (readl_relaxed(sram + 4 * i) != xgb35_reset_vector[i])
			goto out;
	writel(saved | BIT(18), remap);
	dsb();
	readl(high);
	for (i = 0; i < ARRAY_SIZE(xgb35_reset_vector); ++i)
		if (readl_relaxed(high + 4 * i) != xgb35_reset_vector[i])
			goto restore;
	if (!(readl(remap) & BIT(18)))
		goto restore;
	ok = true;
	pr_info("ATS3605 SMP: installed secondary reset vector from kernel\n");
	goto out;
restore:
	writel(saved, remap);
	dsb();
out:
	if (high)
		iounmap(high);
	if (sram)
		iounmap(sram);
	return ok;
}
static void __iomem *xgb35_mailbox(unsigned int cpu)
{
	return timer_regs + (mbrec_reset ? 0x50 + 8 * (cpu - 1) : cpu_mailboxes[cpu - 1]);
}
static unsigned int xgb35_core_count;

#ifdef CONFIG_HOTPLUG_CPU
static atomic_t park_requested[ARRAY_SIZE(cpu_mailboxes) + 1];

static int xgb35_cpu_disable(unsigned int cpu)
{
	if (!cpu || cpu >= xgb35_core_count)
		return -EPERM;
	atomic_set(&park_requested[cpu], 1);
	return 0;
}

/* Keep the domain powered and coherent. A SEV before WFE is latched. */
static void xgb35_cpu_die(unsigned int cpu)
{
	while (atomic_read(&park_requested[cpu]))
		wfe();
	smp_rmb();
}
#endif

static void __init xgb35_prepare_cpus(unsigned int max_cpus)
{
	xgb35_core_count = min_t(unsigned int, ARRAY_SIZE(cpu_mailboxes) + 1,
				 scu_get_core_count((void __iomem *)0xf8020000));
	scu_enable((void __iomem *)0xf8020000);
	if (of_property_read_bool(of_chosen, "xgb35,mbrec-secondary-reset")) {
		if (!xgb35_prepare_vector()) {
			pr_err("ATS3605 SMP: reset vector unavailable, continuing on CPU0\n");
			xgb35_core_count = 1;
			return;
		}
		mbrec_reset = true;
		pr_info("ATS3605 SMP: using MBREC secondary reset mailboxes\n");
	}
}

/* ATS3605 ROM publishes 0x2222 when the powered core can accept its entry. */
static int xgb35_boot_secondary(unsigned int cpu, struct task_struct *idle)
{
	static const u32 gates[] = { BIT(0), BIT(1), BIT(8) };
	void __iomem *sps = (void __iomem *)0xf81c0100;
	void __iomem *entry;
	u32 gate, original;
	int tries;

	if (!cpu || cpu >= xgb35_core_count)
		return -EINVAL;
#ifdef CONFIG_HOTPLUG_CPU
	if (atomic_xchg(&park_requested[cpu], 0)) {
		dsb_sev();
		return 0;
	}
#endif
	entry = xgb35_mailbox(cpu);
	gate = gates[cpu - 1];
	original = readl(sps);
	writel(original | gate, sps);
	for (tries = 0; tries < 1000; tries++) {
		if ((readl(sps + 4) & gate) && readl(entry + 4) == 0x2222)
			break;
		udelay(10);
	}
	if (tries == 1000) {
		pr_err("ATS3605 CPU%u startup timeout: power=%x flag=%x\n",
		       cpu, readl(sps + 4), readl(entry + 4));
		if (!(original & gate))
			writel(readl(sps) & ~gate, sps);
		return -ETIMEDOUT;
	}
	writel(virt_to_phys(secondary_startup), entry);
	writel(0x55aa, entry + 4);
	dsb_sev();
	arch_send_wakeup_ipi_mask(cpumask_of(cpu));
	return 0;
}

static void xgb35_secondary_init(unsigned int cpu)
{
	void __iomem *entry = xgb35_mailbox(cpu);
	writel(0, entry + 4);
	writel(0, entry);
}

static struct smp_operations xgb35_smp_ops __initdata = {
	.smp_prepare_cpus = xgb35_prepare_cpus,
	.smp_boot_secondary = xgb35_boot_secondary,
	.smp_secondary_init = xgb35_secondary_init,
#ifdef CONFIG_HOTPLUG_CPU
	.cpu_disable = xgb35_cpu_disable,
	.cpu_die = xgb35_cpu_die,
#endif
};
#endif

DT_MACHINE_START(ATS3605_DT, "Actions ATS3605 (XGB35)")
	.smp = smp_ops(xgb35_smp_ops),
	.map_io = xgb35_map_io,
	.init_early = xgb35_init_early,
	.init_irq = irqchip_init,
	.init_time = xgb35_time_init,
	.dt_compat = xgb35_compat,
MACHINE_END
