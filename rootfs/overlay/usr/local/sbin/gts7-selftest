#!/bin/bash
# Galaxy Tab S7+: test everything that can be tested without a person.
# Prints one PASS/WARN/FAIL line per check and a summary; log in
# /var/log/gts7-selftest.log. Needs the desktop session running
# (user: gts7_user, /usr/local/lib/gts7-user.sh).
#
#   gts7-selftest [--long]   --long: also CPU/memory stress and a DPMS cycle
#
# The disruptive tests are separate: standby (gts7-sbcheck), ADSP crash
# recovery (gts7-ssrtest real).
. /usr/local/lib/gts7-user.sh
L=/var/log/gts7-selftest.log
LONG=$([ "$1" = --long ] && echo 1)
T=$(mktemp -d /run/gts7-selftest.XXXX)
trap 'rm -rf $T /var/tmp/gts7-fio' EXIT
pass=0 warn=0 fail=0

r() {	# r PASS|WARN|FAIL <check> <detail>
	case $1 in PASS) pass=$((pass + 1)) ;; WARN) warn=$((warn + 1)) ;; FAIL) fail=$((fail + 1)) ;; esac
	printf "%-4s %-22s %s\n" "$1" "$2" "$3" | tee -a $L
}
as_user() { gts7_as_user "$@"; }
dmesg_mark() { dmesg | wc -l; }
dmesg_new() { dmesg | tail -n +$(( $1 + 1 )); }

echo "=== $(date '+%F %T') gts7-selftest $(uname -r)" | tee -a $L

# --- system ---------------------------------------------------------------
n=$(systemctl --failed --no-legend | wc -l)
[ $n = 0 ] && r PASS system "no failed units" || r FAIL system "failed units: $(systemctl --failed --no-legend | awk '{print $2}' | tr '\n' ' ')"
for s in sddm NetworkManager bluetooth iio-sensor-proxy gts7-audio hexagonrpcd-sdsp systemd-oomd \
	 gts7-iowatch gts7-rtc-offset upower; do
	systemctl -q is-active $s || r FAIL services "$s not active"
done
r PASS services "core services checked"
e=$(dmesg --level=emerg,alert,crit,err | grep -vE "DSI PLL|ccic_notifier|max77705_ccstat|sec_|idn 31|Query RSP|query_attr|pm_clk_enable" | wc -l)
w=$(dmesg | grep -c "WARNING:")
[ $e -le 5 ] && r PASS kernel-log "$e errors, $w WARNING traces (2 known: dsi_phy clk)" ||
	r WARN kernel-log "$e errors, $w WARNING traces: $(dmesg --level=emerg,alert,crit,err | grep -vE "DSI PLL|ccic|max77705_ccstat|sec_" | sed 's/^\[[^]]*\] //' | sort | uniq -c | sort -rn | head -3 | tr '\n' ';')"
for p in adsp slpi; do
	d=$(dirname "$(grep -lx $p /sys/class/remoteproc/*/name)")
	[ "$(cat $d/state)" = running ] && r PASS "dsp-$p" running || r FAIL "dsp-$p" "$(cat $d/state)"
done
swapon --show=NAME --noheadings | grep -q zram && r PASS zram "$(swapon --show=SIZE,USED --noheadings | xargs)" || r FAIL zram "no zram swap"
r PASS memory "$(free -m | awk '/Mem/ {print $2 " MB total, " $7 " MB available"}')"
[ "$(timedatectl show -p NTPSynchronized --value)" = yes ] && r PASS clock "NTP synchronized, RTC offset saved: $([ -s /var/lib/gts7-rtc-offset ] && echo yes || echo no)" ||
	r WARN clock "not NTP-synchronized (offline?)"
g=$(gts7-local-guard status 2>/dev/null | grep -c "patched files in place")
[ "$g" = 3 ] && r PASS local-builds "camera/sensor/GPU patches in place" || r WARN local-builds "$g of 3 patched builds in place (gts7-local-guard status)"

# --- display and GPU ------------------------------------------------------
mode=$(as_user kscreen-doctor -o 2>/dev/null | sed 's/\x1b\[[0-9;]*m//g' | grep -oE "[0-9]+x[0-9]+@[0-9.]+!?\*" | head -1 | tr -d '!*')
[ "${mode%.*}" = "2800x1752@120" ] && r PASS display "$mode, dpms $(cat /sys/class/drm/card1-DSI-1/dpms)" || r WARN display "mode ${mode:-unknown}"
as_user vulkaninfo --summary 2>/dev/null | grep -q "driverName.*turnip\|Turnip" && r PASS vulkan "$(as_user vulkaninfo --summary 2>/dev/null | grep -m1 deviceName | sed 's/.*= //')" || r FAIL vulkan "no Turnip device"
m=$(dmesg_mark)
s=$(as_user timeout 90 glmark2-es2-wayland --off-screen -b build:duration=3 -b texture:duration=3 -b shading:duration=3 2>&1 | awk '/glmark2 Score/ {print $NF}')
if [ -n "$s" ] && ! dmesg_new $m | grep -qiE "gpu fault|hang|recover|iommu.*fault"; then
	r PASS gpu "glmark2 off-screen score $s, no GPU faults"
else
	r FAIL gpu "score '${s:-none}', $(dmesg_new $m | grep -iE "gpu fault|hang|recover" | head -1)"
fi

# --- video decode (iris, V4L2 M2M) ---------------------------------------
for c in h264:mp4 hevc:mp4 vp9:webm; do
	codec=${c%%:*} f=/root/vdec/test-1080p-$codec.${c#*:}
	[ -r $f ] || { r WARN "decode-$codec" "no test file"; continue; }
	m=$(dmesg_mark)
	out=$(timeout 120 ffmpeg -hide_banner -nostats -c:v ${codec}_v4l2m2m -i $f -f null - 2>&1)
	fr=$(echo "$out" | grep -oE "frame= *[0-9]+" | tail -1 | grep -oE "[0-9]+")
	sp=$(echo "$out" | grep -oE "speed= *[0-9.]+x" | tail -1 | grep -oE "[0-9.]+x")
	hw=$(timeout 60 ffmpeg -hide_banner -nostats -c:v ${codec}_v4l2m2m -i $f -frames:v 20 -pix_fmt yuv420p -f framemd5 - 2>/dev/null | grep -v "^#" | awk -F, '{print $6}' | md5sum)
	sw=$(timeout 60 ffmpeg -hide_banner -nostats -i $f -frames:v 20 -pix_fmt yuv420p -f framemd5 - 2>/dev/null | grep -v "^#" | awk -F, '{print $6}' | md5sum)
	errs=$(dmesg_new $m | grep -ciE "iris.*(error|fail|timeout)")
	if [ -n "$fr" ] && [ "$fr" -gt 100 ] && [ $errs = 0 ]; then
		[ "$hw" = "$sw" ] && r PASS "decode-$codec" "$fr frames at $sp, first 20 frames bit-exact with software" ||
			r WARN "decode-$codec" "$fr frames at $sp, but frames differ from software decode"
	else
		r FAIL "decode-$codec" "frames ${fr:-0}, iris errors $errs"
	fi
done

# --- audio ----------------------------------------------------------------
grep -q Speakers /proc/asound/cards && r PASS sound-card "$(awk '/Speakers/ {print $1, $2, $3, $4; exit}' /proc/asound/cards)" || r FAIL sound-card "no Speakers card"
if timeout 10 aplay -q -D hw:0,0 -f S16_LE -r 48000 -c 2 -d 1 /dev/zero 2>$T/aplay; then
	r PASS speakers "playback path opens and runs (silent test)"
else
	r FAIL speakers "$(head -1 $T/aplay)"
fi
if timeout 10 arecord -q -D hw:0,2 -f S16_LE -r 48000 -c 2 -d 2 $T/mic.wav 2>$T/arec; then
	rms=$(python3 -I -c "
import struct, math, sys
d = open(sys.argv[1], 'rb').read()[44:]
s = struct.unpack('<%dh' % (len(d) // 2), d[:len(d) // 2 * 2])[9600:]
print(int(math.sqrt(sum(x * x for x in s) / max(len(s), 1))))" $T/mic.wav)
	[ "$rms" -gt 20 ] && r PASS microphones "recording, level rms $rms" || r WARN microphones "recording silent (rms $rms)"
else
	r FAIL microphones "$(head -1 $T/arec)"
fi

# --- cameras --------------------------------------------------------------
ncam=$(cam -l 2>/dev/null | grep -cE "^[0-9]+:")
[ "$ncam" -ge 3 ] && r PASS cameras "$ncam cameras found" || r FAIL cameras "only $ncam cameras"
for i in $(seq 1 $ncam); do
	name=$(cam -l 2>/dev/null | sed -n "s/^$i: //p" | cut -c1-40)
	got=$(LIBCAMERA_LOG_LEVELS=*:ERROR timeout 40 cam --camera=$i --capture=15 \
		--stream=role=viewfinder,width=1280,height=720 2>&1 | grep -c "seq:")
	[ "$got" -ge 10 ] && r PASS "camera-$i" "$got frames: $name" || r FAIL "camera-$i" "$got frames: $name"
done

# --- sensors --------------------------------------------------------------
timeout 6 monitor-sensor --accel --light > $T/sensors 2>&1
grep -q "Accelerometer orientation changed\|=== Has accelerometer" $T/sensors &&
	r PASS accelerometer "$(grep -m1 -oE "orientation changed: [a-z-]+|Has accelerometer \(orientation: [a-z-]+\)" $T/sensors)" ||
	r FAIL accelerometer "$(head -2 $T/sensors | tr '\n' ' ')"
grep -qE "Light changed|Has ambient light" $T/sensors &&
	r PASS light-sensor "$(grep -oE "Light changed: [0-9.]+ \(lux\)|value: [0-9.]+, unit: lux" $T/sensors | tail -1)" ||
	r WARN light-sensor "no light reading in 6 s"

# --- input devices --------------------------------------------------------
for d in "FTS1BA90A Touchscreen" "pm8941_pwrkey" "gpio-keys" "Book Cover"; do
	grep -qs "$d" /sys/class/input/event*/device/name && r PASS "input" "$d present" || r FAIL "input" "$d missing"
done
grep -qs "Wacom Pen" /sys/class/input/event*/device/name && r PASS input "S Pen digitizer present" || r WARN input "S Pen digitizer not found"
if [ -r /sys/bus/i2c/devices/9-002a/activity ]; then
	grep -qs "Book Cover Keyboard" /sys/class/input/event*/device/name &&
		r PASS keyboard-cover "attached, activity counter $(cat /sys/bus/i2c/devices/9-002a/activity)" ||
		r WARN keyboard-cover "driver loaded, cover not attached"
else
	r FAIL keyboard-cover "driver not loaded"
fi

# --- network --------------------------------------------------------------
if [ "$(cat /sys/class/net/wlp1s0/operstate 2>/dev/null)" = up ]; then
	sig=$(iw dev wlp1s0 link | awk '/signal/ {print $2 " dBm"} /tx bitrate/ {print $3 " MBit/s"}' | tr '\n' ' ')
	h=$(curl -s -o /dev/null -m 15 -w "%{http_code} %{time_total}s" https://archlinux.org/)
	[ "${h%% *}" = 200 ] && r PASS wifi "connected, $sig, HTTPS ok ($h)" || r WARN wifi "connected, $sig, HTTPS: $h"
else
	r WARN wifi "not connected (no known network in range?)"
fi
bluetoothctl show 2>/dev/null | grep -q "Powered: yes" && {
	nb=$(timeout 12 bluetoothctl --timeout 10 scan le 2>/dev/null | grep -c "NEW.*Device")
	[ "$nb" -gt 0 ] && r PASS bluetooth "powered, LE scan: $nb devices" || r WARN bluetooth "powered, LE scan found nothing"
} || r FAIL bluetooth "not powered"

# --- storage --------------------------------------------------------------
m=$(dmesg_mark)
wr=$(fio --name=w --filename=/var/tmp/gts7-fio --size=512M --rw=write --bs=1M --direct=1 --end_fsync=1 --output-format=terse 2>/dev/null | awk -F';' '{printf "%d", $48/1024}')
rd=$(fio --name=r --filename=/var/tmp/gts7-fio --size=512M --rw=read --bs=1M --direct=1 --output-format=terse 2>/dev/null | awk -F';' '{printf "%d", $7/1024}')
rr=$(fio --name=rr --filename=/var/tmp/gts7-fio --size=512M --rw=randread --bs=4k --direct=1 --runtime=5 --time_based --output-format=terse 2>/dev/null | awk -F';' '{printf "%d", $8}')
rm -f /var/tmp/gts7-fio
ue=$(dmesg_new $m | grep -ciE "ufshcd.*(error|timeout|abort|reset)")
[ "${wr:-0}" -gt 100 ] && [ "${rd:-0}" -gt 200 ] && [ $ue = 0 ] &&
	r PASS storage "write $wr MB/s, read $rd MB/s, 4k random read $rr IOPS, no UFS errors" ||
	r WARN storage "write ${wr:-?} MB/s, read ${rd:-?} MB/s, 4k ${rr:-?} IOPS, UFS errors $ue"
df -h / | awk 'NR==2 {print $4 " free of " $2}' | { read f; r PASS disk-space "$f"; }

# --- power ----------------------------------------------------------------
B=/sys/class/power_supply/battery
r PASS battery "$(cat $B/capacity)%, $(cat $B/status), limit $(cat $B/charge_control_start_threshold)-$(cat $B/charge_control_end_threshold)%, health $(cat $B/health 2>/dev/null)"
t=$(cat /sys/class/thermal/thermal_zone*/temp | sort -n | tail -1)
[ $t -lt 70000 ] && r PASS thermal "hottest zone $((t / 1000)) C" || r WARN thermal "hottest zone $((t / 1000)) C"
on=$(cat /sys/devices/system/cpu/online)
[ "$on" = 0-7 ] && r PASS cpus "8 cores online, governor $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor)" || r WARN cpus "online: $on"

if [ -n "$LONG" ]; then
	m=$(dmesg_mark)
	st=$(stress-ng --cpu 8 --vm 2 --vm-bytes 1G --verify --timeout 30 --metrics-brief 2>&1 |
		grep -iE "fail|error" | grep -vcE "failed: 0$")
	t=$(cat /sys/class/thermal/thermal_zone*/temp | sort -n | tail -1)
	[ $st = 0 ] && ! dmesg_new $m | grep -qiE "rcu.*stall|soft lockup|BUG|Oops" &&
		r PASS stress "30 s CPU + memory verify, no errors, $((t / 1000)) C after" ||
		r FAIL stress "$st stress-ng errors, $(dmesg_new $m | grep -iE "stall|lockup|BUG|Oops" | head -1)"
	m=$(dmesg_mark)
	as_user kscreen-doctor --dpms off > /dev/null 2>&1; sleep 2
	as_user kscreen-doctor --dpms on > /dev/null 2>&1; sleep 2
	[ "$(cat /sys/class/drm/card1-DSI-1/dpms)" = On ] && ! dmesg_new $m | grep -qiE "dsi.*(err|timeout)|underrun" &&
		r PASS dpms-cycle "screen off and on again, no DSI errors" || r FAIL dpms-cycle "$(cat /sys/class/drm/card1-DSI-1/dpms), $(dmesg_new $m | grep -iE "dsi|underrun" | head -1)"
fi

echo "=== $pass passed, $warn warnings, $fail failed" | tee -a $L
