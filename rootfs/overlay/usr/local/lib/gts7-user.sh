# Galaxy Tab S7+: who is the desktop user? Sourced by the gts7-* scripts that
# talk to the desktop session (notifications, Wayland clients, logout).
#
#   gts7_user      prints the user name: $GTS7_USER, else GTS7_USER from
#                  /etc/gts7.conf, else the owner of the active session on
#                  seat0, else the first user (uid >= 1000) with a session
#                  bus, else "alarm"
#   gts7_as_user <cmd...>   runs cmd as that user inside the session
#                  (XDG_RUNTIME_DIR, D-Bus session bus, WAYLAND_DISPLAY)

gts7_user() {
	local u=${GTS7_USER:-} s='' b uid
	[ -z "$u" ] && [ -r /etc/gts7.conf ] &&
		u=$(. /etc/gts7.conf >/dev/null 2>&1; echo "${GTS7_USER:-}")
	if [ -z "$u" ]; then
		s=$(loginctl show-seat seat0 -p ActiveSession --value 2>/dev/null)
		[ -n "$s" ] && u=$(loginctl show-session "$s" -p Name --value 2>/dev/null)
	fi
	if [ -z "$u" ]; then
		for b in /run/user/[0-9]*/bus; do
			[ -S "$b" ] || continue
			uid=${b#/run/user/}
			uid=${uid%/bus}
			[ "$uid" -ge 1000 ] && u=$(id -nu "$uid" 2>/dev/null) && break
		done
	fi
	echo "${u:-alarm}"
}

gts7_as_user() {
	local u uid
	u=$(gts7_user)
	uid=$(id -u "$u" 2>/dev/null) || return 1
	runuser -u "$u" -- env XDG_RUNTIME_DIR=/run/user/$uid WAYLAND_DISPLAY=wayland-1 \
		DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$uid/bus "$@"
}
