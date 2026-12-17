#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

export PATH="${XDG_CONFIG_HOME:-${HOME:-/home/user}/.config}/sxmo/hooks:/usr/share/sxmo/default_hooks:$PATH"

# include common definitions
# shellcheck source=configs/default_hooks/sxmo_hook_icons.sh
. sxmo_hook_icons.sh
# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh

if [ -z "$XDG_RUNTIME_DIR" ]; then
  echo "XDG_RUNTIME_DIR must be set" >&2
  exit 1
fi

# We use this directory to store states, so it must exist
mkdir -p "$XDG_RUNTIME_DIR/sxmo_calls"
HANGUP_FLAG="${SXMO_HANGUP_FLAG:-/tmp/sxmo_hangup_requested}"

stderr() {
  sxmo_log "$*"
}

cleanupnumber() {
  if pnc valid "$1"; then
    echo "$1"
    return
  fi

  REFORMATTED="$(pnc find ${DEFAULT_COUNTRY:+-c "$DEFAULT_COUNTRY"} "$1")"
  if [ -n "$REFORMATTED" ]; then
    echo "$REFORMATTED"
    return
  fi

  echo "$1"
}

is_recent_hangup_requested() {
  [ -f "$HANGUP_FLAG" ] || return 1
  _now="$(date +%s 2>/dev/null || echo 0)"
  _mt="$(stat -c %Y "$HANGUP_FLAG" 2>/dev/null || echo 0)"
  case "$_now:$_mt" in
    *[!0-9:]*)
      rm -f "$HANGUP_FLAG" 2>/dev/null || true
      return 1
      ;;
  esac
  if [ "$_now" -ge "$_mt" ] && [ "$((_now - _mt))" -le 8 ]; then
    return 0
  fi
  rm -f "$HANGUP_FLAG" 2>/dev/null || true
  return 1
}

checkforfinishedcalls() {
  exec 3<> "$XDG_RUNTIME_DIR/sxmo_modem.voicecalls.lock"
  flock -x 3
  #find all finished calls
  for FINISHEDCALLID in $(
    mmcli -m any --voice-list-calls |
    grep terminated |
    grep -oE "Call\/[0-9]+" |
    cut -d'/' -f2
  ); do
    FINISHEDNUMBER="$(sxmo_modemcall.sh vid_to_number "$FINISHEDCALLID")"
    FINISHEDNUMBER="$(cleanupnumber "$FINISHEDNUMBER")"
    mmcli -m any --voice-delete-call "$FINISHEDCALLID"

    rm -f "$XDG_RUNTIME_DIR/sxmo_calls/${FINISHEDCALLID}.monitoredcall"

    CONTACT="$(sxmo_contacts.sh --name-or-number "$FINISHEDNUMBER")"

    TIME="$(date +%FT%H:%M:%S%z)"
    mkdir -p "$SXMO_LOGDIR"
    if [ -f "$XDG_RUNTIME_DIR/sxmo_calls/${FINISHEDCALLID}.discardedcall" ]; then
      #this call was discarded
      STATE=discarded
      stderr "Discarded call from $FINISHEDNUMBER"
      printf %b "$TIME\tcall_finished\t$FINISHEDNUMBER\n" >> "$SXMO_LOGDIR/modemlog.tsv"
    elif [ -f "$XDG_RUNTIME_DIR/sxmo_calls/${FINISHEDCALLID}.pickedupcall" ]; then
      #this call was picked up
      STATE=pickedup
      stderr "Finished call from $FINISHEDNUMBER"
      printf %b "$TIME\tcall_finished\t$FINISHEDNUMBER\n" >> "$SXMO_LOGDIR/modemlog.tsv"
    elif [ -f "$XDG_RUNTIME_DIR/sxmo_calls/${FINISHEDCALLID}.hangedupcall" ] || is_recent_hangup_requested; then
      #this call was hung up by the user
      STATE=wehangedup
      stderr "Finished call from $FINISHEDNUMBER"
      printf %b "$TIME\tcall_finished\t$FINISHEDNUMBER\n" >> "$SXMO_LOGDIR/modemlog.tsv"
    elif [ -f "$XDG_RUNTIME_DIR/sxmo_calls/${FINISHEDCALLID}.initiatedcall" ]; then
      STATE=theyhangedup
      #this call was hung up by the contact
      stderr "Finished call from $FINISHEDNUMBER"
      printf %b "$TIME\tcall_finished\t$FINISHEDNUMBER\n" >> "$SXMO_LOGDIR/modemlog.tsv"
    elif [ -f "$XDG_RUNTIME_DIR/sxmo_calls/${FINISHEDCALLID}.blockedcall" ]; then
      STATE=muted
      mkdir -p "$SXMO_BLOCKDIR"
      stderr "Blocked call finished from $FINISHEDNUMBER"
      printf %b "$TIME\tcall_blocked\t$FINISHEDNUMBER\n" >> "$SXMO_BLOCKDIR/modemlog.tsv"
    elif [ -f "$XDG_RUNTIME_DIR/sxmo_calls/${FINISHEDCALLID}.mutedring" ]; then
      STATE=muted
      #this ring was muted up
      stderr "Muted ring from $FINISHEDNUMBER"
      printf %b "$TIME\tring_muted\t$FINISHEDNUMBER\n" >> "$SXMO_LOGDIR/modemlog.tsv"
    else
      #this is a missed call
      # Add a notification for every missed call
      STATE=missed

      NOTIFMSG="Missed call from $CONTACT ($FINISHEDNUMBER)"
      stderr "$NOTIFMSG"
      printf %b "$TIME\tcall_missed\t$FINISHEDNUMBER\n" >> "$SXMO_LOGDIR/modemlog.tsv"

      stderr "Invoking missed call hook (async)"
      sxmo_hook_missed_call.sh "$CONTACT" &

      sxmo_notifs.sh new \
        -g "incoming-call-$FINISHEDNUMBER" \
        "xcalllog" \
        "Missed $icon_phn $CONTACT ($FINISHEDNUMBER)"
    fi

    rm -f "$XDG_RUNTIME_DIR/sxmo_calls/${FINISHEDCALLID}."* 2>/dev/null || true

    # If it was the last call
    if ! sxmo_modemcall.sh list_active_calls | grep -q .; then
      # Cleanup
      sxmo_jobs.sh stop ringing
      killall -q -TERM bananarchy-melody sxmo_vibrate pw-play mpv 2>/dev/null || true
      rpids="$(pgrep -f '[s]xmo_hook_ring\.sh|[p]w-play.*ring|[m]pv.*ring' 2>/dev/null || true)"
      [ -n "$rpids" ] && kill -TERM $rpids 2>/dev/null || true
      rm -f "$XDG_RUNTIME_DIR/sxmo_calls/"* "$HANGUP_FLAG" 2>/dev/null || true
      if [ "$STATE" != muted ] && [ ! -f "$XDG_CONFIG_HOME/sxmo/.novibrate" ]; then
        sxmo_vibrate 600 &
      fi
      sxmo_jobs.sh stop incall_menu
      sxmo_jobs.sh stop proximity_lock
      if command -v xcallscreen >/dev/null 2>&1; then
        xcallscreen ended >/dev/null 2>&1 || true
      fi
      sxmo_hook_statusbar.sh state &

      if ! sxmo_modemaudio.sh reset_audio; then
        sxmo_notify_user.sh --urgency=critical "We failed to reset call audio"
      fi

      sxmo_hook_after_call.sh
    else
      # Or refresh the menu
      if ! sxmo_modemcall.sh list_active_calls | grep -q "ringing-in"; then
        sxmo_jobs.sh stop ringing
        killall -q -TERM bananarchy-melody sxmo_vibrate pw-play mpv 2>/dev/null || true
        rpids="$(pgrep -f '[s]xmo_hook_ring\.sh|[p]w-play.*ring|[m]pv.*ring' 2>/dev/null || true)"
        [ -n "$rpids" ] && kill -TERM $rpids 2>/dev/null || true
      fi
      sxmo_jobs.sh start incall_menu sxmo_modemcall.sh incall_menu
    fi
  done
}

checkforincomingcalls() {
  exec 3<> "$XDG_RUNTIME_DIR/sxmo_modem.voicecalls.lock"
  flock -x 3
  VOICECALLID="$(
    mmcli -m any --voice-list-calls -a |
    grep -Eo '[0-9]+ incoming \(ringing-in\)' |
    grep -Eo '[0-9]+'
  )"
  [ -z "$VOICECALLID" ] && return

  if [ -f "$XDG_RUNTIME_DIR/sxmo_calls/${VOICECALLID}.monitoredcall" ] || \
     [ -f "$XDG_RUNTIME_DIR/sxmo_calls/${VOICECALLID}.discardedcall" ] || \
     [ -f "$XDG_RUNTIME_DIR/sxmo_calls/${VOICECALLID}.hangedupcall" ] || \
     [ -f "$XDG_RUNTIME_DIR/sxmo_calls/${VOICECALLID}.blockedcall" ]; then
    return # prevent multiple rings or re-ringing a rejected call
  fi
  rm "$XDG_RUNTIME_DIR/sxmo_calls/$VOICECALLID."* 2>/dev/null # we cleanup all dangling event files
  touch "$XDG_RUNTIME_DIR/sxmo_calls/${VOICECALLID}.monitoredcall" #this signals that we handled the call

  # Determine the incoming phone number
  stderr "Incoming Call..."
  INCOMINGNUMBER=$(sxmo_modemcall.sh vid_to_number "$VOICECALLID")
  INCOMINGNUMBER="$(cleanupnumber "$INCOMINGNUMBER")"

  TIME="$(date +%FT%H:%M:%S%z)"
  if sxmo_hook_block_call.sh "$INCOMINGNUMBER" 2>/dev/null; then
    stderr "BLOCKED call from number: $VOICECALLID"
    mkdir -p "$SXMO_BLOCKDIR"
    touch "$XDG_RUNTIME_DIR/sxmo_calls/${VOICECALLID}.blockedcall"
    sxmo_modemcall.sh mute "$VOICECALLID"
    printf %b "$TIME\tcall_ring\t$INCOMINGNUMBER\n" >> "$SXMO_BLOCKDIR/modemlog.tsv"
  else
    stderr "Invoking ring hook (async)"
    CONTACTNAME=$(sxmo_contacts.sh --name-or-number "$INCOMINGNUMBER")
    if ! mmcli -m any -o "$VOICECALLID" -K 2>/dev/null | \
      grep -qE 'call\.properties\.state[[:space:]]*:[[:space:]]*(ringing-in|waiting)'; then
      rm -f "$XDG_RUNTIME_DIR/sxmo_calls/${VOICECALLID}."* 2>/dev/null || true
      return
    fi
    sxmo_jobs.sh start --group ringing sxmo_hook_ring.sh "$CONTACTNAME"

    mkdir -p "$SXMO_LOGDIR"
    printf %b "$TIME\tcall_ring\t$INCOMINGNUMBER\n" >> "$SXMO_LOGDIR/modemlog.tsv"

    if sxmo_state.sh get | grep -qE "screenoff|lock"; then
      sxmo_wm.sh display on >/dev/null 2>&1 || true
      sxmo_state.sh set unlock &
    fi

    if command -v xcallscreen >/dev/null 2>&1; then
      xcallscreen incoming "$VOICECALLID" "$INCOMINGNUMBER" >/dev/null 2>&1 || true
    fi

    sxmo_hook_statusbar.sh state &

    # If we already got an active call
    if sxmo_modemcall.sh list_active_calls \
      | grep -v ringing-in \
      | grep -q .; then
      # Refresh the incall menu
      sxmo_jobs.sh start incall_menu sxmo_modemcall.sh incall_menu
    elif ! command -v xcallscreen >/dev/null 2>&1; then
      # Or fire the incoming call menu
      sxmo_jobs.sh start incall_menu sxmo_modemcall.sh incoming_call_menu "$VOICECALLID"
    fi

    stderr "Call from number: $INCOMINGNUMBER (VOICECALLID: $VOICECALLID)"
  fi
}

# this function is called in the modem hook when the modem registers
checkforstucksms() {
  stuck_messages="$(mmcli -m any --messaging-list-sms)"
  if ! echo "$stuck_messages" | grep -q "^No sms messages were found"; then
    sxmo_notify_user.sh "WARNING: $(echo "$stuck_messages" | wc -l) stuck sms found.  Run sxmo_modem.sh checkforstucksms view to view or delete to delete."
    case "$1" in
      "delete")
        mmcli -m any --messaging-list-sms | while read -r line; do
          sms_number="$(echo "$line" | cut -d'/' -f6 | cut -d' ' -f1)"
          sxmo_log "Deleting sms $sms_number"
          mmcli -m any --messaging-delete-sms="$sms_number"
        done
        ;;
      "view")
        mmcli -m any --messaging-list-sms | while read -r line; do
          sms_number="$(echo "$line" | cut -d'/' -f6 | cut -d' ' -f1)"
          mmcli -m any -s "$sms_number" -K
        done
        ;;
    esac
  fi
}

merge_national_sms_folder() {
  _canon="${1:-}"
  case "$_canon" in
    +*) ;;
    *) return 0 ;;
  esac
  [ -d "$SXMO_LOGDIR" ] || return 0
  for _od in "$SXMO_LOGDIR"/0*; do
    [ -d "$_od" ] || continue
    _ob="${_od##*/}"
    [ "$_ob" = "$_canon" ] && continue
    if sxmo_same_subscriber_phone "$_canon" "$_ob"; then
      mkdir -p "$SXMO_LOGDIR/$_canon"
      if [ -f "$_od/sms.txt" ]; then
        cat "$_od/sms.txt" >> "$SXMO_LOGDIR/$_canon/sms.txt"
        rm -f "$_od/sms.txt"
      fi
      if [ -f "$_od/draft.txt" ] && [ ! -f "$SXMO_LOGDIR/$_canon/draft.txt" ]; then
        mv -f "$_od/draft.txt" "$SXMO_LOGDIR/$_canon/draft.txt" 2>/dev/null || rm -f "$_od/draft.txt"
      else
        rm -f "$_od/draft.txt" 2>/dev/null || true
      fi
      if [ -f "$SXMO_LOGDIR/modemlog.tsv" ]; then
        _tmp_log="$SXMO_LOGDIR/modemlog.tsv.merge.$$"
        awk -F'\t' -v OFS='\t' -v oldn="$_ob" -v newn="$_canon" '
          NF >= 3 && $3 == oldn { $3 = newn }
          { print }
        ' "$SXMO_LOGDIR/modemlog.tsv" > "$_tmp_log" 2>/dev/null && mv -f "$_tmp_log" "$SXMO_LOGDIR/modemlog.tsv" || rm -f "$_tmp_log"
      fi
      rmdir "$_od" 2>/dev/null || true
    fi
  done
}

checkfornewtexts() {
  exec 3<> "$XDG_RUNTIME_DIR/sxmo_modem.checkfornewtexts.lock"
  flock -x 3
  wait_parts=0
  while [ "$wait_parts" -lt 25 ]; do
    SMS_LIST="$(mmcli -m any --messaging-list-sms 2>/dev/null || true)"
    if printf "%s\n" "$SMS_LIST" | grep -qE '/SMS/[0-9]+ \(receiving\)'; then
      sleep 1
      wait_parts=$((wait_parts + 1))
    else
      break
    fi
  done
  if printf "%s\n" "$SMS_LIST" | grep -qE '/SMS/[0-9]+ \(receiving\)'; then
    (sleep 10 && sxmo_modem.sh checkfornewtexts) >/dev/null 2>&1 &
  fi
  TEXTIDS="$(
    printf "%s\n" "$SMS_LIST" |
    grep -Eo '/SMS/[0-9]+ \(received\)' |
    grep -Eo '[0-9]+'
  )"
  echo "$TEXTIDS" | grep -v . && return

  # Loop each textid received and read out the data into appropriate logfile
  for TEXTID in $TEXTIDS; do
    TEXTDATA="$(mmcli -m any -s "$TEXTID" -J)"
    # SMS with no TEXTID is an SMS WAP (I think). So skip.
    if [ -z "$TEXTDATA" ]; then
      stderr "Received an empty SMS (TEXTID: $TEXTID).  I will assume this is an MMS."
      printf %b "$(date +%FT%H:%M:%S%z)\tdebug_mms\tNULL\tEMPTY (TEXTID: $TEXTID)\n" >> "$SXMO_LOGDIR/modemlog.tsv"
      if [ -f "${SXMO_MMS_BASE_DIR:-"$HOME"/.mms/modemmanager}/mms" ]; then
        continue
      else
        stderr "WARNING: mmsdtng not found or unconfigured, treating as normal sms."
      fi
    fi
    TEXT="$(printf %s "$TEXTDATA" | jq -r .sms.content.text)"
    NUM="$(printf %s "$TEXTDATA" | jq -r .sms.content.number)"
    NUM="$(cleanupnumber "$NUM")"
    NUM="$(sxmo_resolve_sms_number "$NUM")"

    RAW_TS="$(printf %s "$TEXTDATA" | jq -r .sms.properties.timestamp)"
    RAW_TS_SPACE="$(printf %s "$RAW_TS" | sed -E 's/T/ /; s/(\.[0-9]+)?(Z|[+-][0-9]{2}:?[0-9]{2})$//')"
    TIME="$(date +%FT%H:%M:%S%z -d "$RAW_TS" 2>/dev/null || date +%FT%H:%M:%S%z -d "$RAW_TS_SPACE" 2>/dev/null || date +%FT%H:%M:%S%z)"
    MSG_EPOCH="$(date +%s -d "$RAW_TS" 2>/dev/null || date +%s -d "$RAW_TS_SPACE" 2>/dev/null || date +%s)"
    NOW_EPOCH="$(date +%s)"
    TSV_TEXT="$(printf "%s" "$TEXT" | tr '\t\r\n' '   ')"

    # Suppress VoLTE dual-registration duplicate MT-SMS deliveries
    DEDUP_FILE="${BANANARCHY_SMS_DEDUP_FILE:-$XDG_RUNTIME_DIR/bananarchy-sms-dedup.tsv}"
    DEDUP_WIN="${BANANARCHY_SMS_DEDUP_WINDOW_SEC:-120}"
    PEER_KEY="$(sxmo_phone_key "$NUM")"
    TXT_HASH="$(printf '%s' "$TEXT" | sha256sum | awk '{print $1}')"
    mkdir -p "$(dirname "$DEDUP_FILE")" 2>/dev/null || true
    DEDUP_PRUNED="$DEDUP_FILE.tmp.$$"
    IS_DUP_SMS=0
    if [ -r "$DEDUP_FILE" ]; then
      if awk -F'\t' -v OFS='\t' -v now="$NOW_EPOCH" -v win="$DEDUP_WIN" \
             -v mep="$MSG_EPOCH" -v pk="$PEER_KEY" -v th="$TXT_HASH" '
        BEGIN { dup = 0 }
        {
          if ((now + 0) - ($1 + 0) <= (win + 0) && ($1 + 0) <= (now + 0) + 5) {
            d = mep - $2
            if (d < 0) d = -d
            if ($3 == pk && $4 == th && d <= 5) dup = 1
            print $0
          }
        }
        END { exit dup ? 10 : 0 }
      ' "$DEDUP_FILE" > "$DEDUP_PRUNED"; then
        :
      elif [ "$?" -eq 10 ]; then
        IS_DUP_SMS=1
      fi
      mv -f "$DEDUP_PRUNED" "$DEDUP_FILE" 2>/dev/null || rm -f "$DEDUP_PRUNED"
    fi
    if [ "$IS_DUP_SMS" -eq 1 ]; then
      stderr "Duplicate text suppressed: $NUM (TEXTID: $TEXTID)"
      mmcli -m any --messaging-delete-sms="$TEXTID" >/dev/null 2>&1 || true
      continue
    fi
    printf "%s\t%s\t%s\t%s\n" "$NOW_EPOCH" "$MSG_EPOCH" "$PEER_KEY" "$TXT_HASH" >> "$DEDUP_FILE" 2>/dev/null || true

    if sxmo_hook_block_call.sh "$NUM" 2>/dev/null; then
      mkdir -p "$SXMO_BLOCKDIR/$NUM"
      stderr "BLOCKED text from number: $NUM (TEXTID: $TEXTID)"
      sxmo_hook_smslog.sh "recv" "$NUM" "$NUM" "$TIME" "$TEXT" >> "$SXMO_BLOCKDIR/$NUM/sms.txt"
      printf "%s\trecv_txt\t%s\t%s\n" "$TIME" "$NUM" "$TSV_TEXT" >> "$SXMO_BLOCKDIR/modemlog.tsv"
      if [ -p /tmp/dwm_plugin_sms.fifo ]; then
        printf "REFRESH\n" > /tmp/dwm_plugin_sms.fifo 2>/dev/null || true
      fi
      mmcli -m any --messaging-delete-sms="$TEXTID"
      continue
    fi

    if [ "$TEXT" = "--" ] && [ ! "$NUM" = "+223344556678" ]; then
      stderr "Text from $NUM (TEXTID: $TEXTID) with '--'.  I will assume this is an MMS."
      printf %b "$TIME\tdebug_mms\t$NUM\t$TEXT\n" >> "$SXMO_LOGDIR/modemlog.tsv"
      if [ -f "${SXMO_MMS_BASE_DIR:-"$HOME"/.mms/modemmanager}/mms" ]; then
        continue
      else
        stderr "WARNING: mmsdtng not found or unconfigured, treating as normal sms."
      fi
    fi

    merge_national_sms_folder "$NUM"
    mkdir -p "$SXMO_LOGDIR/$NUM"
    stderr "Text from number: $NUM (TEXTID: $TEXTID)"
    sxmo_hook_smslog.sh "recv" "$NUM" "$NUM" "$TIME" "$TEXT" >> "$SXMO_LOGDIR/$NUM/sms.txt"
    printf "%s\trecv_txt\t%s\t%s\n" "$TIME" "$NUM" "$TSV_TEXT" >> "$SXMO_LOGDIR/modemlog.tsv"
    sync
    if [ -p /tmp/dwm_plugin_sms.fifo ]; then
      printf "REFRESH\n" > /tmp/dwm_plugin_sms.fifo 2>/dev/null || true
    fi

    tries=1
    while ! mmcli -m any --messaging-delete-sms="$TEXTID"; do
      if [ $tries -gt 5 ]; then
        break
      fi
      echo "Failed to delete text $TEXTID. Will retry"
      sleep 3
      tries=$((tries + 1))
    done
    CONTACTNAME=$(sxmo_contacts.sh --name-or-number "$NUM")

    if [ -z "$SXMO_DISABLE_SMS_NOTIFS" ]; then
      sxmo_notifs.sh new \
        -g "incoming-message-$NUM" \
        "xsms tailtextlog '$NUM'" \
        "$CONTACTNAME: $TEXT"
    fi

    if sxmo_state.sh get | grep -q screenoff; then
      sxmo_state.sh set lock
    fi

    sxmo_hook_sms.sh "$CONTACTNAME" "$TEXT"
  done
}

sxmo_wakelock.sh lock sxmo_modem_used 30s
"$@"
sxmo_wakelock.sh unlock sxmo_modem_used
