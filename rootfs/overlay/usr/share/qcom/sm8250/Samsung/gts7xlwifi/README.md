# Galaxy Tab S7+ sensor DSP (SLPI) files for hexagonrpcd

Root for `hexagonrpcd -f /dev/fastrpc-sdsp -d sdsp -s -R /usr/share/qcom/sm8250/Samsung/gts7xlwifi`.

- `dsp/sdsp/`: stock `dspso` partition, `sdsp/` (fastrpc_shell_2, skel libraries).
- `sensors/config/`: stock vendor `/etc/sensors/config/*.json` (Qualcomm kona MTP configs:
  lsm6dso accel/gyro, ak0991x magnetometer, veml3328 ambient light).
- `sensors/sns_reg.conf`: stock `/vendor/etc/sensors/sns_reg_config`, with the board revision
  read from `/sys/devices/soc0/revision` instead of Samsung's `ssc_hw_rev` (not mapped by
  hexagonrpcd).
- `socinfo/`: what the DSP sees as `/sys/devices/soc0` (hw_platform MTP, soc_id 356, revision 6
  = stock DTB r06; the kona configs select on these).
- `sensors/registry` -> `/var/lib/hexagonrpcd/sensors-registry` (writable, owned by the
  fastrpc user; the DSP builds the registry there at its first start, stock persist is empty).
