#!/bin/sh
# Bananarchy Linux (MSM8909 / Sxmo) Image Builder
# Public build target: Nokia 6300 4G (nokia-leo) only.
set -eu

TARGET_DEVICE="nokia-leo"
RUN_MKINITFS=""
for arg in "$@"; do
  case "$arg" in
    --mkinitfs) RUN_MKINITFS="--mkinitfs" ;;
    nokia-leo|leo) ;;
    --help|-h) echo "Usage: $0 [nokia-leo|leo] [--mkinitfs]"; exit 0 ;;
    *) echo "LEO only: unsupported argument '$arg'" >&2; exit 1 ;;
  esac
done

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
if [ -n "${ROOTFS_DIR:-}" ]; then
  ROOTFS_PATH="$ROOTFS_DIR"
else
  ROOTFS_PATH="$SCRIPT_DIR/rootfs-leo"
fi
mkdir -p "$ROOTFS_PATH"
ROOTFS_HOST="$(realpath "$ROOTFS_PATH")"

mkdir -p "${IMAGES_DIR:-$SCRIPT_DIR/images}"
IMAGES_HOST="$(realpath "${IMAGES_DIR:-$SCRIPT_DIR/images}")"
BANANARCHY_DIR="$SCRIPT_DIR"

mkdir -p "$IMAGES_HOST"

ensure_prebuilt_artifacts() {
  if [ ! -f "$BANANARCHY_DIR/prebuilt/liblapse/lib/liblapse.a" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/liblapse/lib/liblapse_t2c.a" ]; then
    echo "[auto-deps] Missing prebuilt liblapse archives; running scripts/build-liblapse.sh..."
    "$BANANARCHY_DIR/scripts/build-liblapse.sh"
  fi

  if [ ! -f "$BANANARCHY_DIR/prebuilt/sxmo-x11/usr/lib/libneoui.so" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/sxmo-x11/usr/bin/dwm" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/sxmo-x11/usr/bin/st" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/sxmo-x11/usr/lib/dwm/plugins/dmenu.so" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/sxmo-x11/usr/lib/dwm/plugins/privacy.so" ]; then
    echo "[auto-deps] Missing prebuilt sxmo-x11/NeoUI artifacts; running scripts/build-sxmo-x11.sh..."
    "$BANANARCHY_DIR/scripts/build-sxmo-x11.sh"
  fi

  if [ ! -f "$BANANARCHY_DIR/prebuilt/games/usr/bin/snake" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/games/usr/bin/tetris" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/games/usr/bin/scoundrel" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/games/usr/bin/gambatte" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/games/usr/bin/remedy" ]; then
    echo "[auto-deps] Missing prebuilt games/emulators; running scripts/build-games.sh..."
    "$BANANARCHY_DIR/scripts/build-games.sh"
  fi

  if [ ! -f "$BANANARCHY_DIR/prebuilt/gsocket/usr/bin/gs-netcat" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/gsocket/usr/lib/gsocket_dso.so.0" ]; then
    echo "[auto-deps] Missing prebuilt gsocket binaries; running scripts/build-gsocket.sh..."
    "$BANANARCHY_DIR/scripts/build-gsocket.sh"
  fi

  if [ ! -f "$BANANARCHY_DIR/prebuilt/fcitx5-t9/usr/lib/fcitx5/libt9.so" ]; then
    echo "[auto-deps] Missing prebuilt fcitx5-t9 engine; running scripts/build-fcitx5-t9.sh..."
    "$BANANARCHY_DIR/scripts/build-fcitx5-t9.sh"
  fi

  if [ ! -f "$BANANARCHY_DIR/prebuilt/xlibre/usr/bin/Xorg" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/xlibre/usr/lib/xorg/modules/xlibre-25/drivers/modesetting_drv.so" ]; then
    echo "[auto-deps] Missing prebuilt Xlibre server/drivers; running scripts/build-xlibre.sh..."
    "$BANANARCHY_DIR/scripts/build-xlibre.sh"
  fi

  if [ ! -f "$BANANARCHY_DIR/prebuilt/kernel-6.12.1-msm8916/dtbs/qcom-msm8905-nokia-argon.dtb" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/kernel-6.12.1-msm8916/drm/msm.ko.zst" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/kernel-6.12.1-msm8916/drm/drm_mipi_dbi.ko.zst" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/kernel-6.12.1-msm8916/drm/panel-mipi-dbi.ko.zst" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/kernel-6.12.1-msm8916/netfilter/xt_owner.ko.zst" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/kernel-6.12.1-msm8916/netfilter/nft_redir.ko.zst" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/kernel-6.12.1-msm8916/leds/leds-msm8905-torch.ko.zst" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/kernel-6.12.1-msm8916/camera/msm8905-cam.ko.zst" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/kernel-6.12.1-msm8916/mux/mux-core.ko.zst" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/kernel-6.12.1-msm8916/mux/mux-gpio.ko.zst" ] || \
     [ ! -f "$BANANARCHY_DIR/prebuilt/kernel-6.12.1-msm8916/spi/spi-mux.ko.zst" ]; then
    echo "[auto-deps] Missing prebuilt kernel modules or DTBs; running scripts/build-kernel-audio.sh..."
    "$BANANARCHY_DIR/scripts/build-kernel-audio.sh"
  fi

  if [ ! -x "$BANANARCHY_DIR/prebuilt/bananarchy-daemons/usr/bin/bananarchy-lid" ] || \
     [ ! -x "$BANANARCHY_DIR/prebuilt/bananarchy-daemons/usr/bin/bananarchy-cover-idle" ] || \
     [ ! -x "$BANANARCHY_DIR/prebuilt/bananarchy-daemons/usr/bin/bananarchy-volume-keys" ] || \
     [ ! -x "$BANANARCHY_DIR/prebuilt/bananarchy-daemons/usr/bin/bananarchy-imsctl" ] || \
     [ ! -x "$BANANARCHY_DIR/prebuilt/bananarchy-daemons/usr/bin/bananarchy-imsd" ] || \
     [ ! -x "$BANANARCHY_DIR/prebuilt/bananarchy-daemons/usr/bin/bananarchy-blackboxd" ]; then
    echo "[auto-deps] Missing compiled idle/IMS daemons; running scripts/build-bananarchy-daemons.sh..."
    "$BANANARCHY_DIR/scripts/build-bananarchy-daemons.sh"
  fi

  if [ ! -f "$BANANARCHY_DIR/prebuilt/bantam/bantam" ]; then
    echo "[auto-deps] Missing prebuilt bantam binary; running scripts/build-bantam.sh..."
    "$BANANARCHY_DIR/scripts/build-bantam.sh"
  fi
}

ensure_prebuilt_artifacts

# prebuilt/ is the single source of truth for compiled artifacts.
"$BANANARCHY_DIR/scripts/sync-prebuilt-overlay.sh"

# Verify that this clone can rebuild before touching any rootfs data.
if [ "${BANANARCHY_SKIP_PRECHECK:-0}" != "1" ]; then
  "$BANANARCHY_DIR/scripts/check-rebuild.sh" --for-rebuild "$TARGET_DEVICE"
fi

# Create a complete armv7 rootfs from scratch when it is missing or stale.
"$BANANARCHY_DIR/scripts/bootstrap-rootfs.sh" "$ROOTFS_HOST" "$TARGET_DEVICE"

docker run --rm -v "$ROOTFS_HOST:/rootfs" alpine:3.24 chown -R "$(id -u):$(id -g)" /rootfs

if [ -x "$BANANARCHY_DIR/scripts/apply-bananarchy-overlay.sh" ]; then
  "$BANANARCHY_DIR/scripts/apply-bananarchy-overlay.sh" "$ROOTFS_HOST" "$TARGET_DEVICE"
fi

BANANARCHY_VERSION="$("$BANANARCHY_DIR/scripts/version.sh" --print)"
BANANARCHY_CODENAME="$("$BANANARCHY_DIR/scripts/version.sh" --print-codename)"
"$BANANARCHY_DIR/scripts/version.sh" "$ROOTFS_HOST" >/dev/null

exec docker run --rm --network=host \
  -e HOST_UID="$(id -u)" \
  -e HOST_GID="$(id -g)" \
  -e TARGET_DEVICE="$TARGET_DEVICE" \
  -e RUN_MKINITFS="$RUN_MKINITFS" \
  -e BANANARCHY_VERSION="$BANANARCHY_VERSION" \
  -e BANANARCHY_CODENAME="$BANANARCHY_CODENAME" \
  -e BANANARCHY_ALPINE_MIRROR="${BANANARCHY_ALPINE_MIRROR:-}" \
  -e BANANARCHY_PMOS_MIRROR="${BANANARCHY_PMOS_MIRROR:-}" \
  -v "$ROOTFS_HOST:/rootfs" \
  -v "$IMAGES_HOST:/images" \
  -v "$BANANARCHY_DIR:/bananarchy:ro" \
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

  apk add --no-cache \
    busybox-static \
    kmod \
    pax-utils \
    python3 \
    postmarketos-mkinitfs \
    boot-deploy \
    mkbootimg \
    devicepkg-utils \
    e2fsprogs \
    e2fsprogs-extra \
    util-linux \
    sfdisk \
    coreutils \
    glib \
    android-tools \
    zstd >/dev/null

  ROOTFS="/rootfs"
  BOOT_UUID="a1b2c3d4-8110-4000-8000-000000000001"
  ROOT_UUID="a1b2c3d4-8110-4000-8000-000000000002"

  # Build-only residue: apk index caches, apk transaction logs, and third-party
  # gettext trees (preserve bananarchy/neoui translation catalogs).
  # Safe to call more than once.
  strip_build_residue() {
    rm -rf "$ROOTFS/var/cache/apk" 2>/dev/null || true
    mkdir -p "$ROOTFS/var/cache/apk"
    rm -f "$ROOTFS/var/log"/apk.log* 2>/dev/null || true
    if [ -d "$ROOTFS/usr/share/locale" ]; then
      find "$ROOTFS/usr/share/locale" -type f \
        ! -name 'bananarchy.mo' ! -name 'neoui.mo' ! -name 'libneoui.mo' \
        -delete 2>/dev/null || true
      find "$ROOTFS/usr/share/locale" -mindepth 1 -type d -empty \
        -delete 2>/dev/null || true
    fi
  }

  echo "============================================================"
  echo "Building Bananarchy Linux $BANANARCHY_VERSION ($BANANARCHY_CODENAME) (Sxmo 240x320) for: $TARGET_DEVICE"
  echo "Source rootfs: $ROOTFS"
  echo "============================================================"

  echo "[0/5] Checking target rootfs dependencies..."
  cp /etc/apk/repositories "$ROOTFS/etc/apk/repositories" 2>/dev/null || true
  mkdir -p "$ROOTFS/etc/apk/keys"
  cp /bananarchy/keys/* "$ROOTFS/etc/apk/keys/" 2>/dev/null || true

  REQUIRED_PKGS="$(grep -v "^[[:space:]]*#" /bananarchy/scripts/rootfs-packages.txt | grep -v "^[[:space:]]*$" | tr "\n" " ")"

  MISSING_PKGS=""
  INSTALLED_DB="$ROOTFS/lib/apk/db/installed"
  INSTALLED_SET=""
  if [ -f "$INSTALLED_DB" ]; then
    INSTALLED_SET="$(awk "
      /^P:/ { print substr(\$0, 3) }
      /^p:/ {
        line = substr(\$0, 3)
        n = split(line, arr, \" \")
        for (i = 1; i <= n; i++) {
          sub(/=.*/, \"\", arr[i])
          print arr[i]
        }
      }
    " "$INSTALLED_DB" | sort -u)"
  fi
  for pkg in $REQUIRED_PKGS; do
    if ! printf "%s\n" "$INSTALLED_SET" | grep -Fxq "$pkg"; then
      MISSING_PKGS="$MISSING_PKGS $pkg"
    fi
  done

  # Verify critical runtime binaries exist even if listed in apk db
  [ -e "$ROOTFS/bin/bash" ] || [ -L "$ROOTFS/bin/bash" ] || MISSING_PKGS="$MISSING_PKGS bash"
  [ -e "$ROOTFS/usr/bin/tor" ] || [ -L "$ROOTFS/usr/bin/tor" ] || MISSING_PKGS="$MISSING_PKGS tor"
  [ -e "$ROOTFS/usr/sbin/openvpn" ] || [ -L "$ROOTFS/usr/sbin/openvpn" ] || MISSING_PKGS="$MISSING_PKGS openvpn"
  [ -e "$ROOTFS/usr/bin/wg" ] || [ -L "$ROOTFS/usr/bin/wg" ] || MISSING_PKGS="$MISSING_PKGS wireguard-tools-wg"
  [ -e "$ROOTFS/usr/bin/wg-quick" ] || [ -L "$ROOTFS/usr/bin/wg-quick" ] || MISSING_PKGS="$MISSING_PKGS wireguard-tools-wg-quick"
  [ -e "$ROOTFS/usr/sbin/iptables" ] || [ -L "$ROOTFS/usr/sbin/iptables" ] || MISSING_PKGS="$MISSING_PKGS iptables"
  [ -e "$ROOTFS/usr/sbin/ip6tables" ] || [ -L "$ROOTFS/usr/sbin/ip6tables" ] || MISSING_PKGS="$MISSING_PKGS ip6tables"
  [ -e "$ROOTFS/sbin/ip" ] || [ -L "$ROOTFS/sbin/ip" ] || MISSING_PKGS="$MISSING_PKGS iproute2"
  [ -e "$ROOTFS/usr/bin/yabasic" ] || [ -L "$ROOTFS/usr/bin/yabasic" ] || MISSING_PKGS="$MISSING_PKGS yabasic"
  [ -e "$ROOTFS/usr/bin/curl" ] || [ -L "$ROOTFS/usr/bin/curl" ] || MISSING_PKGS="$MISSING_PKGS curl"
  [ -e "$ROOTFS/usr/bin/scrot" ] || [ -L "$ROOTFS/usr/bin/scrot" ] || MISSING_PKGS="$MISSING_PKGS scrot"

  # Scan ELF binaries and plugins for missing shared libraries (so:<lib>)
  EXISTING_LIBS="$(find "$ROOTFS/lib" "$ROOTFS/usr/lib" \( -type f -o -type l \) -name "*.so*" 2>/dev/null | sed "s|.*/||" | sort -u || true)"
  NEEDED_LIBS="$(scanelf -q -n -R \
    "$ROOTFS/usr/bin" \
    "$ROOTFS/usr/lib/dwm/plugins" \
    "$ROOTFS/usr/lib/fcitx5" \
    "$ROOTFS/usr/lib/xorg" 2>/dev/null | \
    awk "{print \$1}" | tr "," "\n" | sort -u || true)"
  for so in $NEEDED_LIBS; do
    [ -z "$so" ] && continue
    if ! printf "%s\n" "$EXISTING_LIBS" | grep -Fxq "$so"; then
      MISSING_PKGS="$MISSING_PKGS so:$so"
    fi
  done

  # Retired world entries must go first: apk cannot install C sudo while the
  # Rust sudo-rs still owns cmd:sudo in world.
  /bananarchy/scripts/prune-rootfs-packages.sh "$ROOTFS" world

  if [ -n "$MISSING_PKGS" ]; then
    echo "  -> Installing missing dependencies into $ROOTFS:$MISSING_PKGS"
    # shellcheck disable=SC2086
    apk --root "$ROOTFS" --arch armv7 add --no-scripts $MISSING_PKGS
    /bananarchy/scripts/apply-bananarchy-overlay.sh "$ROOTFS" "$TARGET_DEVICE"
  else
    echo "  -> All target rootfs packages and shared libraries are present."
  fi

  /bananarchy/scripts/prune-rootfs-packages.sh "$ROOTFS" purge
  strip_build_residue

  if [ ! -f "$ROOTFS/usr/sbin/ModemManager" ]; then
    echo "Error: $ROOTFS/usr/sbin/ModemManager is missing" >&2
    exit 1
  fi
  if [ ! -f "$ROOTFS/usr/lib/ModemManager/libmm-plugin-qcom-soc.so" ] && \
     ! grep -qaF "mm_builtin_plugins_load" "$ROOTFS/usr/sbin/ModemManager"; then
    echo "Error: ModemManager has neither loadable plugins in /usr/lib/ModemManager/ nor builtin plugins!" >&2
    exit 1
  fi

  echo "[1/5] Normalizing rootfs permissions and UIDs/GIDs..."
  chown -R 0:0 "$ROOTFS"
  chmod 755 "$ROOTFS" 2>/dev/null || true
  chmod 700 "$ROOTFS/root" 2>/dev/null || true
  chmod 1777 "$ROOTFS/tmp" "$ROOTFS/var/tmp" 2>/dev/null || true
  chmod 555 "$ROOTFS/var/empty" 2>/dev/null || true
  chmod 750 "$ROOTFS/etc/doas.d" "$ROOTFS/etc/polkit-1/rules.d" 2>/dev/null || true
  if [ -e "$ROOTFS/etc/shadow" ]; then
    chown 0:42 "$ROOTFS/etc/shadow"
    chmod 640 "$ROOTFS/etc/shadow"
  fi
  if [ -e "$ROOTFS/etc/shadow-" ]; then
    chown 0:42 "$ROOTFS/etc/shadow-"
    chmod 640 "$ROOTFS/etc/shadow-"
  fi
  rm -f "$ROOTFS/etc/doas.d/wheel.conf"
  if [ -e "$ROOTFS/etc/doas.d/50-sxmo.conf" ]; then
    chmod 600 "$ROOTFS/etc/doas.d/50-sxmo.conf"
  fi
  if [ -e "$ROOTFS/etc/sudoers.d/wheel" ]; then
    chmod 440 "$ROOTFS/etc/sudoers.d/wheel"
  fi
  for nmconn in \
    "$ROOTFS/usr/lib/NetworkManager/system-connections"/*.nmconnection \
    "$ROOTFS/etc/NetworkManager/system-connections"/*.nmconnection; do
    [ -f "$nmconn" ] && chmod 0600 "$nmconn"
  done
  if [ -e "$ROOTFS/etc/init.d/loopback" ]; then
    mkdir -p "$ROOTFS/etc/runlevels/boot"
    ln -sf /etc/init.d/loopback "$ROOTFS/etc/runlevels/boot/loopback"
  fi
  MB_GID="$(awk -F: "/^messagebus:/ {print \$3}" "$ROOTFS/etc/group" 2>/dev/null || true)"
  MB_GID="${MB_GID:-103}"
  if [ -e "$ROOTFS/usr/libexec/dbus-daemon-launch-helper" ]; then
    chown "0:$MB_GID" "$ROOTFS/usr/libexec/dbus-daemon-launch-helper"
    chmod 4750 "$ROOTFS/usr/libexec/dbus-daemon-launch-helper"
  fi
  PK_UID="$(awk -F: "/^polkitd:/ {print \$3}" "$ROOTFS/etc/passwd" 2>/dev/null || true)"
  PK_GID="$(awk -F: "/^polkitd:/ {print \$3}" "$ROOTFS/etc/group" 2>/dev/null || true)"
  if [ -n "$PK_UID" ] && [ -n "$PK_GID" ] && [ -d "$ROOTFS/etc/polkit-1/rules.d" ]; then
    chown "$PK_UID:$PK_GID" "$ROOTFS/etc/polkit-1/rules.d"
    chmod 750 "$ROOTFS/etc/polkit-1/rules.d"
  fi
  if [ -e "$ROOTFS/usr/sbin/unix_chkpwd" ]; then
    chown 0:42 "$ROOTFS/usr/sbin/unix_chkpwd"
    chmod 2755 "$ROOTFS/usr/sbin/unix_chkpwd"
  fi
  if [ -e "$ROOTFS/usr/bin/wall" ]; then
    chown 0:5 "$ROOTFS/usr/bin/wall"
    chmod 2755 "$ROOTFS/usr/bin/wall"
  fi
  if [ -e "$ROOTFS/usr/bin/Xorg" ] && [ ! -L "$ROOTFS/usr/bin/Xorg" ]; then
    chown 0:0 "$ROOTFS/usr/bin/Xorg"
    chmod 0755 "$ROOTFS/usr/bin/Xorg"
  fi
  for suid_bin in \
    "$ROOTFS/bin/su" \
    "$ROOTFS/bin/mount" \
    "$ROOTFS/bin/umount" \
    "$ROOTFS/usr/bin/doas" \
    "$ROOTFS/usr/bin/sudo" \
    "$ROOTFS/usr/bin/pkexec" \
    "$ROOTFS/usr/lib/polkit-1/polkit-agent-helper-1" \
    "$ROOTFS/usr/bin/fusermount3" \
    "$ROOTFS/usr/bin/passwd" \
    "$ROOTFS/usr/bin/gpasswd" \
    "$ROOTFS/usr/bin/chsh" \
    "$ROOTFS/usr/bin/chfn" \
    "$ROOTFS/usr/bin/chage" \
    "$ROOTFS/usr/bin/expiry" \
    "$ROOTFS/usr/bin/bananarchy-engmenu-exec"; do
    if [ -e "$suid_bin" ] && [ ! -L "$suid_bin" ]; then
      chmod 4755 "$suid_bin"
    fi
  done
  if [ -d "$ROOTFS/home/user" ]; then
    chown -R 10000:10000 "$ROOTFS/home/user"
  fi
  if [ -d "$ROOTFS/var/lib/tor" ]; then
    TOR_UID="$(awk -F: "/^tor:/ {print \$3}" "$ROOTFS/etc/passwd" 2>/dev/null || true)"
    TOR_GID="$(awk -F: "/^tor:/ {print \$4}" "$ROOTFS/etc/passwd" 2>/dev/null || true)"
    chown -R "${TOR_UID:-109}:${TOR_GID:-114}" "$ROOTFS/var/lib/tor"
    chmod 0700 "$ROOTFS/var/lib/tor"
  fi
  # chronyd drops privileges to the chrony user; root-owned driftfile dirs
  # make it log "Permission denied" and lose its frequency estimate on reboot.
  if [ -d "$ROOTFS/var/lib/chrony" ]; then
    CHRONY_UID="$(awk -F: "/^chrony:/ {print \$3}" "$ROOTFS/etc/passwd" 2>/dev/null || true)"
    CHRONY_GID="$(awk -F: "/^chrony:/ {print \$4}" "$ROOTFS/etc/passwd" 2>/dev/null || true)"
    chown -R "${CHRONY_UID:-101}:${CHRONY_GID:-102}" "$ROOTFS/var/lib/chrony"
    chmod 0750 "$ROOTFS/var/lib/chrony"
  fi

  depmod -b "$ROOTFS" 6.12.1-msm8916

  # Automatically regenerate boot.img/initramfs if switching target devices
  LAST_DEV_FILE="$ROOTFS/boot/.bananarchy_target_device"
  LAST_DEV="$(cat "$LAST_DEV_FILE" 2>/dev/null || true)"
  if [ "$RUN_MKINITFS" = "--mkinitfs" ] || [ ! -f "$ROOTFS/boot/initramfs" ] || [ "$LAST_DEV" != "$TARGET_DEVICE" ]; then
    echo "[2/5] Running depmod and mkinitfs inside $ROOTFS (target: $TARGET_DEVICE)..."
    rm -rf "$ROOTFS/tmp/hostbin"
    mkdir -p "$ROOTFS/tmp/hostbin"
    cp /bin/busybox.static "$ROOTFS/tmp/hostbin/busybox.static"
    for app in $(/bin/busybox.static --list); do
      ln -sf /tmp/hostbin/busybox.static "$ROOTFS/tmp/hostbin/$app"
    done
    for bin in \
      /sbin/depmod \
      /usr/sbin/mkinitfs \
      /usr/bin/boot-deploy \
      /usr/bin/generate-kernel-cmdline \
      /usr/bin/mkbootimg \
      /usr/bin/mkbootimg-osm0sis \
      /usr/bin/zstd; do
      if [ -e "$bin" ]; then
        rm -f "$ROOTFS/tmp/hostbin/$(basename "$bin")"
        cp -L "$bin" "$ROOTFS/tmp/hostbin/"
      fi
    done
    rm -f "$ROOTFS/tmp/hostbin/df"
    cat > "$ROOTFS/tmp/hostbin/df" <<EOF
#!/tmp/hostbin/sh
printf "Filesystem 1024-blocks Used Available Capacity Mounted on\n/dev/root 52428800 5242880 47185920 10%% /\n"
EOF
    chmod +x "$ROOTFS/tmp/hostbin/df"
    mkdir -p "$ROOTFS/proc/1/root"
    cp /lib/ld-musl-x86_64.so.1 "$ROOTFS/lib/"
    cp -a /usr/lib/libgcc_s.so* "$ROOTFS/tmp/hostbin/" 2>/dev/null || true
    cp -aL /lib/libz.so* /usr/lib/libz.so* /usr/lib/libzstd.so* /usr/lib/liblzma.so* /lib/libcrypto.so* /usr/lib/libcrypto.so* "$ROOTFS/tmp/hostbin/" 2>/dev/null || true
    ln -sf /tmp/hostbin/busybox.static "$ROOTFS/bin/sh"

    chroot_rc=0
    chroot "$ROOTFS" /tmp/hostbin/busybox.static sh -e -c "
      export PATH=/tmp/hostbin:/usr/sbin:/usr/bin:/sbin:/bin
      export LD_LIBRARY_PATH=/tmp/hostbin:/lib:/usr/lib
      /tmp/hostbin/mkinitfs
    " || chroot_rc=$?

    ln -sf /bin/busybox "$ROOTFS/bin/sh"
    rm -rf "$ROOTFS/tmp/hostbin" "$ROOTFS/lib/ld-musl-x86_64.so.1" "$ROOTFS/proc/1"
    if [ "$chroot_rc" -ne 0 ]; then
      exit "$chroot_rc"
    fi
    echo "$TARGET_DEVICE" > "$LAST_DEV_FILE"
  else
    echo "[2/5] Using existing $ROOTFS/boot/initramfs (pass --mkinitfs to regenerate)..."
  fi

  echo "[3/5] Creating ext2 boot (256 MiB) and ext4 root filesystems..."
  strip_build_residue
  mkdir -p "$ROOTFS/sbin"
  ln -sfn /bin/busybox "$ROOTFS/sbin/init"
  APK_CACHE_LEFT="$(ls -A "$ROOTFS/var/cache/apk" 2>/dev/null || true)"
  APK_LOGS_LEFT="$(ls "$ROOTFS/var/log"/apk.log* 2>/dev/null || true)"
  if [ -n "$APK_CACHE_LEFT" ] || [ -n "$APK_LOGS_LEFT" ]; then
    echo "Error: apk cache/log still present in target rootfs" >&2
    exit 1
  fi
  BOOT_IMG="/tmp/boot.ext2"
  ROOT_IMG="/tmp/root.ext4"
  rm -f "$BOOT_IMG" "$ROOT_IMG"

  BOOT_MB=256
  truncate -s "${BOOT_MB}M" "$BOOT_IMG"
  mke2fs -t ext2 -F -q -L "pmOS_boot" -U "$BOOT_UUID" -d "$ROOTFS/boot" "$BOOT_IMG"

  USED_KB="$(du -sk "$ROOTFS" | awk "{print \$1}")"
  ROOT_MB=$(( (USED_KB / 1024) * 125 / 100 + 160 ))

  SAVED_BOOT="/tmp/saved-boot"
  rm -rf "$SAVED_BOOT"
  mv "$ROOTFS/boot" "$SAVED_BOOT"
  mkdir -p "$ROOTFS/boot"
  chown 0:0 "$ROOTFS/boot"
  chmod 755 "$ROOTFS/boot"

  truncate -s "${ROOT_MB}M" "$ROOT_IMG"
  mke2fs -t ext4 -O ^metadata_csum -F -q -L "pmOS_root" -i 8192 -U "$ROOT_UUID" -d "$ROOTFS" "$ROOT_IMG"

  rm -rf "$ROOTFS/boot"
  mv "$SAVED_BOOT" "$ROOTFS/boot"

  echo "[4/5] Assembling partitioned MBR raw image..."
  RAW_IMG="/images/bananarchy-$TARGET_DEVICE.img"
  TOTAL_MB=$(( 1 + BOOT_MB + ROOT_MB ))
  rm -f "$RAW_IMG" \
        "/images/bananarchy-$TARGET_DEVICE.sparse.img" \
        "/images/nokia-argon-sxmo.sparse.img" \
        "/images/nokia-argon-sxmo.img" \
        "/images/boot-nokia-argon-sxmo.img"
  truncate -s "${TOTAL_MB}M" "$RAW_IMG"

  BOOT_SECTORS=$(( BOOT_MB * 2048 ))
  ROOT_START_SECTOR=$(( 2048 + BOOT_SECTORS ))

  sfdisk --quiet "$RAW_IMG" <<SFEOF
label: dos
unit: sectors

start=2048, size=$BOOT_SECTORS, type=83, bootable
start=$ROOT_START_SECTOR, type=83
SFEOF

  dd if="$BOOT_IMG" of="$RAW_IMG" bs=1M seek=1 conv=notrunc,sparse status=none
  dd if="$ROOT_IMG" of="$RAW_IMG" bs=1M seek=$(( 1 + BOOT_MB )) conv=notrunc,sparse status=none
  rm -f "$BOOT_IMG" "$ROOT_IMG"

  # Export the Android boot image separately. The 2720 Flip needs it in the
  # 'recovery' partition (Volume Up boot) instead of lk2nd in 'boot'.
  cp -a "$ROOTFS/boot/boot.img" "/images/boot-bananarchy-$TARGET_DEVICE.img"
  echo "[+] Exported standalone boot image: /images/boot-bananarchy-$TARGET_DEVICE.img"

  echo "[5/5] Restoring host user ownership on $ROOTFS for easy host editing..."
  chown -R "$HOST_UID:$HOST_GID" "$ROOTFS" "/images"
  chmod -R u+rwX "$ROOTFS"

  echo "Built Bananarchy image for $TARGET_DEVICE:"
  ls -lh "$RAW_IMG"
'
