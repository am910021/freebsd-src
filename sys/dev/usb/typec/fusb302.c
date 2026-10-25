/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Fang, Wei-Xiang (Yuri) <am910021@gmail.com>
 */

#include <sys/cdefs.h>
#include "opt_platform.h"

#include <sys/param.h>
#include <sys/bus.h>
#include <sys/callout.h>
#include <sys/endian.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/rman.h>
#include <sys/systm.h>
#include <sys/sx.h>
#include <sys/sysctl.h>
#include <sys/taskqueue.h>

#include <machine/resource.h>

#include <dev/iicbus/iicbus.h>
#include <dev/iicbus/iiconf.h>
#include <dev/ofw/ofw_bus.h>
#include <dev/ofw/ofw_bus_subr.h>
#include <dev/ofw/ofw_graph.h>

#include <dev/extres/regulator/regulator.h>

#include <dev/usb/typec/usb_typec.h>
#include <dev/usb/typec/fusb302_pd.h>

#include "typec_switch_if.h"
#include "typec_mux_if.h"
#include "usb_role_switch_if.h"

#define FUSB_DEVICE_ID		0x01
#define FUSB_SWITCHES0		0x02
#define  FUSB_CC1_PU_MEASURE	0x44
#define  FUSB_CC2_PU_MEASURE	0x88
#define FUSB_MEASURE		0x04
#define  FUSB_MDAC_RD		0x26
#define  FUSB_MDAC_RA		0x04
#define FUSB_CONTROL0		0x06
#define  FUSB_CONTROL0_MASKED	0x24
#define  FUSB_CONTROL0_UNMASKED	0x04
#define FUSB_CONTROL2		0x08
#define  FUSB_CONTROL2_DFP	0x06
#define  FUSB_CONTROL2_TOGGLE	0x07
#define FUSB_MASK		0x0a
#define  FUSB_MASK_COMP_ONLY	0xdf
#define FUSB_POWER		0x0b
#define  FUSB_POWER_ALL		0x0f
#define FUSB_RESET		0x0c
#define  FUSB_SW_RESET		0x01
#define FUSB_MASKA		0x0e
#define  FUSB_MASKA_TOGDONE	0xbf
#define FUSB_MASKB		0x0f
#define FUSB_STATUS1A		0x3d
#define  FUSB_TOGSS_MASK	0x38
#define  FUSB_TOGSS_SRC1	0x08
#define  FUSB_TOGSS_SRC2	0x10
#define FUSB_INTERRUPTA		0x3e
#define  FUSB_INT_TOGDONE	0x40
#define FUSB_INTERRUPTB		0x3f
#define FUSB_STATUS0		0x40
#define  FUSB_STATUS0_COMP	0x20
#define FUSB_INTERRUPT		0x42
#define  FUSB_INT_COMP_CHNG	0x20

#define FUSB_SWITCHES1		0x03
#define FUSB_CONTROL1		0x07
#define FUSB_CONTROL3		0x09
#define FUSB_STATUS1		0x41
#define FUSB_FIFO		0x43
#define FUSB_PD_RESET		0x02
#define FUSB_PD_INT_MASKA	0x68
#define FUSB_PD_INT_MASKB	0xfe
#define FUSB_PD_INT_TXSENT	0x04
#define FUSB_PD_INT_RETRYFAIL	0x10
#define FUSB_PD_INT_HARDRST	0x01
#define FUSB_PD_RX_EMPTY	0x20

static int fusb_pd_enable = -1;
TUNABLE_INT("hw.usb.fusb302.pd_enable", &fusb_pd_enable);

enum fusb_pd_state {
	FUSB_PD_OFF,
	FUSB_PD_SEND_CAPS,
	FUSB_PD_WAIT_REQUEST,
	FUSB_PD_TRANSITION,
	FUSB_PD_WAIT_IDENTITY,
	FUSB_PD_WAIT_SVIDS,
	FUSB_PD_WAIT_MODES,
	FUSB_PD_DONE,
	FUSB_PD_FAILED,
	FUSB_PD_HARD_RESET,
	FUSB_PD_WAIT_ENTER,
	FUSB_PD_WAIT_EXIT,
	FUSB_PD_WAIT_STATUS,
	FUSB_PD_WAIT_USB_CONFIG,
};

enum fusb_pd_tx_kind {
	FUSB_PD_TX_OTHER,
	FUSB_PD_TX_ACCEPT,
	FUSB_PD_TX_READY,
	FUSB_PD_TX_SOFT_ACCEPT,
	FUSB_PD_TX_CAPS,
};

#define FUSB_VSAFE0V_MS		650
#define FUSB_ROLE_RETRY_MS	50
#define FUSB_CABLE_RETRY_MS	250

enum fusb_cc_state {
	FUSB_CC_OPEN,
	FUSB_CC_RD,
	FUSB_CC_RA,
};

struct fusb302_softc {
	device_t	dev;
	phandle_t	node;
	struct intr_config_hook init_hook;
	struct resource	*irq_res;
	void		*irq_cookie;
	struct mtx	state_mtx;
	struct task	state_task;
	struct callout	state_callout;
	struct timeout_task cable_retry_task;
	struct sx	io_lock;
	struct timeout_task pd_task;
	device_t	orientation_switch;
	device_t	role_switch;
	regulator_t	vbus_supply;
	int		irq_rid;
	int		orientation;
	int		desired_orientation;
	int		last_togss;
	int		irq_count;
	int		attach_count;
	int		detach_count;
	int		invalid_count;
	int		error_count;
	bool		attached;
	bool		desired_attached;
	bool		vbus_enabled;
	bool		cable_ra;
	int		vconn_enabled;
	bool		pd_active;
	bool		pd_tx_busy;
	int		pd_enabled;
	bool		pd_auto;
	bool		pd_auto_attempted;
	int		pd_auto_error;
	int		pd_state;
	unsigned	pd_deadline;
	int		pd_tx_id;
	int		pd_rx_id;
	int		pd_tx_kind;
	int		pd_rx_count;
	int		pd_tx_count;
	int		pd_errors;
	int		pd_hard_resets;
	int		pd_caps_attempts;
	int		pd_vdm_command;
	int		pd_vdm_pages;
	unsigned	pd_vid;
	unsigned	pd_pid;
	unsigned	pd_dp_mode;
	int		pd_dp_entered;
	unsigned	pd_dp_status;
	int		pd_dp_configured;
	unsigned	pd_dp_pin;
	bool		pd_dp_requested;
	bool		pd_mux_prepared;
	bool		pd_usb2_only;
	uint32_t	pd_pdo;
	struct fusb_pd_pending pd_pending;
};

static int fusb_set_disconnected(struct fusb302_softc *);
static int fusb_start_toggle(struct fusb302_softc *);
static void fusb_pd_worker(void *, int);
static int fusb_pd_configure(struct fusb302_softc *, int);

static const struct ofw_compat_data fusb302_compat[] = {
	{ "fcs,fusb302", 1 },
	{ NULL, 0 }
};

static int
fusb_read(struct fusb302_softc *sc, uint8_t reg, uint8_t *value)
{

	return (iicdev_readfrom(sc->dev, reg, value, 1, IIC_INTRWAIT));
}

static int
fusb_write(struct fusb302_softc *sc, uint8_t reg, uint8_t value)
{

	return (iicdev_writeto(sc->dev, reg, &value, 1, IIC_INTRWAIT));
}

static void
fusb_pd_stop(struct fusb302_softc *sc)
{
	int error;

	(void)taskqueue_cancel_timeout(taskqueue_thread, &sc->pd_task, NULL);
	if (sc->pd_mux_prepared) {
		error = TYPEC_MUX_SET(sc->orientation_switch, TYPEC_MUX_USB);
		if (error != 0) {
			sc->error_count++;
			device_printf(sc->dev, "DP PHY release failed: %d\n", error);
		} else
			sc->pd_mux_prepared = false;
	}
	if (sc->pd_usb2_only && !sc->pd_mux_prepared) {
		error = sc->attached ?
		    USB_ROLE_SWITCH_SUPERSPEED(sc->role_switch, true) : 0;
		if (error != 0) {
			sc->error_count++;
			device_printf(sc->dev, "SuperSpeed restore failed: %d\n", error);
		} else
			sc->pd_usb2_only = false;
	}
	sc->pd_dp_requested = false;
	sc->pd_dp_configured = 0;
	sc->pd_dp_pin = 0;
	if (sc->vconn_enabled) {
		error = fusb_write(sc, FUSB_SWITCHES0,
		    fusb_pd_cc_switches(sc->orientation, 0));
		if (error != 0) {
			sc->error_count++;
			device_printf(sc->dev, "VCONN disable failed: %d; resetting\n", error);
			(void)fusb_write(sc, FUSB_RESET, FUSB_SW_RESET);
		}
		sc->vconn_enabled = 0;
	}
	if (sc->pd_active) {
		(void)fusb_write(sc, FUSB_SWITCHES1, 0x20);
		(void)fusb_write(sc, FUSB_CONTROL3, 0);
		(void)fusb_write(sc, FUSB_RESET, FUSB_PD_RESET);
		(void)fusb_write(sc, FUSB_MASKA, 0xff);
		(void)fusb_write(sc, FUSB_MASKB, 0xff);
		(void)fusb_write(sc, FUSB_MASK, FUSB_MASK_COMP_ONLY);
	}
	sc->pd_active = false;
	sc->pd_tx_busy = false;
	sc->pd_pending.valid = 0;
	sc->pd_dp_entered = 0;
	sc->pd_dp_status = 0;
	sc->pd_state = FUSB_PD_OFF;
}

static void
fusb_pd_fail(struct fusb302_softc *sc, int error)
{
	int state, restore_error;
	bool restore_usb;

	state = sc->pd_state;
	restore_usb = sc->pd_mux_prepared;
	fusb_pd_stop(sc);
	if (restore_usb && sc->attached && !sc->pd_mux_prepared) {
		restore_error = USB_ROLE_SWITCH_SET(sc->role_switch, USB_ROLE_HOST);
		if (restore_error != 0) {
			sc->error_count++;
			device_printf(sc->dev, "USB fallback failed: %d\n", restore_error);
		}
	}
	sc->pd_errors++;
	sc->pd_state = FUSB_PD_FAILED;
	device_printf(sc->dev, "experimental PD discovery stopped: %d "
	    "state=%d tx=%d rx=%d\n", error, state, sc->pd_tx_count, sc->pd_rx_count);
}

static void
fusb_pd_schedule(struct fusb302_softc *sc, unsigned ms)
{
	int delay;

	delay = MAX(1, howmany(hz * ms, 1000));
	sc->pd_deadline = (unsigned)ticks + delay;
	taskqueue_enqueue_timeout(taskqueue_thread, &sc->pd_task, delay);
}

static int
fusb_pd_send(struct fusb302_softc *sc, unsigned type, const uint32_t *objects,
    unsigned count, enum fusb_pd_tx_kind kind)
{
	uint8_t fifo[40];
	unsigned length, i;
	int error;

	if (!sc->pd_active)
		return (EBUSY);
	if (count > FUSB_PD_MAX_OBJECTS || (count != 0 && objects == NULL))
		return (EINVAL);
	/* A reply can precede our processing of the preceding TXSENT interrupt. */
	if (sc->pd_tx_busy)
		return (fusb_pd_defer(&sc->pd_pending, type, objects, count, kind) ?
		    0 : ENOBUFS);
	fifo[0] = fifo[1] = fifo[2] = 0x12; /* SOP SYNC1 x3 */
	fifo[3] = 0x13;
	fifo[4] = 0x80 | (2 + count * 4);
	le16enc(fifo + 5, fusb_pd_header(type, sc->pd_tx_id, count));
	for (i = 0; i < count; i++)
		le32enc(fifo + 7 + i * 4, objects[i]);
	length = 7 + count * 4;
	fifo[length++] = 0xff; /* Hardware CRC, EOP, TXOFF, TXON. */
	fifo[length++] = 0x14;
	fifo[length++] = 0xfe;
	fifo[length++] = 0xa1;
	error = iicdev_writeto(sc->dev, FUSB_FIFO, fifo, length, IIC_INTRWAIT);
	if (error == 0) {
		sc->pd_tx_busy = true;
		sc->pd_tx_kind = kind;
		sc->pd_tx_count++;
		fusb_pd_schedule(sc, 100);
	}
	return (error);
}

static int
fusb_pd_vdm_next(struct fusb302_softc *sc, unsigned command)
{
	uint32_t objects[2];
	unsigned count, sid, position;

	sc->pd_vdm_command = command;
	sc->pd_state = command == FUSB_PD_IDENTITY ? FUSB_PD_WAIT_IDENTITY :
	    command == FUSB_PD_SVIDS ? FUSB_PD_WAIT_SVIDS :
	    command == FUSB_PD_MODES ? FUSB_PD_WAIT_MODES :
	    command == FUSB_PD_ENTER_MODE ? FUSB_PD_WAIT_ENTER :
	    command == FUSB_PD_EXIT_MODE ? FUSB_PD_WAIT_EXIT :
	    command == FUSB_PD_DP_STATUS ? FUSB_PD_WAIT_STATUS : FUSB_PD_WAIT_USB_CONFIG;
	sid = command >= FUSB_PD_MODES ? FUSB_PD_DP_SID : FUSB_PD_USB_SID;
	position = command == FUSB_PD_ENTER_MODE || command == FUSB_PD_EXIT_MODE ||
	    command == FUSB_PD_DP_STATUS || command == FUSB_PD_USB_CONFIG ? 1 : 0;
	objects[0] = fusb_pd_discover(sid, command) | (position << 8);
	count = 1;
	if (command == FUSB_PD_DP_STATUS) {
		objects[1] = 1; /* DFP_D connected; DP is not configured/enabled. */
		count = 2;
	} else if (command == FUSB_PD_USB_CONFIG) {
		if (sc->pd_dp_requested && sc->pd_dp_pin != 4 && sc->pd_dp_pin != 8)
			return (EINVAL);
		objects[1] = fusb_pd_dp_config(sc->pd_dp_requested ? sc->pd_dp_pin : 0);
		count = 2;
	}
	return (fusb_pd_send(sc, FUSB_PD_VENDOR, objects, count, FUSB_PD_TX_OTHER));
}

static int
fusb_pd_start(struct fusb302_softc *sc)
{
	int error;

	if (!sc->pd_enabled || sc->pd_active || sc->pd_hard_resets > 2)
		return (0);
	sc->pd_active = true;
	sc->pd_tx_busy = false;
	sc->pd_tx_id = 0;
	sc->pd_rx_id = -1;
	sc->pd_vid = sc->pd_pid = sc->pd_dp_mode = 0;
	sc->pd_dp_entered = 0;
	sc->pd_dp_status = 0;
	sc->pd_vdm_command = sc->pd_vdm_pages = 0;
	sc->pd_caps_attempts = 0;
	sc->pd_auto_attempted = false;
	sc->pd_auto_error = 0;
	error = fusb_write(sc, FUSB_SWITCHES0,
	    fusb_pd_cc_switches(sc->orientation, sc->cable_ra));
	if (error == 0 && sc->cable_ra) {
		sc->vconn_enabled = 1;
		device_printf(sc->dev, "PD VCONN enabled on CC%d (Ra)\n",
		    sc->orientation == 0 ? 2 : 1);
	}
	if (error == 0)
		error = fusb_write(sc, FUSB_RESET, FUSB_PD_RESET);
	if (error == 0)
		error = fusb_write(sc, FUSB_CONTROL0, FUSB_CONTROL0_UNMASKED | 0x40);
	if (error == 0)
		error = fusb_write(sc, FUSB_CONTROL1, 0x04); /* RX flush, SOP only. */
	if (error == 0)
		error = fusb_write(sc, FUSB_CONTROL3, 0x07); /* Three hardware retries. */
	if (error == 0)
		error = fusb_write(sc, FUSB_SWITCHES1,
		    0xb4 | (sc->orientation == 0 ? 1 : 2));
	if (error == 0)
		error = fusb_write(sc, FUSB_MASKA, FUSB_PD_INT_MASKA);
	if (error == 0)
		error = fusb_write(sc, FUSB_MASKB, FUSB_PD_INT_MASKB);
	if (error != 0)
		return (error);
	sc->pd_state = FUSB_PD_SEND_CAPS;
	fusb_pd_schedule(sc, FUSB_PD_CAPS_INTERVAL_MS);
	return (0);
}

static int
fusb_pd_retry_caps(struct fusb302_softc *sc)
{
	uint8_t control;
	int error;

	if (sc->pd_state != FUSB_PD_WAIT_REQUEST ||
	    sc->pd_tx_kind != FUSB_PD_TX_CAPS ||
	    sc->pd_caps_attempts >= FUSB_PD_CAPS_ATTEMPTS)
		return (ETIMEDOUT);
	error = fusb_read(sc, FUSB_CONTROL0, &control);
	if (error == 0)
		error = fusb_write(sc, FUSB_CONTROL0, control | 0x40);
	if (error != 0)
		return (error);
	sc->pd_tx_busy = false;
	sc->pd_state = FUSB_PD_SEND_CAPS;
	fusb_pd_schedule(sc, FUSB_PD_CAPS_INTERVAL_MS);
	return (0);
}

static int
fusb_pd_restore_usb(struct fusb302_softc *sc)
{
	int error;

	if (!sc->pd_mux_prepared)
		return (0);
	error = TYPEC_MUX_SET(sc->orientation_switch, TYPEC_MUX_USB);
	if (error != 0)
		return (error);
	sc->pd_mux_prepared = false;
	sc->pd_dp_configured = 0;
	sc->pd_dp_pin = 0;
	if (sc->attached) {
		error = sc->pd_usb2_only ?
		    USB_ROLE_SWITCH_SUPERSPEED(sc->role_switch, true) :
		    USB_ROLE_SWITCH_SET(sc->role_switch, USB_ROLE_HOST);
		if (error != 0)
			return (error);
	}
	sc->pd_usb2_only = false;
	return (0);
}

static int
fusb_pd_vdm(struct fusb302_softc *sc, const uint32_t *objects, unsigned count)
{
	uint32_t vdo;
	unsigned command, sid, position, i;

	vdo = objects[0];
	if (fusb_pd_dp_attention(vdo)) {
		if (!sc->pd_dp_entered || count != 2)
			return (EPROTO);
		sc->pd_dp_status = objects[1];
		if (sc->pd_dp_configured)
			return (TYPEC_MUX_HPD(sc->orientation_switch,
			    (sc->pd_dp_status & 0x80) != 0,
			    (sc->pd_dp_status & 0x180) == 0x180));
		return (0); /* Attention is unsolicited and has no response. */
	}
	command = sc->pd_vdm_command;
	if (command == 0)
		return (0);
	sid = command >= FUSB_PD_MODES ? FUSB_PD_DP_SID : FUSB_PD_USB_SID;
	position = command == FUSB_PD_ENTER_MODE || command == FUSB_PD_EXIT_MODE ||
	    command == FUSB_PD_DP_STATUS || command == FUSB_PD_USB_CONFIG ? 1 : 0;
	if (!fusb_pd_vdm_reply(vdo, sid, command, position))
		return (EPROTO);
	if (((vdo >> 6) & 3) != 1) {
		if (command == FUSB_PD_USB_CONFIG) {
			sc->pd_dp_requested = sc->pd_dp_configured != 0;
			if (!sc->pd_dp_configured) {
				int error = fusb_pd_restore_usb(sc);
				if (error != 0)
					return (error);
			}
		}
		sc->pd_state = FUSB_PD_DONE; /* NAK/BUSY: do not loop discovery. */
		sc->pd_vdm_command = 0;
		if (!sc->pd_tx_busy)
			(void)taskqueue_cancel_timeout(taskqueue_thread, &sc->pd_task, NULL);
		return (0);
	}
	if (command == FUSB_PD_IDENTITY) {
		if (count < 4)
			return (EPROTO);
		sc->pd_vid = objects[1] & 0xffff;
		sc->pd_pid = objects[3] >> 16;
		device_printf(sc->dev, "PD identity VID=%04x PID=%04x\n",
		    sc->pd_vid, sc->pd_pid);
		return (fusb_pd_vdm_next(sc, FUSB_PD_SVIDS));
	}
	if (command == FUSB_PD_SVIDS) {
		if (count < 2)
			return (EPROTO);
		for (i = 1; i < count; i++) {
			if ((objects[i] >> 16) == FUSB_PD_DP_SID ||
			    (objects[i] & 0xffff) == FUSB_PD_DP_SID)
				return (fusb_pd_vdm_next(sc, FUSB_PD_MODES));
		}
		if (count == 7 && (objects[count - 1] & 0xffff) != 0 &&
		    ++sc->pd_vdm_pages < 3)
			return (fusb_pd_vdm_next(sc, FUSB_PD_SVIDS));
	} else if (command == FUSB_PD_MODES) {
		if (count < 2)
			return (EPROTO);
		sc->pd_dp_mode = objects[1];
		device_printf(sc->dev, "PD DisplayPort mode VDO=%08x (not entered)\n",
		    sc->pd_dp_mode);
		if (fusb_pd_dp_sink_mode(sc->pd_dp_mode))
			return (fusb_pd_vdm_next(sc, FUSB_PD_ENTER_MODE));
	} else if (command == FUSB_PD_ENTER_MODE || command == FUSB_PD_EXIT_MODE) {
		if (count != 1)
			return (EPROTO);
		sc->pd_dp_entered = command == FUSB_PD_ENTER_MODE;
		device_printf(sc->dev, "PD DisplayPort mode %s (lanes not configured)\n",
		    sc->pd_dp_entered ? "entered" : "exited");
		if (sc->pd_dp_entered)
			return (fusb_pd_vdm_next(sc, FUSB_PD_DP_STATUS));
		sc->pd_dp_requested = false;
		{
			int error = fusb_pd_restore_usb(sc);
			if (error != 0)
				return (error);
		}
		sc->pd_dp_status = 0;
	} else if (command == FUSB_PD_DP_STATUS) {
		if (count != 2)
			return (EPROTO);
		sc->pd_dp_status = objects[1];
		device_printf(sc->dev, "PD DisplayPort status=%08x (no Configure sent)\n",
		    sc->pd_dp_status);
		return (fusb_pd_vdm_next(sc, FUSB_PD_USB_CONFIG));
	} else if (command == FUSB_PD_USB_CONFIG) {
		if (count != 1)
			return (EPROTO);
		if (!sc->pd_dp_requested) {
			int error = fusb_pd_restore_usb(sc);
			if (error != 0)
				return (error);
		}
		sc->pd_dp_configured = sc->pd_dp_requested;
		if (sc->pd_dp_configured) {
			int error = TYPEC_MUX_HPD(sc->orientation_switch,
			    (sc->pd_dp_status & 0x80) != 0, 0);
			if (error != 0)
				return (error);
		}
		device_printf(sc->dev, "PD %s configuration ACK (no video output)\n",
		    sc->pd_dp_configured ?
		    (sc->pd_dp_pin == 8 ? "DP pin D" : "DP pin C") : "USB");
	}
	sc->pd_state = FUSB_PD_DONE;
	sc->pd_vdm_command = 0;
	if (!sc->pd_tx_busy) {
		(void)taskqueue_cancel_timeout(taskqueue_thread, &sc->pd_task, NULL);
		if (sc->pd_auto && command == FUSB_PD_USB_CONFIG &&
		    !sc->pd_dp_requested)
			fusb_pd_schedule(sc, 50);
	}
	return (0);
}

static int
fusb_pd_receive(struct fusb302_softc *sc)
{
	uint8_t prefix[3], data[32], status;
	uint32_t objects[FUSB_PD_MAX_OBJECTS];
	uint16_t header;
	unsigned count, type, id, i, packets;
	int error;

	for (packets = 0; packets < 16; packets++) {
		error = fusb_read(sc, FUSB_STATUS1, &status);
		if (error != 0 || (status & FUSB_PD_RX_EMPTY) != 0)
			return (error);
		error = iicdev_readfrom(sc->dev, FUSB_FIFO, prefix, sizeof(prefix), IIC_INTRWAIT);
		if (error != 0)
			return (error);
		header = le16dec(prefix + 1);
		count = (header >> 12) & 7;
		error = iicdev_readfrom(sc->dev, FUSB_FIFO, data, count * 4 + 4, IIC_INTRWAIT);
		if (error != 0)
			return (error);
		if ((prefix[0] & 0xe0) != 0xe0)
			return (EPROTO);
		type = header & 31;
		if (count == 0 && type == FUSB_PD_GOODCRC)
			continue;
		if (!fusb_pd_sink_header(header))
			return (EPROTO);
		sc->pd_rx_count++;
		if (count == 0 && type == FUSB_PD_SOFT_RESET) {
			sc->pd_tx_busy = false;
			sc->pd_pending.valid = 0;
			sc->pd_tx_id = 0;
			sc->pd_rx_id = -1;
			error = fusb_write(sc, FUSB_RESET, FUSB_PD_RESET);
			if (error == 0)
				error = fusb_pd_send(sc, FUSB_PD_ACCEPT, NULL, 0,
				    FUSB_PD_TX_SOFT_ACCEPT);
			return (error);
		}
		id = (header >> 9) & 7;
		if ((int)id == sc->pd_rx_id)
			continue;
		sc->pd_rx_id = id;
		for (i = 0; i < count; i++)
			objects[i] = le32dec(data + i * 4);
		if (count == 1 && type == FUSB_PD_REQUEST) {
			sc->pd_vdm_command = 0;
			sc->pd_state = FUSB_PD_WAIT_REQUEST;
			error = fusb_pd_send(sc,
			    fusb_pd_request_valid(sc->pd_pdo, objects[0]) ?
			    FUSB_PD_ACCEPT : FUSB_PD_REJECT, NULL, 0,
			    fusb_pd_request_valid(sc->pd_pdo, objects[0]) ?
			    FUSB_PD_TX_ACCEPT : FUSB_PD_TX_OTHER);
		} else if (count != 0 && type == FUSB_PD_VENDOR) {
			error = fusb_pd_vdm(sc, objects, count);
		} else if (count == 0 && type == FUSB_PD_GET_SOURCE_CAP) {
			error = fusb_pd_send(sc, FUSB_PD_SOURCE_CAP, &sc->pd_pdo, 1,
			    FUSB_PD_TX_OTHER);
		} else if (count == 0 && type >= 8 && type <= 11) {
			error = fusb_pd_send(sc, FUSB_PD_REJECT, NULL, 0, FUSB_PD_TX_OTHER);
		} else
			error = 0;
		if (error != 0)
			return (error);
	}
	return (EOVERFLOW);
}

static void
fusb_pd_irq(struct fusb302_softc *sc, uint8_t interrupta, uint8_t interruptb)
{
	struct fusb_pd_pending pending;
	uint8_t control;
	int error, kind;

	if (!sc->pd_active)
		return;
	if ((interrupta & FUSB_PD_INT_HARDRST) != 0) {
		sc->pd_state = FUSB_PD_HARD_RESET;
		fusb_pd_schedule(sc, 1);
		return;
	}
	if (sc->pd_state == FUSB_PD_HARD_RESET)
		return;
	if ((interrupta & FUSB_PD_INT_RETRYFAIL) != 0) {
		error = fusb_pd_retry_caps(sc);
		if (error != 0)
			fusb_pd_fail(sc, error);
		return;
	}
	if ((interrupta & FUSB_PD_INT_TXSENT) != 0 && sc->pd_tx_busy) {
		kind = sc->pd_tx_kind;
		sc->pd_tx_busy = false;
		sc->pd_tx_id = (sc->pd_tx_id + 1) & 7;
		if (sc->pd_pending.valid) {
			pending = sc->pd_pending;
			sc->pd_pending.valid = 0;
			error = fusb_pd_send(sc, pending.type, pending.objects,
			    pending.count, pending.kind);
			if (error != 0) {
				fusb_pd_fail(sc, error);
				return;
			}
		}
		switch (kind) {
		case FUSB_PD_TX_ACCEPT:
			sc->pd_state = FUSB_PD_TRANSITION;
			fusb_pd_schedule(sc, 30);
			break;
		case FUSB_PD_TX_READY:
			if (sc->pd_state == FUSB_PD_TRANSITION) {
				error = fusb_read(sc, FUSB_CONTROL0, &control);
				if (error == 0)
					error = fusb_write(sc, FUSB_CONTROL0,
					    (control & ~0x0c) | fusb_pd_host_current(sc->pd_pdo));
				if (error == 0)
					error = fusb_pd_vdm_next(sc, FUSB_PD_IDENTITY);
				if (error != 0)
					fusb_pd_fail(sc, error);
			}
			break;
		case FUSB_PD_TX_SOFT_ACCEPT:
			sc->pd_state = FUSB_PD_SEND_CAPS;
			fusb_pd_schedule(sc, 30);
			break;
		default:
			if (sc->pd_state != FUSB_PD_TRANSITION)
				fusb_pd_schedule(sc, 500);
			break;
		}
	}
	if (sc->pd_active && ((interrupta & 0x06) != 0 || (interruptb & 1) != 0)) {
		error = fusb_pd_receive(sc);
		if (error != 0)
			fusb_pd_fail(sc, error);
	}
}

static int
fusb_clear_interrupts(struct fusb302_softc *sc)
{
	uint8_t value;
	int error;

	error = fusb_read(sc, FUSB_INTERRUPT, &value);
	if (error == 0)
		error = fusb_read(sc, FUSB_INTERRUPTA, &value);
	if (error == 0)
		error = fusb_read(sc, FUSB_INTERRUPTB, &value);
	return (error);
}

static int
fusb_start_toggle(struct fusb302_softc *sc)
{
	int error;

	fusb_pd_stop(sc);
	sc->attached = false;
	sc->orientation = -1;
	sc->cable_ra = false;

	error = fusb_write(sc, FUSB_CONTROL0, FUSB_CONTROL0_MASKED);
	if (error == 0)
		error = fusb_write(sc, FUSB_CONTROL2, FUSB_CONTROL2_DFP);
	if (error == 0)
		error = fusb_write(sc, FUSB_CONTROL2, 0);
	if (error == 0)
		error = fusb_write(sc, FUSB_MASK, 0xff);
	if (error == 0)
		error = fusb_write(sc, FUSB_MASKA, 0xff);
	if (error == 0)
		error = fusb_write(sc, FUSB_MASKB, 0xff);
	if (error == 0)
		error = fusb_write(sc, FUSB_SWITCHES0, 0);
	if (error == 0)
		error = fusb_clear_interrupts(sc);
	if (error == 0)
		error = fusb_write(sc, FUSB_CONTROL2, FUSB_CONTROL2_DFP);
	if (error == 0)
		error = fusb_write(sc, FUSB_MASKA, FUSB_MASKA_TOGDONE);
	if (error == 0)
		error = fusb_write(sc, FUSB_CONTROL2, FUSB_CONTROL2_TOGGLE);
	if (error == 0)
		error = fusb_write(sc, FUSB_CONTROL0, FUSB_CONTROL0_UNMASKED);
	return (error);
}

static int
fusb_measure_cc(struct fusb302_softc *sc, uint8_t switches,
    enum fusb_cc_state *state)
{
	uint8_t status;
	int error;

	error = fusb_write(sc, FUSB_SWITCHES0, switches);
	if (error == 0)
		error = fusb_write(sc, FUSB_MEASURE, FUSB_MDAC_RD);
	if (error != 0)
		return (error);
	DELAY(100);
	error = fusb_read(sc, FUSB_STATUS0, &status);
	if (error != 0)
		return (error);
	if ((status & FUSB_STATUS0_COMP) != 0) {
		*state = FUSB_CC_OPEN;
		return (0);
	}

	error = fusb_write(sc, FUSB_MEASURE, FUSB_MDAC_RA);
	if (error != 0)
		return (error);
	DELAY(100);
	error = fusb_read(sc, FUSB_STATUS0, &status);
	if (error != 0)
		return (error);
	*state = (status & FUSB_STATUS0_COMP) != 0 ? FUSB_CC_RD : FUSB_CC_RA;
	return (0);
}

static const char *
fusb_cc_name(enum fusb_cc_state state)
{

	switch (state) {
	case FUSB_CC_OPEN:
		return ("Open");
	case FUSB_CC_RD:
		return ("Rd");
	case FUSB_CC_RA:
		return ("Ra");
	}
	return ("invalid");
}

static int
fusb_set_disconnected(struct fusb302_softc *sc)
{
	int error, first_error;

	fusb_pd_stop(sc);
	sc->pd_vid = sc->pd_pid = sc->pd_dp_mode = 0;
	sc->pd_dp_entered = 0;
	sc->pd_dp_status = 0;
	first_error = 0;
	if (sc->vbus_enabled) {
		error = regulator_disable(sc->vbus_supply);
		if (error == 0) {
			sc->vbus_enabled = false;
			/* FUSB302 cannot report vSafe0V; use the USB PD limit. */
			pause("fusbdsg", MAX(1, hz * FUSB_VSAFE0V_MS / 1000));
		} else if (first_error == 0)
			first_error = error;
	}
	error = USB_ROLE_SWITCH_SET(sc->role_switch, USB_ROLE_NONE);
	if (error != 0 && first_error == 0)
		first_error = error;
	if (error == 0) {
		error = TYPEC_SWITCH_SET(sc->orientation_switch,
		    TYPEC_ORIENTATION_NONE);
		if (error != 0 && first_error == 0)
			first_error = error;
	}
	return (first_error);
}

static int
fusb_set_connected(struct fusb302_softc *sc, int orientation)
{
	enum typec_orientation typec_orientation;
	int error;

	typec_orientation = orientation == 0 ? TYPEC_ORIENTATION_NORMAL :
	    TYPEC_ORIENTATION_REVERSE;

	/* Stop the old role before changing the SuperSpeed lane mapping. */
	error = USB_ROLE_SWITCH_SET(sc->role_switch, USB_ROLE_NONE);
	if (error != 0)
		return (error);
	error = TYPEC_SWITCH_SET(sc->orientation_switch, typec_orientation);
	if (error != 0)
		return (error);
	if (!sc->vbus_enabled) {
		error = regulator_enable(sc->vbus_supply);
		if (error != 0)
			goto fail;
		sc->vbus_enabled = true;
	}
	error = USB_ROLE_SWITCH_SET(sc->role_switch, USB_ROLE_HOST);
	if (error == 0)
		return (0);

fail:
	(void)fusb_set_disconnected(sc);
	return (error);
}

static void
fusb_pd_worker(void *arg, int pending)
{
	struct fusb302_softc *sc;
	uint8_t status;
	int remaining, error;

	sc = arg;
	sx_xlock(&sc->io_lock);
	if (!sc->pd_active)
		goto out;
	remaining = (int)(sc->pd_deadline - (unsigned)ticks);
	if (remaining > 0) {
		taskqueue_enqueue_timeout(taskqueue_thread, &sc->pd_task, remaining);
		goto out;
	}
	if (sc->pd_state == FUSB_PD_HARD_RESET) {
		sc->pd_hard_resets++;
		fusb_pd_stop(sc);
		error = fusb_set_disconnected(sc);
		if (error == 0)
			error = fusb_start_toggle(sc);
	} else if (!sc->pd_tx_busy && sc->pd_state == FUSB_PD_SEND_CAPS) {
		error = fusb_read(sc, FUSB_STATUS0, &status);
		if (error == 0 && (status & 0x80) == 0)
			error = ENXIO;
		if (error == 0) {
			sc->pd_state = FUSB_PD_WAIT_REQUEST;
			sc->pd_caps_attempts++;
			error = fusb_pd_send(sc, FUSB_PD_SOURCE_CAP, &sc->pd_pdo,
			    1, FUSB_PD_TX_CAPS);
		}
	} else if (!sc->pd_tx_busy && sc->pd_state == FUSB_PD_TRANSITION) {
		error = fusb_pd_send(sc, FUSB_PD_PS_RDY, NULL, 0, FUSB_PD_TX_READY);
	} else if (!sc->pd_tx_busy && sc->pd_state == FUSB_PD_DONE) {
		if (sc->pd_auto && sc->pd_dp_entered &&
		    !sc->pd_dp_requested && !sc->pd_auto_attempted) {
			sc->pd_auto_attempted = true;
			sc->pd_auto_error = fusb_pd_configure(sc, 1);
			if (sc->pd_auto_error != 0)
				device_printf(sc->dev, "automatic DP configure: %d; USB retained\n",
				    sc->pd_auto_error);
		}
		goto out;
	} else
		error = fusb_pd_retry_caps(sc);
	if (error != 0)
		fusb_pd_fail(sc, error);
out:
	sx_xunlock(&sc->io_lock);
}

static void
fusb_state_retry(void *arg)
{
	struct fusb302_softc *sc;

	sc = arg;
	taskqueue_enqueue(taskqueue_thread, &sc->state_task);
}

static void
fusb_state_task(void *arg, int pending)
{
	struct fusb302_softc *sc;
	int error, orientation, pd_error;
	bool attached;

	sc = arg;
	sx_xlock(&sc->io_lock);
	mtx_lock(&sc->state_mtx);
	attached = sc->desired_attached;
	orientation = sc->desired_orientation;
	mtx_unlock(&sc->state_mtx);

	error = attached ? fusb_set_connected(sc, orientation) :
	    fusb_set_disconnected(sc);
	if (error == 0 && attached) {
		pd_error = fusb_pd_start(sc);
		if (pd_error != 0)
			fusb_pd_fail(sc, pd_error);
	}
	sx_xunlock(&sc->io_lock);
	if (error == EBUSY) {
		callout_reset(&sc->state_callout,
		    MAX(1, hz * FUSB_ROLE_RETRY_MS / 1000),
		    fusb_state_retry, sc);
		return;
	}
	callout_stop(&sc->state_callout);
	if (error != 0) {
		sc->error_count++;
		device_printf(sc->dev, "Type-C %s failed: %d\n",
		    attached ? "host attach" : "detach", error);
	} else
		device_printf(sc->dev, "Type-C port %s%s\n",
		    attached ? "active orientation=" : "inactive",
		    attached ? (orientation == 0 ? "normal" : "reverse") : "");
}

static void
fusb_schedule_state(struct fusb302_softc *sc, bool attached, int orientation)
{

	mtx_lock(&sc->state_mtx);
	sc->desired_attached = attached;
	sc->desired_orientation = orientation;
	mtx_unlock(&sc->state_mtx);
	taskqueue_enqueue(taskqueue_thread, &sc->state_task);
}

static int
fusb_handle_togdone(struct fusb302_softc *sc)
{
	enum fusb_cc_state active, other, cc1, cc2;
	uint8_t active_switch, other_switch, status0, status1a, togss;
	int error, orientation;

	error = fusb_read(sc, FUSB_STATUS1A, &status1a);
	if (error != 0)
		return (error);
	togss = status1a & FUSB_TOGSS_MASK;
	sc->last_togss = togss;
	if (togss == FUSB_TOGSS_SRC1) {
		orientation = 0;
		active_switch = FUSB_CC1_PU_MEASURE;
		other_switch = FUSB_CC2_PU_MEASURE;
	} else if (togss == FUSB_TOGSS_SRC2) {
		orientation = 1;
		active_switch = FUSB_CC2_PU_MEASURE;
		other_switch = FUSB_CC1_PU_MEASURE;
	} else {
		sc->invalid_count++;
		device_printf(sc->dev, "invalid TOGSS=0x%02x\n", togss);
		return (fusb_start_toggle(sc));
	}

	error = fusb_write(sc, FUSB_CONTROL0, FUSB_CONTROL0_MASKED);
	if (error == 0)
		error = fusb_write(sc, FUSB_MASK, 0xff);
	if (error == 0)
		error = fusb_measure_cc(sc, active_switch, &active);
	if (error == 0)
		error = fusb_write(sc, FUSB_CONTROL2, FUSB_CONTROL2_DFP);
	if (error == 0)
		error = fusb_write(sc, FUSB_CONTROL2, 0);
	if (error == 0)
		error = fusb_write(sc, FUSB_MASKA, 0xff);
	if (error == 0)
		error = fusb_measure_cc(sc, other_switch, &other);
	if (error != 0)
		return (error);

	if (orientation == 0) {
		cc1 = active;
		cc2 = other;
	} else {
		cc1 = other;
		cc2 = active;
	}
	if (cc1 == FUSB_CC_RD &&
	    (cc2 == FUSB_CC_OPEN || cc2 == FUSB_CC_RA)) {
		orientation = 0;
		active_switch = FUSB_CC1_PU_MEASURE;
	} else if (cc2 == FUSB_CC_RD &&
	    (cc1 == FUSB_CC_OPEN || cc1 == FUSB_CC_RA)) {
		orientation = 1;
		active_switch = FUSB_CC2_PU_MEASURE;
	} else {
		sc->invalid_count++;
		if ((cc1 == FUSB_CC_OPEN && cc2 == FUSB_CC_RA) ||
		    (cc1 == FUSB_CC_RA && cc2 == FUSB_CC_OPEN)) {
			/* A cable without a sink must not busy-loop TOGDONE. */
			if (sc->invalid_count == 1)
				device_printf(sc->dev,
				    "powered cable without sink; waiting for Rd\n");
			taskqueue_enqueue_timeout(taskqueue_thread,
			    &sc->cable_retry_task,
			    MAX(1, hz * FUSB_CABLE_RETRY_MS / 1000));
			return (0);
		}
		device_printf(sc->dev,
		    "rejected TOGSS orientation=%s "
		    "cc1=%s cc2=%s togss=0x%02x invalid=%d\n",
		    orientation == 0 ? "normal" : "reverse",
		    fusb_cc_name(cc1), fusb_cc_name(cc2), togss,
		    sc->invalid_count);
		return (fusb_start_toggle(sc));
	}

	error = fusb_write(sc, FUSB_SWITCHES0, active_switch);
	if (error == 0)
		error = fusb_write(sc, FUSB_MEASURE, FUSB_MDAC_RD);
	if (error == 0)
		error = fusb_write(sc, FUSB_MASK, FUSB_MASK_COMP_ONLY);
	if (error == 0)
		DELAY(100);
	if (error == 0)
		error = fusb_clear_interrupts(sc);
	if (error == 0)
		error = fusb_read(sc, FUSB_STATUS0, &status0);
	if (error == 0 && (status0 & FUSB_STATUS0_COMP) != 0) {
		sc->invalid_count++;
		device_printf(sc->dev,
		    "active CC opened "
		    "during attach validation; restarting toggle\n");
		return (fusb_start_toggle(sc));
	}
	if (error == 0)
		error = fusb_write(sc, FUSB_CONTROL0, FUSB_CONTROL0_UNMASKED);
	if (error != 0)
		return (error);

	sc->orientation = orientation;
	sc->attached = true;
	sc->cable_ra = (orientation == 0 ? cc2 : cc1) == FUSB_CC_RA;
	sc->attach_count++;
	device_printf(sc->dev,
	    "Type-C CC attach orientation=%s "
	    "cc1=%s cc2=%s togss=0x%02x count=%d\n",
	    orientation == 0 ? "normal" : "reverse", fusb_cc_name(cc1),
	    fusb_cc_name(cc2), togss, sc->attach_count);
	fusb_schedule_state(sc, true, orientation);
	return (0);
}

static void
fusb_fail(struct fusb302_softc *sc, const char *where, int error)
{

	fusb_pd_stop(sc);
	sc->attached = false;
	sc->orientation = -1;
	sc->error_count++;
	device_printf(sc->dev,
	    "%s failed: %d; controller stopped\n",
	    where, error);
	fusb_schedule_state(sc, false, -1);
	(void)fusb_write(sc, FUSB_RESET, FUSB_SW_RESET);
}

static void
fusb_cable_retry(void *arg, int pending)
{
	struct fusb302_softc *sc;
	int error;

	sc = arg;
	sx_xlock(&sc->io_lock);
	error = fusb_start_toggle(sc);
	if (error != 0)
		fusb_fail(sc, "cable-only retry", error);
	sx_xunlock(&sc->io_lock);
}

static void
fusb_intr_locked(struct fusb302_softc *sc)
{
	uint8_t interrupt, interrupta, interruptb, status0;
	int error;

	sc->irq_count++;
	error = fusb_read(sc, FUSB_INTERRUPT, &interrupt);
	if (error == 0)
		error = fusb_read(sc, FUSB_INTERRUPTA, &interrupta);
	if (error == 0)
		error = fusb_read(sc, FUSB_INTERRUPTB, &interruptb);
	if (error == 0)
		error = fusb_read(sc, FUSB_STATUS0, &status0);
	if (error != 0) {
		fusb_fail(sc, "IRQ snapshot", error);
		return;
	}

	if (bootverbose)
		device_printf(sc->dev,
		    "IRQ int=%02x inta=%02x intb=%02x status0=%02x count=%d\n",
		    interrupt, interrupta, interruptb, status0, sc->irq_count);
	if (sc->pd_active && (interrupta & 0x80) != 0) {
		fusb_fail(sc, "PD VCONN over-current/temperature", EIO);
		return;
	}
	if ((interrupta & FUSB_INT_TOGDONE) != 0) {
		error = fusb_handle_togdone(sc);
		if (error != 0)
			fusb_fail(sc, "TOGDONE", error);
		return;
	}

	if (sc->attached && (interrupt & FUSB_INT_COMP_CHNG) != 0 &&
	    (status0 & FUSB_STATUS0_COMP) != 0) {
		sc->attached = false;
		sc->orientation = -1;
		sc->detach_count++;
		sc->pd_hard_resets = 0;
		device_printf(sc->dev, "Type-C detach count=%d\n",
		    sc->detach_count);
		fusb_schedule_state(sc, false, -1);
		error = fusb_start_toggle(sc);
		if (error != 0)
			fusb_fail(sc, "detach restart", error);
		return;
	}
	fusb_pd_irq(sc, interrupta, interruptb);
}

static void
fusb302_intr(void *arg)
{
	struct fusb302_softc *sc;

	sc = arg;
	sx_xlock(&sc->io_lock);
	fusb_intr_locked(sc);
	sx_xunlock(&sc->io_lock);
}

static device_t
fusb_graph_find_provider(phandle_t node, const char *property)
{
	phandle_t endpoint, port, provider, remote;
	device_t dev;
	uint32_t index;

	for (index = 0; index < 4; index++) {
		port = ofw_graph_get_port_by_idx(node, index);
		if (port == 0)
			continue;
		endpoint = ofw_graph_get_endpoint_by_idx(port, 0);
		if (endpoint == 0)
			continue;
		remote = ofw_graph_get_remote_endpoint(endpoint);
		if (remote == 0)
			continue;
		provider = ofw_graph_get_remote_parent(remote);
		if (provider == 0 || !OF_hasprop(provider, property))
			continue;
		dev = OF_device_from_xref(OF_xref_from_node(provider));
		if (dev != NULL)
			return (dev);
	}
	return (NULL);
}

static int
fusb_get_links(struct fusb302_softc *sc)
{
	phandle_t connector;
	char data_role[16], power_role[16];
	int error;

	connector = ofw_bus_find_child(sc->node, "connector");
	if (connector == 0) {
		device_printf(sc->dev, "usb-c-connector child is missing\n");
		return (ENXIO);
	}

	memset(data_role, 0, sizeof(data_role));
	memset(power_role, 0, sizeof(power_role));
	(void)OF_getprop(connector, "data-role", data_role,
	    sizeof(data_role) - 1);
	(void)OF_getprop(connector, "power-role", power_role,
	    sizeof(power_role) - 1);
	if ((strcmp(data_role, "host") != 0 &&
	    strcmp(data_role, "dual") != 0) ||
	    (strcmp(power_role, "source") != 0 &&
	    strcmp(power_role, "dual") != 0)) {
		device_printf(sc->dev,
		    "only host/source policy is currently supported\n");
		return (EOPNOTSUPP);
	}

	sc->role_switch = fusb_graph_find_provider(connector,
	    "usb-role-switch");
	if (sc->role_switch == NULL)
		sc->role_switch = fusb_graph_find_provider(sc->node,
		    "usb-role-switch");
	sc->orientation_switch = fusb_graph_find_provider(connector,
	    "orientation-switch");
	if (sc->role_switch == NULL || sc->orientation_switch == NULL) {
		device_printf(sc->dev,
		    "Type-C graph providers are not attached\n");
		return (ENXIO);
	}

	error = regulator_get_by_ofw_property(sc->dev, sc->node,
	    "vbus-supply", &sc->vbus_supply);
	if (error != 0) {
		device_printf(sc->dev, "cannot get vbus-supply: %d\n", error);
		return (error);
	}
	sc->pd_auto = OF_hasprop(connector, "freebsd,displayport-auto");
	if (fusb_pd_enable == 1 || (fusb_pd_enable < 0 && sc->pd_auto)) {
		if (OF_getencprop(connector, "source-pdos", &sc->pd_pdo,
		    sizeof(sc->pd_pdo)) != sizeof(sc->pd_pdo) ||
		    !fusb_pd_fixed_5v(sc->pd_pdo)) {
			device_printf(sc->dev,
			    "PD disabled: first source PDO must be fixed 5V, at most 3A\n");
		} else {
			/* Do not advertise unsupported role swaps or peak currents. */
			sc->pd_pdo &= 0x040fffff;
			sc->pd_enabled = 1;
		}
	}
	return (0);
}

static int
fusb302_probe(device_t dev)
{

	if (!ofw_bus_status_okay(dev) ||
	    ofw_bus_search_compatible(dev, fusb302_compat)->ocd_data == 0)
		return (ENXIO);
	device_set_desc(dev, "FUSB302 Type-C source controller");
	return (BUS_PROBE_DEFAULT);
}

static int
fusb_pd_mode_sysctl(SYSCTL_HANDLER_ARGS)
{
	struct fusb302_softc *sc;
	int value, error;

	sc = arg1;
	sx_xlock(&sc->io_lock);
	value = sc->pd_dp_entered;
	sx_xunlock(&sc->io_lock);
	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 0 && value != 1)
		return (EINVAL);
	sx_xlock(&sc->io_lock);
	if (!sc->pd_active || !fusb_pd_dp_sink_mode(sc->pd_dp_mode))
		error = ENXIO;
	else if (sc->pd_state != FUSB_PD_DONE || sc->pd_tx_busy || sc->pd_pending.valid)
		error = EBUSY;
	else if (value != sc->pd_dp_entered)
		error = fusb_pd_vdm_next(sc, value ? FUSB_PD_ENTER_MODE : FUSB_PD_EXIT_MODE);
	sx_xunlock(&sc->io_lock);
	return (error);
}

static int
fusb_pd_configure(struct fusb302_softc *sc, int value)
{
	int error, restore_error;

	sx_assert(&sc->io_lock, SA_XLOCKED);
	error = 0;
	if (!sc->pd_active || !sc->pd_dp_entered ||
	    !fusb_pd_dp_sink_mode(sc->pd_dp_mode)) {
		error = ENXIO;
		goto out;
	}
	if (sc->pd_state != FUSB_PD_DONE || sc->pd_tx_busy || sc->pd_pending.valid) {
		error = EBUSY;
		goto out;
	}
	if (value == sc->pd_dp_configured)
		goto out;
	if (value) {
		sc->pd_dp_pin = fusb_pd_dp_pin(sc->pd_dp_mode);
		if (sc->pd_dp_pin == 8)
			error = USB_ROLE_SWITCH_SET(sc->role_switch, USB_ROLE_HOST);
		else {
			error = USB_ROLE_SWITCH_SET(sc->role_switch, USB_ROLE_NONE);
			if (error == EBUSY) {
				error = USB_ROLE_SWITCH_SUPERSPEED(sc->role_switch, false);
				if (error == 0)
					sc->pd_usb2_only = true;
			}
		}
		if (error != 0) {
			sc->pd_dp_pin = 0;
			goto out;
		}
		sc->pd_mux_prepared = true;
		error = TYPEC_MUX_SET(sc->orientation_switch,
		    sc->pd_dp_pin == 8 ? TYPEC_MUX_DP_D : TYPEC_MUX_DP_C);
		if (error != 0) {
			restore_error = fusb_pd_restore_usb(sc);
			if (restore_error != 0)
				fusb_pd_fail(sc, restore_error);
			goto out;
		}
	}
	sc->pd_dp_requested = value != 0;
	error = fusb_pd_vdm_next(sc, FUSB_PD_USB_CONFIG);
	if (error != 0)
		fusb_pd_fail(sc, error);
out:
	return (error);
}

static int
fusb_pd_config_sysctl(SYSCTL_HANDLER_ARGS)
{
	struct fusb302_softc *sc;
	int value, error;

	sc = arg1;
	sx_xlock(&sc->io_lock);
	value = sc->pd_dp_configured;
	sx_xunlock(&sc->io_lock);
	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 0 && value != 1)
		return (EINVAL);
	sx_xlock(&sc->io_lock);
	error = fusb_pd_configure(sc, value);
	sx_xunlock(&sc->io_lock);
	return (error);
}

static void
fusb302_add_sysctls(struct fusb302_softc *sc)
{
	struct sysctl_ctx_list *ctx;
	struct sysctl_oid_list *children;

	ctx = device_get_sysctl_ctx(sc->dev);
	children = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "orientation", CTLFLAG_RD,
	    &sc->orientation, 0, "-1 none, 0 normal/CC1, 1 reverse/CC2");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "last_togss", CTLFLAG_RD,
	    &sc->last_togss, 0, "Last raw TOGSS field");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "irq_count", CTLFLAG_RD,
	    &sc->irq_count, 0, "Interrupt count");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "attach_count", CTLFLAG_RD,
	    &sc->attach_count, 0, "Validated attach count");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "detach_count", CTLFLAG_RD,
	    &sc->detach_count, 0, "Comparator detach count");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "invalid_count", CTLFLAG_RD,
	    &sc->invalid_count, 0, "Rejected TOGDONE count");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "error_count", CTLFLAG_RD,
	    &sc->error_count, 0, "Controller and role lifecycle error count");
	SYSCTL_ADD_BOOL(ctx, children, OID_AUTO, "pd_auto", CTLFLAG_RD,
	    &sc->pd_auto, 0, "Connector requests automatic DP configuration");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "pd_auto_error", CTLFLAG_RD,
	    &sc->pd_auto_error, 0, "Last automatic DP Configure errno");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "pd_enabled", CTLFLAG_RD,
	    &sc->pd_enabled, 0, "Experimental fixed-5V PD source enabled");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "pd_state", CTLFLAG_RD,
	    &sc->pd_state, 0, "PD discovery state: 0 off, 7 done, 8 failed");
	SYSCTL_ADD_BOOL(ctx, children, OID_AUTO, "pd_usb2_only", CTLFLAG_RD,
	    &sc->pd_usb2_only, 0, "DP pin C retains USB2 with USB3 PHY released");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "pd_rx_count", CTLFLAG_RD,
	    &sc->pd_rx_count, 0, "Received PD messages excluding GoodCRC");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "pd_tx_count", CTLFLAG_RD,
	    &sc->pd_tx_count, 0, "Submitted PD messages");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "pd_errors", CTLFLAG_RD,
	    &sc->pd_errors, 0, "PD discovery failures");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "pd_caps_attempts", CTLFLAG_RD,
	    &sc->pd_caps_attempts, 0, "Source capability advertisement attempts");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "pd_hard_resets", CTLFLAG_RD,
	    &sc->pd_hard_resets, 0, "Received hard resets since the last physical detach");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "vconn_enabled", CTLFLAG_RD,
	    &sc->vconn_enabled, 0, "VCONN switch requested on the non-Rd CC pin");
	SYSCTL_ADD_UINT(ctx, children, OID_AUTO, "pd_vid", CTLFLAG_RD,
	    &sc->pd_vid, 0, "Partner identity vendor ID");
	SYSCTL_ADD_UINT(ctx, children, OID_AUTO, "pd_pid", CTLFLAG_RD,
	    &sc->pd_pid, 0, "Partner identity product ID");
	SYSCTL_ADD_UINT(ctx, children, OID_AUTO, "pd_dp_mode", CTLFLAG_RD,
	    &sc->pd_dp_mode, 0, "First DisplayPort capability VDO");
	SYSCTL_ADD_UINT(ctx, children, OID_AUTO, "pd_dp_pin", CTLFLAG_RD,
	    &sc->pd_dp_pin, 0, "Prepared DP pin assignment: 0 USB, 4 C, 8 D");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "pd_dp_enter",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE, sc, 0, fusb_pd_mode_sysctl,
	    "I", "PD-only DP mode: 0 exit, 1 enter; does not Configure lanes");
	SYSCTL_ADD_UINT(ctx, children, OID_AUTO, "pd_dp_status", CTLFLAG_RD,
	    &sc->pd_dp_status, 0, "Partner DisplayPort status VDO");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "pd_dp_configured",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE, sc, 0, fusb_pd_config_sysctl,
	    "I", "Experimental DP: 1 prepare/configure pin C or D, 0 restore USB");
}

static void
fusb302_init_locked(struct fusb302_softc *sc)
{
	uint8_t device_id;
	int error;

	error = fusb_get_links(sc);
	if (error != 0) {
		sc->error_count++;
		return;
	}
	(void)regulator_stop(sc->vbus_supply);
	error = bus_activate_resource(sc->dev, SYS_RES_IRQ, sc->irq_rid,
	    sc->irq_res);
	if (error != 0) {
		sc->error_count++;
		device_printf(sc->dev,
		    "cannot activate IRQ %ju: "
		    "%d\n", (uintmax_t)rman_get_start(sc->irq_res), error);
		return;
	}
	if (bootverbose)
		device_printf(sc->dev, "IRQ %ju activated\n",
		    (uintmax_t)rman_get_start(sc->irq_res));

	error = fusb_read(sc, FUSB_DEVICE_ID, &device_id);
	if (error != 0) {
		sc->error_count++;
		device_printf(sc->dev, "cannot read device ID: %d\n", error);
		return;
	}
	error = fusb_write(sc, FUSB_RESET, FUSB_SW_RESET);
	if (error == 0)
		error = fusb_write(sc, FUSB_CONTROL0, FUSB_CONTROL0_MASKED);
	if (error == 0)
		error = fusb_write(sc, FUSB_POWER, FUSB_POWER_ALL);
	if (error == 0)
		error = fusb_write(sc, FUSB_MASK, 0xff);
	if (error == 0)
		error = fusb_write(sc, FUSB_MASKA, 0xff);
	if (error == 0)
		error = fusb_write(sc, FUSB_MASKB, 0xff);
	if (error == 0)
		error = fusb_clear_interrupts(sc);
	if (error != 0) {
		fusb_fail(sc, "deferred initialization", error);
		return;
	}

	error = bus_setup_intr(sc->dev, sc->irq_res,
	    INTR_TYPE_MISC | INTR_MPSAFE, NULL, fusb302_intr, sc,
	    &sc->irq_cookie);
	if (error != 0) {
		sc->error_count++;
		device_printf(sc->dev, "cannot setup interrupt: %d\n", error);
		(void)fusb_write(sc, FUSB_RESET, FUSB_SW_RESET);
		return;
	}

	error = fusb_start_toggle(sc);
	if (error != 0) {
		fusb_fail(sc, "initial toggle", error);
		return;
	}
	device_printf(sc->dev,
	    "Type-C host policy active id=0x%02x\n", device_id);
	return;
}

static void
fusb302_init(void *arg)
{
	struct fusb302_softc *sc;

	sc = arg;
	config_intrhook_disestablish(&sc->init_hook);
	sx_xlock(&sc->io_lock);
	fusb302_init_locked(sc);
	sx_xunlock(&sc->io_lock);
}

static int
fusb302_attach(device_t dev)
{
	struct fusb302_softc *sc;
	int error;

	sc = device_get_softc(dev);
	sc->dev = dev;
	sc->node = ofw_bus_get_node(dev);
	sc->orientation = -1;
	sc->desired_orientation = -1;
	sx_init(&sc->io_lock, "fusb302 io");
	mtx_init(&sc->state_mtx, "fusb302 state", NULL, MTX_DEF);
	TASK_INIT(&sc->state_task, 0, fusb_state_task, sc);
	callout_init(&sc->state_callout, 1);
	TIMEOUT_TASK_INIT(taskqueue_thread, &sc->cable_retry_task, 0,
	    fusb_cable_retry, sc);
	TIMEOUT_TASK_INIT(taskqueue_thread, &sc->pd_task, 0, fusb_pd_worker, sc);
	sc->irq_rid = 0;
	sc->irq_res = bus_alloc_resource_any(dev, SYS_RES_IRQ, &sc->irq_rid,
	    0);
	if (sc->irq_res == NULL) {
		device_printf(dev, "cannot allocate interrupt\n");
		mtx_destroy(&sc->state_mtx);
		sx_destroy(&sc->io_lock);
		return (ENXIO);
	}

	fusb302_add_sysctls(sc);
	sc->init_hook.ich_func = fusb302_init;
	sc->init_hook.ich_arg = sc;
	error = config_intrhook_establish(&sc->init_hook);
	if (error != 0) {
		bus_release_resource(dev, SYS_RES_IRQ, sc->irq_rid, sc->irq_res);
		sc->irq_res = NULL;
		mtx_destroy(&sc->state_mtx);
		sx_destroy(&sc->io_lock);
		return (ENOMEM);
	}
	return (0);
}

static int
fusb302_detach(device_t dev)
{
	struct fusb302_softc *sc;

	sc = device_get_softc(dev);
	config_intrhook_drain(&sc->init_hook);
	if (sc->irq_cookie != NULL)
		bus_teardown_intr(dev, sc->irq_res, sc->irq_cookie);
	taskqueue_drain_timeout(taskqueue_thread, &sc->cable_retry_task);
	callout_drain(&sc->state_callout);
	taskqueue_drain(taskqueue_thread, &sc->state_task);
	sx_xlock(&sc->io_lock);
	fusb_pd_stop(sc);
	sx_xunlock(&sc->io_lock);
	taskqueue_drain_timeout(taskqueue_thread, &sc->pd_task);
	if (sc->role_switch != NULL && sc->orientation_switch != NULL)
		(void)fusb_set_disconnected(sc);
	if (sc->irq_cookie != NULL)
		(void)fusb_write(sc, FUSB_RESET, FUSB_SW_RESET);
	if (sc->vbus_supply != NULL)
		regulator_release(sc->vbus_supply);
	if (sc->irq_res != NULL)
		bus_release_resource(dev, SYS_RES_IRQ, sc->irq_rid, sc->irq_res);
	mtx_destroy(&sc->state_mtx);
	sx_destroy(&sc->io_lock);
	return (0);
}

static device_method_t fusb302_methods[] = {
	DEVMETHOD(device_probe,		fusb302_probe),
	DEVMETHOD(device_attach,	fusb302_attach),
	DEVMETHOD(device_detach,	fusb302_detach),

	DEVMETHOD_END
};

static driver_t fusb302_driver = {
	"fusb302",
	fusb302_methods,
	sizeof(struct fusb302_softc)
};

DRIVER_MODULE(fusb302, iicbus, fusb302_driver, 0, 0);
MODULE_DEPEND(fusb302, iicbus, IICBUS_MINVER, IICBUS_PREFVER,
    IICBUS_MAXVER);
IICBUS_FDT_PNP_INFO(fusb302_compat);
