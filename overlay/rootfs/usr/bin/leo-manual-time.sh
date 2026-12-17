#!/bin/sh
# Local date/time entry without network. Cancel leaves clock untouched.
set -u
cur="$(date '+%Y-%m-%d %H:%M')"
prompt="Data e hora (AAAA-MM-DD HH:MM)"
case "${LANG:-}" in pt*) ;; *) prompt="Date and time (YYYY-MM-DD HH:MM)" ;; esac
value="$(printf '%s\n' "$cur" | dmenu -t -p "$prompt" 2>/dev/null)" || exit 0
[ -n "$value" ] || exit 0
if /usr/bin/bananarchy-time-sync.sh set-manual "$value"; then
  notify-send "Data e hora" "$(date '+%d/%m/%Y %H:%M')" 2>/dev/null || true
else
  notify-send "Data e hora" "Data/hora inválida. Use AAAA-MM-DD HH:MM." 2>/dev/null || true
  exit 1
fi
