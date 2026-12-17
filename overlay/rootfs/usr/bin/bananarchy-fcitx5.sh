#!/bin/sh
export HOME="${HOME:-/home/user}"
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/10000}"
export XDG_CONFIG_HOME="${XDG_CONFIG_HOME:-$HOME/.config}"
export XDG_DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
export XDG_CACHE_HOME="${XDG_CACHE_HOME:-$HOME/.cache}"
export DISPLAY="${DISPLAY:-:0}"
export CHARSET=UTF-8
if [ -r /etc/profile.d/20locale.sh ]; then
  . /etc/profile.d/20locale.sh
else
  export LANG=en_US.UTF-8
  export LC_NUMERIC=C
fi
export XMODIFIERS=@im=fcitx
export GTK_IM_MODULE=fcitx
export QT_IM_MODULE=fcitx

if [ -z "${DBUS_SESSION_BUS_ADDRESS:-}" ] && [ -r "$XDG_RUNTIME_DIR/dbus.bus" ]; then
  read -r DBUS_SESSION_BUS_ADDRESS < "$XDG_RUNTIME_DIR/dbus.bus" 2>/dev/null || true
  export DBUS_SESSION_BUS_ADDRESS
fi

if [ -d /home/user/.local/x11 ]; then
  export FCITX_ADDON_DIRS=/home/user/.local/lib/fcitx5:/home/user/.local/x11:/usr/lib/fcitx5
else
  export FCITX_ADDON_DIRS=/home/user/.local/lib/fcitx5:/usr/lib/fcitx5
fi

for p in $(pidof fcitx5 2>/dev/null || true); do
  if [ "$p" != "$$" ] && [ "$p" != "$PPID" ]; then
    kill "$p" 2>/dev/null || true
  fi
done
sleep 0.05
for p in $(pidof fcitx5 2>/dev/null || true); do
  if [ "$p" != "$$" ] && [ "$p" != "$PPID" ]; then
    kill -9 "$p" 2>/dev/null || true
  fi
done

if [ -f /tmp/bananarchy_ext_logging ]; then
  exec /usr/bin/fcitx5 -D --disable=wayland >/tmp/fcitx5.log 2>&1
else
  exec /usr/bin/fcitx5 -D --disable=wayland --verbose="*=0" >/dev/null 2>&1
fi
