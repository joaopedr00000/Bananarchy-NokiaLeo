#!/bin/sh
# Build the compiled idle daemons for nokia-beatles and related MSM8909 targets.
set -eu

BASE_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SRC_DIR="$BASE_DIR/src/bananarchy-daemons"
PREBUILT="$BASE_DIR/prebuilt/bananarchy-daemons/usr/bin"
OVERLAY="$BASE_DIR/overlay/rootfs/usr/bin"
NAMES="bananarchy-lid bananarchy-cover-idle bananarchy-volume-keys bananarchy-dsds bananarchy-modemmonitor bananarchy-soundmonitor bananarchy-notifmonitor bananarchy-run-aligned bananarchy-session-loop bananarchy-imsctl bananarchy-imsd bananarchy-blackboxd"

check_artifacts() {
  for name in $NAMES; do
    prebuilt="$PREBUILT/$name"
    overlay="$OVERLAY/$name"
    [ -x "$prebuilt" ] || {
      echo "[!] missing compiled daemon: $prebuilt" >&2
      return 1
    }
    [ -x "$overlay" ] || {
      echo "[!] missing overlay daemon: $overlay" >&2
      return 1
    }
    cmp -s "$prebuilt" "$overlay" || {
      echo "[!] compiled daemon drift: $name" >&2
      return 1
    }
    if [ "$(head -c 4 "$prebuilt" | od -An -tx1 | tr -d ' \n')" != "7f454c46" ]; then
      echo "[!] $name is not an ELF binary" >&2
      return 1
    fi
    if ! readelf -h "$prebuilt" 2>/dev/null | grep -q 'Machine:.*ARM'; then
      echo "[!] $name is not an ARM binary" >&2
      return 1
    fi
  done
  PREBUILT_LIB="$BASE_DIR/prebuilt/bananarchy-daemons/usr/lib/libmm-wds-bind.so"
  OVERLAY_LIB="$BASE_DIR/overlay/rootfs/usr/lib/libmm-wds-bind.so"
  [ -f "$PREBUILT_LIB" ] || {
    echo "[!] missing compiled library: $PREBUILT_LIB" >&2
    return 1
  }
  [ -f "$OVERLAY_LIB" ] || {
    echo "[!] missing overlay library: $OVERLAY_LIB" >&2
    return 1
  }
  cmp -s "$PREBUILT_LIB" "$OVERLAY_LIB" || {
    echo "[!] compiled library drift: libmm-wds-bind.so" >&2
    return 1
  }
  if [ "$(head -c 4 "$PREBUILT_LIB" | od -An -tx1 | tr -d ' \n')" != "7f454c46" ]; then
    echo "[!] libmm-wds-bind.so is not an ELF binary" >&2
    return 1
  fi
  if ! readelf -h "$PREBUILT_LIB" 2>/dev/null | grep -q 'Machine:.*ARM'; then
    echo "[!] libmm-wds-bind.so is not an ARM binary" >&2
    return 1
  fi
  echo "[ok] compiled idle daemons are ARM ELF binaries and overlay is in sync"
}

if [ "${1:-}" = "--check" ]; then
  check_artifacts
  exit 0
fi

docker run --rm --network=host \
  -e HOST_UID="$(id -u)" \
  -e HOST_GID="$(id -g)" \
  -e BANANARCHY_ALPINE_MIRROR="${BANANARCHY_ALPINE_MIRROR:-}" \
  -e BANANARCHY_PMOS_MIRROR="${BANANARCHY_PMOS_MIRROR:-}" \
  -v "$BASE_DIR:/bananarchy" \
  alpine:3.24 sh -eu -c '
  ALPINE_MIRROR="${BANANARCHY_ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine}"
  PMOS_MIRROR="${BANANARCHY_PMOS_MIRROR:-https://mirror.nura.eco/postmarketos/v26.06}"
  cat > /etc/apk/repositories <<EOF
$PMOS_MIRROR
$ALPINE_MIRROR/edge/main
$ALPINE_MIRROR/edge/community
$ALPINE_MIRROR/edge/testing
EOF
  mkdir -p /etc/apk/keys
  cp /bananarchy/keys/*.rsa.pub /etc/apk/keys/
  apk add --no-cache build-base gcc-armv7 binutils-armv7 \
    musl-dev-armv7 linux-headers >/dev/null
  mkdir -p /bananarchy/prebuilt/bananarchy-daemons/usr/bin \
           /bananarchy/prebuilt/bananarchy-daemons/usr/lib \
           /bananarchy/overlay/rootfs/usr/bin \
           /bananarchy/overlay/rootfs/usr/lib
  for name in bananarchy-lid bananarchy-cover-idle bananarchy-volume-keys \
              bananarchy-dsds bananarchy-modemmonitor bananarchy-soundmonitor \
              bananarchy-notifmonitor bananarchy-run-aligned \
              bananarchy-session-loop bananarchy-imsctl bananarchy-imsd; do
    armv7-alpine-linux-musleabihf-gcc -std=c11 -O2 -Wall -Wextra -Werror -s \
      -I/bananarchy/src/bananarchy-daemons \
      -o "/bananarchy/prebuilt/bananarchy-daemons/usr/bin/$name" \
      "/bananarchy/src/bananarchy-daemons/$name.c"
    cp -a "/bananarchy/prebuilt/bananarchy-daemons/usr/bin/$name" \
      "/bananarchy/overlay/rootfs/usr/bin/$name"
    chown "$HOST_UID:$HOST_GID" \
      "/bananarchy/overlay/rootfs/usr/bin/$name"
    echo "[+] built $name"
  done
  if [ -f /bananarchy/prebuilt/liblapse/lib/liblapse.a ] && \
     [ -f /bananarchy/prebuilt/liblapse/lib/liblapse_t2c.a ]; then
    armv7-alpine-linux-musleabihf-gcc -std=c11 -O2 -mcpu=cortex-a7 \
      -mfpu=neon-vfpv4 -mfloat-abi=hard -Wall -Wextra -Werror \
      -I/bananarchy/src/bananarchy-daemons \
      -I/bananarchy/prebuilt/liblapse/include \
      -Wl,--gc-sections -s \
      -o /bananarchy/prebuilt/bananarchy-daemons/usr/bin/bananarchy-blackboxd \
      /bananarchy/src/bananarchy-daemons/bananarchy-blackboxd.c \
      /bananarchy/prebuilt/liblapse/lib/liblapse_t2c.a \
      /bananarchy/prebuilt/liblapse/lib/liblapse.a
    cp -a /bananarchy/prebuilt/bananarchy-daemons/usr/bin/bananarchy-blackboxd \
      /bananarchy/overlay/rootfs/usr/bin/bananarchy-blackboxd
    chown "$HOST_UID:$HOST_GID" \
      /bananarchy/overlay/rootfs/usr/bin/bananarchy-blackboxd
    echo "[+] built bananarchy-blackboxd"
  else
    echo "[!] missing liblapse archives; run scripts/build-liblapse.sh first" >&2
    exit 1
  fi
  armv7-alpine-linux-musleabihf-gcc -std=c11 -O2 -Wall -Wextra -Werror -shared -fPIC -s \
    -o /bananarchy/prebuilt/bananarchy-daemons/usr/lib/libmm-wds-bind.so \
    /bananarchy/src/bananarchy-daemons/mm-wds-bind.c
  cp -a /bananarchy/prebuilt/bananarchy-daemons/usr/lib/libmm-wds-bind.so \
    /bananarchy/overlay/rootfs/usr/lib/libmm-wds-bind.so
  chown "$HOST_UID:$HOST_GID" /bananarchy/overlay/rootfs/usr/lib/libmm-wds-bind.so
  echo "[+] built libmm-wds-bind.so"
  chown -R "$HOST_UID:$HOST_GID" /bananarchy/prebuilt/bananarchy-daemons
  '
check_artifacts
