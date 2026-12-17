#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

export PATH="/sbin:/usr/sbin:$PATH"

# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh

usage() {
  printf "usage: %s [reboot|bootloader|loader|fastboot|edl|poweroff|logout|togglewm]\n" "$(basename "$0")"
}

run_polkit_login1() {
  method="$1"
  # Let the session's own polkit agent handle authorization. Never feed a
  # hardcoded password: the doas/sudo rules above cover unattended power
  # actions, and a real agent prompt is used when interactive auth is needed.
  busctl call \
    --allow-interactive-authorization=true \
    org.freedesktop.login1 \
    /org/freedesktop/login1 \
    org.freedesktop.login1.Manager \
    "$method" \
    b true >/dev/null 2>&1
}

run_priv_power() {
  action="$1"
  method="PowerOff"
  [ "$action" = "reboot" ] && method="Reboot"
  if { [ -u /usr/bin/doas ] && /usr/bin/doas "/sbin/$action" 2>/dev/null; } || \
     { [ -u /usr/bin/doas ] && /usr/bin/doas "$action" 2>/dev/null; } || \
     { [ -u /usr/bin/doas ] && /usr/bin/doas /bin/busybox "$action" 2>/dev/null; } || \
     { [ -u /usr/bin/sudo ] && /usr/bin/sudo -n "/sbin/$action" 2>/dev/null; } || \
     dbus-send --system --print-reply --dest=org.freedesktop.login1 /org/freedesktop/login1 "org.freedesktop.login1.Manager.$method" boolean:false >/dev/null 2>&1 || \
     loginctl "$action" 2>/dev/null || \
     run_polkit_login1 "$method"; then
    return 0
  fi
  return 1
}

set_kernel_reboot_mode() {
  rmode="$1"
  param_path="/sys/module/leds_msm8905_torch/parameters/next_reboot_mode"
  if [ -e "$param_path" ]; then
    printf "%s\n" "$rmode" > "$param_path" 2>/dev/null || \
      printf "%s\n" "$rmode" | /usr/bin/doas /usr/bin/tee "$param_path" >/dev/null 2>&1 || \
      printf "%s\n" "$rmode" | /usr/bin/doas tee "$param_path" >/dev/null 2>&1 || true
  fi
}

force_reboot_cmd() {
  rmode="$1"
  /usr/bin/doas python3 -c "
import ctypes, os
os.sync()
libc = ctypes.CDLL(None)
libc.syscall(88, 0xfee1dead, 672274793, 0xa1b2c3d4, b'$rmode')
" >/dev/null 2>&1 || /usr/bin/doas /sbin/reboot -f >/dev/null 2>&1 || true
}

case "$1" in
  reboot)
    sync
    set_kernel_reboot_mode ""
    sxmo_hook_power.sh reboot || true
    (sleep 4; [ -u /usr/bin/doas ] && /usr/bin/doas /sbin/reboot -f >/dev/null 2>&1 || [ -u /usr/bin/sudo ] && /usr/bin/sudo -n /sbin/reboot -f >/dev/null 2>&1) &
    if ! run_priv_power reboot; then
      brightnessctl -d backlight set 180 >/dev/null 2>&1 || true
      brightnessctl -d white:kbd_backlight set 255 >/dev/null 2>&1 || true
      sxmo_notify_user.sh "Reboot failed: permission denied"
      exit 1
    fi
    sxmo_jobs.sh stop all >/dev/null 2>&1 || true
    ;;
  bootloader|loader|fastboot)
    sync
    set_kernel_reboot_mode "bootloader"
    sxmo_hook_power.sh reboot || true
    (sleep 4; force_reboot_cmd "bootloader") &
    if ! run_priv_power reboot; then
      force_reboot_cmd "bootloader"
    fi
    sxmo_jobs.sh stop all >/dev/null 2>&1 || true
    ;;
  edl)
    sync
    set_kernel_reboot_mode "edl"
    sxmo_hook_power.sh reboot || true
    (sleep 4; force_reboot_cmd "edl") &
    if ! run_priv_power reboot; then
      force_reboot_cmd "edl"
    fi
    sxmo_jobs.sh stop all >/dev/null 2>&1 || true
    ;;
  poweroff)
    sync
    sxmo_hook_power.sh poweroff || true
    (sleep 4; [ -u /usr/bin/doas ] && /usr/bin/doas /sbin/poweroff -f >/dev/null 2>&1 || [ -u /usr/bin/sudo ] && /usr/bin/sudo -n /sbin/poweroff -f >/dev/null 2>&1) &
    if ! run_priv_power poweroff; then
      brightnessctl -d backlight set 180 >/dev/null 2>&1 || true
      brightnessctl -d white:kbd_backlight set 255 >/dev/null 2>&1 || true
      sxmo_notify_user.sh "Poweroff failed: permission denied"
      exit 1
    fi
    sxmo_jobs.sh stop all >/dev/null 2>&1 || true
    ;;
  logout)
    sxmo_hook_logout.sh || true
    case "${SXMO_WM:-dwm}" in
      "i3") i3-msg exit ;;
      "sway") swaymsg exit ;;
      "river") riverctl exit ;;
      "dwm") killall -q dwm ;;
    esac
    ;;
  togglewm) sxmo_togglewm.sh ;;
  *)
    usage
    exit 1
    ;;
esac
