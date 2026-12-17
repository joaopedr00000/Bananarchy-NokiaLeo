import base64
import subprocess
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import unittest
import zlib
from adb_diagnostics import GPT_BYTES, classify, diagnose, gpt_identity, ready_for_flash, verify_backup_identity

def fake_gpt(guid=b"1234567890abcdef"):
    raw=bytearray(GPT_BYTES)
    raw[510:512]=b"\x55\xaa"
    raw[512:520]=b"EFI PART"
    struct.pack_into("<II",raw,520,0x10000,92)
    raw[568:584]=guid
    struct.pack_into("<QIII",raw,584,2,128,128,zlib.crc32(raw[1024:]) & 0xffffffff)
    struct.pack_into("<I",raw,528,zlib.crc32(raw[512:604]) & 0xffffffff)
    return bytes(raw)

class AdbTests(unittest.TestCase):
    def test_model_lock(self):
        props={"ro.product.device":"leo","ro.boot.flash.locked":"0"}
        self.assertEqual(classify(props,{}),("leo","unlocked_reported"))
        self.assertEqual(classify(props,{"androidboot.flash.locked":"1"}),("leo","locked"))
        self.assertEqual(classify({"ro.product.device":"leo"},{}),("leo","unknown"))
        self.assertEqual(classify({**props,"ro.product.model":"TA-1324"},{}),("unsupported","unlocked_reported"))
        self.assertEqual(classify({"ro.product.device":"sparkler"},{}),("unsupported","unknown"))
    def test_gpt_crc(self):
        raw=fake_gpt()
        self.assertEqual(gpt_identity(raw)["disk_guid"],b"1234567890abcdef".hex())
        with self.assertRaises(ValueError): gpt_identity(raw[:-1])
        altered=bytearray(raw); altered[550]^=1
        with self.assertRaises(ValueError): gpt_identity(altered)
        altered=bytearray(raw); altered[-1]^=1
        with self.assertRaisesRegex(ValueError,"partition array checksum"): gpt_identity(altered)
    def test_legacy_adb_encoded_fallback(self):
        raw=fake_gpt()
        def run(args, **kwargs):
            cmd=args[-1]
            if cmd=="devices": out=b"List of devices attached\nleo-test\tdevice\n"
            elif cmd=="getprop ro.product.device": out=b"leo\n"
            elif cmd=="id": out=b"uid=0(root) gid=0(root)\n"
            elif " | base64" in cmd: out=base64.b64encode(raw)+b"\r\n"
            elif "exec-out" in args: out=b"bad binary transport"
            else: out=b""
            return subprocess.CompletedProcess(args,0,out,b"")
        result=diagnose("adb",run=run)
        self.assertEqual(result["gpt"],gpt_identity(raw))
        self.assertTrue(result["root"])
        self.assertEqual(result["bootloader"],"unknown")
        self.assertFalse(ready_for_flash(result))
    def test_expert_override_only_bootloader(self):
        report={"model":"leo","bootloader":"locked_devinfo","root":True,"gpt":gpt_identity(fake_gpt())}
        self.assertFalse(ready_for_flash(report))
        self.assertTrue(ready_for_flash(report,True))
        self.assertTrue(ready_for_flash({**report,"bootloader":"unknown"},True))
        for bad in ({"model":"unsupported"},{"root":False},{"gpt":None}):
            self.assertFalse(ready_for_flash({**report,**bad},True))
        self.assertFalse(ready_for_flash(report,"yes"))
    def test_backup_match_and_gate(self):
        with tempfile.TemporaryDirectory() as td:
            p=Path(td); raw=fake_gpt(); gpt=gpt_identity(raw)
            (p/"emmc-userarea.img").write_bytes(raw)
            (p/"backup-manifest.json").write_text(json.dumps({"disk_guid":gpt["disk_guid"]}))
            report={"model":"leo","bootloader":"unlocked_reported","root":True,"gpt":gpt}
            self.assertTrue(ready_for_flash(report))
            self.assertTrue(verify_backup_identity(report,p))
            with self.assertRaises(ValueError): verify_backup_identity({**report,"bootloader":"unknown"},p)
            self.assertTrue(verify_backup_identity({**report,"bootloader":"locked_devinfo"},p,require_unlocked=False))
            with self.assertRaises(ValueError): verify_backup_identity({**report,"root":False},p,require_unlocked=False)
            with self.assertRaises(ValueError): verify_backup_identity({**report,"root":False},p)
            (p/"emmc-userarea.img").write_bytes(fake_gpt(b"abcdef1234567890"))
            with self.assertRaises(ValueError): verify_backup_identity(report,p)
            with self.assertRaises(ValueError): verify_backup_identity(report,p,require_unlocked=False)

if __name__=="__main__": unittest.main()
