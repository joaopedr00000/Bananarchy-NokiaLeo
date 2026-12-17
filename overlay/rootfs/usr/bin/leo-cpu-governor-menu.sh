#!/bin/sh
set -eu
ctl=/usr/bin/leo-cpu-governor.sh
cur="$(sh "$ctl" get)"
actual="$(cat /sys/devices/system/cpu/cpufreq/policy0/scaling_governor 2>/dev/null || printf '?')"
choice="$(sh "$ctl" list | dmenu -i -p "CPU: $cur ($actual)")" || exit 0
[ -n "$choice" ] || exit 0
case "$choice" in
  performance)
    yes="$(printf 'Não\nSim\n' | dmenu -i -p 'Performance: maior calor e consumo. Confirmar?')" || exit 0
    [ "$yes" = Sim ] || exit 0;;
esac
if doas -n /usr/bin/leo-cpu-governor.sh set "$choice"; then
  notify-send "CPU" "Governor: $choice" 2>/dev/null || true
else
  notify-send "CPU" "Não foi possível aplicar o governor." 2>/dev/null || true
  exit 1
fi
