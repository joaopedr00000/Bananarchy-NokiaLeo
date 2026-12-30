#!/bin/sh
set -eu
ctl=/usr/bin/leo-cpu-governor.sh
actual=$(cat /sys/devices/system/cpu/cpufreq/policy0/scaling_governor)
choice=$("$ctl" list | dmenu -i -p "CPU: $actual") || exit 0
[ -n "$choice" ] || exit 0
if [ "$choice" = performance ]; then
  answer=$(printf 'Não\nSim\n' | dmenu -i -p 'Maior calor e consumo. Confirmar?') || exit 0
  [ "$answer" = Sim ] || exit 0
fi
if doas -n "$ctl" set "$choice"; then
  notify-send CPU "Perfil temporário: $choice"
else
  notify-send CPU "Não foi possível aplicar o perfil."
  exit 1
fi
