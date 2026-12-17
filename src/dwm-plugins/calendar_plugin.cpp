// SPDX-License-Identifier: GPL-2.0-only
// Bananarchy NeoUI Calendar, Organizer, Reminder Alarm & vCal Plugin
// (calendar.so / xcalendar)

#include "alarm_audio.h"
#include "plugin_i18n.h"
#include "vcal.h"
#include "../sxmo-dwm/dwm_plugin.h"

#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <dirent.h>
#include <pango/pangoxft.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <set>
#include <string>
#include <vector>

#ifdef None
#undef None
#endif

namespace {

using namespace bananarchy;
using namespace bananarchy::vcal;
using namespace bananarchy::alarm;

constexpr const char* kCalendarAlarmPidFile = "/tmp/xcalendar_alarm.pid";
constexpr const char* kIconCal = "\xef\x81\xb3";
constexpr int kMaxReminderRingSec = 300;
constexpr int kSnoozeMinutesDefault = 10;

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) {
  gRunning = 0;
}

bool isFlipLidClosed() {
  int fd = ::open("/run/bananarchy/lid-state", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  char buf[32];
  ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
  ::close(fd);
  if (n <= 0) return false;
  buf[n] = '\0';
  return bananarchy::trimStr(buf) == "closed";
}

bool isVcalExt(const std::string& name) {
  size_t dot = name.rfind('.');
  if (dot == std::string::npos || dot + 1 >= name.size()) return false;
  std::string ext = toLowerStr(name.substr(dot + 1));
  return ext == "ics" || ext == "vcs";
}

const char* monthNameShort(int m) {
  return neoui_month_name(std::clamp(m, 1, 12) - 1, 1);
}

const char* monthNameFull(int m) {
  return neoui_month_name(std::clamp(m, 1, 12) - 1, 0);
}

const char* rruleLabel(const std::string& freq) {
  if (freq.empty()) return _("None");
  if (freq == "DAILY") return _("Daily");
  if (freq == "WEEKLY") return _("Weekly");
  if (freq == "MONTHLY") return _("Monthly");
  if (freq == "YEARLY") return _("Yearly");
  return freq.c_str();
}

std::string reminderLabel(int min) {
  if (min < 0) return _("None");
  if (min == 0) return _("At time");
  if (min < 60) return trFmt(_("%dm before"), min);
  if (min == 60) return _("1h before");
  if (min % 1440 == 0) return trFmt(_("%dd before"), min / 1440);
  return trFmt(_("%dh before"), min / 60);
}

enum class CalOptId {
  NewEvent = 0,
  EditEvent,
  EditSelected,
  DeleteEvent,
  DeleteSelected,
  Agenda,
  GoToToday,
  ImportVcal,
  ExportSingle,
  ExportAll,
  Back,
  Close,
};

enum class ViewMode {
  Month = 0,
  Day = 1,
  Agenda = 2,
  Detail = 3,
  Edit = 4,
  PickTone = 5,
  PickVcalFile = 6,
  PickVcalDir = 7,
  Options = 8,
  Reminder = 9,
};

struct DayEventRef {
  int evIdx = -1;
};

struct AgendaRow {
  int year = 0;
  int month = 0;
  int day = 0;
  int evIdx = -1;
};

struct CalPickerEntry {
  std::string name;
  std::string path;
  bool isDir = false;
  bool isSelectCurrent = false;
};

struct SnoozedReminder {
  time_t fireEpoch = 0;
  CalEvent snapshot;
};

int runCalendarApp(int argc, char** argv) {
  gRunning = 1;
  std::setlocale(LC_ALL, "");
  XSetLocaleModifiers("");

  bool isPreload = false;
  std::string initArg;
  for (int i = 1; i < argc; ++i) {
    if (!argv[i]) continue;
    if (std::strcmp(argv[i], "--preload") == 0) {
      isPreload = true;
    } else if (initArg.empty()) {
      initArg = argv[i];
    }
  }

  std::string calFile = getDefaultCalendarFilePath();
  std::vector<CalEvent> events = parseVcalFile(calFile);

  auto hasAnyUpcomingReminder = [&]() {
    time_t now = ::time(nullptr);
    for (const auto& ev : events) {
      if (computeNextReminder(ev, now).fireEpoch > now) {
        return true;
      }
    }
    return false;
  };

  if (isPreload && !hasAnyUpcomingReminder()) {
    // No reminders armed on boot -> exit with 0 MB idle RAM.
    return 0;
  }

  int lockFd = acquirePluginDaemonLock("calendar");
  if (lockFd < 0) {
    if (!isPreload) {
      sendPluginCommand("calendar", initArg.empty() ? "OPEN" : ("OPEN " + initArg));
    }
    return 0;
  }

  std::string daemonPidPath = getPluginDaemonPidPath("calendar");
  std::string activePidPath = getRuntimeFile("xcalendar.pid");
  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));
  int fifoFd = setupPluginDaemonFifo("calendar");

  struct sigaction sa {};
  sa.sa_handler = handleSignal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);

  int timerFd = ::timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK | TFD_CLOEXEC);

  NeoWindow neo;
  if (!neo.create("xcalendar", "XCalendar", "Calendar")) {
    if (timerFd >= 0) ::close(timerFd);
    if (fifoFd >= 0) ::close(fifoFd);
    ::unlink(daemonPidPath.c_str());
    ::close(lockFd);
    return 1;
  }

  Display* dpy = neo.dpy;
  Window win = neo.win;
  Pixmap pix = neo.pix;
  GC gc = neo.gc;
  PangoLayout* layoutMain = neo.layoutMain;
  PangoLayout* layoutSmall = neo.layoutSmall;
  PangoLayout* layoutIcon = neo.layoutIcon;
  PangoLayout* layoutNum = neo.layoutNum;
  PluginTheme& pt = neo.theme;
  initPluginI18n(&pt);

  time_t initNow = ::time(nullptr);
  struct tm initTm {};
  ::localtime_r(&initNow, &initTm);
  int todayY = initTm.tm_year + 1900;
  int todayM = initTm.tm_mon + 1;
  int todayD = initTm.tm_mday;

  int viewYear = todayY;
  int viewMonth = todayM;
  int cursorY = todayY;
  int cursorM = todayM;
  int cursorD = todayD;

  ViewMode mode = ViewMode::Month;
  ViewMode detailReturnMode = ViewMode::Day;
  ViewMode optionsOriginMode = ViewMode::Month;
  ViewMode pickerReturnMode = ViewMode::Month;

  std::vector<DayEventRef> dayEvents;
  int daySelected = 0;
  int dayScroll = 0;

  std::vector<AgendaRow> agendaRows;
  int agendaSelected = 0;
  int agendaScroll = 0;

  int detailEvIdx = -1;
  int detailScroll = 0;

  // Edit event state
  bool editIsNew = true;
  int editEvIdx = -1;
  CalEvent editEv;
  int editField = 0;
  constexpr int kEditFieldCount = 10;
  int editScroll = 0;
  std::string editDateBuf;
  PhoneMultiTap textTap;
  textTap.allowSym = true;
  textTap.titleCaseWords = true;
  textTap.mode = 0;

  auto commitActiveTextTap = [&]() {
    if (editField == 0) textTap.commitPinyinInto(editEv.summary);
    else if (editField == 8) textTap.commitPinyinInto(editEv.location);
    else if (editField == 9) textTap.commitPinyinInto(editEv.description);
    textTap.commitTap();
  };

  auto buildCalendarOptions = [&]() -> std::vector<std::pair<CalOptId, const char*>> {
    if (optionsOriginMode == ViewMode::Detail) {
      return {
        {CalOptId::EditEvent, _("Edit Event")},
        {CalOptId::ExportSingle, _("Export .ics")},
        {CalOptId::DeleteEvent, _("Delete Event")},
        {CalOptId::Back, _("Back")},
      };
    }
    std::vector<std::pair<CalOptId, const char*>> opts = {
      {CalOptId::NewEvent, _("New Event")},
      {CalOptId::Agenda, _("Agenda (30d)")},
      {CalOptId::GoToToday, _("Go to Today")},
      {CalOptId::ImportVcal, _("Import .ics / .vcs")},
      {CalOptId::ExportAll, _("Export All .ics")},
      {CalOptId::Close, _("Close")},
    };
    if (optionsOriginMode == ViewMode::Day && !dayEvents.empty()) {
      opts.insert(opts.begin() + 1, {CalOptId::EditSelected, _("Edit Selected")});
      opts.insert(opts.begin() + 2, {CalOptId::DeleteSelected, _("Delete Selected")});
    }
    return opts;
  };

  // Options menu
  int optSelected = 0;

  // Ringtone picker
  std::vector<AlarmToneEntry> tones;
  int toneSelected = 0;
  int toneScroll = 0;

  // File / folder picker
  std::string pickerDir;
  std::vector<CalPickerEntry> pickerEntries;
  int pickerSelected = 0;
  int pickerScroll = 0;
  bool pickerExportSingle = false;

  // Reminder scheduling / ringing
  std::vector<SnoozedReminder> snoozes;
  std::set<std::string> firedKeys;
  time_t armedEpoch = static_cast<time_t>(-1);
  int armedEvIdx = -1;
  bool isRinging = false;
  bool ringOpenedLocked = false;
  bool ringWasVisible = false;
  CalEvent ringingEv;
  int64_t ringStartMs = 0;
  int64_t lastVibeMs = 0;
  AlarmAudioPlayer audio;

  std::string toastMsg;
  int64_t toastUntilMs = 0;
  auto setToast = [&](const std::string& msg, int ms = 2800) {
    toastMsg = msg;
    toastUntilMs = nowMs() + ms;
  };

  bool visible = false;
  int64_t openStartMs = 0;
  int64_t startupIgnoreUntilMs = 0;
  bool initialSoftkeysReleased = true;

  auto refreshToday = [&]() {
    time_t n = ::time(nullptr);
    struct tm t {};
    ::localtime_r(&n, &t);
    todayY = t.tm_year + 1900;
    todayM = t.tm_mon + 1;
    todayD = t.tm_mday;
  };

  auto rebuildDayEvents = [&]() {
    dayEvents.clear();
    for (size_t i = 0; i < events.size(); ++i) {
      if (occursOnDate(events[i], cursorY, cursorM, cursorD)) {
        dayEvents.push_back({static_cast<int>(i)});
      }
    }
    std::sort(dayEvents.begin(), dayEvents.end(), [&](const DayEventRef& a, const DayEventRef& b) {
      const auto& ea = events[a.evIdx];
      const auto& eb = events[b.evIdx];
      if (ea.allDay != eb.allDay) return ea.allDay;
      if (ea.startHour != eb.startHour) return ea.startHour < eb.startHour;
      if (ea.startMin != eb.startMin) return ea.startMin < eb.startMin;
      return ea.summary < eb.summary;
    });
    if (daySelected >= static_cast<int>(dayEvents.size())) {
      daySelected = std::max(0, static_cast<int>(dayEvents.size()) - 1);
    }
  };

  auto rebuildAgenda = [&]() {
    refreshToday();
    agendaRows.clear();
    for (int off = 0; off < 30; ++off) {
      int y = todayY, m = todayM, d = todayD;
      addDaysToYMD(y, m, d, off);
      std::vector<int> dayIdx;
      for (size_t i = 0; i < events.size(); ++i) {
        if (occursOnDate(events[i], y, m, d)) {
          dayIdx.push_back(static_cast<int>(i));
        }
      }
      std::sort(dayIdx.begin(), dayIdx.end(), [&](int a, int b) {
        const auto& ea = events[a];
        const auto& eb = events[b];
        if (ea.allDay != eb.allDay) return ea.allDay;
        if (ea.startHour != eb.startHour) return ea.startHour < eb.startHour;
        return ea.startMin < eb.startMin;
      });
      for (int idx : dayIdx) {
        agendaRows.push_back({y, m, d, idx});
      }
    }
    if (agendaSelected >= static_cast<int>(agendaRows.size())) {
      agendaSelected = std::max(0, static_cast<int>(agendaRows.size()) - 1);
    }
  };

  auto armNextReminderTimer = [&]() {
    armedEpoch = static_cast<time_t>(-1);
    armedEvIdx = -1;
    if (timerFd < 0) return;

    time_t now = ::time(nullptr);
    for (const auto& sn : snoozes) {
      if (sn.fireEpoch > now && (armedEpoch < 0 || sn.fireEpoch < armedEpoch)) {
        armedEpoch = sn.fireEpoch;
        armedEvIdx = -2;
      }
    }
    for (size_t i = 0; i < events.size(); ++i) {
      ReminderTrigger trig = computeNextReminder(events[i], now);
      if (trig.fireEpoch > now &&
          (armedEpoch < 0 || trig.fireEpoch < armedEpoch)) {
        armedEpoch = trig.fireEpoch;
        armedEvIdx = static_cast<int>(i);
      }
    }

    struct itimerspec its {};
    if (armedEpoch > 0) {
      its.it_value.tv_sec = armedEpoch;
      its.it_value.tv_nsec = 0;
      ::timerfd_settime(timerFd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET,
                        &its, nullptr);
    } else {
      ::timerfd_settime(timerFd, 0, &its, nullptr);
    }
  };

  auto importVcalFromPath = [&](const std::string& rawPath) {
    std::string path = bananarchy::trimStr(rawPath);
    if (isDuressMode()) {
      char resolved[4096];
      std::string duressRoot = kDuressHomeDirPath;
      if (::realpath(path.c_str(), resolved) == nullptr) {
        setToast(_("Calendar file unavailable"));
        return;
      }
      std::string r(resolved);
      if (r != duressRoot && r.rfind(duressRoot + "/", 0) != 0) {
        setToast(_("Path outside Duress sandbox"));
        return;
      }
      path = r;
    }

    std::string err;
    std::vector<CalEvent> parsed = parseVcalFile(path, &err);
    if (parsed.empty()) {
      setToast(err.empty() ? std::string(_("No events in file")) : err);
      return;
    }
    int added = 0;
    int dups = 0;
    for (const auto& ev : parsed) {
      bool exists = false;
      for (const auto& cur : events) {
        if ((!ev.uid.empty() && cur.uid == ev.uid) ||
            (toLowerStr(cur.summary) == toLowerStr(ev.summary) &&
             cur.startYear == ev.startYear && cur.startMonth == ev.startMonth &&
             cur.startDay == ev.startDay && cur.allDay == ev.allDay &&
             cur.startHour == ev.startHour && cur.startMin == ev.startMin)) {
          exists = true;
          break;
        }
      }
      if (exists) {
        ++dups;
      } else {
        events.push_back(ev);
        ++added;
      }
    }
    if (added > 0) {
      if (!writeIcsFileAtomic(calFile, events)) {
        setToast(_("Failed saving calendar"));
        return;
      }
      armNextReminderTimer();
      rebuildDayEvents();
      rebuildAgenda();
      setToast(dups > 0 ? trFmt(_("Imported %d (%d dup)"), added, dups)
                        : trFmt(_("Imported %d"), added));
    } else {
      setToast(trFmt(_("All %d already present"), dups));
    }
  };

  auto loadVcalPickerDir = [&](const std::string& dirPath, bool dirsOnly) {
    pickerDir = dirPath.empty() ? getHomeDir() : dirPath;
    if (isDuressMode()) {
      char resolved[4096];
      std::string duressRoot = kDuressHomeDirPath;
      if (::realpath(pickerDir.c_str(), resolved) != nullptr) {
        std::string r(resolved);
        if (r == duressRoot || r.rfind(duressRoot + "/", 0) == 0) {
          pickerDir = r;
        } else {
          pickerDir = duressRoot;
        }
      } else {
        pickerDir = duressRoot;
      }
    }
    pickerEntries.clear();
    if (dirsOnly) {
      pickerEntries.push_back({_("[Save Here]"), pickerDir, false, true});
    }
    if (pickerDir != "/" &&
        (!isDuressMode() || pickerDir != kDuressHomeDirPath)) {
      size_t sl = pickerDir.rfind('/');
      std::string parent = (sl == 0) ? "/" : pickerDir.substr(0, sl);
      pickerEntries.push_back({"..", parent, true, false});
    }
    if (!isDuressMode() && pickerDir != "/media/sdcard" &&
        ::access("/media/sdcard", F_OK) == 0) {
      pickerEntries.push_back({_("SD Card"), "/media/sdcard", true, false});
    }
    DIR* d = ::opendir(pickerDir.c_str());
    std::vector<CalPickerEntry> subDirs, subFiles;
    if (d) {
      while (struct dirent* ent = ::readdir(d)) {
        if (ent->d_name[0] == '.') continue;
        std::string full = (pickerDir == "/" ? "" : pickerDir) + "/" + ent->d_name;
        struct stat st {};
        if (::stat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
          subDirs.push_back({ent->d_name, full, true, false});
        } else if (!dirsOnly && S_ISREG(st.st_mode) && isVcalExt(ent->d_name)) {
          subFiles.push_back({ent->d_name, full, false, false});
        }
      }
      ::closedir(d);
    }
    std::sort(subDirs.begin(), subDirs.end(),
              [](const CalPickerEntry& a, const CalPickerEntry& b) {
                return toLowerStr(a.name) < toLowerStr(b.name);
              });
    std::sort(subFiles.begin(), subFiles.end(),
              [](const CalPickerEntry& a, const CalPickerEntry& b) {
                return toLowerStr(a.name) < toLowerStr(b.name);
              });
    pickerEntries.insert(pickerEntries.end(), subDirs.begin(), subDirs.end());
    pickerEntries.insert(pickerEntries.end(), subFiles.begin(), subFiles.end());
    pickerSelected = 0;
    pickerScroll = 0;
  };

  auto exportVcalToDir = [&](const std::string& dirPath, bool singleEv) {
    std::string targetDir = bananarchy::trimStr(dirPath);
    if (targetDir.empty()) targetDir = getHomeDir();
    if (isDuressMode()) {
      char resolved[4096];
      std::string duressRoot = kDuressHomeDirPath;
      if (::realpath(targetDir.c_str(), resolved) == nullptr) {
        setToast(_("Export unavailable"));
        return;
      }
      std::string r(resolved);
      if (r != duressRoot && r.rfind(duressRoot + "/", 0) != 0) {
        setToast(_("Path outside Duress sandbox"));
        return;
      }
      targetDir = r;
    }

    std::vector<CalEvent> toExport;
    std::string fileName;
    if (singleEv) {
      if (detailEvIdx < 0 || detailEvIdx >= static_cast<int>(events.size())) {
        setToast(_("No event selected"));
        return;
      }
      toExport.push_back(events[detailEvIdx]);
      std::string stem;
      for (unsigned char c : events[detailEvIdx].summary) {
        if (std::isalnum(c)) stem.push_back(static_cast<char>(c));
        else if ((c == ' ' || c == '-' || c == '_') && (stem.empty() || stem.back() != '_')) {
          stem.push_back('_');
        }
        if (stem.size() >= 24) break;
      }
      if (stem.empty()) stem = "event";
      fileName = "cal_" + stem + ".ics";
    } else {
      if (events.empty()) {
        setToast(_("No events to export"));
        return;
      }
      toExport = events;
      refreshToday();
      fileName = "calendar_" + formatYMDCompact(todayY, todayM, todayD) + ".ics";
    }

    std::string dstPath = targetDir + "/" + fileName;
    std::string err;
    if (!writeIcsFileAtomic(dstPath, toExport, &err)) {
      setToast(err.empty() ? std::string(_("Export failed")) : err);
    } else {
      setToast(trFmt(_("Saved %s"), fileName.c_str()));
    }
  };

  auto render = [&]() {
    neo.clearBg();

    if (mode == ViewMode::Reminder) {
      time_t now = ::time(nullptr);
      struct tm lt {};
      ::localtime_r(&now, &lt);
      bool locked = ringOpenedLocked || isPhonePasscodeLocked();

      XSetForeground(dpy, gc, pt.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 32);
      XSetForeground(dpy, gc, pt.spec.accent);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 3);
      neo.drawPango(layoutIcon, &pt.colYellow, 10, 5, 22, kIconCal);
      neo.drawPango(layoutMain, &pt.colYellow, 32, 5, 22, _("REMINDER"),
                    kWinWidth - 42, 0);

      neo.drawPango(layoutNum, &pt.colWhite, 8, 48, 44,
                    ringingEv.allDay ? _("All Day")
                                     : formatHM(ringingEv.startHour, ringingEv.startMin),
                    kWinWidth - 16, 1);

      neo.drawPango(layoutMain, &pt.colLight, 12, 104, 62,
                    ringingEv.summary.empty() ? std::string(_("Calendar Event")) : ringingEv.summary,
                    kWinWidth - 24, 1);

      if (!locked && !ringingEv.location.empty()) {
        neo.drawPango(layoutSmall, &pt.colMuted, 12, 174, 22,
                      trFmt(_("At: %s"), ringingEv.location.c_str()), kWinWidth - 24, 1);
      }
      neo.drawPango(layoutSmall, &pt.colYellow, 10, 214, 22,
                    _("Vol: Snooze 10m   Pwr: Dismiss"), kWinWidth - 20, 1);

      neo.drawSoftbar(_("Snooze"), _("Event"), _("Dismiss"), &pt.colYellow);
      if (visible) neo.present();
      return;
    }

    // Header
    std::string hdrText = std::string(monthNameFull(viewMonth)) + " " +
                          std::to_string(viewYear);
    if (mode == ViewMode::Day) {
      hdrText = formatYMD(cursorY, cursorM, cursorD);
    } else if (mode == ViewMode::Agenda) {
      hdrText = _("Agenda (30 days)");
    } else if (mode == ViewMode::Detail) {
      hdrText = _("Event Details");
    } else if (mode == ViewMode::Edit) {
      hdrText = editIsNew ? _("New Event") : _("Edit Event");
    } else if (mode == ViewMode::PickTone) {
      hdrText = _("Reminder Tone");
    } else if (mode == ViewMode::PickVcalFile) {
      hdrText = _("Import .ics / .vcs");
    } else if (mode == ViewMode::PickVcalDir) {
      hdrText = _("Export Folder");
    } else if (mode == ViewMode::Options) {
      hdrText = _("Calendar Options");
    }

    XSetForeground(dpy, gc, pt.spec.bgHeader);
    XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 26);
    neo.drawPango(layoutIcon, &pt.colYellow, 8, 3, 20, kIconCal);
    neo.drawPango(layoutMain, &pt.colWhite, 28, 3, 20, hdrText,
                  kWinWidth - 36, 0);

    int bodyTop = 26;
    int bodyBottom = kWinHeight - NEO_SOFTBAR_H;

    if (mode == ViewMode::Month) {
      static const int kMonToWday[7] = {1, 2, 3, 4, 5, 6, 0};
      int colW = kWinWidth / 7;
      for (int c = 0; c < 7; ++c) {
        neo.drawPango(layoutSmall, c >= 5 ? &pt.colYellow : &pt.colMuted,
                      c * colW, bodyTop + 1, 16,
                      neoui_weekday_name(kMonToWday[c], 1), colW, 1);
      }

      int gridTop = bodyTop + 18;
      int cellH = 26;
      int firstCol = dayOfWeek0Mon(viewYear, viewMonth, 1);
      int dim = daysInMonth(viewYear, viewMonth);

      for (int d = 1; d <= dim; ++d) {
        int slot = firstCol + (d - 1);
        int row = slot / 7;
        int col = slot % 7;
        int cx = col * colW + 1;
        int cy = gridTop + row * cellH + 1;
        int cw = colW - 2;
        int ch = cellH - 2;

        bool isToday = (viewYear == todayY && viewMonth == todayM && d == todayD);
        bool isCur = (viewYear == cursorY && viewMonth == cursorM && d == cursorD);
        bool hasEv = false;
        for (const auto& ev : events) {
          if (occursOnDate(ev, viewYear, viewMonth, d)) {
            hasEv = true;
            break;
          }
        }

        if (isCur) {
          XSetForeground(dpy, gc, pt.spec.selBg);
          XFillRectangle(dpy, pix, gc, cx, cy, cw, ch);
          XSetForeground(dpy, gc, pt.spec.accent);
          XDrawRectangle(dpy, pix, gc, cx, cy, cw - 1, ch - 1);
        } else if (isToday) {
          XSetForeground(dpy, gc, pt.spec.accentAlt);
          XDrawRectangle(dpy, pix, gc, cx, cy, cw - 1, ch - 1);
        }

        XftColor* dayCol = isCur ? &pt.colYellow : (isToday ? &pt.colBlue : &pt.colWhite);
        neo.drawPango(layoutSmall, dayCol, cx, cy + 2, 16, std::to_string(d), cw, 1);

        if (hasEv) {
          XSetForeground(dpy, gc, isCur ? pt.spec.accent : pt.spec.success);
          XFillRectangle(dpy, pix, gc, cx + cw / 2 - 4, cy + ch - 5, 8, 3);
        }
      }

      // Bottom cursor day preview pane
      int previewTop = gridTop + 6 * cellH + 4;
      XSetForeground(dpy, gc, pt.spec.divider);
      XDrawLine(dpy, pix, gc, 4, previewTop, kWinWidth - 4, previewTop);
      rebuildDayEvents();
      std::string dHdr = trFmt(P_("%d %s (%zu ev)", "%d %s (%zu ev)",
                                  dayEvents.size()),
                               cursorD, monthNameShort(cursorM), dayEvents.size());
      neo.drawPango(layoutSmall, &pt.colYellow, 8, previewTop + 2, 16, dHdr,
                    kWinWidth - 16, 0);
      if (dayEvents.empty()) {
        neo.drawPango(layoutSmall, &pt.colMuted, 8, previewTop + 18, 16,
                      _("No events  (* / # switch month)"), kWinWidth - 16, 0);
      } else {
        for (int i = 0; i < 2 && i < static_cast<int>(dayEvents.size()); ++i) {
          const auto& ev = events[dayEvents[i].evIdx];
          std::string tStr = ev.allDay ? std::string(_("AllDay"))
                                       : formatHM(ev.startHour, ev.startMin);
          neo.drawPango(layoutSmall, &pt.colLight, 8, previewTop + 18 + i * 16,
                        16, tStr + " " + ev.summary, kWinWidth - 16, 0);
        }
      }
      neo.drawSoftbar(_("Options"), _("Day"), _("Close"));
    } else if (mode == ViewMode::Day) {
      rebuildDayEvents();
      if (dayEvents.empty()) {
        neo.drawPango(layoutMain, &pt.colMuted, 14, 108, 28,
                      _("No events on this date"), kWinWidth - 28, 1);
        neo.drawPango(layoutSmall, &pt.colLight, 14, 144, 24,
                      _("Press Center for New Event"), kWinWidth - 28, 1);
        neo.drawSoftbar(_("Options"), _("New"), _("Month"));
      } else {
        int rowH = 40;
        int visRows = (bodyBottom - bodyTop) / rowH;
        if (daySelected < dayScroll) dayScroll = daySelected;
        if (daySelected >= dayScroll + visRows) dayScroll = daySelected - visRows + 1;
        dayScroll = std::max(0, dayScroll);

        for (int i = 0; i < visRows && (dayScroll + i) < static_cast<int>(dayEvents.size()); ++i) {
          int idx = dayScroll + i;
          const auto& ev = events[dayEvents[idx].evIdx];
          bool isSel = (idx == daySelected);
          int ry = bodyTop + i * rowH;
          if (isSel) {
            XSetForeground(dpy, gc, pt.spec.selBg);
            XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth - 6, rowH);
            XSetForeground(dpy, gc, pt.spec.accent);
            XFillRectangle(dpy, pix, gc, 0, ry, 3, rowH);
          }
          std::string tStr = ev.allDay
                                 ? std::string(_("All Day"))
                                 : (formatHM(ev.startHour, ev.startMin) + "-" +
                                    formatHM(ev.endHour, ev.endMin));
          neo.drawPango(layoutMain, isSel ? &pt.colYellow : &pt.colWhite,
                        10, ry + 2, 18, ev.summary, kWinWidth - 38, 0);
          if (ev.reminderMin >= 0) {
            neo.drawPango(layoutIcon, &pt.colYellow, kWinWidth - 26, ry + 4, 18, kIconBell);
          }
          neo.drawPango(layoutSmall, isSel ? &pt.colLight : &pt.colMuted,
                        10, ry + 21, 16,
                        tStr + (ev.rruleFreq.empty() ? "" : ("  (" + std::string(rruleLabel(ev.rruleFreq)) + ")")),
                        kWinWidth - 20, 0);
          XSetForeground(dpy, gc, pt.spec.divider);
          XDrawLine(dpy, pix, gc, 6, ry + rowH - 1, kWinWidth - 6, ry + rowH - 1);
        }
        neo.drawScrollbar(kWinWidth - 4, bodyTop + 2, bodyBottom - bodyTop - 4,
                          static_cast<int>(dayEvents.size()), visRows, dayScroll);
        neo.drawSoftbar(_("Options"), _("Open"), _("Month"));
      }
    } else if (mode == ViewMode::Agenda) {
      rebuildAgenda();
      if (agendaRows.empty()) {
        neo.drawPango(layoutMain, &pt.colMuted, 14, 110, 28,
                      _("No events next 30 days"), kWinWidth - 28, 1);
        neo.drawSoftbar(_("Options"), _("New"), _("Month"));
      } else {
        int rowH = 38;
        int visRows = (bodyBottom - bodyTop) / rowH;
        if (agendaSelected < agendaScroll) agendaScroll = agendaSelected;
        if (agendaSelected >= agendaScroll + visRows) agendaScroll = agendaSelected - visRows + 1;
        agendaScroll = std::max(0, agendaScroll);

        for (int i = 0; i < visRows && (agendaScroll + i) < static_cast<int>(agendaRows.size()); ++i) {
          int idx = agendaScroll + i;
          const auto& ar = agendaRows[idx];
          const auto& ev = events[ar.evIdx];
          bool isSel = (idx == agendaSelected);
          int ry = bodyTop + i * rowH;
          if (isSel) {
            XSetForeground(dpy, gc, pt.spec.selBg);
            XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth - 6, rowH);
            XSetForeground(dpy, gc, pt.spec.accent);
            XFillRectangle(dpy, pix, gc, 0, ry, 3, rowH);
          }
          std::string head = std::to_string(ar.day) + " " + monthNameShort(ar.month) + " " +
                             (ev.allDay ? std::string(_("AllDay")) : formatHM(ev.startHour, ev.startMin));
          neo.drawPango(layoutSmall, isSel ? &pt.colYellow : &pt.colBlue,
                        10, ry + 2, 16, head, kWinWidth - 20, 0);
          neo.drawPango(layoutMain, isSel ? &pt.colWhite : &pt.colLight,
                        10, ry + 18, 18, ev.summary, kWinWidth - 20, 0);
        }
        neo.drawScrollbar(kWinWidth - 4, bodyTop + 2, bodyBottom - bodyTop - 4,
                          static_cast<int>(agendaRows.size()), visRows, agendaScroll);
        neo.drawSoftbar(_("Options"), _("Open"), _("Month"));
      }
    } else if (mode == ViewMode::Detail) {
      if (detailEvIdx >= 0 && detailEvIdx < static_cast<int>(events.size())) {
        const auto& ev = events[detailEvIdx];
        std::vector<std::pair<std::string, std::string>> lines = {
          {_("Title"), ev.summary},
          {_("Date"), formatYMD(ev.startYear, ev.startMonth, ev.startDay)},
          {_("Time"), ev.allDay ? std::string(_("All Day"))
                                : (formatHM(ev.startHour, ev.startMin) + " - " +
                                   formatHM(ev.endHour, ev.endMin))},
          {_("Repeat"), rruleLabel(ev.rruleFreq)},
          {_("Reminder"), reminderLabel(ev.reminderMin)},
          {_("Ringtone"), alarmToneDisplayName(ev.ringtone)},
        };
        if (!ev.location.empty()) lines.push_back({_("Location"), ev.location});
        if (!ev.description.empty()) lines.push_back({_("Notes"), ev.description});

        int y = bodyTop + 4 - detailScroll * 22;
        XRectangle clipRect{};
        clipRect.x = 0;
        clipRect.y = static_cast<short>(bodyTop);
        clipRect.width = kWinWidth;
        clipRect.height = static_cast<unsigned short>(std::max(1, bodyBottom - bodyTop));
        XSetClipRectangles(dpy, gc, 0, 0, &clipRect, 1, YXBanded);
        XftDrawSetClipRectangles(neo.xftDraw, 0, 0, &clipRect, 1);
        for (const auto& kv : lines) {
          if (y >= bodyBottom - 4) break;
          int valX = 74;
          int valW = std::max(40, kWinWidth - 82);
          pango_layout_set_auto_dir(layoutSmall, TRUE);
          pango_layout_set_width(layoutSmall, valW * PANGO_SCALE);
          pango_layout_set_wrap(layoutSmall, PANGO_WRAP_WORD_CHAR);
          pango_layout_set_ellipsize(layoutSmall, PANGO_ELLIPSIZE_NONE);
          bool valRtl = (neoui_i18n_is_rtl() != 0) ||
                        (neoui_text_is_rtl(kv.second.c_str()) != 0);
          pango_layout_set_alignment(
              layoutSmall, valRtl ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
          pango_layout_set_text(layoutSmall, kv.second.c_str(),
                                static_cast<int>(kv.second.size()));
          int tw = 0, th = 0;
          pango_layout_get_pixel_size(layoutSmall, &tw, &th);
          int blockH = std::max(22, th + 6);
          if (y + blockH > bodyTop) {
            neo.drawPango(layoutSmall, &pt.colYellow, 8, y, 16, kv.first + ":",
                          64, 0);
            pango_layout_set_auto_dir(layoutSmall, TRUE);
            pango_layout_set_width(layoutSmall, valW * PANGO_SCALE);
            pango_layout_set_wrap(layoutSmall, PANGO_WRAP_WORD_CHAR);
            pango_layout_set_ellipsize(layoutSmall, PANGO_ELLIPSIZE_NONE);
            pango_layout_set_alignment(
                layoutSmall, valRtl ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
            pango_layout_set_text(layoutSmall, kv.second.c_str(),
                                  static_cast<int>(kv.second.size()));
            PangoLayoutIter* it = pango_layout_get_iter(layoutSmall);
            if (it) {
              int lw = pango_layout_get_width(layoutSmall);
              PangoAlignment pa = pango_layout_get_alignment(layoutSmall);
              do {
                PangoRectangle llog{};
                pango_layout_iter_get_line_extents(it, nullptr, &llog);
                PangoLayoutLine* pl = pango_layout_iter_get_line_readonly(it);
                int base = pango_layout_iter_get_baseline(it) / PANGO_SCALE;
                int drawY = y + base;
                if (drawY < bodyTop || drawY - 14 >= bodyBottom) continue;
                int lineX = valX;
                if (lw > 0 && pa == PANGO_ALIGN_RIGHT) {
                  lineX = valX + std::max(0, (lw - llog.width) / PANGO_SCALE);
                }
                pango_xft_render_layout_line(neo.xftDraw, &pt.colWhite, pl,
                                             lineX * PANGO_SCALE,
                                             drawY * PANGO_SCALE);
              } while (pango_layout_iter_next_line(it));
              pango_layout_iter_free(it);
            }
          }
          pango_layout_set_width(layoutSmall, -1);
          pango_layout_set_alignment(layoutSmall, PANGO_ALIGN_LEFT);
          y += blockH;
        }
        XSetClipMask(dpy, gc, static_cast<Pixmap>(0));
        XftDrawSetClip(neo.xftDraw, nullptr);
      }
      neo.drawSoftbar(_("Options"), _("Edit"), _("Back"));
    } else if (mode == ViewMode::Edit) {
      int rowH = 26;
      int visRows = (bodyBottom - bodyTop - 18) / rowH;
      if (editField < editScroll) editScroll = editField;
      if (editField >= editScroll + visRows) editScroll = editField - visRows + 1;
      editScroll = std::max(0, editScroll);

      auto withComp = [&](int fieldIdx, const std::string& s) -> std::string {
        if (editField == fieldIdx && textTap.pinyinComposing &&
            !textTap.pinyinBuf.empty()) {
          return s + textTap.pinyinBuf;
        }
        return s;
      };
      std::string titleDisp = withComp(0, editEv.summary);
      std::string locDisp = withComp(8, editEv.location);
      std::string descDisp = withComp(9, editEv.description);

      struct FieldSpec {
        std::string key;
        std::string val;
      };
      std::vector<FieldSpec> fields = {
        {_("Title"), titleDisp.empty() ? std::string(_("(required)")) : titleDisp},
        {_("Date"), editDateBuf.empty()
                        ? formatYMD(editEv.startYear, editEv.startMonth, editEv.startDay)
                        : editDateBuf},
        {_("All Day"), editEv.allDay ? std::string(_("Yes")) : std::string(_("No"))},
        {_("Start"), editEv.allDay ? std::string("--:--") : formatHM(editEv.startHour, editEv.startMin)},
        {_("End"), editEv.allDay ? std::string("--:--") : formatHM(editEv.endHour, editEv.endMin)},
        {_("Repeat"), rruleLabel(editEv.rruleFreq)},
        {_("Reminder"), reminderLabel(editEv.reminderMin)},
        {_("Tone"), alarmToneDisplayName(editEv.ringtone)},
        {_("Location"), locDisp.empty() ? std::string(_("(none)")) : locDisp},
        {_("Notes"), descDisp.empty() ? std::string(_("(none)")) : descDisp},
      };

      for (int i = 0; i < visRows && (editScroll + i) < kEditFieldCount; ++i) {
        int f = editScroll + i;
        int ry = bodyTop + i * rowH;
        bool isSel = (f == editField);
        if (isSel) {
          XSetForeground(dpy, gc, pt.spec.selBg);
          XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth - 4, rowH);
          XSetForeground(dpy, gc, pt.spec.accent);
          XFillRectangle(dpy, pix, gc, 0, ry, 3, rowH);
        }
        neo.drawPango(layoutSmall, isSel ? &pt.colYellow : &pt.colLight,
                      8, ry + 4, 18, fields[f].key, 66, 0);
        if (isSel && (f == 0 || f == 8 || f == 9)) {
          const std::string& rawDst =
              (f == 0) ? editEv.summary : (f == 8 ? editEv.location : editEv.description);
          std::string pComp =
              (textTap.pinyinComposing && !textTap.pinyinBuf.empty())
                  ? textTap.pinyinBuf
                  : "";
          drawEditableSingleLine(dpy, pix, gc, neo.xftDraw, layoutSmall,
                                 &pt.colWhite, &pt.colMuted, 76, ry + 4,
                                 kWinWidth - 84, 18, rawDst, textTap.cursor,
                                 true, pt.spec.accent,
                                 f == 0 ? _("(required)") : _("(none)"), false,
                                 2, pComp);
        } else {
          neo.drawPango(layoutSmall, isSel ? &pt.colWhite : &pt.colMuted,
                        76, ry + 4, 18, fields[f].val, kWinWidth - 84, 2);
        }
      }
      if (editField == 0 || editField == 8 || editField == 9) {
        const std::string& activeDst = (editField == 0)
                                           ? editEv.summary
                                           : (editField == 8 ? editEv.location : editEv.description);
        std::string cand = textTap.candidateBarFor(
            activeDst, _("0-9 text  #:Mode  *:Punct"),
            isExternalKeyboardActive());
        neo.drawPango(layoutSmall,
                      (textTap.tapActive || textTap.pinyinComposing)
                          ? &pt.colYellow
                          : &pt.colMuted,
                      8, bodyBottom - 17, 15, cand, kWinWidth - 16, 0);
      }
      neo.drawSoftbar(_("Save"), (editField == 7 ? _("Pick") : _("Adjust")), _("Cancel"));
    } else if (mode == ViewMode::PickTone) {
      int rowH = 34;
      int visRows = (bodyBottom - bodyTop) / rowH;
      if (toneSelected < toneScroll) toneScroll = toneSelected;
      if (toneSelected >= toneScroll + visRows) toneScroll = toneSelected - visRows + 1;
      toneScroll = std::max(0, toneScroll);

      for (int i = 0; i < visRows && (toneScroll + i) < static_cast<int>(tones.size()); ++i) {
        int idx = toneScroll + i;
        const auto& t = tones[idx];
        int ry = bodyTop + i * rowH;
        bool isSel = (idx == toneSelected);
        if (isSel) {
          XSetForeground(dpy, gc, pt.spec.selBg);
          XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth - 6, rowH);
          XSetForeground(dpy, gc, pt.spec.accent);
          XFillRectangle(dpy, pix, gc, 0, ry, 3, rowH);
        }
        neo.drawPango(layoutMain, isSel ? &pt.colYellow : &pt.colWhite,
                      10, ry + 2, 18, t.name, kWinWidth - 36, 0);
        neo.drawPango(layoutSmall, &pt.colMuted, 10, ry + 18, 14, t.category);
        if (t.path == editEv.ringtone) {
          neo.drawPango(layoutIcon, &pt.colGreen, kWinWidth - 26, ry + 7, 18, kIconCheck);
        }
      }
      neo.drawScrollbar(kWinWidth - 4, bodyTop + 2, bodyBottom - bodyTop - 4,
                        static_cast<int>(tones.size()), visRows, toneScroll);
      neo.drawSoftbar(audio.isPlaying() ? _("Stop") : _("Preview"), _("Select"), _("Back"));
    } else if (mode == ViewMode::PickVcalFile || mode == ViewMode::PickVcalDir) {
      neo.drawPango(layoutSmall, &pt.colMuted, 8, bodyTop + 2, 16,
                    pickerDir, kWinWidth - 16, 0);
      int pTop = bodyTop + 20;
      int rowH = 28;
      int visRows = (bodyBottom - pTop) / rowH;
      if (pickerSelected < pickerScroll) pickerScroll = pickerSelected;
      if (pickerSelected >= pickerScroll + visRows) pickerScroll = pickerSelected - visRows + 1;
      pickerScroll = std::max(0, pickerScroll);

      for (int i = 0; i < visRows && (pickerScroll + i) < static_cast<int>(pickerEntries.size()); ++i) {
        int idx = pickerScroll + i;
        const auto& ent = pickerEntries[idx];
        int ry = pTop + i * rowH;
        bool isSel = (idx == pickerSelected);
        if (isSel) {
          XSetForeground(dpy, gc, pt.spec.selBg);
          XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth - 6, rowH);
        }
        const char* ic = ent.isSelectCurrent ? kIconCheck
                                             : (ent.isDir ? kIconFolder : kIconFileText);
        neo.drawPango(layoutIcon, ent.isDir ? &pt.colYellow : &pt.colGreen,
                      8, ry + 5, 18, ic);
        neo.drawPango(layoutSmall, isSel ? &pt.colYellow : &pt.colWhite,
                      28, ry + 5, 18, ent.name, kWinWidth - 38, 0);
      }
      neo.drawScrollbar(kWinWidth - 4, pTop + 2, bodyBottom - pTop - 4,
                        static_cast<int>(pickerEntries.size()), visRows, pickerScroll);
      neo.drawSoftbar(mode == ViewMode::PickVcalDir ? _("Save") : _("Open"), _("Select"), _("Back"));
    } else if (mode == ViewMode::Options) {
      auto opts = buildCalendarOptions();
      int nOpts = static_cast<int>(opts.size());
      optSelected = std::clamp(optSelected, 0, nOpts - 1);
      int rowH = 30;
      for (int i = 0; i < nOpts && (bodyTop + (i + 1) * rowH <= bodyBottom); ++i) {
        int ry = bodyTop + i * rowH;
        bool isSel = (i == optSelected);
        if (isSel) {
          XSetForeground(dpy, gc, pt.spec.selBg);
          XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, rowH);
          XSetForeground(dpy, gc, pt.spec.accent);
          XFillRectangle(dpy, pix, gc, 0, ry, 3, rowH);
        }
        neo.drawPango(layoutMain, isSel ? &pt.colYellow : &pt.colWhite,
                      12, ry + 5, 18, opts[i].second, kWinWidth - 24, 0);
      }
      neo.drawSoftbar("", _("Select"), _("Back"));
    }

    if (!toastMsg.empty() && nowMs() < toastUntilMs) {
      neo.drawToast(toastMsg);
    }
    if (visible) neo.present();
  };

  auto hideWindow = [&](bool drainSoftkeys) {
    audio.stop(true);
    if (!visible) return;
    int xfd = ConnectionNumber(dpy);
    if (drainSoftkeys) {
      int64_t dl = nowMs() + 180;
      while (nowMs() < dl && querySoftkeysDown(dpy) != 0) {
        while (XPending(dpy)) {
          XEvent ev;
          XNextEvent(dpy, &ev);
        }
        struct pollfd pfd {};
        pfd.fd = xfd;
        pfd.events = POLLIN;
        ::poll(&pfd, 1, 10);
      }
      writeSoftkeySuppress(nowMs() + 300);
    }
    XUngrabKeyboard(dpy, CurrentTime);
    XUnmapWindow(dpy, win);
    XFlush(dpy);
    ::unlink(activePidPath.c_str());
    visible = false;
    mode = ViewMode::Month;
  };

  auto showMainWindow = [&](const std::string& openArg) {
    refreshToday();
    if (!openArg.empty() && isVcalExt(openArg)) {
      importVcalFromPath(openArg);
    }
    if (!isRinging) {
      mode = ViewMode::Month;
    } else {
      mode = ViewMode::Reminder;
    }
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    closeOtherPlugins("calendar");
    pt.checkAndReload(dpy, neo.screen, neo.visual, neo.cmap,
                      layoutMain, layoutSmall, layoutIcon, layoutNum, win);
    openStartMs = nowMs();
    startupIgnoreUntilMs = openStartMs + 90;
    initialSoftkeysReleased = (querySoftkeysDown(dpy) == 0);
    visible = true;
    XMapRaised(dpy, win);
    grabPluginKeyboard(dpy, win);
    render();
  };

  auto stopReminderRing = [&](bool snooze) {
    if (!isRinging) return;
    isRinging = false;
    audio.stop(true);
    ::unlink(kCalendarAlarmPidFile);
    runAsyncCmd("bananarchy-cover-event.sh alarm-clear >/dev/null 2>&1");

    if (snooze) {
      SnoozedReminder sn;
      sn.fireEpoch = ::time(nullptr) + kSnoozeMinutesDefault * 60;
      sn.snapshot = ringingEv;
      snoozes.push_back(sn);
    }
    armNextReminderTimer();

    bool locked = ringOpenedLocked || isPhonePasscodeLocked();
    ringOpenedLocked = false;
    bool returnVis = ringWasVisible;
    ringWasVisible = false;
    if (locked) {
      hideWindow(false);
      sendPluginCommand("locker", "RAISE");
    } else if (returnVis) {
      mode = ViewMode::Month;
      render();
    } else {
      hideWindow(true);
      if (!hasAnyUpcomingReminder() && snoozes.empty()) {
        gRunning = 0;
      }
    }
  };

  auto triggerReminder = [&](const CalEvent& ev) {
    ringingEv = ev;
    isRinging = true;
    ringOpenedLocked = isPhonePasscodeLocked();
    ringWasVisible = visible && !ringOpenedLocked;
    ringStartMs = nowMs();
    lastVibeMs = 0;

    writeIntFile(kCalendarAlarmPidFile, static_cast<int>(::getpid()));

    bool callActive = isCallActiveOrRingingFast();
    if (!callActive) {
      audio.start(ev.ringtone, true);
    }
    AlarmAudioPlayer::pulseVibrate(callActive ? 250 : 380);
    lastVibeMs = nowMs();

    std::string tmStr = ev.allDay ? "AllDay" : formatHM(ev.startHour, ev.startMin);
    std::string lblStr = ev.summary.empty() ? "Calendar Reminder" : ev.summary;
    if (isFlipLidClosed()) {
      runAsyncCmd("bananarchy-cover-event.sh alarm calendar " +
                  shellQuote(tmStr) + " " + shellQuote(lblStr) +
                  " >/dev/null 2>&1");
    } else {
      runAsyncCmd("/usr/bin/bananarchy-lid-gate.sh wake >/dev/null 2>&1 || "
                  "timeout 1 xset dpms force on >/dev/null 2>&1");
      mode = ViewMode::Reminder;
      writeIntFile(activePidPath, static_cast<int>(::getpid()));
      closeOtherPlugins("calendar");
      pt.checkAndReload(dpy, neo.screen, neo.visual, neo.cmap,
                        layoutMain, layoutSmall, layoutIcon, layoutNum, win);
      openStartMs = nowMs();
      startupIgnoreUntilMs = openStartMs + 120;
      initialSoftkeysReleased = (querySoftkeysDown(dpy) == 0);
      visible = true;
      XMapRaised(dpy, win);
      grabPluginKeyboard(dpy, win);
      render();
    }
  };

  auto checkDueReminders = [&]() {
    if (isRinging) return;
    time_t now = ::time(nullptr);

    for (size_t i = 0; i < snoozes.size(); ++i) {
      if (snoozes[i].fireEpoch <= now) {
        CalEvent ev = snoozes[i].snapshot;
        snoozes.erase(snoozes.begin() + static_cast<long>(i));
        triggerReminder(ev);
        armNextReminderTimer();
        return;
      }
    }

    for (const auto& ev : events) {
      ReminderTrigger trig = computeNextReminder(ev, now - 120);
      if (trig.fireEpoch > 0 && trig.fireEpoch <= now) {
        std::string k = ev.uid + ":" + std::to_string(trig.fireEpoch);
        if (firedKeys.find(k) == firedKeys.end()) {
          firedKeys.insert(k);
          if (firedKeys.size() > 128) firedKeys.clear();
          triggerReminder(ev);
          break;
        }
      }
    }
    armNextReminderTimer();
  };

  auto beginEditEvent = [&](bool isNew, int evIdx) {
    editIsNew = isNew;
    editEvIdx = evIdx;
    editField = 0;
    editScroll = 0;
    editDateBuf.clear();
    if (isNew || evIdx < 0 || evIdx >= static_cast<int>(events.size())) {
      editEv = CalEvent{};
      editEv.uid = "bananarchy-" + std::to_string(::time(nullptr)) + "-" +
                   std::to_string(events.size() + 1);
      editEv.startYear = cursorY;
      editEv.startMonth = cursorM;
      editEv.startDay = cursorD;
      editEv.endYear = cursorY;
      editEv.endMonth = cursorM;
      editEv.endDay = cursorD;
      editEv.startHour = 9;
      editEv.startMin = 0;
      editEv.endHour = 10;
      editEv.endMin = 0;
      editEv.reminderMin = 15;
    } else {
      editEv = events[evIdx];
    }
    textTap.reset(editEv.summary, 0);
    mode = ViewMode::Edit;
    render();
  };

  auto saveEditEvent = [&]() {
    commitActiveTextTap();
    editEv.summary = bananarchy::trimStr(editEv.summary);
    if (editEv.summary.empty()) {
      setToast(_("Enter event title"));
      editField = 0;
      render();
      return;
    }
    editEv.endYear = editEv.startYear;
    editEv.endMonth = editEv.startMonth;
    editEv.endDay = editEv.startDay;
    if (!editEv.allDay &&
        (editEv.endHour * 60 + editEv.endMin) <= (editEv.startHour * 60 + editEv.startMin)) {
      int tot = editEv.startHour * 60 + editEv.startMin + 60;
      if (tot >= 1440) tot = 23 * 60 + 59;
      editEv.endHour = tot / 60;
      editEv.endMin = tot % 60;
    }
    if (editIsNew) {
      events.push_back(editEv);
    } else if (editEvIdx >= 0 && editEvIdx < static_cast<int>(events.size())) {
      events[editEvIdx] = editEv;
    }
    if (!writeIcsFileAtomic(calFile, events)) {
      setToast(_("Failed saving calendar"));
      render();
      return;
    }
    armNextReminderTimer();
    cursorY = editEv.startYear;
    cursorM = editEv.startMonth;
    cursorD = editEv.startDay;
    viewYear = cursorY;
    viewMonth = cursorM;
    rebuildDayEvents();
    rebuildAgenda();
    mode = ViewMode::Day;
    setToast(_("Event saved"));
    render();
  };

  armNextReminderTimer();
  if (!isPreload) {
    showMainWindow(initArg);
  }

  int xfd = ConnectionNumber(dpy);
  while (gRunning) {
    struct pollfd pfds[3];
    int nfds = 0;
    pfds[nfds++] = {xfd, POLLIN, 0};
    int fifoIdx = -1, timerIdx = -1;
    if (fifoFd >= 0) {
      fifoIdx = nfds;
      pfds[nfds++] = {fifoFd, POLLIN, 0};
    }
    if (timerFd >= 0) {
      timerIdx = nfds;
      pfds[nfds++] = {timerFd, POLLIN, 0};
    }

    int timeoutMs = -1;
    if (isRinging) timeoutMs = 500;
    else if (mode == ViewMode::PickTone && audio.isPlaying()) timeoutMs = 250;
    else if (visible && !toastMsg.empty() && nowMs() < toastUntilMs) timeoutMs = 250;
    if (visible && mode == ViewMode::Edit &&
        (editField == 0 || editField == 8 || editField == 9) && textTap.tapActive) {
      int tapRem = std::max(1, static_cast<int>((textTap.lastTapMs + 851) - nowMs()));
      timeoutMs = (timeoutMs < 0) ? tapRem : std::min(timeoutMs, tapRem);
    }

    int pr = ::poll(pfds, nfds, timeoutMs);
    if (pr < 0 && errno == EINTR) continue;

    if (isRinging) {
      int64_t now = nowMs();
      if (now - ringStartMs >= kMaxReminderRingSec * 1000LL) {
        stopReminderRing(false);
        continue;
      }
      if (now - lastVibeMs >= 2000) {
        AlarmAudioPlayer::pulseVibrate(350);
        lastVibeMs = now;
      }
      if (!isCallActiveOrRingingFast() && ringingEv.ringtone != "NONE" &&
          !audio.isPlaying()) {
        audio.start(ringingEv.ringtone, true);
      }
    }

    if (timerIdx >= 0 && (pfds[timerIdx].revents & (POLLIN | POLLERR))) {
      uint64_t exp = 0;
      ssize_t rn = ::read(timerFd, &exp, sizeof(exp));
      if (rn < 0 && errno == ECANCELED) {
        ::tzset();
        armNextReminderTimer();
      } else {
        checkDueReminders();
      }
    }

    if (fifoIdx >= 0 && (pfds[fifoIdx].revents & POLLIN)) {
      for (const auto& cmd : readFifoLines(fifoFd)) {
        if (cmd == "CLOSE") {
          if (isRinging) stopReminderRing(false);
          else {
            hideWindow(true);
            if (!hasAnyUpcomingReminder() && snoozes.empty()) gRunning = 0;
          }
        } else if (cmd == "SNOOZE") {
          stopReminderRing(true);
        } else if (cmd == "DISMISS" || cmd == "STOP") {
          stopReminderRing(false);
        } else if (cmd == "RAISE") {
          if (isRinging) {
            runAsyncCmd("/usr/bin/bananarchy-lid-gate.sh wake >/dev/null 2>&1 || "
                        "timeout 1 xset dpms force on >/dev/null 2>&1");
            showMainWindow("");
          } else if (visible) {
            XMapRaised(dpy, win);
            grabPluginKeyboard(dpy, win);
            render();
          }
        } else if (cmd == "REFRESH_TIME") {
          ::tzset();
          armNextReminderTimer();
          if (visible) render();
        } else if (cmd == "RELOAD_THEME") {
          pt.load(dpy, neo.screen, neo.visual, neo.cmap,
                  layoutMain, layoutSmall, layoutIcon, layoutNum, win);
          if (visible) render();
        } else if (handlePluginCommonFifoCmd(cmd, &pt)) {
          if (visible) render();
        } else if (cmd == "OPEN" || cmd.rfind("OPEN ", 0) == 0) {
          events = parseVcalFile(calFile);
          armNextReminderTimer();
          std::string oa = (cmd.size() > 5) ? bananarchy::trimStr(cmd.substr(5)) : "";
          showMainWindow(oa);
        }
      }
    }

    while (XPending(dpy)) {
      XEvent ev;
      XNextEvent(dpy, &ev);
      if (neo.xic && (isExternalKeyboardActive() || ev.type != KeyPress) &&
          ev.type != KeyRelease && XFilterEvent(&ev, static_cast<Window>(0))) {
        continue;
      }
      if (neo.xic && ev.type == KeyPress &&
          (isExternalKeyboardActive() || ev.xkey.keycode == 0)) {
        if (XFilterEvent(&ev, static_cast<Window>(0))) continue;
      }
      if (ev.type == Expose && visible) {
        neo.present();
        continue;
      }
      if (!visible) continue;
      if (ev.type == KeyRelease) {
        if (!initialSoftkeysReleased && querySoftkeysDown(dpy) == 0) {
          initialSoftkeysReleased = true;
        }
        continue;
      }
      if (ev.type != KeyPress) continue;

      KeySym sym = XLookupKeysym(&ev.xkey, (ev.xkey.state & ShiftMask) ? 1 : 0);
      unsigned int kc = ev.xkey.keycode;
      bool leftSk = isLeftSoftkey(sym, kc);
      bool rightSk = isRightSoftkey(sym, kc);

      if ((leftSk || rightSk) &&
          (!initialSoftkeysReleased || nowMs() < startupIgnoreUntilMs)) {
        continue;
      }

      if (mode == ViewMode::Reminder) {
        if (leftSk || sym == XF86XK_AudioRaiseVolume ||
            sym == XF86XK_AudioLowerVolume || sym == XK_s || sym == XK_S) {
          stopReminderRing(true);
        } else if (rightSk || sym == XF86XK_PowerOff ||
                   sym == XK_Return || sym == XK_KP_Enter ||
                   sym == XK_Escape || sym == XK_BackSpace ||
                   sym == XK_Delete) {
          stopReminderRing(false);
        }
        continue;
      }

      if (mode == ViewMode::Month) {
        if (rightSk || sym == XK_Escape || sym == XK_BackSpace) {
          hideWindow(true);
          if (!hasAnyUpcomingReminder() && snoozes.empty()) gRunning = 0;
        } else if (leftSk) {
          optionsOriginMode = ViewMode::Month;
          optSelected = 0;
          mode = ViewMode::Options;
          render();
        } else if (sym == XK_Left || sym == XK_KP_Left) {
          addDaysToYMD(cursorY, cursorM, cursorD, -1);
          viewYear = cursorY;
          viewMonth = cursorM;
          render();
        } else if (sym == XK_Right || sym == XK_KP_Right) {
          addDaysToYMD(cursorY, cursorM, cursorD, 1);
          viewYear = cursorY;
          viewMonth = cursorM;
          render();
        } else if (sym == XK_Up || sym == XK_KP_Up) {
          addDaysToYMD(cursorY, cursorM, cursorD, -7);
          viewYear = cursorY;
          viewMonth = cursorM;
          render();
        } else if (sym == XK_Down || sym == XK_KP_Down) {
          addDaysToYMD(cursorY, cursorM, cursorD, 7);
          viewYear = cursorY;
          viewMonth = cursorM;
          render();
        } else if (isStarKey(sym, kc)) {
          if (--viewMonth < 1) { viewMonth = 12; --viewYear; }
          cursorY = viewYear;
          cursorM = viewMonth;
          cursorD = std::min(cursorD, daysInMonth(viewYear, viewMonth));
          render();
        } else if (isPoundKey(sym, kc)) {
          if (++viewMonth > 12) { viewMonth = 1; ++viewYear; }
          cursorY = viewYear;
          cursorM = viewMonth;
          cursorD = std::min(cursorD, daysInMonth(viewYear, viewMonth));
          render();
        } else if (mapDialKey(sym, kc, ev.xkey.state) == '0') {
          refreshToday();
          viewYear = cursorY = todayY;
          viewMonth = cursorM = todayM;
          cursorD = todayD;
          setToast(_("Today"));
          render();
        } else if (sym == XK_Return || sym == XK_KP_Enter || sym == XK_space) {
          daySelected = 0;
          dayScroll = 0;
          mode = ViewMode::Day;
          render();
        }
      } else if (mode == ViewMode::Day) {
        if (rightSk || sym == XK_Escape || sym == XK_BackSpace) {
          mode = ViewMode::Month;
          render();
        } else if (leftSk) {
          optionsOriginMode = ViewMode::Day;
          optSelected = 0;
          mode = ViewMode::Options;
          render();
        } else if (dayEvents.empty()) {
          if (sym == XK_Return || sym == XK_KP_Enter || sym == XK_space) {
            beginEditEvent(true, -1);
          }
        } else if (sym == XK_Up || sym == XK_KP_Up) {
          daySelected = (daySelected - 1 + static_cast<int>(dayEvents.size())) %
                        static_cast<int>(dayEvents.size());
          render();
        } else if (sym == XK_Down || sym == XK_KP_Down) {
          daySelected = (daySelected + 1) % static_cast<int>(dayEvents.size());
          render();
        } else if (sym == XK_Return || sym == XK_KP_Enter || sym == XK_space) {
          detailEvIdx = dayEvents[daySelected].evIdx;
          detailReturnMode = ViewMode::Day;
          detailScroll = 0;
          mode = ViewMode::Detail;
          render();
        }
      } else if (mode == ViewMode::Agenda) {
        if (rightSk || sym == XK_Escape || sym == XK_BackSpace) {
          mode = ViewMode::Month;
          render();
        } else if (leftSk) {
          optionsOriginMode = ViewMode::Agenda;
          optSelected = 0;
          mode = ViewMode::Options;
          render();
        } else if (agendaRows.empty()) {
          if (sym == XK_Return || sym == XK_KP_Enter) beginEditEvent(true, -1);
        } else if (sym == XK_Up || sym == XK_KP_Up) {
          agendaSelected = (agendaSelected - 1 + static_cast<int>(agendaRows.size())) %
                           static_cast<int>(agendaRows.size());
          render();
        } else if (sym == XK_Down || sym == XK_KP_Down) {
          agendaSelected = (agendaSelected + 1) % static_cast<int>(agendaRows.size());
          render();
        } else if (sym == XK_Return || sym == XK_KP_Enter || sym == XK_space) {
          detailEvIdx = agendaRows[agendaSelected].evIdx;
          detailReturnMode = ViewMode::Agenda;
          detailScroll = 0;
          mode = ViewMode::Detail;
          render();
        }
      } else if (mode == ViewMode::Detail) {
        if (rightSk || sym == XK_Escape || sym == XK_BackSpace) {
          mode = detailReturnMode;
          render();
        } else if (leftSk) {
          optionsOriginMode = ViewMode::Detail;
          optSelected = 0;
          mode = ViewMode::Options;
          render();
        } else if (sym == XK_Up || sym == XK_KP_Up) {
          detailScroll = std::max(0, detailScroll - 1);
          render();
        } else if (sym == XK_Down || sym == XK_KP_Down) {
          detailScroll = std::min(5, detailScroll + 1);
          render();
        } else if (sym == XK_Return || sym == XK_KP_Enter) {
          beginEditEvent(false, detailEvIdx);
        }
      } else if (mode == ViewMode::Options) {
        auto opts = buildCalendarOptions();
        int nOpts = static_cast<int>(opts.size());
        if (rightSk || sym == XK_Escape || sym == XK_BackSpace) {
          mode = optionsOriginMode;
          render();
        } else if (sym == XK_Up || sym == XK_KP_Up) {
          optSelected = (optSelected - 1 + nOpts) % nOpts;
          render();
        } else if (sym == XK_Down || sym == XK_KP_Down) {
          optSelected = (optSelected + 1) % nOpts;
          render();
        } else if (sym == XK_Return || sym == XK_KP_Enter || leftSk) {
          CalOptId choice = opts[std::clamp(optSelected, 0, nOpts - 1)].first;
          if (choice == CalOptId::NewEvent) {
            beginEditEvent(true, -1);
          } else if (choice == CalOptId::EditEvent) {
            beginEditEvent(false, detailEvIdx);
          } else if (choice == CalOptId::EditSelected) {
            beginEditEvent(false, dayEvents[daySelected].evIdx);
          } else if (choice == CalOptId::DeleteEvent || choice == CalOptId::DeleteSelected) {
            int rmIdx = (choice == CalOptId::DeleteEvent) ? detailEvIdx
                                                           : dayEvents[daySelected].evIdx;
            if (rmIdx >= 0 && rmIdx < static_cast<int>(events.size())) {
              events.erase(events.begin() + rmIdx);
              writeIcsFileAtomic(calFile, events);
              armNextReminderTimer();
              rebuildDayEvents();
              rebuildAgenda();
              setToast(_("Event deleted"));
            }
            mode = (optionsOriginMode == ViewMode::Detail) ? detailReturnMode : optionsOriginMode;
            render();
          } else if (choice == CalOptId::Agenda) {
            agendaSelected = 0;
            agendaScroll = 0;
            mode = ViewMode::Agenda;
            render();
          } else if (choice == CalOptId::GoToToday) {
            refreshToday();
            viewYear = cursorY = todayY;
            viewMonth = cursorM = todayM;
            cursorD = todayD;
            mode = ViewMode::Month;
            render();
          } else if (choice == CalOptId::ImportVcal) {
            pickerReturnMode = optionsOriginMode;
            loadVcalPickerDir(getHomeDir(), false);
            mode = ViewMode::PickVcalFile;
            render();
          } else if (choice == CalOptId::ExportSingle || choice == CalOptId::ExportAll) {
            pickerExportSingle = (choice == CalOptId::ExportSingle);
            pickerReturnMode = optionsOriginMode;
            loadVcalPickerDir(getHomeDir(), true);
            mode = ViewMode::PickVcalDir;
            render();
          } else if (choice == CalOptId::Back) {
            mode = optionsOriginMode;
            render();
          } else {
            hideWindow(true);
            if (!hasAnyUpcomingReminder() && snoozes.empty()) gRunning = 0;
          }
        }
      } else if (mode == ViewMode::Edit) {
        if (rightSk || sym == XK_Escape) {
          commitActiveTextTap();
          mode = ViewMode::Day;
          render();
        } else if (leftSk) {
          saveEditEvent();
        } else if (sym == XK_Up || sym == XK_KP_Up) {
          commitActiveTextTap();
          editField = (editField - 1 + kEditFieldCount) % kEditFieldCount;
          if (editField == 0) textTap.syncCursor(editEv.summary, true);
          else if (editField == 8) textTap.syncCursor(editEv.location, true);
          else if (editField == 9) textTap.syncCursor(editEv.description, true);
          editDateBuf.clear();
          render();
        } else if (sym == XK_Down || sym == XK_KP_Down) {
          commitActiveTextTap();
          editField = (editField + 1) % kEditFieldCount;
          if (editField == 0) textTap.syncCursor(editEv.summary, true);
          else if (editField == 8) textTap.syncCursor(editEv.location, true);
          else if (editField == 9) textTap.syncCursor(editEv.description, true);
          editDateBuf.clear();
          render();
        } else if (editField == 0 || editField == 8 || editField == 9) {
          std::string& dst = (editField == 0)
                                 ? editEv.summary
                                 : (editField == 8 ? editEv.location : editEv.description);
          size_t maxL = (editField == 9) ? 160 : 64;
          char dc = mapDialKey(sym, kc, ev.xkey.state);
          if (sym == XK_Return || sym == XK_KP_Enter) {
            if (textTap.handleNavWhilePinyinInto(dst, false, false, true)) {
              render();
            }
          } else if (sym == XK_Left || sym == XK_KP_Left) {
            if (!textTap.handleNavWhilePinyinInto(dst, true, false, false)) {
              textTap.moveLeftInto(dst);
            }
            render();
          } else if (sym == XK_Right || sym == XK_KP_Right) {
            if (!textTap.handleNavWhilePinyinInto(dst, false, true, false)) {
              textTap.moveRightInto(dst);
            }
            render();
          } else if (sym == XK_Home || sym == XK_KP_Home) {
            textTap.moveHomeInto(dst);
            render();
          } else if (sym == XK_End || sym == XK_KP_End) {
            textTap.moveEndInto(dst);
            render();
          } else if (((ev.xkey.state & ControlMask) && sym == XK_space) ||
                     sym == XK_F8) {
            if (neoui_kbd_layout_count() > 1) {
              textTap.cycleLayoutInto(dst);
              render();
            }
          } else if (!isExternalKeyboardActive() && isPoundKey(sym, kc)) {
            textTap.cycleModeInto(dst);
            render();
          } else if (!isExternalKeyboardActive() && isStarKey(sym, kc)) {
            textTap.feedKeypadDigitInto(dst, 10, maxL);
            render();
          } else if (!isExternalKeyboardActive() && dc >= '0' && dc <= '9') {
            textTap.feedKeypadDigitInto(dst, dc - '0', maxL);
            render();
          } else if (sym == XK_Delete || sym == XK_KP_Delete) {
            if (textTap.deleteForwardInto(dst)) {
              render();
            }
          } else if (sym == XK_BackSpace) {
            if (textTap.backspaceInto(dst)) {
              render();
            }
          } else if (!(ev.xkey.state & (ControlMask | Mod1Mask)) &&
                     !IsCursorKey(sym) && !IsFunctionKey(sym) &&
                     sym != XK_Return && sym != XK_KP_Enter &&
                     sym != XK_BackSpace && sym != XK_Delete &&
                     sym != XK_Escape && sym != XK_Tab &&
                     textTap.feedXKeyEventInto(dst, &ev.xkey, neo.xic, &sym, maxL)) {
            render();
          }
        } else if (editField == 1) {
          if (sym == XK_Left || sym == XK_KP_Left) {
            addDaysToYMD(editEv.startYear, editEv.startMonth, editEv.startDay, -1);
            render();
          } else if (sym == XK_Right || sym == XK_KP_Right ||
                     sym == XK_Return || sym == XK_KP_Enter) {
            addDaysToYMD(editEv.startYear, editEv.startMonth, editEv.startDay, 1);
            render();
          } else if (isStarKey(sym, kc)) {
            addDaysToYMD(editEv.startYear, editEv.startMonth, editEv.startDay, -7);
            render();
          } else if (isPoundKey(sym, kc)) {
            addDaysToYMD(editEv.startYear, editEv.startMonth, editEv.startDay, 7);
            render();
          }
        } else if (editField == 2) {
          if (sym == XK_Left || sym == XK_Right ||
              sym == XK_KP_Left || sym == XK_KP_Right ||
              sym == XK_Return || sym == XK_KP_Enter || sym == XK_space) {
            editEv.allDay = !editEv.allDay;
            render();
          }
        } else if ((editField == 3 || editField == 4) && !editEv.allDay) {
          int& h = (editField == 3) ? editEv.startHour : editEv.endHour;
          int& m = (editField == 3) ? editEv.startMin : editEv.endMin;
          if (sym == XK_Left || sym == XK_KP_Left || isStarKey(sym, kc)) {
            int step = isStarKey(sym, kc) ? 60 : 15;
            int tot = (h * 60 + m + 1440 - step) % 1440;
            h = tot / 60;
            m = tot % 60;
            render();
          } else if (sym == XK_Right || sym == XK_KP_Right ||
                     sym == XK_Return || sym == XK_KP_Enter || isPoundKey(sym, kc)) {
            int step = isPoundKey(sym, kc) ? 60 : 15;
            int tot = (h * 60 + m + step) % 1440;
            h = tot / 60;
            m = tot % 60;
            render();
          }
        } else if (editField == 5) {
          if (sym == XK_Left || sym == XK_Right ||
              sym == XK_KP_Left || sym == XK_KP_Right ||
              sym == XK_Return || sym == XK_KP_Enter) {
            static const char* const kR[] = {"", "DAILY", "WEEKLY", "MONTHLY", "YEARLY"};
            int cur = 0;
            for (int ri = 0; ri < 5; ++ri) {
              if (editEv.rruleFreq == kR[ri]) cur = ri;
            }
            int dir = (sym == XK_Left || sym == XK_KP_Left) ? 4 : 1;
            editEv.rruleFreq = kR[(cur + dir) % 5];
            render();
          }
        } else if (editField == 6) {
          if (sym == XK_Left || sym == XK_Right ||
              sym == XK_KP_Left || sym == XK_KP_Right ||
              sym == XK_Return || sym == XK_KP_Enter) {
            static const int kRem[] = {-1, 0, 5, 10, 15, 30, 60, 1440};
            int cur = 0;
            for (int ri = 0; ri < 8; ++ri) {
              if (editEv.reminderMin == kRem[ri]) cur = ri;
            }
            int dir = (sym == XK_Left || sym == XK_KP_Left) ? 7 : 1;
            editEv.reminderMin = kRem[(cur + dir) % 8];
            render();
          }
        } else if (editField == 7) {
          if (sym == XK_Return || sym == XK_KP_Enter ||
              sym == XK_Right || sym == XK_KP_Right ||
              sym == XK_Left || sym == XK_KP_Left) {
            tones = discoverAlarmTones();
            toneSelected = 0;
            for (size_t ti = 0; ti < tones.size(); ++ti) {
              if (tones[ti].path == editEv.ringtone) {
                toneSelected = static_cast<int>(ti);
                break;
              }
            }
            toneScroll = 0;
            mode = ViewMode::PickTone;
            render();
          }
        }
      } else if (mode == ViewMode::PickTone) {
        if (rightSk || sym == XK_Escape || sym == XK_BackSpace) {
          audio.stop(true);
          mode = ViewMode::Edit;
          render();
        } else if (sym == XK_Up || sym == XK_KP_Up) {
          if (!tones.empty()) {
            toneSelected = (toneSelected - 1 + static_cast<int>(tones.size())) %
                           static_cast<int>(tones.size());
          }
          render();
        } else if (sym == XK_Down || sym == XK_KP_Down) {
          if (!tones.empty()) {
            toneSelected = (toneSelected + 1) % static_cast<int>(tones.size());
          }
          render();
        } else if (leftSk) {
          if (!tones.empty()) {
            const auto& t = tones[toneSelected];
            if (audio.isPlaying() && audio.activePath() == t.path) audio.stop(true);
            else audio.start(t.path, false);
          }
          render();
        } else if (sym == XK_Return || sym == XK_KP_Enter || sym == XK_space) {
          audio.stop(true);
          if (!tones.empty()) editEv.ringtone = tones[toneSelected].path;
          mode = ViewMode::Edit;
          render();
        }
      } else if (mode == ViewMode::PickVcalFile || mode == ViewMode::PickVcalDir) {
        bool dirsOnly = (mode == ViewMode::PickVcalDir);
        int total = static_cast<int>(pickerEntries.size());
        if (rightSk || sym == XK_Escape || sym == XK_BackSpace) {
          mode = pickerReturnMode;
          render();
        } else if (sym == XK_Up || sym == XK_KP_Up) {
          if (total > 0) pickerSelected = (pickerSelected - 1 + total) % total;
          render();
        } else if (sym == XK_Down || sym == XK_KP_Down) {
          if (total > 0) pickerSelected = (pickerSelected + 1) % total;
          render();
        } else if (dirsOnly && leftSk) {
          mode = pickerReturnMode;
          exportVcalToDir(pickerDir, pickerExportSingle);
          render();
        } else if (sym == XK_Return || sym == XK_KP_Enter ||
                   sym == XK_Right || sym == XK_KP_Right || leftSk) {
          if (pickerSelected >= 0 && pickerSelected < total) {
            const auto ent = pickerEntries[pickerSelected];
            if (ent.isSelectCurrent) {
              mode = pickerReturnMode;
              exportVcalToDir(pickerDir, pickerExportSingle);
              render();
            } else if (ent.isDir) {
              loadVcalPickerDir(ent.path, dirsOnly);
              render();
            } else if (!dirsOnly) {
              mode = ViewMode::Month;
              importVcalFromPath(ent.path);
              render();
            }
          }
        }
      }
    }

    if (mode == ViewMode::PickTone && audio.isPlaying()) {
      render();
    } else if (visible && mode == ViewMode::Edit &&
               (editField == 0 || editField == 8 || editField == 9)) {
      std::string& dst = (editField == 0)
                             ? editEv.summary
                             : (editField == 8 ? editEv.location : editEv.description);
      if (textTap.checkTimeoutInto(dst, 850)) {
        render();
      }
    } else if (visible && !toastMsg.empty() && nowMs() >= toastUntilMs) {
      toastMsg.clear();
      render();
    }
  }

  audio.stop(true);
  if (visible) {
    XUngrabKeyboard(dpy, CurrentTime);
    XUnmapWindow(dpy, win);
    XFlush(dpy);
  }
  ::unlink(kCalendarAlarmPidFile);
  ::unlink(activePidPath.c_str());
  ::unlink(daemonPidPath.c_str());
  ::unlink(getPluginFifoPath("calendar").c_str());
  if (timerFd >= 0) ::close(timerFd);
  if (fifoFd >= 0) ::close(fifoFd);
  ::close(lockFd);
  return 0;
}

int calendar_plugin_init(const DwmHostApi* host) {
  if (host && host->spawn_plugin) {
    host->spawn_plugin("calendar", "--preload");
  }
  return 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin dwm_plugin_entry = {
  DWM_PLUGIN_API_VERSION,
  "calendar",
  "NeoUI calendar organizer, reminders & vCal plugin",
  calendar_plugin_init,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  runCalendarApp,
};
