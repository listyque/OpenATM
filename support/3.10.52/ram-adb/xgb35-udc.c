/* GPL-2.0. ATS3605 USB0 device mode. Use the
 * controller's TX DMA for full bulk IN packets and PIO for control and OUT.
 * Bulk OUT keeps every FIFO bank armed and drains all full banks per pass.
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/clk.h>
#include <linux/reset.h>
#include <linux/io.h>
#include <linux/err.h>
#include <linux/of_address.h>
#include <linux/slab.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/ktime.h>
#include <linux/dma-mapping.h>
#include <linux/usb/gadget.h>
#include <asm/unaligned.h>

#define INIRQ 0x188
#define OUTIRQ 0x18a
#define USBIRQ 0x18c
#define SETUPDATA 0x180
#define EP0CS 2
#define USBCS 0x1a3
#define EPRESET 0x1a2
#define FIFOSEL 0x1a8
#define FIFO1 0x84
#define IN1CS 0x0f
#define OUT1CS 0x0b
#define OUT1BC 0x08
#define EPCS_BUSY BIT(1)
#define IN_BANKS 4
/* ATS3605 USB0 has its own TX DMA channel, separate from the SoC DMAC. */
#define TXDMA_IRQ 0x40e
#define TXDMA_ADDR 0x450
#define TXDMA_MODE 0x454
#define TXDMA_CMD 0x455
#define TXDMA_COUNT 0x458
#define TXDMA_REMAIN 0x45c
#define TXDMA_SIZE (64 * 1024)
#define DMA_UNASSIGNED (~(dma_addr_t)0)
#define HSNAK BIT(1)

struct endpoint {
	struct usb_ep ep;
	struct list_head queue;
	u8 addr;
	bool armed, last;
};
static struct endpoint endpoints[3];
static struct usb_gadget gadget;
static struct usb_gadget_driver *driver;
static void __iomem *regs;
static DEFINE_SPINLOCK(lock);
static struct task_struct *poller;
static bool fast_bulk = true;
module_param(fast_bulk, bool, 0644);
MODULE_PARM_DESC(fast_bulk, "Poll between ticks during active USB bulk transfers");
/* OUT FIFO 0x200..0x600 holds two 512-byte banks below the IN FIFO at 0x600. */
static unsigned int out_banks = 2;
module_param(out_banks, uint, 0444);
MODULE_PARM_DESC(out_banks, "Bulk OUT FIFO banks (1 or 2)");
static unsigned int poll_us = 25;
module_param(poll_us, uint, 0644);
MODULE_PARM_DESC(poll_us, "High-resolution sleep between polls while bulk is active");
static unsigned int spin_us = 100;
module_param(spin_us, uint, 0644);
MODULE_PARM_DESC(spin_us, "Busy-poll window after CPU work, covering ADB OKAY turnarounds");
static bool use_irq = true;
module_param(use_irq, bool, 0444);
MODULE_PARM_DESC(use_irq, "Service USB0 from its GIC interrupt; the poller remains a 10 ms safety net");
static bool irq_live;
static bool in_service, poll_again;
static unsigned int irq_calls, irq_idle, safety_wakes;
static int udc_irq = -1;
static bool poll_usb_locked(void);
static bool connected, ctrl_in;
static struct device *dma_dev;
static dma_addr_t tx_addr;
static bool tx_mapped;
static unsigned int tx_pending, tx_transfers;
static unsigned int ctrl_len;
static unsigned int resets, disconnects, suspends, setups, in_packets, out_packets;
static bool ext_disconnect, suspended, udc_registered;
static u8 last_req, last_type;

static ssize_t status_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	unsigned long flags;
	int n;
	spin_lock_irqsave(&lock, flags);
	n = scnprintf(buf, PAGE_SIZE, "reset=%u disc=%u susp=%u setup=%u last=%02x/%02x IN=%u OUT=%u tx_dma=%u irq=%d live=%d calls=%u poll=%u\n",
		      resets, disconnects, suspends, setups, last_type, last_req, in_packets, out_packets, tx_transfers,
		      udc_irq, irq_live, irq_calls, safety_wakes);
	spin_unlock_irqrestore(&lock, flags);
	return n;
}
static DEVICE_ATTR(status, 0444, status_show, NULL);
struct pio_request {
	struct usb_request req;
	struct list_head pending;
};
static struct pio_request *pio_req(struct usb_request *r)
{
	return container_of(r, struct pio_request, req);
}
static struct usb_request *first_request(struct endpoint *e)
{
	return &list_first_entry(&e->queue, struct pio_request, pending)->req;
}

static void put8(u16 off, u8 v) { writeb(v, regs + off); }
static u8 get8(u16 off) { return readb(regs + off); }
static struct endpoint *endpoint(struct usb_ep *ep)
{
	return container_of(ep, struct endpoint, ep);
}
static void stop_tx_dma(void)
{
	if (!tx_pending)
		return;
	put8(TXDMA_CMD, (get8(TXDMA_CMD) & ~1) | 0x20);
	get8(TXDMA_CMD); /* Flush the stop before releasing the source mapping. */
	put8(TXDMA_IRQ, 1);
	put8(FIFOSEL, 0x11);
	if (tx_mapped)
		dma_unmap_single(dma_dev, tx_addr, tx_pending, DMA_TO_DEVICE);
	tx_pending = 0;
}
static void reset_bulk(struct endpoint *e)
{
	u8 sel = e->addr & USB_DIR_IN ? 0x11 : 1;
	unsigned int i;
	if (e->addr == 0x81)
		stop_tx_dma();
	put8(EPRESET, sel);
	put8(EPRESET, sel | 0x60);
	e->armed = false;
	e->last = false;
	/* Hand every OUT bank to the SIE; a full bank later clears OUT1CS BUSY. */
	if (e->addr == 1 && e->ep.desc)
		for (i = 0; i < out_banks; i++)
			put8(OUT1CS, 0);
}
static void finish(struct endpoint *e, struct usb_request *r, int rc)
{
	list_del_init(&pio_req(r)->pending);
	r->status = rc;
	spin_unlock(&lock);
	r->complete(&e->ep, r);
	spin_lock(&lock);
}
static void cancel_all(struct endpoint *e)
{
	if (e->addr == 0x81)
		stop_tx_dma();
	e->armed = false;
	while (!list_empty(&e->queue))
		finish(e, first_request(e), -ESHUTDOWN);
}
static int enable(struct usb_ep *ep, const struct usb_endpoint_descriptor *d)
{
	struct endpoint *e = endpoint(ep);
	unsigned long flags;
	unsigned int m = le16_to_cpu(d->wMaxPacketSize);
	bool in = e->addr & USB_DIR_IN;
	if (!e->addr || d->bEndpointAddress != e->addr ||
	    !usb_endpoint_xfer_bulk(d) || !m || m > 512 || !out_banks || out_banks > 2)
		return -EINVAL;
	spin_lock_irqsave(&lock, flags);
	reset_bulk(e);
	/* Byte offsets in private FIFO RAM; bit 31 selects the FIFO window. */
	writel(0x80000000 | (in ? 0x600 : 0x200), regs + (in ? 0x344 : 0x304));
	writew(m, regs + (in ? 0x3e2 : 0x1e2));
	put8(in ? 0x0e : 0x0a, 0x88 | (in ? IN_BANKS - 1 : out_banks - 1));
	put8(in ? INIRQ : OUTIRQ, 2);
	ep->desc = d;
	ep->maxpacket = m;
	if (!in)
		reset_bulk(e); /* arms the OUT banks now that the endpoint is configured */
	spin_unlock_irqrestore(&lock, flags);
	return 0;
}
static int disable(struct usb_ep *ep)
{
	struct endpoint *e = endpoint(ep);
	unsigned long flags;
	if (!e->addr)
		return -EINVAL;
	spin_lock_irqsave(&lock, flags);
	ep->desc = NULL;
	put8(e->addr & USB_DIR_IN ? 0x0e : 0x0a, 0);
	reset_bulk(e);
	cancel_all(e);
	spin_unlock_irqrestore(&lock, flags);
	return 0;
}
static struct usb_request *allocate(struct usb_ep *ep, gfp_t flags)
{
	struct pio_request *p = kzalloc(sizeof(*p), flags);
	if (!p)
		return NULL;
	INIT_LIST_HEAD(&p->pending);
	p->req.dma = DMA_UNASSIGNED;
	return &p->req;
}
static void release_request(struct usb_ep *ep, struct usb_request *r)
{
	kfree(pio_req(r));
}
static int enqueue(struct usb_ep *ep, struct usb_request *r, gfp_t unused)
{
	struct endpoint *e = endpoint(ep);
	unsigned long flags;
	int rc = 0;
	if (!r || !r->complete || (r->length && !r->buf))
		return -EINVAL;
	spin_lock_irqsave(&lock, flags);
	if (!connected || (e->addr && !ep->desc))
		rc = -ESHUTDOWN;
	else if (!list_empty(&pio_req(r)->pending))
		rc = -EBUSY;
	else {
		r->actual = 0;
		r->status = -EINPROGRESS;
		list_add_tail(&pio_req(r)->pending, &e->queue);
		/* Start new requests immediately under &lock rather than bouncing through a thread. */
		if (irq_live) {
			if (in_service)
				poll_again = true;
			else
				poll_usb_locked();
		}
	}
	spin_unlock_irqrestore(&lock, flags);
	return rc;
}
static int dequeue(struct usb_ep *ep, struct usb_request *r)
{
	struct endpoint *e = endpoint(ep);
	struct pio_request *p;
	unsigned long flags;
	int rc = -EINVAL;
	spin_lock_irqsave(&lock, flags);
	list_for_each_entry(p, &e->queue, pending)
		if (&p->req == r) {
			if (e->queue.next == &p->pending && e->addr &&
			    (e->armed || (e->addr == 0x81 && tx_pending)))
				reset_bulk(e);
			finish(e, r, -ECONNRESET);
			rc = 0;
			break;
		}
	spin_unlock_irqrestore(&lock, flags);
	return rc;
}
static int halt(struct usb_ep *ep, int on)
{
	struct endpoint *e = endpoint(ep);
	u16 reg = e->addr & USB_DIR_IN ? 0x0e : 0x0a;
	unsigned long flags;
	spin_lock_irqsave(&lock, flags);
	if (!e->addr)
		put8(EP0CS, on ? 1 : HSNAK);
	else {
		if (!on)
			reset_bulk(e);
		put8(reg, (get8(reg) & ~0x40) | (on ? 0x40 : 0));
	}
	spin_unlock_irqrestore(&lock, flags);
	return 0;
}
static const struct usb_ep_ops ep_ops = {
	.enable = enable, .disable = disable, .alloc_request = allocate,
	.free_request = release_request, .queue = enqueue, .dequeue = dequeue,
	.set_halt = halt,
};

static void fifo_packet(bool in, u8 *buf, unsigned int n)
{
	unsigned int i;
	put8(FIFOSEL, in ? 0x11 : 1);
	if (IS_ALIGNED((unsigned long)buf, 4) && n >= 4) {
		unsigned words = n / 4;
		if (in)
			writesl(regs + FIFO1, buf, words);
		else
			readsl(regs + FIFO1, buf, words);
		buf += words * 4;
		n %= 4;
	}
	while (n >= 4) {
		if (in)
			writel(get_unaligned_le32(buf), regs + FIFO1);
		else
			put_unaligned_le32(readl(regs + FIFO1), buf);
		buf += 4;
		n -= 4;
	}
	for (i = 0; i < n; i++) {
		if (in)
			put8(FIFO1 + i, buf[i]);
		else
			buf[i] = get8(FIFO1 + i);
	}
}
/* On CUSB2, BUSY means that all IN banks are committed. NPAK counts the
 * remaining free banks minus one when BUSY is clear. Several ACKs can
 * coalesce into one IRQ bit, so use FIFO state for the final completion. */
static bool service_bulk_in(struct endpoint *e)
{
	struct usb_request *r;
	unsigned int bank;
	u8 state;

	if (list_empty(&e->queue))
		return false;
	r = first_request(e);
	if (tx_pending) {
		if (get8(TXDMA_CMD) & 1)
			return false;
		if (readl(regs + TXDMA_REMAIN) & 0xffffff) {
			reset_bulk(e);
			finish(e, r, -EIO);
			return true;
		}
		r->actual += tx_pending;
		stop_tx_dma();
		if (r->actual == r->length && !r->zero) {
			finish(e, r, 0);
			return true;
		}
	}
	if (r->length - r->actual >= e->ep.maxpacket) {
		unsigned int n = min_t(unsigned int, r->length - r->actual, TXDMA_SIZE);
		u8 *p = (u8 *)r->buf + r->actual;
		if (get8(IN1CS) & EPCS_BUSY)
			return false;
		n -= n % e->ep.maxpacket;
		tx_mapped = r->dma == DMA_UNASSIGNED;
		if (tx_mapped) {
			if (!virt_addr_valid(p) || object_is_on_stack(p) ||
			    !IS_ALIGNED((unsigned long)p, dma_get_cache_alignment()))
				goto pio;
			tx_addr = dma_map_single(dma_dev, p, n, DMA_TO_DEVICE);
			if (dma_mapping_error(dma_dev, tx_addr))
				goto pio;
		} else {
			tx_addr = r->dma + r->actual;
			if (!IS_ALIGNED(tx_addr, 4))
				goto pio;
		}
		put8(FIFOSEL, 0x31); /* EP1 IN, automatic full-packet commit */
		put8(TXDMA_CMD, (get8(TXDMA_CMD) & ~1) | 0x20);
		writel(tx_addr, regs + TXDMA_ADDR);
		put8(TXDMA_MODE, 2); /* EP1, device to host */
		if (get8(TXDMA_MODE) != 2) {
			if (tx_mapped)
				dma_unmap_single(dma_dev, tx_addr, n, DMA_TO_DEVICE);
			put8(FIFOSEL, 0x11);
			finish(e, r, -EIO);
			return true;
		}
		put8(TXDMA_COUNT, n);
		put8(TXDMA_COUNT + 1, n >> 8);
		put8(TXDMA_COUNT + 2, n >> 16);
		put8(TXDMA_IRQ, 1);
		tx_pending = n;
		tx_transfers++;
		put8(TXDMA_CMD, get8(TXDMA_CMD) | 0x21);
		return true;
	}
pio:
	for (bank = 0; bank < IN_BANKS; bank++) {
		unsigned int n;
		state = get8(IN1CS);
		if (state & EPCS_BUSY)
			return bank != 0;
		n = min_t(unsigned int, r->length - r->actual, e->ep.maxpacket);
		if (n)
			fifo_packet(true, (u8 *)r->buf + r->actual, n);
		writew(n, regs + 12);
		put8(IN1CS, 0);
		r->actual += n;
		if (r->actual == r->length && (n < e->ep.maxpacket || !r->zero)) {
			finish(e, r, 0);
			return true;
		}
	}
	return true;
}
/* All OUT banks stay armed, so a clear BUSY bit always means a full bank. */
static bool service_bulk_out(struct endpoint *e)
{
	bool moved = false;
	unsigned int i;

	for (i = 0; i < 2 * out_banks && e->ep.desc && !list_empty(&e->queue); i++) {
		struct usb_request *r = first_request(e);
		unsigned int n;

		if (get8(OUT1CS) & EPCS_BUSY)
			break;
		n = readw(regs + OUT1BC);
		if (n > e->ep.maxpacket || n > r->length - r->actual) {
			reset_bulk(e);
			finish(e, r, -EOVERFLOW);
			return true;
		}
		fifo_packet(false, (u8 *)r->buf + r->actual, n);
		put8(OUT1CS, 0);
		r->actual += n;
		moved = true;
		if (n < e->ep.maxpacket || r->actual == r->length)
			finish(e, r, 0);
	}
	return moved;
}
static void service_ep(struct endpoint *e, bool ack)
{
	struct usb_request *r;
	bool ctrl = !e->addr, in = ctrl && ctrl_in;
	unsigned int n, i, limit;
	u8 *p;
	if (list_empty(&e->queue))
		return;
	r = first_request(e);
	limit = ctrl ? min(r->length, ctrl_len) : r->length;
	p = (u8 *)r->buf + r->actual;
	if (ctrl && !ctrl_len) {
		put8(EP0CS, HSNAK);
		finish(e, r, 0);
		return;
	}
	if (e->armed) {
		if (!ack)
			return;
		e->armed = false;
		if (!in) {
			n = ctrl ? get8(0) : readw(regs + 8);
			if (n > e->ep.maxpacket || n > limit - r->actual) {
				if (ctrl)
					put8(EP0CS, 1);
				else
					reset_bulk(e);
				finish(e, r, -EOVERFLOW);
				return;
			}
			if (ctrl)
				for (i = 0; i < n; i++)
					p[i] = get8(0x140 + i);
			else
				fifo_packet(false, p, n);
			r->actual += n;
			e->last = n < e->ep.maxpacket || r->actual == limit;
		}
		if (e->last) {
			if (ctrl)
				put8(EP0CS, HSNAK);
			finish(e, r, 0);
			return;
		}
		p = (u8 *)r->buf + r->actual;
	}
	if (in) {
		n = min_t(unsigned int, limit - r->actual, e->ep.maxpacket);
		for (i = 0; i < n; i++)
			put8(0x100 + i, p[i]);
		put8(1, n);
		r->actual += n;
		e->last = r->actual == limit && (n < e->ep.maxpacket || limit == ctrl_len);
	} else
		put8(ctrl ? 0 : 11, 0);
	e->armed = true;
}
static void setup_packet(void)
{
	struct usb_ctrlrequest req;
	int i, rc;
	for (i = 0; i < sizeof(req); i++)
		((u8 *)&req)[i] = get8(SETUPDATA + i);
	setups++;
	last_req = req.bRequest;
	last_type = req.bRequestType;
	cancel_all(&endpoints[0]);
	ctrl_len = le16_to_cpu(req.wLength);
	ctrl_in = req.bRequestType & USB_DIR_IN;
	if (req.bRequestType == USB_RECIP_DEVICE && req.bRequest == USB_REQ_SET_ADDRESS)
		return; /* Auto-decoded by CUSB2. */
	if (req.bRequest == USB_REQ_GET_STATUS && ctrl_len == 2 &&
	    (req.bRequestType == 0x80 || req.bRequestType == 0x81 || req.bRequestType == 0x82)) {
		unsigned int index = le16_to_cpu(req.wIndex);
		bool stalled = req.bRequestType == 0x82 && (index == 1 || index == 0x81)
			&& (get8(index == 1 ? 0xa : 0xe) & 0x40);
		put8(0x100, stalled);
		put8(0x101, 0);
		put8(1, 2);
		return;
	}
	if (req.bRequestType == USB_RECIP_ENDPOINT && req.wValue == 0 &&
	    !ctrl_len && (req.wIndex == cpu_to_le16(1) || req.wIndex == cpu_to_le16(0x81)) &&
	    (req.bRequest == USB_REQ_CLEAR_FEATURE || req.bRequest == USB_REQ_SET_FEATURE)) {
		struct endpoint *e = &endpoints[req.wIndex == cpu_to_le16(1) ? 1 : 2];
		spin_unlock(&lock);
		halt(&e->ep, req.bRequest == USB_REQ_SET_FEATURE);
		spin_lock(&lock);
		put8(EP0CS, HSNAK);
		return;
	}
	spin_unlock(&lock);
	rc = driver->setup(&gadget, &req);
	spin_lock(&lock);
	if (rc < 0)
		put8(EP0CS, 1);
}
static bool poll_usb_locked(void)
{
	bool bulk_event = false;

	if (in_service) {
		poll_again = true;
		return false;
	}
	in_service = true;
	do {
		u8 bus, in, out, ext;

		poll_again = false;
		if (!connected || !driver) {
			ext_disconnect = false;
			suspended = false;
			break;
		}
		ext = get8(0x40a);
		if (ext) {
			if (ext & BIT(6))
				ext_disconnect = true;
			put8(0x40a, ext);
		}
		bus = get8(USBIRQ);
		in = get8(INIRQ);
		out = get8(OUTIRQ);
		bulk_event |= (bus | in | out) & 1;
		in_packets += !!(in & 2);
		out_packets += !!(out & 2);
		if (bus)
			put8(USBIRQ, bus);
		if (in)
			put8(INIRQ, in);
		if (out)
			put8(OUTIRQ, out);
		if (ext_disconnect) {
			int i;
			ext_disconnect = false;
			suspended = false;
			disconnects++;
			spin_unlock(&lock);
			driver->disconnect(&gadget);
			spin_lock(&lock);
			for (i = 0; i < ARRAY_SIZE(endpoints); i++)
				cancel_all(&endpoints[i]);
			gadget.speed = USB_SPEED_UNKNOWN;
			if (udc_registered)
				usb_gadget_set_state(&gadget, USB_STATE_NOTATTACHED);
		}
		if (bus & BIT(4)) {
			int i;
			resets++;
			suspended = false;
			spin_unlock(&lock);
			driver->disconnect(&gadget);
			spin_lock(&lock);
			for (i = 0; i < ARRAY_SIZE(endpoints); i++)
				cancel_all(&endpoints[i]);
			gadget.speed = USB_SPEED_FULL;
			if (udc_registered)
				usb_gadget_set_state(&gadget, USB_STATE_DEFAULT);
		}
		if (bus & BIT(5)) {
			gadget.speed = USB_SPEED_HIGH;
			suspended = false;
		}
		if ((bus | in | out) && suspended && !(bus & BIT(3))) {
			suspended = false;
			spin_unlock(&lock);
			if (driver->resume)
				driver->resume(&gadget);
			spin_lock(&lock);
			if (udc_registered)
				usb_gadget_set_state(&gadget, USB_STATE_CONFIGURED);
		}
		if (bus & 1) {
			setup_packet();
			in &= ~1;
			out &= ~1;
		}
		if ((in & 1) && list_empty(&endpoints[0].queue))
			put8(EP0CS, HSNAK);
		service_ep(&endpoints[0], (ctrl_in ? in : out) & 1);
		bulk_event |= service_bulk_out(&endpoints[1]);
		bulk_event |= service_bulk_in(&endpoints[2]);
		if ((bus & BIT(3)) && gadget.speed != USB_SPEED_UNKNOWN && !suspended) {
			suspended = true;
			suspends++;
			spin_unlock(&lock);
			if (driver->suspend)
				driver->suspend(&gadget);
			spin_lock(&lock);
			if (udc_registered)
				usb_gadget_set_state(&gadget, USB_STATE_SUSPENDED);
		}
		if (bus | in | out)
			irq_idle = 0;
	} while (poll_again);
	in_service = false;
	return bulk_event;
}

static bool poll_usb(void)
{
	unsigned long flags;
	bool bulk_event;

	spin_lock_irqsave(&lock, flags);
	bulk_event = poll_usb_locked();
	spin_unlock_irqrestore(&lock, flags);
	return bulk_event;
}

static irqreturn_t usb_irq(int irq, void *unused)
{
	unsigned long flags;
	unsigned int i;
	bool work = false;

	spin_lock_irqsave(&lock, flags);
	/* Drain every pending USB/DMA source before returning so edges latched
	 * mid-handler are never left for the safety poller. */
	for (i = 0; i < 64; i++) {
		bool progressed;
		u8 ext = get8(0x40a);

		if (ext) {
			if (ext & BIT(6))
				ext_disconnect = true;
			put8(0x40a, ext);
		}
		progressed = poll_usb_locked();
		if (progressed)
			work = true;
		if (!progressed && !get8(USBIRQ) && !(get8(INIRQ) & 3) &&
		    !(get8(OUTIRQ) & 3) && !((get8(TXDMA_IRQ) & 1) && tx_pending))
			break;
	}
	if (!connected || !driver) {
		put8(USBIRQ, get8(USBIRQ));
		put8(INIRQ, get8(INIRQ));
		put8(OUTIRQ, get8(OUTIRQ));
	}
	if ((get8(TXDMA_IRQ) & 1) && !tx_pending) {
		put8(TXDMA_IRQ, 1); /* clear stale TX DMA completion */
		irq_idle = 0;
	}
	irq_calls++;
	if (work) {
		irq_idle = 0;
		irq_live = true;
	} else if (++irq_idle > 20000) {
		/* An unacknowledged source would storm; return to polling. */
		disable_irq_nosync(irq);
		irq_live = false;
		pr_warn("xgb35-udc: IRQ %d without work, falling back to polling\n", irq);
	}
	spin_unlock_irqrestore(&lock, flags);
	return IRQ_HANDLED;
}

static int poll_thread(void *unused)
{
	ktime_t last = ktime_get();
	while (!kthread_should_stop()) {
		s64 idle;
		if (poll_usb()) {
			if (irq_live)
				safety_wakes++;
			last = ktime_get();
			cond_resched();
			continue;
		}
		/* With a working hard IRQ, the thread is only a 100 ms safety net. */
		if (irq_live) {
			schedule_timeout_interruptible(HZ / 10);
			continue;
		}
		/* hrtimers are active (hres_active=1): spin only through the short ADB
		 * turnaround window, then sleep briefly, back off to 0.5-1 ms and
		 * finally to the 10 ms tick when idle. */
		idle = ktime_us_delta(ktime_get(), last);
		if (fast_bulk && idle < spin_us) {
			udelay(2);
			cond_resched();
		} else if (fast_bulk && idle < 2000)
			usleep_range(poll_us, 2 * poll_us);
		else if (fast_bulk && idle < 200000)
			usleep_range(500, 1000);
		else
			schedule_timeout_interruptible(1);
	}
	return 0;
}
static int pullup(struct usb_gadget *g, int on)
{
	unsigned long flags;
	spin_lock_irqsave(&lock, flags);
	connected = !!on;
	ext_disconnect = false;
	suspended = false;
	put8(USBCS, (get8(USBCS) & ~0x40) | (on ? 0 : 0x40));
	if (!on) {
		g->speed = USB_SPEED_UNKNOWN;
		if (udc_registered)
			usb_gadget_set_state(g, USB_STATE_NOTATTACHED);
	}
	spin_unlock_irqrestore(&lock, flags);
	return 0;
}
static int start(struct usb_gadget *g, struct usb_gadget_driver *d)
{
	unsigned long flags;
	spin_lock_irqsave(&lock, flags);
	driver = d;
	ext_disconnect = false;
	suspended = false;
	irq_idle = 0;
	spin_unlock_irqrestore(&lock, flags);
	if (!poller) {
		poller = kthread_run(poll_thread, NULL, "xgb35-usb");
		if (IS_ERR(poller)) {
			int rc = PTR_ERR(poller);
			poller = NULL;
			driver = NULL;
			return rc;
		}
	}
	return 0;
}
static int stop(struct usb_gadget *g, struct usb_gadget_driver *d)
{
	unsigned long flags;
	int i;

	pullup(g, 0);
	if (poller) {
		kthread_stop(poller);
		poller = NULL;
	}
	spin_lock_irqsave(&lock, flags);
	for (i = 0; i < ARRAY_SIZE(endpoints); i++) {
		endpoints[i].ep.desc = NULL;
		cancel_all(&endpoints[i]);
	}
	driver = NULL;
	ext_disconnect = false;
	suspended = false;
	irq_idle = 0;
	spin_unlock_irqrestore(&lock, flags);
	return 0;
}
static const struct usb_gadget_ops ops = {
	.pullup = pullup, .udc_start = start, .udc_stop = stop,
};

static void release_clock(void *clk)
{
	clk_disable_unprepare(clk);
}

/* The vendor UDC latches the low and high address nibbles on VLOAD. */
static void phy_write(u8 addr, u8 data)
{
	u8 lo = addr & 0x0f, hi = addr >> 4;
	u8 latch[] = { lo | 0x10, lo, hi | 0x10, hi, hi | 0x10 };
	int i;

	put8(0x405, data);
	for (i = 0; i < ARRAY_SIZE(latch); ++i) {
		put8(0x404, latch[i]);
		udelay(10);
	}
}

static int usb0_power_on(struct device *dev)
{
	static const char *const names[] = { "usb2h0_phy", "usb2h0_pllen", "usb2h0_cce" };
	struct reset_control *reset;
	void __iomem *ecs;
	int i, rc;

	ecs = devm_ioremap(dev, 0xb0158090, sizeof(u32));
	if (!ecs)
		return -ENOMEM;
	reset = devm_reset_control_get(dev, "usb2h0");
	if (IS_ERR(reset))
		return PTR_ERR(reset);
	for (i = 0; i < ARRAY_SIZE(names); ++i) {
		struct clk *clk = devm_clk_get(dev, names[i]);
		if (IS_ERR(clk))
			return PTR_ERR(clk);
		rc = clk_prepare_enable(clk);
		if (rc)
			return rc;
		rc = devm_add_action(dev, release_clock, clk);
		if (rc) {
			clk_disable_unprepare(clk);
			return rc;
		}
	}
	rc = reset_control_deassert(reset);
	if (rc)
		return rc;
	usleep_range(1000, 1500);
	phy_write(0xe2, 0x34);
	phy_write(0xe7, 0x0b);
	phy_write(0xe7, 0x0f);
	udelay(10);
	phy_write(0xe2, 0x3c);
	phy_write(0xe4, 0x04);
	phy_write(0x84, 0x1a);
	put8(0x406, 0x10);
	/* USB0 ECS device-mode sequence in ATS3605 aotg_udc_hardware_init. */
	writel(0, ecs);
	udelay(10);
	writel(0x0f00003f, ecs);
	msleep(50);
	put8(USBCS, get8(USBCS) | 0x40);
	put8(0x40c, get8(0x40c) | BIT(7));
	return 0;
}

static int probe(struct platform_device *pdev)
{
	static const char *names[] = { "ep0", "ep1out-bulk", "ep1in-bulk" };
	struct resource *res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	int i, rc;
	if (!res || res->start != 0xb0240000 || resource_size(res) < TXDMA_REMAIN + 4)
		return -EINVAL;
	regs = devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR(regs))
		return PTR_ERR(regs);
	rc = usb0_power_on(&pdev->dev);
	if (rc) {
		dev_err(&pdev->dev, "USB0 clock/reset setup failed: %d\n", rc);
		return rc;
	}
	pdev->dev.coherent_dma_mask = DMA_BIT_MASK(32);
	if (!pdev->dev.dma_mask)
		pdev->dev.dma_mask = &pdev->dev.coherent_dma_mask;
	dma_dev = &pdev->dev;
	gadget.ops = &ops;
	gadget.name = "ats3605-pio";
	gadget.max_speed = USB_SPEED_HIGH;
	gadget.ep0 = &endpoints[0].ep;
	INIT_LIST_HEAD(&gadget.ep_list);
	for (i = 0; i < ARRAY_SIZE(endpoints); i++) {
		struct endpoint *e = &endpoints[i];
		e->ep.name = names[i];
		e->addr = i == 2 ? 0x81 : i;
		e->ep.ops = &ep_ops;
		e->ep.maxpacket = i ? 512 : 64;
		INIT_LIST_HEAD(&e->queue);
		INIT_LIST_HEAD(&e->ep.ep_list);
		if (i)
			list_add_tail(&e->ep.ep_list, &gadget.ep_list);
	}
	pullup(&gadget, 0);
	put8(0x194, 3);
	put8(0x196, 3);
	put8(0x198, 0x39);
	udc_irq = use_irq ? platform_get_irq(pdev, 0) : -1;
	if (udc_irq > 0) {
		put8(USBIRQ, 0xff);
		put8(0x40a, get8(0x40a));
		put8(0x40a, 0x0d); /* stock aotg init enables the USB sources here */
		put8(TXDMA_IRQ, 1);
		put8(TXDMA_IRQ + 1, get8(TXDMA_IRQ + 1) | 0x11); /* aotg_dma_enable_irq(0): TX done */
		rc = devm_request_irq(&pdev->dev, udc_irq, usb_irq, 0, "xgb35-udc", NULL);
		if (rc) {
			dev_warn(&pdev->dev, "IRQ %d unavailable (%d), polling\n", udc_irq, rc);
			udc_irq = -1;
		}
	}
	if (udc_irq <= 0)
		put8(0x40b, 0); /* Mask the external IRQ while polling latched sources. */
	rc = usb_add_gadget_udc(&pdev->dev, &gadget);
	if (rc)
		return rc;
	udc_registered = true;
	rc = device_create_file(&pdev->dev, &dev_attr_status);
	if (rc) {
		udc_registered = false;
		usb_del_gadget_udc(&gadget);
	} else
		dev_info(&pdev->dev, "USB0 RAM device controller ready, bulk IN DMA\n");
	return rc;
}
static int remove_udc(struct platform_device *pdev)
{
	device_remove_file(&pdev->dev, &dev_attr_status);
	udc_registered = false;
	usb_del_gadget_udc(&gadget);
	return 0;
}
static const struct of_device_id ids[] = {
	{ .compatible = "xgb35,ram-usb0-udc" }, { }
};
static void shutdown_udc(struct platform_device *pdev)
{
	pullup(&gadget, 0);
	msleep(50);
}
static struct platform_driver ram_udc = {
	.probe = probe, .remove = remove_udc, .shutdown = shutdown_udc,
	.driver = { .name = "xgb35-ram-udc", .owner = THIS_MODULE, .of_match_table = ids }
};
module_platform_driver(ram_udc);
MODULE_LICENSE("GPL");
