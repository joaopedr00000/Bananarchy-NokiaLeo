#!/bin/sh
# configversion: 2b365df8fa90b8b424b7e1922d130a1f
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# Runs when a notification arrives in sxmo_notifs.sh (or via sxmo_hook_sms.sh).
# Arguments:
#   $1 - Optional notification file path or event context.

# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh

XDG_CONFIG_HOME="${XDG_CONFIG_HOME:-$HOME/.config}"
RUNTIME_DIR="${XDG_RUNTIME_DIR:-/tmp}"

# Do nothing during an active call or incoming call ring
if [ -f "$RUNTIME_DIR/sxmo_ringing.pid" ]; then
  exit 0
fi
if sxmo_modemcall.sh list_active_calls 2>/dev/null | grep -q active; then
  exit 0
fi

# Do nothing in DND / busy mode
if [ -f "$RUNTIME_DIR/sxmo.busy" ]; then
  exit 0
fi
if [ -f "$XDG_CONFIG_HOME/sxmo/.busy" ]; then
  end="$(cat "$XDG_CONFIG_HOME/sxmo/.busy" 2>/dev/null)"
  if [ -z "$end" ] || [ "$(date +%s)" -lt "$end" ]; then
    exit 0
  fi
fi

# Deduplicate simultaneous notification + SMS hook invocations within 1 second
STAMP_FILE="$RUNTIME_DIR/sxmo_notif_alert.stamp"
LOCK_FILE="$RUNTIME_DIR/sxmo_notif_alert.lock"
exec 8>"$LOCK_FILE"
if command -v flock >/dev/null 2>&1; then
  flock -n 8 || exit 0
fi
now_ts="$(date +%s)"
if [ -f "$STAMP_FILE" ]; then
  last_ts="$(cat "$STAMP_FILE" 2>/dev/null || echo 0)"
  case "$last_ts" in
    ''|*[!0-9]*) last_ts=0 ;;
  esac
  if [ $((now_ts - last_ts)) -lt 2 ]; then
    exit 0
  fi
fi
printf '%s\n' "$now_ts" > "$STAMP_FILE"
exec 8>&-

# SMS / notification: turn the panel on immediately and reset the idle timer.
/usr/bin/bananarchy-screen-wake.sh >/dev/null 2>&1 || true
# Cover-only when the flip is closed (the lid gate handles the wake itself).
/usr/bin/bananarchy-cover-event.sh notification >/dev/null 2>&1 || true

if [ -f "$XDG_CONFIG_HOME/sxmo/ringsettings" ]; then
  # shellcheck disable=SC1091
  . "$XDG_CONFIG_HOME/sxmo/ringsettings"
fi

NOTIF_SOUND=""
if [ -s "$XDG_CONFIG_HOME/sxmo/notif_sound" ]; then
  IFS= read -r NOTIF_SOUND < "$XDG_CONFIG_HOME/sxmo/notif_sound" || true
fi
if [ -z "$NOTIF_SOUND" ]; then
  NOTIF_SOUND="${SXMO_TEXTSOUND:-}"
fi
if [ -z "$NOTIF_SOUND" ]; then
  if [ -f "/usr/share/sxmo/ringtones/Soft_Bell.wav" ]; then
    NOTIF_SOUND="/usr/share/sxmo/ringtones/Soft_Bell.wav"
  else
    NOTIF_SOUND="/usr/share/sxmo/notify.ogg"
  fi
fi

if [ ! -f "$XDG_CONFIG_HOME/sxmo/.noring" ] && [ "$NOTIF_SOUND" != "NONE" ] && [ "$NOTIF_SOUND" != "none" ]; then
  case "${SXMO_RINGVOL:-100}" in
    ''|*[!0-9]*) SXMO_RINGVOL=100 ;;
  esac
  if [ "$SXMO_RINGVOL" -gt 0 ] && [ -n "$NOTIF_SOUND" ] && [ -f "$NOTIF_SOUND" ]; then
    mpv_vol=$(( SXMO_RINGVOL * 130 / 100 ))
    notif_ext="$(printf '%s' "${NOTIF_SOUND##*.}" | tr '[:upper:]' '[:lower:]')"
    notif_play="$NOTIF_SOUND"
    case "$notif_ext" in
      nrt|rtttl|rtx|emy|imy)
        notif_play="$RUNTIME_DIR/sxmo_monotone_notif.wav"
        bananarchy-melody --wav "$NOTIF_SOUND" "$notif_play" >/dev/null 2>&1 || notif_play=""
        ;;
    esac
    if [ -n "$notif_play" ] && [ -f "$notif_play" ]; then
      mpv --no-config --no-terminal --no-resume-playback --quiet --no-video \
        --end=6 --volume-max=150 --volume="$mpv_vol" "$notif_play" >/dev/null 2>&1 &
    fi
  fi
fi

if [ ! -f "$XDG_CONFIG_HOME/sxmo/.novibrate" ]; then
  sxmo_vibrate 500 "${SXMO_VIBRATE_STRENGTH:-2}" &
fi

wait
