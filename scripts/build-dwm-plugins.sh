#!/bin/sh
# Cross-compile libneoui.so, dwm plugins (*.so except dmenu.so), and plugin
# helper binaries for armv7 without recompiling dwm/st/dmenu.so.
set -eu

BASE_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ROOTFS_DIR="${ROOTFS_DIR:-$BASE_DIR/rootfs}"
if [ -e "$ROOTFS_DIR" ]; then
  ROOTFS_DIR="$(realpath "$ROOTFS_DIR")"
fi

docker run --rm --network=host \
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

  echo "[1/4] Installing host cross-compilation toolchain..."
  apk add --no-cache \
    build-base \
    gcc-armv7 \
    g++-armv7 \
    binutils-armv7 \
    pkgconf >/dev/null

  echo "[2/4] Preparing armv7 sysroot..."
  SYSROOT="/tmp/armv7-sysroot"
  mkdir -p "$SYSROOT/etc/apk/keys"
  cp /etc/apk/repositories "$SYSROOT/etc/apk/repositories"
  cp /etc/apk/keys/* "$SYSROOT/etc/apk/keys/"
  apk --root "$SYSROOT" --initdb --arch armv7 add --no-scripts \
    alpine-baselayout \
    musl-dev \
    linux-headers \
    alsa-lib-dev \
    pulseaudio-dev \
    libx11-dev \
    libxfixes-dev \
    libxft-dev \
    libxinerama-dev \
    libxext-dev \
    libxrender-dev \
    libxcb-dev \
    xcb-util-dev \
    fontconfig-dev \
    freetype-dev \
    harfbuzz-dev \
    pango-dev \
    glib-dev \
    cairo-dev \
    libjpeg-turbo-dev \
    libpng-dev \
    openssl-dev \
    opus-dev \
    gsm-dev \
    toxcore-dev \
    gtk+3.0-dev \
    webkit2gtk-4.1-dev \
    libwpe-dev \
    libwpebackend-fdo-dev >/dev/null

  export PKG_CONFIG_SYSROOT_DIR="$SYSROOT"
  export PKG_CONFIG_LIBDIR="$SYSROOT/usr/lib/pkgconfig:$SYSROOT/usr/share/pkgconfig"
  CC="armv7-alpine-linux-musleabihf-gcc --sysroot=$SYSROOT"
  CXX="armv7-alpine-linux-musleabihf-g++ --sysroot=$SYSROOT"
  STRIP="armv7-alpine-linux-musleabihf-strip"
  OPT_CFLAGS="-O2 -march=armv7-a -mtune=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -fno-plt -fomit-frame-pointer"

  echo "[3/4] Compiling NeoUI SDK shared library (libneoui.so)..."
  mkdir -p /bananarchy/prebuilt/sxmo-x11/usr/lib \
    /bananarchy/prebuilt/sxmo-x11/usr/include \
    /bananarchy/prebuilt/sxmo-x11/usr/bin \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins
  PLUG_INCS="$(pkgconf --cflags x11 xfixes xft fontconfig freetype2 pango pangoxft alsa libjpeg libpng) -I/bananarchy/src/neoui"
  PLUG_LIBS="$(pkgconf --libs x11 xfixes xft fontconfig freetype2 pango pangoxft alsa)"
  MEDIA_LIBS="$(pkgconf --libs libjpeg libpng)"
  CXX_PLUG_FLAGS="$OPT_CFLAGS -fPIC -shared -std=c++20 -Wall -Wextra -Wno-psabi"

  $CC $OPT_CFLAGS -fPIC -std=c11 -Wall -Wextra -I/bananarchy/src/neoui -c \
    /bananarchy/src/neoui/neoui_i18n.c -o /tmp/neoui_i18n.o
  $CXX $CXX_PLUG_FLAGS -Wl,-soname,libneoui.so $PLUG_INCS \
    /bananarchy/src/neoui/neoui.cpp /tmp/neoui_i18n.o $PLUG_LIBS $MEDIA_LIBS \
    -o /bananarchy/prebuilt/sxmo-x11/usr/lib/libneoui.so
  cp -f /bananarchy/src/neoui/neoui.h /bananarchy/prebuilt/sxmo-x11/usr/include/neoui.h
  cp -f /bananarchy/src/neoui/neoui.h "$SYSROOT/usr/include/neoui.h"
  cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/libneoui.so "$SYSROOT/usr/lib/libneoui.so"
  NEOUI_LIBS="-L/bananarchy/prebuilt/sxmo-x11/usr/lib -lneoui"

  $CC $OPT_CFLAGS -std=c11 -Wall -Wextra -I/bananarchy/src/neoui \
    /bananarchy/src/neoui/bananarchy_tr.c $NEOUI_LIBS \
    -o /bananarchy/prebuilt/sxmo-x11/usr/bin/bananarchy-tr
  $STRIP --strip-unneeded /bananarchy/prebuilt/sxmo-x11/usr/bin/bananarchy-tr
  chmod 755 /bananarchy/prebuilt/sxmo-x11/usr/bin/bananarchy-tr

  $CC $OPT_CFLAGS -fPIC -shared -Wall -Wextra \
    $(pkgconf --cflags x11) \
    /bananarchy/src/dwm-plugins/yab_x11_preload.c \
    $(pkgconf --libs x11) -ldl \
    -o /bananarchy/prebuilt/sxmo-x11/usr/lib/libyab-x11.so

  for lib in liblapse.a liblapse_t2c.a; do
    if [ ! -f "/bananarchy/prebuilt/liblapse/lib/$lib" ]; then
      echo "Missing /bananarchy/prebuilt/liblapse/lib/$lib; run ./scripts/build-liblapse.sh first." >&2
      exit 1
    fi
  done
  LAPSE_INCS="-I/bananarchy/src/bananarchy-daemons -I/bananarchy/prebuilt/liblapse/include"
  LAPSE_LIBS="/bananarchy/prebuilt/liblapse/lib/liblapse_t2c.a /bananarchy/prebuilt/liblapse/lib/liblapse.a"

  echo "[4/4] Compiling DWM Plugins and helper binaries (dwm untouched)..."
  pids=""

  $CXX $CXX_PLUG_FLAGS $PLUG_INCS \
    /bananarchy/src/xdrawer/xdrawer.cpp $NEOUI_LIBS $PLUG_LIBS \
    -o /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/xdrawer.so &
  pids="$pids $!"

  for plug in dialer calllog callscreen contacts sms themes modem networks ringtones music passcode engmenu privacy alarm calendar locale kbd blackbox; do
    $CXX $CXX_PLUG_FLAGS $PLUG_INCS \
      "/bananarchy/src/dwm-plugins/${plug}_plugin.cpp" $NEOUI_LIBS $PLUG_LIBS \
      -o "/bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/${plug}.so" &
    pids="$pids $!"
  done

  $CXX $CXX_PLUG_FLAGS $PLUG_INCS \
    /bananarchy/src/dwm-plugins/files_plugin.cpp $NEOUI_LIBS $PLUG_LIBS $MEDIA_LIBS \
    -o /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/files.so &
  pids="$pids $!"

  $CXX $CXX_PLUG_FLAGS $PLUG_INCS \
    /bananarchy/src/dwm-plugins/camera_plugin.cpp $NEOUI_LIBS $PLUG_LIBS $MEDIA_LIBS -lpthread \
    -o /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/camera.so &
  pids="$pids $!"

  $CXX $CXX_PLUG_FLAGS $PLUG_INCS \
    /bananarchy/src/dwm-plugins/qr_plugin.cpp $NEOUI_LIBS $PLUG_LIBS $MEDIA_LIBS -lcrypto -ldl -lpthread \
    -o /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/qr.so &
  pids="$pids $!"

  $CXX $CXX_PLUG_FLAGS $PLUG_INCS \
    /bananarchy/src/dwm-plugins/bauth_plugin.cpp $NEOUI_LIBS $PLUG_LIBS -lcrypto -ldl \
    -o /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/bauth.so &
  pids="$pids $!"

  $CXX $CXX_PLUG_FLAGS $PLUG_INCS \
    /bananarchy/src/dwm-plugins/rpn_plugin.cpp $NEOUI_LIBS $PLUG_LIBS -lm \
    -o /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/rpn.so &
  pids="$pids $!"

  $CXX $CXX_PLUG_FLAGS $PLUG_INCS \
    /bananarchy/src/dwm-plugins/yab_plugin.cpp $NEOUI_LIBS $PLUG_LIBS \
    -o /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/yab.so &
  pids="$pids $!"

  $CXX $CXX_PLUG_FLAGS $PLUG_INCS \
    /bananarchy/src/dwm-plugins/wallpapers_plugin.cpp $NEOUI_LIBS $PLUG_LIBS $MEDIA_LIBS \
    -o /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/wallpapers.so &
  pids="$pids $!"

  $CXX $CXX_PLUG_FLAGS $PLUG_INCS \
    /bananarchy/src/dwm-plugins/locker_plugin.cpp $NEOUI_LIBS $PLUG_LIBS -lcrypt \
    -o /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/locker.so &
  pids="$pids $!"

  $CXX $CXX_PLUG_FLAGS $PLUG_INCS $LAPSE_INCS \
    /bananarchy/src/dwm-plugins/sip_plugin.cpp $NEOUI_LIBS $PLUG_LIBS $LAPSE_LIBS -lssl -lcrypto -lopus -lgsm -ldl -lpthread \
    -o /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/sip.so &
  pids="$pids $!"

  for ssl_plug in email irc smallweb quagr; do
    $CXX $CXX_PLUG_FLAGS $PLUG_INCS \
      "/bananarchy/src/dwm-plugins/${ssl_plug}_plugin.cpp" $NEOUI_LIBS $PLUG_LIBS -lssl -lcrypto \
      -o "/bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/${ssl_plug}.so" &
    pids="$pids $!"
  done

  $CXX $CXX_PLUG_FLAGS $PLUG_INCS \
    /bananarchy/src/dwm-plugins/tox_plugin.cpp $NEOUI_LIBS $PLUG_LIBS -ltoxcore -lpthread \
    -o /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/tox.so &
  pids="$pids $!"

  WEBARCHY_INCS="$(pkgconf --cflags webkit2gtk-4.1 gtk+-3.0 wpe-1.0 wpebackend-fdo-1.0)"
  WEBARCHY_LIBS="$(pkgconf --libs webkit2gtk-4.1 gtk+-3.0 wpe-1.0 wpebackend-fdo-1.0)"
  $CXX $CXX_PLUG_FLAGS $PLUG_INCS $WEBARCHY_INCS \
    /bananarchy/src/dwm-plugins/webarchy_plugin.cpp $NEOUI_LIBS $PLUG_LIBS $WEBARCHY_LIBS \
    -o /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/webarchy.so &
  pids="$pids $!"

  $CXX $CXX_PLUG_FLAGS $PLUG_INCS \
    /bananarchy/src/dwm-plugins/gps_plugin.cpp $NEOUI_LIBS $PLUG_LIBS $MEDIA_LIBS -lssl -lcrypto -lpthread \
    -o /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/gps.so &
  pids="$pids $!"

  for pid in $pids; do
    wait "$pid"
  done

  $STRIP --strip-unneeded \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/libneoui.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/libyab-x11.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/xdrawer.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/dialer.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/calllog.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/callscreen.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/contacts.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/sms.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/files.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/camera.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/themes.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/modem.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/networks.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/ringtones.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/wallpapers.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/music.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/locker.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/sip.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/email.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/irc.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/tox.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/smallweb.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/webarchy.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/gps.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/passcode.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/engmenu.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/privacy.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/quagr.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/alarm.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/calendar.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/qr.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/bauth.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/rpn.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/yab.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/locale.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/kbd.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/blackbox.so

  $CC $OPT_CFLAGS -std=c99 -D_DEFAULT_SOURCE -Wall -Wextra \
    /bananarchy/src/dwm-plugins/dwm_plugin_runner.c -ldl \
    -o /bananarchy/prebuilt/sxmo-x11/usr/bin/dwm-plugin
  $STRIP --strip-unneeded /bananarchy/prebuilt/sxmo-x11/usr/bin/dwm-plugin

  $CC $OPT_CFLAGS -std=c99 -D_DEFAULT_SOURCE -Wall -Wextra \
    $(pkgconf --cflags alsa libpulse) \
    /bananarchy/src/dwm-plugins/sxmo_vibrate.c \
    $(pkgconf --libs alsa libpulse) -lm \
    -o /bananarchy/prebuilt/sxmo-x11/usr/bin/sxmo_vibrate
  $STRIP --strip-unneeded /bananarchy/prebuilt/sxmo-x11/usr/bin/sxmo_vibrate

  $CC $OPT_CFLAGS -std=c99 -D_DEFAULT_SOURCE -Wall -Wextra \
    /bananarchy/src/dwm-plugins/verify_passcode.c -lcrypt \
    -o /bananarchy/prebuilt/sxmo-x11/usr/bin/bananarchy-verify-passcode
  $STRIP --strip-unneeded /bananarchy/prebuilt/sxmo-x11/usr/bin/bananarchy-verify-passcode

  $CC $OPT_CFLAGS -std=c99 -D_DEFAULT_SOURCE -Wall -Wextra \
    /bananarchy/src/dwm-plugins/engmenu_exec.c \
    -o /bananarchy/prebuilt/sxmo-x11/usr/bin/bananarchy-engmenu-exec
  $STRIP --strip-unneeded /bananarchy/prebuilt/sxmo-x11/usr/bin/bananarchy-engmenu-exec
  chmod 4755 /bananarchy/prebuilt/sxmo-x11/usr/bin/bananarchy-engmenu-exec

  $CXX $OPT_CFLAGS -std=c++20 -Wall -Wextra \
    /bananarchy/src/dwm-plugins/bananarchy_melody.cpp -lm \
    -o /bananarchy/prebuilt/sxmo-x11/usr/bin/bananarchy-melody
  $STRIP --strip-unneeded /bananarchy/prebuilt/sxmo-x11/usr/bin/bananarchy-melody

  $CXX $OPT_CFLAGS -std=c++20 -Wall -Wextra -Wno-psabi \
    $(pkgconf --cflags openssl) -I/bananarchy/src/dwm-plugins $LAPSE_INCS \
    /bananarchy/src/dwm-plugins/bananarchy_vowifi.cpp \
    $LAPSE_LIBS $(pkgconf --libs openssl) -ldl -lpthread \
    -o /bananarchy/prebuilt/sxmo-x11/usr/bin/bananarchy-vowifi
  $STRIP --strip-unneeded /bananarchy/prebuilt/sxmo-x11/usr/bin/bananarchy-vowifi

  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/xquagr
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/quagr
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/xalarm
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/alarm
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/xcalendar
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/calendar
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/xqr
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/qr
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/xbauth
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/bauth
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/xrpn
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/rpn
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/xyab
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/yab
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/xlocale
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/locale
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/xkbd
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/kbd
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/xblackbox
  ln -sf dwm-plugin /bananarchy/prebuilt/sxmo-x11/usr/bin/blackbox
  mkdir -p /bananarchy/overlay/rootfs/usr/bin /bananarchy/overlay/rootfs/usr/lib/dwm/plugins
  cp -f /bananarchy/prebuilt/sxmo-x11/usr/bin/bananarchy-tr \
    /bananarchy/overlay/rootfs/usr/bin/bananarchy-tr
  cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/libyab-x11.so \
    /bananarchy/overlay/rootfs/usr/lib/libyab-x11.so
  cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/quagr.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/quagr.so
  cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/alarm.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/alarm.so
  cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/calendar.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/calendar.so
  cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/qr.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/qr.so
  cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/bauth.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/bauth.so
  cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/rpn.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/rpn.so
  cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/yab.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/yab.so
  cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/locale.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/locale.so
  cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/kbd.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/kbd.so
  cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/blackbox.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/blackbox.so
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/xquagr
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/quagr
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/xalarm
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/alarm
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/xcalendar
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/calendar
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/xqr
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/qr
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/xbauth
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/bauth
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/xrpn
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/rpn
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/xyab
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/yab
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/xlocale
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/locale
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/xkbd
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/kbd
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/xblackbox
  ln -sf dwm-plugin /bananarchy/overlay/rootfs/usr/bin/blackbox
  if [ -d /target-rootfs/usr/bin ]; then
    mkdir -p /target-rootfs/usr/lib/dwm/plugins
    cp -f /bananarchy/prebuilt/sxmo-x11/usr/bin/bananarchy-tr \
      /target-rootfs/usr/bin/bananarchy-tr
    cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/libyab-x11.so \
      /target-rootfs/usr/lib/libyab-x11.so
    cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/quagr.so \
      /target-rootfs/usr/lib/dwm/plugins/quagr.so
    cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/alarm.so \
      /target-rootfs/usr/lib/dwm/plugins/alarm.so
    cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/calendar.so \
      /target-rootfs/usr/lib/dwm/plugins/calendar.so
    cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/qr.so \
      /target-rootfs/usr/lib/dwm/plugins/qr.so
    cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/bauth.so \
      /target-rootfs/usr/lib/dwm/plugins/bauth.so
    cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/rpn.so \
      /target-rootfs/usr/lib/dwm/plugins/rpn.so
    cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/yab.so \
      /target-rootfs/usr/lib/dwm/plugins/yab.so
    cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/locale.so \
      /target-rootfs/usr/lib/dwm/plugins/locale.so
    cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/kbd.so \
      /target-rootfs/usr/lib/dwm/plugins/kbd.so
    cp -f /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/blackbox.so \
      /target-rootfs/usr/lib/dwm/plugins/blackbox.so
    ln -sf dwm-plugin /target-rootfs/usr/bin/xquagr
    ln -sf dwm-plugin /target-rootfs/usr/bin/quagr
    ln -sf dwm-plugin /target-rootfs/usr/bin/xalarm
    ln -sf dwm-plugin /target-rootfs/usr/bin/alarm
    ln -sf dwm-plugin /target-rootfs/usr/bin/xcalendar
    ln -sf dwm-plugin /target-rootfs/usr/bin/calendar
    ln -sf dwm-plugin /target-rootfs/usr/bin/xqr
    ln -sf dwm-plugin /target-rootfs/usr/bin/qr
    ln -sf dwm-plugin /target-rootfs/usr/bin/xbauth
    ln -sf dwm-plugin /target-rootfs/usr/bin/bauth
    ln -sf dwm-plugin /target-rootfs/usr/bin/xrpn
    ln -sf dwm-plugin /target-rootfs/usr/bin/rpn
    ln -sf dwm-plugin /target-rootfs/usr/bin/xyab
    ln -sf dwm-plugin /target-rootfs/usr/bin/yab
    ln -sf dwm-plugin /target-rootfs/usr/bin/xlocale
    ln -sf dwm-plugin /target-rootfs/usr/bin/locale
    ln -sf dwm-plugin /target-rootfs/usr/bin/xkbd
    ln -sf dwm-plugin /target-rootfs/usr/bin/kbd
    ln -sf dwm-plugin /target-rootfs/usr/bin/xblackbox
    ln -sf dwm-plugin /target-rootfs/usr/bin/blackbox
  fi

  chown -R "$HOST_UID:$HOST_GID" \
    /bananarchy/prebuilt/sxmo-x11 \
    /bananarchy/overlay/rootfs/usr/bin/bananarchy-tr \
    /bananarchy/overlay/rootfs/usr/lib/libyab-x11.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/quagr.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/alarm.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/calendar.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/qr.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/bauth.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/rpn.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/yab.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/locale.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/kbd.so \
    /bananarchy/overlay/rootfs/usr/lib/dwm/plugins/blackbox.so \
    /bananarchy/overlay/rootfs/usr/bin/xquagr \
    /bananarchy/overlay/rootfs/usr/bin/quagr \
    /bananarchy/overlay/rootfs/usr/bin/xalarm \
    /bananarchy/overlay/rootfs/usr/bin/alarm \
    /bananarchy/overlay/rootfs/usr/bin/xcalendar \
    /bananarchy/overlay/rootfs/usr/bin/calendar \
    /bananarchy/overlay/rootfs/usr/bin/xqr \
    /bananarchy/overlay/rootfs/usr/bin/qr \
    /bananarchy/overlay/rootfs/usr/bin/xbauth \
    /bananarchy/overlay/rootfs/usr/bin/bauth \
    /bananarchy/overlay/rootfs/usr/bin/xrpn \
    /bananarchy/overlay/rootfs/usr/bin/rpn \
    /bananarchy/overlay/rootfs/usr/bin/xyab \
    /bananarchy/overlay/rootfs/usr/bin/yab \
    /bananarchy/overlay/rootfs/usr/bin/xlocale \
    /bananarchy/overlay/rootfs/usr/bin/locale \
    /bananarchy/overlay/rootfs/usr/bin/xkbd \
    /bananarchy/overlay/rootfs/usr/bin/kbd \
    /bananarchy/overlay/rootfs/usr/bin/xblackbox \
    /bananarchy/overlay/rootfs/usr/bin/blackbox \
    /bananarchy/src/neoui \
    /bananarchy/src/xdrawer \
    /bananarchy/src/dwm-plugins
  ls -lh /bananarchy/prebuilt/sxmo-x11/usr/lib/libneoui.so \
    /bananarchy/prebuilt/sxmo-x11/usr/lib/dwm/plugins/*.so
'
"$BASE_DIR/scripts/sync-prebuilt-overlay.sh"
