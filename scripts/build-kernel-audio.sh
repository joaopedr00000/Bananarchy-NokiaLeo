#!/bin/sh
# Cross-compile Linux 6.12.1-msm8916 QDSP6/Q6Voice audio modules and MSM8905/MSM8909 DTBs
set -eu

BASE_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ROOTFS_DIR="${ROOTFS_DIR:-$BASE_DIR/rootfs}"
if [ -e "$ROOTFS_DIR" ]; then
  ROOTFS_DIR="$(realpath "$ROOTFS_DIR")"
fi
KERNEL_TAG="v6.12.1-msm8916"
KERNEL_URL="https://github.com/msm8916-mainline/linux/archive/refs/tags/${KERNEL_TAG}.tar.gz"

KERNEL_CACHE_DIR="${KERNEL_CACHE_DIR:-/tmp/linux-msm8916}"
DOCKER_CACHE_ARGS=""
if [ -d "$KERNEL_CACHE_DIR" ]; then
  DOCKER_CACHE_ARGS="-v $KERNEL_CACHE_DIR:/kcache"
fi

# shellcheck disable=SC2086
exec docker run --rm --network=host \
  -e HOST_UID="$(id -u)" \
  -e HOST_GID="$(id -g)" \
  -e KERNEL_TAG="$KERNEL_TAG" \
  -e KERNEL_URL="$KERNEL_URL" \
  -e BANANARCHY_ALPINE_MIRROR="${BANANARCHY_ALPINE_MIRROR:-}" \
  -e BANANARCHY_PMOS_MIRROR="${BANANARCHY_PMOS_MIRROR:-}" \
  -v "$BASE_DIR:/bananarchy" \
  -v "$ROOTFS_DIR:/target-rootfs:ro" \
  $DOCKER_CACHE_ARGS \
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
    build-base \
    bc \
    bison \
    flex \
    openssl-dev \
    elfutils-dev \
    perl \
    python3 \
    dtc \
    findutils \
    patch \
    curl \
    tar \
    xz \
    zstd \
    gcc-armv7 \
    g++-armv7 \
    binutils-armv7

  mkdir -p /bananarchy/prebuilt/kernel-6.12.1-msm8916
  if [ -d /kcache ] && [ -f /kcache/Makefile ]; then
    echo "[1/5] Using cached kernel tree in /kcache..."
    cd /kcache
    if ! grep -q "VOICEMMODE1" include/dt-bindings/sound/qcom,q6voice.h 2>/dev/null; then
      echo "[2/5] Applying Bananarchy QDSP6/Q6Voice and MSM8905/MSM8909 DTS patches..."
      patch -p1 < /bananarchy/patches/kernel/0001-msm8909-qdsp6-voice-sound-nokia-argon-6.12.patch
    fi
    if ! grep -q "adreno_is_a304" drivers/gpu/drm/msm/adreno/adreno_gpu.h 2>/dev/null; then
      echo "[2b/5] Applying Adreno 304 GPU and MSM8909 IOMMU/GPU DT patch..."
      patch -p1 < /bananarchy/patches/kernel/0003-msm8909-adreno-304-gpu-support.patch
    fi
    if ! grep -q "PM8916_LBC_CHGR_CHG_COMP_OVR1" drivers/power/supply/pm8916_lbc.c 2>/dev/null; then
      echo "[2c/5] Applying MSM8909 LBC/BMS-VM/WCN36xx/WCD-digital power management patch..."
      patch -p1 < /bananarchy/patches/kernel/0004-msm8909-power-battery-wifi-audio-pm.patch
    fi
    if ! grep -q "INTERNAL_BT_SCO_RX" include/dt-bindings/sound/qcom,q6dsp-lpass-ports.h 2>/dev/null; then
      echo "[2d/5] Applying QDSP6 Internal BT-SCO and btqcomsmd SCO patch..."
      patch -p1 < /bananarchy/patches/kernel/0005-msm8909-qdsp6-bt-sco-support.patch
    fi
    if ! grep -q "WCN36XX_KEEP_ALIVE_TIME_PERIOD 120" drivers/net/wireless/ath/wcn36xx/hal.h 2>/dev/null; then
      echo "[2e/5] Applying BMS/WCN36xx/GPU idle-power patch..."
      patch -p1 < /bananarchy/patches/kernel/0006-msm8909-battery-wifi-gpu-power.patch
    fi
    if ! grep -q "PM8916_BMS_VM_NOMINAL_UV" drivers/power/supply/pm8916_bms_vm.c 2>/dev/null; then
      echo "[2f/5] Applying VM-BMS FIFO sanity and Wi-Fi listen-interval policy patch..."
      patch -p1 < /bananarchy/patches/kernel/0007-msm8909-bms-fifo-wifi-policy.patch
    fi
    if ! grep -q "screen_off_offload" drivers/net/wireless/ath/wcn36xx/main.c 2>/dev/null; then
      echo "[2g/5] Applying MSM8909 deep-standby interconnect, Wi-Fi offload, USB runtime PM, and panel sleep patch..."
      patch -p1 < /bananarchy/patches/kernel/0008-msm8909-standby-power-icc-wifi-usb-panel.patch
    fi
    if ! grep -q "rpm_smd_clk_late_cleanup" drivers/clk/qcom/clk-smd-rpm.c 2>/dev/null; then
      echo "[2h/5] Applying MSM8909 deep-standby RPM clock, USB PHY, Wi-Fi BET/offload, and DDR patch..."
      patch -p1 < /bananarchy/patches/kernel/0009-msm8909-deep-standby-rpm-usb-wifi-ddr.patch
    fi
    if ! grep -q "qcom_mpm_enter_sleep" drivers/irqchip/irq-qcom-mpm.c 2>/dev/null; then
      echo "[2i/5] Applying MSM8909 RPM LPM, BIMC/WCD/LDO cleanup, and UART disable patch..."
      patch -p1 < /bananarchy/patches/kernel/0010-msm8909-rpm-lpm-bimc-wcd-ldo-uart.patch
    fi
    if ! grep -q "case ASM_DATA_CMD_READ_V2:" sound/soc/qcom/qdsp6/q6asm.c 2>/dev/null || \
       ! grep -q "regulator_is_supported_voltage" drivers/phy/qualcomm/phy-qcom-usb-hs.c 2>/dev/null; then
      echo "[2j/5] Applying MSM8909 boot ICC, OPP, USB PHY, and Q6ASM/MultiMedia3 fixes..."
      patch -p1 < /bananarchy/patches/kernel/0011-msm8909-boot-icc-opp-usb-audio-fixes.patch
    fi
    if ! grep -q "offload_sync_work" drivers/net/wireless/ath/wcn36xx/wcn36xx.h 2>/dev/null || \
       ! grep -q "pm8916_wcd_analog_update_power_locked" sound/soc/codecs/msm8916-wcd-analog.c 2>/dev/null; then
      echo "[2k/5] Applying MSM8909 72h standby Wi-Fi, WCD analog, panel, LDO, and BMS patch..."
      patch -p1 < /bananarchy/patches/kernel/0012-msm8909-standby-wifi-wcd-panel-ldo-bms.patch
    fi
    if ! grep -q "early_virt" drivers/firmware/qcom/qcom_scm-smc.c 2>/dev/null; then
      echo "[2l/5] Applying MSM8909 early-SCM SMP boot address and cpufreq patch..."
      patch -p1 < /bananarchy/patches/kernel/0013-msm8909-early-scm-smp-cpufreq.patch
    fi
    if ! grep -q "ba_filter_key_bounce" drivers/input/input.c 2>/dev/null; then
      echo "[2m/5] Applying system-core keypad debouncer patch..."
      patch -p1 < /bananarchy/patches/kernel/0014-input-core-keypad-debouncer.patch
    fi
    if ! grep -q "msm8916_wcd_digital_force_sync_ctl" sound/soc/codecs/msm8916-wcd-digital.c 2>/dev/null || \
       ! grep -q "CDC_A_MBHC_RESULT_2_SWCH_LEVEL_REMOVE" sound/soc/codecs/msm8916-wcd-analog.c 2>/dev/null; then
      echo "[2n/5] Applying WCD digital 48 kHz interpolator and CAJON analog codec patch..."
      patch -p1 < /bananarchy/patches/kernel/0015-msm8909-wcd-digital-interpolator-cajon-analog.patch
    fi
    if ! grep -q "pm8916_bms_vm_clear_fifo_irq" drivers/power/supply/pm8916_bms_vm.c 2>/dev/null; then
      echo "[2o/5] Applying PM8916 BMS-VM and LBC reconnect status patch..."
      patch -p1 < /bananarchy/patches/kernel/0016-msm8909-bms-lbc-reconnect-status-fix.patch
    fi
    if ! grep -q "CDC_D_INT_LATCHED_CLR" sound/soc/codecs/msm8916-wcd-analog.c 2>/dev/null; then
      echo "[2p/5] Applying PM8909 CONGA MBHC IRQ restore patch..."
      patch -p1 < /bananarchy/patches/kernel/0017-msm8909-wcd-conga-mbhc-irq-restore.patch
    fi
    if ! grep -q "tx_out_pushed" sound/soc/qcom/qdsp6/q6voice.c 2>/dev/null; then
      echo "[2q/5] Applying QDSP6 VSS_IVPCM voice-PCM host capture/injection patch..."
      patch -p1 < /bananarchy/patches/kernel/0018-msm8909-qdsp6-voice-pcm.patch
    fi
    if [ ! -f include/config/auto.conf ] || \
       ! grep -q "CONFIG_NETFILTER_XT_MATCH_OWNER=m" .config 2>/dev/null || \
       ! grep -q "CONFIG_INTERCONNECT_QCOM_MSM8909=y" .config 2>/dev/null || \
       ! grep -q "CONFIG_FW_DEVLINK_SYNC_STATE_TIMEOUT=y" .config 2>/dev/null || \
       ! grep -q "CONFIG_NET_SCH_FQ_CODEL=y" .config 2>/dev/null || \
       ! grep -q "CONFIG_QCOM_RPM_MASTER_STATS=y" .config 2>/dev/null; then
      echo "[3/5] Preparing kernel configuration..."
      cp /bananarchy/patches/kernel/config-bananarchy-msm8909.armv7 .config
      make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- olddefconfig
      make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- modules_prepare
    fi
  else
    mkdir -p /tmp/kbuild
    CACHE_TAR="/bananarchy/prebuilt/kernel-6.12.1-msm8916/linux-${KERNEL_TAG#v}.tar.gz"
    cd /tmp/kbuild
    if [ -f "$CACHE_TAR" ] && [ "$(wc -c < "$CACHE_TAR")" -gt 1000000 ]; then
      echo "[1/5] Using cached Linux ${KERNEL_TAG} tarball..."
      cp "$CACHE_TAR" linux.tar.gz
    else
      echo "[1/5] Downloading Linux ${KERNEL_TAG}..."
      curl -f -sSL "$KERNEL_URL" -o linux.tar.gz
      cp linux.tar.gz "$CACHE_TAR" || true
    fi
    tar -xzf linux.tar.gz
    cd "linux-${KERNEL_TAG#v}"

    echo "[2/5] Applying Bananarchy QDSP6/Q6Voice and MSM8905/MSM8909 DTS patches..."
    patch -p1 < /bananarchy/patches/kernel/0001-msm8909-qdsp6-voice-sound-nokia-argon-6.12.patch
    patch -p1 < /bananarchy/patches/kernel/0003-msm8909-adreno-304-gpu-support.patch
    patch -p1 < /bananarchy/patches/kernel/0004-msm8909-power-battery-wifi-audio-pm.patch
    patch -p1 < /bananarchy/patches/kernel/0005-msm8909-qdsp6-bt-sco-support.patch
    echo "[2e/5] Applying BMS/WCN36xx/GPU idle-power patch..."
    patch -p1 < /bananarchy/patches/kernel/0006-msm8909-battery-wifi-gpu-power.patch

    echo "[2f/5] Applying VM-BMS FIFO sanity and Wi-Fi listen-interval policy patch..."
    patch -p1 < /bananarchy/patches/kernel/0007-msm8909-bms-fifo-wifi-policy.patch

    echo "[2g/5] Applying MSM8909 deep-standby interconnect, Wi-Fi offload, USB runtime PM, and panel sleep patch..."
    patch -p1 < /bananarchy/patches/kernel/0008-msm8909-standby-power-icc-wifi-usb-panel.patch
    echo "[2h/5] Applying MSM8909 deep-standby RPM clock, USB PHY, Wi-Fi BET/offload, and DDR patch..."
    patch -p1 < /bananarchy/patches/kernel/0009-msm8909-deep-standby-rpm-usb-wifi-ddr.patch
    echo "[2i/5] Applying MSM8909 RPM LPM, BIMC/WCD/LDO cleanup, and UART disable patch..."
    patch -p1 < /bananarchy/patches/kernel/0010-msm8909-rpm-lpm-bimc-wcd-ldo-uart.patch
    echo "[2j/5] Applying MSM8909 boot ICC, OPP, USB PHY, and Q6ASM/MultiMedia3 fixes..."
    patch -p1 < /bananarchy/patches/kernel/0011-msm8909-boot-icc-opp-usb-audio-fixes.patch
    echo "[2k/5] Applying MSM8909 72h standby Wi-Fi, WCD analog, panel, LDO, and BMS patch..."
    patch -p1 < /bananarchy/patches/kernel/0012-msm8909-standby-wifi-wcd-panel-ldo-bms.patch
    echo "[2l/5] Applying MSM8909 early-SCM SMP boot address and cpufreq patch..."
    patch -p1 < /bananarchy/patches/kernel/0013-msm8909-early-scm-smp-cpufreq.patch
    echo "[2m/5] Applying system-core keypad debouncer patch..."
    patch -p1 < /bananarchy/patches/kernel/0014-input-core-keypad-debouncer.patch
    echo "[2n/5] Applying WCD digital 48 kHz interpolator and CAJON analog codec patch..."
    patch -p1 < /bananarchy/patches/kernel/0015-msm8909-wcd-digital-interpolator-cajon-analog.patch
    echo "[2o/5] Applying PM8916 BMS-VM and LBC reconnect status patch..."
    patch -p1 < /bananarchy/patches/kernel/0016-msm8909-bms-lbc-reconnect-status-fix.patch
    echo "[2p/5] Applying PM8909 CONGA MBHC IRQ restore patch..."
    patch -p1 < /bananarchy/patches/kernel/0017-msm8909-wcd-conga-mbhc-irq-restore.patch
    echo "[2q/5] Applying QDSP6 VSS_IVPCM voice-PCM host capture/injection patch..."
    patch -p1 < /bananarchy/patches/kernel/0018-msm8909-qdsp6-voice-pcm.patch

    echo "[3/5] Preparing kernel configuration and Module.symvers..."
    cp /bananarchy/patches/kernel/config-bananarchy-msm8909.armv7 .config
    make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- olddefconfig
    make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- modules_prepare
  fi

  echo "[4/5] Building QDSP6/Q6Voice sound modules, Adreno 304 DRM module, power/WiFi/codec PM modules, Bluetooth SMD module, torch LED module, camera module, and Nokia MSM8905/MSM8909 DTBs..."
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- -j"$(nproc)" \
    KBUILD_MODPOST_WARN=1 M=sound/soc/qcom modules
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- -j"$(nproc)" \
    KBUILD_MODPOST_WARN=1 M=sound/soc/codecs modules
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- -j"$(nproc)" \
    KBUILD_MODPOST_WARN=1 M=drivers/bluetooth modules
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- -j"$(nproc)" \
    KBUILD_MODPOST_WARN=1 M=drivers/power/supply modules
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- -j"$(nproc)" \
    KBUILD_MODPOST_WARN=1 M=drivers/net/wireless/ath/wcn36xx modules
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- -j"$(nproc)" \
    KBUILD_MODPOST_WARN=1 M=drivers/mux modules
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- -j"$(nproc)" \
    KBUILD_MODPOST_WARN=1 M=drivers/spi modules
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- -j"$(nproc)" \
    KBUILD_MODPOST_WARN=1 M=drivers/gpu/drm/msm modules
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- -j"$(nproc)" \
    KBUILD_MODPOST_WARN=1 M=drivers/gpu/drm drm_mipi_dbi.ko
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- -j"$(nproc)" \
    KBUILD_MODPOST_WARN=1 M=drivers/gpu/drm/tiny modules
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- -j"$(nproc)" \
    KBUILD_MODPOST_WARN=1 M=net/netfilter modules
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- -j"$(nproc)" \
    KBUILD_MODPOST_WARN=1 M=/bananarchy/src/leds-msm8905-torch modules
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- -j"$(nproc)" \
    KBUILD_MODPOST_WARN=1 M=/bananarchy/src/msm8905-cam modules
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- -j"$(nproc)" \
    qcom/qcom-msm8905-nokia-argon.dtb \
    qcom/qcom-msm8909-nokia-sparkler.dtb \
    qcom/qcom-msm8909-nokia-leo.dtb

  echo "[4b/5] Building the Bananarchy kernel image (zImage) from the tuned config..."
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- -j"$(nproc)" zImage
  # Keep the resolved config as the single source of truth for module builds.
  cp -a .config /bananarchy/patches/kernel/config-bananarchy-msm8909.armv7

  echo "[5/5] Exporting built modules, DTBs and kernel image to prebuilt/kernel-6.12.1-msm8916..."
  mkdir -p /bananarchy/overlay/rootfs/boot
  cp -a arch/arm/boot/zImage /bananarchy/prebuilt/kernel-6.12.1-msm8916/vmlinuz
  cp -a arch/arm/boot/zImage /bananarchy/overlay/rootfs/boot/vmlinuz
  # Unique basename: sync-prebuilt-overlay.sh matches by basename and a
  # plain config filename would collide with the fcitx5 config in the overlay.
  cp -a .config /bananarchy/prebuilt/kernel-6.12.1-msm8916/kernel-config
  cp -a .config /bananarchy/overlay/rootfs/boot/config
  cp -a System.map /bananarchy/prebuilt/kernel-6.12.1-msm8916/System.map
  cp -a System.map /bananarchy/overlay/rootfs/boot/System.map
  mkdir -p /bananarchy/prebuilt/kernel-6.12.1-msm8916/qdsp6 \
           /bananarchy/prebuilt/kernel-6.12.1-msm8916/qcom \
           /bananarchy/prebuilt/kernel-6.12.1-msm8916/codecs \
           /bananarchy/prebuilt/kernel-6.12.1-msm8916/bluetooth \
           /bananarchy/prebuilt/kernel-6.12.1-msm8916/power \
           /bananarchy/prebuilt/kernel-6.12.1-msm8916/wcn36xx \
           /bananarchy/prebuilt/kernel-6.12.1-msm8916/drm \
           /bananarchy/prebuilt/kernel-6.12.1-msm8916/netfilter \
           /bananarchy/prebuilt/kernel-6.12.1-msm8916/leds \
           /bananarchy/prebuilt/kernel-6.12.1-msm8916/camera \
           /bananarchy/prebuilt/kernel-6.12.1-msm8916/mux \
           /bananarchy/prebuilt/kernel-6.12.1-msm8916/spi \
           /bananarchy/prebuilt/kernel-6.12.1-msm8916/dtbs
  cp -a sound/soc/qcom/qdsp6/*.ko /bananarchy/prebuilt/kernel-6.12.1-msm8916/qdsp6/
  cp -a sound/soc/qcom/snd-soc-qcom-common.ko sound/soc/qcom/snd-soc-apq8016-sbc.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/qcom/
  cp -a sound/soc/codecs/snd-soc-msm8916-digital.ko \
    sound/soc/codecs/snd-soc-msm8916-analog.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/codecs/
  cp -a drivers/bluetooth/btqcomsmd.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/bluetooth/
  cp -a drivers/power/supply/pm8916_lbc.ko drivers/power/supply/pm8916_bms_vm.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/power/
  cp -a drivers/net/wireless/ath/wcn36xx/wcn36xx.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/wcn36xx/
  cp -a drivers/gpu/drm/msm/msm.ko drivers/gpu/drm/drm_mipi_dbi.ko \
    drivers/gpu/drm/tiny/panel-mipi-dbi.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/drm/
  cp -a net/netfilter/xt_owner.ko net/netfilter/nft_redir.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/netfilter/
  cp -a /bananarchy/src/leds-msm8905-torch/leds-msm8905-torch.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/leds/
  cp -a /bananarchy/src/msm8905-cam/msm8905-cam.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/camera/
  cp -a drivers/mux/mux-core.ko drivers/mux/mux-gpio.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/mux/
  cp -a drivers/spi/spi-mux.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/spi/
  armv7-alpine-linux-musleabihf-strip --strip-unneeded \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/qdsp6/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/qcom/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/codecs/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/bluetooth/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/power/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/wcn36xx/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/drm/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/netfilter/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/leds/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/camera/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/mux/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/spi/*.ko
  for ko in \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/qdsp6/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/qcom/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/codecs/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/bluetooth/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/power/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/wcn36xx/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/drm/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/netfilter/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/leds/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/camera/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/mux/*.ko \
    /bananarchy/prebuilt/kernel-6.12.1-msm8916/spi/*.ko; do
    zstd -f -q -k "$ko" -o "${ko}.zst"
  done
  mkdir -p /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/sound/soc/qcom/qdsp6 \
           /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/sound/soc/codecs \
           /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/drivers/bluetooth \
           /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/drivers/power/supply \
           /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/drivers/net/wireless/ath/wcn36xx \
           /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/drivers/gpu/drm/tiny \
           /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/drivers/mux \
           /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/drivers/spi
  cp -a /bananarchy/prebuilt/kernel-6.12.1-msm8916/qdsp6/*.ko.zst \
    /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/sound/soc/qcom/qdsp6/
  cp -a /bananarchy/prebuilt/kernel-6.12.1-msm8916/qcom/*.ko.zst \
    /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/sound/soc/qcom/
  cp -a /bananarchy/prebuilt/kernel-6.12.1-msm8916/codecs/*.ko.zst \
    /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/sound/soc/codecs/
  cp -a /bananarchy/prebuilt/kernel-6.12.1-msm8916/bluetooth/*.ko.zst \
    /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/drivers/bluetooth/
  cp -a /bananarchy/prebuilt/kernel-6.12.1-msm8916/power/*.ko.zst \
    /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/drivers/power/supply/
  cp -a /bananarchy/prebuilt/kernel-6.12.1-msm8916/wcn36xx/*.ko.zst \
    /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/drivers/net/wireless/ath/wcn36xx/
  cp -a /bananarchy/prebuilt/kernel-6.12.1-msm8916/drm/drm_mipi_dbi.ko.zst \
    /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/drivers/gpu/drm/
  cp -a /bananarchy/prebuilt/kernel-6.12.1-msm8916/drm/panel-mipi-dbi.ko.zst \
    /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/drivers/gpu/drm/tiny/
  cp -a /bananarchy/prebuilt/kernel-6.12.1-msm8916/mux/*.ko.zst \
    /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/drivers/mux/
  cp -a /bananarchy/prebuilt/kernel-6.12.1-msm8916/spi/*.ko.zst \
    /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916/kernel/drivers/spi/
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- \
    M=/bananarchy/src/leds-msm8905-torch clean
  make ARCH=arm CROSS_COMPILE=armv7-alpine-linux-musleabihf- \
    M=/bananarchy/src/msm8905-cam clean
  for dts in \
    /bananarchy/devices/nokia-argon/qcom-msm8905-nokia-argon.dts \
    /bananarchy/devices/nokia-beatles/qcom-msm8905-nokia-beatles.dts \
    /bananarchy/devices/nokia-coconut/qcom-msm8905-nokia-coconut.dts \
    /bananarchy/devices/nokia-sparkler/qcom-msm8909-nokia-sparkler.dts \
    /bananarchy/devices/nokia-sparkler/qcom-msm8909-nokia-leo.dts; do
    dtb="${dts%.dts}.dtb"
    dtc -I dts -O dtb -o "$dtb" "$dts" 2>/dev/null
    cp -a "$dtb" /bananarchy/prebuilt/kernel-6.12.1-msm8916/dtbs/
  done

  chown -R "$HOST_UID:$HOST_GID" /bananarchy/prebuilt/kernel-6.12.1-msm8916 \
    /bananarchy/overlay/rootfs/lib/modules/6.12.1-msm8916 \
    /bananarchy/overlay/rootfs/boot \
    /bananarchy/devices \
    /bananarchy/patches/kernel/config-bananarchy-msm8909.armv7 \
    /bananarchy/src/leds-msm8905-torch \
    /bananarchy/src/msm8905-cam
  echo "Kernel image, audio modules, torch LED module, camera module, and DTBs built successfully."
'
