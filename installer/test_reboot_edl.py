import hashlib
import subprocess
import unittest
from adb_diagnostics import reboot_to_edl

class RebootEDLTests(unittest.TestCase):
    def simulate(self, model="leo", devices="LEO123\tdevice\n", prior=None, fail=False):
        commands=[]
        def run(cmd, **kw):
            commands.append(cmd)
            if cmd[-1]=="devices":
                out=devices
            elif cmd[-1]=="getprop ro.product.device":
                out=model
            elif cmd[-2:]==["reboot","edl"]:
                return subprocess.CompletedProcess(cmd,int(fail),b"",b"reboot failed" if fail else b"")
            else:
                out=""
            return subprocess.CompletedProcess(cmd,0,out.encode(),b"")
        return commands, lambda: reboot_to_edl("adb",prior,run=run)
    def test_reboot_exact_device(self):
        commands, call=self.simulate()
        self.assertEqual(call(),hashlib.sha256(b"LEO123").hexdigest())
        self.assertEqual(commands[-1],["adb","-s","LEO123","reboot","edl"])
    def test_reject_other_model(self):
        commands,call=self.simulate(model="sparkler")
        with self.assertRaises(RuntimeError): call()
        self.assertFalse(any("reboot" in c for c in commands))
    def test_reject_multiple_or_unauthorized(self):
        for devices in ("LEO123\tdevice\nOTHER\tdevice\n","LEO123\tunauthorized\n",""):
            commands,call=self.simulate(devices=devices)
            with self.assertRaises(RuntimeError): call()
            self.assertFalse(any("reboot" in c for c in commands))
    def test_prior_identity(self):
        commands,call=self.simulate(prior={"adb_serial_sha256":"wrong"})
        with self.assertRaises(RuntimeError): call()
        self.assertFalse(any("reboot" in c for c in commands))
    def test_reboot_failure(self):
        _,call=self.simulate(fail=True)
        with self.assertRaisesRegex(RuntimeError,"reboot failed"): call()
