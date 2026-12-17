// SPDX-License-Identifier: GPL-2.0-only
// Native 240x320 BAuth 2FA authenticator DWM plugin (bauth.so / xbauth / bauth).
// Generates RFC 6238 TOTP / RFC 4226 HOTP codes, supports manual Base32
// entry or QR provisioning via xqr, and encrypts storage with AES-256-GCM
// using a Master PIN verified to never equal the system login passcode.

#include "bauth_totp.h"
#include "phone_data.h"
#include "qr_decode.h"
#include "../neoui/neoui.h"
#include "../sxmo-dwm/dwm_plugin.h"
#include "plugin_i18n.h"

#include <openssl/crypto.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <clocale>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace bananarchy;

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) { gRunning = 0; }

constexpr const char* kIcon2fa = "\xf3\xb0\xa6\xaf";     // U+F09AF
constexpr const char* kIconLock = "\xef\x80\xa3";        // U+F023
constexpr const char* kIconScan = "\xf3\xb0\x9a\xab";    // U+F06AB
constexpr const char* kIconKey = "\xef\x82\x84";         // U+F084
constexpr const char* kIconEdit = "\xef\x81\x84";        // U+F044
constexpr const char* kIconTrash = "\xef\x87\xb8";       // U+F1F8

enum class ViewMode {
  SetupPin = 0,
  UnlockPin = 1,
  ForceRotatePin = 2,
  ChangePin = 3,
  VaultList = 4,
  EditAccount = 5,
  ConfirmDelete = 6,
  ConfirmResetVault = 7,
};

const char* algoLabel(TotpAlgo a) {
  if (a == TotpAlgo::SHA256) return "SHA256";
  if (a == TotpAlgo::SHA512) return "SHA512";
  return "SHA1";
}

struct OtpPreset {
  int digits;
  int period;
  bool isHotp;
  const char* label;
};

const OtpPreset kOtpPresets[] = {
    {6, 30, false, N_("6 digits / 30s (TOTP)")},
    {8, 30, false, N_("8 digits / 30s (TOTP)")},
    {6, 60, false, N_("6 digits / 60s (TOTP)")},
    {8, 60, false, N_("8 digits / 60s (TOTP)")},
    {6, 15, false, N_("6 digits / 15s (TOTP)")},
    {6, 30, true, N_("6 digits (HOTP Counter)")},
};
constexpr int kNumOtpPresets = 6;

int findPresetIdx(int digits, int period, bool isHotp) {
  for (int i = 0; i < kNumOtpPresets; ++i) {
    if (kOtpPresets[i].digits == digits && kOtpPresets[i].isHotp == isHotp &&
        (isHotp || kOtpPresets[i].period == period)) {
      return i;
    }
  }
  return 0;
}

std::string formatOtpSpaced(const std::string& code) {
  if (code.size() == 6) return code.substr(0, 3) + " " + code.substr(3);
  if (code.size() == 8) return code.substr(0, 4) + " " + code.substr(4);
  return code;
}

std::string readX11ClipboardSafe() {
  const char* sels[2] = {"clipboard", "primary"};
  for (const char* sel : sels) {
    int pipeFd[2] = {-1, -1};
    if (::pipe2(pipeFd, O_CLOEXEC) != 0) {
      if (::pipe(pipeFd) != 0) continue;
    }
    pid_t pid = ::fork();
    if (pid == 0) {
      ::close(pipeFd[0]);
      ::dup2(pipeFd[1], STDOUT_FILENO);
      ::close(pipeFd[1]);
      int nullFd = ::open("/dev/null", O_RDONLY);
      if (nullFd >= 0) {
        ::dup2(nullFd, STDIN_FILENO);
        ::close(nullFd);
      }
      int nullErr = ::open("/dev/null", O_WRONLY);
      if (nullErr >= 0) {
        ::dup2(nullErr, STDERR_FILENO);
        ::close(nullErr);
      }
      ::execlp("xclip", "xclip", "-o", "-selection", sel,
               static_cast<char*>(nullptr));
      ::execl("/usr/bin/xclip", "xclip", "-o", "-selection", sel,
              static_cast<char*>(nullptr));
      ::_exit(127);
    }
    ::close(pipeFd[1]);
    std::string out;
    if (pid > 0) {
      char buf[512];
      while (out.size() < 2048) {
        ssize_t r = ::read(pipeFd[0], buf, sizeof(buf));
        if (r <= 0) break;
        out.append(buf, static_cast<size_t>(r));
      }
      ::close(pipeFd[0]);
      int st = 0;
      (void)::waitpid(pid, &st, 0);
      out = bauth_detail::trimWhitespace(out);
      if (!out.empty()) return out;
    } else {
      ::close(pipeFd[0]);
    }
  }
  return "";
}

void readFifoAccumulateLines(int fifoFd, std::string& carry,
                             std::vector<std::string>* outLines) {
  outLines->clear();
  if (fifoFd < 0) return;
  char buf[2048];
  for (;;) {
    ssize_t n = ::read(fifoFd, buf, sizeof(buf));
    if (n <= 0) break;
    carry.append(buf, static_cast<size_t>(n));
    if (carry.size() > 16384) carry.clear();
  }
  size_t pos = 0;
  for (;;) {
    size_t nl = carry.find('\n', pos);
    if (nl == std::string::npos) break;
    std::string line = carry.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty()) outLines->push_back(std::move(line));
    pos = nl + 1;
  }
  if (pos > 0) carry.erase(0, pos);
}

int bauth_run_main(int argc, char** argv) {
  bool isPreload = false;
  bool launchImportPending = false;
  std::string cliArg;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i] ? argv[i] : "";
    if (a == "--preload") {
      isPreload = true;
    } else if (a == "--import-pending") {
      launchImportPending = true;
    } else if (!a.empty() && cliArg.empty()) {
      cliArg = a;
    }
  }
  // 0 MB idle RAM & strict Duress Mode protection.
  if (isPreload || isDuressMode()) {
    return 0;
  }

  std::setlocale(LC_ALL, "");
  std::setlocale(LC_NUMERIC, "C");
  std::signal(SIGTERM, handleSignal);
  std::signal(SIGINT, handleSignal);

  int lockFd = acquirePluginDaemonLock("bauth");
  if (lockFd < 0) {
    if (launchImportPending) {
      sendPluginCommand("bauth", "IMPORT_PENDING");
    } else if (cliArg == "close") {
      sendPluginCommand("bauth", "CLOSE");
    } else if (!cliArg.empty()) {
      sendPluginCommand("bauth", "OPEN " + cliArg);
    } else {
      sendPluginCommand("bauth", "OPEN");
    }
    return 0;
  }

  const std::string daemonPidPath = getPluginDaemonPidPath("bauth");
  const std::string activePidPath = getRuntimeFile("xbauth.pid");
  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));

  int fifoFd = setupPluginDaemonFifo("bauth");
  std::string fifoCarry;

  std::unique_ptr<NeoWindow> neo = std::make_unique<NeoWindow>();
  if (!neo->create("xbauth", "XBAuth", _("BAuth 2FA"))) {
    if (fifoFd >= 0) ::close(fifoFd);
    ::unlink(getPluginFifoPath("bauth").c_str());
    ::unlink(daemonPidPath.c_str());
    ::flock(lockFd, LOCK_UN);
    ::close(lockFd);
    return 1;
  }
  neo->bindAsActiveContext();
  initPluginI18n(&neo->theme);
  neoui_set_chord_xdrawer(1);

  ViewMode mode = ViewMode::UnlockPin;
  bool visible = false;
  bool vaultUnlocked = false;
  bool awaitingQrScan = false;
  int64_t qrWaitDeadlineMs = 0;
  bool importPendingAfterUnlock = launchImportPending;

  std::string vaultPath = getBAuthVaultPath();
  std::string activePin;
  std::vector<BAuthEntry> entries;

  std::string pinEntry1;
  std::string pinEntry2;
  size_t pinCursor = 0;
  int pinFieldSel = 0;
  bool showPinDigits = false;
  std::string pinErrorMsg;
  int failedPinCount = 0;
  int64_t cooldownUntilMs = 0;

  int listSel = 0;
  int listScroll = 0;

  bool menuOpen = false;
  int menuSel = 0;

  BAuthEntry editDraft;
  bool editingExisting = false;
  size_t editTargetIdx = 0;
  int editFieldSel = 0;
  int editPresetIdx = 0;
  bool textModalOpen = false;
  int textModalField = 0;  // 0=issuer, 1=account, 2=secret

  int confirmSel = 0;

  auto wipeSecretsAndLock = [&]() {
    vaultUnlocked = false;
    awaitingQrScan = false;
    bauth_detail::cleanseString(activePin);
    bauth_detail::cleanseString(pinEntry1);
    bauth_detail::cleanseString(pinEntry2);
    pinCursor = 0;
    wipeBAuthEntry(editDraft);
    wipeBAuthEntries(entries);
    menuOpen = false;
    textModalOpen = false;
    pinFieldSel = 0;
    pinErrorMsg.clear();
  };

  auto checkVaultExists = [&]() -> bool {
    vaultPath = getBAuthVaultPath();
    return ::access(vaultPath.c_str(), F_OK) == 0;
  };

  auto enterAuthScreen = [&]() {
    wipeSecretsAndLock();
    mode = checkVaultExists() ? ViewMode::UnlockPin : ViewMode::SetupPin;
  };

  auto closeAndExit = [&]() {
    wipeSecretsAndLock();
    if (visible) {
      neoui_hide();
      visible = false;
    }
    ::unlink(activePidPath.c_str());
    gRunning = 0;
  };

  auto openTextModal = [&](int field) {
    textModalField = field;
    if (field == 0) {
      neoui_input_reset(editDraft.issuer.c_str());
      neoui_input_set_mode(NEO_INPUT_ABC_TITLE);
    } else if (field == 1) {
      neoui_input_reset(editDraft.account.c_str());
      neoui_input_set_mode(NEO_INPUT_ABC_LOWER);
    } else {
      neoui_input_reset(editDraft.secretBase32.c_str());
      neoui_input_set_mode(NEO_INPUT_ABC_UPPER);
    }
    textModalOpen = true;
  };

  auto saveTextModal = [&]() {
    std::string val = neoui_input_get_text();
    if (textModalField == 0) {
      editDraft.issuer = bauth_detail::trimWhitespace(val);
    } else if (textModalField == 1) {
      editDraft.account = bauth_detail::trimWhitespace(val);
    } else {
      std::string trim = bauth_detail::trimWhitespace(val);
      BAuthEntry parsed;
      if (parseOtpAuthUri(trim, &parsed)) {
        editDraft = std::move(parsed);
        editPresetIdx =
            findPresetIdx(editDraft.digits, editDraft.period, editDraft.isHotp);
        wipeBAuthEntry(parsed);
      } else {
        editDraft.secretBase32 = normalizeBase32(trim);
      }
      bauth_detail::cleanseString(trim);
    }
    bauth_detail::cleanseString(val);
    textModalOpen = false;
  };

  auto beginNewEntry = [&](const BAuthEntry* prefill) {
    wipeBAuthEntry(editDraft);
    editingExisting = false;
    editTargetIdx = 0;
    editFieldSel = 0;
    textModalOpen = false;
    if (prefill) {
      editDraft = *prefill;
    } else {
      editDraft.algo = TotpAlgo::SHA1;
      editDraft.digits = 6;
      editDraft.period = 30;
      editDraft.isHotp = false;
    }
    editPresetIdx =
        findPresetIdx(editDraft.digits, editDraft.period, editDraft.isHotp);
    mode = ViewMode::EditAccount;
  };

  auto processPendingQrImport = [&]() {
    if (!vaultUnlocked || isDuressMode()) return;
    std::string payload;
    if (!consumePendingBAuthQrPayload(&payload)) return;

    BAuthEntry entry;
    std::string parseErr;
    if (parseOtpAuthUri(payload, &entry, &parseErr)) {
      bauth_detail::cleanseString(payload);
      entries.push_back(entry);
      listSel = static_cast<int>(entries.size()) - 1;
      if (saveEncryptedBAuthVault(vaultPath, activePin, entries) ==
          VaultError::Ok) {
        neoui_show_toast(trFmt(_("Added %s"), entry.issuer.c_str()).c_str(), 1800);
        mode = ViewMode::VaultList;
      } else {
        wipeBAuthEntry(entries.back());
        entries.pop_back();
        listSel = std::max(0, static_cast<int>(entries.size()) - 1);
        neoui_show_toast(_("Failed to save encrypted vault"), 1800);
      }
      wipeBAuthEntry(entry);
      return;
    }

    // Also allow bare Base32 secret QR codes by pre-filling the manual form.
    std::string cleanB32 = normalizeBase32(payload);
    bauth_detail::cleanseString(payload);
    std::vector<uint8_t> rawKey;
    if (base32Decode(cleanB32, &rawKey)) {
      OPENSSL_cleanse(rawKey.data(), rawKey.size());
      BAuthEntry pre;
      pre.secretBase32 = cleanB32;
      bauth_detail::cleanseString(cleanB32);
      beginNewEntry(&pre);
      wipeBAuthEntry(pre);
      neoui_show_toast(_("Key scanned - set issuer & save"), 1800);
    } else {
      bauth_detail::cleanseString(cleanB32);
      neoui_show_toast(_("QR is not an otpauth:// 2FA key"), 2000);
    }
  };

  auto showWindow = [&]() {
    if (isPhonePasscodeLocked() || isDuressMode()) return;
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    closeOtherPlugins("bauth");
    visible = true;
    neoui_show();
  };

  auto launchQrScanForBAuth = [&]() {
    if (!vaultUnlocked || isDuressMode()) return;
    menuOpen = false;
    awaitingQrScan = true;
    qrWaitDeadlineMs = nowMs() + 120000;
    if (visible) {
      neoui_hide();
      visible = false;
    }
    ::unlink(activePidPath.c_str());
    runAsyncArgv("xqr", "--for-bauth");
  };

  auto submitSetupOrRotatePin = [&](bool isInitialSetup) {
    pinErrorMsg.clear();
    if (!isValidMasterPinFormat(pinEntry1)) {
      pinErrorMsg = _("PIN must be 4-32 digits (0-9)");
      return;
    }
    if (pinEntry1 != pinEntry2) {
      pinErrorMsg = _("Master PINs do not match");
      bauth_detail::cleanseString(pinEntry2);
      pinCursor = 0;
      return;
    }
    if (!isInitialSetup && mode == ViewMode::ForceRotatePin &&
        pinEntry1 == activePin) {
      pinErrorMsg = _("Choose a new PIN, not the old one");
      return;
    }
    PinLoginCheck chk = checkPinNotEqualLoginCode(pinEntry1);
    if (chk == PinLoginCheck::MatchesLoginCode) {
      pinErrorMsg = _("Master PIN cannot equal login PIN");
      bauth_detail::cleanseString(pinEntry1);
      bauth_detail::cleanseString(pinEntry2);
      pinFieldSel = 0;
      pinCursor = 0;
      neoui_vibrate(80);
      return;
    }
    if (chk == PinLoginCheck::HelperError) {
      pinErrorMsg = _("Login PIN verification failed");
      neoui_vibrate(80);
      return;
    }

    VaultError err = saveEncryptedBAuthVault(vaultPath, pinEntry1, entries);
    if (err != VaultError::Ok) {
      pinErrorMsg = _("Failed to write encrypted vault");
      return;
    }
    bauth_detail::cleanseString(activePin);
    activePin = pinEntry1;
    bauth_detail::cleanseString(pinEntry1);
    bauth_detail::cleanseString(pinEntry2);
    pinCursor = 0;
    vaultUnlocked = true;
    mode = ViewMode::VaultList;
    neoui_show_toast(
        isInitialSetup ? _("Encrypted vault created") : _("Master PIN updated"),
        1600);
    if (importPendingAfterUnlock) {
      importPendingAfterUnlock = false;
      processPendingQrImport();
    }
  };

  auto submitUnlockPin = [&]() {
    int64_t tNow = nowMs();
    if (tNow < cooldownUntilMs) {
      int waitSec = std::max(1, static_cast<int>((cooldownUntilMs - tNow + 999) / 1000));
      pinErrorMsg = trFmt(_("Wait %ds before retry"), waitSec);
      return;
    }
    if (!isValidMasterPinFormat(pinEntry1)) {
      pinErrorMsg = _("Enter 4-32 digit Master PIN");
      return;
    }

    std::vector<BAuthEntry> loaded;
    VaultError err = loadEncryptedBAuthVault(vaultPath, pinEntry1, &loaded);
    if (err == VaultError::NotFound) {
      enterAuthScreen();
      return;
    }
    if (err == VaultError::WrongPin) {
      ++failedPinCount;
      bauth_detail::cleanseString(pinEntry1);
      pinCursor = 0;
      neoui_vibrate(90);
      if (failedPinCount >= 5) cooldownUntilMs = tNow + 5000;
      else if (failedPinCount == 4) cooldownUntilMs = tNow + 2000;
      else if (failedPinCount == 3) cooldownUntilMs = tNow + 1000;
      pinErrorMsg = _("Incorrect Master PIN");
      return;
    }
    if (err != VaultError::Ok) {
      bauth_detail::cleanseString(pinEntry1);
      pinCursor = 0;
      pinErrorMsg = _("Vault unreadable or tampered");
      return;
    }

    failedPinCount = 0;
    cooldownUntilMs = 0;
    wipeBAuthEntries(entries);
    entries = std::move(loaded);
    bauth_detail::cleanseString(activePin);
    activePin = pinEntry1;
    bauth_detail::cleanseString(pinEntry1);
    bauth_detail::cleanseString(pinEntry2);
    pinCursor = 0;
    listSel = 0;
    listScroll = 0;

    // Re-enforce Master PIN != login passcode even if user changed login PIN.
    PinLoginCheck chk = checkPinNotEqualLoginCode(activePin);
    if (chk == PinLoginCheck::MatchesLoginCode) {
      vaultUnlocked = true;
      pinErrorMsg = _("Matches login PIN! Set a new one");
      pinFieldSel = 0;
      mode = ViewMode::ForceRotatePin;
      neoui_vibrate(80);
      return;
    }
    if (chk == PinLoginCheck::HelperError) {
      wipeSecretsAndLock();
      mode = ViewMode::UnlockPin;
      pinErrorMsg = _("Login PIN check unavailable");
      return;
    }

    vaultUnlocked = true;
    mode = ViewMode::VaultList;
    if (importPendingAfterUnlock) {
      importPendingAfterUnlock = false;
      processPendingQrImport();
    }
  };

  auto saveEditedAccount = [&]() {
    std::string cleanB32 = normalizeBase32(editDraft.secretBase32);
    std::vector<uint8_t> decoded;
    std::string b32Err;
    if (!base32Decode(cleanB32, &decoded, &b32Err)) {
      bauth_detail::cleanseString(cleanB32);
      neoui_show_toast(b32Err.c_str(), 1800);
      return;
    }
    OPENSSL_cleanse(decoded.data(), decoded.size());
    editDraft.secretBase32 = cleanB32;
    bauth_detail::cleanseString(cleanB32);

    if (editDraft.issuer.empty()) {
      editDraft.issuer = editDraft.account.empty() ? _("Account") : editDraft.account;
    }
    editDraft.digits = kOtpPresets[editPresetIdx].digits;
    editDraft.period = kOtpPresets[editPresetIdx].period;
    editDraft.isHotp = kOtpPresets[editPresetIdx].isHotp;
    if (editDraft.id.empty()) editDraft.id = newBAuthEntryId();

    std::vector<BAuthEntry> prevEntries = entries;
    if (editingExisting && editTargetIdx < entries.size()) {
      entries[editTargetIdx] = editDraft;
      listSel = static_cast<int>(editTargetIdx);
    } else {
      entries.push_back(editDraft);
      listSel = static_cast<int>(entries.size()) - 1;
    }

    if (saveEncryptedBAuthVault(vaultPath, activePin, entries) != VaultError::Ok) {
      wipeBAuthEntries(entries);
      entries = std::move(prevEntries);
      listSel = std::clamp(listSel, 0, std::max(0, static_cast<int>(entries.size()) - 1));
      neoui_show_toast(_("Save failed (disk/crypto error)"), 1800);
      return;
    }
    wipeBAuthEntries(prevEntries);
    wipeBAuthEntry(editDraft);
    mode = ViewMode::VaultList;
    neoui_show_toast(_("Key saved to encrypted vault"), 1500);
  };

  auto copySelectedCode = [&]() {
    if (entries.empty()) return;
    int idx = std::clamp(listSel, 0, static_cast<int>(entries.size()) - 1);
    auto& e = entries[idx];
    std::string code;
    if (!computeOtpCode(e, static_cast<int64_t>(std::time(nullptr)), &code)) {
      neoui_show_toast(_("OTP computation error"), 1400);
      return;
    }
    bool copied = copyTextToX11Clipboard(code);
    if (e.isHotp) {
      ++e.hotpCounter;
      (void)saveEncryptedBAuthVault(vaultPath, activePin, entries);
    }
    neoui_show_toast(
        copied ? trFmt(_("Copied %s"), code.c_str()).c_str() : _("Clipboard copy failed"), 1500);
    bauth_detail::cleanseString(code);
  };

  auto render = [&]() {
    if (!visible || !neo) return;
    neo->bindAsActiveContext();
    neoui_begin_frame();

    if (mode == ViewMode::SetupPin || mode == ViewMode::ForceRotatePin ||
        mode == ViewMode::ChangePin) {
      bool isInit = (mode == ViewMode::SetupPin);
      bool isForced = (mode == ViewMode::ForceRotatePin);
      const char* hdrTitle =
          isInit ? _("BAuth Setup") : (isForced ? _("PIN Required") : _("New Master PIN"));
      neoui_draw_header(kIconLock, isForced ? NEO_TEXT_RED : NEO_TEXT_YELLOW,
                        hdrTitle, "AES256");

      neoui_draw_text_wrapped(
          NEO_FONT_SMALL, isForced ? NEO_TEXT_RED : NEO_TEXT_LIGHT, 10, 40, 220,
          36,
          isForced
              ? _("Current Master PIN matches system login code. Set a different Master PIN:")
              : _("Set a numeric Master PIN (4-32 digits) different from your login passcode:"),
          0);

      neoui_draw_input_box_ex(12, 82, 216, 42, pinFieldSel == 0 ? 1 : 0,
                              _("New Master PIN"), pinEntry1.c_str(),
                              _("4-32 digits (not login PIN)"),
                              showPinDigits ? 0 : 1,
                              pinFieldSel == 0 ? static_cast<int>(pinCursor) : -1);
      neoui_draw_input_box_ex(12, 134, 216, 42, pinFieldSel == 1 ? 1 : 0,
                              _("Confirm Master PIN"), pinEntry2.c_str(),
                              _("Re-enter Master PIN"),
                              showPinDigits ? 0 : 1,
                              pinFieldSel == 1 ? static_cast<int>(pinCursor) : -1);

      if (!pinErrorMsg.empty()) {
        neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_RED, 10, 184, 220, 22,
                                 pinErrorMsg.c_str());
      } else {
        neoui_draw_text_centered(
            NEO_FONT_SMALL, NEO_TEXT_MUTED, 10, 184, 220, 22,
            showPinDigits ? _("[*] Hide digits  [U/D] Switch")
                          : _("[*] Show digits  [U/D] Switch"));
      }

      neoui_draw_button(20, 216, 200, 34, pinFieldSel == 2 ? 1 : 0, 0, kIcon2fa,
                        isInit ? _("Create Encrypted Vault") : _("Save Master PIN"));
      neoui_draw_softkeys(_("Save"), pinFieldSel == 2 ? _("SAVE") : _("Next"),
                          isInit ? _("Close") : _("Cancel"));

    } else if (mode == ViewMode::UnlockPin) {
      neoui_draw_header(kIconLock, NEO_TEXT_YELLOW, _("BAuth Locked"), "2FA");
      neoui_draw_text_centered(
          NEO_FONT_SMALL, NEO_TEXT_LIGHT, 10, 44, 220, 34,
          importPendingAfterUnlock
              ? _("Unlock vault to import scanned 2FA key")
              : _("Enter Master PIN to decrypt TOTP vault"));

      neoui_draw_input_box_ex(12, 86, 216, 46, 1, _("Master PIN"),
                              pinEntry1.c_str(),
                              _("Digits 0-9 (not login PIN)"),
                              showPinDigits ? 0 : 1,
                              static_cast<int>(pinCursor));

      if (!pinErrorMsg.empty()) {
        neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_RED, 10, 144, 220, 24,
                                 pinErrorMsg.c_str());
      } else {
        neoui_draw_text_centered(
            NEO_FONT_SMALL, NEO_TEXT_MUTED, 10, 144, 220, 24,
            showPinDigits ? _("[*] Hide digits") : _("[*] Show digits"));
      }

      neoui_draw_button(24, 184, 192, 36, 1, 0, kIconLock, _("Unlock Vault"));
      neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_MUTED, 10, 230, 220, 20,
                               "AES-256-GCM + PBKDF2-SHA256");
      neoui_draw_softkeys(_("Menu"), _("UNLOCK"), _("Close"));

      if (menuOpen) {
        neoui_draw_menu_popup(
            _("Unlock Vault|Toggle Show Digits|Reset Forgotten Vault..."), nullptr,
            menuSel, 3);
      }

    } else if (mode == ViewMode::VaultList) {
      int64_t nowSec = static_cast<int64_t>(std::time(nullptr));
      int topBarRem = 30 - static_cast<int>(std::max<int64_t>(0, nowSec) % 30);
      int topBarPct = (topBarRem * 100) / 30;
      if (!entries.empty()) {
        int sel = std::clamp(listSel, 0, static_cast<int>(entries.size()) - 1);
        if (!entries[sel].isHotp) {
          int p = std::clamp(entries[sel].period, 10, 3600);
          topBarRem = p - static_cast<int>(std::max<int64_t>(0, nowSec) % p);
          topBarPct = (topBarRem * 100) / p;
        }
      }

      std::string rightBadge =
          entries.empty() ? _("0 keys") : trFmt(_("%ds"), topBarRem);
      neoui_draw_header(kIcon2fa, NEO_TEXT_GREEN, _("BAuth 2FA"),
                        rightBadge.c_str());

      if (!entries.empty()) {
        uint32_t barCol = neo->theme.spec.success;
        if (topBarRem <= 5) barCol = neo->theme.spec.danger;
        else if (topBarRem <= 10) barCol = neo->theme.spec.warning;
        neoui_draw_progress_bar(0, 32, NEO_WIN_W, 4, topBarPct, barCol);
      }

      if (entries.empty()) {
        neoui_draw_text_centered(NEO_FONT_MAIN, NEO_TEXT_LIGHT, 14, 60, 212, 26,
                                 _("No 2FA accounts stored"));
        neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_MUTED, 14, 88, 212,
                                 22, _("Add a TOTP key to get started:"));
        neoui_draw_button(18, 126, 204, 34, 1, 0, kIconScan,
                          _("[1] Scan QR Code"));
        neoui_draw_button(18, 168, 204, 34, 0, 0, kIconKey,
                          _("[2] Enter Key Manually"));
        neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_MUTED, 14, 224, 212,
                                 20, _("[0] Lock Vault"));
        neoui_draw_softkeys(_("Options"), _("SCAN QR"), _("Close"));
      } else {
        const int listY = 39;
        const int cardH = 72;
        const int maxVis = 3;
        int total = static_cast<int>(entries.size());
        listSel = std::clamp(listSel, 0, total - 1);
        if (listSel < listScroll) listScroll = listSel;
        if (listSel >= listScroll + maxVis) listScroll = listSel - maxVis + 1;
        listScroll = std::clamp(listScroll, 0, std::max(0, total - maxVis));

        for (int i = 0; i < maxVis && (listScroll + i) < total; ++i) {
          int idx = listScroll + i;
          const auto& e = entries[idx];
          bool isSel = (idx == listSel);
          int cy = listY + i * cardH;

          uint32_t bg = isSel ? neo->theme.spec.selBg
                              : ((i % 2 == 0) ? neo->theme.spec.bgAltEven
                                              : neo->theme.spec.bgAltOdd);
          neoui_fill_rect(4, cy + 2, 226, cardH - 4, bg);
          if (isSel) {
            neoui_draw_rect(4, cy + 2, 225, cardH - 5, neo->theme.spec.accent);
          }

          std::string code;
          int rem = 0;
          computeOtpCode(e, nowSec, &code, &rem);
          std::string dispCode = formatOtpSpaced(code);
          bauth_detail::cleanseString(code);

          std::string badge =
              e.isHotp ? ("C:" + std::to_string(e.hotpCounter))
                       : (std::to_string(rem) + "s");
          neoui_draw_text(NEO_FONT_MAIN, NEO_TEXT_WHITE, 12, cy + 5, 20,
                          e.issuer.c_str(), 170);
          neoui_draw_text_right(
              NEO_FONT_SMALL,
              (!e.isHotp && rem <= 5) ? NEO_TEXT_RED : NEO_TEXT_MUTED, 222,
              cy + 5, 20, badge.c_str(), 44);

          std::string acct = e.account.empty() ? algoLabel(e.algo) : e.account;
          neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_LIGHT, 12, cy + 24, 16,
                          acct.c_str(), 210);

          int codeCol = (!e.isHotp && rem <= 5) ? NEO_TEXT_RED
                                                : (isSel ? NEO_TEXT_YELLOW
                                                         : NEO_TEXT_GREEN);
          neoui_draw_text_centered(NEO_FONT_LARGE, codeCol, 10, cy + 40, 214, 28,
                                   dispCode.c_str());
        }

        neoui_draw_scrollbar(235, listY, maxVis * cardH, total, maxVis,
                             listScroll);
        neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_MUTED, 4, 255, 232,
                                 14, _("[1] Scan QR  [2] Manual  [0] Lock"));
        neoui_draw_softkeys(_("Options"), _("COPY"), _("Close"));
      }

      if (menuOpen) {
        const char* items =
            entries.empty()
                ? _("Scan QR Code [1]|Add Key Manually [2]|Change Master PIN|Lock Vault [0]")
                : _("Copy OTP Code|Scan QR Code [1]|Add Key Manually [2]|Edit Account|Next HOTP Counter|Delete Account|Change Master PIN|Lock Vault [0]");
        neoui_draw_menu_popup(items, nullptr, menuSel, 6);
      }

    } else if (mode == ViewMode::EditAccount) {
      neoui_draw_header(kIconKey, NEO_TEXT_YELLOW,
                        editingExisting ? _("Edit Key") : _("Add Key Manual"),
                        "TOTP");

      auto drawFieldRow = [&](int rowIdx, int y, const char* lbl,
                              const std::string& val, bool isAccent) {
        bool isSel = (editFieldSel == rowIdx);
        neoui_fill_rect(6, y, 228, 30,
                        isSel ? neo->theme.spec.selBg
                              : neo->theme.spec.bgAltEven);
        if (isSel) {
          neoui_draw_rect(6, y, 227, 29, neo->theme.spec.accent);
        }
        neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_MUTED, 12, y + 2, 13, lbl, 96);
        neoui_draw_text(
            NEO_FONT_MAIN, isAccent ? NEO_TEXT_YELLOW : NEO_TEXT_WHITE, 12,
            y + 13, 17, val.empty() ? _("(tap OK to edit)") : val.c_str(), 216);
      };

      drawFieldRow(0, 38, _("Issuer:"), editDraft.issuer, false);
      drawFieldRow(1, 70, _("Account:"), editDraft.account, false);
      std::string secPreview =
          editDraft.secretBase32.empty()
              ? ""
              : (editDraft.secretBase32 + " (" +
                 std::to_string(editDraft.secretBase32.size()) + ")");
      drawFieldRow(2, 102, _("Secret (Base32):"), secPreview, true);

      drawFieldRow(3, 134, _("Algorithm (L/R):"),
                   std::string("< ") + algoLabel(editDraft.algo) + " >", false);
      drawFieldRow(4, 166, _("Mode (L/R):"), _(kOtpPresets[editPresetIdx].label),
                   false);

      neoui_draw_button(18, 202, 204, 32, editFieldSel == 5 ? 1 : 0, 0,
                        kIcon2fa, _("Save Account"));
      neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_MUTED, 8, 238, 224, 24,
                               _("[*] Paste Clipboard URI / Key"));
      neoui_draw_softkeys(_("Save"), editFieldSel == 5 ? _("SAVE") : _("Edit"),
                          _("Cancel"));

      if (textModalOpen) {
        const char* modalTitle =
            (textModalField == 0)
                ? _("Issuer Name")
                : ((textModalField == 1) ? _("Account Label") : _("Base32 Key"));
        neoui_draw_modal_box(8, 44, 224, 198, kIconEdit, NEO_TEXT_YELLOW,
                             modalTitle);
        neoui_draw_input_box(
            16, 86, 208, 44, 1, "", neoui_input_get_text(),
            (textModalField == 2) ? "JBSWY3DPEHPK3PXP..." : "", 0);
        neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_MUTED, 16, 138, 208,
                                 20, _("[#] Mode  [R] Commit tap  [OK] Done"));
        neoui_draw_multitap_bar(12, 174, 216, 24, _("[*] Paste  [OK] Save"));
        neoui_draw_softkeys(_("Done"), _("DONE"), _("Cancel"));
      }

    } else if (mode == ViewMode::ConfirmDelete && !entries.empty()) {
      int idx = std::clamp(listSel, 0, static_cast<int>(entries.size()) - 1);
      neoui_draw_confirm_dialog(_("Delete Account?"), entries[idx].issuer.c_str(),
                                _("Remove this 2FA key permanently?"), _("Keep Key"),
                                _("Delete Key"), confirmSel);

    } else if (mode == ViewMode::ConfirmResetVault) {
      neoui_draw_confirm_dialog(
          _("Reset Vault?"), _("All stored 2FA keys will be lost!"),
          _("This cannot be undone."), _("Cancel"), _("Erase Vault"), confirmSel);
    }

    neoui_end_frame();
  };

  auto handlePinDigitsKey = [&](int k, int keycode, KeySym sym,
                                unsigned int state, std::string& targetPin) -> bool {
    if (k >= NEO_KEY_0 && k <= NEO_KEY_9) {
      char d = static_cast<char>('0' + (k - NEO_KEY_0));
      return TextCursor::insertAt(targetPin, pinCursor, std::string(1, d), 32) > 0;
    }
    char ch = mapDialKey(sym, static_cast<unsigned int>(keycode), state);
    if (ch >= '0' && ch <= '9') {
      return TextCursor::insertAt(targetPin, pinCursor, std::string(1, ch), 32) > 0;
    }
    return false;
  };

  showWindow();
  if (!visible) {
    closeAndExit();
  } else {
    enterAuthScreen();
    render();
  }

  while (gRunning) {
    // Auto-lock immediately if phone locks or Duress Mode activates.
    if (isDuressMode()) {
      closeAndExit();
      break;
    }
    if (vaultUnlocked && isPhonePasscodeLocked()) {
      enterAuthScreen();
    }
    if (awaitingQrScan && nowMs() > qrWaitDeadlineMs) {
      awaitingQrScan = false;
      enterAuthScreen();
    }

    std::vector<std::string> fifoCmds;
    readFifoAccumulateLines(fifoFd, fifoCarry, &fifoCmds);
    for (const auto& cmd : fifoCmds) {
      if (cmd == "NOP") continue;
      if (cmd == "CLOSE" || cmd == "HIDE" || cmd == "QUIT" || cmd == "EXIT") {
        closeAndExit();
        break;
      } else if (cmd == "RELOAD_THEME") {
        if (isDuressMode()) {
          closeAndExit();
          break;
        }
        if (neo) neo->checkReloadTheme();
        render();
      } else if (cmd == "RELOAD_LOCALE" || cmd == "RELOAD_KBD") {
        if (neo) neo->bindAsActiveContext();
        handlePluginCommonFifoCmd(cmd, neo ? &neo->theme : nullptr);
        render();
      } else if (cmd == "QR_SCAN_CANCEL") {
        awaitingQrScan = false;
        showWindow();
        render();
      } else if (cmd == "QR_SCAN_DONE" || cmd == "IMPORT_PENDING") {
        awaitingQrScan = false;
        importPendingAfterUnlock = true;
        showWindow();
        if (vaultUnlocked) {
          importPendingAfterUnlock = false;
          processPendingQrImport();
        }
        render();
      } else if (cmd == "OPEN" || cmd == "SHOW") {
        awaitingQrScan = false;
        showWindow();
        render();
      } else if (cmd.rfind("OPEN ", 0) == 0) {
        std::string arg = trimStr(cmd.substr(5));
        if (arg == "close") {
          closeAndExit();
          break;
        }
        if (arg == "--import-pending") importPendingAfterUnlock = true;
        awaitingQrScan = false;
        showWindow();
        if (vaultUnlocked && importPendingAfterUnlock) {
          importPendingAfterUnlock = false;
          processPendingQrImport();
        }
        render();
      }
    }
    if (!gRunning) break;

    if (visible && neo) {
      neo->bindAsActiveContext();
      int ev = neoui_poll_event(0);
      while (ev != NEO_EV_NONE && visible && gRunning) {
        if (ev == NEO_EV_EXPOSE || ev == NEO_EV_THEME_RELOAD ||
            ev == NEO_EV_LOCALE_RELOAD || ev == NEO_EV_KBD_RELOAD) {
          if (isDuressMode()) {
            closeAndExit();
            break;
          }
          render();
        } else if (ev == NEO_EV_CLOSE_REQ) {
          closeAndExit();
          break;
        } else if (ev == NEO_EV_SOFTKEY_CHORD) {
          menuOpen = false;
          render();
        } else if (ev == NEO_EV_SOFTKEY_RIGHT) {
          if (menuOpen) {
            menuOpen = false;
          } else if (textModalOpen) {
            textModalOpen = false;
          } else if (mode == ViewMode::EditAccount ||
                     mode == ViewMode::ConfirmDelete) {
            wipeBAuthEntry(editDraft);
            mode = ViewMode::VaultList;
          } else if (mode == ViewMode::ChangePin) {
            bauth_detail::cleanseString(pinEntry1);
            bauth_detail::cleanseString(pinEntry2);
            pinCursor = 0;
            mode = ViewMode::VaultList;
          } else if (mode == ViewMode::ConfirmResetVault) {
            enterAuthScreen();
          } else {
            closeAndExit();
            break;
          }
          render();
        } else if (ev == NEO_EV_SOFTKEY_LEFT) {
          if (textModalOpen) {
            saveTextModal();
          } else if (mode == ViewMode::SetupPin || mode == ViewMode::ChangePin ||
                     mode == ViewMode::ForceRotatePin) {
            submitSetupOrRotatePin(mode == ViewMode::SetupPin);
          } else if (mode == ViewMode::UnlockPin) {
            menuOpen = !menuOpen;
            menuSel = 0;
          } else if (mode == ViewMode::VaultList) {
            menuOpen = !menuOpen;
            menuSel = 0;
          } else if (mode == ViewMode::EditAccount) {
            saveEditedAccount();
          } else if (mode == ViewMode::ConfirmDelete ||
                     mode == ViewMode::ConfirmResetVault) {
            confirmSel = 0;
            mode = (mode == ViewMode::ConfirmDelete) ? ViewMode::VaultList
                                                     : ViewMode::UnlockPin;
          }
          render();
        } else if (ev == NEO_EV_KEY_PRESS) {
          int k = neoui_event_key();
          int kc = neoui_event_keycode();
          KeySym sym = static_cast<KeySym>(neoui_event_keysym());

          if (textModalOpen) {
            if (k == NEO_KEY_END) {
              textModalOpen = false;
            } else if (k == NEO_KEY_OK && !neoui_input_pinyin_active()) {
              saveTextModal();
            } else if (k == NEO_KEY_STAR) {
              std::string clip = readX11ClipboardSafe();
              if (!clip.empty()) {
                neoui_input_set_text(clip.c_str());
                bauth_detail::cleanseString(clip);
                neoui_show_toast(_("Pasted clipboard"), 1100);
              } else if (!isExternalKeyboardActive()) {
                neoui_input_cycle_mode();
              } else {
                neoui_input_handle_key_event();
              }
            } else if (sym != XK_Tab && sym != XK_ISO_Left_Tab) {
              neoui_input_handle_key_event();
            }
            render();
            ev = neoui_poll_event(0);
            continue;
          }

          if (mode == ViewMode::SetupPin || mode == ViewMode::ChangePin ||
              mode == ViewMode::ForceRotatePin) {
            std::string& curPin = (pinFieldSel == 0) ? pinEntry1 : pinEntry2;
            if (k == NEO_KEY_END && sym != XK_End && sym != XK_KP_End) {
              closeAndExit();
              break;
            } else if (k == NEO_KEY_UP) {
              pinFieldSel = (pinFieldSel + 2) % 3;
              pinCursor = (pinFieldSel == 0)
                              ? pinEntry1.size()
                              : (pinFieldSel == 1 ? pinEntry2.size() : 0);
            } else if (k == NEO_KEY_DOWN) {
              pinFieldSel = (pinFieldSel + 1) % 3;
              pinCursor = (pinFieldSel == 0)
                              ? pinEntry1.size()
                              : (pinFieldSel == 1 ? pinEntry2.size() : 0);
            } else if (k == NEO_KEY_LEFT && pinFieldSel < 2) {
              TextCursor::moveLeft(curPin, pinCursor);
            } else if (k == NEO_KEY_RIGHT && pinFieldSel < 2) {
              TextCursor::moveRight(curPin, pinCursor);
            } else if ((sym == XK_Home || sym == XK_KP_Home) && pinFieldSel < 2) {
              TextCursor::moveHome(pinCursor);
            } else if ((sym == XK_End || sym == XK_KP_End) && pinFieldSel < 2) {
              TextCursor::moveEnd(curPin, pinCursor);
            } else if ((sym == XK_Delete || sym == XK_KP_Delete) &&
                       pinFieldSel < 2) {
              TextCursor::deleteAt(curPin, pinCursor);
            } else if (k == NEO_KEY_STAR) {
              showPinDigits = !showPinDigits;
            } else if (k == NEO_KEY_BACK) {
              if (pinFieldSel < 2 && !curPin.empty()) {
                TextCursor::backspaceAt(curPin, pinCursor);
              } else if (mode == ViewMode::ChangePin &&
                         (pinFieldSel >= 2 || curPin.empty())) {
                bauth_detail::cleanseString(pinEntry1);
                bauth_detail::cleanseString(pinEntry2);
                pinCursor = 0;
                mode = ViewMode::VaultList;
              }
            } else if (k == NEO_KEY_OK || k == NEO_KEY_CALL) {
              if (pinFieldSel == 0) {
                pinFieldSel = 1;
                pinCursor = pinEntry2.size();
              } else {
                submitSetupOrRotatePin(mode == ViewMode::SetupPin);
              }
            } else if (pinFieldSel < 2) {
              handlePinDigitsKey(k, kc, sym, 0, curPin);
            }
            render();

          } else if (mode == ViewMode::UnlockPin) {
            if (menuOpen) {
              if (k == NEO_KEY_UP) {
                menuSel = (menuSel > 0) ? menuSel - 1 : 2;
              } else if (k == NEO_KEY_DOWN) {
                menuSel = (menuSel + 1) % 3;
              } else if (k == NEO_KEY_BACK) {
                menuOpen = false;
              } else if (k == NEO_KEY_OK || k == NEO_KEY_5) {
                menuOpen = false;
                if (menuSel == 0) {
                  submitUnlockPin();
                } else if (menuSel == 1) {
                  showPinDigits = !showPinDigits;
                } else if (menuSel == 2) {
                  confirmSel = 0;
                  mode = ViewMode::ConfirmResetVault;
                }
              }
            } else if (k == NEO_KEY_END && sym != XK_End && sym != XK_KP_End) {
              closeAndExit();
              break;
            } else if (k == NEO_KEY_LEFT) {
              TextCursor::moveLeft(pinEntry1, pinCursor);
            } else if (k == NEO_KEY_RIGHT) {
              TextCursor::moveRight(pinEntry1, pinCursor);
            } else if (sym == XK_Home || sym == XK_KP_Home) {
              TextCursor::moveHome(pinCursor);
            } else if (sym == XK_End || sym == XK_KP_End) {
              TextCursor::moveEnd(pinEntry1, pinCursor);
            } else if (sym == XK_Delete || sym == XK_KP_Delete) {
              TextCursor::deleteAt(pinEntry1, pinCursor);
            } else if (k == NEO_KEY_STAR) {
              showPinDigits = !showPinDigits;
            } else if (k == NEO_KEY_BACK) {
              TextCursor::backspaceAt(pinEntry1, pinCursor);
            } else if (k == NEO_KEY_OK || k == NEO_KEY_CALL) {
              submitUnlockPin();
            } else {
              handlePinDigitsKey(k, kc, sym, 0, pinEntry1);
            }
            render();

          } else if (mode == ViewMode::VaultList) {
            if (menuOpen) {
              int nItems = entries.empty() ? 4 : 8;
              if (k == NEO_KEY_UP) {
                menuSel = (menuSel > 0) ? menuSel - 1 : nItems - 1;
              } else if (k == NEO_KEY_DOWN) {
                menuSel = (menuSel + 1) % nItems;
              } else if (k == NEO_KEY_BACK) {
                menuOpen = false;
              } else if (k == NEO_KEY_OK || k == NEO_KEY_5) {
                menuOpen = false;
                if (entries.empty()) {
                  if (menuSel == 0) launchQrScanForBAuth();
                  else if (menuSel == 1) beginNewEntry(nullptr);
                  else if (menuSel == 2) {
                    pinFieldSel = 0;
                    pinErrorMsg.clear();
                    mode = ViewMode::ChangePin;
                  } else if (menuSel == 3) {
                    enterAuthScreen();
                  }
                } else {
                  if (menuSel == 0) {
                    copySelectedCode();
                  } else if (menuSel == 1) {
                    launchQrScanForBAuth();
                  } else if (menuSel == 2) {
                    beginNewEntry(nullptr);
                  } else if (menuSel == 3) {
                    editTargetIdx = static_cast<size_t>(std::clamp(
                        listSel, 0, static_cast<int>(entries.size()) - 1));
                    editingExisting = true;
                    editDraft = entries[editTargetIdx];
                    editPresetIdx = findPresetIdx(editDraft.digits,
                                                  editDraft.period,
                                                  editDraft.isHotp);
                    editFieldSel = 0;
                    mode = ViewMode::EditAccount;
                  } else if (menuSel == 4) {
                    auto& e = entries[listSel];
                    if (e.isHotp) {
                      ++e.hotpCounter;
                      (void)saveEncryptedBAuthVault(vaultPath, activePin, entries);
                      neoui_show_toast(_("HOTP counter incremented"), 1200);
                    } else {
                      neoui_show_toast(_("Selected entry is TOTP"), 1200);
                    }
                  } else if (menuSel == 5) {
                    confirmSel = 0;
                    mode = ViewMode::ConfirmDelete;
                  } else if (menuSel == 6) {
                    pinFieldSel = 0;
                    pinErrorMsg.clear();
                    mode = ViewMode::ChangePin;
                  } else if (menuSel == 7) {
                    enterAuthScreen();
                  }
                }
              }
            } else if (k == NEO_KEY_END) {
              closeAndExit();
              break;
            } else if (k == NEO_KEY_1) {
              launchQrScanForBAuth();
            } else if (k == NEO_KEY_2 && entries.empty()) {
              beginNewEntry(nullptr);
            } else if (k == NEO_KEY_2 && !entries.empty()) {
              beginNewEntry(nullptr);
            } else if (k == NEO_KEY_0) {
              enterAuthScreen();
            } else if (k == NEO_KEY_UP && !entries.empty()) {
              listSel =
                  (listSel > 0) ? listSel - 1
                                : static_cast<int>(entries.size()) - 1;
            } else if (k == NEO_KEY_DOWN && !entries.empty()) {
              listSel = (listSel + 1) % static_cast<int>(entries.size());
            } else if (k == NEO_KEY_OK || k == NEO_KEY_5) {
              if (entries.empty()) launchQrScanForBAuth();
              else copySelectedCode();
            }
            render();

          } else if (mode == ViewMode::EditAccount) {
            if (k == NEO_KEY_END) {
              closeAndExit();
              break;
            } else if (k == NEO_KEY_BACK) {
              wipeBAuthEntry(editDraft);
              mode = ViewMode::VaultList;
            } else if (k == NEO_KEY_UP) {
              editFieldSel = (editFieldSel + 5) % 6;
            } else if (k == NEO_KEY_DOWN) {
              editFieldSel = (editFieldSel + 1) % 6;
            } else if (k == NEO_KEY_LEFT) {
              if (editFieldSel == 3) {
                int a = (static_cast<int>(editDraft.algo) + 2) % 3;
                editDraft.algo = static_cast<TotpAlgo>(a);
              } else if (editFieldSel == 4) {
                editPresetIdx =
                    (editPresetIdx + kNumOtpPresets - 1) % kNumOtpPresets;
              }
            } else if (k == NEO_KEY_RIGHT) {
              if (editFieldSel == 3) {
                int a = (static_cast<int>(editDraft.algo) + 1) % 3;
                editDraft.algo = static_cast<TotpAlgo>(a);
              } else if (editFieldSel == 4) {
                editPresetIdx = (editPresetIdx + 1) % kNumOtpPresets;
              }
            } else if (k == NEO_KEY_STAR) {
              std::string clip = readX11ClipboardSafe();
              if (!clip.empty()) {
                BAuthEntry parsed;
                if (parseOtpAuthUri(clip, &parsed)) {
                  editDraft = std::move(parsed);
                  editPresetIdx = findPresetIdx(editDraft.digits,
                                                editDraft.period,
                                                editDraft.isHotp);
                  wipeBAuthEntry(parsed);
                  neoui_show_toast(_("Imported otpauth URI from clipboard"), 1500);
                } else {
                  editDraft.secretBase32 = normalizeBase32(clip);
                  neoui_show_toast(_("Pasted Base32 key"), 1300);
                }
                bauth_detail::cleanseString(clip);
              } else {
                neoui_show_toast(_("Clipboard is empty"), 1200);
              }
            } else if (k == NEO_KEY_OK || k == NEO_KEY_5) {
              if (editFieldSel >= 0 && editFieldSel <= 2) {
                openTextModal(editFieldSel);
              } else if (editFieldSel == 5) {
                saveEditedAccount();
              } else {
                editFieldSel = 5;
              }
            }
            render();

          } else if (mode == ViewMode::ConfirmDelete) {
            if (k == NEO_KEY_UP || k == NEO_KEY_DOWN || k == NEO_KEY_LEFT ||
                k == NEO_KEY_RIGHT) {
              confirmSel = 1 - confirmSel;
            } else if (k == NEO_KEY_BACK) {
              mode = ViewMode::VaultList;
            } else if (k == NEO_KEY_OK || k == NEO_KEY_5) {
              if (confirmSel == 1 && !entries.empty()) {
                size_t idx = static_cast<size_t>(std::clamp(
                    listSel, 0, static_cast<int>(entries.size()) - 1));
                wipeBAuthEntry(entries[idx]);
                entries.erase(entries.begin() + static_cast<long>(idx));
                listSel = std::clamp(
                    listSel, 0, std::max(0, static_cast<int>(entries.size()) - 1));
                (void)saveEncryptedBAuthVault(vaultPath, activePin, entries);
                neoui_show_toast("Account deleted", 1300);
              }
              mode = ViewMode::VaultList;
            }
            render();

          } else if (mode == ViewMode::ConfirmResetVault) {
            if (k == NEO_KEY_UP || k == NEO_KEY_DOWN || k == NEO_KEY_LEFT ||
                k == NEO_KEY_RIGHT) {
              confirmSel = 1 - confirmSel;
            } else if (k == NEO_KEY_BACK) {
              enterAuthScreen();
            } else if (k == NEO_KEY_OK || k == NEO_KEY_5) {
              if (confirmSel == 1) {
                (void)::unlink(vaultPath.c_str());
                neoui_show_toast("Vault erased", 1400);
              }
              enterAuthScreen();
            }
            render();
          }
        }
        ev = neoui_poll_event(0);
      }
    } else if (neo && neo->dpy) {
      while (XPending(neo->dpy) > 0) {
        XEvent xev;
        XNextEvent(neo->dpy, &xev);
      }
    }

    if (!gRunning) break;

    std::vector<struct pollfd> pfds;
    if (neo && neo->dpy) pfds.push_back({ConnectionNumber(neo->dpy), POLLIN, 0});
    if (fifoFd >= 0) pfds.push_back({fifoFd, POLLIN, 0});
    if (pfds.empty()) break;

    int timeoutMs = -1;
    if (visible && mode == ViewMode::VaultList && vaultUnlocked &&
        !entries.empty() && !menuOpen) {
      struct timespec ts {};
      clock_gettime(CLOCK_REALTIME, &ts);
      int remMs = 1000 - static_cast<int>(ts.tv_nsec / 1000000L);
      timeoutMs = std::clamp(remMs, 50, 1000);
    }
    if (visible) {
      timeoutMs = neoui_next_timeout_ms(timeoutMs);
    }
    int pr = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeoutMs);
    if (pr == 0 && visible && mode == ViewMode::VaultList && vaultUnlocked) {
      render();
    } else if (pr == 0 && visible) {
      render();
    }
  }

  wipeSecretsAndLock();
  neo.reset();
  if (fifoFd >= 0) ::close(fifoFd);
  ::unlink(getPluginFifoPath("bauth").c_str());
  ::unlink(activePidPath.c_str());
  ::unlink(daemonPidPath.c_str());
  if (lockFd >= 0) {
    ::flock(lockFd, LOCK_UN);
    ::close(lockFd);
  }
  return 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin
    dwm_plugin_entry = {
        DWM_PLUGIN_API_VERSION,
        "bauth",
        "Encrypted 2FA TOTP/HOTP authenticator protected by Master PIN",
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        bauth_run_main,
};
