# AirDrop with the built-in Wi-Fi (Owly)

The Tab S7+'s QCA6390 can send and receive AirDrop with
[Owly](https://github.com/t4t5/owly), an AWDL/AirDrop implementation for
Linux. Kernel patch `0022` adds what the chip needs; it was tested
iPhone → tablet and tablet → iPhone (iOS 26).

## What the kernel patch does

All of it is off unless the `ath11k` module parameters below are set:

- `qca6390_monitor=1` allows monitor interfaces on the QCA6390 and fixes three
  bugs in ath11k's monitor path for chips without rxdma1 (buffers unmapped
  twice, frames cut after 640 bytes, FCS left on the frame).
- `exp_montx=4` sends injected data frames through the firmware's
  management-TX command. The firmware's data path drops AWDL data frames
  (foreign BSSID) without sending them.
- `exp_mon_flush=1 exp_mon_interval_ms=4 exp_mon_budget=1024` deliver
  received frames within milliseconds. Without them a frame waits for the
  next one on the channel (up to a second), Owly's AWDL clock falls behind
  and sending gets ten times slower.

The rootfs overlay sets all of them in `/etc/modprobe.d/ath11k-gts7-airdrop.conf`.
Normal Wi-Fi is not affected while no monitor interface runs.

## Tuning that sending needs

- Driver options (overlay `/etc/modprobe.d/ath11k-gts7-airdrop.conf`):
  `exp_mon_flush=1 exp_mon_interval_ms=4 exp_mon_budget=1024` (received
  frames reach Owly within milliseconds) and `exp_dtx_preamble=4
  exp_dtx_mcs=128 exp_dtx_nss=1 exp_dtx_retry=2 exp_dtx_bw=1` (data frames
  at HT MCS 7 instead of the 6 Mbit/s management rate).
- Owly patch `userspace/patches/owly-0.5.0-0001-fixed-radio-end-guard.patch`:
  stop unicast 14 TU before a slot ends (frames later than that miss the
  iPhone).
- `tx_noack = false` in Owly's entry for the card (below).
- Overlay udev rule `90-gts7-awdl.rules`: `rto_min 800ms` on awdl0's route,
  so TCP does not time out while the iPhone is on another channel.

Measured, 1.4 MB to an iPhone: 15.6 s (iPhone 11 Pro) and 19.9 s; without
the tuning it timed out after 139 KB.

## Setting up Owly

1. Build and install Owly as its README describes (`owlyd` and `owly`),
   with the end-guard patch from `userspace/patches` applied.
2. Install `hostapd`: the QCA6390 has no ad-hoc mode, so Owly's exclusive mode
   runs a hidden AP.
3. Tell Owly about the card in `/etc/owly/drivers.toml`:

   ```toml
   [devices."17cb:1101"]
   status = "untested"
   mode = "exclusive"
   ```

   and allow untested cards in `/etc/owly/radio.toml`:

   ```toml
   allow_untested = true
   ```

   On this tablet AWDL works best on channel 149 (an iPhone visits 44 too
   rarely when its own Wi-Fi sits on another 5 GHz channel):

   ```toml
   channels = [149, 44, 6]
   tx_noack = false
   ```

4. `owly doctor` should end with `ready`. Then, from a terminal on the tablet
   (Owly's polkit rule allows the radio only from a local session):

   ```sh
   owly receive --dir ~/Downloads    # the iPhone sees the tablet in its share sheet
   owly send --to "iPhone name" photo.jpg
   ```

## Desktop integration (KDE Plasma)

The rootfs overlay adds a front end around `owly`:

- **System tray**: an AirDrop widget next to Wi-Fi and Bluetooth (appears
  after the next login). Its popup has a *Receive* switch with a time limit,
  *Send a file…* and *Stop AirDrop*.
- **Dolphin**: right-click a file → *Send via AirDrop*.
- **App launcher**: *AirDrop* makes the tablet visible for 1, 3 or 10 minutes.

Incoming requests are asked in a dialog (accept within 15 s), files land in
`~/Downloads`. Behind all three is `/usr/local/bin/gts7-airdrop`
(`receive [--minutes N]`, `send [FILES]`, `status`, `stop`). After each
session it reloads the Wi-Fi driver through `pkexec gts7-wifi-restore`; the
polkit rule `52-gts7-wifi-restore.rules` lets an administrator at the tablet
do that without a password.

## Limits

- Exclusive mode: normal Wi-Fi is down while AirDrop runs. Shared mode (AWDL
  beside the Wi-Fi connection) does not work on this chip: the monitor filter
  takes the station's own frames too.
- **After an Owly session the Wi-Fi connection does not come back by itself**:
  the station associates but gets no data until the driver reloads. The
  desktop front end does that; by hand: `sudo gts7-wifi-restore`.
- **Sending is slower than receiving**: about 180 KB/s (1.4 MB in 16-20 s
  including the confirmation on the iPhone). An iPhone connected to a 5 GHz
  network gives the AWDL channel only 1-3 of its 16 slots per second; the
  tablet can send only then.
