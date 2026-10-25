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

/* Only select timings explicitly advertised by the validated EDID. */
static inline unsigned
rk3588_dp_edid_modes(const uint8_t *edid, unsigned length)
{
	const uint8_t *d;
	unsigned modes, block, pos, end, count, i;

	if (edid == 0 || (length != 128 && length != 256))
		return (0);
	modes = 0;
	for (block = 0; block < length; block += 128) {
		if (block == 0)
			pos = 54;
		else {
			if (edid[block] != 2)
				continue;
			end = edid[block + 2];
			if (end == 0)
				continue;
			if (end < 4 || end > 127)
				return (0);
			for (pos = 4; pos < end;) {
				count = edid[block + pos] & 31;
				if (pos + 1 + count > end)
					return (0);
				if ((edid[block + pos] >> 5) == 2)
					for (i = 1; i <= count; i++) {
						unsigned vic = edid[block + pos + i] & 127;
						if (vic == 16) modes |= 1;
						if (vic == 95) modes |= 2;
					}
				pos += 1 + count;
			}
			pos = end;
		}
		for (; pos + 18 <= 127; pos += 18) {
			d = edid + block + pos;
			if (d[0] == 0 && d[1] == 0)
				continue;
			for (i = 1; i <= 2; i++) {
				const struct rk3588_dp_test_mode *m = rk3588_dp_test_mode(i);
				if ((d[17] & 0x80) == 0 &&
				    (unsigned)(d[0] | d[1] << 8) * 10000 == m->clock &&
				    (unsigned)(d[2] | (d[4] & 0xf0) << 4) == m->width &&
				    (unsigned)(d[3] | (d[4] & 15) << 8) == m->htotal - m->width &&
				    (unsigned)(d[5] | (d[7] & 0xf0) << 4) == m->height &&
				    (unsigned)(d[6] | (d[7] & 15) << 8) == m->vtotal - m->height &&
				    (unsigned)(d[8] | (d[11] & 0xc0) << 2) == m->hfront &&
				    (unsigned)(d[9] | (d[11] & 0x30) << 4) == m->hsync &&
				    (unsigned)((d[10] >> 4) | (d[11] & 12) << 2) == m->vfront &&
				    (unsigned)((d[10] & 15) | (d[11] & 3) << 4) == m->vsync)
					modes |= 1u << (i - 1);
			}
		}
	}
	return (modes);
}

#ifdef _KERNEL
int rk3588_vop2_dp_colorbar(int enable);
int rk3588_vop2_dp_framebuffer(int mode);
#endif

#endif
