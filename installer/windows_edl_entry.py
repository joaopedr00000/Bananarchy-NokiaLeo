"""Entry point for the offline Windows EDL helper."""
import functools
import runpy
import sys
from pathlib import Path
import usb.core
import libusb_package

def main():
    backend = libusb_package.get_libusb1_backend()
    if backend is None:
        raise RuntimeError("Bundled libusb is unavailable")
    original = usb.core.find
    def find(*args, **kwargs):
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
