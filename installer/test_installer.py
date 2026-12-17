import hashlib
import tempfile
import unittest
from pathlib import Path
from leo_installer import FILES, verify_bundle

class BundleTests(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root=Path(self.tmp.name)
        entries=[]
        for name in FILES:
            p=self.root/name
            p.parent.mkdir(parents=True,exist_ok=True)
            p.write_bytes(name.encode())
            entries.append(hashlib.sha256(p.read_bytes()).hexdigest()+"  "+name)
        (self.root/"SHA256SUMS").write_text("\n".join(entries)+"\n")
        (self.root/"flash-edl.py").touch()
        p=self.root/"vendor/edl/Library/usb.py"
        p.parent.mkdir(parents=True)
        p.touch()
    def test_valid_bundle(self):
        self.assertEqual(set(verify_bundle(self.root)),set(FILES))
    def test_corruption(self):
        (self.root/FILES[0]).write_bytes(b"corrupt")
        with self.assertRaisesRegex(ValueError,"Checksum mismatch"):
            verify_bundle(self.root)
    def test_missing(self):
        (self.root/FILES[-1]).unlink()
        with self.assertRaisesRegex(ValueError,"Missing"):
            verify_bundle(self.root)
    def test_manifest_traversal(self):
        with (self.root/"SHA256SUMS").open("a") as f:
            f.write("0"*64+"  ../../not-allowed\n")
        with self.assertRaisesRegex(ValueError,"Unexpected"):
            verify_bundle(self.root)
    def test_incomplete_manifest(self):
        p=self.root/"SHA256SUMS"
        p.write_text(p.read_text().splitlines()[0]+"\n")
        with self.assertRaisesRegex(ValueError,"Incomplete image manifest"):
            verify_bundle(self.root)
if __name__=="__main__": unittest.main(verbosity=2)
