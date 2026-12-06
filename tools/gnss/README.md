# GPS (GNSS) on the Galaxy Tab S7+

The receiver is a Broadcom **BCM47531**. It is "host-based": the chip only
measures, and the position engine runs on the CPU in Samsung's closed Android
`gpsd`. There is no free replacement, so this port runs that `gpsd` from
your own stock firmware in a small chroot, with no Android userspace around
it. The receiver supports GPS, GLONASS, BeiDou and QZSS but not Galileo.

```
Samsung gpsd (bionic, chroot /opt/gts7-gnss, gts7-gnss.service)
   └─ NMEA FIFO /run/gts7-gnss/nmea
        └─ gts7-nmea-hub (always running; starts gts7-gnss when a client
           connects, stops it 30 s after the last one leaves)
             ├─ /run/gts7-gnss/nmea.sock ── geoclue ── KDE, Firefox, ...
             └─ 127.0.0.1:10110 ── gpsd (socket-activated, :2947) ── cgps, gpsmon, map apps
```

Kernel side: patch `0019-gts7-gnss-bcm47531-uart3-standby-line.patch` (UART
QUP0 SE3 = `/dev/ttyHS1`; `gts7_gps.ko` drives the receiver's standby line via
`/sys/devices/platform/gps/nstandby`). It is in the release kernel and the
device tree.

## Setup

1. On your PC, build the runtime from the AP package of your stock firmware
   (the same one as for [FIRMWARE.md](../../docs/FIRMWARE.md)):

   ```sh
   tools/gnss/make-gnss-root.sh AP_T970XXS7DXH1_*.tar.md5 gts7-gnss-root.tar.gz
   ```

   It takes `gpsd`, the bionic linker and 27 libraries out of the system and
   vendor images. Then it makes `libhardware_legacy.so`'s wakelock calls
   no-ops (`patch-wakelock.py`: Android 13 would ask the SystemSuspend service
   over binder and abort) and adds `gps-linux.xml`. These are Samsung and
   Google binaries, so keep the tarball for your own tablet and do not share
   it.

2. On the tablet (as root):

   ```sh
   pacman -S --needed geoclue gpsd
   mkdir -p /opt/gts7-gnss
   tar -xzf gts7-gnss-root.tar.gz -C /opt/gts7-gnss
   systemctl restart gts7-nmea-hub
   ```

   The overlay already contains the units, `/etc/geoclue/conf.d/90-gts7-gnss.conf`
   (NMEA socket), `/etc/default/gpsd` (`DEVICES=tcp://127.0.0.1:10110`) and
   the enabled `gpsd.socket`.

3. Test with `cgps` (package gpsd), or a map in Firefox. Plasma has no
   geoclue agent of its own, so the geoclue demo agent (autostarted from the
   geoclue package) answers location requests and allows every app.

## Notes

- **First fix:** no network assistance (no A-GPS/LTO download, no SUPL), so
  a cold start needs a clear view of the sky and takes a few minutes (180 s
  at a window in testing). Later starts are faster because `gpsd` keeps its
  almanac and last position in `/var/lib/gts7-gnss`.
- **Standby:** `gts7-gnss.service` conflicts with `sleep.target` and never
  runs through standby. Apps that keep a location client open keep the
  receiver on while the tablet is awake.
- `gps-linux.xml` is Samsung's `gps.xml` with these changes: port
  `/dev/ttyGPS` (the chroot's name for ttyHS1), the standby line from
  `gts7_gps.ko`, NMEA to a FIFO, all network assistance off, and one job
  `Periodic` (1 fix per second).
- `fake-logd.py` is for debugging only. Start it on `/run/gts7-gnss/logdw`
  before `gts7-gnss-run`, and add `cLogEnabled="true" Log="LOGCAT"
  LogPriMask="LOG_DEBUG"` to the `<hal>` element to see `gpsd`'s logcat
  output.
- Tested with T970XXS7DXH1 (Android 13).
