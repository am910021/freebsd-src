/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Fang, Wei-Xiang (Yuri) <am910021@gmail.com>
 */

#ifndef _RK3588_USBDP_DP_H_
#define _RK3588_USBDP_DP_H_

/* Logical DP lanes 0..3 use physical lanes {2,3,1,0} or {0,1,3,2}. */
static inline unsigned
rk3588_usbdp_dp_route(int flip, int shared)
{

	return (shared ? (flip ? 0x0304 : 0x0040) :
	    (flip ? 0x03b4 : 0x004b));
}

static inline unsigned
rk3588_usbdp_dp_mask(int flip, int shared)
{

	return (shared ? (flip ? 3 : 12) : 15);
}

static inline unsigned
rk3588_usbdp_hpd_word(int high)
{

	/* Mask HPD source selector and level, select the software HPD source. */
	return (0x0c000400 | (high ? 0x800 : 0));
}

static inline int
rk3588_usbdp_rbr_drive_index(unsigned swing, unsigned pre)
{

	if (swing > 3 || pre > 3 || swing + pre > 3)
		return (-1);
	return (swing * (9 - swing) / 2 + pre);
}

static inline unsigned
rk3588_usbdp_dp_lane(int flip, unsigned logical)
{
	static const unsigned lanes[2][4] = { { 2, 3, 1, 0 }, { 0, 1, 3, 2 } };

	return (logical < 4 ? lanes[flip != 0][logical] : 4);
}

#ifdef _KERNEL
#include <sys/bus.h>
int rk3588_usbdp_dp_set_drive(device_t dev, const uint8_t drive[4]);
int rk3588_usbdp_dp_set_rate(device_t dev, unsigned rate);
unsigned rk3588_usbdp_dp_lane_count(device_t dev);
bool rk3588_usbdp_dp_ready(device_t dev);
int rk3588_usbdp_dp_register(device_t phy,
    int (*handler)(void *, bool, bool), void *arg);
#endif

#endif
