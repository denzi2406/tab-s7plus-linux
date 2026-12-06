# Galaxy Tab S7+: interrupt counters that tell why the system woke up.
WAKE_STATE=/run/gts7-darkwake
WLAN_DEV=wlp1s0
# wake IRQs of the Wi-Fi chip: PCIe WAKE# (gpio81), and its wake MSI while
# the ADSP has the link (PCIe DRV, ath11k "wlan_wake")
WLAN_WAKE_IRQ=0000:01:00.0:wakeup
WLAN_WAKE_MSI=wlan_wake

irq_total() {	# irq_total <name>: interrupt count over all CPUs
	awk -v n="$1" '$NF == n { s = 0; for (i = 2; i <= 9; i++) s += $i; print s; f = 1; exit }
		END { if (!f) print 0 }' /proc/interrupts
}

# Keyboard cover: its IRQs also fire for keys pressed through the closed
# cover, hall reports, MCU noise and a dropping connect line, so the driver
# counts the user activity among them (keys, touches, cover opened or
# attached; kernel #60). Older drivers: the IRQs.
POGO=/sys/bus/i2c/devices/9-002a

cover_count() {
	cat $POGO/activity 2>/dev/null ||
		echo $(( $(irq_total pogo-kbd) + $(irq_total pogo-kbd-conn) ))
}

# rtc alarm, power key, volume down (resin), volume up, MAX77705 (charger/USB),
# Wi-Fi (WAKE# + wake MSI), keyboard cover
wake_snapshot() {
	echo "$(irq_total pm8xxx_rtc_alarm) $(irq_total pm8941_pwrkey)" \
	     "$(irq_total pm8941_resin) $(irq_total Up) $(irq_total max77705-irq)" \
	     "$(( $(irq_total $WLAN_WAKE_IRQ) + $(irq_total $WLAN_WAKE_MSI) ))" \
	     "$(cover_count)"
}

wake_irq() {	# name of the IRQ that woke the system from the last suspend
	local n
	n=$(cat /sys/power/pm_wakeup_irq 2>/dev/null) || return 0
	awk -v n="$n:" '$1 == n { print $NF }' /proc/interrupts
}

# Keep Wi-Fi associated through suspend and let the chip wake the system on
# a unicast frame for us (ARP/NS are answered by the firmware), a magic
# packet, losing the AP or a failed group rekey. Without WoWLAN mac80211
# disconnects on suspend and the tablet is unreachable.
wowlan_arm() {
	local phy mac
	phy=$(cat /sys/class/net/$WLAN_DEV/phy80211/name 2>/dev/null) || return 0
	if [ "$(cat /sys/class/net/$WLAN_DEV/operstate)" != up ]; then
		iw phy "$phy" wowlan disable 2>/dev/null
		return 0
	fi
	mac=$(cat /sys/class/net/$WLAN_DEV/address)
	iw phy "$phy" wowlan enable magic-packet disconnect gtk-rekey-failure \
		patterns "$mac"
}

# Wi-Fi in standby: only with /etc/gts7-wowlan (needs kernel #59 with the
# wake MSI); without WoWLAN ath11k is unloaded for the suspend (wifi_unload)
# and NetworkManager reconnects after the wake.
# The link stays up through the suspend and goes to the ADSP (PCIe DRV), as
# on stock: ath11k keeps the chip in D0 with MHI left in M2 ("fast suspend"),
# tells the firmware (WoW DRV flag), and the firmware wakes the system with
# its wake MSI (2026-11-28). The parameters are reset whenever ath11k reloads.
wowlan_drv() {	# wowlan_drv Y|N
	echo $1 > /sys/module/pcie_qcom/parameters/drv
	[ -d /sys/module/ath11k_pci ] || return 0
	echo $1 > /sys/module/ath11k_pci/parameters/wow_d0
	echo $1 > /sys/module/ath11k_pci/parameters/wow_fast
	echo $1 > /sys/module/ath11k/parameters/wow_drv
}

# The PCI core makes the Wi-Fi chip a wakeup device at boot because the DT
# gives it a WAKE# GPIO (pci_configure_wake_irq), and so does arming WoWLAN
# (ath11k set_wakeup). With ath11k unloaded for the suspend the chip holds
# WAKE# asserted, so it would wake the system every few seconds (2026-11-28).
WLAN_PCI=/sys/bus/pci/devices/0000:01:00.0

wowlan_setup() {
	if [ -e /etc/gts7-wowlan ] &&
	   [ "$(cat /sys/class/net/$WLAN_DEV/operstate 2>/dev/null)" = up ]; then
		wowlan_drv Y
		wowlan_arm
	else
		# no WoWLAN, or no network to stay on: Wi-Fi goes off for the
		# suspend as without WoWLAN (wifi_unload), so AOSS sleep works
		wowlan_drv N
		iw phy "$(cat /sys/class/net/$WLAN_DEV/phy80211/name 2>/dev/null || echo phy0)" \
			wowlan disable 2>/dev/null
		echo disabled > $WLAN_PCI/power/wakeup 2>/dev/null
	fi
	return 0
}

# NetworkManager takes a Wake-on-WLAN device down after every resume to
# re-check it (1.58, do_sleep_wake()), dropping the association WoWLAN kept.
# It reads the WoWLAN state from the kernel when it handles the wake, after
# the system-sleep hooks: disarm WoWLAN in the post hook and arm it again a
# few seconds later, before the next suspend (where NetworkManager needs to
# see it armed, or it disconnects).
wowlan_hide() {
	[ -e /etc/gts7-wowlan ] || return 0
	iw phy "$(cat /sys/class/net/$WLAN_DEV/phy80211/name 2>/dev/null || echo phy0)" \
		wowlan disable 2>/dev/null
	systemd-run --no-block --quiet --on-active=1 \
		--unit="gts7-wowlan-arm-$(date +%s)" \
		sh -c '. /usr/local/lib/gts7-wakeirqs.sh; wowlan_rearm'
}

wowlan_armed() {
	iw phy "$(cat /sys/class/net/$WLAN_DEV/phy80211/name 2>/dev/null || echo phy0)" \
		wowlan show 2>/dev/null | grep -q 'WoWLAN is enabled'
}

# Arm WoWLAN again once NetworkManager has handled the wake (its state leaves
# "asleep" ~0.2 s after the resume). A dark wake re-suspends after 2-3 s, so a
# fixed delay is not enough: gts7-resuspend calls this right before every
# re-suspend too, or NetworkManager would disconnect Wi-Fi for the rest of
# the standby (2026-12-01).
wowlan_rearm() {
	local i=0
	[ -e /etc/gts7-wowlan ] || return 0
	while [ $i -lt 20 ] && [ "$(nmcli -g STATE general 2>/dev/null)" = asleep ]; do
		sleep 0.25
		i=$((i + 1))
	done
	wowlan_setup
}

wifi_ps() {	# wifi_ps on|off: 802.11 power save (on only while suspended)
	iw dev $WLAN_DEV set power_save "$1" 2>/dev/null
}

# Without WoWLAN ath11k is unbound right before every suspend: the SoC only
# reaches AOSS sleep (XO off, CX collapse, DDR self refresh) when the chip was
# reset by the unbind just before. After any resume - driver loaded or not -
# it does not until the next unbind (tablet-tests/standby/README.md).
WIFI_OFF=/run/gts7-wifi-unloaded

wifi_unload() {
	# WoWLAN armed (connected): ath11k stays, the chip keeps the link
	[ -e /etc/gts7-wowlan ] && wowlan_armed && return 0
	if ! lsmod | grep -q '^ath11k_pci '; then
		[ -e $WIFI_OFF ] || return 0
		# dark wake: the chip came back up without a driver, so let
		# ath11k boot it and reset it once more
		modprobe ath11k_pci
		for i in $(seq 1 50); do
			[ -e /sys/class/net/$WLAN_DEV ] && break
			sleep 0.2
		done
	fi
	modprobe -r ath11k_pci && touch $WIFI_OFF
}

wifi_reload() {
	[ -e $WIFI_OFF ] || return 0
	modprobe ath11k_pci && rm -f $WIFI_OFF
}

# Touch controller and Wacom digitizer: up to kernel #50 their drivers keep
# them powered and scanning through suspend (~6 mA of the standby draw).
# Unbinding switches the supplies off; neither is a wake source (no
# tap-to-wake, no pen detect). From #51 the drivers power off by themselves
# (driver/device/symbol of that kernel's resume work).
INPUT_DEVS="fts5cu56a/5-0049/fts5_resume_work samsung-wacom-epen/17-0056/epen_resume_work"
INPUT_OFF=/run/gts7-input-unbound

input_off() {
	local d
	for d in $INPUT_DEVS; do
		grep -qw "${d##*/}" /proc/kallsyms && continue
		d=${d%/*}
		[ -e /sys/bus/i2c/drivers/$d ] || continue
		echo ${d#*/} > /sys/bus/i2c/drivers/${d%/*}/unbind &&
			echo $d >> $INPUT_OFF
	done
	return 0
}

input_on() {
	local d
	[ -e $INPUT_OFF ] || return 0
	for d in $(cat $INPUT_OFF); do
		echo ${d#*/} > /sys/bus/i2c/drivers/${d%/*}/bind
	done
	rm -f $INPUT_OFF
}

# Sensor DSP (SLPI): with hexagonrpcd attached to its sensors process, the
# SLPI faults in "frpc_dsp" whenever the SoC reaches AOSS sleep (the DSP
# writes a reverse-RPC request into the listener's buffer in AP memory, which
# is not reachable then; 2026-11-28). hexagonrpcd is only needed while the
# sensors process starts (registry files), the sensors keep working without
# it: stop it for the suspend, start it again on a normal wake.
SENSORS_OFF=/run/gts7-sensors-rpcd-stopped

sensors_off() {
	systemctl -q is-active hexagonrpcd-sdsp.service || return 0
	systemctl stop hexagonrpcd-sdsp.service && touch $SENSORS_OFF
}

sensors_on() {
	[ -e $SENSORS_OFF ] || return 0
	rm -f $SENSORS_OFF
	systemctl --no-block start hexagonrpcd-sdsp.service
}

# Bluetooth is blocked across suspend: with it running, the Bluetooth suspend
# notifier waits ~20 s on HCI command timeouts before the system even starts
# to suspend. It comes back on a wake by the user only (loading its firmware
# takes 1.5 s, for nothing in a dark wake).
BT_OFF=/run/gts7-bt-was-on

bt_off() {
	rfkill list bluetooth 2>/dev/null | grep -q 'Soft blocked: yes' ||
		{ touch $BT_OFF; rfkill block bluetooth; }
}

bt_on() {
	[ -e $BT_OFF ] && { rm -f $BT_OFF; rfkill unblock bluetooth; }
	return 0
}

# Sound: a PCM still open when the system suspends keeps the LPASS audio
# block powered, so the SoC never reaches AOSS sleep: the DSP links are
# ignore_suspend (sound/soc/qcom/common.c), so the stream keeps running in
# the DSP and the codec macros keep their clock votes (2026-11-29: 0 of 6
# suspends with the mic or speaker device open, 8 of 8 with both closed).
# PipeWire closes a device only 5 s after its last stream ends, so close the
# idle ones right before the suspend (gts7-audio-idle.service, before
# sleep.target: systemd-sleep freezes user.slice before the system-sleep
# hooks run). Not sticky: the next stream opens the device again.
# setpriv, not runuser: runuser opens a logind session while logind is
# preparing the suspend, and both runs that hit the unit's 10 s timeout were
# stuck around that session's setup or teardown (2026-12-03). The outer
# timeout stays below TimeoutStartSec.
audio_idle() {
	local uid
	for uid in $(ls /run/user 2>/dev/null); do
		[ -S /run/user/$uid/pulse/native ] || continue
		timeout -k 1 6 setpriv --reuid=$uid --regid=$(id -g $uid) --init-groups \
			env HOME="$(getent passwd $uid | cut -d: -f6)" \
			XDG_RUNTIME_DIR=/run/user/$uid sh -c '
			for s in $(timeout 2 pactl list short sinks | cut -f2); do
				timeout 2 pactl suspend-sink "$s" 1
			done
			for s in $(timeout 2 pactl list short sources | cut -f2 | grep -v "\.monitor$"); do
				timeout 2 pactl suspend-source "$s" 1
			done' 2>/dev/null
	done
	return 0
}

# Screen during a dark wake: KWin turns its outputs on whenever logind
# reports a wake and the resume restores a display that was on, so the panel
# module holds the panel black ("dark", kernel #60) from the suspend until the
# user wakes the tablet. Older panel modules: backlight off, which only lasts
# until KWin turns the display on.
PANEL_DARK=/sys/module/panel_samsung_amsa24vu01/parameters/dark
BL=/sys/class/backlight/ae94000.dsi.0/bl_power

panel_dark() {	# panel_dark Y|N
	if [ -e $PANEL_DARK ]; then
		echo $1 > $PANEL_DARK
	elif [ $1 = Y ]; then
		echo 4 > $BL
	else
		echo 0 > $BL
	fi
}

# user_activity <snapshot> <snapshot>: a key, a charger/USB event or user
# activity on the keyboard cover in between (older cover drivers: any of its
# IRQs, with the cover open now)
user_activity() {
	set -- $1 $2
	[ $# -eq 14 ] || return 0
	if [ "$2" != "$9" ] || [ "$3" != "${10}" ] || [ "$4" != "${11}" ] ||
	   [ "$5" != "${12}" ]; then
		return 0
	fi
	[ "$7" = "${14}" ] && return 1
	[ -e $POGO/activity ] || [ "$(/usr/local/bin/gts7-cover)" = open ]
}

# The user woke the tablet (normal wake, or user activity in a dark wake):
# screen first, then the rest of what the suspend switched off.
wake_up() {
	panel_dark N
	rm -f $WAKE_STATE.dark
	wifi_reload
	input_on
	sensors_on
	bt_on
}
