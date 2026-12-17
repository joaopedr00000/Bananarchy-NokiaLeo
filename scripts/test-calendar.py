#!/usr/bin/env python3
"""Host C++20 unit tests for NeoUI Calendar vCal/iCal parser, RRULE, and VALARM."""

import os
import pathlib
import subprocess
import sys
import tempfile


ROOT = pathlib.Path(__file__).resolve().parent.parent
VCAL_H = ROOT / "src" / "dwm-plugins" / "vcal.h"


CPP_HARNESS = r'''
#include "vcal.h"
#include <cassert>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <string>

using namespace bananarchy::vcal;

int main() {
  ::setenv("TZ", "UTC", 1);
  ::tzset();

  const char* tdir = std::getenv("TEST_TMPDIR");
  assert(tdir && *tdir);

  // 1. Combined .ics (folded line, allDay exclusive DTEND, weekly BYDAY, VALARM) + .vcs 1.0 QP
  const std::string ics =
      "BEGIN:VCALENDAR\r\n"
      "VERSION:2.0\r\n"
      "BEGIN:VEVENT\r\n"
      "UID:ev-1\r\n"
      "SUMMARY:Team\r\n"
      "  Standup\r\n"
      "DTSTART:20261130T090000\r\n"
      "DTEND:20261130T093000\r\n"
      "RRULE:FREQ=WEEKLY;INTERVAL=1;BYDAY=MO,WE;COUNT=4\r\n"
      "BEGIN:VALARM\r\n"
      "ACTION:DISPLAY\r\n"
      "TRIGGER:-PT15M\r\n"
      "END:VALARM\r\n"
      "END:VEVENT\r\n"
      "BEGIN:VEVENT\r\n"
      "UID:ev-allday\r\n"
      "SUMMARY:Holiday\\, Full Day\r\n"
      "DTSTART;VALUE=DATE:20261201\r\n"
      "DTEND;VALUE=DATE:20261202\r\n"
      "END:VEVENT\r\n"
      "END:VCALENDAR\r\n";

  auto evs = parseVcalString(ics);
  assert(evs.size() == 2);
  assert(evs[0].summary == "Team Standup");
  assert(evs[0].reminderMin == 15);
  assert(evs[0].rruleFreq == "WEEKLY" && evs[0].rruleByDay == "MO,WE");
  assert(occursOnDate(evs[0], 2026, 11, 30));  // Mon (#1)
  assert(!occursOnDate(evs[0], 2026, 12, 1));  // Tue
  assert(occursOnDate(evs[0], 2026, 12, 2));   // Wed (#2)
  assert(occursOnDate(evs[0], 2026, 12, 7));   // Mon (#3)
  assert(occursOnDate(evs[0], 2026, 12, 9));   // Wed (#4)
  assert(!occursOnDate(evs[0], 2026, 12, 14)); // Beyond COUNT=4

  assert(evs[1].allDay);
  assert(evs[1].summary == "Holiday, Full Day");
  assert(occursOnDate(evs[1], 2026, 12, 1));
  assert(!occursOnDate(evs[1], 2026, 12, 2));  // Exclusive DTEND converted cleanly

  // 2. vCal 1.0 with QUOTED-PRINTABLE & AALARM
  const std::string vcs =
      "BEGIN:VCALENDAR\r\n"
      "VERSION:1.0\r\n"
      "BEGIN:VEVENT\r\n"
      "SUMMARY;ENCODING=QUOTED-PRINTABLE:Lunch=20Meeting\r\n"
      "DTSTART:20261205T120000\r\n"
      "DTEND:20261205T130000\r\n"
      "AALARM:20261205T114500\r\n"
      "END:VEVENT\r\n"
      "END:VCALENDAR\r\n";
  auto vevs = parseVcalString(vcs);
  assert(vevs.size() == 1);
  assert(vevs[0].summary == "Lunch Meeting");
  assert(vevs[0].reminderMin == 15);

  // 3. computeNextReminder (-15 min)
  struct tm base {};
  base.tm_year = 2026 - 1900;
  base.tm_mon = 11 - 1;
  base.tm_mday = 30;
  base.tm_hour = 8;
  base.tm_min = 0;
  base.tm_isdst = 0;
  time_t now = ::mktime(&base);
  auto trig = computeNextReminder(evs[0], now);
  assert(trig.fireEpoch == now + 45 * 60);  // 08:45 for 09:00 event

  // 4. Atomic roundtrip write & reload
  std::string outPath = std::string(tdir) + "/cal.ics";
  evs.push_back(vevs[0]);
  assert(writeIcsFileAtomic(outPath, evs));
  auto reloaded = parseVcalFile(outPath);
  assert(reloaded.size() == 3);
  assert(occursOnDate(reloaded[1], 2026, 12, 1));
  assert(!occursOnDate(reloaded[1], 2026, 12, 2));

  std::cout << "CALENDAR_TEST_OK\n";
  return 0;
}
'''


def test_plugin_invariants() -> None:
  plug = (ROOT / "src" / "dwm-plugins" / "calendar_plugin.cpp").read_text(encoding="utf-8")
  assert "isDuressMode()" in plug
  assert "kDuressHomeDirPath" in plug
  assert "CLOCK_REALTIME" in plug and "TFD_TIMER_CANCEL_ON_SET" in plug
  assert "/run/bananarchy/lid-state" in plug
  assert "sendPluginCommand(\"locker\", \"RAISE\")" in plug


def main() -> int:
  test_plugin_invariants()
  with tempfile.TemporaryDirectory(prefix="bananarchy-calendar-test-") as td:
    tmp = pathlib.Path(td)
    src = tmp / "test_calendar.cpp"
    bin_path = tmp / "test_calendar"
    src.write_text(CPP_HARNESS, encoding="utf-8")
    subprocess.run(
      [
        "g++", "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
        f"-I{VCAL_H.parent}", str(src), "-o", str(bin_path),
      ],
      check=True,
    )
    env = os.environ.copy()
    env["TEST_TMPDIR"] = str(tmp)
    r = subprocess.run([str(bin_path)], env=env, capture_output=True, text=True)
    assert r.returncode == 0, f"{r.stderr}\n{r.stdout}"
    assert "CALENDAR_TEST_OK" in r.stdout
  print("OK: all Calendar & vCal (.ics/.vcs) regression checks passed.")
  return 0


if __name__ == "__main__":
  sys.exit(main())
