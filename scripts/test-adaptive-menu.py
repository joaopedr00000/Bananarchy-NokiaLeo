#!/usr/bin/env python3
"""Host C99 adaptive ranking, persistence, search, and static checks for dmenu.so."""

import os
import pathlib
import subprocess
import sys
import tempfile

BASE = pathlib.Path(__file__).resolve().parent.parent

C_HARNESS = r'''
#include "src/sxmo-dmenu/adaptive_menu.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
  const char *text;
  const char *action;
  struct adaptive_item_meta adapt;
} TestItem;

static int cmp_test_browse(const void *pa, const void *pb) {
  const TestItem *a = (const TestItem *)pa;
  const TestItem *b = (const TestItem *)pb;
  return adaptive_cmp_meta(&a->adapt, &b->adapt);
}

static int cmp_test_search(const void *pa, const void *pb) {
  const TestItem *a = *(const TestItem *const *)pa;
  const TestItem *b = *(const TestItem *const *)pb;
  return adaptive_cmp_search(&a->adapt, &b->adapt);
}

int main(int argc, char **argv) {
  if (argc < 2)
    return 2;

  const char *usage_path = argv[1];
  setenv("BANANARCHY_MENU_USAGE_FILE", usage_path, 1);

  /* 1. Clean title extraction */
  char clean[ADAPTIVE_KEY_MAX];
  adaptive_extract_clean_title("\xf3\xb0\x83\xac Calculator", clean, sizeof(clean));
  assert(strcmp(clean, "Calculator") == 0);

  adaptive_extract_clean_title("D\xc3\xa9j\xc3\xa0 Dup", clean, sizeof(clean));
  assert(strcmp(clean, "D\xc3\xa9j\xc3\xa0 Dup") == 0);

  adaptive_extract_clean_title("\xf3\xb0\x89\x84 Flashlight \xef\x88\x85", clean, sizeof(clean));
  assert(strcmp(clean, "Flashlight") == 0);
  adaptive_extract_clean_title("\xf3\xb0\x89\x84 Flashlight \xef\x88\x84", clean, sizeof(clean));
  assert(strcmp(clean, "Flashlight") == 0);

  adaptive_extract_clean_title("\xef\x81\xbb SD Card \xef\x88\x85", clean, sizeof(clean));
  assert(strcmp(clean, "SD Card") == 0);

  /* 2. Pin role classification */
  assert(adaptive_classify_item("\xf3\xb0\x8f\xb2 Incoming Call", "@plugin:callscreen") == ADAPT_PIN_TOP);
  assert(adaptive_classify_item("\xef\x83\xb3 Stop Alarm", "xalarm dismiss") == ADAPT_PIN_TOP);
  assert(adaptive_classify_item("\xf3\xb0\xa5\x94 Stop Timer (4m)", "/usr/bin/sxmo_timer.sh stop") == ADAPT_PIN_TOP);
  assert(adaptive_classify_item("\xef\x83\xb3 Notifications (3)", "@menu:notifications") == ADAPT_PIN_TOP);
  assert(adaptive_classify_item("\xf3\xb0\x85\x96 Close Menu", "@close") == ADAPT_PIN_BOTTOM);
  assert(adaptive_classify_item("\xef\x83\x89 System Menu", "@menu:sys") == ADAPT_PIN_BOTTOM);
  assert(adaptive_classify_item("\xf3\xb0\x83\xac Calculator", "@plugin:rpn") == ADAPT_NORMAL);
  assert(adaptive_classify_item("\xf3\xb0\x89\x84 Flashlight \xef\x88\x85", "@toggle:flashlight") == ADAPT_NORMAL);

  /* 3. Recording usage & pinned exclusion & 0600 permissions */
  adaptive_record_usage("\xef\x83\x89 System Menu", "@menu:sys", 1000);
  adaptive_record_usage("\xf3\xb0\x85\x96 Close Menu", "@close", 1000);
  adaptive_record_usage("\xf3\xb0\x8f\xb2 Incoming Call", "@plugin:callscreen", 1000);
  adaptive_lookup_usage("\xf3\xb0\x85\x96 Close Menu", NULL, NULL);
  uint32_t c = 99;
  int64_t ts = 99;
  adaptive_lookup_usage("Close Menu", &c, &ts);
  assert(c == 0 && ts == 0);

  /* Flashlight toggled ON and OFF shares one counter, monotonic timestamps */
  adaptive_record_usage("\xf3\xb0\x89\x84 Flashlight \xef\x88\x84", "@toggle:flashlight", 1000);
  adaptive_record_usage("\xf3\xb0\x89\x84 Flashlight \xef\x88\x85", "@toggle:flashlight", 1000);
  adaptive_record_usage("\xf3\xb0\x89\x84 Flashlight \xef\x88\x84", "@toggle:flashlight", 1000);
  adaptive_record_usage("\xf3\xb0\x83\xac Calculator", "@plugin:rpn", 1000);
  adaptive_record_usage("\xf3\xb0\x83\xac Calculator", "@plugin:rpn", 1000);
  adaptive_record_usage("\xef\x81\xb3 Calendar", "@plugin:calendar", 1000);

  /* Calculator used again later -> equal timestamp tie with Files/Webarchy test later */
  adaptive_lookup_usage("Flashlight", &c, &ts);
  assert(c == 3);
  adaptive_lookup_usage("Calculator", &c, &ts);
  assert(c == 2);

  struct stat st;
  assert(stat(usage_path, &st) == 0);
  assert((st.st_mode & 0777) == 0600);

  /* Invalidate RAM cache and verify disk reload preserves counts */
  g_adaptive_table.loaded = 0;
  adaptive_lookup_usage("Flashlight", &c, &ts);
  assert(c == 3);
  adaptive_lookup_usage("Calendar", &c, &ts);
  assert(c == 1);

  /* 4. Unfiltered menu sorting with pin roles, frequency, recency, and base_order */
  TestItem items[] = {
      {"\xf3\xb0\x8f\xb2 Incoming Call", "@plugin:callscreen", {0}},
      {"\xe2\x86\x93 Terminal", "st -e /bin/sh", {0}},
      {"\xef\x81\xb3 Calendar", "@plugin:calendar", {0}},
      {"\xf3\xb0\x83\xac Calculator", "@plugin:rpn", {0}},
      {"\xf3\xb0\x85\x96 Close Menu", "@close", {0}},
      {"\xf3\xb0\x89\x84 Flashlight \xef\x88\x85", "@toggle:flashlight", {0}},
      {"\xef\x81\xbb Files", "@plugin:files", {0}},
  };
  size_t n = sizeof(items) / sizeof(items[0]);
  for (size_t i = 0; i < n; i++) {
    items[i].adapt.base_order = (int)i;
    items[i].adapt.pin_role = adaptive_classify_item(items[i].text, items[i].action);
    items[i].adapt.use_count = 0;
    items[i].adapt.last_used = 0;
    items[i].adapt.match_tier = 0;
    if (items[i].adapt.pin_role == ADAPT_NORMAL) {
      adaptive_lookup_usage(items[i].text, &items[i].adapt.use_count,
                            &items[i].adapt.last_used);
    }
  }
  qsort(items, n, sizeof(items[0]), cmp_test_browse);
  assert(strcmp(items[0].action, "@plugin:callscreen") == 0);
  assert(strcmp(items[1].action, "@toggle:flashlight") == 0); /* count 3 */
  assert(strcmp(items[2].action, "@plugin:rpn") == 0);        /* count 2 */
  assert(strcmp(items[3].action, "@plugin:calendar") == 0);   /* count 1 */
  assert(strcmp(items[4].action, "st -e /bin/sh") == 0);      /* count 0, base 1 */
  assert(strcmp(items[5].action, "@plugin:files") == 0);      /* count 0, base 6 */
  assert(strcmp(items[6].action, "@close") == 0);             /* pin bottom */

  /* 5. Search ranking: more often used items first, then clean match tier, Close bottom */
  TestItem s_items[] = {
      {"\xef\x81\xb3 Calendar", "@plugin:calendar", {0}},
      {"\xf3\xb0\x83\xac My Calculator", "@plugin:rpn", {0}},
      {"\xef\x80\xb0 Calibrator", "calib", {0}},
      {"\xf3\xb0\x85\x96 Cal Close Menu", "@close", {0}},
  };
  size_t sn = sizeof(s_items) / sizeof(s_items[0]);
  for (size_t i = 0; i < sn; i++) {
    s_items[i].adapt.base_order = (int)i;
    s_items[i].adapt.pin_role = adaptive_classify_item(s_items[i].text, s_items[i].action);
    s_items[i].adapt.use_count = 0;
    s_items[i].adapt.last_used = 0;
    if (s_items[i].adapt.pin_role == ADAPT_NORMAL) {
      adaptive_lookup_usage(s_items[i].text, &s_items[i].adapt.use_count,
                            &s_items[i].adapt.last_used);
    }
    s_items[i].adapt.match_tier = adaptive_match_tier(s_items[i].text, "cal", "cal", 1);
  }
  /* Record usage for "My Calculator" so count=2 > "Calendar" (count=1) > "Calibrator" (count=0) */
  adaptive_record_usage("\xf3\xb0\x83\xac My Calculator", "@plugin:rpn", 1005);
  adaptive_record_usage("\xf3\xb0\x83\xac My Calculator", "@plugin:rpn", 1006);
  adaptive_lookup_usage("\xf3\xb0\x83\xac My Calculator",
                        &s_items[1].adapt.use_count, &s_items[1].adapt.last_used);
  const TestItem *ptrs[4] = {&s_items[0], &s_items[1], &s_items[2], &s_items[3]};
  qsort(ptrs, 4, sizeof(ptrs[0]), cmp_test_search);
  /* My Calculator (count=2, word-boundary tier 2) beats Calendar (count=1, prefix tier 1)! */
  assert(strcmp(ptrs[0]->action, "@plugin:rpn") == 0);
  assert(strcmp(ptrs[1]->action, "@plugin:calendar") == 0);
  assert(strcmp(ptrs[2]->action, "calib") == 0);
  assert(strcmp(ptrs[3]->action, "@close") == 0);

  /* Equal counts tie-break by clean-title match tier (exact < prefix < word < substr) */
  assert(adaptive_match_tier("\xf3\xb0\x83\xac Cal", "cal", "cal", 1) == 0);
  assert(adaptive_match_tier("\xf3\xb0\x83\xac Calculator", "cal", "cal", 1) == 1);
  assert(adaptive_match_tier("\xf3\xb0\x83\xac My Calculator", "cal", "cal", 1) == 2);
  assert(adaptive_match_tier("\xf3\xb0\x83\xac Local", "cal", "cal", 1) == 3);

  /* 6. Decay at 10000 and eviction past 256 entries */
  FILE *fp = fopen(usage_path, "w");
  assert(fp != NULL);
  for (int i = 0; i < 256; i++) {
    int cnt = (i == 0) ? 9999 : ((i == 1) ? 1 : (5 + (i % 10)));
    int64_t lts = 100 + i;
    fprintf(fp, "Item_%03d\t%d\t%lld\n", i, cnt, (long long)lts);
  }
  fclose(fp);
  chmod(usage_path, 0600);
  g_adaptive_table.loaded = 0;

  /* Recording Item_000 pushes it to 10000 -> halving decay runs across all entries */
  adaptive_record_usage("Item_000", "act", 500);
  adaptive_lookup_usage("Item_000", &c, &ts);
  assert(c == 5000);

  /* Inserting BrandNew evicts lowest entry (Item_001 had count 1 -> halved to 1, ts 101) */
  adaptive_record_usage("BrandNew", "act", 600);
  assert(g_adaptive_table.count == ADAPTIVE_MAX_ENTRIES);
  adaptive_lookup_usage("BrandNew", &c, &ts);
  assert(c == 1);
  adaptive_lookup_usage("Item_001", &c, &ts);
  assert(c == 0);

  printf("ADAPTIVE_MENU_C_HARNESS_OK\n");
  return 0;
}
'''


def fail(msg: str) -> int:
  print(f"[fail] {msg}", file=sys.stderr)
  return 1


def check_arm_elf(path: pathlib.Path, errors: list[str]) -> None:
  if not path.is_file():
    errors.append(f"missing ELF artifact: {path}")
    return
  if path.read_bytes()[:4] != b"\x7fELF":
    errors.append(f"not an ELF binary: {path}")
    return
  res = subprocess.run(
      ["readelf", "-h", str(path)], capture_output=True, text=True, check=False
  )
  if res.returncode != 0 or "ARM" not in res.stdout:
    errors.append(f"not an ARM ELF binary: {path}")


def main() -> int:
  errors: list[str] = []

  with tempfile.TemporaryDirectory(prefix="bananarchy-adaptive-menu-") as td:
    tmp = pathlib.Path(td)
    c_path = tmp / "test_adaptive.c"
    bin_path = tmp / "test_adaptive"
    usage_path = tmp / "sub" / "menu_usage.tsv"
    c_path.write_text(C_HARNESS, encoding="utf-8")

    comp = subprocess.run(
        [
            "gcc",
            "-std=c99",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-D_DEFAULT_SOURCE",
            "-D_POSIX_C_SOURCE=200809L",
            f"-I{BASE}",
            str(c_path),
            "-o",
            str(bin_path),
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    if comp.returncode != 0:
      return fail(f"C99 harness compile failed:\n{comp.stderr}")

    run = subprocess.run(
        [str(bin_path), str(usage_path)],
        capture_output=True,
        text=True,
        check=False,
    )
    if run.returncode != 0 or "ADAPTIVE_MENU_C_HARNESS_OK" not in run.stdout:
      return fail(f"C99 harness failed:\n{run.stdout}\n{run.stderr}")

  # Static checks on adaptive_menu.h and dmenu.c
  hdr = (BASE / "src/sxmo-dmenu/adaptive_menu.h").read_text(encoding="utf-8")
  for token in (
      "/tmp/bananarchy_duress_mode",
      "/tmp/duress_home/.local/share/bananarchy/menu_usage.tsv",
      "adaptive_record_usage",
      "adaptive_match_tier",
      "adaptive_cmp_search",
  ):
    if token not in hdr:
      errors.append(f"adaptive_menu.h missing {token}")

  dmenu_c = (BASE / "src/sxmo-dmenu/dmenu.c").read_text(encoding="utf-8")
  for token in (
      '#include "adaptive_menu.h"',
      "adaptive_menu_active",
      "apply_adaptive_menu_sort",
      "adaptive_cmp_search_ptrs",
      "has_item_clean_title",
      "adaptive_record_usage",
  ):
    if token not in dmenu_c:
      errors.append(f"dmenu.c missing {token}")

  for rel in (
      "prebuilt/sxmo-x11/usr/lib/dwm/plugins/dmenu.so",
      "overlay/rootfs/usr/lib/dwm/plugins/dmenu.so",
  ):
    check_arm_elf(BASE / rel, errors)

  if errors:
    for err in errors:
      print(f"[fail] {err}", file=sys.stderr)
    return 1

  print("[ok] test-adaptive-menu.py: ranking, search order, pins, duress path, 0600 TSV, decay/eviction, and dmenu.so passed")
  return 0


if __name__ == "__main__":
  sys.exit(main())
