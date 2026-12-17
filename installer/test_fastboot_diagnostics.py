import hashlib
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from fastboot_diagnostics import inspect_fastboot

class FastbootTests(unittest.TestCase):
    def run_case(self, state, serial="LEO123", product="leo"):
        with tempfile.TemporaryDirectory() as d:
            root=Path(d)
            (root/"platform-tools").mkdir()
            (root/"platform-tools"/("fastboot.exe" if sys.platform=="win32" else "fastboot")).touch()
            report={"model":"leo","root":True,"gpt":"valid","bootloader":"locked","adb_serial_sha256":hashlib.sha256(b"LEO123").hexdigest()}
            def run(cmd, **kwargs):
                if cmd[-1]=="devices":
                    result=serial+"\tfastboot\n"
                elif cmd[-1]=="product":
                    result="product: "+product+"\n"
                elif cmd[-1]=="unlocked":
                    result="unlocked: "+state+"\n"
                else:
                    result="Device unlocked: "+state+"\n"
                return subprocess.CompletedProcess(cmd,0,b"",result.encode())
            return inspect_fastboot(root,report,run=run)
    def test_unlocked(self):
        self.assertEqual(self.run_case("yes")["bootloader"],"unlocked_reported")
    def test_locked(self):
        self.assertEqual(self.run_case("no")["bootloader"],"locked")
    def test_wrong_device(self):
        with self.assertRaises(ValueError):
            self.run_case("yes",serial="OTHER")
    def test_wrong_product(self):
        with self.assertRaises(ValueError):
            self.run_case("yes",product="sparkler")
    def test_unreported_state(self):
        with self.assertRaises(ValueError):
            self.run_case("unknown")
if __name__=="__main__":
    unittest.main()
