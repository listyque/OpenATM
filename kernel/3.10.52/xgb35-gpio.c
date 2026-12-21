/* GPL-2.0-or-later. ATS3605 GPIO banks share the same MMIO window and SPI. */
#include <linux/gpio.h>
#include <linux/io.h>
#include <linux/interrupt.h>
#include <linux/irqdomain.h>
#include <linux/irqchip/chained_irq.h>
#include <asm/mach/irq.h>
#include <linux/module.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>

struct xgb_gpio {
	struct gpio_chip chip;
	void __iomem *regs;
	void __iomem *pending;
	void __iomem *ctl;
	struct irq_domain *domain;
	unsigned int id;
	spinlock_t lock;
};

/* All four banks feed the same GIC SPI. GPIOCTL has one trigger type
 * per bank and four write-one-to-clear bank pending bits. */
static struct xgb_gpio *irq_banks[4];
static DEFINE_RAW_SPINLOCK(irq_lock);
static unsigned int parent_irq;

static void ctl_update(struct xgb_gpio *b, u32 clear, u32 set)
{
	u32 v = readl(b->ctl) & ~0x1111U;
	writel((v & ~clear) | set, b->ctl);
}

static void gpio_irq_mask(struct irq_data *d)
{
	struct xgb_gpio *b = irq_data_get_irq_chip_data(d);
	unsigned long flags;
	u32 mask;
	raw_spin_lock_irqsave(&irq_lock, flags);
	mask = readl(b->pending + 4) & ~BIT(d->hwirq);
	writel(mask, b->pending + 4);
	if (!mask)
		ctl_update(b, BIT(4 * b->id + 1), 0);
	raw_spin_unlock_irqrestore(&irq_lock, flags);
}

static void gpio_irq_unmask(struct irq_data *d)
{
	struct xgb_gpio *b = irq_data_get_irq_chip_data(d);
	unsigned long flags;
	raw_spin_lock_irqsave(&irq_lock, flags);
	ctl_update(b, 0, BIT(4 * b->id + 1) | BIT(20 + b->id));
	writel(readl(b->pending + 4) | BIT(d->hwirq), b->pending + 4);
	raw_spin_unlock_irqrestore(&irq_lock, flags);
}

static void gpio_irq_ack(struct irq_data *d)
{
	struct xgb_gpio *b = irq_data_get_irq_chip_data(d);
	unsigned long flags;
	raw_spin_lock_irqsave(&irq_lock, flags);
	writel(BIT(d->hwirq), b->pending);
	ctl_update(b, 0, BIT(4 * b->id));
	raw_spin_unlock_irqrestore(&irq_lock, flags);
}

static int gpio_irq_type(struct irq_data *d, unsigned int type)
{
	struct xgb_gpio *b = irq_data_get_irq_chip_data(d);
	unsigned int shift = 4 * b->id + 2, code;
	unsigned long flags;
	switch (type & IRQ_TYPE_SENSE_MASK) {
	case IRQ_TYPE_LEVEL_HIGH: code = 0; break;
	case IRQ_TYPE_LEVEL_LOW: code = 1; break;
	case IRQ_TYPE_EDGE_RISING: code = 2; break;
	case IRQ_TYPE_EDGE_FALLING: code = 3; break;
	default: return -EINVAL;
	}
	raw_spin_lock_irqsave(&irq_lock, flags);
	if ((readl(b->pending + 4) & ~BIT(d->hwirq)) &&
	    ((readl(b->ctl) >> shift) & 3) != code) {
		raw_spin_unlock_irqrestore(&irq_lock, flags);
		return -EBUSY;
	}
	ctl_update(b, 3U << shift, code << shift);
	raw_spin_unlock_irqrestore(&irq_lock, flags);
	__irq_set_handler_locked(d->irq, code >= 2 ? handle_edge_irq : handle_level_irq);
	return 0;
}

static struct irq_chip bank_irq_chip = {
	.name = "ats3605-gpio", .irq_mask = gpio_irq_mask, .irq_unmask = gpio_irq_unmask,
	.irq_ack = gpio_irq_ack, .irq_set_type = gpio_irq_type,
};

static int gpio_irq_map(struct irq_domain *domain, unsigned int irq, irq_hw_number_t line)
{
	irq_set_chip_data(irq, domain->host_data);
	irq_set_chip_and_handler(irq, &bank_irq_chip, handle_level_irq);
	set_irq_flags(irq, IRQF_VALID);
	return 0;
}

static const struct irq_domain_ops gpio_irq_ops = {
	.map = gpio_irq_map, .xlate = irq_domain_xlate_twocell,
};

static int gpio_to_line_irq(struct gpio_chip *chip, unsigned int line)
{
	struct xgb_gpio *b = container_of(chip, struct xgb_gpio, chip);
	unsigned int irq = irq_create_mapping(b->domain, line);
	return irq ? irq : -ENXIO;
}

static void gpio_irq_handler(unsigned int irq, struct irq_desc *desc)
{
	struct irq_chip *chip = irq_desc_get_chip(desc);
	unsigned int i;
	chained_irq_enter(chip, desc);
	for (i = 0; i < ARRAY_SIZE(irq_banks); ++i) {
		struct xgb_gpio *b = irq_banks[i];
		u32 pending;
		if (!b || !(readl(b->ctl) & BIT(4 * i)))
			continue;
		pending = readl(b->pending) & readl(b->pending + 4);
		while (pending) {
			unsigned int line = __ffs(pending);
			unsigned int child = irq_find_mapping(b->domain, line);
			if (child)
				generic_handle_irq(child);
			pending &= pending - 1;
		}
	}
	chained_irq_exit(chip, desc);
}

static struct xgb_gpio *to_bank(struct gpio_chip *chip)
{
	return container_of(chip, struct xgb_gpio, chip);
}

static void gpio_update_bit(void __iomem *reg, unsigned int line, int set)
{
	u32 v = readl(reg);
	writel(set ? v | BIT(line) : v & ~BIT(line), reg);
}

static int gpio_read_pin(struct gpio_chip *chip, unsigned int line)
{
	return !!(readl(to_bank(chip)->regs + 8) & BIT(line));
}

static void gpio_write_pin(struct gpio_chip *chip, unsigned int line, int value)
{
	struct xgb_gpio *bank = to_bank(chip);
	unsigned long flags;

	spin_lock_irqsave(&bank->lock, flags);
	gpio_update_bit(bank->regs + 8, line, value);
	spin_unlock_irqrestore(&bank->lock, flags);
}

static int gpio_input(struct gpio_chip *chip, unsigned int line)
{
	struct xgb_gpio *bank = to_bank(chip);
	unsigned long flags;

	spin_lock_irqsave(&bank->lock, flags);
	gpio_update_bit(bank->regs, line, 0);
	gpio_update_bit(bank->regs + 4, line, 1);
	spin_unlock_irqrestore(&bank->lock, flags);
	return 0;
}

static int gpio_output(struct gpio_chip *chip, unsigned int line, int value)
{
	struct xgb_gpio *bank = to_bank(chip);
	unsigned long flags;

	spin_lock_irqsave(&bank->lock, flags);
	gpio_update_bit(bank->regs + 4, line, 0);
	/* Set the output latch before exposing the new level on the pad. */
	gpio_update_bit(bank->regs + 8, line, value);
	gpio_update_bit(bank->regs, line, 1);
	spin_unlock_irqrestore(&bank->lock, flags);
	return 0;
}

static int __init gpio_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct resource *res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	struct xgb_gpio *bank;
	int id = of_alias_get_id(dev->of_node, "gpio");
	void __iomem *base;
	int irq = platform_get_irq(pdev, 0), ret;

	if (id < 0 || id >= 4 || !res || resource_size(res) < 12*(id+1))
		return -EINVAL;
	bank = devm_kzalloc(dev, sizeof(*bank), GFP_KERNEL);
	if (!bank)
		return -ENOMEM;
	base = devm_ioremap(dev, res->start, resource_size(res));
	if (!base)
		return -ENOMEM;
	bank->regs = base + 12 * id;
	spin_lock_init(&bank->lock);
	bank->chip.dev = dev;
	bank->chip.owner = THIS_MODULE;
	bank->chip.label = dev_name(dev);
	bank->chip.base = id * 32;
	bank->chip.ngpio = id == 3 ? 12 : 32;
	bank->chip.direction_input = gpio_input;
	bank->chip.direction_output = gpio_output;
	bank->chip.get = gpio_read_pin;
	bank->chip.set = gpio_write_pin;
	bank->chip.of_node = dev->of_node;
	if (irq > 0) {
		if (resource_size(res) < 0x210 + 8 * id || (parent_irq && irq != parent_irq))
			return -EINVAL;
		bank->id = id;
		bank->ctl = base + 0x204;
		bank->pending = base + 0x208 + 8 * id;
		bank->domain = irq_domain_add_linear(dev->of_node, bank->chip.ngpio,
						    &gpio_irq_ops, bank);
		if (!bank->domain)
			return -ENOMEM;
		bank->chip.to_irq = gpio_to_line_irq;
	}
	ret = gpiochip_add(&bank->chip);
	if (ret && bank->domain)
		irq_domain_remove(bank->domain);
	if (!ret && bank->domain) {
		writel(0, bank->pending + 4);
		irq_banks[id] = bank;
		if (!parent_irq) {
			parent_irq = irq;
			irq_set_chained_handler(irq, gpio_irq_handler);
		}
	}
	return ret;
}

static const struct of_device_id gpio_match[] = {
	{ .compatible = "actions,ats3605-gpio" }, {}
};
static struct platform_driver gpio_driver = {
	.driver = { .name = "ats3605-gpio", .of_match_table = gpio_match,
		    .suppress_bind_attrs = true },
};
static int __init xgb35_gpio_init(void)
{
	return platform_driver_probe(&gpio_driver, gpio_probe);
}
arch_initcall_sync(xgb35_gpio_init);
