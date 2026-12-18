#include "phone_data.h"
#include "plugin_i18n.h"
#include "vcard.h"
#include "../sxmo-dwm/dwm_plugin.h"

#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/Xutil.h>
#include <pango/pangoxft.h>
#include <dirent.h>
#include <poll.h>
#include <sys/stat.h>
#include <clocale>

namespace {

using namespace bananarchy;

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) {
  gRunning = 0;
}

enum class ViewMode {
  List = 0,
  Detail = 1,
  Options = 2,
  Edit = 3,
  PickRecent = 4,
  ConfirmDelete = 5,
  SelectSim = 6,
  PickVcfFile = 7,
  PickVcfDir = 8,
};

struct VcfPickerEntry {
  std::string label;
  std::string path;
  bool isDir = false;
  bool isSelectCurrent = false;
};

inline bool isVcfFileExt(const std::string& nameOrPath) {
  std::string low = toLowerStr(trimStr(nameOrPath));
  if (low.size() >= 4 && low.rfind(".vcf") == low.size() - 4) return true;
  if (low.size() >= 6 && low.rfind(".vcard") == low.size() - 6) return true;
  return false;
}

enum class SimOp {
  ImportAll = 0,
  ExportAll = 1,
  ExportSingle = 2,
};

int runContactsApp(int argc, char** argv) {
  gRunning = 1;
  XSetLocaleModifiers("");

  bool isPreload = false;
  std::string initArg;
  for (int i = 1; i < argc; ++i) {
    if (!argv[i]) continue;
    if (std::strcmp(argv[i], "--preload") == 0) {
      isPreload = true;
    } else if (std::strcmp(argv[i], "newcontact") == 0) {
      if (i + 1 < argc && argv[i + 1]) {
        initArg = std::string("new:") + argv[++i];
      } else {
        initArg = "new:";
      }
    } else if (initArg.empty()) {
      initArg = argv[i];
    }
  }

  std::string daemonPidPath = getPluginDaemonPidPath("contacts");
  std::string activePidPath = getRuntimeFile("xcontacts.pid");

  if (isPluginDaemonAlive("contacts")) {
    if (!isPreload) {
      sendPluginCommand("contacts",
                        initArg.empty() ? "OPEN" : ("OPEN " + initArg));
    }
    return 0;
  }

  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));
  int fifoFd = setupPluginDaemonFifo("contacts");

  struct sigaction sa {};
  sa.sa_handler = handleSignal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);

  NeoWindow neo;
  if (!neo.create("xcontacts", "XContacts", "Contacts")) {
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
  XftColor& colBlue = theme.colBlue;
  XftColor& colRed = theme.colRed;

  ContactBook book;
  std::vector<ContactEntry> filtered;
  std::vector<std::string> recentUnknowns;
  FileStamp contactsStamp;
  FileStamp logStamp;
  bool contactsLoadedOnce = false;

  ViewMode mode = ViewMode::List;
  ViewMode prevModeBeforeEdit = ViewMode::List;
  ViewMode prevModeBeforeSim = ViewMode::List;
  SimOp pendingSimOp = SimOp::ImportAll;
  std::string searchQuery;
  size_t searchCursor = 0;
  int selected = 0;
  int detailSelected = 0;
  int optionSelected = 0;
  int confirmSelected = 0;
  int recentSelected = 0;
  int simSelected = 0;
  int activeGwSlot = 1;
  ViewMode prevModeBeforeVcf = ViewMode::List;
  std::string vcfPickerDir;
  std::vector<VcfPickerEntry> vcfPickerEntries;
  int vcfPickerSel = 0;
  bool vcfExportSingle = false;
  std::string statusMsg;
  bool statusIsError = false;
  const char* statusIcon = kIconCheck;
  int64_t statusUntilMs = 0;

  // Editor state
  bool editIsNew = true;
  std::string editOrigName;
  std::string editOrigNumber;
  std::string editName;
  std::string editNumber;
  size_t editNumCursor = 0;
  int editField = 0; // 0 = Name, 1 = Number, 2 = From Recent, 3 = Save
  PhoneMultiTap nameTap;
  nameTap.titleCaseWords = true;
  bool zeroHeld = false;
  int64_t zeroPressMs = 0;

  bool visible = false;
  int64_t openStartMs = 0;
  int64_t startupIgnoreUntilMs = 0;
  bool initialSoftkeysReleased = true;
  int softkeyPending = 0;
  int64_t softkeyDeadlineMs = 0;

  auto updateFilter = [&]() {
    filtered.clear();
    const auto& all = book.savedContacts();
    if (searchQuery.empty()) {
      filtered = all;
    } else {
      std::string qNorm = normalizePhone(searchQuery);
      std::string qLower = toLowerStr(searchQuery);
      std::vector<ContactEntry> pfxMatches;
      std::vector<ContactEntry> subMatches;
      for (const auto& c : all) {
        bool pfx = (!qLower.empty() && c.lowerName.rfind(qLower, 0) == 0) ||
                   (!qNorm.empty() && c.t9Name.rfind(qNorm, 0) == 0) ||
                   (!qNorm.empty() && c.normNumber.rfind(qNorm, 0) == 0);
        bool sub = pfx ||
                   (!qLower.empty() && c.lowerName.find(qLower) != std::string::npos) ||
                   (!qNorm.empty() && c.t9Name.find(qNorm) != std::string::npos) ||
                   (!qNorm.empty() && c.normNumber.find(qNorm) != std::string::npos);
        if (pfx) {
          pfxMatches.push_back(c);
        } else if (sub) {
          subMatches.push_back(c);
        }
      }
      filtered.insert(filtered.end(), pfxMatches.begin(), pfxMatches.end());
      filtered.insert(filtered.end(), subMatches.begin(), subMatches.end());
    }
    if (selected >= static_cast<int>(filtered.size())) {
      selected = std::max(0, static_cast<int>(filtered.size()) - 1);
    }
  };

  auto reloadContactsIfNeeded = [&](bool force = false) -> bool {
    bool cChanged = contactsStamp.checkAndUpdate(getContactsFilePath());
    bool lChanged = logStamp.checkAndUpdate(getModemLogFilePath());
    if (force || cChanged || lChanged || !contactsLoadedOnce) {
      contactsLoadedOnce = true;
      book.load();
      updateFilter();
      return true;
    }
    return false;
  };

  reloadContactsIfNeeded();

  auto drawPango = [&](PangoLayout* layout, XftColor* color, int x, int y, int h,
                       const std::string& text, int maxW = -1) {
    neo.drawPango(layout, color, x, y, h, text, maxW);
  };

  auto pangoWidth = [&](PangoLayout* layout, const std::string& text) -> int {
    return neo.pangoWidth(layout, text);
  };

  constexpr int kHeaderH = 38;
  constexpr int kSoftbarH = 26;
  constexpr int kListY = kHeaderH;
  constexpr int kListH = kWinHeight - kHeaderH - kSoftbarH;
  constexpr int kVisibleRows = 5;

  auto drawSoftbar = [&](const std::string& leftLabel,
                         const std::string& centerLabel,
                         const std::string& rightLabel,
                         XftColor* centerCol = nullptr) {
    neo.drawSoftbar(leftLabel, centerLabel, rightLabel, centerCol, kSoftbarH);
  };

  auto render = [&]() {
    XSetForeground(dpy, gc, theme.spec.bgMain);
    XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kWinHeight);

    if (mode == ViewMode::List || mode == ViewMode::Options) {
      // Header bar with live search / count
      XSetForeground(dpy, gc, theme.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kHeaderH);
      XSetForeground(dpy, gc, theme.spec.border);
      XFillRectangle(dpy, pix, gc, 0, kHeaderH - 1, kWinWidth, 1);

      if (searchQuery.empty()) {
        drawPango(layoutIcon, &colBlue, 8, 0, kHeaderH, kIconBook);
        char titleBuf[64];
        std::snprintf(titleBuf, sizeof(titleBuf), _("Contacts (%zu)"),
                      book.savedContacts().size());
        std::string title = titleBuf;
        drawPango(layoutMain, &colWhite, 32, 0, kHeaderH, title, 200);
      } else {
        drawPango(layoutIcon, &colYellow, 8, 0, kHeaderH, kIconSearch);
        std::string findLbl = _("Find: ");
        int lblW = measurePangoWidth(layoutMain, findLbl);
        drawPango(layoutMain, &colYellow, 32, 0, kHeaderH, findLbl, 178);
        int qX = 32 + lblW;
        int qW = std::max(30, 210 - qX);
        drawEditableSingleLine(dpy, pix, gc, neo.xftDraw, layoutMain, &colYellow,
                               &colMuted, qX, 0, qW, kHeaderH, searchQuery,
                               searchCursor, true, theme.spec.accent);
        drawPango(layoutIcon, &colMuted, 216, 0, kHeaderH, kIconBackspace);
      }

      if (filtered.empty()) {
        drawPango(layoutIcon, &colMuted, 112, kListY + 46, 24, kIconUser);
        drawPango(layoutMain, &colMuted, 32, kListY + 76, 26,
                  searchQuery.empty() ? _("Phonebook is empty")
                                      : _("No matching contacts"),
                  190);
        drawPango(layoutSmall, &colMuted, 20, kListY + 106, 22,
                  _("Press Options or Enter to add"), 204);
      } else {
        int total = static_cast<int>(filtered.size());
        int scrollOffset = 0;
        if (selected >= kVisibleRows) {
          scrollOffset = selected - kVisibleRows + 1;
        }
        if (scrollOffset > std::max(0, total - kVisibleRows)) {
          scrollOffset = std::max(0, total - kVisibleRows);
        }

        for (int i = 0; i < kVisibleRows; ++i) {
          int idx = scrollOffset + i;
          if (idx >= total) break;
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
          drawPango(layoutIcon, isSel ? &colYellow : &colBlue, 8, ry, rowH,
                    kIconUser);
          drawPango(layoutMain, isSel ? &colWhite : &colLight, 30, ry + 3, 22,
                    c.name, 202);
          drawPango(layoutSmall, isSel ? &colYellow : &colMuted, 30, ry + 24, 19,
                    c.number, 202);
        }

        if (total > kVisibleRows) {
          int sbH = std::max(16, (kListH * kVisibleRows) / total);
          int sbY = kListY +
                    ((kListH - sbH) * scrollOffset) / (total - kVisibleRows);
          XSetForeground(dpy, gc, theme.spec.divider);
          XFillRectangle(dpy, pix, gc, kWinWidth - 3, sbY, 3, sbH);
        }
      }

      if (mode == ViewMode::Options) {
        // Popup options menu overlay
        const char* optLabels[10] = {
          _("New Contact"),
          _("Add from Recent"),
          _("Import from SIM"),
          _("Export to SIM"),
          _("Import vCard (.vcf)"),
          _("Export All (.vcf)"),
          _("Call Contact"),
          _("Send SMS"),
          _("Edit Contact"),
          _("Delete Contact")
        };
        const char* optIcons[10] = {
          kIconPlus,
          kIconClock,
          kIconSim,
          kIconSim,
          kIconFileText,
          kIconCopy,
          kIconPhone,
          kIconSms,
          kIconEdit,
          kIconTrash
        };
        int optIdxMap[10] = {};
        int optCount = 0;
        optIdxMap[optCount++] = 0; // New Contact
        optIdxMap[optCount++] = 1; // Add from Recent
        optIdxMap[optCount++] = 2; // Import from SIM
        if (!filtered.empty() || !book.savedContacts().empty()) {
          optIdxMap[optCount++] = 3; // Export to SIM
        }
        optIdxMap[optCount++] = 4; // Import vCard (.vcf)
        if (!filtered.empty() || !book.savedContacts().empty()) {
          optIdxMap[optCount++] = 5; // Export All (.vcf)
        }
        if (!filtered.empty()) {
          optIdxMap[optCount++] = 6; // Call Contact
          optIdxMap[optCount++] = 7; // Send SMS
          optIdxMap[optCount++] = 8; // Edit Contact
          optIdxMap[optCount++] = 9; // Delete Contact
        }
        if (optionSelected >= optCount) optionSelected = std::max(0, optCount - 1);
        constexpr int kMaxOptVis = 6;
        int visCount = std::min(optCount, kMaxOptVis);
        int optScroll = 0;
        if (optionSelected >= visCount) {
          optScroll = optionSelected - visCount + 1;
        }
        if (optScroll > std::max(0, optCount - visCount)) {
          optScroll = std::max(0, optCount - visCount);
        }
        int menuRowH = 34;
        int menuH = visCount * menuRowH + 4;
        int menuY = kWinHeight - kSoftbarH - menuH;
        XSetForeground(dpy, gc, theme.spec.bgFooter);
        XFillRectangle(dpy, pix, gc, 8, menuY, kWinWidth - 16, menuH);
        XSetForeground(dpy, gc, theme.spec.selBg);
        XDrawRectangle(dpy, pix, gc, 8, menuY, kWinWidth - 17, menuH - 1);

        for (int i = 0; i < visCount; ++i) {
          int idx = optScroll + i;
          if (idx >= optCount) break;
          int actId = optIdxMap[idx];
          int ry = menuY + 2 + i * menuRowH;
          bool isSel = (idx == optionSelected);
          if (isSel) {
            XSetForeground(dpy, gc, theme.spec.selBg);
            XFillRectangle(dpy, pix, gc, 10, ry, kWinWidth - 20, menuRowH);
            XSetForeground(dpy, gc, theme.spec.accent);
            XFillRectangle(dpy, pix, gc, 10, ry, 4, menuRowH);
          }
          XftColor* icCol = (actId == 9) ? &colRed : (isSel ? &colYellow : &colGreen);
          drawPango(layoutIcon, icCol, 18, ry, menuRowH, optIcons[actId]);
          drawPango(layoutMain, isSel ? &colWhite : &colLight, 42, ry, menuRowH,
                    optLabels[actId], 180);
        }
        if (optCount > visCount) {
          int sbH = std::max(14, ((menuH - 4) * visCount) / optCount);
          int sbY = menuY + 2 +
                    (((menuH - 4) - sbH) * optScroll) / (optCount - visCount);
          XSetForeground(dpy, gc, theme.spec.divider);
          XFillRectangle(dpy, pix, gc, kWinWidth - 12, sbY, 2, sbH);
        }
        drawSoftbar(_("Select"), _("OK"), _("Back"), &colYellow);
      } else {
        drawSoftbar(_("Options"), filtered.empty() ? _("New") : _("Open"),
                    searchQuery.empty() ? _("Close") : _("Clear"), &colGreen);
      }
    } else if (mode == ViewMode::Detail) {
      ContactEntry c;
      if (selected >= 0 && selected < static_cast<int>(filtered.size())) {
        c = filtered[selected];
      }
      constexpr int kCardH = 56;
      XSetForeground(dpy, gc, theme.spec.bgInputFocus);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kCardH);
      XSetForeground(dpy, gc, theme.spec.accent);
      XFillRectangle(dpy, pix, gc, 0, 0, 4, kCardH);
      XSetForeground(dpy, gc, theme.spec.selBg);
      XFillRectangle(dpy, pix, gc, 0, kCardH - 2, kWinWidth, 2);

      drawPango(layoutIcon, &colYellow, 10, 6, 24, kIconUser);
      drawPango(layoutMain, &colWhite, 34, 4, 26, c.name, 198);
      drawPango(layoutSmall, &colYellow, 34, 30, 20, c.number, 198);

      const char* actLabels[8] = {
        _("Call Contact"),
        _("Send SMS"),
        _("Read Messages"),
        _("Open in Dialer"),
        _("Copy to SIM"),
        _("Export Contact (.vcf)"),
        _("Edit Contact"),
        _("Delete Contact")
      };
      const char* actIcons[8] = {
        kIconPhone,
        kIconSms,
        kIconList,
        kIconPhoneLog,
        kIconSim,
        kIconCopy,
        kIconEdit,
        kIconTrash
      };
      constexpr int kActCount = 8;
      constexpr int kActVis = 5;
      int actListY = kCardH;
      int actListH = kWinHeight - kCardH - kSoftbarH;
      int scrollOffset = 0;
      if (detailSelected >= kActVis) {
        scrollOffset = detailSelected - kActVis + 1;
      }

      for (int i = 0; i < kActVis; ++i) {
        int idx = scrollOffset + i;
        if (idx >= kActCount) break;
        int ry = actListY + (i * actListH) / kActVis;
        int nextRy = actListY + ((i + 1) * actListH) / kActVis;
        int rowH = nextRy - ry;
        bool isSel = (idx == detailSelected);

        XSetForeground(dpy, gc,
                       isSel ? theme.spec.selBg : ((i % 2 == 0) ? theme.spec.bgAltEven : theme.spec.bgAltOdd));
        XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, rowH);
        if (isSel) {
          XSetForeground(dpy, gc, theme.spec.accent);
          XFillRectangle(dpy, pix, gc, 0, ry, 4, rowH);
        }
        XftColor* icCol =
            (idx == 7) ? &colRed : (isSel ? &colYellow : &colGreen);
        drawPango(layoutIcon, icCol, 10, ry, rowH, actIcons[idx]);
        drawPango(layoutMain,
                  (idx == 7 && !isSel) ? &colRed : (isSel ? &colWhite : &colLight),
                  34, ry, rowH, actLabels[idx], 196);
      }

      drawSoftbar(_("Edit"), _("Select"), _("Back"), &colGreen);
    } else if (mode == ViewMode::Edit) {
      XSetForeground(dpy, gc, theme.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kHeaderH);
      XSetForeground(dpy, gc, theme.spec.border);
      XFillRectangle(dpy, pix, gc, 0, kHeaderH - 1, kWinWidth, 1);

      drawPango(layoutIcon, &colGreen, 8, 0, kHeaderH,
                editIsNew ? kIconPlus : kIconEdit);
      drawPango(layoutMain, &colWhite, 30, 0, kHeaderH,
                editIsNew ? _("New Contact") : _("Edit Contact"), 145);

      std::string modeBadge =
          (editField == 0)
              ? nameTap.modeBadge(isExternalKeyboardActive())
              : "[+0-9]";
      int mw = pangoWidth(layoutSmall, modeBadge);
      drawPango(layoutSmall, &colYellow, kWinWidth - mw - 6, 0, kHeaderH,
                modeBadge);

      // Field 0: Name box (y = 44..108)
      auto drawFieldBox = [&](int y, int h, bool active,
                              const std::string& label,
                              const std::string& val, size_t cursorPos,
                              const char* placeholder,
                              const std::string& extraComposing = "") {
        XSetForeground(dpy, gc, active ? theme.spec.bgInputFocus : theme.spec.bgButton);
        XFillRectangle(dpy, pix, gc, 6, y, kWinWidth - 12, h);
        XSetForeground(dpy, gc, active ? theme.spec.accent : theme.spec.border);
        XDrawRectangle(dpy, pix, gc, 6, y, kWinWidth - 13, h - 1);
        drawPango(layoutSmall, active ? &colYellow : &colMuted, 12, y + 3, 18,
                  label, 214);
        drawEditableSingleLine(dpy, pix, gc, neo.xftDraw, layoutMain, &colWhite,
                               &colMuted, 12, y + 23, 214, 28, val, cursorPos,
                               active, theme.spec.accent,
                               placeholder ? placeholder : "", false, 0,
                               extraComposing);
      };

      std::string nameHdr = nameTap.candidateBarFor(
          editName, _("Name (# Input mode):"), isExternalKeyboardActive());
      std::string nameComp =
          (editField == 0 && nameTap.pinyinComposing && !nameTap.pinyinBuf.empty())
              ? nameTap.pinyinBuf
              : "";
      drawFieldBox(44, 56, editField == 0, nameHdr, editName, nameTap.cursor,
                   _("Type name on keypad..."), nameComp);
      drawFieldBox(106, 56, editField == 1,
                   _("Number (Hold 0 for +):"), editNumber, editNumCursor,
                   _("Enter phone number..."));

      // Button Row 2: Pick from Recent Numbers (y = 168..208)
      auto drawBtnRow = [&](int y, int h, bool active, const char* icon,
                            const char* label, XftColor* icCol) {
        XSetForeground(dpy, gc, active ? theme.spec.selBg : theme.spec.bgButton);
        XFillRectangle(dpy, pix, gc, 6, y, kWinWidth - 12, h);
        if (active) {
          XSetForeground(dpy, gc, theme.spec.accent);
          XFillRectangle(dpy, pix, gc, 6, y, 4, h);
        }
        drawPango(layoutIcon, active ? &colYellow : icCol, 14, y, h, icon);
        drawPango(layoutMain, active ? &colWhite : &colLight, 38, y, h, label,
                  190);
      };

      drawBtnRow(168, 42, editField == 2, kIconClock, _("Use Recent Number"),
                 &colBlue);
      drawBtnRow(216, 44, editField == 3, kIconCheck, _("Save Contact"),
                 &colGreen);

      bool canClearChar =
          (editField == 0 && (!editName.empty() || nameTap.pinyinComposing)) ||
          (editField == 1 && !editNumber.empty());
      drawSoftbar(_("Save"), (editField >= 2) ? _("Select") : _("Next"),
                  canClearChar ? _("Clear") : _("Cancel"), &colGreen);
    } else if (mode == ViewMode::PickRecent) {
      XSetForeground(dpy, gc, theme.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kHeaderH);
      XSetForeground(dpy, gc, theme.spec.border);
      XFillRectangle(dpy, pix, gc, 0, kHeaderH - 1, kWinWidth, 1);
      drawPango(layoutIcon, &colBlue, 8, 0, kHeaderH, kIconClock);
      drawPango(layoutMain, &colWhite, 32, 0, kHeaderH, _("Recent Numbers"), 200);

      if (recentUnknowns.empty()) {
        drawPango(layoutMain, &colMuted, 24, kListY + 70, 28,
                  _("No recent numbers"), 196);
      } else {
        int total = static_cast<int>(recentUnknowns.size());
        int scrollOffset = 0;
        if (recentSelected >= kVisibleRows) {
          scrollOffset = recentSelected - kVisibleRows + 1;
        }
        for (int i = 0; i < kVisibleRows; ++i) {
          int idx = scrollOffset + i;
          if (idx >= total) break;
          int ry = kListY + (i * kListH) / kVisibleRows;
          int nextRy = kListY + ((i + 1) * kListH) / kVisibleRows;
          int rowH = nextRy - ry;
          bool isSel = (idx == recentSelected);
          XSetForeground(dpy, gc,
                         isSel ? theme.spec.selBg : ((i % 2 == 0) ? theme.spec.bgAltEven : theme.spec.bgAltOdd));
          XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, rowH);
          if (isSel) {
            XSetForeground(dpy, gc, theme.spec.accent);
            XFillRectangle(dpy, pix, gc, 0, ry, 4, rowH);
          }
          drawPango(layoutIcon, isSel ? &colYellow : &colGreen, 10, ry, rowH,
                    kIconPhone);
          drawPango(layoutMain, isSel ? &colWhite : &colLight, 34, ry, rowH,
                    recentUnknowns[idx], 198);
        }
      }
      drawSoftbar(_("Use"), _("Select"), _("Back"), &colGreen);
    } else if (mode == ViewMode::ConfirmDelete) {
      XSetForeground(dpy, gc, theme.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kHeaderH);
      drawPango(layoutIcon, &colRed, 8, 0, kHeaderH, kIconTrash);
      drawPango(layoutMain, &colWhite, 32, 0, kHeaderH, _("Delete Contact?"), 200);

      ContactEntry c;
      if (selected >= 0 && selected < static_cast<int>(filtered.size())) {
        c = filtered[selected];
      }
      drawPango(layoutMain, &colWhite, 14, 54, 28, c.name, 212);
      drawPango(layoutSmall, &colYellow, 14, 82, 22, c.number, 212);

      const char* ynLabels[2] = {_("No, keep contact"), _("Yes, delete contact")};
      for (int i = 0; i < 2; ++i) {
        int ry = 130 + i * 50;
        bool isSel = (i == confirmSelected);
        XSetForeground(dpy, gc, isSel ? theme.spec.selBg : theme.spec.bgButton);
        XFillRectangle(dpy, pix, gc, 8, ry, kWinWidth - 16, 44);
        if (isSel) {
          XSetForeground(dpy, gc, theme.spec.accent);
          XFillRectangle(dpy, pix, gc, 8, ry, 4, 44);
        }
        drawPango(layoutIcon, (i == 1) ? &colRed : &colGreen, 16, ry, 44,
                  (i == 1) ? kIconTrash : kIconCheck);
        drawPango(layoutMain, isSel ? &colWhite : &colLight, 40, ry, 44,
                  ynLabels[i], 184);
      }

      drawSoftbar(_("Delete"), _("Select"), _("Cancel"), &colRed);
    } else if (mode == ViewMode::SelectSim) {
      XSetForeground(dpy, gc, theme.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kHeaderH);
      XSetForeground(dpy, gc, theme.spec.border);
      XFillRectangle(dpy, pix, gc, 0, kHeaderH - 1, kWinWidth, 1);
      drawPango(layoutIcon, &colYellow, 8, 0, kHeaderH, kIconSim);
      const char* simTitle =
          (pendingSimOp == SimOp::ImportAll)
              ? _("Import from SIM")
              : ((pendingSimOp == SimOp::ExportSingle) ? _("Copy to SIM")
                                                       : _("Export to SIM"));
      drawPango(layoutMain, &colWhite, 32, 0, kHeaderH, simTitle, 200);

      drawPango(layoutSmall, &colMuted, 12, 48, 22, _("Select SIM card slot:"),
                216);

      for (int i = 0; i < 2; ++i) {
        int slotNum = i + 1;
        int ry = 78 + i * 54;
        bool isSel = (i == simSelected);
        XSetForeground(dpy, gc, isSel ? theme.spec.selBg : theme.spec.bgButton);
        XFillRectangle(dpy, pix, gc, 8, ry, kWinWidth - 16, 46);
        if (isSel) {
          XSetForeground(dpy, gc, theme.spec.accent);
          XFillRectangle(dpy, pix, gc, 8, ry, 4, 46);
        }
        drawPango(layoutIcon, isSel ? &colYellow : &colGreen, 16, ry, 46,
                  kIconSim);
        std::string label =
            std::string(_("SIM")) + " " + std::to_string(slotNum) +
            ((activeGwSlot == slotNum) ? (std::string(" [") + _("Active") + "]") : "");
        drawPango(layoutMain, isSel ? &colWhite : &colLight, 42, ry, 46, label,
                  182);
      }

      drawSoftbar(_("Select"), _("OK"), _("Cancel"), &colGreen);
    } else if (mode == ViewMode::PickVcfFile || mode == ViewMode::PickVcfDir) {
      bool dirsOnly = (mode == ViewMode::PickVcfDir);
      XSetForeground(dpy, gc, theme.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kHeaderH);
      XSetForeground(dpy, gc, theme.spec.border);
      XFillRectangle(dpy, pix, gc, 0, kHeaderH - 1, kWinWidth, 1);
      drawPango(layoutIcon, &colYellow, 8, 0, kHeaderH,
                dirsOnly ? kIconCopy : kIconFileText);
      drawPango(layoutMain, &colWhite, 30, 0, kHeaderH,
                dirsOnly ? (vcfExportSingle ? _("Export Contact Folder")
                                            : _("Export All vCard"))
                         : _("Import vCard (.vcf)"), 204);

      XSetForeground(dpy, gc, theme.spec.bgAltOdd);
      XFillRectangle(dpy, pix, gc, 0, kHeaderH, kWinWidth, 22);
      drawPango(layoutSmall, &colMuted, 8, kHeaderH, 22, vcfPickerDir, 224);

      constexpr int kPickerY = kHeaderH + 22;
      constexpr int kPickerH = kWinHeight - kPickerY - kSoftbarH;
      constexpr int kPickerRowH = 29;
      int maxVis = kPickerH / kPickerRowH;
      int total = static_cast<int>(vcfPickerEntries.size());
      if (vcfPickerSel >= total) vcfPickerSel = std::max(0, total - 1);
      int startIdx = std::clamp(vcfPickerSel - maxVis / 2, 0,
                                std::max(0, total - maxVis));
      if (total == 0) {
        drawPango(layoutMain, &colMuted, 16, kPickerY + 50, 26,
                  dirsOnly ? _("No subfolders") : _("No .vcf files here"), 208);
      } else {
        for (int i = 0; i < maxVis && (startIdx + i) < total; ++i) {
          int idx = startIdx + i;
          const auto& ent = vcfPickerEntries[idx];
          int ry = kPickerY + i * kPickerRowH;
          bool isSel = (idx == vcfPickerSel);
          XSetForeground(dpy, gc,
                         isSel ? theme.spec.selBg : ((i % 2 == 0) ? theme.spec.bgAltEven : theme.spec.bgAltOdd));
          XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, kPickerRowH - 1);
          if (isSel) {
            XSetForeground(dpy, gc, theme.spec.accent);
            XFillRectangle(dpy, pix, gc, 0, ry, 4, kPickerRowH - 1);
          }
          const char* ic = ent.isSelectCurrent
                               ? kIconCheck
                               : (ent.isDir ? kIconFolder : kIconFileText);
          XftColor* icCol = ent.isSelectCurrent ? &colGreen
                                                : (ent.isDir ? &colYellow : &colBlue);
          drawPango(layoutIcon, isSel ? &colWhite : icCol, 8, ry, kPickerRowH - 1, ic);
          drawPango(layoutSmall, isSel ? &colWhite : &colLight, 30, ry, kPickerRowH - 1,
                    ent.label, 202);
        }
      }
      drawSoftbar(dirsOnly ? _("Save Here") : _("Open"),
                  dirsOnly ? _("Select") : _("Import"), _("Cancel"), &colYellow);
    }

    if (!statusMsg.empty() &&
        (mode == ViewMode::List || mode == ViewMode::Detail)) {
      int bannerH = 26;
      int bannerY = kWinHeight - kSoftbarH - bannerH;
      XSetForeground(dpy, gc, theme.spec.bgFooter);
      XFillRectangle(dpy, pix, gc, 0, bannerY, kWinWidth, bannerH);
      XSetForeground(dpy, gc,
                     statusIsError ? colRed.pixel : theme.spec.accent);
      XFillRectangle(dpy, pix, gc, 0, bannerY, kWinWidth, 1);
      drawPango(layoutIcon, statusIsError ? &colRed : &colYellow, 8, bannerY,
                bannerH, statusIcon ? statusIcon : kIconCheck);
      drawPango(layoutSmall, statusIsError ? &colRed : &colWhite, 30, bannerY,
                bannerH, statusMsg, 204);
    }

    if (visible) {
      bananarchy::publishEditing(dpy, win);
      XCopyArea(dpy, pix, win, gc, 0, 0, kWinWidth, kWinHeight, 0, 0);
      XFlush(dpy);
    }
  };

  // Pre-warm Pango/FreeType/Xrender glyph caches into offscreen Pixmap at startup
  drawPango(layoutIcon, &colGreen, 0, 0, 20,
            std::string(kIconBook) + kIconUser + kIconSearch + kIconPlus +
                kIconEdit + kIconTrash + kIconSms + kIconList + kIconCheck +
                kIconPhone + kIconClock + kIconSim + kIconFileText + kIconCopy +
                kIconFolder + kIconBan);
  render();
  XSync(dpy, False);

  auto beginNewContact = [&](const std::string& prefillNumber) {
    prevModeBeforeEdit = mode;
    editIsNew = true;
    editOrigName.clear();
    editOrigNumber.clear();
    editName.clear();
    editNumber = normalizePhone(prefillNumber);
    editNumCursor = editNumber.size();
    editField = 0;
    nameTap.reset("", 0);
    nameTap.titleCaseWords = true;
    mode = ViewMode::Edit;
  };

  auto beginEditContact = [&](const ContactEntry& c) {
    prevModeBeforeEdit = mode;
    editIsNew = false;
    editOrigName = c.name;
    editOrigNumber = c.number;
    editName = c.name;
    editNumber = c.number;
    editNumCursor = editNumber.size();
    editField = 0;
    nameTap.reset(editName, 0);
    nameTap.titleCaseWords = true;
    mode = ViewMode::Edit;
  };

  auto saveEditedContact = [&]() -> bool {
    std::string nm = trimStr(editName);
    std::string num = normalizePhone(editNumber);
    if (nm.empty() || num.empty()) {
      return false;
    }
    if (!book.addOrUpdateContact(editIsNew ? "" : editOrigNumber,
                                 editIsNew ? "" : editOrigName, num, nm)) {
      return false;
    }
    contactsStamp.checkAndUpdate(getContactsFilePath());
    searchQuery.clear();
    searchCursor = 0;
    updateFilter();
    std::string targetLower = toLowerStr(nm);
    for (size_t i = 0; i < filtered.size(); ++i) {
      if (filtered[i].lowerName == targetLower &&
          filtered[i].normNumber == num) {
        selected = static_cast<int>(i);
        break;
      }
    }
    mode = ViewMode::List;
    return true;
  };

  auto setStatus = [&](const std::string& msg, bool isErr, int durationMs = 3500,
                       const char* icon = nullptr) {
    statusMsg = msg;
    statusIsError = isErr;
    statusIcon = icon ? icon : (isErr ? kIconBan : kIconCheck);
    statusUntilMs = (durationMs > 0) ? (nowMs() + durationMs) : 0;
  };

  auto importVcfFromPath = [&](const std::string& rawPath) {
    std::string path = trimStr(rawPath);
    if (isDuressMode()) {
      char resolved[4096];
      std::string duressRoot = kDuressHomeDirPath;
      if (::realpath(path.c_str(), resolved) == nullptr) {
        setStatus(_("vCard unavailable in current mode"), true);
        return;
      }
      std::string r(resolved);
      if (r != duressRoot && r.rfind(duressRoot + "/", 0) != 0) {
        setStatus(_("vCard path outside sandbox"), true);
        return;
      }
      path = r;
    }
    std::vector<vcard::VCardEntry> cards;
    std::string err;
    if (!vcard::parseVcfFile(path, cards, &err)) {
      setStatus(err.empty() ? _("Cannot read vCard file") : err, true);
      return;
    }
    auto items = vcard::flattenVCardContacts(cards);
    if (items.empty()) {
      setStatus(_("No valid phone entries in vCard"), true);
      return;
    }
    ImportStats stats;
    int rc = book.importContactsBatch(items, &stats, false);
    if (rc < 0) {
      setStatus(_("Failed saving contacts"), true);
      return;
    }
    contactsStamp.checkAndUpdate(getContactsFilePath());
    searchQuery.clear();
    searchCursor = 0;
    updateFilter();
    if (stats.imported > 0) {
      char msgBuf[128];
      std::snprintf(msgBuf, sizeof(msgBuf), _("Imported %d"), stats.imported);
      std::string msg = msgBuf;
      if (stats.skippedDuplicate > 0) {
        char dupBuf[64];
        std::snprintf(dupBuf, sizeof(dupBuf), _(" (%d dup)"),
                      stats.skippedDuplicate);
        msg += dupBuf;
      }
      setStatus(msg, false, 3800, kIconCheck);
    } else if (stats.skippedDuplicate > 0) {
      char msgBuf[128];
      std::snprintf(msgBuf, sizeof(msgBuf), _("All %d already saved"),
                    stats.skippedDuplicate);
      setStatus(msgBuf, false, 3200, kIconInfo);
    } else {
      setStatus(_("No valid numbers found"), true);
    }
  };

  auto showWindow = [&](const std::string& arg) {
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    closeOtherPlugins("contacts");
    bool themeChanged = theme.checkAndReload(
        dpy, screen, visual, cmap, layoutMain, layoutSmall, layoutIcon,
        nullptr, win);
    bool openNewMode = (arg.rfind("new:", 0) == 0);
    std::string prefill = openNewMode ? arg.substr(4) : "";
    bool openVcfMode = (!openNewMode && isVcfFileExt(arg));

    if (!visible) {
      openStartMs = nowMs();
      startupIgnoreUntilMs = openStartMs + 90;
      initialSoftkeysReleased = (querySoftkeysDown(dpy) == 0);
      softkeyPending = 0;
      softkeyDeadlineMs = 0;
      zeroHeld = false;
      visible = true;
      XMapRaised(dpy, win);
      if (!openNewMode && !openVcfMode && !themeChanged) {
        bananarchy::publishEditing(dpy, win);
        XCopyArea(dpy, pix, win, gc, 0, 0, kWinWidth, kWinHeight, 0, 0);
      }
      grabPluginKeyboard(dpy, win);
      bool reloaded = reloadContactsIfNeeded();
      if (openNewMode) {
        beginNewContact(prefill);
        render();
      } else if (openVcfMode) {
        mode = ViewMode::List;
        searchQuery.clear();
    searchCursor = 0;
        selected = 0;
        importVcfFromPath(arg);
        render();
      } else if (reloaded || themeChanged || mode != ViewMode::List ||
                 !searchQuery.empty() || selected != 0) {
        mode = ViewMode::List;
        searchQuery.clear();
    searchCursor = 0;
        selected = 0;
        updateFilter();
        render();
      }
      XFlush(dpy);
    } else {
      XRaiseWindow(dpy, win);
      grabPluginKeyboard(dpy, win);
      reloadContactsIfNeeded();
      if (openNewMode) {
        beginNewContact(prefill);
      } else if (openVcfMode) {
        mode = ViewMode::List;
        searchQuery.clear();
    searchCursor = 0;
        selected = 0;
        importVcfFromPath(arg);
      }
      render();
    }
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
    if (mode != ViewMode::List || !searchQuery.empty() || selected != 0) {
      mode = ViewMode::List;
      searchQuery.clear();
    searchCursor = 0;
      selected = 0;
      updateFilter();
      render();
      XFlush(dpy);
    }
  };

  if (!isPreload) {
    showWindow(initArg);
  }

  int xfd = ConnectionNumber(dpy);

  auto sanitizeFilenameStem = [&](const std::string& raw) -> std::string {
    std::string out;
    for (unsigned char c : raw) {
      if (std::isalnum(c)) {
        out.push_back(static_cast<char>(c));
      } else if ((c == ' ' || c == '-' || c == '_') &&
                 (out.empty() || out.back() != '_')) {
        out.push_back('_');
      }
      if (out.size() >= 32) break;
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out.empty() ? "contact" : out;
  };

  auto exportVcfToDir = [&](const std::string& dirPath, bool singleContact) {
    std::string targetDir = trimStr(dirPath);
    if (targetDir.empty()) targetDir = getHomeDir();
    ::mkdir(targetDir.c_str(), 0755);
    if (isDuressMode()) {
      char resolved[4096];
      std::string duressRoot = kDuressHomeDirPath;
      if (::realpath(targetDir.c_str(), resolved) == nullptr) {
        setStatus(_("Export path unavailable"), true);
        return;
      }
      std::string r(resolved);
      if (r != duressRoot && r.rfind(duressRoot + "/", 0) != 0) {
        setStatus(_("Export path outside sandbox"), true);
        return;
      }
      targetDir = r;
    }

    std::vector<ContactEntry> listToExport;
    std::string fileName;
    if (singleContact) {
      if (selected < 0 || selected >= static_cast<int>(filtered.size())) {
        setStatus(_("No contact selected"), true);
        return;
      }
      listToExport.push_back(filtered[selected]);
      fileName = sanitizeFilenameStem(filtered[selected].name) + ".vcf";
    } else {
      listToExport = book.savedContacts();
      std::time_t now = std::time(nullptr);
      struct tm tmNow {};
      localtime_r(&now, &tmNow);
      char buf[48];
      std::strftime(buf, sizeof(buf), "contacts-%Y%m%d.vcf", &tmNow);
      fileName = buf;
    }

    if (listToExport.empty()) {
      setStatus(_("No contacts to export"), true);
      return;
    }
    std::string fullPath =
        (targetDir == "/") ? ("/" + fileName) : (targetDir + "/" + fileName);
    std::string err;
    if (!vcard::writeVcfFileAtomic(fullPath, listToExport, &err)) {
      setStatus(err.empty() ? _("vCard export failed") : err, true);
      return;
    }
    char savedBuf[128];
    std::snprintf(savedBuf, sizeof(savedBuf), _("Saved %s"), fileName.c_str());
    setStatus(savedBuf, false, 3800, kIconCheck);
  };

  auto loadVcfPickerDir = [&](const std::string& rawDir, bool dirsOnly) {
    std::string dir = trimStr(rawDir);
    if (dir.empty() || dir[0] != '/') {
      dir = getHomeDir();
    }
    ::mkdir(dir.c_str(), 0755);
    char resolved[4096];
    if (::realpath(dir.c_str(), resolved) != nullptr) {
      dir = resolved;
    }
    std::string minRoot = "/";
    if (isDuressMode()) {
      minRoot = kDuressHomeDirPath;
      ::mkdir(minRoot.c_str(), 0700);
      if (dir != minRoot && dir.rfind(minRoot + "/", 0) != 0) {
        dir = minRoot;
      }
    }
    vcfPickerDir = dir;
    vcfPickerEntries.clear();

    if (dirsOnly) {
      vcfPickerEntries.push_back({_("[Save in Current Folder]"), dir, true, true});
    }
    if (dir != minRoot && dir != "/") {
      size_t sl = dir.rfind('/');
      std::string parent =
          (sl == 0 || sl == std::string::npos) ? "/" : dir.substr(0, sl);
      vcfPickerEntries.push_back({_(".. (Parent Folder)"), parent, true, false});
    }
    if (!isDuressMode()) {
      std::string home = getHomeDir();
      if (dir == home) {
        for (const char* sub : {"Downloads", "Documents"}) {
          std::string p = home + "/" + sub;
          ::mkdir(p.c_str(), 0755);
        }
        struct stat sdSt {};
        if (::stat("/media/sdcard", &sdSt) == 0 && S_ISDIR(sdSt.st_mode)) {
          vcfPickerEntries.push_back(
              {std::string("[") + _("SD Card") + "] /media/sdcard", "/media/sdcard",
               true, false});
        }
      }
    }

    std::vector<std::string> subDirs;
    std::vector<std::string> vcfFiles;
    DIR* d = ::opendir(dir.c_str());
    if (d) {
      struct dirent* ent;
      while ((ent = ::readdir(d)) != nullptr) {
        std::string nm = ent->d_name;
        if (nm.empty() || nm[0] == '.') continue;
        std::string full = (dir == "/") ? ("/" + nm) : (dir + "/" + nm);
        struct stat st {};
        if (::stat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
          subDirs.push_back(nm);
        } else if (!dirsOnly && S_ISREG(st.st_mode) && isVcfFileExt(nm)) {
          vcfFiles.push_back(nm);
        }
      }
      ::closedir(d);
    }
    auto ciLess = [](const std::string& a, const std::string& b) {
      return toLowerStr(a) < toLowerStr(b);
    };
    std::sort(subDirs.begin(), subDirs.end(), ciLess);
    std::sort(vcfFiles.begin(), vcfFiles.end(), ciLess);
    for (const auto& nm : subDirs) {
      std::string full = (dir == "/") ? ("/" + nm) : (dir + "/" + nm);
      vcfPickerEntries.push_back({nm + "/", full, true, false});
    }
    for (const auto& nm : vcfFiles) {
      std::string full = (dir == "/") ? ("/" + nm) : (dir + "/" + nm);
      vcfPickerEntries.push_back({nm, full, false, false});
    }
    vcfPickerSel = 0;
  };

  auto beginVcfImport = [&]() {
    prevModeBeforeVcf = ViewMode::List;
    loadVcfPickerDir(getHomeDir() + "/Downloads", false);
    if (vcfPickerEntries.size() <= 1) {
      loadVcfPickerDir(getHomeDir(), false);
    }
    mode = ViewMode::PickVcfFile;
    render();
  };

  auto beginVcfExport = [&](bool singleContact) {
    prevModeBeforeVcf = singleContact ? ViewMode::Detail : ViewMode::List;
    vcfExportSingle = singleContact;
    loadVcfPickerDir(getHomeDir() + "/Downloads", true);
    mode = ViewMode::PickVcfDir;
    render();
  };

  auto performSimOperation = [&](int slotNum) {
    mode = (pendingSimOp == SimOp::ExportSingle) ? ViewMode::Detail
                                                 : ViewMode::List;
    if (pendingSimOp == SimOp::ImportAll) {
      char msgBuf[128];
      std::snprintf(msgBuf, sizeof(msgBuf), _("Reading SIM %d contacts..."),
                    slotNum);
      setStatus(msgBuf, false, 0);
      render();

      std::vector<std::pair<std::string, std::string>> rows;
      std::string qErr;
      bool ok = qrtrReadSimContacts(slotNum, rows, qErr);
      if (!ok) {
        int rc = 0;
        std::string out = runCaptureCmd(
            "doas -n /usr/libexec/msm-modem-uim-selection sim-contacts-import " +
                std::to_string(slotNum) + " 2>&1",
            &rc);
        if (visible) {
          XRaiseWindow(dpy, win);
          grabPluginKeyboard(dpy, win);
        }
        if (out.rfind("ERROR:", 0) == 0) {
          std::string err = trimStr(out.substr(6));
          setStatus(err.empty() ? (qErr.empty() ? _("SIM import failed") : qErr)
                                : err,
                    true);
          render();
          return;
        }
        std::stringstream ss(out);
        std::string line;
        while (std::getline(ss, line)) {
          if (!line.empty() && line.back() == '\r') {
            line.pop_back();
          }
          size_t tab = line.find('\t');
          if (tab == std::string::npos) continue;
          std::string num = trimStr(line.substr(0, tab));
          std::string name = trimStr(line.substr(tab + 1));
          if (!num.empty()) {
            rows.push_back({num, name.empty() ? num : name});
          }
        }
      }
      if (rows.empty()) {
        std::snprintf(msgBuf, sizeof(msgBuf), _("No contacts on SIM %d"),
                      slotNum);
        setStatus(msgBuf, false);
      } else {
        int imported = book.importContactsBatch(rows);
        contactsStamp.checkAndUpdate(getContactsFilePath());
        updateFilter();
        if (imported < 0) {
          setStatus(_("Failed to save imported contacts"), true);
        } else {
          std::snprintf(msgBuf, sizeof(msgBuf), _("Imported %d from SIM %d"),
                        imported, slotNum);
          setStatus(msgBuf, false);
        }
      }
      render();
    } else {
      std::vector<std::pair<std::string, std::string>> toExport;
      if (pendingSimOp == SimOp::ExportSingle) {
        if (selected < 0 || selected >= static_cast<int>(filtered.size())) {
          return;
        }
        toExport.push_back({filtered[selected].number, filtered[selected].name});
      } else {
        if (book.savedContacts().empty()) {
          setStatus(_("Phonebook is empty"), true);
          render();
          return;
        }
        for (const auto& c : book.savedContacts()) {
          toExport.push_back({c.number, c.name});
        }
      }

      char msgBuf[128];
      std::snprintf(msgBuf, sizeof(msgBuf), _("Writing to SIM %d..."), slotNum);
      setStatus(msgBuf, false, 0);
      render();

      int exported = 0;
      std::string qErr;
      bool ok = qrtrWriteSimContacts(slotNum, toExport, exported, qErr);
      if (!ok && exported <= 0) {
        std::string srcFile = getContactsFilePath();
        std::string tmpSingle;
        if (pendingSimOp == SimOp::ExportSingle) {
          tmpSingle = "/tmp/sim_single_" + std::to_string(::getpid()) + ".tsv";
          std::ofstream tf(tmpSingle, std::ios::trunc);
          tf << toExport[0].first << "\t" << toExport[0].second << "\n";
          tf.close();
          srcFile = tmpSingle;
        }
        int rc = 0;
        std::string out = runCaptureCmd(
            "doas -n /usr/libexec/msm-modem-uim-selection sim-contacts-export " +
                std::to_string(slotNum) + " " + shellQuote(srcFile) + " 2>&1",
            &rc);
        if (visible) {
          XRaiseWindow(dpy, win);
          grabPluginKeyboard(dpy, win);
        }
        if (!tmpSingle.empty()) {
          ::unlink(tmpSingle.c_str());
        }
        if (out.rfind("ERROR:", 0) == 0) {
          std::string err = trimStr(out.substr(6));
          setStatus(err.empty() ? (qErr.empty() ? _("SIM export failed") : qErr)
                                : err,
                    true);
          render();
          return;
        }
        std::stringstream ss(out);
        std::string line;
        while (std::getline(ss, line)) {
          if (line.rfind("EXPORTED=", 0) == 0) {
            exported = std::atoi(line.c_str() + 9);
          }
        }
      }
      if (exported > 0) {
        if (pendingSimOp == SimOp::ExportSingle) {
          std::snprintf(msgBuf, sizeof(msgBuf), _("Copied contact to SIM %d"),
                        slotNum);
          setStatus(msgBuf, false);
        } else {
          std::snprintf(msgBuf, sizeof(msgBuf), _("Exported %d to SIM %d"),
                        exported, slotNum);
          setStatus(msgBuf, false);
        }
      } else {
        std::snprintf(msgBuf, sizeof(msgBuf), _("SIM %d write failed"), slotNum);
        setStatus(qErr.empty() ? msgBuf : qErr, true);
      }
      render();
    }
  };

  auto beginSimOperation = [&](SimOp op) {
    if (isDuressMode()) {
      setStatus(_("SIM contacts unavailable"), true);
      render();
      return;
    }
    pendingSimOp = op;
    prevModeBeforeSim =
        (op == SimOp::ExportSingle) ? ViewMode::Detail : ViewMode::List;
    std::string st = runCaptureCmd(
        "doas -n /usr/libexec/msm-modem-uim-selection status 2>/dev/null");
    if (visible) {
      XRaiseWindow(dpy, win);
      grabPluginKeyboard(dpy, win);
    }
    bool s1Present = false;
    bool s2Present = false;
    int gwSlot = 1;
    std::stringstream ss(st);
    std::string line;
    while (std::getline(ss, line)) {
      if (!line.empty() && line.back() == '\r') {
        line.pop_back();
      }
      if (line == "SLOT1_STATE=present") {
        s1Present = true;
      } else if (line == "SLOT2_STATE=present") {
        s2Present = true;
      } else if (line.rfind("PRIMARY_GW_SLOT=", 0) == 0) {
        int v = std::atoi(line.c_str() + 16);
        if (v == 1 || v == 2) {
          gwSlot = v;
        }
      }
    }
    activeGwSlot = gwSlot;
    if (s1Present && s2Present) {
      simSelected = (gwSlot == 2) ? 1 : 0;
      mode = ViewMode::SelectSim;
      render();
    } else if (s1Present) {
      performSimOperation(1);
    } else if (s2Present) {
      performSimOperation(2);
    } else {
      mode = prevModeBeforeSim;
      setStatus(_("No SIM card detected"), true);
      render();
    }
  };

  auto executeDetailAction = [&](int actIdx) {
    if (selected < 0 || selected >= static_cast<int>(filtered.size())) {
      return;
    }
    ContactEntry c = filtered[selected];
    switch (actIdx) {
      case 0: // Call Contact
        writeSoftkeySuppress(nowMs() + 350);
        placePhoneCall(c.number);
        hideWindow(false);
        break;
      case 1: // Send SMS
        writeSoftkeySuppress(nowMs() + 350);
        hideWindow(false);
        if (!sendPluginCommand("sms", "OPEN send:" + c.number)) {
          runAsyncArgv("xsms", "sendtextmenu", c.number.c_str());
        }
        break;
      case 2: // Read Messages
        writeSoftkeySuppress(nowMs() + 350);
        hideWindow(false);
        if (!sendPluginCommand("sms", "OPEN thread:" + c.number)) {
          runAsyncArgv("xsms", "tailtextlog", c.number.c_str());
        }
        break;
      case 3: // Open in Dialer
        writeSoftkeySuppress(nowMs() + 300);
        hideWindow(false);
        if (!sendPluginCommand("dialer", "OPEN " + c.number)) {
          runAsyncArgv("xdialer", c.number.c_str());
        }
        break;
      case 4: // Copy to SIM
        beginSimOperation(SimOp::ExportSingle);
        break;
      case 5: // Export Contact (.vcf)
        beginVcfExport(true);
        break;
      case 6: // Edit Contact
        beginEditContact(c);
        render();
        break;
      case 7: // Delete Contact
        confirmSelected = 0;
        mode = ViewMode::ConfirmDelete;
        render();
        break;
    }
  };

  auto executeOptionAction = [&](int optPos) {
    int optIdxMap[10] = {};
    int optCount = 0;
    optIdxMap[optCount++] = 0; // New Contact
    optIdxMap[optCount++] = 1; // Add from Recent
    optIdxMap[optCount++] = 2; // Import from SIM
    if (!filtered.empty() || !book.savedContacts().empty()) {
      optIdxMap[optCount++] = 3; // Export to SIM
    }
    optIdxMap[optCount++] = 4; // Import vCard (.vcf)
    if (!filtered.empty() || !book.savedContacts().empty()) {
      optIdxMap[optCount++] = 5; // Export All (.vcf)
    }
    if (!filtered.empty()) {
      optIdxMap[optCount++] = 6; // Call Contact
      optIdxMap[optCount++] = 7; // Send SMS
      optIdxMap[optCount++] = 8; // Edit Contact
      optIdxMap[optCount++] = 9; // Delete Contact
    }
    if (optPos < 0 || optPos >= optCount) return;
    int actId = optIdxMap[optPos];
    switch (actId) {
      case 0: // New Contact
        beginNewContact(filtered.empty() ? searchQuery : "");
        render();
        break;
      case 1: // Add from Recent
        recentUnknowns = book.unknownRecentNumbers();
        recentSelected = 0;
        beginNewContact("");
        mode = ViewMode::PickRecent;
        render();
        break;
      case 2: // Import from SIM
        beginSimOperation(SimOp::ImportAll);
        break;
      case 3: // Export to SIM
        beginSimOperation(SimOp::ExportAll);
        break;
      case 4: // Import vCard (.vcf)
        beginVcfImport();
        break;
      case 5: // Export All (.vcf)
        beginVcfExport(false);
        break;
      case 6: // Call
        executeDetailAction(0);
        break;
      case 7: // Send SMS
        executeDetailAction(1);
        break;
      case 8: // Edit
        executeDetailAction(6);
        break;
      case 9: // Delete
        executeDetailAction(7);
        break;
    }
  };

  while (gRunning) {
    for (const std::string& cmd : readFifoLines(fifoFd)) {
      if (cmd == "NOP") {
        continue;
      } else if (cmd == "CLOSE") {
        hideWindow(false);
      } else if (cmd == "TOGGLE") {
        if (visible) {
          hideWindow(false);
        } else {
          showWindow("");
        }
      } else if (handlePluginCommonFifoCmd(cmd, &theme)) {
        if (visible) {
          render();
        }
      } else if (cmd == "RELOAD_THEME") {
        theme.load(dpy, screen, visual, cmap, layoutMain, layoutSmall,
                   layoutIcon, nullptr, win);
        reloadContactsIfNeeded(true);
        render();
      } else if (cmd == "OPEN") {
        showWindow("");
      } else if (cmd.rfind("OPEN ", 0) == 0) {
        showWindow(cmd.substr(5));
      }
    }

    if (visible && mode == ViewMode::Edit && editField == 1 && zeroHeld) {
      if (!isKeycodeDown(dpy, 19)) {
        zeroHeld = false;
      } else if (nowMs() - zeroPressMs >= 420) {
        zeroHeld = false;
        if (editNumCursor > 0 && editNumCursor <= editNumber.size() &&
            editNumber[editNumCursor - 1] == '0') {
          editNumber[editNumCursor - 1] = '+';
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
      if (neo.xic && (isExternalKeyboardActive() || ev.type != KeyPress) &&
          ev.type != KeyRelease && XFilterEvent(&ev, None)) {
        continue;
      }
      if (neo.xic && ev.type == KeyPress &&
          (isExternalKeyboardActive() || ev.xkey.keycode == 0)) {
        if (XFilterEvent(&ev, None)) continue;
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
        if (isAnotherPluginActive("contacts")) {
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
        KeySym sym = XLookupKeysym(&ev.xkey, (ev.xkey.state & ShiftMask) ? 1 : 0);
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

        if (sym == XK_Escape) {
          if (mode == ViewMode::List) {
            writeSoftkeySuppress(nowMs() + 300);
            hideWindow(true);
          } else if (mode == ViewMode::PickRecent) {
            mode = ViewMode::Edit;
            render();
          } else {
            mode = ViewMode::List;
            render();
          }
          continue;
        }

        // Handle mode-specific keys
        if (mode == ViewMode::List) {
          char dialCh = mapDialKey(sym, ev.xkey.keycode, ev.xkey.state);
          if (dialCh >= '0' && dialCh <= '9') {
            TextCursor::insertAt(searchQuery, searchCursor, std::string(1, dialCh));
            selected = 0;
            updateFilter();
            render();
            continue;
          }
          if (isExternalKeyboardActive() &&
              !(ev.xkey.state & (ControlMask | Mod1Mask)) &&
              !IsCursorKey(sym) && !IsFunctionKey(sym) &&
              sym != XK_Return && sym != XK_KP_Enter &&
              sym != XK_BackSpace && sym != XK_Delete &&
              sym != XK_Escape && sym != XK_Tab) {
            std::string utf8 = neo.lookupUtf8(&ev.xkey, &sym);
            if (!utf8.empty()) {
              TextCursor::insertAt(searchQuery, searchCursor, utf8);
              selected = 0;
              updateFilter();
              render();
              continue;
            }
          }
          switch (sym) {
            case XK_BackSpace:
              if (!searchQuery.empty()) {
                if (TextCursor::backspaceAt(searchQuery, searchCursor)) {
                  selected = 0;
                  updateFilter();
                  render();
                }
              } else {
                hideWindow(true);
              }
              break;
            case XK_Delete:
            case XK_KP_Delete:
              if (!searchQuery.empty() &&
                  TextCursor::deleteAt(searchQuery, searchCursor)) {
                selected = 0;
                updateFilter();
                render();
              }
              break;
            case XK_Left:
            case XK_KP_Left:
              if (!searchQuery.empty()) {
                TextCursor::moveLeft(searchQuery, searchCursor);
                render();
              }
              break;
            case XK_Right:
            case XK_KP_Right:
              if (!searchQuery.empty()) {
                TextCursor::moveRight(searchQuery, searchCursor);
                render();
              }
              break;
            case XK_Home:
              if (!searchQuery.empty()) {
                TextCursor::moveHome(searchCursor);
                render();
              }
              break;
            case XK_End:
              if (!searchQuery.empty()) {
                TextCursor::moveEnd(searchQuery, searchCursor);
                render();
              }
              break;
            case XK_Up:
            case XK_KP_Up:
              if (!filtered.empty()) {
                selected = (selected <= 0)
                               ? (static_cast<int>(filtered.size()) - 1)
                               : (selected - 1);
                render();
              }
              break;
            case XK_Down:
            case XK_KP_Down:
              if (!filtered.empty()) {
                selected = (selected + 1 >= static_cast<int>(filtered.size()))
                               ? 0
                               : (selected + 1);
                render();
              }
              break;
            case XF86XK_Phone:
            case XF86XK_PickupPhone:
              if (selected >= 0 && selected < static_cast<int>(filtered.size())) {
                std::string target = filtered[selected].number;
                writeSoftkeySuppress(nowMs() + 350);
                placePhoneCall(target);
                hideWindow(false);
              }
              break;
            case XK_Return:
            case XK_KP_Enter:
              if (filtered.empty()) {
                beginNewContact(searchQuery);
              } else {
                detailSelected = 0;
                mode = ViewMode::Detail;
              }
              render();
              break;
            default:
              if (ev.xkey.keycode == 177 && selected >= 0 &&
                  selected < static_cast<int>(filtered.size())) {
                std::string target = filtered[selected].number;
                writeSoftkeySuppress(nowMs() + 350);
                placePhoneCall(target);
                hideWindow(false);
              }
              break;
          }
        } else if (mode == ViewMode::Options) {
          int optCount = 4;
          if (!filtered.empty() || !book.savedContacts().empty()) {
            optCount += 2;
          }
          if (!filtered.empty()) {
            optCount += 4;
          }
          switch (sym) {
            case XK_Up:
            case XK_KP_Up:
              optionSelected =
                  (optionSelected <= 0) ? (optCount - 1) : (optionSelected - 1);
              render();
              break;
            case XK_Down:
            case XK_KP_Down:
              optionSelected =
                  (optionSelected + 1 >= optCount) ? 0 : (optionSelected + 1);
              render();
              break;
            case XK_Return:
            case XK_KP_Enter:
              executeOptionAction(optionSelected);
              break;
            case XK_BackSpace:
              mode = ViewMode::List;
              render();
              break;
            default:
              break;
          }
        } else if (mode == ViewMode::Detail) {
          constexpr int kActCount = 8;
          switch (sym) {
            case XK_Up:
            case XK_KP_Up:
              detailSelected =
                  (detailSelected <= 0) ? (kActCount - 1) : (detailSelected - 1);
              render();
              break;
            case XK_Down:
            case XK_KP_Down:
              detailSelected =
                  (detailSelected + 1 >= kActCount) ? 0 : (detailSelected + 1);
              render();
              break;
            case XK_Return:
            case XK_KP_Enter:
              executeDetailAction(detailSelected);
              break;
            case XF86XK_Phone:
            case XF86XK_PickupPhone:
              executeDetailAction(0);
              break;
            case XK_BackSpace:
            case XK_Left:
            case XK_KP_Left:
              mode = ViewMode::List;
              render();
              break;
            default:
              if (ev.xkey.keycode == 177) {
                executeDetailAction(0);
              }
              break;
          }
        } else if (mode == ViewMode::Edit) {
          char dialCh = mapDialKey(sym, ev.xkey.keycode, ev.xkey.state);
          if (editField == 0) {
            if (((ev.xkey.state & ControlMask) && sym == XK_space) ||
                sym == XK_F8) {
              if (neoui_kbd_layout_count() > 1) {
                nameTap.cycleLayoutInto(editName);
                render();
              }
              continue;
            }
            if (!isExternalKeyboardActive()) {
              if (dialCh == '#') {
                nameTap.cycleModeInto(editName);
                render();
                continue;
              }
              if (dialCh == '*') {
                nameTap.feedKeypadDigitInto(editName, 10);
                render();
                continue;
              }
              if (dialCh >= '0' && dialCh <= '9') {
                nameTap.feedKeypadDigitInto(editName, dialCh - '0');
                render();
                continue;
              }
            }
            if (!(ev.xkey.state & (ControlMask | Mod1Mask)) &&
                !IsCursorKey(sym) && !IsFunctionKey(sym) &&
                sym != XK_Return && sym != XK_KP_Enter &&
                sym != XK_BackSpace && sym != XK_Delete &&
                sym != XK_Escape && sym != XK_Tab &&
                nameTap.feedXKeyEventInto(editName, &ev.xkey, neo.xic, &sym)) {
              render();
              continue;
            }
          } else if (editField == 1) {
            if (dialCh != '\0') {
              TextCursor::insertAt(editNumber, editNumCursor, std::string(1, dialCh));
              if (dialCh == '0') {
                zeroHeld = true;
                zeroPressMs = nowMs();
              } else {
                zeroHeld = false;
              }
              render();
              continue;
            }
          }

          switch (sym) {
            case XK_Up:
            case XK_KP_Up:
              nameTap.commitPinyinInto(editName);
              nameTap.commitTap();
              editField = (editField <= 0) ? 3 : (editField - 1);
              render();
              break;
            case XK_Down:
            case XK_KP_Down:
              nameTap.commitPinyinInto(editName);
              nameTap.commitTap();
              editField = (editField >= 3) ? 0 : (editField + 1);
              render();
              break;
            case XK_BackSpace:
              if (editField == 0 &&
                  (!editName.empty() || nameTap.tapActive ||
                   nameTap.pinyinComposing)) {
                nameTap.backspaceInto(editName);
                render();
              } else if (editField == 1 && !editNumber.empty()) {
                nameTap.commitTap();
                TextCursor::backspaceAt(editNumber, editNumCursor);
                render();
              } else {
                nameTap.commitPinyinInto(editName);
                nameTap.commitTap();
                mode = prevModeBeforeEdit;
                render();
              }
              break;
            case XK_Delete:
            case XK_KP_Delete:
              if (editField == 0) {
                if (nameTap.deleteForwardInto(editName)) render();
              } else if (editField == 1) {
                if (TextCursor::deleteAt(editNumber, editNumCursor)) render();
              }
              break;
            case XK_Left:
            case XK_KP_Left:
              if (editField == 0) {
                if (!nameTap.handleNavWhilePinyinInto(editName, true, false, false)) {
                  nameTap.moveLeftInto(editName);
                }
                render();
              } else if (editField == 1) {
                TextCursor::moveLeft(editNumber, editNumCursor);
                render();
              }
              break;
            case XK_Right:
            case XK_KP_Right:
              if (editField == 0) {
                if (!nameTap.handleNavWhilePinyinInto(editName, false, true, false)) {
                  nameTap.moveRightInto(editName);
                }
                render();
              } else if (editField == 1) {
                if (editNumber.empty()) {
                  editNumber = "+";
                  editNumCursor = 1;
                } else {
                  TextCursor::moveRight(editNumber, editNumCursor);
                }
                render();
              }
              break;
            case XK_Home:
              if (editField == 0) {
                nameTap.moveHomeInto(editName);
                render();
              } else if (editField == 1) {
                TextCursor::moveHome(editNumCursor);
                render();
              }
              break;
            case XK_End:
              if (editField == 0) {
                nameTap.moveEndInto(editName);
                render();
              } else if (editField == 1) {
                TextCursor::moveEnd(editNumber, editNumCursor);
                render();
              }
              break;
            case XK_Return:
            case XK_KP_Enter:
              if (editField == 0 &&
                  nameTap.handleNavWhilePinyinInto(editName, false, false, true)) {
                render();
                break;
              }
              nameTap.commitPinyinInto(editName);
              nameTap.commitTap();
              if (editField == 0) {
                editField = 1;
                render();
              } else if (editField == 1) {
                if (!saveEditedContact()) {
                  editField = editName.empty() ? 0 : 1;
                }
                render();
              } else if (editField == 2) {
                recentUnknowns = book.unknownRecentNumbers();
                recentSelected = 0;
                mode = ViewMode::PickRecent;
                render();
              } else if (editField == 3) {
                if (!saveEditedContact()) {
                  editField = editName.empty() ? 0 : 1;
                }
                render();
              }
              break;
            default:
              break;
          }
        } else if (mode == ViewMode::PickRecent) {
          switch (sym) {
            case XK_Up:
            case XK_KP_Up:
              if (!recentUnknowns.empty()) {
                recentSelected =
                    (recentSelected <= 0)
                        ? (static_cast<int>(recentUnknowns.size()) - 1)
                        : (recentSelected - 1);
                render();
              }
              break;
            case XK_Down:
            case XK_KP_Down:
              if (!recentUnknowns.empty()) {
                recentSelected =
                    (recentSelected + 1 >= static_cast<int>(recentUnknowns.size()))
                        ? 0
                        : (recentSelected + 1);
                render();
              }
              break;
            case XK_Return:
            case XK_KP_Enter:
              if (recentSelected >= 0 &&
                  recentSelected < static_cast<int>(recentUnknowns.size())) {
                editNumber = recentUnknowns[recentSelected];
                editNumCursor = editNumber.size();
                editField = editName.empty() ? 0 : 3;
              }
              mode = ViewMode::Edit;
              render();
              break;
            case XK_BackSpace:
            case XK_Left:
            case XK_KP_Left:
              mode = ViewMode::Edit;
              render();
              break;
            default:
              break;
          }
        } else if (mode == ViewMode::ConfirmDelete) {
          switch (sym) {
            case XK_Up:
            case XK_KP_Up:
            case XK_Down:
            case XK_KP_Down:
              confirmSelected = 1 - confirmSelected;
              render();
              break;
            case XK_Return:
            case XK_KP_Enter:
              if (confirmSelected == 1 && selected >= 0 &&
                  selected < static_cast<int>(filtered.size())) {
                book.deleteContact(filtered[selected].number,
                                   filtered[selected].name);
                contactsStamp.checkAndUpdate(getContactsFilePath());
                updateFilter();
                mode = ViewMode::List;
              } else {
                mode = ViewMode::Detail;
              }
              render();
              break;
            case XK_BackSpace:
              mode = ViewMode::Detail;
              render();
              break;
            default:
              break;
          }
        } else if (mode == ViewMode::SelectSim) {
          switch (sym) {
            case XK_Up:
            case XK_KP_Up:
            case XK_Down:
            case XK_KP_Down:
              simSelected = 1 - simSelected;
              render();
              break;
            case XK_1:
            case XK_KP_1:
              simSelected = 0;
              performSimOperation(1);
              break;
            case XK_2:
            case XK_KP_2:
              simSelected = 1;
              performSimOperation(2);
              break;
            case XK_Return:
            case XK_KP_Enter:
              performSimOperation(simSelected + 1);
              break;
            case XK_BackSpace:
            case XK_Left:
            case XK_KP_Left:
              mode = prevModeBeforeSim;
              render();
              break;
            default:
              break;
          }
        } else if (mode == ViewMode::PickVcfFile || mode == ViewMode::PickVcfDir) {
          bool dirsOnly = (mode == ViewMode::PickVcfDir);
          int total = static_cast<int>(vcfPickerEntries.size());
          switch (sym) {
            case XK_Up:
            case XK_KP_Up:
              if (total > 0) {
                vcfPickerSel = (vcfPickerSel <= 0) ? (total - 1) : (vcfPickerSel - 1);
                render();
              }
              break;
            case XK_Down:
            case XK_KP_Down:
              if (total > 0) {
                vcfPickerSel = (vcfPickerSel + 1 >= total) ? 0 : (vcfPickerSel + 1);
                render();
              }
              break;
            case XK_Return:
            case XK_KP_Enter:
            case XK_Right:
            case XK_KP_Right:
              if (vcfPickerSel >= 0 && vcfPickerSel < total) {
                const auto ent = vcfPickerEntries[vcfPickerSel];
                if (ent.isSelectCurrent) {
                  mode = prevModeBeforeVcf;
                  exportVcfToDir(vcfPickerDir, vcfExportSingle);
                  render();
                } else if (ent.isDir) {
                  loadVcfPickerDir(ent.path, dirsOnly);
                  render();
                } else if (!dirsOnly) {
                  mode = ViewMode::List;
                  importVcfFromPath(ent.path);
                  render();
                }
              }
              break;
            case XK_BackSpace:
            case XK_Left:
            case XK_KP_Left:
              mode = prevModeBeforeVcf;
              render();
              break;
            default:
              break;
          }
        }
      }
    }

    if (visible && !statusMsg.empty() && statusUntilMs > 0 &&
        nowMs() >= statusUntilMs) {
      statusMsg.clear();
      statusUntilMs = 0;
      render();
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
        // Left softkey
        if (mode == ViewMode::List) {
          optionSelected = 0;
          mode = ViewMode::Options;
          render();
        } else if (mode == ViewMode::Options) {
          executeOptionAction(optionSelected);
        } else if (mode == ViewMode::Detail) {
          if (selected >= 0 && selected < static_cast<int>(filtered.size())) {
            beginEditContact(filtered[selected]);
            render();
          }
        } else if (mode == ViewMode::Edit) {
          nameTap.commitPinyinInto(editName);
          nameTap.commitTap();
          if (!saveEditedContact()) {
            editField = editName.empty() ? 0 : 1;
          }
          render();
        } else if (mode == ViewMode::PickRecent) {
          if (recentSelected >= 0 &&
              recentSelected < static_cast<int>(recentUnknowns.size())) {
            editNumber = recentUnknowns[recentSelected];
            editNumCursor = editNumber.size();
            editField = editName.empty() ? 0 : 3;
          }
          mode = ViewMode::Edit;
          render();
        } else if (mode == ViewMode::ConfirmDelete) {
          if (selected >= 0 && selected < static_cast<int>(filtered.size())) {
            book.deleteContact(filtered[selected].number,
                               filtered[selected].name);
            contactsStamp.checkAndUpdate(getContactsFilePath());
            updateFilter();
          }
          mode = ViewMode::List;
          render();
        } else if (mode == ViewMode::SelectSim) {
          performSimOperation(simSelected + 1);
        } else if (mode == ViewMode::PickVcfDir) {
          mode = prevModeBeforeVcf;
          exportVcfToDir(vcfPickerDir, vcfExportSingle);
          render();
        } else if (mode == ViewMode::PickVcfFile) {
          int total = static_cast<int>(vcfPickerEntries.size());
          if (vcfPickerSel >= 0 && vcfPickerSel < total) {
            const auto ent = vcfPickerEntries[vcfPickerSel];
            if (ent.isDir) {
              loadVcfPickerDir(ent.path, false);
            } else {
              mode = ViewMode::List;
              importVcfFromPath(ent.path);
            }
            render();
          }
        }
      } else if (comb == 2) {
        // Right softkey
        if (mode == ViewMode::List) {
          if (!searchQuery.empty()) {
            searchQuery.clear();
    searchCursor = 0;
            selected = 0;
            updateFilter();
            render();
          } else {
            writeSoftkeySuppress(nowMs() + 350);
            hideWindow(true);
          }
        } else if (mode == ViewMode::Options) {
          mode = ViewMode::List;
          render();
        } else if (mode == ViewMode::Detail) {
          mode = ViewMode::List;
          render();
        } else if (mode == ViewMode::Edit) {
          if (editField == 0 &&
              (!editName.empty() || nameTap.tapActive ||
               nameTap.pinyinComposing)) {
            nameTap.backspaceInto(editName);
            render();
          } else if (editField == 1 && !editNumber.empty()) {
            nameTap.commitTap();
            TextCursor::backspaceAt(editNumber, editNumCursor);
            render();
          } else {
            nameTap.commitPinyinInto(editName);
            nameTap.commitTap();
            mode = (prevModeBeforeEdit == ViewMode::Detail) ? ViewMode::Detail
                                                            : ViewMode::List;
            render();
          }
        } else if (mode == ViewMode::PickRecent) {
          mode = ViewMode::Edit;
          render();
        } else if (mode == ViewMode::ConfirmDelete) {
          mode = ViewMode::Detail;
          render();
        } else if (mode == ViewMode::SelectSim) {
          mode = prevModeBeforeSim;
          render();
        } else if (mode == ViewMode::PickVcfFile || mode == ViewMode::PickVcfDir) {
          mode = prevModeBeforeVcf;
          render();
        }
      }
    }

    if (visible && mode == ViewMode::Edit &&
        nameTap.checkTimeoutInto(editName, 850)) {
      render();
    }

    if (visible && !statusMsg.empty() && statusUntilMs > 0 &&
        nowMs() >= statusUntilMs) {
      statusMsg.clear();
      statusUntilMs = 0;
      render();
    }

    int timeoutMs = -1;
    if (visible) {
      if (!initialSoftkeysReleased) {
        timeoutMs = 40;
      }
      if (softkeyDeadlineMs > 0) {
        int rem =
            static_cast<int>(std::max<int64_t>(5, softkeyDeadlineMs - nowMs()));
        timeoutMs = (timeoutMs < 0) ? rem : std::min(timeoutMs, rem);
      }
      if (zeroHeld) {
        int rem = static_cast<int>(std::max<int64_t>(5, 420 - (nowMs() - zeroPressMs)));
        timeoutMs = (timeoutMs < 0) ? rem : std::min(timeoutMs, rem);
      }
      if (mode == ViewMode::Edit && nameTap.tapActive) {
        int rem = static_cast<int>(
            std::max<int64_t>(5, 851 - (nowMs() - nameTap.lastTapMs)));
        timeoutMs = (timeoutMs < 0) ? rem : std::min(timeoutMs, rem);
      }
      if (!statusMsg.empty() && statusUntilMs > 0) {
        int rem = static_cast<int>(std::max<int64_t>(5, statusUntilMs - nowMs()));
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
  ::unlink(getPluginFifoPath("contacts").c_str());
  ::unlink(daemonPidPath.c_str());
  return 0;
}

int contacts_plugin_init(const DwmHostApi* host) {
  if (host && host->spawn_plugin) {
    host->spawn_plugin("contacts", "--preload");
  }
  return 0;
}

int contacts_on_idle_key(const DwmHostApi* host, KeySym keysym,
                         unsigned int keycode, unsigned int state) {
  if (!host || !host->is_idle_desktop || !host->is_idle_desktop() || state != 0) {
    return 0;
  }
  if (isCallActiveOrRingingFast() || isAnotherPluginActive("contacts")) {
    return 0;
  }
  if (keysym == XF86XK_Back || keysym == XF86XK_KbdLcdMenu2 || keycode == 166) {
    if (host->spawn_plugin) {
      host->spawn_plugin("contacts", nullptr);
    }
    return 1;
  }
  return 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin dwm_plugin_entry = {
  DWM_PLUGIN_API_VERSION,
  "contacts",
  "Keypad-driven phonebook & contact manager (opens on idle Right Softkey / Names)",
  contacts_plugin_init,
  nullptr,
  nullptr,
  contacts_on_idle_key,
  nullptr,
  runContactsApp
};
