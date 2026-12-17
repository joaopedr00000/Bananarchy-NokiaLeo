# Bananarchy session locale loader (keeps LC_NUMERIC=C for RPN/.Xresources/GPS)
export CHARSET=UTF-8
if [ "${LC_ALL:-}" = "C.UTF-8" ] || [ "${LC_ALL:-}" = "C" ] || [ -z "${LC_ALL:-}" ]; then
  unset LC_ALL 2>/dev/null || true
fi

_ba_loc_home="${HOME:-/home/user}"
if [ -e /tmp/bananarchy_duress_mode ]; then
  _ba_loc_home="/tmp/duress_home"
elif [ -z "$_ba_loc_home" ] || [ "$_ba_loc_home" = "/" ] || [ "$_ba_loc_home" = "/root" ]; then
  [ -d /home/user ] && _ba_loc_home="/home/user"
fi

if [ -r "$_ba_loc_home/.config/bananarchy/locale.env" ]; then
  set -a
  . "$_ba_loc_home/.config/bananarchy/locale.env"
  set +a
elif [ -r /etc/bananarchy/locale.env ]; then
  set -a
  . /etc/bananarchy/locale.env
  set +a
fi

export LANG="${LANG:-en_US.UTF-8}"
export LC_MESSAGES="${LC_MESSAGES:-$LANG}"
export LC_TIME="${LC_TIME:-$LANG}"
export LC_NUMERIC=C
export LC_COLLATE="${LC_COLLATE:-C.UTF-8}"
unset _ba_loc_home
