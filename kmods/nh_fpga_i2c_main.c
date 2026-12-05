// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2025 Nexthop Systems Inc.

#include <linux/module.h>
#include <linux/auxiliary_bus.h>
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/kernel.h>
#include <linux/pci.h>
#include <linux/slab.h>
#include <linux/stdarg.h>
#include <linux/string.h>

#include "nh_fpga_fbiob.h"
#include "nh_fpga_i2c.h"
#include "nh_fpga_i2c_mux.h"
#include "nh_fpga_i2c_masters.h"
#include "platform/nh_platform.h"

#define DRIVER_NAME "nh_fpga_i2c"
#define DRIVER_VERSION "1.0"

/*
 * I2C master controllers occupy a contiguous block of the FPGA CSR space,
 * starting at NH_FPGA_I2C_BLOCK_BASE with one controller every
 * NH_FPGA_I2C_MASTER_STRIDE bytes. A controller's logical master index is its
 * position in that block, which is what mux_config.logical_master encodes.
 * These values are consistent across all supported SKUs.
 */
#define NH_FPGA_I2C_BLOCK_BASE 0x40000
#define NH_FPGA_I2C_MASTER_STRIDE 0x200

static int configure_mux_support(struct nh_fpga_i2c *i2c,
				 struct nh_fpga_aux_dev *fpga_aux_dev,
				 struct auxiliary_device *aux_dev,
				 int master_id)
{
	u16 device_id = fpga_aux_dev->parent->pdev->device;
	u32 csr_offset = fpga_aux_dev->dev_info.csr_offset;
	int logical_master;
	const struct nh_platform_cfg *platform_cfg;
	int j;

	dev_dbg(&aux_dev->dev, "FPGA device ID: 0x%04x, Master ID: %d\n",
		device_id, master_id);

	i2c->num_mux_channels = 0;
	i2c->mux_reg = NULL;
	i2c->mux_client = NULL;

	/*
	 * Derive the logical master index from the controller's position in the
	 * FPGA CSR block, not from master_id. mux_config.logical_master is that
	 * positional index.
	 */
	if (csr_offset < NH_FPGA_I2C_BLOCK_BASE) {
		dev_dbg(&aux_dev->dev,
			"csr_offset 0x%x below i2c block base 0x%x — no mux\n",
			csr_offset, NH_FPGA_I2C_BLOCK_BASE);
		return 0;
	}
	if ((csr_offset - NH_FPGA_I2C_BLOCK_BASE) % NH_FPGA_I2C_MASTER_STRIDE) {
		dev_warn(
			&aux_dev->dev,
			"csr_offset 0x%x not aligned to master stride 0x%x — no mux\n",
			csr_offset, NH_FPGA_I2C_MASTER_STRIDE);
		return 0;
	}
	logical_master = (csr_offset - NH_FPGA_I2C_BLOCK_BASE) /
			 NH_FPGA_I2C_MASTER_STRIDE;

	platform_cfg = nh_get_platform(device_id);
	if (!platform_cfg) {
		dev_warn(&aux_dev->dev,
			 "Unknown device 0x%04x — no mux support\n", device_id);
		return 0;
	}

	if (!platform_cfg->mux_cfg) {
		dev_dbg(&aux_dev->dev, "%s: no mux support\n",
			platform_cfg->name);
		return 0;
	}

	for (j = 0; j < platform_cfg->mux_count; j++) {
		if (platform_cfg->mux_cfg[j].logical_master == logical_master) {
			i2c->num_mux_channels =
				platform_cfg->mux_cfg[j].num_channels;
			i2c->mux_reg = fpga_aux_dev->parent->mmio_base +
				       platform_cfg->mux_cfg[j].reg_offset;
			i2c->mux_pdata.mux_reg = i2c->mux_reg;
			i2c->mux_pdata.num_channels = i2c->num_mux_channels;
			/* Lets sibling drivers address a channel without
			 * parsing the adapter name, whose "#N" is a
			 * dynamically assigned auxiliary device id. */
			i2c->mux_pdata.pdev = fpga_aux_dev->parent->pdev;
			i2c->mux_pdata.logical_master = logical_master;
			dev_dbg(&aux_dev->dev,
				"%s master %d: %s, %d channels at offset 0x%04x\n",
				platform_cfg->name, logical_master,
				platform_cfg->mux_cfg[j].description,
				platform_cfg->mux_cfg[j].num_channels,
				platform_cfg->mux_cfg[j].reg_offset);
			return 0;
		}
	}

	dev_dbg(&aux_dev->dev, "%s master %d: no mux\n", platform_cfg->name,
		logical_master);
	return 0;
}

static void nh_fpga_i2c_log(struct fpga_axi_iic *axi_iic, int level,
			    const char *fmt, ...)
{
	struct nh_fpga_i2c *i2c =
		container_of(axi_iic, struct nh_fpga_i2c, axi_iic);
	va_list args;
	char buf[256];

	va_start(args, fmt);
	vsnprintf(buf, sizeof(buf), fmt, args);
	va_end(args);

	switch (level) {
	case AXI_IIC_LOG_ERR:
		dev_err(&i2c->aux_dev->dev, "%s", buf);
		break;
	case AXI_IIC_LOG_WARN:
		dev_warn(&i2c->aux_dev->dev, "%s", buf);
		break;
	case AXI_IIC_LOG_INFO:
		dev_info(&i2c->aux_dev->dev, "%s", buf);
		break;
	case AXI_IIC_LOG_DBG:
	default:
		dev_dbg(&i2c->aux_dev->dev, "%s", buf);
		break;
	}
}

static int fpga_axi_iic_access(struct i2c_adapter *adap, struct i2c_msg *msgs,
			       int num)
{
	struct nh_fpga_i2c *i2c = i2c_get_adapdata(adap);
	int ret, i;

	/* Dynamic mode needs the read length before the transfer starts. */
	for (i = 0; i < num; i++)
		if (msgs[i].flags & I2C_M_RECV_LEN)
			return -EOPNOTSUPP;

	dev_dbg(&adap->dev,
		"I2C transfer: %d messages, first addr=0x%02x, len=%d, flags=0x%x\n",
		num, msgs[0].addr, msgs[0].len, msgs[0].flags);

	ret = fpga_axi_iic_xfer(&i2c->axi_iic, msgs, num);

	dev_dbg(&adap->dev, "I2C transfer result: %d\n", ret);
	return ret;
}

/* SMBus block read as two transfers: read the length byte, then re-read
 * length + data (+ PEC). Everything else falls back to emulation. */
static s32 fpga_axi_iic_smbus_xfer(struct i2c_adapter *adap, u16 addr,
				   unsigned short flags, char read_write,
				   u8 command, int size,
				   union i2c_smbus_data *data)
{
	bool want_pec = flags & I2C_CLIENT_PEC;
	u8 rxbuf[I2C_SMBUS_BLOCK_MAX + 2];
	struct i2c_msg msgs[2] = {
		{ .addr = addr, .len = 1, .buf = &command },
		{ .addr = addr, .flags = I2C_M_RD, .len = 1, .buf = rxbuf },
	};
	u8 rxlen;
	int ret;

	if (size != I2C_SMBUS_BLOCK_DATA || read_write != I2C_SMBUS_READ)
		return -EOPNOTSUPP;

	ret = fpga_axi_iic_access(adap, msgs, 2);
	if (ret < 0)
		return ret;
	rxlen = rxbuf[0];
	if (rxlen == 0 || rxlen > I2C_SMBUS_BLOCK_MAX)
		return -EPROTO;

	msgs[1].len = rxlen + 1 + (want_pec ? 1 : 0);
	ret = fpga_axi_iic_access(adap, msgs, 2);
	if (ret < 0)
		return ret;
	if (rxbuf[0] != rxlen)
		return -EBADMSG;

	if (want_pec) {
		u8 hdr[] = { addr << 1, command, (addr << 1) | 1 };
		u8 crc = i2c_smbus_pec(0, hdr, sizeof(hdr));

		if (i2c_smbus_pec(crc, rxbuf, rxlen + 1) != rxbuf[rxlen + 1])
			return -EBADMSG;
	}

	data->block[0] = rxlen;
	memcpy(&data->block[1], &rxbuf[1], rxlen);
	return 0;
}

static u32 nh_fpga_i2c_func(struct i2c_adapter *adap)
{
	return fpga_axi_iic_func(adap) | I2C_FUNC_SMBUS_READ_BLOCK_DATA;
}

static const struct i2c_algorithm axi_iic_algorithm = {
	.master_xfer = fpga_axi_iic_access,
	.smbus_xfer = fpga_axi_iic_smbus_xfer,
	.functionality = nh_fpga_i2c_func,
};

/* The AXI IIC dynamic mode read byte count is an 8 bit field; larger
 * reads truncate modulo 256 and bit 8 collides with the START flag. */
static const struct i2c_adapter_quirks axi_iic_quirks = {
	.max_read_len = 255,
};

/* Instantiate the fpga-mux client at 0x71, a register-mapped pseudo-address. */
static int nh_fpga_i2c_add_mux(struct nh_fpga_i2c *i2c)
{
	struct i2c_board_info info = {
		I2C_BOARD_INFO("fpga-mux", 0x71),
		.platform_data = &i2c->mux_pdata,
	};
	struct i2c_client *client;

	client = i2c_new_client_device(&i2c->adapter, &info);
	if (IS_ERR(client))
		return PTR_ERR(client);

	i2c->mux_client = client;

	dev_info(&i2c->aux_dev->dev,
		 "Created FPGA mux device at 0x%02x with %d channels\n",
		 info.addr, i2c->num_mux_channels);
	return 0;
}

int nh_fpga_i2c_probe(struct auxiliary_device *aux_dev,
		      const struct auxiliary_device_id *id)
{
	struct nh_fpga_aux_dev *fpga_aux_dev;
	struct nh_fpga_i2c *i2c;
	int ret, master_id;

	fpga_aux_dev = container_of(aux_dev, struct nh_fpga_aux_dev, aux_dev);

	i2c = devm_kzalloc(&aux_dev->dev, sizeof(*i2c), GFP_KERNEL);
	if (!i2c)
		return -ENOMEM;

	i2c->aux_dev = aux_dev;
	master_id = fpga_aux_dev->dev_info.id.id;

	dev_info(&aux_dev->dev,
		 "Initializing I2C Master %d at offset 0x%x, base=%p\n",
		 master_id, fpga_aux_dev->dev_info.csr_offset,
		 fpga_aux_dev->csr_base);

	ret = configure_mux_support(i2c, fpga_aux_dev, aux_dev, master_id);
	if (ret) {
		dev_err(&aux_dev->dev, "Failed to configure mux support: %d\n",
			ret);
		return ret;
	}

	i2c->axi_iic.base = fpga_aux_dev->csr_base;
	i2c->axi_iic.log_func = nh_fpga_i2c_log;
	i2c->axi_iic.log_data = i2c;

	ret = fpga_axi_iic_init(&i2c->axi_iic);
	if (ret) {
		dev_err(&aux_dev->dev,
			"Failed to initialize I2C controller: %d\n", ret);
		return ret;
	}

	i2c->adapter.owner = THIS_MODULE;
	i2c->adapter.algo = &axi_iic_algorithm;
	i2c->adapter.quirks = &axi_iic_quirks;
	i2c->adapter.dev.parent = &aux_dev->dev;
	i2c->adapter.dev.of_node = aux_dev->dev.of_node;
	snprintf(i2c->adapter.name, sizeof(i2c->adapter.name),
		 "FPGA %s I2C Adapter #%d",
		 pci_name(fpga_aux_dev->parent->pdev), master_id);
	i2c_set_adapdata(&i2c->adapter, i2c);

	ret = devm_i2c_add_adapter(&aux_dev->dev, &i2c->adapter);
	if (ret) {
		dev_err(&aux_dev->dev, "Failed to add I2C adapter: %d\n", ret);
		return ret;
	}

	if (i2c->num_mux_channels > 0) {
		ret = nh_fpga_i2c_add_mux(i2c);
		if (ret) {
			dev_err(&aux_dev->dev,
				"Failed to create mux devices: %d\n", ret);
			return ret;
		}
		dev_info(&aux_dev->dev,
			 "Created I2C adapter with %d mux channels\n",
			 i2c->num_mux_channels);
	} else {
		dev_info(&aux_dev->dev,
			 "Created I2C adapter without mux support\n");
	}

	auxiliary_set_drvdata(aux_dev, i2c);

	dev_info(&aux_dev->dev, "FPGA I2C controller registered as %s\n",
		 i2c->adapter.name);

	return 0;
}

void nh_fpga_i2c_remove(struct auxiliary_device *aux_dev)
{
	struct nh_fpga_i2c *i2c = auxiliary_get_drvdata(aux_dev);

	if (!i2c) {
		dev_warn(&aux_dev->dev, "I2C remove: controller is NULL\n");
		return;
	}

	/* devm removes the adapter after this returns; drop its mux client first. */
	if (i2c->mux_client) {
		dev_info(&aux_dev->dev, "Removing mux client device\n");
		i2c_unregister_device(i2c->mux_client);
		i2c->mux_client = NULL;
	}

	auxiliary_set_drvdata(aux_dev, NULL);

	dev_info(&aux_dev->dev, "FPGA I2C controller removed\n");
}

static const struct auxiliary_device_id nh_fpga_i2c_aux_id_table[] = {
	{
		.name = "fbiob_pci.i2c_master",
	},
	{
		.name = "fbiob_pci.i2c_master_ext",
	},
	{},
};
MODULE_DEVICE_TABLE(auxiliary, nh_fpga_i2c_aux_id_table);

static struct auxiliary_driver nh_fpga_i2c_aux_driver = {
	.name = DRIVER_NAME,
	.probe = nh_fpga_i2c_probe,
	.remove = nh_fpga_i2c_remove,
	.id_table = nh_fpga_i2c_aux_id_table,
};

static int __init nh_fpga_i2c_init_module(void)
{
	int ret;

	pr_info("NH FPGA I2C driver v%s loading\n", DRIVER_VERSION);

	ret = auxiliary_driver_register(&nh_fpga_i2c_aux_driver);
	if (ret) {
		pr_err("Failed to register auxiliary driver: %d\n", ret);
		return ret;
	}

	pr_info("NH FPGA I2C driver loaded successfully\n");
	return 0;
}

static void __exit nh_fpga_i2c_exit_module(void)
{
	pr_info("NH FPGA I2C driver unloading\n");
	auxiliary_driver_unregister(&nh_fpga_i2c_aux_driver);
	pr_info("NH FPGA I2C driver unloaded\n");
}

module_init(nh_fpga_i2c_init_module);
module_exit(nh_fpga_i2c_exit_module);

MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("Arif Mohammad <marif@nexthop.ai>");
MODULE_DESCRIPTION("Nexthop FPGA I2C Controller Driver");
MODULE_VERSION(DRIVER_VERSION);
MODULE_SOFTDEP("pre: nh_fpga_mux");
