# Bananarchy Linux

![Bananarchy Banner](artwork/banner-800x240.png)

**Bananarchy** is a keypad-first Linux distribution hardforked from postmarketOS (`v26.06` / Alpine `edge` `armv7`), built for **Qualcomm MSM8905 (Snapdragon 205)** and **Qualcomm MSM8909 (Snapdragon 210)** smart feature phones with **240x320 QVGA non-touch displays** and **physical 12-key T9 keypads**.

- **Current public release**: `a1205` (codename `airtrain`) — see [CHANGELOG.md](./CHANGELOG.md) for release notes and SHA-256 checksums.
- **Device builds (`a1205` — codename `airtrain`)** — available in the [shared download folder](https://drive.google.com/drive/folders/1jS68CQbKJPrNM7MZgV64qi6penY5g1nM?usp=sharing):
  - **Nokia 8110 4G (`nokia-argon`)** — `bananarchy-nokia-argon-a1205-airtrain.zip`
  - **Nokia 2720 Flip (`nokia-beatles`)** — `bananarchy-nokia-beatles-a1205-airtrain.zip`
  - **Nokia 800 Tough (`nokia-coconut`)** — `bananarchy-nokia-coconut-a1205-airtrain.zip`
  - **Nokia 8000 4G (`nokia-sparkler`)** — `bananarchy-nokia-sparkler-a1205-airtrain.zip`
- **Community IRC**: `#bananarchy` on **Abjects** (`irc.abjects.net`, TLS port `6697`).
- **Project philosophy**: [The Bananarchy Manifesto](./MANIFESTO.md).
- **User and flashing guide**: [MANUAL.md](./MANUAL.md) (complete installation, EFS backup, keypad shortcuts, and configuration reference).
- **UI and networking SDK**: [SDK.md](./SDK.md) (`NeoUI` and `NeoNet` reference for C, C++, and Yabasic `240x320` applications).

---

## Supported devices

| Device | Codename | SoC | CPU / RAM | Display and panel firmware | Device tree (`.dtb`) | Release status |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Nokia 8110 4G** | `nokia-argon` | Qualcomm MSM8905 (SD205) | 2x Cortex-A7 @ 1.1 GHz, 512 MB | 2.4" 240x320 SPI (`nokia,argon-gc9305-v2-panel.bin`) | `qcom-msm8905-nokia-argon.dtb` | Verified public release (`a1205`) |
| **Nokia 2720 Flip** | `nokia-beatles` | Qualcomm MSM8905 (SD205) | 2x Cortex-A7 @ 1.1 GHz, 512 MB | 2.8" 240x320 + 1.3" 240x240 cover SPI (`nokia,beatles-gc9305-panel.bin`, `nokia,beatles-gc9305-ext-panel.bin`) | `qcom-msm8905-nokia-beatles.dtb` | Verified public release (`a1205`) |
| **Nokia 800 Tough** | `nokia-coconut` | Qualcomm MSM8905 (SD205) | 2x Cortex-A7 @ 1.1 GHz, 512 MB | 2.4" 240x320 SPI (`nokia,coconut-gc9305-panel.bin`) | `qcom-msm8905-nokia-coconut.dtb` | Verified public release (`a1205`) |
| **Nokia 8000 4G** | `nokia-sparkler` | Qualcomm MSM8909 (SD210) | 4x Cortex-A7 @ 1.27 GHz, 512 MB | 2.8" 240x320 SPI (`nokia,sparkler-gc9307-hlt-28-panel.bin`) | `qcom-msm8909-nokia-sparkler.dtb` | Verified public release (`a1205`) |
| **Nokia 6300 4G** *(sibling)* | `nokia-leo` | Qualcomm MSM8909 (SD210) | 4x Cortex-A7 @ 1.1 GHz, 512 MB | 2.4" 240x320 SPI (`nokia,leo-gc9305-hlt-24-panel.bin`) | `qcom-msm8909-nokia-leo.dtb` | Source build (`rebuild-image.sh`) |

---

## Key features

### System, kernel, and display stack

- **Mainline Linux 6.12 kernel**: custom patches and out-of-tree drivers for Adreno 304 (`FD304`) 3D GPU acceleration, full-bandwidth `48 kHz` QDSP6/WCD HiFi audio with lossless stereo-to-mono speaker downmixing and automatic 3.5mm headphone jack detection, Dual-SIM modem control, 2MP rear V4L2 camera (automatically upright per target), torch/flash LEDs, zero-latency `input_core` keypad chatter debouncing, calibrated `157 Hz` speaker-LRA haptics on Nokia 8000 4G (isolated during loudspeaker media playback), and event-driven standby power management (`< 95 MB` idle RAM on 512 MB devices; see [BATTERY-OPTIMIZATION-ANALYSIS.md](./BATTERY-OPTIMIZATION-ANALYSIS.md)).
- **Pure X11 desktop (`Xlibre` + `sxmo-de-dwm`)**: GPU-accelerated X11 via Glamor/DRI3/GLX over `panel-mipi-dbi`, custom `240x320` vertical layouts, native desktop clock and softkey bar without Conky overhead, compiled C idle/autostart daemons, `< 2 ms` key/slider wake latency, and zero Wayland overhead.
- **Nokia 2720 Flip external cover display**: kernel-driven `240x240` outer screen while the flip is closed (clock, date, battery/network indicators, caller ID with outer side-button mute/hangup, and Quagr pager alerts) alongside hall-sensor `SW_LID` handling and per-device lid profiles (`slider`, `flip`, `none`).
- **Stock radio firmware and time sync**: `msm-firmware-loader` mounts factory `modem` and `persist` partitions directly so Wi-Fi, Bluetooth, and LTE run with factory calibration and zero redistributed proprietary blobs. `chronyd` (configurable via **Config -> NTP server** alongside an optional GPS-only clock mode) keeps system time and live timezone changes synchronized across the status bar, lock screen, and cover display.

### Native keypad applications

Instead of spawning slow shell scripts, Bananarchy runs 36 modular C/C++ DWM plugins (including resident 0%-CPU preloaded plugins and 0-MB on-demand tools) that open in `< 2 ms`:

- **Menus and quick drawer (`dmenu`, `xdrawer`)**: instant T9-filtered vertical menus with adaptive frequency-ranked main **System** and **Apps** ordering (and usage-prioritized search), keypad-cancellable timers, dual-softkey quick drawer (volume, output routing, ringer/vibration intensity, flashlight, mic/sound mute, screen and keypad brightness), and `*` + `#` PNG screenshots to `~/Pictures/`.
- **Passcode lock screen and Duress Mode (`xlocker`, `xpasscode`)**: fullscreen numeric PIN lock screen (default **`147147`**) verified against `/etc/shadow`, configurable idle blank/lock timeout, and optional plausible-deniability **Duress Mode** (blank RAM profile, unmounted microSD, hidden terminal and encrypted messaging apps, and a randomized Luhn-valid `*#06#` IMEI until reboot).
- **Telephony, Dual-SIM, Blackbox E2EE calls, LTE data, and VoLTE/VoWiFi (`xdialer`, `xcalllog`, `xcallscreen`, `xcontacts`, `xsms`, `xmodem`, `xblackbox`)**: T9 contact dialer, interactive USSD, Dual-SIM Dual Standby (DSDS) with Primary/Secondary 4G slot swapping, one-key WAV call recording, 5-tab call log, threaded Unicode/concatenated SMS with `#` multi-select batch deletion, unified national/international conversation threads, shared anti-spam blocklist, QMI SIM phonebook and `.vcf` vCard import/export, Qualcomm MCFG `.mbn` IMS profile management with `auto`-mode 4G-only **VoLTE** and **`SWu` VoWiFi** (`112`/`911` cellular-first emergency routing), and **Blackbox Mode (`xblackbox`)** end-to-end encrypted voice calls over cellular, VoWiFi, VoLTE, and non-ZRTP SIP (`liblapse` v2.1, `16 kHz` wideband, Smart Auto passive upgrades, 4-word SAS + 6-digit PIN verification, and `0 B` idle RAM).
- **Wi-Fi, cellular APN, Bluetooth, and Airplane Mode (`xnetworks`, `bananarchy-bt-obex`, `bananarchy-airplane-ctl`)**: Wi-Fi client and interactive **Hotspot Setup** (SSID, WPA2 password, and IPv6 mode), NAT-routed USB tethering with local DNS caching, True Airplane Mode (blocking cellular, Wi-Fi, and Bluetooth together) plus separate Cell-Off Mode, 4G/LTE mobile data (`wwan0`) and APN editor, Bluetooth 5.x/6.x `A2DP`/`HSP`/`HFP` headset audio with AVRCP controls, BLE/Classic HID keyboards, mice, and gamepads, and Android SSP pairing with bidirectional OBEX file transfer.
- **Alarms and Calendar (`xalarm`, `xcalendar`)**: scheduled alarm clock with customizable monophonic/audio ringtones (preview, snooze, and Sparkler/Leo `157 Hz` speaker-LRA filtering) paired with a NeoUI monthly/agenda calendar organizer supporting `.ics`/`.vcs` event import/export and configurable reminder alarms — sleeping at `0%` idle CPU (exiting completely when unarmed), waking cleanly above the passcode lockscreen without unlocking, and alerting on the Nokia 2720 Flip outer cover display.
- **Files, media, camera, QR scanner, and theming (`xfiles`, `xmusic`, `xcamera`, `xqr`, `xthemes`, `xwallpapers`, `xringtones`)**: file manager with microSD automount (`/media/sdcard`), GUI multi-tap text editor, image viewer, `.vcf`/`.ics`/`.vcs`/`.rpn`/`.mbn`/`.jar`/`.gb`/`.yab` launchers, `mpv` + `libopenmpt` audio and chiptune tracker player with a Left-softkey output switcher and stutter-free closed-flip playback, monophonic RTTTL/eMelody/iMelody ringtone synth and previewer, V4L2 camera app, `libzbar` camera/image **QR Scanner (`xqr`)** with browser/clipboard/BAuth dispatch, and **21 live-reloadable `.Xresources` themes**.
- **Security, communication, utilities, web, privacy, and navigation suite**:
  - **XYab Offline Yabasic IDE (`xyab`)**: NeoUI Yabasic 2.91 IDE (`0 MB` idle RAM) integrated with `xfiles` (`.yab`), featuring `#`-cycled `#YAB` T9 & segment-initials keyword/NeoUI/NeoNet prediction, 2-space auto-indent, automatic function `()`, live `.xth` syntax highlighting, offline syntax validation, starter templates, and temporary `st` terminal execution with error-line jump.
  - **XRPN Programmable Scientific Calculator (`xrpn`)**: NeoUI 4-level `X-Y-Z-T` RPN calculator (persistent `T`, `LASTx`), 20 memory registers (`R00`–`R19`) + 2-variable statistics, 100-step program editor/VM, `.rpn` save/load + sample programs, and shifted `[f]`/`[g]` 12-key ergonomics at `0 MB` idle RAM.
  - **BAuth 2FA Authenticator (`xbauth`)**: offline RFC 6238 TOTP (`SHA1`/`SHA256`/`SHA512`) and HOTP authenticator with manual Base32/URI entry or QR code provisioning (`xqr --for-bauth`), encrypted with `AES-256-GCM` under a Master PIN enforced never to match the system login passcode.
  - **SIP VoIP (`xsip`)**: RFC 3261 account-registered and direct P2P URI softphone with **ZRTP/SRTP** (plus **Blackbox Mode** on non-ZRTP calls) voice encryption and wideband/narrowband codecs (`Opus`, `G.722`, `AMR-WB`/`NB`, `G.711`, `GSM`, `G.726`, `DVI4`, `L16`).
  - **Email (`xemail`)**: multi-account `IMAP4rev1` / `POP3` / `SMTP` client with TLS/`STARTTLS` and offline inbox cache.
  - **IRC (`xirc`)**: multi-server TLS IRCv3 client with wrapped chat scrollback, `SASL PLAIN`, and background highlight alerts, preconfigured for **Abjects** (`irc.abjects.net:6697`, `#bananarchy`).
  - **Tox (`xtox`)**: encrypted P2P messenger with wrapped chat scrollback and `ToxAV` 48 kHz Opus voice calls.
  - **Quagr (`xquagr`)**: opt-in `<= 30`-byte encrypted `ntfy` pager with 2720 Flip cover alerts.
  - **Webarchy (`webarchy`) and Kopher (`xkopher`)**: WebKitGTK HTML5/CSS3/JS browser (keypad link-stepping and `*#` cursor modes) alongside a Gopher, Gemini, Spartan, and Nex SmallWeb client.
  - **Privacy Center (`xprivacy`) and zero-log defaults**: 5-tab tunneling control (**Tor**, **GS-Warp**, **OpenVPN**, **GSocket**, **WireGuard**) for on-device and hotspot/USB-tethered traffic; system and X11 logging are **OFF** by default with optional RAM-only Extended Logging (`Config -> Extended Logging`).
  - **GPS and Maps (`xgps`, `bananarchy-gps`)**: live GNSS/cell status, offline-cached OpenStreetMap viewer, Nominatim search, and OSRM turn-by-turn routing.

### Input, terminal, gaming, and developer SDK

- **Multilingual UI (9 languages) & RTL support (`xlocale`)**: live UI switching across English, Spanish, German, French, Dutch, Portuguese, Russian, Ukrainian, and Simplified Chinese (`po/*.po`) alongside full right-to-left (RTL) text and layout rendering across NeoUI, `dmenu`, `dwm`, and Dunst notifications.
- **Multi-layout `fcitx5-t9` & mid-text keypad editing (`xkbd`)**: 13 keypad and XKB layouts (Latin, Cyrillic, Chinese Pinyin, Arabic, Hebrew, Persian), press `#` to cycle across all enabled layouts plus `Sym`, `Ctl`, and `123` modes, edit mid-text with UTF-8 cursor navigation (`Left`/`Right`/`Delete`) across NeoUI inputs and `dmenu`, and automatic direct QWERTY `[KBD]` pass-through for USB/Bluetooth keyboards.
- **First-class Linux terminal (`st`)**: patched with HarfBuzz `Fira Code` OpenType ligatures, XIM T9 input, and live theme reload.
- **Games and emulators**: standalone `Snake`, `Tetris`, and `Scoundrel`, **Gambatte (`gbemu`)** Game Boy / Color emulator, and **ReMEdy (`remedy`)** native `240x320` J2ME (MIDP 2.0 + Adreno 304 JSR-184 M3G 3D) emulator.
- **CLI utilities and NeoUI/NeoNet SDK**: preinstalled `curl`, `git`, GNU `coreutils`, `bc`/`dc`, `mandoc`, `nano`, `less`, `ed`, `rlwrap`, `tcl`/`expect`, `frotz`, the [Bantam](https://bantam.luxferre.top/) coding agent, and **Yabasic** paired with `libneoui.so` (`neoui.h` / `neoui.yab`) and `neonet.yab` (see [SDK.md](./SDK.md)).

---

## Flashing via USB EDL (`05c6:9008`)

1. Download your target archive (`bananarchy-<device>-a1205-airtrain.zip`) from the [shared download folder](https://drive.google.com/drive/folders/1jS68CQbKJPrNM7MZgV64qi6penY5g1nM?usp=sharing) and extract its `.img` files into `images/` (for `nokia-argon`, `bootloader/lk2nd-msm8909.img` is already tracked in the repo).
2. Boot the phone into Qualcomm EDL mode and run the automated flasher (uses the vendored `vendor/edl/` client and automatically backs up EFS/IMEI/modem partitions before writing):

```bash
sudo ./flash-edl.sh nokia-argon     # Nokia 8110 4G
sudo ./flash-edl.sh nokia-beatles   # Nokia 2720 Flip
sudo ./flash-edl.sh nokia-coconut   # Nokia 800 Tough
sudo ./flash-edl.sh nokia-sparkler  # Nokia 8000 4G
```

3. On first boot, unlock the screen with the default passcode **`147147`**, connect over USB RNDIS SSH with `ssh user@172.16.42.1` (password `147147`; fallback listener on port `2222`), and use **Menu -> Power -> Reboot to loader** to reach the `lk2nd` Fastboot / EDL menu.

See [MANUAL.md](./MANUAL.md) for manual `bkerler/edl`, Fastboot, and microSD installation methods, device button combinations, and complete keypad controls, and [bootloader/lk2nd/README.md](./bootloader/lk2nd/README.md) for source `lk2nd` details.

---

## Building and customizing from source

A clean clone builds a complete flashable image autonomously inside rootless Docker:

```bash
./scripts/check-rebuild.sh [target]    # offline preflight checks (all targets by default)
./rebuild-image.sh nokia-argon         # bootstraps rootfs/ and writes images/bananarchy-<target>.img
./rebuild-image.sh nokia-beatles --mkinitfs
./rebuild-image.sh nokia-coconut --mkinitfs
./rebuild-image.sh nokia-sparkler --mkinitfs
./prepare-release.sh <target>          # validates and packages release .zip archives
```

All cross-compiled outputs live under `prebuilt/` (synced automatically into `overlay/rootfs/` via `scripts/sync-prebuilt-overlay.sh`), and `scripts/rootfs-packages.txt` defines the `armv7` package set. Optional helper scripts let you rebuild individual layers or customize `rootfs/`:

- **Artwork, X11, plugins, and input**: `./scripts/generate-artwork.py`, `./scripts/build-xlibre.sh`, `./scripts/build-sxmo-x11.sh`, `./scripts/build-dwm-plugins.sh`, `./scripts/build-dmenu.sh`, `./scripts/build-games.sh`, `./scripts/build-fcitx5-t9.sh`, `./scripts/build-i18n.sh`, `./scripts/build-bantam.sh`
- **Kernel, modules, daemons, crypto, and lk2nd**: `./scripts/build-kernel-audio.sh`, `./scripts/build-bananarchy-daemons.sh`, `./scripts/build-liblapse.sh`, `./scripts/build-lk2nd-beatles.sh`, `./scripts/build-lk2nd-coconut.sh`, `./scripts/build-lk2nd-sparkler.sh`
- **Interactive rootfs container shell**: `./chroot-shell.sh` (`pkg-add`, `pkg-del`, `pkg-search`)

---

## Repository structure

```text
bananarchy/
├── README.md                  # Project overview, supported devices, and build workflow
├── CHANGELOG.md               # Public release history and verified archive SHA-256 checksums
├── MANIFESTO.md               # The Bananarchy Manifesto
├── MANUAL.md                  # Flashing, keypad, plugin, T9, camera, and modem manual
├── SDK.md                     # NeoUI and NeoNet SDK reference for C, C++, and Yabasic
├── flash-edl.sh / .py         # Automated Qualcomm Sahara/Firehose USB EDL flasher
├── rebuild-image.sh           # Builds boot.img and partitioned MBR system images
├── prepare-release.sh         # Validates and packs per-device release .zip archives
├── chroot-shell.sh            # Rootless Docker armv7 rootfs customization shell
├── artwork/                   # Master emblem, icons, wallpapers, and boot splashes
├── bootloader/                # lk2nd secondary bootloader, source port patches, and Firehose loaders
├── devices/                   # Device definitions, DTBs, and MIPI-DBI panel init sequences
├── patches/                   # Kernel, EDL, Sxmo, Xlibre, and fcitx5-t9 patch sets
├── po/                        # 9-language gettext translation template and catalogs
├── src/                       # NeoUI SDK, patched dwm/dmenu/st, 36 DWM plugins, liblapse, daemons, games, and kernel drivers
├── overlay/rootfs/            # System overlay applied over the target rootfs
├── prebuilt/                  # Pre-compiled armv7 binaries and kernel modules (single source of truth)
├── vendor/edl/                # Vendored EDL client library (MIT)
└── scripts/                   # Cross-compilation, bootstrap, verification, version, and overlay scripts
```

---

## Credits

All Bananarchy-specific components were initially created by Luxferre and released into the public domain with no warranties.

Alpine Linux, postmarketOS/Nura, and other third-party components are guided by their respective licensing terms.
