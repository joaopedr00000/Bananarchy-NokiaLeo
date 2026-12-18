// SPDX-License-Identifier: GPL-2.0-only
// Dialer DWM Plugin - Preloaded resident X11 dialer with contact & T9 integration (240x320)

#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/XF86keysym.h>
#ifndef _EVDEVK
#define _EVDEVK(_v) (0x10081000 + (_v))
#endif
#include <pango/pango.h>
#include <pango/pangoxft.h>

#include <algorithm>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <string>
#include <vector>

#include "../sxmo-dwm/dwm_plugin.h"
#include "phone_data.h"

namespace {

using namespace bananarchy;

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) {
  gRunning = 0;
}

bool isEmergencyDialNumber(const std::string& raw) {
  std::string num = normalizePhone(raw);
  return num == "112" || num == "911" || num == "999" ||
         num == "000" || num == "110" || num == "118" ||
         num == "119" || num == "998";
}

std::string readBlackboxGlobalMode() {
  std::string mode = "smart_auto";
  auto parseFile = [&](const std::string& path) {
    std::ifstream in(path);
    if (!in.is_open()) return;
    std::string line;
    while (std::getline(in, line)) {
      size_t hash = line.find('#');
      if (hash != std::string::npos) line.resize(hash);
      line = trimStr(line);
      if (line.empty()) continue;
      size_t eq = line.find('=');
      if (eq == std::string::npos) continue;
      if (trimStr(line.substr(0, eq)) == "mode") {
        std::string v = trimStr(line.substr(eq + 1));
        if (v == "auto") v = "smart_auto";
        if (v == "smart_auto" || v == "manual" || v == "proactive" || v == "strict") {
          mode = v;
        }
      }
    }
  };
  parseFile("/etc/bananarchy/blackbox.conf");
  const char* home = std::getenv("HOME");
  if (home && home[0]) {
    parseFile(std::string(home) + "/.config/bananarchy/blackbox.conf");
  }
  return mode;
}

int dialer_run_main(int argc, char** argv) {
  gRunning = 1;
  bool isPreload = false;
  std::string initArg;

  for (int i = 1; i < argc; ++i) {
    if (argv[i] && std::strcmp(argv[i], "--preload") == 0) {
      isPreload = true;
    } else if (argv[i] && argv[i][0]) {
      initArg += argv[i];
    }
  }

  // If the resident dialer daemon is already running, forward the command via FIFO
  if (sendPluginCommand("dialer", isPreload ? "NOP" : (initArg.empty() ? "OPEN" : ("OPEN " + initArg)))) {
    return 0;
  }

  std::string daemonPidPath = getPluginDaemonPidPath("dialer");
  std::string activePidPath = getRuntimeFile("xdialer.pid");
  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));
  int fifoFd = setupPluginDaemonFifo("dialer");

  struct sigaction sa {};
  sa.sa_handler = handleSignal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, nullptr);
  sigaction(SIGINT, &sa, nullptr);

  NeoWindow neo;
  if (!neo.create("xdialer", "XDialer", "Dialer")) {
    if (fifoFd >= 0) ::close(fifoFd);
    ::unlink(daemonPidPath.c_str());
    return 1;
  }

  Display* dpy = neo.dpy;
  int screen = neo.screen;
  Visual* visual = neo.visual;
  Colormap cmap = neo.cmap;
  Window win = neo.win;
  Pixmap pix = neo.pix;
  GC gc = neo.gc;
  XftDraw* xftDraw = neo.xftDraw;
  PangoLayout* layoutNum = neo.layoutNum;
  PangoLayout* layoutMain = neo.layoutMain;
  PangoLayout* layoutSmall = neo.layoutSmall;
  PangoLayout* layoutIcon = neo.layoutIcon;
  PluginTheme& theme = neo.theme;
  initPluginI18n(&theme);
  XftColor& colWhite = theme.colWhite;
  XftColor& colLight = theme.colLight;
  XftColor& colMuted = theme.colMuted;
  XftColor& colYellow = theme.colYellow;
  XftColor& colGreen = theme.colGreen;
  XftColor& colRed = theme.colRed;
  XftColor& colBlue = theme.colBlue;

  ContactBook book;
  std::vector<ContactEntry> allContacts;
  std::vector<ContactEntry> filtered;
  FileStamp contactsStamp;
  FileStamp logStamp;
  bool contactsLoadedOnce = false;
  bool lastDuressState = isDuressMode();

  auto reloadContactsIfNeeded = [&]() -> bool {
    bool curDuress = isDuressMode();
    bool dChanged = (curDuress != lastDuressState);
    lastDuressState = curDuress;
    bool cChanged = contactsStamp.checkAndUpdate(getContactsFilePath());
    bool lChanged = logStamp.checkAndUpdate(getModemLogFilePath());
    if (dChanged || cChanged || lChanged || !contactsLoadedOnce) {
      contactsLoadedOnce = true;
      book.load();
      allContacts = book.buildDialerList();
      return true;
    }
    return false;
  };

  reloadContactsIfNeeded();

  std::string number;
  size_t numCursor = 0;
  int selected = -1;
  bool visible = false;
  int64_t openStartMs = 0;
  int64_t startupIgnoreUntilMs = 0;
  bool initialSoftkeysReleased = true;
  int softkeyPending = 0;
  int64_t softkeyDeadlineMs = 0;
  bool zeroHeld = false;
  int64_t zeroPressMs = 0;

  enum class DialerModal {
    Inactive = 0,
    Imei = 1,
    Ussd = 2,
    SelectSim = 3,
    Options = 4,
  };
  DialerModal modal = DialerModal::Inactive;
  DeviceImeis deviceImeis;
  DualSimInfo simInfo;
  int ussdSimSlot = 1;
  int simPickIdx = 0;
  int optSel = 0;
  bool blackboxArmed = false;
  std::string bbGlobalMode = readBlackboxGlobalMode();
  std::string ussdCode;
  std::string ussdResponse;
  std::string ussdReplyInput;
  size_t ussdCursor = 0;
  bool ussdSessionActive = false;
  int ussdScrollLine = 0;

  auto selectActiveNumber = [&]() -> std::string {
    if (selected >= 0 && selected < static_cast<int>(filtered.size())) {
      return filtered[selected].number;
    }
    if (!number.empty()) {
      return number;
    }
    if (!filtered.empty()) {
      return filtered[0].number;
    }
    return "";
  };

  auto updateFilter = [&]() {
    filtered.clear();
    if (number.empty()) {
      filtered = allContacts;
      if (selected >= static_cast<int>(filtered.size())) {
        selected = filtered.empty() ? -1 : 0;
      }
      if (selected < 0 && !filtered.empty()) {
        selected = 0;
      }
      return;
    }

    std::string qNorm = normalizePhone(number);
    std::string qLower = toLowerStr(number);
    std::vector<ContactEntry> prefixMatches;
    std::vector<ContactEntry> subMatches;

    for (const auto& c : allContacts) {
      bool pfx = (c.normNumber.rfind(qNorm, 0) == 0) ||
                 (!qNorm.empty() && c.t9Name.rfind(qNorm, 0) == 0);
      bool sub = pfx ||
                 (c.normNumber.find(qNorm) != std::string::npos) ||
                 (!qNorm.empty() && c.t9Name.find(qNorm) != std::string::npos) ||
                 (c.lowerName.find(qLower) != std::string::npos);
      if (pfx) {
        prefixMatches.push_back(c);
      } else if (sub) {
        subMatches.push_back(c);
      }
    }
    filtered.insert(filtered.end(), prefixMatches.begin(), prefixMatches.end());
    filtered.insert(filtered.end(), subMatches.begin(), subMatches.end());

    if (selected >= static_cast<int>(filtered.size())) {
      selected = -1;
    }
  };

  auto drawPango = [&](PangoLayout* layout, XftColor* color, int x, int y, int h,
                       const std::string& text, int maxW = -1) {
    neo.drawPango(layout, color, x, y, h, text, maxW);
  };

  auto pangoWidth = [&](PangoLayout* layout, const std::string& text) -> int {
    return neo.pangoWidth(layout, text);
  };

  constexpr int kHeaderH = 56;
  constexpr int kSoftbarH = 26;
  constexpr int kListY = kHeaderH;
  constexpr int kListH = kWinHeight - kHeaderH - kSoftbarH;
  constexpr int kVisibleRows = 5;

  auto render = [&]() {
    std::string curTarget = selectActiveNumber();
    bool curEmerg = isEmergencyDialNumber(curTarget);
    bool bbEffective = !curEmerg &&
                       (blackboxArmed || bbGlobalMode == "proactive" ||
                        bbGlobalMode == "strict");

    XSetForeground(dpy, gc, theme.spec.bgMain);
    XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kWinHeight);

    bool topSel = (selected < 0);
    XSetForeground(dpy, gc, topSel ? theme.spec.bgInputFocus : theme.spec.bgHeader);
    XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kHeaderH);
    if (topSel) {
      XSetForeground(dpy, gc, bbEffective ? colGreen.pixel : theme.spec.accent);
      XFillRectangle(dpy, pix, gc, 0, 0, 4, kHeaderH);
    }
    XSetForeground(dpy, gc,
                   bbEffective ? colGreen.pixel
                               : (topSel ? theme.spec.selBg : theme.spec.border));
    XFillRectangle(dpy, pix, gc, 0, kHeaderH - 2, kWinWidth, 2);

    drawPango(layoutIcon, &colGreen, 10, 4, 30, kIconPhone);

    if (number.empty()) {
      drawPango(layoutMain, &colMuted, 32, 4, 30, _("Enter number..."), 196);
    } else {
      drawEditableSingleLine(dpy, pix, gc, xftDraw, layoutNum, &colWhite,
                             &colMuted, 32, 2, 182, 32, number, numCursor, true,
                             bbEffective ? colGreen.pixel : theme.spec.accent);
      drawPango(layoutIcon, &colMuted, 218, 4, 30, kIconBackspace);
    }

    std::string badgeStr;
    XftColor* badgeCol = &colMuted;
    int badgeBoxW = 0;
    if (bbEffective) {
      badgeStr = std::string(kIconLock) + " " +
                 ((bbGlobalMode == "strict") ? _("STRICT") : _("BB"));
      badgeCol = &colGreen;
      badgeBoxW = pangoWidth(layoutSmall, badgeStr) + 10;
    } else if (!curEmerg && bbGlobalMode == "smart_auto") {
      badgeStr = _("BB Auto");
      badgeCol = &colMuted;
      badgeBoxW = pangoWidth(layoutSmall, badgeStr) + 6;
    }

    std::string subText;
    XftColor* subCol = &colMuted;
    if (curEmerg && (blackboxArmed || bbGlobalMode == "strict")) {
      subText = _("Emergency (Plaintext)");
      subCol = &colRed;
    } else if (selected >= 0 && selected < static_cast<int>(filtered.size())) {
      const auto& c = filtered[selected];
      char dBuf[128];
      std::snprintf(dBuf, sizeof(dBuf), _("Dial: %s"), c.number.c_str());
      subText = dBuf;
      subCol = &colYellow;
    } else if (!number.empty()) {
      if (number == "*#06#") {
        subText = _("Show Device IMEI (1 & 2)");
        subCol = &colYellow;
      } else if (isUssdCode(number)) {
        subText = _("USSD Code (Press Call/OK to send)");
        subCol = &colYellow;
      } else {
        std::string exactName = book.resolveName(number);
        if (!exactName.empty()) {
          subText = exactName;
          subCol = &colGreen;
        } else if (!filtered.empty()) {
          subText = filtered[0].name + " (" + filtered[0].number + ")";
          subCol = &colBlue;
        } else {
          subText = _("Press Call to dial (Hold 0: +)");
        }
      }
    } else {
      subText = _("0-9/*/# Dial | Hold 0: +");
    }
    int subMaxW = std::max(80, kWinWidth - 32 - badgeBoxW - 10);
    drawPango(layoutSmall, subCol, 32, 33, 20, subText, subMaxW);
    if (badgeBoxW > 0 && !badgeStr.empty()) {
      if (bbEffective) {
        XSetForeground(dpy, gc, theme.spec.bgMain);
        XFillRectangle(dpy, pix, gc, kWinWidth - badgeBoxW - 6, 34, badgeBoxW, 18);
        XSetForeground(dpy, gc, colGreen.pixel);
        XDrawRectangle(dpy, pix, gc, kWinWidth - badgeBoxW - 6, 34, badgeBoxW - 1, 17);
        drawPango(layoutSmall, badgeCol, kWinWidth - badgeBoxW - 1, 33, 20, badgeStr);
      } else {
        int bw = pangoWidth(layoutSmall, badgeStr);
        drawPango(layoutSmall, badgeCol, kWinWidth - bw - 6, 33, 20, badgeStr);
      }
    }

    if (filtered.empty()) {
      drawPango(layoutMain, &colMuted, 16, kListY + 40, 30,
                number.empty() ? _("No saved contacts") : _("New number (press Call)"),
                208);
    } else {
      int total = static_cast<int>(filtered.size());
      int focusIdx = (selected >= 0) ? selected : 0;
      int scrollOffset = 0;
      if (focusIdx >= kVisibleRows) {
        scrollOffset = focusIdx - kVisibleRows + 1;
      }
      if (scrollOffset > std::max(0, total - kVisibleRows)) {
        scrollOffset = std::max(0, total - kVisibleRows);
      }

      for (int i = 0; i < kVisibleRows; ++i) {
        int idx = scrollOffset + i;
        if (idx >= total) {
          break;
        }
        int ry = kListY + (i * kListH) / kVisibleRows;
        int nextRy = kListY + ((i + 1) * kListH) / kVisibleRows;
        int rowH = nextRy - ry;
        bool isSel = (idx == selected);

        XSetForeground(dpy, gc,
                       isSel ? theme.spec.selBg : ((i % 2 == 0) ? theme.spec.bgAltEven : theme.spec.bgAltOdd));
        XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, rowH);

        if (isSel) {
          XSetForeground(dpy, gc, theme.spec.accent);
          XFillRectangle(dpy, pix, gc, 0, ry, 4, rowH);
        }

        const ContactEntry& c = filtered[idx];
        const char* icon = c.isRecent ? kIconClock : kIconUser;
        XftColor* icCol = isSel ? &colYellow : (c.isRecent ? &colGreen : &colBlue);
        drawPango(layoutIcon, icCol, 8, ry, rowH, icon);

        if (c.name != c.number) {
          drawPango(layoutMain, isSel ? &colWhite : &colLight, 30, ry + 2,
                    22, c.name, 200);
          drawPango(layoutSmall, isSel ? &colYellow : &colMuted, 30, ry + 22,
                    18, c.number, 200);
        } else {
          drawPango(layoutMain, isSel ? &colWhite : &colLight, 30, ry + 2,
                    22, c.number, 200);
          drawPango(layoutSmall, isSel ? &colYellow : &colMuted, 30, ry + 22,
                    18, _("Recent number"), 200);
        }
      }

      if (total > kVisibleRows) {
        int sbH = std::max(16, (kListH * kVisibleRows) / total);
        int sbY = kListY +
                  ((kListH - sbH) * scrollOffset) / (total - kVisibleRows);
        XSetForeground(dpy, gc, theme.spec.divider);
        XFillRectangle(dpy, pix, gc, kWinWidth - 3, sbY, 3, sbH);
      }
    }

    int sbY = kWinHeight - kSoftbarH;
    XSetForeground(dpy, gc, theme.spec.bgFooter);
    XFillRectangle(dpy, pix, gc, 0, sbY, kWinWidth, kSoftbarH);
    XSetForeground(dpy, gc, theme.spec.border);
    XFillRectangle(dpy, pix, gc, 0, sbY, kWinWidth, 1);

    std::string leftLabel = _("Options");
    std::string centerLabel =
        (selected < 0 && isUssdCode(number))
            ? _("SEND")
            : (bbEffective ? _("BB CALL") : _("CALL"));
    std::string rightLabel = number.empty() ? _("Close") : _("Clear");

    if (modal == DialerModal::Imei) {
      XSetForeground(dpy, gc, theme.spec.bgOverlay);
      XFillRectangle(dpy, pix, gc, 10, 22, kWinWidth - 20, kWinHeight - kSoftbarH - 34);
      XSetForeground(dpy, gc, theme.spec.accent);
      XDrawRectangle(dpy, pix, gc, 10, 22, kWinWidth - 21, kWinHeight - kSoftbarH - 35);

      drawPango(layoutIcon, &colYellow, 18, 28, 24, kIconInfo);
      drawPango(layoutMain, &colYellow, 38, 28, 24, _("Device IMEI (*#06#)"), 184);

      XSetForeground(dpy, gc, theme.spec.divider);
      XFillRectangle(dpy, pix, gc, 16, 54, kWinWidth - 32, 1);

      // Slot 1 IMEI card
      XSetForeground(dpy, gc, theme.spec.bgAltEven);
      XFillRectangle(dpy, pix, gc, 16, 62, kWinWidth - 32, 54);
      XSetForeground(dpy, gc, theme.spec.border);
      XDrawRectangle(dpy, pix, gc, 16, 62, kWinWidth - 33, 53);
      drawPango(layoutSmall, &colBlue, 22, 65, 18, _("IMEI 1 (SIM Slot 1):"));
      drawPango(layoutMain, &colWhite, 22, 85, 24,
                deviceImeis.imei1.empty() ? _("Unavailable") : deviceImeis.imei1,
                kWinWidth - 44);

      // Slot 2 IMEI card
      XSetForeground(dpy, gc, theme.spec.bgAltEven);
      XFillRectangle(dpy, pix, gc, 16, 124, kWinWidth - 32, 54);
      XSetForeground(dpy, gc, theme.spec.border);
      XDrawRectangle(dpy, pix, gc, 16, 124, kWinWidth - 33, 53);
      drawPango(layoutSmall, &colGreen, 22, 127, 18, _("IMEI 2 (SIM Slot 2):"));
      drawPango(layoutMain, &colWhite, 22, 147, 24,
                deviceImeis.imei2.empty() ? _("Unavailable") : deviceImeis.imei2,
                kWinWidth - 44);

      char svBuf[64];
      std::snprintf(svBuf, sizeof(svBuf), _("IMEI SV: %s"),
                    deviceImeis.imeiSv.empty() ? "--" : deviceImeis.imeiSv.c_str());
      drawPango(layoutSmall, &colMuted, 22, 188, 20, svBuf, kWinWidth - 44);

      leftLabel = "";
      centerLabel = _("OK");
      rightLabel = _("Close");
    } else if (modal == DialerModal::Ussd) {
      XSetForeground(dpy, gc, theme.spec.bgOverlay);
      XFillRectangle(dpy, pix, gc, 8, 14, kWinWidth - 16, kWinHeight - kSoftbarH - 22);
      XSetForeground(dpy, gc, theme.spec.accent);
      XDrawRectangle(dpy, pix, gc, 8, 14, kWinWidth - 17, kWinHeight - kSoftbarH - 23);

      char hdrBuf[128];
      std::snprintf(hdrBuf, sizeof(hdrBuf), _("USSD (%s)"), ussdCode.c_str());
      drawPango(layoutMain, &colYellow, 16, 18, 22, hdrBuf, kWinWidth - 32);

      // Response area
      XSetForeground(dpy, gc, theme.spec.bgAltEven);
      XFillRectangle(dpy, pix, gc, 14, 42, kWinWidth - 28, 152);
      XSetForeground(dpy, gc, theme.spec.border);
      XDrawRectangle(dpy, pix, gc, 14, 42, kWinWidth - 29, 151);

      setPangoAutoDirAlign(layoutSmall, ussdResponse, kWinWidth - 40);
      pango_layout_set_wrap(layoutSmall, PANGO_WRAP_WORD_CHAR);
      pango_layout_set_ellipsize(layoutSmall, PANGO_ELLIPSIZE_NONE);
      pango_layout_set_text(layoutSmall, ussdResponse.c_str(),
                            static_cast<int>(ussdResponse.size()));
      int lineCount = pango_layout_get_line_count(layoutSmall);
      int maxVisLines = 7;
      if (ussdScrollLine > std::max(0, lineCount - maxVisLines)) {
        ussdScrollLine = std::max(0, lineCount - maxVisLines);
      }
      bool ussdRtl =
          (pango_layout_get_alignment(layoutSmall) == PANGO_ALIGN_RIGHT);
      XRectangle uClip {16, 44, static_cast<unsigned short>(kWinWidth - 32), 148};
      XSetClipRectangles(dpy, gc, 0, 0, &uClip, 1, YXBanded);
      XftDrawSetClipRectangles(xftDraw, 0, 0, &uClip, 1);
      int curY = 46;
      for (int li = ussdScrollLine;
           li < lineCount && (li - ussdScrollLine) < maxVisLines; ++li) {
        PangoLayoutLine* pl = pango_layout_get_line_readonly(layoutSmall, li);
        if (pl) {
          PangoRectangle ink{}, logical{};
          pango_layout_line_get_pixel_extents(pl, &ink, &logical);
          int drawX = ussdRtl
                          ? (20 + std::max(0, (kWinWidth - 40) - logical.width))
                          : 20;
          pango_xft_render_layout_line(
              xftDraw, &colWhite, pl, drawX * PANGO_SCALE,
              (curY - logical.y) * PANGO_SCALE);
          curY += std::max(18, logical.height + 2);
        }
      }
      XSetClipMask(dpy, gc, None);
      XftDrawSetClip(xftDraw, nullptr);
      restorePangoAlignLeft(layoutSmall);
      pango_layout_set_width(layoutSmall, -1);

      // Reply / Follow-up USSD input box
      drawPango(layoutSmall, ussdSessionActive ? &colGreen : &colMuted,
                16, 198, 18,
                ussdSessionActive ? _("Session active - Reply:") : _("Reply or dial USSD:"));
      XSetForeground(dpy, gc, theme.spec.bgInputFocus);
      XFillRectangle(dpy, pix, gc, 14, 216, kWinWidth - 28, 26);
      XSetForeground(dpy, gc, theme.spec.selBg);
      XDrawRectangle(dpy, pix, gc, 14, 216, kWinWidth - 29, 25);
      drawEditableSingleLine(dpy, pix, gc, xftDraw, layoutMain, &colWhite,
                             &colMuted, 20, 218, kWinWidth - 40, 22,
                             ussdReplyInput, ussdCursor, true,
                             theme.spec.accent);

      if (!ussdReplyInput.empty() || ussdSessionActive) {
        leftLabel = _("Send");
        centerLabel = _("SEND");
        rightLabel = _("Close");
      } else {
        leftLabel = _("Retry");
        centerLabel = _("OK");
        rightLabel = _("Close");
      }
    } else if (modal == DialerModal::SelectSim) {
      XSetForeground(dpy, gc, theme.spec.bgOverlay);
      XFillRectangle(dpy, pix, gc, 12, 34, kWinWidth - 24, 178);
      XSetForeground(dpy, gc, theme.spec.accent);
      XDrawRectangle(dpy, pix, gc, 12, 34, kWinWidth - 25, 177);

      char simHdr[128];
      std::snprintf(simHdr, sizeof(simHdr), _("Select SIM for %s"), ussdCode.c_str());
      drawPango(layoutMain, &colYellow, 20, 40, 24, simHdr, kWinWidth - 40);
      XSetForeground(dpy, gc, theme.spec.divider);
      XFillRectangle(dpy, pix, gc, 18, 66, kWinWidth - 36, 1);

      for (int i = 0; i < 2; ++i) {
        int slotNum = i + 1;
        int ry = 74 + i * 64;
        bool isSel = (simPickIdx == i);
        XSetForeground(dpy, gc, isSel ? theme.spec.selBg : theme.spec.bgAltEven);
        XFillRectangle(dpy, pix, gc, 18, ry, kWinWidth - 36, 56);
        if (isSel) {
          XSetForeground(dpy, gc, theme.spec.accent);
          XFillRectangle(dpy, pix, gc, 18, ry, 4, 56);
        }
        std::string lbl = (slotNum == 1) ? simInfo.slot1Label : simInfo.slot2Label;
        std::string msisdn = (slotNum == 1) ? simInfo.slot1Number : simInfo.slot2Number;
        drawPango(layoutMain, isSel ? &colWhite : &colLight, 28, ry + 6, 22,
                  "[" + std::to_string(slotNum) + "] " + lbl, kWinWidth - 54);
        drawPango(layoutSmall, isSel ? &colYellow : &colMuted, 28, ry + 30, 18,
                  msisdn.empty() ? ((simInfo.preferredSlot == slotNum) ? _("Default SIM") : _("Standby SIM")) : msisdn,
                  kWinWidth - 54);
      }
      leftLabel = _("Send");
      char simPickBuf[32];
      std::snprintf(simPickBuf, sizeof(simPickBuf), _("SIM %d"),
                    (simPickIdx == 1) ? 2 : 1);
      centerLabel = simPickBuf;
      rightLabel = _("Cancel");
    } else if (modal == DialerModal::Options) {
      XSetForeground(dpy, gc, theme.spec.bgOverlay);
      XFillRectangle(dpy, pix, gc, 12, 38, kWinWidth - 24, 190);
      XSetForeground(dpy, gc, theme.spec.accent);
      XDrawRectangle(dpy, pix, gc, 12, 38, kWinWidth - 25, 189);

      drawPango(layoutIcon, &colGreen, 20, 44, 24, kIconShield);
      drawPango(layoutMain, &colYellow, 40, 44, 24, _("Dial Options"), kWinWidth - 52);
      XSetForeground(dpy, gc, theme.spec.divider);
      XFillRectangle(dpy, pix, gc, 18, 70, kWinWidth - 36, 1);

      struct OptItem {
        const char* icon;
        std::string label;
        std::string badge;
        XftColor* badgeCol;
      };
      std::vector<OptItem> opts;
      opts.push_back({kIconLock, _("Blackbox Call"), curTarget.empty() ? "" : _("E2EE"), &colGreen});
      opts.push_back({kIconShield,
                      blackboxArmed ? _("Blackbox Next: ON") : _("Blackbox Next: OFF"),
                      blackboxArmed ? _("ON") : _("OFF"),
                      blackboxArmed ? &colGreen : &colMuted});
      if (!number.empty()) {
        opts.push_back({kIconPhone, _("Toggle + Prefix"), "+", &colYellow});
      }
      opts.push_back({kIconClock, _("Call Log"), "", &colBlue});
      int nOpts = static_cast<int>(opts.size());
      if (optSel >= nOpts) optSel = nOpts - 1;
      if (optSel < 0) optSel = 0;

      for (int i = 0; i < nOpts; ++i) {
        int ry = 76 + i * 36;
        bool isSel = (optSel == i);
        XSetForeground(dpy, gc, isSel ? theme.spec.selBg : theme.spec.bgAltEven);
        XFillRectangle(dpy, pix, gc, 18, ry, kWinWidth - 36, 33);
        if (isSel) {
          XSetForeground(dpy, gc, theme.spec.accent);
          XFillRectangle(dpy, pix, gc, 18, ry, 4, 33);
        }
        int bw = opts[i].badge.empty() ? 0 : pangoWidth(layoutSmall, opts[i].badge);
        drawPango(layoutIcon, opts[i].badgeCol, 24, ry, 33, opts[i].icon);
        drawPango(layoutMain, isSel ? &colWhite : &colLight, 44, ry, 33,
                  opts[i].label, std::max(80, kWinWidth - 68 - bw));
        if (bw > 0) {
          drawPango(layoutSmall, opts[i].badgeCol, kWinWidth - bw - 22, ry, 33,
                    opts[i].badge);
        }
      }
      leftLabel = _("Select");
      centerLabel = _("OK");
      rightLabel = _("Close");
    }

    drawPango(layoutMain, &colLight, 6, sbY + 1, kSoftbarH - 1, leftLabel);
    int cw = pangoWidth(layoutMain, centerLabel);
    drawPango(layoutMain, &colGreen, (kWinWidth - cw) / 2, sbY + 1,
              kSoftbarH - 1, centerLabel);
    int rw = pangoWidth(layoutMain, rightLabel);
    drawPango(layoutMain, &colLight, kWinWidth - rw - 6, sbY + 1,
              kSoftbarH - 1, rightLabel);

    if (visible) {
      bananarchy::publishEditing(dpy, win);
      XCopyArea(dpy, pix, win, gc, 0, 0, kWinWidth, kWinHeight, 0, 0);
      XFlush(dpy);
    }
  };

  // Pre-warm Pango/FreeType/Xrender glyph caches into offscreen Pixmap at startup
  number = "+0123456789*#";
  updateFilter();
  render();
  drawPango(layoutIcon, &colGreen, 0, 0, 20,
            std::string(kIconPhone) + kIconBackspace + kIconClock + kIconUser +
            kIconLock + kIconShield);
  number.clear();
  numCursor = 0;
  updateFilter();
  render();
  XSync(dpy, False);

  auto openImeiModal = [&]() {
    deviceImeis = queryDeviceImeis();
    modal = DialerModal::Imei;
    number.clear();
    numCursor = 0;
    selected = allContacts.empty() ? -1 : 0;
    updateFilter();
    render();
  };

  auto executeUssd = [&](const std::string& codeOrReply, bool isReply,
                         int chosenSim = 0) {
    if (chosenSim == 1 || chosenSim == 2) {
      ussdSimSlot = chosenSim;
    } else if (!isReply) {
      simInfo = queryDualSimInfo(true);
      if (simInfo.dualSimActive) {
        ussdCode = codeOrReply;
        simPickIdx = (simInfo.preferredSlot == 2) ? 1 : 0;
        modal = DialerModal::SelectSim;
        render();
        return;
      }
      ussdSimSlot = (simInfo.primaryGwSlot == 2) ? 2 : 1;
    }
    modal = DialerModal::Ussd;
    if (!isReply || isUssdCode(codeOrReply)) {
      ussdCode = codeOrReply;
    }
    ussdScrollLine = 0;
    char sendBuf[160];
    std::snprintf(sendBuf, sizeof(sendBuf), _("Sending USSD %s [SIM %d]..."),
                  codeOrReply.c_str(), ussdSimSlot);
    ussdResponse = sendBuf;
    ussdReplyInput.clear();
    ussdCursor = 0;
    render();
    ussdResponse = sendModemUssd(codeOrReply, isReply, &ussdSessionActive, ussdSimSlot);
    if (visible) {
      XRaiseWindow(dpy, win);
      grabPluginKeyboard(dpy, win);
    }
    render();
  };

  auto hideWindow = [&](bool drainSoftkeys) {
    if (!visible) {
      return;
    }
    int xfd = ConnectionNumber(dpy);
    if (drainSoftkeys) {
      int64_t drainDeadline = nowMs() + 180;
      while (nowMs() < drainDeadline && querySoftkeysDown(dpy) != 0) {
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
    softkeyPending = 0;
    softkeyDeadlineMs = 0;
    zeroHeld = false;
    blackboxArmed = false;
    if (modal == DialerModal::Ussd && ussdSessionActive) {
      cancelModemUssd();
      ussdSessionActive = false;
    }
    if (modal != DialerModal::Inactive || !number.empty() ||
        selected != (allContacts.empty() ? -1 : 0)) {
      modal = DialerModal::Inactive;
      number.clear();
      selected = allContacts.empty() ? -1 : 0;
      updateFilter();
      render();
      XFlush(dpy);
    }
  };

  auto showWindow = [&](const std::string& arg) {
    if (!visible && (isCallActiveOrRingingFast() ||
                     isPidFileAlive(getRuntimeFile("xcallscreen.pid")))) {
      return;
    }
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    closeOtherPlugins("dialer");
    modal = DialerModal::Inactive;
    bbGlobalMode = readBlackboxGlobalMode();
    bool themeChanged = theme.checkAndReload(
        dpy, screen, visual, cmap, layoutMain, layoutSmall, layoutIcon,
        layoutNum, win);
    std::string cleanArg = normalizePhone(arg);
    if (!visible) {
      openStartMs = nowMs();
      startupIgnoreUntilMs = openStartMs + 70;
      initialSoftkeysReleased = (querySoftkeysDown(dpy) == 0);
      softkeyPending = 0;
      softkeyDeadlineMs = 0;
      zeroHeld = (cleanArg == "0" && isKeycodeDown(dpy, 19));
      zeroPressMs = zeroHeld ? openStartMs : 0;
      visible = true;
      XMapRaised(dpy, win);
      if (cleanArg.empty() && !themeChanged) {
        bananarchy::publishEditing(dpy, win);
        XCopyArea(dpy, pix, win, gc, 0, 0, kWinWidth, kWinHeight, 0, 0);
      }
      grabPluginKeyboard(dpy, win);
      bool reloaded = reloadContactsIfNeeded();
      if (cleanArg == "*#06#") {
        openImeiModal();
      } else if (cleanArg == "*#2684904#" && !isDuressMode()) {
        hideWindow(false);
        if (!sendPluginCommand("engmenu", "OPEN")) {
          runAsyncArgv("dwm-plugin", "engmenu");
        }
        return;
      } else if (!cleanArg.empty() || reloaded || themeChanged || number != cleanArg) {
        number = cleanArg;
        numCursor = number.size();
        selected = number.empty() ? (allContacts.empty() ? -1 : 0) : -1;
        updateFilter();
        render();
      }
      XFlush(dpy);
    } else if (!cleanArg.empty()) {
      XRaiseWindow(dpy, win);
      grabPluginKeyboard(dpy, win);
      if (nowMs() - openStartMs < 40 && number == cleanArg) {
        return;
      }
      number += cleanArg;
      numCursor = number.size();
      selected = -1;
      if (number == "*#06#") {
        openImeiModal();
      } else if (number == "*#2684904#" && !isDuressMode()) {
        number.clear();
        numCursor = 0;
        hideWindow(false);
        if (!sendPluginCommand("engmenu", "OPEN")) {
          runAsyncArgv("dwm-plugin", "engmenu");
        }
      } else {
        updateFilter();
        render();
      }
    }
  };

  if (!isPreload) {
    showWindow(initArg);
  }

  int xfd = ConnectionNumber(dpy);

  auto executeDialOption = [&](int idx) {
    int logIdx = number.empty() ? 2 : 3;
    if (idx == 0) {
      modal = DialerModal::Inactive;
      std::string target = selectActiveNumber();
      if (!target.empty() && target != "*#06#" &&
          !(target == "*#2684904#" && !isDuressMode()) && !isUssdCode(target)) {
        writeSoftkeySuppress(nowMs() + 350);
        placePhoneCall(target, 0, true);
        blackboxArmed = false;
        hideWindow(false);
        return;
      }
      render();
    } else if (idx == 1) {
      blackboxArmed = !blackboxArmed;
      modal = DialerModal::Inactive;
      render();
    } else if (!number.empty() && idx == 2) {
      if (number[0] == '+') {
        number.erase(0, 1);
        if (numCursor > 0) --numCursor;
      } else {
        number = "+" + number;
        ++numCursor;
      }
      selected = -1;
      modal = DialerModal::Inactive;
      updateFilter();
      render();
    } else if (idx == logIdx) {
      modal = DialerModal::Inactive;
      writeSoftkeySuppress(nowMs() + 250);
      hideWindow(false);
      if (!sendPluginCommand("calllog", "OPEN")) {
        runAsyncArgv("xcalllog");
      }
    }
  };

  while (gRunning) {
    // 1. Process any incoming FIFO commands
    for (const std::string& cmd : readFifoLines(fifoFd)) {
      if (cmd == "NOP") {
        continue;
      } else if (cmd == "CLOSE") {
        hideWindow(false);
      } else if (cmd == "OPEN") {
        showWindow("");
      } else if (cmd.rfind("OPEN ", 0) == 0) {
        showWindow(cmd.substr(5));
      } else if (cmd == "OPEN_BB") {
        blackboxArmed = true;
        showWindow("");
      } else if (cmd.rfind("OPEN_BB ", 0) == 0) {
        blackboxArmed = true;
        showWindow(cmd.substr(8));
      } else if (cmd == "RELOAD_THEME") {
        theme.load(dpy, screen, visual, cmap, layoutMain, layoutSmall,
                   layoutIcon, layoutNum, win);
        render();
      } else if (handlePluginCommonFifoCmd(cmd, &theme)) {
        render();
      }
    }

    if (visible && zeroHeld) {
      if (!isKeycodeDown(dpy, 19)) {
        zeroHeld = false;
      } else if (nowMs() - zeroPressMs >= 420) {
        zeroHeld = false;
        if (numCursor > 0 && numCursor <= number.size() &&
            number[numCursor - 1] == '0') {
          number[numCursor - 1] = '+';
          updateFilter();
          render();
        }
      }
    }

    if (visible && !initialSoftkeysReleased && querySoftkeysDown(dpy) == 0) {
      initialSoftkeysReleased = true;
    }

    while (XPending(dpy)) {
      XEvent ev;
      XNextEvent(dpy, &ev);
      if (!visible) {
        continue;
      }
      if (!initialSoftkeysReleased && querySoftkeysDown(dpy) == 0) {
        initialSoftkeysReleased = true;
      }

      if (ev.type == Expose) {
        if (ev.xexpose.count == 0) {
          render();
        }
      } else if (ev.type == VisibilityNotify &&
                 ev.xvisibility.state != VisibilityUnobscured) {
        if (isAnotherPluginActive("dialer")) {
          hideWindow(false);
        } else {
          XRaiseWindow(dpy, win);
          grabPluginKeyboard(dpy, win);
          render();
        }
      } else if (ev.type == KeyRelease) {
        KeySym sym = XLookupKeysym(&ev.xkey, 0);
        if (ev.xkey.keycode == 19 || sym == XK_0) {
          zeroHeld = false;
        }
        if (sym == XK_Menu || sym == XF86XK_KbdLcdMenu1 ||
            sym == XF86XK_Back || sym == XF86XK_KbdLcdMenu2 ||
            ev.xkey.keycode == 135 || ev.xkey.keycode == 166) {
          if (querySoftkeysDown(dpy) == 0) {
            initialSoftkeysReleased = true;
          }
        }
      } else if (ev.type == KeyPress) {
        KeySym sym = XLookupKeysym(&ev.xkey, 0);
        bool isLeftSoft = (sym == XK_Menu || sym == XF86XK_KbdLcdMenu1 ||
                           ev.xkey.keycode == 135);
        bool isRightSoft = (sym == XF86XK_Back || sym == XF86XK_KbdLcdMenu2 ||
                            ev.xkey.keycode == 166);

        if (isLeftSoft || isRightSoft) {
          if (!initialSoftkeysReleased || nowMs() < startupIgnoreUntilMs) {
            continue;
          }
          int which = (isLeftSoft ? 1 : 0) | (isRightSoft ? 2 : 0);
          softkeyPending |= which | querySoftkeysDown(dpy);
          if (softkeyPending == 3) {
            writeSoftkeySuppress(nowMs() + 500);
            hideWindow(false);
            if (!sendPluginCommand("xdrawer", "TOGGLE")) {
              runAsyncArgv("xdrawer");
            }
            break;
          }
          if (softkeyDeadlineMs == 0) {
            softkeyDeadlineMs = nowMs() + 40;
          }
          continue;
        }

        if (isPowerKey(sym, ev.xkey.keycode)) {
          hideWindow(false);
          openPowerMenuFromPlugin(dpy);
          continue;
        }

        char dialCh = mapDialKey(sym, ev.xkey.keycode, ev.xkey.state);

        if (modal == DialerModal::Options) {
          int nOpts = number.empty() ? 3 : 4;
          if (sym == XK_Up || sym == XK_KP_Up) {
            optSel = (optSel + nOpts - 1) % nOpts;
            render();
          } else if (sym == XK_Down || sym == XK_KP_Down) {
            optSel = (optSel + 1) % nOpts;
            render();
          } else if (sym == XK_Return || sym == XK_KP_Enter ||
                     sym == XF86XK_Phone || sym == XF86XK_PickupPhone ||
                     sym == XF86XK_Send) {
            executeDialOption(optSel);
          } else if (dialCh >= '1' && dialCh <= static_cast<char>('0' + nOpts)) {
            executeDialOption(dialCh - '1');
          } else if (sym == XK_Escape || sym == XK_BackSpace) {
            modal = DialerModal::Inactive;
            render();
          }
          continue;
        }

        if (modal == DialerModal::SelectSim) {
          if (dialCh == '1') {
            simPickIdx = 0;
            executeUssd(ussdCode, false, 1);
          } else if (dialCh == '2') {
            simPickIdx = 1;
            executeUssd(ussdCode, false, 2);
          } else if (sym == XK_Up || sym == XK_KP_Up || sym == XK_Down || sym == XK_KP_Down) {
            simPickIdx = 1 - simPickIdx;
            render();
          } else if (sym == XK_Return || sym == XK_KP_Enter ||
                     sym == XF86XK_Phone || sym == XF86XK_PickupPhone ||
                     sym == XF86XK_Send) {
            executeUssd(ussdCode, false, (simPickIdx == 1) ? 2 : 1);
          } else if (sym == XK_Escape || sym == XK_BackSpace) {
            modal = DialerModal::Inactive;
            render();
          }
          continue;
        }

        if (modal == DialerModal::Imei) {
          if (sym == XK_Return || sym == XK_KP_Enter || sym == XK_Escape ||
              sym == XK_BackSpace || sym == XF86XK_Phone ||
              sym == XF86XK_PickupPhone) {
            modal = DialerModal::Inactive;
            render();
          }
          continue;
        }

        if (modal == DialerModal::Ussd) {
          if (sym == XF86XK_AudioRaiseVolume || sym == XF86XK_AudioLowerVolume ||
            sym == XK_Tab) {
          blackboxArmed = !blackboxArmed;
          render();
          continue;
        }

        if (dialCh != '\0') {
            if (TextCursor::insertAt(ussdReplyInput, ussdCursor,
                                     std::string(1, dialCh), 32)) {
              render();
            }
            continue;
          }
          if (sym == XK_Left || sym == XK_KP_Left) {
            TextCursor::moveLeft(ussdReplyInput, ussdCursor);
            render();
            continue;
          }
          if (sym == XK_Right || sym == XK_KP_Right) {
            TextCursor::moveRight(ussdReplyInput, ussdCursor);
            render();
            continue;
          }
          if (sym == XK_Home || sym == XK_KP_Home) {
            TextCursor::moveHome(ussdCursor);
            render();
            continue;
          }
          if (sym == XK_End || sym == XK_KP_End) {
            TextCursor::moveEnd(ussdReplyInput, ussdCursor);
            render();
            continue;
          }
          if (sym == XK_Delete || sym == XK_KP_Delete) {
            if (TextCursor::deleteAt(ussdReplyInput, ussdCursor)) {
              render();
            }
            continue;
          }
          if (sym == XK_BackSpace) {
            if (!ussdReplyInput.empty()) {
              TextCursor::backspaceAt(ussdReplyInput, ussdCursor);
              render();
            } else {
              if (ussdSessionActive) {
                cancelModemUssd();
                ussdSessionActive = false;
              }
              modal = DialerModal::Inactive;
              render();
            }
            continue;
          }
          if (sym == XK_Escape) {
            if (ussdSessionActive) {
              cancelModemUssd();
              ussdSessionActive = false;
            }
            modal = DialerModal::Inactive;
            render();
            continue;
          }
          if (sym == XK_Up || sym == XK_KP_Up) {
            if (ussdScrollLine > 0) {
              --ussdScrollLine;
              render();
            }
            continue;
          }
          if (sym == XK_Down || sym == XK_KP_Down) {
            ++ussdScrollLine;
            render();
            continue;
          }
          if (sym == XK_Return || sym == XK_KP_Enter ||
              sym == XF86XK_Phone || sym == XF86XK_PickupPhone ||
              sym == XF86XK_Send) {
            if (!ussdReplyInput.empty()) {
              if (ussdReplyInput == "*#06#") {
                openImeiModal();
              } else {
                std::string req = ussdReplyInput;
                executeUssd(req, !isUssdCode(req));
              }
            } else if (!ussdSessionActive) {
              modal = DialerModal::Inactive;
              render();
            }
            continue;
          }
          continue;
        }

        if (sym == XF86XK_AudioRaiseVolume || sym == XF86XK_AudioLowerVolume ||
            sym == XK_Tab) {
          blackboxArmed = !blackboxArmed;
          render();
          continue;
        }

        if (dialCh != '\0') {
          if (nowMs() - openStartMs < 40 && number.size() == 1 &&
              number[0] == dialCh) {
            continue;
          }
          TextCursor::insertAt(number, numCursor, std::string(1, dialCh));
          selected = -1;
          if (dialCh == '0') {
            zeroHeld = true;
            zeroPressMs = nowMs();
          } else {
            zeroHeld = false;
          }
          if (number == "*#06#") {
            openImeiModal();
            continue;
          }
          if (number == "*#2684904#" && !isDuressMode()) {
            number.clear();
            numCursor = 0;
            hideWindow(false);
            if (!sendPluginCommand("engmenu", "OPEN")) {
              runAsyncArgv("dwm-plugin", "engmenu");
            }
            continue;
          }
          updateFilter();
          render();
          continue;
        }

        switch (sym) {
          case XK_Escape:
            writeSoftkeySuppress(nowMs() + 300);
            hideWindow(true);
            break;
          case XK_BackSpace:
            if (!number.empty()) {
              if (TextCursor::backspaceAt(number, numCursor)) {
                selected = -1;
                updateFilter();
                render();
              }
            } else {
              hideWindow(true);
            }
            break;
          case XK_Delete:
          case XK_KP_Delete:
            if (TextCursor::deleteAt(number, numCursor)) {
              selected = -1;
              updateFilter();
              render();
            }
            break;
          case XK_Left:
          case XK_KP_Left:
            if (TextCursor::moveLeft(number, numCursor)) {
              render();
            }
            break;
          case XK_Right:
          case XK_KP_Right:
            if (number.empty()) {
              number = "+";
              numCursor = 1;
              selected = -1;
              updateFilter();
              render();
            } else if (TextCursor::moveRight(number, numCursor)) {
              render();
            }
            break;
          case XK_Home:
          case XK_KP_Home:
            TextCursor::moveHome(numCursor);
            render();
            break;
          case XK_End:
          case XK_KP_End:
            TextCursor::moveEnd(number, numCursor);
            render();
            break;
          case XK_Up:
          case XK_KP_Up:
            if (!filtered.empty()) {
              if (selected <= -1) {
                selected = static_cast<int>(filtered.size()) - 1;
              } else if (selected == 0 && !number.empty()) {
                selected = -1;
              } else if (selected == 0) {
                selected = static_cast<int>(filtered.size()) - 1;
              } else {
                --selected;
              }
              render();
            }
            break;
          case XK_Down:
          case XK_KP_Down:
            if (!filtered.empty()) {
              if (selected < 0) {
                selected = 0;
              } else if (selected + 1 < static_cast<int>(filtered.size())) {
                ++selected;
              } else {
                selected = number.empty() ? 0 : -1;
              }
              render();
            }
            break;
          case XK_Return:
          case XK_KP_Enter:
          case XF86XK_Phone:
          case XF86XK_PickupPhone:
          case XF86XK_Send: {
            if (isCallActiveOrRingingFast()) {
              writeSoftkeySuppress(nowMs() + 350);
              placePhoneCall("");
              hideWindow(false);
              break;
            }
            std::string target = selectActiveNumber();
            if (!target.empty()) {
              if (target == "*#06#") {
                openImeiModal();
              } else if (target == "*#2684904#" && !isDuressMode()) {
                number.clear();
                numCursor = 0;
                hideWindow(false);
                if (!sendPluginCommand("engmenu", "OPEN")) {
                  runAsyncArgv("dwm-plugin", "engmenu");
                }
              } else if (isUssdCode(target)) {
                number.clear();
                numCursor = 0;
                selected = allContacts.empty() ? -1 : 0;
                updateFilter();
                executeUssd(target, false);
              } else {
                writeSoftkeySuppress(nowMs() + 350);
                placePhoneCall(target, 0,
                               blackboxArmed && !isEmergencyDialNumber(target));
                blackboxArmed = false;
                hideWindow(false);
              }
            }
            break;
          }
          default:
            break;
        }
      }
    }

    if (visible && softkeyPending != 0 && nowMs() >= softkeyDeadlineMs) {
      int comb = softkeyPending | querySoftkeysDown(dpy);
      softkeyPending = 0;
      softkeyDeadlineMs = 0;
      if (comb == 3) {
        writeSoftkeySuppress(nowMs() + 500);
        hideWindow(false);
        if (!sendPluginCommand("xdrawer", "TOGGLE")) {
          runAsyncArgv("xdrawer");
        }
      } else if (comb == 1) {
        if (modal == DialerModal::Options) {
          executeDialOption(optSel);
        } else if (modal == DialerModal::SelectSim) {
          executeUssd(ussdCode, false, (simPickIdx == 1) ? 2 : 1);
        } else if (modal == DialerModal::Imei) {
          modal = DialerModal::Inactive;
          render();
        } else if (modal == DialerModal::Ussd) {
          if (!ussdReplyInput.empty()) {
            if (ussdReplyInput == "*#06#") {
              openImeiModal();
            } else {
              std::string req = ussdReplyInput;
              executeUssd(req, !isUssdCode(req));
            }
          } else if (!ussdCode.empty()) {
            executeUssd(ussdCode, false);
          }
        } else {
          modal = DialerModal::Options;
          optSel = 0;
          render();
        }
      } else if (comb == 2) {
        if (modal == DialerModal::Options ||
            modal == DialerModal::SelectSim ||
            modal == DialerModal::Imei) {
          modal = DialerModal::Inactive;
          render();
        } else if (modal == DialerModal::Ussd) {
          if (ussdSessionActive) {
            cancelModemUssd();
            ussdSessionActive = false;
          }
          modal = DialerModal::Inactive;
          render();
        } else if (!number.empty()) {
          if (TextCursor::backspaceAt(number, numCursor)) {
            selected = -1;
            updateFilter();
            render();
          }
        } else {
          writeSoftkeySuppress(nowMs() + 350);
          hideWindow(true);
        }
      }
    }

    int timeoutMs = -1;
    if (visible) {
      if (!initialSoftkeysReleased) {
        timeoutMs = 40;
      }
      if (softkeyDeadlineMs > 0) {
        int rem = static_cast<int>(std::max<int64_t>(5, softkeyDeadlineMs - nowMs()));
        timeoutMs = (timeoutMs < 0) ? rem : std::min(timeoutMs, rem);
      }
      if (zeroHeld) {
        int rem = static_cast<int>(std::max<int64_t>(5, 420 - (nowMs() - zeroPressMs)));
        timeoutMs = (timeoutMs < 0) ? rem : std::min(timeoutMs, rem);
      }
    }

    struct pollfd pfds[2] {};
    pfds[0].fd = xfd;
    pfds[0].events = POLLIN;
    pfds[1].fd = fifoFd;
    pfds[1].events = POLLIN;
    ::poll(pfds, (fifoFd >= 0) ? 2 : 1, timeoutMs);
  }

  hideWindow(false);
  if (fifoFd >= 0) {
    ::close(fifoFd);
  }
  ::unlink(getPluginFifoPath("dialer").c_str());
  ::unlink(daemonPidPath.c_str());
  return 0;
}

int dialer_plugin_init(const DwmHostApi* host) {
  if (host && host->spawn_plugin) {
    host->spawn_plugin("dialer", "--preload");
  }
  return 0;
}

int dialer_on_idle_key(const DwmHostApi* host, KeySym keysym,
                       unsigned int keycode, unsigned int state) {
  if (!host || !host->is_idle_desktop || !host->is_idle_desktop()) {
    return 0;
  }
  if (isCallActiveOrRingingFast() || isAnotherPluginActive("dialer")) {
    return 0;
  }
  char ch = mapDialKey(keysym, keycode, state);
  if (ch == '\0') {
    return 0;
  }
  char buf[2] = {ch, '\0'};
  if (host->spawn_plugin) {
    host->spawn_plugin("dialer", buf);
  }
  return 1;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin dwm_plugin_entry = {
  DWM_PLUGIN_API_VERSION,
  "dialer",
  "Keypad-driven dialer with contact & T9 integration (opens on idle 0-9/*/#)",
  dialer_plugin_init,
  nullptr,
  nullptr,
  dialer_on_idle_key,
  nullptr,
  dialer_run_main
};
