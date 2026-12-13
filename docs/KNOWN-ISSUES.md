# Known issues

State of release 7.3.0-rc7-gts7-64 (December 2026), on one SM-T970.

## Not working

| What | Why |
|---|---|
| Fingerprint sensor | It belongs to the TrustZone. Linux cannot reach it (and must not try: touching its pins resets the tablet). |
| Camera autofocus | The focus motor works (V4L2 control), but libcamera's simple pipeline has no autofocus algorithm for it yet. |
| Camera image tuning | No lens-shading correction and only basic colour correction (software ISP on the GPU). In dark scenes at non-native sizes there can be a green/magenta grid tint. The native sizes (wide 2104×1184, ultra-wide 1296×972) are clean. |
| HEVC Main 10 (10-bit) decoding | The decoder gives no 10-bit output with the current driver; such videos are decoded in software. |
| AV1 hardware decoding | The SM8250 has no AV1 decoder; AV1 runs in software. |
| Galileo | The BCM47531 receiver supports GPS, GLONASS, BeiDou and QZSS only. |
| kexec | Kexec'd kernels boot, but the display freezes; always reboot through the UEFI. |

## Limitations

- **Wi-Fi in standby is off by default.** Standby with Wi-Fi off draws about
  5 mA. Wake-on-WLAN works (`touch /etc/gts7-wowlan`, then the next standby
  keeps Wi-Fi connected and network traffic can wake the tablet), but busy
  networks wake it constantly. With a VPN such as Tailscale a test measured
  about 230 mA.
- **External display and standby.** An *enabled* DisplayPort output does not
  survive standby yet (it comes back as disconnected). With a monitor
  connected and the cover closed, the desktop's suspend is therefore refused
  (`/etc/polkit-1/rules.d/51-gts7-dock-lid.rules`), and the desktop moves to
  the external display like a docked laptop.
- **Keyboard cover and screen protectors.** With a thick screen protector the
  cover's magnets may not hold the keyboard against the screen in the stand.
  The cover then sags and its hall sensor reports "open". While docked, the
  driver holds a "closed" state until the first key or touchpad input
  (`samsung-pogo-kbd` parameter `dock_hold`, on by default).
- **GPS cold start** takes a few minutes, because there is no network
  assistance (A-GPS). See [tools/gnss/README.md](../tools/gnss/README.md).
- **Palm rejection** is libinput's: a hand-sized area around the pen tip is
  ignored while the pen is near. The touch firmware's own palm labels are not
  used yet.
- **Charging** stops at 80 % (`gts7-charge-limit`). That is a default, not a
  limitation. The button in the battery popup that charges to 100 % once
  (patched powerdevil) has not been through a complete charge yet.
- **Updates:** use `sudo gts7-update`. The patched packages (libssc, libcamera,
  ksystemstats, powerdevil) are rebuilt on the tablet when a new version is out
  ([BUILDING.md](BUILDING.md#userspace-patches)). If a patch no longer applies,
  the update stops before changing anything. Other new packages (Mesa, KDE,
  systemd) can still bring their own bugs: `sudo gts7-update rollback`.
- The Arch Linux ARM kernel package (`linux-aarch64`) in the tarball is not
  used. The kernel always comes from the ESP.

## Quirks

- After every download-mode flash, the tablet boots the stock recovery once:
  choose *Reboot system now*.
- Two `clk` warnings at boot (DSI PHY clock reparenting) are harmless.
- On the charger, the battery driver wakes the tablet from standby every
  5 minutes at the charge limit (every hour on battery). The tablet goes
  back to sleep after about 5 seconds.
- A single hard freeze was seen in two weeks of daily use. The hardware
  watchdog reset the tablet about 30 seconds later. If it happens to you,
  look in `/var/lib/systemd/pstore` and `/var/log/gts7-hangwatch/` after the
  reboot.

## Debug and test tools in the overlay

- `gts7-selftest [--long]`: checks everything that does not need a person
  (display, GPU, audio, DSPs, sensors, Wi-Fi, Bluetooth, video, cameras, ...).
- `gts7-sbcheck`: one standby cycle with SoC-sleep check.
- `gts7-standby-measure`: battery drain over a longer standby (on battery).
- `gts7-trial`: safe test boot of a new kernel or DTB ([INSTALL.md](INSTALL.md#updating-the-kernel)).
- Watchdogs: `gts7-hangwatch` (stuck CPU cores, snapshot + notification),
  `gts7-iowatch` and `gts7-stallcatch` (I/O stalls), the 31 s hardware
  watchdog via systemd (`RuntimeWatchdogSec`).
