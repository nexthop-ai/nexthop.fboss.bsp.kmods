// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2025 Nexthop Systems Inc.

#include <linux/kernel.h>
#include "nh_platform.h"

const char *const nh_led_rg_color_names[NH_LED_BICOLOR_NUM_COLORS] = {
	[NH_LED_BICOLOR_FAIL] = "red",
	[NH_LED_BICOLOR_GOOD] = "green",
};

const char *const nh_led_ocp_color_names[NH_LED_BICOLOR_NUM_COLORS] = {
	[NH_LED_BICOLOR_FAIL] = "amber",
	[NH_LED_BICOLOR_GOOD] = "blue",
};

extern const struct nh_platform_cfg nh_platform_cf2;
extern const struct nh_platform_cfg nh_platform_m4061nhp;
extern const struct nh_platform_cfg nh_platform_m4062nhp_fpga0;
extern const struct nh_platform_cfg nh_platform_m4062nhp_fpga1;
extern const struct nh_platform_cfg nh_platform_m4340nhp;

static const struct nh_platform_cfg *const nh_platforms[] = {
	&nh_platform_cf2,
	&nh_platform_m4061nhp,
	&nh_platform_m4062nhp_fpga0,
	&nh_platform_m4062nhp_fpga1,
	&nh_platform_m4340nhp,
};

const struct nh_platform_cfg *nh_get_platform(u16 device_id)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(nh_platforms); i++)
		if (nh_platforms[i]->device_id == device_id)
			return nh_platforms[i];
	return NULL;
}
