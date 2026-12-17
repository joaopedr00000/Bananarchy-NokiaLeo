// SPDX-License-Identifier: GPL-2.0-only
// Persistent scheduled alarm clock storage & next-fire time computation.
#pragma once

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace bananarchy {
namespace alarm {

struct AlarmItem {
  int id = 0;
  bool enabled = true;
  int hour = 7;
  int minute = 0;
  uint8_t daysMask = 0;   // bit 0 = Sun .. bit 6 = Sat; 0 = one-shot
  int snoozeMin = 10;     // default 10 min
  bool vibrate = true;
  std::string ringtone;   // "" = default ringtone, "NONE" = silent/vibrate only
  std::string label;
};

inline std::string trimAlarmStr(const std::string& s) {
  size_t b = 0;
  while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) {
    ++b;
  }
  size_t e = s.size();
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) {
    --e;
  }
  return s.substr(b, e - b);
}

inline std::string sanitizeAlarmField(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    if (c == '\t' || c == '\r' || c == '\n' || c < 0x20) {
      out.push_back(' ');
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return trimAlarmStr(out);
}

inline void ensureAlarmParentDir(const std::string& filePath) {
  size_t pos = 1;
  while ((pos = filePath.find('/', pos)) != std::string::npos) {
    std::string sub = filePath.substr(0, pos);
    if (!sub.empty()) {
      ::mkdir(sub.c_str(), 0755);
    }
    ++pos;
  }
}

inline std::string getDefaultAlarmFilePath() {
  const char* ov = std::getenv("BANANARCHY_ALARM_FILE");
  if (ov && *ov) {
    return ov;
  }
  if (::access("/tmp/bananarchy_duress_mode", F_OK) == 0) {
    return "/tmp/duress_home/.config/sxmo/alarms.tsv";
  }
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  if (xdg && *xdg) {
    return std::string(xdg) + "/sxmo/alarms.tsv";
  }
  const char* home = std::getenv("HOME");
  std::string base = (home && *home) ? home : "/home/user";
  return base + "/.config/sxmo/alarms.tsv";
}

inline std::string formatTimeHHMM(int hour, int minute) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%02d:%02d",
                std::clamp(hour, 0, 23), std::clamp(minute, 0, 59));
  return buf;
}

inline std::string formatDaysShort(uint8_t mask) {
  mask &= 0x7Fu;
  if (mask == 0) return "Once";
  if (mask == 0x7Fu) return "Daily";
  if (mask == 0x3Eu) return "Weekdays";
  if (mask == 0x41u) return "Weekends";

  struct DayBit {
    int bit;
    const char* name;
  };
  static const DayBit kDays[] = {
    {1, "Mon"}, {2, "Tue"}, {3, "Wed"}, {4, "Thu"},
    {5, "Fri"}, {6, "Sat"}, {0, "Sun"},
  };
  std::string out;
  for (const auto& d : kDays) {
    if ((mask & (1u << d.bit)) != 0) {
      if (!out.empty()) out += ",";
      out += d.name;
    }
  }
  return out.empty() ? "Once" : out;
}

inline int nextAlarmId(const std::vector<AlarmItem>& items) {
  int maxId = 0;
  for (const auto& a : items) {
    if (a.id > maxId) maxId = a.id;
  }
  return maxId + 1;
}

inline std::vector<AlarmItem> loadAlarms(const std::string& path) {
  std::vector<AlarmItem> items;
  std::ifstream in(path);
  if (!in.is_open()) {
    return items;
  }
  std::string line;
  int autoId = 1;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (line.empty() || line[0] == '#') {
      continue;
    }
    std::vector<std::string> cols;
    std::stringstream ss(line);
    std::string tok;
    while (std::getline(ss, tok, '\t')) {
      cols.push_back(tok);
    }
    if (!line.empty() && line.back() == '\t') {
      cols.push_back("");
    }
    if (cols.size() < 4) {
      continue;
    }
    AlarmItem a;
    a.id = std::atoi(cols[0].c_str());
    a.enabled = (std::atoi(cols[1].c_str()) != 0);
    a.hour = std::clamp(std::atoi(cols[2].c_str()), 0, 23);
    a.minute = std::clamp(std::atoi(cols[3].c_str()), 0, 59);
    a.daysMask = (cols.size() > 4)
                     ? static_cast<uint8_t>(std::atoi(cols[4].c_str()) & 0x7F)
                     : 0;
    a.snoozeMin = (cols.size() > 5)
                      ? std::clamp(std::atoi(cols[5].c_str()), 1, 60)
                      : 10;
    a.vibrate = (cols.size() > 6) ? (std::atoi(cols[6].c_str()) != 0) : true;
    a.ringtone = (cols.size() > 7) ? sanitizeAlarmField(cols[7]) : "";
    a.label = (cols.size() > 8) ? sanitizeAlarmField(cols[8]) : "";
    if (a.id <= 0) {
      a.id = autoId;
    }
    bool dupId = false;
    for (const auto& existing : items) {
      if (existing.id == a.id) {
        dupId = true;
        break;
      }
    }
    if (dupId) {
      a.id = nextAlarmId(items);
    }
    if (a.id >= autoId) {
      autoId = a.id + 1;
    }
    items.push_back(a);
  }
  return items;
}

inline bool saveAlarmsAtomic(const std::string& path,
                             const std::vector<AlarmItem>& items) {
  ensureAlarmParentDir(path);
  std::string tmpPath = path + ".tmp." + std::to_string(::getpid());
  {
    std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      return false;
    }
    for (const auto& a : items) {
      out << a.id << "\t"
          << (a.enabled ? 1 : 0) << "\t"
          << std::clamp(a.hour, 0, 23) << "\t"
          << std::clamp(a.minute, 0, 59) << "\t"
          << static_cast<int>(a.daysMask & 0x7Fu) << "\t"
          << std::clamp(a.snoozeMin, 1, 60) << "\t"
          << (a.vibrate ? 1 : 0) << "\t"
          << sanitizeAlarmField(a.ringtone) << "\t"
          << sanitizeAlarmField(a.label) << "\n";
    }
    out.flush();
    if (!out.good()) {
      out.close();
      ::unlink(tmpPath.c_str());
      return false;
    }
  }
  if (::rename(tmpPath.c_str(), path.c_str()) != 0) {
    ::unlink(tmpPath.c_str());
    return false;
  }
  return true;
}

inline time_t computeNextAlarmEpoch(const AlarmItem& a, time_t now) {
  if (!a.enabled) {
    return static_cast<time_t>(-1);
  }
  struct tm lt {};
  if (::localtime_r(&now, &lt) == nullptr) {
    return static_cast<time_t>(-1);
  }
  for (int dayOff = 0; dayOff <= 8; ++dayOff) {
    struct tm cand = lt;
    cand.tm_mday += dayOff;
    cand.tm_hour = std::clamp(a.hour, 0, 23);
    cand.tm_min = std::clamp(a.minute, 0, 59);
    cand.tm_sec = 0;
    cand.tm_isdst = -1;
    time_t t = ::mktime(&cand);
    if (t == static_cast<time_t>(-1) || t <= now) {
      continue;
    }
    if (a.daysMask == 0 || ((a.daysMask & (1u << cand.tm_wday)) != 0)) {
      return t;
    }
  }
  return static_cast<time_t>(-1);
}

}  // namespace alarm
}  // namespace bananarchy
