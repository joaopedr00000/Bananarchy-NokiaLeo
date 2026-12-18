// SPDX-License-Identifier: GPL-2.0-only
// IRC Client DWM Plugin (irc.so / xirc) for Bananarchy (240x320)
// Features:
// - Multi-server simultaneous connections over OpenSSL TLS or plain TCP
// - IRCv3 capability negotiation (CAP LS 302: sasl, server-time, message-tags,
//   multi-prefix, away-notify, account-notify, chghost, cap-notify)
// - SASL PLAIN authentication + automatic PING/PONG background keepalive
// - Resident background mode with highlight/DM vibration alerts
// - NeoUI 3-tab interface: Chat View, Buffers List, and Server Manager

#include <cstring>
#include "../sxmo-dwm/dwm_plugin.h"
#include "irc_wrap.h"
#include "net_tls.h"
#include "plugin_i18n.h"

#include <fstream>
#include <memory>

namespace {

using namespace bananarchy;

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) {
  gRunning = 0;
}

struct IrcMessageLine {
  std::string timeStr;
  std::string sender;
  std::string text;
  bool isHighlight = false;
  bool isSystem = false;
  mutable std::vector<std::string> wrappedLines;
  mutable int wrappedWidthPx = -1;
  mutable uint64_t wrappedThemeGen = 0;
};

struct IrcBuffer {
  int serverIdx = 0;
  std::string name;  // e.g. "*status*", "#bananarchy", or "nick"
  std::string topic;
  std::vector<IrcMessageLine> lines;
  int unreadCount = 0;
  bool hasHighlight = false;

  void append(const std::string& sender, const std::string& txt,
              bool highlight = false, bool sys = false,
              const std::string& customTime = "") {
    IrcMessageLine m;
    if (!customTime.empty()) {
      m.timeStr = customTime;
    } else {
      time_t now = ::time(nullptr);
      struct tm tmNow {};
      localtime_r(&now, &tmNow);
      char buf[16];
      std::strftime(buf, sizeof(buf), "%H:%M", &tmNow);
      m.timeStr = buf;
    }
    m.sender = sender;
    m.text = txt;
    m.isHighlight = highlight;
    m.isSystem = sys;
    lines.push_back(std::move(m));
    if (lines.size() > 250) {
      lines.erase(lines.begin(), lines.begin() + (lines.size() - 250));
    }
  }
};

struct IrcServerConfig {
  std::string label = "Abjects";
  std::string host = "irc.abjects.net";
  int port = 6697;
  bool useTls = true;
  std::string nick = "bananarchy";
  std::string username = "bananarchy";
  std::string realname = "Bananarchy Linux User";
  std::string saslUser;
  std::string saslPass;
  std::string autoJoin = "#bananarchy";
  bool keepInBackground = true;

  // Runtime state
  std::unique_ptr<NetStream> net;
  std::string state = "DISC";
  bool capNegotiating = false;
  bool saslPending = false;
  bool registered = false;
};

std::string getIrcServersPath() {
  return getHomeDirPath() + "/.config/sxmo/irc_servers.tsv";
}

std::vector<IrcServerConfig> loadIrcServers() {
  std::vector<IrcServerConfig> list;
  std::ifstream in(getIrcServersPath());
  std::string line;
  while (std::getline(in, line)) {
    line = trimStr(line);
    if (line.empty() || line[0] == '#') continue;
    std::vector<std::string> c;
    std::stringstream ss(line);
    std::string col;
    while (std::getline(ss, col, '\t')) c.push_back(col);
    if (c.size() >= 10) {
      IrcServerConfig s;
      s.label = c[0];
      s.host = c[1];
      s.port = std::max(1, std::atoi(c[2].c_str()));
      s.useTls = (c[3] == "1" || toLowerStr(c[3]) == "true");
      s.nick = c[4];
      s.username = c[5];
      s.realname = c[6];
      s.saslUser = c[7];
      s.saslPass = c[8];
      s.autoJoin = c[9];
      if (c.size() >= 11) {
        s.keepInBackground = (c[10] == "1" || toLowerStr(c[10]) == "true");
      }
      list.push_back(std::move(s));
    }
  }
  if (list.empty()) {
    IrcServerConfig def;
    def.label = "Abjects";
    def.host = "irc.abjects.net";
    def.port = 6697;
    def.useTls = true;
    def.nick = "banana" + std::to_string(::getpid() % 900 + 100);
    def.username = "bananarchy";
    def.realname = "Bananarchy Linux";
    def.autoJoin = "#bananarchy";
    list.push_back(std::move(def));
  }
  return list;
}

void saveIrcServers(const std::vector<IrcServerConfig>& list) {
  std::string path = getIrcServersPath();
  ContactBook::ensureParentDir(path);
  std::ofstream out(path, std::ios::trunc);
  if (!out.is_open()) return;
  for (const auto& s : list) {
    out << s.label << "\t" << s.host << "\t" << s.port << "\t"
        << (s.useTls ? "1" : "0") << "\t" << s.nick << "\t" << s.username
        << "\t" << s.realname << "\t" << s.saslUser << "\t" << s.saslPass
        << "\t" << s.autoJoin << "\t" << (s.keepInBackground ? "1" : "0")
        << "\n";
  }
}

int irc_run_main(int argc, char** argv) {
  gRunning = 1;
  bool isPreload = false;
  std::string initCmd;
  for (int i = 1; i < argc; ++i) {
    if (!argv[i] || !argv[i][0]) continue;
    if (std::strcmp(argv[i], "--preload") == 0) isPreload = true;
    else {
      if (!initCmd.empty()) initCmd.push_back(' ');
      initCmd += argv[i];
    }
  }

  std::string forwarded = isPreload ? "NOP" : (initCmd.empty() ? "OPEN" : ("OPEN " + initCmd));
  if (sendPluginCommand("irc", forwarded)) {
    return 0;
  }

  std::string daemonPidPath = getPluginDaemonPidPath("irc");
  std::string activePidPath = getRuntimeFile("xirc.pid");
  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));
  int fifoFd = setupPluginDaemonFifo("irc");

  struct sigaction sa {};
  sa.sa_handler = handleSignal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, nullptr);
  sigaction(SIGINT, &sa, nullptr);

  NeoWindow neo;
  if (!neo.create("xirc", "XIrc", _("IRC Client"))) {
    if (fifoFd >= 0) ::close(fifoFd);
    ::unlink(daemonPidPath.c_str());
    return 1;
  }
  neo.bindAsActiveContext();
  initPluginI18n(&neo.theme);

  std::vector<IrcServerConfig> servers = loadIrcServers();
  std::vector<IrcBuffer> buffers;
  int activeBufIdx = 0;

  auto findOrCreateBuffer = [&](int srvIdx, const std::string& name) -> int {
    std::string lowName = toLowerStr(name);
    for (size_t i = 0; i < buffers.size(); ++i) {
      if (buffers[i].serverIdx == srvIdx &&
          toLowerStr(buffers[i].name) == lowName) {
        return static_cast<int>(i);
      }
    }
    IrcBuffer b;
    b.serverIdx = srvIdx;
    b.name = name;
    buffers.push_back(std::move(b));
    return static_cast<int>(buffers.size()) - 1;
  };

  for (size_t i = 0; i < servers.size(); ++i) {
    findOrCreateBuffer(static_cast<int>(i), "*status*");
  }

  auto sendIrcRaw = [&](int srvIdx, const std::string& rawLine) -> bool {
    if (srvIdx < 0 || srvIdx >= static_cast<int>(servers.size())) return false;
    auto& s = servers[srvIdx];
    if (!s.net || !s.net->isConnected()) return false;
    return s.net->sendStr(rawLine + "\r\n");
  };

  auto connectServer = [&](int srvIdx) -> bool {
    if (srvIdx < 0 || srvIdx >= static_cast<int>(servers.size())) return false;
    auto& s = servers[srvIdx];
    s.net = std::make_unique<NetStream>();
    int stBuf = findOrCreateBuffer(srvIdx, "*status*");
    buffers[stBuf].append("*", trFmt(_("Connecting to %s:%d%s"),
                                     s.host.c_str(), s.port,
                                     s.useTls ? _(" (TLS)...") : "..."),
                          false, true);
    if (!s.net->connectTcp(s.host, s.port, 6000)) {
      buffers[stBuf].append("!", trFmt(_("Connect failed: %s"), s.net->lastError().c_str()),
                            false, true);
      s.net->close();
      s.state = "ERR";
      return false;
    }
    if (s.useTls && !s.net->startTls(s.host, 6000)) {
      buffers[stBuf].append("!", trFmt(_("TLS failed: %s"), s.net->lastError().c_str()),
                            false, true);
      s.net->close();
      s.state = "TLS ERR";
      return false;
    }
    s.state = s.useTls ? "TLS..." : "CONN...";
    s.capNegotiating = true;
    s.saslPending = false;
    s.registered = false;

    sendIrcRaw(srvIdx, "CAP LS 302");
    if (s.nick.empty()) s.nick = "banana";
    if (s.username.empty()) s.username = s.nick;
    if (s.realname.empty()) s.realname = s.nick;
    sendIrcRaw(srvIdx, "NICK " + s.nick);
    sendIrcRaw(srvIdx, "USER " + s.username + " 0 * :" + s.realname);
    activeBufIdx = stBuf;
    return true;
  };

  auto disconnectServer = [&](int srvIdx, const std::string& reason = "Bananarchy IRC") {
    if (srvIdx < 0 || srvIdx >= static_cast<int>(servers.size())) return;
    auto& s = servers[srvIdx];
    if (s.net && s.net->isConnected()) {
      sendIrcRaw(srvIdx, "QUIT :" + reason);
      s.net->close();
    }
    s.state = "DISC";
    s.registered = false;
    int stBuf = findOrCreateBuffer(srvIdx, "*status*");
    buffers[stBuf].append("*", trFmt(_("Disconnected from %s"), s.label.c_str()),
                          false, true);
  };

  bool visible = false;
  int activeTab = 0;  // 0=Chat, 1=Buffers, 2=Servers
  int chatScrollBack = 0;
  std::string chatInput;
  int selectedRow = 0;
  int scrollOffset = 0;
  bool menuOpen = false;
  int menuSel = 0;
  uint64_t themeGen = 1;

  // Server editor modal
  bool editModalOpen = false;
  int editSrvIdx = -1;
  int editFieldIdx = 0;
  IrcServerConfig editDraft;

  auto handleIncomingIrcLine = [&](int srvIdx, std::string line) {
    if (line.empty()) return;
    auto& srv = servers[srvIdx];
    int stBuf = findOrCreateBuffer(srvIdx, "*status*");

    // 1. Parse optional IRCv3 @tags prefix
    std::string serverTimeHHMM;
    if (line[0] == '@') {
      size_t sp = line.find(' ');
      if (sp != std::string::npos) {
        std::string tags = line.substr(1, sp - 1);
        line = trimStr(line.substr(sp + 1));
        size_t tpos = tags.find("time=");
        if (tpos != std::string::npos) {
          size_t tend = tags.find(';', tpos);
          std::string iso = tags.substr(
              tpos + 5, (tend == std::string::npos) ? std::string::npos : (tend - tpos - 5));
          size_t tchar = iso.find('T');
          if (tchar != std::string::npos && tchar + 6 <= iso.size()) {
            serverTimeHHMM = iso.substr(tchar + 1, 5);
          }
        }
      }
    }

    // 2. Parse prefix (:nick!user@host)
    std::string prefix;
    std::string senderNick = "*";
    if (!line.empty() && line[0] == ':') {
      size_t sp = line.find(' ');
      if (sp != std::string::npos) {
        prefix = line.substr(1, sp - 1);
        line = trimStr(line.substr(sp + 1));
        size_t bang = prefix.find('!');
        senderNick = (bang == std::string::npos) ? prefix : prefix.substr(0, bang);
      }
    }

    // 3. Split command and args / trailing (:...)
    std::string trailing;
    size_t trailPos = line.find(" :");
    std::string head = (trailPos == std::string::npos) ? line : line.substr(0, trailPos);
    if (trailPos != std::string::npos) {
      trailing = line.substr(trailPos + 2);
    }
    std::istringstream hss(head);
    std::string cmd;
    hss >> cmd;
    std::vector<std::string> params;
    std::string p;
    while (hss >> p) params.push_back(p);
    cmd = toLowerStr(cmd);

    if (cmd == "ping") {
      sendIrcRaw(srvIdx, "PONG :" + (trailing.empty() ? (params.empty() ? "server" : params[0]) : trailing));
      return;
    }

    if (cmd == "cap") {
      std::string sub = (params.size() >= 2) ? toLowerStr(params[1]) : "";
      if (sub == "ls") {
        std::string reqCaps;
        std::string avail = toLowerStr(trailing);
        const char* want[] = {
          "sasl", "server-time", "message-tags", "multi-prefix",
          "away-notify", "account-notify", "chghost", "cap-notify"
        };
        for (const char* w : want) {
          if (avail.find(w) != std::string::npos) {
            if (std::strcmp(w, "sasl") == 0 && srv.saslUser.empty()) continue;
            if (!reqCaps.empty()) reqCaps.push_back(' ');
            reqCaps += w;
          }
        }
        if (!reqCaps.empty()) {
          sendIrcRaw(srvIdx, "CAP REQ :" + reqCaps);
        } else {
          srv.capNegotiating = false;
          sendIrcRaw(srvIdx, "CAP END");
        }
      } else if (sub == "ack") {
        if (toLowerStr(trailing).find("sasl") != std::string::npos &&
            !srv.saslUser.empty()) {
          srv.saslPending = true;
          sendIrcRaw(srvIdx, "AUTHENTICATE PLAIN");
        } else {
          srv.capNegotiating = false;
          sendIrcRaw(srvIdx, "CAP END");
        }
      } else if (sub == "nak") {
        srv.capNegotiating = false;
        sendIrcRaw(srvIdx, "CAP END");
      }
      return;
    }

    if (cmd == "authenticate") {
      if ((trailing == "+" || (!params.empty() && params[0] == "+")) &&
          srv.saslPending) {
        std::string rawAuth;
        rawAuth.push_back('\0');
        rawAuth += srv.saslUser;
        rawAuth.push_back('\0');
        rawAuth += srv.saslPass;
        sendIrcRaw(srvIdx, "AUTHENTICATE " + base64EncodeStr(rawAuth));
      }
      return;
    }

    if (cmd == "903" || cmd == "904" || cmd == "905") {
      srv.saslPending = false;
      srv.capNegotiating = false;
      sendIrcRaw(srvIdx, "CAP END");
      buffers[stBuf].append("*", (cmd == "903") ? _("SASL auth succeeded") : _("SASL auth failed"),
                            false, true, serverTimeHHMM);
      return;
    }

    if (cmd == "001") {
      srv.registered = true;
      srv.state = srv.useTls ? "ONLINE(TLS)" : "ONLINE";
      if (!params.empty() && !params[0].empty() && params[0] != "*") {
        srv.nick = params[0];
      }
      buffers[stBuf].append("*", trailing, false, true, serverTimeHHMM);
      if (!srv.autoJoin.empty()) {
        std::stringstream ss(srv.autoJoin);
        std::string ch;
        while (std::getline(ss, ch, ',')) {
          ch = trimStr(ch);
          if (!ch.empty()) {
            sendIrcRaw(srvIdx, "JOIN " + ch);
          }
        }
      }
      return;
    }

    if (cmd == "433") {
      // ERR_NICKNAMEINUSE: automatically pick an alternate nickname if registering
      buffers[stBuf].append("!", trailing.empty() ? _("Nickname in use") : trailing,
                            false, true, serverTimeHHMM);
      if (!srv.registered) {
        srv.nick += "_";
        sendIrcRaw(srvIdx, "NICK " + srv.nick);
      }
      return;
    }

    if (cmd == "nick") {
      std::string newNick = !trailing.empty() ? trailing : (params.empty() ? "" : params[0]);
      if (!newNick.empty()) {
        if (toLowerStr(senderNick) == toLowerStr(srv.nick)) {
          srv.nick = newNick;
        }
        buffers[stBuf].append("*", trFmt(_("%s is now known as %s"),
                                         senderNick.c_str(), newNick.c_str()),
                              false, true, serverTimeHHMM);
      }
      return;
    }

    if (cmd == "470" && params.size() >= 3) {
      // Channel forward (e.g. #bananarchy -> ##bananarchy)
      std::string oldCh = toLowerStr(params[1]);
      std::string newCh = params[2];
      for (auto& b : buffers) {
        if (b.serverIdx == srvIdx && toLowerStr(b.name) == oldCh) {
          b.name = newCh;
          break;
        }
      }
      buffers[stBuf].append("*", trFmt(_("%s forwarded to %s"),
                                       params[1].c_str(), newCh.c_str()),
                            false, true, serverTimeHHMM);
      return;
    }

    if (cmd == "join") {
      std::string chan = !trailing.empty() ? trailing : (params.empty() ? "" : params[0]);
      if (!chan.empty()) {
        int bIdx = findOrCreateBuffer(srvIdx, chan);
        buffers[bIdx].append("*", trFmt(_("%s joined %s"), senderNick.c_str(), chan.c_str()),
                             false, true, serverTimeHHMM);
        if (toLowerStr(senderNick) == toLowerStr(srv.nick) || !srv.registered) {
          activeBufIdx = bIdx;
          if (activeTab == 1) {
            selectedRow = bIdx;
          }
        }
      }
      return;
    }

    if (cmd == "part") {
      std::string chan = params.empty() ? "" : params[0];
      if (!chan.empty()) {
        int bIdx = findOrCreateBuffer(srvIdx, chan);
        buffers[bIdx].append("*", trFmt(_("%s left %s"), senderNick.c_str(), chan.c_str()),
                             false, true, serverTimeHHMM);
      }
      return;
    }

    if (cmd == "privmsg" || cmd == "notice") {
      std::string target = params.empty() ? "*status*" : params[0];
      bool isChan = (!target.empty() && (target[0] == '#' || target[0] == '&'));
      std::string bufName = isChan ? target : (cmd == "notice" ? "*status*" : senderNick);
      int bIdx = findOrCreateBuffer(srvIdx, bufName);
      bool hl = (!isChan && cmd == "privmsg") ||
                (toLowerStr(trailing).find(toLowerStr(srv.nick)) != std::string::npos);

      std::string displayTxt = trailing;
      if (displayTxt.size() >= 7 && displayTxt[0] == '\x01' &&
          displayTxt.rfind("\x01" "ACTION ", 0) == 0) {
        displayTxt = "* " + senderNick + " " +
                     displayTxt.substr(8, displayTxt.size() - 9);
        buffers[bIdx].append("*", displayTxt, hl, false, serverTimeHHMM);
      } else {
        buffers[bIdx].append(senderNick, displayTxt, hl, cmd == "notice",
                             serverTimeHHMM);
      }
      if (bIdx != activeBufIdx || !visible) {
        buffers[bIdx].unreadCount++;
        if (hl) {
          buffers[bIdx].hasHighlight = true;
          runAsyncCmd("PATH=\"$HOME/.config/sxmo/hooks:/usr/share/sxmo/default_hooks:$PATH\" "
                      "sxmo_hook_notification.sh >/dev/null 2>&1");
        }
      }
      return;
    }

    if (cmd == "332" && params.size() >= 2) {
      int bIdx = findOrCreateBuffer(srvIdx, params[1]);
      buffers[bIdx].topic = trailing;
      buffers[bIdx].append("*", trFmt(_("Topic: %s"), trailing.c_str()), false, true, serverTimeHHMM);
      return;
    }

    if (cmd == "353" && params.size() >= 3) {
      int bIdx = findOrCreateBuffer(srvIdx, params[2]);
      buffers[bIdx].append("*", trFmt(_("Users: %s"), trailing.c_str()), false, true, serverTimeHHMM);
      return;
    }

    if (cmd == "366") {
      return;
    }

    if (!trailing.empty()) {
      buffers[stBuf].append(senderNick, trailing, false, true, serverTimeHHMM);
    }
  };

  auto closeBufferAt = [&](int targetIdx, const std::string& partReason = "") {
    if (buffers.empty()) return;
    targetIdx = std::clamp(targetIdx, 0, static_cast<int>(buffers.size()) - 1);
    int srvIdx = buffers[targetIdx].serverIdx;
    std::string bName = buffers[targetIdx].name;

    if (bName == "*status*") {
      // Never erase a server's *status* buffer; clear its scrollback instead
      buffers[targetIdx].lines.clear();
      buffers[targetIdx].unreadCount = 0;
      buffers[targetIdx].hasHighlight = false;
      buffers[targetIdx].append("*", _("Status buffer cleared"), false, true);
      return;
    }

    if (!bName.empty() && (bName[0] == '#' || bName[0] == '&')) {
      sendIrcRaw(srvIdx, "PART " + bName + (partReason.empty() ? "" : (" :" + partReason)));
    }

    if (buffers.size() <= 1) {
      buffers[targetIdx].name = "*status*";
      buffers[targetIdx].lines.clear();
      return;
    }

    buffers.erase(buffers.begin() + targetIdx);

    if (activeBufIdx == targetIdx) {
      int fallback = -1;
      for (int i = std::min(targetIdx, static_cast<int>(buffers.size()) - 1); i >= 0; --i) {
        if (buffers[i].serverIdx == srvIdx) {
          fallback = i;
          break;
        }
      }
      if (fallback < 0) {
        for (size_t i = 0; i < buffers.size(); ++i) {
          if (buffers[i].serverIdx == srvIdx) {
            fallback = static_cast<int>(i);
            break;
          }
        }
      }
      activeBufIdx = (fallback >= 0)
                         ? fallback
                         : std::clamp(targetIdx - 1, 0, static_cast<int>(buffers.size()) - 1);
    } else if (activeBufIdx > targetIdx) {
      --activeBufIdx;
    }
    selectedRow = std::clamp(selectedRow, 0, static_cast<int>(buffers.size()) - 1);
  };

  auto submitChatLine = [&]() {
    chatInput = neoui_input_get_text();
    std::string line = trimStr(chatInput);
    if (line.empty()) return;
    chatInput.clear();
    neoui_input_reset("");

    activeBufIdx = std::clamp(activeBufIdx, 0, static_cast<int>(buffers.size()) - 1);
    int srvIdx = buffers[activeBufIdx].serverIdx;
    if ((!servers[srvIdx].net || !servers[srvIdx].net->isConnected()) &&
        buffers[activeBufIdx].name == "*status*") {
      for (size_t i = 0; i < servers.size(); ++i) {
        if (servers[i].net && servers[i].net->isConnected()) {
          srvIdx = static_cast<int>(i);
          break;
        }
      }
    }
    auto& srv = servers[srvIdx];

    if (line[0] == '/') {
      std::istringstream iss(line.substr(1));
      std::string cmd;
      iss >> cmd;
      std::string rest;
      std::getline(iss, rest);
      rest = trimStr(rest);
      std::string low = toLowerStr(cmd);

      if (low == "join" || low == "j") {
        if (!rest.empty()) {
          std::istringstream css(rest);
          std::string chTok;
          int lastJoined = -1;
          while (std::getline(css, chTok, ',')) {
            chTok = trimStr(chTok);
            if (chTok.empty()) continue;
            size_t sp = chTok.find(' ');
            std::string chName = (sp == std::string::npos) ? chTok : chTok.substr(0, sp);
            if (chName[0] != '#' && chName[0] != '&') chName = "#" + chName;
            lastJoined = findOrCreateBuffer(srvIdx, chName);
            if (!sendIrcRaw(srvIdx, "JOIN " + chTok)) {
              buffers[lastJoined].append("!", _("Not connected (Servers -> Connect)"), false, true);
            }
          }
          if (lastJoined >= 0) {
            activeBufIdx = lastJoined;
            chatScrollBack = 0;
          }
        }
      } else if (low == "part" || low == "leave" || low == "close") {
        closeBufferAt(activeBufIdx, rest);
        chatScrollBack = 0;
      } else if (low == "msg" || low == "query") {
        std::istringstream mss(rest);
        std::string target, text;
        mss >> target;
        std::getline(mss, text);
        text = trimStr(text);
        if (!target.empty()) {
          int bIdx = findOrCreateBuffer(srvIdx, target);
          activeBufIdx = bIdx;
          if (!text.empty()) {
            sendIrcRaw(srvIdx, "PRIVMSG " + target + " :" + text);
            buffers[bIdx].append(srv.nick, text);
          }
        }
      } else if (low == "me") {
        std::string target = buffers[activeBufIdx].name;
        if (target != "*status*") {
          sendIrcRaw(srvIdx, "PRIVMSG " + target + " :\x01" "ACTION " + rest + "\x01");
          buffers[activeBufIdx].append("*", "* " + srv.nick + " " + rest);
        }
      } else if (low == "nick") {
        if (!rest.empty()) {
          srv.nick = rest;
          sendIrcRaw(srvIdx, "NICK " + rest);
        }
      } else if (low == "clear") {
        buffers[activeBufIdx].lines.clear();
      } else if (low == "connect") {
        connectServer(srvIdx);
      } else if (low == "disconnect" || low == "quit") {
        disconnectServer(srvIdx, rest.empty() ? "Bye" : rest);
      } else if (low == "raw" || low == "quote") {
        sendIrcRaw(srvIdx, rest);
      } else {
        sendIrcRaw(srvIdx, cmd + (rest.empty() ? "" : (" " + rest)));
      }
      return;
    }

    std::string target = buffers[activeBufIdx].name;
    if (target == "*status*") {
      if (!sendIrcRaw(srvIdx, line)) {
        buffers[activeBufIdx].append("!", _("Not connected (Servers -> Connect)"), false, true);
      } else {
        buffers[activeBufIdx].append(srv.nick, line, false, true);
      }
    } else {
      if (!sendIrcRaw(srvIdx, "PRIVMSG " + target + " :" + line)) {
        buffers[activeBufIdx].append("!", _("Not connected (Servers -> Connect)"), false, true);
      } else {
        buffers[activeBufIdx].append(srv.nick, line);
      }
    }
  };

  auto syncEditInput = [&]() {
    if (!editModalOpen) {
      neoui_input_set_mode(NEO_INPUT_ABC_LOWER);
      neoui_input_reset(chatInput.c_str());
      return;
    }
    if (editFieldIdx == 0) {
      neoui_input_set_mode(NEO_INPUT_ABC_TITLE);
      neoui_input_reset(editDraft.label.c_str());
    } else if (editFieldIdx == 1) {
      neoui_input_set_mode(NEO_INPUT_ABC_LOWER);
      neoui_input_reset(editDraft.host.c_str());
    } else if (editFieldIdx == 2) {
      neoui_input_set_mode(NEO_INPUT_123);
      neoui_input_reset(std::to_string(editDraft.port).c_str());
    } else if (editFieldIdx == 4) {
      neoui_input_set_mode(NEO_INPUT_ABC_LOWER);
      neoui_input_reset(editDraft.nick.c_str());
    } else if (editFieldIdx == 5) {
      neoui_input_set_mode(NEO_INPUT_ABC_LOWER);
      neoui_input_reset(editDraft.saslUser.c_str());
    } else if (editFieldIdx == 6) {
      neoui_input_set_mode(NEO_INPUT_ABC_LOWER);
      neoui_input_reset(editDraft.saslPass.c_str());
    } else if (editFieldIdx == 7) {
      neoui_input_set_mode(NEO_INPUT_ABC_LOWER);
      neoui_input_reset(editDraft.autoJoin.c_str());
    }
  };

  auto applyEditInput = [&]() {
    std::string txt = neoui_input_get_text();
    if (!editModalOpen) {
      chatInput = txt;
      return;
    }
    if (editFieldIdx == 0) editDraft.label = txt;
    else if (editFieldIdx == 1) editDraft.host = txt;
    else if (editFieldIdx == 2) editDraft.port = std::max(1, std::atoi(txt.c_str()));
    else if (editFieldIdx == 4) {
      editDraft.nick = txt;
      editDraft.username = txt;
    } else if (editFieldIdx == 5) editDraft.saslUser = txt;
    else if (editFieldIdx == 6) editDraft.saslPass = txt;
    else if (editFieldIdx == 7) editDraft.autoJoin = txt;
  };

  auto render = [&]() {
    if (!visible) return;
    neo.bindAsActiveContext();
    neoui_begin_frame();

    activeBufIdx = std::clamp(activeBufIdx, 0, static_cast<int>(buffers.size()) - 1);
    auto& curBuf = buffers[activeBufIdx];
    curBuf.unreadCount = 0;
    curBuf.hasHighlight = false;
    int srvIdx = std::clamp(curBuf.serverIdx, 0, static_cast<int>(servers.size()) - 1);

    neoui_draw_header(kIconGlobe, NEO_TEXT_GREEN, curBuf.name.c_str(),
                      servers[srvIdx].state.c_str());
    neoui_draw_tabs(_("Chat|Buffers|Servers"), activeTab, 34, 24);

    constexpr int kBodyY = 58;
    constexpr int kBodyH = 296 - kBodyY - NEO_SOFTBAR_H;

    if (activeTab == 0) {
      constexpr int kTextX = 4;
      constexpr int kWrapW = 228;
      constexpr int kContIndent = 8;
      const int inputW = neoui_width() - 8;
      const char* draft = neoui_input_get_text();
      const int inputH = neoui_text_width(NEO_FONT_MAIN, draft) > inputW - 14 ||
                         std::strchr(draft, '\n') ? 72 : 26;
      int msgAreaH = kBodyH - 22 - inputH;
      int lineH = 16;
      int maxLines = std::max(1, msgAreaH / lineH);

      struct VisualChatRow {
        const std::string* text;
        int colorRole;
        bool isContinuation;
      };
      std::vector<VisualChatRow> visualRows;
      visualRows.reserve(curBuf.lines.size() * 2);

      for (const auto& m : curBuf.lines) {
        if (m.wrappedWidthPx != kWrapW || m.wrappedThemeGen != themeGen) {
          std::string formatted =
              formatIrcMessageText(m.timeStr, m.sender, m.text);
          m.wrappedLines = wrapIrcMessageWithPango(
              neo.layoutSmall, formatted, kWrapW, kContIndent);
          m.wrappedWidthPx = kWrapW;
          m.wrappedThemeGen = themeGen;
        }
        int col = NEO_TEXT_LIGHT;
        if (m.isHighlight) col = NEO_TEXT_YELLOW;
        else if (m.isSystem) col = NEO_TEXT_MUTED;
        for (size_t wi = 0; wi < m.wrappedLines.size(); ++wi) {
          visualRows.push_back({&m.wrappedLines[wi], col, wi > 0});
        }
      }

      int totalRows = static_cast<int>(visualRows.size());
      int startRow = computeChatViewport(totalRows, maxLines, chatScrollBack);

      neoui_set_clip(kTextX, kBodyY, kWrapW, msgAreaH);
      for (int i = 0; i < maxLines && (startRow + i) < totalRows; ++i) {
        const auto& r = visualRows[startRow + i];
        int rx = kTextX + (r.isContinuation ? kContIndent : 0);
        int y = kBodyY + 2 + i * lineH;
        neoui_draw_text(NEO_FONT_SMALL, r.colorRole, rx, y, lineH,
                        r.text->c_str(), kTextX + kWrapW - rx);
      }
      neoui_reset_clip();
      if (totalRows > maxLines) {
        neoui_draw_scrollbar(236, kBodyY, msgAreaH, totalRows, maxLines,
                             startRow);
      }

      neoui_draw_input_box(4, kBodyY + msgAreaH, inputW, inputH, 1, "",
                           neoui_input_get_text(), _("Message or /join #chan"), 0);
      neoui_draw_multitap_bar(0, 296 - NEO_SOFTBAR_H - 20, 240, 20,
                              _("[OK/Call] Send  [*] Mode"));
      neoui_draw_softkeys(_("Menu"), _("SEND"), _("BG/Close"));
    } else if (activeTab == 1) {
      int rowH = 38;
      int maxVis = kBodyH / rowH;
      selectedRow = std::clamp(selectedRow, 0, static_cast<int>(buffers.size()) - 1);
      if (selectedRow < scrollOffset) scrollOffset = selectedRow;
      if (selectedRow >= scrollOffset + maxVis) scrollOffset = selectedRow - maxVis + 1;
      for (int i = 0; i < maxVis && (scrollOffset + i) < static_cast<int>(buffers.size()); ++i) {
        int idx = scrollOffset + i;
        const auto& b = buffers[idx];
        int bSrv = std::clamp(b.serverIdx, 0, static_cast<int>(servers.size()) - 1);
        std::string srvLbl = servers[bSrv].label + " (" + servers[bSrv].nick + ") [" +
                             servers[bSrv].state + "]";
        std::string badge = b.unreadCount > 0 ? ("+" + std::to_string(b.unreadCount))
                                              : (idx == activeBufIdx ? _("ACTIVE") : "");
        int col = b.hasHighlight ? NEO_TEXT_YELLOW
                  : (idx == activeBufIdx ? NEO_TEXT_GREEN : NEO_TEXT_LIGHT);
        neoui_draw_list_row(idx, kBodyY + i * rowH, rowH, idx == selectedRow ? 1 : 0,
                            kIconList, col, b.name.c_str(), srvLbl.c_str(),
                            badge.c_str());
      }
      neoui_draw_scrollbar(236, kBodyY, kBodyH, static_cast<int>(buffers.size()),
                           maxVis, scrollOffset);
      neoui_draw_softkeys(_("Menu"), _("OPEN"), _("Back"));
    } else {
      int rowH = 42;
      int maxVis = kBodyH / rowH;
      selectedRow = std::clamp(selectedRow, 0, static_cast<int>(servers.size()) - 1);
      if (selectedRow < scrollOffset) scrollOffset = selectedRow;
      if (selectedRow >= scrollOffset + maxVis) scrollOffset = selectedRow - maxVis + 1;
      for (int i = 0; i < maxVis && (scrollOffset + i) < static_cast<int>(servers.size()); ++i) {
        int idx = scrollOffset + i;
        const auto& s = servers[idx];
        std::string sub = s.nick + "@" + s.host + ":" + std::to_string(s.port);
        int col = (s.state.rfind("ONLINE", 0) == 0) ? NEO_TEXT_GREEN : NEO_TEXT_MUTED;
        neoui_draw_list_row(idx, kBodyY + i * rowH, rowH, idx == selectedRow ? 1 : 0,
                            kIconGlobe, col, s.label.c_str(), sub.c_str(),
                            s.state.c_str());
      }
      neoui_draw_scrollbar(236, kBodyY, kBodyH, static_cast<int>(servers.size()),
                           maxVis, scrollOffset);
      neoui_draw_softkeys(_("Menu"), _("CONN/DISC"), _("Back"));
    }

    if (editModalOpen) {
      neoui_draw_modal_box(4, 28, 232, 238, kIconEdit, NEO_TEXT_YELLOW,
                           editSrvIdx < 0 ? _("Add IRC Server") : _("Edit IRC Server"));
      static const char* const labels[9] = {
        N_("Label"), N_("Host"), N_("Port"), N_("TLS"), N_("Nick"), N_("SASL User"),
        N_("SASL Pass"), N_("AutoJoin"), N_("BG Mode")
      };
      std::string vals[9] = {
        editDraft.label, editDraft.host, std::to_string(editDraft.port),
        editDraft.useTls ? _("ON") : _("OFF"), editDraft.nick, editDraft.saslUser,
        editDraft.saslPass.empty() ? "" : "******", editDraft.autoJoin,
        editDraft.keepInBackground ? _("ON") : _("OFF")
      };
      int startF = std::max(0, std::min(editFieldIdx - 1, 5));
      for (int i = 0; i < 3 && (startF + i) < 9; ++i) {
        int f = startF + i;
        bool isText = (f != 3 && f != 8);
        std::string v = (f == editFieldIdx && isText) ? neoui_input_get_text() : vals[f];
        std::string rowStr = trFmt(_("%s: %s"), _(labels[f]), v.c_str());
        neoui_draw_list_row(f, 56 + i * 32, 32, f == editFieldIdx ? 1 : 0,
                            kIconKey, f == editFieldIdx ? NEO_TEXT_YELLOW : NEO_TEXT_MUTED,
                            rowStr.c_str(), "", "");
      }
      if (editFieldIdx != 3 && editFieldIdx != 8) {
        neoui_draw_input_box(6, 154, 228, 42, 1, _(labels[editFieldIdx]),
                             neoui_input_get_text(), "",
                             editFieldIdx == 6 ? 1 : 0);
      }
      neoui_draw_multitap_bar(6, 204, 228, 22, _("[*] Mode  [OK] Toggle"));
      neoui_draw_softkeys(_("Save"), _("EDIT"), _("Cancel"));
    } else if (menuOpen) {
      neoui_draw_menu_popup(
          _("Connect / Disconnect|Add Server|Edit Selected Server|Join #bananarchy|Close Buffer"),
          nullptr, menuSel, 5);
    }

    neoui_end_frame();
  };

  auto openWindow = [&]() {
    if (isDuressMode() || isPhonePasscodeLocked()) return;
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    closeOtherPlugins("irc");
    visible = true;
    neoui_show();
    syncEditInput();
    render();
  };

  auto closeWindow = [&]() {
    if (!visible) return;
    visible = false;
    editModalOpen = false;
    menuOpen = false;
    for (size_t i = 0; i < servers.size(); ++i) {
      if (!servers[i].keepInBackground) {
        disconnectServer(static_cast<int>(i));
      }
    }
    neoui_hide();
    ::unlink(activePidPath.c_str());
  };

  if (!isPreload) {
    openWindow();
  }

  while (gRunning) {
    for (const std::string& cmd : readFifoLines(fifoFd)) {
      if (cmd == "NOP") continue;
      if (cmd == "CLOSE") closeWindow();
      else if (cmd == "RELOAD_THEME") {
        if (isDuressMode()) {
          for (size_t i = 0; i < servers.size(); ++i) {
            disconnectServer(static_cast<int>(i));
          }
          closeWindow();
          continue;
        }
        neo.reloadTheme();
        ++themeGen;
        if (visible) render();
      } else if (cmd == "RELOAD_LOCALE") {
        neo.bindAsActiveContext();
        handlePluginCommonFifoCmd(cmd, &neo.theme);
        ++themeGen;
        if (visible) render();
      } else if (cmd == "RELOAD_KBD") {
        neo.bindAsActiveContext();
        handlePluginCommonFifoCmd(cmd, &neo.theme);
        if (visible) render();
      } else if (cmd == "OPEN" || cmd.rfind("OPEN ", 0) == 0) {
        openWindow();
      }
    }

    // Pump all active IRC server sockets (even while UI window is hidden in background mode!)
    for (size_t i = 0; i < servers.size(); ++i) {
      if (!servers[i].net || !servers[i].net->isConnected()) continue;
      int r = servers[i].net->pumpRx(0);
      std::string line;
      bool anyLine = false;
      while (servers[i].net->popLine(line)) {
        handleIncomingIrcLine(static_cast<int>(i), line);
        anyLine = true;
      }
      if (r < 0) {
        servers[i].net->close();
        servers[i].state = "DISC";
        servers[i].registered = false;
        int stBuf = findOrCreateBuffer(static_cast<int>(i), "*status*");
        buffers[stBuf].append("!", _("Connection closed by server"), false, true);
        anyLine = true;
      }
      if (anyLine && visible) {
        render();
      }
    }

    if (visible) {
      neo.bindAsActiveContext();
      int ev = neoui_poll_event(0);
      while (ev != NEO_EV_NONE) {
        if (ev == NEO_EV_EXPOSE || ev == NEO_EV_THEME_RELOAD ||
            ev == NEO_EV_LOCALE_RELOAD || ev == NEO_EV_KBD_RELOAD) {
          if (ev == NEO_EV_THEME_RELOAD || ev == NEO_EV_LOCALE_RELOAD) ++themeGen;
          render();
        } else if (ev == NEO_EV_CLOSE_REQ) {
          closeWindow();
          break;
        } else if (ev == NEO_EV_SOFTKEY_LEFT) {
          if (editModalOpen) {
            applyEditInput();
            if (editSrvIdx < 0) {
              servers.push_back(std::move(editDraft));
              findOrCreateBuffer(static_cast<int>(servers.size()) - 1, "*status*");
            } else if (editSrvIdx < static_cast<int>(servers.size())) {
              servers[editSrvIdx].label = editDraft.label;
              servers[editSrvIdx].host = editDraft.host;
              servers[editSrvIdx].port = editDraft.port;
              servers[editSrvIdx].useTls = editDraft.useTls;
              servers[editSrvIdx].nick = editDraft.nick;
              servers[editSrvIdx].username = editDraft.username;
              servers[editSrvIdx].saslUser = editDraft.saslUser;
              servers[editSrvIdx].saslPass = editDraft.saslPass;
              servers[editSrvIdx].autoJoin = editDraft.autoJoin;
              servers[editSrvIdx].keepInBackground = editDraft.keepInBackground;
            }
            saveIrcServers(servers);
            editModalOpen = false;
            syncEditInput();
            render();
          } else {
            menuOpen = !menuOpen;
            menuSel = 0;
            render();
          }
        } else if (ev == NEO_EV_SOFTKEY_RIGHT) {
          if (editModalOpen) {
            editModalOpen = false;
            syncEditInput();
            render();
          } else if (menuOpen) {
            menuOpen = false;
            render();
          } else if (activeTab != 0) {
            activeTab = 0;
            syncEditInput();
            render();
          } else {
            closeWindow();
            break;
          }
        } else if (ev == NEO_EV_KEY_PRESS) {
          int k = neoui_event_key();
          if (menuOpen) {
            if (k == NEO_KEY_UP) menuSel = (menuSel + 4) % 5;
            else if (k == NEO_KEY_DOWN) menuSel = (menuSel + 1) % 5;
            else if (k == NEO_KEY_OK) {
              menuOpen = false;
              int targetBufIdx = (activeTab == 1)
                                     ? std::clamp(selectedRow, 0, static_cast<int>(buffers.size()) - 1)
                                     : std::clamp(activeBufIdx, 0, static_cast<int>(buffers.size()) - 1);
              int srvIdx = (activeTab == 2)
                               ? std::clamp(selectedRow, 0, static_cast<int>(servers.size()) - 1)
                               : buffers[targetBufIdx].serverIdx;
              srvIdx = std::clamp(srvIdx, 0, static_cast<int>(servers.size()) - 1);
              if (menuSel == 0) {
                if (servers[srvIdx].net && servers[srvIdx].net->isConnected()) {
                  disconnectServer(srvIdx);
                } else {
                  connectServer(srvIdx);
                }
              } else if (menuSel == 1) {
                editSrvIdx = -1;
                editDraft = IrcServerConfig{};
                editFieldIdx = 0;
                editModalOpen = true;
                syncEditInput();
              } else if (menuSel == 2) {
                int idx = srvIdx;
                editSrvIdx = idx;
                editDraft.label = servers[idx].label;
                editDraft.host = servers[idx].host;
                editDraft.port = servers[idx].port;
                editDraft.useTls = servers[idx].useTls;
                editDraft.nick = servers[idx].nick;
                editDraft.username = servers[idx].username;
                editDraft.saslUser = servers[idx].saslUser;
                editDraft.saslPass = servers[idx].saslPass;
                editDraft.autoJoin = servers[idx].autoJoin;
                editDraft.keepInBackground = servers[idx].keepInBackground;
                editFieldIdx = 0;
                editModalOpen = true;
                syncEditInput();
              } else if (menuSel == 3) {
                if (!servers[srvIdx].net || !servers[srvIdx].net->isConnected()) {
                  for (size_t i = 0; i < servers.size(); ++i) {
                    if (servers[i].net && servers[i].net->isConnected()) {
                      srvIdx = static_cast<int>(i);
                      break;
                    }
                  }
                }
                sendIrcRaw(srvIdx, "JOIN #bananarchy");
                activeBufIdx = findOrCreateBuffer(srvIdx, "#bananarchy");
                selectedRow = activeBufIdx;
                activeTab = 0;
                chatScrollBack = 0;
                syncEditInput();
              } else if (menuSel == 4) {
                closeBufferAt(targetBufIdx);
                chatScrollBack = 0;
              }
            } else if (k == NEO_KEY_BACK || k == NEO_KEY_END) {
              menuOpen = false;
            }
            render();
          } else if (editModalOpen) {
            int ks = neoui_event_keysym();
            if (k == NEO_KEY_UP) {
              applyEditInput();
              editFieldIdx = (editFieldIdx + 8) % 9;
              syncEditInput();
            } else if (k == NEO_KEY_DOWN) {
              applyEditInput();
              editFieldIdx = (editFieldIdx + 1) % 9;
              syncEditInput();
            } else if (k == NEO_KEY_OK) {
              if (editFieldIdx == 3) {
                editDraft.useTls = !editDraft.useTls;
                editDraft.port = editDraft.useTls ? 6697 : 6667;
              } else if (editFieldIdx == 8) {
                editDraft.keepInBackground = !editDraft.keepInBackground;
              }
            } else if (editFieldIdx == 2) {
              if (k == NEO_KEY_LEFT) neoui_input_move_left();
              else if (k == NEO_KEY_RIGHT) neoui_input_move_right();
              else if (ks == XK_Home || ks == XK_KP_Home) neoui_input_move_home();
              else if (ks == XK_End || ks == XK_KP_End) neoui_input_move_end();
              else if (ks == XK_Delete || ks == XK_KP_Delete) neoui_input_delete_forward();
              else if (k == NEO_KEY_BACK) neoui_input_backspace();
              else if (k >= NEO_KEY_0 && k <= NEO_KEY_9) {
                char d = static_cast<char>('0' + (k - NEO_KEY_0));
                char buf[2] = {d, '\0'};
                neoui_input_insert_utf8(buf);
              }
              applyEditInput();
            } else if (k == NEO_KEY_STAR &&
                       editFieldIdx != 3 && editFieldIdx != 8 &&
                       !bananarchy::isExternalKeyboardActive()) {
              neoui_input_cycle_mode();
            } else if (editFieldIdx != 3 && editFieldIdx != 8) {
              if (neoui_input_handle_key_event()) {
                applyEditInput();
              }
            }
            render();
          } else {
            int ks = neoui_event_keysym();
            auto switchIrcTab = [&](int delta) {
              applyEditInput();
              activeTab = (activeTab + delta + 3) % 3;
              if (activeTab == 1) {
                selectedRow = std::clamp(activeBufIdx, 0, static_cast<int>(buffers.size()) - 1);
              } else if (activeTab == 2) {
                int sIdx = buffers[std::clamp(activeBufIdx, 0, static_cast<int>(buffers.size()) - 1)].serverIdx;
                selectedRow = std::clamp(sIdx, 0, static_cast<int>(servers.size()) - 1);
              } else {
                selectedRow = 0;
              }
              scrollOffset = 0;
              syncEditInput();
            };
            bool chatEditing =
                (activeTab == 0 &&
                 (!chatInput.empty() || neoui_input_is_tap_active() ||
                  neoui_input_pinyin_active()));
            if (ks == XK_Tab || ks == XK_ISO_Left_Tab) {
              switchIrcTab(ks == XK_ISO_Left_Tab ? -1 : 1);
            } else if ((k == NEO_KEY_LEFT || k == NEO_KEY_RIGHT) && !chatEditing) {
              switchIrcTab(k == NEO_KEY_LEFT ? -1 : 1);
            } else if (activeTab == 0) {
              if (k == NEO_KEY_UP) ++chatScrollBack;
              else if (k == NEO_KEY_DOWN && chatScrollBack > 0) --chatScrollBack;
              else if (k == NEO_KEY_OK || k == NEO_KEY_CALL) {
                if (k == NEO_KEY_OK && neoui_input_pinyin_active()) {
                  neoui_input_feed_key(NEO_KEY_OK);
                  applyEditInput();
                } else {
                  submitChatLine();
                  chatScrollBack = 0;
                }
              } else if (k == NEO_KEY_STAR &&
                         !bananarchy::isExternalKeyboardActive()) {
                neoui_input_cycle_mode();
              } else if (k == NEO_KEY_BACK && ks != XK_Delete && ks != XK_KP_Delete) {
                if (!std::string(neoui_input_get_text()).empty() ||
                    neoui_input_pinyin_active()) {
                  neoui_input_backspace();
                  applyEditInput();
                } else {
                  closeWindow();
                  break;
                }
              } else if (k == NEO_KEY_END) {
                closeWindow();
                break;
              } else if (neoui_input_handle_key_event()) {
                applyEditInput();
              }
            } else if (activeTab == 1) {
              int nBuf = static_cast<int>(buffers.size());
              if ((k == NEO_KEY_UP || k == NEO_KEY_2) && nBuf > 0) {
                selectedRow = (selectedRow + nBuf - 1) % nBuf;
                activeBufIdx = selectedRow;
                chatScrollBack = 0;
              } else if ((k == NEO_KEY_DOWN || k == NEO_KEY_8) && nBuf > 0) {
                selectedRow = (selectedRow + 1) % nBuf;
                activeBufIdx = selectedRow;
                chatScrollBack = 0;
              } else if (k == NEO_KEY_OK || k == NEO_KEY_5 || k == NEO_KEY_CALL) {
                activeBufIdx = std::clamp(selectedRow, 0, nBuf - 1);
                activeTab = 0;
                chatScrollBack = 0;
                syncEditInput();
              } else if (k == NEO_KEY_BACK) {
                closeBufferAt(selectedRow);
                chatScrollBack = 0;
              } else if (k == NEO_KEY_END) {
                closeWindow();
                break;
              }
            } else if (activeTab == 2) {
              int nSrv = static_cast<int>(servers.size());
              if ((k == NEO_KEY_UP || k == NEO_KEY_2) && nSrv > 0) {
                selectedRow = (selectedRow + nSrv - 1) % nSrv;
              } else if ((k == NEO_KEY_DOWN || k == NEO_KEY_8) && nSrv > 0) {
                selectedRow = (selectedRow + 1) % nSrv;
              } else if (k == NEO_KEY_OK || k == NEO_KEY_5 || k == NEO_KEY_CALL) {
                int idx = std::clamp(selectedRow, 0, nSrv - 1);
                if (servers[idx].net && servers[idx].net->isConnected()) {
                  disconnectServer(idx);
                } else {
                  connectServer(idx);
                }
              } else if (k == NEO_KEY_END) {
                closeWindow();
                break;
              }
            }
            render();
          }
        }
        ev = neoui_poll_event(0);
      }
    } else {
      while (XPending(neo.dpy) > 0) {
        XEvent xev;
        XNextEvent(neo.dpy, &xev);
      }
    }

    // Build pollfd array across X11, FIFO, and all active IRC server sockets
    std::vector<struct pollfd> pfds;
    pfds.push_back({ ConnectionNumber(neo.dpy), POLLIN, 0 });
    if (fifoFd >= 0) pfds.push_back({ fifoFd, POLLIN, 0 });
    for (const auto& s : servers) {
      if (s.net && s.net->isConnected() && s.net->fd() >= 0) {
        pfds.push_back({ s.net->fd(), POLLIN, 0 });
      }
    }
    int timeoutMs = visible ? neoui_next_timeout_ms(-1) : -1;
    ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeoutMs);
  }

  for (size_t i = 0; i < servers.size(); ++i) {
    disconnectServer(static_cast<int>(i));
  }
  if (fifoFd >= 0) ::close(fifoFd);
  ::unlink(getPluginFifoPath("irc").c_str());
  ::unlink(daemonPidPath.c_str());
  return 0;
}

int irc_plugin_init(const DwmHostApi* host) {
  if (host && host->spawn_plugin) {
    host->spawn_plugin("irc", "--preload");
  }
  return 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin dwm_plugin_entry = {
  DWM_PLUGIN_API_VERSION,
  "irc",
  "Multi-server IRCv3 + TLS client with background mode",
  irc_plugin_init,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  irc_run_main
};
