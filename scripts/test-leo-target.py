#!/usr/bin/env python3
"""Offline LEO-only entrypoint checks; never interacts with USB or Docker."""
import argparse
import ast
import contextlib
import io
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]

class LeoTargetTests(unittest.TestCase):
    def test_shell_entrypoints_reject_other_devices(self):
        with tempfile.TemporaryDirectory() as tmp:
            for target in ('nokia-argon','nokia-beatles','nokia-coconut','nokia-sparkler','all','sxmo'):
                for script, args in [('rebuild-image.sh',[target]),('prepare-release.sh',[target]),('scripts/bootstrap-rootfs.sh',[tmp,target]),('scripts/apply-bananarchy-overlay.sh',[tmp,target])]:
                    with self.subTest(script=script,target=target):
                        r = subprocess.run(['sh',str(ROOT/script),*args],cwd=ROOT,capture_output=True,text=True)
                        self.assertNotEqual(r.returncode,0)
                        self.assertIn('LEO only',r.stderr)
    def test_help(self):
        for script in ('rebuild-image.sh','prepare-release.sh'):
            r = subprocess.run(['sh',str(ROOT/script),'--help'],capture_output=True,text=True)
            self.assertEqual(r.returncode,0)
            self.assertIn('nokia-leo',r.stdout)
    def test_edl_cli_without_usb(self):
        # Evaluate the actual parser and loader helpers, without importing USB.
        tree = ast.parse((ROOT/'flash-edl.py').read_text())
        names = {'parse_args','resolve_default_bootloader','resolve_default_loader','DEVICE_LOADERS','DEVICE_LOADER_VARIANTS'}
        nodes = [n for n in tree.body if (isinstance(n,ast.FunctionDef) and n.name in names) or (isinstance(n,ast.Assign) and any(isinstance(t,ast.Name) and t.id in names for t in n.targets))]
        scope = dict(argparse=argparse,os=os,BASE_DIR=str(ROOT),DEFAULT_USB_IO_TIMEOUT_SEC=30)
        exec(compile(ast.Module(body=nodes,type_ignores=[]),'flash-edl.py','exec'),scope)
        parse = scope['parse_args']
        with patch.object(sys,'argv',['flash-edl.py']):
            args=parse(); self.assertEqual(args.device,'nokia-leo'); self.assertTrue(args.no_wipe_system)
        with patch.object(sys,'argv',['flash-edl.py','leo','--wipe-system']):
            self.assertFalse(parse().no_wipe_system)
        for args in (['nokia-sparkler'],['--device','nokia-argon'],['--variant','us']):
            with patch.object(sys,'argv',['flash-edl.py',*args]),contextlib.redirect_stderr(io.StringIO()),self.assertRaises(SystemExit):
                parse()
        self.assertTrue(scope['resolve_default_loader']().endswith('/8k.mbn'))
    def test_device_assets(self):
        dev = ROOT/'devices/nokia-sparkler'
        info = (dev/'deviceinfo.nokia-leo').read_text()
        self.assertIn('deviceinfo_codename="nokia-leo"',info)
        self.assertIn('deviceinfo_arch="armv7"',info)
        self.assertIn('deviceinfo_dtb="qcom-msm8909-nokia-leo"',info)
        dtb = ROOT/'prebuilt/kernel-6.12.1-msm8916/dtbs/qcom-msm8909-nokia-leo.dtb'
        self.assertEqual(dtb.read_bytes()[:4],bytes.fromhex('d00dfeed'))
        self.assertIn(b'nokia,leo\x00',dtb.read_bytes())
        self.assertTrue((dev/'nokia,leo-gc9305-hlt-24-panel.bin').stat().st_size > 0)
        self.assertTrue((ROOT/'bootloader/loaders/8k.mbn').stat().st_size > 0)

if __name__ == '__main__': unittest.main(verbosity=2)
