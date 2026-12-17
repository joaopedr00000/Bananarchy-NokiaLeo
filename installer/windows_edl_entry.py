"""Entry point for the offline Windows EDL helper."""
import argparse
import binascii
import codecs
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import tempfile
import time
import xml.etree.ElementTree
import usb.util
import runpy
import sys
from pathlib import Path
import usb.core
import libusb_package
import serial
import serial.tools.list_ports

def main():
    if sys.stdout is not None:
        sys.stdout.reconfigure(encoding='utf-8', errors='replace', line_buffering=True, write_through=True)
    backend = libusb_package.get_libusb1_backend()
    if backend is None:
        print('[!] Bundled libusb unavailable; only Qualcomm COM transport may work.')
    original = usb.core.find
    def find(*args, **kwargs):
        if backend is not None:
            kwargs.setdefault("backend", backend)
        return original(*args, **kwargs)
    usb.core.find = find
    root = Path(sys.executable).resolve().parent.parent if getattr(sys, "frozen", False) else Path(__file__).resolve().parents[1]
    script = root / "flash-edl.py"
    sys.argv[0] = str(script)
    sys.path.insert(0, str(root / "vendor" / "edl"))
    runpy.run_path(str(script), run_name="__main__")

if __name__ == "__main__":
    main()
