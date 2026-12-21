/* Services used by the stock board and Android USB modules. GPL-2.0 */
#include <linux/init.h>
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/sched.h>
#include <linux/switch.h>
#include <linux/workqueue.h>

static int boot_dvfslevel = -1;
static int __init parse_dvfslevel(char *value)
{
	return value ? kstrtoint(value, 0, &boot_dvfslevel) : -EINVAL;
}
early_param("dvfslevel", parse_dvfslevel);

int owl_get_dvfslevel(void)
{
	return boot_dvfslevel;
}
EXPORT_SYMBOL_GPL(owl_get_dvfslevel);

struct usb_message {
	struct work_struct work;
	char text[];
};
static struct workqueue_struct *monitor_wq;
static char state_msg[128];
static DEFINE_SPINLOCK(state_lock);
static int sequence = 0x1314;
static ssize_t monitor_state(struct switch_dev *sdev, char *buf)
{
	unsigned long flags;
	ssize_t len;
	spin_lock_irqsave(&state_lock, flags);
	len = scnprintf(buf, PAGE_SIZE, "%s\n", state_msg);
	spin_unlock_irqrestore(&state_lock, flags);
	return len;
}
static struct switch_dev monitor = { .name = "monitor_dev", .print_state = monitor_state };

static void publish_message(struct work_struct *work)
{
	struct usb_message *msg = container_of(work, struct usb_message, work);
	unsigned long flags;
	spin_lock_irqsave(&state_lock, flags);
	strlcpy(state_msg, msg->text, sizeof(state_msg));
	spin_unlock_irqrestore(&state_lock, flags);
	sequence = sequence <= 0x1412 ? sequence + 1 : 0x1314;
	switch_set_state(&monitor, sequence);
	kfree(msg);
}

void monitor_send_msg(const char *text)
{
	struct usb_message *msg;
	size_t len;
	if (!monitor_wq || !text)
		return;
	len = strnlen(text, sizeof(state_msg) - 1);
	msg = kmalloc(sizeof(*msg) + len + 1, GFP_ATOMIC);
	if (!msg)
		return;
	memcpy(msg->text, text, len);
	msg->text[len] = '\0';
	INIT_WORK(&msg->work, publish_message);
	queue_work(monitor_wq, &msg->work);
}
EXPORT_SYMBOL_GPL(monitor_send_msg);

static int __init monitor_init(void)
{
	struct workqueue_struct *wq = alloc_ordered_workqueue("owl-usb-monitor", 0);
	int ret;
#ifdef CONFIG_XGB35_STOCK_SIGNAL_ABI
	BUILD_BUG_ON(offsetof(struct task_struct, sighand) != 0x2e8);
	BUILD_BUG_ON(offsetof(struct task_struct, blocked) != 0x2ec);
	BUILD_BUG_ON(offsetof(struct sighand_struct, siglock) != 0x504);
	BUILD_BUG_ON(offsetof(struct device, of_node) != 0x120);
	BUILD_BUG_ON(offsetof(struct device, release) != 0x150);
#endif
	if (!wq)
		return -ENOMEM;
	ret = switch_dev_register(&monitor);
	if (ret)
		destroy_workqueue(wq);
	else
		monitor_wq = wq;
	return ret;
}
device_initcall(monitor_init);
