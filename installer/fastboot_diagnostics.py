"""Read-only stock Fastboot verification. No erase, reboot, boot or unlock calls."""
import hashlib
from pathlib import Path
import re
import subprocess
import sys

def inspect_fastboot(root, report, run=subprocess.run):
    if not report or report.get("model")!="leo" or not report.get("gpt") or not report.get("adb_serial_sha256"):
        raise ValueError("Run the LEO ADB diagnosis first")
    tool=Path(root)/"platform-tools"/("fastboot.exe" if sys.platform=="win32" else "fastboot")
    if not tool.is_file():
        raise ValueError("Bundled Fastboot missing")
    def call(args):
        p=run([str(tool),*args],stdout=subprocess.PIPE,stderr=subprocess.PIPE,
              timeout=15,creationflags=getattr(subprocess,"CREATE_NO_WINDOW",0))
        return p.returncode,(p.stdout+p.stderr).decode("utf-8","replace")
    rc,output=call(["devices"])
    devices=[line.split() for line in output.splitlines() if len(line.split())==2 and line.split()[1]=="fastboot"]
    if rc or len(devices)!=1:
        raise ValueError("Connect exactly one phone in stock Fastboot")
    serial=devices[0][0]
    if hashlib.sha256(serial.encode()).hexdigest()!=report["adb_serial_sha256"]:
        raise ValueError("Fastboot serial does not match the prior ADB device; cannot confirm")
    rc,product=call(["-s",serial,"getvar","product"])
    match=re.search(r"(?im)^(?:\(bootloader\)\s*)?product:\s*(\S+)\s*$",product)
    if rc or not match or match.group(1).lower() not in ("leo","nokia-leo","nokia_leo"):
        raise ValueError("Stock Fastboot did not identify Nokia LEO")
    rc,state=call(["-s",serial,"getvar","unlocked"])
    m=re.search(r"(?im)^(?:\(bootloader\)\s*)?unlocked:\s*(yes|no|true|false)\s*$",state)
    if rc or not m:
        rc,state=call(["-s",serial,"oem","device-info"])
        m=re.search(r"(?im)^(?:\(bootloader\)\s*)?Device unlocked:\s*(yes|no|true|false)\s*$",state)
    if rc or not m:
        raise ValueError("Stock Fastboot did not report its unlock state")
    unlocked=m.group(1).lower() in ("yes","true")
    return {**report,"bootloader":"unlocked_reported" if unlocked else "locked",
            "fastboot_confirmed":True}
