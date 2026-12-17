#!/bin/sh
export HOME="${HOME:-/home/user}"
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/10000}"
export XDG_DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
export XDG_CACHE_HOME="${XDG_CACHE_HOME:-$HOME/.cache}"
export XDG_CONFIG_HOME="${XDG_CONFIG_HOME:-$HOME/.config}"
export XDG_STATE_HOME="${XDG_STATE_HOME:-$HOME/.local/state}"
export XDG_DATA_DIRS="${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
export SXMO_CACHEDIR="${SXMO_CACHEDIR:-$XDG_CACHE_HOME/sxmo}"
export SXMO_BLOCKDIR="${SXMO_BLOCKDIR:-$XDG_DATA_HOME/sxmo/block}"
export SXMO_BLOCKFILE="${SXMO_BLOCKFILE:-$XDG_CONFIG_HOME/sxmo/block.tsv}"
export SXMO_CONTACTFILE="${SXMO_CONTACTFILE:-$XDG_CONFIG_HOME/sxmo/contacts.tsv}"
export SXMO_STATE="${SXMO_STATE:-$XDG_RUNTIME_DIR/sxmo.state}"
export SXMO_LOGDIR="${SXMO_LOGDIR:-$XDG_DATA_HOME/sxmo/modem}"
export SXMO_NOTIFDIR="${SXMO_NOTIFDIR:-$XDG_DATA_HOME/sxmo/notifications}"
export DISPLAY=:0
export SXMO_WM=dwm
export SXMO_MENU=dmenu
export SXMO_TERMINAL=st
export EDITOR=nano
export VISUAL=nano
export PAGER="less -RXF"
export LESS="-RXF"
export TERM=xterm-256color
export CHARSET=UTF-8
if [ -r /etc/profile.d/20locale.sh ]; then
  . /etc/profile.d/20locale.sh
else
  export LANG=en_US.UTF-8
  export LC_NUMERIC=C
fi
export LC_COLLATE="${LC_COLLATE:-C.UTF-8}"
export SXMO_DISABLE_LEDS=1
export SXMO_NO_VIRTUAL_KEYBOARD=1
export NO_AT_BRIDGE=1
export GTK_A11Y=none
export GTK_USE_PORTAL=0
export GTK_IM_MODULE=fcitx
export QT_IM_MODULE=fcitx
export XMODIFIERS=@im=fcitx

if [ -d /home/user/.local/x11 ]; then
  export FCITX_ADDON_DIRS=/home/user/.local/lib/fcitx5:/home/user/.local/x11:/usr/lib/fcitx5
  export LD_LIBRARY_PATH=/tmp/x11/usr/lib:/usr/lib:/lib
  export PATH=/home/user/.local/bin:/home/user/.config/sxmo/hooks:/tmp/x11/usr/bin:/usr/share/sxmo/default_hooks:/usr/local/bin:/usr/bin:/bin:/sbin:/usr/sbin
  rm -rf /tmp/x11
  ln -s /home/user/.local/x11 /tmp/x11
  cp -f /home/user/.local/x11/xorg-bananarchy.conf /tmp/xorg-bananarchy.conf 2>/dev/null || true
  XORG_CONFIG="/tmp/xorg-bananarchy.conf"
else
  export FCITX_ADDON_DIRS=/home/user/.local/lib/fcitx5:/usr/lib/fcitx5
  export PATH=/home/user/.local/bin:/home/user/.config/sxmo/hooks:/usr/share/sxmo/default_hooks:/usr/local/bin:/usr/bin:/bin:/sbin:/usr/sbin
  XORG_CONFIG="xorg.conf.d/10-bananarchy-msm8909.conf"
fi

unset WAYLAND_DISPLAY
unset SWAYSOCK

mkdir -p "$XDG_RUNTIME_DIR" "$XDG_CACHE_HOME/sxmo" "$XDG_CONFIG_HOME/sxmo" \
  "$XDG_CONFIG_HOME/bananarchy"
if [ -s /etc/bananarchy/ext_logging ] && [ "$(cat /etc/bananarchy/ext_logging 2>/dev/null || true)" = "1" ]; then
  printf "1\n" > /tmp/bananarchy_ext_logging
  chmod 0644 /tmp/bananarchy_ext_logging 2>/dev/null || true
else
  rm -f /tmp/bananarchy_ext_logging 2>/dev/null || true
  rm -f "$XDG_STATE_HOME"/*.log "$XDG_STATE_HOME"/*.log.old \
        "$XDG_STATE_HOME"/superd/logs/*.log "$XDG_STATE_HOME"/superd/logs/*.log.old \
        /tmp/sxmo.log /tmp/dwm.log /tmp/fcitx5.log /tmp/sxmo_hook_start.log \
        /tmp/tinydm.log /tmp/tinydm.log.old /tmp/Xorg.0.log /tmp/Xorg.0.log.old 2>/dev/null || true
fi
rm -f "$XDG_RUNTIME_DIR/sxmo.led.lock" "$XDG_RUNTIME_DIR"/sxmo_bat_state_* 2>/dev/null || true
# U1/U2: do not force sxmo.noidle / sxmo.nosuspend.  Idle blanking and
# deep standby are the defaults; create ~/.cache/sxmo/sxmo.noidle to opt out
# of idle blanking, or /etc/bananarchy-no-deep-standby to opt out of suspend.
rm -f "$XDG_CACHE_HOME/sxmo/sxmo.nosuspend"
[ -n "${DBUS_SESSION_BUS_ADDRESS:-}" ] && printf "%s\n" "$DBUS_SESSION_BUS_ADDRESS" > "$XDG_RUNTIME_DIR/dbus.bus"
# A flip phone that boots open must start unlocked with a live keypad. The
# root lid daemon publishes the debounced hall state before tinydm starts;
# default to open if that file is unavailable so X never stalls on xlocker.
_lid_state="open"
if [ "$(cat /usr/share/bananarchy/lid-profile 2>/dev/null)" = "flip" ]; then
  _lid_wait=0
  while [ "$_lid_wait" -lt 20 ] && [ ! -r /run/bananarchy/lid-state ]; do
    sleep 0.1
    _lid_wait=$((_lid_wait + 1))
  done
  if [ -r /run/bananarchy/lid-state ]; then
    read -r _lid_state < /run/bananarchy/lid-state 2>/dev/null || _lid_state="open"
  fi
  if [ "$_lid_state" = "closed" ]; then
    printf "1\n" > /tmp/bananarchy_screen_locked
    printf "screenoff\n" > "$SXMO_STATE"
  else
    rm -f /tmp/bananarchy_screen_locked
    printf "unlock\n" > "$SXMO_STATE"
  fi
else
  printf "1\n" > /tmp/bananarchy_screen_locked
  printf "lock\n" > "$SXMO_STATE"
fi

_init_bl=""
if [ -r "$XDG_CONFIG_HOME/sxmo/brightness" ]; then
  read -r _init_bl < "$XDG_CONFIG_HOME/sxmo/brightness" 2>/dev/null || true
elif [ -r /tmp/sxmo_saved_brightness ]; then
  read -r _init_bl < /tmp/sxmo_saved_brightness 2>/dev/null || true
fi
if [ -z "$_init_bl" ] || [ "${_init_bl:-0}" -lt 1 ] 2>/dev/null; then
  _init_bl="14"
fi
printf "%s\n" "$_init_bl" > /tmp/sxmo_saved_brightness
printf "%s\n" "$_init_bl" > "$XDG_CONFIG_HOME/sxmo/brightness" 2>/dev/null || true
printf "%s\n" "$_init_bl" > /sys/class/backlight/backlight/brightness 2>/dev/null || true

_init_kbd="255"
if [ -r "$XDG_CONFIG_HOME/sxmo/kbd_brightness" ]; then
  read -r _init_kbd < "$XDG_CONFIG_HOME/sxmo/kbd_brightness" 2>/dev/null || true
elif [ -r /tmp/sxmo_saved_kbd_brightness ]; then
  read -r _init_kbd < /tmp/sxmo_saved_kbd_brightness 2>/dev/null || true
fi
printf "%s\n" "${_init_kbd:-255}" > /tmp/sxmo_saved_kbd_brightness
printf "%s\n" "${_init_kbd:-255}" > /sys/class/leds/white:kbd_backlight/brightness 2>/dev/null || true
if [ "$_lid_state" = "closed" ]; then
  printf "0\n" > /sys/class/backlight/backlight/brightness 2>/dev/null || true
  printf "0\n" > /sys/class/leds/white:kbd_backlight/brightness 2>/dev/null || true
  printf "4\n" > /sys/class/backlight/backlight/bl_power 2>/dev/null || true
fi

XORG_BIN="Xorg"
[ -x /tmp/x11/usr/bin/Xorg ] && XORG_BIN="/tmp/x11/usr/bin/Xorg"
XORG_MODPATH="/usr/lib/xorg/modules/xlibre-25,/usr/lib/xorg/modules"
[ -d /tmp/x11/usr/lib/xorg/modules ] && XORG_MODPATH="/tmp/x11/usr/lib/xorg/modules/xlibre-25,/tmp/x11/usr/lib/xorg/modules"

if pidof -s plymouthd >/dev/null 2>&1; then
  /usr/bin/plymouth quit >/dev/null 2>&1 || doas -n /usr/bin/plymouth quit >/dev/null 2>&1 || true
fi

if ! pidof -s Xorg >/dev/null 2>&1; then
  if [ -f /tmp/bananarchy_ext_logging ]; then
    "$XORG_BIN" :0 -s 0 -nolisten tcp -config "$XORG_CONFIG" -modulepath "$XORG_MODPATH" -logfile /tmp/Xorg.0.log >/dev/null 2>&1 </dev/null &
  else
    "$XORG_BIN" :0 -s 0 -nolisten tcp -config "$XORG_CONFIG" -modulepath "$XORG_MODPATH" -logfile /dev/null -logverbose 0 >/dev/null 2>&1 </dev/null &
  fi
  i=0
  while [ "$i" -lt 200 ]; do
    if xset s off s noblank s 0 0 >/dev/null 2>&1; then
      break
    fi
    sleep 0.05
    i=$((i + 1))
  done
  xset +dpms >/dev/null 2>&1 || true
  xset dpms 0 0 0 >/dev/null 2>&1 || true
else
  xset s off s noblank s 0 0 >/dev/null 2>&1 || true
  xset +dpms >/dev/null 2>&1 || true
  xset dpms 0 0 0 >/dev/null 2>&1 || true
fi
xset r rate 300 25 >/dev/null 2>&1 || true

SESSION_PID_FILE="/tmp/bananarchy-x11-session.pid"
printf "%s\n" "$$" > "$SESSION_PID_FILE"
for old_pid in $(ps | awk '/\/usr\/bin\/bananarchy-x11-session\.sh/ && !/awk/ {print $1}' 2>/dev/null || true); do
  if [ "$old_pid" != "$$" ] && [ "$old_pid" != "$PPID" ]; then
    kill -9 "$old_pid" >/dev/null 2>&1 || true
  fi
done
for _dpid in $(pidof dwm 2>/dev/null || true); do
  kill "$_dpid" >/dev/null 2>&1 || true
done
bananarchy_kill_children() {
  _self="$1"
  for _stat in /proc/[0-9]*/stat; do
    [ -r "$_stat" ] || continue
    _pid="${_stat#/proc/}"
    _pid="${_pid%/stat}"
    _ppid="$(awk '{print $4}' "$_stat" 2>/dev/null || true)"
    [ "$_ppid" = "$_self" ] && kill "$_pid" >/dev/null 2>&1 || true
  done
}
trap 'rm -f "$SESSION_PID_FILE"; bananarchy_kill_children $$; exit 0' INT TERM HUP QUIT

if [ -f /tmp/bananarchy_ext_logging ]; then
  ( sxmo_hook_start.sh >/tmp/sxmo_hook_start.log 2>&1 </dev/null & )
else
  ( sxmo_hook_start.sh >/dev/null 2>&1 </dev/null & )
fi
if [ "$(cat /usr/share/bananarchy/lid-profile 2>/dev/null)" = "flip" ] && \
   [ "$_lid_state" != "closed" ]; then
  # Some Sxmo start hooks still map xlocker from a transient boot lock file.
  # Keep the first 10 s of an open-lid boot unlocked, then stop interfering.
  (
    i=0
    while [ "$i" -lt 20 ]; do
      [ "$(cat /run/bananarchy/lid-state 2>/dev/null)" = "closed" ] && break
      rm -f /tmp/bananarchy_screen_locked
      printf "unlock\n" > "$SXMO_STATE"
      if [ -p /tmp/dwm_plugin_locker.fifo ]; then
        printf "CLOSE\n" > /tmp/dwm_plugin_locker.fifo 2>/dev/null || true
      fi
      sleep 0.5
      i=$((i + 1))
    done
  ) &
fi

# A cold boot can leave the resident dmenu or xlocker plugin holding an X
# keyboard grab before the user sees the desktop. Release both once after
# dwm has started when booting unlocked; do not keep a background poller alive.
(
  sleep 3
  if [ ! -f /tmp/bananarchy_screen_locked ]; then
    /usr/bin/dwm-plugin dmenu close >/dev/null 2>&1 || true
    if [ -p /tmp/dwm_plugin_locker.fifo ]; then
      printf "CLOSE\n" > /tmp/dwm_plugin_locker.fifo 2>/dev/null || true
    fi
    xdotool key --clearmodifiers Escape >/dev/null 2>&1 || true
  fi
) &

exec /usr/bin/bananarchy-session-loop "$SESSION_PID_FILE"
