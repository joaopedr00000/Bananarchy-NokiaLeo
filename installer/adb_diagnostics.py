"""Read-only ADB diagnostics for Nokia LEO. No reboot, unlock, or flash commands."""
import hashlib
import tempfile
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import zlib

GPT_BYTES = 34 * 512
PROPS = ("ro.product.model", "ro.product.device", "ro.product.name",
         "ro.product.board", "ro.board.platform", "ro.hardware",
         "ro.build.display.id", "ro.bootloader", "ro.boot.hardware",
         "ro.boot.flash.locked", "ro.boot.vbmeta.device_state",
         "ro.boot.verifiedbootstate", "ro.boot.veritymode",
         "ro.boot.secureboot", "ro.boot.hardware.sku", "ro.product.model.id", "ro.secure")
LOCK_KEYS = ("androidboot.flash.locked", "androidboot.vbmeta.device_state",
             "androidboot.verifiedbootstate", "androidboot.secureboot")
READ_GPT = "dd if=/dev/block/mmcblk0 bs=512 count=34 2>/dev/null"

def gpt_identity(raw):
    if len(raw) != GPT_BYTES or raw[510:512] != b"\x55\xaa" or raw[512:520] != b"EFI PART":
        raise ValueError("Invalid or incomplete GPT read")
    size, crc = struct.unpack_from("<II", raw, 524)
    if not 92 <= size <= 512:
        raise ValueError("Invalid GPT header size")
    header = bytearray(raw[512:512+size])
    header[16:20] = b"\x00" * 4
    if zlib.crc32(header) & 0xffffffff != crc:
        raise ValueError("GPT header checksum mismatch")
    entries_lba, count, entry_size, entries_crc = struct.unpack_from("<QIII", raw, 584)
    start = entries_lba * 512
    length = count * entry_size
    if entries_lba < 2 or count < 1 or entry_size < 128 or start + length > len(raw):
        raise ValueError("GPT partition array outside captured sectors")
    if zlib.crc32(raw[start:start+length]) & 0xffffffff != entries_crc:
        raise ValueError("GPT partition array checksum mismatch")
    guid = raw[568:584]
    if not any(guid):
        raise ValueError("Missing disk GUID")
    return {"disk_guid": guid.hex(), "gpt_sha256": hashlib.sha256(raw).hexdigest()}

def classify(props, cmdline):
    fields = " ".join(props.get(k,"") for k in
                      ("ro.product.model","ro.product.device","ro.product.name",
                       "ro.product.board","ro.boot.hardware.sku","ro.product.model.id"))
    us = bool(re.search(r"\bTA[-_ ]?1324\b", fields, re.I))
    leo = bool(re.search(r"\b(?:nokia[-_ ]?)?leo\b|\b6300\s*4g\b", fields, re.I))
    other = bool(re.search(r"\bsparkler\b|\b8000\s*4g\b|\bbeatles\b|\bcoconut\b|\bargon\b", fields,re.I))
    model = "unsupported" if us or other else "leo" if leo else "unknown"
    locked = {props.get("ro.boot.flash.locked",""),cmdline.get("androidboot.flash.locked","")}
    vbmeta = {props.get("ro.boot.vbmeta.device_state","").lower(),cmdline.get("androidboot.vbmeta.device_state","").lower()}
    if "1" in locked or "locked" in vbmeta:
        lock = "locked"
    elif "0" in locked or "unlocked" in vbmeta:
        lock = "unlocked_reported"
    else:
        lock = "unknown"
    return model, lock

def devinfo_flags(raw):
    # Qualcomm LK reference layout observed on LEO. Not fuse-state proof.
    if len(raw) < 16 or raw[:13] != b"ANDROID-BOOT!":
        raise ValueError("Unrecognized devinfo layout")
    # Use the byte offsets used by upstream Bananarchy, not aligned words.
    unlocked, tampered = raw[13], raw[14]
    if unlocked not in (0,1) or tampered not in (0,1):
        raise ValueError("Unrecognized devinfo flags")
    return {"is_unlocked":unlocked,"is_tampered":tampered,
            "sha256":hashlib.sha256(raw).hexdigest()}

def locate_adb(root):
    path = Path(root)/"platform-tools"/("adb.exe" if sys.platform=="win32" else "adb")
    if path.is_file():
        return str(path)
    if sys.platform != "win32":
        path = shutil.which("adb")
        if path:
            return path
    raise RuntimeError("Bundled ADB not found")

def diagnose(adb, run=subprocess.run):
    def call(*args, timeout=15):
        proc = run([str(adb),*args], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                   timeout=timeout, creationflags=getattr(subprocess,"CREATE_NO_WINDOW",0))
        if proc.returncode:
            raise RuntimeError("ADB command failed; check USB/debug authorization")
        return proc.stdout
    output = call("devices").decode("utf-8","replace")
    devices = [line.split() for line in output.splitlines() if "\t" in line]
    if len(devices)!=1 or len(devices[0])<2 or devices[0][1]!="device":
        raise RuntimeError("Connect exactly one authorized ADB phone, booted in KaiOS")
    serial = devices[0][0]
    def shell(command):
        return call("-s",serial,"shell",command).decode("utf-8","replace").strip()
    props = {k: shell("getprop "+k)[:200] for k in PROPS}
    cmdline = {}
    for token in shell("cat /proc/cmdline").split():
        key, _, value = token.partition("=")
        if key in LOCK_KEYS:
            cmdline[key] = value[:100]
    model, lock = classify(props,cmdline)
    report = {"model":model,"bootloader":lock,"properties":props,
              "adb_serial_sha256":hashlib.sha256(serial.encode()).hexdigest(),
              "boot_flags":cmdline,"root":False,"gpt":None}
    if model != "leo":
        return report
    identity = shell("id")
    direct = bool(re.search(r"\buid=0\b",identity))
    root = direct or bool(re.search(r"\buid=0\b",shell("su -c id")))
    report["root"] = root
    if root:
        command = READ_GPT if direct else "su -c '"+READ_GPT+"'"
        errors = []
        try:
            raw = call("-s",serial,"exec-out",command,timeout=30)
            report["gpt"] = gpt_identity(raw)
        except (RuntimeError, ValueError, subprocess.TimeoutExpired) as exc:
            errors.append("exec-out: "+str(exc))
        if report["gpt"] is None:
            # Legacy KaiOS adbd may lack exec-out or alter binary data through
            # its shell transport. Encode on-device before crossing ADB.
            for encoder in ("base64", "od -An -v -tx1"):
                try:
                    encoded = shell(command+" | "+encoder)
                    if encoder == "base64":
                        import base64
                        raw = base64.b64decode("".join(encoded.split()),validate=True)
                    else:
                        raw = bytes.fromhex(encoded)
                    report["gpt"] = gpt_identity(raw)
                    break
                except (RuntimeError, ValueError, subprocess.TimeoutExpired) as exc:
                    errors.append(encoder+": "+str(exc))
        if report["gpt"] is None:
            report["gpt_error"] = "; ".join(errors)[:800]
        try:
            report["selinux"] = shell("getenforce")[:40]
            report["logical_sector_size"] = int(shell("cat /sys/block/mmcblk0/queue/logical_block_size"))
            report["emmc_sectors_512"] = int(shell("cat /sys/block/mmcblk0/size"))
        except (RuntimeError, ValueError, subprocess.TimeoutExpired):
            report["geometry_error"] = "Could not read device geometry"
        try:
            listing = shell("ls -l /dev/block/bootdevice/by-name/devinfo")
            if not re.search(r"->\s+/dev/block/mmcblk0p34\s*$",listing):
                raise ValueError("Unexpected devinfo partition mapping")
            with tempfile.TemporaryDirectory(prefix="leo-devinfo-") as td:
                local = Path(td)/"devinfo.img"
                call("-s",serial,"pull","/dev/block/mmcblk0p34",str(local),timeout=60)
                if local.stat().st_size != 1048576:
                    raise ValueError("Unexpected devinfo size")
                report["devinfo"] = devinfo_flags(local.read_bytes())
            if report["devinfo"]["is_unlocked"] == 0:
                report["bootloader"] = "locked_devinfo"
            # A nonzero devinfo flag alone must never authorize flash.
        except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as exc:
            report["devinfo_error"] = str(exc)[:200]
    return report

def ready_for_flash(report, allow_unconfirmed_bootloader=False):
    return bool(report and report.get("model")=="leo" and report.get("root")
                and report.get("gpt") and (report.get("bootloader")=="unlocked_reported"
                     or allow_unconfirmed_bootloader is True))

def verify_backup_identity(report, backup, require_unlocked=True):
    if not report or report.get("model")!="leo" or not report.get("root") or not report.get("gpt"):
        raise ValueError("ADB model, root or GPT not confirmed")
    if require_unlocked and not ready_for_flash(report):
        raise ValueError("Unlock status not confirmed; flash blocked")
    backup = Path(backup)
    with (backup/"emmc-userarea.img").open("rb") as f:
        actual = gpt_identity(f.read(GPT_BYTES))
    meta = json.loads((backup/"backup-manifest.json").read_text(encoding="utf-8"))
    if actual != report["gpt"] or meta.get("disk_guid") != actual["disk_guid"]:
        raise ValueError("ADB and EDL backup GPT differ; flash blocked")
    return True


def reboot_to_edl(adb, prior=None, run=subprocess.run):
    """Explicitly reboot one authorized LEO into EDL; never write partitions."""
    def call(*args):
        proc = run([str(adb), *args], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                   timeout=20, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        if proc.returncode:
            detail = proc.stderr.decode("utf-8", "replace").strip()[:300]
            raise RuntimeError("ADB command failed: " + (detail or "check USB/debug authorization"))
        return proc.stdout.decode("utf-8", "replace").strip()
    devices = [line.split() for line in call("devices").splitlines() if "\t" in line]
    if len(devices) != 1 or len(devices[0]) < 2 or devices[0][1] != "device":
        raise RuntimeError("Connect exactly one authorized phone booted in KaiOS.")
    serial = devices[0][0]
    keys = ("ro.product.model", "ro.product.device", "ro.product.name",
            "ro.product.board", "ro.boot.hardware.sku", "ro.product.model.id")
    props = {key: call("-s", serial, "shell", "getprop " + key) for key in keys}
    model, _ = classify(props, {})
    if model != "leo":
        raise RuntimeError("ADB did not identify a supported international Nokia LEO.")
    serial_hash = hashlib.sha256(serial.encode()).hexdigest()
    if prior and prior.get("adb_serial_sha256") != serial_hash:
        raise RuntimeError("ADB device differs from the prior diagnosis; run ADB diagnosis again.")
    call("-s", serial, "reboot", "edl")
    return serial_hash
