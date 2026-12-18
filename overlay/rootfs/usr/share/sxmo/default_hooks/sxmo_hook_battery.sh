#!/bin/sh
# configversion: d031535bc22ba19d69704317b8d50560

export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/10000}"
export DISPLAY="${DISPLAY:-:0}"
export PATH="/usr/share/sxmo/default_hooks:/usr/bin:/bin:/usr/sbin:/sbin:$PATH"

if [ "$(id -u)" = "0" ]; then
  chmod 0755 / 2>/dev/null || true
  rm -rf "$XDG_RUNTIME_DIR/sxmo.led.lock" 2>/dev/null || true
  exec /bin/su -s /bin/sh user -c 'HOME=/home/user DISPLAY="$1" XDG_RUNTIME_DIR="$2" shift 2; exec "$@"' -- "$DISPLAY" "$XDG_RUNTIME_DIR" "$0" "$@"
fi

SET_LED_PATH="$XDG_RUNTIME_DIR/sxmo_hook_battery_set_led"
SYSFS_PS_DIR="${BANANARCHY_POWER_SUPPLY_DIR:-/sys/class/power_supply}"
HOOK_LOCK="${XDG_RUNTIME_DIR:-/tmp}/sxmo_hook_battery.lock"
FORCE_UPDATE=0

if [ "${1:-}" = "udev" ]; then
  object="/org/freedesktop/UPower/devices/battery_default"
  event="device changed"
  # U4: no 2 s recheck fork.  Kernel patch 0006 emits a uevent only when
  # the reported capacity actually changes, so one event is sufficient.
elif [ "${1:-}" = "force" ]; then
  FORCE_UPDATE=1
  object="/org/freedesktop/UPower/devices/battery_default"
  event="device changed"
else
  object="${1:-/org/freedesktop/UPower/devices/battery_default}"
  event="${2:-device changed}"
fi

case "$event" in
  "device changed") ;;
  *) exit 0 ;;
esac

case "$object" in
  */battery_*)
    raw_name="${object##*/battery_}"
    ;;
  *)
    exit 0
    ;;
esac

mkdir -p "$XDG_RUNTIME_DIR" 2>/dev/null || true
if command -v flock >/dev/null 2>&1; then
  if exec 8>"$HOOK_LOCK" 2>/dev/null; then
    flock -w 5 8 2>/dev/null || exit 0
  fi
fi

sysfs_dir=""
if [ -d "$SYSFS_PS_DIR/$raw_name" ]; then
  sysfs_dir="$SYSFS_PS_DIR/$raw_name"
  name="$raw_name"
else
  for d in "$SYSFS_PS_DIR"/*; do
    [ -r "$d/type" ] || continue
    read -r pstype < "$d/type" 2>/dev/null || continue
    if [ "$pstype" = "Battery" ]; then
      sysfs_dir="$d"
      name="${d##*/}"
      break
    fi
  done
fi

if [ -n "$sysfs_dir" ] && [ -r "$sysfs_dir/capacity" ] && [ -r "$sysfs_dir/status" ]; then
  read -r percentage < "$sysfs_dir/capacity" 2>/dev/null || percentage=""
  read -r raw_status < "$sysfs_dir/status" 2>/dev/null || raw_status=""
  case "$raw_status" in
    "Full"|"full") state="fully-charged" ;;
    "Charging"|"charging") state="charging" ;;
    "Discharging"|"discharging"|"Not charging"|"not charging") state="discharging" ;;
    *) state="unknown" ;;
  esac
else
  exit 0
fi

chgr_online=""
if [ -r "$SYSFS_PS_DIR/pm8916-lbc-chgr/online" ]; then
  read -r chgr_online < "$SYSFS_PS_DIR/pm8916-lbc-chgr/online" 2>/dev/null || chgr_online=""
else
  for d in "$SYSFS_PS_DIR"/*; do
    [ -r "$d/type" ] && [ -r "$d/online" ] || continue
    read -r pstype < "$d/type" 2>/dev/null || continue
    case "$pstype" in
      USB*|Mains)
        read -r chgr_online < "$d/online" 2>/dev/null || chgr_online=""
        [ -n "$chgr_online" ] && break
        ;;
    esac
  done
fi

if [ "$chgr_online" = "1" ] && [ "$state" = "discharging" ]; then
  case "$percentage" in
    ''|*[!0-9]*) state="charging" ;;
    *)
      if [ "$percentage" -ge 99 ]; then
        state="fully-charged"
      else
        state="charging"
      fi
      ;;
  esac
elif [ "$chgr_online" = "0" ] && { [ "$state" = "charging" ] || [ "$state" = "fully-charged" ]; }; then
  state="discharging"
fi

if [ -z "$name" ] || [ -z "$state" ] || [ -z "$percentage" ] || [ "$state" = "unknown" ]; then
  exit 0
fi

if [ -z "$SXMO_DISABLE_LEDS" ]; then
  if [ "$percentage" -lt 25 ] && [ ! -f "$SET_LED_PATH" ]; then
    touch "$SET_LED_PATH"
    sxmo_led.sh set red 100 8>&-
  elif [ -f "$SET_LED_PATH" ]; then
    rm "$SET_LED_PATH"
    sxmo_led.sh set red 0 8>&-
  fi
fi

CACHE_FILE="${XDG_RUNTIME_DIR:-/tmp}/sxmo_bat_state_${name}"
ICON_FILE="${XDG_RUNTIME_DIR:-/run/user/10000}/sxmo_status/${SXMO_STATUS_NAME:-default}/040-battery-icon-${name}"
NEW_VAL="${state}:${percentage}"
case "$percentage" in
  ''|*[!0-9]*) ;;
  *)
    threshold=15
    if [ -r /etc/bananarchy/saver-threshold ]; then
      read -r threshold < /etc/bananarchy/saver-threshold || threshold=15
    fi
    if [ "$state" = discharging ] && [ "$percentage" -le "$threshold" ]; then
      mode=on
    else
      mode=off
    fi
    if [ -x /usr/bin/leo-cpu-governor.sh ]; then
      if { [ "$mode" = on ] && [ ! -f /run/leo-saver ]; } || { [ "$mode" = off ] && [ -f /run/leo-saver ]; }; then
        if [ "$(id -u)" = 0 ]; then /usr/bin/leo-cpu-governor.sh saver "$mode"
        else doas -n /usr/bin/leo-cpu-governor.sh saver "$mode"; fi
      fi
    fi
    if [ "$percentage" = 100 ] && ! grep -qs ':100$' "$CACHE_FILE"; then
      if [ "$(id -u)" = 0 ]; then
        su user -s /bin/sh -c 'DISPLAY=:0 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/10000/bus notify-send Bateria "Carga completa (100%)"' 8>&- &
      else notify-send Bateria "Carga completa (100%)" 8>&- & fi
    fi
    ;;
esac
if [ "$FORCE_UPDATE" != "1" ] && [ -r "$CACHE_FILE" ] && [ -s "$ICON_FILE" ]; then
  OLD_VAL=""
  read -r OLD_VAL < "$CACHE_FILE" 2>/dev/null || true
  if [ "$OLD_VAL" = "$NEW_VAL" ]; then
    exit 0
  fi
fi

# A forced refresh (unlock, state change, post-sync) must republish the
# charge icon even when its value is unchanged: sxmo_status.sh skips
# unchanged values, which would otherwise leave a stale icon on the bar.
if [ "$FORCE_UPDATE" = "1" ]; then
  rm -f "$ICON_FILE" 2>/dev/null || true
fi

sxmo_hook_statusbar.sh battery "$name" "$state" "$percentage" 8>&-
_cache_tmp="${CACHE_FILE}.tmp.$$"
if printf '%s\n' "$NEW_VAL" > "$_cache_tmp" 2>/dev/null; then
  mv -f "$_cache_tmp" "$CACHE_FILE" 2>/dev/null || rm -f "$_cache_tmp" 2>/dev/null || true
else
  rm -f "$CACHE_FILE" "$_cache_tmp" 2>/dev/null || true
  printf '%s\n' "$NEW_VAL" > "$CACHE_FILE" 2>/dev/null || true
fi
if [ -S /run/bananarchy/cover.sock ] && [ -x /usr/bin/bananarchy-coverctl ]; then
  /usr/bin/bananarchy-coverctl BATTERY "$percentage" 8>&- >/dev/null 2>&1 || true
fi
if [ "$(id -u)" = "0" ]; then
  chown 10000:10000 "$CACHE_FILE" "$SET_LED_PATH" "${XDG_RUNTIME_DIR:-/run/user/10000}/sxmo.led.lock" 2>/dev/null || true
  chown -R 10000:10000 "${XDG_RUNTIME_DIR:-/run/user/10000}/sxmo_status" 2>/dev/null || true
fi
