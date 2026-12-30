#!/bin/sh
set -eu
PATH=/usr/sbin:/usr/bin:/sbin:/bin
base=/sys/devices/system/cpu/cpufreq
case "${1:-}" in
  list)
    echo auto
    for value in $(cat "$base/policy0/scaling_available_governors"); do
      echo "$value"
    done ;;
  set)
    [ "$#" = 2 ] && [ "$(id -u)" = 0 ] || exit 1
    target=$2
    case "$target" in
      auto) target=schedutil ;;
      ''|*[!a-zA-Z0-9_-]*) exit 2 ;;
    esac
    for policy in "$base"/policy*; do
      grep -Fqw -- "$target" "$policy/scaling_available_governors" || exit 2
    done
    for policy in "$base"/policy*; do
      printf '%s\n' "$target" > "$policy/scaling_governor"
    done ;;
  *) exit 2 ;;
esac
