#!/bin/sh
# Foreground CPU governor for LEO. Preserve stock thermal/clock limits.
set -eu
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH
CONF=/etc/bananarchy/cpu-governor
BASE=/sys/devices/system/cpu/cpufreq
valid_name() {
  case "$1" in ''|*[!a-z0-9_-]*) return 1;; esac
  [ "${#1}" -le 40 ]
}
available() {
  valid_name "$1" || return 1
  found=0
  for p in "$BASE"/policy*; do
    [ -r "$p/scaling_available_governors" ] || continue
    found=1
    grep -qw -- "$1" "$p/scaling_available_governors" || return 1
  done
  [ "$found" = 1 ]
}
chosen() {
  v=auto
  [ ! -r "$CONF" ] || read -r v < "$CONF" || v=auto
  if [ "$v" = auto ] || ! available "$v"; then printf '%s\n' auto
  else printf '%s\n' "$v"; fi
}
apply() {
  target="$1"
  [ "$target" != auto ] || target=schedutil
  available "$target" || return 1
  for p in "$BASE"/policy*; do
    [ -e "$p/scaling_governor" ] || continue
    printf '%s\n' "$target" > "$p/scaling_governor" || return 1
  done
}
case "${1:-}" in
  list)
    printf '%s\n' auto
    for p in "$BASE"/policy*; do
      [ -r "$p/scaling_available_governors" ] || continue
      for v in $(cat "$p/scaling_available_governors"); do
        available "$v" && printf '%s\n' "$v"
      done
      break
    done
    ;;
  get) chosen ;;
  debounce|threshold)
    [ "$(id -u)" = 0 ] && [ "$#" = 2 ] || exit 1
    case "$1:$2" in
      debounce:45|debounce:55|debounce:80|debounce:120|debounce:160)
        printf 'KEY_DEBOUNCE_MS=%s\n' "$2" > /etc/bananarchy/key-debounce.conf ;;
      threshold:5|threshold:10|threshold:15|threshold:20|threshold:25|threshold:30)
        printf '%s\n' "$2" > /etc/bananarchy/saver-threshold ;;
      *) exit 2 ;;
    esac
    ;;
  saver)
    [ "$(id -u)" = 0 ] || exit 1
    case "${2:-}" in
      on) apply powersave && touch /run/leo-saver ;;
      off) if [ -e /run/leo-saver ]; then apply "$(chosen)" && rm -f /run/leo-saver; fi ;;
      *) exit 2 ;;
    esac
    ;;
  foreground)
    if [ -f /run/leo-saver ]; then echo powersave; exit 0; fi
    v="$(chosen)"
    [ "$v" != auto ] || v=schedutil
    printf '%s\n' "$v"
    ;;
  set)
    [ "$(id -u)" = 0 ] && [ "$#" = 2 ] || exit 1
    v="$2"
    [ "$v" = auto ] || available "$v" || exit 2
    previous="$(chosen)"
    if ! apply "$v"; then apply "$previous" || true; exit 1; fi
    mkdir -p /etc/bananarchy
    tmp="$(mktemp /etc/bananarchy/.cpu-governor.XXXXXX)"
    trap 'rm -f "$tmp"' EXIT
    if ! { printf '%s\n' "$v" > "$tmp" && chmod 0644 "$tmp" && mv -f "$tmp" "$CONF"; }; then
      apply "$previous" || true
      exit 1
    fi
    ;;
  *) exit 2 ;;
esac
