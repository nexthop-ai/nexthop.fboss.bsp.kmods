// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2026 Nexthop Systems Inc.

#include <linux/module.h>
#include <linux/auxiliary_bus.h>
#include <linux/sysfs.h>
#include <linux/i2c.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/mutex.h>
#include <linux/pci.h>
#include <linux/hwmon.h>
#include "nh_fpga_fbiob.h"
#include "nh_fpga_i2c_mux.h"
#include "nh_fpga_psu.h"
#include "platform/nh_platform.h"

#define DRIVER_NAME "nh_fpga_psu"
#define DRIVER_VERSION "0.1"

/* Bounds the on-stack read buffer; platform read_len is checked against it. */
#define PSU_FW_MAX_READ_LEN 8

/* Version is major.minor_primary.minor_secondary, one byte each. */
#define PSU_FW_VERSION_BYTES 3

#define PMBUS_PAGE_PLUS_WRITE 0x05
#define PMBUS_STATUS_IOUT 0x7B
#define PMBUS_STATUS_INPUT 0x7C
#define PMBUS_STATUS_TEMPERATURE 0x7D

/* Status instance that drives SMBALERT# on CRPS supplies. */
#define PSU_ALERT_PAGE 1
#define PSU_ALERT_REARM_INTERVAL HZ
#define PSU_ALERT_REARM_RETRY (10 * HZ)

struct nh_fpga_psu {
	struct auxiliary_device *aux_dev;
	struct device *hwmon_dev;
	void __iomem *base;
	struct pci_dev *pdev;
	const struct psu_present_cfg *cfg;
	bool has_vin_ok;
	bool has_pwr_ok;
	bool has_alert_l;
	unsigned long *alert_clear_not_before;
	struct mutex alert_rearm_lock;
	/* Per-PSU attrs are allocated via devm at probe time, sized to
	 * cfg->num_psus.
	 * No static cap array needed.
	 */
	struct attribute_group group;
	const struct attribute_group *groups[2];
};

static int psu_attr_to_index(const char *name)
{
	int psu_num;

	if (sscanf(name, "psu%d", &psu_num) != 1)
		return -EINVAL;
	return psu_num - 1;
}

static bool nh_fpga_psu_reg_present(struct nh_fpga_psu *p, u32 reg, int idx)
{
	bool present = !!(reg & p->cfg->psus[idx].present);

	return p->cfg->active_low ? !present : present;
}

static bool nh_fpga_psu_is_present(struct nh_fpga_psu *p, int idx)
{
	return nh_fpga_psu_reg_present(
		p, ioread32(p->base + p->cfg->present_reg_offset), idx);
}

/*
 * The PSU lives on a mux child adapter registered by nh_fpga_mux, which handles
 * the channel select and bus locking.
 */
static int nh_fpga_psu_read_fw_raw(struct nh_fpga_psu *p, int idx, u8 *raw)
{
	const struct psu_fw_cfg *fw = p->cfg->fw_cfg;
	u8 cmd = fw->version_reg;
	struct i2c_msg msgs[] = {
		{
			.addr = fw->device_addr,
			.flags = 0,
			.len = 1,
			.buf = &cmd,
		},
		{
			.addr = fw->device_addr,
			.flags = I2C_M_RD,
			.len = fw->read_len,
			.buf = raw,
		},
	};
	int ret;

	ret = nh_fpga_mux_channel_xfer(p->pdev, fw->logical_master,
				       fw->mux_channels[idx], msgs,
				       ARRAY_SIZE(msgs));

	return ret == ARRAY_SIZE(msgs) ? 0 : (ret < 0 ? ret : -EIO);
}

static ssize_t psu_present_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct nh_fpga_psu *p = dev_get_drvdata(dev);
	int idx;

	idx = psu_attr_to_index(attr->attr.name);
	if (idx < 0 || idx >= p->cfg->num_psus)
		return -EINVAL;

	/* 1 for present, 0 for absent (FBOSS convention) */
	return sysfs_emit(buf, "%d\n", nh_fpga_psu_is_present(p, idx) ? 1 : 0);
}

static ssize_t psu_vin_ok_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct nh_fpga_psu *p = dev_get_drvdata(dev);
	u32 reg;
	int idx;

	idx = psu_attr_to_index(attr->attr.name);
	if (idx < 0 || idx >= p->cfg->num_psus)
		return -EINVAL;

	reg = ioread32(p->base + p->cfg->present_reg_offset);
	return sysfs_emit(buf, "%d\n", !!(reg & p->cfg->psus[idx].vin_ok));
}

static ssize_t psu_pwr_ok_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct nh_fpga_psu *p = dev_get_drvdata(dev);
	u32 reg;
	int idx;

	idx = psu_attr_to_index(attr->attr.name);
	if (idx < 0 || idx >= p->cfg->num_psus)
		return -EINVAL;

	reg = ioread32(p->base + p->cfg->present_reg_offset);
	return sysfs_emit(buf, "%d\n", !!(reg & p->cfg->psus[idx].pwr_ok));
}

/* One register read, so all three bits come from the same sample. */
static ssize_t psu_ok_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct nh_fpga_psu *p = dev_get_drvdata(dev);
	u32 reg;
	int idx;

	idx = psu_attr_to_index(attr->attr.name);
	if (idx < 0 || idx >= p->cfg->num_psus)
		return -EINVAL;

	reg = ioread32(p->base + p->cfg->present_reg_offset);
	return sysfs_emit(buf, "%d\n",
			  nh_fpga_psu_reg_present(p, reg, idx) &&
				  (reg & p->cfg->psus[idx].vin_ok) &&
				  (reg & p->cfg->psus[idx].pwr_ok));
}

/*
 * The PSU holds SMBALERT# low until its PAGE 1 status bits are cleared, and
 * rejects the clear while the condition persists. These are the registers the
 * CRPS default PAGE 1 SMBALERT_MASK lets through. Some PSUs reject
 * CLEAR_FAULTS through PAGE_PLUS_WRITE, so clear each register instead.
 */
static void nh_fpga_psu_rearm_alert(struct nh_fpga_psu *p, int idx)
{
	static const u8 status_cmds[] = { PMBUS_STATUS_IOUT, PMBUS_STATUS_INPUT,
					  PMBUS_STATUS_TEMPERATURE };
	const struct psu_fw_cfg *fw = p->cfg->fw_cfg;
	unsigned long delay = PSU_ALERT_REARM_INTERVAL;
	int i;

	/*
	 * A transfer can take seconds to time out; don't queue behind one. The
	 * lock is shared by all PSUs, which sit behind the same master anyway.
	 */
	if (!mutex_trylock(&p->alert_rearm_lock))
		return;
	if (time_before(jiffies, p->alert_clear_not_before[idx]))
		goto out;

	for (i = 0; i < ARRAY_SIZE(status_cmds); i++) {
		u8 buf[] = { PMBUS_PAGE_PLUS_WRITE, 3, PSU_ALERT_PAGE,
			     status_cmds[i], 0xFF };
		struct i2c_msg msg = {
			.addr = fw->device_addr,
			.len = sizeof(buf),
			.buf = buf,
		};

		if (nh_fpga_mux_channel_xfer(p->pdev, fw->logical_master,
					     fw->mux_channels[idx], &msg,
					     1) != 1) {
			/* Don't stall every read on a dead bus. */
			delay = PSU_ALERT_REARM_RETRY;
			break;
		}
	}
	p->alert_clear_not_before[idx] = jiffies + delay;
out:
	mutex_unlock(&p->alert_rearm_lock);
}

static ssize_t psu_alert_l_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct nh_fpga_psu *p = dev_get_drvdata(dev);
	bool alert_l;
	u32 reg;
	int idx;

	idx = psu_attr_to_index(attr->attr.name);
	if (idx < 0 || idx >= p->cfg->num_psus)
		return -EINVAL;

	reg = ioread32(p->base + p->cfg->present_reg_offset);
	/* Nothing drives the pin in an empty bay. */
	if (!nh_fpga_psu_reg_present(p, reg, idx))
		return sysfs_emit(buf, "1\n");

	alert_l = reg & p->cfg->psus[idx].alert_l;
	if (!alert_l)
		nh_fpga_psu_rearm_alert(p, idx);

	return sysfs_emit(buf, "%d\n", alert_l);
}

static ssize_t psu_fw_version_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct nh_fpga_psu *p = dev_get_drvdata(dev);
	u8 raw[PSU_FW_MAX_READ_LEN] = { 0 };
	const u8 *ver;
	int idx, ret;

	idx = psu_attr_to_index(attr->attr.name);
	if (idx < 0 || idx >= p->cfg->num_psus)
		return -EINVAL;

	/*
	 * An empty slot is normal, and fw_util turns any failed version read
	 * into a failure of the whole run, so report a sentinel rather than
	 * an errno.
	 */
	if (!nh_fpga_psu_is_present(p, idx))
		return sysfs_emit(buf, "n/a\n");

	ret = nh_fpga_psu_read_fw_raw(p, idx, raw);
	if (ret)
		return ret;

	ver = raw + p->cfg->fw_cfg->payload_offset;
	return sysfs_emit(buf, "%u.%u.%u\n", ver[2] & 0x7f, ver[1], ver[0]);
}

static int nh_fpga_psu_check_fw_cfg(struct device *dev,
				    const struct psu_fw_cfg *fw)
{
	if (!fw->mux_channels) {
		dev_err(dev, "PSU FW config has no mux channel map\n");
		return -EINVAL;
	}

	if (fw->read_len > PSU_FW_MAX_READ_LEN ||
	    fw->read_len < fw->payload_offset + PSU_FW_VERSION_BYTES) {
		dev_err(dev, "PSU FW config read_len %u out of range\n",
			fw->read_len);
		return -EINVAL;
	}

	return 0;
}

/* An optional bit is set for every PSU or for none, so PSU1 decides. */
static int nh_fpga_psu_check_bits(struct device *dev, struct nh_fpga_psu *p)
{
	const struct psu_status_bits *b = p->cfg->psus;
	int i;

	if (!b) {
		dev_err(dev, "PSU config has no status bits\n");
		return -EINVAL;
	}

	p->has_vin_ok = b[0].vin_ok;
	p->has_pwr_ok = b[0].pwr_ok;
	p->has_alert_l = b[0].alert_l;

	for (i = 0; i < p->cfg->num_psus; i++) {
		if (!b[i].present || !b[i].vin_ok != !p->has_vin_ok ||
		    !b[i].pwr_ok != !p->has_pwr_ok ||
		    !b[i].alert_l != !p->has_alert_l) {
			dev_err(dev,
				"PSU%d status bits missing or unlike PSU1's\n",
				i + 1);
			return -EINVAL;
		}
	}

	return 0;
}

static int nh_fpga_psu_init_attr(
	struct device *dev, struct device_attribute *attr, int psu_num,
	const char *suffix,
	ssize_t (*show)(struct device *, struct device_attribute *, char *))
{
	attr->attr.name =
		devm_kasprintf(dev, GFP_KERNEL, "psu%d_%s", psu_num, suffix);
	if (!attr->attr.name)
		return -ENOMEM;
	sysfs_attr_init(&attr->attr);
	attr->attr.mode = 0444;
	attr->show = show;
	return 0;
}

static int nh_fpga_psu_probe(struct auxiliary_device *aux_dev,
			     const struct auxiliary_device_id *id)
{
	struct nh_fpga_aux_dev *fpga_aux_dev;
	const struct nh_platform_cfg *platform_cfg;
	struct nh_fpga_psu *p;
	u16 device_id;
	int i, ret;

	fpga_aux_dev = container_of(aux_dev, struct nh_fpga_aux_dev, aux_dev);
	device_id = fpga_aux_dev->parent->pdev->device;

	platform_cfg = nh_get_platform(device_id);
	if (!platform_cfg || !platform_cfg->psu_present_cfg) {
		dev_err(&aux_dev->dev,
			"No PSU present config for device ID: 0x%04x\n",
			device_id);
		return -ENODEV;
	}

	if (platform_cfg->psu_present_cfg->present_reg_offset ==
	    NH_FPGA_PSU_OFFSET_UNSET) {
		dev_warn(
			&aux_dev->dev,
			"PSU-present register not yet characterized for 0x%04x; driver idle\n",
			device_id);
		return -ENODEV;
	}

	p = devm_kzalloc(&aux_dev->dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;

	p->aux_dev = aux_dev;
	p->base = fpga_aux_dev->csr_base;
	p->pdev = fpga_aux_dev->parent->pdev;
	p->cfg = platform_cfg->psu_present_cfg;

	if (p->cfg->num_psus == 0) {
		dev_err(&aux_dev->dev, "num_psus is zero in platform config\n");
		return -EINVAL;
	}

	ret = nh_fpga_psu_check_bits(&aux_dev->dev, p);
	if (ret)
		return ret;

	if (p->cfg->fw_cfg) {
		ret = nh_fpga_psu_check_fw_cfg(&aux_dev->dev, p->cfg->fw_cfg);
		if (ret)
			return ret;
	}

	if (p->has_alert_l && !p->cfg->fw_cfg) {
		dev_err(&aux_dev->dev, "alert_l bits need fw_cfg\n");
		return -EINVAL;
	}

	if (p->has_alert_l) {
		mutex_init(&p->alert_rearm_lock);
		p->alert_clear_not_before = devm_kcalloc(
			&aux_dev->dev, p->cfg->num_psus,
			sizeof(*p->alert_clear_not_before), GFP_KERNEL);
		if (!p->alert_clear_not_before)
			return -ENOMEM;
		for (i = 0; i < p->cfg->num_psus; i++)
			p->alert_clear_not_before[i] = jiffies;
	}

	/* Build per-PSU attrs dynamically, no static cap array needed.
	 * All allocations are devm. */
	{
		const struct {
			const char *suffix;
			ssize_t (*show)(struct device *dev,
					struct device_attribute *attr,
					char *buf);
			bool enabled;
		} psu_attrs[] = {
			{ "present", psu_present_show, true },
			{ "fw_version", psu_fw_version_show, !!p->cfg->fw_cfg },
			{ "vin_ok", psu_vin_ok_show, p->has_vin_ok },
			{ "pwr_ok", psu_pwr_ok_show, p->has_pwr_ok },
			{ "ok", psu_ok_show, p->has_vin_ok && p->has_pwr_ok },
			{ "alert_l", psu_alert_l_show, p->has_alert_l },
		};
		struct device_attribute *attrs;
		struct attribute **attr_ptrs;
		int attrs_per_psu = 0;
		int num_attrs;
		int attr_idx = 0;
		size_t j;

		for (j = 0; j < ARRAY_SIZE(psu_attrs); j++)
			attrs_per_psu += psu_attrs[j].enabled;
		num_attrs = p->cfg->num_psus * attrs_per_psu;

		attrs = devm_kcalloc(&aux_dev->dev, num_attrs, sizeof(*attrs),
				     GFP_KERNEL);
		attr_ptrs = devm_kcalloc(&aux_dev->dev, num_attrs + 1,
					 sizeof(*attr_ptrs), GFP_KERNEL);
		if (!attrs || !attr_ptrs)
			return -ENOMEM;

		for (i = 0; i < p->cfg->num_psus; i++) {
			for (j = 0; j < ARRAY_SIZE(psu_attrs); j++) {
				if (!psu_attrs[j].enabled)
					continue;

				ret = nh_fpga_psu_init_attr(
					&aux_dev->dev, &attrs[attr_idx], i + 1,
					psu_attrs[j].suffix, psu_attrs[j].show);
				if (ret)
					return ret;
				attr_ptrs[attr_idx] = &attrs[attr_idx].attr;
				attr_idx++;
			}
		}
		attr_ptrs[attr_idx] = NULL;
		p->group.attrs = attr_ptrs;
	}
	p->groups[0] = &p->group;
	p->groups[1] = NULL;

	auxiliary_set_drvdata(aux_dev, p);

	/* Register via hwmon so the psu<N>_present attrs land under a hwmon[N]
	 * subdir, which is where platform_manager's /run/devmap/sensors
	 * resolver (resolveSensorPath) looks.
	 */
	p->hwmon_dev = devm_hwmon_device_register_with_groups(
		&aux_dev->dev, "nh_fpga_psu", p, p->groups);
	if (IS_ERR(p->hwmon_dev)) {
		dev_err(&aux_dev->dev, "Failed to register hwmon device: %ld\n",
			PTR_ERR(p->hwmon_dev));
		return PTR_ERR(p->hwmon_dev);
	}

	dev_info(
		&aux_dev->dev,
		"NH FPGA PSU driver registered (%u PSUs, fw version %s, input/power-good status %s)\n",
		p->cfg->num_psus, p->cfg->fw_cfg ? "enabled" : "disabled",
		(p->has_vin_ok || p->has_pwr_ok) ? "enabled" : "disabled");
	return 0;
}

static void nh_fpga_psu_remove(struct auxiliary_device *aux_dev)
{
	auxiliary_set_drvdata(aux_dev, NULL);
	dev_info(&aux_dev->dev, "NH FPGA PSU presence driver removed\n");
}

static const struct auxiliary_device_id nh_fpga_psu_aux_id_table[] = {
	{
		.name = "fbiob_pci.psu_present",
	},
	{},
};
MODULE_DEVICE_TABLE(auxiliary, nh_fpga_psu_aux_id_table);

static struct auxiliary_driver nh_fpga_psu_aux_driver = {
	.name = DRIVER_NAME,
	.probe = nh_fpga_psu_probe,
	.remove = nh_fpga_psu_remove,
	.id_table = nh_fpga_psu_aux_id_table,
};

static int __init nh_fpga_psu_init_module(void)
{
	int ret;

	pr_info("NH FPGA PSU presence driver v%s loading\n", DRIVER_VERSION);

	ret = auxiliary_driver_register(&nh_fpga_psu_aux_driver);
	if (ret) {
		pr_err("Failed to register auxiliary driver: %d\n", ret);
		return ret;
	}

	pr_info("NH FPGA PSU presence driver loaded successfully\n");
	return 0;
}

static void __exit nh_fpga_psu_exit_module(void)
{
	pr_info("NH FPGA PSU presence driver unloading\n");
	auxiliary_driver_unregister(&nh_fpga_psu_aux_driver);
}

module_init(nh_fpga_psu_init_module);
module_exit(nh_fpga_psu_exit_module);

MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("Maisey Perelonia <maisey@nexthop.ai>");
MODULE_DESCRIPTION("Nexthop FPGA PSU Presence Driver");
MODULE_VERSION(DRIVER_VERSION);
