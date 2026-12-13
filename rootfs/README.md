# Root file system

- `build-arch-rootfs.sh`: builds the `userdata` image from the Arch Linux ARM
  tarball ([docs/BUILDING.md](../docs/BUILDING.md#root-file-system)).
- `overlay/`: the device configuration, copied over the tarball as root:root.
  Files for packages that are installed later (KDE, SDDM, gpsd, ...) wait
  for those packages.
- `src/`: two small watchdog helpers (C), compiled by the build script.

Every script starts with a comment that says what it does and why. The
groups:

| Area | Files |
|---|---|
| Boot, recovery | `gts7-trial` + `gts7-trial-guard.service` (safe test boots of a kernel, DTB or single files such as a module), `gts7-rtc-offset` (the PMIC clock cannot be set from Linux: keeps an offset), `gts7-wait-display` (SDDM waits for the msm DRM device), `gts7-kexec` |
| USB | `gts7-usb-gadget` (NCM network to the PC, 172.16.42.1), `80-gts7-usb-gadget.rules` |
| Audio | `gts7-audio-start` / `gts7-audio.service` (ADSP → 4× CS35L41 with calibration → sound card), `gts7-audio-rebind` + `91-gts7-adsp-restart.rules` (audio back after an ADSP crash), `gts7-audio-idle` (closes audio devices before standby), ALSA UCM `usr/share/alsa/ucm2/Samsung/gts7xl` |
| Sensors | `hexagonrpcd-sdsp` drop-in, `gts7-fastrpc` sysusers/tmpfiles/udev, `81-gts7-ssc-accel.rules` (accelerometer mount matrix), `gts7-autobrightness` (stock-like brightness curve), `usr/share/qcom/.../gts7xlwifi` (sensor DSP registry location) |
| Bluetooth, Wi-Fi | `gts7-bt-addr` (address from EFS), `gts7-wifi.conf`, `50-gts7-wowlan` + `gts7-wakeirqs.sh` (Wi-Fi standby handling) |
| Standby | `usr/lib/systemd/system-sleep/*` (dark wakes, PSCI deep idle, Wi-Fi/BT/sensors off), `gts7-resuspend`, `gts7-sbcheck`, `gts7-standby-measure` |
| Power | `gts7-charge-limit` (80 %), `gts7-charge-full` + service and polkit rule (charge to 100 % once, button in KDE's battery popup), `gts7-cable-sync` + UPower drop-in (charger state for KDE), `gts7-zram` (8 GB; the build script adds a 4 GB `/swapfile` behind it, `gts7-swapfile.service`), `app.slice.d/10-oomd-swap.conf` + `60-gts7-oomd.conf` (when swap runs full, systemd-oomd closes an app, never the compositor) |
| Cover, dock | `gts7-cover`, `gts7-dock-lid`, `gts7-lid-docked` + `51-gts7-dock-lid.rules`, `gts7-osk-auto` + `gts7-osk-greeter` (on-screen keyboard only when no keyboard is attached) |
| Input | `61-gts7-touch-scale.hwdb` (touch size in mm, so libinput's palm rejection works), `70-gts7-camera-focus.rules`, `61-gts7-book-cover.hwdb` (two Fn keys of the Book Cover Keyboard sent as codes KDE can bind) |
| Desktop | `sddm.conf.d/10-gts7.conf` (Wayland greeter with on-screen keyboard), `/usr/local/bin/firefox` (Firefox with the V4L2 FFmpeg, if installed), `plasma-kwin_wayland.service.d/50-gts7-bigcores.conf` (compositor on the big CPU cores: faster response) |
| GPS | `gts7-nmea-hub`, `gts7-gnss-run`, `gts7-gnss.service`, geoclue and gpsd configuration ([tools/gnss](../tools/gnss/README.md)) |
| Watchdogs, debugging | `90-gts7-watchdog.conf` (31 s hardware watchdog), `gts7-hangwatch`, `gts7-iowatch`, `gts7-stallcatch`, `gts7-selftest`, `gts7-ssrtest` (ADSP crash recovery test), `gts7-noidle`, `gts7-netwatch`, `gts7-kexec-diag` |
| Updates | `gts7-update` + pacman hooks and `gts7-prebuild.timer` (patched libssc/libcamera/ksystemstats/powerdevil as local packages, kept firmware, rollback), `usr/local/share/gts7-pkg/` (what to patch) |

The desktop user that the scripts notify comes from `/etc/gts7.conf`
(`GTS7_USER=`, set by the build script) via `/usr/local/lib/gts7-user.sh`.
