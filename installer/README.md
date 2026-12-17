# Nokia LEO Installer (experimental)

This is a Tkinter desktop application for Linux, exclusively for Nokia 6300 4G (LEO). It does not prove the identity of a phone: Qualcomm USB ID 05c6:9008 is shared by many handsets. Confirm the exact model and use only one connected EDL device.

## Start on Ubuntu/Debian

Extract the flash bundle (do not run inside the ZIP). Install the host dependencies:

```sh
sudo apt-get update
sudo apt-get install python3 python3-tk python3-usb python3-serial libusb-1.0-0
```

Use an appropriate local USB access rule (root-owned, restricted to your active local session), rather than running an entire GUI as root. For example create /etc/udev/rules.d/70-bananarchy-edl.rules containing:

```
SUBSYSTEM=="usb", ATTR{idVendor}=="05c6", ATTR{idProduct}=="9008", TAG+="uaccess"
```

Reload rules with `sudo udevadm control --reload-rules`, then reconnect the phone. If the USB device is still inaccessible, inspect the permissions and kernel driver binding; do not disable unrelated system services globally. Start the app:

```sh
python3 installer/leo_installer.py
```

Select the extracted flash bundle directory if the installer is distributed separately. Verify the SHA-256 manifest, confirm your model and personal-file backup, connect in EDL, back up stock partitions, reconnect the same handset, and explicitly confirm the experimental flash. The app keeps the first stock backup separate from any later flash-time backups. It never automatically modifies OEM unlock flags or wipes the stock system superblock. Userdata WILL be overwritten. It uses the original EDL protocol implementation, checks boot/recovery write verification and rejects oversized partitions before writes. A bootloader already unlocked for unsigned images is required; the GUI cannot confirm that state automatically.

This is NOT a complete device recovery backup. Retain the original firmware and private copies of calibration/stock partitions. Do not upload modem or personal backups publicly. Do not flash an unverified build unless you have a tested recovery path and accept the risk of bricking.

Windows native EDL driver support, GUI/USB interaction and real Nokia hardware have not yet been validated. No Windows executable is claimed.
