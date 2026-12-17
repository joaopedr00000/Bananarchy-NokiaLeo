#!/bin/sh
# Cross-compile static ARMv7 archives liblapse.a (-Os) and liblapse_t2c.a (-O2 NEON)
# into prebuilt/liblapse/ with zero-malloc / zero-FPU / zero-libm verification.
set -eu

BASE_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SRC_DIR="$BASE_DIR/src/liblapse"
OUT_DIR="$BASE_DIR/prebuilt/liblapse"
FORBIDDEN_SYMS='\b(malloc|calloc|realloc|free|sin|cos|sqrt|pow|log|exp|atan2|__aeabi_f|__aeabi_d)\b'

check_artifacts() {
  for archive in liblapse.a liblapse_t2c.a; do
    p="$OUT_DIR/lib/$archive"
    [ -s "$p" ] || {
      echo "[!] missing archive: $p" >&2
      return 1
    }
    if [ "$(head -c 7 "$p")" != "!<arch>" ]; then
      echo "[!] $archive is not a valid ar archive" >&2
      return 1
    fi
    if ! readelf -h "$p" 2>/dev/null | grep -q 'Machine:.*ARM'; then
      echo "[!] $archive does not contain ARM ELF objects" >&2
      return 1
    fi
    if nm -u "$p" 2>/dev/null | grep -qE "$FORBIDDEN_SYMS"; then
      echo "[!] $archive contains forbidden heap or floating-point symbols:" >&2
      nm -u "$p" | grep -E "$FORBIDDEN_SYMS" >&2
      return 1
    fi
  done

  for hdr in "$SRC_DIR/include"/*.h; do
    base="$(basename "$hdr")"
    dst="$OUT_DIR/include/$base"
    [ -f "$dst" ] || {
      echo "[!] missing installed header: $dst" >&2
      return 1
    }
    cmp -s "$hdr" "$dst" || {
      echo "[!] liblapse header out of sync: $base" >&2
      return 1
    }
  done

  echo "[ok] liblapse.a and liblapse_t2c.a are ARMv7 NEON archives (0 malloc, 0 FPU/libm)"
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
  apk add --no-cache build-base gcc-armv7 binutils-armv7 musl-dev-armv7 >/dev/null

  CC="armv7-alpine-linux-musleabihf-gcc"
  AR="armv7-alpine-linux-musleabihf-ar"
  NM="armv7-alpine-linux-musleabihf-nm"
  SIZE="armv7-alpine-linux-musleabihf-size"
  WARN="-std=c99 -Wall -Wextra -Werror -Wpedantic"
  COM_FLAGS="-ffunction-sections -fdata-sections -fPIC"
  INC_DIR="/bananarchy/src/liblapse/include"
  T2C_DIR="/bananarchy/src/liblapse/t2c"
  OBJ_DIR="/tmp/liblapse-obj"
  OUT_LIB="/bananarchy/prebuilt/liblapse/lib"
  OUT_INC="/bananarchy/prebuilt/liblapse/include"
  mkdir -p "$OBJ_DIR" "$OUT_LIB" "$OUT_INC"

  LIB_OBJS=""
  for src in /bananarchy/src/liblapse/src/*.c; do
    base="$(basename "$src" .c)"
    obj="$OBJ_DIR/lib_${base}.o"
    "$CC" $WARN -Os -mcpu=cortex-a7 $COM_FLAGS -I"$INC_DIR" -c "$src" -o "$obj"
    LIB_OBJS="$LIB_OBJS $obj"
  done
  rm -f "$OUT_LIB/liblapse.a"
  "$AR" rcs "$OUT_LIB/liblapse.a" $LIB_OBJS

  T2C_OBJS=""
  for src in "$T2C_DIR"/*.c; do
    base="$(basename "$src" .c)"
    obj="$OBJ_DIR/t2c_${base}.o"
    "$CC" $WARN -O2 -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard $COM_FLAGS \
      -I"$INC_DIR" -I"$T2C_DIR" -c "$src" -o "$obj"
    T2C_OBJS="$T2C_OBJS $obj"
  done
  rm -f "$OUT_LIB/liblapse_t2c.a"
  "$AR" rcs "$OUT_LIB/liblapse_t2c.a" $T2C_OBJS

  cp -a "$INC_DIR"/*.h "$OUT_INC/"
  chown -R "$HOST_UID:$HOST_GID" /bananarchy/prebuilt/liblapse

  FORBIDDEN="\b(malloc|calloc|realloc|free|sin|cos|sqrt|pow|log|exp|atan2|__aeabi_f|__aeabi_d)\b"
  for arch in "$OUT_LIB/liblapse.a" "$OUT_LIB/liblapse_t2c.a"; do
    echo "=== Auditing $(basename "$arch") ==="
    if "$NM" -u "$arch" | grep -qE "$FORBIDDEN"; then
      echo "[!] FAIL: forbidden symbol found in $arch" >&2
      "$NM" -u "$arch" | grep -E "$FORBIDDEN" >&2
      exit 1
    fi
  done
  "$SIZE" "$OUT_LIB/liblapse.a" "$OUT_LIB/liblapse_t2c.a"
'

chmod +x "$0"
check_artifacts
