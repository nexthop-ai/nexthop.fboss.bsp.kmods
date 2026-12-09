/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (c) 2025 Nexthop Systems Inc. */

#ifndef _NH_PLATFORM_H_
#define _NH_PLATFORM_H_

#include <linux/types.h>
#include <linux/pci.h>

/* PCI Vendor/Device IDs for NH FPGA platforms */
#define NH_FPGA_VENDOR_XILINX 0x10ee
#define NH_FPGA_DEVICE_CF2 0x7016
#define NH_FPGA_DEVICE_M4062NHP_FPGA0 0x7018
#define NH_FPGA_DEVICE_M4062NHP_FPGA1 0x7019
#define NH_FPGA_DEVICE_M4061NHP 0x7022
#define NH_FPGA_DEVICE_M4340NHP 0x7024

static const struct pci_device_id nh_fpga_pci_ids[] = {
	{ PCI_DEVICE(NH_FPGA_VENDOR_XILINX, NH_FPGA_DEVICE_CF2) },
	{ PCI_DEVICE(NH_FPGA_VENDOR_XILINX, NH_FPGA_DEVICE_M4062NHP_FPGA0) },
	{ PCI_DEVICE(NH_FPGA_VENDOR_XILINX, NH_FPGA_DEVICE_M4062NHP_FPGA1) },
	{ PCI_DEVICE(NH_FPGA_VENDOR_XILINX, NH_FPGA_DEVICE_M4061NHP) },
	{ PCI_DEVICE(NH_FPGA_VENDOR_XILINX, NH_FPGA_DEVICE_M4340NHP) },
	{ 0 }
};

/* Pull in subsystem struct definitions. These headers contain only
 * type/enum/macro definitions — no static data. */
#include "../nh_fpga_led_core.h"
#include "../nh_fpga_fan.h"
#include "../nh_fpga_port_led.h"
#include "../nh_xcvr_ctrl.h"
#include "../nh_fpga_i2c_masters.h"
#include "../nh_fpga_asic_temp.h"
#include "../nh_fpga_psu.h"
#include "../nh_fpga_irq.h"
#include "../nh_fpga_flash_sel.h"
#include "../nh_fpga_asic_pwr.h"

/* Common LED color indices for bicolor system LEDs */
enum nh_led_bicolor {
	NH_LED_BICOLOR_FAIL = 0, /* Amber/red - failure/fault state */
	NH_LED_BICOLOR_GOOD = 1, /* Blue/green - good/operational state */
	NH_LED_BICOLOR_NUM_COLORS
};

/* Shared color names for red/green bicolor LEDs */
extern const char *const nh_led_rg_color_names[NH_LED_BICOLOR_NUM_COLORS];

/* Shared color names for OCP-style amber/blue bicolor LEDs */
extern const char *const nh_led_ocp_color_names[NH_LED_BICOLOR_NUM_COLORS];

/**
 * struct nh_platform_cfg - All per-SKU data aggregated in one place.
 *
 * Fields are NULL/0 for subsystems not present on a given platform.
 * Drivers must check for NULL before dereferencing subsystem pointers.
 */
struct nh_platform_cfg {
	u16 device_id;
	const char *name;

	/* LED subsystem (PSU/FAN/SYS LEDs) */
	const struct nh_led_core_config *led_core_cfg;

	/* Fan/PWM subsystem */
	const struct fan_card_status_addr *fan_cfg;

	/* Port LED subsystem */
	const struct port_led_color_addr
		*port_led_cfg; /* array[PORT_LED_NUM_COLORS] */

	u32 num_ports_per_led;

	/* When true, one aux device registers both color channels of a port's
	 * LED (named port<id>_led1). When false, led_idx selects a single color
	 * (1 = blue, 2 = amber). */
	bool dual_color_per_led;

	/* Optional physical-LED-number -> transceiver id remap for the port LED
	 * sysfs name (port<id>_led). NULL names the node by port_num directly. */
	const u32 *led_to_id;
	u32 led_to_id_len;

	/* Transceiver control subsystem */
	const struct xcvr_ctrl_config *xcvr_cfg;

	/* I2C mux subsystem */
	const struct mux_config *mux_cfg;
	int mux_count;

	/* ASIC temperature subsystem */
	const struct asic_temp_config *asic_temp_cfg;

	/* PSU presence subsystem */
	const struct psu_present_cfg *psu_present_cfg;
	/* Interrupt topology (i2c-xiic); NULL if unsupported. */
	const struct nh_fpga_irq_cfg *irq_cfg;

	/* Switch card config-flash mux; NULL if this FPGA has none. */
	const struct nh_flash_sel_cfg *flash_sel_cfg;

	/* Switch ASIC power control; NULL if this FPGA has none. */
	const struct nh_asic_pwr_cfg *asic_pwr_cfg;
};

/**
 * nh_get_platform - Look up the platform descriptor for a PCI device ID.
 * @device_id: PCI device ID from pdev->device
 *
 * Returns a pointer to the read-only platform descriptor, or NULL if the
 * device ID is not recognised. Callers must check for NULL.
 *
 * This function is compiled into each module that uses it (not exported
 * via EXPORT_SYMBOL).
 */
const struct nh_platform_cfg *nh_get_platform(u16 device_id);

#endif /* _NH_PLATFORM_H_ */
