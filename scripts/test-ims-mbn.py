#!/usr/bin/env python3
# Offline host verification for Qualcomm ELF32 MCFG (.mbn) parser,
# profile store, PLMN auto-matching, and duress blocking in bananarchy-imsctl.

import hashlib
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

BASE_DIR = Path(__file__).resolve().parents[1]
IMSCTL_SRC = BASE_DIR / "src/bananarchy-daemons/bananarchy-imsctl.c"
INC_DIR = BASE_DIR / "src/bananarchy-daemons"


def build_synthetic_mbn(config_type=1, desc="Telia_SE-Commercial", version=(5, 1, 1, 1),
                        plmns=((240, 1), (240, 5)), include_ims_nv=True):
  # Build MCFG_TRL TLVs
  trl_body = bytearray()
  trl_body += struct.pack("<BH", 0x00, 2) + struct.pack("<H", 3)
  desc_b = desc.encode("ascii") + b"\x00"
  trl_body += struct.pack("<BH", 0x01, len(desc_b)) + desc_b
  ver_u32 = ((version[0] & 0xFF) << 24) | ((version[1] & 0xFF) << 16) | ((version[2] & 0xFF) << 8) | (version[3] & 0xFF)
  trl_body += struct.pack("<BH", 0x02, 4) + struct.pack("<I", ver_u32)
  plmn_b = bytearray([0x00, len(plmns)])
  for mcc, mnc in plmns:
    plmn_b += struct.pack("<HH", mcc, mnc)
  trl_body += struct.pack("<BH", 0x03, len(plmn_b)) + plmn_b
  trl = b"MCFG_TRL" + struct.pack("<H", len(trl_body)) + trl_body

  items = bytearray()
  num_items = 1
  if include_ims_nv:
    nv_payload = struct.pack("<IB", 67218, 1)
    items += struct.pack("<IBBH", 8 + len(nv_payload), 1, 0, 0) + nv_payload
    efs_path = b"/nv/item_files/ims/qp_ims_reg_config\x00\x01"
    items += struct.pack("<IBBH", 8 + len(efs_path), 2, 0, 0) + efs_path
    num_items += 2
  items += struct.pack("<IBBH", 8 + len(trl), 10, 0, 0) + trl

  mcfg = b"MCFG" + struct.pack("<HHII", 3, config_type, num_items, 0) + items

  # Minimal ELF32 LE container with 1 PT_LOAD header
  ehdr_sz = 52
  phdr_sz = 32
  seg_off = ehdr_sz + phdr_sz
  ehdr = (
    b"\x7fELF\x01\x01\x01" + b"\x00" * 9 +
    struct.pack("<HHIIIIIHHHHHH", 2, 40, 1, 0, ehdr_sz, 0, 0, ehdr_sz, phdr_sz, 1, 0, 0, 0)
  )
  phdr = struct.pack("<IIIIIIII", 1, seg_off, 0, 0, len(mcfg), len(mcfg), 4, 4)
  return ehdr + phdr + mcfg


def _pack_qcom_nvfile(efs_path: bytes, data: bytes) -> bytes:
  path_z = efs_path.rstrip(b"\x00") + b"\x00"
  body = struct.pack("<HH", 1, len(path_z)) + path_z + struct.pack("<HH", 2, len(data)) + data
  return struct.pack("<IBBH", 8 + len(body), 2, 0, 0) + body


def build_qcom_mbn(config_type=1, desc="VoLTE-CU", version=(8, 1, 21, 97),
                   op2_plmn=(460, 1), mnoid_plmns=((460, 1), (460, 6), (460, 9)),
                   mnoid_flags=0, trl_flags=4, ims_enable=1, extra_ims_efs=True):
  ver_u32 = ((version[0] & 0xFF) << 24) | ((version[1] & 0xFF) << 16) | \
            ((version[2] & 0xFF) << 8) | (version[3] & 0xFF)
  trl_tlvs = bytearray()
  trl_tlvs += struct.pack("<BH", 0x00, 2) + b"\x00\x01"
  trl_tlvs += struct.pack("<BH", 0x01, 4) + struct.pack("<I", ver_u32)
  if op2_plmn is not None:
    trl_tlvs += struct.pack("<BH", 0x02, 4) + struct.pack("<HH", op2_plmn[0], op2_plmn[1])
  desc_b = desc.encode("ascii")
  trl_tlvs += struct.pack("<BH", 0x03, len(desc_b)) + desc_b
  trl_tlvs += struct.pack("<BH", 0x05, 4) + struct.pack("<I", ver_u32)
  plmn_b = bytearray([mnoid_flags & 0xFF, len(mnoid_plmns) & 0xFF])
  for mcc, mnc in mnoid_plmns:
    plmn_b += struct.pack("<HH", mcc, mnc)
  trl_tlvs += struct.pack("<BH", 0x06, len(plmn_b)) + plmn_b
  trl_tlvs += struct.pack("<BH", 0x07, 4) + struct.pack("<I", trl_flags)
  trl_tlvs += struct.pack("<BH", 0x09, 0)

  clen = 8 + len(trl_tlvs)
  trl_payload = struct.pack("<HH", 0x00A1, clen) + b"MCFG_TRL" + trl_tlvs + (b"\x00" * 4)
  trl_item = struct.pack("<IBBH", 8 + len(trl_payload), 10, 0, 0) + trl_payload

  items = bytearray()
  num_items = 1
  if ims_enable is not None:
    items += _pack_qcom_nvfile(b"/nv/item_files/ims/IMS_enable", bytes([7, 1 if ims_enable else 0]))
    num_items += 1
  if extra_ims_efs:
    items += _pack_qcom_nvfile(b"/nv/item_files/ims/IMSVoiceDynamicConfig", b"\x07\x00audio\x00")
    items += _pack_qcom_nvfile(b"/nv/item_files/ims/IMSRegistrationConfig", b"\x07\x01")
    num_items += 2
  items += trl_item

  mcfg = b"MCFG" + struct.pack("<HHIHHHH", 3, config_type, num_items, 0, 0, 4995, 4) + \
         struct.pack("<I", ver_u32) + items
  ehdr_sz = 52
  phdr_sz = 32
  seg_off = ehdr_sz + phdr_sz
  ehdr = (
    b"\x7fELF\x01\x01\x01" + b"\x00" * 9 +
    struct.pack("<HHIIIIIHHHHHH", 2, 40, 1, 0, ehdr_sz, 0, 0, ehdr_sz, phdr_sz, 1, 0, 0, 0)
  )
  phdr = struct.pack("<IIIIIIII", 1, seg_off, 0, 0, len(mcfg), len(mcfg), 4, 4)
  return ehdr + phdr + mcfg


def fail(msg):
  print(f"[FAIL] {msg}", file=sys.stderr)
  return 1


def main():
  with tempfile.TemporaryDirectory(prefix="bananarchy-mbn-test-") as td:
    tmp = Path(td)
    bin_path = tmp / "bananarchy-imsctl"
    subprocess.run(
      ["gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
       f"-I{INC_DIR}", str(IMSCTL_SRC), "-o", str(bin_path)],
      check=True
    )

    conf_path = tmp / "ims.conf"
    state_dir = tmp / "state"
    lib_dir = tmp / "lib"
    prof_dir = lib_dir / "profiles"
    duress_flag = tmp / "duress_mode"

    env = os.environ.copy()
    env.update({
      "BANANARCHY_IMS_CONF_PATH": str(conf_path),
      "BANANARCHY_IMS_STATE_DIR": str(state_dir),
      "BANANARCHY_IMS_LIB_DIR": str(lib_dir),
      "BANANARCHY_IMS_PROFILES_DIR": str(prof_dir),
      "BANANARCHY_DURESS_FLAG_PATH": str(duress_flag),
    })

    # 1. Inspect valid SW MCFG
    sw_bytes = build_synthetic_mbn(config_type=1, desc="Telia_SE-VoLTE", plmns=((240, 1), (240, 5)))
    sw_path = tmp / "telia_se_sw.mbn"
    sw_path.write_bytes(sw_bytes)
    expected_id = "ba_" + hashlib.sha1(sw_bytes).hexdigest()[:16]

    r = subprocess.run([str(bin_path), "profile", "inspect", str(sw_path)],
                       env=env, capture_output=True, text=True, check=True)
    if f"ID={expected_id}" not in r.stdout or "CONFIG_TYPE=SW" not in r.stdout or \
       "IMS_CAPABLE=1" not in r.stdout or "PLMNS=240-01,240-05" not in r.stdout:
      return fail(f"unexpected inspect output:\n{r.stdout}")

    # 2. Reject HW MCFG on install
    hw_path = tmp / "bad_hw.mbn"
    hw_path.write_bytes(build_synthetic_mbn(config_type=0, desc="HW_Config"))
    r = subprocess.run([str(bin_path), "profile", "install", str(hw_path)],
                       env=env, capture_output=True, text=True)
    if r.returncode == 0:
      return fail("HW MCFG (config_type=0) must be rejected by profile install")

    # 3. Reject corrupted / truncated ELF
    bad_path = tmp / "corrupt.mbn"
    bad_path.write_bytes(b"\x7fELF\x01\x01\x01" + b"\x00" * 100)
    r = subprocess.run([str(bin_path), "profile", "install", str(bad_path)],
                       env=env, capture_output=True, text=True)
    if r.returncode == 0:
      return fail("corrupted ELF without MCFG segment must be rejected")

    # 4. Install + activate SW MCFG and verify list --tsv & config
    r = subprocess.run([str(bin_path), "profile", "install", str(sw_path), "--activate"],
                       env=env, capture_output=True, text=True, check=True)
    if f"INSTALLED={expected_id}" not in r.stdout or "ACTIVATED=1" not in r.stdout:
      return fail(f"install output mismatch: {r.stdout}")
    if not (prof_dir / f"{expected_id}.mbn").is_file():
      return fail("installed .mbn file missing in store")

    r = subprocess.run([str(bin_path), "profile", "list", "--tsv"],
                       env=env, capture_output=True, text=True, check=True)
    if f"{expected_id}\t1\tSW\t1\t5.1.1.1\t240-01,240-05\tTelia_SE-VoLTE" not in r.stdout:
      return fail(f"profile list --tsv mismatch:\n{r.stdout}")

    # 5. PLMN auto-match (clear active_mbn first, then auto-match 240-05)
    subprocess.run([str(bin_path), "profile", "reset-default"], env=env, check=True)
    match_env = env.copy()
    match_env["BANANARCHY_MOCK_MCC"] = "240"
    match_env["BANANARCHY_MOCK_MNC"] = "05"
    r = subprocess.run([str(bin_path), "auto-match"], env=match_env, capture_output=True, text=True, check=True)
    if f"MATCHED={expected_id}" not in r.stdout:
      return fail(f"auto-match failed for PLMN 240-05: {r.stdout}")

    # 6. Settings validation & duress blocking
    subprocess.run([str(bin_path), "set", "volte_mode", "auto"], env=env, check=True)
    r = subprocess.run([str(bin_path), "get", "volte_mode"], env=env, capture_output=True, text=True, check=True)
    if r.stdout.strip() != "auto":
      return fail(f"expected volte_mode=auto, got {r.stdout.strip()}")

    r = subprocess.run([str(bin_path), "set", "volte_mode", "bogus"], env=env, capture_output=True, text=True)
    if r.returncode == 0:
      return fail("invalid volte_mode must fail")

    duress_flag.write_text("1\n")
    r = subprocess.run([str(bin_path), "set", "volte_mode", "on"], env=env, capture_output=True, text=True)
    if r.returncode == 0:
      return fail("mutating imsctl set must be blocked in duress mode")
    r = subprocess.run([str(bin_path), "profile", "remove", expected_id], env=env, capture_output=True, text=True)
    if r.returncode == 0:
      return fail("mutating imsctl profile remove must be blocked in duress mode")
    duress_flag.unlink()

    subprocess.run([str(bin_path), "profile", "remove", expected_id], env=env, check=True)
    if (prof_dir / f"{expected_id}.mbn").exists():
      return fail("removed .mbn still exists")

    # 7. Real Qualcomm 24-byte MCFG + 0x00A1 MCFG_TRL parsing + firmware tree auto-match (460-01)
    cu_volte_bytes = build_qcom_mbn(
      desc="VoLTE-CU", op2_plmn=(460, 1),
      mnoid_plmns=((460, 1), (460, 6), (460, 9)),
      trl_flags=4, ims_enable=1, extra_ims_efs=True
    )
    cu_volte_id = "ba_" + hashlib.sha1(cu_volte_bytes).hexdigest()[:16]
    cmcc_decoy_bytes = build_qcom_mbn(
      desc="Volte_OpenMkt-Commercial-CMCC", op2_plmn=(460, 1),
      mnoid_plmns=((460, 0), (460, 2)),
      trl_flags=4, ims_enable=1, extra_ims_efs=True
    )
    cu_openmkt_bytes = build_qcom_mbn(
      desc="OpenMkt-Commercial-CU", op2_plmn=(460, 1),
      mnoid_plmns=((460, 1), (460, 6), (460, 9)),
      trl_flags=0, ims_enable=0, extra_ims_efs=False
    )
    cu_subsidiz_bytes = build_qcom_mbn(
      desc="Subsidized-Commercial-CU", op2_plmn=(460, 1),
      mnoid_plmns=((460, 1), (460, 9)),
      trl_flags=2, ims_enable=1, extra_ims_efs=False
    )
    cu_lab_bytes = build_qcom_mbn(
      desc="Test-Lab-CU", op2_plmn=(460, 1),
      mnoid_plmns=((460, 1), (460, 9)),
      trl_flags=8, ims_enable=1, extra_ims_efs=True
    )

    fw_root = tmp / "modem_fw"
    fw_files = {
      "generic/china/cmcc/commerci/volte_op/mcfg_sw.mbn": cmcc_decoy_bytes,
      "generic/china/cu/commerci/openmkt/mcfg_sw.mbn": cu_openmkt_bytes,
      "generic/china/cu/commerci/subsidiz/mcfg_sw.mbn": cu_subsidiz_bytes,
      "generic/china/cu/lab/test/mcfg_sw.mbn": cu_lab_bytes,
      "generic/china/cu/commerci/volte/mcfg_sw.mbn": cu_volte_bytes,
    }
    for rel, content in fw_files.items():
      p = fw_root / rel
      p.parent.mkdir(parents=True, exist_ok=True)
      p.write_bytes(content)

    # Verify inspect on VoLTE-CU, CMCC (op2 must NOT leak 460-01 into PLMNS), and CU OpenMkt (ims=0)
    r = subprocess.run([str(bin_path), "profile", "inspect",
                        str(fw_root / "generic/china/cu/commerci/volte/mcfg_sw.mbn")],
                       env=env, capture_output=True, text=True, check=True)
    if f"ID={cu_volte_id}" not in r.stdout or "DESCRIPTION=VoLTE-CU" not in r.stdout or \
       "VERSION=8.1.21.97" not in r.stdout or "IMS_CAPABLE=1" not in r.stdout or \
       "TRL_FLAGS=0x4" not in r.stdout or "PLMNS=460-01,460-06,460-09" not in r.stdout:
      return fail(f"unexpected real QCOM CU VoLTE inspect output:\n{r.stdout}")

    r = subprocess.run([str(bin_path), "profile", "inspect",
                        str(fw_root / "generic/china/cmcc/commerci/volte_op/mcfg_sw.mbn")],
                       env=env, capture_output=True, text=True, check=True)
    if "460-01" in r.stdout or "PLMNS=460-00,460-02" not in r.stdout:
      return fail(f"CMCC op2=(460,1) must not pollute PLMNS:\n{r.stdout}")

    r = subprocess.run([str(bin_path), "profile", "inspect",
                        str(fw_root / "generic/china/cu/commerci/openmkt/mcfg_sw.mbn")],
                       env=env, capture_output=True, text=True, check=True)
    if "IMS_CAPABLE=0" not in r.stdout:
      return fail(f"CU OpenMkt with IMS_enable=0 must report IMS_CAPABLE=0:\n{r.stdout}")

    # Verify auto-match discovers & installs VoLTE-CU from firmware tree when profile store is empty
    fw_lib = tmp / "fw_lib"
    fw_prof = fw_lib / "profiles"
    fw_conf = tmp / "fw_ims.conf"
    fw_env = env.copy()
    fw_env.update({
      "BANANARCHY_IMS_CONF_PATH": str(fw_conf),
      "BANANARCHY_IMS_LIB_DIR": str(fw_lib),
      "BANANARCHY_IMS_PROFILES_DIR": str(fw_prof),
      "BANANARCHY_IMS_FIRMWARE_DIRS": str(fw_root),
      "BANANARCHY_MOCK_MCC": "460",
      "BANANARCHY_MOCK_MNC": "01",
    })
    r = subprocess.run([str(bin_path), "auto-match"], env=fw_env, capture_output=True, text=True, check=True)
    if f"MATCHED={cu_volte_id}" not in r.stdout or not (fw_prof / f"{cu_volte_id}.mbn").is_file():
      return fail(f"firmware auto-match failed to pick & install VoLTE-CU: {r.stdout}")
    r = subprocess.run([str(bin_path), "profile", "list", "--tsv"],
                       env=fw_env, capture_output=True, text=True, check=True)
    lines = r.stdout.strip().splitlines()
    if len(lines) != 1 or not lines[0].startswith(f"{cu_volte_id}\t1\tSW\t1\t8.1.21.97\t460-01,460-06,460-09\tVoLTE-CU"):
      return fail(f"unexpected installed profile list after firmware auto-match:\n{r.stdout}")

  print("[ok] test-ims-mbn: ELF32 MCFG parser, QCOM MCFG_TRL, firmware scoring/install, PLMN match & duress guards")
  return 0


if __name__ == "__main__":
  sys.exit(main())
