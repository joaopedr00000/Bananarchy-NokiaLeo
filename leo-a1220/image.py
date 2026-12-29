"""Apply the LEO overlay to an exact copy of the official a1220 archive in WSL."""
import hashlib
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import zipfile

BASE = "bananarchy-nokia-leo-a1220-nelson-experimental"
SOURCE = "ded191b1d984c5598b169564bae22027185547120768cdb9fc910d3770b04ee8"
DTB = "qcom-msm8909-nokia-leo.dtb"
ROOT_OFFSET = 257 * 1024**2
FORK = Path(__file__).resolve().parents[1]
BIN = FORK / "overlay/rootfs/usr/bin"


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def debug(fs, cmd, write=False):
    return subprocess.check_output(["debugfs", *(["-w"] if write else []),
                                    "-R", cmd, fs], stderr=subprocess.STDOUT, text=True)


def dump(fs, name):
    f = Path("verify.bin")
    f.unlink(missing_ok=True)
    debug(fs, f"dump {name} {f}")
    return f.read_bytes()


def put(fs, name, data, mode="0755", uid=0):
    stat = debug(fs, "stat " + name)
    if "Inode:" in stat:
        assert "Type: regular" in stat and "Links: 1 " in stat, stat
        debug(fs, "rm " + name, True)
    Path("payload").write_bytes(data)
    debug(fs, "write payload " + name, True)
    for field, value in [("mode", "010" + mode), ("uid", uid), ("gid", uid)]:
        debug(fs, f"set_inode_field {name} {field} {value}", True)
    stat = debug(fs, "stat " + name)
    assert "Mode:  " + mode in stat and int(stat.split("User:")[1].split()[0]) == uid, stat
    assert dump(fs, name) == data, name
    print(fs, name, hashlib.sha256(data).hexdigest(), flush=True)


def boot_id(img):
    # Android boot header v0: each payload followed by its little-endian size.
    page, version = struct.unpack_from("<II", img, 36)
    assert img[:8] == b"ANDROID!" and page == 2048 and version == 0
    pos = page
    h = hashlib.sha1()
    for offset in (8, 16, 24):
        size, = struct.unpack_from("<I", img, offset)
        h.update(img[pos:pos+size])
        h.update(img[offset:offset+4])
        pos += (size + page - 1) // page * page
    return h.digest()


def patch_boot(path):
    old = dump("boot", "/" + DTB)
    new = old
    for a, b in [(0x100008b, 0x1000043), (0x301000e, 0x3010044), (0x10501be, 0x1050057)]:
        key = struct.pack(">I", a)
        assert new.count(key) == 1
        new = new.replace(key, struct.pack(">I", b))
    img = path.read_bytes()
    assert img == dump("boot", "/boot.img") and img.count(old) == 1
    assert img[576:596] == boot_id(img)
    assert img[2048:img.index(old)] == dump("boot", "/vmlinuz")
    img = img.replace(old, new)
    img = img[:576] + boot_id(img) + img[596:]
    assert img[576:596] == boot_id(img)
    for folder in ["/", "/dtbs/"]:
        assert dump("boot", folder + DTB) == old
        put("boot", folder + DTB, new, "0644")
    put("boot", "/boot.img", img, "0644")
    path.write_bytes(img)


def patch_root():
    put("root", "/usr/bin/dwm", Path("out/dwm").read_bytes())
    for plugin in "dmenu networks locale sms calllog contacts dialer files modem themes".split():
        put("root", "/usr/lib/dwm/plugins/" + plugin + ".so", Path("out", plugin + ".so").read_bytes())
    for name in ["leo-tasks.py", "leo-apn.py", "leo-torch-toggle.sh", "leo-home-keys.sh",
                 "leo-app-store.sh", "leo-app-install.sh", "leo-cpu-governor.sh",
                 "leo-cpu-governor-menu.sh", "leo-manual-time.sh"]:
        put("root", "/usr/bin/" + name, (BIN / name).read_text().encode())
    hooks = ["/etc/local.d/10-power-save.start", "/usr/bin/bananarchy-display-power-sync",
             "/usr/bin/sxmo_wm.sh", "/usr/share/sxmo/default_hooks/sxmo_hook_battery.sh",
             "/usr/bin/bananarchy-time-sync.sh", "/usr/libexec/msm-modem-uim-selection"]
    for name in hooks:
        put("root", name, Path("official/overlay/rootfs" + name).read_bytes())
    boot_hook = "/etc/local.d/11-leo-cpu-governor.start"
    put("root", boot_hook, (FORK / ("overlay/rootfs" + boot_hook)).read_text().encode())
    put("root", "/etc/doas.d/60-leo.conf",
        b"permit nopass :wheel as root cmd /usr/bin/leo-cpu-governor.sh\n"
        b"permit nopass :wheel as root cmd /usr/bin/leo-app-install.sh\n", "0600")
    put("root", "/usr/bin/15-leo-cell",
        (FORK / "leo-a1220/15-leo-cell").read_text().encode())
    put("root", "/etc/udev/rules.d/87-leo-cell.rules",
        b'ACTION=="add", SUBSYSTEM=="net", KERNEL=="wwan*|rmnet*|bam-dmux*|ppp*|usb_rmnet*", RUN+="/usr/bin/15-leo-cell %k"\n',
        "0644")
    put("root", "/usr/bin/leo-cell-route.sh", (FORK / "leo-a1220/leo-cell-route.sh").read_text().encode())
    loc = "/usr/share/locale/pt_BR"
    for folder in [loc, loc + "/LC_MESSAGES"]:
        debug("root", "mkdir " + folder, True)
        debug("root", "set_inode_field " + folder + " mode 040755", True)
    put("root", loc + "/LC_MESSAGES/bananarchy.mo", Path("out/bananarchy.mo").read_bytes(), "0644")
    for folder, owner in [("/etc/bananarchy/", 0), ("/home/user/.config/bananarchy/", 10000)]:
        put("root", folder + "locale.conf", b"locale=pt_BR\n", "0644", owner)
        put("root", folder + "locale.env",
            b"LANG=pt_BR.UTF-8\nLC_MESSAGES=pt_BR.UTF-8\nLC_TIME=pt_BR.UTF-8\nLC_NUMERIC=C\n",
            "0644", owner)


def main():
    if not __debug__:
        raise RuntimeError("Run without -O")
    archive = Path(sys.argv[1]).resolve()
    dest = archive.with_name("bananarchy-leo-a1220-ptBR-atalhos-4G.zip")
    assert digest(archive) == SOURCE
    assert not dest.exists(), dest
    with zipfile.ZipFile(archive) as z:
        z.extractall("stage")
    folder = Path("stage", BASE)
    disk = folder / "bananarchy-nokia-leo.img"
    with disk.open("rb") as f:
        f.seek(1024**2)
        with open("boot", "wb") as out:
            for _ in range(256):
                out.write(f.read(1024**2))
        with open("root", "wb") as out:
            shutil.copyfileobj(f, out)
    patch_boot(folder / "boot-bananarchy-nokia-leo.img")
    patch_root()
    with disk.open("r+b") as f:
        for fs, offset in [("boot", 1024**2), ("root", ROOT_OFFSET)]:
            subprocess.run(["e2fsck", "-fn", fs], check=True)
            f.seek(offset)
            with open(fs, "rb") as src:
                shutil.copyfileobj(src, f)
    assert disk.stat().st_size == 1641021440
    tmp = Path("result.zip")
    with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED, compresslevel=3) as z:
        for img in sorted(folder.glob("*.img")):
            z.write(img, BASE + "/" + img.name)
            print(img.name, digest(img))
    with zipfile.ZipFile(tmp) as z:
        assert len(z.namelist()) == 3 and z.testzip() is None
    shutil.copyfile(tmp, dest)
    sha = digest(tmp)
    assert digest(dest) == sha
    dest.with_suffix(".zip.sha256").write_text(f"{sha}  {dest.name}\n")
    print(sha, dest)


if __name__ == "__main__":
    main()
