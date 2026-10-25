/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Fang, Wei-Xiang (Yuri) <am910021@gmail.com>
 */

#ifndef _RK3588_DP_AUX_H_
#define _RK3588_DP_AUX_H_

#include <sys/types.h>
#ifndef _KERNEL
#include <stdint.h>
#endif

static inline int
rk3588_dp_aux_command(unsigned request, unsigned address, unsigned size,
    uint32_t *command)
{

	if (size > 16 || address > 0xfffff || command == NULL)
		return (0);
	if (request == 8 || request == 9) {
		if (size == 0)
			return (0);
	} else if (request == 0 || request == 1 || request == 4 || request == 5) {
		if (address > 127)
			return (0);
	} else
		return (0);
	*command = (request << 28) | (address << 8) |
	    (size == 0 ? 0x10 : size - 1);
	return (1);
}

enum rk3588_dp_aux_result {
	RK_DP_AUX_ACK, RK_DP_AUX_DEFER, RK_DP_AUX_TIMEOUT,
	RK_DP_AUX_NAK, RK_DP_AUX_INVALID,
};

static inline enum rk3588_dp_aux_result
rk3588_dp_aux_reply(uint32_t status, unsigned size, int reading)
{
	unsigned reply;

	if ((status & (1u << 17)) != 0)
		return (RK_DP_AUX_TIMEOUT);
	reply = (status >> 4) & 15;
	if (reply == 2 || reply == 8)
		return (RK_DP_AUX_DEFER);
	if (reply == 1 || reply == 4)
		return (RK_DP_AUX_NAK);
	if (reply != 0 || size > 16 ||
	    (reading && size != 0 && ((status >> 19) & 31) != size + 1))
		return (RK_DP_AUX_INVALID);
	return (RK_DP_AUX_ACK);
}

static inline int
rk3588_dp_edid_block_valid(const uint8_t *block)
{
	unsigned i, sum;

	sum = 0;
	for (i = 0; i < 128; i++)
		sum += block[i];
	return ((sum & 255) == 0);
}

static inline uint8_t
rk3588_dp_training_drive(unsigned swing, unsigned pre)
{

	pre = pre > 3 ? 3 : pre;
	swing = swing > 3 - pre ? 3 - pre : swing;
	return (swing | (pre << 3) | (swing == 3 ? 4 : 0) |
	    (pre == 3 ? 0x20 : 0));
}

#endif
