/* XGB35 / Actions ATS3605 DDR write completion, Linux 3.10.52. GPL-2.0 */
#include <linux/bitops.h>
#include <linux/export.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/spinlock.h>

/* owl_map_io maps PFN 0x80000 as Device. The firmware uses offset 0x400. */
#define LEOPARD_SYNC_PHYS 0x80000400
#define LEOPARD_SYNC_SLOTS 16

static u32 __iomem *sync_slots;
static unsigned long used_slots;
static DEFINE_SPINLOCK(slot_lock);

static int __init leopard_ddr_sync_init(void)
{
	if (!of_machine_is_compatible("actions,ats3605"))
		return 0;
	sync_slots = ioremap(LEOPARD_SYNC_PHYS, LEOPARD_SYNC_SLOTS * sizeof(u32));
	return sync_slots ? 0 : -ENOMEM;
}
arch_initcall(leopard_ddr_sync_init);

void __iomem *leopard_request_dma_sync_addr(void)
{
	unsigned long flags, slot;
	u32 __iomem *addr = NULL;

	if (!sync_slots)
		return NULL;
	spin_lock_irqsave(&slot_lock, flags);
	slot = find_first_zero_bit(&used_slots, LEOPARD_SYNC_SLOTS);
	if (slot < LEOPARD_SYNC_SLOTS) {
		__set_bit(slot, &used_slots);
		addr = sync_slots + slot;
	}
	spin_unlock_irqrestore(&slot_lock, flags);
	return addr;
}
EXPORT_SYMBOL(leopard_request_dma_sync_addr);

static bool valid_slot(void __iomem *addr)
{
	unsigned long offset = (unsigned long)addr - (unsigned long)sync_slots;

	return sync_slots && offset < LEOPARD_SYNC_SLOTS * sizeof(u32) &&
		IS_ALIGNED(offset, sizeof(u32));
}

int leopard_free_dma_sync_addr(void __iomem *addr)
{
	unsigned long flags;

	if (!valid_slot(addr))
		return -1;
	spin_lock_irqsave(&slot_lock, flags);
	__clear_bit((u32 __iomem *)addr - sync_slots, &used_slots);
	spin_unlock_irqrestore(&slot_lock, flags);
	return 0;
}
EXPORT_SYMBOL(leopard_free_dma_sync_addr);

int leopard_dma_sync_ddr(void __iomem *addr)
{
	if (!valid_slot(addr))
		return -1;
	__raw_writel(1, addr);
	__raw_writel(2, addr);
	__raw_writel(3, addr);
	__raw_writel(4, addr);
	__raw_writel(5, addr);
	__raw_writel(0x5a5a, addr);
	while (__raw_readl(addr) != 0x5a5a)
		cpu_relax();
	return 0;
}
EXPORT_SYMBOL(leopard_dma_sync_ddr);
