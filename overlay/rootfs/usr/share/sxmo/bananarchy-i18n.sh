# SPDX-License-Identifier: GPL-2.0-only
# POSIX sh localization helper for Bananarchy dmenu scripts & hooks.
# Fast-paths English/C/POSIX with zero subprocess spawns.

_ba_i18n_locale() {
  _ba_h="${BANANARCHY_HOME:-${HOME:-/home/user}}"
  if [ -e /tmp/bananarchy_duress_mode ]; then
    _ba_h="/tmp/duress_home"
  elif [ -z "$_ba_h" ] || [ "$_ba_h" = "/" ] || [ "$_ba_h" = "/root" ]; then
    [ -d /home/user ] && _ba_h="/home/user"
  fi
  for _ba_cf in "$_ba_h/.config/bananarchy/locale.conf" /etc/bananarchy/locale.conf; do
    if [ -r "$_ba_cf" ]; then
      _ba_v="$(awk -F= '/^[[:space:]]*(locale|LANG_OVERRIDE)[[:space:]]*=/{print $2; exit}' "$_ba_cf" 2>/dev/null | tr -d '\r\n "'\''')"
      if [ -n "$_ba_v" ] && [ "$_ba_v" != "auto" ]; then
        printf '%s\n' "$_ba_v"
        return 0
      fi
    fi
  done
  printf '%s\n' "${LC_MESSAGES:-${LANG:-en}}"
}

_ba_is_english() {
  case "$1" in
    ""|en|en_*|en-*|C|C.*|POSIX) return 0 ;;
    *) return 1 ;;
  esac
}

ba_locale() {
  _ba_i18n_locale
}

ba_tr() {
  _loc="$(_ba_i18n_locale)"
  _ba_tr_bin="${BANANARCHY_TR:-/usr/bin/bananarchy-tr}"
  if _ba_is_english "$_loc" || [ ! -x "$_ba_tr_bin" ]; then
    printf '%s\n' "$1"
    return 0
  fi
  "$_ba_tr_bin" -l "$_loc" -- "$1" 2>/dev/null || printf '%s\n' "$1"
}

ba_tr_ctx() {
  _loc="$(_ba_i18n_locale)"
  _ba_tr_bin="${BANANARCHY_TR:-/usr/bin/bananarchy-tr}"
  if _ba_is_english "$_loc" || [ ! -x "$_ba_tr_bin" ]; then
    printf '%s\n' "$2"
    return 0
  fi
  "$_ba_tr_bin" -l "$_loc" -c "$1" -- "$2" 2>/dev/null || printf '%s\n' "$2"
}

ba_tr_n() {
  _loc="$(_ba_i18n_locale)"
  _ba_tr_bin="${BANANARCHY_TR:-/usr/bin/bananarchy-tr}"
  if _ba_is_english "$_loc" || [ ! -x "$_ba_tr_bin" ]; then
    if [ "${3:-1}" = "1" ]; then
      printf '%s\n' "$1"
    else
      printf '%s\n' "$2"
    fi
    return 0
  fi
  "$_ba_tr_bin" -l "$_loc" -n "$2" "${3:-1}" -- "$1" 2>/dev/null || {
    if [ "${3:-1}" = "1" ]; then printf '%s\n' "$1"; else printf '%s\n' "$2"; fi
  }
}

ba_is_rtl() {
  _loc="$(_ba_i18n_locale)"
  _ba_tr_bin="${BANANARCHY_TR:-/usr/bin/bananarchy-tr}"
  case "$_loc" in
    ar|ar_*|ar-*|he|he_*|he-*|iw|iw_*|fa|fa_*|fa-*|ur|ur_*|yi|yi_*)
      printf '1\n'
      return 0
      ;;
  esac
  if [ -x "$_ba_tr_bin" ]; then
    "$_ba_tr_bin" -l "$_loc" --is-rtl 2>/dev/null || printf '0\n'
  else
    printf '0\n'
  fi
}
