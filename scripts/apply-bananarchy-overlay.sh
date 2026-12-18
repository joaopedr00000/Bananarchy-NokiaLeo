#!/bin/sh
# Apply Bananarchy prebuilt binaries, DTBs, panel firmwares, artwork, and Sxmo 240x320 overlay to a target rootfs
set -eu
umask 022

BASE_DIR="$(cd "$(dirname "$0")/.." && pwd)"
TARGET_ROOTFS="${1:-${ROOTFS_DIR:-$BASE_DIR/rootfs-leo}}"
DEVICE="${2:-nokia-leo}"
case "$DEVICE" in nokia-leo|leo) ;; *) echo "LEO only: unsupported target $DEVICE" >&2; exit 1 ;; esac

if [ ! -d "$TARGET_ROOTFS" ]; then
  echo "Error: Target rootfs directory does not exist: $TARGET_ROOTFS" >&2
  exit 1
fi

case "$DEVICE" in
  nokia-argon|argon)
    DEVICE="nokia-argon"
    DEVICE_DIR="nokia-argon"
    DEVICEINFO_FILE="deviceinfo"
    DTB_FILE="qcom-msm8905-nokia-argon.dtb"
    LID_PROFILE="slider"
    ;;
  nokia-beatles|beatles)
    DEVICE="nokia-beatles"
    DEVICE_DIR="nokia-beatles"
    DEVICEINFO_FILE="deviceinfo"
    DTB_FILE="qcom-msm8905-nokia-beatles.dtb"
    LID_PROFILE="flip"
    ;;
  nokia-coconut|nokia-tough|coconut|tough)
    DEVICE="nokia-coconut"
    DEVICE_DIR="nokia-coconut"
    DEVICEINFO_FILE="deviceinfo"
    DTB_FILE="qcom-msm8905-nokia-coconut.dtb"
    LID_PROFILE="none"
    ;;
  nokia-sparkler|sparkler)
    DEVICE="nokia-sparkler"
    DEVICE_DIR="nokia-sparkler"
    DEVICEINFO_FILE="deviceinfo"
    DTB_FILE="qcom-msm8909-nokia-sparkler.dtb"
    LID_PROFILE="none"
    ;;
  nokia-leo|leo)
    DEVICE="nokia-leo"
    DEVICE_DIR="nokia-sparkler"
    DEVICEINFO_FILE="deviceinfo.nokia-leo"
    DTB_FILE="qcom-msm8909-nokia-leo.dtb"
    LID_PROFILE="none"
    ;;
  *)
    echo "Error: Unsupported device '$DEVICE'." >&2
    echo "Supported devices: nokia-argon, nokia-beatles, nokia-coconut, nokia-sparkler, nokia-leo" >&2
    exit 1
    ;;
esac

if command -v docker >/dev/null 2>&1; then
  echo "[0/4] Verifying prebuilt artifacts..."
  if [ ! -f "$BASE_DIR/prebuilt/liblapse/lib/liblapse.a" ] || \
     [ ! -f "$BASE_DIR/prebuilt/liblapse/lib/liblapse_t2c.a" ]; then
    echo "  -> Missing prebuilt liblapse archives; running scripts/build-liblapse.sh..."
    "$BASE_DIR/scripts/build-liblapse.sh"
  fi
  if [ ! -f "$BASE_DIR/prebuilt/sxmo-x11/usr/lib/libneoui.so" ] || \
     [ ! -f "$BASE_DIR/prebuilt/sxmo-x11/usr/bin/dwm" ] || \
     [ ! -f "$BASE_DIR/prebuilt/sxmo-x11/usr/bin/st" ] || \
     [ ! -f "$BASE_DIR/prebuilt/sxmo-x11/usr/lib/dwm/plugins/dmenu.so" ] || \
     [ ! -f "$BASE_DIR/prebuilt/sxmo-x11/usr/lib/dwm/plugins/engmenu.so" ] || \
     [ ! -f "$BASE_DIR/prebuilt/sxmo-x11/usr/lib/dwm/plugins/privacy.so" ] || \
     [ ! -f "$BASE_DIR/prebuilt/sxmo-x11/usr/lib/dwm/plugins/quagr.so" ] || \
     [ ! -f "$BASE_DIR/prebuilt/sxmo-x11/usr/lib/dwm/plugins/alarm.so" ] || \
     [ ! -f "$BASE_DIR/prebuilt/sxmo-x11/usr/lib/dwm/plugins/calendar.so" ] || \
     [ ! -f "$BASE_DIR/prebuilt/sxmo-x11/usr/lib/dwm/plugins/qr.so" ] || \
     [ ! -f "$BASE_DIR/prebuilt/sxmo-x11/usr/lib/dwm/plugins/bauth.so" ] || \
     [ ! -f "$BASE_DIR/prebuilt/sxmo-x11/usr/lib/dwm/plugins/rpn.so" ] || \
     [ ! -f "$BASE_DIR/prebuilt/sxmo-x11/usr/lib/dwm/plugins/locale.so" ] || \
     [ ! -f "$BASE_DIR/prebuilt/sxmo-x11/usr/lib/dwm/plugins/kbd.so" ] || \
     [ ! -f "$BASE_DIR/prebuilt/sxmo-x11/usr/lib/dwm/plugins/blackbox.so" ]; then
    echo "  -> Missing prebuilt sxmo-x11/NeoUI artifacts; running scripts/build-sxmo-x11.sh..."
    "$BASE_DIR/scripts/build-sxmo-x11.sh"
  fi
  if [ ! -f "$BASE_DIR/prebuilt/games/usr/bin/snake" ] || \
     [ ! -f "$BASE_DIR/prebuilt/games/usr/bin/tetris" ] || \
     [ ! -f "$BASE_DIR/prebuilt/games/usr/bin/scoundrel" ] || \
     [ ! -f "$BASE_DIR/prebuilt/games/usr/bin/gambatte" ] || \
     [ ! -f "$BASE_DIR/prebuilt/games/usr/bin/remedy" ]; then
    echo "  -> Missing prebuilt games/emulators; running scripts/build-games.sh..."
    "$BASE_DIR/scripts/build-games.sh"
  fi
  if [ ! -f "$BASE_DIR/prebuilt/gsocket/usr/bin/gs-netcat" ] || \
     [ ! -f "$BASE_DIR/prebuilt/gsocket/usr/lib/gsocket_dso.so.0" ]; then
    echo "  -> Missing prebuilt gsocket binaries; running scripts/build-gsocket.sh..."
    "$BASE_DIR/scripts/build-gsocket.sh"
  fi
  if [ ! -f "$BASE_DIR/prebuilt/fcitx5-t9/usr/lib/fcitx5/libt9.so" ]; then
    echo "  -> Missing prebuilt fcitx5-t9 engine; running scripts/build-fcitx5-t9.sh..."
    "$BASE_DIR/scripts/build-fcitx5-t9.sh"
  fi
  if [ ! -f "$BASE_DIR/prebuilt/xlibre/usr/bin/Xorg" ] || \
     [ ! -f "$BASE_DIR/prebuilt/xlibre/usr/lib/xorg/modules/xlibre-25/drivers/modesetting_drv.so" ]; then
    echo "  -> Missing prebuilt Xlibre server/drivers; running scripts/build-xlibre.sh..."
    "$BASE_DIR/scripts/build-xlibre.sh"
  fi
  if [ ! -f "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/dtbs/$DTB_FILE" ] || \
     [ ! -f "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/drm/msm.ko.zst" ] || \
     [ ! -f "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/drm/drm_mipi_dbi.ko.zst" ] || \
     [ ! -f "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/drm/panel-mipi-dbi.ko.zst" ] || \
     [ ! -f "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/netfilter/xt_owner.ko.zst" ] || \
     [ ! -f "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/netfilter/nft_redir.ko.zst" ] || \
     [ ! -f "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/leds/leds-msm8905-torch.ko.zst" ] || \
     [ ! -f "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/camera/msm8905-cam.ko.zst" ] || \
     [ ! -f "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/mux/mux-core.ko.zst" ] || \
     [ ! -f "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/mux/mux-gpio.ko.zst" ] || \
     [ ! -f "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/spi/spi-mux.ko.zst" ]; then
    echo "  -> Missing prebuilt kernel modules or DTBs; running scripts/build-kernel-audio.sh..."
    "$BASE_DIR/scripts/build-kernel-audio.sh"
  fi
  for _req_daemon in bananarchy-lid bananarchy-cover-idle bananarchy-volume-keys \
                     bananarchy-dsds bananarchy-modemmonitor bananarchy-soundmonitor \
                     bananarchy-notifmonitor bananarchy-run-aligned \
                     bananarchy-session-loop bananarchy-imsctl bananarchy-imsd \
                     bananarchy-blackboxd; do
    if [ ! -x "$BASE_DIR/prebuilt/bananarchy-daemons/usr/bin/$_req_daemon" ]; then
      echo "  -> Missing compiled daemons; running scripts/build-bananarchy-daemons.sh..."
      "$BASE_DIR/scripts/build-bananarchy-daemons.sh"
      break
    fi
  done
  if [ ! -f "$BASE_DIR/prebuilt/bananarchy-daemons/usr/lib/libmm-wds-bind.so" ]; then
    echo "  -> Missing compiled libmm-wds-bind.so; running scripts/build-bananarchy-daemons.sh..."
    "$BASE_DIR/scripts/build-bananarchy-daemons.sh"
  fi
  if [ ! -f "$BASE_DIR/prebuilt/bantam/bantam" ]; then
    echo "  -> Missing prebuilt bantam binary; running scripts/build-bantam.sh..."
    "$BASE_DIR/scripts/build-bantam.sh"
  fi
  for _req_lang in es de fr nl pt ru uk zh_CN; do
    if [ ! -f "$BASE_DIR/prebuilt/i18n/usr/share/locale/$_req_lang/LC_MESSAGES/bananarchy.mo" ]; then
      echo "  -> Missing prebuilt i18n catalog for $_req_lang; running scripts/build-i18n.sh..."
      "$BASE_DIR/scripts/build-i18n.sh"
      break
    fi
  done
fi

# Keep the source bind mount read-only. Never import runner UIDs from git
# into system files or replace the owners of unrelated apk-managed paths.
if [ "$(id -u)" != 0 ]; then
  exec docker run --rm -v "$BASE_DIR:/bananarchy:ro" -v "$(realpath "$TARGET_ROOTFS"):/rootfs" \
    -e BANANARCHY_VERSION -e BANANARCHY_CODENAME alpine:3.24 sh -ec '
      apk add --no-cache coreutils glib python3 >/dev/null
      exec /bananarchy/scripts/apply-bananarchy-overlay.sh /rootfs "$1"
    ' sh "$DEVICE"
fi
copy_overlay() {
  # Replace package symlinks instead of following absolute paths outside the rootfs.
  cp -af --remove-destination --no-preserve=ownership "$@"
}

echo "[1/4] Installing Bananarchy rootfs overlay (artwork, branding, Sxmo 240x320, UCM, udev)..."
rm -f "$TARGET_ROOTFS/usr/bin/bantam" "$TARGET_ROOTFS/usr/local/bin/bantam" "$TARGET_ROOTFS/etc/doas.d/wheel.conf"
copy_overlay "$BASE_DIR/overlay/rootfs/." "$TARGET_ROOTFS/"
# LEO helper scripts are trusted root-owned executable entrypoints.
for helper in leo-cpu-governor.sh leo-cpu-governor-menu.sh leo-app-install.sh leo-app-store.sh leo-torch-toggle.sh leo-manual-time.sh leo-home-keys.sh leo-apn.py leo-wifi-check.sh leo-tasks.py; do
  chown 0:0 "$TARGET_ROOTFS/usr/bin/$helper"
  chmod 0755 "$TARGET_ROOTFS/usr/bin/$helper"
done
chown 0:0 "$TARGET_ROOTFS/etc/local.d/11-leo-cpu-governor.start"
chmod 0755 "$TARGET_ROOTFS/etc/local.d/11-leo-cpu-governor.start"
rm -f "$TARGET_ROOTFS/usr/bin/bananarchy-lid.py" \
      "$TARGET_ROOTFS/usr/bin/bananarchy-cover-idle.py" \
      "$TARGET_ROOTFS/usr/bin/bananarchy-volume-keys.py" \
      "$TARGET_ROOTFS/usr/lib/kernel-cmdline.d/50-device-nokia-tough.conf"
for daemon in bananarchy-lid bananarchy-cover-idle bananarchy-volume-keys \
              bananarchy-dsds bananarchy-modemmonitor bananarchy-soundmonitor \
              bananarchy-notifmonitor bananarchy-run-aligned \
              bananarchy-session-loop bananarchy-imsctl bananarchy-imsd \
              bananarchy-blackboxd; do
  copy_overlay "$BASE_DIR/prebuilt/bananarchy-daemons/usr/bin/$daemon" \
    "$TARGET_ROOTFS/usr/bin/$daemon"
  chmod 0755 "$TARGET_ROOTFS/usr/bin/$daemon"
done
for _lang in es de fr nl pt pt_BR ru uk zh_CN; do
  _mo="$BASE_DIR/prebuilt/i18n/usr/share/locale/$_lang/LC_MESSAGES/bananarchy.mo"
  if [ -f "$_mo" ]; then
    mkdir -p "$TARGET_ROOTFS/usr/share/locale/$_lang/LC_MESSAGES"
    cp -f "$_mo" "$TARGET_ROOTFS/usr/share/locale/$_lang/LC_MESSAGES/bananarchy.mo"
    chmod 0644 "$TARGET_ROOTFS/usr/share/locale/$_lang/LC_MESSAGES/bananarchy.mo"
  fi
done
ln -sfn /bin/busybox "$TARGET_ROOTFS/sbin/init"

# Some rootfs trees were snapshotted before BusyBox installed its applet
# symlinks. /bin/ash is the "user" login shell and /bin/grep is used by
# openrc-run.sh; without them sshd rejects the account and the udev service
# fails, leaving /dev/input/event* root-owned and untagged so Xorg cannot
# attach the keypad. Never overwrite a real binary, only fill in gaps.
APPLET_LIST="$BASE_DIR/scripts/busybox-applets.txt"
if [ -f "$APPLET_LIST" ]; then
  while IFS= read -r applet; do
    [ -n "$applet" ] || continue
    if [ ! -e "$TARGET_ROOTFS/bin/$applet" ]; then
      [ ! -L "$TARGET_ROOTFS/bin/$applet" ] || \
        rm -f "$TARGET_ROOTFS/bin/$applet"
      ln -s /bin/busybox "$TARGET_ROOTFS/bin/$applet"
    fi
  done < "$APPLET_LIST"
fi
# /sbin was pruned too: reboot/poweroff/halt (Sxmo power menu), syslogd,
# klogd, mdev, ip-* helpers and the ifconfig/route tools live there.
SBIN_LIST="$BASE_DIR/scripts/busybox-sbin-applets.txt"
if [ -f "$SBIN_LIST" ]; then
  while IFS= read -r applet; do
    [ -n "$applet" ] || continue
    if [ ! -e "$TARGET_ROOTFS/sbin/$applet" ]; then
      [ ! -L "$TARGET_ROOTFS/sbin/$applet" ] || \
        rm -f "$TARGET_ROOTFS/sbin/$applet"
      ln -s /bin/busybox "$TARGET_ROOTFS/sbin/$applet"
    fi
  done < "$SBIN_LIST"
fi
# /usr/bin and /usr/sbin BusyBox applets (e.g. free for zramstart, find,
# xargs, top, vi, wget) are also skipped by apk --no-scripts; omit pkill
# so target scripts never depend on it.
mkdir -p "$TARGET_ROOTFS/usr/bin" "$TARGET_ROOTFS/usr/sbin"
USR_BIN_LIST="$BASE_DIR/scripts/busybox-usr-bin-applets.txt"
if [ -f "$USR_BIN_LIST" ]; then
  while IFS= read -r applet; do
    [ -n "$applet" ] || continue
    if [ ! -e "$TARGET_ROOTFS/usr/bin/$applet" ]; then
      [ ! -L "$TARGET_ROOTFS/usr/bin/$applet" ] || \
        rm -f "$TARGET_ROOTFS/usr/bin/$applet"
      ln -s /bin/busybox "$TARGET_ROOTFS/usr/bin/$applet"
    fi
  done < "$USR_BIN_LIST"
fi
rm -f "$TARGET_ROOTFS/usr/bin/pkill"
USR_SBIN_LIST="$BASE_DIR/scripts/busybox-usr-sbin-applets.txt"
if [ -f "$USR_SBIN_LIST" ]; then
  while IFS= read -r applet; do
    [ -n "$applet" ] || continue
    if [ ! -e "$TARGET_ROOTFS/usr/sbin/$applet" ]; then
      [ ! -L "$TARGET_ROOTFS/usr/sbin/$applet" ] || \
        rm -f "$TARGET_ROOTFS/usr/sbin/$applet"
      ln -s /bin/busybox "$TARGET_ROOTFS/usr/sbin/$applet"
    fi
  done < "$USR_SBIN_LIST"
fi
if [ -x "$BASE_DIR/scripts/version.sh" ]; then
  "$BASE_DIR/scripts/version.sh" "$TARGET_ROOTFS"
fi
"$BASE_DIR/scripts/set-bananarchy-hostname.sh" "$TARGET_ROOTFS" "$DEVICE"
# Pre-create the user's modem/SMS log and blocklist directories so that the
# root-run dual-SIM daemon never creates them root-owned on a fresh image.
mkdir -p "$TARGET_ROOTFS/home/user/.local/share/sxmo/modem" \
  "$TARGET_ROOTFS/home/user/.local/share/sxmo/block" \
  "$TARGET_ROOTFS/home/user/.config/bananarchy"
# Set the Brazilian Portuguese locale on new LEO images; maintain LC_NUMERIC=C.
mkdir -p "$TARGET_ROOTFS/etc/bananarchy" "$TARGET_ROOTFS/home/user/.config/bananarchy"
printf 'locale=pt_BR\n' > "$TARGET_ROOTFS/etc/bananarchy/locale.conf"
printf 'locale=pt_BR\n' > "$TARGET_ROOTFS/home/user/.config/bananarchy/locale.conf"
cat > "$TARGET_ROOTFS/home/user/.config/bananarchy/locale.env" <<'EOF'
LANG=pt_BR.UTF-8
LC_MESSAGES=pt_BR.UTF-8
LC_TIME=pt_BR.UTF-8
LC_NUMERIC=C
EOF
chmod 0644 "$TARGET_ROOTFS/etc/bananarchy/locale.conf" \
  "$TARGET_ROOTFS/home/user/.config/bananarchy/locale.conf" \
  "$TARGET_ROOTFS/home/user/.config/bananarchy/locale.env"
chown -R 10000:10000 "$TARGET_ROOTFS/home/user"
chown 0:0 "$TARGET_ROOTFS/etc/doas.d/50-sxmo.conf"
chmod 600 "$TARGET_ROOTFS/etc/doas.d/50-sxmo.conf"
# The time-sync helper uses chronyd's root-only Unix command socket, so keep
# its scripts root-owned and executable, and let the chrony user write the
# driftfile (rebuild-image.sh re-applies this after normalising all UIDs).
chown 0:0 "$TARGET_ROOTFS/etc/chrony/chrony.conf" \
  "$TARGET_ROOTFS/etc/chrony/sources.d/10-bananarchy-ntp.sources" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-time-sync.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-sync-net-time.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-ntp-server-prompt.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-network-event.sh" \
  "$TARGET_ROOTFS/usr/local/bin/bluetoothctl" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-bt-scan.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-bt-le-enable.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-dpm.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-imsctl" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-imsd" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-blackboxd" \
  "$TARGET_ROOTFS/usr/lib/libmm-wds-bind.so" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-vowifi" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-ims-bearer.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-hotspot" \
  "$TARGET_ROOTFS/usr/bin/sxmo_run_aligned.sh" \
  "$TARGET_ROOTFS/etc/bananarchy/blackbox.conf" \
  "$TARGET_ROOTFS/etc/bananarchy/ims.conf" \
  "$TARGET_ROOTFS/etc/bananarchy/hotspot.conf" \
  "$TARGET_ROOTFS/etc/udev/rules.d/60-q6voice-pcm.rules" \
  "$TARGET_ROOTFS/etc/doas.d/70-bananarchy-hotspot.conf" \
  "$TARGET_ROOTFS/etc/init.d/bananarchy-imsd" \
  "$TARGET_ROOTFS/etc/init.d/modemmanager" \
  "$TARGET_ROOTFS/etc/init.d/bananarchy-time-sync" \
  "$TARGET_ROOTFS/etc/boot-deploy/hooks/10-initramfs-depmod.sh" \
  "$TARGET_ROOTFS/etc/NetworkManager/dispatcher.d/pre-up.d/10-bananarchy-dpm.sh" \
  "$TARGET_ROOTFS/etc/NetworkManager/dispatcher.d/10-bananarchy-dpm.sh" \
  "$TARGET_ROOTFS/etc/NetworkManager/dispatcher.d/20-bananarchy-time-sync.sh" \
  "$TARGET_ROOTFS/etc/NetworkManager/dispatcher.d/30-bananarchy-network-status.sh" \
  "$TARGET_ROOTFS/etc/NetworkManager/dispatcher.d/40-bananarchy-ims.sh" \
  "$TARGET_ROOTFS/usr/lib/NetworkManager/dispatcher.d/50-dns-filter.sh" \
  "$TARGET_ROOTFS/usr/lib/NetworkManager/dispatcher.d/pre-up.d/90-nm-cloud-setup.sh" \
  "$TARGET_ROOTFS/usr/lib/NetworkManager/system-connections/USB_Networking.nmconnection" \
  "$TARGET_ROOTFS/etc/NetworkManager/conf.d/20-bananarchy-dns.conf" \
  "$TARGET_ROOTFS/etc/resolv.conf" \
  "$TARGET_ROOTFS/usr/bin/zramstart"
chmod 0644 "$TARGET_ROOTFS/etc/chrony/chrony.conf" \
  "$TARGET_ROOTFS/etc/chrony/sources.d/10-bananarchy-ntp.sources" \
  "$TARGET_ROOTFS/etc/bananarchy/blackbox.conf" \
  "$TARGET_ROOTFS/etc/bananarchy/ims.conf" \
  "$TARGET_ROOTFS/etc/bananarchy/hotspot.conf" \
  "$TARGET_ROOTFS/etc/udev/rules.d/60-q6voice-pcm.rules" \
  "$TARGET_ROOTFS/etc/doas.d/70-bananarchy-hotspot.conf" \
  "$TARGET_ROOTFS/etc/NetworkManager/conf.d/20-bananarchy-dns.conf" \
  "$TARGET_ROOTFS/etc/resolv.conf"
chmod 0600 "$TARGET_ROOTFS/usr/lib/NetworkManager/system-connections/USB_Networking.nmconnection"
# The idle-blank lock helper is spawned directly by dwm's blank handler, so
# keep it executable even if the overlay was copied with restrictive modes.
chmod 0755 "$TARGET_ROOTFS/usr/bin/bananarchy-idle-blank.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-idle-lock.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-screen-wake.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-battery-charge-event.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-cover-status.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-cover-event.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-cover-diagnose.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-ntp-server-prompt.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-gps-modem.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-gps-time-sync.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-sync-gps-time.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-gps" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-time-sync.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-sync-net-time.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-network-event.sh" \
  "$TARGET_ROOTFS/usr/local/bin/bluetoothctl" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-bt-scan.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-bt-le-enable.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-dpm.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-imsctl" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-imsd" \
  "$TARGET_ROOTFS/usr/lib/libmm-wds-bind.so" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-vowifi" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-ims-bearer.sh" \
  "$TARGET_ROOTFS/usr/bin/bananarchy-hotspot" \
  "$TARGET_ROOTFS/usr/bin/sxmo_run_aligned.sh" \
  "$TARGET_ROOTFS/etc/init.d/bananarchy-imsd" \
  "$TARGET_ROOTFS/etc/init.d/modemmanager" \
  "$TARGET_ROOTFS/etc/init.d/bananarchy-time-sync" \
  "$TARGET_ROOTFS/etc/boot-deploy/hooks/10-initramfs-depmod.sh" \
  "$TARGET_ROOTFS/etc/NetworkManager/dispatcher.d/pre-up.d/10-bananarchy-dpm.sh" \
  "$TARGET_ROOTFS/etc/NetworkManager/dispatcher.d/10-bananarchy-dpm.sh" \
  "$TARGET_ROOTFS/etc/NetworkManager/dispatcher.d/20-bananarchy-time-sync.sh" \
  "$TARGET_ROOTFS/etc/NetworkManager/dispatcher.d/30-bananarchy-network-status.sh" \
  "$TARGET_ROOTFS/etc/NetworkManager/dispatcher.d/40-bananarchy-ims.sh" \
  "$TARGET_ROOTFS/usr/lib/NetworkManager/dispatcher.d/50-dns-filter.sh" \
  "$TARGET_ROOTFS/usr/lib/NetworkManager/dispatcher.d/pre-up.d/90-nm-cloud-setup.sh" \
  "$TARGET_ROOTFS/usr/bin/zramstart"
CHRONY_UID="$(awk -F: '/^chrony:/ {print $3}' "$TARGET_ROOTFS/etc/passwd")"
CHRONY_GID="$(awk -F: '/^chrony:/ {print $4}' "$TARGET_ROOTFS/etc/passwd")"
mkdir -p "$TARGET_ROOTFS/var/lib/chrony"
chown -R "${CHRONY_UID:-101}:${CHRONY_GID:-102}" "$TARGET_ROOTFS/var/lib/chrony"
chmod 0750 "$TARGET_ROOTFS/var/lib/chrony"
mkdir -p "$TARGET_ROOTFS/etc/bananarchy" \
  "$TARGET_ROOTFS/var/lib/bananarchy/ims/profiles"
chown 0:0 "$TARGET_ROOTFS/etc/bananarchy" \
  "$TARGET_ROOTFS/var/lib/bananarchy" \
  "$TARGET_ROOTFS/var/lib/bananarchy/ims" \
  "$TARGET_ROOTFS/var/lib/bananarchy/ims/profiles"
chmod 0755 "$TARGET_ROOTFS/etc/bananarchy" \
  "$TARGET_ROOTFS/var/lib/bananarchy" \
  "$TARGET_ROOTFS/var/lib/bananarchy/ims" \
  "$TARGET_ROOTFS/var/lib/bananarchy/ims/profiles"
if [ -f "$TARGET_ROOTFS/etc/group" ]; then
  grep -q '^openvpn:' "$TARGET_ROOTFS/etc/group" || echo 'openvpn:x:113:openvpn' >> "$TARGET_ROOTFS/etc/group"
  grep -q '^tor:' "$TARGET_ROOTFS/etc/group" || echo 'tor:x:114:tor' >> "$TARGET_ROOTFS/etc/group"
fi
if [ -f "$TARGET_ROOTFS/etc/passwd" ]; then
  grep -q '^openvpn:' "$TARGET_ROOTFS/etc/passwd" || echo 'openvpn:x:108:113:OpenVPN:/dev/null:/sbin/nologin' >> "$TARGET_ROOTFS/etc/passwd"
  grep -q '^tor:' "$TARGET_ROOTFS/etc/passwd" || echo 'tor:x:109:114:tor:/var/lib/tor:/sbin/nologin' >> "$TARGET_ROOTFS/etc/passwd"
fi
TOR_UID="$(awk -F: '/^tor:/ {print $3}' "$TARGET_ROOTFS/etc/passwd")"
TOR_GID="$(awk -F: '/^tor:/ {print $4}' "$TARGET_ROOTFS/etc/passwd")"
mkdir -p "$TARGET_ROOTFS/var/lib/tor"
chown -R "${TOR_UID:-109}:${TOR_GID:-114}" "$TARGET_ROOTFS/var/lib/tor"
chmod 0700 "$TARGET_ROOTFS/var/lib/tor"
# su may be an absolute BusyBox applet symlink. Never chmod its target.
for program in usr/bin/sudo usr/bin/doas bin/su; do
  [ ! -L "$TARGET_ROOTFS/$program" ] || continue
  chown 0:0 "$TARGET_ROOTFS/$program"
  chmod 4755 "$TARGET_ROOTFS/$program"
done

echo "[2/4] Installing prebuilt QDSP6/Q6Voice kernel modules, Adreno 304 DRM module, torch LED module, camera module, and DTBs..."
if [ -d "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/sound/soc/qcom/qdsp6" ]; then
  rm -f "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/sound/soc/qcom/qdsp6/"*.ko
  copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/qdsp6/"*.ko.zst \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/sound/soc/qcom/qdsp6/"
fi
if [ -d "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/qcom" ] && \
   [ -d "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/sound/soc/qcom" ]; then
  rm -f "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/sound/soc/qcom/"*.ko
  copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/qcom/"*.ko.zst \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/sound/soc/qcom/"
fi
if [ -d "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/bluetooth" ] && \
   [ -d "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/bluetooth" ]; then
  rm -f "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/bluetooth/btqcomsmd.ko"
  copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/bluetooth/"*.ko.zst \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/bluetooth/"
fi
if [ -d "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/drm" ] && \
   [ -d "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/gpu/drm/msm" ]; then
  rm -f "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/gpu/drm/msm/msm.ko"
  copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/drm/msm.ko.zst" \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/gpu/drm/msm/msm.ko.zst"
fi
if [ -f "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/drm/drm_mipi_dbi.ko.zst" ]; then
  mkdir -p "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/gpu/drm"
  rm -f "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/gpu/drm/drm_mipi_dbi.ko"
  copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/drm/drm_mipi_dbi.ko.zst" \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/gpu/drm/drm_mipi_dbi.ko.zst"
fi
if [ -f "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/drm/panel-mipi-dbi.ko.zst" ]; then
  mkdir -p "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/gpu/drm/tiny"
  rm -f "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/gpu/drm/tiny/panel-mipi-dbi.ko"
  copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/drm/panel-mipi-dbi.ko.zst" \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/gpu/drm/tiny/panel-mipi-dbi.ko.zst"
fi
if [ -d "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/leds" ] && \
   [ -d "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/leds" ]; then
  rm -f "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/leds/leds-msm8905-torch.ko"
  copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/leds/"*.ko.zst \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/leds/"
fi
if [ -d "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/camera" ] && \
   [ -d "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers" ]; then
  mkdir -p "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/media/platform/qcom/camss"
  rm -f "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/media/platform/qcom/camss/msm8905-cam.ko"
  copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/camera/"*.ko.zst \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/media/platform/qcom/camss/"
fi
if [ -d "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/netfilter" ] && \
   [ -d "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/net/netfilter" ]; then
  rm -f "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/net/netfilter/nft_redir.ko" \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/net/netfilter/xt_owner.ko"
  copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/netfilter/"*.ko.zst \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/net/netfilter/"
fi
if [ -d "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/power" ] && \
   [ -d "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/power/supply" ]; then
  rm -f "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/power/supply/pm8916_bms_vm.ko" \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/power/supply/pm8916_lbc.ko"
  copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/power/"*.ko.zst \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/power/supply/"
fi
if [ -d "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/wcn36xx" ] && \
   [ -d "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/net/wireless/ath/wcn36xx" ]; then
  rm -f "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/net/wireless/ath/wcn36xx/wcn36xx.ko"
  copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/wcn36xx/"*.ko.zst \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/net/wireless/ath/wcn36xx/"
fi
if [ -d "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/mux" ]; then
  mkdir -p "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/mux"
  rm -f "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/mux/mux-core.ko" \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/mux/mux-gpio.ko"
  copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/mux/"*.ko.zst \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/mux/"
fi
if [ -d "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/spi" ]; then
  mkdir -p "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/spi"
  rm -f "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/spi/spi-mux.ko"
  copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/spi/"*.ko.zst \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/drivers/spi/"
fi
if [ -d "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/codecs" ] && \
   [ -d "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/sound/soc/codecs" ]; then
  rm -f "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/sound/soc/codecs/snd-soc-msm8916-analog.ko" \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/sound/soc/codecs/snd-soc-msm8916-digital.ko"
  copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/codecs/"*.ko.zst \
    "$TARGET_ROOTFS/lib/modules/6.12.1-msm8916/kernel/sound/soc/codecs/"
fi
mkdir -p "$TARGET_ROOTFS/boot/dtbs"
copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/dtbs/"*.dtb "$TARGET_ROOTFS/boot/dtbs/"
rm -f "$TARGET_ROOTFS/boot"/qcom-*.dtb
copy_overlay "$BASE_DIR/prebuilt/kernel-6.12.1-msm8916/dtbs/$DTB_FILE" "$TARGET_ROOTFS/boot/$DTB_FILE"
# LEO-specific conservative Wi-Fi compatibility: use active power policy
# during association; retain authentication and existing saved credentials.
if [ "$DEVICE" = "nokia-leo" ]; then
  mkdir -p "$TARGET_ROOTFS/etc/NetworkManager/conf.d"
  cat > "$TARGET_ROOTFS/etc/NetworkManager/conf.d/99-leo-wifi.conf" <<'EOF'
[connection]
wifi.powersave=2
wifi.cloned-mac-address=permanent

[main]
dhcp=internal

[connection-leo-wlan]
match-device=type:wifi
ipv4.route-metric=50
ipv4.dhcp-timeout=45
ipv4.dns-priority=40
ipv6.method=auto

[logging]
level=WARN
EOF
  chmod 0644 "$TARGET_ROOTFS/etc/NetworkManager/conf.d/99-leo-wifi.conf"
fi

echo "[3/4] Installing prebuilt Xlibre, Sxmo X11 (dwm/dmenu/st), fcitx5-t9, and Bantam AI agent..."
if [ -d "$BASE_DIR/prebuilt/xlibre/usr" ]; then
  copy_overlay "$BASE_DIR/prebuilt/xlibre/usr/bin/." "$TARGET_ROOTFS/usr/bin/"
  copy_overlay "$BASE_DIR/prebuilt/xlibre/usr/lib/xorg/." "$TARGET_ROOTFS/usr/lib/xorg/"
  copy_overlay "$BASE_DIR/prebuilt/xlibre/usr/share/X11/xorg.conf.d/." "$TARGET_ROOTFS/usr/share/X11/xorg.conf.d/"
fi
if [ -d "$BASE_DIR/prebuilt/sxmo-x11/usr" ]; then
  copy_overlay "$BASE_DIR/prebuilt/sxmo-x11/usr/." "$TARGET_ROOTFS/usr/"
fi
chown 0:0 "$TARGET_ROOTFS/usr/bin/bananarchy-engmenu-exec"
chmod 4755 "$TARGET_ROOTFS/usr/bin/bananarchy-engmenu-exec"
chown 0:0 "$TARGET_ROOTFS/usr/bin/bananarchy-engmenu-ctl"
chmod 0755 "$TARGET_ROOTFS/usr/bin/bananarchy-engmenu-ctl"
if [ -d "$BASE_DIR/prebuilt/games/usr" ]; then
  copy_overlay "$BASE_DIR/prebuilt/games/usr/." "$TARGET_ROOTFS/usr/"
fi
if [ -d "$BASE_DIR/prebuilt/gsocket/usr" ]; then
  copy_overlay "$BASE_DIR/prebuilt/gsocket/usr/." "$TARGET_ROOTFS/usr/"
fi
if [ -d "$BASE_DIR/prebuilt/gsocket/etc" ]; then
  copy_overlay "$BASE_DIR/prebuilt/gsocket/etc/." "$TARGET_ROOTFS/etc/"
fi
copy_overlay "$BASE_DIR/prebuilt/fcitx5-t9/usr/." "$TARGET_ROOTFS/usr/"
copy_overlay "$BASE_DIR/prebuilt/bantam/bantam" "$TARGET_ROOTFS/usr/bin/bantam"
copy_overlay "$BASE_DIR/prebuilt/bantam/bantam" "$TARGET_ROOTFS/usr/local/bin/bantam"
python3 - "$TARGET_ROOTFS" <<'PYEOF'
import glob, os, struct, sys

rootfs = sys.argv[1]
for path in glob.glob(os.path.join(rootfs, "usr/lib/libgallium-*.so")):
  if os.path.islink(path):
    continue
  with open(path, "rb") as f:
    data = bytearray(f.read())
  changed = False
  str_off = data.find(b"FD305B\x00")
  if str_off != -1:
    data[str_off:str_off + 7] = b"FD304\x00\x00"
    changed = True
  rec_old = struct.pack("<IIQ", 0, 0, 0x03000512)
  rec_new = struct.pack("<IIQ", 304, 0, 0x030004ff)
  rec_off = data.find(rec_old)
  if rec_off != -1:
    data[rec_off:rec_off + 16] = rec_new
    changed = True
  if changed:
    with open(path, "wb") as f:
      f.write(data)
    print(f"Patched {os.path.basename(path)} with Adreno 304 (FD304) device descriptor.")
PYEOF
rm -rf \
  "$TARGET_ROOTFS/usr/bin/lua" \
  "$TARGET_ROOTFS/usr/bin/luac" \
  "$TARGET_ROOTFS/usr/bin/sxmo_swayinitconf.sh" \
  "$TARGET_ROOTFS/usr/bin/sxmo_swayinit.sh" \
  "$TARGET_ROOTFS/usr/bin/sxmo_riverinit.sh" \
  "$TARGET_ROOTFS/usr/bin/sxmo_riverbar.sh" \
  "$TARGET_ROOTFS/usr/bin/bemenu" \
  "$TARGET_ROOTFS/usr/bin/bemenu-run" \
  "$TARGET_ROOTFS/usr/lib/bemenu" \
  "$TARGET_ROOTFS/usr/share/wayland-sessions" \
  "$TARGET_ROOTFS/usr/share/sxmo/appcfg/sway_template" \
  "$TARGET_ROOTFS/usr/share/sxmo/appcfg/wob.ini" \
  "$TARGET_ROOTFS/usr/share/sxmo/appcfg/river" \
  "$TARGET_ROOTFS/usr/share/sxmo/appcfg/wofi.config" \
  "$TARGET_ROOTFS/usr/share/sxmo/appcfg/wofi.css" \
  "$TARGET_ROOTFS/usr/share/sxmo/appcfg/foot.ini" \
  "$TARGET_ROOTFS/usr/share/sxmo/sessions/sxmo_river.desktop" \
  "$TARGET_ROOTFS/usr/share/sxmo/services/sxmo_riverbar.service" \
  "$TARGET_ROOTFS/usr/share/sxmo/services/sxmo_wob.service" \
  "$TARGET_ROOTFS/usr/share/sxmo/appscripts/sxmo_record.sh" \
  "$TARGET_ROOTFS/usr/share/sxmo/appscripts/sxmo_websearch.sh" \
  "$TARGET_ROOTFS/usr/share/sxmo/appscripts/sxmo_youtube.sh" \
  "$TARGET_ROOTFS/usr/share/sxmo/appscripts/sxmo_youtube_audio.sh" \
  "$TARGET_ROOTFS/usr/lib/fcitx5/libwayland.so" \
  "$TARGET_ROOTFS/usr/lib/fcitx5/libwaylandim.so" \
  "$TARGET_ROOTFS/usr/share/fcitx5/addon/wayland.conf" \
  "$TARGET_ROOTFS/usr/share/fcitx5/addon/waylandim.conf" \
  "$TARGET_ROOTFS/usr/bin/vim"* \
  "$TARGET_ROOTFS/usr/share/vim" \
  "$TARGET_ROOTFS/home/user/.config/fcitx5/conf/waylandim.conf" \
  "$TARGET_ROOTFS/etc/skel/.config/fcitx5/conf/waylandim.conf" \
  "$TARGET_ROOTFS/home/user/.config/wob" \
  "$TARGET_ROOTFS/etc/skel/.config/wob" \
  "$TARGET_ROOTFS/home/user/.config/wofi" \
  "$TARGET_ROOTFS/etc/skel/.config/wofi" \
  "$TARGET_ROOTFS/home/user/.config/foot" \
  "$TARGET_ROOTFS/etc/skel/.config/foot" \
  "$TARGET_ROOTFS/home/user/.config/sxmo/sway" \
  "$TARGET_ROOTFS/etc/skel/.config/sxmo/sway" \
  "$TARGET_ROOTFS/home/user/.bantam.cfg" \
  "$TARGET_ROOTFS/etc/skel/.bantam.cfg" \
  "$TARGET_ROOTFS/root/.bantam.cfg" \
  "$TARGET_ROOTFS/usr/share/wallpapers/postmarketos" \
  "$TARGET_ROOTFS/usr/share/wallpapers/postmarketos.jpg" \
  "$TARGET_ROOTFS/usr/share/wallpapers/bananarchy.jpg" \
  "$TARGET_ROOTFS/usr/share/wallpapers/bananarchy-240x240.png" \
  "$TARGET_ROOTFS/usr/share/wallpapers/bananarchy-landscape.png" \
  "$TARGET_ROOTFS/etc/runlevels/default/hkdm" \
  "$TARGET_ROOTFS/etc/runlevels/default/haveged" \
  "$TARGET_ROOTFS/etc/runlevels/default/iio-sensor-proxy" \
  "$TARGET_ROOTFS/etc/runlevels/default/sleep-inhibitor" \
  "$TARGET_ROOTFS/etc/runlevels/default/swapfile" \
  "$TARGET_ROOTFS/etc/runlevels/default/nftables" \
  "$TARGET_ROOTFS/etc/runlevels/default/tor" \
  "$TARGET_ROOTFS/etc/runlevels/default/openvpn" \
  "$TARGET_ROOTFS/etc/runlevels/default/iptables" \
  "$TARGET_ROOTFS/etc/runlevels/default/ip6tables" \
  "$TARGET_ROOTFS/etc/runlevels/default/hostapd" \
  "$TARGET_ROOTFS/etc/runlevels/boot/logbookd" \
  "$TARGET_ROOTFS/usr/share/superd/services/sxmo_battery_monitor.service" \
  "$TARGET_ROOTFS/usr/share/superd/services/sxmo_autosuspend.service" \
  "$TARGET_ROOTFS/usr/share/superd/services/sxmo-x11-status.service" \
  "$TARGET_ROOTFS/swapfile" \
  "$TARGET_ROOTFS/var/log/logbookd.db"*
ln -sf /etc/init.d/kill-plymouth "$TARGET_ROOTFS/etc/runlevels/default/kill-plymouth"
ln -sf /etc/init.d/bananarchy-power-policy "$TARGET_ROOTFS/etc/runlevels/default/bananarchy-power-policy"
ln -sf /etc/init.d/bananarchy-time-sync "$TARGET_ROOTFS/etc/runlevels/default/bananarchy-time-sync"
ln -sf /etc/init.d/bananarchy-sshd-debug "$TARGET_ROOTFS/etc/runlevels/default/bananarchy-sshd-debug"
ln -sf /etc/init.d/bananarchy-imsd "$TARGET_ROOTFS/etc/runlevels/default/bananarchy-imsd"
if [ -e "$TARGET_ROOTFS/etc/init.d/loopback" ]; then
  mkdir -p "$TARGET_ROOTFS/etc/runlevels/boot"
  ln -sf /etc/init.d/loopback "$TARGET_ROOTFS/etc/runlevels/boot/loopback"
fi
mkdir -p "$TARGET_ROOTFS/usr/share/bananarchy"
printf '%s\n' "$LID_PROFILE" > "$TARGET_ROOTFS/usr/share/bananarchy/lid-profile"
chmod 0644 "$TARGET_ROOTFS/usr/share/bananarchy/lid-profile"
if [ "$LID_PROFILE" = "flip" ]; then
  ln -sf /etc/init.d/bananarchy-lid "$TARGET_ROOTFS/etc/runlevels/default/bananarchy-lid"
  ln -sf /etc/init.d/bananarchy-cover-display "$TARGET_ROOTFS/etc/runlevels/default/bananarchy-cover-display"
  ln -sf /etc/init.d/bananarchy-volume-keys "$TARGET_ROOTFS/etc/runlevels/default/bananarchy-volume-keys"
else
  rm -f "$TARGET_ROOTFS/etc/runlevels/default/bananarchy-lid" \
        "$TARGET_ROOTFS/etc/runlevels/default/bananarchy-cover-display" \
        "$TARGET_ROOTFS/etc/runlevels/default/bananarchy-volume-keys" \
        "$TARGET_ROOTFS/etc/udev/rules.d/72-nokia-beatles-cover.rules" \
        "$TARGET_ROOTFS/etc/bananarchy/cover-display.conf"
  printf '# Bananarchy hardware drivers that are not probed from a DT node.\n# msm8905-cam registers /dev/video0 (GC23xx/GC030A/BF20A1 rear camera).\nmsm8905-cam\n' \
    > "$TARGET_ROOTFS/etc/modules-load.d/bananarchy-hardware.conf"
  chmod 0644 "$TARGET_ROOTFS/etc/modules-load.d/bananarchy-hardware.conf"
fi
mkdir -p "$TARGET_ROOTFS/var/lib/tinydm"
ln -sf /usr/share/xsessions/sxmo.desktop "$TARGET_ROOTFS/var/lib/tinydm/default-session.desktop"

echo "[4/4] Installing deviceinfo for $DEVICE ($DTB_FILE)..."
if [ -f "$BASE_DIR/devices/$DEVICE_DIR/$DEVICEINFO_FILE" ]; then
  copy_overlay "$BASE_DIR/devices/$DEVICE_DIR/$DEVICEINFO_FILE" "$TARGET_ROOTFS/etc/deviceinfo"
  # mkinitfs sources /usr/share/deviceinfo/deviceinfo; pmbootstrap normally
  # creates this link, so recreate it for rootfs builds done without it.
  mkdir -p "$TARGET_ROOTFS/usr/share/deviceinfo"
  copy_overlay "$BASE_DIR/devices/$DEVICE_DIR/$DEVICEINFO_FILE" \
    "$TARGET_ROOTFS/usr/share/deviceinfo/device-$DEVICE"
  ln -sf "device-$DEVICE" "$TARGET_ROOTFS/usr/share/deviceinfo/deviceinfo"
fi

# A freshly bootstrapped rootfs has no device-* package, so mkinitfs would
# otherwise omit the panel, keypad and PMIC drivers from the initramfs.
# Install the tracked per-device module list (and its initramfs.load mapping)
# so a clean clone rebuilds the same boot image as an existing rootfs.
MODULES_INITFS="$BASE_DIR/devices/$DEVICE_DIR/modules-initfs"
if [ -f "$MODULES_INITFS" ]; then
  mkdir -p "$TARGET_ROOTFS/usr/share/mkinitfs/modules" \
           "$TARGET_ROOTFS/usr/share/mkinitfs/files"
  # Drop stale lists left by another device build or a device-* apk, so
  # mkinitfs only sees the current device's module set.
  for f in "$TARGET_ROOTFS"/usr/share/mkinitfs/modules/00-device-*.modules \
           "$TARGET_ROOTFS"/usr/share/mkinitfs/files/00-device-*-modules.files; do
    [ -f "$f" ] || continue
    case "${f##*/}" in
      "00-device-$DEVICE.modules"|"00-device-$DEVICE-modules.files") ;;
      *) rm -f "$f" ;;
    esac
  done
  MODULES_DEST="/usr/share/mkinitfs/modules/00-device-$DEVICE.modules"
  copy_overlay "$MODULES_INITFS" "$TARGET_ROOTFS$MODULES_DEST"
  printf '%s:%s\n' "$MODULES_DEST" /usr/lib/modules/initramfs.load \
    > "$TARGET_ROOTFS/usr/share/mkinitfs/files/00-device-$DEVICE-modules.files"
  chmod 0644 "$TARGET_ROOTFS/usr/share/mkinitfs/files/00-device-$DEVICE-modules.files"
fi
if [ -f "$TARGET_ROOTFS/boot/extlinux/extlinux.conf" ]; then
  sed -i "s|^[[:space:]]*fdt .*|\tfdt /$DTB_FILE|" "$TARGET_ROOTFS/boot/extlinux/extlinux.conf"
fi

# sshd's StrictModes rejects authorized_keys when $HOME/.ssh is group/world
# writable or the file is owned by the wrong uid. cp -af preserves the source
# modes but not numeric uids, so enforce both after the overlay copy.
chmod 644 "$TARGET_ROOTFS/etc/pam.d/sshd" \
          "$TARGET_ROOTFS/etc/ssh/sshd_config.d/90-bananarchy-access.conf"
chown 0:0 "$TARGET_ROOTFS/etc/doas.d/60-bananarchy-bluetooth.conf" \
          "$TARGET_ROOTFS/etc/conf.d/bluetooth"
# Keep bluetooth stopped/off at boot unless the user explicitly enabled it.
rm -f "$TARGET_ROOTFS/etc/runlevels/default/bluetooth"
chmod 0644 "$TARGET_ROOTFS/etc/doas.d/60-bananarchy-bluetooth.conf" \
           "$TARGET_ROOTFS/etc/conf.d/bluetooth"
chown 0:0 "$TARGET_ROOTFS/etc/pam.d/sshd" \
          "$TARGET_ROOTFS/etc/ssh/sshd_config.d/90-bananarchy-access.conf"
for ssh_home in "$TARGET_ROOTFS/etc/skel/.ssh" \
                "$TARGET_ROOTFS/home/user/.ssh" \
                "$TARGET_ROOTFS/root/.ssh"; do
  [ -d "$ssh_home" ] || continue
  case "$ssh_home" in
    "$TARGET_ROOTFS/home/user/.ssh") chown -R 10000:10000 "$ssh_home" ;;
    *) chown -R 0:0 "$ssh_home" ;;
  esac
  chmod 700 "$ssh_home"
  if [ -f "$ssh_home/authorized_keys" ]; then
    chmod 600 "$ssh_home/authorized_keys"
  fi
done

# Filter out the 157 Hz speaker-LRA band for standalone mpv playback on Sparkler/Leo only.
case "$DEVICE" in
  nokia-sparkler|nokia-leo)
    mkdir -p "$TARGET_ROOTFS/etc/mpv"
    cat > "$TARGET_ROOTFS/etc/mpv/mpv.conf" <<'EOF'
# Filter out the 157 Hz speaker-LRA resonance band on Nokia 8000 4G / 6300 4G
af=lavfi=[highpass=f=260:poles=2,highpass=f=260:poles=2,bandreject=f=157:width_type=h:w=80]
EOF
    chmod 0644 "$TARGET_ROOTFS/etc/mpv/mpv.conf"
    ;;
  *)
    rm -f "$TARGET_ROOTFS/etc/mpv/mpv.conf"
    ;;
esac

"$BASE_DIR/scripts/compile-gsettings-schemas.sh" "$TARGET_ROOTFS"
echo "Bananarchy overlay applied to $TARGET_ROOTFS for device $DEVICE."
