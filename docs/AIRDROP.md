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

The rootfs overlay sets both in `/etc/modprobe.d/ath11k-gts7-airdrop.conf`.
Normal Wi-Fi is not affected while no monitor interface runs.

## Setting up Owly

1. Build and install Owly as its README describes (`owlyd` and `owly`).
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

4. `owly doctor` should end with `ready`. Then, from a terminal on the tablet
   (Owly's polkit rule allows the radio only from a local session):

   ```sh
   owly receive --dir ~/Downloads    # the iPhone sees the tablet in its share sheet
   owly send --to "iPhone name" photo.jpg
   ```

## Limits

- Exclusive mode: normal Wi-Fi is down while AirDrop runs. Shared mode (AWDL
  beside the Wi-Fi connection) does not work on this chip: the monitor filter
  takes the station's own frames too.
- **After an Owly session the Wi-Fi connection does not come back by itself**:
  the station associates but gets no data until the driver reloads.
  Reload it by hand:

  ```sh
  sudo sh -c 'rmmod ath11k_pci ath11k; modprobe ath11k_pci'
  ```
