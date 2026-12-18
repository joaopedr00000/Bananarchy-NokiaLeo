#!/bin/sh
# Bananarchy microSD card autodetection, automount, and GUI/dmenu mount manager

export PATH="/home/user/.config/sxmo/hooks:/usr/share/sxmo/default_hooks:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"
[ -r /usr/share/sxmo/bananarchy-i18n.sh ] && . /usr/share/sxmo/bananarchy-i18n.sh || { ba_tr() { printf '%s\n' "$1"; }; ba_tr_n() { [ "${3:-1}" = "1" ] && printf '%s\n' "$1" || printf '%s\n' "$2"; }; }

MOUNT_POINT="/media/sdcard"
STATE_FILE="/tmp/sxmo_sdcard_mounted"
USER_UID="10000"
USER_GID="10000"
LEO_POLL=0
if [ -r /sys/firmware/devicetree/base/compatible ] && tr '\0' '\n' < /sys/firmware/devicetree/base/compatible | grep -qx nokia,leo; then LEO_POLL=1; fi

notify_user() {
  title="$1"
  body="$2"
  if command -v notify-send >/dev/null 2>&1; then
    bus_addr="unix:path=/run/user/10000/bus"
    if [ -r /run/user/10000/dbus.bus ]; then
      IFS= read -r bus_line < /run/user/10000/dbus.bus 2>/dev/null || true
      [ -n "$bus_line" ] && bus_addr="$bus_line"
    fi
    if [ "$(id -u)" -eq 0 ]; then
      su - user -c "DISPLAY=:0 DBUS_SESSION_BUS_ADDRESS=\"$bus_addr\" notify-send \"$title\" \"$body\"" >/dev/null 2>&1 9>&- &
    else
      DISPLAY="${DISPLAY:-:0}" DBUS_SESSION_BUS_ADDRESS="${DBUS_SESSION_BUS_ADDRESS:-$bus_addr}" notify-send "$title" "$body" >/dev/null 2>&1 9>&- &
    fi
  fi
}

is_mounted() {
  if command -v findmnt >/dev/null 2>&1; then
    findmnt -rn "$MOUNT_POINT" >/dev/null 2>&1
    return $?
  fi
  grep -qs " $MOUNT_POINT " /proc/mounts
}

find_sd_disk() {
  for sysblk in /sys/block/mmcblk*; do
    [ -e "$sysblk" ] || continue
    bname="$(basename "$sysblk")"
    case "$bname" in
      *boot*|*rpmb*) continue ;;
    esac
    # The MMC core distinguishes SD from internal MMC regardless of host number.
    if [ "$LEO_POLL" = 1 ] && [ "$(cat "$sysblk/device/type" 2>/dev/null)" = SD ] && [ -b "/dev/$bname" ]; then
      printf '/dev/%s\n' "$bname"
      return 0
    fi
    link="$(readlink -f "$sysblk" 2>/dev/null || true)"
    case "$link" in
      *7864900.sdhci*|*7864000.sdhci*)
        [ "$(cat "$sysblk/device/type" 2>/dev/null)" = "SD" ] || continue
        if [ -b "/dev/$bname" ]; then
          printf "/dev/%s\n" "$bname"
          return 0
        fi
        ;;
    esac
  done
  return 1
}

find_sd_part() {
  req_dev="${1:-}"
  disk="$(find_sd_disk || true)"
  [ -n "$disk" ] || return 1
  if [ -n "$req_dev" ]; then
    case "$req_dev" in /dev/*) ;; *) req_dev="/dev/$req_dev" ;; esac
    case "$req_dev" in
      "$disk") ;;
      "${disk}"p[0-9]*) [ -b "$req_dev" ] && { printf '%s\n' "$req_dev"; return 0; }; return 1 ;;
      *) return 1 ;;
    esac
  fi
  disk="$(find_sd_disk || true)"
  [ -n "$disk" ] || return 1
  for p in "${disk}p1" "${disk}p2" "${disk}p3" "${disk}p4" "$disk"; do
    if [ -b "$p" ]; then
      if [ "$p" = "$disk" ] && [ -b "${disk}p1" ]; then
        continue
      fi
      printf "%s\n" "$p"
      return 0
    fi
  done
  return 1
}

probe_controller() {
  if [ -f /tmp/bananarchy_duress_mode ]; then
    return 1
  fi
  force_probe=0
  if [ "${1:-}" = "--force" ]; then
    force_probe=1
  fi
  if [ "$force_probe" -eq 0 ]; then
    find_sd_disk >/dev/null 2>&1 && return 0
  fi
  # LEO uses broken-cd polling. Do not unbind its removable host on rescan.
  if [ -r /sys/firmware/devicetree/base/compatible ] &&
     tr '\0' '\n' < /sys/firmware/devicetree/base/compatible | grep -qx 'nokia,leo'; then
    for ctl in /sys/bus/platform/devices/7864900.sdhci /sys/bus/platform/devices/7864000.sdhci; do
      [ -d "$ctl" ] || continue
      if [ ! -L "$ctl/driver" ] && [ -w /sys/bus/platform/drivers/sdhci_msm/bind ]; then
        printf '%s' "${ctl##*/}" > /sys/bus/platform/drivers/sdhci_msm/bind 2>/dev/null || true
      fi
      printf 'on' > "$ctl/power/control" 2>/dev/null || true
    done
    i=0
    while [ "$i" -lt 100 ]; do
      find_sd_disk >/dev/null 2>&1 && return 0
      sleep 0.1
      i=$((i+1))
    done
    return 1
  fi
  if [ -w /sys/bus/platform/drivers/sdhci_msm/bind ]; then
    if [ "$LEO_POLL" = 0 ] && [ -e /sys/bus/platform/drivers/sdhci_msm/7864900.sdhci ] && [ -w /sys/bus/platform/drivers/sdhci_msm/unbind ]; then
      printf "on" > /sys/devices/platform/soc@0/7864900.sdhci/power/control 2>/dev/null || true
      printf "7864900.sdhci" > /sys/bus/platform/drivers/sdhci_msm/unbind 2>/dev/null || true
      sleep 0.15
    fi
    printf "7864900.sdhci" > /sys/bus/platform/drivers/sdhci_msm/bind 2>/dev/null || true
    printf "auto" > /sys/devices/platform/soc@0/7864900.sdhci/power/control 2>/dev/null || true
    i=0
    disk=""
    while [ "$i" -lt 80 ]; do
      disk="$(find_sd_disk || true)"
      if [ -n "$disk" ]; then
        if command -v udevadm >/dev/null 2>&1; then
          udevadm settle --timeout=2 >/dev/null 2>&1 || true
        fi
        j=0
        while [ "$j" -lt 5 ] && [ ! -b "${disk}p1" ]; do
          sleep 0.1
          j="$(( j + 1 ))"
        done
        return 0
      fi
      sleep 0.1
      i="$(( i + 1 ))"
    done
  fi
  find_sd_disk >/dev/null 2>&1
}

do_mount() {
  if [ -f /tmp/bananarchy_duress_mode ]; then
    rm -f "$STATE_FILE" 2>/dev/null || true
    return 1
  fi
  if [ "$(id -u)" -ne 0 ]; then
    exec doas -n /usr/bin/sxmo_sdcard.sh mount "$@"
  fi

  req_part="${1:-}"
  (
    if command -v flock >/dev/null 2>&1; then
      exec 9>/run/sxmo_sdcard.lock 2>/dev/null || true
      flock -w 10 9 || exit 1
    fi

    if is_mounted; then
      if [ ! -e "$STATE_FILE" ]; then
        { printf "1\n" > "$STATE_FILE"; } 2>/dev/null || true
        chmod 644 "$STATE_FILE" 2>/dev/null || true
      fi
      printf "Already mounted at %s\n" "$MOUNT_POINT"
      exit 0
    fi

    part="$(find_sd_part "$req_part" || true)"
    if [ -z "$part" ]; then
      probe_controller || true
      part="$(find_sd_part "$req_part" || true)"
    fi

    if [ -z "$part" ] || [ ! -b "$part" ]; then
      rm -f "$STATE_FILE" 2>/dev/null || true
      printf "No SD card detected\n" >&2
      exit 1
    fi

    mkdir -p "$MOUNT_POINT" 2>/dev/null || true
    fstype="$(blkid -o value -s TYPE "$part" 2>/dev/null || true)"

    mounted_ok=0
    case "$fstype" in
      vfat|fat|msdos)
        if mount -t vfat -o "rw,nosuid,nodev,noatime,uid=${USER_UID},gid=${USER_GID},fmask=0022,dmask=0022,iocharset=utf8" "$part" "$MOUNT_POINT" 2>/dev/null || \
           mount -t vfat -o "rw,nosuid,nodev,noatime,uid=${USER_UID},gid=${USER_GID},fmask=0022,dmask=0022" "$part" "$MOUNT_POINT" 2>/dev/null; then
          mounted_ok=1
        fi
        ;;
      exfat)
        modprobe -q exfat 2>/dev/null || true
        if mount -t exfat -o "rw,nosuid,nodev,noatime,uid=${USER_UID},gid=${USER_GID},fmask=0022,dmask=0022" "$part" "$MOUNT_POINT" 2>/dev/null || \
           mount -o "rw,nosuid,nodev,noatime,uid=${USER_UID},gid=${USER_GID}" "$part" "$MOUNT_POINT" 2>/dev/null; then
          mounted_ok=1
        fi
        ;;
      ntfs|ntfs3)
        if mount -t ntfs3 -o "rw,nosuid,nodev,noatime,uid=${USER_UID},gid=${USER_GID},umask=0022" "$part" "$MOUNT_POINT" 2>/dev/null || \
           mount -o "rw,nosuid,nodev,noatime,uid=${USER_UID},gid=${USER_GID}" "$part" "$MOUNT_POINT" 2>/dev/null; then
          mounted_ok=1
        fi
        ;;
      ext4|ext3|ext2|f2fs|btrfs|xfs)
        [ "$fstype" = "f2fs" ] && { modprobe -q f2fs 2>/dev/null || true; }
        [ "$fstype" = "btrfs" ] && { modprobe -q btrfs 2>/dev/null || true; }
        if mount -o "rw,nosuid,nodev,noatime" "$part" "$MOUNT_POINT" 2>/dev/null; then
          mounted_ok=1
          chown "${USER_UID}:${USER_GID}" "$MOUNT_POINT" 2>/dev/null || true
        fi
        ;;
      *)
        modprobe -q exfat f2fs 2>/dev/null || true
        if mount -o "rw,nosuid,nodev,noatime,uid=${USER_UID},gid=${USER_GID}" "$part" "$MOUNT_POINT" 2>/dev/null || \
           mount -o "rw,nosuid,nodev,noatime" "$part" "$MOUNT_POINT" 2>/dev/null; then
          mounted_ok=1
        fi
        ;;
    esac

    if [ "$mounted_ok" -eq 1 ] && is_mounted; then
      rm -f "$STATE_FILE" 2>/dev/null || true
      { printf "1\n" > "$STATE_FILE"; } 2>/dev/null || true
      chmod 644 "$STATE_FILE" 2>/dev/null || true
      if [ ! -e /home/user/sdcard ]; then
        ln -s "$MOUNT_POINT" /home/user/sdcard 2>/dev/null || true
        chown -h "${USER_UID}:${USER_GID}" /home/user/sdcard 2>/dev/null || true
      fi
      notify_user "SD Card" "Mounted $(basename "$part") at $MOUNT_POINT"
      printf "Mounted %s at %s\n" "$part" "$MOUNT_POINT"
      exit 0
    fi

    rm -f "$STATE_FILE" 2>/dev/null || true
    logger -t sxmo-sdcard "Mount failed: $part filesystem=${fstype:-unknown}" 2>/dev/null || true
    printf "Failed to mount %s\n" "$part" >&2
    exit 1
  )
  return $?
}

do_unmount() {
  if [ "$(id -u)" -ne 0 ]; then
    exec doas -n /usr/bin/sxmo_sdcard.sh unmount "$@"
  fi

  force_mode=0
  if [ "${1:-}" = "--force-unmount" ]; then
    force_mode=1
  fi

  (
    if command -v flock >/dev/null 2>&1; then
      exec 9>/run/sxmo_sdcard.lock 2>/dev/null || true
      flock -w 10 9 || exit 1
    fi

    sync
    if ! is_mounted; then
      rm -f "$STATE_FILE" 2>/dev/null || true
      if [ "$LEO_POLL" = 0 ] && [ "$force_mode" -eq 1 ] && [ -w /sys/bus/platform/drivers/sdhci_msm/unbind ]; then
        printf "on" > /sys/devices/platform/soc@0/7864900.sdhci/power/control 2>/dev/null || true
        printf "7864900.sdhci" > /sys/bus/platform/drivers/sdhci_msm/unbind 2>/dev/null || true
      fi
      printf "SD card is not mounted\n"
      exit 0
    fi

    if umount "$MOUNT_POINT" 2>/dev/null || umount -l "$MOUNT_POINT" 2>/dev/null; then
      rm -f "$STATE_FILE" 2>/dev/null || true
      if [ "$LEO_POLL" = 0 ] && [ -e /sys/bus/platform/drivers/sdhci_msm/7864900.sdhci ] && [ -w /sys/bus/platform/drivers/sdhci_msm/unbind ]; then
        printf "on" > /sys/devices/platform/soc@0/7864900.sdhci/power/control 2>/dev/null || true
        printf "7864900.sdhci" > /sys/bus/platform/drivers/sdhci_msm/unbind 2>/dev/null || true
      fi
      if [ "$force_mode" -ne 1 ]; then
        notify_user "SD Card" "Safely unmounted $MOUNT_POINT"
      fi
      printf "Unmounted %s\n" "$MOUNT_POINT"
      exit 0
    fi

    printf "Failed to unmount %s (device busy)\n" "$MOUNT_POINT" >&2
    exit 1
  )
  return $?
}

do_rescan() {
  if [ -f /tmp/bananarchy_duress_mode ]; then
    rm -f "$STATE_FILE" 2>/dev/null || true
    return 1
  fi
  if [ "$(id -u)" -ne 0 ]; then
    exec doas -n /usr/bin/sxmo_sdcard.sh rescan
  fi
  if is_mounted; then
    do_mount
    return $?
  fi
  probe_controller --force || true
  if find_sd_part >/dev/null 2>&1; then
    do_mount
    return $?
  fi
  rm -f "$STATE_FILE" 2>/dev/null || true
  notify_user "SD Card" "No SD card detected in slot"
  printf "No SD card detected\n" >&2
  return 1
}

do_status() {
  if [ -f /tmp/bananarchy_duress_mode ]; then
    rm -f "$STATE_FILE" 2>/dev/null || true
    printf "absent\n"
    return 0
  fi
  if is_mounted; then
    if [ ! -e "$STATE_FILE" ]; then
      { printf "1\n" > "$STATE_FILE"; } 2>/dev/null || true
    fi
    dev="$(findmnt -rn -o SOURCE "$MOUNT_POINT" 2>/dev/null || printf "/dev/mmcblk1p1")"
    fstype="$(findmnt -rn -o FSTYPE "$MOUNT_POINT" 2>/dev/null || printf "auto")"
    df_line="$(df -h "$MOUNT_POINT" 2>/dev/null | awk 'NR==2 {print $2, $3, $4, $5}')"
    printf "mounted %s %s %s %s\n" "$MOUNT_POINT" "$dev" "$fstype" "$df_line"
    return 0
  fi
  [ -e "$STATE_FILE" ] && { rm -f "$STATE_FILE"; } 2>/dev/null || true
  part="$(find_sd_part 2>/dev/null || true)"
  if [ -n "$part" ]; then
    fstype="$(blkid -o value -s TYPE "$part" 2>/dev/null || printf "unknown")"
    size="$(lsblk -dn -o SIZE "$part" 2>/dev/null | tr -d ' ' || printf "?")"
    printf "unmounted %s %s %s\n" "$part" "$fstype" "$size"
    return 0
  fi
  printf "absent\n"
  return 0
}

do_menu() {
  if [ -f /tmp/bananarchy_duress_mode ]; then
    exit 0
  fi
  . sxmo_hook_icons.sh
  . sxmo_common.sh

  while : ; do
    st="$(do_status)"
    state_word="$(printf "%s" "$st" | awk '{print $1}')"
    case "$state_word" in
      mounted)
        dev="$(printf "%s" "$st" | awk '{print $3}')"
        free_sp="$(printf "%s" "$st" | awk '{print $7}')"
        tot_sp="$(printf "%s" "$st" | awk '{print $5}')"
        hdr="${icon_ton} $(ba_tr "Mounted"): $(basename "$dev") (${free_sp:-?} $(ba_tr "free") / ${tot_sp:-?})"
        ;;
      unmounted)
        dev="$(printf "%s" "$st" | awk '{print $2}')"
        sz="$(printf "%s" "$st" | awk '{print $4}')"
        hdr="${icon_tof} $(ba_tr "Unmounted"): $(basename "$dev") (${sz:-?})"
        ;;
      *)
        hdr="${icon_tof} $(ba_tr "Status: No SD card detected")"
        ;;
    esac

    CHOICES="$(cat <<EOF
$icon_cls $(ba_tr "Close Menu") ^ exit 0
$hdr ^ :
$icon_dir $(ba_tr "Open /media/sdcard in Files") ^ xfiles "$MOUNT_POINT" & exit 0
$icon_dsk $(ba_tr "Mount SD Card") ^ sxmo_sdcard.sh mount
$icon_out $(ba_tr "Unmount / Eject SD Card") ^ sxmo_sdcard.sh unmount
$icon_rld $(ba_tr "Rescan SD Card Slot") ^ sxmo_sdcard.sh rescan
EOF
)"
    PICKED="$(printf "%s\n" "$CHOICES" | cut -d'^' -f1 | sxmo_dmenu.sh -i -p "$(ba_tr "SD Card")")" || exit 0
    [ -n "$PICKED" ] || exit 0
    CMD="$(printf "%s\n" "$CHOICES" | grep -m1 -F "$PICKED" | cut -d'^' -f2-)"
    eval "$CMD"
  done
}

cmd="${1:-menu}"
shift 2>/dev/null || true

case "$cmd" in
  status)
    do_status
    ;;
  is_mounted|ismounted)
    [ ! -f /tmp/bananarchy_duress_mode ] && is_mounted
    ;;
  is_present|ispresent)
    [ ! -f /tmp/bananarchy_duress_mode ] && find_sd_part >/dev/null 2>&1
    ;;
  mount)
    do_mount "$@"
    ;;
  unmount|umount|eject)
    do_unmount "$@"
    ;;
  --force-unmount)
    do_unmount --force-unmount
    ;;
  rescan|detect|probe)
    do_rescan
    ;;
  automount)
    act="${1:-add}"
    kname="${2:-}"
    case "$act" in
      add|boot)
        if [ -f /tmp/bananarchy_duress_mode ]; then
          exit 0
        fi
        if [ ! -e /sys/bus/platform/drivers/sdhci_msm/7864900.sdhci ] && [ -w /sys/bus/platform/drivers/sdhci_msm/bind ]; then
          printf "7864900.sdhci" > /sys/bus/platform/drivers/sdhci_msm/bind 2>/dev/null || true
        fi
        if [ "$LEO_POLL" = 1 ]; then
          for ctl in /sys/bus/platform/devices/7864*.sdhci; do
            [ ! -w "$ctl/power/control" ] || printf 'on' > "$ctl/power/control"
          done
        fi
        if [ -n "$kname" ]; then
          do_mount "/dev/$kname" >/dev/null 2>&1 || true
        elif [ "$LEO_POLL" = 1 ] || find_sd_part >/dev/null 2>&1; then
          do_mount >/dev/null 2>&1 || true
        fi
        ;;
      remove)
        if [ "$(id -u)" -eq 0 ]; then
          was_mounted=0
          [ -f "$STATE_FILE" ] && was_mounted=1
          umount -l "$MOUNT_POINT" 2>/dev/null || true
          rm -f "$STATE_FILE" 2>/dev/null || true
          if [ "$was_mounted" -eq 1 ] && [ ! -f /tmp/bananarchy_duress_mode ]; then
            notify_user "SD Card" "SD card removed"
          fi
        fi
        ;;
    esac
    ;;
  menu|*)
    do_menu
    ;;
esac
