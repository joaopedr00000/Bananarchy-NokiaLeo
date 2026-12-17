// SPDX-License-Identifier: GPL-2.0-only
// Bananarchy Scheduled Alarm Clock Plugin (alarm.so / xalarm)

#include "alarm_audio.h"
#include "alarm_data.h"
#include "plugin_i18n.h"
#include "../sxmo-dwm/dwm_plugin.h"

#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <pango/pangoxft.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#ifdef None
#undef None
#endif

namespace {

using namespace bananarchy;
using namespace bananarchy::alarm;

constexpr const char* kAlarmRingingPidFile = "/tmp/xalarm_ringing.pid";
constexpr int kMaxRingDurationSec = 300;
constexpr int kMaxDigitEntryLen = 2;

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
  return trimStr(buf) == "closed";
}

std::string localizedDaysShort(uint8_t mask) {
  mask &= 0x7Fu;
  if (mask == 0) return _("Once");
  if (mask == 0x7Fu) return _("Daily");
  if (mask == 0x3Eu) return _("Weekdays");
  if (mask == 0x41u) return _("Weekends");
  static const int kBits[7] = {1, 2, 3, 4, 5, 6, 0};
  std::string out;
  for (int bit : kBits) {
    if ((mask & (1u << bit)) != 0) {
      if (!out.empty()) out += ",";
      out += neoui_weekday_name(bit, 1);
    }
  }
  return out.empty() ? std::string(_("Once")) : out;
}

enum class ViewMode {
  List = 0,
  Options = 1,
  Edit = 2,
  EditDays = 3,
  PickTone = 4,
  Ringing = 5,
};

struct SnoozeEntry {
  int alarmId = 0;
  time_t fireEpoch = 0;
  AlarmItem snapshot;
};

int runAlarmApp(int argc, char** argv) {
  gRunning = 1;
  std::setlocale(LC_ALL, "");
  XSetLocaleModifiers("");

  bool isPreload = false;
  std::string initCmd;
  for (int i = 1; i < argc; ++i) {
    if (!argv[i]) continue;
    if (std::strcmp(argv[i], "--preload") == 0) {
      isPreload = true;
    } else if (initCmd.empty()) {
      initCmd = argv[i];
    }
  }

  std::string alarmFile = getDefaultAlarmFilePath();
  std::vector<AlarmItem> alarms = loadAlarms(alarmFile);
  auto hasAnyEnabled = [&]() {
    for (const auto& a : alarms) {
      if (a.enabled) return true;
    }
    return false;
  };

  if (isPreload && !hasAnyEnabled()) {
    // No enabled alarms on boot -> exit with 0 MB idle RAM.
    return 0;
  }

  int lockFd = acquirePluginDaemonLock("alarm");
  if (lockFd < 0) {
    if (!isPreload) {
      sendPluginCommand("alarm", initCmd.empty() ? "OPEN" : ("OPEN " + initCmd));
    }
    return 0;
  }

  std::string daemonPidPath = getPluginDaemonPidPath("alarm");
  std::string activePidPath = getRuntimeFile("xalarm.pid");
  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));
  int fifoFd = setupPluginDaemonFifo("alarm");

  struct sigaction sa {};
  sa.sa_handler = handleSignal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);

  int timerFd = ::timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK | TFD_CLOEXEC);

  NeoWindow neo;
  if (!neo.create("xalarm", "XAlarm", "Alarms")) {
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

  ViewMode mode = ViewMode::List;
  int selected = 0;
  int listScroll = 0;
  int optSelected = 0;

  // Edit state
  bool editIsNew = true;
  int editIndex = -1;
  AlarmItem editItem;
  int editField = 0;
  constexpr int kEditFieldCount = 7;
  std::string digitBuf;
  PhoneMultiTap labelTap;
  labelTap.allowSym = true;
  labelTap.titleCaseWords = true;
  labelTap.mode = 0;

  // Days editor state
  int daysCursor = 0;

  // Tone picker state
  std::vector<AlarmToneEntry> tones;
  int toneSelected = 0;
  int toneScroll = 0;

  // Scheduled / snooze / ringing state
  std::vector<SnoozeEntry> snoozes;
  int armedAlarmId = -1;
  bool armedIsSnooze = false;
  time_t armedEpoch = static_cast<time_t>(-1);
  time_t lastCheckMinuteEpoch = 0;

  bool isRinging = false;
  bool ringOpenedLocked = false;
  bool ringWasVisibleBefore = false;
  AlarmItem ringingItem;
  int64_t ringStartMs = 0;
  int64_t lastVibeMs = 0;

  AlarmAudioPlayer audio;

  std::string toastMsg;
  int64_t toastUntilMs = 0;
  auto setToast = [&](const std::string& msg, int ms = 2600) {
    toastMsg = msg;
    toastUntilMs = nowMs() + ms;
  };

  bool visible = false;
  int64_t openStartMs = 0;
  int64_t startupIgnoreUntilMs = 0;
  bool initialSoftkeysReleased = true;

  auto sortAlarms = [&]() {
    std::sort(alarms.begin(), alarms.end(), [](const AlarmItem& a, const AlarmItem& b) {
      if (a.hour != b.hour) return a.hour < b.hour;
      if (a.minute != b.minute) return a.minute < b.minute;
      return a.id < b.id;
    });
  };
  sortAlarms();

  auto armNextTimer = [&]() {
    armedEpoch = static_cast<time_t>(-1);
    armedAlarmId = -1;
    armedIsSnooze = false;
    if (timerFd < 0) return;

    time_t now = ::time(nullptr);
    for (const auto& sn : snoozes) {
      if (sn.fireEpoch > now &&
          (armedEpoch < 0 || sn.fireEpoch < armedEpoch)) {
        armedEpoch = sn.fireEpoch;
        armedAlarmId = sn.alarmId;
        armedIsSnooze = true;
      }
    }
    for (const auto& a : alarms) {
      if (!a.enabled) continue;
      time_t nxt = computeNextAlarmEpoch(a, now);
      if (nxt > now && (armedEpoch < 0 || nxt < armedEpoch)) {
        armedEpoch = nxt;
        armedAlarmId = a.id;
        armedIsSnooze = false;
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

  auto formatArmedSummary = [&]() -> std::string {
    if (armedEpoch <= 0) return _("No alarms active");
    time_t now = ::time(nullptr);
    long diff = static_cast<long>(armedEpoch - now);
    if (diff < 0) diff = 0;
    long mins = (diff + 59) / 60;
    long hrs = mins / 60;
    long remM = mins % 60;
    long days = hrs / 24;
    hrs %= 24;
    if (days > 0) {
      return trFmt(_("Next %ldd %ldh"), days, hrs);
    } else if (hrs > 0) {
      return trFmt(_("Next %ldh %ldm"), hrs, remM);
    }
    return trFmt(_("Next %ldm"), std::max(1L, remM));
  };

  auto render = [&]() {
    if (!visible && !isPreload) {
      // Allow prerendering offscreen when preparing to show.
    }
    neo.clearBg();

    if (mode == ViewMode::Ringing) {
      time_t now = ::time(nullptr);
      struct tm lt {};
      ::localtime_r(&now, &lt);
      std::string clockStr = formatTimeHHMM(lt.tm_hour, lt.tm_min);
      std::string titleStr = ringingItem.label.empty() ? std::string(_("Alarm")) : ringingItem.label;
      if (ringOpenedLocked || isPhonePasscodeLocked()) {
        // Keep personal label generic? Only show Alarm + time cleanly; user knows their alarm.
      }

      XSetForeground(dpy, gc, pt.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 32);
      XSetForeground(dpy, gc, pt.spec.accent);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 3);
      neo.drawPango(layoutIcon, &pt.colYellow, 10, 5, 22, kIconBell);
      neo.drawPango(layoutMain, &pt.colYellow, 32, 5, 22, _("ALARM"),
                    kWinWidth - 42, 0);

      neo.drawPango(layoutNum, &pt.colWhite, 8, 56, 48, clockStr,
                    kWinWidth - 16, 1);

      // Wrap alarm label centered in remaining body area
      neo.drawPango(layoutMain, &pt.colLight, 14, 118, 56, titleStr,
                    kWinWidth - 28, 1);

      std::string tmFmt = formatTimeHHMM(ringingItem.hour, ringingItem.minute);
      std::string subInfo =
          trFmt(_("Scheduled %s  (%dm snooze)"), tmFmt.c_str(), ringingItem.snoozeMin);
      neo.drawPango(layoutSmall, &pt.colMuted, 10, 186, 22, subInfo,
                    kWinWidth - 20, 1);
      neo.drawPango(layoutSmall, &pt.colYellow, 10, 218, 22,
                    _("Vol: Snooze   Pwr: Dismiss"), kWinWidth - 20, 1);

      neo.drawSoftbar(_("Snooze"), _("Alarm"), _("Dismiss"), &pt.colYellow);
      if (visible) neo.present();
      return;
    }

    // Standard header
    const char* hdrTitle = _("Alarms");
    if (mode == ViewMode::Options) hdrTitle = _("Options");
    else if (mode == ViewMode::Edit) hdrTitle = editIsNew ? _("New Alarm") : _("Edit Alarm");
    else if (mode == ViewMode::EditDays) hdrTitle = _("Repeat Days");
    else if (mode == ViewMode::PickTone) hdrTitle = _("Ringtone");

    XSetForeground(dpy, gc, pt.spec.bgHeader);
    XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 28);
    neo.drawPango(layoutIcon, &pt.colYellow, 8, 4, 20, kIconBell);
    neo.drawPango(layoutMain, &pt.colWhite, 28, 4, 20, hdrTitle,
                  kWinWidth - 36, 0);
    if (mode == ViewMode::List) {
      std::string nextStr = formatArmedSummary();
      int nw = neo.pangoWidth(layoutSmall, nextStr);
      neo.drawPango(layoutSmall, &pt.colMuted, kWinWidth - nw - 8, 6, 18, nextStr);
    }

    int bodyTop = 28;
    int bodyBottom = kWinHeight - NEO_SOFTBAR_H;

    if (mode == ViewMode::List) {
      if (alarms.empty()) {
        neo.drawPango(layoutMain, &pt.colMuted, 16, 100, 48,
                      _("No alarms set"), kWinWidth - 32, 1);
        neo.drawPango(layoutSmall, &pt.colLight, 16, 146, 36,
                      _("Press Center or Left for New Alarm"), kWinWidth - 32, 1);
        neo.drawSoftbar(_("Options"), _("New"), _("Close"));
      } else {
        int rowH = 44;
        int visRows = (bodyBottom - bodyTop) / rowH;
        if (selected < listScroll) listScroll = selected;
        if (selected >= listScroll + visRows) listScroll = selected - visRows + 1;
        listScroll = std::max(0, listScroll);

        for (int i = 0; i < visRows && (listScroll + i) < static_cast<int>(alarms.size()); ++i) {
          int idx = listScroll + i;
          const auto& a = alarms[idx];
          bool isSel = (idx == selected);
          int ry = bodyTop + i * rowH;

          if (isSel) {
            XSetForeground(dpy, gc, pt.spec.selBg);
            XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth - 6, rowH);
            XSetForeground(dpy, gc, pt.spec.accent);
            XFillRectangle(dpy, pix, gc, 0, ry, 3, rowH);
          }

          XftColor* timeCol = a.enabled ? (isSel ? &pt.colYellow : &pt.colWhite) : &pt.colMuted;
          std::string tStr = formatTimeHHMM(a.hour, a.minute);
          neo.drawPango(layoutMain, timeCol, 10, ry + 3, 20, tStr);

          std::string repStr = localizedDaysShort(a.daysMask);
          neo.drawPango(layoutSmall, a.enabled ? &pt.colLight : &pt.colMuted,
                        64, ry + 5, 18, repStr, kWinWidth - 108, 0);

          // ON/OFF toggle icon
          const char* togIcon = a.enabled ? "\xef\x88\x85" : "\xef\x88\x84";
          XftColor* togCol = a.enabled ? &pt.colGreen : &pt.colMuted;
          neo.drawPango(layoutIcon, togCol, kWinWidth - 34, ry + 4, 20, togIcon);

          std::string lbl = a.label.empty() ? std::string(_("Alarm")) : a.label;
          std::string sub = lbl + " - " + alarmToneDisplayName(a.ringtone);
          neo.drawPango(layoutSmall, isSel ? &pt.colLight : &pt.colMuted,
                        10, ry + 23, 18, sub, kWinWidth - 20, 0);

          XSetForeground(dpy, gc, pt.spec.divider);
          XDrawLine(dpy, pix, gc, 8, ry + rowH - 1, kWinWidth - 8, ry + rowH - 1);
        }

        neo.drawScrollbar(kWinWidth - 4, bodyTop + 2, bodyBottom - bodyTop - 4,
                          static_cast<int>(alarms.size()), visRows, listScroll);
        neo.drawSoftbar(_("Options"), alarms[selected].enabled ? _("Off") : _("On"), _("Close"));
      }
    } else if (mode == ViewMode::Options) {
      const char* kOpts[] = {
        _("New Alarm"),
        _("Edit Alarm"),
        _("Test Ring"),
        _("Delete Alarm"),
        _("Close"),
      };
      int nOpts = alarms.empty() ? 2 : 5;
      optSelected = std::clamp(optSelected, 0, nOpts - 1);
      int rowH = 38;
      for (int i = 0; i < nOpts; ++i) {
        const char* label = (alarms.empty() && i == 1) ? _("Close") : kOpts[i];
        int ry = bodyTop + i * rowH;
        bool isSel = (i == optSelected);
        if (isSel) {
          XSetForeground(dpy, gc, pt.spec.selBg);
          XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, rowH);
          XSetForeground(dpy, gc, pt.spec.accent);
          XFillRectangle(dpy, pix, gc, 0, ry, 3, rowH);
        }
        neo.drawPango(layoutMain, isSel ? &pt.colYellow : &pt.colWhite,
                      14, ry + 9, 20, label, kWinWidth - 28, 0);
      }
      neo.drawSoftbar("", _("Select"), _("Back"));
    } else if (mode == ViewMode::Edit) {
      // Big clock preview at top of edit
      XSetForeground(dpy, gc, pt.spec.bgAltEven);
      XFillRectangle(dpy, pix, gc, 0, bodyTop, kWinWidth, 38);
      neo.drawPango(layoutNum, &pt.colYellow, 8, bodyTop + 3, 32,
                    formatTimeHHMM(editItem.hour, editItem.minute),
                    kWinWidth - 16, 1);

      int fTop = bodyTop + 40;
      int rowH = 29;
      int visRows = (bodyBottom - fTop) / rowH;
      static int editScroll = 0;
      if (editField < editScroll) editScroll = editField;
      if (editField >= editScroll + visRows) editScroll = editField - visRows + 1;
      editScroll = std::max(0, editScroll);

      std::string lblDisp = editItem.label;
      if (editField == 3 && labelTap.pinyinComposing && !labelTap.pinyinBuf.empty()) {
        lblDisp += labelTap.pinyinBuf;
      }

      struct RowSpec {
        std::string key;
        std::string val;
      };
      std::vector<RowSpec> rows = {
        {_("Hour"), (editField == 0 && !digitBuf.empty())
                        ? (digitBuf + "_")
                        : formatTimeHHMM(editItem.hour, editItem.minute).substr(0, 2)},
        {_("Minute"), (editField == 1 && !digitBuf.empty())
                          ? (digitBuf + "_")
                          : formatTimeHHMM(editItem.hour, editItem.minute).substr(3, 2)},
        {_("Repeat"), localizedDaysShort(editItem.daysMask)},
        {_("Label"), lblDisp.empty() ? std::string(_("(None)")) : lblDisp},
        {_("Ringtone"), alarmToneDisplayName(editItem.ringtone)},
        {_("Snooze"), trFmt(_("%d min"), editItem.snoozeMin)},
        {_("Vibrate"), editItem.vibrate ? std::string(_("On")) : std::string(_("Off"))},
      };

      for (int i = 0; i < visRows && (editScroll + i) < kEditFieldCount; ++i) {
        int f = editScroll + i;
        int ry = fTop + i * rowH;
        bool isSel = (f == editField);
        if (isSel) {
          XSetForeground(dpy, gc, pt.spec.selBg);
          XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth - 4, rowH);
          XSetForeground(dpy, gc, pt.spec.accent);
          XFillRectangle(dpy, pix, gc, 0, ry, 3, rowH);
        }
        neo.drawPango(layoutSmall, isSel ? &pt.colYellow : &pt.colLight,
                      8, ry + 5, 18, rows[f].key, 72, 0);
        if (f == 3 && isSel) {
          std::string pComp =
              (labelTap.pinyinComposing && !labelTap.pinyinBuf.empty())
                  ? labelTap.pinyinBuf
                  : "";
          drawEditableSingleLine(dpy, pix, gc, neo.xftDraw, layoutSmall,
                                 &pt.colWhite, &pt.colMuted, 82, ry + 5,
                                 kWinWidth - 92, 18, editItem.label,
                                 labelTap.cursor, true, pt.spec.accent,
                                 _("(None)"), false, 2, pComp);
        } else {
          neo.drawPango(layoutSmall, isSel ? &pt.colWhite : &pt.colMuted,
                        82, ry + 5, 18, rows[f].val, kWinWidth - 92, 2);
        }
      }
      if (editField == 3) {
        std::string cand = labelTap.candidateBarFor(
            editItem.label, _("0-9 text  #:Mode  *:Punct"),
            isExternalKeyboardActive());
        neo.drawPango(layoutSmall,
                      (labelTap.tapActive || labelTap.pinyinComposing)
                          ? &pt.colYellow
                          : &pt.colMuted,
                      8, bodyBottom - 18, 16, cand, kWinWidth - 16, 0);
      }
      const char* centerLbl = (editField == 2 || editField == 4 || editField == 6)
                                  ? _("Choose")
                                  : _("Adjust");
      neo.drawSoftbar(_("Save"), centerLbl, _("Cancel"));
    } else if (mode == ViewMode::EditDays) {
      static const int kDayBits[7] = {1, 2, 3, 4, 5, 6, 0};
      int rowH = 32;
      for (int i = 0; i < 7; ++i) {
        int ry = bodyTop + i * rowH;
        bool isSel = (i == daysCursor);
        bool on = ((editItem.daysMask & (1u << kDayBits[i])) != 0);
        if (isSel) {
          XSetForeground(dpy, gc, pt.spec.selBg);
          XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, rowH);
        }
        neo.drawPango(layoutMain, isSel ? &pt.colYellow : &pt.colWhite,
                      12, ry + 6, 20, neoui_weekday_name(kDayBits[i], 0));
        neo.drawPango(layoutIcon, on ? &pt.colGreen : &pt.colMuted,
                      kWinWidth - 32, ry + 6, 20,
                      on ? "\xef\x80\x8c" : "\xef\x84\x8c");
      }
      neo.drawSoftbar(_("Done"), _("Toggle"), _("Back"));
    } else if (mode == ViewMode::PickTone) {
      int rowH = 36;
      int visRows = (bodyBottom - bodyTop) / rowH;
      if (toneSelected < toneScroll) toneScroll = toneSelected;
      if (toneSelected >= toneScroll + visRows) toneScroll = toneSelected - visRows + 1;
      toneScroll = std::max(0, toneScroll);

      for (int i = 0; i < visRows && (toneScroll + i) < static_cast<int>(tones.size()); ++i) {
        int idx = toneScroll + i;
        const auto& t = tones[idx];
        int ry = bodyTop + i * rowH;
        bool isSel = (idx == toneSelected);
        bool isCur = (t.path == editItem.ringtone);
        if (isSel) {
          XSetForeground(dpy, gc, pt.spec.selBg);
          XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth - 6, rowH);
          XSetForeground(dpy, gc, pt.spec.accent);
          XFillRectangle(dpy, pix, gc, 0, ry, 3, rowH);
        }
        neo.drawPango(layoutMain, isSel ? &pt.colYellow : &pt.colWhite,
                      10, ry + 3, 18, t.name, kWinWidth - 38, 0);
        neo.drawPango(layoutSmall, &pt.colMuted, 10, ry + 20, 14, t.category);
        if (isCur) {
          neo.drawPango(layoutIcon, &pt.colGreen, kWinWidth - 28, ry + 8, 18,
                        kIconCheck);
        }
      }
      neo.drawScrollbar(kWinWidth - 4, bodyTop + 2, bodyBottom - bodyTop - 4,
                        static_cast<int>(tones.size()), visRows, toneScroll);
      bool playing = audio.isPlaying();
      neo.drawSoftbar(playing ? _("Stop") : _("Preview"), _("Select"), _("Back"));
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
    mode = ViewMode::List;
  };

  auto showMainWindow = [&]() {
    if (isRinging) {
      mode = ViewMode::Ringing;
    } else {
      mode = ViewMode::List;
    }
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    closeOtherPlugins("alarm");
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

  auto stopRinging = [&](bool snooze) {
    if (!isRinging) return;
    isRinging = false;
    audio.stop(true);
    ::unlink(kAlarmRingingPidFile);
    runAsyncCmd("bananarchy-cover-event.sh alarm-clear >/dev/null 2>&1");

    if (snooze) {
      SnoozeEntry sn;
      sn.alarmId = ringingItem.id;
      sn.fireEpoch = ::time(nullptr) +
                     static_cast<time_t>(std::clamp(ringingItem.snoozeMin, 1, 60)) * 60;
      sn.snapshot = ringingItem;
      snoozes.push_back(sn);
    } else if (ringingItem.daysMask == 0) {
      // One-shot alarm -> disable automatically on dismiss
      for (auto& a : alarms) {
        if (a.id == ringingItem.id) {
          a.enabled = false;
          break;
        }
      }
      saveAlarmsAtomic(alarmFile, alarms);
    }
    armNextTimer();

    bool locked = ringOpenedLocked || isPhonePasscodeLocked();
    ringOpenedLocked = false;
    bool returnToList = ringWasVisibleBefore;
    ringWasVisibleBefore = false;
    if (locked) {
      hideWindow(false);
      sendPluginCommand("locker", "RAISE");
    } else if (returnToList) {
      mode = ViewMode::List;
      render();
    } else {
      hideWindow(true);
      if (!hasAnyEnabled() && snoozes.empty()) {
        // Exit cleanly after all alarms are finished
        gRunning = 0;
      }
    }
  };

  auto triggerAlarm = [&](const AlarmItem& item) {
    ringingItem = item;
    isRinging = true;
    ringOpenedLocked = isPhonePasscodeLocked();
    ringWasVisibleBefore = visible && !ringOpenedLocked;
    ringStartMs = nowMs();
    lastVibeMs = 0;

    writeIntFile(kAlarmRingingPidFile, static_cast<int>(::getpid()));

    bool callActive = isCallActiveOrRingingFast();
    if (!callActive) {
      audio.start(item.ringtone, true);
    }
    if (item.vibrate) {
      AlarmAudioPlayer::pulseVibrate(callActive ? 250 : 400);
      lastVibeMs = nowMs();
    }

    std::string tmStr = formatTimeHHMM(item.hour, item.minute);
    std::string lblStr = item.label.empty() ? "Alarm" : item.label;
    if (isFlipLidClosed()) {
      // Keep main panel completely dark while flip is closed!
      runAsyncCmd("bananarchy-cover-event.sh alarm alarm " +
                  shellQuote(tmStr) + " " + shellQuote(lblStr) +
                  " >/dev/null 2>&1");
    } else {
      runAsyncCmd("/usr/bin/bananarchy-lid-gate.sh wake >/dev/null 2>&1 || "
                  "timeout 1 xset dpms force on >/dev/null 2>&1");
      mode = ViewMode::Ringing;
      writeIntFile(activePidPath, static_cast<int>(::getpid()));
      closeOtherPlugins("alarm");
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

  auto checkDueAlarms = [&]() {
    time_t now = ::time(nullptr);
    if (isRinging) return;

    // 1. Check due snoozes first
    for (size_t i = 0; i < snoozes.size(); ++i) {
      if (snoozes[i].fireEpoch <= now) {
        AlarmItem fireItem = snoozes[i].snapshot;
        snoozes.erase(snoozes.begin() + static_cast<long>(i));
        triggerAlarm(fireItem);
        armNextTimer();
        return;
      }
    }

    // 2. Check scheduled alarms matching current minute once per minute
    struct tm lt {};
    ::localtime_r(&now, &lt);
    time_t minBucket = now / 60;
    if (minBucket != lastCheckMinuteEpoch) {
      lastCheckMinuteEpoch = minBucket;
      for (size_t i = 0; i < alarms.size(); ++i) {
        const auto& a = alarms[i];
        if (!a.enabled) continue;
        if (a.hour != lt.tm_hour || a.minute != lt.tm_min) continue;
        if (a.daysMask != 0 && ((a.daysMask & (1u << lt.tm_wday)) == 0)) {
          continue;
        }
        AlarmItem fireItem = a;
        triggerAlarm(fireItem);
        break;
      }
    }
    armNextTimer();
  };

  auto beginEditAlarm = [&](bool isNew, int idx) {
    editIsNew = isNew;
    editIndex = idx;
    digitBuf.clear();
    if (isNew || idx < 0 || idx >= static_cast<int>(alarms.size())) {
      editItem = AlarmItem{};
      editItem.id = nextAlarmId(alarms);
      editItem.enabled = true;
      editItem.hour = 7;
      editItem.minute = 0;
      editItem.snoozeMin = 10;
      editItem.vibrate = true;
    } else {
      editItem = alarms[idx];
    }
    labelTap.reset(editItem.label, 0);
    editField = 0;
    mode = ViewMode::Edit;
    render();
  };

  auto saveEditAlarm = [&]() {
    labelTap.commitPinyinInto(editItem.label);
    labelTap.commitTap();
    editItem.label = sanitizeAlarmField(editItem.label);
    editItem.enabled = true;
    if (editIsNew) {
      editItem.id = nextAlarmId(alarms);
      alarms.push_back(editItem);
    } else if (editIndex >= 0 && editIndex < static_cast<int>(alarms.size())) {
      alarms[editIndex] = editItem;
    }
    sortAlarms();
    saveAlarmsAtomic(alarmFile, alarms);
    armNextTimer();
    for (size_t i = 0; i < alarms.size(); ++i) {
      if (alarms[i].id == editItem.id) {
        selected = static_cast<int>(i);
        break;
      }
    }
    mode = ViewMode::List;
    setToast(trFmt(_("Saved %s"), formatTimeHHMM(editItem.hour, editItem.minute).c_str()));
    render();
  };

  armNextTimer();
  if (!isPreload) {
    showMainWindow();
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
    if (isRinging) {
      timeoutMs = 500;
    } else if (mode == ViewMode::PickTone && audio.isPlaying()) {
      timeoutMs = 250;
    } else if (visible && !toastMsg.empty() && nowMs() < toastUntilMs) {
      timeoutMs = 250;
    }
    if (visible && mode == ViewMode::Edit && editField == 3 && labelTap.tapActive) {
      int tapRem = std::max(1, static_cast<int>((labelTap.lastTapMs + 851) - nowMs()));
      timeoutMs = (timeoutMs < 0) ? tapRem : std::min(timeoutMs, tapRem);
    }

    int pr = ::poll(pfds, nfds, timeoutMs);
    if (pr < 0 && errno == EINTR) continue;

    if (isRinging) {
      int64_t now = nowMs();
      if (now - ringStartMs >= kMaxRingDurationSec * 1000LL) {
        stopRinging(false);
        continue;
      }
      if (ringingItem.vibrate && (now - lastVibeMs >= 2000)) {
        AlarmAudioPlayer::pulseVibrate(350);
        lastVibeMs = now;
      }
      // Keep audio looping cleanly if mpv exited unexpectedly
      if (!isCallActiveOrRingingFast() && ringingItem.ringtone != "NONE" &&
          !audio.isPlaying()) {
        audio.start(ringingItem.ringtone, true);
      }
    }

    if (timerIdx >= 0 && (pfds[timerIdx].revents & (POLLIN | POLLERR))) {
      uint64_t exp = 0;
      ssize_t rn = ::read(timerFd, &exp, sizeof(exp));
      if (rn < 0 && errno == ECANCELED) {
        ::tzset();
        armNextTimer();
      } else {
        checkDueAlarms();
      }
    }

    if (fifoIdx >= 0 && (pfds[fifoIdx].revents & POLLIN)) {
      for (const auto& cmd : readFifoLines(fifoFd)) {
        if (cmd == "CLOSE") {
          if (isRinging) {
            stopRinging(false);
          } else {
            hideWindow(true);
            if (!hasAnyEnabled() && snoozes.empty()) gRunning = 0;
          }
        } else if (cmd == "SNOOZE") {
          stopRinging(true);
        } else if (cmd == "DISMISS" || cmd == "STOP") {
          stopRinging(false);
        } else if (cmd == "RAISE") {
          if (isRinging) {
            runAsyncCmd("/usr/bin/bananarchy-lid-gate.sh wake >/dev/null 2>&1 || "
                        "timeout 1 xset dpms force on >/dev/null 2>&1");
            showMainWindow();
          } else if (visible) {
            XMapRaised(dpy, win);
            grabPluginKeyboard(dpy, win);
            render();
          }
        } else if (cmd == "REFRESH_TIME") {
          ::tzset();
          armNextTimer();
          if (visible) render();
        } else if (cmd == "RELOAD_THEME") {
          pt.load(dpy, neo.screen, neo.visual, neo.cmap,
                  layoutMain, layoutSmall, layoutIcon, layoutNum, win);
          if (visible) render();
        } else if (handlePluginCommonFifoCmd(cmd, &pt)) {
          if (visible) render();
        } else if (cmd == "OPEN" || cmd.rfind("OPEN ", 0) == 0) {
          alarms = loadAlarms(alarmFile);
          sortAlarms();
          armNextTimer();
          showMainWindow();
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

      if (mode == ViewMode::Ringing) {
        if (leftSk || sym == XF86XK_AudioRaiseVolume ||
            sym == XF86XK_AudioLowerVolume || sym == XK_s || sym == XK_S) {
          stopRinging(true);
        } else if (rightSk || sym == XF86XK_PowerOff ||
                   sym == XK_Return || sym == XK_KP_Enter ||
                   sym == XK_Escape || sym == XK_BackSpace ||
                   sym == XK_Delete) {
          stopRinging(false);
        }
        continue;
      }

      if (mode == ViewMode::List) {
        if (rightSk || sym == XK_Escape || sym == XK_BackSpace) {
          hideWindow(true);
          if (!hasAnyEnabled() && snoozes.empty()) gRunning = 0;
        } else if (leftSk) {
          optSelected = 0;
          mode = ViewMode::Options;
          render();
        } else if (alarms.empty()) {
          if (sym == XK_Return || sym == XK_KP_Enter || sym == XK_space) {
            beginEditAlarm(true, -1);
          }
        } else if (sym == XK_Up || sym == XK_KP_Up) {
          selected = (selected - 1 + static_cast<int>(alarms.size())) %
                     static_cast<int>(alarms.size());
          render();
        } else if (sym == XK_Down || sym == XK_KP_Down) {
          selected = (selected + 1) % static_cast<int>(alarms.size());
          render();
        } else if (sym == XK_Return || sym == XK_KP_Enter ||
                   sym == XK_space || isStarKey(sym, kc)) {
          alarms[selected].enabled = !alarms[selected].enabled;
          saveAlarmsAtomic(alarmFile, alarms);
          armNextTimer();
          std::string tmFmt = formatTimeHHMM(alarms[selected].hour, alarms[selected].minute);
          setToast(alarms[selected].enabled ? trFmt(_("Alarm %s ON"), tmFmt.c_str())
                                            : trFmt(_("Alarm %s OFF"), tmFmt.c_str()));
          render();
        } else if (isPoundKey(sym, kc)) {
          beginEditAlarm(true, -1);
        }
      } else if (mode == ViewMode::Options) {
        int nOpts = alarms.empty() ? 2 : 5;
        if (rightSk || sym == XK_Escape || sym == XK_BackSpace) {
          mode = ViewMode::List;
          render();
        } else if (sym == XK_Up || sym == XK_KP_Up) {
          optSelected = (optSelected - 1 + nOpts) % nOpts;
          render();
        } else if (sym == XK_Down || sym == XK_KP_Down) {
          optSelected = (optSelected + 1) % nOpts;
          render();
        } else if (sym == XK_Return || sym == XK_KP_Enter || leftSk) {
          if (alarms.empty()) {
            if (optSelected == 0) beginEditAlarm(true, -1);
            else {
              hideWindow(true);
              if (!hasAnyEnabled() && snoozes.empty()) gRunning = 0;
            }
          } else {
            if (optSelected == 0) {
              beginEditAlarm(true, -1);
            } else if (optSelected == 1) {
              beginEditAlarm(false, selected);
            } else if (optSelected == 2) {
              // Test ring immediately
              triggerAlarm(alarms[selected]);
            } else if (optSelected == 3) {
              alarms.erase(alarms.begin() + selected);
              if (selected >= static_cast<int>(alarms.size())) {
                selected = std::max(0, static_cast<int>(alarms.size()) - 1);
              }
              saveAlarmsAtomic(alarmFile, alarms);
              armNextTimer();
              mode = ViewMode::List;
              setToast(_("Alarm deleted"));
              render();
            } else {
              hideWindow(true);
              if (!hasAnyEnabled() && snoozes.empty()) gRunning = 0;
            }
          }
        }
      } else if (mode == ViewMode::Edit) {
        if (rightSk || sym == XK_Escape) {
          digitBuf.clear();
          labelTap.commitPinyinInto(editItem.label);
          labelTap.commitTap();
          mode = ViewMode::List;
          render();
        } else if (leftSk) {
          digitBuf.clear();
          saveEditAlarm();
        } else if (sym == XK_Up || sym == XK_KP_Up) {
          digitBuf.clear();
          labelTap.commitPinyinInto(editItem.label);
          labelTap.commitTap();
          editField = (editField - 1 + kEditFieldCount) % kEditFieldCount;
          if (editField == 3) labelTap.syncCursor(editItem.label, true);
          render();
        } else if (sym == XK_Down || sym == XK_KP_Down) {
          digitBuf.clear();
          labelTap.commitPinyinInto(editItem.label);
          labelTap.commitTap();
          editField = (editField + 1) % kEditFieldCount;
          if (editField == 3) labelTap.syncCursor(editItem.label, true);
          render();
        } else if (editField == 0) {
          char dc = mapDialKey(sym, kc, ev.xkey.state);
          if (dc >= '0' && dc <= '9') {
            if (digitBuf.size() >= kMaxDigitEntryLen) digitBuf.clear();
            digitBuf.push_back(dc);
            int val = std::atoi(digitBuf.c_str());
            if (digitBuf.size() == 1) {
              if (val > 2) {
                editItem.hour = val;
                digitBuf.clear();
                editField = 1;
              }
            } else {
              editItem.hour = std::clamp(val, 0, 23);
              digitBuf.clear();
              editField = 1;
            }
            render();
          } else if (sym == XK_Left || sym == XK_KP_Left) {
            digitBuf.clear();
            editItem.hour = (editItem.hour + 23) % 24;
            render();
          } else if (sym == XK_Right || sym == XK_KP_Right ||
                     sym == XK_Return || sym == XK_KP_Enter) {
            digitBuf.clear();
            editItem.hour = (editItem.hour + 1) % 24;
            render();
          }
        } else if (editField == 1) {
          char dc = mapDialKey(sym, kc, ev.xkey.state);
          if (dc >= '0' && dc <= '9') {
            if (digitBuf.size() >= kMaxDigitEntryLen) digitBuf.clear();
            digitBuf.push_back(dc);
            int val = std::atoi(digitBuf.c_str());
            if (digitBuf.size() == 1) {
              if (val > 5) {
                editItem.minute = val;
                digitBuf.clear();
              }
            } else {
              editItem.minute = std::clamp(val, 0, 59);
              digitBuf.clear();
            }
            render();
          } else if (sym == XK_Left || sym == XK_KP_Left || isStarKey(sym, kc)) {
            digitBuf.clear();
            int step = isStarKey(sym, kc) ? 5 : 1;
            editItem.minute = (editItem.minute + 60 - step) % 60;
            render();
          } else if (sym == XK_Right || sym == XK_KP_Right ||
                     sym == XK_Return || sym == XK_KP_Enter ||
                     isPoundKey(sym, kc)) {
            digitBuf.clear();
            int step = isPoundKey(sym, kc) ? 5 : 1;
            editItem.minute = (editItem.minute + step) % 60;
            render();
          }
        } else if (editField == 2) {
          if (sym == XK_Return || sym == XK_KP_Enter) {
            daysCursor = 0;
            mode = ViewMode::EditDays;
            render();
          } else if (sym == XK_Left || sym == XK_Right ||
                     sym == XK_KP_Left || sym == XK_KP_Right) {
            static const uint8_t kPresets[] = {0x00, 0x7F, 0x3E, 0x41};
            int curIdx = 0;
            for (int pi = 0; pi < 4; ++pi) {
              if (editItem.daysMask == kPresets[pi]) {
                curIdx = pi;
                break;
              }
            }
            int dir = (sym == XK_Right || sym == XK_KP_Right) ? 1 : 3;
            editItem.daysMask = kPresets[(curIdx + dir) % 4];
            render();
          }
        } else if (editField == 3) {
          char dc = mapDialKey(sym, kc, ev.xkey.state);
          if (sym == XK_Return || sym == XK_KP_Enter) {
            if (labelTap.handleNavWhilePinyinInto(editItem.label, false, false, true)) {
              render();
            }
          } else if (sym == XK_Left || sym == XK_KP_Left) {
            if (!labelTap.handleNavWhilePinyinInto(editItem.label, true, false, false)) {
              labelTap.moveLeftInto(editItem.label);
            }
            render();
          } else if (sym == XK_Right || sym == XK_KP_Right) {
            if (!labelTap.handleNavWhilePinyinInto(editItem.label, false, true, false)) {
              labelTap.moveRightInto(editItem.label);
            }
            render();
          } else if (sym == XK_Home || sym == XK_KP_Home) {
            labelTap.moveHomeInto(editItem.label);
            render();
          } else if (sym == XK_End || sym == XK_KP_End) {
            labelTap.moveEndInto(editItem.label);
            render();
          } else if (((ev.xkey.state & ControlMask) && sym == XK_space) ||
                     sym == XK_F8) {
            if (neoui_kbd_layout_count() > 1) {
              labelTap.cycleLayoutInto(editItem.label);
              render();
            }
          } else if (!isExternalKeyboardActive() && isPoundKey(sym, kc)) {
            labelTap.cycleModeInto(editItem.label);
            render();
          } else if (!isExternalKeyboardActive() && isStarKey(sym, kc)) {
            labelTap.feedKeypadDigitInto(editItem.label, 10, 48);
            render();
          } else if (!isExternalKeyboardActive() && dc >= '0' && dc <= '9') {
            labelTap.feedKeypadDigitInto(editItem.label, dc - '0', 48);
            render();
          } else if (sym == XK_Delete || sym == XK_KP_Delete) {
            if (labelTap.deleteForwardInto(editItem.label)) {
              render();
            }
          } else if (sym == XK_BackSpace) {
            if (labelTap.backspaceInto(editItem.label)) {
              render();
            }
          } else if (!(ev.xkey.state & (ControlMask | Mod1Mask)) &&
                     !IsCursorKey(sym) && !IsFunctionKey(sym) &&
                     sym != XK_Return && sym != XK_KP_Enter &&
                     sym != XK_BackSpace && sym != XK_Delete &&
                     sym != XK_Escape && sym != XK_Tab &&
                     labelTap.feedXKeyEventInto(editItem.label, &ev.xkey,
                                                neo.xic, &sym, 48)) {
            render();
          }
        } else if (editField == 4) {
          if (sym == XK_Return || sym == XK_KP_Enter ||
              sym == XK_Right || sym == XK_KP_Right ||
              sym == XK_Left || sym == XK_KP_Left) {
            tones = discoverAlarmTones();
            toneSelected = 0;
            for (size_t ti = 0; ti < tones.size(); ++ti) {
              if (tones[ti].path == editItem.ringtone) {
                toneSelected = static_cast<int>(ti);
                break;
              }
            }
            toneScroll = 0;
            mode = ViewMode::PickTone;
            render();
          }
        } else if (editField == 5) {
          if (sym == XK_Left || sym == XK_Right ||
              sym == XK_KP_Left || sym == XK_KP_Right ||
              sym == XK_Return || sym == XK_KP_Enter) {
            static const int kSnoozeOpts[] = {5, 10, 15, 30};
            int cur = 1;
            for (int si = 0; si < 4; ++si) {
              if (editItem.snoozeMin == kSnoozeOpts[si]) cur = si;
            }
            int dir = (sym == XK_Left || sym == XK_KP_Left) ? 3 : 1;
            editItem.snoozeMin = kSnoozeOpts[(cur + dir) % 4];
            render();
          }
        } else if (editField == 6) {
          if (sym == XK_Left || sym == XK_Right ||
              sym == XK_KP_Left || sym == XK_KP_Right ||
              sym == XK_Return || sym == XK_KP_Enter || sym == XK_space) {
            editItem.vibrate = !editItem.vibrate;
            render();
          }
        }
      } else if (mode == ViewMode::EditDays) {
        static const int kDayBits[] = {1, 2, 3, 4, 5, 6, 0};
        if (leftSk || rightSk || sym == XK_Escape || sym == XK_BackSpace) {
          mode = ViewMode::Edit;
          render();
        } else if (sym == XK_Up || sym == XK_KP_Up) {
          daysCursor = (daysCursor + 6) % 7;
          render();
        } else if (sym == XK_Down || sym == XK_KP_Down) {
          daysCursor = (daysCursor + 1) % 7;
          render();
        } else if (sym == XK_Return || sym == XK_KP_Enter ||
                   sym == XK_space || sym == XK_Left || sym == XK_Right) {
          editItem.daysMask ^= static_cast<uint8_t>(1u << kDayBits[daysCursor]);
          render();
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
            if (audio.isPlaying() && audio.activePath() == t.path) {
              audio.stop(true);
            } else {
              audio.start(t.path, false);
            }
          }
          render();
        } else if (sym == XK_Return || sym == XK_KP_Enter || sym == XK_space) {
          audio.stop(true);
          if (!tones.empty()) {
            editItem.ringtone = tones[toneSelected].path;
          }
          mode = ViewMode::Edit;
          render();
        }
      }
    }

    if (mode == ViewMode::PickTone && audio.isPlaying()) {
      render();
    } else if (visible && mode == ViewMode::Edit && editField == 3 &&
               labelTap.checkTimeoutInto(editItem.label, 850)) {
      render();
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
  ::unlink(kAlarmRingingPidFile);
  ::unlink(activePidPath.c_str());
  ::unlink(daemonPidPath.c_str());
  ::unlink(getPluginFifoPath("alarm").c_str());
  if (timerFd >= 0) ::close(timerFd);
  if (fifoFd >= 0) ::close(fifoFd);
  ::close(lockFd);
  return 0;
}

int alarm_plugin_init(const DwmHostApi* host) {
  if (host && host->spawn_plugin) {
    host->spawn_plugin("alarm", "--preload");
  }
  return 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin dwm_plugin_entry = {
  DWM_PLUGIN_API_VERSION,
  "alarm",
  "NeoUI scheduled alarm clock plugin",
  alarm_plugin_init,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  runAlarmApp,
};
