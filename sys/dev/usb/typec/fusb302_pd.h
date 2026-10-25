/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Fang, Wei-Xiang (Yuri) <am910021@gmail.com>
 */

#ifndef _DEV_USB_TYPEC_FUSB302_PD_H_
#define _DEV_USB_TYPEC_FUSB302_PD_H_

#include <sys/types.h>
#ifndef _KERNEL
#include <stdint.h>
#endif

#define FUSB_PD_MAX_OBJECTS	7
#define FUSB_PD_GOODCRC		1
#define FUSB_PD_SOURCE_CAP	1
#define FUSB_PD_REQUEST		2
#define FUSB_PD_ACCEPT		3
#define FUSB_PD_REJECT		4
#define FUSB_PD_PS_RDY		6
#define FUSB_PD_GET_SOURCE_CAP	7
#define FUSB_PD_SOFT_RESET	13
#define FUSB_PD_VENDOR		15
#define FUSB_PD_USB_SID		0xff00
#define FUSB_PD_DP_SID		0xff01
#define FUSB_PD_IDENTITY		1
#define FUSB_PD_SVIDS		2
#define FUSB_PD_MODES		3
#define FUSB_PD_ENTER_MODE	4
#define FUSB_PD_EXIT_MODE		5
#define FUSB_PD_ATTENTION		6
#define FUSB_PD_DP_STATUS		16
#define FUSB_PD_USB_CONFIG	17
#define FUSB_PD_CAPS_INTERVAL_MS	150
#define FUSB_PD_CAPS_ATTEMPTS	5

struct fusb_pd_pending {
	uint32_t objects[FUSB_PD_MAX_OBJECTS];
	unsigned type;
	unsigned count;
	unsigned kind;
	int valid;
};

static inline int
fusb_pd_defer(struct fusb_pd_pending *pending, unsigned type,
    const uint32_t *objects, unsigned count, unsigned kind)
{
	unsigned i;

	if (pending->valid || count > FUSB_PD_MAX_OBJECTS ||
	    (count != 0 && objects == NULL))
		return (0);
	for (i = 0; i < count; i++)
		pending->objects[i] = objects[i];
	pending->type = type;
	pending->count = count;
	pending->kind = kind;
	pending->valid = 1;
	return (1);
}

static inline uint8_t
fusb_pd_cc_switches(int orientation, int vconn)
{

	if (orientation == 0)
		return (0x44 | (vconn ? 0x20 : 0));
	if (orientation == 1)
		return (0x88 | (vconn ? 0x10 : 0));
	return (0);
}

static inline uint16_t
fusb_pd_header(unsigned type, unsigned id, unsigned count)
{

	/* Fixed source/DFP roles and USB PD 2.0, never an extended packet. */
	return ((count & 7) << 12 | (id & 7) << 9 | 0x160 | (type & 31));
}

static inline int
fusb_pd_sink_header(uint16_t header)
{

	return ((header & 0x8120) == 0 && ((header >> 6) & 3) == 1);
}

static inline int
fusb_pd_fixed_5v(uint32_t pdo)
{

	return ((pdo >> 30) == 0 && ((pdo >> 10) & 1023) == 100 &&
	    (pdo & 1023) != 0 && (pdo & 1023) <= 300);
}

static inline uint8_t
fusb_pd_host_current(uint32_t pdo)
{

	return (fusb_pd_fixed_5v(pdo) && (pdo & 1023) >= 150 ? 0x08 : 0x04);
}

static inline int
fusb_pd_request_valid(uint32_t pdo, uint32_t rdo)
{
	unsigned operating, maximum, available;

	operating = (rdo >> 10) & 1023;
	maximum = rdo & 1023;
	available = pdo & 1023;
	/* Only object 1, no GiveBack, no PD3/reserved request fields. */
	return (fusb_pd_fixed_5v(pdo) && (rdo >> 28) == 1 &&
	    (rdo & 0x08f00000) == 0 && operating != 0 &&
	    operating <= maximum && operating <= available &&
	    (maximum <= available || (rdo & 0x04000000) != 0));
}

static inline uint32_t
fusb_pd_discover(unsigned sid, unsigned command)
{

	return ((uint32_t)sid << 16 | 0x8000 | command);
}

static inline unsigned
fusb_pd_dp_pin(uint32_t vdo)
{
	unsigned pins;

	pins = (vdo >> ((vdo & 0x40) != 0 ? 16 : 8)) & 255;
	if ((vdo & 1) == 0 || ((vdo >> 2) & 15) != 1)
		return (0);
	return ((pins & 8) != 0 ? 8 : (pins & 4) != 0 ? 4 : 0);
}

static inline int
fusb_pd_dp_sink_mode(uint32_t vdo)
{

	return (fusb_pd_dp_pin(vdo) != 0);
}

static inline uint32_t
fusb_pd_dp_config(unsigned pin)
{

	/* DP signaling, partner UFP_D, one supported pin; zero selects USB. */
	return (pin == 4 || pin == 8 ? (pin << 8) | 6 : 0);
}

static inline int
fusb_pd_vdm_match(uint32_t vdo, unsigned sid, unsigned command,
    unsigned position)
{

	return (position <= 7 && (vdo >> 16) == sid &&
	    (vdo & 0xff1f) == (0x8000 | (position << 8) | command) &&
	    (vdo & 0x20) == 0);
}

static inline int
fusb_pd_vdm_reply(uint32_t vdo, unsigned sid, unsigned command,
    unsigned position)
{

	return (fusb_pd_vdm_match(vdo, sid, command, position) &&
	    ((vdo >> 6) & 3) != 0);
}

static inline int
fusb_pd_dp_attention(uint32_t vdo)
{

	/* SVDM 1.0 and 2.0 Attention carry the same DP status object. */
	return (((vdo >> 13) & 3) <= 1 && (vdo & 0xc0) == 0 &&
	    fusb_pd_vdm_match(vdo & ~0x6000u, FUSB_PD_DP_SID,
	    FUSB_PD_ATTENTION, 1));
}

#endif
