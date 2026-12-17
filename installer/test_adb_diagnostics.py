import hashlib
import json
from pathlib import Path
import struct
import tempfile
import unittest
import zlib
from adb_diagnostics import classify, gpt_identity, ready_for_flash, verify_backup_identity

def fake_gpt(guid=b"1234567890abcdef"):
    raw=bytearray(16384)
    raw[510:512]=b"\x55\xaa"
    raw[512:520]=b"EFI PART"
    struct.pack_into("<II",raw,520,0x10000,92)
    raw[568:584]=guid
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
    def test_backup_match_and_gate(self):
        with tempfile.TemporaryDirectory() as td:
            p=Path(td); raw=fake_gpt(); gpt=gpt_identity(raw)
            (p/"emmc-userarea.img").write_bytes(raw)
            (p/"backup-manifest.json").write_text(json.dumps({"disk_guid":gpt["disk_guid"]}))
            report={"model":"leo","bootloader":"unlocked_reported","root":True,"gpt":gpt}
            self.assertTrue(ready_for_flash(report))
            self.assertTrue(verify_backup_identity(report,p))
            with self.assertRaises(ValueError): verify_backup_identity({**report,"bootloader":"unknown"},p)
            with self.assertRaises(ValueError): verify_backup_identity({**report,"root":False},p)
            (p/"emmc-userarea.img").write_bytes(fake_gpt(b"abcdef1234567890"))
            with self.assertRaises(ValueError): verify_backup_identity(report,p)

if __name__=="__main__": unittest.main()
