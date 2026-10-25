/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Fang, Wei-Xiang (Yuri) <am910021@gmail.com>
 */

#include <sys/param.h>
#include <sys/bus.h>
#include <sys/endian.h>
#include <sys/eventhandler.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/module.h>
#include <sys/rman.h>
#include <sys/sx.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/taskqueue.h>

#include <machine/bus.h>
#include <dev/extres/clk/clk.h>
#include <dev/extres/hwreset/hwreset.h>
#include <dev/ofw/ofw_bus.h>
#include <dev/ofw/ofw_bus_subr.h>
#include <dev/drm2/drmP.h>
#include <dev/drm2/drm_dp_helper.h>

#include "rk3588_dp_aux.h"
#include "rk3588_power.h"
#include "rk3588_usbdp_dp.h"
#include "rk3588_dp_video.h"

#define DP_CCTL		0x0200
#define DP_RESET	0x0204
#define DP_VIDEO	0x0300
#define DP_AUX_CMD	0x0b00
#define DP_AUX_STATUS	0x0b04
#define DP_AUX_DATA	0x0b08
#define DP_INTERRUPT	0x0d00
#define DP_INT_ENABLE	0x0d04
#define DP_HPD_ENABLE	0x0d0c
#define DP_AUX_EVENTS	0x0a

struct rk3588_dp_softc {
	device_t dev;
	struct resource *mem;
	struct sx lock;
	clk_t clocks[2];
	hwreset_t reset;
	unsigned clock_mask;
	unsigned core_id;
	unsigned version;
	unsigned aux_status;
	unsigned interrupt_status;
	unsigned hpd_status;
	unsigned aux_command;
	unsigned aux_commands;
	unsigned aux_defers;
	unsigned probes;
	unsigned edid_len;
	device_t phy_dev;
	int link_trained;
	int link_error;
	unsigned link_lanes;
	unsigned link_rate;
	unsigned cr_rounds;
	unsigned eq_rounds;
	uint8_t link_status[6];
	eventhandler_tag shutdown_tag;
	struct timeout_task auto_task;
	bool shutting_down;
	bool auto_enabled;
	bool auto_connected;
	bool auto_active;
	bool auto_retrain;
	unsigned auto_attempts;
	int auto_error;
	int video_active;
	int video_error;
	int probe_error;
	uint8_t dpcd[16];
	uint8_t edid[256];
};

static void rk3588_dp_shutdown_pre_sync(void *, int);

static void
rk3588_dp_aux_reset(struct rk3588_dp_softc *sc)
{
	uint32_t value;

	value = bus_read_4(sc->mem, DP_RESET);
	bus_write_4(sc->mem, DP_RESET, value | 0x10);
	DELAY(10);
	bus_write_4(sc->mem, DP_RESET, value & ~0x10);
	bus_write_4(sc->mem, DP_INTERRUPT, DP_AUX_EVENTS);
}

static int
rk3588_dp_aux(struct rk3588_dp_softc *sc, unsigned request,
    unsigned address, uint8_t *buffer, unsigned size)
{
	uint8_t data[16];
	uint32_t command, events, value;
	unsigned attempt, i, poll;
	enum rk3588_dp_aux_result result;
	int error;

	if (!rk3588_dp_aux_command(request, address, size, &command) ||
	    (size != 0 && buffer == NULL))
		return (EINVAL);
	sx_assert(&sc->lock, SA_XLOCKED);
	for (attempt = 0; attempt < 7; attempt++) {
		bus_write_4(sc->mem, DP_INTERRUPT, DP_AUX_EVENTS);
		if ((request & 1) == 0 && size != 0) {
			memset(data, 0, sizeof(data));
			memcpy(data, buffer, size);
			for (i = 0; i < howmany(size, 4); i++)
				bus_write_4(sc->mem, DP_AUX_DATA + i * 4,
				    le32dec(data + i * 4));
		}
		bus_write_4(sc->mem, DP_AUX_CMD, command);
		sc->aux_command = command;
		sc->aux_commands++;
		for (poll = 0; poll < 100; poll++) {
			events = bus_read_4(sc->mem, DP_INTERRUPT);
			if ((events & DP_AUX_EVENTS) != 0)
				break;
			DELAY(100);
		}
		sc->interrupt_status = events;
		sc->aux_status = bus_read_4(sc->mem, DP_AUX_STATUS);
		sc->hpd_status = bus_read_4(sc->mem, 0x0d08);
		if (poll == 100) {
			rk3588_dp_aux_reset(sc);
			return (ETIMEDOUT);
		}
		bus_write_4(sc->mem, DP_INTERRUPT, DP_AUX_EVENTS);
		if ((events & 8) != 0) {
			rk3588_dp_aux_reset(sc);
			return (EPROTO);
		}
		result = rk3588_dp_aux_reply(sc->aux_status, size, request & 1);
		if (result == RK_DP_AUX_DEFER) {
			sc->aux_defers++;
			DELAY(400);
			continue;
		}
		error = result == RK_DP_AUX_TIMEOUT ? ETIMEDOUT :
		    result == RK_DP_AUX_NAK ? ENXIO : EPROTO;
		if (result != RK_DP_AUX_ACK) {
			rk3588_dp_aux_reset(sc);
			return (error);
		}
		if ((request & 1) != 0 && size != 0) {
			for (i = 0; i < howmany(size, 4); i++) {
				value = bus_read_4(sc->mem, DP_AUX_DATA + i * 4);
				le32enc(data + i * 4, value);
			}
			memcpy(buffer, data, size);
		}
		return (0);
	}
	rk3588_dp_aux_reset(sc);
	return (EAGAIN);
}

static int
rk3588_dp_read_edid_block(struct rk3588_dp_softc *sc, unsigned block)
{
	uint8_t offset;
	unsigned i;
	int error;

	offset = block * 128;
	error = rk3588_dp_aux(sc, 4, 0x50, &offset, 1);
	for (i = 0; error == 0 && i < 128; i += 16)
		error = rk3588_dp_aux(sc, i == 112 ? 1 : 5, 0x50,
		    sc->edid + block * 128 + i, 16);
	if (error != 0) {
		(void)rk3588_dp_aux(sc, 1, 0x50, NULL, 0); /* End any I2C MOT. */
		return (error);
	}
	if (!rk3588_dp_edid_block_valid(sc->edid + block * 128))
		return (EBADMSG);
	return (0);
}

static int
rk3588_dp_probe_sink(struct rk3588_dp_softc *sc)
{
	static const uint8_t header[8] = { 0, 255, 255, 255, 255, 255, 255, 0 };
	unsigned lanes;
	int error;

	memset(sc->dpcd, 0, sizeof(sc->dpcd));
	memset(sc->edid, 0, sizeof(sc->edid));
	sc->edid_len = 0;
	sc->probes++;
	error = rk3588_dp_aux(sc, 9, 0, sc->dpcd, sizeof(sc->dpcd));
	if (error != 0)
		return (error);
	lanes = sc->dpcd[2] & 31;
	if (sc->dpcd[0] < 0x10 || sc->dpcd[0] > 0x20 ||
	    (lanes != 1 && lanes != 2 && lanes != 4))
		return (EPROTO);
	error = rk3588_dp_read_edid_block(sc, 0);
	if (error != 0)
		return (error);
	if (memcmp(sc->edid, header, sizeof(header)) != 0)
		return (EBADMSG);
	if (sc->edid[126] > 1)
		return (E2BIG); /* Diagnostic storage is bounded to two EDID blocks. */
	if (sc->edid[126] == 1) {
		error = rk3588_dp_read_edid_block(sc, 1);
		if (error != 0)
			return (error);
	}
	sc->edid_len = (sc->edid[126] + 1) * 128;
	return (0);
}

static int
rk3588_dp_pattern(struct rk3588_dp_softc *sc, unsigned pattern)
{
	uint8_t value;
	uint32_t control;

	control = bus_read_4(sc->mem, 0x0a00);
	bus_write_4(sc->mem, 0x0a00, (control & ~15u) | pattern);
	control = bus_read_4(sc->mem, DP_CCTL);
	bus_write_4(sc->mem, DP_CCTL, (control & ~1u) | (pattern != 0));
	value = pattern | (pattern != 0 ? 0x20 : 0);
	return (rk3588_dp_aux(sc, 8, 0x102, &value, 1));
}

static int
rk3588_dp_stop_link(struct rk3588_dp_softc *sc)
{
	uint32_t value;
	int error;

	error = rk3588_dp_pattern(sc, 0);
	value = bus_read_4(sc->mem, 0x0a00);
	bus_write_4(sc->mem, 0x0a00, (value & ~0x001e0f0fu) | (3u << 17));
	sc->link_trained = 0;
	return (error);
}

static int
rk3588_dp_train(struct rk3588_dp_softc *sc, unsigned clock)
{
	uint8_t setup[2], drive[4], next[4], power;
	uint32_t value;
	unsigned phase, round, lane, unchanged, interval;
	int error;

	sc->link_trained = 0;
	sc->cr_rounds = sc->eq_rounds = 0;
	sc->link_lanes = sc->link_rate = 0;
	memset(sc->link_status, 0, sizeof(sc->link_status));
	/* Every early validation failure must also leave local patterns off. */
	value = bus_read_4(sc->mem, 0x0a00);
	bus_write_4(sc->mem, 0x0a00, (value & ~0x001e0f0fu) | (3u << 17));
	value = bus_read_4(sc->mem, DP_CCTL);
	bus_write_4(sc->mem, DP_CCTL, value & ~1u);
	if (sc->phy_dev == NULL || (bus_read_4(sc->mem, 0x0d08) & 0x100) == 0)
		return (ENXIO);
	error = rk3588_dp_probe_sink(sc);
	sc->probe_error = error;
	if (error != 0)
		return (error);
	sc->link_lanes = rk3588_usbdp_dp_lane_count(sc->phy_dev);
	if (sc->link_lanes == 0)
		return (ENXIO);
	sc->link_lanes = MIN(sc->link_lanes, sc->dpcd[2] & 31);
	sc->link_rate = rk3588_dp_test_rate(sc->link_lanes, sc->dpcd[1], clock);
	if (sc->link_rate == 0)
		return (EOPNOTSUPP);
	interval = sc->dpcd[14] & 0x7f;
	if (interval > 4)
		return (EPROTO);
	bus_write_4(sc->mem, 0x0d08, 7); /* Drop old HPD event history. */
	memset(drive, 0, sizeof(drive));
	value = bus_read_4(sc->mem, 0x0a00);
	bus_write_4(sc->mem, 0x0a00, (value & ~0x001e0fffu) | (3u << 17));
	error = rk3588_usbdp_dp_set_rate(sc->phy_dev, sc->link_rate);
	if (error == 0)
		error = rk3588_usbdp_dp_set_drive(sc->phy_dev, drive);
	if (error != 0)
		goto fail;
	/* External PHY selects rate; the controller retains its PHY bus width. */
	value = bus_read_4(sc->mem, 0x0a00);
	bus_write_4(sc->mem, 0x0a00, (value & ~0x001e0fffu) |
	    0x00010000 | ((sc->link_lanes / 2) << 6));
	/* Enable transmission after the separate P3-to-P0 transition. */
	value = bus_read_4(sc->mem, 0x0a00);
	bus_write_4(sc->mem, 0x0a00, value | (((1u << sc->link_lanes) - 1) << 8));
	device_printf(sc->dev, "PHYIF P0=%#x TX enabled readback=%#x\n",
	    value, bus_read_4(sc->mem, 0x0a00));
	error = rk3588_dp_aux(sc, 9, 0x600, &power, 1);
	if (error != 0)
		goto fail;
	power = (power & ~7u) | 1;
	error = rk3588_dp_aux(sc, 8, 0x600, &power, 1);
	if (error != 0)
		goto fail;
	DELAY(1000);
	value = bus_read_4(sc->mem, DP_CCTL);
	bus_write_4(sc->mem, DP_CCTL, (value & ~2u) |
	    ((sc->dpcd[2] & 0x80) != 0 ? 2 : 0));
	setup[0] = sc->link_rate / 27000;
	setup[1] = sc->link_lanes | (sc->dpcd[2] & 0x80);
	error = rk3588_dp_aux(sc, 8, 0x100, setup, 2);
	if (error != 0)
		goto fail;
	setup[0] = 0;
	setup[1] = 1;
	error = rk3588_dp_aux(sc, 8, 0x107, setup, 2);
	if (error != 0)
		goto fail;
	for (phase = 1; phase <= 2; phase++) {
		error = rk3588_dp_pattern(sc, phase == 2 && sc->link_rate == 540000 &&
		    (sc->dpcd[2] & 0x40) != 0 ? 3 : phase);
		if (error != 0)
			goto fail;
		unchanged = 0;
		for (round = 0; round < (phase == 1 ? 20u : 5u); round++) {
			error = rk3588_usbdp_dp_set_drive(sc->phy_dev, drive);
			if (error == 0)
				error = rk3588_dp_aux(sc, 8, 0x103, drive, sc->link_lanes);
			if (error != 0)
				goto fail;
			DELAY(interval != 0 ? interval * 4000 : phase == 1 ? 100 : 400);
			error = rk3588_dp_aux(sc, 9, 0x202, sc->link_status, 6);
			if (error != 0)
				goto fail;
			if (phase == 1)
				sc->cr_rounds++;
			else
				sc->eq_rounds++;
			if (phase == 1 && drm_dp_clock_recovery_ok(sc->link_status, sc->link_lanes))
				break;
			if (phase == 2 && drm_dp_channel_eq_ok(sc->link_status, sc->link_lanes))
				break;
			if (phase == 2 && !drm_dp_clock_recovery_ok(sc->link_status, sc->link_lanes)) {
				error = EIO;
				goto fail;
			}
			for (lane = 0; lane < sc->link_lanes; lane++)
				next[lane] = rk3588_dp_training_drive(
				    drm_dp_get_adjust_request_voltage(sc->link_status, lane),
				    drm_dp_get_adjust_request_pre_emphasis(sc->link_status, lane) >> 3);
			unchanged = memcmp(next, drive, sc->link_lanes) == 0 ? unchanged + 1 : 0;
			memcpy(drive, next, sc->link_lanes);
			if (phase == 1 && unchanged == 5)
				break;
		}
		if (!(phase == 1 ? drm_dp_clock_recovery_ok(sc->link_status, sc->link_lanes) :
		    drm_dp_channel_eq_ok(sc->link_status, sc->link_lanes))) {
			error = EIO;
			goto fail;
		}
	}
	error = rk3588_dp_pattern(sc, 0);
	if (error != 0)
		goto fail;
	device_printf(sc->dev, "PHYIF trained readback=%#x\n",
	    bus_read_4(sc->mem, 0x0a00));
	sc->link_trained = 1;
	return (0);
fail:
	(void)rk3588_dp_stop_link(sc);
	return (error);
}

static int
rk3588_dp_video_stop(struct rk3588_dp_softc *sc)
{
	int error;

	bus_write_4(sc->mem, DP_VIDEO, bus_read_4(sc->mem, DP_VIDEO) & ~0x20u);
	if (sc->video_active) {
		error = rk3588_vop2_dp_colorbar(0);
		if (error != 0)
			return (error);
		sc->video_active = 0;
	}
	return (0);
}

static int
rk3588_dp_train_sysctl(SYSCTL_HANDLER_ARGS)
{
	struct rk3588_dp_softc *sc;
	int value, error;

	sc = arg1;
	sx_xlock(&sc->lock);
	if ((bus_read_4(sc->mem, 0x0d08) & 4) != 0)
		sc->link_trained = 0;
	value = sc->link_trained;
	sx_xunlock(&sc->lock);
	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 0 && value != 1)
		return (EINVAL);
	if (sc->auto_enabled)
		return (EBUSY);
	sx_xlock(&sc->lock);
	error = rk3588_dp_video_stop(sc);
	if (error == 0)
		error = value ? rk3588_dp_train(sc, rk3588_dp_test_mode(1)->clock) :
		    rk3588_dp_stop_link(sc);
	sc->link_error = error;
	device_printf(sc->dev, "%u kHz x%u training=%d error=%d CR=%u EQ=%u "
	    "status=%02x/%02x/%02x (video off)\n", sc->link_rate, sc->link_lanes,
	    sc->link_trained, error,
	    sc->cr_rounds, sc->eq_rounds, sc->link_status[0], sc->link_status[1],
	    sc->link_status[2]);
	sx_xunlock(&sc->lock);
	return (error);
}

static int
rk3588_dp_set_video(struct rk3588_dp_softc *sc, int value, bool framebuffer)
{
	const struct rk3588_dp_test_mode *m;
	int error;

	sx_assert(&sc->lock, SA_XLOCKED);
	m = rk3588_dp_test_mode(value);
	if (value != 0 && m == NULL)
		return (EINVAL);
	error = 0;
	if (!value) {
		error = rk3588_dp_video_stop(sc);
		goto out;
	}
	if (sc->video_active) {
		if (sc->video_active != value)
			error = EBUSY;
		goto out;
	}
	/* Establish the pixel input before programming the DP stream. */
	error = framebuffer ? rk3588_vop2_dp_framebuffer(value) :
	    rk3588_vop2_dp_colorbar(value);
	if (error != 0) {
		(void)rk3588_vop2_dp_colorbar(0);
		(void)rk3588_dp_stop_link(sc);
		goto out;
	}
	error = rk3588_dp_train(sc, m->clock);
	if (error != 0) {
		(void)rk3588_vop2_dp_colorbar(0);
		goto out;
	}
	/* Explicit CEA RGB8 mode, quad pixel input, validated sink lane count. */
	bus_write_4(sc->mem, DP_VIDEO, 0x00410000);
	bus_write_4(sc->mem, 0x030c, RK_DP_TEST_INPUT_POLARITY);
	bus_write_4(sc->mem, 0x0310, (m->width << 16) | ((m->htotal - m->width) << 2));
	bus_write_4(sc->mem, 0x0314, ((m->vtotal - m->height) << 16) | m->height);
	bus_write_4(sc->mem, 0x0318, (m->hsync << 16) | m->hfront);
	bus_write_4(sc->mem, 0x031c, (m->vsync << 16) | m->vfront);
	bus_write_4(sc->mem, 0x0324, ((m->vtotal - m->height - m->vfront) << 16) |
	    (m->htotal - m->width - m->hfront));
	bus_write_4(sc->mem, 0x0328, 0x20000000);
	bus_write_4(sc->mem, 0x032c, 0);
	bus_write_4(sc->mem, 0x0320, rk3588_dp_test_tu(sc->link_rate, sc->link_lanes, m->clock));
	bus_write_4(sc->mem, 0x0330, (1u << 16) |
	    ((m->htotal - m->width) * (sc->link_rate / 4) / (m->clock / 1000)));
	bus_write_4(sc->mem, DP_VIDEO, 0x00410020);
	sc->video_active = value;
out:
	sc->video_error = error;
	device_printf(sc->dev, "video mode=%d error=%d stream=%#x\n",
	    sc->video_active, error, bus_read_4(sc->mem, DP_VIDEO));
	return (error);
}

static int
rk3588_dp_video_sysctl(SYSCTL_HANDLER_ARGS)
{
	struct rk3588_dp_softc *sc;
	int value, error;

	sc = arg1;
	sx_xlock(&sc->lock);
	value = sc->video_active;
	sx_xunlock(&sc->lock);
	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	sx_xlock(&sc->lock);
	error = sc->auto_enabled ? EBUSY : rk3588_dp_set_video(sc, value, false);
	sx_xunlock(&sc->lock);
	return (error);
}

static void
rk3588_dp_auto_worker(void *arg, int pending)
{
	struct rk3588_dp_softc *sc = arg;
	unsigned modes, mode, lanes;
	int error;

	sx_xlock(&sc->lock);
	if (sc->shutting_down || !sc->auto_connected ||
	    (sc->auto_active && !sc->auto_retrain))
		goto out;
	sc->auto_retrain = false;
	sc->auto_attempts++;
	error = rk3588_dp_video_stop(sc);
	sc->auto_active = false;
	if (error == 0 && !rk3588_usbdp_dp_ready(sc->phy_dev))
		error = ENXIO;
	if (error == 0)
		error = rk3588_dp_probe_sink(sc);
	sc->probe_error = error;
	mode = 0;
	if (error == 0) {
		modes = rk3588_dp_edid_modes(sc->edid, sc->edid_len);
		lanes = rk3588_usbdp_dp_lane_count(sc->phy_dev);
		for (mode = 2; mode != 0; mode--)
			if ((modes & (1u << (mode - 1))) != 0 &&
			    rk3588_dp_test_rate(lanes, sc->dpcd[1],
			    rk3588_dp_test_mode(mode)->clock) != 0)
				break;
		error = mode == 0 ? EOPNOTSUPP : rk3588_dp_set_video(sc, mode, true);
	}
	sc->auto_error = error;
	if (error == 0) {
		sc->auto_active = true;
		device_printf(sc->dev, "automatic framebuffer %ux%u active\n",
		    rk3588_dp_test_mode(mode)->width, rk3588_dp_test_mode(mode)->height);
	} else if (error != EOPNOTSUPP && error != EBUSY && sc->auto_attempts < 10)
		taskqueue_enqueue_timeout(taskqueue_thread, &sc->auto_task, MAX(1, hz / 4));
	else
		device_printf(sc->dev, "automatic display stopped: %d\n", error);
out:
	sx_xunlock(&sc->lock);
}

/* Called without the PHY lock; stop scanout before its resources go away. */
static int
rk3588_dp_hpd_changed(void *arg, bool high, bool irq)
{
	struct rk3588_dp_softc *sc = arg;
	int error = 0;

	if (!sc->auto_enabled)
		return (0);
	sx_xlock(&sc->lock);
	if (sc->shutting_down) {
		sx_xunlock(&sc->lock);
		return (0);
	}
	if (!high) {
		sc->auto_connected = false;
		(void)taskqueue_cancel_timeout(taskqueue_thread, &sc->auto_task, NULL);
		error = rk3588_dp_video_stop(sc);
		if (error == 0) {
			(void)rk3588_dp_stop_link(sc);
			sc->auto_active = false;
		}
	} else {
		if (!sc->auto_connected || irq) {
			sc->auto_attempts = 0;
			sc->auto_retrain = true;
		}
		sc->auto_connected = true;
		taskqueue_enqueue_timeout(taskqueue_thread, &sc->auto_task, MAX(1, hz / 10));
	}
	sx_xunlock(&sc->lock);
	return (error);
}

static int
rk3588_dp_probe_sysctl(SYSCTL_HANDLER_ARGS)
{
	struct rk3588_dp_softc *sc;
	uint8_t status[6];
	int value, error;

	sc = arg1;
	value = 0;
	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	sx_xlock(&sc->lock);
	error = rk3588_dp_probe_sink(sc);
	sc->probe_error = error;
	device_printf(sc->dev, "AUX probe error=%d DPCD=%02x/%02x/%02x "
	    "EDID=%u bytes commands=%u defers=%u status=%#x\n", error,
	    sc->dpcd[0], sc->dpcd[1], sc->dpcd[2], sc->edid_len,
	    sc->aux_commands, sc->aux_defers, sc->aux_status);
	if (error == 0 && sc->video_active) {
		error = rk3588_dp_aux(sc, 9, 0x202, status, sizeof(status));
		if (error == 0)
			device_printf(sc->dev, "live link=%02x/%02x align=%02x sink=%02x "
			    "adjust=%02x/%02x interrupt=%#x\n", status[0], status[1],
			    status[2], status[3], status[4], status[5], sc->interrupt_status);
	}
	sx_xunlock(&sc->lock);
	return (error);
}

static int
rk3588_dp_data_sysctl(SYSCTL_HANDLER_ARGS)
{
	struct rk3588_dp_softc *sc;
	uint32_t registers[16];
	unsigned i;
	int error;

	sc = arg1;
	sx_xlock(&sc->lock);
	if (arg2 == 2) {
		for (i = 0; i < 13; i++)
			registers[i] = bus_read_4(sc->mem, 0x300 + i * 4);
		registers[13] = bus_read_4(sc->mem, 0xa00);
		registers[14] = bus_read_4(sc->mem, DP_CCTL);
		registers[15] = bus_read_4(sc->mem, DP_RESET);
		error = SYSCTL_OUT(req, registers, sizeof(registers));
	} else if (sc->probe_error != 0 || sc->edid_len == 0)
		error = ENXIO;
	else if (arg2 == 0)
		error = SYSCTL_OUT(req, sc->dpcd, sizeof(sc->dpcd));
	else
		error = SYSCTL_OUT(req, sc->edid, sc->edid_len);
	sx_xunlock(&sc->lock);
	return (error);
}

static int
rk3588_dp_probe(device_t dev)
{

	if (!ofw_bus_status_okay(dev) ||
	    !ofw_bus_is_compatible(dev, "rockchip,rk3588-dp"))
		return (ENXIO);
	device_set_desc(dev, "RK3588 DesignWare DisplayPort");
	return (BUS_PROBE_DEFAULT);
}

static void
rk3588_dp_release(struct rk3588_dp_softc *sc)
{
	int i;

	if (sc->shutdown_tag != NULL)
		EVENTHANDLER_DEREGISTER(shutdown_pre_sync, sc->shutdown_tag);
	if (sc->reset != NULL) {
		(void)hwreset_assert(sc->reset);
		hwreset_release(sc->reset);
	}
	if (sc->mem != NULL)
		bus_release_resource(sc->dev, SYS_RES_MEMORY, 0, sc->mem);
	for (i = 1; i >= 0; i--) {
		if ((sc->clock_mask & (1u << i)) != 0)
			(void)clk_disable(sc->clocks[i]);
		if (sc->clocks[i] != NULL)
			clk_release(sc->clocks[i]);
	}
	sx_destroy(&sc->lock);
}

static int
rk3588_dp_attach(device_t dev)
{
	static const char *names[] = { "apb", "aux" };
	struct rk3588_dp_softc *sc;
	struct sysctl_ctx_list *ctx;
	struct sysctl_oid_list *children;
	phandle_t node;
	uint64_t rate;
	uint32_t value;
	pcell_t phys[2];
	int error, i, rid;

	sc = device_get_softc(dev);
	sc->dev = dev;
	node = ofw_bus_get_node(dev);
	sc->auto_enabled = OF_hasprop(node, "freebsd,auto-enable");
	TIMEOUT_TASK_INIT(taskqueue_thread, &sc->auto_task, 0, rk3588_dp_auto_worker, sc);
	if (OF_getencprop(node, "phys", phys, sizeof(phys)) == sizeof(phys) &&
	    phys[1] == 6) /* RK3588 binding: provider phandle, PHY_TYPE_DP. */
		sc->phy_dev = OF_device_from_xref(phys[0]);
	sx_init(&sc->lock, "rk3588 DP AUX");
	error = rk3588_power_domain_enable_by_node(dev, node);
	if (error != 0)
		goto fail;
	error = clk_set_assigned(dev, node);
	if (error != 0)
		goto fail;
	for (i = 0; i < 2; i++) {
		error = clk_get_by_ofw_name(dev, node, names[i], &sc->clocks[i]);
		if (error != 0)
			goto fail;
		error = clk_enable(sc->clocks[i]);
		if (error != 0)
			goto fail;
		sc->clock_mask |= 1u << i;
	}
	error = clk_get_freq(sc->clocks[1], &rate);
	if (error != 0 || rate < 15000000 || rate > 17000000) {
		error = ERANGE;
		goto fail;
	}
	error = hwreset_get_by_ofw_idx(dev, node, 0, &sc->reset);
	if (error != 0)
		goto fail;
	error = hwreset_assert(sc->reset);
	if (error != 0)
		goto fail;
	DELAY(20);
	error = hwreset_deassert(sc->reset);
	if (error != 0)
		goto fail;
	rid = 0;
	sc->mem = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &rid, RF_ACTIVE);
	if (sc->mem == NULL) {
		error = ENXIO;
		goto fail;
	}
	if (rman_get_size(sc->mem) < DP_HPD_ENABLE + 4) {
		error = ENXIO;
		goto fail;
	}
	sc->version = bus_read_4(sc->mem, 0);
	sc->core_id = bus_read_4(sc->mem, 8);
	if (sc->core_id == 0 || sc->core_id == UINT32_MAX) {
		error = ENXIO;
		goto fail;
	}
	/* Poll latched AUX status; no IRQ is enabled or allocated in this step. */
	bus_write_4(sc->mem, DP_INT_ENABLE, 0);
	bus_write_4(sc->mem, DP_HPD_ENABLE, 0);
	value = bus_read_4(sc->mem, DP_CCTL);
	bus_write_4(sc->mem, DP_CCTL, value & ~4u);
	value = bus_read_4(sc->mem, DP_VIDEO);
	bus_write_4(sc->mem, DP_VIDEO, value & ~0x20u);
	rk3588_dp_aux_reset(sc);
	ctx = device_get_sysctl_ctx(dev);
	children = SYSCTL_CHILDREN(device_get_sysctl_tree(dev));
#define DP_UINT(name, descr) SYSCTL_ADD_UINT(ctx, children, OID_AUTO, #name, \
	CTLFLAG_RD, &sc->name, 0, descr)
	DP_UINT(core_id, "Controller ID");
	DP_UINT(version, "Controller version");
	DP_UINT(aux_status, "Last AUX status");
	DP_UINT(interrupt_status, "Raw AUX completion interrupt snapshot");
	DP_UINT(hpd_status, "Controller HPD snapshot at AUX completion/timeout");
	DP_UINT(aux_command, "Last submitted AUX command");
	DP_UINT(aux_commands, "Submitted AUX commands");
	DP_UINT(aux_defers, "AUX DEFER replies");
	DP_UINT(probes, "Explicit sink probes");
	DP_UINT(edid_len, "Last successful EDID length");
	DP_UINT(cr_rounds, "Last training clock recovery rounds");
	DP_UINT(eq_rounds, "Last training equalization rounds");
	DP_UINT(link_rate, "Selected DP link symbol clock in kHz");
	DP_UINT(link_lanes, "Selected DP lane count");
#undef DP_UINT
	SYSCTL_ADD_BOOL(ctx, children, OID_AUTO, "auto_enabled", CTLFLAG_RD,
	    &sc->auto_enabled, 0, "Automatic framebuffer policy enabled");
	SYSCTL_ADD_BOOL(ctx, children, OID_AUTO, "auto_active", CTLFLAG_RD,
	    &sc->auto_active, 0, "Automatic framebuffer output active");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "auto_error", CTLFLAG_RD,
	    &sc->auto_error, 0, "Last automatic output errno");
	SYSCTL_ADD_UINT(ctx, children, OID_AUTO, "auto_attempts", CTLFLAG_RD,
	    &sc->auto_attempts, 0, "Bounded attempts since HPD change");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "probe_error", CTLFLAG_RD,
	    &sc->probe_error, 0, "Last sink probe errno");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "link_error", CTLFLAG_RD,
	    &sc->link_error, 0, "Last explicit link training errno");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "video_error", CTLFLAG_RD,
	    &sc->video_error, 0, "Last test-video errno");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "video_test",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE, sc, 0,
	    rk3588_dp_video_sysctl, "I", "Colorbar: 0 stop, 1 1080p60, 2 2160p30");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "train_link",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE, sc, 0,
	    rk3588_dp_train_sysctl, "I", "RBR x4 or HBR x2: 1 train, 0 stop; video off");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "probe_sink",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE, sc, 0,
	    rk3588_dp_probe_sysctl, "I", "Write 1 for bounded DPCD/EDID probe");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "dpcd",
	    CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0,
	    rk3588_dp_data_sysctl, "S,dpcd", "Last successful DPCD snapshot");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "edid",
	    CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 1,
	    rk3588_dp_data_sysctl, "S,edid", "Last successful EDID snapshot");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "video_regs",
	    CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 2,
	    rk3588_dp_data_sysctl, "S,video_regs", "Video 300..330, PHYIF, CCTL, reset");
	sc->shutdown_tag = EVENTHANDLER_REGISTER(shutdown_pre_sync,
	    rk3588_dp_shutdown_pre_sync, sc, SHUTDOWN_PRI_FIRST);
	if (sc->shutdown_tag == NULL) {
		error = ENOMEM;
		goto fail;
	}
	if (sc->auto_enabled) {
		error = rk3588_usbdp_dp_register(sc->phy_dev, rk3588_dp_hpd_changed, sc);
		if (error != 0)
			goto fail;
		if (rk3588_usbdp_dp_ready(sc->phy_dev))
			(void)rk3588_dp_hpd_changed(sc, true, false);
	}
	device_printf(dev, "ID=%#x version=%#x AUX clock=%ju Hz; video off\n",
	    sc->core_id, sc->version, (uintmax_t)rate);
	return (0);
fail:
	device_printf(dev, "AUX prerequisites failed: %d\n", error);
	rk3588_dp_release(sc);
	return (error);
}

static int
rk3588_dp_shutdown(device_t dev)
{
	struct rk3588_dp_softc *sc = device_get_softc(dev);
	int error;

	sx_xlock(&sc->lock);
	if (sc->shutting_down) {
		sx_xunlock(&sc->lock);
		return (0);
	}
	sc->shutting_down = true;
	sc->auto_connected = false;
	(void)taskqueue_cancel_timeout(taskqueue_thread, &sc->auto_task, NULL);
	error = rk3588_dp_video_stop(sc);
	if (error == 0 && sc->link_trained)
		(void)rk3588_dp_stop_link(sc);
	sc->auto_active = false;
	sx_xunlock(&sc->lock);
	taskqueue_drain_timeout(taskqueue_thread, &sc->auto_task);
	device_printf(dev, "display quiesced for shutdown: %d\n", error);
	return (error);
}

static void
rk3588_dp_shutdown_pre_sync(void *arg, int howto)
{
	struct rk3588_dp_softc *sc = arg;

	/* Panic shutdown cannot wait for scheduler-dependent display work. */
	if (panicstr == NULL)
		(void)rk3588_dp_shutdown(sc->dev);
}

static device_method_t rk3588_dp_methods[] = {
	DEVMETHOD(device_probe, rk3588_dp_probe),
	DEVMETHOD(device_attach, rk3588_dp_attach),
	DEVMETHOD(device_shutdown, rk3588_dp_shutdown),
	DEVMETHOD_END
};

static driver_t rk3588_dp_driver = {
	"rk3588_dp", rk3588_dp_methods, sizeof(struct rk3588_dp_softc)
};

DRIVER_MODULE(rk3588_dp, simplebus, rk3588_dp_driver, 0, 0);
MODULE_VERSION(rk3588_dp, 1);
