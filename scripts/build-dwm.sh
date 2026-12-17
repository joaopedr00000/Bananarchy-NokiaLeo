#!/bin/sh
# Cross-compile the patched sxmo-dwm binary for armv7 without rebuilding the
# full sxmo-x11 bundle. Mirrors the dwm section of scripts/build-sxmo-x11.sh.
set -eu

BASE_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ROOTFS_DIR="${ROOTFS_DIR:-$BASE_DIR/rootfs}"
if [ -e "$ROOTFS_DIR" ]; then
  ROOTFS_DIR="$(realpath "$ROOTFS_DIR")"
fi

exec docker run --rm --network=host \
  -e HOST_UID="$(id -u)" \
  -e HOST_GID="$(id -g)" \
  -e BANANARCHY_ALPINE_MIRROR="${BANANARCHY_ALPINE_MIRROR:-}" \
  -e BANANARCHY_PMOS_MIRROR="${BANANARCHY_PMOS_MIRROR:-}" \
  -v "$BASE_DIR:/bananarchy" \
  -v "$ROOTFS_DIR:/target-rootfs" \
  alpine:3.24 sh -eu -c '
  ALPINE_MIRROR="${BANANARCHY_ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine}"
  PMOS_MIRROR="${BANANARCHY_PMOS_MIRROR:-https://mirror.nura.eco/postmarketos/v26.06}"
  cat > /etc/apk/repositories <<EOF
$PMOS_MIRROR
$ALPINE_MIRROR/edge/main
$ALPINE_MIRROR/edge/community
$ALPINE_MIRROR/edge/testing
EOF
  cp /bananarchy/keys/*.rsa.pub /etc/apk/keys/

  echo "[1/3] Installing host cross-compilation toolchain..."
  apk add --no-cache \
    build-base \
    gcc-armv7 \
    g++-armv7 \
    binutils-armv7 \
    pkgconf >/dev/null

  echo "[2/3] Preparing armv7 sysroot (X11, Xft, Pango, FreeType, Fontconfig)..."
  SYSROOT="/tmp/armv7-sysroot"
  mkdir -p "$SYSROOT/etc/apk/keys"
  cp /etc/apk/repositories "$SYSROOT/etc/apk/repositories"
  cp /etc/apk/keys/* "$SYSROOT/etc/apk/keys/"
  apk --root "$SYSROOT" --initdb --arch armv7 add --no-scripts \
    alpine-baselayout \
    musl-dev \
    linux-headers \
    libx11-dev \
    libxfixes-dev \
    libxinerama-dev \
    libxft-dev \
    fontconfig-dev \
    freetype-dev \
    harfbuzz-dev \
    pango-dev \
    glib-dev \
    cairo-dev \
    libxcb-dev \
    xcb-util-dev \
    alsa-lib-dev \
    libjpeg-turbo-dev \
    libpng-dev >/dev/null

  cp -f /bananarchy/src/neoui/neoui.h "$SYSROOT/usr/include/neoui.h"
  cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/libneoui.so "$SYSROOT/usr/lib/libneoui.so"

  export PKG_CONFIG_SYSROOT_DIR="$SYSROOT"
  export PKG_CONFIG_LIBDIR="$SYSROOT/usr/lib/pkgconfig:$SYSROOT/usr/share/pkgconfig"
  CC="armv7-alpine-linux-musleabihf-gcc --sysroot=$SYSROOT"
  STRIP="armv7-alpine-linux-musleabihf-strip"
  OPT_CFLAGS="-O2 -march=armv7-a -mtune=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -fno-plt -fomit-frame-pointer"

  mkdir -p /bananarchy/prebuilt/sxmo-x11/usr/bin

  echo "[3/3] Compiling patched sxmo-dwm..."
  cd /bananarchy/src/sxmo-dwm
  cp -f config.def.h config.h
  DWM_INCS="$(pkgconf --cflags x11 xfixes xinerama xft fontconfig freetype2 pango pangoxft xcb xcb-res) -I/bananarchy/src/neoui"
  DWM_LIBS="$(pkgconf --libs x11 xfixes xinerama xft fontconfig freetype2 pango pangoxft xcb xcb-res) -L/bananarchy/prebuilt/sxmo-x11/usr/lib -lneoui -lX11-xcb -lrt -ldl"
  $CC $OPT_CFLAGS -std=c99 -Wno-deprecated-declarations -D_DEFAULT_SOURCE -D_BSD_SOURCE -D_POSIX_C_SOURCE=2 -DVERSION=\"6.3.1-bananarchy\" -DXINERAMA -DNOBONSAI $DWM_INCS \
    dwm.c drw.c util.c $DWM_LIBS -o /bananarchy/prebuilt/sxmo-x11/usr/bin/dwm
  $STRIP --strip-unneeded /bananarchy/prebuilt/sxmo-x11/usr/bin/dwm

  # Guard required cover/lid IPC symbols against regression.
  for s in LID_OPEN LID_CLOSED cover.sock lid-profile 6.3.1-bananarchy; do
    case "$s" in
      LID_OPEN) pat="LID OPEN" ;;
      LID_CLOSED) pat="LID CLOSED" ;;
      *) pat="$s" ;;
    esac
    if ! strings /bananarchy/prebuilt/sxmo-x11/usr/bin/dwm | grep -q "$pat"; then
      echo "ERROR: rebuilt dwm missing expected string: $pat" >&2
      exit 1
    fi
  done

  echo "Installing into overlay and (optional) target rootfs..."
  mkdir -p /bananarchy/overlay/rootfs/usr/bin
  cp -f /bananarchy/prebuilt/sxmo-x11/usr/bin/dwm /bananarchy/overlay/rootfs/usr/bin/dwm
  if [ -d /target-rootfs/usr/bin ]; then
    cp -f /bananarchy/prebuilt/sxmo-x11/usr/bin/dwm /target-rootfs/usr/bin/dwm
  fi

  chown -R "$HOST_UID:$HOST_GID" \
    /bananarchy/prebuilt/sxmo-x11/usr/bin/dwm \
    /bananarchy/overlay/rootfs/usr/bin/dwm \
    /bananarchy/src/sxmo-dwm
  ls -lh /bananarchy/prebuilt/sxmo-x11/usr/bin/dwm
'
