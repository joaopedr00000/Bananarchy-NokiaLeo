#!/bin/sh
# Local date/time entry without network. Cancel leaves clock untouched.
set -u
day="$(printf '%s\n' "$(date +%d%m%Y)" | dmenu -t -p DDMMAAAA)" || exit 0
clock="$(printf '%s\n' "$(date +%H%M)" | dmenu -t -p HHMM)" || exit 0
case "$day-$clock" in
  [0-9][0-9][0-9][0-9]20[0-9][0-9]-[0-2][0-9][0-5][0-9]) ;;
  *) notify-send "Data e hora" "Digite DDMMAAAA e HHMM"; exit 1 ;;
esac
value="$(printf '%s%s\n' "$day" "$clock" | awk '{print substr($0,5,4) "-" substr($0,3,2) "-" substr($0,1,2) " " substr($0,9,2) ":" substr($0,11,2)}')"
if /usr/bin/bananarchy-time-sync.sh set-manual "$value"; then
  notify-send "Data e hora" "$(date '+%d/%m/%Y %H:%M')" 2>/dev/null || true
else
  notify-send "Data e hora" "Data/hora inválida. Use DDMMAAAA e HHMM." 2>/dev/null || true
  exit 1
fi
