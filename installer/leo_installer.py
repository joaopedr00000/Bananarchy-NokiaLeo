#!/usr/bin/env python3
"""Nokia LEO experimental flash assistant. Linux first; no automatic unlock."""
import hashlib
import os
from pathlib import Path
import queue
import subprocess
import sys
import threading
import tkinter as tk
from tkinter import ttk, filedialog, messagebox

FILES = (
    "images/bananarchy-nokia-leo.img",
    "images/boot-bananarchy-nokia-leo.img",
    "bootloader/lk2nd-msm8909.img",
    "bootloader/loaders/8k.mbn",
)
ROOT = Path(__file__).resolve().parents[1]

def verify_bundle(root):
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
    for name in FILES:
        path = root / name
        if not path.is_file() or path.is_symlink() or not path.resolve().is_relative_to(root):
            raise ValueError("Missing or unsafe file: " + name)
        h = hashlib.sha256()
        with path.open("rb") as f:
            for block in iter(lambda: f.read(1024 * 1024), b""):
                h.update(block)
        if h.hexdigest() != expected[name]:
            raise ValueError("Checksum mismatch: " + name)
    if not (root / "flash-edl.py").is_file() or not (root / "vendor/edl/Library/usb.py").is_file():
        raise ValueError("Incomplete flash tool")
    return expected

class Installer:
    def __init__(self, window):
        self.window = window
        self.window.title("Bananarchy • Nokia LEO Installer")
        self.window.geometry("780x650")
        self.window.minsize(680, 580)
        self.bundle = tk.StringVar(value=str(ROOT))
        self.destination = tk.StringVar(value=str(Path.home() / "LEO-backups"))
        self.confirm = tk.BooleanVar()
        self.events = queue.Queue()
        self.busy = False
        self.verified = None
        self.backup = None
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
        ttk.Label(frame, text="1. Extract the ZIP.  2. Verify files.  3. Back up stock partitions.\n4. Reconnect the SAME phone in EDL.  5. Confirm experimental flash.\nCopy personal files separately; userdata will be overwritten.", wraplength=710).pack(anchor="w", pady=8)
        self.confirm_box=ttk.Checkbutton(frame, text="I physically confirmed Nokia 6300 4G (LEO), backed up my personal files,\nand understand that flashing may make the phone unbootable.", variable=self.confirm, command=self.refresh)
        self.confirm_box.pack(anchor="w", pady=(0,8))
        self.inputs.append(self.confirm_box)
        row = ttk.Frame(frame)
        row.pack(fill="x", pady=8)
        self.check_btn = ttk.Button(row, text="1  Verify bundle", command=self.check)
        self.detect_btn = ttk.Button(row, text="Detect EDL", command=self.detect)
        self.backup_btn = ttk.Button(row, text="2  Backup", command=self.start_backup)
        self.flash_btn = ttk.Button(row, text="3  Flash (experimental)", command=self.start_flash)
        for button in (self.check_btn,self.detect_btn,self.backup_btn,self.flash_btn):
            button.pack(side="left", padx=(0,6))
        self.status = ttk.Label(frame, text="Extract the experimental ZIP to begin.")
        self.status.pack(anchor="w", pady=(2,6))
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
        if hasattr(self,"flash_btn"): self.refresh()

    def refresh(self):
        if not hasattr(self,"flash_btn"): return
        for item in self.inputs:
            item.configure(state="disabled" if self.busy else "normal")
        for button in (self.check_btn,self.detect_btn):
            button.configure(state="disabled" if self.busy else "normal")
        self.backup_btn.configure(state="normal" if not self.busy and self.verified and self.confirm.get() else "disabled")
        self.flash_btn.configure(state="normal" if not self.busy and self.verified and self.backup and self.confirm.get() else "disabled")

    def append(self, text):
        self.log.configure(state="normal")
        self.log.insert("end",text.rstrip()+"\n")
        self.log.see("end")
        self.log.configure(state="disabled")

    def run(self, action, task):
        if self.busy: return
        self.busy=True
        self.status.configure(text=action+"…")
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
            self.busy=False
            _, action, value=event
            if event[0]=="error":
                self.status.configure(text=action+" failed.")
                self.append("ERROR: "+value)
                messagebox.showerror("Operation failed",value)
            else:
                if action=="Verify bundle": self.verified=value
                if action=="Stock backup": self.backup=value
                self.status.configure(text=action+" completed.")
                self.append(action+" completed.")
            self.refresh()
        self.window.after(80,self.poll)

    def check(self):
        self.invalidate()
        root=Path(self.bundle.get()).resolve()
        self.run("Verify bundle",lambda: (root, verify_bundle(root)))

    def detect(self):
        def task():
            import usb.core
            devices=list(usb.core.find(find_all=True,idVendor=0x05c6,idProduct=0x9008))
            self.events.put(("log",f"EDL 05c6:9008 devices: {len(devices)}. USB ID does NOT identify the phone model."))
            if len(devices)!=1: raise RuntimeError("Connect exactly one Qualcomm EDL device.")
        self.run("EDL detection",task)

    def command(self, root, backup, flags):
        import usb.core
        devices=list(usb.core.find(find_all=True,idVendor=0x05c6,idProduct=0x9008))
        if len(devices)!=1:
            raise RuntimeError("Connect exactly one Qualcomm EDL device in 9008 mode.")
        cmd=[sys.executable,"-u",str(ROOT/"flash-edl.py"),"nokia-leo","--pid","0x9008","--timeout","30","--backup-dir",str(backup),"--image",str(root/FILES[0]),"--boot-image",str(root/FILES[1]),"--bootloader",str(root/FILES[2]),"--loader",str(root/FILES[3]),*flags]
        self.events.put(("log","Executing: "+" ".join(cmd)))
        with subprocess.Popen(cmd,cwd=root,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,encoding="utf-8",errors="replace",stdin=subprocess.DEVNULL) as proc:
            for line in proc.stdout:
                self.events.put(("log",line))
            if proc.wait()!=0: raise RuntimeError("EDL tool returned an error; inspect log and keep backups.")

    def start_backup(self):
        if not self.verified or not self.confirm.get(): return
        root, expected=self.verified
        dest=Path(self.destination.get()).expanduser().resolve()
        self.backup=None
        def task():
            if verify_bundle(root)!=expected: raise ValueError("Bundle changed")
            import tempfile
            dest.mkdir(parents=True,exist_ok=True)
            backup=Path(tempfile.mkdtemp(prefix="leo-stock-",dir=dest))
            self.command(root,backup,["--only-backup","--force-backup","--backup-modem","--no-reset"])
            for name in ("gpt.bin","boot-nokia-leo.img","recovery-nokia-leo.img","devinfo-nokia-leo.img"):
                p=backup/name
                if not p.is_file() or p.stat().st_size==0:
                    raise RuntimeError("Required stock backup missing: "+name)
            self.events.put(("log","Backups: "+str(backup)+"\nRe-enter EDL on the same phone before flashing. This is not a full userdata backup."))
            return backup
        self.run("Stock backup",task)

    def start_flash(self):
        if not self.verified or not self.backup or not self.confirm.get(): return
        if not messagebox.askyesno("Confirm destructive flash","Only proceed with the SAME Nokia LEO. This replaces boot and userdata and can brick it. The bootloader must already be unlocked; this tool will NOT change unlock flags. Continue?"):
            return
        root, expected=self.verified
        backup=self.backup
        self.backup=None
        def task():
            if verify_bundle(root)!=expected: raise ValueError("Bundle changed")
            self.command(root,backup/"flash-time",["--method","lk2nd","--verify","--no-wipe-system","--no-unlock-bootloader","--no-enable-oem-unlock","--no-reset"])
            self.events.put(("log","Flash command finished. Hardware boot remains unverified. Keep your backups."))
        self.run("Experimental flash",task)

    def close(self):
        if self.busy:
            messagebox.showwarning("Operation running","Do not interrupt a backup or flash.")
        else: self.window.destroy()

if __name__=="__main__":
    Installer(tk.Tk()).window.mainloop()
