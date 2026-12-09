// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2026 Nexthop Systems Inc.

#ifndef _NH_FPGA_ASIC_PWR_H_
#define _NH_FPGA_ASIC_PWR_H_

#include <linux/types.h>

struct attribute_group;

/*
 * Dataplane power enable: while pwr_on_bit of reg (a BAR0 offset) is 0 the
 * power sequencer holds the switch ASIC and port rails off.
 */
struct nh_asic_pwr_cfg {
	u32 reg;
	u8 pwr_on_bit;
};

extern const struct attribute_group *nh_fpga_asic_pwr_groups[];

#endif /* _NH_FPGA_ASIC_PWR_H_ */
