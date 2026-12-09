// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2026 Nexthop Systems Inc.

#include <linux/bits.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/kstrtox.h>
#include <linux/mutex.h>
#include <linux/pci.h>
#include <linux/sysfs.h>
#include "nh_fpga_fbiob.h"
#include "platform/nh_platform.h"

static const struct nh_asic_pwr_cfg *nh_fpga_asic_pwr_cfg(struct device *dev)
{
	const struct nh_platform_cfg *platform_cfg =
		nh_get_platform(to_pci_dev(dev)->device);

	return platform_cfg ? platform_cfg->asic_pwr_cfg : NULL;
}

static ssize_t asic_pwr_off_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	const struct nh_asic_pwr_cfg *cfg = nh_fpga_asic_pwr_cfg(dev);
	struct nh_fpga_pci_dev *fbiob_dev = dev_get_drvdata(dev);
	u32 v = ioread32(fbiob_dev->mmio_base + cfg->reg);

	return sysfs_emit(buf, "%d\n", !(v & BIT(cfg->pwr_on_bit)));
}

static ssize_t asic_pwr_off_store(struct device *dev,
				  struct device_attribute *attr,
				  const char *buf, size_t count)
{
	const struct nh_asic_pwr_cfg *cfg = nh_fpga_asic_pwr_cfg(dev);
	struct nh_fpga_pci_dev *fbiob_dev = dev_get_drvdata(dev);
	void __iomem *reg = fbiob_dev->mmio_base + cfg->reg;
	bool off;
	u32 v;
	int ret;

	ret = kstrtobool(buf, &off);
	if (ret)
		return ret;

	mutex_lock(&fbiob_dev->asic_pwr_lock);
	v = ioread32(reg);
	if (off)
		v &= ~BIT(cfg->pwr_on_bit);
	else
		v |= BIT(cfg->pwr_on_bit);
	iowrite32(v, reg);
	mutex_unlock(&fbiob_dev->asic_pwr_lock);

	return count;
}
static DEVICE_ATTR_RW(asic_pwr_off);

static umode_t nh_fpga_asic_pwr_is_visible(struct kobject *kobj,
					   struct attribute *attr, int n)
{
	return nh_fpga_asic_pwr_cfg(kobj_to_dev(kobj)) ? attr->mode : 0;
}

static struct attribute *nh_fpga_asic_pwr_attrs[] = {
	&dev_attr_asic_pwr_off.attr,
	NULL,
};

static const struct attribute_group nh_fpga_asic_pwr_group = {
	.attrs = nh_fpga_asic_pwr_attrs,
	.is_visible = nh_fpga_asic_pwr_is_visible,
};

const struct attribute_group *nh_fpga_asic_pwr_groups[] = {
	&nh_fpga_asic_pwr_group,
	NULL,
};
