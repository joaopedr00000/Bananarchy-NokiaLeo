#!/bin/sh
# Enter deep standby when the screen is off (U2).  Disable by creating
# /etc/bananarchy-no-deep-standby.  Enable suspend-to-RAM by creating
# /etc/bananarchy-allow-mem-suspend (only after verifying wake sources).
[ -f /etc/bananarchy-no-deep-standby ] && exit 0
[ -x /usr/bin/bananarchy-suspend.sh ] || exit 0
[ -r /sys/power/state ] || exit 0

# Blockers: an active call, an SSH session, or an active VPN/tether must
# keep the system awake.
incall=0
[ -r /tmp/sxmo_in_call ] && { read -r incall < /tmp/sxmo_in_call 2>/dev/null || incall=0; }
[ "$incall" = "1" ] && exit 0
pgrep -f 'sxmo_modemcall.sh' >/dev/null 2>&1 && exit 0
pgrep -f 'sshd-session' >/dev/null 2>&1 && exit 0
if command -v nmcli >/dev/null 2>&1; then
  nmcli -t con show --active 2>/dev/null | grep -qE ':tun|:wireguard|^Hotspot' && exit 0
fi
# The screen must still be dark.
br=1
[ -r /sys/class/backlight/backlight/brightness ] && \
  { read -r br < /sys/class/backlight/backlight/brightness 2>/dev/null || br=1; }
case "$br" in ''|*[!0-9]*) br=1 ;; esac
[ "$br" -eq 0 ] || exit 0

exec doas -n /usr/bin/bananarchy-suspend.sh
