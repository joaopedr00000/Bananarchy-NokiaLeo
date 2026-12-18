#!/bin/sh
# configversion: c73f9334f62c4c1addcaf074cbcb91e8
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# Runs upon system start and starts various background services

# include common definitions
# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh

# Create xdg user directories, such as ~/Pictures
[ -d "$HOME/Pictures" ] || ( xdg-user-dirs-update & )

# Ensure fontconfig cache is valid without forcing a full rescan on every boot
if command -v fc-cache > /dev/null && [ -z "$(ls -A /var/cache/fontconfig 2>/dev/null)" ]; then
  ( fc-cache >/dev/null 2>&1 & )
fi

if ! superctl status > /dev/null 2>&1; then
  for _spid in $(pidof superd 2>/dev/null || true); do
    kill -9 "$_spid" > /dev/null 2>&1 || true
  done
  rm -f "$XDG_RUNTIME_DIR/superd.lock" "$XDG_RUNTIME_DIR/superd.sock"
  mkdir -p /tmp/superd_state/superd/logs "$HOME/.local/state/superd/logs" 2>/dev/null || true
  if [ -f /tmp/bananarchy_ext_logging ]; then
    rm -f /tmp/superd.log /tmp/superd_state/superd.log /tmp/superd_state/superd/logs/*.log 2>/dev/null || true
    sxmo_jobs.sh start daemon_manager env XDG_STATE_HOME=/tmp/superd_state superd -l /tmp/superd.log
  else
    rm -f "$HOME/.local/state/superd.log" "$HOME/.local/state/superd.log.old" \
          "$HOME/.local/state/superd/logs"/*.log "$HOME/.local/state/superd/logs"/*.log.old \
          /tmp/superd.log /tmp/superd_state/superd/logs/*.log 2>/dev/null || true
    ln -sf /dev/null /tmp/superd_state/superd.log 2>/dev/null || true
    for svc in /usr/share/superd/services/*.service "$HOME/.config/superd/services"/*.service; do
      [ -f "$svc" ] || continue
      svc_name="$(basename "$svc" .service)"
      ln -sf /dev/null "/tmp/superd_state/superd/logs/${svc_name}.log" 2>/dev/null || true
    done
    sxmo_jobs.sh start daemon_manager env XDG_STATE_HOME=/tmp/superd_state superd -l /dev/null
  fi
  while ! superctl status > /dev/null 2>&1; do
    sleep 0.05
  done
fi

if [ -n "$SXMO_ROTATE_START" ]; then
  sxmo_rotate.sh
fi

# Load our sound daemons

if [ -z "$SXMO_NO_AUDIO" ]; then
  if ! [ -d /run/systemd/system ]; then
    if [ "$(command -v pulseaudio)" ]; then
      superctl start pulseaudio
    elif [ "$(command -v pipewire)" ]; then
      if ! superctl status pipewire 2>/dev/null | grep -q started; then
        # Clean up any unmanaged pipewire instance / stale socket before superd launch.
        stale_pw=0
        for pw_pid in $(pidof pipewire 2>/dev/null); do
          [ -n "$pw_pid" ] && kill "$pw_pid" 2>/dev/null && stale_pw=1 || true
        done
        [ "$stale_pw" = "1" ] && sleep 0.1
        rm -f "${XDG_RUNTIME_DIR:-/run/user/10000}/pipewire-0" "${XDG_RUNTIME_DIR:-/run/user/10000}/pipewire-0.lock" 2>/dev/null || true
        superctl start pipewire
        pw_wait=0
        while [ ! -S "${XDG_RUNTIME_DIR:-/run/user/10000}/pipewire-0" ] && [ "$pw_wait" -lt 30 ]; do
          sleep 0.1
          pw_wait=$((pw_wait + 1))
        done
      fi
      superctl start pipewire-pulse
      if ! superctl status wireplumber 2>/dev/null | grep -q started; then
        superctl start wireplumber
        sleep 0.2
        if ! superctl status wireplumber 2>/dev/null | grep -q started; then
          superctl start wireplumber
        fi
      fi
    fi
  fi

  # monitor for headphone for statusbar
  superctl start sxmo_soundmonitor
  (
    (
      sleep 1
      sxmo_audio.sh device apply >/dev/null 2>&1 || true
      sxmo_hook_statusbar.sh volume >/dev/null 2>&1 || true
    ) &
  )
fi

# Periodically update some status bar components
sxmo_hook_statusbar.sh all
sxmo_jobs.sh start statusbar_periodics sxmo_run_aligned.sh 300 \
  sxmo_hook_statusbar.sh periodics

# Refresh the status bar clock every minute. xsetroot also redraws the native
# desktop clock, while the heavier modem/network periodics stay at 300 s and
# the time action exits immediately while the panel is dark.
sxmo_jobs.sh start statusbar_clock sxmo_run_aligned.sh 60 \
  sxmo_hook_statusbar.sh time

# dunst is required for warnings.
/usr/bin/bananarchy-sync-dunst-theme --no-restart >/dev/null 2>&1 || true
superctl start dunst

# Enforce persisted Airplane / Cell-Off radio state if session started early
if [ -r /var/lib/bananarchy/radio-state ] && \
   [ ! -e /run/bananarchy/airplane-mode ] && [ ! -e /run/bananarchy/cell-off ] && \
   [ -x /usr/bin/bananarchy-airplane-ctl ]; then
  doas -n /usr/bin/bananarchy-airplane-ctl restore-boot >/dev/null 2>&1 || true
fi

# Restore the user's last Wi-Fi radio state once NetworkManager is available.
if [ -r /home/user/.config/sxmo/wifi_enabled ] && \
   [ ! -e /run/bananarchy/airplane-mode ]; then
  (
    sleep 2
    if ! doas -n /usr/bin/sxmo_wifitoggle.sh restore >/dev/null 2>&1; then
      logger -t sxmo "Failed to restore saved Wi-Fi radio state"
    fi
  ) &
fi

# start adaptive brightness at boot
# superctl start sxmo_adaptivebrightness

# load X11 dwm services
[ "$(command -v sxmo_xob)" ] && superctl start sxmo_xob
[ "$(command -v bonsaid)" ] && superctl start bonsaid
if [ "$(command -v fcitx5)" ]; then
  superctl start fcitx5
fi
[ -n "$SXMO_MONITOR" ] && xrandr --output "$SXMO_MONITOR" --primary

# U1/U2: idle blanking and deep standby are enabled by default; the
# keypad/lid/power keys still wake the screen immediately.
mkdir -p "$XDG_CACHE_HOME/sxmo"
# U2: no infinite wakelock; deep standby is guarded by
# /etc/bananarchy-no-deep-standby and the blocker list.

# Ensure lockscreen is active if session is still locked and locker has not yet mapped
if [ -f /tmp/bananarchy_screen_locked ] && [ ! -f "$XDG_RUNTIME_DIR/xlocker.pid" ]; then
  ( xlocker >/dev/null 2>&1 & )
fi

# Turn on lisgd only on touch devices
if [ -z "$SXMO_NO_VIRTUAL_KEYBOARD" ] && [ ! -e "$XDG_CACHE_HOME"/sxmo/sxmo.nogesture ]; then
  superctl start sxmo_hook_lisgd
fi

if [ -z "$SXMO_NO_MODEM" ] && command -v ModemManager > /dev/null; then
  # Turn on the dbus-monitors for modem-related tasks
  superctl start sxmo_modemmonitor

  # place a wakelock for 120s to allow the modem to fully warm up (eg25 +
  # elogind/systemd would do this for us, but we don't use those.)
  sxmo_wakelock.sh lock sxmo_modem_warming_up 120s
fi

# Network state changes are handled by the NetworkManager dispatcher
# (30-bananarchy-network-status.sh + bananarchy-network-event.sh), so no
# long-lived "nmcli device monitor" poller is started at idle. Disable the
# superd unit too, in case an older session enabled it.
superctl disable sxmo_networkmonitor >/dev/null 2>&1 || true
superctl stop sxmo_networkmonitor >/dev/null 2>&1 || true
bananarchy_kill_matches() {
  pattern="$1"
  for pid in $(ps | awk -v p="$pattern" 'index($0, p) && $0 !~ /awk/ {print $1}'); do
    [ "$pid" = "$$" ] && continue
    kill "$pid" >/dev/null 2>&1 || true
  done
}
bananarchy_kill_matches "nmcli device monitor"
bananarchy_kill_matches "sxmo_networkmonitor.sh"

# The daemon that display notifications popup messages
superctl start sxmo_notificationmonitor

# Pre-warm app and script menu caches in background
(
  (
    sxmo_hook_apps.sh >/dev/null 2>&1 || true
    sxmo_hook_scripts.sh >/dev/null 2>&1 || true
    ( xalarm --preload >/dev/null 2>&1 || true ) &
    ( xcalendar --preload >/dev/null 2>&1 || true ) &
    bt_cfg="${XDG_CONFIG_HOME:-$HOME/.config}/sxmo/bt_enabled"
    if [ -r "$bt_cfg" ]; then
      IFS= read -r bt_val < "$bt_cfg" 2>/dev/null || bt_val=""
      case "$bt_val" in
        1|on|ON|yes|YES|true|TRUE)
          SXMO_OS=alpine doas -n /usr/bin/sxmo_bluetoothtoggle.sh on >/dev/null 2>&1 || true
          ;;
      esac
    fi
  ) &
)
