#!/bin/bash
# Tab S7+: suspend/resume soak through the real path (logind, system-sleep
# hooks, RTC dark wake, gts7-resuspend, wake_up), for remote work while the
# tablet must stay reachable:
#
#   gts7-soak [rounds] [sleep s] [audio every n] [s after it] [mic|play]
#                    default 20 x 120 s, the mic every 2nd round, 15 s after it
#
# Each round: every n-th round uses the microphone (pw-record 5 s) or the
# speaker (pw-play, silent) first, then waits (PipeWire keeps the device open
# ~5 s after the stream), then
# `systemctl suspend -i` with an RTC alarm; the RTC wake is dark, the
# re-suspend is refused by the remote inhibitor (gts7-remote-inhibit + the
# inhibitor-respecting gts7-resuspend copy bind-mounted over the real one,
# /root/gts7-resuspend.remote) and the tablet wakes up. Then: AOSS reached?,
# Wi-Fi back?, Bluetooth, touch/pen, sound card + mic, sensors, DSPs, new
# kernel errors. With /run/gts7-keepdark the panel stays black (night).
# Log: /var/log/gts7-standby/soak.log
N=${1:-20} SLEEP=${2:-120} MIC=${3:-2} MICWAIT=${4:-15} ACT=${5:-mic}
. /usr/local/lib/gts7-user.sh
L=/var/log/gts7-standby/soak.log; mkdir -p ${L%/*}
S=/sys/kernel/debug/qcom_stats
as_user() { gts7_as_user "$@"; }
cnt() { grep Count $S/$1 | cut -d" " -f2; }
log() { echo "$(date +%T) $*" >> $L; }

systemctl -q is-active gts7-remote-inhibit || { log "soak: no gts7-remote-inhibit, refusing"; exit 1; }
grep -q check-inhibitors /usr/local/sbin/gts7-resuspend || { log "soak: gts7-resuspend copy not mounted, refusing"; exit 1; }
log "=== soak $N x ${SLEEP}s, $(uname -r)"
bt0=$(bluetoothctl show | grep -c "Powered: yes")
for r in $(seq 1 $N); do
	mic=-
	if [ $MIC -gt 0 ] && [ $((r % MIC)) = 0 ]; then
		if [ $ACT = play ]; then
			as_user timeout 5 pw-play --volume=0 /usr/share/sounds/alsa/Noise.wav
			mic=play
		else
			as_user timeout 5 pw-record /tmp/gts7-soak.wav 2>/dev/null
			mic=$(( $(stat -c %s /tmp/gts7-soak.wav 2>/dev/null || echo 0) / 1024 ))k
			rm -f /tmp/gts7-soak.wav
		fi
		sleep $MICWAIT
		mic=$mic+${MICWAIT}s
	fi
	m=$(dmesg | wc -l)
	pcm=$(grep -L closed /proc/asound/card*/pcm*/sub*/status 2>/dev/null |
		sed -E 's#.*/(pcm[0-9]+[cp])/.*#\1#' | tr '\n' ,)
	a=$(cnt aosd) ok=$(cat /sys/power/suspend_stats/success)
	dl=$(wc -l < /run/gts7-darkwake.log)
	echo 0 > /sys/class/rtc/rtc0/wakealarm
	echo +$SLEEP > /sys/class/rtc/rtc0/wakealarm
	t0=$(date +%s)
	systemctl suspend -i
	# resumed?
	for i in $(seq 1 $((SLEEP + 120))); do
		[ "$(cat /sys/power/suspend_stats/success)" != "$ok" ] && break
		sleep 1
	done
	tr=$(( $(date +%s) - t0 ))
	# awake again (gts7-darkwake: normal wake, gts7-resuspend: waking up)?
	for i in $(seq 1 120); do
		tail -n +$((dl + 1)) /run/gts7-darkwake.log | grep -qE "normal wake|waking up" && break
		sleep 0.5
	done
	tw=$(( $(date +%s) - t0 - tr ))
	path=$(tail -n +$((dl + 1)) /run/gts7-darkwake.log | cut -d' ' -f2- | tr '\n' '|')
	# Wi-Fi
	for i in $(seq 1 60); do
		nmcli -t -f DEVICE,STATE d | grep -q "^wlp1s0:connected$" && break
		sleep 1
	done
	tn=$(( $(date +%s) - t0 - tr - tw ))
	wifi=$(nmcli -t -f DEVICE,STATE d | grep -q "^wlp1s0:connected$" && echo ok${tn}s || echo FAIL)
	sleep 3
	bt=$(bluetoothctl show | grep -c "Powered: yes"); [ $bt = $bt0 ] && bt=ok || bt=FAIL$bt
	in=$(grep -cE '^N: Name="(FTS1BA90A Touchscreen|Samsung Wacom Pen)"' /proc/bus/input/devices)
	[ $in = 2 ] && in=ok || in=FAIL$in
	snd=$(grep -c . /proc/asound/cards); [ $snd -ge 2 ] && snd=ok || snd=FAIL
	sens=$(systemctl is-active hexagonrpcd-sdsp iio-sensor-proxy | tr '\n' ,)
	dsp=$(for p in adsp slpi; do cat "$(dirname "$(grep -lx $p /sys/class/remoteproc/*/name)")/state"; done | tr '\n' ,)
	slc=$(dmesg | tail -n +$((m + 1)) | grep -c "EX:sensor_process")
	new=$(dmesg | tail -n +$((m + 1)) | grep -iE "error|fail|warn|timeout|bug|oops" |
		grep -vE "HS-PHY not in L2|VCM is busy|digital_mute|ccic|max77705_ccstat|Query RSP|query_attr|idn 31" |
		sed 's/^\[[^]]*\] //' | sort | uniq -c | sort -rn | head -3 | tr -s ' ' | tr '\n' ';')
	log "r$r mic=$mic pcm=${pcm:-none} aosd+$(( $(cnt aosd) - a )) resume=${tr}s wake=+${tw}s wifi=$wifi bt=$bt input=$in snd=$snd sens=$sens dsp=$dsp slpi_crash=$slc panel=$(cat /sys/module/panel_samsung_amsa24vu01/parameters/dark)/$(cat /sys/class/drm/card1-DSI-1/dpms) [$path] ${new:+NEW: $new}"
	[ -e /run/gts7-keepdark ] && as_user kscreen-doctor --dpms off > /dev/null 2>&1
	[ -e /run/gts7-soak.stop ] && break
	sleep 30
done
log "=== soak done"
