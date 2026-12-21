/*
 * Linux HCD and root port for the independent ATS3605 USB-A controller.
 * The USB0 gadget uses separate registers, reset and IRQ.
 */
#define R_OTGCTRL             0x1be
#define R_HCFRAME             0x1ac
#define R_VBUSDISCHRG         0x1c1
#define R_VBUSDISCHRG_WAIT    0x1c2
#define R_BCON_WAIT           0x1c7
#define R_USBRESET            0x400
#define R_VDCTRL              0x404
#define R_VDSTATUS            0x405
#define R_USB2EXTCTRL         0x402
#define OTG_BUSREQ            BIT(0)
#define OTG_ABUSDROP          BIT(1)
#define OTG_A_HOST            3
#define OTG_A_VBUS_ERR        6
#define HC_PORT_RESET         0x60

#define ATS3605_USB1          0xb0250000
#define ATS3605_USB1_ECS      0xb0158094
#define ATS3605_USB_GATE      0xb0150080
#define ATS3605_USB1_GATES    (BIT(9) | BIT(11) | BIT(13))
#define ATS3605_USB0_PHY      BIT(10)
#define ATS3605_USB_RESET     0xb01500ac
#define ATS3605_USB1_RESET    BIT(4)
#define ATS3605_USB1_SPI      36

struct aotg_openatm {
    struct delayed_work hotplug;
    struct clk *clocks[4];
    struct reset_control *reset;
    void __iomem *ecs;
    void __iomem *gates;
    void __iomem *reset_reg;
    u32 saved_ecs;
    u32 saved_gates;
    u32 saved_reset;
    unsigned int clock_count;
};

static struct platform_device *live_device;
/* Explicitly enabled for a temporary RAM test on releases without the USB1 DT node. */
static bool live_usb1;
module_param(live_usb1, bool, 0444);

static void aotg_phy_nibble(void __iomem *base, u8 value, unsigned int delay_us)
{
    writeb(value | BIT(4), base + R_VDCTRL);
    udelay(delay_us);
    writeb(value, base + R_VDCTRL);
    udelay(delay_us);
    writeb(value | BIT(4), base + R_VDCTRL);
    udelay(delay_us);
}

static void aotg_phy_write(void __iomem *base, u8 addr, u8 value, unsigned int delay_us)
{
    writeb(value, base + R_VDSTATUS);
    udelay(delay_us);
    aotg_phy_nibble(base, addr & 0x0f, delay_us);
    aotg_phy_nibble(base, addr >> 4, delay_us);
}

static int aotg_native_start(struct usb_hcd *hcd)
{
    struct aotg_hub_port *p = &g_ports[1];
    struct aotg_openatm *host = dev_get_drvdata(hcd->self.controller);
    void __iomem *base = p->base;
    unsigned long flags;

    /* USB1 PHY values and external-control sequence from the ATS3605 stock HCD. */
    if (readb(base + R_USBRESET) & BIT(0))
        return -EIO;
    aotg_phy_write(base, 0xe7, 0x0a, 250);
    aotg_phy_write(base, 0xe2, 0x34, 1);
    aotg_phy_write(base, 0xe7, 0x0b, 1);
    aotg_phy_write(base, 0xe7, 0x0f, 1);
    aotg_phy_write(base, 0xe2, 0x76, 1);
    aotg_phy_write(base, 0xe4, 0x04, 1);
    aotg_phy_write(base, 0x84, 0x1a, 1);
    writel(0, host->ecs);
    udelay(1);
    writel(0x07000030, host->ecs);

    spin_lock_irqsave(&p->lock, flags);
    writeb(0, base + R_USBEIEN);
    writeb(0, base + R_OTGIEN);
    writeb(0xff, base + R_OTGIRQ);
    writeb(0xff, base + R_USBIRQ);
    writeb(0, base + R_USBIEN);
    writeb(0xff, base + R_VBUSDISCHRG);
    writeb(0xff, base + R_VBUSDISCHRG_WAIT);
    writeb(0x28, base + R_BCON_WAIT);
    writew(0x1000, base + R_USB2EXTCTRL);
    writeb(0x40, base + R_USBCS);
    writeb(readb(base + R_BKDOOR) | BKDOOR_HSDISABLE, base + R_BKDOOR);
    aotg_hw_quiesce_pipes(p);
    writeb(0xff, base + R_USBEIRQ);
    writeb(0x80, base + R_USBEIEN);
    hcd->state = HC_STATE_RUNNING;
    hcd->uses_new_polling = 1;
    spin_unlock_irqrestore(&p->lock, flags);
    return 0;
}

static void aotg_native_stop(struct usb_hcd *hcd)
{
    struct aotg_hub_port *p = &g_ports[1];
    unsigned long flags;

    spin_lock_irqsave(&p->lock, flags);
    writeb(0, p->base + R_USBEIEN);
    writeb(0, p->base + R_USBIEN);
    writeb(OTG_ABUSDROP, p->base + R_OTGCTRL);
    aotg_hw_quiesce_pipes(p);
    spin_unlock_irqrestore(&p->lock, flags);
}

static int aotg_native_frame(struct usb_hcd *hcd)
{
    return readw(g_ports[1].base + R_HCFRAME) & 0x7ff;
}

static int aotg_native_hub_status(struct usb_hcd *hcd, char *buf)
{
    if (!(ACCESS_ONCE(g_ports[1].root_status) >> 16))
        return 0;
    buf[0] = BIT(1);
    return 1;
}

static int aotg_native_hub_control(struct usb_hcd *hcd, u16 request, u16 value,
                                   u16 index, char *buf, u16 length)
{
    static const u8 descriptor[] = {
        9, USB_DT_HUB, 1, 0x12, 0, 10, 0, 0, 0xff
    };
    struct aotg_hub_port *p = &g_ports[1];
    void __iomem *base = p->base;
    unsigned long flags;
    int ret = 0;

    switch (request) {
    case GetHubDescriptor:
        memcpy(buf, descriptor, min_t(u16, length, sizeof(descriptor)));
        return 0;
    case GetHubStatus:
        put_unaligned_le32(0, buf);
        return 0;
    case ClearHubFeature:
    case SetHubFeature:
        return value <= C_HUB_OVER_CURRENT ? 0 : -EPIPE;
    }

    if (index != 1)
        return -EPIPE;
    spin_lock_irqsave(&p->lock, flags);
    switch (request) {
    case GetPortStatus:
        put_unaligned_le32(p->root_status, buf);
        break;
    case SetPortFeature:
        if (value == USB_PORT_FEAT_POWER) {
            p->root_status |= USB_PORT_STAT_POWER;
            writeb(OTG_BUSREQ, base + R_OTGCTRL);
        } else if (value == USB_PORT_FEAT_RESET &&
                   (p->root_status & USB_PORT_STAT_CONNECTION)) {
            p->root_status &= ~(USB_PORT_STAT_ENABLE | USB_PORT_STAT_LOW_SPEED |
                                USB_PORT_STAT_HIGH_SPEED);
            p->root_status |= USB_PORT_STAT_RESET;
            writeb(USBIRQ_URES | USBIRQ_HS, base + R_USBIRQ);
            writeb(USBIRQ_URES, base + R_USBIEN);
            writeb(HC_PORT_RESET, base + R_HCPORTCTRL);
        } else {
            ret = -EPIPE;
        }
        break;
    case ClearPortFeature:
        switch (value) {
        case USB_PORT_FEAT_POWER:
            p->root_status &= ~USB_PORT_STAT_POWER;
            writeb(OTG_ABUSDROP, base + R_OTGCTRL);
            break;
        case USB_PORT_FEAT_ENABLE:
        case USB_PORT_FEAT_C_CONNECTION:
        case USB_PORT_FEAT_C_ENABLE:
        case USB_PORT_FEAT_C_SUSPEND:
        case USB_PORT_FEAT_C_OVER_CURRENT:
        case USB_PORT_FEAT_C_RESET:
            p->root_status &= ~BIT(value);
            break;
        default:
            ret = -EPIPE;
        }
        break;
    default:
        ret = -EPIPE;
    }
    spin_unlock_irqrestore(&p->lock, flags);
    return ret;
}

static const struct hc_driver aotg_native_root = {
    .hub_control = aotg_native_hub_control,
};

static const struct hc_driver aotg_native_driver = {
    .description = "ats3605-aotg",
    .product_desc = "Actions ATS3605 USB-A",
    .flags = HCD_MEMORY | HCD_USB11,
    .start = aotg_native_start,
    .stop = aotg_native_stop,
    .irq = aotg_hub_irq,
    .get_frame_number = aotg_native_frame,
    .urb_enqueue = aotg_hub_urb_enqueue,
    .urb_dequeue = aotg_hub_urb_dequeue,
    .map_urb_for_dma = aotg_hub_map_dma_noop,
    .unmap_urb_for_dma = aotg_hub_unmap_dma_noop,
    .endpoint_disable = aotg_hub_endpoint_disable,
    .hub_status_data = aotg_native_hub_status,
    .hub_control = aotg_hub_control,
};

static void aotg_native_hotplug(struct work_struct *work)
{
    struct aotg_hub_port *p = &g_ports[1];
    struct aotg_openatm *host = container_of(to_delayed_work(work), struct aotg_openatm, hotplug);
    unsigned long flags;
    bool connected, changed;
    u8 state;

    spin_lock_irqsave(&p->lock, flags);
    state = readb(p->base + R_OTGSTATE);
    connected = (p->root_status & USB_PORT_STAT_POWER) && state == OTG_A_HOST;
    changed = connected != !!(p->root_status & USB_PORT_STAT_CONNECTION);
    if (changed) {
        if (connected) {
            p->root_status |= USB_PORT_STAT_CONNECTION;
        } else {
            p->root_status &= USB_PORT_STAT_POWER;
            p->root_speed = USB_SPEED_UNKNOWN;
            if (p->active_urb)
                finish_active_urb_locked(p, -ENODEV);
            p->ls_auto_idx = 0;
            p->ls_auto_locked = 0;
            aotg_hw_quiesce_pipes(p);
        }
        p->root_status |= USB_PORT_STAT_C_CONNECTION << 16;
    }
    if ((p->root_status & USB_PORT_STAT_POWER) && state == OTG_A_VBUS_ERR)
        writeb(OTG_BUSREQ, p->base + R_OTGCTRL);
    spin_unlock_irqrestore(&p->lock, flags);
    if (changed)
        usb_hcd_poll_rh_status(p->hcd);
    schedule_delayed_work(&host->hotplug, msecs_to_jiffies(100));
}

static void aotg_restore_bits(void __iomem *reg, u32 mask, u32 saved)
{
    writel((readl(reg) & ~mask) | (saved & mask), reg);
}

static void aotg_native_power_off(struct aotg_openatm *host)
{
    writel(host->saved_ecs, host->ecs);
    if (host->reset) {
        reset_control_assert(host->reset);
        while (host->clock_count)
            clk_disable_unprepare(host->clocks[--host->clock_count]);
    } else {
        aotg_restore_bits(host->reset_reg, ATS3605_USB1_RESET, host->saved_reset);
        aotg_restore_bits(host->gates, ATS3605_USB1_GATES, host->saved_gates);
    }
}

static int aotg_native_power_on(struct platform_device *pdev, struct aotg_openatm *host)
{
    static const char *const names[] = {
        "usb2h1_pllen", "usb2h0_phy", "usb2h1_phy", "usb2h1_cce"
    };
    struct device *dev = &pdev->dev;
    unsigned int i;
    int ret;

    if (!dev->of_node) {
        host->gates = devm_ioremap(dev, ATS3605_USB_GATE, 4);
        host->reset_reg = devm_ioremap(dev, ATS3605_USB_RESET, 4);
        if (!host->gates || !host->reset_reg)
            return -ENOMEM;
        host->saved_gates = readl(host->gates);
        if (!(host->saved_gates & ATS3605_USB0_PHY))
            return -EAGAIN;
        host->saved_reset = readl(host->reset_reg);
        host->saved_ecs = readl(host->ecs);
        aotg_restore_bits(host->gates, ATS3605_USB1_GATES, ATS3605_USB1_GATES);
        aotg_restore_bits(host->reset_reg, ATS3605_USB1_RESET, 0);
        udelay(10);
        aotg_restore_bits(host->reset_reg, ATS3605_USB1_RESET, ATS3605_USB1_RESET);
    } else {
        host->reset = devm_reset_control_get(dev, NULL);
        if (IS_ERR(host->reset))
            return PTR_ERR(host->reset);
        for (i = 0; i < ARRAY_SIZE(names); i++) {
            host->clocks[i] = devm_clk_get(dev, names[i]);
            if (IS_ERR(host->clocks[i]))
                return PTR_ERR(host->clocks[i]);
        }
        for (i = 0; i < ARRAY_SIZE(names); i++) {
            ret = clk_prepare_enable(host->clocks[i]);
            if (ret)
                goto disable_clocks;
            host->clock_count++;
        }
        ret = reset_control_assert(host->reset);
        if (ret)
            goto disable_clocks;
        udelay(10);
        ret = reset_control_deassert(host->reset);
        if (ret)
            goto disable_clocks;
        host->saved_ecs = readl(host->ecs);
    }
    usleep_range(1000, 2000);
    return 0;

disable_clocks:
    while (host->clock_count)
        clk_disable_unprepare(host->clocks[--host->clock_count]);
    return ret;
}

static int aotg_native_probe(struct platform_device *pdev)
{
    struct aotg_hub_port *p = &g_ports[1];
    struct aotg_openatm *host;
    struct usb_hcd *hcd;
    struct resource *reg;
    int irq, ret;

    if (p->hcd)
        return -EBUSY;
    irq = platform_get_irq(pdev, 0);
    if (irq < 0)
        return irq;
    host = devm_kzalloc(&pdev->dev, sizeof(*host), GFP_KERNEL);
    if (!host)
        return -ENOMEM;
    reg = platform_get_resource(pdev, IORESOURCE_MEM, 1);
    host->ecs = devm_ioremap_resource(&pdev->dev, reg);
    if (IS_ERR(host->ecs))
        return PTR_ERR(host->ecs);
    reg = platform_get_resource(pdev, IORESOURCE_MEM, 0);
    p->base = devm_ioremap_resource(&pdev->dev, reg);
    if (IS_ERR(p->base))
        return PTR_ERR(p->base);
    ret = aotg_native_power_on(pdev, host);
    if (ret)
        return ret;

    hcd = usb_create_hcd(&aotg_native_driver, &pdev->dev, dev_name(&pdev->dev));
    if (!hcd) {
        aotg_native_power_off(host);
        return -ENOMEM;
    }
    platform_set_drvdata(pdev, host);
    hcd->regs = p->base;
    hcd->rsrc_start = reg->start;
    hcd->rsrc_len = resource_size(reg);
    p->id = 1;
    p->hcd = hcd;
    p->orig_driver = &aotg_native_root;
    p->root_status = 0;
    p->root_speed = USB_SPEED_UNKNOWN;
    aotg_init_scheduler(p);
    INIT_DELAYED_WORK(&host->hotplug, aotg_native_hotplug);
    ret = usb_add_hcd(hcd, irq, 0);
    if (ret) {
        p->hcd = NULL;
        usb_put_hcd(hcd);
        aotg_native_power_off(host);
        return ret;
    }
    schedule_delayed_work(&host->hotplug, 0);
    return 0;
}

static int aotg_native_remove(struct platform_device *pdev)
{
    struct aotg_hub_port *p = &g_ports[1];
    struct aotg_openatm *host = platform_get_drvdata(pdev);

    cancel_delayed_work_sync(&host->hotplug);
    usb_remove_hcd(p->hcd);
    hrtimer_cancel(&p->poll_timer);
    hrtimer_cancel(&p->sched_timer);
    tasklet_kill(&p->bh_tasklet);
    usb_put_hcd(p->hcd);
    p->hcd = NULL;
    aotg_native_power_off(host);
    return 0;
}

static const struct of_device_id aotg_native_of_match[] = {
    { .compatible = "openatm,ats3605-usb1-host" },
    {}
};
MODULE_DEVICE_TABLE(of, aotg_native_of_match);

static struct platform_driver aotg_native_platform = {
    .probe = aotg_native_probe,
    .remove = aotg_native_remove,
    .driver = {
        .name = "ats3605-usb1-host",
        .owner = THIS_MODULE,
        .of_match_table = aotg_native_of_match,
    },
};

static int __init aotg_native_init(void)
{
    struct resource resources[] = {
        DEFINE_RES_MEM(ATS3605_USB1, 0x1000),
        DEFINE_RES_MEM(ATS3605_USB1_ECS, 4),
        DEFINE_RES_IRQ(0),
    };
    struct device_node *gic, *node;
    u32 route[] = { 0, ATS3605_USB1_SPI, IRQ_TYPE_LEVEL_HIGH };
    int ret;

    ret = platform_driver_register(&aotg_native_platform);
    if (ret || !live_usb1)
        return ret;
    node = of_find_matching_node(NULL, aotg_native_of_match);
    if (node) {
        of_node_put(node);
        return 0;
    }
    if (!of_machine_is_compatible("openatm,project-x") &&
        !of_machine_is_compatible("openatm,xgb35")) {
        ret = -ENODEV;
        goto unregister_driver;
    }
    gic = of_find_compatible_node(NULL, NULL, "arm,cortex-a9-gic");
    if (!gic) {
        ret = -ENODEV;
        goto unregister_driver;
    }
    resources[2].start = irq_create_of_mapping(gic, route, ARRAY_SIZE(route));
    resources[2].end = resources[2].start;
    of_node_put(gic);
    if (!resources[2].start) {
        ret = -ENXIO;
        goto unregister_driver;
    }
    live_device = platform_device_register_simple("ats3605-usb1-host", -1,
                                                  resources, ARRAY_SIZE(resources));
    if (IS_ERR(live_device)) {
        ret = PTR_ERR(live_device);
        goto unregister_driver;
    }
    if (g_ports[1].hcd)
        return 0;
    platform_device_unregister(live_device);
    ret = -ENODEV;

unregister_driver:
    platform_driver_unregister(&aotg_native_platform);
    return ret;
}

static void __exit aotg_native_exit(void)
{
    if (live_device)
        platform_device_unregister(live_device);
    platform_driver_unregister(&aotg_native_platform);
}

module_init(aotg_native_init);
module_exit(aotg_native_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("ATS3605 native OpenATM USB-A host controller");
