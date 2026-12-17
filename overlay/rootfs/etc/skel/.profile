export PATH="$HOME/.local/bin:$HOME/.config/sxmo/hooks:/usr/share/sxmo/default_hooks:$PATH"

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
export SXMO_WM=dwm
export SXMO_MENU=dmenu
export SXMO_TERMINAL=st
export DMENU_WRAP_AROUND=1
export SXMO_DMENU_PORTRAIT_LINES=10
export SXMO_DMENU_LANDSCAPE_LINES=8
export SXMO_DISABLE_LEDS=1
export SXMO_NO_VIRTUAL_KEYBOARD=1
export NO_AT_BRIDGE=1
export GTK_A11Y=none
export GTK_USE_PORTAL=0
export GTK_IM_MODULE=fcitx
export QT_IM_MODULE=fcitx
export XMODIFIERS=@im=fcitx

case "$0" in
  *tinydm-run-session*)
    if [ -x "$HOME/.local/bin/bananarchy-x11-session.sh" ]; then
      exec dbus-run-session -- "$HOME/.local/bin/bananarchy-x11-session.sh"
    elif [ -x /usr/bin/bananarchy-x11-session.sh ]; then
      exec dbus-run-session -- /usr/bin/bananarchy-x11-session.sh
    fi
    ;;
esac
