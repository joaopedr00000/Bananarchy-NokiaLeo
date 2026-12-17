#!/usr/bin/env python3
"""Replace the appended DTB in a 2720 Flip Android boot image.

The stock aboot finds the appended DTB through the 32-bit value at kernel+0x2c.
Keeping that pointer and rebuilding the page-aligned kernel/ramdisk layout lets
us ship a corrected DTB without rebuilding the whole 1.6 GiB rootfs image.

This tool ONLY touches the standalone Android boot.img. The raw image written
to `userdata` is an MBR disk image whose first partition is an ext2 pmOS_boot
filesystem; never write an Android boot.img at raw offset 1 MiB. To update the
boot.img/DTB/extlinux.conf inside that filesystem use sync-beatles-bootfs.py.
"""

import argparse
import os
import struct
import sys

FDT_MAGIC = b"\xd0\x0d\xfe\xed"
BOOT_MAGIC = b"ANDROID!"
DTB_OFFSET_FIELD = 0x2c
ID_OFFSET = 576
ID_SIZE = 32


def align(value, page):
  return (value + page - 1) // page * page


def parse_header(data):
  if len(data) < 48 or data[:8] != BOOT_MAGIC:
    raise ValueError("not an Android boot image")
  fields = struct.unpack_from("<8s8I", data, 0)
  return {
    "kernel_size": fields[1],
    "kernel_addr": fields[2],
    "ramdisk_size": fields[3],
    "ramdisk_addr": fields[4],
    "second_size": fields[5],
    "second_addr": fields[6],
    "tags_addr": fields[7],
    "page_size": fields[8],
  }


def repack(old, dtb):
  hdr = parse_header(old)
  page = hdr["page_size"]
  kernel_off = page
  dtb_rel = struct.unpack_from("<I", old, kernel_off + DTB_OFFSET_FIELD)[0]
  if not 0 < dtb_rel < hdr["kernel_size"]:
    raise ValueError("kernel+0x2c does not point inside the kernel payload")
  dtb_abs = kernel_off + dtb_rel
  if old[dtb_abs:dtb_abs + 4] != FDT_MAGIC:
    raise ValueError("kernel+0x2c does not point at an FDT header")
  zimage = old[kernel_off:dtb_abs]
  ramdisk_off = kernel_off + align(hdr["kernel_size"], page)
  ramdisk = old[ramdisk_off:ramdisk_off + hdr["ramdisk_size"]]
  second_off = ramdisk_off + align(hdr["ramdisk_size"], page)
  second = old[second_off:second_off + hdr["second_size"]]

  new_kernel_size = len(zimage) + len(dtb)
  header = bytearray(old[:page])
  struct.pack_into("<I", header, 8, new_kernel_size)
  header[ID_OFFSET:ID_OFFSET + ID_SIZE] = b"\0" * ID_SIZE

  out = bytearray(header)
  kernel_payload = zimage + dtb
  out += kernel_payload + b"\0" * (align(new_kernel_size, page) - new_kernel_size)
  out += ramdisk + b"\0" * (align(hdr["ramdisk_size"], page) - hdr["ramdisk_size"])
  out += second + b"\0" * (align(hdr["second_size"], page) - hdr["second_size"])
  return bytes(out), new_kernel_size, dtb_rel


def main():
  parser = argparse.ArgumentParser()
  parser.add_argument("--boot-image", required=True)
  parser.add_argument("--dtb", required=True)
  parser.add_argument("--output", required=True)
  args = parser.parse_args()

  old = open(args.boot_image, "rb").read()
  dtb = open(args.dtb, "rb").read()
  if dtb[:4] != FDT_MAGIC:
    raise ValueError("--dtb is not a flattened device tree")
  new, kernel_size, dtb_rel = repack(old, dtb)
  tmp = args.output + ".tmp"
  with open(tmp, "wb") as handle:
    handle.write(new)
  os.replace(tmp, args.output)
  print("kernel payload: zImage=%d dtb=%d total=%d" % (dtb_rel, len(dtb), kernel_size))
  print("boot image: %d -> %d bytes" % (len(old), len(new)))
  return 0


if __name__ == "__main__":
  sys.exit(main())
