#!/usr/bin/env python3
"""Host C++20 unit tests for Scheduled Alarm Clock persistence & scheduling."""

import os
import pathlib
import subprocess
import sys
import tempfile


ROOT = pathlib.Path(__file__).resolve().parent.parent
ALARM_H = ROOT / "src" / "dwm-plugins" / "alarm_data.h"
COVER_IDLE_C = ROOT / "src" / "bananarchy-daemons" / "bananarchy-cover-idle.c"


CPP_HARNESS = r'''
#include "alarm_data.h"
#include <cassert>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <vector>

using namespace bananarchy::alarm;

int main() {
  ::setenv("TZ", "UTC", 1);
  ::tzset();

  const char* tdir = std::getenv("TEST_TMPDIR");
  assert(tdir && *tdir);
  std::string fpath = std::string(tdir) + "/alarms.tsv";

  // 1. Atomic TSV write & reload with sanitization
  std::vector<AlarmItem> items;
  items.push_back({1, true, 7, 30, 0x3E, 10, true, "/usr/share/sxmo/ringtones/Banana_Chime.wav", "Wake\tup\nwork"});
  items.push_back({2, false, 22, 15, 0x00, 5, false, "NONE", "Evening"});
  assert(saveAlarmsAtomic(fpath, items));

  auto loaded = loadAlarms(fpath);
  assert(loaded.size() == 2);
  assert(loaded[0].id == 1 && loaded[0].enabled && loaded[0].hour == 7 && loaded[0].minute == 30);
  assert(loaded[0].daysMask == 0x3E);
  assert(loaded[0].label == "Wake up work");
  assert(loaded[1].enabled == false && loaded[1].ringtone == "NONE");

  assert(formatDaysShort(0x00) == "Once");
  assert(formatDaysShort(0x7F) == "Daily");
  assert(formatDaysShort(0x3E) == "Weekdays");
  assert(formatDaysShort(0x41) == "Weekends");

  // 2. computeNextAlarmEpoch: Monday 2026-11-30 07:00 UTC -> 07:30 same day
  struct tm base {};
  base.tm_year = 2026 - 1900;
  base.tm_mon = 11 - 1;
  base.tm_mday = 30;
  base.tm_hour = 7;
  base.tm_min = 0;
  base.tm_sec = 0;
  base.tm_isdst = 0;
  time_t tMonday0700 = ::mktime(&base);

  AlarmItem aMon;
  aMon.enabled = true;
  aMon.hour = 7;
  aMon.minute = 30;
  aMon.daysMask = 0x3E;  // Weekdays
  time_t next1 = computeNextAlarmEpoch(aMon, tMonday0700);
  assert(next1 == tMonday0700 + 30 * 60);

  // At 08:00 Monday -> next weekday is Tuesday 07:30 (+23h 30m)
  time_t next2 = computeNextAlarmEpoch(aMon, tMonday0700 + 60 * 60);
  assert(next2 == tMonday0700 + 24 * 3600 + 30 * 60);

  // Weekend alarm from Friday 10:00 -> Saturday
  AlarmItem aWknd;
  aWknd.enabled = true;
  aWknd.hour = 9;
  aWknd.minute = 0;
  aWknd.daysMask = 0x41;  // Sat+Sun
  time_t tFriday1000 = tMonday0700 + 4 * 24 * 3600 + 3 * 3600;
  time_t nextW = computeNextAlarmEpoch(aWknd, tFriday1000);
  struct tm wt {};
  ::localtime_r(&nextW, &wt);
  assert(wt.tm_wday == 6 && wt.tm_hour == 9 && wt.tm_min == 0);

  // Disabled alarm returns -1
  AlarmItem dis = aMon;
  dis.enabled = false;
  assert(computeNextAlarmEpoch(dis, tMonday0700) < 0);

  std::cout << "ALARM_TEST_OK\n";
  return 0;
}
'''


def test_cover_and_plugin_invariants() -> None:
  cov = COVER_IDLE_C.read_text(encoding="utf-8")
  for tok in ("alarm_active", "ALARM_CLEAR", "alarm-snooze", "alarm-dismiss"):
    assert tok in cov, f"missing {tok} in bananarchy-cover-idle.c"
  plug = (ROOT / "src" / "dwm-plugins" / "alarm_plugin.cpp").read_text(encoding="utf-8")
  assert "CLOCK_REALTIME" in plug and "TFD_TIMER_CANCEL_ON_SET" in plug
  assert "/run/bananarchy/lid-state" in plug
  assert "sendPluginCommand(\"locker\", \"RAISE\")" in plug


def main() -> int:
  test_cover_and_plugin_invariants()
  with tempfile.TemporaryDirectory(prefix="bananarchy-alarm-test-") as td:
    tmp = pathlib.Path(td)
    src = tmp / "test_alarm.cpp"
    bin_path = tmp / "test_alarm"
    src.write_text(CPP_HARNESS, encoding="utf-8")
    subprocess.run(
      [
        "g++", "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
        f"-I{ALARM_H.parent}", str(src), "-o", str(bin_path),
      ],
      check=True,
    )
    env = os.environ.copy()
    env["TEST_TMPDIR"] = str(tmp)
    r = subprocess.run([str(bin_path)], env=env, capture_output=True, text=True)
    assert r.returncode == 0, f"{r.stderr}\n{r.stdout}"
    assert "ALARM_TEST_OK" in r.stdout
  print("OK: all Scheduled Alarm Clock regression checks passed.")
  return 0


if __name__ == "__main__":
  sys.exit(main())
