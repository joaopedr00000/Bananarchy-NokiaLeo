#!/usr/bin/env python3
"""Import only upstream changes verified against the user's supplied ZIP.
Never replace LEO device trees, installer, key bindings, or network settings.
"""
import hashlib
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
REV = "b8e5f117550a50651837c13056666a4e54887d9d"
MANIFEST = """58b15b21ffcc01cfca9df1d4e89f46e8f6e9305c07badb898c0f5da422d601e5 patches/kernel/0019-msm8909-pm8909-uim-ldo-keep.patch
1979c3ce95f6bc0a7870be2837504c05746afee7d915ed6d14cf1696da3043a3 devices/common-msm8909/msm-modem-uim-selection
79fc39405242693c7ea6fc5c048ccb18253470ca7af8dc4a9236c5333a09d965 overlay/rootfs/usr/libexec/msm-modem-uim-selection
6f4712f936ffbc03b5d71d9723d5687fd77f18e936fc9e7cc54d2064a4f19150 scripts/build-kernel-audio.sh
33be28d8906b5e6452bf398fe56c3c4ec1c9d7edbef95713658a7a8dd82c1b04 scripts/test-lte-mobile-data.py
59d9be3f18280ccc06ea1f0c1405fd7bb29d5211cde7550abac0421d070d67fe src/dwm-plugins/modem_plugin.cpp
b2de84da8896dda9c3ca72a8f16cd40728a585eba4dfee811f6251d08f21136b prebuilt/kernel-6.12.1-msm8916/vmlinuz
706e1a0d9e1f665def9b7049e356f4d93a140eb4feabafbbf8a4496d2eb4e8ec prebuilt/kernel-6.12.1-msm8916/System.map
b2de84da8896dda9c3ca72a8f16cd40728a585eba4dfee811f6251d08f21136b overlay/rootfs/boot/vmlinuz
706e1a0d9e1f665def9b7049e356f4d93a140eb4feabafbbf8a4496d2eb4e8ec overlay/rootfs/boot/System.map"""
def main():
    archive = Path(sys.argv[1])
    with zipfile.ZipFile(archive) as z:
        pending = []
        for line in MANIFEST.splitlines():
            digest, path = line.split(" ", 1)
            matches = [n for n in z.namelist() if n.endswith("/" + path)]
            if len(matches) != 1:
                raise RuntimeError("missing or ambiguous upstream asset: " + path)
            payload = z.read(matches[0])
            if hashlib.sha256(payload).hexdigest() != digest:
                raise RuntimeError("upstream SHA256 mismatch: " + path)
            pending.append((path, payload))
        for path, payload in pending:
            dst = ROOT / path
            dst.parent.mkdir(parents=True, exist_ok=True)
            if path == "overlay/rootfs/usr/libexec/msm-modem-uim-selection":
                # systemd-notify exists on CI hosts even outside a systemd unit.
                # Never let its optional notification override the real boot result.
                old = b'if command -v systemd-notify >/dev/null 2>&1; then'
                new = b'if [ -n "${NOTIFY_SOCKET:-}" ] && command -v systemd-notify >/dev/null 2>&1; then'
                if old not in payload:
                    raise RuntimeError("upstream notification anchor changed: " + path)
                payload = payload.replace(old, new)
                payload = payload.replace(b"trap '[ $? -eq 0 ] && systemd-notify --ready' EXIT",
                                          b"trap 'rc=$?; if [ \"$rc\" -eq 0 ]; then systemd-notify --ready || true; fi; exit \"$rc\"' EXIT")
            dst.write_bytes(payload)
            print("Verified upstream:", path)
    print("Imported", REV)
if __name__ == "__main__":
    main()
