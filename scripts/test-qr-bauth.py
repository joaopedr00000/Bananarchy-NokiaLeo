#!/usr/bin/env python3
"""Host and static integration tests for qr.so (xqr) and bauth.so (xbauth)."""

import base64
import ctypes
import os
import pathlib
import stat
import subprocess
import sys
import tempfile

BASE = pathlib.Path(__file__).resolve().parent.parent


def fail(msg: str) -> int:
  print(f"[fail] {msg}", file=sys.stderr)
  return 1


def make_qr_matrix(payload: bytes) -> tuple[int, list[int]]:
  qrencode = ctypes.CDLL("libqrencode.so.4")

  class QRcode(ctypes.Structure):
    _fields_ = [
        ("version", ctypes.c_int),
        ("width", ctypes.c_int),
        ("data", ctypes.POINTER(ctypes.c_ubyte)),
    ]

  qrencode.QRcode_encodeData.argtypes = [
      ctypes.c_int,
      ctypes.POINTER(ctypes.c_ubyte),
      ctypes.c_int,
      ctypes.c_int,
  ]
  qrencode.QRcode_encodeData.restype = ctypes.POINTER(QRcode)
  qrencode.QRcode_free.argtypes = [ctypes.POINTER(QRcode)]

  arr = (ctypes.c_ubyte * len(payload)).from_buffer_copy(payload)
  code_p = qrencode.QRcode_encodeData(len(payload), arr, 0, 1)  # EC_M=1
  if not code_p:
    raise RuntimeError("QRcode_encodeData returned NULL")
  try:
    w = code_p.contents.width
    mods = [1 if (code_p.contents.data[i] & 1) else 0 for i in range(w * w)]
    return w, mods
  finally:
    qrencode.QRcode_free(code_p)


def render_gray_qr(
    payload: bytes,
    scale: int = 5,
    border: int = 4,
    fg: int = 0,
    bg: int = 255,
) -> tuple[int, bytes]:
  w, mods = make_qr_matrix(payload)
  img_w = (w + 2 * border) * scale
  buf = bytearray([bg] * (img_w * img_w))
  for y in range(w):
    for x in range(w):
      if mods[y * w + x]:
        for dy in range(scale):
          row_off = ((y + border) * scale + dy) * img_w + (x + border) * scale
          for dx in range(scale):
            buf[row_off + dx] = fg
  return img_w, bytes(buf)


def render_camera_800x600_rgb_ccw(payload: bytes) -> bytes:
  """Render QR into upright 600x800 portrait, then invert 90 deg CW -> raw 800x600 RGB24."""
  img_w, gray = render_gray_qr(payload, scale=6, border=4, fg=12, bg=245)
  portrait = bytearray([235] * (600 * 800))
  ox = (600 - img_w) // 2
  oy = (800 - img_w) // 2
  for y in range(img_w):
    for x in range(img_w):
      portrait[(oy + y) * 600 + (ox + x)] = gray[y * img_w + x]

  # Rotate 90 deg CCW so qr_decode's 90 deg CW rotation restores upright QR:
  # rotY = sx, rotX = 599 - sy -> portrait[rotY * 600 + rotX]
  cam = bytearray(800 * 600 * 3)
  for sy in range(600):
    rot_x = 599 - sy
    for sx in range(800):
      rot_y = sx
      g = portrait[rot_y * 600 + rot_x]
      off = (sy * 800 + sx) * 3
      cam[off] = g
      cam[off + 1] = g
      cam[off + 2] = g
  return bytes(cam)


CPP_HARNESS = r'''
#include "src/dwm-plugins/qr_decode.h"
#include "src/dwm-plugins/bauth_totp.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace bananarchy;

static std::vector<uint8_t> readBinFile(const char* path) {
  std::ifstream f(path, std::ios::binary);
  assert(f.good());
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(f),
                              std::istreambuf_iterator<char>());
}

int main(int argc, char** argv) {
  assert(argc == 7);
  const char* camRgbPath = argv[1];
  const char* invGrayPath = argv[2];
  const char* invDim = argv[3];
  const char* lowGrayPath = argv[4];
  const char* lowDim = argv[5];
  const char* tmpDir = argv[6];

  // 1. Camera 800x600 RGB24 orientation + HTTPS WebUrl classification.
  {
    auto rgb = readBinFile(camRgbPath);
    assert(rgb.size() == 800u * 600u * 3u);
    QrScanner sc;
    std::string decoded;
    bool ok = sc.decodeCamera800x600Rgb(rgb.data(), 100, &decoded);
    assert(ok);
    auto cls = classifyQrPayload(decoded);
    assert(cls.kind == QrPayloadKind::WebUrl);
    assert(cls.actionUrl == "https://bananarchy.org/docs?v=a1220");
    assert(cls.isValidUtf8);
  }

  // 2. Inverted white-on-black dark mode + SmallWebUrl classification.
  {
    auto inv = readBinFile(invGrayPath);
    int w = std::atoi(invDim);
    assert(w > 0 && inv.size() == static_cast<size_t>(w) * w);
    QrScanner sc;
    std::string decoded;
    assert(sc.decodeGray8(inv.data(), w, w, &decoded, false));
    auto cls = classifyQrPayload(decoded);
    assert(cls.kind == QrPayloadKind::SmallWebUrl);
    assert(cls.actionUrl == "gemini://geminiprotocol.net/");
  }

  // 3. Low-contrast + zero-border otpauth://totp/... + parseOtpAuthUri.
  {
    auto low = readBinFile(lowGrayPath);
    int w = std::atoi(lowDim);
    assert(w > 0 && low.size() == static_cast<size_t>(w) * w);
    QrScanner sc;
    std::string decoded;
    assert(sc.decodeGray8(low.data(), w, w, &decoded, true));
    auto cls = classifyQrPayload(decoded);
    assert(cls.kind == QrPayloadKind::OtpAuthUri);
    BAuthEntry e;
    std::string err;
    assert(parseOtpAuthUri(cls.rawData, &e, &err));
    assert(e.issuer == "GitHub");
    assert(e.account == "alice@example.com");
    assert(e.secretBase32 == "JBSWY3DPEHPK3PXP");
    assert(e.algo == TotpAlgo::SHA256);
    assert(e.digits == 8);
    assert(e.period == 30);
    assert(!e.isHotp);
    wipeBAuthEntry(e);
  }

  // 4. RawText, www. promotion, whitespace rejection, and BinaryData hex dump.
  {
    auto wwwCls = classifyQrPayload("  www.kernel.org/doc  \n");
    assert(wwwCls.kind == QrPayloadKind::WebUrl);
    assert(wwwCls.actionUrl == "https://www.kernel.org/doc");

    auto rawCls = classifyQrPayload("Hello Bananarchy!\nLine 2: 240x320");
    assert(rawCls.kind == QrPayloadKind::RawText);
    assert(rawCls.isValidUtf8);

    auto badUrl = classifyQrPayload("https://example.org/a b");
    assert(badUrl.kind == QrPayloadKind::RawText);

    std::string binRaw("\x00\xff""BIN\xfe\x80\x01", 8);
    auto binCls = classifyQrPayload(binRaw);
    assert(binCls.kind == QrPayloadKind::BinaryData);
    assert(!binCls.isValidUtf8);
    assert(binCls.displayText.rfind("Binary payload (8 bytes):", 0) == 0);
  }

  // 5. Official RFC 6238 (SHA1/SHA256/SHA512) & RFC 4226 (HOTP) test vectors.
  {
    BAuthEntry sha1;
    sha1.secretBase32 = "gezd gnBV-gy3t qojq gezd gnbv gy3t qojq";
    sha1.algo = TotpAlgo::SHA1;
    sha1.digits = 8;
    sha1.period = 30;
    std::string code;
    int rem = -1;
    assert(computeOtpCode(sha1, 59, &code, &rem) && code == "94287082" && rem == 1);
    assert(computeOtpCode(sha1, 1111111109LL, &code) && code == "07081804");
    assert(computeOtpCode(sha1, 1234567890LL, &code) && code == "89005924");
    assert(computeOtpCode(sha1, 2000000000LL, &code) && code == "69279037");

    BAuthEntry hotp = sha1;
    hotp.digits = 6;
    hotp.isHotp = true;
    hotp.hotpCounter = 0;
    assert(computeOtpCode(hotp, 0, &code) && code == "755224");
    hotp.hotpCounter = 1;
    assert(computeOtpCode(hotp, 0, &code) && code == "287082");

    BAuthEntry sha256;
    // "12345678901234567890123456789012"
    sha256.secretBase32 = "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQGEZA";
    sha256.algo = TotpAlgo::SHA256;
    sha256.digits = 8;
    sha256.period = 30;
    assert(computeOtpCode(sha256, 59, &code) && code == "46119246");
    assert(computeOtpCode(sha256, 1111111109LL, &code) && code == "68084774");
    assert(computeOtpCode(sha256, 1234567890LL, &code) && code == "91819424");
    assert(computeOtpCode(sha256, 2000000000LL, &code) && code == "90698825");

    BAuthEntry sha512;
    // 64 ASCII bytes: "1234567890" x 6 + "1234"
    sha512.secretBase32 =
        "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQGEZDGNA";
    sha512.algo = TotpAlgo::SHA512;
    sha512.digits = 8;
    sha512.period = 30;
    assert(computeOtpCode(sha512, 59, &code) && code == "90693936");
    assert(computeOtpCode(sha512, 1111111109LL, &code) && code == "25091201");
    assert(computeOtpCode(sha512, 1234567890LL, &code) && code == "93441116");
    assert(computeOtpCode(sha512, 2000000000LL, &code) && code == "38618901");

    std::vector<uint8_t> badKey;
    assert(!base32Decode("ABC189", &badKey));
  }

  // 6. Master PIN != login code enforcement & AES-256-GCM encrypted vault.
  {
    std::string mockHelper = std::string(tmpDir) + "/mock_verify.sh";
    setenv("BANANARCHY_VERIFY_PASSCODE_CMD", mockHelper.c_str(), 1);

    assert(checkPinNotEqualLoginCode("147147") == PinLoginCheck::MatchesLoginCode);
    assert(checkPinNotEqualLoginCode("999999") == PinLoginCheck::MatchesLoginCode);
    assert(checkPinNotEqualLoginCode("2580") == PinLoginCheck::DistinctOk);
    assert(checkPinNotEqualLoginCode("123") == PinLoginCheck::HelperError);

    // Fail-closed when helper fails.
    std::string failFlag = std::string(tmpDir) + "/helper_fail";
    { std::ofstream f(failFlag); f << "1\n"; }
    assert(checkPinNotEqualLoginCode("2580") == PinLoginCheck::HelperError);
    ::unlink(failFlag.c_str());

    std::string vaultPath = std::string(tmpDir) + "/sub/vault.enc";
    std::vector<BAuthEntry> entries;
    BAuthEntry a;
    a.id = "01";
    a.issuer = "GitHub";
    a.account = "alice:colon\tline\n2";
    a.secretBase32 = "JBSWY3DPEHPK3PXP";
    a.algo = TotpAlgo::SHA256;
    a.digits = 8;
    a.period = 30;
    entries.push_back(a);

    assert(saveEncryptedBAuthVault(vaultPath, "2580", entries) == VaultError::Ok);

    struct stat st {};
    assert(::stat(vaultPath.c_str(), &st) == 0);
    assert((st.st_mode & 0777) == 0600);

    auto rawBlob = readBinFile(vaultPath.c_str());
    assert(rawBlob.size() > 56);
    assert(std::memcmp(rawBlob.data(), "BAUTHV01", 8) == 0);
    std::string rawStr(rawBlob.begin(), rawBlob.end());
    assert(rawStr.find("JBSWY3DPEHPK3PXP") == std::string::npos);
    assert(rawStr.find("GitHub") == std::string::npos);
    assert(rawStr.find("alice") == std::string::npos);
    assert(rawStr.find("2580") == std::string::npos);

    std::vector<BAuthEntry> loaded;
    assert(loadEncryptedBAuthVault(vaultPath, "2581", &loaded) == VaultError::WrongPin);
    assert(loaded.empty());

    // Tampering with AAD header, ciphertext, or GCM tag must fail cleanly.
    for (size_t flipPos : {size_t(10), size_t(18), size_t(32), size_t(45), rawBlob.size() - 1}) {
      std::string badPath = std::string(tmpDir) + "/bad_vault.enc";
      auto tampered = rawBlob;
      tampered[flipPos] ^= 0x55;
      std::ofstream out(badPath, std::ios::binary);
      out.write(reinterpret_cast<const char*>(tampered.data()),
                static_cast<std::streamsize>(tampered.size()));
      out.close();
      VaultError te = loadEncryptedBAuthVault(badPath, "2580", &loaded);
      assert(te == VaultError::WrongPin || te == VaultError::Corrupt);
    }

    assert(loadEncryptedBAuthVault(vaultPath, "2580", &loaded) == VaultError::Ok);
    assert(loaded.size() == 1);
    assert(loaded[0].issuer == "GitHub");
    assert(loaded[0].account == "alice:colon\tline\n2");
    assert(loaded[0].secretBase32 == "JBSWY3DPEHPK3PXP");
    assert(loaded[0].algo == TotpAlgo::SHA256);
    assert(loaded[0].digits == 8);
    wipeBAuthEntries(loaded);

    // Re-saving must generate fresh random salt + IV.
    assert(saveEncryptedBAuthVault(vaultPath, "2580", entries) == VaultError::Ok);
    auto rawBlob2 = readBinFile(vaultPath.c_str());
    assert(std::memcmp(rawBlob.data() + 12, rawBlob2.data() + 12, 28) != 0);

    // Pending QR handoff file creates 0600 and shreds/unlinks on consume.
    setenv("XDG_RUNTIME_DIR", tmpDir, 1);
    const std::string uri = "otpauth://totp/Test:u?secret=JBSWY3DPEHPK3PXP";
    assert(writePendingBAuthQrPayload(uri));
    std::string pPath = getPendingBAuthQrPath();
    assert(::stat(pPath.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    std::string got;
    assert(consumePendingBAuthQrPayload(&got) && got == uri);
    assert(::access(pPath.c_str(), F_OK) != 0);
  }

  std::printf("[ok] host QR + BAuth C++ harness passed\n");
  return 0;
}
'''


def check_static_wiring() -> int:
  required_files = [
      BASE / "src/dwm-plugins/qr_decode.h",
      BASE / "src/dwm-plugins/bauth_totp.h",
      BASE / "src/dwm-plugins/qr_plugin.cpp",
      BASE / "src/dwm-plugins/bauth_plugin.cpp",
      BASE / "prebuilt/sxmo-x11/usr/lib/dwm/plugins/qr.so",
      BASE / "prebuilt/sxmo-x11/usr/lib/dwm/plugins/bauth.so",
      BASE / "overlay/rootfs/usr/lib/dwm/plugins/qr.so",
      BASE / "overlay/rootfs/usr/lib/dwm/plugins/bauth.so",
  ]
  for p in required_files:
    if not p.is_file():
      return fail(f"missing required file: {p.relative_to(BASE)}")

  for link_rel in (
      "prebuilt/sxmo-x11/usr/bin/xqr",
      "prebuilt/sxmo-x11/usr/bin/qr",
      "prebuilt/sxmo-x11/usr/bin/xbauth",
      "prebuilt/sxmo-x11/usr/bin/bauth",
      "overlay/rootfs/usr/bin/xqr",
      "overlay/rootfs/usr/bin/qr",
      "overlay/rootfs/usr/bin/xbauth",
      "overlay/rootfs/usr/bin/bauth",
  ):
    lp = BASE / link_rel
    if not lp.is_symlink() or os.readlink(lp) != "dwm-plugin":
      return fail(f"bad plugin symlink: {link_rel}")

  # Verify no shell execution of untrusted QR strings.
  for src_name in ("qr_decode.h", "bauth_totp.h", "qr_plugin.cpp", "bauth_plugin.cpp"):
    txt = (BASE / "src/dwm-plugins" / src_name).read_text(encoding="utf-8")
    for bad in ("std::system", "popen(", "sxmo_urlhandler.sh", "\"/bin/sh\""):
      if bad in txt:
        return fail(f"{src_name} must not call {bad}")

  # Verify target rootfs ships libzbar.so.0 + libcrypto.so.3 when present.
  rootfs_lib = BASE / "rootfs/usr/lib"
  if rootfs_lib.is_dir():
    for libname in ("libzbar.so.0", "libcrypto.so.3"):
      if not (rootfs_lib / libname).exists():
        return fail(f"rootfs/usr/lib missing {libname}")

  runner_txt = (BASE / "src/dwm-plugins/dwm_plugin_runner.c").read_text(encoding="utf-8")
  for tok in ('"xqr"', '"xbauth"', 'strcmp(plugin_name, "bauth") == 0'):
    if tok not in runner_txt:
      return fail(f"dwm_plugin_runner.c missing {tok}")

  dmenu_txt = (BASE / "src/sxmo-dmenu/dmenu.c").read_text(encoding="utf-8")
  for tok in ('"@plugin:qr"', '"@plugin:bauth"', '"xqr.pid"', '"xbauth.pid"'):
    if tok not in dmenu_txt:
      return fail(f"dmenu.c missing {tok}")

  apps_txt = (BASE / "overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_apps.sh").read_text(encoding="utf-8")
  if "xqr" not in apps_txt or "xbauth" not in apps_txt:
    return fail("sxmo_hook_apps.sh missing xqr/xbauth")

  duress_txt = (BASE / "overlay/rootfs/usr/bin/bananarchy-duress-activate").read_text(encoding="utf-8")
  if "bauth" not in duress_txt or "qr" not in duress_txt:
    return fail("bananarchy-duress-activate missing qr/bauth")

  print("[ok] static plugin wiring, symlinks, duress guards, and safety checks passed")
  return 0


def main() -> int:
  if check_static_wiring() != 0:
    return 1

  with tempfile.TemporaryDirectory(prefix="bananarchy-qr-bauth-") as td:
    tmp = pathlib.Path(td)
    harness_cpp = tmp / "harness.cpp"
    harness_bin = tmp / "harness"
    harness_cpp.write_text(CPP_HARNESS, encoding="utf-8")

    # Sanity-check our base64 helper matches the RFC 6238 SHA-256 secret used in C++.
    b32_256 = base64.b32encode(b"12345678901234567890123456789012").decode().rstrip("=")
    assert b32_256 == "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQGEZA", b32_256

    mock_verify = tmp / "mock_verify.sh"
    mock_verify.write_text(
        f"""#!/bin/sh
if [ -f "{tmp}/helper_fail" ]; then
  exit 2
fi
IFS= read -r pin || exit 2
if [ "$pin" = "147147" ]; then
  exit 0
elif [ "$pin" = "999999" ]; then
  exit 10
fi
exit 1
""",
        encoding="utf-8",
    )
    mock_verify.chmod(stat.S_IRWXU)

    cam_rgb_p = tmp / "cam_800x600.rgb"
    cam_rgb_p.write_bytes(render_camera_800x600_rgb_ccw(b"https://bananarchy.org/docs?v=a1220"))

    inv_w, inv_gray = render_gray_qr(
        b"gemini://geminiprotocol.net/", scale=5, border=4, fg=245, bg=10
    )
    inv_p = tmp / "inv.gray"
    inv_p.write_bytes(inv_gray)

    low_w, low_gray = render_gray_qr(
        b"otpauth://totp/GitHub:alice%40example.com?secret=JBSWY3DPEHPK3PXP&issuer=GitHub&algorithm=SHA256&digits=8&period=30",
        scale=3,
        border=0,
        fg=110,
        bg=155,
    )
    low_p = tmp / "low.gray"
    low_p.write_bytes(low_gray)

    comp = subprocess.run(
        [
            "g++",
            "-std=c++20",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{BASE}",
            str(harness_cpp),
            "-lcrypto",
            "-ldl",
            "-o",
            str(harness_bin),
        ],
        capture_output=True,
        text=True,
    )
    if comp.returncode != 0:
      sys.stderr.write(comp.stderr)
      return fail("host C++20 QR + BAuth harness failed to compile")

    run = subprocess.run(
        [
            str(harness_bin),
            str(cam_rgb_p),
            str(inv_p),
            str(inv_w),
            str(low_p),
            str(low_w),
            str(tmp),
        ],
        capture_output=True,
        text=True,
    )
    if run.returncode != 0:
      sys.stdout.write(run.stdout)
      sys.stderr.write(run.stderr)
      return fail(f"host C++20 harness failed with exit code {run.returncode}")
    sys.stdout.write(run.stdout)

  print("[ok] test-qr-bauth: libzbar QR decode, URL/OTP classification, RFC 6238 TOTP, and AES-GCM vault passed")
  return 0


if __name__ == "__main__":
  sys.exit(main())
