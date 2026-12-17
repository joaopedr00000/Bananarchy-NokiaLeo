#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# This script is meant to be sourced by various sxmo scripts
# and defines some common settings

if [ -e /tmp/bananarchy_duress_mode ]; then
  export HOME="/tmp/duress_home"
  export XDG_CONFIG_HOME="/tmp/duress_home/.config"
  export XDG_DATA_HOME="/tmp/duress_home/.local/share"
  export XDG_CACHE_HOME="/tmp/duress_home/.cache"
  export XDG_STATE_HOME="/tmp/duress_home/.local/state"
  export SXMO_CONTACTFILE="/tmp/duress_home/.config/sxmo/contacts.tsv"
  export SXMO_BLOCKFILE="/tmp/duress_home/.config/sxmo/block.tsv"
  export SXMO_BLOCKDIR="/tmp/duress_home/.local/share/sxmo/block"
  export SXMO_LOGDIR="/tmp/duress_home/.local/share/sxmo/modem"
  export SXMO_NOTIFDIR="/tmp/duress_home/.local/share/sxmo/notifications"
fi

export HOME="${HOME:-/home/user}"
export DISPLAY="${DISPLAY:-:0}"
export SXMO_WM="${SXMO_WM:-dwm}"
export SXMO_MENU="${SXMO_MENU:-dmenu}"
export SXMO_TERMINAL="${SXMO_TERMINAL:-st}"
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/10000}"
export XDG_CONFIG_HOME="${XDG_CONFIG_HOME:-$HOME/.config}"
export XDG_DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
export XDG_CACHE_HOME="${XDG_CACHE_HOME:-$HOME/.cache}"
export XDG_STATE_HOME="${XDG_STATE_HOME:-$HOME/.local/state}"
export SXMO_CONTACTFILE="${SXMO_CONTACTFILE:-$XDG_CONFIG_HOME/sxmo/contacts.tsv}"
export SXMO_BLOCKFILE="${SXMO_BLOCKFILE:-$XDG_CONFIG_HOME/sxmo/block.tsv}"
export SXMO_BLOCKDIR="${SXMO_BLOCKDIR:-$XDG_DATA_HOME/sxmo/block}"
export SXMO_LOGDIR="${SXMO_LOGDIR:-$XDG_DATA_HOME/sxmo/modem}"
export SXMO_NOTIFDIR="${SXMO_NOTIFDIR:-$XDG_DATA_HOME/sxmo/notifications}"
export LANG="${LANG:-C.UTF-8}"
export LC_ALL="${LC_ALL:-C.UTF-8}"
export XMODIFIERS="${XMODIFIERS:-@im=fcitx}"
export GTK_IM_MODULE="${GTK_IM_MODULE:-fcitx}"
export QT_IM_MODULE="${QT_IM_MODULE:-fcitx}"
case ":${PATH:-}:" in
  *:/usr/share/sxmo/default_hooks:*) ;;
  *) export PATH="$XDG_CONFIG_HOME/sxmo/hooks:/usr/share/sxmo/default_hooks:${PATH:-/usr/local/bin:/usr/bin:/bin:/sbin:/usr/sbin}" ;;
esac

if [ -z "${DBUS_SESSION_BUS_ADDRESS:-}" ] && [ -r "$XDG_RUNTIME_DIR/dbus.bus" ]; then
  read -r DBUS_SESSION_BUS_ADDRESS < "$XDG_RUNTIME_DIR/dbus.bus" 2>/dev/null || true
  export DBUS_SESSION_BUS_ADDRESS
fi

# aliases aren't expanded in bash
# shellcheck disable=SC2039,SC3044
command -v shopt > /dev/null && shopt -s expand_aliases

alias dmenu="sxmo_dmenu.sh"
alias bemenu="sxmo_dmenu.sh"

if ! command -v sxmobar > /dev/null; then
  sxmobar() {
    sxmo_status.sh "$@"
  }
fi

confirm_menu() {
  printf "No\nYes\n" | \
    dmenu "$@" | \
    grep -q "Yes"
}

sxmo_log() {
  [ -f /tmp/bananarchy_ext_logging ] || return 0
  printf "%s %s: %s\n" "$(date +%H:%M:%S)" "${0##*/}" "$*" >> /tmp/sxmo.log 2>/dev/null || true
}

sxmo_debug() {
  [ -f /tmp/bananarchy_ext_logging ] || return 0
  if [ -n "$SXMO_DEBUG" ]; then
    printf "%s %s DEBUG: %s\n" "$(date +%H:%M:%S)" "${0##*/}" "$*" >> /tmp/sxmo.log 2>/dev/null || true
  fi
}

xdg_data_path() {
  filepath=$1
  instance_count=${2:-1}
  sep=${3:-" "}

  IFS=':'
  instance=0
  for dir in ${XDG_DATA_DIRS:-/usr/local/share:/usr/share}
  do
    if [ -e "$dir/$filepath" ]; then
      if [ "$instance" -ge "$instance_count" ] && [ "$instance_count" != "0" ]; then
        break
      fi
      if [ $instance -gt 0 ]; then
        printf '%b' "${sep}"
      fi
      printf '%s' "${dir}/${filepath}"
      instance=$((instance+1))
    fi
  done
}

sxmo_phone_key() {
  awk -v raw="${1:-}" '
    BEGIN {
      n = raw
      gsub(/[^0-9+*#]/, "", n)
      d = raw
      gsub(/[^0-9]/, "", d)
      if (length(d) >= 9 && (substr(n, 1, 1) == "+" || substr(d, 1, 1) == "0")) {
        print substr(d, length(d) - 8)
      } else if (length(d) > 0) {
        print d
      } else {
        gsub(/^[[:space:]]+|[[:space:]]+$/, "", raw)
        print raw
      }
    }
  '
}

sxmo_same_subscriber_phone() {
  awk -v rawA="${1:-}" -v rawB="${2:-}" '
    BEGIN {
      ta = rawA; gsub(/^[[:space:]]+|[[:space:]]+$/, "", ta)
      tb = rawB; gsub(/^[[:space:]]+|[[:space:]]+$/, "", tb)
      na = ta; gsub(/[^0-9+*#]/, "", na)
      nb = tb; gsub(/[^0-9+*#]/, "", nb)
      if (na == "" || nb == "") {
        exit (ta != "" && ta == tb) ? 0 : 1
      }
      if (na == nb) exit 0
      if (index(substr(na, 2), "+") > 0 || index(substr(nb, 2), "+") > 0) exit 1
      da = na; gsub(/[^0-9]/, "", da)
      db = nb; gsub(/[^0-9]/, "", db)
      if (length(da) < 8 || length(db) < 8) {
        exit (da != "" && da == db) ? 0 : 1
      }
      a_intl = (substr(na, 1, 1) == "+" || substr(da, 1, 2) == "00")
      b_intl = (substr(nb, 1, 1) == "+" || substr(db, 1, 2) == "00")
      ia = (substr(da, 1, 2) == "00") ? substr(da, 3) : da
      ib = (substr(db, 1, 2) == "00") ? substr(db, 3) : db
      if (a_intl && b_intl) {
        exit (ia == ib) ? 0 : 1
      }
      if (a_intl != b_intl) {
        intl = a_intl ? ia : ib
        nat = a_intl ? db : da
        if (length(nat) >= 9 && substr(nat, 1, 1) == "0") {
          sub_n = substr(nat, 2)
          if (length(sub_n) >= 8 && length(intl) > length(sub_n) &&
              substr(intl, length(intl) - length(sub_n) + 1) == sub_n) {
            exit 0
          }
        }
      }
      exit (da == db) ? 0 : 1
    }
  '
}

sxmo_resolve_sms_number() {
  _raw="${1:-}"
  case "$_raw" in
    ""|*+*+*) printf '%s\n' "$_raw"; return 0 ;;
  esac
  {
    if [ -d "${SXMO_LOGDIR:-}" ]; then
      for _d in "$SXMO_LOGDIR"/*; do
        [ -d "$_d" ] && printf '%s\n' "${_d##*/}"
      done
    fi
    if [ -r "${SXMO_CONTACTFILE:-}" ]; then
      awk -F'\t' '$1 != "" { print $1 }' "$SXMO_CONTACTFILE" 2>/dev/null || true
    fi
  } | awk -v raw="$_raw" '
    function same_sub(rawA, rawB,    ta, tb, na, nb, da, db, a_intl, b_intl, ia, ib, intl, nat, sub_n) {
      ta = rawA; gsub(/^[[:space:]]+|[[:space:]]+$/, "", ta)
      tb = rawB; gsub(/^[[:space:]]+|[[:space:]]+$/, "", tb)
      na = ta; gsub(/[^0-9+*#]/, "", na)
      nb = tb; gsub(/[^0-9+*#]/, "", nb)
      if (na == "" || nb == "") return (ta != "" && ta == tb)
      if (na == nb) return 1
      if (index(substr(na, 2), "+") > 0 || index(substr(nb, 2), "+") > 0) return 0
      da = na; gsub(/[^0-9]/, "", da)
      db = nb; gsub(/[^0-9]/, "", db)
      if (length(da) < 8 || length(db) < 8) return (da != "" && da == db)
      a_intl = (substr(na, 1, 1) == "+" || substr(da, 1, 2) == "00")
      b_intl = (substr(nb, 1, 1) == "+" || substr(db, 1, 2) == "00")
      ia = (substr(da, 1, 2) == "00") ? substr(da, 3) : da
      ib = (substr(db, 1, 2) == "00") ? substr(db, 3) : db
      if (a_intl && b_intl) return (ia == ib)
      if (a_intl != b_intl) {
        intl = a_intl ? ia : ib
        nat = a_intl ? db : da
        if (length(nat) >= 9 && substr(nat, 1, 1) == "0") {
          sub_n = substr(nat, 2)
          if (length(sub_n) >= 8 && length(intl) > length(sub_n) &&
              substr(intl, length(intl) - length(sub_n) + 1) == sub_n) {
            return 1
          }
        }
      }
      return (da == db)
    }
    BEGIN {
      best_plus = ""
      best_any = ""
    }
    {
      cand = $0
      gsub(/^[[:space:]]+|[[:space:]]+$/, "", cand)
      if (cand == "") next
      if (same_sub(raw, cand)) {
        if (substr(cand, 1, 1) == "+") {
          if (best_plus == "" || cand == raw) best_plus = cand
        } else if (best_any == "") {
          best_any = cand
        }
      }
    }
    END {
      if (best_plus != "") print best_plus
      else if (best_any != "") print best_any
      else print raw
    }
  '
}
