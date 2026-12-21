/* GPL-2.0-or-later. Adapted from Actions Semi ion/owl/ion-owl.c (2014). */
#include <linux/dma-mapping.h>
#include <linux/init.h>
#include <linux/of_address.h>
#include <linux/of_fdt.h>
#include <linux/of_platform.h>
#include <linux/uaccess.h>
#include "ion.h"
#include "ion_priv.h"
#include "../uapi/ion-owl.h"

struct ion_device *owl_ion_device;
EXPORT_SYMBOL(owl_ion_device);

static long owl_ion_ioctl(struct ion_client *client, unsigned int cmd,
			  unsigned long arg)
{
	struct owl_ion_phys_data data;
	struct ion_handle *handle;
	int ret;

	if (cmd != OWL_ION_GET_PHY)
		return -EINVAL;
	if (copy_from_user(&data, (void __user *)arg, sizeof(data)))
		return -EFAULT;
	handle = ion_handle_get_by_id(client, data.handle);
	if (IS_ERR(handle))
		return PTR_ERR(handle);
	ret = ion_phys(client, handle, &data.phys_addr, &data.size);
	ion_handle_put_outter(handle);
	if (ret)
		return ret;
	return copy_to_user((void __user *)arg, &data, sizeof(data)) ? -EFAULT : 0;
}

/* The boot image retains the legacy PMEM property when switching to shared
 * CMA. The actual FDT reservation determines whether those pages belong to
 * ION. Never give the carveout allocator pages owned by the buddy allocator. */
static int __init xgb35_reserved_heap(u32 base, u32 size)
{
	const struct boot_param_header *hdr = initial_boot_params;
	unsigned int off = be32_to_cpu(hdr->off_mem_rsvmap);
	unsigned int limit = be32_to_cpu(hdr->totalsize);
	u64 end = (u64)base + size;

	if (!base || !size || !IS_ALIGNED(base | size, PAGE_SIZE) ||
	    end > (1ULL << 32))
		return -EINVAL;
	for (; off < limit && limit - off >= 16; off += 16) {
		const __be64 *r = (const void *)((const char *)hdr + off);
		u64 start = be64_to_cpu(r[0]), len = be64_to_cpu(r[1]);

		if (!len)
			return 0;
		if (start + len < start)
			return -EINVAL;
		if (start >= end || start + len <= base)
			continue;
		if (start > base || start + len < end)
			return -EINVAL;
		return 1;
	}
	return -EINVAL;
}

static int __init xgb35_ion_scan(unsigned long node, const char *name,
				 int depth, void *default_size)
{
	const __be32 *range;
	const char *status;
	unsigned long len;
	int reserved;

	if (!of_flat_dt_is_compatible(node, "actions,ats3605-ion"))
		return 0;
	status = of_get_flat_dt_prop(node, "status", NULL);
	if (status && strcmp(status, "okay") && strcmp(status, "ok"))
		return 0;
	range = of_get_flat_dt_prop(node, "actions,ion_heap_pmem", &len);
	if (!range || len != 8)
		return 0;
	reserved = xgb35_reserved_heap(be32_to_cpu(range[0]), be32_to_cpu(range[1]));
	if (reserved >= 0)
		*(phys_addr_t *)default_size = reserved ? SZ_16M + SZ_8M : SZ_32M + SZ_16M;
	return 1;
}

/* Preserve an explicit cma= override in the generic CMA allocator. */
phys_addr_t __init xgb35_ion_cma_default(phys_addr_t size)
{
	if (initial_boot_params)
		of_scan_flat_dt(xgb35_ion_scan, &size);
	return size;
}

static bool __init xgb35_pages_reserved(struct ion_platform_heap *heap)
{
	unsigned long pfn = PFN_DOWN(heap->base);
	unsigned long nr = heap->size >> PAGE_SHIFT;

	while (nr--) {
		if (!pfn_valid(pfn) || !PageReserved(pfn_to_page(pfn)))
			return false;
		pfn++;
	}
	return true;
}

static int __init xgb35_ion_init(void)
{
	struct ion_platform_heap data[] = {
		{ .type = ION_HEAP_TYPE_DMA, .id = ION_HEAP_ID_PMEM, .name = "ion_pmem" },
		{ .type = ION_HEAP_TYPE_SYSTEM, .id = ION_HEAP_ID_SYSTEM, .name = "ion_system" },
		{ .type = ION_HEAP_TYPE_CARVEOUT, .id = ION_HEAP_ID_FB, .name = "ion_fb" },
	};
	struct ion_heap *heaps[ARRAY_SIZE(data)];
	struct device_node *np;
	struct platform_device *pdev;
	struct ion_device *dev;
	unsigned int n = 2, i;
	int rc;
	u32 pmem[2], fb[2];

	np = of_find_compatible_node(NULL, NULL, "actions,ats3605-ion");
	if (!np || !of_device_is_available(np)) {
		of_node_put(np);
		return 0;
	}
	pdev = of_find_device_by_node(np);
	rc = -ENODEV;
	if (!pdev)
		goto put_node;
	rc = of_property_read_u32_array(np, "actions,ion_heap_pmem", pmem, 2);
	if (rc)
		goto put_dev;
	rc = xgb35_reserved_heap(pmem[0], pmem[1]);
	if (rc < 0)
		goto put_dev;
	if (rc) {
		data[0].type = ION_HEAP_TYPE_CARVEOUT;
		data[0].base = pmem[0];
		data[0].size = pmem[1];
	} else {
		data[0].priv = &pdev->dev;
	}
	if (of_find_property(np, "actions,ion_heap_fb", NULL)) {
		rc = of_property_read_u32_array(np, "actions,ion_heap_fb", fb, 2);
		if (rc)
			goto put_dev;
		if (fb[1]) {
			rc = -EINVAL;
			if (xgb35_reserved_heap(fb[0], fb[1]) != 1 ||
			    (data[0].size && (u64)fb[0] < (u64)pmem[0] + pmem[1] &&
			     (u64)pmem[0] < (u64)fb[0] + fb[1]))
				goto put_dev;
			data[2].base = fb[0];
			data[2].size = fb[1];
			n++;
		}
	}
	for (i = 0; i < n; i++) {
		if (data[i].size && !xgb35_pages_reserved(&data[i])) {
			rc = -EINVAL;
			goto destroy;
		}
		heaps[i] = ion_heap_create(&data[i]);
		if (IS_ERR(heaps[i])) {
			rc = PTR_ERR(heaps[i]);
			goto destroy;
		}
	}
	dev = ion_device_create(owl_ion_ioctl);
	if (IS_ERR_OR_NULL(dev)) {
		rc = dev ? PTR_ERR(dev) : -ENOMEM;
		goto destroy;
	}
	for (i = 0; i < n; i++)
		ion_device_add_heap(dev, heaps[i]);
	owl_ion_device = dev;
	pr_info("XGB35 ION: PMEM=%s, system heap enabled\n",
		data[0].size ? "reserved carveout" : "shared CMA");
	of_node_put(np);
	return 0; /* The built-in heaps retain pdev for the lifetime of the kernel. */
destroy:
	while (i)
		ion_heap_destroy(heaps[--i]);
put_dev:
	put_device(&pdev->dev);
put_node:
	of_node_put(np);
	pr_err("XGB35 ION: initialization failed (%d)\n", rc);
	return rc;
}
subsys_initcall(xgb35_ion_init);
