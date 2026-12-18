#!/bin/sh
# Bananarchy network time synchronisation helper.
#
# chronyd resolves the pool name only when it starts and then waits up to
# minpoll 12 (4096 s) for the first measurement. If DNS was not ready at boot,
# its sources stay at "unknown address" and the clock is never set. This
# helper re-resolves the pool and requests an immediate burst when a network
# comes up, without shortening the long steady-state poll interval.
#
# Privileged chronyc commands work over chronyd's root-only Unix command
# socket even with cmdport 0, so no UDP command port is exposed.
# Runs as root; re-execs through doas -n when called from the X session.
set -u

SOCKET=/run/chrony/chronyd.sock
CHRONYC=/usr/bin/chronyc
RUNDIR=/run/bananarchy-time-sync
STAMP="$RUNDIR/last"
LOCK="$RUNDIR/lock"
# GPS-only mode: the user can select GNSS as the sole time source.  In that
# mode chronyd is stopped by bananarchy-gps-time-sync.sh and no NTP burst,
# source refresh or clock step may be issued from this helper.
TIME_SOURCE_FILE="${BANANARCHY_TIME_SOURCE_FILE:-/home/user/.config/sxmo/time_source}"
GPS_TIME_HELPER="${BANANARCHY_GPS_TIME_HELPER:-/usr/bin/bananarchy-gps-time-sync.sh}"
AIRPLANE_FLAG="${BANANARCHY_AIRPLANE_FLAG:-/run/bananarchy/airplane-mode}"
NTP_SERVERS_FILE="${BANANARCHY_NTP_SERVERS_FILE:-/etc/bananarchy/ntp-servers}"
CHRONY_SOURCES_FILE="${BANANARCHY_CHRONY_SOURCES_FILE:-/etc/chrony/sources.d/10-bananarchy-ntp.sources}"
HWCLOCK_CMD="${BANANARCHY_HWCLOCK:-hwclock}"
IP_CMD="${BANANARCHY_IP_CMD:-ip}"
# /proc/uptime is monotonic, so a multi-decade clock step cannot invalidate
# the stamp. Unsynchronised attempts are spaced 15 s apart; a synchronised
# clock only needs a source refresh every 5 min after a network change.
TRIGGER_MIN=15
REFRESH_MIN=300
WAIT_MAX=30
# NetworkManager emits several up/dns events per connection. DNS resolution
# runs before the lock is taken, so a slow boot retry cannot swallow the
# network-up event that would otherwise sync the clock immediately.
ATTEMPTS=8
BOOT_ATTEMPTS=30
SYNC_WAIT=15

# Host tests (and callers that already have privileges) can skip the doas hop.
case "${1:-}" in
  refresh-ui|get-server)
    ;;
  *)
    if [ "$(id -u)" != "0" ] && [ "${BANANARCHY_TIME_SYNC_NO_ESCALATION:-0}" != "1" ]; then
      exec doas -n "$0" "$@"
    fi
    ;;
esac

log() {
  printf 'bananarchy-time-sync: %s\n' "$*" >&2
}

time_source() {
  v="network"
  if [ -r "$TIME_SOURCE_FILE" ]; then
    read -r v < "$TIME_SOURCE_FILE" 2>/dev/null || v="network"
  fi
  case "$v" in gps) printf 'gps\n' ;; *) printf 'network\n' ;; esac
}

monotonic() {
  awk '{ printf "%d\n", $1 }' /proc/uptime
}

chronyc_cmd() {
  "$CHRONYC" -h "$SOCKET" "$@" >/dev/null 2>&1
}

wait_chronyd() {
  i=0
  while [ "$i" -lt "$WAIT_MAX" ]; do
    if [ -S "$SOCKET" ] && chronyc_cmd activity; then
      return 0
    fi
    sleep 1
    i=$((i + 1))
  done
  return 1
}

# chronyc activity reports how many configured sources are reachable or offline.
# Succeed as soon as at least one source has a resolved address so a partial
# DNS failure on a backup pool does not stall sync.
resolved() {
  "$CHRONYC" -h "$SOCKET" activity 2>/dev/null | awk '
    /^[0-9]+ sources online$/ { on = $1 }
    /^[0-9]+ sources offline$/ { off = $1 }
    /^[0-9]+ sources doing burst/ { burst += $1 }
    END { exit !(on + off + burst + 0 > 0) }
  '
}

synced() {
  ref="$("$CHRONYC" -h "$SOCKET" tracking 2>/dev/null |
    awk '/^Reference ID/ { print $4; exit }')"
  [ -n "$ref" ] && [ "$ref" != "00000000" ]
}

burst_done() {
  "$CHRONYC" -h "$SOCKET" activity 2>/dev/null | awk '
    /^[0-9]+ sources doing burst/ { b = $1 }
    END { exit !(b + 0 == 0) }
  '
}

wait_sync_complete() {
  wait_s="${BANANARCHY_SYNC_WAIT:-$SYNC_WAIT}"
  sleep_s="${BANANARCHY_TIME_SYNC_SLEEP:-1}"
  i=0
  while [ "$i" -lt "$wait_s" ]; do
    if synced && burst_done; then
      return 0
    fi
    sleep "$sleep_s"
    i=$((i + 1))
  done
  synced
}

refresh_statusbar() {
  # chronyd can step the clock by decades (e.g. from a 1970 RTC to network
  # time) or the user can switch timezones live. Republish desktop statusbar,
  # xlocker, 2720 cover display, and realign bananarchy-run-aligned immediately.
  su_cmd="${BANANARCHY_STATUS_REFRESH_CMD:-su}"
  if [ "$(id -u)" = "0" ]; then
    "$su_cmd" user -s /bin/sh -c '
      HOME=/home/user DISPLAY=:0 XDG_RUNTIME_DIR=/run/user/10000 \
      SXMO_WM=dwm SXMO_STATUS_NAME=default SXMO_STATE=/run/user/10000/sxmo.state \
      PATH=/usr/share/sxmo/default_hooks:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin \
      sxmo_hook_statusbar.sh refresh
    ' >/dev/null 2>&1 || true
  else
    HOME="${HOME:-/home/user}" DISPLAY="${DISPLAY:-:0}" \
    XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/10000}" \
    SXMO_WM=dwm SXMO_STATUS_NAME=default \
    SXMO_STATE="${SXMO_STATE:-/run/user/10000/sxmo.state}" \
    PATH="/usr/share/sxmo/default_hooks:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/usr/sbin:$PATH" \
    sxmo_hook_statusbar.sh refresh >/dev/null 2>&1 || true
  fi
  locker_fifo="${BANANARCHY_LOCKER_FIFO:-/tmp/dwm_plugin_locker.fifo}"
  if [ -p "$locker_fifo" ] || [ -f "$locker_fifo" ]; then
    timeout 1 sh -c 'printf "REFRESH_TIME\n" > "$1"' _ "$locker_fifo" >/dev/null 2>&1 || true
  fi
  coverctl="${BANANARCHY_COVERCTL:-/usr/bin/bananarchy-coverctl}"
  "$coverctl" REFRESH >/dev/null 2>&1 || true
  killall -q -USR1 bananarchy-run-aligned >/dev/null 2>&1 || true
  for _fifo in /tmp/dwm_plugin_alarm.fifo /tmp/dwm_plugin_calendar.fifo; do
    if [ -p "$_fifo" ]; then
      timeout 1 sh -c 'printf "REFRESH_TIME\n" > "$1"' _ "$_fifo" >/dev/null 2>&1 || true
    fi
  done
}

# refresh re-resolves pool names asynchronously. Keep retrying while DNS is
# still down; the boot caller allows a minute, later network events a few
# seconds. No stamp is written on failure, so the next event can retry.
wait_sources() {
  attempts="$1"
  i=0
  while [ "$i" -lt "$attempts" ]; do
    chronyc_cmd refresh
    resolved && return 0
    sleep 2
    i=$((i + 1))
  done
  return 1
}

trigger() {
  mode="${1:-network-up}"
  if [ -e "$AIRPLANE_FLAG" ]; then
    log "Airplane mode active; skipping NTP trigger"
    return 1
  fi
  if [ "$(time_source)" = "gps" ]; then
    log "GPS is the sole time source; skipping NTP"
    return 1
  fi
  attempts="$ATTEMPTS"
  [ "$mode" = "boot" ] && attempts="$BOOT_ATTEMPTS"
  wait_chronyd || {
    log "chronyd command socket not available"
    return 1
  }
  if ! wait_sources "$attempts"; then
    log "NTP pool names did not resolve yet"
    return 1
  fi
  mkdir -p "$RUNDIR" 2>/dev/null || return 1
  # Only the stamp/burst section is serialised: NetworkManager emits several
  # up/dns events per connection and a long DNS wait must not block them.
  exec 9>"$LOCK" || return 1
  flock -w 5 9 || return 1
  now="$(monotonic)"
  last=0
  [ -r "$STAMP" ] && last="$(cat "$STAMP" 2>/dev/null || echo 0)"
  case "$last" in ''|*[!0-9]*) last=0 ;; esac
  if [ "$mode" != "force" ] && [ "$mode" != "sync" ]; then
    if synced; then
      [ "$((now - last))" -lt "$REFRESH_MIN" ] && return 0
    else
      [ "$((now - last))" -lt "$TRIGGER_MIN" ] && return 0
    fi
  fi
  printf '%s\n' "$now" > "$STAMP" || return 1
  chronyc_cmd online
  if ! synced || [ "$mode" = "force" ] || [ "$mode" = "sync" ]; then
    chronyc_cmd burst 2/4 || log "chronyc burst failed"
  fi
  return 0
}

persist_rtc() {
  [ "${BANANARCHY_SKIP_HWCLOCK:-0}" = "1" ] && return 0
  if ! "$HWCLOCK_CMD" -w -u >/dev/null 2>&1; then
    log "failed to persist system clock to the UTC hardware RTC"
    return 1
  fi
}

get_ntp_server() {
  if [ -r "$NTP_SERVERS_FILE" ]; then
    val="$(head -n1 "$NTP_SERVERS_FILE" 2>/dev/null | tr -d '\r\n' || true)"
    if [ -n "$val" ]; then
      printf '%s\n' "$val"
      return 0
    fi
  fi
  printf 'default\n'
}

validate_ntp_host() {
  h="$1"
  [ -n "$h" ] && [ "${#h}" -le 253 ] || return 1
  case "$h" in
    -*) return 1 ;;
  esac
  printf '%s' "$h" | grep -qE '^[A-Za-z0-9][A-Za-z0-9._:-]*$' || return 1
  return 0
}

write_sources_for_server() {
  srv="$1"
  sdir="$(dirname "$CHRONY_SOURCES_FILE")"
  mkdir -p "$sdir" 2>/dev/null || return 1
  tmpf="$CHRONY_SOURCES_FILE.tmp.$$"
  if [ "$srv" = "default" ]; then
    {
      printf 'pool pool.ntp.org iburst offline minpoll 12 maxpoll 16\n'
      printf 'pool time.cloudflare.com iburst offline minpoll 12 maxpoll 16\n'
    } > "$tmpf" || { rm -f "$tmpf"; return 1; }
  else
    directive="server"
    case "$srv" in
      *pool*) directive="pool" ;;
    esac
    printf '%s %s iburst offline minpoll 12 maxpoll 16\n' "$directive" "$srv" > "$tmpf" || {
      rm -f "$tmpf"
      return 1
    }
  fi
  chmod 0644 "$tmpf" 2>/dev/null || true
  mv -f "$tmpf" "$CHRONY_SOURCES_FILE" || { rm -f "$tmpf"; return 1; }
  return 0
}

set_ntp_server() {
  srv="$(printf '%s' "${1:-}" | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')"
  [ -n "$srv" ] || { echo "Usage: $0 set-server <host|default>" >&2; return 2; }
  if [ "$srv" != "default" ] && ! validate_ntp_host "$srv"; then
    echo "Invalid NTP server: $srv" >&2
    return 1
  fi
  cdir="$(dirname "$NTP_SERVERS_FILE")"
  mkdir -p "$cdir" 2>/dev/null || return 1
  if [ "$srv" = "default" ]; then
    rm -f "$NTP_SERVERS_FILE" 2>/dev/null || true
  else
    tmpn="$NTP_SERVERS_FILE.tmp.$$"
    printf '%s\n' "$srv" > "$tmpn" && chmod 0644 "$tmpn" && mv -f "$tmpn" "$NTP_SERVERS_FILE" || {
      rm -f "$tmpn"
      return 1
    }
  fi
  write_sources_for_server "$srv" || return 1
  if [ -S "$SOCKET" ]; then
    chronyc_cmd reload sources || true
  fi
  if [ ! -e "$AIRPLANE_FLAG" ] && [ "$(time_source)" != "gps" ]; then
    if trigger force; then
      if wait_sync_complete; then
        chronyc_cmd makestep || true
        persist_rtc
        refresh_statusbar
      fi
    fi
  fi
  printf 'NTP server: %s\n' "$srv"
  return 0
}

network_down() {
  [ -S "$SOCKET" ] || return 0
  if ! "$IP_CMD" -4 route show default 2>/dev/null | grep -vq ' dev usb'; then
    chronyc_cmd offline || true
  fi
}

# Config -> Sync net time: force a burst and report when the clock is set.
sync_now() {
  if [ "$(time_source)" = "gps" ]; then
    # Config -> Sync net time must still give the user a result without
    # touching NTP when GNSS is the only configured source.
    "$GPS_TIME_HELPER" sync
    return $?
  fi
  if [ -e "$AIRPLANE_FLAG" ]; then
    echo "Network time unavailable: Airplane mode is enabled"
    return 1
  fi
  if ! trigger sync; then
    echo "Network time unavailable: chronyd or DNS is not ready"
    return 1
  fi
  if wait_sync_complete; then
    chronyc_cmd makestep || true
    persist_rtc
    refresh_statusbar
    printf 'Network time synced: %s\n' "$(date -u '+%Y-%m-%d %H:%M:%S UTC')"
    return 0
  fi
  echo "Network time not confirmed yet; retry when the network is up"
  return 1
}

case "${1:-status}" in
  boot|network-up)
    if [ -e "$AIRPLANE_FLAG" ]; then
      exit 0
    fi
    if [ "$(time_source)" = "gps" ]; then
      [ "${1:-}" = "boot" ] && "$GPS_TIME_HELPER" boot >/dev/null 2>&1 || true
      exit 0
    fi
    if trigger "$1" && wait_sync_complete; then
      chronyc_cmd makestep || true
      persist_rtc
      refresh_statusbar
    elif [ "$1" = boot ] && [ ! -e "$AIRPLANE_FLAG" ] && [ "$(time_source)" != gps ]; then
      # Independent boot fallback without changing the configured source list.
      for server in time.google.com time.nist.gov; do
        [ ! -e "$AIRPLANE_FLAG" ] && [ "$(time_source)" != gps ] || break
        chronyc_cmd add server "$server" iburst || continue
        chronyc_cmd online
        if wait_sync_complete; then
          chronyc_cmd makestep || true
          persist_rtc
          refresh_statusbar
          break
        fi
      done
    fi
    ;;
  network-down)
    network_down
    ;;
  force)
    if [ -e "$AIRPLANE_FLAG" ]; then
      exit 0
    fi
    if [ "$(time_source)" = "gps" ]; then
      "$GPS_TIME_HELPER" sync && refresh_statusbar
      exit $?
    fi
    if trigger force; then
      if wait_sync_complete; then
        chronyc_cmd makestep || true
        persist_rtc
      fi
      refresh_statusbar
    fi
    ;;
  sync)
    sync_now
    exit $?
    ;;
  get-server)
    get_ntp_server
    ;;
  set-server)
    set_ntp_server "${2:-}"
    exit $?
    ;;
  set-manual)
    # Accept local wall time only, with strict round-trip validation.
    value="${2:-}"
    printf '%s\n' "$value" | grep -Eq '^20[0-9]{2}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}$' || exit 2
    [ "$(date -d "$value" '+%Y-%m-%d %H:%M' 2>/dev/null)" = "$value" ] || exit 2
    date -s "$value" >/dev/null || exit 1
    if ! persist_rtc; then
      echo "System time was set, but the hardware clock could not be saved; it may reset after reboot" >&2
      exit 1
    fi
    refresh_statusbar
    ;;
  refresh-ui)
    refresh_statusbar
    ;;
  status)
    if [ ! -S "$SOCKET" ]; then
      echo "chronyd command socket absent"
      exit 1
    fi
    "$CHRONYC" -h "$SOCKET" tracking
    "$CHRONYC" -h "$SOCKET" sources
    ;;
  *)
    echo "usage: $0 boot|network-up|network-down|force|sync|get-server|set-server|refresh-ui|status" >&2
    exit 2
    ;;
esac
exit 0
