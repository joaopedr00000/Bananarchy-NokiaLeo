#!/usr/bin/env python3
"""Inspect stock Qualcomm MSM8905/MSM8909 boot/recovery/QCDT/DTB/aboot dumps.

Extracts board IDs, memory nodes, SPI panel streams/GPIOs, keypad maps,
flashlight/camera/audio/BMS nodes, and aboot strings offline for device porting.
"""

import argparse
import json
import os
import re
import struct
import sys

BOOT_MAGIC = b"ANDROID!"
QCDT_MAGIC = b"QCDT"
FDT_MAGIC = 0xd00dfeed
DTB_OFFSET_FIELD = 0x2c

FDT_BEGIN_NODE = 1
FDT_END_NODE = 2
FDT_PROP = 3
FDT_NOP = 4
FDT_END = 9


def align_up(value, alignment):
  return (value + alignment - 1) // alignment * alignment


def decode_cstr(raw):
  return raw.split(b"\0", 1)[0].decode("utf-8", "replace")


def decode_strlist(raw):
  if not raw:
    return []
  parts = raw.rstrip(b"\0").split(b"\0")
  return [p.decode("utf-8", "replace") for p in parts if p]


def decode_u32_list(raw):
  count = len(raw) // 4
  if count <= 0:
    return []
  return list(struct.unpack_from(">%dI" % count, raw, 0))


def hex_preview(raw, limit=24):
  if not raw:
    return ""
  head = raw[:limit].hex(" ")
  if len(raw) > limit:
    return "%s ... (%d bytes)" % (head, len(raw))
  return "%s (%d bytes)" % (head, len(raw))


def parse_fdt(data, offset=0):
  """Parse a flattened device tree blob starting at offset."""
  if offset + 40 > len(data):
    raise ValueError("truncated FDT header")
  vals = struct.unpack_from(">10I", data, offset)
  magic, totalsize, off_struct, off_strings, _, version = vals[:6]
  size_strings, size_struct = vals[8], vals[9]
  if magic != FDT_MAGIC:
    raise ValueError("bad FDT magic %#x" % magic)
  if version not in (16, 17):
    raise ValueError("unsupported FDT version %d" % version)
  if totalsize < 40 or offset + totalsize > len(data):
    raise ValueError("FDT totalsize %d out of bounds" % totalsize)

  blob = data[offset:offset + totalsize]
  strings = blob[off_strings:off_strings + size_strings]
  nodes = {}
  node_order = []
  stack = []
  pos = off_struct
  end_struct = off_struct + size_struct

  while pos + 4 <= end_struct:
    token = struct.unpack_from(">I", blob, pos)[0]
    pos += 4
    if token == FDT_BEGIN_NODE:
      nul = blob.find(b"\0", pos)
      if nul < 0:
        raise ValueError("unterminated FDT node name")
      name = blob[pos:nul].decode("utf-8", "replace")
      pos = align_up(nul + 1, 4)
      stack.append(name)
      path = "/" + "/".join(p for p in stack if p)
      if path not in nodes:
        nodes[path] = {}
        node_order.append(path)
    elif token == FDT_END_NODE:
      if stack:
        stack.pop()
    elif token == FDT_PROP:
      if pos + 8 > end_struct:
        raise ValueError("truncated FDT_PROP")
      plen, nameoff = struct.unpack_from(">2I", blob, pos)
      pos += 8
      if pos + plen > end_struct:
        raise ValueError("FDT_PROP value out of bounds")
      pvalue = blob[pos:pos + plen]
      pos = align_up(pos + plen, 4)
      sname_end = strings.find(b"\0", nameoff)
      if sname_end < 0:
        sname = strings[nameoff:].decode("utf-8", "replace")
      else:
        sname = strings[nameoff:sname_end].decode("utf-8", "replace")
      path = "/" + "/".join(p for p in stack if p)
      nodes.setdefault(path, {})[sname] = pvalue
    elif token == FDT_NOP:
      continue
    elif token == FDT_END:
      break
    else:
      raise ValueError("unknown FDT token %#x at %#x" % (token, pos - 4))

  return {
    "totalsize": totalsize,
    "nodes": nodes,
    "order": node_order,
  }


def scan_fdt_blobs(data):
  """Find valid FDT blobs inside data by scanning 4-byte aligned offsets."""
  found = []
  magic_bytes = struct.pack(">I", FDT_MAGIC)
  pos = 0
  while pos < len(data):
    hit = data.find(magic_bytes, pos)
    if hit < 0:
      break
    if hit % 4 == 0 and hit + 40 <= len(data):
      try:
        parsed = parse_fdt(data, hit)
        found.append((hit, parsed))
        pos = hit + align_up(parsed["totalsize"], 4)
        continue
      except ValueError:
        pass
    pos = hit + 4
  return found


def parse_qcdt(data):
  """Parse a Qualcomm QCDT v1/v2/v3 table."""
  if len(data) < 12 or data[:4] != QCDT_MAGIC:
    return None
  version, count = struct.unpack_from("<2I", data, 4)
  if version == 1:
    entry_size = 20
    # chipset, platform, rev, offset, size
  elif version == 2:
    entry_size = 24
    # chipset, platform, rev, pmic, offset, size
  elif version == 3:
    entry_size = 40
    # chipset, platform, variant_subtype, rev, pmic0..3, offset, size
  else:
    raise ValueError("unsupported QCDT version %d" % version)

  entries = []
  pos = 12
  for idx in range(count):
    if pos + entry_size > len(data):
      raise ValueError("truncated QCDT entry %d" % idx)
    words = struct.unpack_from("<%dI" % (entry_size // 4), data, pos)
    pos += entry_size
    if version == 1:
      chipset, platform, rev, dt_off, dt_size = words
      pmics = []
      subtype = 0
    elif version == 2:
      chipset, platform, rev, pmic, dt_off, dt_size = words
      pmics = [pmic]
      subtype = 0
    else:
      chipset, platform, subtype, rev = words[:4]
      pmics = list(words[4:8])
      dt_off, dt_size = words[8:10]
    entry = {
      "index": idx,
      "chipset": chipset,
      "platform": platform,
      "subtype": subtype,
      "rev": rev,
      "pmic": pmics,
      "offset": dt_off,
      "size": dt_size,
      "fdt": None,
    }
    if dt_off + dt_size <= len(data) and dt_size >= 40:
      try:
        entry["fdt"] = summarize_fdt(parse_fdt(data, dt_off), label="qcdt[%d]" % idx)
      except ValueError as exc:
        entry["fdt_error"] = str(exc)
    entries.append(entry)

  return {
    "version": version,
    "count": count,
    "entries": entries,
  }


def _collect_gpio_props(props):
  hits = {}
  for key, val in props.items():
    if "gpio" in key or key in ("pwms", "qcom,channel-id", "reg"):
      u32 = decode_u32_list(val)
      if u32:
        hits[key] = [hex(x) for x in u32]
      elif val:
        hits[key] = hex_preview(val, 16)
  return hits


def summarize_fdt(parsed, label="dtb"):
  """Extract MSM8905 porting-relevant hardware metadata from parsed FDT."""
  nodes = parsed["nodes"]
  order = parsed["order"]
  root = nodes.get("/", {})

  summary = {
    "label": label,
    "totalsize": parsed["totalsize"],
    "node_count": len(order),
    "model": decode_cstr(root.get("model", b"")),
    "compatible": decode_strlist(root.get("compatible", b"")),
    "qcom_msm_id": [hex(x) for x in decode_u32_list(root.get("qcom,msm-id", b""))],
    "qcom_board_id": [hex(x) for x in decode_u32_list(root.get("qcom,board-id", b""))],
    "qcom_pmic_id": [hex(x) for x in decode_u32_list(root.get("qcom,pmic-id", b""))],
    "memory_reg": [],
    "panels": [],
    "keypads": [],
    "leds": [],
    "battery": [],
    "audio_pa": [],
    "cameras": [],
  }

  for path in order:
    props = nodes[path]
    low_path = path.lower()
    compats = decode_strlist(props.get("compatible", b""))
    compat_str = " ".join(compats).lower()

    if props.get("device_type") == b"memory\0" or path.startswith("/memory"):
      regs = decode_u32_list(props.get("reg", b""))
      if regs:
        summary["memory_reg"].append({
          "path": path,
          "reg": [hex(x) for x in regs],
        })

    is_panel = (
      any(k in props for k in (
        "qcom,mdss-spi-on-command",
        "qcom,mdss-dsi-on-command",
        "qcom,panel-spi-client",
        "lk2nd,panel-init",
        "init-sequence",
      ))
      or any(tag in low_path or tag in compat_str for tag in (
        "gc93", "ili9", "st77", "nt35", "mdss_spi", "spi_panel", "mipi-dbi",
      ))
    )
    if is_panel:
      panel_info = {
        "path": path,
        "compatible": compats,
        "spi_max_frequency": decode_u32_list(props.get("spi-max-frequency", b"")),
        "gpios": _collect_gpio_props(props),
        "init_cmds": {},
      }
      for cmd_prop in (
        "qcom,mdss-spi-on-command",
        "qcom,mdss-spi-off-command",
        "qcom,mdss-dsi-on-command",
        "lk2nd,panel-init",
        "init-sequence",
      ):
        if cmd_prop in props:
          panel_info["init_cmds"][cmd_prop] = hex_preview(props[cmd_prop], 32)
      summary["panels"].append(panel_info)

    is_gpio_key_child = (
      "/gpio_keys/" in low_path
      or "/gpio-keys/" in low_path
      or ("linux,code" in props and "gpios" in props)
    )
    if "gpio-keys" in compat_str or is_gpio_key_child:
      summary["keypads"].append({
        "type": "gpio-keys",
        "path": path,
        "label": decode_cstr(props.get("label", b"")),
        "linux_code": [hex(x) for x in decode_u32_list(props.get("linux,code", b""))],
        "gpios": [hex(x) for x in decode_u32_list(props.get("gpios", b""))],
        "debounce": decode_u32_list(props.get("debounce-interval", b"")),
      })
    elif "linux,keymap" in props or "keypad" in compat_str or "pm8909_kp" in low_path:
      keymap = decode_u32_list(props.get("linux,keymap", b""))
      decoded_keys = []
      for val in keymap[:48]:
        row = (val >> 24) & 0xff
        col = (val >> 16) & 0xff
        code = val & 0xffff
        decoded_keys.append("r%dc%d=%#x" % (row, col, code))
      summary["keypads"].append({
        "type": "matrix-keypad",
        "path": path,
        "compatible": compats,
        "rows": decode_u32_list(props.get("keypad,num-rows", b"")),
        "cols": decode_u32_list(props.get("keypad,num-columns", b"")),
        "keymap_count": len(keymap),
        "keymap_sample": decoded_keys,
      })

    is_led = (
      not is_gpio_key_child
      and "gpio-keys" not in compat_str
      and any(tag in low_path or tag in compat_str for tag in (
        "led", "torch", "flash", "backlight",
      ))
      and any(k in props for k in (
        "gpios", "pwms", "qcom,channel-id", "qcom,led-name", "linux,default-trigger",
        "compatible",
      ))
    )
    if is_led:
      summary["leds"].append({
        "path": path,
        "compatible": compats,
        "label": decode_cstr(props.get("label", props.get("qcom,led-name", b""))),
        "trigger": decode_cstr(props.get("linux,default-trigger", b"")),
        "props": _collect_gpio_props(props),
      })

    is_batt = (
      any(k in props for k in (
        "qcom,batt-type", "qcom,fcc-mah", "qcom,nom-batt-capacity-mah",
        "qcom,max-voltage-uv", "qcom,pc-temp-ocv-lut",
      ))
      or "batterydata" in low_path
      or "bms" in low_path
    )
    if is_batt:
      batt_entry = {
        "path": path,
        "compatible": compats,
        "batt_type": decode_cstr(props.get("qcom,batt-type", b"")),
        "fcc_mah": decode_u32_list(props.get("qcom,fcc-mah", b"")),
        "nom_mah": decode_u32_list(props.get("qcom,nom-batt-capacity-mah", b"")),
        "max_uv": decode_u32_list(props.get("qcom,max-voltage-uv", b"")),
      }
      if "qcom,pc-temp-ocv-lut" in props:
        batt_entry["pc_temp_ocv_lut_bytes"] = len(props["qcom,pc-temp-ocv-lut"])
      summary["battery"].append(batt_entry)

    has_pa = any(
      tag in key or tag in low_path or tag in compat_str
      for key in props
      for tag in ("spk-amp", "spk-pa", "pa-en", "tfa98", "aw87", "spk_pa")
    )
    if has_pa or any(k in props for k in ("qcom,ext-spk-amp-gpio", "ext-spk-amp-gpio")):
      summary["audio_pa"].append({
        "path": path,
        "compatible": compats,
        "gpios": _collect_gpio_props(props),
      })

    is_cam = (
      "qcom,camera" in compat_str
      or "qcom,eeprom" in compat_str
      or "qcom,actuator" in compat_str
      or ("qcom,cam-power-seq-type" in props)
      or any(tag in low_path for tag in ("/qcom,cam-sensor", "/camera@", "/sensor@"))
    )
    if is_cam:
      summary["cameras"].append({
        "path": path,
        "compatible": compats,
        "label": decode_cstr(props.get("qcom,sensor-name", props.get("qcom,eeprom-name", b""))),
        "props": _collect_gpio_props(props),
        "clocks": decode_strlist(props.get("clock-names", b"")),
        "supplies": [k for k in props if k.endswith("-supply")],
      })

  return summary


def inspect_android_boot(data):
  """Inspect an ANDROID! boot or recovery image."""
  if len(data) < 608 or data[:8] != BOOT_MAGIC:
    raise ValueError("not an ANDROID! boot image")
  fields = struct.unpack_from("<8s9I", data, 0)
  (
    _,
    kernel_size,
    kernel_addr,
    ramdisk_size,
    ramdisk_addr,
    second_size,
    second_addr,
    tags_addr,
    page_size,
    dt_size,
  ) = fields
  cmdline = decode_cstr(data[64:576])

  kernel_off = page_size
  ramdisk_off = kernel_off + align_up(kernel_size, page_size)
  second_off = ramdisk_off + align_up(ramdisk_size, page_size)
  dt_off = second_off + align_up(second_size, page_size)

  result = {
    "kind": "android-boot",
    "header": {
      "kernel_size": kernel_size,
      "kernel_addr": hex(kernel_addr),
      "ramdisk_size": ramdisk_size,
      "ramdisk_addr": hex(ramdisk_addr),
      "second_size": second_size,
      "second_addr": hex(second_addr),
      "tags_addr": hex(tags_addr),
      "page_size": page_size,
      "dt_size": dt_size,
      "cmdline": cmdline,
      "kernel_offset_0x2c": None,
    },
    "qcdt": [],
    "appended_dtbs": [],
  }

  if kernel_size >= DTB_OFFSET_FIELD + 4 and kernel_off + kernel_size <= len(data):
    kernel = data[kernel_off:kernel_off + kernel_size]
    rel_0x2c = struct.unpack_from("<I", kernel, DTB_OFFSET_FIELD)[0]
    result["header"]["kernel_offset_0x2c"] = hex(rel_0x2c)
    for hit, parsed in scan_fdt_blobs(kernel):
      tag = "appended-0x2c" if hit == rel_0x2c else ("appended@%#x" % hit)
      result["appended_dtbs"].append(summarize_fdt(parsed, label=tag))

  for section_name, off, sz in (
    ("second", second_off, second_size),
    ("dt", dt_off, dt_size),
  ):
    if sz >= 12 and off + sz <= len(data):
      chunk = data[off:off + sz]
      if chunk[:4] == QCDT_MAGIC:
        qcdt = parse_qcdt(chunk)
        qcdt["source"] = section_name
        result["qcdt"].append(qcdt)
      else:
        for hit, parsed in scan_fdt_blobs(chunk):
          result["appended_dtbs"].append(
            summarize_fdt(parsed, label="%s@%#x" % (section_name, hit))
          )

  return result


def inspect_aboot_strings(data):
  """Extract relevant display, fastboot, and lock strings from stock aboot."""
  pattern = re.compile(rb"[ -~]{5,}")
  keywords = (
    "gc93", "ili9", "st77", "panel", "spi", "blsp", "gpio",
    "coconut", "beatles", "tough", "qrd", "skub", "oem ",
    "rpmb", "devinfo", "unlock", "tamper", "fih", "nokia",
  )
  seen = []
  seen_set = set()
  for match in pattern.finditer(data):
    text = match.group(0).decode("ascii", "replace")
    low = text.lower()
    if any(kw in low for kw in keywords):
      if text not in seen_set:
        seen_set.add(text)
        seen.append(text)
        if len(seen) >= 120:
          break
  return seen


def inspect_path(path):
  data = open(path, "rb").read()
  if data[:8] == BOOT_MAGIC:
    return inspect_android_boot(data)
  if data[:4] == QCDT_MAGIC:
    return {"kind": "qcdt", "qcdt": [parse_qcdt(data)], "appended_dtbs": []}
  if len(data) >= 40 and struct.unpack_from(">I", data, 0)[0] == FDT_MAGIC:
    return {
      "kind": "dtb",
      "qcdt": [],
      "appended_dtbs": [summarize_fdt(parse_fdt(data, 0), label=os.path.basename(path))],
    }
  dtbs = [summarize_fdt(p, label="scan@%#x" % off) for off, p in scan_fdt_blobs(data)]
  if dtbs:
    return {"kind": "dtb-scan", "qcdt": [], "appended_dtbs": dtbs}
  raise ValueError("%s: unknown image format (expected ANDROID!, QCDT, or FDT)" % path)


def _fdt_pack_node(name, props, children, string_table, string_offsets):
  def str_off(s):
    if s not in string_offsets:
      string_offsets[s] = len(string_table)
      string_table.extend(s.encode("ascii") + b"\0")
    return string_offsets[s]

  out = bytearray()
  out.extend(struct.pack(">I", FDT_BEGIN_NODE))
  raw_name = name.encode("ascii") + b"\0"
  out.extend(raw_name)
  out.extend(b"\0" * (align_up(len(raw_name), 4) - len(raw_name)))
  for key, val in props.items():
    out.extend(struct.pack(">3I", FDT_PROP, len(val), str_off(key)))
    out.extend(val)
    out.extend(b"\0" * (align_up(len(val), 4) - len(val)))
  for cname, cprops, cchildren in children:
    out.extend(_fdt_pack_node(cname, cprops, cchildren, string_table, string_offsets))
  out.extend(struct.pack(">I", FDT_END_NODE))
  return out


def _build_test_fdt():
  string_table = bytearray()
  string_offsets = {}
  root_props = {
    "model": b"Nokia 800 Tough\0",
    "compatible": b"nokia,coconut\0qcom,msm8909\0",
    "qcom,msm-id": struct.pack(">2I", 0x14b, 0),
    "qcom,board-id": struct.pack(">2I", 0x1000b, 0x100),
    "qcom,pmic-id": struct.pack(">4I", 0x1000d, 0, 0, 0),
  }
  children = [
    ("memory@80000000", {
      "device_type": b"memory\0",
      "reg": struct.pack(">2I", 0x80000000, 0x20000000),
    }, []),
    ("panel@0", {
      "compatible": b"qcom,mdss_spi_gc9305_v2_qvga_cmd\0",
      "spi-max-frequency": struct.pack(">I", 25000000),
      "dc-gpios": struct.pack(">3I", 1, 110, 0),
      "qcom,mdss-spi-on-command": b"\x35\x01\x15\x00\x36\x01\x00",
    }, []),
    ("gpio_keys", {"compatible": b"gpio-keys\0"}, [
      ("flashlight", {
        "label": b"flashlight\0",
        "gpios": struct.pack(">3I", 1, 90, 1),
        "linux,code": struct.pack(">I", 0xf2),
      }, []),
    ]),
    ("leds", {}, [
      ("torch-flash", {
        "compatible": b"gpio-leds\0",
        "label": b"torch-flash\0",
        "gpios": struct.pack(">3I", 2, 5, 0),
      }, []),
    ]),
  ]
  struct_body = _fdt_pack_node("", root_props, children, string_table, string_offsets)
  struct_body.extend(struct.pack(">I", FDT_END))
  off_struct = 40
  off_strings = off_struct + len(struct_body)
  totalsize = off_strings + len(string_table)
  header = struct.pack(
    ">10I", FDT_MAGIC, totalsize, off_struct, off_strings,
    off_struct, 17, 16, 0, len(string_table), len(struct_body),
  )
  return header + bytes(struct_body) + bytes(string_table)


def run_self_test():
  dtb = _build_test_fdt()
  # Build synthetic QCDT v2
  qcdt_hdr = struct.pack("<2I", 2, 1)
  qcdt_entry = struct.pack("<6I", 0x14b, 0x1000b, 0x100, 0x1000d, 12 + 24, len(dtb))
  qcdt = QCDT_MAGIC + qcdt_hdr + qcdt_entry + dtb

  # Build synthetic ANDROID! boot.img with appended DTB + QCDT in second
  page = 2048
  kernel_hdr = bytearray(0x40)
  struct.pack_into("<I", kernel_hdr, DTB_OFFSET_FIELD, len(kernel_hdr))
  kernel = bytes(kernel_hdr) + dtb
  ramdisk = b"RDISK"
  boot_hdr = bytearray(page)
  struct.pack_into(
    "<8s9I", boot_hdr, 0, BOOT_MAGIC,
    len(kernel), 0x80008000,
    len(ramdisk), 0x81000000,
    len(qcdt), 0x80f00000,
    0x80000100, page, 0,
  )
  cmdline = b"console=ttyMSM0,115200,n8\0"
  boot_hdr[64:64 + len(cmdline)] = cmdline
  def pad(b):
    rem = len(b) % page
    return b + (b"\0" * (page - rem) if rem else b"")
  img = bytes(boot_hdr) + pad(kernel) + pad(ramdisk) + pad(qcdt)

  res = inspect_android_boot(img)
  assert res["header"]["kernel_offset_0x2c"] == "0x40", res
  assert len(res["appended_dtbs"]) == 1, res
  app = res["appended_dtbs"][0]
  assert app["model"] == "Nokia 800 Tough", app
  assert app["qcom_msm_id"] == ["0x14b", "0x0"], app
  assert app["memory_reg"][0]["reg"] == ["0x80000000", "0x20000000"], app
  assert app["panels"][0]["spi_max_frequency"] == [25000000], app
  assert len(app["leds"]) == 1, app
  assert len(res["qcdt"]) == 1 and res["qcdt"][0]["count"] == 1, res
  q0 = res["qcdt"][0]["entries"][0]
  assert q0["chipset"] == 0x14b and q0["fdt"]["model"] == "Nokia 800 Tough", q0
  print("[ok] inspect-stock-msm8905-dump.py self-test passed")
  return 0


def print_fdt_summary(s):
  print("  [%s] %d bytes, %d nodes" % (s["label"], s["totalsize"], s["node_count"]))
  print("    model       : %s" % (s["model"] or "(none)"))
  print("    compatible  : %s" % (", ".join(s["compatible"]) or "(none)"))
  print("    qcom,msm-id : %s" % (" ".join(s["qcom_msm_id"]) or "(none)"))
  print("    qcom,board-id: %s" % (" ".join(s["qcom_board_id"]) or "(none)"))
  print("    qcom,pmic-id: %s" % (" ".join(s["qcom_pmic_id"]) or "(none)"))
  for mem in s["memory_reg"]:
    print("    memory      : %s -> %s" % (mem["path"], " ".join(mem["reg"])))
  for p in s["panels"]:
    print("    panel       : %s (%s) freq=%s gpios=%s" % (
      p["path"], ",".join(p["compatible"]), p["spi_max_frequency"], p["gpios"]))
    for cname, preview in p["init_cmds"].items():
      print("      %s: %s" % (cname, preview))
  for k in s["keypads"]:
    if k["type"] == "gpio-keys":
      if k["linux_code"] or k["gpios"]:
        print("    gpio-key    : %s label=%r code=%s gpios=%s" % (
          k["path"], k["label"], k["linux_code"], k["gpios"]))
    else:
      print("    matrix-kp   : %s rows=%s cols=%s count=%d sample=%s" % (
        k["path"], k["rows"], k["cols"], k["keymap_count"], k["keymap_sample"][:12]))
  for led in s["leds"]:
    print("    led/flash   : %s label=%r compat=%s trigger=%r props=%s" % (
      led["path"], led["label"], led["compatible"], led["trigger"], led["props"]))
  for b in s["battery"]:
    print("    battery/bms : %s type=%r fcc=%s nom=%s max_uv=%s" % (
      b["path"], b["batt_type"], b["fcc_mah"], b["nom_mah"], b["max_uv"]))
  for pa in s["audio_pa"]:
    print("    audio-pa    : %s compat=%s gpios=%s" % (
      pa["path"], pa["compatible"], pa["gpios"]))
  for cam in s["cameras"]:
    print("    camera      : %s label=%r compat=%s supplies=%s" % (
      cam["path"], cam["label"], cam["compatible"], cam["supplies"]))


def main():
  parser = argparse.ArgumentParser(
    description="Inspect stock MSM8905/MSM8909 boot, recovery, QCDT, DTB, or aboot dumps"
  )
  parser.add_argument("images", nargs="*", help="Paths to boot.img, recovery.img, QCDT, or .dtb files")
  parser.add_argument("--aboot", default="", help="Optional aboot image to extract panel/fastboot strings")
  parser.add_argument("--json", action="store_true", help="Emit JSON output")
  parser.add_argument("--self-test", action="store_true", help="Run built-in synthetic image self-tests")
  args = parser.parse_args()

  if args.self_test:
    return run_self_test()

  if not args.images and not args.aboot:
    parser.print_help()
    return 1

  report = {"images": {}, "aboot_strings": []}
  for path in args.images:
    report["images"][path] = inspect_path(path)
  if args.aboot:
    report["aboot_strings"] = inspect_aboot_strings(open(args.aboot, "rb").read())

  if args.json:
    print(json.dumps(report, indent=2))
    return 0

  for path, info in report["images"].items():
    print("=== %s (%s) ===" % (path, info["kind"]))
    hdr = info.get("header")
    if hdr:
      print("  page=%d kernel=%d (%s) ramdisk=%d (%s) second=%d dt=%d tags=%s" % (
        hdr["page_size"], hdr["kernel_size"], hdr["kernel_addr"],
        hdr["ramdisk_size"], hdr["ramdisk_addr"], hdr["second_size"],
        hdr["dt_size"], hdr["tags_addr"]))
      print("  cmdline     : %s" % hdr["cmdline"])
      print("  kernel+0x2c : %s" % hdr["kernel_offset_0x2c"])
    for dtb_sum in info["appended_dtbs"]:
      print_fdt_summary(dtb_sum)
    for qcdt in info["qcdt"]:
      print("  QCDT v%d (%d entries, source=%s):" % (
        qcdt["version"], qcdt["count"], qcdt.get("source", "file")))
      for ent in qcdt["entries"]:
        print("    [%d] chipset=%#x platform=%#x subtype=%#x rev=%#x pmic=%s off=%#x size=%d" % (
          ent["index"], ent["chipset"], ent["platform"], ent["subtype"],
          ent["rev"], [hex(x) for x in ent["pmic"]], ent["offset"], ent["size"]))
        if ent.get("fdt"):
          print_fdt_summary(ent["fdt"])

  if report["aboot_strings"]:
    print("=== aboot strings (%s) ===" % args.aboot)
    for line in report["aboot_strings"]:
      print("  %s" % line)
  return 0


if __name__ == "__main__":
  sys.exit(main())
