#!/usr/bin/env python3
"""Nokia LEO experimental flash assistant. Linux first; no automatic unlock."""
import hashlib
import json
import os
from pathlib import Path
import queue
import subprocess
import sys
import threading
import time
import tkinter as tk
from tkinter import ttk, filedialog, messagebox
from adb_diagnostics import diagnose, locate_adb, ready_for_flash, verify_backup_identity, reboot_to_edl
from adb_backup import backup_adb
from progress import decode_progress, format_progress
from fastboot_diagnostics import inspect_fastboot
from lk2nd_tools import Lk2nd

FILES = (
    "images/bananarchy-nokia-leo.img",
    "images/boot-bananarchy-nokia-leo.img",
    "bootloader/lk2nd-msm8909.img",
    "bootloader/loaders/8k.mbn",
)
ROOT = Path(sys.executable).resolve().parent if getattr(sys, "frozen", False) else Path(__file__).resolve().parents[1]

def edl_devices():
    import usb.core
    kwargs = {}
    ports = []
    if sys.platform == "win32":
        from serial.tools import list_ports
        ports = [p for p in list_ports.comports() if p.vid == 0x05c6 and p.pid == 0x9008]
        import libusb_package
        backend = libusb_package.get_libusb1_backend()
        if backend is None:
            if ports: return ports
            raise RuntimeError("Bundled libusb backend unavailable")
        kwargs["backend"] = backend
    try:
        devices = list(usb.core.find(find_all=True, idVendor=0x05c6, idProduct=0x9008, **kwargs))
    except (usb.core.USBError, NotImplementedError):
        if ports: return ports
        raise
    if len(devices)>1: return devices
    return ports or devices

def verify_bundle(root, progress=None):
    root = Path(root).resolve()
    expected = {}
    for line in (root / "SHA256SUMS").read_text(encoding="utf-8").splitlines():
        parts = line.split(maxsplit=1)
        if len(parts) != 2:
            raise ValueError("Invalid SHA256SUMS")
        digest, name = parts
        name = name.lstrip("*")
        if name in expected or name not in FILES or len(digest) != 64 or any(c not in "0123456789abcdef" for c in digest.lower()):
            raise ValueError("Unexpected checksum entry: " + name)
        expected[name] = digest.lower()
    if set(expected) != set(FILES):
        raise ValueError("Incomplete image manifest")
    total=0
    for name in FILES:
        path=root/name
        if not path.is_file():
            raise ValueError("Missing file: " + name)
        total+=path.stat().st_size
    done=0
    last=-1
    for name in FILES:
        path = root / name
        if not path.is_file() or path.is_symlink() or not path.resolve().is_relative_to(root):
            raise ValueError("Missing or unsafe file: " + name)
        h = hashlib.sha256()
        with path.open("rb") as f:
            for block in iter(lambda: f.read(1024 * 1024), b""):
                h.update(block)
                done+=len(block)
                percent=int(done*100/total) if total else 0
                if progress and total and percent!=last:
                    progress(done,total)
                    last=percent
        if h.hexdigest() != expected[name]:
            raise ValueError("Checksum mismatch: " + name)
    if not (root / "flash-edl.py").is_file() or not (root / "vendor/edl/Library/usb.py").is_file():
        raise ValueError("Incomplete flash tool")
    return expected

class Installer:
    def __init__(self, window):
        self.window = window
        self.window.title("Bananarchy • Nokia LEO Installer")
        self.window.geometry("1000x880")
        self.window.minsize(900, 720)
        self.bundle = tk.StringVar(value=str(ROOT))
        self.destination = tk.StringVar(value=str(Path.home() / "LEO-backups"))
        self.confirm = tk.BooleanVar()
        self.allow_locked = tk.BooleanVar(value=False)
        self.events = queue.Queue()
        self.busy = False
        self.verified = None
        self.backup = None
        self.adb_report = None
        self.bundle.trace_add("write", self.invalidate)
        self.destination.trace_add("write", self.invalidate)
        frame = ttk.Frame(window, padding=18)
        frame.pack(fill="both", expand=True)
        ttk.Label(frame, text="Bananarchy for Nokia 6300 4G", font=("TkDefaultFont", 20, "bold")).pack(anchor="w")
        ttk.Label(frame, text="EXPERIMENTAL  •  LEO only  •  Hardware boot not verified").pack(anchor="w", pady=(4, 12))
        self.inputs=[]
        for label, variable in (("Extracted flash bundle", self.bundle), ("Backup location", self.destination)):
            ttk.Label(frame, text=label).pack(anchor="w")
            row = ttk.Frame(frame)
            row.pack(fill="x", pady=(2, 8))
            entry=ttk.Entry(row, textvariable=variable)
            entry.pack(side="left", fill="x", expand=True)
            self.inputs.append(entry)
            ttk.Button(row, text="Browse…", command=lambda v=variable: self.choose(v)).pack(side="left", padx=(6,0))
        ttk.Label(frame, text="1. Diagnose KaiOS via ADB before rebooting.  2. Verify images.\n3. Back up live KaiOS over ADB (recommended).  4. EDL backup before any flash.\nKeep personal file copies separately; backup excludes RPMB and separate boot LUNs.", wraplength=710).pack(anchor="w", pady=8)
        self.confirm_box=ttk.Checkbutton(frame, text="I physically confirmed Nokia 6300 4G (LEO) and understand that\nflashing may make the phone unbootable.", variable=self.confirm, command=self.refresh)
        self.confirm_box.pack(anchor="w", pady=(0,8))
        self.inputs.append(self.confirm_box)
        self.override_box=ttk.Checkbutton(frame, text="Expert mode: direct EDL flash (full backup optional; userdata will be lost)",
            variable=self.allow_locked, command=self.refresh)
        self.override_box.pack(anchor="w", pady=(0,6))
        self.inputs.append(self.override_box)
        row = ttk.Frame(frame)
        row.pack(fill="x", pady=8)
        self.adb_btn = ttk.Button(row, text="1  ADB diagnosis", command=self.adb_check)
        self.check_btn = ttk.Button(row, text="2  Verify bundle", command=self.check)
        self.reboot_edl_btn = ttk.Button(row, text="ADB → EDL", command=self.reboot_edl)
        self.detect_btn = ttk.Button(row, text="Detect EDL", command=self.detect)
        self.backup_btn = ttk.Button(row, text="3  Backup OS + data", command=self.start_backup)
        self.flash_btn = ttk.Button(row, text="4  Flash (experimental)", command=self.start_flash)
        for button in (self.adb_btn,self.check_btn,self.reboot_edl_btn,self.detect_btn,self.backup_btn,self.flash_btn):
            button.pack(side="left", padx=(0,6))
        backup_row = ttk.Frame(frame)
        backup_row.pack(fill="x", pady=4)
        self.adb_backup_btn = ttk.Button(backup_row, text="Backup KaiOS via ADB (read-only)", command=self.start_adb_backup)
        self.adb_backup_btn.pack(side="left", padx=(0,6))
        self.prepare_btn = ttk.Button(backup_row, text="Prepare unlock (EDL)", command=self.prepare_unlock)
        self.prepare_btn.pack(side="left", padx=(0,6))
        self.fastboot_btn = ttk.Button(backup_row, text="Check stock Fastboot", command=self.check_fastboot)
        self.fastboot_btn.pack(side="left")
        lkrow = ttk.LabelFrame(frame, text="lk2nd / Fastboot", padding=8)
        lkrow.pack(fill="x", pady=(5,4))
        self.lk_detect_btn = ttk.Button(lkrow, text="Detect Fastboot", command=self.lk_detect)
        self.lk_log_btn = ttk.Button(lkrow, text="Save lk2nd log", command=self.lk_log)
        self.lk_boot_btn = ttk.Button(lkrow, text="Boot Linux (RAM)", command=self.lk_boot)
        self.lk_flash_btn = ttk.Button(lkrow, text="Flash via Fastboot", command=self.lk_flash)
        for button in (self.lk_detect_btn,self.lk_log_btn,self.lk_boot_btn,self.lk_flash_btn):
            button.pack(side="left",padx=(0,6))
        self.lk_userdata = tk.BooleanVar(value=False)
        self.lk_userdata_box = ttk.Checkbutton(lkrow, text="Also flash userdata", variable=self.lk_userdata)
        self.lk_userdata_box.pack(side="left",padx=(4,0))
        self.inputs.append(self.lk_userdata_box)
        if sys.platform == "win32":
            self.driver_btn = ttk.Button(frame, text="Install included USB driver (WinUSB)", command=self.driver)
            self.driver_btn.pack(anchor="w", pady=4)
        self.status = ttk.Label(frame, text="Backup works independently of the flash images.")
        self.status.pack(anchor="w", pady=(2,6))
        self.flash_status = ttk.Label(frame, text="", wraplength=870)
        self.flash_status.pack(anchor="w", pady=(0,6))
        self.progress_phase = "Idle"
        self.progress_label = ttk.Label(frame, text="Idle", wraplength=870)
        self.progress_label.pack(anchor="w", pady=(3,2))
        self.progress_bar = ttk.Progressbar(frame, mode="determinate", maximum=100)
        self.progress_bar.pack(fill="x", pady=(0,8))
        self.progress_spinning = False
        self.log = tk.Text(frame, wrap="word", height=15, state="disabled", font=("TkFixedFont",10))
        scroll = ttk.Scrollbar(frame, orient="vertical", command=self.log.yview)
        self.log.configure(yscrollcommand=scroll.set)
        scroll.pack(side="right", fill="y")
        self.log.pack(fill="both", expand=True)
        window.protocol("WM_DELETE_WINDOW", self.close)
        self.refresh()
        window.after(80,self.poll)

    def choose(self, variable):
        if self.busy: return
        path = filedialog.askdirectory()
        if path: variable.set(path)

    def invalidate(self,*_):
        self.verified = None
        self.backup = None
        if hasattr(self,"flash_status"): self.refresh()

    def refresh(self):
        if not hasattr(self,"flash_btn"): return
        for item in self.inputs:
            item.configure(state="disabled" if self.busy else "normal")
        if hasattr(self,"driver_btn"):
            self.driver_btn.configure(state="disabled" if self.busy else "normal")
        for button in (self.adb_btn,self.check_btn,self.reboot_edl_btn,self.detect_btn,self.lk_detect_btn,self.lk_log_btn,self.lk_boot_btn,self.lk_flash_btn):
            button.configure(state="disabled" if self.busy else "normal")
        self.adb_backup_btn.configure(state="normal" if not self.busy and self.adb_report and self.adb_report.get("model")=="leo" and self.adb_report.get("root") and self.adb_report.get("gpt") else "disabled")
        preflight=bool(self.adb_report and self.adb_report.get("model")=="leo" and self.adb_report.get("root") and self.adb_report.get("gpt"))
        self.prepare_btn.configure(state="normal" if not self.busy and preflight and self.backup and self.confirm.get() and not ready_for_flash(self.adb_report) else "disabled")
        self.fastboot_btn.configure(state="normal" if not self.busy and preflight else "disabled")
        self.backup_btn.configure(state="normal" if not self.busy and self.confirm.get() and (ROOT/FILES[3]).is_file() else "disabled")
        blockers = self.flash_blockers()
        self.flash_btn.configure(state="disabled" if blockers else "normal")
        self.flash_status.configure(text="Flash: " + ("; ".join(blockers) if blockers else "ready to attempt EDL installation"))

    def flash_blockers(self):
        blockers=[]
        if self.busy: blockers.append("operation in progress")
        if not self.verified: blockers.append("Verify bundle")
        if not self.confirm.get(): blockers.append("confirm Nokia LEO")
        if self.allow_locked.get():
            if self.adb_report and self.adb_report.get("model")=="unsupported":
                blockers.append("unsupported phone detected")
        else:
            if not self.backup: blockers.append("full EDL backup")
            if not ready_for_flash(self.adb_report): blockers.append("ADB model/root/GPT/unlock verification")
        return blockers

    def append(self, text):
        self.log.configure(state="normal")
        self.log.insert("end",text.rstrip()+"\n")
        self.log.see("end")
        self.log.configure(state="disabled")

    def set_phase(self, phase):
        self.progress_phase=phase
        self.progress_label.configure(text=phase)
        if not self.progress_spinning:
            self.progress_bar.configure(mode="indeterminate",value=0)
            self.progress_bar.start(15)
            self.progress_spinning=True

    def set_progress(self, done, total):
        if self.progress_spinning:
            self.progress_bar.stop()
            self.progress_spinning=False
        self.progress_bar.configure(mode="determinate",value=100*done/total)
        self.progress_label.configure(text=self.progress_phase+"  •  "+format_progress(done,total))

    def run(self, action, task):
        if self.busy: return
        self.busy=True
        self.status.configure(text=action+"…")
        self.set_phase(action)
        self.refresh()
        def work():
            try:
                result=task()
                self.events.put(("done",action,result))
            except Exception as exc:
                self.events.put(("error",action,str(exc)))
        threading.Thread(target=work,daemon=True).start()

    def poll(self):
        while True:
            try: event=self.events.get_nowait()
            except queue.Empty: break
            if event[0]=="log":
                self.append(event[1])
                continue
            if event[0]=="stage":
                self.set_phase(event[1])
                continue
            if event[0]=="progress":
                self.set_progress(event[1],event[2])
                continue
            self.busy=False
            if self.progress_spinning:
                self.progress_bar.stop()
                self.progress_spinning=False
                self.progress_bar.configure(mode="determinate",value=0)
            _, action, value=event
            if event[0]=="error":
                self.status.configure(text=action+" failed.")
                self.progress_label.configure(text="Failed: "+self.progress_phase)
                self.append("ERROR: "+value)
                messagebox.showerror("Operation failed",value)
            else:
                if action in ("ADB diagnosis","Stock Fastboot verification"): self.adb_report=value
                if action=="Verify bundle": self.verified=value
                if action=="Stock backup": self.backup=value
                self.status.configure(text=action+" completed.")
                self.progress_bar.configure(mode="determinate",value=100)
                self.progress_label.configure(text=action+" completed")
                self.append(action+" completed.")
            self.refresh()
        self.window.after(80,self.poll)

    def driver(self):
        path=ROOT/"drivers"/"zadig-2.9.exe"
        if not path.is_file():
            messagebox.showerror("Driver missing","Included driver tool not found."); return
        if messagebox.askyesno("Install WinUSB","Connect ONLY the Nokia in EDL. In Zadig choose the USB device with ID 05C6:9008, select WinUSB and install. Never replace a driver on another USB device. Continue?"):
            os.startfile(str(path))

    def check(self):
        self.verified=None
        self.refresh()
        root=Path(self.bundle.get()).resolve()
        self.run("Verify bundle",lambda: (root, verify_bundle(root,lambda done,total:self.events.put(("progress",done,total)))))

    def adb_check(self):
        self.adb_report=None
        self.backup=None
        dest=Path(self.destination.get()).expanduser().resolve()
        def task():
            from tempfile import mkdtemp
            report=diagnose(locate_adb(ROOT))
            dest.mkdir(parents=True,exist_ok=True)
            folder=Path(mkdtemp(prefix="leo-adb-",dir=dest))
            path=folder/"diagnostics.json"
            path.write_text(json.dumps(report,indent=2),encoding="utf-8")
            self.events.put(("log",f"ADB: model={report['model']}, root={report['root']}, bootloader={report['bootloader']}, GPT={bool(report['gpt'])}"))
            self.events.put(("log","Private diagnostic saved: "+str(path)))
            if report.get("devinfo"):
                self.events.put(("log",f"devinfo: is_unlocked={report['devinfo']['is_unlocked']}, is_tampered={report['devinfo']['is_tampered']} (not fuse-state proof)"))
            for key in ("gpt_error","devinfo_error","geometry_error"):
                if report.get(key):
                    self.events.put(("log",key+": "+report[key]))
            if report.get("emmc_sectors_512"):
                self.events.put(("log",f"eMMC: {report['emmc_sectors_512']} sectors of 512 bytes; SELinux={report.get('selinux','unknown')}"))
            if not ready_for_flash(report):
                self.events.put(("log","Standard flash blocked. Expert mode permits direct EDL installation with verified images and automatic critical backup. EDL will check the LEO layout before writes."))
            else:
                self.events.put(("log","ADB preflight passed. Reconnect SAME phone in EDL. Boot remains experimentally unverified."))
            return report
        self.run("ADB diagnosis",task)

    def reboot_edl(self):
        if self.busy:
            return
        if not messagebox.askyesno("Reboot Nokia into EDL",
                "Connect the Nokia LEO booted in KaiOS with ADB enabled. "
                "This only requests a reboot into Qualcomm EDL and does not flash or erase partitions. Continue?"):
            return
        prior=self.adb_report
        def task():
            reboot_to_edl(locate_adb(ROOT), prior)
            self.events.put(("log","ADB reboot edl request sent. Waiting for Qualcomm 05C6:9008..."))
            deadline=time.monotonic()+35
            last_error=""
            while time.monotonic()<deadline:
                try:
                    devices=edl_devices()
                except Exception as exc:
                    last_error=str(exc)
                    devices=[]
                if len(devices)>1:
                    raise RuntimeError("Multiple EDL devices detected; disconnect other phones.")
                if len(devices)==1:
                    port=getattr(devices[0],"device",None)
                    self.events.put(("log","EDL 05C6:9008 detected"+(" via "+port if port else " via USB")+". Enumeration is not a Firehose connection test."))
                    return
                time.sleep(0.5)
            raise RuntimeError("ADB reboot requested, but EDL 05C6:9008 did not appear. Check Device Manager, USB cable and driver. "+last_error)
        self.run("ADB reboot to EDL",task)

    def detect(self):
        def task():
            devices=edl_devices()
            self.events.put(("log",f"EDL 05c6:9008 devices: {len(devices)}. USB ID does NOT identify the phone model."))
            if len(devices)!=1: raise RuntimeError("Connect exactly one Qualcomm EDL device.")
            port=getattr(devices[0],"device",None)
            if port: self.events.put(("log","Qualcomm QDLoader COM transport available: "+port))
            else: self.events.put(("log","USB transport detected. Driver must support WinUSB; enumeration alone is not an open test."))
        self.run("EDL detection",task)

    def command(self, root, backup, flags):
        devices=edl_devices()
        if len(devices)!=1:
            raise RuntimeError("Connect exactly one Qualcomm EDL device in 9008 mode.")
        if getattr(sys,"frozen",False):
            cmd=[str(ROOT/"edl"/"LeoEDL.exe")]
        else:
            cmd=[sys.executable,"-u",str(ROOT/"flash-edl.py")]
        cmd+=["nokia-leo","--pid","0x9008","--timeout","30","--backup-dir",str(backup),"--loader",str(ROOT/FILES[3])]
        if "--full-backup" not in flags and "--only-unlock" not in flags:
            cmd+=["--image",str(root/FILES[0]),"--boot-image",str(root/FILES[1]),"--bootloader",str(root/FILES[2]),"--loader",str(root/FILES[3])]
        cmd+=flags
        self.events.put(("log","Executing: "+" ".join(cmd)))
        env={**os.environ,"LEO_GUI_PROGRESS":"1","PYTHONUNBUFFERED":"1"}
        with subprocess.Popen(cmd,cwd=ROOT,env=env,creationflags=getattr(subprocess,"CREATE_NO_WINDOW",0),stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,encoding="utf-8",errors="replace",stdin=subprocess.DEVNULL) as proc:
            for line in proc.stdout:
                event=decode_progress(line)
                if event:
                    self.events.put(event)
                    if line.startswith("LEO_"):
                        continue
                self.events.put(("log",line))
            if proc.wait()!=0: raise RuntimeError("EDL tool returned an error; inspect log and keep backups.")

    def start_adb_backup(self):
        report=self.adb_report
        if not report or not report.get("gpt") or not report.get("root") or report.get("model")!="leo":
            return
        if not messagebox.askyesno("Live read-only backup","Keep KaiOS idle, connected and charged. This reads the entire internal user area without writing phone storage. Live userdata can change during backup; keep separate personal file copies. Continue?"):
            return
        dest=Path(self.destination.get()).expanduser().resolve()
        def task():
            import tempfile
            dest.mkdir(parents=True,exist_ok=True)
            folder=Path(tempfile.mkdtemp(prefix="leo-adb-stock-",dir=dest))
            return backup_adb(locate_adb(ROOT),folder,report,lambda line:self.events.put(("log",line)))
        self.run("ADB stock backup",task)

    def start_backup(self):
        if not self.confirm.get(): return
        dest=Path(self.destination.get()).expanduser().resolve()
        self.backup=None
        def task():
            import tempfile
            dest.mkdir(parents=True,exist_ok=True)
            backup=Path(tempfile.mkdtemp(prefix="leo-stock-",dir=dest))
            self.command(ROOT,backup,["--full-backup","--no-reset"])
            meta=json.loads((backup/"backup-manifest.json").read_text(encoding="utf-8"))
            image=backup/"emmc-userarea.img"
            if not image.is_file() or image.stat().st_size!=meta["bytes"]:
                raise RuntimeError("Full eMMC backup is missing or truncated.")
            self.events.put(("log","Full OS + userdata backup: "+str(backup)+"\nReconnect the SAME phone in EDL. Keep this private."))
            return backup
        self.run("Stock backup",task)

    def prepare_unlock(self):
        report=self.adb_report
        backup=self.backup
        if self.busy or not report or not backup or not self.confirm.get():
            return
        if not messagebox.askyesno("Experimental EDL unlock preparation",
            "This modifies the eMMC devinfo and config flags according to upstream Bananarchy. "
            "It requires the verified full EDL backup and exact readback. It does NOT prove that RPMB or the stock bootloader is unlocked. "
            "No Linux image, boot, recovery or userdata will be written in this stage. A failed write can affect boot. "
            "Proceed only if a recovery route is available. Continue?"):
            return
        def task():
            verify_backup_identity(report,backup,require_unlocked=False)
            import tempfile
            folder=Path(tempfile.mkdtemp(prefix="unlock-preparation-",dir=backup))
            self.command(ROOT,folder,["--only-unlock","--require-backup",str(backup/"backup-manifest.json"),"--no-reset"])
            self.events.put(("log","Preparation completed; flash remains locked until actual stock bootloader status is confirmed. Do not erase boot or recovery to force Fastboot."))
        self.run("EDL unlock preparation",task)

    def check_fastboot(self):
        report=self.adb_report
        if not report or self.busy:
            return
        def task():
            updated=inspect_fastboot(ROOT,report)
            self.events.put(("log","Stock Fastboot: "+updated["bootloader"]+". This is a read-only query."))
            if not ready_for_flash(updated):
                self.events.put(("log","Stock Fastboot still reports locked. Standard flash blocked; Expert mode is optional. No automatic unlock or erase was performed."))
            else:
                self.events.put(("log","Stock Fastboot reports unlocked on matching LEO. Re-enter EDL without writing anything else."))
            return updated
        self.run("Stock Fastboot verification",task)

    def lk_session(self):
        def log(line):
            if line.startswith("Fastboot: "):
                self.events.put(("stage",line))
            self.events.put(("log",line))
        client=Lk2nd(ROOT,log)
        client.detect()
        return client

    def lk_detect(self):
        if self.busy: return
        def task():
            self.lk_session()
            self.events.put(("log","Fastboot enumeration completed. Review getvar output for lk2nd identity and partition sizes."))
        self.run("Detect Fastboot",task)

    def lk_log(self):
        if self.busy: return
        dest=Path(self.destination.get()).expanduser().resolve()
        def task():
            import tempfile
            dest.mkdir(parents=True,exist_ok=True)
            folder=Path(tempfile.mkdtemp(prefix="leo-lk2nd-",dir=dest))
            path=self.lk_session().collect_log(folder)
            self.events.put(("log","lk2nd log saved: "+str(path)))
        self.run("Save lk2nd log",task)

    def lk_boot(self):
        if self.busy: return
        if not self.confirm.get():
            messagebox.showwarning("Confirm model","Confirm that the connected phone is the Nokia 6300 4G (LEO).")
            return
        if not messagebox.askyesno("Temporary RAM boot","Load the existing Linux boot image via lk2nd Fastboot without flashing a partition. Linux itself may access userdata after boot. Continue?"):
            return
        root=Path(self.bundle.get()).resolve()
        report=self.adb_report
        def task():
            self.events.put(("stage","Verifying image checksums"))
            verify_bundle(root,lambda done,total:self.events.put(("progress",done,total)))
            client=self.lk_session()
            client.check_target(report)
            client.boot_ram(root/FILES[1])
        self.run("Boot Linux in RAM",task)

    def lk_flash(self):
        if self.busy: return
        if not self.confirm.get():
            messagebox.showwarning("Confirm model","Confirm that the connected phone is the Nokia 6300 4G (LEO).")
            return
        include_data=self.lk_userdata.get()
        message=("Flash the Linux kernel into the lk2nd virtual boot partition. "
                 "The reserved lk2nd prefix must be confirmed by Fastboot before any write. ")
        if include_data:
            message+="This also overwrites userdata and destroys its current contents. Keep your backups. "
        else:
            message+="Existing userdata is preserved. "
        if not messagebox.askyesno("Experimental Fastboot flash",message+"No automatic reboot or bootloader unlock. Recovery remains experimental. Continue?"):
            return
        root=Path(self.bundle.get()).resolve()
        report=self.adb_report
        def task():
            self.events.put(("stage","Verifying image checksums"))
            verify_bundle(root,lambda done,total:self.events.put(("progress",done,total)))
            client=self.lk_session()
            client.check_target(report)
            client.flash(root/FILES[1],root/FILES[0] if include_data else None)
        self.run("Fastboot flash",task)

    def start_flash(self):
        if self.flash_blockers(): return
        expert=self.allow_locked.get()
        report=self.adb_report
        backup=self.backup
        root, expected=self.verified
        if expert:
            if not messagebox.askyesno("Expert EDL — destructive installation",
                "Only connect your international Nokia 6300 4G (LEO). EDL will check the recorded partition layout and back up critical partitions, including boot, before writes. "
                "A full backup is optional in this mode. Without it, personal data in userdata cannot be restored. "
                "EDL may accept the write but the bootloader can still reject Linux. Recovery is not hardware-tested. "
                "Boot and userdata will be replaced. Continue?"):
                return
        elif not messagebox.askyesno("Confirm destructive flash",
                "Only proceed with the SAME Nokia LEO. This replaces boot and userdata and can brick it. Continue?"):
            return
        dest=Path(self.destination.get()).expanduser().resolve()
        self.backup=None
        def task():
            import tempfile
            self.events.put(("stage","Rechecking image checksums"))
            if verify_bundle(root,lambda done,total:self.events.put(("progress",done,total)))!=expected: raise ValueError("Bundle changed")
            flags=["--method","lk2nd","--verify","--no-wipe-system","--no-unlock-bootloader","--no-enable-oem-unlock","--no-reset"]
            if expert:
                flags+=["--expert-edl"]
                if report and report.get("gpt"):
                    flags+=["--expected-gpt-sha256",report["gpt"]["gpt_sha256"]]
                if backup:
                    flags+=["--require-backup",str(backup/"backup-manifest.json")]
                dest.mkdir(parents=True,exist_ok=True)
                folder=Path(tempfile.mkdtemp(prefix="leo-expert-",dir=dest))
                self.events.put(("log","Expert flash. Automatic critical backup location: "+str(folder)))
            else:
                verify_backup_identity(report,backup)
                flags+=["--require-backup",str(backup/"backup-manifest.json")]
                folder=backup/"flash-time"
            self.command(root,folder,flags)
            self.events.put(("log","Flash command finished. Hardware boot remains unverified. Keep your backups."))
        self.run("Experimental flash",task)

    def close(self):
        if self.busy:
            messagebox.showwarning("Operation running","Do not interrupt a backup or flash.")
        else: self.window.destroy()

if __name__=="__main__":
    Installer(tk.Tk()).window.mainloop()
