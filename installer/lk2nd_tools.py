"""Use the bundled Fastboot client, targeting only one explicit device."""
import hashlib
from pathlib import Path
import re
import subprocess
import sys

def locate_fastboot(root):
    p=Path(root)/"platform-tools"/("fastboot.exe" if sys.platform=="win32" else "fastboot")
    if not p.is_file():
        raise ValueError("Bundled Fastboot not found")
    return str(p)

def parse_vars(output):
    result={}
    for line in output.splitlines():
        line=re.sub(r"^\s*\(bootloader\)\s*","",line).strip()
        m=re.match(r"^([a-zA-Z0-9_-]+(?::[a-zA-Z0-9_-]+)*):\s*(.*?)$",line)
        if m and m.group(2):
            result[m.group(1).lower()]=m.group(2)
    return result

class Lk2nd:
    def __init__(self, root, log=lambda s:None, run=subprocess.run):
        self.tool=locate_fastboot(root)
        self.log=log
        self.run=run
        self.serial=None

    def call(self, args, timeout=30, target=True, required=True):
        cmd=[self.tool]+(["-s",self.serial] if target else [])+list(args)
        if target and not self.serial:
            raise ValueError("No Fastboot target selected")
        self.log("Fastboot: "+" ".join(args))
        p=self.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                   timeout=timeout, creationflags=getattr(subprocess,"CREATE_NO_WINDOW",0))
        output=p.stdout.decode("utf-8","replace")
        if output.strip():
            self.log(output.strip())
        if required and p.returncode:
            raise RuntimeError("Fastboot command failed: "+" ".join(args[:2])+"; see log.")
        return p.returncode,output

    def detect(self):
        _,output=self.call(["devices"],target=False)
        entries=[x.split() for x in output.splitlines() if len(x.split())==2 and x.split()[1]=="fastboot"]
        if len(entries)!=1:
            raise RuntimeError("Connect exactly one device in lk2nd Fastboot; check Windows Fastboot driver.")
        self.serial=entries[0][0]
        _,output=self.call(["getvar","all"],required=False)
        v=parse_vars(output)
        # Some versions only expose individual variables.
        for key in ("product","version-bootloader","lk2nd:version","lk2nd:model","lk2nd:device",
                    "partition-size:boot","partition-size:lk2nd","partition-size:userdata","max-download-size"):
            if key not in v:
                rc,out=self.call(["getvar",key],required=False)
                if rc==0:
                    v.update(parse_vars(out))
        self.variables=v
        return v

    def collect_log(self, dest):
        dest=Path(dest)
        dest.mkdir(parents=True,exist_ok=True)
        self.call(["oem","log"])
        path=dest/"lk2nd-log.txt"
        if path.exists():
            raise ValueError("Choose a new diagnostics folder")
        self.call(["get_staged",str(path)],timeout=120)
        if not path.is_file() or not path.stat().st_size:
            raise RuntimeError("lk2nd did not return a log file")
        return path

    def check_target(self, prior=None):
        v=self.variables
        if not (any(k.startswith("lk2nd:") for k in v) or "lk2nd" in v.get("version-bootloader","").lower()):
            raise ValueError("lk2nd not positively identified; refusing Linux boot/flash")
        identity=" ".join(v.get(k,"") for k in ("product","lk2nd:model","lk2nd:device")).lower()
        if re.search(r"sparkler|8000|beatles|coconut|argon|ta[-_ ]?1324",identity):
            raise ValueError("Unsupported device identified")
        if prior and prior.get("adb_serial_sha256")==hashlib.sha256(self.serial.encode()).hexdigest() and prior.get("model")=="leo":
            return
        if re.search(r"\bleo\b|6300\s*4g",identity):
            return
        # Generic MSM8909 builds may lack the model. Require LEO geometry
        # and explicit physical confirmation in the GUI.
        if (v.get("product","").lower() in ("msm8909","msm8916","lk2nd")
                and self.capacity("boot",False) in (32*1048576-512*1024,31*1048576)
                and 512*1048576<=self.capacity("userdata",False)<3867148288):
            self.log("Generic lk2nd identification; matching boot geometry and operator-confirmed LEO, not unique model proof.")
            return
        raise ValueError("Could not identify LEO or its expected lk2nd geometry; see getvar log.")

    def capacity(self, partition, required=True):
        try:
            n=int(self.variables.get("partition-size:"+partition,""),0)
            if n>0:
                return n
        except ValueError:
            pass
        if required:
            raise ValueError("Fastboot did not report capacity of "+partition)
        return 0

    def check_image(self, path, kind):
        path=Path(path)
        if not path.is_file() or path.is_symlink() or path.stat().st_size<=0:
            raise ValueError("Missing or invalid image: "+str(path))
        if kind=="boot":
            with path.open("rb") as f:
                if f.read(8)!=b"ANDROID!":
                    raise ValueError("Invalid Android boot image")
        return path

    def boot_ram(self, path):
        path=self.check_image(path,"boot")
        self.call(["boot",str(path)],timeout=180)
        self.log("Temporary boot accepted by Fastboot; actual Linux startup is not yet verified.")

    def flash(self, boot, userdata=None):
        boot=self.check_image(boot,"boot")
        # lk2nd's virtual boot partition should exclude its own reserved prefix.
        # Reject raw 32 MiB boot mapping, even if model was identified.
        cap=self.capacity("boot")
        if cap not in (32*1048576-512*1024,31*1048576):
            raise ValueError("lk2nd virtual boot offset not confirmed; refusing to overwrite boot")
        targets=[("boot",boot)]
        if userdata is not None:
            targets.insert(0,("userdata",self.check_image(userdata,"userdata")))
        for part,path in targets:
            if path.stat().st_size>self.capacity(part):
                raise ValueError("Image exceeds "+part+" capacity; no writes attempted")
        # Fastboot's official client handles sparse segmentation for large
        # userdata images. No erase, unlock, reboot, or lk2nd flash command.
        for part,path in targets:
            self.call(["flash",part,str(path)],timeout=1800)
        self.log("Fastboot flash accepted. lk2nd reserved prefix left intact by virtual boot mapping; hardware boot remains unverified.")
