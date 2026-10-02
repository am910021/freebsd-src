# Experimental G98 HDMI reset probe

This is an investigation artifact, not a production driver. It uses the attached
RK3588 CRU driver's resource and lock, not `/dev/mem`. Its private `rk_cru.h` ABI
must match the running kernel. Do not enable it automatically at boot.

Cross-build on a FreeBSD host with matching sources:

```sh
make MACHINE=arm64 MACHINE_ARCH=aarch64 SYSDIR=/usr/src/sys \
    CC='clang --target=aarch64-unknown-freebsd14.3' LD=ld.lld
```

Copy the resulting module to the test board. With no tunable set, loading it
only reads reset registers. Modes 1--3 intentionally change HDMI hardware:

| Mode | Operation |
|---|---|
| 0 | Read reset state only (default). |
| 1 | Disable HDMI through the existing driver and retry the selected mode. |
| 2 | As mode 1, with a verified 20-us ROPLL reset pulse before retry. |
| 3 | As mode 1, with a verified 20-us whole-PHY reset pulse before retry. |

Run one mode at a time, without concurrent HDMI hotplug/modesetting:

```sh
kenv hw.rk3588_hdmi_reset_probe.mode=2
kldload /root/rk3588_hdmi_reset_probe.ko
kldunload rk3588_hdmi_reset_probe
kenv -u hw.rk3588_hdmi_reset_probe.mode
dmesg | tail -8
sysctl dev.rk3588_hdptx_phy.0.pll.error dev.rk3588_hdptx_phy.0.grf_status
```

The pulse's assertion and release are checked by register readback; failure
returns EIO after attempting release. The existing display driver then performs
its normal initialization (including another APB/common/init reset sequence).
This tests whether an extra reset before retry is sufficient, not an exact
instruction-for-instruction reproduction of BSP initialization.

2026-10-03, G98 kernel e80a2b2ff427: mode 0 showed phy/ropll/lcpll all released;
only lane was asserted. Modes 1, 2 and 3 all returned HDMI timeout 60 at
1920x1080/148.5 MHz, with GRF status 0. Pulse readbacks passed. There is no
evidence supporting inclusion of either pulse as a production fix.
Physical clock-gate readback was CLKGATE_CON72=0 and PMU CLKGATE_CON4=0;
both the HDMI0 APB gate and the shared PHY reference gate were open.
