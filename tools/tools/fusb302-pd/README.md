# FUSB302 experimental PD2 source discovery

Run the hardware-independent validation test from this directory:

```sh
cc -std=c99 -Wall -Wextra -Werror -I../../../sys \
    fusb302_pd_test.c -o /tmp/fusb302_pd_test
/tmp/fusb302_pd_test
```

The experimental driver path is disabled by default. A test boot may set
`hw.usb.fusb302.pd_enable=1`. It advertises only the first DT `source-pdos`
entry, which must be fixed 5V and no more than 3A. With a validated Rd/Ra
attachment, it enables the internal VCONN switch only on the non-Rd CC pin,
and disables it on stop/detach/failure; over-current/temperature stops the
controller. It does not change power/data roles, Configure DP Alt Mode
or drive DP lanes. Source Capabilities start after 150ms and have at most
five software attempts, with the same bounded interval between failures.

Register and FIFO facts: [onsemi FUSB302B datasheet, Rev. 5](https://www.onsemi.com/pdf/datasheet/fusb302b-d.pdf),
register tables and PD FIFO tokens. USB PD2 message/VDM encodings were checked
against Linux v6.18 `include/linux/usb/pd.h` and `pd_vdo.h`. This is original
BSD implementation, not a port of the GPL FUSB302/TCPM implementation.

Do not treat successful discovery as a complete USB PD policy engine or a
working DisplayPort driver. Hardware timeouts, reset behavior, non-PD USB
regressions and both orientations require testing before enabling by default.

V2615 also tests and uses one pending packet to handle a peer response
arriving before the preceding TXSENT interrupt is serviced. The payload is
copied, not retained by pointer; a second pending packet is rejected rather
than overwriting an outstanding reply. Stop, reset and detach clear it.

V2616 adds PD-only Enter/Exit Mode and Status Update, after validating a
DP sink mode with pin C capability. No DP Configure command is sent and
neither PHY lane mapping nor the DP display controller is enabled. The
experimental `dev.fusb302.0.pd_dp_enter` sysctl accepts 0 (Exit) or 1 (Enter)
only when discovery is idle; it reports actual ACKed mode entry, not video
output. Partner status is exposed as `pd_dp_status`.

V2617 adds a diagnostic Configure selecting USB (configuration VDO exactly
zero), not DP signaling or a DP pin assignment, after Status Update. This
tests whether completing the exchange in USB mode prevents the peer's reset;
it does not make the PHY or display controller DP-capable.

V2618 selects Rp 1.5A after PS_RDY when the validated 5V source PDO provides
at least 1.5A, matching the working reference board's post-contract setting.
The source PDO remains 5V/2A on this board; no voltage or PHY setting changes.
Capability retries preserve the selected current bits while flushing TX.

V2619 adds an explicit `dev.fusb302.0.pd_dp_configured` diagnostic control:
write 1 to release the USB host, prepare the native pin C mux/PHY at RBR,
check ROPLL lock, and request DP Configure. Readback changes to 1 only after
the peer ACK. Write 0 to request USB configuration and restore the USB host.
Exit Mode and detach also release DP ownership. Preparation or protocol
failure leaves an error rather than claiming DP is configured.

PHY diagnostics are `dev.rk3588_usbdp.0.dp_active`, `dp_route`, and
`dp_pll_status`. The routing test checks both physical lane permutations and
AUX polarity. Lane/register facts were checked against Linux v6.18
`drivers/phy/rockchip/phy-rockchip-usbdp.c`; no GPL implementation was copied.
The existing BSD PHY resource paths are reused.

This is a PHY/PD smoke test with the DP display controller inactive. There is
no link training, drive calibration or video output yet. The diagnostic
releases the complete Type-C USB host bus; USB2 coexistence during DP is not
implemented by this step. Ordinary USB attachments do not select DP unless
the diagnostic sysctl is written.

V2620 adds command/reply boundary and EDID checksum cases for the native
RK3588 DP AUX diagnostic. After the one-shot DP0 overlay and pin C Configure,
write `dev.rk3588_dp.0.probe_sink=1`; `probe_error=0` and `edid_len` indicate
a successful bounded probe. Read binary snapshots with
`sysctl -b dev.rk3588_dp.0.dpcd` and `sysctl -b dev.rk3588_dp.0.edid`.
These are the last successful probe results, not live attachment status.

The controller's clocks stay enabled while the diagnostic driver is attached,
so physical PHY removal cannot power off its MMIO mid-transfer. AUX polling
is limited to 10ms per command, DEFER to seven attempts, payload to 16 bytes,
and EDID to two 128-byte blocks; more extensions return E2BIG. Timeout or
invalid completion resets AUX before another request. Video and IRQs stay
disabled. Register/protocol facts were checked against Linux v6.18
`drivers/gpu/drm/bridge/synopsys/dw-dp.c` and DP AUX protocol definitions;
the BSD implementation does not copy GPL driver code.

V2621 records raw completion, AUX status and controller HPD even on timeout.
V2622 forwards PD HPD after Configure ACK and on Attention through the native
Type-C mux provider, including the HPD IRQ pulse. USB restoration/detach
clears forwarded HPD. This is the partner's HPD, not an unconditional forced
level; `dev.rk3588_usbdp.0.dp_hpd` reports the forwarded level. IRQ pulses
still require separate hardware validation.

V2623 adds explicit `dev.rk3588_dp.0.train_link` control: write 1 to attempt
RBR (1.62Gbps per lane), four-lane training, or 0 to stop. This first test
does not implement HBR/HBR2, video streaming or automatic display lifecycle.
Readback reports the last training result, invalidated by a latched HPD
unplug event; it is not continuous link-health monitoring.

The controller reuses FreeBSD's existing DRM DP status/adjustment helpers.
Clock recovery has a total 20-round bound and five unchanged-adjustment
limit; equalization has five rounds. The PHY validates all four drive
settings before MMIO and serializes drive changes with USB/DP disable,
orientation and HPD operations. RBR Type-C register calibration values were
checked against the Linux v6.18 Rockchip USBDP hardware tables; driver
implementation remains original BSD code. PHY-specific calibration stays
in the RK3588 provider. All training attempts keep video disabled, and
failure clears the local transmit/training state.

V2625 adds explicit `dev.rk3588_dp.0.video_test` (1 start, 0 stop) for a
fixed 1080p60 RGB8 hardware colorbar using VOP VP2 and DP0. It retrains RBR
x4 before starting. This does not register a framebuffer/console or implement
automatic hotplug/power management. Stop the test before changing PD mode.
The VOP waits for a frame-start before enabling the DP stream and waits for
standby before stopping VP2's pixel clock. Register-bus clocks remain enabled
for the existing shared VOP interrupt handler. HDMI scanout takeover is
rejected. Receiver timings/capture must verify actual output; successful
register writes alone are not a video pass.

V2628 fixes first-video PHYIF ordering: configure P0/lanes before the
separate TX-enable write. Both orientations produced pixel-verified 1080p60.

V2629 tests composite adapters whose USB2 hub prevents whole-host shutdown.
The optional native role-switch `superspeed` method may release USB3 while
retaining the USB2 host. It rejects external SuperSpeed devices; ordinary
whole-host shutdown retains its original all-device guard. DWC3 owns its
PIPE reset/PHY reference; RK3588 port gating remains in the RK3588 PHY.
`pd_usb2_only=1` indicates this fallback path. USB Configure/Exit/failure
restores USB3 after releasing DP, while detach leaves the disconnected
host to its normal lifecycle. This is four-lane DP plus USB2, not simultaneous
USB3 plus two-lane DP. Stop diagnostic video before any mode change.

V2630 accepts unsolicited DP Attention with either the observed SVDM1.0
or SVDM2.0 header. The DP status-object format is unchanged. Unknown versions,
invalid reserved bits, wrong SVID/position/command or reply types remain
rejected; the caller validates mode entry and object count. Solicited replies
retain their original strict SVDM1.0 validation. Tests include both adapters'
actual Attention headers and malformed variants.

V2631 uses sink DPCD lane/rate capabilities for the fixed 1080p60 test:
RBR x4 for four-lane sinks, HBR (2.7Gbps/lane) x2 for two-lane sinks with
sufficient rate. `link_rate` reports symbol clock in kHz (162000/270000),
and `link_lanes` reports 4/2. ROPLL setup and the shared RBR/HBR calibration
stay in the RK3588 PHY. Training checks/writes use the selected lane count;
TU fractional bytes and blanking intervals follow the link bandwidth.
Unsupported configurations are rejected. Pin assignment remains C; this
does not add pin D or simultaneous USB3/DP operation. Adapter readiness
may include an HPD-low interval after Configure; wait for actual HPD/EDID
before starting video. No forced HPD or automatic mode search is used.

V2632 adds explicit `video_test=2` for CEA 3840x2160p30 RGB8, keeping
`video_test=1` for 1080p60 and 0 for stop. Stop before switching modes;
a live mode change returns EBUSY. Rate selection now considers the mode
clock: 4K30 needs HBR x4 or HBR2 x2. HBR2 uses its own PHY calibration and
serializer polarity; TPS3 is used when supported. Receiver capture must
validate actual 4K output. This does not add 4K60 or non-RGB formats.

V2633 selects pin D when advertised, retaining C for C-only partners.
`pd_dp_pin` reports 8=D / 4=C / 0=USB. D preserves the active USB3 PHY,
adds only DP resources, and confines calibration to its two physical DP
lanes. DP lane count is capped by provider availability. DP release retains
USB power/clocks/devices while the USB consumer is active. Provider
`dp_shared` and `usb_active` expose this ownership for diagnostics.
Adapter 2 passes actual USB3 SSD bulk I/O plus 4K30 in both orientations.
Both USB2 Type-A sockets also pass 480Mbps bulk I/O plus 4K30 in both
orientations. Each cell verifies 512MiB writes/readbacks and an under-load
4K frame against all expected pixels. USB2 captures run for 1800 frames;
USB3 captures include 600-frame runs. A unique USB3 payload survives
physical SSD unplug/replug, and the original scratch region is restored.
These bounded tests use one SSD at a time; they do not cover independent
loads on all USB sockets simultaneously or long endurance.

## Integration boundary (V2633)

PD remains off by default. Enable the fixed-5V source explicitly with
`hw.usb.fusb302.pd_enable=1` at boot. The board DT must also enable DP0
for the AUX/video diagnostic driver; the tested overlay changes only
`/dp@fde50000/status` to `okay`. Booting the integration kernel alone does
not enable PD, configure DP lanes or start video automatically.

After partner discovery/entry, explicitly request `pd_dp_configured=1`,
wait for its ACK and actual forwarded HPD, then use `video_test=1` for
1080p60 or `video_test=2` for 4K30. Stop video before switching modes,
training, releasing DP or changing orientation. This remains hardware
colorbar/AUX/link validation, not framebuffer, console, desktop or audio.
C-only hardware was tested on earlier versions; V2633 C-only regression
is pending. Pin D has the final two-orientation storage/video matrix.

Primary hardware references used for independently written BSD code:
- onsemi FUSB302B datasheet (FIFO/register transport).
- Linux v6.18 `drivers/usb/typec/tcpm/fusb302.c` and PD headers
  (protocol/register semantics).
- Linux v6.18 `drivers/phy/rockchip/phy-rockchip-usbdp.c`
  (lane mapping, ROPLL sequencing and PMA calibration values).
- Linux v6.18 `drivers/gpu/drm/bridge/synopsys/dw-dp.c` and
  `drivers/gpu/drm/rockchip/rockchip_drm_vop2.c` (register semantics).
No Linux driver implementation was copied or relicensed. Existing FreeBSD
DRM DP helpers are reused for training status/adjustment decoding.

## Automatic native display (V2638)

A connector with `freebsd,displayport-auto` opts into fixed5V PD and
automatic pinC/D Configure; `hw.usb.fusb302.pd_enable=0` remains an
explicit override. Without board opt-in the previous manual/default
behavior is preserved. The DP0 controller node must be enabled and set
`freebsd,auto-enable`; NanoPC's board DTS supplies both policies.

Actual partner HPD starts a bounded worker. It selects advertised1080p60
or4K30 fitting the negotiated lanes and starts native VOP2 framebuffer
console rather than colorbar. `auto_active`, `auto_error`, `auto_attempts`
and `dp_framebuffer` expose status. Diagnostic video/training writes are
rejected while automatic ownership is enabled.

HPDlow stops scanout; HPDhigh retrains/restarts without a user command.
Type-C detach quiesces display before releasing PHY/VCONN/USB resources.
Shutdown rejects new work and stops scanout/link before returning.
Preserve USB3 onpinD; do not force pinC over an attached SuperSpeed
device. Console framebuffer allocation survives disconnect. Existing
HDMI ownership remains protected; independent multi-display/DPDRM/audio
is outside this implementation.

Root-only driver-owned framebuffer/register snapshots support validation
without raw physical memory access; non-root readers obtain no data.
V2636 tested both orientations, HDMI stop/recovery, full Type-C cleanup
and quietemptyport, plusUSB3 read/write/hash/restore with4K30 console
and receiver/nativeframebuffer pixel equality. V2637 corrects legacy diagnostic descriptions. V2638 additionally hooks
normal shutdown_pre_sync so quiesce runs while taskqueues can drain; the
newbus shutdown method alone was not invoked on the tested arm64 reboot
path. Panic shutdown skips scheduler-dependent waits. Final normal boot
and shutdown evidence is recorded in the project validation notes.


V2639 keeps the DP framebuffer registered when EDID selects a different
supported resolution. Its DMA storage and stride stay fixed at the maximum
size; only visible geometry changes. The explicit `vt_fb_reinit()` wrapper
uses `vt_reinit()` for the currently active driver and softc, preserving
its fallback backend and the existing terminal-resize/redraw lifecycle.
It refuses a different VT owner, disabled VT, or graphics/busy windows;
`vt_allocate()` retains its existing priority rules. This supports console
mode changes, not DRM desktop mode setting or takeover from another display.

Validation includes 4K30 -> 1080p60 -> 4K30 without detaching `/dev/fb0`,
actual capture/framebuffer pixel comparison and USB3 read/hash coexistence.
The shared VT code is also compiled for amd64; this is build coverage,
not an x86 graphics/runtime validation claim.
