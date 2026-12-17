"""Read-only KaiOS live eMMC backup. Never a flash authorization or restore tool."""
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import zlib

from adb_diagnostics import GPT_BYTES, diagnose, gpt_identity, devinfo_flags

SECTOR = 512
CRITICAL = ("aboot", "abootbak", "boot", "recovery", "devinfo")
CHUNK = 1024 * 1024

def validate_image(path, expected_bytes, expected_gpt):
    """Validate both GPT copies, partition bounds and the captured disk identity."""
    if path.stat().st_size != expected_bytes:
        raise ValueError("Incomplete eMMC image: incorrect byte count")
    with path.open("rb") as f:
        raw = f.read(GPT_BYTES)
        identity = gpt_identity(raw)
        if identity != expected_gpt:
            raise ValueError("ADB backup GPT differs from the diagnostic")
        primary = raw[SECTOR:2*SECTOR]
        last = expected_bytes // SECTOR - 1
        cur, alt, first, end = struct.unpack_from("<QQQQ", primary, 24)
        entries_lba, count, width, crc = struct.unpack_from("<QIII", primary, 72)
        if cur != 1 or alt != last or not 2 <= first <= end < last:
            raise ValueError("Primary GPT geometry differs from eMMC")
        table = raw[entries_lba*SECTOR:entries_lba*SECTOR+count*width]
        if entries_lba*SECTOR+len(table) > first*SECTOR:
            raise ValueError("Primary GPT overlaps usable space")
        f.seek(last*SECTOR)
        secondary = f.read(SECTOR)
        if secondary[:8] != b"EFI PART":
            raise ValueError("Backup GPT signature missing")
        size, hcrc = struct.unpack_from("<II", secondary, 12)
        if not 92 <= size <= SECTOR:
            raise ValueError("Invalid backup GPT header")
        header = bytearray(secondary[:size])
        header[16:20] = b"\x00"*4
        if zlib.crc32(header) & 0xffffffff != hcrc:
            raise ValueError("Backup GPT header CRC mismatch")
        if struct.unpack_from("<QQQQ",secondary,24) != (last,1,first,end) or secondary[56:72] != primary[56:72]:
            raise ValueError("GPT copies disagree on disk geometry or GUID")
        slba, scount, swidth, scrc = struct.unpack_from("<QIII",secondary,72)
        if (scount,swidth,scrc) != (count,width,crc) or slba <= end or slba*SECTOR+count*width > last*SECTOR:
            raise ValueError("Invalid backup GPT partition array")
        f.seek(slba*SECTOR)
        if f.read(count*width) != table:
            raise ValueError("Primary and backup GPT partition arrays differ")
        partitions = {}
        ranges = []
        for i in range(count):
            entry = table[i*width:(i+1)*width]
            if not any(entry[:16]):
                continue
            a,b = struct.unpack_from("<QQ",entry,32)
            name = entry[56:128].decode("utf-16-le").split("\x00",1)[0]
            if not name or name in partitions or not first <= a <= b <= end:
                raise ValueError("Invalid or duplicate GPT partition")
            ranges.append((a,b))
            partitions[name] = {"first_lba":a,"last_lba":b,"bytes":(b-a+1)*SECTOR}
        ranges.sort()
        if any(ranges[i][1] >= ranges[i+1][0] for i in range(len(ranges)-1)):
            raise ValueError("Overlapping GPT partitions")
        if not set(CRITICAL+("system","userdata")).issubset(partitions):
            raise ValueError("Expected Nokia LEO partitions missing")
    return identity,partitions

def digest_file(path):
    h=hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda:f.read(CHUNK),b""):
            h.update(block)
    return h.hexdigest()

def extract_critical(image, folder, parts):
    result={}
    with image.open("rb") as src:
        for name in CRITICAL:
            p=parts[name]
            if not 0 < p["bytes"] <= 128*1024*1024:
                raise ValueError("Unexpected critical partition size: "+name)
            out=folder/(name+"-original.img")
            src.seek(p["first_lba"]*SECTOR)
            remaining=p["bytes"]
            with out.open("xb") as dst:
                while remaining:
                    data=src.read(min(CHUNK,remaining))
                    if not data:
                        raise ValueError("Truncated critical partition: "+name)
                    dst.write(data)
                    remaining-=len(data)
            result[name]={"file":out.name,"bytes":p["bytes"],"sha256":digest_file(out)}
    return result

def backup_adb(adb, folder, prior, log=lambda s:None, run=subprocess.run):
    """Capture the live user area with ADB pull; fall back to validated raw exec-out."""
    folder=Path(folder)
    now=diagnose(adb,run=run)
    if not now.get("root") or now.get("model")!="leo" or not now.get("gpt"):
        raise RuntimeError("ADB backup requires recognized LEO, root and a valid GPT")
    if now["gpt"] != prior.get("gpt"):
        raise RuntimeError("ADB device changed since diagnosis")
    if now.get("logical_sector_size")!=SECTOR:
        raise RuntimeError("Unsupported or unknown eMMC sector size")
    total=now.get("emmc_sectors_512",0)*SECTOR
    if not 512*1024**2 <= total <= 16*1024**3:
        raise RuntimeError("Unexpected eMMC capacity")
    if shutil.disk_usage(folder).free < total+256*1024**2:
        raise RuntimeError("Insufficient free disk space for eMMC backup")
    flags=getattr(subprocess,"CREATE_NO_WINDOW",0)
    proc=run([str(adb),"devices"],stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=15,creationflags=flags)
    devices=[x.split() for x in proc.stdout.decode("utf-8","replace").splitlines() if "\t" in x]
    if proc.returncode or len(devices)!=1 or len(devices[0])<2 or devices[0][1]!="device":
        raise RuntimeError("Exactly one authorized ADB device is required")
    prefix=[str(adb),"-s",devices[0][0]]
    partial=folder/"emmc-userarea.img.partial"
    image=folder/"emmc-userarea.img"
    log(f"Read-only live ADB backup: {total:,} bytes. Keep phone connected and idle.")
    proc=run(prefix+["pull","/dev/block/mmcblk0",str(partial)],stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=3600,creationflags=flags)
    if proc.returncode or not partial.is_file() or partial.stat().st_size!=total:
        # Old sync implementations may not pull a block device. Only try
        # binary exec-out if its exact GPT matches the read-only diagnosis.
        probe=run(prefix+["exec-out","dd if=/dev/block/mmcblk0 bs=512 count=34 2>/dev/null"],stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=30,creationflags=flags)
        if probe.returncode or gpt_identity(probe.stdout)!=now["gpt"]:
            raise RuntimeError("ADB pull incomplete and raw ADB transport not validated; keep partial file")
        if partial.exists():
            partial.rename(folder/"adb-pull-incomplete.partial")
        if shutil.disk_usage(folder).free < total+256*1024**2:
            raise RuntimeError("Insufficient space for fallback while keeping partial file")
        log("ADB pull incomplete; using verified binary exec-out transport.")
        with partial.open("xb") as dst:
            proc=run(prefix+["exec-out","dd if=/dev/block/mmcblk0 bs=1048576 2>/dev/null"],stdout=dst,stderr=subprocess.PIPE,timeout=3600,creationflags=flags)
        if proc.returncode:
            raise RuntimeError("ADB binary transfer failed")
    identity,parts=validate_image(partial,total,now["gpt"])
    log("Both GPT copies validated; hashing eMMC and extracting original boot partitions.")
    digest=digest_file(partial)
    critical=extract_critical(partial,folder,parts)
    flags=devinfo_flags((folder/"devinfo-original.img").read_bytes())
    if now.get("devinfo") and flags!=now["devinfo"]:
        raise ValueError("devinfo changed during backup")
    # A live filesystem can change during capture. Do not use this manifest
    # with --require-backup; that remains reserved for the EDL backup.
    meta={"target":"nokia-leo","scope":"live-adb-emmc-user-area","bytes":total,
          "sha256":digest,"disk_guid":identity["disk_guid"],"gpt":identity,
          "partitions":parts,"critical":critical,"devinfo":flags,
          "live_userdata_consistency":"not guaranteed","flash_authorization":False,
          "excluded":["RPMB","hardware boot LUNs","microSD","external encryption keys"]}
    manifest=folder/"adb-backup-manifest.json.partial"
    manifest.write_text(json.dumps(meta,indent=2),encoding="utf-8")
    partial.rename(image)
    manifest.rename(folder/"adb-backup-manifest.json")
    log("ADB backup saved: "+str(folder)+". Keep it private. Live userdata may be inconsistent.")
    return folder
