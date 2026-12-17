import unittest
from progress import decode_progress, format_progress

class ProgressTests(unittest.TestCase):
    def test_actual_bytes(self):
        self.assertEqual(decode_progress("LEO_PROGRESS 1048576 2097152\n"),("progress",1048576,2097152))
        self.assertEqual(format_progress(1048576,2097152),"50.0% — 1.00 / 2.00 MiB")
    def test_invalid(self):
        for line in ("LEO_PROGRESS 20 10","LEO_PROGRESS 1 0","Progress 80%","LEO_PROGRESS -1 100"):
            self.assertIsNone(decode_progress(line))
    def test_phases(self):
        self.assertEqual(decode_progress("[*] Flashing 'userdata' (start sector 100)"),("stage","Flashing userdata"))
        self.assertEqual(decode_progress("[+] Qualcomm QDLoader connected through COM6 (native COM driver)."),("stage","Negotiating Sahara"))
        self.assertEqual(decode_progress("LEO_STAGE Waiting for Firehose write confirmation"),("stage","Waiting for Firehose write confirmation"))
    def test_verification(self):
        self.assertEqual(decode_progress("[*] Verifying 'boot' by readback..."),("stage","Verifying boot"))
