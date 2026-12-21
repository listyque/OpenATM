/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Shared DMA engine driver for Actions ATS3605 / ATM7051H ("actions,ats3605-dma").
 * Hardware map verified against stock owl_dma (0xb0220000, 4 physical channels,
 * 16 DRQs, IRQ SPI 15) and the working ATS3605 I2S0 cyclic backend.
 */
#include <linux/bitops.h>
#include <linux/clk.h>
#include <linux/dma-mapping.h>
#include <linux/dmaengine.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_dma.h>
#include <linux/platform_device.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/spinlock.h>

#include "virt-dma.h"

#define XGB_DMA_MAX_PCHANS	4
#define XGB_DMA_DEF_VCHANS	16
#define XGB_DMA_MAX_XFER	0x00ffffffU

/* Global registers relative to 0xb0220000 */
#define XGB_DMA_CTL		0x00
#define XGB_DMA_IRQEN		0x04
#define XGB_DMA_IRQPD		0x08
#define XGB_DMA_PAUSE		0x0c

/* Per-channel registers at base + 0x100 + pchan * 0x30 */
#define XGB_DMA_CH_BASE		0x100
#define XGB_DMA_CH_STRIDE	0x30
#define XGB_DMA_CH_MODE		0x00
#define XGB_DMA_CH_SRC		0x04
#define XGB_DMA_CH_DST		0x08
#define XGB_DMA_CH_CNT		0x0c
#define XGB_DMA_CH_REM		0x10
#define XGB_DMA_CH_START	0x14

/* MODE register fields */
#define XGB_DMA_MODE_MEM2MEM	0x00120012U
#define XGB_DMA_MODE_MEM2DEV	0x00400012U
#define XGB_DMA_MODE_DEV2MEM	0x00120040U
#define XGB_DMA_MODE_BYTE	BIT(30)
#define XGB_DMA_MODE_RELOAD	BIT(31)

#define XGB_DMA_IRQ_BIT(ch)	BIT((ch) * 2)

struct xgb_dma_sg {
	dma_addr_t src;
	dma_addr_t dst;
	u32 len;
};

struct xgb_dma_desc {
	struct virt_dma_desc vd;
	enum dma_transfer_direction dir;
	bool cyclic;
	u32 mode;
	unsigned int nents;
	unsigned int cur_idx;
	struct xgb_dma_sg sg[];
};

struct xgb_dma;

struct xgb_pchan {
	unsigned int id;
	void __iomem *base;
	struct xgb_dma_vchan *vchan;
};

struct xgb_dma_vchan {
	struct virt_dma_chan vc;
	u32 drq;
	struct dma_slave_config cfg;
	struct xgb_pchan *pchan;
	struct xgb_dma_desc *desc;
	bool paused;
};

struct xgb_dma {
	struct dma_device ddev;
	void __iomem *base;
	struct clk *clk;
	int irq;
	u32 nr_pchans;
	u32 nr_vchans;
	spinlock_t lock;
	struct xgb_pchan pchans[XGB_DMA_MAX_PCHANS];
	struct xgb_dma_vchan *vchans;
};

struct xgb_dma_filter_arg {
	struct xgb_dma *dmac;
	u32 drq;
};

static inline struct xgb_dma *to_xgb_dma(struct dma_device *ddev)
{
	return container_of(ddev, struct xgb_dma, ddev);
}

static inline struct xgb_dma_vchan *to_xgb_vchan(struct dma_chan *chan)
{
	return container_of(chan, struct xgb_dma_vchan, vc.chan);
}

static inline struct xgb_dma_desc *to_xgb_desc(struct virt_dma_desc *vd)
{
	return container_of(vd, struct xgb_dma_desc, vd);
}

static void xgb_dma_desc_free(struct virt_dma_desc *vd)
{
	kfree(to_xgb_desc(vd));
}

static struct xgb_pchan *xgb_dma_alloc_pchan(struct xgb_dma *dmac,
					     struct xgb_dma_vchan *vc)
{
	unsigned long flags;
	u32 i;

	spin_lock_irqsave(&dmac->lock, flags);
	for (i = 0; i < dmac->nr_pchans; i++) {
		if (!dmac->pchans[i].vchan) {
			dmac->pchans[i].vchan = vc;
			vc->pchan = &dmac->pchans[i];
			spin_unlock_irqrestore(&dmac->lock, flags);
			return vc->pchan;
		}
	}
	spin_unlock_irqrestore(&dmac->lock, flags);
	return NULL;
}

static void xgb_dma_stop_pchan(struct xgb_dma *dmac, struct xgb_pchan *pc)
{
	unsigned long flags;
	u32 irq_bit = XGB_DMA_IRQ_BIT(pc->id);

	spin_lock_irqsave(&dmac->lock, flags);
	writel(readl(dmac->base + XGB_DMA_IRQEN) & ~irq_bit,
	       dmac->base + XGB_DMA_IRQEN);
	writel(readl(dmac->base + XGB_DMA_PAUSE) & ~BIT(pc->id),
	       dmac->base + XGB_DMA_PAUSE);
	writel(0, pc->base + XGB_DMA_CH_START);
	writel(0, pc->base + XGB_DMA_CH_MODE);
	writel(irq_bit, dmac->base + XGB_DMA_IRQPD);
	spin_unlock_irqrestore(&dmac->lock, flags);
}

static void xgb_dma_free_pchan(struct xgb_dma *dmac, struct xgb_dma_vchan *vc)
{
	struct xgb_pchan *pc = vc->pchan;
	unsigned long flags;

	if (!pc)
		return;
	xgb_dma_stop_pchan(dmac, pc);
	spin_lock_irqsave(&dmac->lock, flags);
	pc->vchan = NULL;
	vc->pchan = NULL;
	vc->paused = false;
	spin_unlock_irqrestore(&dmac->lock, flags);
}

static void xgb_dma_program_sg(struct xgb_pchan *pc, const struct xgb_dma_sg *sg)
{
	writel(sg->src, pc->base + XGB_DMA_CH_SRC);
	writel(sg->dst, pc->base + XGB_DMA_CH_DST);
	writel(sg->len, pc->base + XGB_DMA_CH_CNT);
}

static void xgb_dma_start_desc(struct xgb_dma_vchan *vc)
{
	struct xgb_dma *dmac = to_xgb_dma(vc->vc.chan.device);
	struct virt_dma_desc *vd = vchan_next_desc(&vc->vc);
	struct xgb_dma_desc *desc;
	struct xgb_pchan *pc;
	unsigned long flags;
	u32 irq_bit;

	if (!vd) {
		vc->desc = NULL;
		xgb_dma_free_pchan(dmac, vc);
		return;
	}

	pc = vc->pchan;
	if (!pc) {
		pc = xgb_dma_alloc_pchan(dmac, vc);
		if (!pc)
			return;
	}

	list_del(&vd->node);
	desc = to_xgb_desc(vd);
	desc->cur_idx = 0;
	vc->desc = desc;

	irq_bit = XGB_DMA_IRQ_BIT(pc->id);
	writel(desc->mode, pc->base + XGB_DMA_CH_MODE);
	xgb_dma_program_sg(pc, &desc->sg[0]);

	spin_lock_irqsave(&dmac->lock, flags);
	writel(irq_bit, dmac->base + XGB_DMA_IRQPD);
	writel(readl(dmac->base + XGB_DMA_IRQEN) | irq_bit,
	       dmac->base + XGB_DMA_IRQEN);
	spin_unlock_irqrestore(&dmac->lock, flags);

	writel(1, pc->base + XGB_DMA_CH_START);

	/* Preload the second descriptor while CH_START runs in reload mode. */
	if (desc->nents > 1)
		xgb_dma_program_sg(pc, &desc->sg[1]);
}

static void xgb_dma_kick_waiting(struct xgb_dma *dmac)
{
	unsigned long flags;
	u32 i;

	for (i = 0; i < dmac->nr_vchans; i++) {
		struct xgb_dma_vchan *vc = &dmac->vchans[i];

		spin_lock_irqsave(&vc->vc.lock, flags);
		if (!vc->desc && !list_empty(&vc->vc.desc_issued))
			xgb_dma_start_desc(vc);
		spin_unlock_irqrestore(&vc->vc.lock, flags);
	}
}

static irqreturn_t xgb_dma_irq(int irq, void *data)
{
	struct xgb_dma *dmac = data;
	unsigned long flags;
	u32 pending, en, mask;
	u32 i;

	spin_lock_irqsave(&dmac->lock, flags);
	pending = readl(dmac->base + XGB_DMA_IRQPD);
	en = readl(dmac->base + XGB_DMA_IRQEN);
	mask = pending & en;
	if (mask)
		writel(mask, dmac->base + XGB_DMA_IRQPD);
	spin_unlock_irqrestore(&dmac->lock, flags);

	if (!mask)
		return IRQ_NONE;

	for (i = 0; i < dmac->nr_pchans; i++) {
		struct xgb_pchan *pc = &dmac->pchans[i];
		struct xgb_dma_vchan *vc;
		struct xgb_dma_desc *desc;

		if (!(mask & XGB_DMA_IRQ_BIT(i)))
			continue;

		spin_lock_irqsave(&dmac->lock, flags);
		vc = pc->vchan;
		spin_unlock_irqrestore(&dmac->lock, flags);
		if (!vc)
			continue;

		spin_lock_irqsave(&vc->vc.lock, flags);
		desc = vc->desc;
		if (!desc) {
			spin_unlock_irqrestore(&vc->vc.lock, flags);
			continue;
		}

		if (desc->cyclic) {
			unsigned int next_preload;

			desc->cur_idx = (desc->cur_idx + 1) % desc->nents;
			next_preload = (desc->cur_idx + 1) % desc->nents;
			xgb_dma_program_sg(pc, &desc->sg[next_preload]);
			vchan_cyclic_callback(&desc->vd);
		} else {
			desc->cur_idx++;
			if (desc->cur_idx < desc->nents) {
				unsigned int next_preload = desc->cur_idx + 1;

				if (desc->nents == 1 || !(desc->mode & XGB_DMA_MODE_RELOAD)) {
					writel(desc->mode, pc->base + XGB_DMA_CH_MODE);
					xgb_dma_program_sg(pc, &desc->sg[desc->cur_idx]);
					writel(1, pc->base + XGB_DMA_CH_START);
				} else if (next_preload < desc->nents) {
					xgb_dma_program_sg(pc, &desc->sg[next_preload]);
				}
			} else {
				vc->desc = NULL;
				vchan_cookie_complete(&desc->vd);
				xgb_dma_start_desc(vc);
			}
		}
		spin_unlock_irqrestore(&vc->vc.lock, flags);
	}

	xgb_dma_kick_waiting(dmac);
	return IRQ_HANDLED;
}

static u32 xgb_dma_build_mode(struct xgb_dma_vchan *vc,
			      enum dma_transfer_direction dir, bool reload)
{
	u32 mode;

	if (dir == DMA_MEM_TO_DEV) {
		mode = XGB_DMA_MODE_MEM2DEV | ((vc->drq & 0x1fU) << 16);
		if (vc->cfg.dst_addr_width == DMA_SLAVE_BUSWIDTH_1_BYTE)
			mode |= XGB_DMA_MODE_BYTE;
	} else if (dir == DMA_DEV_TO_MEM) {
		mode = XGB_DMA_MODE_DEV2MEM | (vc->drq & 0x1fU);
		if (vc->cfg.src_addr_width == DMA_SLAVE_BUSWIDTH_1_BYTE)
			mode |= XGB_DMA_MODE_BYTE;
	} else {
		mode = XGB_DMA_MODE_MEM2MEM;
	}
	if (reload)
		mode |= XGB_DMA_MODE_RELOAD;
	return mode;
}

static int xgb_dma_alloc_chan_resources(struct dma_chan *chan)
{
	return 0;
}

static void xgb_dma_free_chan_resources(struct dma_chan *chan)
{
	struct xgb_dma_vchan *vc = to_xgb_vchan(chan);
	struct xgb_dma *dmac = to_xgb_dma(chan->device);

	xgb_dma_free_pchan(dmac, vc);
	vchan_free_chan_resources(&vc->vc);
}

static struct dma_async_tx_descriptor *xgb_dma_prep_memcpy(
	struct dma_chan *chan, dma_addr_t dst, dma_addr_t src,
	size_t len, unsigned long flags)
{
	struct xgb_dma_vchan *vc = to_xgb_vchan(chan);
	struct xgb_dma_desc *desc;

	if (!len || len > XGB_DMA_MAX_XFER)
		return NULL;
	desc = kzalloc(sizeof(*desc) + sizeof(desc->sg[0]), GFP_NOWAIT);
	if (!desc)
		return NULL;

	desc->dir = DMA_MEM_TO_MEM;
	desc->mode = XGB_DMA_MODE_MEM2MEM;
	desc->nents = 1;
	desc->sg[0].src = src;
	desc->sg[0].dst = dst;
	desc->sg[0].len = len;
	return vchan_tx_prep(&vc->vc, &desc->vd, flags);
}

static struct dma_async_tx_descriptor *xgb_dma_prep_slave_sg(
	struct dma_chan *chan, struct scatterlist *sgl, unsigned int sg_len,
	enum dma_transfer_direction dir, unsigned long flags, void *context)
{
	struct xgb_dma_vchan *vc = to_xgb_vchan(chan);
	struct xgb_dma_desc *desc;
	struct scatterlist *sg;
	unsigned int i;

	if (!sgl || !sg_len || !is_slave_direction(dir))
		return NULL;

	desc = kzalloc(sizeof(*desc) + sg_len * sizeof(desc->sg[0]), GFP_NOWAIT);
	if (!desc)
		return NULL;

	desc->dir = dir;
	desc->mode = xgb_dma_build_mode(vc, dir, sg_len > 1);
	desc->nents = sg_len;

	for_each_sg(sgl, sg, sg_len, i) {
		dma_addr_t buf = sg_dma_address(sg);
		u32 len = sg_dma_len(sg);

		if (!len || len > XGB_DMA_MAX_XFER) {
			kfree(desc);
			return NULL;
		}
		if (dir == DMA_MEM_TO_DEV) {
			desc->sg[i].src = buf;
			desc->sg[i].dst = vc->cfg.dst_addr;
		} else {
			desc->sg[i].src = vc->cfg.src_addr;
			desc->sg[i].dst = buf;
		}
		desc->sg[i].len = len;
	}
	return vchan_tx_prep(&vc->vc, &desc->vd, flags);
}

static struct dma_async_tx_descriptor *xgb_dma_prep_cyclic(
	struct dma_chan *chan, dma_addr_t buf_addr, size_t buf_len,
	size_t period_len, enum dma_transfer_direction dir,
	unsigned long flags, void *context)
{
	struct xgb_dma_vchan *vc = to_xgb_vchan(chan);
	struct xgb_dma_desc *desc;
	unsigned int periods, i;

	if (!buf_len || !period_len || buf_len % period_len ||
	    period_len > XGB_DMA_MAX_XFER || !is_slave_direction(dir))
		return NULL;

	periods = buf_len / period_len;
	desc = kzalloc(sizeof(*desc) + periods * sizeof(desc->sg[0]), GFP_NOWAIT);
	if (!desc)
		return NULL;

	desc->dir = dir;
	desc->cyclic = true;
	desc->mode = xgb_dma_build_mode(vc, dir, true);
	desc->nents = periods;

	for (i = 0; i < periods; i++) {
		dma_addr_t addr = buf_addr + i * period_len;

		if (dir == DMA_MEM_TO_DEV) {
			desc->sg[i].src = addr;
			desc->sg[i].dst = vc->cfg.dst_addr;
		} else {
			desc->sg[i].src = vc->cfg.src_addr;
			desc->sg[i].dst = addr;
		}
		desc->sg[i].len = period_len;
	}
	return vchan_tx_prep(&vc->vc, &desc->vd, flags);
}

static int xgb_dma_control(struct dma_chan *chan, enum dma_ctrl_cmd cmd,
			   unsigned long arg)
{
	struct xgb_dma_vchan *vc = to_xgb_vchan(chan);
	struct xgb_dma *dmac = to_xgb_dma(chan->device);
	struct dma_slave_config *cfg;
	unsigned long flags, dflags;
	LIST_HEAD(head);

	switch (cmd) {
	case DMA_SLAVE_CONFIG:
		cfg = (struct dma_slave_config *)arg;
		if (!cfg)
			return -EINVAL;
		spin_lock_irqsave(&vc->vc.lock, flags);
		vc->cfg = *cfg;
		spin_unlock_irqrestore(&vc->vc.lock, flags);
		return 0;

	case DMA_TERMINATE_ALL:
		spin_lock_irqsave(&vc->vc.lock, flags);
		xgb_dma_free_pchan(dmac, vc);
		if (vc->desc) {
			list_add_tail(&vc->desc->vd.node, &head);
			vc->desc = NULL;
		}
		vchan_get_all_descriptors(&vc->vc, &head);
		spin_unlock_irqrestore(&vc->vc.lock, flags);
		vchan_dma_desc_free_list(&vc->vc, &head);
		xgb_dma_kick_waiting(dmac);
		return 0;

	case DMA_PAUSE:
		spin_lock_irqsave(&vc->vc.lock, flags);
		if (vc->pchan) {
			spin_lock_irqsave(&dmac->lock, dflags);
			writel(readl(dmac->base + XGB_DMA_PAUSE) | BIT(vc->pchan->id),
			       dmac->base + XGB_DMA_PAUSE);
			spin_unlock_irqrestore(&dmac->lock, dflags);
		}
		vc->paused = true;
		spin_unlock_irqrestore(&vc->vc.lock, flags);
		return 0;

	case DMA_RESUME:
		spin_lock_irqsave(&vc->vc.lock, flags);
		if (vc->pchan) {
			spin_lock_irqsave(&dmac->lock, dflags);
			writel(readl(dmac->base + XGB_DMA_PAUSE) & ~BIT(vc->pchan->id),
			       dmac->base + XGB_DMA_PAUSE);
			spin_unlock_irqrestore(&dmac->lock, dflags);
		}
		vc->paused = false;
		spin_unlock_irqrestore(&vc->vc.lock, flags);
		return 0;

	default:
		return -ENXIO;
	}
}

static size_t xgb_dma_desc_residue(struct xgb_dma_vchan *vc,
				   struct xgb_dma_desc *desc, bool active)
{
	size_t bytes = 0;
	unsigned int i;

	if (!desc)
		return 0;
	if (!active) {
		for (i = 0; i < desc->nents; i++)
			bytes += desc->sg[i].len;
		return bytes;
	}

	if (desc->cur_idx < desc->nents) {
		bytes = vc->pchan ? readl(vc->pchan->base + XGB_DMA_CH_REM) :
				    desc->sg[desc->cur_idx].len;
		for (i = desc->cur_idx + 1; i < desc->nents; i++)
			bytes += desc->sg[i].len;
	}
	return bytes;
}

static enum dma_status xgb_dma_tx_status(struct dma_chan *chan,
					 dma_cookie_t cookie,
					 struct dma_tx_state *txstate)
{
	struct xgb_dma_vchan *vc = to_xgb_vchan(chan);
	struct virt_dma_desc *vd;
	enum dma_status ret;
	unsigned long flags;
	size_t bytes = 0;

	ret = dma_cookie_status(chan, cookie, txstate);
	if (ret == DMA_SUCCESS || !txstate)
		return ret;

	spin_lock_irqsave(&vc->vc.lock, flags);
	vd = vchan_find_desc(&vc->vc, cookie);
	if (vd) {
		bytes = xgb_dma_desc_residue(vc, to_xgb_desc(vd), false);
	} else if (vc->desc && vc->desc->vd.tx.cookie == cookie) {
		bytes = xgb_dma_desc_residue(vc, vc->desc, true);
		if (vc->paused)
			ret = DMA_PAUSED;
	}
	spin_unlock_irqrestore(&vc->vc.lock, flags);
	dma_set_residue(txstate, bytes);
	return ret;
}

static void xgb_dma_issue_pending(struct dma_chan *chan)
{
	struct xgb_dma_vchan *vc = to_xgb_vchan(chan);
	unsigned long flags;

	spin_lock_irqsave(&vc->vc.lock, flags);
	if (vchan_issue_pending(&vc->vc) && !vc->desc)
		xgb_dma_start_desc(vc);
	spin_unlock_irqrestore(&vc->vc.lock, flags);
}

static bool xgb_dma_of_filter(struct dma_chan *chan, void *param)
{
	struct xgb_dma_filter_arg *arg = param;

	if (chan->device != &arg->dmac->ddev)
		return false;
	return to_xgb_vchan(chan)->drq == arg->drq;
}

static struct dma_chan *xgb_dma_of_xlate(struct of_phandle_args *dma_spec,
					 struct of_dma *ofdma)
{
	struct xgb_dma *dmac = ofdma->of_dma_data;
	struct xgb_dma_filter_arg arg;
	dma_cap_mask_t cap;

	if (!dmac || dma_spec->args_count != 1)
		return NULL;
	if (dma_spec->args[0] >= dmac->nr_vchans)
		return NULL;

	dma_cap_zero(cap);
	dma_cap_set(DMA_SLAVE, cap);
	arg.dmac = dmac;
	arg.drq = dma_spec->args[0];
	return dma_request_channel(cap, xgb_dma_of_filter, &arg);
}

static int xgb_dma_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct resource *res;
	struct xgb_dma *dmac;
	u32 i;
	int rc;

	dmac = devm_kzalloc(dev, sizeof(*dmac), GFP_KERNEL);
	if (!dmac)
		return -ENOMEM;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	dmac->base = devm_ioremap_resource(dev, res);
	if (IS_ERR(dmac->base))
		return PTR_ERR(dmac->base);

	dmac->irq = platform_get_irq(pdev, 0);
	if (dmac->irq < 0)
		return dmac->irq;

	dmac->clk = devm_clk_get(dev, NULL);
	if (IS_ERR(dmac->clk))
		return PTR_ERR(dmac->clk);

	dmac->nr_pchans = XGB_DMA_MAX_PCHANS;
	dmac->nr_vchans = XGB_DMA_DEF_VCHANS;
	if (np) {
		of_property_read_u32(np, "dma-channels", &dmac->nr_pchans);
		of_property_read_u32(np, "dma-requests", &dmac->nr_vchans);
	}
	if (!dmac->nr_pchans || dmac->nr_pchans > XGB_DMA_MAX_PCHANS)
		dmac->nr_pchans = XGB_DMA_MAX_PCHANS;
	if (!dmac->nr_vchans)
		dmac->nr_vchans = XGB_DMA_DEF_VCHANS;

	dmac->vchans = devm_kzalloc(dev, dmac->nr_vchans * sizeof(*dmac->vchans),
				    GFP_KERNEL);
	if (!dmac->vchans)
		return -ENOMEM;

	rc = clk_prepare_enable(dmac->clk);
	if (rc)
		return rc;

	spin_lock_init(&dmac->lock);
	INIT_LIST_HEAD(&dmac->ddev.channels);

	writel(0, dmac->base + XGB_DMA_IRQEN);
	writel(0, dmac->base + XGB_DMA_PAUSE);
	writel(0xffffffffU, dmac->base + XGB_DMA_IRQPD);

	for (i = 0; i < dmac->nr_pchans; i++) {
		dmac->pchans[i].id = i;
		dmac->pchans[i].base = dmac->base + XGB_DMA_CH_BASE +
				       i * XGB_DMA_CH_STRIDE;
	}
	for (i = 0; i < dmac->nr_vchans; i++) {
		dmac->vchans[i].drq = i;
		dmac->vchans[i].vc.desc_free = xgb_dma_desc_free;
		vchan_init(&dmac->vchans[i].vc, &dmac->ddev);
	}

	dma_cap_set(DMA_MEMCPY, dmac->ddev.cap_mask);
	dma_cap_set(DMA_SLAVE, dmac->ddev.cap_mask);
	dma_cap_set(DMA_CYCLIC, dmac->ddev.cap_mask);
	dmac->ddev.dev = dev;
	dmac->ddev.chancnt = dmac->nr_vchans;
	dmac->ddev.device_alloc_chan_resources = xgb_dma_alloc_chan_resources;
	dmac->ddev.device_free_chan_resources = xgb_dma_free_chan_resources;
	dmac->ddev.device_prep_dma_memcpy = xgb_dma_prep_memcpy;
	dmac->ddev.device_prep_slave_sg = xgb_dma_prep_slave_sg;
	dmac->ddev.device_prep_dma_cyclic = xgb_dma_prep_cyclic;
	dmac->ddev.device_control = xgb_dma_control;
	dmac->ddev.device_tx_status = xgb_dma_tx_status;
	dmac->ddev.device_issue_pending = xgb_dma_issue_pending;

	rc = devm_request_irq(dev, dmac->irq, xgb_dma_irq, 0,
			      "xgb35-dma", dmac);
	if (rc)
		goto err_clk;

	rc = dma_async_device_register(&dmac->ddev);
	if (rc)
		goto err_clk;

	if (np) {
		rc = of_dma_controller_register(np, xgb_dma_of_xlate, dmac);
		if (rc)
			goto err_dma;
	}

	platform_set_drvdata(pdev, dmac);
	dev_info(dev, "ATS3605 DMA: %u pchans, %u DRQs\n",
		 dmac->nr_pchans, dmac->nr_vchans);
	return 0;

err_dma:
	dma_async_device_unregister(&dmac->ddev);
err_clk:
	clk_disable_unprepare(dmac->clk);
	return rc;
}

static int xgb_dma_remove(struct platform_device *pdev)
{
	struct xgb_dma *dmac = platform_get_drvdata(pdev);
	u32 i;

	if (pdev->dev.of_node)
		of_dma_controller_free(pdev->dev.of_node);
	dma_async_device_unregister(&dmac->ddev);
	for (i = 0; i < dmac->nr_pchans; i++)
		xgb_dma_stop_pchan(dmac, &dmac->pchans[i]);
	devm_free_irq(&pdev->dev, dmac->irq, dmac);
	clk_disable_unprepare(dmac->clk);
	return 0;
}

static const struct of_device_id xgb_dma_of_match[] = {
	{ .compatible = "actions,ats3605-dma" },
	{ }
};
MODULE_DEVICE_TABLE(of, xgb_dma_of_match);

static struct platform_driver xgb_dma_driver = {
	.probe = xgb_dma_probe,
	.remove = xgb_dma_remove,
	.driver = {
		.name = "xgb35-dma",
		.owner = THIS_MODULE,
		.of_match_table = xgb_dma_of_match,
	},
};

static int __init xgb_dma_init(void)
{
	return platform_driver_register(&xgb_dma_driver);
}
subsys_initcall(xgb_dma_init);

static void __exit xgb_dma_exit(void)
{
	platform_driver_unregister(&xgb_dma_driver);
}
module_exit(xgb_dma_exit);

MODULE_DESCRIPTION("Shared DMA engine driver for Actions ATS3605 / XGB35");
MODULE_LICENSE("GPL");
