#!/bin/sh
# Config -> NTP server -> Custom server prompt.
# Prompts for an NTP hostname or IPv4 address via dmenu and applies it.
set -u

[ -r /usr/share/sxmo/bananarchy-i18n.sh ] && . /usr/share/sxmo/bananarchy-i18n.sh || { ba_tr() { printf '%s\n' "$1"; }; ba_tr_n() { [ "${3:-1}" = "1" ] && printf '%s\n' "$1" || printf '%s\n' "$2"; }; }

TIME_SYNC="${BANANARCHY_TIME_SYNC:-/usr/bin/bananarchy-time-sync.sh}"
cur="$("$TIME_SYNC" get-server 2>/dev/null || echo default)"
prompt="$(printf "$(ba_tr "NTP server (%s)")" "$cur")"

choice="$(printf '%s\n%s\n%s\n' "$cur" "pool.ntp.org" "time.cloudflare.com" | \
  dmenu -t -p "$prompt" 2>/dev/null || true)"
choice="$(printf '%s' "$choice" | tr -d '\r\n' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')"
[ -n "$choice" ] || exit 0

res="$("$TIME_SYNC" set-server "$choice" 2>&1)"
rc=$?
if [ -z "$res" ]; then
  if [ "$rc" -eq 0 ]; then
    res="$(printf "$(ba_tr "NTP server updated: %s")" "$choice")"
  else
    res="$(printf "$(ba_tr "Invalid NTP server: %s")" "$choice")"
  fi
fi

if command -v notify-send >/dev/null 2>&1; then
  urg=normal
  [ "$rc" -ne 0 ] && urg=critical
  notify-send --urgency="$urg" --expire-time=6000 "$(ba_tr "NTP server")" "$res" >/dev/null 2>&1 || true
else
  sxmo_notify_user.sh "$(printf "$(ba_tr "NTP server: %s")" "$res")" >/dev/null 2>&1 || true
fi
exit "$rc"
