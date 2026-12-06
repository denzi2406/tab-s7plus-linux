#!/bin/sh
# Tab S7+: normal standby (systemd suspend, dark-wake hooks) for $1 s
# (default 300) from the PC, then a full wake: counts the wakes and AOSS sleeps
# meanwhile. The USB gadget is detached for the test (an active USB link keeps
# dwc3 from suspending); dark wakes go back to sleep as usual, and the first
# one after $1 s (at the latest the RTC alarm) is turned into a normal wake.
#
#   systemd-run --unit=gts7-sbcheck [-E SAMPLE=1] gts7-sbcheck [s]
#
# Log: /var/log/gts7-standby/sbcheck.log
. /usr/local/lib/gts7-wakeirqs.sh
S=${1:-300}
G=/sys/kernel/config/usb_gadget/g1
L=/var/log/gts7-standby/sbcheck.log; mkdir -p ${L%/*}

aosd() { awk '/^Count/ { print $2 }' /sys/kernel/debug/qcom_stats/aosd; }
state() {
	echo "suspends $(cat /sys/power/suspend_stats/success) fail $(cat /sys/power/suspend_stats/fail)" \
	     "aosd $(aosd) wake# $(irq_total $WLAN_WAKE_IRQ) charge $(cat /sys/class/power_supply/battery/charge_counter 2>/dev/null)"
}

udc=$(cat $G/UDC 2>/dev/null)
dl=$(wc -l < /run/gts7-darkwake.log 2>/dev/null || echo 0)
end=$(( $(date +%s) + S ))
echo "$(date +%T) === sbcheck ${S} s: $(state), wakeup $(cat $WLAN_PCI/power/wakeup)" >> $L
[ -n "$udc" ] && echo "" > $G/UDC
echo 0 > /sys/class/rtc/rtc0/wakealarm
echo +$S > /sys/class/rtc/rtc0/wakealarm
systemctl suspend -i

# this runs in every dark wake (the system is frozen in between)
# SAMPLE=1: log the panel state every second while awake
dpms=$(echo /sys/class/drm/card*-DSI-1/dpms)
while [ "$(date +%s)" -lt "$end" ]; do
	[ -n "$SAMPLE" ] && echo "$(date +%T) dpms $(cat $dpms) bl_power $(cat $BL) dark $(cat $PANEL_DARK 2>/dev/null)" >> $L
	sleep 1
done
for i in $(seq 1 60); do
	[ -e $WAKE_STATE.dark ] && break
	grep -q "normal wake" /run/gts7-darkwake.log 2>/dev/null &&
		[ "$(wc -l < /run/gts7-darkwake.log)" -gt "$dl" ] && break
	sleep 1
done
if [ -e $WAKE_STATE.dark ]; then
	wake_up
	echo "$(date +%T) sbcheck: woken up" >> /run/gts7-darkwake.log
fi
[ -n "$udc" ] && echo "$udc" > $G/UDC
echo "$(date +%T) === sbcheck end: $(state)" >> $L
tail -n +$((dl + 1)) /run/gts7-darkwake.log | sed 's/^/    /' >> $L
