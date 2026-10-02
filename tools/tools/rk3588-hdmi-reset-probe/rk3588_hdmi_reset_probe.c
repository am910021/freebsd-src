/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Fang, Wei-Xiang (Yuri) <am910021@gmail.com>
 */

/* Experimental probe; build against the running kernel's rk_cru.h.
 * mode=0 reads only; mode=1 retries normally; mode=2 pulses ROPLL first;
 * mode=3 pulses the whole PHY instead.
 * Fixed reset locations: Linux/U-Boot rst-rk3588.c, SOFTRST_CON72 bits 12/14.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/rman.h>
#include <machine/bus.h>
#include <dev/ofw/ofw_bus_subr.h>
#include <arm64/rockchip/clk/rk_cru.h>
#include <arm64/rockchip/rk3588_hdmi_mode.h>
#include <dev/videomode/videomode.h>

static int probe_mode;
TUNABLE_INT("hw.rk3588_hdmi_reset_probe.mode", &probe_mode);

static int
probe_event(module_t mod, int event, void *arg)
{
	struct rk_cru_softc *sc;
	device_t dev;
	devclass_t dc;
	uint32_t main, pmu3, pmu4, bit;
	uint32_t gate72, pmu_gate4;
	struct videomode mode;
	int error;

	switch (event) {
	case MOD_LOAD:
		if (probe_mode < 0 || probe_mode > 3)
			return (EINVAL);
		dc = devclass_find("rk3588_cru");
		dev = dc != NULL ? devclass_get_device(dc, 0) : NULL;
		if (dev == NULL || !device_is_attached(dev) ||
		    !ofw_bus_is_compatible(dev, "rockchip,rk3588-cru"))
			return (ENXIO);
		sc = device_get_softc(dev);
		if (sc->res == NULL || rman_get_size(sc->res) < 0x30a14)
			return (ENXIO);
		mtx_lock(&sc->mtx);
		main = bus_read_4(sc->res, 0xb20); /* SOFTRST_CON72 */
		pmu3 = bus_read_4(sc->res, 0x30a0c); /* PMU SOFTRST_CON3 */
		pmu4 = bus_read_4(sc->res, 0x30a10); /* PMU SOFTRST_CON4 */
		gate72 = bus_read_4(sc->res, 0x920); /* CLKGATE_CON72 */
		pmu_gate4 = bus_read_4(sc->res, 0x30810); /* PMU CLKGATE_CON4 */
		mtx_unlock(&sc->mtx);
		printf("HDMI-RESET-PROBE: snapshot main72=%#x pmu3=%#x pmu4=%#x\n",
		    main, pmu3, pmu4);
		printf("HDMI-RESET-PROBE: HDMI0 asserted phy=%u ropll=%u lcpll=%u "
		    "apb=%u init=%u cmn=%u lane=%u\n",
		    (main >> 14) & 1, (main >> 12) & 1, (main >> 13) & 1,
		    (main >> 5) & 1, (pmu3 >> 11) & 1, (pmu3 >> 12) & 1,
		    (pmu3 >> 13) & 1);
		printf("HDMI-RESET-PROBE: gate72=%#x pmu_gate4=%#x "
		    "HDMI0 clock-disabled apb=%u ref=%u\n", gate72, pmu_gate4,
		    (gate72 >> 5) & 1, (pmu_gate4 >> 7) & 1);
		if (probe_mode == 0)
			return (0);
		error = rk3588_hdmi_qp_get_mode(0, &mode);
		if (error != 0)
			return (error);
		error = rk3588_hdmi_qp_set_output(0, false);
		if (error != 0)
			return (error);
		if (probe_mode >= 2) {
			bit = probe_mode == 2 ? 12 : 14;
			mtx_lock(&sc->mtx);
			bus_write_4(sc->res, 0xb20, (1u << (bit + 16)) | (1u << bit));
			main = bus_read_4(sc->res, 0xb20);
			DELAY(20);
			bus_write_4(sc->res, 0xb20, 1u << (bit + 16));
			pmu4 = bus_read_4(sc->res, 0xb20);
			mtx_unlock(&sc->mtx);
			printf("HDMI-RESET-PROBE: %s pulse asserted=%u released=%u\n",
			    probe_mode == 2 ? "ROPLL" : "PHY",
			    (main >> bit) & 1, (pmu4 >> bit) & 1);
			if ((main & (1u << bit)) == 0 || (pmu4 & (1u << bit)) != 0)
				return (EIO);
		}
		error = rk3588_hdmi_qp_set_mode(0, &mode);
		printf("HDMI-RESET-PROBE: mode=%d retry=%dx%d clock=%d result=%d\n",
		    probe_mode, mode.hdisplay, mode.vdisplay, mode.dot_clock, error);
		return (0);
	case MOD_UNLOAD:
		return (0);
	default:
		return (EOPNOTSUPP);
	}
}

static moduledata_t probe_mod = {
	"rk3588_hdmi_reset_probe", probe_event, NULL
};
DECLARE_MODULE(rk3588_hdmi_reset_probe, probe_mod, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(rk3588_hdmi_reset_probe, 1);
