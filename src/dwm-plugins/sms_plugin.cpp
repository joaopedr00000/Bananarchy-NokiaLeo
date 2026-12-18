#include "phone_data.h"
#include "plugin_i18n.h"
#include "../sxmo-dwm/dwm_plugin.h"

#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/Xutil.h>
#include <pango/pangoxft.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/wait.h>
#include <clocale>
#include <cstdint>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <vector>

namespace {

using namespace bananarchy;

volatile sig_atomic_t gRunning = 1;

// The PangoXft renderer on the target stack only paints the first line of a
// long multiline layout when the whole layout is handed to
// pango_xft_render_layout() in one call. Message bodies are therefore drawn
// line by line with pango_xft_render_layout_line().
constexpr int kMsgScrollStep = 16;
constexpr int kMsgBodyWidth = kWinWidth - 34; // cardW - 16

std::vector<uint32_t> decodeUtf8CodePoints(const std::string& s) {
  std::vector<uint32_t> out;
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    uint32_t cp = 0;
    size_t n = 0;
    if (c < 0x80) {
      cp = c;
      n = 1;
    } else if ((c & 0xE0) == 0xC0) {
      cp = c & 0x1F;
      n = 2;
    } else if ((c & 0xF0) == 0xE0) {
      cp = c & 0x0F;
      n = 3;
    } else if ((c & 0xF8) == 0xF0) {
      cp = c & 0x07;
      n = 4;
    } else {
      ++i;
      continue;
    }
    if (i + n > s.size()) break;
    bool ok = true;
    for (size_t k = 1; k < n; ++k) {
      unsigned char cc = static_cast<unsigned char>(s[i + k]);
      if ((cc & 0xC0) != 0x80) {
        ok = false;
        break;
      }
      cp = (cp << 6) | (cc & 0x3F);
    }
    if (!ok) {
      ++i;
      continue;
    }
    out.push_back(cp);
    i += n;
  }
  return out;
}

struct SmsTextMetrics {
  int units = 0;   // GSM-7 septets or UTF-16 code units
  int parts = 1;   // concatenated SMS parts
  int limit = 160; // capacity of the current number of parts
  bool ucs2 = false;
};

// 3GPP TS 23.038 GSM 7-bit default alphabet and extension table. Any code
// point outside both forces UCS-2 (70 units per part, 67 when concatenated).
SmsTextMetrics smsTextMetrics(const std::string& text) {
  static const std::unordered_set<uint32_t> kBasic = [] {
    std::unordered_set<uint32_t> set;
    for (uint32_t cp : decodeUtf8CodePoints(
             "@\u00a3$\u00a5\u00e8\u00e9\u00f9\u00ec\u00f2\u00c7\n"
             "\u00d8\u00f8\r\u00c5\u00e5"
             "\u0394_\u03a6\u0393\u039b\u03a9\u03a0\u03a8\u03a3\u0398"
             "\u039e\u00c6\u00e6\u00df\u00c9"
             " !\"#\u00a4%&'()*+,-./0123456789:;<=>?"
             "\u00a1ABCDEFGHIJKLMNOPQRSTUVWXYZ\u00c4\u00d6\u00d1\u00dc"
             "\u00a7\u00bfabcdefghijklmnopqrstuvwxyz\u00e4\u00f6\u00f1"
             "\u00fc\u00e0")) {
      set.insert(cp);
    }
    return set;
  }();
  static const std::unordered_set<uint32_t> kExt = [] {
    std::unordered_set<uint32_t> set;
    for (uint32_t cp : decodeUtf8CodePoints("\f^{}\\[~]|\u20ac")) {
      set.insert(cp);
    }
    return set;
  }();

  std::vector<uint32_t> cps = decodeUtf8CodePoints(text);
  bool ucs2 = false;
  int septets = 0;
  for (uint32_t cp : cps) {
    if (kBasic.count(cp)) {
      ++septets;
    } else if (kExt.count(cp)) {
      septets += 2;
    } else {
      ucs2 = true;
      break;
    }
  }

  SmsTextMetrics m;
  m.ucs2 = ucs2;
  if (ucs2) {
    int units = 0;
    for (uint32_t cp : cps) {
      units += (cp > 0xFFFF) ? 2 : 1;
    }
    m.units = units;
    m.parts = units <= 70 ? 1 : (units + 66) / 67;
    m.limit = m.parts == 1 ? 70 : m.parts * 67;
  } else {
    m.units = septets;
    m.parts = septets <= 160 ? 1 : (septets + 152) / 153;
    m.limit = m.parts == 1 ? 160 : m.parts * 153;
  }
  return m;
}

void handleSignal(int) {
  gRunning = 0;
}

enum class ViewMode {
  Threads = 0,
  ThreadView = 1,
  Compose = 2,
  PickContact = 3,
  Options = 4,
  ConfirmDelete = 5,
  Blocklist = 6,
  AddBlock = 7,
  SelectSim = 8,
  ConfirmExit = 9,
};

int runSmsApp(int argc, char** argv) {
  gRunning = 1;
  XSetLocaleModifiers("");

  bool isPreload = false;
  std::string initArg;
  for (int i = 1; i < argc; ++i) {
    if (!argv[i]) continue;
    if (std::strcmp(argv[i], "--preload") == 0) {
      isPreload = true;
    } else if (std::strcmp(argv[i], "sendtextmenu") == 0 ||
               std::strcmp(argv[i], "conversationloop") == 0) {
      if (i + 1 < argc && argv[i + 1]) {
        initArg = std::string("send:") + argv[++i];
      } else {
        initArg = "send:";
      }
    } else if (std::strcmp(argv[i], "tailtextlog") == 0) {
      if (i + 1 < argc && argv[i + 1]) {
        initArg = std::string("thread:") + argv[++i];
      }
    } else if ( std::strcmp(argv[i], "readtextmenu") == 0 ) {
      initArg.clear();
    } else if (initArg.empty()) {
      initArg = argv[i];
    }
  }

  std::string daemonPidPath = getPluginDaemonPidPath("sms");
  std::string activePidPath = getRuntimeFile("xsms.pid");

  if (isPluginDaemonAlive("sms")) {
    if (!isPreload) {
      sendPluginCommand("sms", initArg.empty() ? "OPEN" : ("OPEN " + initArg));
    }
    return 0;
  }

  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));
  int fifoFd = setupPluginDaemonFifo("sms");

  int notifyPipe[2] = {-1, -1};
  if (::pipe(notifyPipe) == 0) {
    ::fcntl(notifyPipe[0], F_SETFL, O_NONBLOCK | O_CLOEXEC);
    ::fcntl(notifyPipe[1], F_SETFL, O_NONBLOCK | O_CLOEXEC);
  }

  struct sigaction sa {};
  sa.sa_handler = handleSignal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);

  NeoWindow neo;
  if (!neo.create("xsms", "XSms", "Messages")) {
    if (fifoFd >= 0) ::close(fifoFd);
    if (notifyPipe[0] >= 0) ::close(notifyPipe[0]);
    if (notifyPipe[1] >= 0) ::close(notifyPipe[1]);
    ::unlink(daemonPidPath.c_str());
    return 1;
  }

  Display* dpy = neo.dpy;
  Window win = neo.win;
  Pixmap pix = neo.pix;
  GC gc = neo.gc;
  XftDraw* xftDraw = neo.xftDraw;
  PluginTheme& pt = neo.theme;
  initPluginI18n(&pt);
  auto& layoutMain = pt.layoutMain;
  auto& layoutSmall = pt.layoutSmall;
  auto& layoutIcon = pt.layoutIcon;
  auto& colWhite = pt.colWhite;
  auto& colLight = pt.colLight;
  auto& colMuted = pt.colMuted;
  auto& colYellow = pt.colYellow;
  auto& colGreen = pt.colGreen;
  auto& colBlue = pt.colBlue;
  auto& colRed = pt.colRed;

  ContactBook book;
  BlockList blockList;
  std::vector<SmsThread> inboxThreads;
  std::vector<SmsThread> spamThreads;
  std::vector<SmsThread> allThreads;
  std::vector<SmsThread> filteredThreads;
  std::vector<SmsMessage> threadMessages;
  std::vector<ContactEntry> pickerContacts;

  FileStamp contactsStamp;
  FileStamp modemLogStamp;
  FileStamp blockFileStamp;
  FileStamp blockLogStamp;
  bool loadedOnce = false;
  bool viewingSpamFolder = false;

  ViewMode mode = ViewMode::Threads;
  ViewMode prevMode = ViewMode::Threads;
  std::string searchQuery;
  size_t searchCursor = 0;
  int selectedThread = 0;
  int selectedMsg = 0;
  int msgScrollPx = 0;  // vertical scroll inside the selected message
  int msgTextH = 0;     // wrapped height of the selected message body
  int msgViewH = 0;     // visible body height inside its card
  int selectedOption = 0;
  int selectedPicker = 0;
  int confirmSelected = 0;
  bool exitToHome = false;
  std::string originalRecipient, originalText;
  int blockSelected = 0;
  int simPickIdx = 0;
  DualSimInfo simInfo;
  std::string addBlockInput;
  size_t blockCursor = 0;

  std::string activeNumber;
  SmsThreadSelection multiSel;
  std::vector<std::string> pendingDeleteNumbers;
  std::string composeRecipient;
  size_t recipientCursor = 0;
  std::string composeText;
  int composeField = 1; // 0 = To, 1 = Message body, 2 = Send button, 3 = Save Draft
  PhoneMultiTap smsTap;
  bool zeroHeld = false;
  int64_t zeroPressMs = 0;

  std::mutex sendMutex;
  bool sendingInProgress = false;
  std::string statusBanner;
  int64_t statusBannerUntilMs = 0;

  bool visible = false;
  int64_t openStartMs = 0;
  int64_t startupIgnoreUntilMs = 0;
  bool initialSoftkeysReleased = true;
  int softkeyPending = 0;
  int64_t softkeyDeadlineMs = 0;

  struct OptionEntry {
    int id;
    std::string icon;
    std::string label;
    bool danger = false;
  };
  std::vector<OptionEntry> optionsList;

  auto updateFilter = [&]() {
    allThreads = viewingSpamFolder ? spamThreads : inboxThreads;
    for (auto& t : allThreads) {
      t.isBlocked = viewingSpamFolder || blockList.isBlocked(t.number);
    }
    if (multiSel.active) {
      multiSel.pruneToExisting(allThreads);
      if (allThreads.empty()) {
        multiSel.clear();
      }
    }
    filteredThreads.clear();
    if (searchQuery.empty()) {
      filteredThreads = allThreads;
    } else {
      std::string qNorm = normalizePhone(searchQuery);
      std::string qLower = toLowerStr(searchQuery);
      for (const auto& t : allThreads) {
        bool match =
            (!qLower.empty() && t.lowerName.find(qLower) != std::string::npos) ||
            (!qNorm.empty() && t.t9Name.find(qNorm) != std::string::npos) ||
            (!qNorm.empty() && t.normNumber.find(qNorm) != std::string::npos) ||
            (!qLower.empty() &&
             toLowerStr(t.lastPreview).find(qLower) != std::string::npos);
        if (match) {
          filteredThreads.push_back(t);
        }
      }
    }
    if (selectedThread >= static_cast<int>(filteredThreads.size())) {
      selectedThread =
          std::max(0, static_cast<int>(filteredThreads.size()) - 1);
    }
  };

  auto reloadAllData = [&](bool force = false) -> bool {
    bool cChanged = contactsStamp.checkAndUpdate(getContactsFilePath());
    bool lChanged = modemLogStamp.checkAndUpdate(getModemLogFilePath());
    bool bChanged = blockFileStamp.checkAndUpdate(getBlockFilePath());
    bool blChanged = blockLogStamp.checkAndUpdate(getBlockedModemLogFilePath());
    if (force || cChanged || lChanged || bChanged || blChanged || !loadedOnce) {
      loadedOnce = true;
      book.load();
      blockList.load();
      inboxThreads = loadSmsThreads(book, getModemLogDirPath());
      spamThreads = loadSmsThreads(book, getBlockDirPath());
      updateFilter();
      if (blockSelected >= static_cast<int>(blockList.entries().size())) {
        blockSelected = std::max(0, static_cast<int>(blockList.entries().size()) - 1);
      }
      if (!activeNumber.empty()) {
        std::string curBase =
            viewingSpamFolder ? getBlockDirPath() : getModemLogDirPath();
        threadMessages = loadSmsThreadMessages(activeNumber, curBase);
        if (selectedMsg >= static_cast<int>(threadMessages.size())) {
          selectedMsg =
              std::max(0, static_cast<int>(threadMessages.size()) - 1);
        }
      }
      return true;
    }
    return false;
  };

  reloadAllData(true);

  auto openThreadView = [&](const std::string& num) {
    std::string curBase =
        viewingSpamFolder ? getBlockDirPath() : getModemLogDirPath();
    activeNumber = resolveCanonicalSmsPeer(num, curBase, &book);
    threadMessages = loadSmsThreadMessages(activeNumber, curBase);
    selectedMsg = std::max(0, static_cast<int>(threadMessages.size()) - 1);
    msgScrollPx = 0;
    mode = ViewMode::ThreadView;
  };

  auto openComposeView = [&](const std::string& num, const std::string& prefill = "") {
    prevMode = mode;
    std::string trimmed = trimStr(num);
    composeRecipient = trimmed.empty() ? "" : resolveCanonicalSmsPeer(trimmed, "", &book);
    recipientCursor = composeRecipient.size();
    if (!prefill.empty()) {
      composeText = prefill;
    } else if (!composeRecipient.empty()) {
      composeText = loadSmsDraft(composeRecipient);
    } else {
      composeText.clear();
    }
    originalRecipient=composeRecipient;
    originalText=composeText;
    composeField = composeRecipient.empty() ? 0 : 1;
    smsTap.reset(composeText, 0);
    smsTap.allowSym = true;
    mode = ViewMode::Compose;
  };

  auto buildOptions = [&]() {
    optionsList.clear();
    char optBuf[96];
    if (mode == ViewMode::Threads && multiSel.active) {
      if (multiSel.count() > 0) {
        std::snprintf(optBuf, sizeof(optBuf), _("Delete Selected (%zu)"),
                      multiSel.count());
        optionsList.push_back({13, kIconTrash, optBuf, true});
      }
      if (!filteredThreads.empty() && !multiSel.allSelected(filteredThreads)) {
        std::snprintf(optBuf, sizeof(optBuf),
                      searchQuery.empty() ? _("Select All (%zu)")
                                          : _("Select Matching (%zu)"),
                      filteredThreads.size());
        optionsList.push_back({14, kIconCheck, optBuf, false});
      }
      if (multiSel.count() > 0) {
        optionsList.push_back({15, kIconCircle, _("Clear Selection"), false});
      }
      optionsList.push_back(
          {16, kIconBackspace, _("Exit Select Mode"), false});
    } else if (mode == ViewMode::Threads) {
      optionsList.push_back({1, kIconPlus, _("New Message"), false});
      if (!filteredThreads.empty()) {
        const auto& selTh = filteredThreads[selectedThread];
        bool isBlk = blockList.isBlocked(selTh.number);
        optionsList.push_back({2, kIconEye, _("Open Conversation"), false});
        optionsList.push_back({3, kIconSend, _("Reply to Selected"), false});
        optionsList.push_back({4, kIconPhone, _("Call Contact"), false});
        if (isBlk || viewingSpamFolder) {
          optionsList.push_back({8, kIconCheck, _("Unblock & Restore"), false});
        } else {
          optionsList.push_back({8, kIconBan, _("Block Number (Spam)"), true});
        }
        optionsList.push_back({5, kIconUser, _("Open in Contacts"), false});
        optionsList.push_back({6, kIconTrash, _("Delete Conversation"), true});
        optionsList.push_back(
            {12, kIconCheck, _("Select Multiple (#)"), false});
      }
      if (viewingSpamFolder) {
        std::snprintf(optBuf, sizeof(optBuf), _("Switch to Inbox (%zu)"),
                      inboxThreads.size());
        optionsList.push_back({9, kIconSms, optBuf, false});
      } else {
        std::snprintf(optBuf, sizeof(optBuf), _("Spam Folder (%zu)"),
                      spamThreads.size());
        optionsList.push_back({9, kIconShield, optBuf, false});
      }
      std::snprintf(optBuf, sizeof(optBuf), _("Manage Blocklist (%zu)"),
                    blockList.entries().size());
      optionsList.push_back({10, kIconBan, optBuf, false});
      optionsList.push_back({11, kIconPlus, _("Block a Number..."), false});
    } else if (mode == ViewMode::ThreadView) {
      bool isBlk = blockList.isBlocked(activeNumber);
      optionsList.push_back({3, kIconSend, _("Reply / Compose"), false});
      optionsList.push_back({4, kIconPhone, _("Call Contact"), false});
      if (!threadMessages.empty()) {
        optionsList.push_back({7, kIconCopy, _("Forward Selected Msg"), false});
      }
      if (isBlk || viewingSpamFolder) {
        optionsList.push_back({8, kIconCheck, _("Unblock & Restore"), false});
      } else {
        optionsList.push_back({8, kIconBan, _("Block Number (Spam)"), true});
      }
      optionsList.push_back({5, kIconUser, _("Save / View Contact"), false});
      optionsList.push_back({6, kIconTrash, _("Delete Conversation"), true});
      std::snprintf(optBuf, sizeof(optBuf), _("Manage Blocklist (%zu)"),
                    blockList.entries().size());
      optionsList.push_back({10, kIconBan, optBuf, false});
    }
    selectedOption = 0;
  };

  auto startAsyncSendSms = [&](const std::string& rawRecipient,
                               const std::string& body,
                               int chosenSim = 0) {
    std::string recipient = resolveCanonicalSmsPeer(normalizePhone(rawRecipient), "", &book);
    if (recipient.empty() || trimStr(body).empty()) {
      statusBanner = _("Set recipient and message");
      statusBannerUntilMs = nowMs() + 2000;
      return;
    }
    if (chosenSim == 0) {
      simInfo = queryDualSimInfo(false);
      if (simInfo.dualSimActive) {
        simPickIdx = (simInfo.preferredSlot == 2) ? 1 : 0;
        mode = ViewMode::SelectSim;
        return;
      }
      chosenSim = simInfo.preferredSlot;
    }
    if (chosenSim != 1 && chosenSim != 2) {
      chosenSim = 1;
    }
    {
      std::lock_guard<std::mutex> lk(sendMutex);
      if (sendingInProgress) {
        return;
      }
      sendingInProgress = true;
    }
    saveSmsDraft(recipient, body);
    char sendBuf[192];
    std::snprintf(sendBuf, sizeof(sendBuf), _("Sending SMS (SIM %d) to %s..."),
                  chosenSim, recipient.c_str());
    statusBanner = sendBuf;
    statusBannerUntilMs = nowMs() + 15000;

    std::string okMsg;
    {
      char doneBuf[96];
      std::snprintf(doneBuf, sizeof(doneBuf), _("SMS Sent (SIM %d)!"),
                    chosenSim);
      okMsg = doneBuf;
    }
    std::string offlineMsg = _("Saved to Sent (modem offline)");

    int writePipe = notifyPipe[1];
    std::thread([recipient, body, chosenSim, okMsg, offlineMsg, writePipe,
                 &sendMutex, &sendingInProgress, &statusBanner,
                 &statusBannerUntilMs]() {
      std::string draftPath =
          getModemLogDirPath() + "/" + recipient + "/draft.txt";
      ContactBook::ensureParentDir(draftPath);
      {
        std::ofstream out(draftPath, std::ios::trunc);
        out << body << "\n";
      }

      std::string simStr = std::to_string(chosenSim);
      int rc = -1;
      pid_t pid = ::fork();
      if (pid == 0) {
        int nullfd = ::open("/dev/null", O_RDWR);
        if (nullfd >= 0) {
          ::dup2(nullfd, STDIN_FILENO);
          ::dup2(nullfd, STDOUT_FILENO);
          ::dup2(nullfd, STDERR_FILENO);
          if (nullfd > 2) ::close(nullfd);
        }
        execlp("sxmo_modemsendsms.sh", "sxmo_modemsendsms.sh",
               "--sim", simStr.c_str(), recipient.c_str(), "-f",
               draftPath.c_str(), static_cast<char*>(nullptr));
        execl("/usr/bin/sxmo_modemsendsms.sh", "sxmo_modemsendsms.sh",
              "--sim", simStr.c_str(), recipient.c_str(), "-f",
              draftPath.c_str(), static_cast<char*>(nullptr));
        _exit(127);
      } else if (pid > 0) {
        int status = 0;
        ::waitpid(pid, &status, 0);
        if (WIFEXITED(status)) {
          rc = WEXITSTATUS(status);
        }
      }

      // If modem send failed (e.g. offline/no SIM), still log locally if user
      // wants local record or keep draft so nothing is lost
      if (rc == 0) {
        removeSmsDraft(recipient);
      } else {
        // Record in local thread log as Sent (or Draft) so conversation is visible
        time_t nowSec = std::time(nullptr);
        struct tm tmNow {};
        localtime_r(&nowSec, &tmNow);
        char tbuf[32];
        std::strftime(tbuf, sizeof(tbuf), "%Y-%m-%dT%H:%M:%S%z", &tmNow);
        std::string smsPath =
            getModemLogDirPath() + "/" + recipient + "/sms.txt";
        ContactBook::ensureParentDir(smsPath);
        std::ofstream smsOut(smsPath, std::ios::app);
        if (smsOut.is_open()) {
          smsOut << "Sent at " << tbuf << ":\n" << body << "\n\n";
        }
        std::ofstream logOut(getModemLogFilePath(), std::ios::app);
        if (logOut.is_open()) {
          logOut << tbuf << "\tsent_txt\t" << recipient << "\t[SIM "
                 << chosenSim << "] " << smsTextMetrics(body).units
                 << " units\n";
        }
        removeSmsDraft(recipient);
      }

      {
        std::lock_guard<std::mutex> lk(sendMutex);
        sendingInProgress = false;
        statusBanner = (rc == 0) ? okMsg : offlineMsg;
        statusBannerUntilMs = nowMs() + 2200;
      }
      if (writePipe >= 0) {
        char c = 'S';
        (void)::write(writePipe, &c, 1);
      }
    }).detach();
  };

  auto drawPango = [&](PangoLayout* layout, XftColor* color, int x, int y, int h,
                       const std::string& text, int maxW = -1) {
    return neo.drawPango(layout, color, x, y, h, text, maxW);
  };

  // pango_xft_render_layout() only paints the first line of a long multiline
  // UTF-8 layout on the target Pango/Xft stack, so every multiline body is
  // drawn one line at a time, clipped to its visible rectangle. yPx is the
  // layout origin and scrollPx is the number of layout pixels hidden above
  // the clip (negative when the layout starts below the clip top).
  auto renderLayoutLines = [&](PangoLayout* layout, XftColor* color, int xPx,
                               int yPx, int clipX, int clipY, int clipW,
                               int clipH, int scrollPx) {
    if (clipW <= 0 || clipH <= 0) {
      return;
    }
    XRectangle clip {
        static_cast<short>(clipX), static_cast<short>(clipY),
        static_cast<unsigned short>(clipW),
        static_cast<unsigned short>(clipH)};
    XftDrawSetClipRectangles(xftDraw, 0, 0, &clip, 1);
    PangoLayoutIter* it = pango_layout_get_iter(layout);
    if (it) {
      do {
        PangoRectangle logical{};
        pango_layout_iter_get_line_extents(it, nullptr, &logical);
        int lineTop = logical.y / PANGO_SCALE;
        int lineBottom = (logical.y + logical.height) / PANGO_SCALE;
        if (lineBottom <= scrollPx) continue;
        if (lineTop >= scrollPx + clipH) break;
        PangoLayoutLine* line = pango_layout_iter_get_line_readonly(it);
        int baseline = pango_layout_iter_get_baseline(it) / PANGO_SCALE;
        int drawX = xPx;
        int layoutW = pango_layout_get_width(layout);
        if (layoutW > 0 &&
            pango_layout_get_alignment(layout) == PANGO_ALIGN_RIGHT) {
          drawX = xPx + std::max(0, (layoutW - logical.width) / PANGO_SCALE);
        }
        pango_xft_render_layout_line(
            xftDraw, color, line, drawX * PANGO_SCALE,
            (yPx + baseline - scrollPx) * PANGO_SCALE);
      } while (pango_layout_iter_next_line(it));
      pango_layout_iter_free(it);
    }
    XftDrawSetClip(xftDraw, nullptr);
  };

  auto drawSoftkeyBar = [&](const std::string& leftLabel,
                            const std::string& centerLabel,
                            const std::string& rightLabel) {
    neo.drawSoftbar(leftLabel, centerLabel, rightLabel, &colWhite);
  };

  auto drawUI = [&]() {
    if (!visible) return;
    pt.checkAndReload();

    XSetForeground(dpy, gc, pt.spec.bgMain);
    XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kWinHeight);

    if (mode == ViewMode::Threads) {
      XSetForeground(dpy, gc, pt.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 38);
      XSetForeground(dpy, gc, pt.spec.border);
      XDrawLine(dpy, pix, gc, 0, 37, kWinWidth, 37);

      if (searchQuery.empty()) {
        if (multiSel.active) {
          drawPango(layoutIcon, viewingSpamFolder ? &colRed : &colYellow, 8, 2,
                    34, kIconCheck);
          std::string hdrTitle =
              viewingSpamFolder ? _("Spam Select") : _("Select Threads");
          drawPango(layoutMain, viewingSpamFolder ? &colRed : &colWhite, 30, 2,
                    34, hdrTitle, 145);
          std::string cnt = std::to_string(multiSel.count()) + "/" +
                            std::to_string(allThreads.size());
          pango_layout_set_width(layoutSmall, -1);
          pango_layout_set_text(layoutSmall, cnt.c_str(),
                                static_cast<int>(cnt.size()));
          int cw = 0, chh = 0;
          pango_layout_get_pixel_size(layoutSmall, &cw, &chh);
          drawPango(layoutSmall,
                    multiSel.count() > 0 ? &colYellow : &colMuted,
                    kWinWidth - cw - 8, 2, 34, cnt);
        } else {
          drawPango(layoutIcon, viewingSpamFolder ? &colRed : &colYellow, 8, 2,
                    34, viewingSpamFolder ? kIconBan : kIconSms);
          std::string hdrTitle =
              viewingSpamFolder ? _("Spam / Blocked") : _("Messages");
          drawPango(layoutMain, viewingSpamFolder ? &colRed : &colWhite, 30, 2,
                    34, hdrTitle, 145);
          std::string cnt = "< [" + std::to_string(allThreads.size()) + "] >";
          pango_layout_set_width(layoutSmall, -1);
          pango_layout_set_text(layoutSmall, cnt.c_str(),
                                static_cast<int>(cnt.size()));
          int cw = 0, chh = 0;
          pango_layout_get_pixel_size(layoutSmall, &cw, &chh);
          drawPango(layoutSmall, &colMuted, kWinWidth - cw - 8, 2, 34, cnt);
        }
      } else {
        drawPango(layoutIcon, &colBlue, 8, 2, 34, kIconSearch);
        drawEditableSingleLine(dpy, pix, gc, xftDraw, layoutMain, &colYellow,
                               &colMuted, 30, 2, multiSel.active ? 145 : 155,
                               34, searchQuery, searchCursor, true,
                               pt.spec.accentAlt);
        std::string cnt;
        if (multiSel.active) {
          char sb[48];
          std::snprintf(sb, sizeof(sb), _("%zu sel"), multiSel.count());
          cnt = sb;
        } else {
          cnt = std::to_string(filteredThreads.size());
        }
        pango_layout_set_width(layoutSmall, -1);
        pango_layout_set_text(layoutSmall, cnt.c_str(),
                              static_cast<int>(cnt.size()));
        int cw = 0, chh = 0;
        pango_layout_get_pixel_size(layoutSmall, &cw, &chh);
        drawPango(layoutSmall,
                  (multiSel.active && multiSel.count() > 0) ? &colYellow
                                                            : &colMuted,
                  kWinWidth - cw - 8, 2, 34, cnt);
      }

      const int listY = 38;
      const int rowH = 38;
      const int visibleRows = 6;

      if (filteredThreads.empty()) {
        drawPango(layoutMain, &colMuted, 16, 110, 24,
                  searchQuery.empty()
                      ? (viewingSpamFolder ? _("No blocked messages")
                                           : _("No messages yet"))
                      : _("No matches"),
                  208);
        std::string emptyHint =
            (multiSel.active && !searchQuery.empty())
                ? _("Right Softkey: Clear filter")
                : (viewingSpamFolder ? _("Left/Right: Switch to Inbox")
                                     : _("Left Softkey: Options / Blocklist"));
        drawPango(layoutSmall, &colBlue, 16, 138, 20, emptyHint, 208);
      } else {
        int scroll = 0;
        if (selectedThread >= visibleRows) {
          scroll = selectedThread - visibleRows + 1;
        }
        for (int i = 0; i < visibleRows; ++i) {
          int idx = scroll + i;
          if (idx >= static_cast<int>(filteredThreads.size())) break;
          const auto& th = filteredThreads[idx];
          int ry = listY + i * rowH;
          bool isSel = (idx == selectedThread);
          bool isMarked = multiSel.active && multiSel.isSelected(th.number);

          if (isSel) {
            XSetForeground(dpy, gc, pt.spec.selBg);
            XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, rowH - 1);
            XSetForeground(dpy, gc, pt.spec.accentAlt);
            XDrawLine(dpy, pix, gc, 0, ry, kWinWidth, ry);
          } else {
            XSetForeground(dpy, gc,
                           (i % 2 == 0) ? pt.spec.bgAltEven : pt.spec.bgAltOdd);
            XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, rowH - 1);
          }
          if (isMarked) {
            XSetForeground(dpy, gc, pt.spec.accent);
            XFillRectangle(dpy, pix, gc, 0, ry, 3, rowH - 1);
          }

          const char* ic =
              multiSel.active
                  ? (isMarked ? kIconCheck : kIconCircle)
                  : (th.isBlocked
                         ? kIconBan
                         : (th.hasDraft ? kIconEdit
                                        : (th.lastIncoming ? kIconInCall
                                                           : kIconOutCall)));
          XftColor* icCol =
              multiSel.active
                  ? (isMarked ? &colGreen : &colMuted)
                  : (th.isBlocked
                         ? &colRed
                         : (th.hasDraft ? &colYellow
                                        : (th.lastIncoming ? &colGreen
                                                           : &colBlue)));
          drawPango(layoutIcon, icCol, 6, ry + 1, 20, ic);

          std::string title =
              th.contactName.empty() ? th.number : th.contactName;
          XftColor* titleCol =
              th.isBlocked ? &colRed : (isMarked ? &colYellow : &colWhite);
          drawPango(layoutMain, titleCol, 26, ry + 1, 20, title, 128);

          if (!th.lastDisplayTime.empty()) {
            pango_layout_set_width(layoutSmall, -1);
            pango_layout_set_text(layoutSmall, th.lastDisplayTime.c_str(),
                                  static_cast<int>(th.lastDisplayTime.size()));
            int tw = 0, thh = 0;
            pango_layout_get_pixel_size(layoutSmall, &tw, &thh);
            drawPango(layoutSmall, isSel ? &colLight : &colMuted,
                      kWinWidth - tw - 6, ry + 2, 18, th.lastDisplayTime);
          }

          drawPango(layoutSmall, isSel ? &colLight : &colMuted, 26, ry + 20, 16,
                    th.lastPreview, 206);
        }
      }

      if (multiSel.active) {
        std::string centerLbl;
        if (!filteredThreads.empty()) {
          centerLbl = multiSel.isSelected(filteredThreads[selectedThread].number)
                          ? _("Unmark")
                          : _("Mark");
        }
        drawSoftkeyBar(_("Options"), centerLbl,
                       searchQuery.empty() ? _("Cancel") : _("Clear"));
      } else {
        drawSoftkeyBar(_("Options"),
                       filteredThreads.empty() ? _("New SMS") : _("Open"),
                       searchQuery.empty() ? _("Close") : _("Clear"));
      }

    } else if (mode == ViewMode::ThreadView) {
      XSetForeground(dpy, gc, pt.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 36);
      XSetForeground(dpy, gc, pt.spec.border);
      XDrawLine(dpy, pix, gc, 0, 35, kWinWidth, 35);

      std::string cname = book.resolveName(activeNumber);
      std::string title = cname.empty() ? activeNumber : cname;
      drawPango(layoutIcon, &colYellow, 6, 1, 18, kIconSms);
      drawPango(layoutMain, &colWhite, 26, 0, 20, title, 160);
      std::string sub = activeNumber;
      if (cname.empty()) {
        char mBuf[48];
        std::snprintf(mBuf, sizeof(mBuf), _("%zu msgs"), threadMessages.size());
        sub = mBuf;
      }
      drawPango(layoutSmall, &colMuted, 26, 19, 15, sub, 204);

      if (threadMessages.empty()) {
        drawPango(layoutMain, &colMuted, 16, 110, 24, _("No messages in thread"),
                  208);
        drawPango(layoutSmall, &colBlue, 16, 138, 20,
                  _("Press OK to write a message"), 208);
      } else {
        // Measure and render message cards from bottom up or around selectedMsg
        const int areaTop = 38;
        const int areaBot = kWinHeight - 28;
        const int areaH = areaBot - areaTop;

        struct CardGeom {
          int idx;
          int h;
          int bodyH;
          std::string header;
          std::string body;
          bool incoming;
        };
        std::vector<CardGeom> cards;
        cards.reserve(threadMessages.size());

        for (size_t i = 0; i < threadMessages.size(); ++i) {
          const auto& m = threadMessages[i];
          CardGeom cg;
          cg.idx = static_cast<int>(i);
          cg.incoming = m.incoming;
          cg.header = std::string(m.incoming ? _("Recv") : _("Sent")) + " " +
                      m.displayTime;
          cg.body = m.text;

          pango_layout_set_auto_dir(layoutSmall, TRUE);
          pango_layout_set_width(layoutSmall, kMsgBodyWidth * PANGO_SCALE);
          pango_layout_set_wrap(layoutSmall, PANGO_WRAP_WORD_CHAR);
          pango_layout_set_ellipsize(layoutSmall, PANGO_ELLIPSIZE_NONE);
          pango_layout_set_text(layoutSmall, cg.body.c_str(),
                                static_cast<int>(cg.body.size()));
          int bw = 0, bh = 0;
          pango_layout_get_pixel_size(layoutSmall, &bw, &bh);
          cg.bodyH = bh;
          cg.h = std::max(38, bh + 22);
          cards.push_back(cg);
        }

        // Determine visible slice ending at selectedMsg (or covering selectedMsg)
        int endIdx = std::clamp(selectedMsg, 0,
                                static_cast<int>(cards.size()) - 1);
        int startIdx = endIdx;
        int usedH = cards[endIdx].h;
        while (startIdx > 0 && usedH + cards[startIdx - 1].h + 4 <= areaH) {
          --startIdx;
          usedH += cards[startIdx].h + 4;
        }
        while (endIdx + 1 < static_cast<int>(cards.size()) &&
               usedH + cards[endIdx + 1].h + 4 <= areaH) {
          ++endIdx;
          usedH += cards[endIdx].h + 4;
        }

        int curY = areaTop + 2;
        for (int i = startIdx; i <= endIdx; ++i) {
          const auto& cg = cards[i];
          bool isSel = (cg.idx == selectedMsg);
          int cardX = cg.incoming ? 4 : 14;
          int cardW = kWinWidth - 18;
          int cardH = std::min(cg.h, areaH - 4);

          unsigned long bg = isSel
                                 ? pt.spec.bgInputFocus
                                 : (cg.incoming ? pt.spec.bgBubbleIn
                                                : pt.spec.bgBubbleOut);
          XSetForeground(dpy, gc, bg);
          XFillRectangle(dpy, pix, gc, cardX, curY, cardW, cardH);

          unsigned long accent =
              cg.incoming ? pt.spec.success : pt.spec.info;
          XSetForeground(dpy, gc, isSel ? pt.spec.accent : accent);
          if (cg.incoming) {
            XFillRectangle(dpy, pix, gc, cardX, curY, 3, cardH);
          } else {
            XFillRectangle(dpy, pix, gc, cardX + cardW - 3, curY, 3, cardH);
          }

          drawPango(layoutSmall, cg.incoming ? &colGreen : &colBlue,
                    cardX + 8, curY + 2, 14, cg.header, cardW - 14);

          setPangoAutoDirAlign(layoutSmall, cg.body, kMsgBodyWidth);
          pango_layout_set_wrap(layoutSmall, PANGO_WRAP_WORD_CHAR);
          pango_layout_set_ellipsize(layoutSmall, PANGO_ELLIPSIZE_NONE);
          pango_layout_set_text(layoutSmall, cg.body.c_str(),
                                static_cast<int>(cg.body.size()));
          const int bodyViewH = std::max(0, cardH - 20);
          const int maxScroll = std::max(0, cg.bodyH - bodyViewH);
          const int scrollPx =
              isSel ? std::clamp(msgScrollPx, 0, maxScroll) : 0;
          renderLayoutLines(layoutSmall, &colWhite, cardX + 8, curY + 18,
                            cardX + 8, curY + 18, cardW - 16, bodyViewH,
                            scrollPx);
          restorePangoAlignLeft(layoutSmall);

          if (isSel) {
            msgTextH = cg.bodyH;
            msgViewH = bodyViewH;
            if (maxScroll > 0) {
              int sbH = std::max(14, bodyViewH * bodyViewH / (cg.bodyH + 1));
              int sbY = curY + 18 +
                        (bodyViewH - sbH) * scrollPx / maxScroll;
              XSetForeground(dpy, gc, pt.spec.accent);
              XFillRectangle(dpy, pix, gc, cardX + cardW - 5, sbY, 3, sbH);
            }
          }

          curY += cardH + 4;
        }
      }

      drawSoftkeyBar(_("Options"), _("Reply"), _("Back"));

    } else if (mode == ViewMode::Compose) {
      XSetForeground(dpy, gc, pt.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 32);
      XSetForeground(dpy, gc, pt.spec.border);
      XDrawLine(dpy, pix, gc, 0, 31, kWinWidth, 31);

      drawPango(layoutIcon, &colBlue, 6, 0, 30, kIconSend);
      drawPango(layoutMain, &colWhite, 26, 0, 30, _("Compose"), 100);

      std::string modeBadge =
          (composeField == 0)
              ? "[123]"
              : smsTap.modeBadge(isExternalKeyboardActive());
      SmsTextMetrics sm = smsTextMetrics(composeText);
      std::string rightHdr = modeBadge + " " +
                             std::to_string(sm.units) + "/" +
                             std::to_string(sm.limit);
      if (sm.parts > 1) {
        rightHdr += "x" + std::to_string(sm.parts);
      }
      pango_layout_set_width(layoutSmall, -1);
      pango_layout_set_text(layoutSmall, rightHdr.c_str(),
                            static_cast<int>(rightHdr.size()));
      int rw = 0, rhh = 0;
      pango_layout_get_pixel_size(layoutSmall, &rw, &rhh);
      drawPango(layoutSmall, &colYellow, kWinWidth - rw - 6, 0, 30, rightHdr);

      // Field 0: Recipient
      bool toSel = (composeField == 0);
      XSetForeground(dpy, gc,
                     toSel ? pt.spec.bgInputFocus : pt.spec.bgInput);
      XFillRectangle(dpy, pix, gc, 6, 36, kWinWidth - 12, 32);
      XSetForeground(dpy, gc, toSel ? pt.spec.accentAlt : pt.spec.border);
      XDrawRectangle(dpy, pix, gc, 6, 36, kWinWidth - 13, 31);

      std::string cname = book.resolveName(composeRecipient);
      std::string toPrefix = _("To: ");
      int prefixW = measurePangoWidth(layoutMain, toPrefix);
      drawPango(layoutMain, toSel ? &colWhite : &colLight, 10, 36, 32, toPrefix,
                kWinWidth - 20);
      int recX = 10 + prefixW;
      int recW = std::max(40, (kWinWidth - 10) - recX);
      if (!cname.empty() && !toSel) {
        std::string shown = composeRecipient + " (" + cname + ")";
        drawPango(layoutMain, &colLight, recX, 36, 32, shown, recW);
      } else {
        drawEditableSingleLine(dpy, pix, gc, xftDraw, layoutMain,
                               toSel ? &colWhite : &colLight, &colMuted, recX,
                               36, recW, 32, composeRecipient, recipientCursor,
                               toSel, pt.spec.accentAlt);
      }

      // Field 1: Message Body
      bool msgSel = (composeField == 1);
      bool smsTapActive =
          (msgSel && ((smsTap.tapActive && smsTap.lastKey >= 0 &&
                       smsTap.lastKey <= 10) ||
                      (smsTap.pinyinComposing && !smsTap.pinyinBuf.empty())));
      XSetForeground(dpy, gc,
                     msgSel ? pt.spec.bgInputFocus : pt.spec.bgInput);
      XFillRectangle(dpy, pix, gc, 6, 72, kWinWidth - 12, 156);
      XSetForeground(dpy, gc, msgSel ? pt.spec.accentAlt : pt.spec.border);
      XDrawRectangle(dpy, pix, gc, 6, 72, kWinWidth - 13, 155);

      std::string pinyinComp =
          (msgSel && smsTap.pinyinComposing && !smsTap.pinyinBuf.empty())
              ? smsTap.pinyinBuf
              : "";
      int bodyClipH = smsTapActive ? 132 : 150;
      drawEditableMultiLine(dpy, pix, gc, xftDraw, layoutMain, &colWhite,
                            &colMuted, 12, 75, kWinWidth - 24, bodyClipH,
                            composeText, smsTap.cursor, msgSel,
                            pt.spec.accentAlt,
                            _("Type message (# Input mode)..."), pinyinComp);
      restorePangoAlignLeft(layoutMain);

      if (smsTapActive) {
        XSetForeground(dpy, gc, pt.spec.bgAltOdd);
        XFillRectangle(dpy, pix, gc, 7, 208, kWinWidth - 14, 19);
        XSetForeground(dpy, gc, pt.spec.divider);
        XDrawLine(dpy, pix, gc, 7, 208, kWinWidth - 8, 208);
        std::string cand =
            smsTap.candidateBarFor(composeText, "", isExternalKeyboardActive());
        drawPango(layoutSmall, &colYellow, 10, 208, 19, cand, kWinWidth - 20);
      }

      // Field 2 & 3: Send & Save Draft buttons
      bool sendSel = (composeField == 2);
      bool draftSel = (composeField == 3);
      XSetForeground(dpy, gc, sendSel ? pt.spec.selBg : pt.spec.bgButton);
      XFillRectangle(dpy, pix, gc, 6, 234, 118, 30);
      XSetForeground(dpy, gc, sendSel ? pt.spec.accentAlt : pt.spec.border);
      XDrawRectangle(dpy, pix, gc, 6, 234, 117, 29);
      drawPango(layoutMain, &colGreen, 18, 234, 30, _("Send SMS"), 100);

      XSetForeground(dpy, gc, draftSel ? pt.spec.selBg : pt.spec.bgButton);
      XFillRectangle(dpy, pix, gc, 130, 234, 104, 30);
      XSetForeground(dpy, gc, draftSel ? pt.spec.accentAlt : pt.spec.border);
      XDrawRectangle(dpy, pix, gc, 130, 234, 103, 29);
      drawPango(layoutMain, &colYellow, 146, 234, 30, _("Draft"), 84);

      drawSoftkeyBar(composeField==0 ? _("Contacts") : _("Send"),
                     composeField==0 ? (composeRecipient.empty()?_("Contacts"):_("Next")) :
                     (composeField==3 ? _("Draft") : _("Send")), _("Back"));
    } else if (mode == ViewMode::ConfirmExit) {
      drawPango(layoutMain,&colYellow,8,76,32,"Sair da mensagem?",224);
      drawPango(layoutSmall,&colWhite,8,120,32,
                composeRecipient.empty()?"Descartar texto sem número?":"Salvar rascunho e sair?",224);
      drawSoftkeyBar("", "Sim", "Não");
    } else if (mode == ViewMode::PickContact) {
      XSetForeground(dpy, gc, pt.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 34);
      drawPango(layoutIcon, &colBlue, 8, 0, 34, kIconBook);
      drawPango(layoutMain, &colWhite, 30, 0, 34, _("Select Recipient"), 200);

      const int listY = 36;
      const int rowH = 38;
      const int visibleRows = 6;
      if (pickerContacts.empty()) {
        drawPango(layoutMain, &colMuted, 16, 110, 24, _("No saved contacts"), 208);
      } else {
        int scroll = 0;
        if (selectedPicker >= visibleRows) {
          scroll = selectedPicker - visibleRows + 1;
        }
        for (int i = 0; i < visibleRows; ++i) {
          int idx = scroll + i;
          if (idx >= static_cast<int>(pickerContacts.size())) break;
          const auto& c = pickerContacts[idx];
          int ry = listY + i * rowH;
          bool isSel = (idx == selectedPicker);
          XSetForeground(dpy, gc, isSel ? pt.spec.selBg : pt.spec.bgMain);
          XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, rowH - 1);
          drawPango(layoutIcon, c.isRecent ? &colYellow : &colBlue, 6, ry + 1,
                    20, c.isRecent ? kIconClock : kIconUser);
          drawPango(layoutMain, &colWhite, 28, ry + 1, 20, c.name, 204);
          drawPango(layoutSmall, isSel ? &colLight : &colMuted, 28, ry + 20, 16,
                    c.number, 204);
        }
      }
      drawSoftkeyBar(_("Select"), _("Select"), _("Back"));

    } else if (mode == ViewMode::Options) {
      XSetForeground(dpy, gc, pt.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 34);
      drawPango(layoutIcon, &colBlue, 8, 0, 34, kIconList);
      std::string optTitle = _("Message Options");
      if (prevMode == ViewMode::Threads && multiSel.active) {
        char selBuf[48];
        std::snprintf(selBuf, sizeof(selBuf), _("Selected: %zu"), multiSel.count());
        optTitle = selBuf;
      }
      drawPango(layoutMain, &colWhite, 30, 0, 34, optTitle, 200);

      const int listY = 38;
      const int rowH = 36;
      const int visRows = 6;
      int scroll = 0;
      if (selectedOption >= visRows) {
        scroll = selectedOption - visRows + 1;
      }
      for (int i = 0; i < visRows; ++i) {
        int idx = scroll + i;
        if (idx >= static_cast<int>(optionsList.size())) break;
        int ry = listY + i * rowH;
        bool isSel = (idx == selectedOption);
        XSetForeground(dpy, gc, isSel ? pt.spec.selBg : pt.spec.bgMain);
        XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, rowH - 1);
        XftColor* icCol =
            optionsList[idx].danger ? &colRed : (isSel ? &colYellow : &colBlue);
        XftColor* txCol = optionsList[idx].danger ? &colRed : &colWhite;
        drawPango(layoutIcon, icCol, 10, ry, rowH, optionsList[idx].icon);
        drawPango(layoutMain, txCol, 34, ry, rowH, optionsList[idx].label, 198);
      }
      drawSoftkeyBar(_("Select"), _("Select"), _("Back"));

    } else if (mode == ViewMode::Blocklist) {
      XSetForeground(dpy, gc, pt.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 34);
      drawPango(layoutIcon, &colRed, 8, 0, 34, kIconBan);
      char blkHdr[64];
      std::snprintf(blkHdr, sizeof(blkHdr), _("Blocklist (%zu)"),
                    blockList.entries().size());
      drawPango(layoutMain, &colWhite, 30, 0, 34, blkHdr, 200);

      const auto& entries = blockList.entries();
      if (entries.empty()) {
        drawPango(layoutIcon, &colMuted, 112, 94, 24, kIconShield);
        drawPango(layoutMain, &colMuted, 44, 124, 24, _("Blocklist is empty"),
                  180);
        drawPango(layoutSmall, &colBlue, 22, 152, 20,
                  _("Left Softkey: Block a Number"), 204);
      } else {
        const int listY = 36;
        const int rowH = 38;
        const int visRows = 6;
        int scroll = 0;
        if (blockSelected >= visRows) {
          scroll = blockSelected - visRows + 1;
        }
        for (int i = 0; i < visRows; ++i) {
          int idx = scroll + i;
          if (idx >= static_cast<int>(entries.size())) break;
          const auto& e = entries[idx];
          int ry = listY + i * rowH;
          bool isSel = (idx == blockSelected);
          XSetForeground(dpy, gc, isSel ? pt.spec.selBg : pt.spec.bgMain);
          XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, rowH - 1);
          std::string cname = book.resolveName(e.number);
          std::string topLine = cname.empty() ? e.number : cname;
          std::string subLine =
              cname.empty() ? e.label : (e.number + " (" + e.label + ")");
          drawPango(layoutIcon, &colRed, 8, ry + 1, 20, kIconBan);
          drawPango(layoutMain, &colWhite, 28, ry + 1, 20, topLine, 204);
          drawPango(layoutSmall, isSel ? &colLight : &colMuted, 28, ry + 20, 16,
                    subLine, 204);
        }
      }
      drawSoftkeyBar(_("Add New"), entries.empty() ? "" : _("Unblock"), _("Back"));

    } else if (mode == ViewMode::AddBlock) {
      XSetForeground(dpy, gc, pt.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 34);
      drawPango(layoutIcon, &colRed, 8, 0, 34, kIconBan);
      drawPango(layoutMain, &colWhite, 30, 0, 34, _("Block Phone Number"), 200);

      drawPango(layoutSmall, &colMuted, 12, 54, 20,
                _("Enter number or prefix (e.g. +1800*):"), 216);
      XSetForeground(dpy, gc, pt.spec.bgInputFocus);
      XFillRectangle(dpy, pix, gc, 12, 80, kWinWidth - 24, 34);
      XSetForeground(dpy, gc, pt.spec.accentAlt);
      XDrawRectangle(dpy, pix, gc, 12, 80, kWinWidth - 25, 33);
      drawEditableSingleLine(dpy, pix, gc, xftDraw, layoutMain, &colWhite,
                             &colMuted, 18, 83, kWinWidth - 36, 28,
                             addBlockInput, blockCursor, true,
                             pt.spec.accentAlt);
      drawPango(layoutSmall, &colMuted, 12, 124, 20,
                _("0-9 / * / #: Digits   #: + prefix"), 216);
      drawPango(layoutSmall, &colMuted, 12, 146, 20,
                _("L/R: Move cursor | Back: Del"), 216);
      drawSoftkeyBar(_("Block"), _("Save"), _("Cancel"));

    } else if (mode == ViewMode::ConfirmDelete) {
      size_t delCount = pendingDeleteNumbers.empty()
                            ? (activeNumber.empty() ? 0 : 1)
                            : pendingDeleteNumbers.size();
      bool isBatch = (delCount > 1);
      XSetForeground(dpy, gc, pt.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 36);
      drawPango(layoutIcon, &colRed, 8, 0, 36, kIconTrash);
      char hdrBuf[64];
      if (isBatch) {
        std::snprintf(hdrBuf, sizeof(hdrBuf), _("Delete %zu Threads?"), delCount);
      } else {
        std::snprintf(hdrBuf, sizeof(hdrBuf), "%s", _("Delete Thread?"));
      }
      drawPango(layoutMain, &colWhite, 30, 0, 36, hdrBuf, 200);

      if (isBatch) {
        std::string preview;
        size_t shown = std::min<size_t>(2, pendingDeleteNumbers.size());
        for (size_t i = 0; i < shown; ++i) {
          std::string cname = book.resolveName(pendingDeleteNumbers[i]);
          std::string label = cname.empty() ? pendingDeleteNumbers[i] : cname;
          if (!preview.empty()) preview += ", ";
          preview += label;
        }
        if (delCount > shown) {
          char moreBuf[48];
          std::snprintf(moreBuf, sizeof(moreBuf), _(" +%zu more"),
                        delCount - shown);
          preview += moreBuf;
        }
        drawPango(layoutMain, &colWhite, 14, 70, 26, preview, 212);
        char line1Buf[96];
        std::snprintf(line1Buf, sizeof(line1Buf),
                      _("All SMS history for these %zu"), delCount);
        drawPango(layoutSmall, &colMuted, 14, 98, 22, line1Buf, 212);
        drawPango(layoutSmall, &colMuted, 14, 118, 22,
                  viewingSpamFolder ? _("blocked threads will be removed.")
                                    : _("threads will be removed."),
                  212);
      } else {
        std::string target =
            pendingDeleteNumbers.empty() ? activeNumber : pendingDeleteNumbers[0];
        drawPango(layoutMain, &colWhite, 14, 70, 26, target, 212);
        drawPango(layoutSmall, &colMuted, 14, 98, 22,
                  _("All SMS history for this number"), 212);
        drawPango(layoutSmall, &colMuted, 14, 118, 22, _("will be removed."),
                  212);
      }

      char yesBuf[64];
      if (isBatch) {
        std::snprintf(yesBuf, sizeof(yesBuf), _("Yes, Delete %zu Threads"),
                      delCount);
      } else {
        std::snprintf(yesBuf, sizeof(yesBuf), "%s", _("Yes, Delete Thread"));
      }
      std::string yesLabel = yesBuf;
      for (int i = 0; i < 2; ++i) {
        int ry = 164 + i * 40;
        bool isSel = (confirmSelected == i);
        XSetForeground(
            dpy, gc,
            isSel ? (i == 1 ? pt.spec.dangerBg : pt.spec.selBg)
                  : pt.spec.bgButton);
        XFillRectangle(dpy, pix, gc, 16, ry, kWinWidth - 32, 34);
        drawPango(layoutMain, &colWhite, 28, ry, 34,
                  i == 0 ? (isBatch ? _("No, Keep Threads") : _("No, Keep Thread"))
                         : yesLabel,
                  184);
      }
      drawSoftkeyBar(_("Select"), _("Confirm"), _("Cancel"));

    } else if (mode == ViewMode::SelectSim) {
      XSetForeground(dpy, gc, pt.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 36);
      drawPango(layoutIcon, &colYellow, 8, 0, 36, kIconSim);
      drawPango(layoutMain, &colWhite, 30, 0, 36, _("Select SIM for SMS"), 200);

      std::string cname = book.resolveName(composeRecipient);
      std::string toLine =
          std::string(_("To: ")) + (cname.empty() ? composeRecipient : cname);
      drawPango(layoutSmall, &colLight, 12, 44, 22, toLine, 216);

      for (int i = 0; i < 2; ++i) {
        int ry = 74 + i * 74;
        bool isSel = (simPickIdx == i);
        XSetForeground(dpy, gc, isSel ? pt.spec.selBg : pt.spec.bgAltEven);
        XFillRectangle(dpy, pix, gc, 10, ry, kWinWidth - 20, 64);
        XSetForeground(dpy, gc, isSel ? pt.spec.accent : pt.spec.border);
        XDrawRectangle(dpy, pix, gc, 10, ry, kWinWidth - 21, 63);

        std::string op = (i == 0) ? simInfo.slot1Operator : simInfo.slot2Operator;
        std::string rat = (i == 0) ? simInfo.slot1Rat : simInfo.slot2Rat;
        std::string num = (i == 0) ? simInfo.slot1Number : simInfo.slot2Number;
        if (op.empty()) op = std::string(_("SIM")) + " " + std::to_string(i + 1);
        std::string title = "[" + std::to_string(i + 1) + "] " +
                            std::string(_("SIM")) + " " +
                            std::to_string(i + 1) + " - " + op;
        if (!rat.empty()) title += " [" + rat + "]";
        std::string sub = num.empty() ? _("Ready") : num;
        if (simInfo.preferredSlot == (i + 1)) {
          sub += std::string(" (") + _("Default") + ")";
        }

        drawPango(layoutIcon, isSel ? &colYellow : &colGreen, 18, ry + 8, 22,
                  kIconSim);
        drawPango(layoutMain, &colWhite, 40, ry + 8, 22, title, kWinWidth - 54);
        drawPango(layoutSmall, isSel ? &colLight : &colMuted, 40, ry + 34, 18,
                  sub, kWinWidth - 54);
      }

      drawPango(layoutSmall, &colMuted, 12, 230, 20,
                _("Press 1 or 2, or Up/Down + Send"), 216);
      drawSoftkeyBar(_("Send"), _("Select"), _("Back"));
    }

    int64_t tNow = nowMs();
    {
      std::lock_guard<std::mutex> lk(sendMutex);
      if (!statusBanner.empty() && tNow < statusBannerUntilMs) {
        XSetForeground(dpy, gc, pt.spec.bgToast);
        XFillRectangle(dpy, pix, gc, 8, kWinHeight - 58, kWinWidth - 16, 28);
        XSetForeground(dpy, gc, pt.spec.info);
        XDrawRectangle(dpy, pix, gc, 8, kWinHeight - 58, kWinWidth - 17, 27);
        drawPango(layoutSmall, &colWhite, 14, kWinHeight - 58, 28, statusBanner,
                  kWinWidth - 28);
      }
    }

    bananarchy::publishEditing(dpy, win);
    XCopyArea(dpy, pix, win, gc, 0, 0, kWinWidth, kWinHeight, 0, 0);
    XFlush(dpy);
  };

  auto showWindow = [&](const std::string& argStr) {
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    closeOtherPlugins("sms");
    multiSel.clear();
    pendingDeleteNumbers.clear();
    reloadAllData(true);
    smsTap.commitTap();
    zeroHeld = false;
    softkeyPending = 0;

    if (argStr.rfind("send:", 0) == 0) {
      openComposeView(argStr.substr(5));
    } else if (argStr.rfind("thread:", 0) == 0) {
      openThreadView(argStr.substr(7));
    } else if (!argStr.empty()) {
      openThreadView(argStr);
    } else {
      mode = ViewMode::Threads;
      searchQuery.clear();
      searchCursor = 0;
      updateFilter();
      selectedThread = 0;
    }

    if (!visible) {
      visible = true;
      XMapRaised(dpy, win);
    } else {
      XRaiseWindow(dpy, win);
    }
    grabPluginKeyboard(dpy, win);
    openStartMs = nowMs();
    startupIgnoreUntilMs = openStartMs + 180;
    initialSoftkeysReleased = (querySoftkeysDown(dpy) == 0);
    drawUI();
  };

  auto hideWindow = [&]() {
    if (!visible) return;
    multiSel.clear();
    pendingDeleteNumbers.clear();
    if (mode == ViewMode::Compose && !composeRecipient.empty()) {
      smsTap.commitPinyinInto(composeText);
      smsTap.commitTap();
      saveSmsDraft(normalizePhone(composeRecipient), composeText);
    }
    writeSoftkeySuppress(nowMs() + 450);
    XUngrabKeyboard(dpy, CurrentTime);
    XUnmapWindow(dpy, win);
    XFlush(dpy);
    visible = false;
    ::unlink(activePidPath.c_str());
  };

  auto executeOption = [&](int optId) {
    if (optId == 1) {
      openComposeView("");
    } else if (optId == 2 && !filteredThreads.empty()) {
      openThreadView(filteredThreads[selectedThread].number);
    } else if (optId == 3) {
      std::string target = (prevMode == ViewMode::ThreadView)
                               ? activeNumber
                               : (!filteredThreads.empty()
                                      ? filteredThreads[selectedThread].number
                                      : "");
      openComposeView(target);
    } else if (optId == 4) {
      std::string target = (prevMode == ViewMode::ThreadView)
                               ? activeNumber
                               : (!filteredThreads.empty()
                                      ? filteredThreads[selectedThread].number
                                      : "");
      if (!target.empty()) {
        placePhoneCall(target);
        hideWindow();
      }
    } else if (optId == 5) {
      std::string target = (prevMode == ViewMode::ThreadView)
                               ? activeNumber
                               : (!filteredThreads.empty()
                                      ? filteredThreads[selectedThread].number
                                      : "");
      hideWindow();
      if (!target.empty() && book.resolveName(target).empty()) {
        sendPluginCommand("contacts", "OPEN new:" + target);
      } else {
        sendPluginCommand("contacts", "OPEN " + target);
      }
    } else if (optId == 6) {
      pendingDeleteNumbers.clear();
      activeNumber = (prevMode == ViewMode::ThreadView)
                         ? activeNumber
                         : (!filteredThreads.empty()
                                ? filteredThreads[selectedThread].number
                                : "");
      if (!activeNumber.empty()) {
        pendingDeleteNumbers.push_back(activeNumber);
        confirmSelected = 0;
        mode = ViewMode::ConfirmDelete;
      } else {
        mode = prevMode;
      }
    } else if (optId == 12) {
      if (!filteredThreads.empty()) {
        multiSel.enter(filteredThreads[selectedThread].number);
      } else {
        multiSel.enter();
      }
      mode = ViewMode::Threads;
    } else if (optId == 13) {
      pendingDeleteNumbers = multiSel.orderedTargets(allThreads);
      if (!pendingDeleteNumbers.empty()) {
        if (pendingDeleteNumbers.size() == 1) {
          activeNumber = pendingDeleteNumbers[0];
        }
        confirmSelected = 0;
        mode = ViewMode::ConfirmDelete;
      } else {
        mode = ViewMode::Threads;
      }
    } else if (optId == 14) {
      multiSel.selectAll(filteredThreads);
      mode = ViewMode::Threads;
    } else if (optId == 15) {
      multiSel.clearSelection();
      mode = ViewMode::Threads;
    } else if (optId == 16) {
      multiSel.clear();
      mode = ViewMode::Threads;
    } else if (optId == 7 && !threadMessages.empty()) {
      std::string body = threadMessages[selectedMsg].text;
      openComposeView("", body);
    } else if (optId == 8) {
      std::string target = (prevMode == ViewMode::ThreadView)
                               ? activeNumber
                               : (!filteredThreads.empty()
                                      ? filteredThreads[selectedThread].number
                                      : "");
      if (!target.empty()) {
        if (blockList.isBlocked(target) || viewingSpamFolder) {
          blockList.unblockNumber(target);
          moveSmsThreadBetweenDirs(target, getBlockDirPath(),
                                   getModemLogDirPath());
          std::lock_guard<std::mutex> lk(sendMutex);
          char sb[160];
          std::snprintf(sb, sizeof(sb), _("Unblocked & restored %s"),
                        target.c_str());
          statusBanner = sb;
          statusBannerUntilMs = nowMs() + 2000;
        } else {
          std::string cname = book.resolveName(target);
          blockList.blockNumber(target, cname.empty() ? _("SMS Spam") : cname);
          moveSmsThreadBetweenDirs(target, getModemLogDirPath(),
                                   getBlockDirPath());
          std::lock_guard<std::mutex> lk(sendMutex);
          char sb[160];
          std::snprintf(sb, sizeof(sb), _("Blocked %s"), target.c_str());
          statusBanner = sb;
          statusBannerUntilMs = nowMs() + 2000;
        }
        reloadAllData(true);
      }
      mode = ViewMode::Threads;
    } else if (optId == 9) {
      viewingSpamFolder = !viewingSpamFolder;
      multiSel.clear();
      selectedThread = 0;
      reloadAllData(true);
      mode = ViewMode::Threads;
    } else if (optId == 10) {
      blockList.load();
      blockSelected = 0;
      mode = ViewMode::Blocklist;
    } else if (optId == 11) {
      std::string target = (prevMode == ViewMode::ThreadView)
                               ? activeNumber
                               : (!filteredThreads.empty()
                                      ? filteredThreads[selectedThread].number
                                      : "");
      addBlockInput = target;
      blockCursor = addBlockInput.size();
      mode = ViewMode::AddBlock;
    }
  };

  auto requestExit = [&](bool home) {
    if (mode==ViewMode::ConfirmExit) return;
    if (mode==ViewMode::Compose && (composeText!=originalText ||
        composeRecipient!=originalRecipient || smsTap.pinyinComposing)) {
      exitToHome=home;
      mode=ViewMode::ConfirmExit;
      drawUI();
    } else if (home) hideWindow();
    else {
      reloadAllData(true);
      mode=prevMode==ViewMode::ThreadView ? ViewMode::ThreadView : ViewMode::Threads;
      drawUI();
    }
  };

  auto handleSoftkeyAction = [&](bool isLeft) {
    if (mode == ViewMode::Threads) {
      if (isLeft) {
        prevMode = ViewMode::Threads;
        buildOptions();
        mode = ViewMode::Options;
      } else {
        if (!searchQuery.empty()) {
          TextCursor::backspaceAt(searchQuery, searchCursor);
          updateFilter();
        } else if (multiSel.active) {
          multiSel.clear();
        } else if (viewingSpamFolder) {
          viewingSpamFolder = false;
          multiSel.clear();
          selectedThread = 0;
          updateFilter();
        } else {
          hideWindow();
          return;
        }
      }
    } else if (mode == ViewMode::ThreadView) {
      if (isLeft) {
        prevMode = ViewMode::ThreadView;
        buildOptions();
        mode = ViewMode::Options;
      } else {
        reloadAllData(true);
        mode = ViewMode::Threads;
      }
    } else if (mode == ViewMode::Compose) {
      if (isLeft) {
        if (composeField == 0) {
          pickerContacts = book.buildDialerList();
          selectedPicker = 0;
          mode = ViewMode::PickContact;
        } else {
          smsTap.commitPinyinInto(composeText);
          smsTap.commitTap();
          startAsyncSendSms(composeRecipient, composeText);
        }
      } else {
        requestExit(false);
        return;
      }
    } else if (mode==ViewMode::ConfirmExit) {
      mode=ViewMode::Compose;
      if (isLeft) {
        smsTap.commitPinyinInto(composeText);
        smsTap.commitTap();
        if (!composeRecipient.empty()) saveSmsDraft(normalizePhone(composeRecipient),composeText);
        else composeText.clear();
        originalText=composeText;
        originalRecipient=composeRecipient;
        requestExit(exitToHome);
        return;
      }
    } else if (mode == ViewMode::PickContact) {
      if (isLeft) {
        if (!pickerContacts.empty()) {
          composeRecipient = pickerContacts[selectedPicker].number;
          recipientCursor = composeRecipient.size();
          composeField = 1;
        }
        mode = ViewMode::Compose;
      } else {
        mode = ViewMode::Compose;
      }
    } else if (mode == ViewMode::Options) {
      if (isLeft) {
        if (!optionsList.empty()) {
          executeOption(optionsList[selectedOption].id);
        }
      } else {
        mode = prevMode;
      }
    } else if (mode == ViewMode::Blocklist) {
      if (isLeft) {
        addBlockInput.clear();
        blockCursor = 0;
        mode = ViewMode::AddBlock;
      } else {
        reloadAllData(true);
        mode = prevMode;
      }
    } else if (mode == ViewMode::AddBlock) {
      if (isLeft) {
        std::string num = trimStr(addBlockInput);
        if (!normalizePhone(num).empty()) {
          blockList.blockNumber(num, _("SMS Blocklist"));
          moveSmsThreadBetweenDirs(num, getModemLogDirPath(),
                                   getBlockDirPath());
          reloadAllData(true);
          std::lock_guard<std::mutex> lk(sendMutex);
          char sb[160];
          std::snprintf(sb, sizeof(sb), _("Blocked %s"), num.c_str());
          statusBanner = sb;
          statusBannerUntilMs = nowMs() + 2000;
        }
        mode = ViewMode::Blocklist;
      } else {
        if (!addBlockInput.empty()) {
          TextCursor::backspaceAt(addBlockInput, blockCursor);
        } else {
          mode = ViewMode::Blocklist;
        }
      }
    } else if (mode == ViewMode::ConfirmDelete) {
      if (isLeft) {
        if (confirmSelected == 1) {
          std::vector<std::string> targets = pendingDeleteNumbers;
          if (targets.empty() && !activeNumber.empty()) {
            targets.push_back(activeNumber);
          }
          std::string curBase =
              viewingSpamFolder ? getBlockDirPath() : getModemLogDirPath();
          size_t deletedCount = deleteSmsThreads(targets, curBase);
          if (!activeNumber.empty()) {
            for (const auto& t : targets) {
              if (t == activeNumber || sameSubscriberPhone(t, activeNumber)) {
                activeNumber.clear();
                threadMessages.clear();
                break;
              }
            }
          }
          pendingDeleteNumbers.clear();
          multiSel.clear();
          if (deletedCount > 0) {
            std::lock_guard<std::mutex> lk(sendMutex);
            char sb[96];
            std::snprintf(
                sb, sizeof(sb),
                P_("Deleted %zu thread", "Deleted %zu threads", deletedCount),
                deletedCount);
            statusBanner = sb;
            statusBannerUntilMs = nowMs() + 2000;
          }
          reloadAllData(true);
          mode = ViewMode::Threads;
        } else {
          pendingDeleteNumbers.clear();
          mode = prevMode;
        }
      } else {
        pendingDeleteNumbers.clear();
        mode = prevMode;
      }
    } else if (mode == ViewMode::SelectSim) {
      if (isLeft) {
        mode = ViewMode::Compose;
        startAsyncSendSms(composeRecipient, composeText,
                          (simPickIdx == 1) ? 2 : 1);
      } else {
        mode = ViewMode::Compose;
      }
    }
    drawUI();
  };

  if (!isPreload) {
    showWindow(initArg);
  }

  int xfd = ConnectionNumber(dpy);
  int inotifyFd = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if (inotifyFd >= 0) {
    ContactBook::ensureParentDir(getModemLogFilePath());
    ContactBook::ensureParentDir(getBlockedModemLogFilePath());
    ::inotify_add_watch(inotifyFd, getModemLogDirPath().c_str(),
                        IN_MODIFY | IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE);
    ::inotify_add_watch(inotifyFd, getBlockDirPath().c_str(),
                        IN_MODIFY | IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE);
  }
  while (gRunning) {
    for (const auto& cmd : readFifoLines(fifoFd)) {
      if (cmd == "NOP") {
        continue;
      } else if (cmd == "REFRESH") {
        if (reloadAllData(false) && visible) drawUI();
      } else if (handlePluginCommonFifoCmd(cmd, &pt)) {
        if (visible) drawUI();
      } else if (cmd == "RELOAD_THEME") {
        pt.reload();
        reloadAllData(true);
        if (visible) drawUI();
      } else if (cmd == "CLOSE") {
        if (visible) requestExit(true);
      } else if (cmd == "OPEN") {
        showWindow("");
      } else if (cmd.rfind("OPEN ", 0) == 0) {
        showWindow(trimStr(cmd.substr(5)));
      }
    }

    while (XPending(dpy) > 0) {
      XEvent ev;
      XNextEvent(dpy, &ev);
      if (!visible) continue;
      if (neo.xic && (isExternalKeyboardActive() || ev.type != KeyPress) &&
          ev.type != KeyRelease && XFilterEvent(&ev, None)) {
        continue;
      }
      if (neo.xic && ev.type == KeyPress &&
          (isExternalKeyboardActive() || ev.xkey.keycode == 0)) {
        if (XFilterEvent(&ev, None)) continue;
      }

      if (ev.type == Expose && ev.xexpose.count == 0) {
        drawUI();
      } else if (ev.type == VisibilityNotify &&
                 ev.xvisibility.state != VisibilityUnobscured) {
        if (isAnotherPluginActive("sms")) {
          hideWindow();
        } else {
          XRaiseWindow(dpy, win);
          grabPluginKeyboard(dpy, win);
          drawUI();
        }
      } else if (ev.type == KeyRelease) {
        unsigned int kc = ev.xkey.keycode;
        KeySym sym = XLookupKeysym(&ev.xkey, 0);
        if (kc == 19 || sym == XK_0 || sym == XK_KP_0) {
          zeroHeld = false;
        }
      } else if (ev.type == KeyPress) {
        int64_t tNow = nowMs();
        unsigned int kc = ev.xkey.keycode;
        KeySym sym = XLookupKeysym(&ev.xkey, (ev.xkey.state & ShiftMask) ? 1 : 0);

        bool isLeftSk =
            (kc == 135 || sym == XK_Menu || sym == XF86XK_KbdLcdMenu1 ||
             sym == _EVDEVK(0x246) || sym == XK_F1);
        bool isRightSk =
            (kc == 166 || sym == XF86XK_Back || sym == XF86XK_KbdLcdMenu2 ||
             sym == _EVDEVK(0x247) || sym == XK_F2);

        if (!initialSoftkeysReleased) {
          if (querySoftkeysDown(dpy) == 0) {
            initialSoftkeysReleased = true;
          } else if (isLeftSk || isRightSk) {
            continue;
          }
        }
        if (tNow < startupIgnoreUntilMs && (isLeftSk || isRightSk)) {
          continue;
        }

        if (isLeftSk || isRightSk) {
          int bit = isLeftSk ? 1 : 2;
          softkeyPending |= bit;
          if (softkeyPending == 3 || querySoftkeysDown(dpy) == 3) {
            softkeyPending = 0;
            sendPluginCommand("xdrawer", "TOGGLE");
            continue;
          }
          softkeyDeadlineMs = tNow + 35;
          continue;
        }

        if (isPowerKey(sym, kc)) {
          hideWindow();
          openPowerMenuFromPlugin(dpy);
          continue;
        }

        if (mode==ViewMode::ConfirmExit) {
          if (sym==XK_Return || sym==XK_KP_Enter) handleSoftkeyAction(true);
          else if (sym==XK_Escape || sym==XK_BackSpace) handleSoftkeyAction(false);
          continue;
        }
        if (sym == XK_Escape) {
          requestExit(true);
          continue;
        }

        bool isCallKey =
            (kc == 177 || sym == XF86XK_PickupPhone || sym == XF86XK_Phone ||
             sym == _EVDEVK(0x1bd) || sym == _EVDEVK(0x0a9));
        if (isCallKey) {
          if (mode == ViewMode::SelectSim) {
            mode = ViewMode::Compose;
            startAsyncSendSms(composeRecipient, composeText,
                              (simPickIdx == 1) ? 2 : 1);
            drawUI();
          } else if (mode == ViewMode::Compose) {
            smsTap.commitPinyinInto(composeText);
            smsTap.commitTap();
            startAsyncSendSms(composeRecipient, composeText);
            drawUI();
          } else if (mode == ViewMode::ThreadView && !activeNumber.empty()) {
            placePhoneCall(activeNumber);
            hideWindow();
          } else if (mode == ViewMode::Threads && !multiSel.active &&
                     !filteredThreads.empty()) {
            std::string num = filteredThreads[selectedThread].number;
            placePhoneCall(num);
            hideWindow();
          }
          continue;
        }

        if (sym == XK_Delete || sym == XK_KP_Delete) {
          if (mode == ViewMode::Threads && !searchQuery.empty()) {
            if (TextCursor::deleteAt(searchQuery, searchCursor)) {
              selectedThread = 0;
              updateFilter();
              drawUI();
            }
          } else if (mode == ViewMode::Compose) {
            if (composeField == 0) {
              if (TextCursor::deleteAt(composeRecipient, recipientCursor)) {
                drawUI();
              }
            } else if (composeField == 1) {
              if (smsTap.deleteForwardInto(composeText)) {
                drawUI();
              }
            }
          } else if (mode == ViewMode::AddBlock) {
            if (TextCursor::deleteAt(addBlockInput, blockCursor)) {
              drawUI();
            }
          }
          continue;
        }

        if (sym == XK_BackSpace) {
          if (mode==ViewMode::Compose && ((composeField==0 && composeRecipient.empty()) ||
              (composeField==1 && composeText.empty() && !smsTap.tapActive && !smsTap.pinyinComposing))) continue;
          if (mode == ViewMode::Compose && composeField == 0 &&
              !composeRecipient.empty()) {
            TextCursor::backspaceAt(composeRecipient, recipientCursor);
            drawUI();
            continue;
          }
          if (mode == ViewMode::Compose && composeField == 1 &&
              (!composeText.empty() || smsTap.tapActive ||
               smsTap.pinyinComposing)) {
            smsTap.backspaceInto(composeText);
            drawUI();
            continue;
          }
          if (mode == ViewMode::AddBlock && !addBlockInput.empty()) {
            TextCursor::backspaceAt(addBlockInput, blockCursor);
            drawUI();
            continue;
          }
          handleSoftkeyAction(false);
          continue;
        }

        if (mode == ViewMode::Threads) {
          if (sym == XK_Left || sym == XK_KP_Left) {
            if (!searchQuery.empty()) {
              TextCursor::moveLeft(searchQuery, searchCursor);
              drawUI();
            } else if (!multiSel.active) {
              viewingSpamFolder = !viewingSpamFolder;
              multiSel.clear();
              selectedThread = 0;
              updateFilter();
              drawUI();
            }
          } else if (sym == XK_Right || sym == XK_KP_Right) {
            if (!searchQuery.empty()) {
              TextCursor::moveRight(searchQuery, searchCursor);
              drawUI();
            } else if (!multiSel.active) {
              viewingSpamFolder = !viewingSpamFolder;
              multiSel.clear();
              selectedThread = 0;
              updateFilter();
              drawUI();
            }
          } else if (sym == XK_Home) {
            if (!searchQuery.empty()) {
              TextCursor::moveHome(searchCursor);
              drawUI();
            }
          } else if (sym == XK_End) {
            if (!searchQuery.empty()) {
              TextCursor::moveEnd(searchQuery, searchCursor);
              drawUI();
            }
          } else if (sym == XK_Up || sym == XK_KP_Up) {
            if (!filteredThreads.empty()) {
              selectedThread =
                  (selectedThread - 1 + static_cast<int>(filteredThreads.size())) %
                  static_cast<int>(filteredThreads.size());
              drawUI();
            }
          } else if (sym == XK_Down || sym == XK_KP_Down) {
            if (!filteredThreads.empty()) {
              selectedThread =
                  (selectedThread + 1) % static_cast<int>(filteredThreads.size());
              drawUI();
            }
          } else if (sym == XK_Return || sym == XK_KP_Enter) {
            if (multiSel.active) {
              if (!filteredThreads.empty()) {
                multiSel.toggle(filteredThreads[selectedThread].number);
              }
            } else if (filteredThreads.empty()) {
              openComposeView("");
            } else {
              openThreadView(filteredThreads[selectedThread].number);
            }
            drawUI();
          } else {
            char d = mapDialKey(sym, kc, ev.xkey.state);
            if (d >= '0' && d <= '9') {
              TextCursor::insertAt(searchQuery, searchCursor, std::string(1, d));
              updateFilter();
              drawUI();
            } else if (d == '#') {
              if (!filteredThreads.empty()) {
                const std::string& num = filteredThreads[selectedThread].number;
                if (!multiSel.active) {
                  multiSel.enter(num);
                } else {
                  multiSel.toggle(num);
                }
                drawUI();
              }
            } else if (d == '*') {
              if (multiSel.active) {
                if (!filteredThreads.empty()) {
                  multiSel.toggleSelectAll(filteredThreads);
                  drawUI();
                }
              } else {
                openComposeView("");
                drawUI();
              }
            } else if (isExternalKeyboardActive() &&
                       !(ev.xkey.state & (ControlMask | Mod1Mask)) &&
                       !IsCursorKey(sym) && !IsFunctionKey(sym) &&
                       sym != XK_Return && sym != XK_KP_Enter &&
                       sym != XK_BackSpace && sym != XK_Delete &&
                       sym != XK_Escape && sym != XK_Tab) {
              std::string utf8 = neo.lookupUtf8(&ev.xkey, &sym);
              if (!utf8.empty()) {
                TextCursor::insertAt(searchQuery, searchCursor, utf8);
                updateFilter();
                drawUI();
              }
            }
          }
        } else if (mode == ViewMode::ThreadView) {
          int maxScroll = std::max(0, msgTextH - msgViewH);
          if (sym == XK_Up || sym == XK_KP_Up) {
            if (msgScrollPx > 0) {
              msgScrollPx = std::max(0, msgScrollPx - kMsgScrollStep);
              drawUI();
            } else if (selectedMsg > 0) {
              --selectedMsg;
              msgScrollPx = 0;
              drawUI();
            }
          } else if (sym == XK_Down || sym == XK_KP_Down) {
            if (msgScrollPx < maxScroll) {
              msgScrollPx = std::min(maxScroll, msgScrollPx + kMsgScrollStep);
              drawUI();
            } else if (selectedMsg + 1 <
                       static_cast<int>(threadMessages.size())) {
              ++selectedMsg;
              msgScrollPx = 0;
              drawUI();
            }
          } else if (sym == XK_Return || sym == XK_KP_Enter) {
            openComposeView(activeNumber);
            drawUI();
          }
        } else if (mode == ViewMode::Compose) {
          if (sym == XK_Up || sym == XK_KP_Up) {
            if (composeField == 1 && !smsTap.pinyinComposing) {
              smsTap.commitTap();
              bool moved = moveCursorVertically(layoutMain, composeText,
                                                kWinWidth - 24, smsTap.cursor, -1);
              restorePangoAlignLeft(layoutMain);
              if (moved) {
                drawUI();
                continue;
              }
            }
            smsTap.commitPinyinInto(composeText);
            smsTap.commitTap();
            composeField = std::max(0, composeField - 1);
            drawUI();
          } else if (sym == XK_Down || sym == XK_KP_Down) {
            if (composeField == 1 && !smsTap.pinyinComposing) {
              smsTap.commitTap();
              bool moved = moveCursorVertically(layoutMain, composeText,
                                                kWinWidth - 24, smsTap.cursor, +1);
              restorePangoAlignLeft(layoutMain);
              if (moved) {
                drawUI();
                continue;
              }
            }
            smsTap.commitPinyinInto(composeText);
            smsTap.commitTap();
            composeField = std::min(3, composeField + 1);
            drawUI();
          } else if (sym == XK_Left || sym == XK_KP_Left) {
            if (composeField == 0) {
              TextCursor::moveLeft(composeRecipient, recipientCursor);
              drawUI();
            } else if (composeField == 1) {
              if (!smsTap.handleNavWhilePinyinInto(composeText, true, false, false)) {
                smsTap.moveLeftInto(composeText);
              }
              drawUI();
            } else if (composeField == 3) {
              composeField = 2;
              drawUI();
            } else {
              smsTap.commitTap();
            }
          } else if (sym == XK_Right || sym == XK_KP_Right) {
            if (composeField == 0) {
              if (composeRecipient.empty()) {
                composeRecipient = "+";
                recipientCursor = 1;
              } else {
                TextCursor::moveRight(composeRecipient, recipientCursor);
              }
              drawUI();
            } else if (composeField == 1) {
              if (!smsTap.handleNavWhilePinyinInto(composeText, false, true, false)) {
                smsTap.moveRightInto(composeText);
              }
              drawUI();
            } else if (composeField == 2) {
              composeField = 3;
              drawUI();
            } else {
              smsTap.commitTap();
            }
          } else if (sym == XK_Home) {
            if (composeField == 0) {
              TextCursor::moveHome(recipientCursor);
              drawUI();
            } else if (composeField == 1) {
              smsTap.moveHomeInto(composeText);
              drawUI();
            }
          } else if (sym == XK_End) {
            if (composeField == 0) {
              TextCursor::moveEnd(composeRecipient, recipientCursor);
              drawUI();
            } else if (composeField == 1) {
              smsTap.moveEndInto(composeText);
              drawUI();
            }
          } else if (sym == XK_Return || sym == XK_KP_Enter) {
            if (composeField == 1 &&
                smsTap.handleNavWhilePinyinInto(composeText, false, false, true)) {
              drawUI();
              continue;
            }
            smsTap.commitPinyinInto(composeText);
            smsTap.commitTap();
            if (composeField == 0) {
              if (composeRecipient.empty()) {
                pickerContacts = book.buildDialerList();
                selectedPicker = 0;
                mode = ViewMode::PickContact;
              } else {
                composeField = 1;
              }
            } else if (composeField == 1 || composeField == 2) {
              startAsyncSendSms(composeRecipient, composeText);
            } else if (composeField == 3) {
              saveSmsDraft(normalizePhone(composeRecipient), composeText);
              statusBanner = _("Draft saved");
              statusBannerUntilMs = nowMs() + 1800;
              reloadAllData(true);
              mode = (prevMode == ViewMode::ThreadView) ? ViewMode::ThreadView
                                                        : ViewMode::Threads;
            }
            drawUI();
          } else {
            char d = mapDialKey(sym, kc, ev.xkey.state);
            if (composeField == 0) {
              if (d == '0') {
                zeroHeld = true;
                zeroPressMs = tNow;
                TextCursor::insertAt(composeRecipient, recipientCursor, "0");
                drawUI();
              } else if ((d >= '1' && d <= '9') || d == '+') {
                TextCursor::insertAt(composeRecipient, recipientCursor,
                                     std::string(1, d));
                drawUI();
              }
            } else if (composeField == 1) {
              if (((ev.xkey.state & ControlMask) && sym == XK_space) ||
                  sym == XK_F8) {
                if (neoui_kbd_layout_count() > 1) {
                  smsTap.cycleLayoutInto(composeText);
                  drawUI();
                }
                continue;
              }
              if (!isExternalKeyboardActive()) {
                if (d == '#') {
                  smsTap.cycleModeInto(composeText);
                  drawUI();
                  continue;
                } else if (d == '*') {
                  smsTap.feedKeypadDigitInto(composeText, 10);
                  drawUI();
                  continue;
                } else if (d >= '0' && d <= '9') {
                  smsTap.feedKeypadDigitInto(composeText, d - '0');
                  drawUI();
                  continue;
                }
              }
              if (!(ev.xkey.state & (ControlMask | Mod1Mask)) &&
                  !IsCursorKey(sym) && !IsFunctionKey(sym) &&
                  sym != XK_Return && sym != XK_KP_Enter &&
                  sym != XK_BackSpace && sym != XK_Delete &&
                  sym != XK_Escape && sym != XK_Tab &&
                  smsTap.feedXKeyEventInto(composeText, &ev.xkey, neo.xic, &sym)) {
                drawUI();
              }
            }
          }
        } else if (mode == ViewMode::PickContact) {
          if (sym == XK_Up || sym == XK_KP_Up) {
            if (!pickerContacts.empty()) {
              selectedPicker =
                  (selectedPicker - 1 + static_cast<int>(pickerContacts.size())) %
                  static_cast<int>(pickerContacts.size());
              drawUI();
            }
          } else if (sym == XK_Down || sym == XK_KP_Down) {
            if (!pickerContacts.empty()) {
              selectedPicker =
                  (selectedPicker + 1) % static_cast<int>(pickerContacts.size());
              drawUI();
            }
          } else if (sym == XK_Return || sym == XK_KP_Enter) {
            handleSoftkeyAction(true);
          }
        } else if (mode == ViewMode::Options) {
          if (sym == XK_Up || sym == XK_KP_Up) {
            if (!optionsList.empty()) {
              selectedOption =
                  (selectedOption - 1 + static_cast<int>(optionsList.size())) %
                  static_cast<int>(optionsList.size());
              drawUI();
            }
          } else if (sym == XK_Down || sym == XK_KP_Down) {
            if (!optionsList.empty()) {
              selectedOption =
                  (selectedOption + 1) % static_cast<int>(optionsList.size());
              drawUI();
            }
          } else if (sym == XK_Return || sym == XK_KP_Enter) {
            handleSoftkeyAction(true);
          }
        } else if (mode == ViewMode::Blocklist) {
          if (sym == XK_Up || sym == XK_KP_Up) {
            if (!blockList.entries().empty()) {
              int n = static_cast<int>(blockList.entries().size());
              blockSelected = (blockSelected + n - 1) % n;
              drawUI();
            }
          } else if (sym == XK_Down || sym == XK_KP_Down) {
            if (!blockList.entries().empty()) {
              int n = static_cast<int>(blockList.entries().size());
              blockSelected = (blockSelected + 1) % n;
              drawUI();
            }
          } else if (sym == XK_Return || sym == XK_KP_Enter) {
            if (!blockList.entries().empty() && blockSelected >= 0 &&
                blockSelected < static_cast<int>(blockList.entries().size())) {
              std::string num = blockList.entries()[blockSelected].number;
              blockList.unblockNumber(num);
              moveSmsThreadBetweenDirs(num, getBlockDirPath(),
                                       getModemLogDirPath());
              reloadAllData(true);
              {
                std::lock_guard<std::mutex> lk(sendMutex);
                char sb[160];
                std::snprintf(sb, sizeof(sb), _("Unblocked %s"), num.c_str());
                statusBanner = sb;
                statusBannerUntilMs = nowMs() + 1800;
              }
              drawUI();
            }
          }
        } else if (mode == ViewMode::AddBlock) {
          if (sym == XK_Left || sym == XK_KP_Left) {
            TextCursor::moveLeft(addBlockInput, blockCursor);
            drawUI();
          } else if (sym == XK_Right || sym == XK_KP_Right) {
            TextCursor::moveRight(addBlockInput, blockCursor);
            drawUI();
          } else if (sym == XK_Home) {
            TextCursor::moveHome(blockCursor);
            drawUI();
          } else if (sym == XK_End) {
            TextCursor::moveEnd(addBlockInput, blockCursor);
            drawUI();
          } else if (sym == XK_Return || sym == XK_KP_Enter) {
            handleSoftkeyAction(true);
          } else {
            char d = mapDialKey(sym, kc, ev.xkey.state);
            if (d == '#') {
              TextCursor::insertAt(addBlockInput, blockCursor,
                                   addBlockInput.empty() ? "+" : "#");
              drawUI();
            } else if (d != '\0') {
              TextCursor::insertAt(addBlockInput, blockCursor,
                                   std::string(1, d));
              drawUI();
            }
          }
        } else if (mode == ViewMode::ConfirmDelete) {
          if (sym == XK_Up || sym == XK_Down || sym == XK_KP_Up ||
              sym == XK_KP_Down) {
            confirmSelected = 1 - confirmSelected;
            drawUI();
          } else if (sym == XK_Return || sym == XK_KP_Enter) {
            handleSoftkeyAction(true);
          }
        } else if (mode == ViewMode::SelectSim) {
          char d = mapDialKey(sym, kc, ev.xkey.state);
          if (d == '1') {
            simPickIdx = 0;
            handleSoftkeyAction(true);
          } else if (d == '2') {
            simPickIdx = 1;
            handleSoftkeyAction(true);
          } else if (sym == XK_Up || sym == XK_Down || sym == XK_KP_Up ||
                     sym == XK_KP_Down) {
            simPickIdx = 1 - simPickIdx;
            drawUI();
          } else if (sym == XK_Return || sym == XK_KP_Enter) {
            handleSoftkeyAction(true);
          }
        }
      }
    }

    int64_t tNow = nowMs();
    if (visible && softkeyPending != 0 && tNow >= softkeyDeadlineMs) {
      if (querySoftkeysDown(dpy) == 3) {
        softkeyPending = 0;
        sendPluginCommand("xdrawer", "TOGGLE");
      } else {
        bool isLeft = (softkeyPending == 1);
        softkeyPending = 0;
        handleSoftkeyAction(isLeft);
      }
    }

    if (visible && zeroHeld && mode == ViewMode::Compose && composeField == 0 &&
        (tNow - zeroPressMs) >= 420) {
      if (isKeycodeDown(dpy, 19)) {
        if (recipientCursor > 0 && recipientCursor <= composeRecipient.size() &&
            composeRecipient[recipientCursor - 1] == '0') {
          composeRecipient[recipientCursor - 1] = '+';
          drawUI();
        }
      }
      zeroHeld = false;
    }

    if (visible && mode == ViewMode::Compose &&
        smsTap.checkTimeoutInto(composeText, 850)) {
      drawUI();
    }

    int64_t bannerDeadline = 0;
    bool bannerExpired = false;
    {
      std::lock_guard<std::mutex> lk(sendMutex);
      if (!statusBanner.empty() && statusBannerUntilMs > 0) {
        if (tNow >= statusBannerUntilMs) {
          statusBanner.clear();
          statusBannerUntilMs = 0;
          bannerExpired = true;
        } else {
          bannerDeadline = statusBannerUntilMs;
        }
      }
    }
    if (visible && bannerExpired) {
      drawUI();
    }

    int timeoutMs = -1;
    if (visible) {
      if (!initialSoftkeysReleased) {
        timeoutMs = 40;
      }
      if (softkeyPending != 0) {
        int rem = std::max(1, static_cast<int>(softkeyDeadlineMs - tNow));
        timeoutMs = (timeoutMs < 0) ? rem : std::min(timeoutMs, rem);
      }
      if (zeroHeld) {
        int rem = std::max(1, static_cast<int>((zeroPressMs + 420) - tNow));
        timeoutMs = (timeoutMs < 0) ? rem : std::min(timeoutMs, rem);
      }
      if (mode == ViewMode::Compose && smsTap.tapActive) {
        int rem = std::max(1, static_cast<int>(851 - (tNow - smsTap.lastTapMs)));
        timeoutMs = (timeoutMs < 0) ? rem : std::min(timeoutMs, rem);
      }
      if (bannerDeadline > 0) {
        int rem = std::max(1, static_cast<int>(bannerDeadline - tNow));
        timeoutMs = (timeoutMs < 0) ? rem : std::min(timeoutMs, rem);
      }
    }

    struct pollfd pfds[4];
    int nfds = 0;
    pfds[nfds++] = {xfd, POLLIN, 0};
    int fifoIdx = -1;
    if (fifoFd >= 0) {
      fifoIdx = nfds;
      pfds[nfds++] = {fifoFd, POLLIN, 0};
    }
    int pipeIdx = -1;
    if (notifyPipe[0] >= 0) {
      pipeIdx = nfds;
      pfds[nfds++] = {notifyPipe[0], POLLIN, 0};
    }
    int inotifyIdx = -1;
    if (inotifyFd >= 0 && visible) {
      inotifyIdx = nfds;
      pfds[nfds++] = {inotifyFd, POLLIN, 0};
    }

    int pr = ::poll(pfds, nfds, timeoutMs);
    if (pr > 0) {
      if (fifoIdx >= 0 && (pfds[fifoIdx].revents & POLLIN)) {
        for (const auto& cmd : readFifoLines(fifoFd)) {
          if (cmd == "REFRESH") {
            if (reloadAllData(false) && visible) drawUI();
          } else if (handlePluginCommonFifoCmd(cmd, &pt)) {
            if (visible) drawUI();
          } else if (cmd == "RELOAD_THEME") {
            pt.reload();
            reloadAllData(true);
            if (visible) drawUI();
          } else if (cmd == "CLOSE") {
            if (visible) requestExit(true);
          } else if (cmd == "OPEN") {
            showWindow("");
          } else if (cmd.rfind("OPEN ", 0) == 0) {
            showWindow(trimStr(cmd.substr(5)));
          }
        }
      }
      if (pipeIdx >= 0 && (pfds[pipeIdx].revents & POLLIN)) {
        char drain[32];
        while (::read(notifyPipe[0], drain, sizeof(drain)) > 0) {
        }
        std::string sentTo = resolveCanonicalSmsPeer(normalizePhone(composeRecipient), "", &book);
        reloadAllData(true);
        if (!sentTo.empty()) {
          openThreadView(sentTo);
        }
        drawUI();
      }
      if (inotifyIdx >= 0 && (pfds[inotifyIdx].revents & POLLIN)) {
        char ibuf[512];
        while (::read(inotifyFd, ibuf, sizeof(ibuf)) > 0) {
        }
        if (reloadAllData(false) && visible) {
          drawUI();
        }
      }
    }
  }

  hideWindow();
  if (inotifyFd >= 0) ::close(inotifyFd);
  if (fifoFd >= 0) ::close(fifoFd);
  if (notifyPipe[0] >= 0) ::close(notifyPipe[0]);
  if (notifyPipe[1] >= 0) ::close(notifyPipe[1]);
  ::unlink(daemonPidPath.c_str());
  return 0;
}

int sms_plugin_init(const DwmHostApi* host) {
  if (host && host->spawn_plugin) {
    host->spawn_plugin("sms", "--preload");
  }
  return 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin dwm_plugin_entry = {
  DWM_PLUGIN_API_VERSION,
  "sms",
  "Keypad-driven SMS conversation manager and editor integrated with Sxmo",
  sms_plugin_init,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  runSmsApp
};
