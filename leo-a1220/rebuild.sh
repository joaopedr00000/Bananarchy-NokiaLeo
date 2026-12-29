#!/bin/bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
archive=$(realpath "$1")
work=$(mktemp -d "$HOME/leo-build-XXXXXXXX")
echo "Build directory: $work"
cd "$work"
git init -q official
git -C official fetch --depth=1 https://code.luxferre.top/luxferre/bananarchy.git 68529f72fa73dda19f6df5f81aa6704e05b37872
git -C official checkout -q FETCH_HEAD
for patch in "$here"/*.patch; do git -C official apply "$patch"; done
git -C official diff --check
python3 - "$here" <<'PY'
from pathlib import Path
import runpy, sys
convert = runpy.run_path(str(Path(sys.argv[1]).parent / "scripts/build-pt-br.py"))["convert"]
Path("pt_BR.po").write_text(convert(Path("official/po/pt.po").read_text()))
PY
cp "$here/build.sh" .
docker run --rm -v "$work:/work" alpine:3.24 sh -ec '
  cp /work/official/keys/*.rsa.pub /etc/apk/keys/
  printf "%s\n" https://dl-cdn.alpinelinux.org/alpine/edge/main \
    https://dl-cdn.alpinelinux.org/alpine/edge/community \
    https://dl-cdn.alpinelinux.org/alpine/edge/testing \
    https://mirror.nura.eco/postmarketos/v26.06 > /etc/apk/repositories
  apk add build-base gcc-armv7 g++-armv7 binutils-armv7 pkgconf gettext dtc
  mkdir -p /sysroot/etc
  cp -r /etc/apk /sysroot/etc
  apk --root /sysroot --initdb --arch armv7 add --no-scripts musl-dev linux-headers \
    alsa-lib-dev libx11-dev libxfixes-dev libxft-dev libxinerama-dev libxext-dev \
    libxrender-dev libxcb-dev xcb-util-dev fontconfig-dev freetype-dev harfbuzz-dev \
    pango-dev glib-dev cairo-dev libjpeg-turbo-dev libpng-dev openssl-dev libxrandr-dev
  sh /work/build.sh'
python3 "$here/image.py" "$archive"
python3 -B "$here/test.py"
