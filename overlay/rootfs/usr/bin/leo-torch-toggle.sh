#!/bin/sh
# Only operate an exported LED, never poke a guessed GPIO.
set -u
for led in /sys/class/leds/white:torch /sys/class/leds/white:flash; do
  [ -r "$led/brightness" ] && [ -w "$led/brightness" ] && [ -r "$led/max_brightness" ] || continue
  read -r current < "$led/brightness" || exit 1
  read -r maximum < "$led/max_brightness" || exit 1
  case "$current:$maximum" in *[!0-9:]*) exit 1;; esac
  [ "$maximum" -gt 0 ] || exit 1
  if [ "$current" -gt 0 ]; then level=0; else level=$maximum; fi
  printf '%s\n' "$level" > "$led/brightness" || exit 1
  exit 0
done
notify-send "Lanterna" "Driver da lanterna indisponível" 2>/dev/null || true
exit 1
