#!/bin/sh
# Build the nokia-coconut lk2nd boot images from upstream source.
#
#   ./scripts/build-lk2nd-coconut.sh                     build normal + diagnostic + display
#   ./scripts/build-lk2nd-coconut.sh --check             validate the shipped images only
#   ./scripts/build-lk2nd-coconut.sh --only normal       build just one variant
#   ./scripts/build-lk2nd-coconut.sh --force-panel-init  append lk2nd.force-panel-init to
#                                                        the normal image cmdline
#   WITH_DISPLAY=1 ./scripts/build-lk2nd-coconut.sh      enable the SPI display during boot
#
# Overrides: BANANARCHY_LK2ND_SRC (existing upstream checkout),
# BANANARCHY_LK2ND_BUILD_DIR (scratch), JOBS (make -j).
set -eu

BASE_DIR=$(cd "$(dirname "$0")/.." && pwd)
UPSTREAM=https://github.com/msm8916-mainline/lk2nd.git
COMMIT=cf45aefd22d744b2bf9b39455afae697ce430063
BASE_PATCH="$BASE_DIR/bootloader/lk2nd/nokia-beatles.patch"
PATCH="$BASE_DIR/bootloader/lk2nd/nokia-coconut.patch"
NORMAL_IMAGE="$BASE_DIR/images/boot-lk2nd-nokia-coconut.img"
DIAG_IMAGE="$BASE_DIR/images/boot-lk2nd-nokia-coconut-diagnostic.img"
DISPLAY_IMAGE="$BASE_DIR/images/boot-lk2nd-nokia-coconut-display.img"
DOCKER_IMAGE=bananarchy-lk2nd-build:local
BUILD_DIR=${BANANARCHY_LK2ND_BUILD_DIR:-"$BASE_DIR/.lk2nd-build"}

CHECK_ONLY=0
ONLY=all
FORCE_PANEL_INIT=0
WITH_DISPLAY=${WITH_DISPLAY:-0}
while [ $# -gt 0 ]; do
  case "$1" in
    --check) CHECK_ONLY=1 ;;
    --only) shift; ONLY=${1:-all} ;;
    --force-panel-init) FORCE_PANEL_INIT=1 ;;
    --with-display) WITH_DISPLAY=1 ;;
    *) echo "[!] unknown option: $1" >&2; exit 1 ;;
  esac
  shift
done

CMD_BASE="lk2nd lk2nd.compatible=nokia,coconut"
if [ "$WITH_DISPLAY" != 1 ]; then
  CMD_BASE="$CMD_BASE lk2nd.no-display"
fi
if [ "$FORCE_PANEL_INIT" = 1 ]; then
  CMD_BASE="$CMD_BASE lk2nd.force-panel-init"
fi
CMD_DIAG="lk2nd lk2nd.compatible=nokia,coconut lk2nd.no-display"
CMD_DISPLAY="lk2nd lk2nd.compatible=nokia,coconut lk2nd.display=on"

check_images() {
  python3 "$BASE_DIR/scripts/check-lk2nd-coconut.py" \
    --image "$NORMAL_IMAGE" --base-patch "$BASE_PATCH" --patch "$PATCH" \
    --expect-fastboot 0
  python3 "$BASE_DIR/scripts/check-lk2nd-coconut.py" \
    --image "$DIAG_IMAGE" --base-patch "$BASE_PATCH" --patch "$PATCH" \
    --expect-fastboot 1
  python3 "$BASE_DIR/scripts/check-lk2nd-coconut.py" \
    --image "$DISPLAY_IMAGE" --base-patch "$BASE_PATCH" --patch "$PATCH" \
    --expect-fastboot 0 --expect-display 1
}

if [ "$CHECK_ONLY" = 1 ]; then
  check_images
  exit 0
fi

for tool in git docker python3; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    echo "[!] $tool is required" >&2
    exit 1
  fi
done
if [ ! -f "$BASE_PATCH" ] || [ ! -f "$PATCH" ]; then
  echo "[!] missing lk2nd patch files ($BASE_PATCH / $PATCH)" >&2
  exit 1
fi

if [ -n "${BANANARCHY_LK2ND_SRC:-}" ]; then
  SRC=$BANANARCHY_LK2ND_SRC
else
  SRC="$BUILD_DIR/src-coconut"
  LOCAL_CACHE="$BUILD_DIR/src"
  mkdir -p "$BUILD_DIR"
  head=$(git -C "$SRC" rev-parse HEAD 2>/dev/null || true)
  if [ "$head" != "$COMMIT" ]; then
    if [ -d "$LOCAL_CACHE/.git" ] && \
       [ "$(git -C "$LOCAL_CACHE" rev-parse HEAD 2>/dev/null || true)" = "$COMMIT" ]; then
      echo "[*] seeding coconut lk2nd tree from cached $COMMIT"
      rm -rf "$SRC"
      cp -a "$LOCAL_CACHE" "$SRC"
    else
      if [ ! -d "$SRC/.git" ]; then
        git init -q "$SRC"
        git -C "$SRC" remote add origin "$UPSTREAM"
      fi
      echo "[*] fetching upstream lk2nd at $COMMIT"
      git -C "$SRC" fetch --depth 1 origin "$COMMIT"
      git -C "$SRC" checkout -f -q FETCH_HEAD
    fi
  fi
  git -C "$SRC" checkout -q --detach "$COMMIT"
  git -C "$SRC" reset --hard -q "$COMMIT"
  git -C "$SRC" clean -fdq
fi

head=$(git -C "$SRC" rev-parse HEAD 2>/dev/null || true)
if [ "$head" != "$COMMIT" ]; then
  echo "[!] $SRC is at ${head:-unknown}, expected $COMMIT" >&2
  exit 1
fi

for p in "$BASE_PATCH" "$PATCH"; do
  name=$(basename "$p")
  if git -C "$SRC" apply --check --reverse "$p" 2>/dev/null; then
    echo "[*] $name already applied"
  else
    echo "[*] applying $name"
    git -C "$SRC" apply --check "$p"
    git -C "$SRC" apply "$p"
  fi
done

if ! docker image inspect "$DOCKER_IMAGE" >/dev/null 2>&1; then
  echo "[*] building the arm-none-eabi toolchain image"
  docker build -t "$DOCKER_IMAGE" "$BASE_DIR/bootloader/lk2nd"
fi

build_variant() {
  label=$1
  version=$2
  extra=$3
  cmdline=$4
  out=$5
  echo "[*] building lk2nd-msm8909 ($label)"
  # shellcheck disable=SC2086
  docker run --rm --user "$(id -u):$(id -g)" \
    -v "$SRC:/src" -w /src "$DOCKER_IMAGE" \
    make TOOLCHAIN_PREFIX=arm-none-eabi- \
    LK2ND_VERSION="$version" \
    MKBOOTIMG_CMDLINE="$cmdline" \
    $extra -j"${JOBS:-4}" lk2nd-msm8909
  mkdir -p "$(dirname "$out")"
  cp "$SRC/build-lk2nd-msm8909/lk2nd.img" "$out"
  echo "[*] wrote $out"
  sha256sum "$out"
}

if [ "$ONLY" = all ] || [ "$ONLY" = normal ]; then
  build_variant normal bananarchy-coconut "" "$CMD_BASE" "$NORMAL_IMAGE"
fi
if [ "$ONLY" = all ] || [ "$ONLY" = diagnostic ]; then
  build_variant diagnostic bananarchy-coconut-diag \
    "DEBUG=2 LK2ND_FORCE_FASTBOOT=1" "$CMD_DIAG" "$DIAG_IMAGE"
fi
if [ "$ONLY" = all ] || [ "$ONLY" = display ]; then
  build_variant display bananarchy-coconut-display "" "$CMD_DISPLAY" "$DISPLAY_IMAGE"
fi

check_images
