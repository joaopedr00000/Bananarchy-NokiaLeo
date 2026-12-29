#!/bin/sh
set -eu
cd /work
mkdir -p out
msgfmt --check --check-format -o out/bananarchy.mo pt_BR.po
export PKG_CONFIG_SYSROOT_DIR=/sysroot
export PKG_CONFIG_LIBDIR=/sysroot/usr/lib/pkgconfig:/sysroot/usr/share/pkgconfig
cd official/src
CC="armv7-alpine-linux-musleabihf-gcc --sysroot=/sysroot"
CXX="armv7-alpine-linux-musleabihf-g++ --sysroot=/sysroot"
opts="-O2 -march=armv7-a -mtune=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -fno-plt -fomit-frame-pointer"
deps="x11 xfixes xinerama xft fontconfig freetype2 pango pangoxft glib-2.0 harfbuzz alsa libjpeg libpng xcb xcb-res"
inc="$(pkgconf --cflags $deps) -I/work/official/src/neoui"
libs="-L/work/official/prebuilt/sxmo-x11/usr/lib -lneoui $(pkgconf --libs $deps) -lX11-xcb -lrt -ldl"
for p in dwm dmenu; do
  cd sxmo-$p
  cp config.def.h config.h
  if [ "$p" = dwm ]; then
    $CC $opts -std=c99 -Wno-deprecated-declarations -D_DEFAULT_SOURCE -D_BSD_SOURCE -D_POSIX_C_SOURCE=2 -DVERSION=\"6.3.1-bananarchy\" -DXINERAMA -DNOBONSAI $inc dwm.c drw.c util.c $libs -o /work/out/dwm
  else
    $CC $opts -fPIC -shared -D_DEFAULT_SOURCE -D_BSD_SOURCE -D_XOPEN_SOURCE=700 -D_POSIX_C_SOURCE=200809L -DVERSION=\"5.0.14-bananarchy\" -DXINERAMA $inc dmenu.c drw.c util.c $libs -o /work/out/dmenu.so
  fi
  cd ..
done
for p in ${1:-locale networks contacts calllog dialer modem files sms themes}; do
  echo "$p"
  $CXX $opts -fPIC -shared -std=c++20 -Wno-psabi $inc dwm-plugins/${p}_plugin.cpp $libs -o /work/out/$p.so
done
armv7-alpine-linux-musleabihf-strip --strip-unneeded /work/out/dwm /work/out/*.so
