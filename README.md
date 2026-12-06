# Mainline Linux on the Samsung Galaxy Tab S7+ (Wi-Fi, SM-T970)

Arch Linux ARM with KDE Plasma on the Galaxy Tab S7+ Wi-Fi (`gts7xlwifi`,
Snapdragon 865 / SM8250), on a mainline Linux kernel (7.3-rc7 plus the
patches here) - no Android, no libhybris. This is a daily-usable tablet
system: display, touch and S Pen, GPU, Wi-Fi, Bluetooth, sound, cameras,
sensors, GPS, charging, standby with real SoC sleep, and hardware video
decoding.

> **Status: personal project, released as is.** It runs on one SM-T970 every
> day. Flashing it **trips Knox for good** (Samsung Pay, Secure Folder etc.
> stop working, the warranty may be affected) and needs an unlocked
> bootloader. Read [docs/INSTALL.md](docs/INSTALL.md) completely before you
> start, and keep the stock firmware for your model at hand.

## What works

| Part | Status |
|---|---|
| Boot | Mu-Silicium UEFI (in `boot`) → kernel + DTB from an ESP on `cache` → Arch Linux on `userdata` |
| Display | 2800×1752 OLED, DSC, 120 Hz, brightness, screen off/on |
| GPU | Adreno 650: OpenGL ES 3.2 (freedreno), Vulkan (turnip); KWin on Wayland |
| Touch, S Pen | multi-touch (STM FTS); Wacom pen with pressure, tilt, hover, button |
| Wi-Fi, Bluetooth | QCA6390 (ath11k), Bluetooth incl. LE; Bluetooth address from EFS |
| Sound | 4 speakers (CS35L41 + ADSP with Samsung's protection firmware and the factory calibration), microphones |
| Cameras | rear wide, ultra-wide and front, 30 fps through libcamera/PipeWire; focus motor works, no autofocus algorithm, no image tuning yet |
| Sensors | accelerometer (auto-rotation) and ambient light (auto-brightness), via the sensor DSP (hexagonrpcd + libssc) |
| Charging | Samsung's charger stack incl. direct charging (PPS, ~31 W in); charge limit; a powered-off tablet stays off on the charger |
| Standby | s2idle with real SoC sleep (XO off, CX collapse); power key wakes at once |
| USB | host and device (network to a PC), USB 3.2 Gen 2, DisplayPort alt mode (monitor on a dock; cover closed = external display only) |
| Video decoding | Qualcomm iris (V4L2) + a VA-API driver ([vaapi-msm](vaapi-msm/)): H.264, HEVC Main, VP9 profile 0 up to 4K in Firefox, mpv and VLC, zero copy |
| Keyboard cover | Book Cover Keyboard (EF-DT970): keys, touchpad, cover detection; on-screen keyboard only without it |
| GPS | BCM47531 with Samsung's gpsd from your stock firmware: GPS, GLONASS, BeiDou, QZSS via geoclue and gpsd ([tools/gnss](tools/gnss/README.md)) |
| microSD | SDR104 |

Does **not** work or is missing: fingerprint (the sensor belongs to the
TrustZone), camera autofocus and image tuning, HEVC Main 10 (the decoder
gives no 10-bit output here), Galileo (not in the GPS chip). Wi-Fi in
standby is off by default (it can be turned on, but it costs battery). See
[docs/KNOWN-ISSUES.md](docs/KNOWN-ISSUES.md).

## What is here

| Path | Content |
|---|---|
| [kernel/](kernel/) | patches against v7.3-rc7 (one combined patch, plus topic patches `0001`-`0021` for review), kernel config, device tree, the built-in initramfs |
| [uefi/](uefi/) | the `gts7xlPkg` platform package for [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) |
| [rootfs/](rootfs/) | script that builds the Arch Linux ARM `userdata` image, and the device configuration overlay (services, udev rules, standby hooks, audio bring-up, ...; [overview](rootfs/README.md)) |
| [userspace/](userspace/) | patches for libssc, libcamera, ksystemstats, hexagonrpc, FFmpeg |
| [vaapi-msm/](vaapi-msm/) | VA-API driver for the SM8250 video decoder (bridges to its V4L2 stateful interface) |
| [tools/](tools/) | firmware extraction, speaker calibration packer, ESP image, GPS runtime ([gnss/](tools/gnss/)), deployment and test scripts |
| [docs/](docs/) | installation, firmware, building, known issues |

Binaries are attached to the GitHub **releases**: kernel `Image`, device
tree (`sm8250-samsung-gts7xlwifi-stage15.dtb`), modules, `msm_drv_video.so`,
kernel config, `SHA256SUMS`. The UEFI image and the root file system are
built by you, because they contain firmware from your stock package. Firmware is **not** distributed: you extract it from Samsung's
stock firmware for your tablet ([docs/FIRMWARE.md](docs/FIRMWARE.md)).

## Documentation

1. [docs/INSTALL.md](docs/INSTALL.md) - unlocking, flashing, first boot, desktop
2. [docs/FIRMWARE.md](docs/FIRMWARE.md) - which firmware, and how to get it from the stock package
3. [docs/BUILDING.md](docs/BUILDING.md) - kernel, DTB, UEFI, root file system, VA-API driver
4. [docs/KNOWN-ISSUES.md](docs/KNOWN-ISSUES.md) - what is missing, quirks, recovery

## Credits

Built on the work of many others, in particular:
[sam-bee/r8q-arch](https://github.com/sam-bee/r8q-arch) (mainline Arch on the
Galaxy S20 FE, same SoC: the starting point for speakers, initramfs and the
GPU zap shader handling), [Project Silicium / Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium)
(UEFI), the upstream Qualcomm SoC maintainers and the linux-msm / postmarketOS
communities, [pil-squasher](https://github.com/linux-msm/pil-squasher),
[hexagonrpc](https://github.com/linux-msm/hexagonrpc), [UEFIReader](https://github.com/WOA-Project/UEFIReader),
LibreELEC (FFmpeg V4L2 DRM PRIME patch), libcamera, Mesa.

## Licences

| Path | Licence |
|---|---|
| `kernel/` (patches, device tree) | GPL-2.0-only, as the Linux kernel |
| `kernel/initramfs/init` | GPL-3.0 (adapted from r8q-arch) |
| `uefi/` | BSD-2-Clause-Patent, as Mu-Silicium |
| `vaapi-msm/` | MIT |
| `tools/pil-squasher/` | BSD-3-Clause (Linaro, see its LICENSE) |
| `userspace/patches/` | the licence of the project each patch is for; `ffmpeg-9.1-libreelec-0001-*` is LibreELEC's patch |
| everything else (scripts, overlay, docs) | GPL-2.0-only, see [LICENSE](LICENSE) |

Samsung, Galaxy and Qualcomm/Snapdragon are trademarks of their owners; this
project is not affiliated with them.
