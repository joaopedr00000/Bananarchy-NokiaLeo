import struct
import sys
import unittest
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"vendor/edl"))
from Library.sahara import qualcomm_sahara

def packet(*words):
    return struct.pack("<"+"I"*len(words),*words)

HELLO=packet(1,48,2,1,1024,0,0,0,0,0,0,0)
REQUEST=packet(3,20,13,0,4)
END=packet(4,16,13,0)
DONE=packet(6,12,0)

class FakeCOM:
    is_serial=True
    def __init__(self, frames):
        self.frames=list(frames)
        self.writes=[]
    def read(self,length=0x80000,timeout=None):
        if not self.frames:
            raise TimeoutError("empty")
        current=self.frames[0]
        if current is None:
            self.frames.pop(0)
            raise TimeoutError("missing initial packet")
        n=min(length,3,len(current))
        chunk=current[:n]
        self.frames[0]=current[n:]
        if not self.frames[0]:
            self.frames.pop(0)
        return chunk
    def write(self,data,pktsize=64,timeout=None):
        self.writes.append(bytes(data))

class SaharaCOMTests(unittest.TestCase):
    def session(self, frames):
        c=FakeCOM(frames)
        s=qualcomm_sahara(c)
        s.programmer=b"ABCD"
        return c,s
    def test_fragmented_hello_and_upload(self):
        c,s=self.session([HELLO,REQUEST,END,DONE])
        self.assertEqual(s.connect(),"Sahara")
        self.assertTrue(s.upload_firehoseloader())
        self.assertEqual(c.writes[1],b"ABCD")
        self.assertEqual(c.writes[-1],packet(5,8))
    def test_missing_hello_recovery(self):
        c,s=self.session([None,REQUEST,END,DONE])
        self.assertEqual(s.connect(),"Sahara")
        self.assertTrue(s.upload_firehoseloader())
        self.assertEqual(len(c.writes),3)
    def test_missing_hello_no_response(self):
        c,s=self.session([None])
        self.assertEqual(s.connect(),"Unknown")
        self.assertEqual(len(c.writes),1)
    def test_out_of_bounds_request(self):
        c,s=self.session([HELLO,packet(3,20,13,3,4)])
        self.assertEqual(s.connect(),"Sahara")
        self.assertFalse(s.upload_firehoseloader())
        self.assertEqual(len(c.writes),1)
    def test_rejected_loader(self):
        c,s=self.session([HELLO,REQUEST,packet(4,16,13,0x25)])
        self.assertEqual(s.connect(),"Sahara")
        self.assertFalse(s.upload_firehoseloader())
