import hashlib
import struct
import tempfile
import unittest
import zlib
from pathlib import Path
from adb_backup import validate_image, extract_critical, CRITICAL
from adb_diagnostics import gpt_identity, GPT_BYTES, devinfo_flags

def sample_image():
    n=512
    data=bytearray(n*512)
    data[510:512]=b"\x55\xaa"
    table=bytearray(128*128)
    for i,name in enumerate(CRITICAL+("system","userdata")):
        offset=i*128
        table[offset:offset+16]=bytes([i+1])*16
        table[offset+16:offset+32]=bytes([i+10])*16
        start=40+i*8
        struct.pack_into("<QQ",table,offset+32,start,start+7)
        encoded=name.encode("utf-16-le")
        table[offset+56:offset+56+len(encoded)]=encoded
        data[start*512:(start+8)*512]=bytes([i+1])*4096
    crc=zlib.crc32(table)&0xffffffff
    for cur,alt,lba in [(1,n-1,2),(n-1,1,n-33)]:
        h=bytearray(512)
        h[:8]=b"EFI PART"
        struct.pack_into("<II",h,8,0x10000,92)
        struct.pack_into("<QQQQ",h,24,cur,alt,34,n-34)
        h[56:72]=b"1234567890abcdef"
        struct.pack_into("<QIII",h,72,lba,128,128,crc)
        struct.pack_into("<I",h,16,zlib.crc32(h[:92])&0xffffffff)
        data[cur*512:(cur+1)*512]=h
        data[lba*512:lba*512+len(table)]=table
    return data

class BackupTests(unittest.TestCase):
    def test_devinfo(self):
        raw=bytearray(1048576)
        raw[:13]=b"ANDROID-BOOT!"
        self.assertEqual(devinfo_flags(raw)["is_unlocked"],0)
        raw[13]=1
        self.assertEqual(devinfo_flags(raw)["is_unlocked"],1)
        raw[13]=2
        with self.assertRaises(ValueError): devinfo_flags(raw)

    def test_valid_and_extract(self):
        with tempfile.TemporaryDirectory() as td:
            root=Path(td); image=root/"test.img"; data=sample_image()
            image.write_bytes(data)
            ident=gpt_identity(data[:GPT_BYTES])
            got, parts=validate_image(image,len(data),ident)
            self.assertEqual(got,ident)
            critical=extract_critical(image,root,parts)
            self.assertEqual(set(critical),set(CRITICAL))
            self.assertEqual(critical["aboot"]["sha256"],hashlib.sha256(bytes([1])*4096).hexdigest())
            with self.assertRaisesRegex(ValueError,"byte count"): validate_image(image,len(data)+512,ident)
            with self.assertRaisesRegex(ValueError,"differs"): validate_image(image,len(data),{})

    def test_secondary_corruption(self):
        with tempfile.TemporaryDirectory() as td:
            image=Path(td)/"test.img"; data=sample_image(); ident=gpt_identity(data[:GPT_BYTES])
            data[-512+40]^=1
            image.write_bytes(data)
            with self.assertRaisesRegex(ValueError,"Backup GPT header CRC"): validate_image(image,len(data),ident)
            data=sample_image(); data[-1024]^=1; image.write_bytes(data)
            with self.assertRaisesRegex(ValueError,"partition arrays differ"): validate_image(image,len(data),ident)

if __name__=="__main__": unittest.main()
