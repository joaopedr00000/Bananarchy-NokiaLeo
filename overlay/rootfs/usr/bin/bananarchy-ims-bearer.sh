#!/bin/sh
# Bananarchy dedicated IMS APN (QMI WDS + RmNet / WWAN) bearer helper.
set -eu

ACTION="${1:-up}"
APN="${2:-ims}"
REQ_IP_FAMILY="${3:-auto}"
WDS_PROFILE="${4:-}"
STATE_DIR="${BANANARCHY_IMS_STATE_DIR:-/run/bananarchy/ims}"
SYS_CLASS_NET="${BANANARCHY_SYS_CLASS_NET:-/sys/class/net}"
PROC_SYS_NET="${BANANARCHY_PROC_SYS_NET:-/proc/sys/net}"
QMICLI_BIN="${BANANARCHY_QMICLI_BIN:-qmicli}"
IMSCTL_BIN="${BANANARCHY_IMSCTL_BIN:-bananarchy-imsctl}"
BEARER_ENV="$STATE_DIR/bearer.env"
mkdir -p "$STATE_DIR"

if [ -n "${BANANARCHY_MOCK_BEARER_IP:-}" ]; then
  MOCK_IF="${BANANARCHY_MOCK_BEARER_IFACE:-wwan1}"
  MOCK_FAM=4
  case "$BANANARCHY_MOCK_BEARER_IP" in
    *:*) MOCK_FAM=6 ;;
  esac
  if [ "$ACTION" = "up" ]; then
    cat >"$BEARER_ENV" <<EOF
IFACE=$MOCK_IF
IP=$BANANARCHY_MOCK_BEARER_IP
IP_FAMILY=$MOCK_FAM
EOF
    printf "IFACE=%s\nIP=%s\nIP_FAMILY=%s\n" "$MOCK_IF" "$BANANARCHY_MOCK_BEARER_IP" "$MOCK_FAM"
  else
    rm -f "$BEARER_ENV"
    printf "IFACE=\nIP=\nIP_FAMILY=\n"
  fi
  exit 0
fi

find_qmi_dev() {
  if [ -n "${BANANARCHY_IMS_QMI_DEV:-}" ]; then
    printf '%s\n' "$BANANARCHY_IMS_QMI_DEV"
    return 0
  fi
  for d in /dev/wwan0qmi0 /dev/cdc-wdm0 qrtr://0; do
    if [ "$d" = "qrtr://0" ] || [ -e "$d" ]; then
      printf '%s\n' "$d"
      return 0
    fi
  done
  return 1
}

run_qmicli_raw() {
  _dev="$1"
  _proxy="$2"
  shift 2
  _wds_preload=""
  if [ -n "${BANANARCHY_WDS_BIND_LIB:-}" ]; then
    _wds_preload="$BANANARCHY_WDS_BIND_LIB"
  elif [ -z "${BANANARCHY_QMICLI_BIN:-}" ] && [ -r /usr/lib/libmm-wds-bind.so ]; then
    _wds_preload="/usr/lib/libmm-wds-bind.so"
  fi
  if [ -n "$_wds_preload" ] && [ -r "$_wds_preload" ]; then
    LD_PRELOAD="${_wds_preload}${LD_PRELOAD:+:$LD_PRELOAD}" \
      timeout 6 "$QMICLI_BIN" ${_proxy:+$_proxy} -d "$_dev" "$@"
  else
    timeout 6 "$QMICLI_BIN" ${_proxy:+$_proxy} -d "$_dev" "$@"
  fi
}

detect_proxy_flag() {
  _dev="$1"
  [ -n "$_dev" ] && command -v "$QMICLI_BIN" >/dev/null 2>&1 || return 0
  if timeout 3 "$QMICLI_BIN" --silent -p -d "$_dev" --wds-noop >/dev/null 2>&1; then
    printf '%s\n' "-p"
  fi
}

extract_cid() {
  sed -n "s/.*CID:[[:space:]]*'\([0-9][0-9]*\)'.*/\1/p" | head -n1
}

extract_handle() {
  sed -n "s/.*Packet data handle:[[:space:]]*'\([0-9][0-9]*\)'.*/\1/p" | head -n1
}

ipv6_prefix64() {
  _raw="$1"
  [ -n "$_raw" ] || return 0
  printf '%s\n' "$_raw" | awk '
    {
      s = tolower($0)
      gsub(/^[[:space:]\[]+|[[:space:]\]]+$/, "", s)
      sub(/\/.*/, "", s)
      if (s == "" || index(s, ":::") > 0) exit 1
      pos = index(s, "::")
      if (pos > 0) {
        left = substr(s, 1, pos - 1)
        right = substr(s, pos + 2)
        if (index(right, "::") > 0) exit 1
        nl = (left != "") ? split(left, lg, ":") : 0
        nr = (right != "") ? split(right, rg, ":") : 0
        if (nl + nr > 8) exit 1
        k = 1
        for (i = 1; i <= nl; i++) g[k++] = lg[i]
        for (i = 1; i <= 8 - nl - nr; i++) g[k++] = "0"
        for (i = 1; i <= nr; i++) g[k++] = rg[i]
      } else {
        n = split(s, g, ":")
        if (n != 8) exit 1
      }
      for (i = 1; i <= 8; i++) {
        if (g[i] !~ /^[0-9a-f]{1,4}$/) exit 1
        sub(/^0+/, "", g[i])
        if (g[i] == "") g[i] = "0"
      }
      end = 4
      while (end > 1 && g[end] == "0") end--
      if (end == 1 && g[1] == "0") {
        print "::/64"
        exit 0
      }
      out = g[1]
      for (i = 2; i <= end; i++) out = out ":" g[i]
      print out "::/64"
    }
  ' 2>/dev/null || true
}

cleanup_table_204_rules() {
  _fam="$1"
  command -v ip >/dev/null 2>&1 || return 0
  _seen=""
  for _src in $(ip "$_fam" rule show 2>/dev/null | awk '/lookup 204/ && /^204:/ {
    for (i = 1; i <= NF; i++) {
      if ($i == "from" && (i + 1) <= NF) {
        print $(i + 1)
        break
      }
    }
  }' 2>/dev/null || true); do
    [ -n "$_src" ] || continue
    case " $_seen " in
      *" $_src "*) continue ;;
    esac
    _seen="$_seen $_src"
    if [ "$_fam" = "-6" ]; then
      ip -6 rule del from "$_src" table 204 >/dev/null 2>&1 || true
    else
      ip rule del from "$_src" table 204 >/dev/null 2>&1 || true
    fi
  done
}

use_imsctl() {
  if [ -z "${BANANARCHY_IMSCTL_BIN:-}" ] && [ -n "${BANANARCHY_QMICLI_BIN:-}" ]; then
    return 1
  fi
  command -v "$IMSCTL_BIN" >/dev/null 2>&1
}

run_wds_start_param() {
  _param="$1"
  if [ -n "$CUR_CID" ]; then
    START_OUT="$(run_qmicli_raw "$QMI_DEV" "$PROXY_FLAG" \
      --client-cid="$CUR_CID" --wds-start-network="$_param" \
      --client-no-release-cid 2>&1 || true)"
  else
    START_OUT="$(run_qmicli_raw "$QMI_DEV" "$PROXY_FLAG" \
      --wds-start-network="$_param" \
      --client-no-release-cid 2>&1 || true)"
    CUR_CID="$(printf '%s\n' "$START_OUT" | extract_cid || true)"
  fi
  CUR_HANDLE="$(printf '%s\n' "$START_OUT" | extract_handle || true)"
}

fetch_wds_pcscf() {
  _fam="$1"
  _key="PCSCF_V4"
  [ "$_fam" = "ipv6" ] && _key="PCSCF_V6"
  use_imsctl || return 0
  _pc_out="$(timeout 4 "$IMSCTL_BIN" wds-get-pcscf "$_fam" 2>/dev/null || true)"
  _pc_val="$(printf '%s\n' "$_pc_out" | sed -n "s/^${_key}=//p" | head -n1 | tr -d " '\r")"
  [ -n "$_pc_val" ] || \
    _pc_val="$(printf '%s\n' "$_pc_out" | sed -n 's/^PCSCF=//p' | head -n1 | tr -d " '\r")"
  printf '%s\n' "$_pc_val"
}

stop_wds_session() {
  _dev="$1"
  _proxy="$2"
  _handle="$3"
  _cid="$4"
  [ -n "$_dev" ] && command -v "$QMICLI_BIN" >/dev/null 2>&1 || return 0
  if [ -n "$_handle" ] && [ -n "$_cid" ]; then
    if ! run_qmicli_raw "$_dev" "$_proxy" --client-cid="$_cid" --wds-stop-network="$_handle" >/dev/null 2>&1; then
      run_qmicli_raw "$_dev" "$_proxy" --client-cid="$_cid" --wds-noop >/dev/null 2>&1 || true
    fi
  elif [ -n "$_cid" ]; then
    run_qmicli_raw "$_dev" "$_proxy" --client-cid="$_cid" --wds-noop >/dev/null 2>&1 || true
  elif [ -n "$_handle" ]; then
    run_qmicli_raw "$_dev" "$_proxy" --wds-stop-network="$_handle" >/dev/null 2>&1 || true
  fi
}

cleanup_existing_bearer() {
  if [ ! -r "$BEARER_ENV" ]; then
    return 0
  fi
  (
    IFACE=""
    IP=""
    PREFIX_CIDR=""
    IP_FAMILY=""
    HANDLE=""
    CID=""
    QMI_DEV=""
    PROXY_FLAG=""
    # shellcheck disable=SC1090
    . "$BEARER_ENV" 2>/dev/null || true
    if [ -n "${QMI_DEV:-}" ]; then
      stop_wds_session "$QMI_DEV" "${PROXY_FLAG:-}" "${HANDLE:-}" "${CID:-}"
    fi
    if [ -n "${IFACE:-}" ] && [ "$IFACE" != "wwan0" ] && [ "$IFACE" != "rmnet_data0" ] && \
       [ -e "$SYS_CLASS_NET/$IFACE" ] && command -v ip >/dev/null 2>&1; then
      cleanup_table_204_rules -6
      cleanup_table_204_rules -4
      if [ -n "${PREFIX_CIDR:-}" ]; then
        case "$PREFIX_CIDR" in
          *:*) ip -6 rule del from "$PREFIX_CIDR" table 204 >/dev/null 2>&1 || true ;;
        esac
      fi
      if [ -n "${IP:-}" ]; then
        case "$IP" in
          *:*) ip -6 rule del from "${IP}/128" table 204 >/dev/null 2>&1 || true ;;
          *) ip rule del from "${IP}/32" table 204 >/dev/null 2>&1 || true ;;
        esac
      fi
      ip -6 route flush table 204 >/dev/null 2>&1 || true
      ip route flush table 204 >/dev/null 2>&1 || true
      ip -6 addr flush dev "$IFACE" >/dev/null 2>&1 || true
      ip addr flush dev "$IFACE" >/dev/null 2>&1 || true
    fi
    rm -f "$BEARER_ENV"
  )
}

if [ "$ACTION" = "down" ]; then
  cleanup_existing_bearer
  printf "IFACE=\nIP=\nIP_FAMILY=\n"
  exit 0
fi

IFACE="${BANANARCHY_IMS_NET_IFACE:-wwan1}"
if [ ! -e "$SYS_CLASS_NET/$IFACE" ] && [ -e "$SYS_CLASS_NET/rmnet_data1" ]; then
  IFACE="rmnet_data1"
fi

# Never hijack ModemManager's primary mobile-data netdev (wwan0 / rmnet_data0) for IMS.
if [ "$IFACE" = "wwan0" ] || [ "$IFACE" = "rmnet_data0" ]; then
  printf "IFACE=\nIP=\nIP_FAMILY=\n"
  exit 1
fi

QMI_DEV="$(find_qmi_dev || true)"
cleanup_existing_bearer

if [ ! -e "$SYS_CLASS_NET/$IFACE" ] && [ -n "$QMI_DEV" ] && command -v "$QMICLI_BIN" >/dev/null 2>&1; then
  timeout 3 "$QMICLI_BIN" --silent -pd "$QMI_DEV" \
    --dpm-open-port="hw-data-ep-type=bam-dmux,hw-data-ep-iface-number=2,hw-data-rx-id=2,hw-data-tx-id=2" \
    >/dev/null 2>&1 || true
  _w=0
  while [ "$_w" -lt 20 ] && [ ! -e "$SYS_CLASS_NET/$IFACE" ]; do
    sleep 0.1
    _w=$((_w + 1))
  done
fi

if [ ! -e "$SYS_CLASS_NET/$IFACE" ]; then
  rm -f "$BEARER_ENV"
  printf "IFACE=\nIP=\nIP_FAMILY=\n"
  exit 1
fi

if [ -z "$QMI_DEV" ] || ! command -v "$QMICLI_BIN" >/dev/null 2>&1; then
  printf "IFACE=\nIP=\nIP_FAMILY=\n"
  exit 1
fi

PROXY_FLAG="$(detect_proxy_flag "$QMI_DEV")"

case "$REQ_IP_FAMILY" in
  6|v6|V6|ipv6|IPv6) FAM_TRY_LIST="ipv6" ;;
  4|v4|V4|ipv4|IPv4) FAM_TRY_LIST="ipv4" ;;
  *) FAM_TRY_LIST="ipv6 ipv4" ;;
esac

IP=""
PREFIX_CIDR=""
GW=""
PCSCF=""
IP_FAMILY=""
HANDLE=""
CID=""

for TRY_FAM in $FAM_TRY_LIST; do
  CUR_CID=""
  CUR_HANDLE=""
  CUR_PROF="$WDS_PROFILE"

  if use_imsctl; then
    _ens_out="$(timeout 4 "$IMSCTL_BIN" wds-ensure-profile "$APN" "${CUR_PROF:-0}" "$TRY_FAM" 2>/dev/null || true)"
    _ens_prof="$(printf '%s\n' "$_ens_out" | sed -n 's/^WDS_PROFILE=//p' | head -n1 | tr -d " '\r")"
    case "$_ens_prof" in
      ''|*[!0-9]*|0) ;;
      *) CUR_PROF="$_ens_prof" ;;
    esac
  fi

  if [ "$IFACE" = "wwan1" ]; then
    BIND_OUT="$(run_qmicli_raw "$QMI_DEV" "$PROXY_FLAG" \
      --wds-bind-mux-data-port="mux-id=2,ep-type=bam-dmux,ep-iface-number=2" \
      --client-no-release-cid 2>&1 || true)"
    CUR_CID="$(printf '%s\n' "$BIND_OUT" | extract_cid || true)"
    if [ -z "$CUR_CID" ] || printf '%s\n' "$BIND_OUT" | grep -qi 'error:'; then
      if [ -n "$CUR_CID" ]; then
        run_qmicli_raw "$QMI_DEV" "$PROXY_FLAG" --client-cid="$CUR_CID" --wds-noop >/dev/null 2>&1 || true
        CUR_CID=""
      fi
      BIND_OUT="$(run_qmicli_raw "$QMI_DEV" "$PROXY_FLAG" \
        --wds-bind-data-port="a2-mux-rmnet2" --client-no-release-cid 2>&1 || true)"
      CUR_CID="$(printf '%s\n' "$BIND_OUT" | extract_cid || true)"
    fi
  fi

  if [ -n "$CUR_CID" ]; then
    FAM_OUT="$(run_qmicli_raw "$QMI_DEV" "$PROXY_FLAG" \
      --client-cid="$CUR_CID" --wds-set-ip-family="$TRY_FAM" --client-no-release-cid 2>&1 || true)"
  else
    FAM_OUT="$(run_qmicli_raw "$QMI_DEV" "$PROXY_FLAG" \
      --wds-set-ip-family="$TRY_FAM" --client-no-release-cid 2>&1 || true)"
    CUR_CID="$(printf '%s\n' "$FAM_OUT" | extract_cid || true)"
  fi

  case "$CUR_PROF" in
    ''|*[!0-9]*|0)
      run_wds_start_param "apn=$APN,ip-type=$TRY_FAM"
      ;;
    *)
      run_wds_start_param "3gpp-profile=$CUR_PROF,ip-type=$TRY_FAM"
      if [ -z "$CUR_HANDLE" ]; then
        run_wds_start_param "apn=$APN,ip-type=$TRY_FAM"
      fi
      ;;
  esac

  if [ -n "$CUR_HANDLE" ]; then
    if [ -n "$CUR_CID" ]; then
      SETTINGS="$(run_qmicli_raw "$QMI_DEV" "$PROXY_FLAG" \
        --client-cid="$CUR_CID" --wds-get-current-settings \
        --client-no-release-cid 2>/dev/null || true)"
    else
      SETTINGS="$(run_qmicli_raw "$QMI_DEV" "$PROXY_FLAG" \
        --wds-get-current-settings --client-no-release-cid 2>/dev/null || true)"
      CUR_CID="$(printf '%s\n' "$SETTINGS" | extract_cid || true)"
    fi

    if [ "$TRY_FAM" = "ipv6" ]; then
      RAW_IP6="$(printf '%s\n' "$SETTINGS" | sed -n "s/.*IPv6 address:[[:space:]]*//p" | head -n1 | tr -d " '\r")"
      CUR_IP="${RAW_IP6%%/*}"
      CUR_PFX="${RAW_IP6#*/}"
      if [ -z "$CUR_PFX" ] || [ "$CUR_PFX" = "$RAW_IP6" ]; then
        CUR_PFX=64
      else
        case "$CUR_PFX" in
          *[!0-9]*) CUR_PFX=64 ;;
        esac
      fi
      RAW_GW6="$(printf '%s\n' "$SETTINGS" | sed -n "s/.*IPv6 gateway address:[[:space:]]*//p" | head -n1 | tr -d " '\r")"
      CUR_GW="${RAW_GW6%%/*}"
      CUR_PCSCF="$(printf '%s\n' "$SETTINGS" | sed -n "s/.*P-CSCF IPv6 address:[[:space:]]*//p" | head -n1 | tr -d " '\r")"
      [ -n "$CUR_PCSCF" ] || \
        CUR_PCSCF="$(printf '%s\n' "$SETTINGS" | sed -n "s/.*P-CSCF.*:[[:space:]]*//p" | grep ':' | head -n1 | tr -d " '\r" || true)"

      if [ -n "$CUR_IP" ]; then
        [ -n "$CUR_PCSCF" ] || CUR_PCSCF="$(fetch_wds_pcscf ipv6 || true)"
        for _kn in disable_ipv6 accept_ra use_tempaddr; do
          if [ -w "$PROC_SYS_NET/ipv6/conf/$IFACE/$_kn" ]; then
            printf '0\n' > "$PROC_SYS_NET/ipv6/conf/$IFACE/$_kn" 2>/dev/null || true
          fi
        done
        CUR_NET64="$(ipv6_prefix64 "$CUR_IP")"
        CUR_RULE_SRC="${CUR_IP}/${CUR_PFX}"
        if [ "$CUR_PFX" = "64" ] && [ -n "$CUR_NET64" ]; then
          CUR_RULE_SRC="$CUR_NET64"
        fi
        if command -v ip >/dev/null 2>&1; then
          ip link set dev "$IFACE" up >/dev/null 2>&1 || true
          ip -6 addr replace "${CUR_IP}/${CUR_PFX}" dev "$IFACE" nodad >/dev/null 2>&1 || \
            ip -6 addr replace "${CUR_IP}/${CUR_PFX}" dev "$IFACE" >/dev/null 2>&1 || true
          cleanup_table_204_rules -6
          ip -6 rule del from "$CUR_RULE_SRC" table 204 >/dev/null 2>&1 || true
          ip -6 rule del from "${CUR_IP}/128" table 204 >/dev/null 2>&1 || true
          if [ -n "$CUR_GW" ]; then
            ip -6 route replace default via "$CUR_GW" dev "$IFACE" table 204 >/dev/null 2>&1 || \
              ip -6 route replace default dev "$IFACE" table 204 >/dev/null 2>&1 || true
          else
            ip -6 route replace default dev "$IFACE" table 204 >/dev/null 2>&1 || true
          fi
          ip -6 rule add from "$CUR_RULE_SRC" table 204 pref 204 >/dev/null 2>&1 || true
        fi
        IP="$CUR_IP"
        PREFIX_CIDR="$CUR_RULE_SRC"
        GW="$CUR_GW"
        PCSCF="$CUR_PCSCF"
        IP_FAMILY="6"
        HANDLE="$CUR_HANDLE"
        CID="$CUR_CID"
        break
      fi
    else
      CUR_IP="$(printf '%s\n' "$SETTINGS" | sed -n "s/.*IPv4 address:[[:space:]]*//p" | head -n1 | tr -d " '\r")"
      CUR_GW="$(printf '%s\n' "$SETTINGS" | sed -n "s/.*IPv4 gateway address:[[:space:]]*//p" | head -n1 | tr -d " '\r")"
      CUR_PCSCF="$(printf '%s\n' "$SETTINGS" | sed -n "s/.*P-CSCF IPv4 address:[[:space:]]*//p" | head -n1 | tr -d " '\r")"
      if [ -n "$CUR_IP" ]; then
        [ -n "$CUR_PCSCF" ] || CUR_PCSCF="$(fetch_wds_pcscf ipv4 || true)"
        if command -v ip >/dev/null 2>&1; then
          ip link set dev "$IFACE" up >/dev/null 2>&1 || true
          ip addr replace "${CUR_IP}/32" dev "$IFACE" >/dev/null 2>&1 || true
          ip rule del from "${CUR_IP}/32" table 204 >/dev/null 2>&1 || true
          if [ -n "$CUR_GW" ]; then
            ip route replace default via "$CUR_GW" dev "$IFACE" onlink table 204 >/dev/null 2>&1 || \
              ip route replace default dev "$IFACE" table 204 >/dev/null 2>&1 || true
          else
            ip route replace default dev "$IFACE" table 204 >/dev/null 2>&1 || true
          fi
          ip rule add from "${CUR_IP}/32" table 204 pref 204 >/dev/null 2>&1 || true
        fi
        IP="$CUR_IP"
        GW="$CUR_GW"
        PCSCF="$CUR_PCSCF"
        IP_FAMILY="4"
        HANDLE="$CUR_HANDLE"
        CID="$CUR_CID"
        break
      fi
    fi
  fi

  stop_wds_session "$QMI_DEV" "$PROXY_FLAG" "$CUR_HANDLE" "$CUR_CID"
done

if [ -n "$IP" ]; then
  cat >"$BEARER_ENV" <<EOF
IFACE=$IFACE
IP=${IP:-}
PREFIX_CIDR=${PREFIX_CIDR:-}
IP_FAMILY=${IP_FAMILY:-}
GW=${GW:-}
PCSCF=${PCSCF:-}
HANDLE=${HANDLE:-}
CID=${CID:-}
QMI_DEV=$QMI_DEV
PROXY_FLAG=$PROXY_FLAG
EOF
else
  rm -f "$BEARER_ENV"
fi
printf "IFACE=%s\nIP=%s\nIP_FAMILY=%s\nPCSCF=%s\n" \
  "$IFACE" "${IP:-}" "${IP_FAMILY:-}" "${PCSCF:-}"
[ -n "$IP" ] && exit 0 || exit 1
