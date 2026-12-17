# Nokia LEO Installer

Experimental desktop installer for Nokia 6300 4G (LEO) only.

## Windows 10/11 x64 — portable, offline

Extract the entire Windows ZIP to a local NTFS directory, then open `Bananarchy-LEO.exe`. Keep all companion folders next to the EXE. Python, Tkinter, PyUSB, libusb, ADB Platform-Tools 35.0.2, the EDL console helper and the Zadig driver installation tool are included; no separate downloads are needed for backup. The full offline flash edition additionally includes the generated Bananarchy images and SHA256SUMS. The installer-only update does not contain the OS image. Extract it over the previous complete Bananarchy-LEO folder while the program is closed; preserve images/, SHA256SUMS and BUILD-COMMIT.txt. Do not delete the original backup. The update is not a stand-alone flash bundle.

1. Boot KaiOS normally and enable ADB/DevTools. Connect only the Nokia, approve the ADB prompt if shown, then select **ADB diagnosis**. It reads an allowlist of model/build properties, root identity, reported bootloader flags, read-only devinfo flags, eMMC geometry and the complete primary GPT bytes (legacy ADB encoded fallback supported). It does not remount, reboot, unlock, or write phone storage. The report is saved locally in the selected backup folder. No IMEI or ADB serial is deliberately included.
2. If diagnostics report unknown or locked bootloader, unknown/unsupported model, or missing root/GPT, standard flash remains disabled; Expert mode can override only the bootloader status, not model/root/GPT or backup checks. Root alone is not proof of unlocking. A recognized zero devinfo unlock flag is conservatively reported as locked_devinfo. A nonzero flag alone cannot authorize flash, and devinfo does not establish the Secure Boot fuse state. The app does not attempt to circumvent the lock.
3. Select **Backup KaiOS via ADB (read-only)** while KaiOS is running. Keep the phone idle and charged. The app pulls the entire eMMC user area, validates both GPT copies, hashes the raw image, and extracts original aboot, abootbak, boot, recovery and devinfo images. The raw image is a live capture; userdata consistency is NOT guaranteed. Its separate adb-backup-manifest.json cannot authorize a flash. Keep individual personal file copies. After this additional backup, manually enter Qualcomm EDL mode on the same phone.
4. If EDL detection fails, choose **Install included USB driver (WinUSB)**. In Zadig select the USB ID **05C6:9008** only, choose WinUSB and confirm. Windows may require administrator approval. Do not replace unrelated USB drivers or disable driver signature checks.
5. Detect EDL; the USB ID is generic, so physically confirm the model.
6. Select a backup destination with sufficient free disk space and choose **Backup OS + data**. It works before any Linux image exists.
7. If the device reports locked, the separate experimental **Prepare unlock (EDL)** step requires a verified full EDL backup and reads back every modified byte of devinfo/config. This only prepares the upstream eMMC flags and does not establish an RPMB unlock. It does not flash Linux. After preparation, use **Check stock Fastboot** only if the handset can enter stock Fastboot without erasing partitions. The stock Fastboot product and device identity must match the prior ADB diagnosis and explicitly report unlocked. If Fastboot is unavailable or reports locked, the normal flash path stays blocked. Never erase boot or recovery to force Fastboot. No automatic fastboot unlock is performed.
8. For experimental flash, verify the images, reconnect the same already-unlocked device, and explicitly confirm. The app checks the ADB GPT hash against the EDL backup, then verifies the full backup manifest, size, SHA-256 and connected GPT before writing. GPT matching is a consistency check, not guaranteed unique hardware identity. Userdata is overwritten.

## Linux

Install python3, python3-tk, python3-usb, python3-serial and libusb-1.0-0 using your distribution's package manager, and configure local access to USB VID 05c6 PID 9008. Run `python3 installer/leo_installer.py` from the repository or package.

## Full stock system and data backup

The app reads the whole eMMC user area, from LBA 0 through the backup GPT header, into `emmc-userarea.img`, plus `backup-manifest.json` (partition layout, size, disk GUID and SHA-256). It does not write eMMC during backup. Incomplete reads are retained with a .partial suffix and are not accepted for flash authorization. The image includes the original system and userdata as raw bytes, not a decrypted or independently tested file export. Keep it private and maintain separate copies of important files.

Separate hardware boot LUNs, RPMB, removable microSD, and any encryption keys stored elsewhere are not included. Restoring either backup has not yet been implemented/tested; having a backup is not a guarantee of unbricking. Do not flash without a known recovery path. Use an already unlocked bootloader; no automatic OEM unlocking or stock system wipe is performed. EDL and real handset operation have not been tested on physical Windows hardware.

## Provenance

Zadig 2.9 and its corresponding libwdi v1.5.1 source are included in the Windows package. The build verifies the pinned binary hash and its Authenticode signature. The ADB tools archive is pinned by SHA-256 against the Microsoft WinGet manifest, with its notices retained. Review upstream SDK redistribution terms before publishing a public release. Windows may require a compatible ADB interface driver in addition to the EDL driver; the app does not silently replace drivers. Windows app binaries are not independently code-signed by this project.

## Direct EDL expert installation

Select the LEO confirmation and Expert mode, then verify the existing image bundle. The Flash status line lists missing requirements. Full backup and ADB/Fastboot are optional in this mode; a prior ADB GPT hash, if available, must match. The helper checks the full primary GPT CRC, recorded 39-partition layout and 7553024-sector geometry before any write. It saves critical partitions automatically and independently reads the original boot twice. Without a full backup, userdata is not recoverable. The hardware boot and restore path are untested. EDL acceptance does not establish an unlocked bootloader. The standard installation and separate unlock preparation retain their full backup requirements.
