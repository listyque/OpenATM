/* GPL-2.0-or-later. Actions Semi external interrupts, ATS3605 shared EXTCTL. */
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/irqchip/chained_irq.h>
#include <linux/irqdomain.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <asm/mach/irq.h>
#include "irqchip.h"

static void __iomem *sirq_ctl;
static DEFINE_RAW_SPINLOCK(sirq_lock);
static struct irq_domain *sirq_domain;
static unsigned int parents[3];

/* Each pending bit is write-one-to-clear, including those of the siblings. */
static void sirq_update(unsigned int line, u32 clear, u32 set)
{
	unsigned long flags;
	unsigned int shift = (2 - line) * 8;
	u32 v;
	raw_spin_lock_irqsave(&sirq_lock, flags);
	v = readl(sirq_ctl) & ~0x010101;
	writel((v & ~(clear << shift)) | (set << shift), sirq_ctl);
	raw_spin_unlock_irqrestore(&sirq_lock, flags);
}
static void sirq_ack(struct irq_data *d) { sirq_update(d->hwirq, 0, BIT(0)); }
static void sirq_mask(struct irq_data *d) { sirq_update(d->hwirq, BIT(5), 0); }
static void sirq_unmask(struct irq_data *d) { sirq_update(d->hwirq, 0, BIT(5)); }
static int sirq_type(struct irq_data *d, unsigned int type)
{
	u32 v;
	switch (type & IRQ_TYPE_SENSE_MASK) {
	case IRQ_TYPE_LEVEL_HIGH: v = 0; break;
	case IRQ_TYPE_LEVEL_LOW: v = 1; break;
	case IRQ_TYPE_EDGE_RISING: v = 2; break;
	case IRQ_TYPE_EDGE_FALLING: v = 3; break;
	default: return -EINVAL;
	}
	sirq_update(d->hwirq, 3U << 6, v << 6);
	return 0;
}
static struct irq_chip sirq_chip = {
	.name = "ats3605-sirq", .irq_ack = sirq_ack, .irq_mask = sirq_mask,
	.irq_unmask = sirq_unmask, .irq_set_type = sirq_type,
};
static int sirq_map(struct irq_domain *domain, unsigned int irq, irq_hw_number_t line)
{
	irq_set_chip_and_handler(irq, &sirq_chip, handle_level_irq);
	set_irq_flags(irq, IRQF_VALID);
	return 0;
}
static const struct irq_domain_ops sirq_ops = {
	.map = sirq_map, .xlate = irq_domain_xlate_twocell,
};
static void sirq_handler(unsigned int irq, struct irq_desc *desc)
{
	struct irq_chip *chip = irq_desc_get_chip(desc);
	unsigned int line = (unsigned int *)irq_get_handler_data(irq) - parents;
	unsigned int child = irq_find_mapping(sirq_domain, line);
	chained_irq_enter(chip, desc);
	if (readl(sirq_ctl) & BIT((2 - line) * 8)) {
		if (child)
			generic_handle_irq(child);
		else
			sirq_update(line, BIT(5), BIT(0));
	}
	chained_irq_exit(chip, desc);
}
static int __init sirq_init(struct device_node *np, struct device_node *parent)
{
	void __iomem *base;
	unsigned int i;
	for (i = 0; i < ARRAY_SIZE(parents); i++) {
		parents[i] = irq_of_parse_and_map(np, i);
		if (!parents[i])
			return -EINVAL;
	}
	base = of_iomap(np, 0);
	if (!base)
		return -ENOMEM;
	sirq_ctl = base + 0x200;
	sirq_domain = irq_domain_add_linear(np, ARRAY_SIZE(parents), &sirq_ops, NULL);
	if (!sirq_domain) {
		iounmap(base);
		return -ENOMEM;
	}
	for (i = 0; i < ARRAY_SIZE(parents); i++) {
		sirq_update(i, BIT(5), BIT(0));
		irq_set_handler_data(parents[i], &parents[i]);
		irq_set_chained_handler(parents[i], sirq_handler);
	}
	return 0;
}
IRQCHIP_DECLARE(ats3605_sirq, "actions,ats3605-sirq", sirq_init);
