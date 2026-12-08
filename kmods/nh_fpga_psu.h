// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2026 Nexthop Systems Inc.

#ifndef _NH_FPGA_PSU_H_
#define _NH_FPGA_PSU_H_

#include <linux/types.h>

struct nh_platform_cfg;

/*
 * Sentinel for a not-yet-characterized PSU-present register: the driver
 * stays idle (probe returns -ENODEV) rather than read an unknown register
 * and report bogus presence. Set the real offset to enable.
 */
#define NH_FPGA_PSU_OFFSET_UNSET 0xFFFFFFFFU

/*
 * Firmware-version read for PSUs sitting behind the FPGA I2C mux.
 *
 * The transfer goes through the mux child adapter registered by nh_fpga_mux,
 * so the channel select and bus locking are handled by the i2c.
 *
 * logical_master: index of the parent I2C master within the FPGA's I2C CSR
 *   block.
 * mux_channels: per-PSU mux channel, indexed by PSU slot. Must have
 *   psu_present_cfg.num_psus entries.
 * device_addr: PMBus slave address.
 * version_reg: PMBus FW revision register.
 * read_len: total bytes to read from version_reg.
 * payload_offset: index of the first version byte. Set to 1 for devices that
 *   answer with an SMBus-block-style leading byte count.
 */
struct psu_fw_cfg {
	u8 logical_master;
	const u8 *mux_channels;
	u16 device_addr;
	u8 version_reg;
	u8 read_len;
	u8 payload_offset;
};

/*
 * One PSU's bits in the status register. present is required. The others are
 * optional: leave one at 0 if the FPGA doesn't report it, and then it must be
 * 0 for every PSU.
 *
 * vin_ok / pwr_ok: active high. Add psu<N>_vin_ok / psu<N>_pwr_ok, and
 * psu<N>_ok (present && vin_ok && pwr_ok) when both set.
 *
 * alert_l: SMBALERT_L (0 = alert). Adds psu<N>_alert_l, which reads 1 for an
 * empty bay. CRPS PSUs can latch SMBALERT# until their PAGE 1 status is
 * cleared, so a read that finds the alert asserted also sends that clear and
 * the file follows the live condition. Needs fw_cfg for the PSU's I2C address.
 */
struct psu_status_bits {
	u32 present;
	u32 vin_ok;
	u32 pwr_ok;
	u32 alert_l;
};

/*
 * Per-platform layout of the PSU status register.
 *
 * A single 32-bit register within the aux device's CSR block carries the
 * status bits of every PSU. The CSR block base is set by the
 * fpgaIpBlockConfig csrOffset in platform_manager.json; present_reg_offset is
 * relative to that base.
 *
 * num_psus: number of entries in psus.
 *
 * active_low: when true the present bit reads 0 for "present", so the driver
 * inverts it before reporting.
 *
 * psus: indexed by PSU number - 1.
 */
struct psu_present_cfg {
	u32 present_reg_offset;
	u8 num_psus;
	bool active_low;
	const struct psu_status_bits *psus;
	const struct psu_fw_cfg *fw_cfg;
};

#endif /* _NH_FPGA_PSU_H_ */
