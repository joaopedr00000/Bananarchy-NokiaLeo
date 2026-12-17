// SPDX-License-Identifier: GPL-2.0-only
// Pure C++20 iCalendar (.ics 2.0) and vCalendar (.vcs 1.0) parser/writer
// with RRULE expansion and VALARM/AALARM reminder trigger computation.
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
#include <utility>
#include <vector>

namespace bananarchy {
namespace vcal {

struct CalEvent {
  std::string uid;
  std::string summary;
  std::string location;
  std::string description;
  std::string ringtone;  // "" = default ringtone, "NONE" = silent/vibrate only
  bool allDay = false;
  int startYear = 2026;
  int startMonth = 1;    // 1..12
  int startDay = 1;      // 1..31
  int startHour = 9;     // 0..23
  int startMin = 0;      // 0..59
  int endYear = 2026;
  int endMonth = 1;
  int endDay = 1;
  int endHour = 10;
  int endMin = 0;
  std::string rruleFreq;      // "", "DAILY", "WEEKLY", "MONTHLY", "YEARLY"
  int rruleInterval = 1;
  std::string rruleByDay;     // comma-separated MO,TU,WE,TH,FR,SA,SU
  int rruleCount = 0;         // 0 = unlimited
  std::string rruleUntil;     // "YYYYMMDD" or ""
  int reminderMin = -1;       // -1 = none, 0 = at time, >0 = minutes before
};

inline std::string trimStr(const std::string& s) {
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

inline std::string toUpperStr(const std::string& s) {
  std::string out = s;
  for (char& c : out) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return out;
}

inline void ensureParentDir(const std::string& filePath) {
  size_t pos = 1;
  while ((pos = filePath.find('/', pos)) != std::string::npos) {
    std::string sub = filePath.substr(0, pos);
    if (!sub.empty()) {
      ::mkdir(sub.c_str(), 0755);
    }
    ++pos;
  }
}

inline std::string getDefaultCalendarFilePath() {
  const char* ov = std::getenv("BANANARCHY_CALENDAR_FILE");
  if (ov && *ov) {
    return ov;
  }
  if (::access("/tmp/bananarchy_duress_mode", F_OK) == 0) {
    return "/tmp/duress_home/.config/sxmo/calendar.ics";
  }
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  if (xdg && *xdg) {
    return std::string(xdg) + "/sxmo/calendar.ics";
  }
  const char* home = std::getenv("HOME");
  std::string base = (home && *home) ? home : "/home/user";
  return base + "/.config/sxmo/calendar.ics";
}

inline bool isLeapYear(int y) {
  return (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
}

inline int daysInMonth(int y, int m) {
  static const int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (m < 1 || m > 12) return 30;
  if (m == 2 && isLeapYear(y)) return 29;
  return kDays[m - 1];
}

// Days since 1970-01-01 (Howard Hinnant civil algorithm, exact across centuries)
inline int64_t daysFromCivil(int64_t y, unsigned m, unsigned d) {
  y -= (m <= 2);
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? static_cast<unsigned>(-3) : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

inline void civilFromDays(int64_t z, int& yOut, int& mOut, int& dOut) {
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int64_t y = static_cast<int64_t>(yoe) + era * 400;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  const unsigned d = doy - (153 * mp + 2) / 5 + 1;
  const unsigned m = mp + (mp < 10 ? 3 : static_cast<unsigned>(-9));
  yOut = static_cast<int>(y + (m <= 2));
  mOut = static_cast<int>(m);
  dOut = static_cast<int>(d);
}

// 0 = Sunday .. 6 = Saturday
inline int dayOfWeek0Sun(int y, int m, int d) {
  int64_t days = daysFromCivil(y, static_cast<unsigned>(m), static_cast<unsigned>(d));
  int64_t w = (days + 4) % 7;
  if (w < 0) w += 7;
  return static_cast<int>(w);
}

// 0 = Monday .. 6 = Sunday
inline int dayOfWeek0Mon(int y, int m, int d) {
  return (dayOfWeek0Sun(y, m, d) + 6) % 7;
}

inline int64_t mondayWeekIndex(int64_t daysEpoch) {
  int64_t adj = daysEpoch + 3;
  return (adj >= 0) ? (adj / 7) : ((adj - 6) / 7);
}

inline void addDaysToYMD(int& y, int& m, int& d, int delta) {
  int64_t ds = daysFromCivil(y, static_cast<unsigned>(m), static_cast<unsigned>(d));
  civilFromDays(ds + delta, y, m, d);
}

inline int compareYMD(int y1, int m1, int d1, int y2, int m2, int d2) {
  if (y1 != y2) return (y1 < y2) ? -1 : 1;
  if (m1 != m2) return (m1 < m2) ? -1 : 1;
  if (d1 != d2) return (d1 < d2) ? -1 : 1;
  return 0;
}

inline std::string formatYMD(int y, int m, int d) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
                y, std::clamp(m, 1, 12), std::clamp(d, 1, 31));
  return buf;
}

inline std::string formatYMDCompact(int y, int m, int d) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%04d%02d%02d",
                y, std::clamp(m, 1, 12), std::clamp(d, 1, 31));
  return buf;
}

inline std::string formatHM(int h, int min) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%02d:%02d",
                std::clamp(h, 0, 23), std::clamp(min, 0, 59));
  return buf;
}

inline std::vector<std::string> unfoldVcalLines(const std::string& raw) {
  std::vector<std::string> lines;
  std::stringstream ss(raw);
  std::string line;
  bool prevQpSoftBreak = false;
  while (std::getline(ss, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (prevQpSoftBreak && !lines.empty()) {
      if (!lines.back().empty() && lines.back().back() == '=') {
        lines.back().pop_back();
      }
      lines.back() += line;
      prevQpSoftBreak = (!line.empty() && line.back() == '=');
    } else if (!lines.empty() && !line.empty() &&
               (line[0] == ' ' || line[0] == '\t')) {
      lines.back() += line.substr(1);
    } else {
      lines.push_back(line);
      size_t colon = line.find(':');
      std::string head = (colon == std::string::npos) ? line : line.substr(0, colon);
      std::string upperHead = toUpperStr(head);
      bool isQp = (upperHead.find("QUOTED-PRINTABLE") != std::string::npos);
      prevQpSoftBreak = isQp && !line.empty() && line.back() == '=';
    }
  }
  return lines;
}

inline std::string decodeQuotedPrintable(const std::string& input) {
  std::string out;
  out.reserve(input.size());
  for (size_t i = 0; i < input.size(); ++i) {
    if (input[i] == '=') {
      if (i + 2 < input.size() &&
          std::isxdigit(static_cast<unsigned char>(input[i + 1])) &&
          std::isxdigit(static_cast<unsigned char>(input[i + 2]))) {
        char hex[3] = {input[i + 1], input[i + 2], '\0'};
        out.push_back(static_cast<char>(std::strtol(hex, nullptr, 16)));
        i += 2;
      } else if (i + 1 == input.size()) {
        break;
      } else {
        out.push_back('=');
      }
    } else {
      out.push_back(input[i]);
    }
  }
  return out;
}

inline std::string unescapeIcsText(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\\' && i + 1 < s.size()) {
      char nxt = s[i + 1];
      if (nxt == 'n' || nxt == 'N') {
        out.push_back('\n');
      } else if (nxt == ',' || nxt == ';' || nxt == '\\') {
        out.push_back(nxt);
      } else {
        out.push_back(nxt);
      }
      ++i;
    } else {
      out.push_back(s[i]);
    }
  }
  return out;
}

inline std::string escapeIcsText(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    if (c == '\\' || c == ',' || c == ';') {
      out.push_back('\\');
      out.push_back(static_cast<char>(c));
    } else if (c == '\n') {
      out += "\\n";
    } else if (c == '\r' || c < 0x20) {
      if (c == '\t') out.push_back(' ');
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

inline bool parseIcsDateTime(const std::string& raw, const std::string& params,
                             int& y, int& m, int& d, int& hh, int& mm,
                             bool& isDateOnly) {
  std::string v = trimStr(raw);
  std::string pUp = toUpperStr(params);
  isDateOnly = (pUp.find("VALUE=DATE") != std::string::npos &&
                pUp.find("DATE-TIME") == std::string::npos);
  if (v.size() < 8) return false;
  for (int i = 0; i < 8; ++i) {
    if (!std::isdigit(static_cast<unsigned char>(v[i]))) return false;
  }
  y = std::atoi(v.substr(0, 4).c_str());
  m = std::clamp(std::atoi(v.substr(4, 2).c_str()), 1, 12);
  d = std::clamp(std::atoi(v.substr(6, 2).c_str()), 1, daysInMonth(y, m));

  if (v.size() == 8 || (v.size() > 8 && v[8] != 'T' && v[8] != 't')) {
    isDateOnly = true;
    hh = 0;
    mm = 0;
    return true;
  }
  if (v.size() < 13) return false;
  hh = std::clamp(std::atoi(v.substr(9, 2).c_str()), 0, 23);
  mm = std::clamp(std::atoi(v.substr(11, 2).c_str()), 0, 59);
  int ss = 0;
  if (v.size() >= 15 && std::isdigit(static_cast<unsigned char>(v[13])) &&
      std::isdigit(static_cast<unsigned char>(v[14]))) {
    ss = std::clamp(std::atoi(v.substr(13, 2).c_str()), 0, 59);
  }
  isDateOnly = false;

  if (!v.empty() && (v.back() == 'Z' || v.back() == 'z')) {
    struct tm utm {};
    utm.tm_year = y - 1900;
    utm.tm_mon = m - 1;
    utm.tm_mday = d;
    utm.tm_hour = hh;
    utm.tm_min = mm;
    utm.tm_sec = ss;
    utm.tm_isdst = 0;
    time_t utc = ::timegm(&utm);
    if (utc != static_cast<time_t>(-1)) {
      struct tm ltm {};
      if (::localtime_r(&utc, &ltm) != nullptr) {
        y = ltm.tm_year + 1900;
        m = ltm.tm_mon + 1;
        d = ltm.tm_mday;
        hh = ltm.tm_hour;
        mm = ltm.tm_min;
      }
    }
  }
  return true;
}

// Parse ISO 8601 duration (e.g. "PT1H30M", "-PT15M", "-P1D") -> signed minutes
inline bool parseIsoDurationMinutes(const std::string& raw, int& minutesOut) {
  std::string s = toUpperStr(trimStr(raw));
  if (s.empty()) return false;
  bool neg = false;
  size_t i = 0;
  if (s[i] == '-') {
    neg = true;
    ++i;
  } else if (s[i] == '+') {
    ++i;
  }
  if (i >= s.size() || s[i] != 'P') return false;
  ++i;
  int64_t totalMin = 0;
  bool inTime = false;
  bool anyNum = false;
  while (i < s.size()) {
    if (s[i] == 'T') {
      inTime = true;
      ++i;
      continue;
    }
    if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    int64_t num = 0;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
      num = num * 10 + (s[i] - '0');
      ++i;
    }
    if (i >= s.size()) return false;
    char unit = s[i++];
    anyNum = true;
    if (unit == 'W') totalMin += num * 7 * 1440;
    else if (unit == 'D') totalMin += num * 1440;
    else if (inTime && unit == 'H') totalMin += num * 60;
    else if (inTime && unit == 'M') totalMin += num;
    else if (inTime && unit == 'S') totalMin += (num + 30) / 60;
  }
  if (!anyNum) return false;
  int res = static_cast<int>(std::clamp<int64_t>(totalMin, 0, 525600));
  minutesOut = neg ? -res : res;
  return true;
}

inline int weekdayCodeTo0Sun(const std::string& code) {
  std::string u = toUpperStr(trimStr(code));
  if (u.size() > 2) {
    u = u.substr(u.size() - 2);
  }
  if (u == "SU") return 0;
  if (u == "MO") return 1;
  if (u == "TU") return 2;
  if (u == "WE") return 3;
  if (u == "TH") return 4;
  if (u == "FR") return 5;
  if (u == "SA") return 6;
  return -1;
}

inline std::vector<CalEvent> parseVcalString(const std::string& raw,
                                             std::string* errOut = nullptr) {
  std::vector<CalEvent> out;
  auto lines = unfoldVcalLines(raw);

  bool inEvent = false;
  bool inAlarm = false;
  bool hasStart = false;
  bool hasEnd = false;
  std::string durationStr;
  std::string aalarmStr;
  CalEvent cur;
  int autoSeq = 1;

  for (const auto& line : lines) {
    std::string t = trimStr(line);
    if (t.empty()) continue;

    size_t colon = t.find(':');
    if (colon == std::string::npos) continue;
    std::string propSpec = t.substr(0, colon);
    std::string val = t.substr(colon + 1);

    std::string propName = propSpec;
    std::string params;
    size_t semi = propSpec.find(';');
    if (semi != std::string::npos) {
      propName = propSpec.substr(0, semi);
      params = propSpec.substr(semi + 1);
    }
    propName = toUpperStr(trimStr(propName));
    std::string pUp = toUpperStr(params);

    if (propName == "BEGIN") {
      std::string blk = toUpperStr(trimStr(val));
      if (blk == "VEVENT") {
        inEvent = true;
        inAlarm = false;
        hasStart = false;
        hasEnd = false;
        durationStr.clear();
        aalarmStr.clear();
        cur = CalEvent{};
      } else if (blk == "VALARM" && inEvent) {
        inAlarm = true;
      }
      continue;
    }
    if (propName == "END") {
      std::string blk = toUpperStr(trimStr(val));
      if (blk == "VALARM") {
        inAlarm = false;
      } else if (blk == "VEVENT" && inEvent) {
        inEvent = false;
        inAlarm = false;
        if (hasStart) {
          if (cur.uid.empty()) {
            cur.uid = "bananarchy-ev-" + std::to_string(autoSeq++) + "-" +
                      formatYMDCompact(cur.startYear, cur.startMonth, cur.startDay);
          }
          if (!hasEnd) {
            cur.endYear = cur.startYear;
            cur.endMonth = cur.startMonth;
            cur.endDay = cur.startDay;
            cur.endHour = cur.startHour;
            cur.endMin = cur.startMin;
            int durMin = 0;
            if (!durationStr.empty() && parseIsoDurationMinutes(durationStr, durMin) &&
                durMin > 0) {
              int tot = cur.startHour * 60 + cur.startMin + durMin;
              int addD = tot / 1440;
              tot %= 1440;
              addDaysToYMD(cur.endYear, cur.endMonth, cur.endDay, addD);
              if (cur.allDay && addD > 0) {
                addDaysToYMD(cur.endYear, cur.endMonth, cur.endDay, -1);
              }
              cur.endHour = tot / 60;
              cur.endMin = tot % 60;
            } else if (!cur.allDay) {
              int tot = cur.startHour * 60 + cur.startMin + 60;
              if (tot >= 1440) {
                addDaysToYMD(cur.endYear, cur.endMonth, cur.endDay, 1);
                tot -= 1440;
              }
              cur.endHour = tot / 60;
              cur.endMin = tot % 60;
            }
          } else if (cur.allDay &&
                     compareYMD(cur.endYear, cur.endMonth, cur.endDay,
                                cur.startYear, cur.startMonth, cur.startDay) > 0) {
            // Convert RFC 5545 exclusive all-day DTEND to inclusive end date
            addDaysToYMD(cur.endYear, cur.endMonth, cur.endDay, -1);
          }

          // Fallback for vCal 1.0 AALARM / DALARM datetime trigger
          if (cur.reminderMin < 0 && !aalarmStr.empty()) {
            size_t sc = aalarmStr.find(';');
            std::string dtTok = (sc == std::string::npos) ? aalarmStr : aalarmStr.substr(0, sc);
            int ay = 0, am = 0, ad = 0, ah = 0, amin = 0;
            bool adOnly = false;
            if (parseIcsDateTime(dtTok, "", ay, am, ad, ah, amin, adOnly)) {
              int64_t evTotal = daysFromCivil(cur.startYear, cur.startMonth, cur.startDay) * 1440 +
                                (cur.allDay ? 9 * 60 : (cur.startHour * 60 + cur.startMin));
              int64_t alTotal = daysFromCivil(ay, am, ad) * 1440 + (ah * 60 + amin);
              int64_t diff = evTotal - alTotal;
              if (diff >= 0 && diff <= 10080) {
                cur.reminderMin = static_cast<int>(diff);
              }
            }
          }

          if (cur.summary.empty()) cur.summary = "Untitled Event";
          out.push_back(cur);
        }
      }
      continue;
    }

    if (!inEvent) continue;

    if (pUp.find("QUOTED-PRINTABLE") != std::string::npos) {
      val = decodeQuotedPrintable(val);
    }

    if (inAlarm) {
      if (propName == "TRIGGER") {
        int mSigned = 0;
        if (parseIsoDurationMinutes(val, mSigned)) {
          cur.reminderMin = std::max(0, -mSigned);
        }
      }
      continue;
    }

    if (propName == "UID") {
      cur.uid = trimStr(val);
    } else if (propName == "SUMMARY") {
      cur.summary = trimStr(unescapeIcsText(val));
    } else if (propName == "LOCATION") {
      cur.location = trimStr(unescapeIcsText(val));
    } else if (propName == "DESCRIPTION") {
      cur.description = trimStr(unescapeIcsText(val));
    } else if (propName == "X-BANANARCHY-RINGTONE") {
      cur.ringtone = trimStr(val);
    } else if (propName == "DTSTART") {
      bool dOnly = false;
      if (parseIcsDateTime(val, params, cur.startYear, cur.startMonth,
                           cur.startDay, cur.startHour, cur.startMin, dOnly)) {
        cur.allDay = dOnly;
        hasStart = true;
      }
    } else if (propName == "DTEND") {
      bool dOnly = false;
      if (parseIcsDateTime(val, params, cur.endYear, cur.endMonth,
                           cur.endDay, cur.endHour, cur.endMin, dOnly)) {
        hasEnd = true;
      }
    } else if (propName == "DURATION") {
      durationStr = trimStr(val);
    } else if (propName == "AALARM" || propName == "DALARM") {
      if (aalarmStr.empty()) aalarmStr = trimStr(val);
    } else if (propName == "RRULE") {
      std::string r = toUpperStr(trimStr(val));
      // Handle vCal 1.0 shorthand like "D1 #0" or "W1 MO WE #0" as well as RFC 5545 KEY=VAL
      if (r.find("FREQ=") != std::string::npos) {
        std::stringstream rs(r);
        std::string part;
        while (std::getline(rs, part, ';')) {
          size_t eq = part.find('=');
          if (eq == std::string::npos) continue;
          std::string rk = trimStr(part.substr(0, eq));
          std::string rv = trimStr(part.substr(eq + 1));
          if (rk == "FREQ") cur.rruleFreq = rv;
          else if (rk == "INTERVAL") cur.rruleInterval = std::max(1, std::atoi(rv.c_str()));
          else if (rk == "BYDAY") cur.rruleByDay = rv;
          else if (rk == "COUNT") cur.rruleCount = std::max(0, std::atoi(rv.c_str()));
          else if (rk == "UNTIL" && rv.size() >= 8) cur.rruleUntil = rv.substr(0, 8);
        }
      } else if (!r.empty()) {
        std::stringstream rs(r);
        std::string tok;
        rs >> tok;
        if (!tok.empty()) {
          char fc = tok[0];
          int iv = (tok.size() > 1) ? std::max(1, std::atoi(tok.substr(1).c_str())) : 1;
          if (fc == 'D') cur.rruleFreq = "DAILY";
          else if (fc == 'W') cur.rruleFreq = "WEEKLY";
          else if (fc == 'M') cur.rruleFreq = "MONTHLY";
          else if (fc == 'Y') cur.rruleFreq = "YEARLY";
          cur.rruleInterval = iv;
          std::string rest;
          while (rs >> rest) {
            if (rest[0] == '#') {
              cur.rruleCount = std::max(0, std::atoi(rest.substr(1).c_str()));
            } else if (rest.size() == 2 && weekdayCodeTo0Sun(rest) >= 0) {
              if (!cur.rruleByDay.empty()) cur.rruleByDay += ",";
              cur.rruleByDay += rest;
            }
          }
        }
      }
    }
  }

  if (out.empty() && errOut) {
    *errOut = "No valid calendar events found";
  }
  return out;
}

inline std::vector<CalEvent> parseVcalFile(const std::string& path,
                                           std::string* errOut = nullptr) {
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    if (errOut) *errOut = "Cannot open calendar file";
    return {};
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  return parseVcalString(ss.str(), errOut);
}

inline bool eventMatchesWeeklyDay(const CalEvent& ev, int candWday0Sun) {
  if (ev.rruleByDay.empty()) {
    return candWday0Sun == dayOfWeek0Sun(ev.startYear, ev.startMonth, ev.startDay);
  }
  std::stringstream ss(ev.rruleByDay);
  std::string tok;
  while (std::getline(ss, tok, ',')) {
    if (weekdayCodeTo0Sun(tok) == candWday0Sun) return true;
  }
  return false;
}

inline bool occursOnDate(const CalEvent& ev, int y, int m, int d) {
  if (compareYMD(y, m, d, ev.startYear, ev.startMonth, ev.startDay) < 0) {
    return false;
  }
  if (!ev.rruleUntil.empty() && ev.rruleUntil.size() >= 8) {
    int uy = std::atoi(ev.rruleUntil.substr(0, 4).c_str());
    int um = std::atoi(ev.rruleUntil.substr(4, 2).c_str());
    int ud = std::atoi(ev.rruleUntil.substr(6, 2).c_str());
    if (compareYMD(y, m, d, uy, um, ud) > 0) return false;
  }

  if (ev.rruleFreq.empty()) {
    return compareYMD(y, m, d, ev.endYear, ev.endMonth, ev.endDay) <= 0;
  }

  int64_t startDays = daysFromCivil(ev.startYear, ev.startMonth, ev.startDay);
  int64_t candDays = daysFromCivil(y, m, d);
  int64_t diffDays = candDays - startDays;
  int interval = std::max(1, ev.rruleInterval);

  if (ev.rruleFreq == "DAILY") {
    if (diffDays % interval != 0) return false;
    if (ev.rruleCount > 0 && (diffDays / interval + 1) > ev.rruleCount) {
      return false;
    }
    return true;
  }
  if (ev.rruleFreq == "WEEKLY") {
    int64_t wStart = mondayWeekIndex(startDays);
    int64_t wCand = mondayWeekIndex(candDays);
    int64_t wDiff = wCand - wStart;
    if (wDiff < 0 || (wDiff % interval) != 0) return false;
    int candWday = dayOfWeek0Sun(y, m, d);
    if (!eventMatchesWeeklyDay(ev, candWday)) return false;
    if (ev.rruleCount > 0) {
      int occCount = 0;
      for (int64_t ds = startDays; ds <= candDays; ++ds) {
        int64_t wd = mondayWeekIndex(ds) - wStart;
        if (wd >= 0 && (wd % interval) == 0) {
          int cy = 0, cm = 0, cd = 0;
          civilFromDays(ds, cy, cm, cd);
          if (eventMatchesWeeklyDay(ev, dayOfWeek0Sun(cy, cm, cd))) {
            ++occCount;
            if (occCount > ev.rruleCount) return false;
          }
        }
      }
      if (occCount <= 0 || occCount > ev.rruleCount) return false;
    }
    return true;
  }
  if (ev.rruleFreq == "MONTHLY") {
    int mDiff = (y - ev.startYear) * 12 + (m - ev.startMonth);
    if (mDiff < 0 || (mDiff % interval) != 0 || d != ev.startDay) return false;
    if (ev.rruleCount > 0 && (mDiff / interval + 1) > ev.rruleCount) {
      return false;
    }
    return true;
  }
  if (ev.rruleFreq == "YEARLY") {
    int yDiff = y - ev.startYear;
    if (yDiff < 0 || (yDiff % interval) != 0 ||
        m != ev.startMonth || d != ev.startDay) {
      return false;
    }
    if (ev.rruleCount > 0 && (yDiff / interval + 1) > ev.rruleCount) {
      return false;
    }
    return true;
  }
  return false;
}

struct ReminderTrigger {
  time_t fireEpoch = static_cast<time_t>(-1);
  time_t eventEpoch = static_cast<time_t>(-1);
  int occYear = 0;
  int occMonth = 0;
  int occDay = 0;
};

inline ReminderTrigger computeNextReminder(const CalEvent& ev, time_t now) {
  ReminderTrigger none;
  if (ev.reminderMin < 0) return none;

  struct tm lt {};
  if (::localtime_r(&now, &lt) == nullptr) return none;

  int baseY = lt.tm_year + 1900;
  int baseM = lt.tm_mon + 1;
  int baseD = lt.tm_mday;
  int maxDaysAhead = ev.rruleFreq.empty()
                         ? std::max(2, ev.reminderMin / 1440 + 3)
                         : 370;

  if (ev.rruleFreq.empty()) {
    struct tm evTm {};
    evTm.tm_year = ev.startYear - 1900;
    evTm.tm_mon = ev.startMonth - 1;
    evTm.tm_mday = ev.startDay;
    evTm.tm_hour = ev.allDay ? 9 : ev.startHour;
    evTm.tm_min = ev.allDay ? 0 : ev.startMin;
    evTm.tm_sec = 0;
    evTm.tm_isdst = -1;
    time_t evEp = ::mktime(&evTm);
    if (evEp == static_cast<time_t>(-1)) return none;
    time_t trig = evEp - static_cast<time_t>(ev.reminderMin) * 60;
    if (trig > now) {
      return {trig, evEp, ev.startYear, ev.startMonth, ev.startDay};
    }
    return none;
  }

  for (int off = 0; off <= maxDaysAhead; ++off) {
    int cy = baseY, cm = baseM, cd = baseD;
    addDaysToYMD(cy, cm, cd, off);
    if (!occursOnDate(ev, cy, cm, cd)) continue;

    struct tm evTm {};
    evTm.tm_year = cy - 1900;
    evTm.tm_mon = cm - 1;
    evTm.tm_mday = cd;
    evTm.tm_hour = ev.allDay ? 9 : ev.startHour;
    evTm.tm_min = ev.allDay ? 0 : ev.startMin;
    evTm.tm_sec = 0;
    evTm.tm_isdst = -1;
    time_t evEp = ::mktime(&evTm);
    if (evEp == static_cast<time_t>(-1)) continue;
    time_t trig = evEp - static_cast<time_t>(ev.reminderMin) * 60;
    if (trig > now) {
      return {trig, evEp, cy, cm, cd};
    }
  }
  return none;
}

inline std::string serializeIcs(const std::vector<CalEvent>& events) {
  std::ostringstream out;
  out << "BEGIN:VCALENDAR\r\n"
      << "VERSION:2.0\r\n"
      << "PRODID:-//Bananarchy Linux//NeoUI Calendar//EN\r\n";

  for (size_t i = 0; i < events.size(); ++i) {
    const auto& ev = events[i];
    std::string uid = ev.uid.empty()
                          ? ("bananarchy-ev-" + std::to_string(i + 1) + "-" +
                             formatYMDCompact(ev.startYear, ev.startMonth, ev.startDay))
                          : ev.uid;
    out << "BEGIN:VEVENT\r\n"
        << "UID:" << escapeIcsText(uid) << "\r\n"
        << "SUMMARY:" << escapeIcsText(ev.summary.empty() ? "Event" : ev.summary)
        << "\r\n";

    if (ev.allDay) {
      out << "DTSTART;VALUE=DATE:"
          << formatYMDCompact(ev.startYear, ev.startMonth, ev.startDay) << "\r\n";
      int ey = ev.endYear, em = ev.endMonth, ed = ev.endDay;
      if (compareYMD(ey, em, ed, ev.startYear, ev.startMonth, ev.startDay) < 0) {
        ey = ev.startYear;
        em = ev.startMonth;
        ed = ev.startDay;
      }
      addDaysToYMD(ey, em, ed, 1);  // RFC 5545 exclusive DTEND
      out << "DTEND;VALUE=DATE:" << formatYMDCompact(ey, em, ed) << "\r\n";
    } else {
      char sbuf[32], ebuf[32];
      std::snprintf(sbuf, sizeof(sbuf), "%04d%02d%02dT%02d%02d00",
                    ev.startYear, ev.startMonth, ev.startDay,
                    std::clamp(ev.startHour, 0, 23), std::clamp(ev.startMin, 0, 59));
      std::snprintf(ebuf, sizeof(ebuf), "%04d%02d%02dT%02d%02d00",
                    ev.endYear, ev.endMonth, ev.endDay,
                    std::clamp(ev.endHour, 0, 23), std::clamp(ev.endMin, 0, 59));
      out << "DTSTART:" << sbuf << "\r\n"
          << "DTEND:" << ebuf << "\r\n";
    }

    if (!ev.location.empty()) {
      out << "LOCATION:" << escapeIcsText(ev.location) << "\r\n";
    }
    if (!ev.description.empty()) {
      out << "DESCRIPTION:" << escapeIcsText(ev.description) << "\r\n";
    }
    if (!ev.ringtone.empty()) {
      out << "X-BANANARCHY-RINGTONE:" << escapeIcsText(ev.ringtone) << "\r\n";
    }
    if (!ev.rruleFreq.empty()) {
      out << "RRULE:FREQ=" << toUpperStr(ev.rruleFreq);
      if (ev.rruleInterval > 1) {
        out << ";INTERVAL=" << ev.rruleInterval;
      }
      if (ev.rruleFreq == "WEEKLY" && !ev.rruleByDay.empty()) {
        out << ";BYDAY=" << toUpperStr(ev.rruleByDay);
      }
      if (ev.rruleCount > 0) {
        out << ";COUNT=" << ev.rruleCount;
      }
      if (!ev.rruleUntil.empty()) {
        out << ";UNTIL=" << ev.rruleUntil;
      }
      out << "\r\n";
    }
    if (ev.reminderMin >= 0) {
      out << "BEGIN:VALARM\r\n"
          << "ACTION:DISPLAY\r\n"
          << "DESCRIPTION:" << escapeIcsText(ev.summary.empty() ? "Reminder" : ev.summary)
          << "\r\n";
      if (ev.reminderMin == 0) {
        out << "TRIGGER:PT0M\r\n";
      } else if (ev.reminderMin % 1440 == 0) {
        out << "TRIGGER:-P" << (ev.reminderMin / 1440) << "D\r\n";
      } else if (ev.reminderMin % 60 == 0) {
        out << "TRIGGER:-PT" << (ev.reminderMin / 60) << "H\r\n";
      } else {
        out << "TRIGGER:-PT" << ev.reminderMin << "M\r\n";
      }
      out << "END:VALARM\r\n";
    }
    out << "END:VEVENT\r\n";
  }

  out << "END:VCALENDAR\r\n";
  return out.str();
}

inline bool writeIcsFileAtomic(const std::string& path,
                               const std::vector<CalEvent>& events,
                               std::string* errOut = nullptr) {
  ensureParentDir(path);
  std::string payload = serializeIcs(events);
  std::string tmpPath = path + ".tmp." + std::to_string(::getpid());
  {
    std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      if (errOut) *errOut = "Cannot write temporary calendar file";
      return false;
    }
    out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    out.flush();
    if (!out.good()) {
      out.close();
      ::unlink(tmpPath.c_str());
      if (errOut) *errOut = "Write error saving calendar";
      return false;
    }
  }
  if (::rename(tmpPath.c_str(), path.c_str()) != 0) {
    ::unlink(tmpPath.c_str());
    if (errOut) *errOut = "Rename failed saving calendar";
    return false;
  }
  return true;
}

}  // namespace vcal
}  // namespace bananarchy
