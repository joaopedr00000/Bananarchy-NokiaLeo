#!/bin/sh
# configversion: 09ad3901daff9cc5473c32bd02533148
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# This script is executed (asynchronously) when you get an incoming call
# $1 = Contact Name or Number (if not in contacts)

# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh

export XDG_CONFIG_HOME="${XDG_CONFIG_HOME:-${HOME:-/home/user}/.config}"
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"

# Incoming call: turn the panel on immediately and reset the idle timer.
/usr/bin/bananarchy-screen-wake.sh >/dev/null 2>&1 || true
# The lid gate turns that wake into a cover-only event; publish the call state.
/usr/bin/bananarchy-cover-event.sh ring "${1:-}" >/dev/null 2>&1 || true

if [ -z "${SXMO_VIBRATE_DEV:-}" ] && [ ! -e /dev/input/by-path/platform-vibrator-event ]; then
  for vdev in /dev/input/by-path/*vibrator*-event; do
    if [ -e "$vdev" ]; then
      export SXMO_VIBRATE_DEV="$vdev"
      break
    fi
  done
fi

if [ -f "$XDG_CONFIG_HOME/sxmo/ringsettings" ]; then
  # shellcheck disable=SC1091
  . "$XDG_CONFIG_HOME/sxmo/ringsettings"
fi

case "${SXMO_VIBRATE_STRENGTH:-2}" in
  1) SXMO_VIBRATE_STRENGTH=1 ;;
  3) SXMO_VIBRATE_STRENGTH=3 ;;
  *)
    if [ "${SXMO_VIBRATE_STRENGTH:-2}" -gt 45000 ] 2>/dev/null; then
      SXMO_VIBRATE_STRENGTH=3
    elif [ "${SXMO_VIBRATE_STRENGTH:-2}" -gt 3 ] && [ "${SXMO_VIBRATE_STRENGTH:-2}" -le 16000 ] 2>/dev/null; then
      SXMO_VIBRATE_STRENGTH=1
    else
      SXMO_VIBRATE_STRENGTH=2
    fi
    ;;
esac
export SXMO_VIBRATE_STRENGTH

if [ -f "$XDG_CONFIG_HOME/sxmo/ringtone" ]; then
  custom_ring="$(head -n 1 "$XDG_CONFIG_HOME/sxmo/ringtone" 2>/dev/null | tr -d '\r')"
  if [ -n "$custom_ring" ] && [ -f "$custom_ring" ]; then
    SXMO_RINGTONE="$custom_ring"
  fi
fi

if [ -z "${SXMO_RINGTONE:-}" ] || [ ! -f "${SXMO_RINGTONE:-}" ]; then
  if [ -f /usr/share/sxmo/ringtones/Banana_Chime.wav ]; then
    SXMO_RINGTONE="/usr/share/sxmo/ringtones/Banana_Chime.wav"
  elif [ -f /usr/share/sxmo/ring.ogg ]; then
    SXMO_RINGTONE="/usr/share/sxmo/ring.ogg"
  else
    for f in /usr/share/sxmo/ringtones/*; do
      if [ -f "$f" ]; then
        SXMO_RINGTONE="$f"
        break
      fi
    done
  fi
fi
export SXMO_RINGTONE

# DND / BUSY MODE
if [ -f "$XDG_RUNTIME_DIR/sxmo.busy" ]; then
  exit 0
fi
if [ -f "$XDG_CONFIG_HOME/sxmo/.busy" ]; then
  end="$(cat "$XDG_CONFIG_HOME/sxmo/.busy" 2>/dev/null)"
  if [ -z "$end" ] || [ "$(date +%s)" -lt "$end" ]; then
    exit 0
  fi
fi

# Only vibrate once if a call is already active
if [ "$(cat /tmp/sxmo_active_call 2>/dev/null)" = "2" ]; then
  if [ ! -f "$XDG_CONFIG_HOME/sxmo/.novibrate" ]; then
    sxmo_vibrate 1500 "$SXMO_VIBRATE_STRENGTH"
  fi
  exit 0
fi

# Prevent duplicate concurrent ringer instances
exec 9>"$XDG_RUNTIME_DIR/sxmo_ring.lock"
if ! flock -n 9; then
  exit 0
fi

case "${SXMO_RINGVOL:-100}" in
  ''|*[!0-9]*) SXMO_RINGVOL=100 ;;
esac
[ "$SXMO_RINGVOL" -gt 100 ] && SXMO_RINGVOL=100

SAVED_SPK_VOL=85
if [ -r "$XDG_CONFIG_HOME/sxmo/speaker_vol" ]; then
  read -r SAVED_SPK_VOL < "$XDG_CONFIG_HOME/sxmo/speaker_vol" 2>/dev/null || SAVED_SPK_VOL=85
fi
case "$SAVED_SPK_VOL" in ''|*[!0-9]*) SAVED_SPK_VOL=85 ;; esac
SAVED_RX3=$(( 60 + SAVED_SPK_VOL * 24 / 100 ))

RING_PID=""
VIB_PID=""
WAIT_PID=""
SAW_RING_STATE=0
TICKS=0

is_call_picked_up() {
  [ "$(cat /tmp/sxmo_active_call 2>/dev/null)" = "2" ] && return 0
  for f in "$XDG_RUNTIME_DIR"/sxmo_calls/*.pickedupcall "$XDG_RUNTIME_DIR"/sxmo_calls/*.initiatedcall; do
    [ -e "$f" ] && return 0
  done
  return 1
}

has_ringing_call_files() {
  [ -e /tmp/sxmo_call_ringing ] && return 0
  for f in "$XDG_RUNTIME_DIR"/sxmo_calls/*.monitoredcall "$XDG_RUNTIME_DIR"/sxmo_calls/*.ringing-in; do
    [ -e "$f" ] && return 0
  done
  return 1
}

should_stop_ringing() {
  is_call_picked_up && return 0
  for f in "$XDG_RUNTIME_DIR"/sxmo_calls/*.mutedring \
           "$XDG_RUNTIME_DIR"/sxmo_calls/*.discardedcall \
           "$XDG_RUNTIME_DIR"/sxmo_calls/*.hangedupcall; do
    [ -e "$f" ] && return 0
  done
  if [ "$SAW_RING_STATE" -eq 1 ] || [ "$TICKS" -ge 10 ]; then
    if ! has_ringing_call_files; then
      return 0
    fi
  fi
  return 1
}

finish() {
  trap - INT TERM EXIT
  [ -n "$WAIT_PID" ] && kill -TERM "$WAIT_PID" 2>/dev/null || true
  if [ -n "$RING_PID" ]; then
    rpids="$(pgrep -P "$RING_PID" 2>/dev/null || true)"
    [ -n "$rpids" ] && kill -TERM $rpids 2>/dev/null || true
    kill -TERM "$RING_PID" 2>/dev/null || true
  fi
  if [ -n "$VIB_PID" ]; then
    vpids="$(pgrep -P "$VIB_PID" 2>/dev/null || true)"
    [ -n "$vpids" ] && kill -TERM $vpids 2>/dev/null || true
    kill -TERM "$VIB_PID" 2>/dev/null || true
  fi
  cpids="$(pgrep -P "$$" 2>/dev/null || true)"
  [ -n "$cpids" ] && kill -TERM $cpids 2>/dev/null || true
  killall -q -TERM bananarchy-melody sxmo_vibrate pw-play mpv 2>/dev/null || true
  if ! is_call_picked_up; then
    sxmo_audio.sh device apply >/dev/null 2>&1 || true
  fi
  exit 0
}

pause_media_async() {
  if [ -p /tmp/dwm_plugin_music.fifo ]; then
    echo "PAUSE" > /tmp/dwm_plugin_music.fifo 2>/dev/null || true
  fi
  mpc -q pause >/dev/null 2>&1 &
  sxmo_playerctl.sh pause_all >/dev/null 2>&1 &
}

ring() {
  if [ "${SXMO_RINGVOL:-100}" -le 0 ] || [ -z "${SXMO_RINGTONE:-}" ] || [ ! -f "$SXMO_RINGTONE" ]; then
    return 0
  fi
  ring_rx3=$(( 52 + (SXMO_RINGVOL * 32 + 50) / 100 ))
  out_dev="$(cat /tmp/sxmo_audio_out_device 2>/dev/null || printf 'Speaker')"

  (
    rchild=""
    vhelper=""
    trap '[ -n "$rchild" ] && kill -TERM "$rchild" 2>/dev/null; [ -n "$vhelper" ] && kill -TERM "$vhelper" 2>/dev/null; exit 0' INT TERM EXIT

    if [ "$out_dev" = "Bluetooth" ]; then
      amixer -c 0 cset "name='SPK DAC Switch'" 0 >/dev/null 2>&1 || true
      pactl set-sink-mute @DEFAULT_SINK@ 0 >/dev/null 2>&1 || true
      pactl set-sink-volume @DEFAULT_SINK@ "${SXMO_RINGVOL}%" >/dev/null 2>&1 || true
    elif [ "$out_dev" = "Headphones" ]; then
      ring_hp=$(( 51 + (SXMO_RINGVOL * 32 + 50) / 100 ))
      amixer -c 0 -s >/dev/null 2>&1 <<EOF || true
cset "name='SPK DAC Switch'" 0
cset "name='RX3 MIX1 INP1'" 0
cset "name='RX3 Digital Volume'" 0
cset "name='EAR_S'" 0
cset "name='PRI_MI2S_RX Audio Mixer MultiMedia1'" 1
cset "name='RDAC2 MUX'" 'RX2'
cset "name='RX1 MIX1 INP1'" 'RX1'
cset "name='RX2 MIX1 INP1'" 'RX2'
cset "name='HPHL'" 'Switch'
cset "name='HPHR'" 'Switch'
cset "name='RX1 Digital Volume'" $ring_hp
cset "name='RX2 Digital Volume'" $ring_hp
EOF
      pactl set-sink-mute @DEFAULT_SINK@ 0 >/dev/null 2>&1 || true
      pactl set-sink-volume @DEFAULT_SINK@ 100% >/dev/null 2>&1 || true
    else
      amixer -c 0 -s >/dev/null 2>&1 <<EOF || true
cset "name='EAR_S'" 0
cset "name='RX1 MIX1 INP1'" 0
cset "name='PRI_MI2S_RX Audio Mixer MultiMedia1'" 1
cset "name='SPK DAC Switch'" 1
cset "name='RX3 MIX1 INP1'" 3
cset "name='RX3 Digital Volume'" $ring_rx3
EOF
      pactl set-sink-mute @DEFAULT_SINK@ 0 >/dev/null 2>&1 || true
      pactl set-sink-volume @DEFAULT_SINK@ 100% >/dev/null 2>&1 || true

      (
        for d in 0.15 0.40; do
          sleep "$d" || exit 0
          should_stop_ringing && exit 0
          amixer -c 0 -s >/dev/null 2>&1 <<EOF || true
cset "name='SPK DAC Switch'" 1
cset "name='RX3 MIX1 INP1'" 3
cset "name='RX3 Digital Volume'" $ring_rx3
EOF
          pactl set-sink-volume @DEFAULT_SINK@ 100% >/dev/null 2>&1 || true
        done
      ) &
      vhelper="$!"
    fi

    ext="$(printf '%s' "${SXMO_RINGTONE##*.}" | tr '[:upper:]' '[:lower:]')"
    play_file="$SXMO_RINGTONE"
    use_pw=0
    case "$ext" in
      nrt|rtttl|rtx|emy|imy)
        play_file="$XDG_RUNTIME_DIR/sxmo_monotone_ring.wav"
        if bananarchy-melody --wav "$SXMO_RINGTONE" "$play_file" >/dev/null 2>&1; then
          command -v pw-play >/dev/null 2>&1 && use_pw=1
        else
          exit 0
        fi
        ;;
      wav|ogg|oga|mp3|flac|aiff|aif)
        command -v pw-play >/dev/null 2>&1 && use_pw=1
        ;;
    esac

    loops="${SXMO_RINGNUMBER:-10}"
    if [ "$use_pw" -eq 1 ]; then
      i=0
      while [ "$i" -lt "$loops" ]; do
        should_stop_ringing && break
        if [ "$out_dev" = "Bluetooth" ]; then
          pactl set-sink-volume @DEFAULT_SINK@ "${SXMO_RINGVOL}%" >/dev/null 2>&1 || true
        elif [ "$out_dev" != "Headphones" ]; then
          amixer -c 0 cset "name='RX3 Digital Volume'" "$ring_rx3" >/dev/null 2>&1 || true
          pactl set-sink-volume @DEFAULT_SINK@ 100% >/dev/null 2>&1 || true
        fi
        pw-play --volume=1.0 "$play_file" >/dev/null 2>&1 &
        rchild="$!"
        wait "$rchild" 2>/dev/null
        rc="$?"
        rchild=""
        if [ "$rc" -ne 0 ]; then
          use_pw=0
          break
        fi
        i=$(( i + 1 ))
        should_stop_ringing && break
        sleep 0.2 &
        rchild="$!"
        wait "$rchild" 2>/dev/null || break
        rchild=""
      done
    fi

    if [ "$use_pw" -eq 0 ] && ! should_stop_ringing; then
      mpv --no-config --no-terminal --no-resume-playback --quiet --vo=null --no-video \
        --ao=pipewire,pulse,alsa --audio-channels=stereo --audio-samplerate=48000 \
        --volume-max=100 --volume=100 \
        --loop="$loops" "$play_file" </dev/null >/dev/null 2>&1 &
      rchild="$!"
      wait "$rchild" 2>/dev/null || true
      rchild=""
    fi
  ) &
  RING_PID="$!"
}

vibrate() {
  (
    vchild=""
    trap '[ -n "$vchild" ] && kill -TERM "$vchild" 2>/dev/null; exit 0' INT TERM EXIT
    while : ; do
      should_stop_ringing && exit 0
      sxmo_vibrate 1500 "$SXMO_VIBRATE_STRENGTH" &
      vchild="$!"
      wait "$vchild" 2>/dev/null || exit 0
      vchild=""

      should_stop_ringing && exit 0
      sleep 0.5 &
      vchild="$!"
      wait "$vchild" 2>/dev/null || exit 0
      vchild=""
    done
  ) &
  VIB_PID="$!"
}

trap 'finish' INT TERM EXIT

if has_ringing_call_files; then
  SAW_RING_STATE=1
fi

# RING & VIBRATE MODE (DEFAULT)
if [ ! -f "$XDG_CONFIG_HOME/sxmo/.noring" ] && [ ! -f "$XDG_CONFIG_HOME/sxmo/.novibrate" ]; then
  sxmo_log "RING AND VIBRATE ($SXMO_RINGTONE, vol=${SXMO_RINGVOL}%, vib=${SXMO_VIBRATE_STRENGTH})"
  pause_media_async
  vibrate
  ring

# RING-ONLY MODE
elif [ ! -f "$XDG_CONFIG_HOME/sxmo/.noring" ] && [ -f "$XDG_CONFIG_HOME/sxmo/.novibrate" ]; then
  sxmo_log "RING ONLY ($SXMO_RINGTONE, vol=${SXMO_RINGVOL}%)"
  pause_media_async
  ring

# VIBRATE-ONLY MODE
elif [ ! -f "$XDG_CONFIG_HOME/sxmo/.novibrate" ] && [ -f "$XDG_CONFIG_HOME/sxmo/.noring" ]; then
  sxmo_log "VIBRATE ONLY (vib=${SXMO_VIBRATE_STRENGTH})"
  vibrate
fi

MAX_TICKS=$(( ${SXMO_RINGTIME:-20} * 5 ))
while [ "$TICKS" -lt "$MAX_TICKS" ]; do
  if [ "$SAW_RING_STATE" -eq 0 ] && has_ringing_call_files; then
    SAW_RING_STATE=1
  fi
  if should_stop_ringing; then
    break
  fi
  sleep 0.2 &
  WAIT_PID="$!"
  wait "$WAIT_PID" 2>/dev/null || break
  WAIT_PID=""
  TICKS=$(( TICKS + 1 ))
done
finish
