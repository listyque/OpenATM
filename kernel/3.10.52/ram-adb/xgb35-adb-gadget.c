/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Open Android Composite ADB gadget driver for Linux 3.10.52 (XGB35 RAM/OS).
 * Wraps s500_kernel/drivers/usb/gadget/f_adb.c behind the minimal
 * /sys/class/android_usb/android0 sysfs interface used by initramfs/adbd.
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/usb/ch9.h>
#include <linux/usb/composite.h>
#include <linux/usb/gadget.h>

static int nluns = 1;
module_param(nluns, int, 0644);

#define XGB_STR_LEN	256

enum {
	XGB_STR_MFR = 0,
	XGB_STR_PROD,
	XGB_STR_SER,
};

struct xgb_android_dev {
	struct class *cls;
	struct device *sys_dev;
	struct usb_composite_dev *cdev;
	struct mutex lock;
	bool enabled;
	bool adb_opened;
	bool cfg_added;
	bool active;
	u16 id_vendor;
	u16 id_product;
	char mfr[XGB_STR_LEN];
	char prod[XGB_STR_LEN];
	char ser[XGB_STR_LEN];
	char functions[XGB_STR_LEN];
};

static struct xgb_android_dev *_xgb_and;

static struct usb_device_descriptor xgb_dev_desc = {
	.bLength		= sizeof(xgb_dev_desc),
	.bDescriptorType	= USB_DT_DEVICE,
	.bcdUSB			= cpu_to_le16(0x0200),
	.bDeviceClass		= USB_CLASS_PER_INTERFACE,
	.idVendor		= cpu_to_le16(0x10d6),
	.idProduct		= cpu_to_le16(0xfe02),
	.bcdDevice		= cpu_to_le16(0x0100),
	.bNumConfigurations	= 1,
};

static struct usb_string xgb_strings_dev[] = {
	[XGB_STR_MFR].s  = "Actions",
	[XGB_STR_PROD].s = "XGB35 ADB",
	[XGB_STR_SER].s  = "OPENATM-USB",
	{ }
};

static struct usb_gadget_strings xgb_stringtab_dev = {
	.language = 0x0409,
	.strings  = xgb_strings_dev,
};

static struct usb_gadget_strings *xgb_dev_strings[] = {
	&xgb_stringtab_dev,
	NULL,
};

static void adb_ready_callback(void);
static void adb_closed_callback(void);

#include "f_adb.c"

static int xgb_adb_do_bind_config(struct usb_configuration *c)
{
	return adb_bind_config(c);
}

static struct usb_configuration xgb_adb_config = {
	.label			= "adb",
	.bConfigurationValue	= 1,
	.bmAttributes		= USB_CONFIG_ATT_ONE | USB_CONFIG_ATT_SELFPOWER,
	.MaxPower		= 500,
};

static void xgb_android_sync_locked(struct xgb_android_dev *d)
{
	struct usb_composite_dev *cdev = d->cdev;
	bool want = d->enabled && d->adb_opened &&
		    (strstr(d->functions, "adb") != NULL);
	int rc;

	if (!cdev)
		return;

	if (want && !d->active) {
		cdev->desc.idVendor = cpu_to_le16(d->id_vendor);
		cdev->desc.idProduct = cpu_to_le16(d->id_product);
		xgb_strings_dev[XGB_STR_MFR].s = d->mfr;
		xgb_strings_dev[XGB_STR_PROD].s = d->prod;
		xgb_strings_dev[XGB_STR_SER].s = d->ser;

		if (!d->cfg_added) {
			rc = usb_add_config(cdev, &xgb_adb_config, xgb_adb_do_bind_config);
			if (rc) {
				pr_err("g_android: usb_add_config failed: %d\n", rc);
				return;
			}
			d->cfg_added = true;
		}
		usb_gadget_connect(cdev->gadget);
		d->active = true;
	} else if (!want && d->active) {
		usb_gadget_disconnect(cdev->gadget);
		d->active = false;
	}
}

static void adb_ready_callback(void)
{
	struct xgb_android_dev *d = _xgb_and;

	if (!d)
		return;
	mutex_lock(&d->lock);
	d->adb_opened = true;
	xgb_android_sync_locked(d);
	mutex_unlock(&d->lock);
}

static void adb_closed_callback(void)
{
	struct xgb_android_dev *d = _xgb_and;

	if (!d)
		return;
	mutex_lock(&d->lock);
	d->adb_opened = false;
	xgb_android_sync_locked(d);
	mutex_unlock(&d->lock);
}

static ssize_t enable_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct xgb_android_dev *d = dev_get_drvdata(dev);
	return scnprintf(buf, PAGE_SIZE, "%d\n", d->enabled ? 1 : 0);
}

static ssize_t enable_store(struct device *dev, struct device_attribute *attr,
			    const char *buf, size_t count)
{
	struct xgb_android_dev *d = dev_get_drvdata(dev);
	int en = 0;

	if (kstrtoint(buf, 0, &en) < 0)
		return -EINVAL;
	mutex_lock(&d->lock);
	d->enabled = !!en;
	xgb_android_sync_locked(d);
	mutex_unlock(&d->lock);
	return count;
}

static ssize_t vid_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct xgb_android_dev *d = dev_get_drvdata(dev);
	return scnprintf(buf, PAGE_SIZE, "%04x\n", d->id_vendor);
}

static ssize_t vid_store(struct device *dev, struct device_attribute *attr,
			 const char *buf, size_t count)
{
	struct xgb_android_dev *d = dev_get_drvdata(dev);
	unsigned int v;

	if (kstrtouint(buf, 16, &v) < 0)
		return -EINVAL;
	mutex_lock(&d->lock);
	d->id_vendor = (u16)v;
	xgb_dev_desc.idVendor = cpu_to_le16(d->id_vendor);
	mutex_unlock(&d->lock);
	return count;
}

static ssize_t pid_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct xgb_android_dev *d = dev_get_drvdata(dev);
	return scnprintf(buf, PAGE_SIZE, "%04x\n", d->id_product);
}

static ssize_t pid_store(struct device *dev, struct device_attribute *attr,
			 const char *buf, size_t count)
{
	struct xgb_android_dev *d = dev_get_drvdata(dev);
	unsigned int v;

	if (kstrtouint(buf, 16, &v) < 0)
		return -EINVAL;
	mutex_lock(&d->lock);
	d->id_product = (u16)v;
	xgb_dev_desc.idProduct = cpu_to_le16(d->id_product);
	mutex_unlock(&d->lock);
	return count;
}

#define XGB_STR_ATTR(name, field)					\
static ssize_t name##_show(struct device *dev,				\
			   struct device_attribute *attr, char *buf)	\
{									\
	struct xgb_android_dev *d = dev_get_drvdata(dev);		\
	return scnprintf(buf, PAGE_SIZE, "%s\n", d->field);		\
}									\
static ssize_t name##_store(struct device *dev,				\
			    struct device_attribute *attr,		\
			    const char *buf, size_t count)		\
{									\
	struct xgb_android_dev *d = dev_get_drvdata(dev);		\
	mutex_lock(&d->lock);						\
	strlcpy(d->field, buf, sizeof(d->field));			\
	strim(d->field);						\
	mutex_unlock(&d->lock);						\
	return count;							\
}									\
static DEVICE_ATTR(name, S_IRUGO | S_IWUSR, name##_show, name##_store)

XGB_STR_ATTR(iManufacturer, mfr);
XGB_STR_ATTR(iProduct, prod);
XGB_STR_ATTR(iSerial, ser);
XGB_STR_ATTR(functions, functions);

static ssize_t state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct xgb_android_dev *d = dev_get_drvdata(dev);
	const char *st = "DISCONNECTED";

	if (d->cdev && d->cdev->config)
		st = "CONFIGURED";
	else if (d->active)
		st = "CONNECTED";
	return scnprintf(buf, PAGE_SIZE, "%s\n", st);
}

static DEVICE_ATTR(enable, S_IRUGO | S_IWUSR, enable_show, enable_store);
static DEVICE_ATTR(idVendor, S_IRUGO | S_IWUSR, vid_show, vid_store);
static DEVICE_ATTR(idProduct, S_IRUGO | S_IWUSR, pid_show, pid_store);
static DEVICE_ATTR(state, S_IRUGO, state_show, NULL);

static struct device_attribute *xgb_and_attrs[] = {
	&dev_attr_enable,
	&dev_attr_idVendor,
	&dev_attr_idProduct,
	&dev_attr_iManufacturer,
	&dev_attr_iProduct,
	&dev_attr_iSerial,
	&dev_attr_functions,
	&dev_attr_state,
	NULL,
};

static int xgb_android_bind(struct usb_composite_dev *cdev)
{
	struct xgb_android_dev *d = _xgb_and;
	int rc;

	rc = usb_string_ids_tab(cdev, xgb_strings_dev);
	if (rc < 0)
		return rc;
	xgb_dev_desc.iManufacturer = xgb_strings_dev[XGB_STR_MFR].id;
	xgb_dev_desc.iProduct = xgb_strings_dev[XGB_STR_PROD].id;
	xgb_dev_desc.iSerialNumber = xgb_strings_dev[XGB_STR_SER].id;
	cdev->desc = xgb_dev_desc;

	usb_gadget_set_selfpowered(cdev->gadget);
	usb_gadget_disconnect(cdev->gadget);

	mutex_lock(&d->lock);
	d->cdev = cdev;
	mutex_unlock(&d->lock);
	return 0;
}

static int xgb_android_unbind(struct usb_composite_dev *cdev)
{
	struct xgb_android_dev *d = _xgb_and;

	mutex_lock(&d->lock);
	d->active = false;
	d->cfg_added = false;
	d->cdev = NULL;
	mutex_unlock(&d->lock);
	return 0;
}

static struct usb_composite_driver xgb_android_driver = {
	.name		= "android_usb",
	.dev		= &xgb_dev_desc,
	.strings	= xgb_dev_strings,
	.max_speed	= USB_SPEED_HIGH,
	.bind		= xgb_android_bind,
	.unbind		= xgb_android_unbind,
};

static int __init xgb_android_init(void)
{
	struct xgb_android_dev *d;
	struct device_attribute **ap;
	int rc;

	d = kzalloc(sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;
	mutex_init(&d->lock);
	d->id_vendor = 0x10d6;
	d->id_product = 0xfe02;
	strlcpy(d->mfr, "Actions", sizeof(d->mfr));
	strlcpy(d->prod, "XGB35 ADB", sizeof(d->prod));
	strlcpy(d->ser, "OPENATM-USB", sizeof(d->ser));
	strlcpy(d->functions, "adb", sizeof(d->functions));
	_xgb_and = d;

	d->cls = class_create(THIS_MODULE, "android_usb");
	if (IS_ERR(d->cls)) {
		rc = PTR_ERR(d->cls);
		goto err_cls;
	}
	d->sys_dev = device_create(d->cls, NULL, MKDEV(0, 0), d, "android0");
	if (IS_ERR(d->sys_dev)) {
		rc = PTR_ERR(d->sys_dev);
		goto err_dev;
	}
	for (ap = xgb_and_attrs; *ap; ap++) {
		rc = device_create_file(d->sys_dev, *ap);
		if (rc)
			goto err_files;
	}

	rc = adb_setup();
	if (rc)
		goto err_files;

	rc = usb_composite_probe(&xgb_android_driver);
	if (rc)
		goto err_probe;
	return 0;

err_probe:
	adb_cleanup();
err_files:
	device_destroy(d->cls, d->sys_dev->devt);
err_dev:
	class_destroy(d->cls);
err_cls:
	_xgb_and = NULL;
	kfree(d);
	return rc;
}

static void __exit xgb_android_exit(void)
{
	struct xgb_android_dev *d = _xgb_and;

	usb_composite_unregister(&xgb_android_driver);
	adb_cleanup();
	device_destroy(d->cls, d->sys_dev->devt);
	class_destroy(d->cls);
	_xgb_and = NULL;
	kfree(d);
}

module_init(xgb_android_init);
module_exit(xgb_android_exit);

MODULE_DESCRIPTION("Open USB ADB composite gadget for XGB35 / ATM7051H");
MODULE_LICENSE("GPL");
