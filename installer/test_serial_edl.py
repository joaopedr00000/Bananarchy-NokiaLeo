import importlib.util
from pathlib import Path
import unittest

try:
    import usb.core
except ImportError:
    usb = None
else:
    spec = importlib.util.spec_from_file_location("leo_usb_transport", Path(__file__).resolve().parents[1]/"vendor/edl/Library/usb.py")
    transport = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(transport)

class FakePort:
    def __init__(self, incoming=b""):
        self.incoming=bytearray(incoming)
        self.writes=[]
        self.timeout=1
        self.write_timeout=1
    @property
    def in_waiting(self):
        return len(self.incoming)
    def read(self, size):
        data=self.incoming[:size]
        del self.incoming[:size]
        return bytes(data)
    def write(self, data):
        self.writes.append(data)
        return len(data)

@unittest.skipIf(usb is None, "PyUSB not installed")
class SerialTransportTests(unittest.TestCase):
    def make(self, incoming=b""):
        t=transport.SerialEDL.__new__(transport.SerialEDL)
        t.timeout_ms=1000
        t.port=FakePort(incoming)
        return t
    def test_bytes_and_xml_write(self):
        t=self.make()
        t.write("<data/>")
        t.write(b"abc")
        t.write(b"")
        self.assertEqual(t.port.writes,[b"<data/>",b"abc"])
    def test_read_cap_preserves_following_bytes(self):
        t=self.make(b"123456789")
        self.assertEqual(t.read(4),b"1234")
        self.assertEqual(t.read(5),b"56789")
    def test_read_timeout(self):
        with self.assertRaises(TimeoutError):
            self.make().read()
    def test_short_write(self):
        t=self.make()
        t.port.write=lambda data:len(data)-1
        with self.assertRaises(IOError):
            t.write(b"abc")
