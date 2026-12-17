#!/usr/bin/env python3
"""Host C++20 unit tests for Contacts vCard (.vcf) parser, serializer, and dedup."""

import os
import pathlib
import subprocess
import sys
import tempfile


ROOT = pathlib.Path(__file__).resolve().parent.parent
PLUG_DIR = ROOT / "src" / "dwm-plugins"
NEOUI_DIR = ROOT / "src" / "neoui"


CPP_HARNESS = r'''
#include "vcard.h"
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

int main() {
  const char* tmpdir = std::getenv("TEST_TMPDIR");
  assert(tmpdir && *tmpdir);
  std::string tdir(tmpdir);

  // 1. Multi-card mixed 2.1 QP + 3.0 folded lines + 4.0 tel: URI + multiple TEL
  const std::string vcf =
      "BEGIN:VCARD\r\n"
      "VERSION:2.1\r\n"
      "N;CHARSET=UTF-8;ENCODING=QUOTED-PRINTABLE:Doe;John=\r\n"
      " Smith;;;\r\n"
      "TEL;CELL;PREF:+380 50 111-22-33\r\n"
      "END:VCARD\r\n"
      "BEGIN:VCARD\r\n"
      "VERSION:3.0\r\n"
      "FN:Alice Example\\, PhD\r\n"
      "N:Example;Alice;;;\r\n"
      "TEL;TYPE=CELL:+1 (555) 234-5678\r\n"
      "TEL;TYPE=HOME:+15559876543\r\n"
      "END:VCARD\r\n"
      "BEGIN:VCARD\r\n"
      "VERSION:4.0\r\n"
      "FN:Folded\r\n"
      "  Name\r\n"
      "TEL;VALUE=uri:tel:+447911123456\r\n"
      "END:VCARD\r\n";

  std::vector<bananarchy::vcard::VCardEntry> cards =
      bananarchy::vcard::parseVcfString(vcf);
  std::string err;
  assert(cards.size() == 3);
  assert(cards[0].displayName() == "John Smith Doe");
  assert(cards[1].fn == "Alice Example, PhD");
  assert(cards[2].displayName() == "Folded Name");

  auto items = bananarchy::vcard::flattenVCardContacts(cards);
  assert(items.size() == 4);
  assert(items[0].first == "+380501112233");
  assert(items[1].first == "+15552345678");
  assert(items[1].second.find("Alice Example, PhD") != std::string::npos);
  assert(items[1].second.find("Mobile") != std::string::npos);
  assert(items[2].second.find("Home") != std::string::npos);
  assert(items[3].first == "+447911123456");

  // 2. ContactBook batch import + dedup check
  ::setenv("SXMO_CONTACTFILE", (tdir + "/contacts.tsv").c_str(), 1);
  ::setenv("HOME", tdir.c_str(), 1);
  bananarchy::ContactBook book;
  bananarchy::ImportStats st1;
  int rc1 = book.importContactsBatch(items, &st1, false);
  assert(rc1 == 4);
  assert(st1.imported == 4);
  assert(st1.skippedDuplicate == 0);

  bananarchy::ImportStats st2;
  int rc2 = book.importContactsBatch(items, &st2, false);
  assert(rc2 == 0);
  assert(st2.imported == 0);
  assert(st2.skippedDuplicate == 4);

  // 3. Round-trip atomic vCard 3.0 export & re-parse
  std::string exportPath = tdir + "/out_contacts.vcf";
  assert(bananarchy::vcard::writeVcfFileAtomic(exportPath, book.savedContacts(), &err));
  std::vector<bananarchy::vcard::VCardEntry> reCards;
  assert(bananarchy::vcard::parseVcfFile(exportPath, reCards, &err));
  assert(reCards.size() == book.savedContacts().size());
  auto reItems = bananarchy::vcard::flattenVCardContacts(reCards);
  assert(reItems.size() == 4);

  std::cout << "VCARD_TEST_OK\n";
  return 0;
}
'''


def main() -> int:
  with tempfile.TemporaryDirectory(prefix="bananarchy-vcard-test-") as td:
    tmp = pathlib.Path(td)
    src = tmp / "test_vcard.cpp"
    bin_path = tmp / "test_vcard"
    src.write_text(CPP_HARNESS, encoding="utf-8")

    cflags = subprocess.check_output(
      ["pkg-config", "--cflags", "x11", "xft", "pangoxft", "fontconfig"],
      text=True,
    ).split()
    libs = subprocess.check_output(
      ["pkg-config", "--libs", "x11"],
      text=True,
    ).split()
    cmd = [
      "g++", "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
      f"-I{PLUG_DIR}", f"-I{NEOUI_DIR}",
      *cflags, str(src), *libs, "-o", str(bin_path),
    ]
    subprocess.run(cmd, check=True)
    env = os.environ.copy()
    env["TEST_TMPDIR"] = str(tmp)
    r = subprocess.run([str(bin_path)], env=env, capture_output=True, text=True)
    assert r.returncode == 0, f"failed: {r.stderr}\n{r.stdout}"
    assert "VCARD_TEST_OK" in r.stdout
  print("OK: all Contacts vCard (.vcf) regression checks passed.")
  return 0


if __name__ == "__main__":
  sys.exit(main())
