/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Fang, Wei-Xiang (Yuri) <am910021@gmail.com>
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <dev/usb/typec/fusb302_pd.h>
#include <arm64/rockchip/rk3588_usbdp_dp.h>
#include <arm64/rockchip/rk3588_dp_aux.h>
#include <arm64/rockchip/rk3588_dp_video.h>

int
main(void)
{
	uint32_t pdo, request, response;
	struct fusb_pd_pending pending = { 0 };
	uint32_t command;
	uint8_t edid_block[128] = { 0 };

	const struct rk3588_dp_test_mode *m;

	assert(rk3588_dp_test_mode(0) == NULL);
	assert(rk3588_dp_test_mode(3) == NULL);
	m = rk3588_dp_test_mode(1);
	assert(m->htotal * m->vtotal * 60 == m->clock);
	assert(m->htotal - m->width - m->hfront == 192);
	assert(m->vtotal - m->height - m->vfront == 41);
	assert(rk3588_dp_test_rate(4, 6, m->clock) == 162000);
	assert(rk3588_dp_test_rate(4, 20, m->clock) == 162000);
	assert(rk3588_dp_test_rate(2, 10, m->clock) == 270000);
	assert(rk3588_dp_test_rate(2, 20, m->clock) == 270000);
	assert(rk3588_dp_test_rate(2, 6, m->clock) == 0);
	assert(rk3588_dp_test_rate(1, 20, m->clock) == 0);
	assert(rk3588_dp_test_rate(3, 20, m->clock) == 0);
	assert(rk3588_dp_test_rate(2, 255, m->clock) == 0);
	assert(rk3588_dp_test_tu(162000, 4, m->clock) == 0x142c);
	assert(rk3588_dp_test_tu(270000, 2, m->clock) == 0x81434);
	assert(rk3588_dp_test_tu(162000, 2, m->clock) == 0);
	assert((uint64_t)280 * 40500000 / m->clock == 76);
	assert((uint64_t)280 * 67500000 / m->clock == 127);
	m = rk3588_dp_test_mode(2);
	assert(m->width == 3840 && m->height == 2160);
	assert(m->htotal * m->vtotal * 30 == m->clock);
	assert(m->clock % 4 == 0);
	assert(m->htotal - m->width - m->hfront == 384);
	assert(m->vtotal - m->height - m->vfront == 82);
	assert(rk3588_dp_test_rate(2, 20, m->clock) == 540000);
	assert(rk3588_dp_test_rate(4, 20, m->clock) == 270000);
	assert(rk3588_dp_test_rate(2, 10, m->clock) == 0);
	assert(rk3588_dp_test_rate(2, 20, 594000000) == 0);
	assert(rk3588_dp_test_rate(2, 20, 0) == 0);
	assert(rk3588_dp_test_tu(540000, 2, m->clock) == 0x81434);
	assert(rk3588_dp_test_tu(270000, 4, m->clock) == 0x81434);
	assert(rk3588_dp_test_tu(270000, 2, m->clock) == 0);
	assert(rk3588_dp_test_tu(0, 0, 0) == 0);
	assert((uint64_t)560 * 135000000 / m->clock == 254);
	assert((uint64_t)560 * 67500000 / m->clock == 127);
	assert(RK_DP_TEST_TU_THRESHOLD < 64);
	assert(RK_DP_TEST_INPUT_POLARITY == 3);
	assert((RK_DP_TEST_INPUT_POLARITY & 4) == 0);

	assert(rk3588_dp_aux_command(9, 0, 16, &command));
	assert(command == 0x9000000f);
	assert(rk3588_dp_aux_command(8, 0x100, 2, &command));
	assert(command == 0x80010001);
	assert(rk3588_dp_aux_command(4, 0x50, 1, &command));
	assert(command == 0x40005000);
	assert(rk3588_dp_aux_command(1, 0x50, 0, &command));
	assert(command == 0x10005010);
	assert(!rk3588_dp_aux_command(9, 0, 0, &command));
	assert(!rk3588_dp_aux_command(9, 0, 17, &command));
	assert(!rk3588_dp_aux_command(9, 0x100000, 1, &command));
	assert(!rk3588_dp_aux_command(5, 128, 1, &command));
	assert(!rk3588_dp_aux_command(15, 0, 1, &command));
	assert(!rk3588_dp_aux_command(9, 0, 1, NULL));
	assert(rk3588_dp_aux_reply(17u << 19, 16, 1) == RK_DP_AUX_ACK);
	assert(rk3588_dp_aux_reply(0, 16, 1) == RK_DP_AUX_INVALID);
	assert(rk3588_dp_aux_reply(16u << 19, 16, 1) == RK_DP_AUX_INVALID);
	assert(rk3588_dp_aux_reply(0x20, 16, 1) == RK_DP_AUX_DEFER);
	assert(rk3588_dp_aux_reply(0x80, 16, 1) == RK_DP_AUX_DEFER);
	assert(rk3588_dp_aux_reply(0x10, 16, 1) == RK_DP_AUX_NAK);
	assert(rk3588_dp_aux_reply(0x40, 16, 1) == RK_DP_AUX_NAK);
	assert(rk3588_dp_aux_reply(1u << 17, 16, 1) == RK_DP_AUX_TIMEOUT);
	assert(rk3588_dp_aux_reply(0xf0, 16, 1) == RK_DP_AUX_INVALID);
	assert(rk3588_dp_aux_reply(0, 0, 1) == RK_DP_AUX_ACK);
	assert(rk3588_dp_edid_block_valid(edid_block));
	edid_block[3] = 1;
	assert(!rk3588_dp_edid_block_valid(edid_block));
	edid_block[127] = 255;
	assert(rk3588_dp_edid_block_valid(edid_block));

	pdo = 0x040190c8;
	assert(fusb_pd_dp_config(0) == 0);
	assert(fusb_pd_dp_config(4) == 0x406);
	assert(fusb_pd_dp_config(8) == 0x806);
	assert(fusb_pd_dp_config(1) == 0);
	assert(fusb_pd_dp_config(12) == 0);
	assert(fusb_pd_dp_pin(0x00000c05) == 8);
	assert(fusb_pd_dp_pin(0x00000405) == 4);
	assert(fusb_pd_dp_pin(0x000c0045) == 8);
	assert(fusb_pd_dp_pin(0x00040045) == 4);
	assert(fusb_pd_dp_pin(0x00000806) == 0);
	assert(fusb_pd_dp_pin(0x00001005) == 0);
	assert(rk3588_usbdp_dp_route(0, 1) == 0x40);
	assert(rk3588_usbdp_dp_route(1, 1) == 0x304);
	assert(rk3588_usbdp_dp_mask(0, 0) == 15);
	assert(rk3588_usbdp_dp_mask(1, 0) == 15);
	assert(rk3588_usbdp_dp_mask(0, 1) == 12);
	assert(rk3588_usbdp_dp_mask(1, 1) == 3);
	for (unsigned flip = 0; flip < 2; flip++) {
		unsigned mask = rk3588_usbdp_dp_mask(flip, 1);
		unsigned route = rk3588_usbdp_dp_route(flip, 1);
		for (unsigned lane = 0; lane < 2; lane++) {
			unsigned physical = rk3588_usbdp_dp_lane(flip, lane);
			assert((mask & (1u << physical)) != 0);
			assert(((route >> (physical * 2)) & 3) == lane);
		}
		assert((mask & (flip ? 12u : 3u)) == 0);
	}
	assert(rk3588_usbdp_dp_route(0, 0) == 0x4b);
	assert(rk3588_usbdp_dp_route(1, 0) == 0x3b4);
	assert(rk3588_usbdp_hpd_word(0) == 0x0c000400);
	assert(rk3588_usbdp_hpd_word(1) == 0x0c000c00);
	assert(((rk3588_usbdp_hpd_word(0) ^ rk3588_usbdp_hpd_word(1)) &
	    0xffff) == 0x800);
	assert(rk3588_usbdp_rbr_drive_index(0, 0) == 0);
	assert(rk3588_usbdp_rbr_drive_index(1, 0) == 4);
	assert(rk3588_usbdp_rbr_drive_index(2, 0) == 7);
	assert(rk3588_usbdp_rbr_drive_index(3, 0) == 9);
	assert(rk3588_usbdp_rbr_drive_index(4, 0) == -1);
	assert(rk3588_usbdp_rbr_drive_index(0, 4) == -1);
	assert(rk3588_usbdp_rbr_drive_index(2, 2) == -1);
	assert(rk3588_dp_training_drive(3, 0) == 7);
	assert(rk3588_dp_training_drive(3, 3) == 0x38);
	assert(rk3588_dp_training_drive(3, 2) == 0x11);
	assert(rk3588_usbdp_dp_lane(0, 4) == 4);
	for (unsigned flip = 0; flip < 2; flip++) {
		for (unsigned lane = 0; lane < 4; lane++) {
			unsigned physical = rk3588_usbdp_dp_lane(flip, lane);
			assert(physical < 4);
			assert(((rk3588_usbdp_dp_route(flip, 0) >> (physical * 2)) & 3) == lane);
		}
	}
	for (unsigned swing = 0; swing <= 4; swing++) {
		for (unsigned pre = 0; pre <= 4; pre++) {
			uint8_t drive = rk3588_dp_training_drive(swing, pre);
			assert(rk3588_usbdp_rbr_drive_index(drive & 3, (drive >> 3) & 3) >= 0);
		}
	}
	/* Decode each physical lane: logical lanes must appear exactly once. */
	for (unsigned flip = 0; flip < 2; flip++) {
		unsigned seen = 0, route = rk3588_usbdp_dp_route(flip, 0);
		for (unsigned lane = 0; lane < 4; lane++)
			seen |= 1u << ((route >> (lane * 2)) & 3);
		assert(seen == 15);
		assert(((route >> 8) & 3) == (flip ? 3 : 0));
	}
	assert(!fusb_pd_defer(&pending, FUSB_PD_SOURCE_CAP, &pdo, 8, 1));
	assert(!fusb_pd_defer(&pending, FUSB_PD_SOURCE_CAP, NULL, 1, 1));
	assert(fusb_pd_defer(&pending, FUSB_PD_SOURCE_CAP, &pdo, 1, 1));
	assert(!fusb_pd_defer(&pending, FUSB_PD_ACCEPT, NULL, 0, 2));
	assert(pending.type == FUSB_PD_SOURCE_CAP && pending.kind == 1);
	assert(pending.count == 1 && pending.objects[0] == pdo);
	pdo = 0;
	assert(pending.objects[0] == 0x040190c8);
	pending.valid = 0;
	assert(fusb_pd_defer(&pending, FUSB_PD_ACCEPT, NULL, 0, 2));
	assert(pending.count == 0 && pending.type == FUSB_PD_ACCEPT);
	pdo = 0x040190c8;
	assert(fusb_pd_cc_switches(0, 0) == 0x44);
	assert(fusb_pd_cc_switches(1, 0) == 0x88);
	assert(fusb_pd_cc_switches(0, 1) == 0x64); /* VCONN only on CC2. */
	assert(fusb_pd_cc_switches(1, 1) == 0x98); /* VCONN only on CC1. */
	assert(fusb_pd_cc_switches(-1, 1) == 0);
	assert(fusb_pd_cc_switches(2, 1) == 0);
	request = 0x10000000 | (50 << 10) | 50;
	assert(fusb_pd_header(FUSB_PD_SOURCE_CAP, 0, 1) == 0x1161);
	assert(fusb_pd_header(FUSB_PD_ACCEPT, 8, 0) == 0x0163);
	assert(fusb_pd_sink_header(0x1042));
	assert(!fusb_pd_sink_header(0x1142));
	assert(!fusb_pd_sink_header(0x1062));
	assert(!fusb_pd_sink_header(0x9042));
	assert(!fusb_pd_sink_header(0x1082));
	assert(fusb_pd_fixed_5v(pdo));
	assert(fusb_pd_host_current(pdo) == 0x08);
	assert(fusb_pd_host_current(0x00019032) == 0x04);
	assert(fusb_pd_host_current(0x00019096) == 0x08);
	assert(fusb_pd_host_current(0x0002d0c8) == 0x04);
	assert(!fusb_pd_fixed_5v(0x0002d0c8)); /* 9 V */
	assert(!fusb_pd_fixed_5v(0xc0000001)); /* PPS */
	assert(!fusb_pd_fixed_5v(0x00019190)); /* over 3 A needs cable policy */
	assert(fusb_pd_request_valid(pdo, request));
	assert(!fusb_pd_request_valid(pdo, request | 0x20000000));
	assert(!fusb_pd_request_valid(pdo, request | 0x08000000));
	assert(!fusb_pd_request_valid(pdo, request | 0x00100000));
	assert(!fusb_pd_request_valid(pdo, 0x10000000));
	assert(!fusb_pd_request_valid(pdo, 0x10000000 | (201 << 10) | 201));
	assert(!fusb_pd_request_valid(pdo, 0x10000000 | (50 << 10) | 49));
	assert(fusb_pd_request_valid(pdo, 0x14000000 | (50 << 10) | 300));
	assert(!fusb_pd_request_valid(pdo, 0x10000000 | (50 << 10) | 300));
	response = fusb_pd_discover(FUSB_PD_DP_SID, FUSB_PD_MODES) | 0x40;
	assert(fusb_pd_vdm_reply(response, FUSB_PD_DP_SID, FUSB_PD_MODES, 0));
	assert(!fusb_pd_vdm_reply(response, FUSB_PD_USB_SID, FUSB_PD_MODES, 0));
	assert(!fusb_pd_vdm_reply(response, FUSB_PD_DP_SID, FUSB_PD_SVIDS, 0));
	assert(!fusb_pd_vdm_reply(response | 0x100, FUSB_PD_DP_SID, FUSB_PD_MODES, 0));
	assert(!fusb_pd_vdm_reply(response | 0x2000, FUSB_PD_DP_SID, FUSB_PD_MODES, 0));
	assert(!fusb_pd_vdm_reply(response & ~0x8000, FUSB_PD_DP_SID, FUSB_PD_MODES, 0));
	response = fusb_pd_discover(FUSB_PD_DP_SID, FUSB_PD_ENTER_MODE) | 0x140;
	assert(fusb_pd_vdm_reply(response, FUSB_PD_DP_SID, FUSB_PD_ENTER_MODE, 1));
	assert(!fusb_pd_vdm_reply(response, FUSB_PD_DP_SID, FUSB_PD_ENTER_MODE, 0));
	assert(!fusb_pd_vdm_reply(response, FUSB_PD_DP_SID, FUSB_PD_ENTER_MODE, 8));
	response = fusb_pd_discover(FUSB_PD_DP_SID, FUSB_PD_USB_CONFIG) | 0x140;
	assert(fusb_pd_vdm_reply(response, FUSB_PD_DP_SID, FUSB_PD_USB_CONFIG, 1));
	response = fusb_pd_discover(FUSB_PD_DP_SID, FUSB_PD_ATTENTION) | 0x100;
	assert(fusb_pd_vdm_match(response, FUSB_PD_DP_SID, FUSB_PD_ATTENTION, 1));
	assert(!fusb_pd_vdm_reply(response, FUSB_PD_DP_SID, FUSB_PD_ATTENTION, 1));
	assert(!fusb_pd_vdm_match(response, FUSB_PD_DP_SID, FUSB_PD_ATTENTION, 0));
	assert(fusb_pd_dp_attention(0xff018106));
	assert(fusb_pd_dp_attention(0xff01a106)); /* Observed adapter 2 HPD. */
	assert(!fusb_pd_dp_attention(0xff01c106));
	assert(!fusb_pd_dp_attention(0xff01e106));
	assert(!fusb_pd_dp_attention(0xff01a146)); /* ACK is not Attention. */
	assert(!fusb_pd_dp_attention(0xff00a106));
	assert(!fusb_pd_dp_attention(0xff01a006));
	assert(!fusb_pd_dp_attention(0xff01a107));
	assert(!fusb_pd_dp_attention(0xff01a126)); /* Reserved bit. */
	assert(!fusb_pd_dp_attention(0xff01a906)); /* Unsupported extra bits. */
	assert(!fusb_pd_dp_attention(0xff012106)); /* Unstructured VDM. */
	assert(fusb_pd_dp_sink_mode(0x00000405));
	assert(fusb_pd_dp_sink_mode(0x00040045));
	assert(!fusb_pd_dp_sink_mode(0x00000406));
	assert(fusb_pd_dp_sink_mode(0x00000805));
	assert(!fusb_pd_dp_sink_mode(0x00000001));
	{
		uint8_t edid[256] = {0};
		assert(rk3588_dp_edid_modes(NULL, 256) == 0);
		assert(rk3588_dp_edid_modes(edid, 127) == 0);
		assert(rk3588_dp_edid_modes(edid, 256) == 0);
		edid[128] = 2; edid[130] = 7;
		edid[132] = 0x42; edid[133] = 16; edid[134] = 95;
		assert(rk3588_dp_edid_modes(edid, 256) == 3);
		edid[133] |= 0x80;
		assert(rk3588_dp_edid_modes(edid, 256) == 3);
		edid[134] = 97; /* 4K60 cannot be substituted with 4K30. */
		assert(rk3588_dp_edid_modes(edid, 256) == 1);
		edid[130] = 6; /* Truncated SVD block. */
		assert(rk3588_dp_edid_modes(edid, 256) == 0);
		edid[130] = 128;
		assert(rk3588_dp_edid_modes(edid, 256) == 0);
		memset(edid, 0, sizeof(edid));
		for (unsigned mode = 1; mode <= 2; mode++) {
			const struct rk3588_dp_test_mode *m = rk3588_dp_test_mode(mode);
			uint8_t *d = edid + 54;
			unsigned hblank = m->htotal - m->width, vblank = m->vtotal - m->height;
			memset(d, 0, 18);
			d[0] = m->clock / 10000; d[1] = (m->clock / 10000) >> 8;
			d[2] = m->width; d[3] = hblank;
			d[4] = ((m->width >> 8) << 4) | (hblank >> 8);
			d[5] = m->height; d[6] = vblank;
			d[7] = ((m->height >> 8) << 4) | (vblank >> 8);
			d[8] = m->hfront; d[9] = m->hsync;
			d[10] = (m->vfront << 4) | m->vsync;
			assert(rk3588_dp_edid_modes(edid, 128) == (1u << (mode - 1)));
			d[17] = 0x80;
			assert(rk3588_dp_edid_modes(edid, 128) == 0);
			d[17] = 0; d[8]++;
			assert(rk3588_dp_edid_modes(edid, 128) == 0);
		}
	}
	puts("fusb302 PD validation: PASS");
	return (0);
}
