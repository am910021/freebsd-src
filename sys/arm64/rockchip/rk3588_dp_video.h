/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Fang, Wei-Xiang (Yuri) <am910021@gmail.com>
 */

#ifndef _RK3588_DP_VIDEO_H_
#define _RK3588_DP_VIDEO_H_

#define RK_DP_TEST_TU_THRESHOLD 40u
#define RK_DP_TEST_INPUT_POLARITY ((1u << 1) | (1u << 0))

struct rk3588_dp_test_mode {
	unsigned width, height, htotal, vtotal;
	unsigned hsync, hfront, vsync, vfront, clock;
};

static inline const struct rk3588_dp_test_mode *
rk3588_dp_test_mode(unsigned mode)
{
	static const struct rk3588_dp_test_mode modes[] = {
		{ 1920, 1080, 2200, 1125, 44, 88, 5, 4, 148500000 },
		{ 3840, 2160, 4400, 2250, 88, 176, 10, 8, 297000000 },
	};

	return (mode >= 1 && mode <= 2 ? &modes[mode - 1] : 0);
}

static inline unsigned
rk3588_dp_test_rate(unsigned lanes, unsigned max_rate, unsigned clock)
{
	static const unsigned rates[] = { 162000, 270000, 540000 };
	unsigned i;

	if ((lanes != 2 && lanes != 4) || clock == 0 ||
	    (max_rate != 6 && max_rate != 10 && max_rate != 20 && max_rate != 30))
		return (0);
	for (i = 0; i < 3; i++) {
		if (rates[i] <= max_rate * 27000u &&
		    (uint64_t)rates[i] * lanes * 1000 >= (uint64_t)clock * 3)
			return (rates[i]);
	}
	return (0);
}

static inline uint32_t
rk3588_dp_test_tu(unsigned rate, unsigned lanes, unsigned clock)
{
	unsigned tenths;

	if ((rate != 162000 && rate != 270000 && rate != 540000) ||
	    (lanes != 2 && lanes != 4) || clock == 0)
		return (0);
	tenths = (uint64_t)clock * 3 * 640 / (rate * 1000u * lanes);
	if (tenths >= 640)
		return (0);
	return ((RK_DP_TEST_TU_THRESHOLD << 7) | (tenths / 10) |
	    ((tenths % 10) << 16));
}

#ifdef _KERNEL
int rk3588_vop2_dp_colorbar(int enable);
#endif

#endif
