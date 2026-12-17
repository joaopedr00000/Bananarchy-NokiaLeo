import subprocess
import tempfile
import unittest
from pathlib import Path
from lk2nd_tools import Lk2nd, parse_vars

class Lk2ndTests(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root=Path(self.tmp.name)
        (self.root/"platform-tools").mkdir()
        for name in ("fastboot","fastboot.exe"):
            (self.root/"platform-tools"/name).touch()
        self.boot=self.root/"boot.img"
        self.boot.write_bytes(b"ANDROID!"+b"\0"*4096)
        self.data=self.root/"userdata.img"
        self.data.write_bytes(b"x"*4096)
        self.commands=[]
        self.client=Lk2nd(self.root,run=self.fake)
        self.vars="(bootloader) product: leo\n(bootloader) version-bootloader: lk2nd 0.15\n(bootloader) partition-size:boot: 0x1f80000\n(bootloader) partition-size:userdata: 0x60000000\n"
        self.devices="LEO123\tfastboot\n"

    def fake(self,cmd,**kw):
        self.commands.append(cmd[1:])
        if cmd[-1]=="devices":
            out=self.devices
        elif cmd[-2:]==["getvar","all"]:
            out=self.vars
        elif cmd[-2]=="get_staged":
            Path(cmd[-1]).write_text("lk2nd boot log")
            out="OKAY"
        else:
            out="OKAY"
        return subprocess.CompletedProcess(cmd,0,out.encode())

    def test_vars(self):
        self.assertEqual(parse_vars(self.vars)["partition-size:boot"],"0x1f80000")

    def test_log_and_ram(self):
        self.client.detect()
        self.client.check_target()
        self.assertEqual(self.client.collect_log(self.root/"logs").read_text(),"lk2nd boot log")
        self.client.boot_ram(self.boot)
        self.assertEqual(self.commands[-1],["-s","LEO123","boot",str(self.boot)])
        self.assertFalse(any("flash" in c for c in self.commands))

    def test_boot_only(self):
        self.client.detect()
        self.client.check_target()
        self.client.flash(self.boot)
        self.assertEqual(self.commands[-1],["-s","LEO123","flash","boot",str(self.boot)])

    def test_both(self):
        self.client.detect()
        self.client.check_target()
        self.client.flash(self.boot,self.data)
        self.assertEqual(self.commands[-2:],[
            ["-s","LEO123","flash","userdata",str(self.data)],
            ["-s","LEO123","flash","boot",str(self.boot)]])

    def test_raw_boot_refused(self):
        self.vars=self.vars.replace("0x1f80000","0x2000000")
        self.client.detect()
        self.client.check_target()
        with self.assertRaisesRegex(ValueError,"offset"):
            self.client.flash(self.boot,self.data)
        self.assertFalse(any("flash" in c for c in self.commands))

    def test_wrong_model(self):
        self.vars=self.vars.replace("product: leo","product: sparkler")
        self.client.detect()
        with self.assertRaisesRegex(ValueError,"Unsupported"):
            self.client.check_target()

    def test_multiple_devices(self):
        self.devices+="OTHER\tfastboot\n"
        with self.assertRaises(RuntimeError):
            self.client.detect()

    def test_oversized_userdata(self):
        self.vars=self.vars.replace("0x60000000","0x100")
        self.client.detect()
        with self.assertRaisesRegex(ValueError,"capacity"):
            self.client.flash(self.boot,self.data)
        self.assertFalse(any("flash" in c for c in self.commands))
