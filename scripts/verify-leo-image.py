#!/usr/bin/env python3
"""Validate the exported LEO images without mounting or running target code."""
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile


def require(condition, message):
    if not condition:
        raise ValueError(message)


def output(*args):
    return subprocess.check_output(args, text=True, stderr=subprocess.STDOUT)


def check_android(path, dtb=None):
    data = path.read_bytes()
    magic, kernel, _, ramdisk, _, second, _, _, page = struct.unpack_from("<8s8I", data)
    require(magic == b"ANDROID!" and page == 2048, f"{path}: invalid Android header")
    require(kernel and ramdisk, f"{path}: empty kernel or ramdisk")
    end = page + sum((n + page - 1) // page * page for n in (kernel, ramdisk, second))
    require(end <= len(data), f"{path}: truncated payload")
    if dtb:
        require(dtb in data[page:page + kernel], "LEO DTB missing from boot kernel")
    print(f"[ok] {path}: kernel={kernel}, ramdisk={ramdisk}, page={page}")


def check_mode(fs, path, uid, gid, mode):
    info = output("debugfs", "-R", f"stat {path}", fs)
    owner = re.search(r"User:\s*(\d+)\s+Group:\s*(\d+)", info)
    bits = re.search(r"Mode:\s*([0-7]+)", info)
    require(owner and bits and tuple(map(int, owner.groups())) == (uid, gid)
            and int(bits[1], 8) == mode, f"{path}: unexpected metadata\n{info}")
    print(f"[ok] {path}: {uid}:{gid} {mode:04o}")


def compare(fs, path, reference, tmp):
    dest = tmp / Path(path).name
    output("debugfs", "-R", f"dump {path} {dest}", fs)
    data = dest.read_bytes()
    require(data and data == reference.read_bytes(), f"{path} differs from {reference}")
    print(f"[ok] {path}: {hashlib.sha256(data).hexdigest()}")
    return dest


def main():
    raw = Path("images/bananarchy-nokia-leo.img")
    boot = Path("images/boot-bananarchy-nokia-leo.img")
    dtb = Path("prebuilt/kernel-6.12.1-msm8916/dtbs/qcom-msm8909-nokia-leo.dtb")
    require(output("fdtget", "-t", "s", dtb, "/", "model").strip() == "Nokia 6300 4G",
            "unexpected DTB model")
    check_android(boot, dtb.read_bytes())
    check_android(Path("bootloader/lk2nd-msm8909.img"))
    subprocess.run(["sfdisk", "--verify", raw], check=True)
    table = json.loads(output("sfdisk", "--json", raw))["partitiontable"]
    print(table)
    first, second = table["partitions"]
    with raw.open("rb") as stream:
        stream.seek(510)
        require(stream.read(2) == b"\x55\xaa", "bad MBR signature")
    require(table["label"] == "dos" and table["sectorsize"] == 512
            and first["type"] == second["type"] == "83" and first["bootable"]
            and first["start"] == 2048 and first["size"] == 256 * 2048
            and second["start"] == first["start"] + first["size"]
            and (second["start"] + second["size"]) * 512 == raw.stat().st_size,
            "unexpected LEO partition layout")
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        bootfs, root = tmp / "boot.ext2", tmp / "root.ext4"
        for part, fs, label in [(first, bootfs, "pmOS_boot"), (second, root, "pmOS_root")]:
            subprocess.run(["dd", f"if={raw}", f"of={fs}", "bs=1M", "status=none",
                            f"skip={part['start'] * 512}B", f"count={part['size'] * 512}B",
                            "conv=sparse"], check=True)
            subprocess.run(["e2fsck", "-fn", fs], check=True)
            require(output("e2label", fs).strip() == label, f"bad label for {fs}")
        compare(bootfs, "/" + dtb.name, dtb, tmp)
        compare(bootfs, "/boot.img", boot, tmp)
        module = "msm8905-cam.ko.zst"
        camera = compare(root, "/lib/modules/6.12.1-msm8916/kernel/drivers/media/platform/qcom/camss/" + module,
                         dtb.parent.parent / "camera" / module, tmp)
        driver = subprocess.check_output(["zstd", "-dc", camera])
        require(driver == (dtb.parent.parent / "camera/msm8905-cam.ko").read_bytes()
                and driver[18:20] == b"\x28\x00" and b"vermagic=6.12.1-msm8916 " in driver
                and all(name in driver for name in (b"bf20a1_init_regs", b"gc030a_init_regs")),
                "wrong ARM camera module or missing VGA mode tables")
        for path in ("/usr/bin/remedy", "/usr/share/freej2me/freej2me.jar"):
            compare(root, path, Path("prebuilt/games" + path), tmp)
        check_mode(root, "/usr/bin/remedy", 0, 0, 0o755)
        check_mode(root, "/usr/lib/jvm/java-1.8-openjdk/bin/java", 0, 0, 0o755)
        plugin = "/usr/lib/dwm/plugins/dmenu.so"
        elf = compare(root, plugin, Path("prebuilt/sxmo-x11" + plugin), tmp)
        require(elf.read_bytes()[:5] == b"\x7fELF\x01" and
                re.search(r"Tag_CPU_arch: v7\b", output("readelf", "-A", elf))
                and b"@toggle:leo_wifi" in elf.read_bytes(), "wrong ARMv7 dmenu")
        compare(root, "/usr/bin/dwm", Path("prebuilt/sxmo-x11/usr/bin/dwm"), tmp)
        catalog = "/usr/share/locale/pt_BR/LC_MESSAGES/bananarchy.mo"
        compare(root, catalog, Path("prebuilt/i18n" + catalog), tmp)
        for path in [plugin, "/usr/bin/dwm", "/etc/local.d/11-leo-cpu-governor.start",
                     "/usr/bin/leo-cpu-governor.sh", "/usr/bin/leo-cpu-governor-menu.sh",
                     "/usr/bin/leo-apn.py", "/usr/bin/leo-wifi-check.sh", "/usr/bin/leo-tasks.py",
                     "/usr/bin/leo-app-install.sh", "/usr/bin/leo-app-store.sh",
                     "/usr/bin/leo-torch-toggle.sh", "/usr/bin/bananarchy-imsd"]:
            check_mode(root, path, 0, 0, 0o755)
        for tool in ["sudo", "doas", "bananarchy-engmenu-exec"]:
            check_mode(root, "/usr/bin/" + tool, 0, 0, 0o4755)
        check_mode(root, "/etc/shadow", 0, 42, 0o640)
        check_mode(root, "/etc/doas.d/50-sxmo.conf", 0, 0, 0o600)
        check_mode(root, "/usr/lib/NetworkManager/system-connections/USB_Networking.nmconnection",
                   0, 0, 0o600)
        check_mode(root, "/home/user/.config/bananarchy/locale.conf", 10000, 10000, 0o644)
        check_mode(root, "/var/lib/tor", 109, 114, 0o700)
        check_mode(root, "/var/lib/chrony", 101, 102, 0o750)
        check_mode(root, "/tmp", 0, 0, 0o1777)


if __name__ == "__main__":
    main()
