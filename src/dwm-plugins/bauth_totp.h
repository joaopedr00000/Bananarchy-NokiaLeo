// SPDX-License-Identifier: GPL-2.0-only
// BAuth TOTP/HOTP engine, otpauth:// URI parser, login-PIN non-equality
// verifier, and PBKDF2-HMAC-SHA256 + AES-256-GCM encrypted vault storage.

#ifndef BANANARCHY_BAUTH_TOTP_H
#define BANANARCHY_BAUTH_TOTP_H

#include <errno.h>
#include <fcntl.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace bananarchy {

enum class TotpAlgo {
  SHA1 = 0,
  SHA256 = 1,
  SHA512 = 2,
};

struct BAuthEntry {
  std::string id;
  std::string issuer;
  std::string account;
  std::string secretBase32;
  TotpAlgo algo = TotpAlgo::SHA1;
  int digits = 6;
  int period = 30;
  bool isHotp = false;
  uint64_t hotpCounter = 0;
};

enum class PinLoginCheck {
  DistinctOk = 0,
  MatchesLoginCode = 1,
  HelperError = 2,
};

enum class VaultError {
  Ok = 0,
  NotFound = 1,
  WrongPin = 2,
  Corrupt = 3,
  IoError = 4,
};

namespace bauth_detail {

constexpr char kVaultMagic[8] = {'B', 'A', 'U', 'T', 'H', 'V', '0', '1'};
constexpr uint32_t kDefaultPbkdf2Iters = 150000u;
constexpr uint32_t kMinPbkdf2Iters = 10000u;
constexpr uint32_t kMaxPbkdf2Iters = 2000000u;
constexpr size_t kSaltLen = 16;
constexpr size_t kIvLen = 12;
constexpr size_t kTagLen = 16;
constexpr size_t kHeaderLen = 8 + 4 + kSaltLen + kIvLen;  // 40 bytes

inline void cleanseString(std::string& s) {
  if (!s.empty()) {
    OPENSSL_cleanse(&s[0], s.size());
    s.clear();
  }
}

inline void writeBe32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>((v >> 24) & 0xff);
  p[1] = static_cast<uint8_t>((v >> 16) & 0xff);
  p[2] = static_cast<uint8_t>((v >> 8) & 0xff);
  p[3] = static_cast<uint8_t>(v & 0xff);
}

inline uint32_t readBe32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

inline std::string toLowerAscii(const std::string& s) {
  std::string out = s;
  for (char& ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

inline std::string trimWhitespace(const std::string& s) {
  size_t b = 0;
  while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  size_t e = s.size();
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

inline std::string percentDecode(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
      };
      int hi = hexVal(s[i + 1]);
      int lo = hexVal(s[i + 2]);
      if (hi >= 0 && lo >= 0) {
        char decoded = static_cast<char>((hi << 4) | lo);
        if (decoded != '\0') out.push_back(decoded);
        i += 2;
        continue;
      }
    }
    out.push_back(s[i]);
  }
  return out;
}

inline bool ensureDirRecursive(const std::string& dir, mode_t mode) {
  if (dir.empty()) return false;
  std::string cur;
  size_t i = 0;
  if (dir[0] == '/') {
    cur = "/";
    i = 1;
  }
  while (i <= dir.size()) {
    size_t next = dir.find('/', i);
    std::string seg =
        (next == std::string::npos) ? dir.substr(i) : dir.substr(i, next - i);
    if (!seg.empty()) {
      if (cur.size() > 1 || (cur.empty())) {
        if (!cur.empty() && cur.back() != '/') cur.push_back('/');
      }
      cur += seg;
      if (::mkdir(cur.c_str(), mode) != 0 && errno != EEXIST) {
        return false;
      }
    }
    if (next == std::string::npos) break;
    i = next + 1;
  }
  (void)::chmod(dir.c_str(), mode);
  return true;
}

inline std::string hexEncodeStr(const std::string& s) {
  static const char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(s.size() * 2);
  for (unsigned char c : s) {
    out.push_back(kHex[(c >> 4) & 0x0f]);
    out.push_back(kHex[c & 0x0f]);
  }
  return out;
}

inline bool hexDecodeStr(const std::string& hex, std::string* out) {
  if (!out || (hex.size() % 2) != 0) return false;
  auto val = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
  };
  out->clear();
  out->reserve(hex.size() / 2);
  for (size_t i = 0; i < hex.size(); i += 2) {
    int hi = val(hex[i]);
    int lo = val(hex[i + 1]);
    if (hi < 0 || lo < 0) return false;
    out->push_back(static_cast<char>((hi << 4) | lo));
  }
  return true;
}

inline std::string serializeEntries(const std::vector<BAuthEntry>& entries) {
  std::string out = "BV1\n";
  for (const auto& e : entries) {
    std::string line =
        hexEncodeStr(e.id) + "\t" + hexEncodeStr(e.issuer) + "\t" +
        hexEncodeStr(e.account) + "\t" + hexEncodeStr(e.secretBase32) + "\t" +
        std::to_string(static_cast<int>(e.algo)) + "\t" +
        std::to_string(e.digits) + "\t" + std::to_string(e.period) + "\t" +
        std::to_string(e.isHotp ? 1 : 0) + "\t" +
        std::to_string(e.hotpCounter) + "\n";
    out += line;
    cleanseString(line);
  }
  return out;
}

inline bool deserializeEntries(const std::string& plain,
                               std::vector<BAuthEntry>* outEntries) {
  if (!outEntries) return false;
  outEntries->clear();
  size_t pos = 0;
  size_t nl = plain.find('\n');
  if (nl == std::string::npos || plain.substr(0, nl) != "BV1") return false;
  pos = nl + 1;
  while (pos < plain.size()) {
    size_t end = plain.find('\n', pos);
    std::string line = (end == std::string::npos)
                           ? plain.substr(pos)
                           : plain.substr(pos, end - pos);
    pos = (end == std::string::npos) ? plain.size() : end + 1;
    if (line.empty()) continue;

    std::string fields[9];
    size_t fIdx = 0;
    size_t start = 0;
    while (fIdx < 9 && start <= line.size()) {
      size_t tab = line.find('\t', start);
      if (tab == std::string::npos) {
        fields[fIdx++] = line.substr(start);
        break;
      }
      fields[fIdx++] = line.substr(start, tab - start);
      start = tab + 1;
    }
    if (fIdx != 9) {
      cleanseString(line);
      return false;
    }
    BAuthEntry e;
    if (!hexDecodeStr(fields[0], &e.id) ||
        !hexDecodeStr(fields[1], &e.issuer) ||
        !hexDecodeStr(fields[2], &e.account) ||
        !hexDecodeStr(fields[3], &e.secretBase32)) {
      cleanseString(line);
      cleanseString(e.secretBase32);
      return false;
    }
    int algoInt = std::atoi(fields[4].c_str());
    if (algoInt < 0 || algoInt > 2) algoInt = 0;
    e.algo = static_cast<TotpAlgo>(algoInt);
    e.digits = std::clamp(std::atoi(fields[5].c_str()), 6, 8);
    e.period = std::clamp(std::atoi(fields[6].c_str()), 10, 3600);
    e.isHotp = (std::atoi(fields[7].c_str()) != 0);
    e.hotpCounter = std::strtoull(fields[8].c_str(), nullptr, 10);
    outEntries->push_back(std::move(e));
    cleanseString(line);
  }
  return true;
}

inline bool writeFileAtomic0600(const std::string& path, const uint8_t* data,
                                size_t len) {
  size_t slash = path.rfind('/');
  if (slash != std::string::npos && slash > 0) {
    if (!ensureDirRecursive(path.substr(0, slash), 0700)) return false;
  }
  std::string tmpPath = path + ".tmp." + std::to_string(::getpid());
  int fd = ::open(tmpPath.c_str(),
                  O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) return false;
  (void)::fchmod(fd, 0600);
  size_t off = 0;
  bool ok = true;
  while (off < len) {
    ssize_t w = ::write(fd, data + off, len - off);
    if (w < 0) {
      if (errno == EINTR) continue;
      ok = false;
      break;
    }
    off += static_cast<size_t>(w);
  }
  if (ok && ::fsync(fd) != 0) ok = false;
  if (::close(fd) != 0) ok = false;
  if (!ok) {
    ::unlink(tmpPath.c_str());
    return false;
  }
  if (::rename(tmpPath.c_str(), path.c_str()) != 0) {
    ::unlink(tmpPath.c_str());
    return false;
  }
  return true;
}

}  // namespace bauth_detail

inline void wipeBAuthEntry(BAuthEntry& entry) {
  bauth_detail::cleanseString(entry.secretBase32);
  entry.issuer.clear();
  entry.account.clear();
  entry.id.clear();
}

inline void wipeBAuthEntries(std::vector<BAuthEntry>& entries) {
  for (auto& e : entries) {
    wipeBAuthEntry(e);
  }
  entries.clear();
}

inline std::string getBAuthHomeDir() {
  if (::access("/tmp/bananarchy_duress_mode", F_OK) == 0) {
    return "/tmp/duress_home";
  }
  const char* home = std::getenv("HOME");
  if (home && home[0]) return home;
  return "/home/user";
}

inline std::string getBAuthVaultPath() {
  const char* envVault = std::getenv("BANANARCHY_BAUTH_VAULT_PATH");
  if (envVault && envVault[0]) return envVault;
  return getBAuthHomeDir() + "/.local/share/sxmo/bauth/vault.enc";
}

inline std::string getPendingBAuthQrPath() {
  const char* rdir = std::getenv("XDG_RUNTIME_DIR");
  std::string base = (rdir && rdir[0]) ? rdir : "/run/user/10000";
  if (::access(base.c_str(), W_OK) != 0) {
    base = "/tmp";
  }
  return base + "/bauth_qr_result.uri";
}

inline bool writePendingBAuthQrPayload(const std::string& payload) {
  std::string path = getPendingBAuthQrPath();
  return bauth_detail::writeFileAtomic0600(
      path, reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
}

inline bool consumePendingBAuthQrPayload(std::string* outPayload) {
  if (!outPayload) return false;
  outPayload->clear();
  std::string path = getPendingBAuthQrPath();
  int fd = ::open(path.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) return false;
  struct stat st {};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
      st.st_size > 16384) {
    ::close(fd);
    ::unlink(path.c_str());
    return false;
  }
  std::string buf(static_cast<size_t>(st.st_size), '\0');
  size_t off = 0;
  while (off < buf.size()) {
    ssize_t r = ::read(fd, &buf[off], buf.size() - off);
    if (r <= 0) break;
    off += static_cast<size_t>(r);
  }
  buf.resize(off);
  // Overwrite temporary URI file with zeros before unlinking.
  if (off > 0 && ::lseek(fd, 0, SEEK_SET) == 0) {
    std::vector<uint8_t> zeros(off, 0);
    size_t wiped = 0;
    while (wiped < zeros.size()) {
      ssize_t n = ::write(fd, zeros.data() + wiped, zeros.size() - wiped);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) break;
      wiped += static_cast<size_t>(n);
    }
  }
  ::close(fd);
  ::unlink(path.c_str());
  if (buf.empty()) return false;
  *outPayload = std::move(buf);
  return true;
}

/** Normalize user-entered Base32 secret: uppercase and strip spaces/hyphens/=. */
inline std::string normalizeBase32(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (unsigned char ch : in) {
    if (ch == ' ' || ch == '-' || ch == '\t' || ch == '\r' || ch == '\n' ||
        ch == '=') {
      continue;
    }
    out.push_back(static_cast<char>(std::toupper(ch)));
  }
  return out;
}

/** Decode RFC 4648 Base32 secret string into raw key bytes. */
inline bool base32Decode(const std::string& in, std::vector<uint8_t>* outBytes,
                         std::string* errOut = nullptr) {
  if (!outBytes) return false;
  outBytes->clear();
  std::string clean = normalizeBase32(in);
  if (clean.empty()) {
    if (errOut) *errOut = "Empty Base32 secret";
    return false;
  }
  uint32_t buffer = 0;
  int bitsLeft = 0;
  for (char c : clean) {
    int val = -1;
    if (c >= 'A' && c <= 'Z') {
      val = c - 'A';
    } else if (c >= '2' && c <= '7') {
      val = 26 + (c - '2');
    } else {
      if (errOut) {
        *errOut = std::string("Invalid Base32 character: ") + c;
      }
      if (!outBytes->empty()) {
        OPENSSL_cleanse(outBytes->data(), outBytes->size());
        outBytes->clear();
      }
      bauth_detail::cleanseString(clean);
      return false;
    }
    buffer = (buffer << 5) | static_cast<uint32_t>(val);
    bitsLeft += 5;
    if (bitsLeft >= 8) {
      outBytes->push_back(
          static_cast<uint8_t>((buffer >> (bitsLeft - 8)) & 0xffu));
      bitsLeft -= 8;
    }
  }
  bauth_detail::cleanseString(clean);
  if (outBytes->empty()) {
    if (errOut) *errOut = "Secret decodes to 0 bytes";
    return false;
  }
  return true;
}

/** Generate 6..8 digit RFC 6238 TOTP / RFC 4226 HOTP code via OpenSSL HMAC. */
inline bool computeOtpCode(const BAuthEntry& entry, int64_t unixTimeSec,
                           std::string* outCode, int* outRemSec = nullptr) {
  if (!outCode) return false;
  outCode->clear();
  std::vector<uint8_t> key;
  if (!base32Decode(entry.secretBase32, &key)) return false;

  int period = std::clamp(entry.period, 10, 3600);
  int digits = std::clamp(entry.digits, 6, 8);
  uint64_t counter = entry.hotpCounter;
  if (!entry.isHotp) {
    uint64_t t = static_cast<uint64_t>(std::max<int64_t>(0, unixTimeSec));
    counter = t / static_cast<uint64_t>(period);
    if (outRemSec) {
      *outRemSec = period - static_cast<int>(t % static_cast<uint64_t>(period));
    }
  } else if (outRemSec) {
    *outRemSec = 0;
  }

  uint8_t counterBytes[8];
  for (int i = 7; i >= 0; --i) {
    counterBytes[i] = static_cast<uint8_t>(counter & 0xffu);
    counter >>= 8;
  }

  const EVP_MD* md = EVP_sha1();
  if (entry.algo == TotpAlgo::SHA256) md = EVP_sha256();
  else if (entry.algo == TotpAlgo::SHA512) md = EVP_sha512();

  uint8_t digest[EVP_MAX_MD_SIZE] = {};
  unsigned int digestLen = 0;
  uint8_t* h = ::HMAC(md, key.data(), static_cast<int>(key.size()), counterBytes,
                      sizeof(counterBytes), digest, &digestLen);
  OPENSSL_cleanse(key.data(), key.size());
  key.clear();
  if (!h || digestLen < 20) {
    OPENSSL_cleanse(digest, sizeof(digest));
    return false;
  }

  size_t offset = static_cast<size_t>(digest[digestLen - 1] & 0x0f);
  if (offset + 4 > digestLen) {
    OPENSSL_cleanse(digest, sizeof(digest));
    return false;
  }
  uint32_t binCode = (static_cast<uint32_t>(digest[offset] & 0x7f) << 24) |
                     (static_cast<uint32_t>(digest[offset + 1]) << 16) |
                     (static_cast<uint32_t>(digest[offset + 2]) << 8) |
                     static_cast<uint32_t>(digest[offset + 3]);
  OPENSSL_cleanse(digest, sizeof(digest));

  uint32_t mod = 1000000u;
  if (digits == 7) mod = 10000000u;
  else if (digits == 8) mod = 100000000u;
  uint32_t otp = binCode % mod;

  char fmt[16];
  std::snprintf(fmt, sizeof(fmt), "%%0%du", digits);
  char buf[16];
  std::snprintf(buf, sizeof(buf), fmt, otp);
  *outCode = buf;
  OPENSSL_cleanse(buf, sizeof(buf));
  return true;
}

/** Parse otpauth://totp/... or otpauth://hotp/... provisioning URI. */
inline bool parseOtpAuthUri(const std::string& rawUri, BAuthEntry* outEntry,
                            std::string* errOut = nullptr) {
  if (!outEntry) return false;
  std::string uri = bauth_detail::trimWhitespace(rawUri);
  std::string low = bauth_detail::toLowerAscii(uri);
  bool isHotp = false;
  size_t restStart = 0;
  if (low.rfind("otpauth://totp/", 0) == 0) {
    isHotp = false;
    restStart = 15;
  } else if (low.rfind("otpauth://hotp/", 0) == 0) {
    isHotp = true;
    restStart = 15;
  } else {
    if (errOut) *errOut = "Unsupported otpauth URI scheme/type";
    return false;
  }

  size_t qPos = uri.find('?', restStart);
  if (qPos == std::string::npos) {
    if (errOut) *errOut = "Missing otpauth query parameters";
    return false;
  }
  std::string rawLabel = uri.substr(restStart, qPos - restStart);
  while (!rawLabel.empty() && rawLabel.front() == '/') rawLabel.erase(0, 1);
  std::string label = bauth_detail::percentDecode(rawLabel);

  BAuthEntry entry;
  entry.isHotp = isHotp;
  size_t colon = label.find(':');
  if (colon != std::string::npos) {
    entry.issuer = bauth_detail::trimWhitespace(label.substr(0, colon));
    entry.account = bauth_detail::trimWhitespace(label.substr(colon + 1));
  } else {
    entry.account = bauth_detail::trimWhitespace(label);
  }

  std::string query = uri.substr(qPos + 1);
  size_t cur = 0;
  while (cur <= query.size()) {
    size_t amp = query.find('&', cur);
    std::string pair = (amp == std::string::npos)
                           ? query.substr(cur)
                           : query.substr(cur, amp - cur);
    cur = (amp == std::string::npos) ? query.size() + 1 : amp + 1;
    if (pair.empty()) continue;
    size_t eq = pair.find('=');
    if (eq == std::string::npos) continue;
    std::string key =
        bauth_detail::toLowerAscii(bauth_detail::percentDecode(pair.substr(0, eq)));
    std::string val = bauth_detail::percentDecode(pair.substr(eq + 1));
    if (key == "secret") {
      entry.secretBase32 = normalizeBase32(val);
      bauth_detail::cleanseString(val);
    } else if (key == "issuer") {
      std::string iss = bauth_detail::trimWhitespace(val);
      if (!iss.empty()) entry.issuer = iss;
    } else if (key == "algorithm") {
      std::string alg = bauth_detail::toLowerAscii(bauth_detail::trimWhitespace(val));
      if (alg == "sha256") entry.algo = TotpAlgo::SHA256;
      else if (alg == "sha512") entry.algo = TotpAlgo::SHA512;
      else entry.algo = TotpAlgo::SHA1;
    } else if (key == "digits") {
      int d = std::atoi(val.c_str());
      if (d < 6 || d > 8) {
        if (errOut) *errOut = "Unsupported OTP digit count";
        wipeBAuthEntry(entry);
        return false;
      }
      entry.digits = d;
    } else if (key == "period") {
      int p = std::atoi(val.c_str());
      if (p < 10 || p > 3600) {
        if (errOut) *errOut = "Invalid TOTP period";
        wipeBAuthEntry(entry);
        return false;
      }
      entry.period = p;
    } else if (key == "counter") {
      entry.hotpCounter = std::strtoull(val.c_str(), nullptr, 10);
    }
  }

  std::vector<uint8_t> keyCheck;
  std::string b32Err;
  if (!base32Decode(entry.secretBase32, &keyCheck, &b32Err)) {
    if (errOut) *errOut = b32Err;
    wipeBAuthEntry(entry);
    return false;
  }
  OPENSSL_cleanse(keyCheck.data(), keyCheck.size());
  keyCheck.clear();

  if (entry.issuer.empty()) {
    entry.issuer = entry.account.empty() ? "Account" : entry.account;
  }
  uint8_t rnd[8] = {};
  (void)RAND_bytes(rnd, sizeof(rnd));
  char idBuf[24];
  std::snprintf(idBuf, sizeof(idBuf), "%02x%02x%02x%02x%02x%02x%02x%02x",
                rnd[0], rnd[1], rnd[2], rnd[3], rnd[4], rnd[5], rnd[6], rnd[7]);
  entry.id = idBuf;
  *outEntry = std::move(entry);
  return true;
}

inline std::string newBAuthEntryId() {
  uint8_t rnd[8] = {};
  (void)RAND_bytes(rnd, sizeof(rnd));
  char idBuf[24];
  std::snprintf(idBuf, sizeof(idBuf), "%02x%02x%02x%02x%02x%02x%02x%02x",
                rnd[0], rnd[1], rnd[2], rnd[3], rnd[4], rnd[5], rnd[6], rnd[7]);
  return idBuf;
}

inline bool isValidMasterPinFormat(const std::string& pin) {
  if (pin.size() < 4 || pin.size() > 32) return false;
  for (unsigned char c : pin) {
    if (c < '0' || c > '9') return false;
  }
  return true;
}

/** Fail-closed verification that candidatePin does NOT match the system login or duress PIN. */
inline PinLoginCheck checkPinNotEqualLoginCode(const std::string& candidatePin) {
  if (!isValidMasterPinFormat(candidatePin)) return PinLoginCheck::HelperError;

  int pipeFd[2] = {-1, -1};
  if (::pipe2(pipeFd, O_CLOEXEC) != 0) {
    if (::pipe(pipeFd) != 0) return PinLoginCheck::HelperError;
  }

  const char* overrideCmd = std::getenv("BANANARCHY_VERIFY_PASSCODE_CMD");
  pid_t pid = ::fork();
  if (pid < 0) {
    ::close(pipeFd[0]);
    ::close(pipeFd[1]);
    return PinLoginCheck::HelperError;
  }
  if (pid == 0) {
    ::close(pipeFd[1]);
    ::dup2(pipeFd[0], STDIN_FILENO);
    ::close(pipeFd[0]);
    int nullFd = ::open("/dev/null", O_WRONLY);
    if (nullFd >= 0) {
      ::dup2(nullFd, STDOUT_FILENO);
      ::dup2(nullFd, STDERR_FILENO);
      ::close(nullFd);
    }
    if (overrideCmd && overrideCmd[0]) {
      const char* argv[] = {overrideCmd, "user", nullptr};
      ::execv(overrideCmd, const_cast<char* const*>(argv));
    } else {
      const char* argv[] = {"doas", "-n", "/usr/bin/bananarchy-verify-passcode",
                            "user", nullptr};
      ::execv("/usr/bin/doas", const_cast<char* const*>(argv));
    }
    ::_exit(127);
  }

  ::close(pipeFd[0]);
  std::string line = candidatePin + "\n";
  size_t off = 0;
  while (off < line.size()) {
    ssize_t w = ::write(pipeFd[1], line.data() + off, line.size() - off);
    if (w < 0) {
      if (errno == EINTR) continue;
      break;
    }
    off += static_cast<size_t>(w);
  }
  bauth_detail::cleanseString(line);
  ::close(pipeFd[1]);

  int status = 0;
  pid_t waited = -1;
  do {
    waited = ::waitpid(pid, &status, 0);
  } while (waited < 0 && errno == EINTR);

  if (waited != pid || !WIFEXITED(status)) return PinLoginCheck::HelperError;
  int code = WEXITSTATUS(status);
  if (code == 1) return PinLoginCheck::DistinctOk;
  if (code == 0 || code == 10) return PinLoginCheck::MatchesLoginCode;
  return PinLoginCheck::HelperError;
}

/** Encrypt and atomically write entries to vault.enc using PBKDF2 + AES-256-GCM. */
inline VaultError saveEncryptedBAuthVault(
    const std::string& path, const std::string& masterPin,
    const std::vector<BAuthEntry>& entries) {
  if (!isValidMasterPinFormat(masterPin)) return VaultError::WrongPin;

  uint8_t header[bauth_detail::kHeaderLen] = {};
  std::memcpy(header, bauth_detail::kVaultMagic, 8);
  bauth_detail::writeBe32(header + 8, bauth_detail::kDefaultPbkdf2Iters);
  if (RAND_bytes(header + 12, bauth_detail::kSaltLen) != 1 ||
      RAND_bytes(header + 12 + bauth_detail::kSaltLen, bauth_detail::kIvLen) !=
          1) {
    return VaultError::IoError;
  }

  std::array<uint8_t, 32> key{};
  if (PKCS5_PBKDF2_HMAC(masterPin.data(), static_cast<int>(masterPin.size()),
                        header + 12, static_cast<int>(bauth_detail::kSaltLen),
                        static_cast<int>(bauth_detail::kDefaultPbkdf2Iters),
                        EVP_sha256(), static_cast<int>(key.size()),
                        key.data()) != 1) {
    OPENSSL_cleanse(key.data(), key.size());
    return VaultError::IoError;
  }

  std::string plain = bauth_detail::serializeEntries(entries);
  std::vector<uint8_t> blob(bauth_detail::kHeaderLen + plain.size() + 32 +
                            bauth_detail::kTagLen);
  std::memcpy(blob.data(), header, bauth_detail::kHeaderLen);

  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (!ctx) {
    OPENSSL_cleanse(key.data(), key.size());
    bauth_detail::cleanseString(plain);
    return VaultError::IoError;
  }

  int outLen1 = 0;
  int outLen2 = 0;
  bool ok =
      EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) ==
          1 &&
      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN,
                          static_cast<int>(bauth_detail::kIvLen), nullptr) ==
          1 &&
      EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(),
                         header + 12 + bauth_detail::kSaltLen) == 1 &&
      EVP_EncryptUpdate(ctx, nullptr, &outLen1, header,
                        static_cast<int>(bauth_detail::kHeaderLen)) == 1 &&
      EVP_EncryptUpdate(ctx, blob.data() + bauth_detail::kHeaderLen, &outLen1,
                        reinterpret_cast<const uint8_t*>(plain.data()),
                        static_cast<int>(plain.size())) == 1 &&
      EVP_EncryptFinal_ex(
          ctx, blob.data() + bauth_detail::kHeaderLen + outLen1, &outLen2) == 1 &&
      EVP_CIPHER_CTX_ctrl(
          ctx, EVP_CTRL_GCM_GET_TAG, static_cast<int>(bauth_detail::kTagLen),
          blob.data() + bauth_detail::kHeaderLen + outLen1 + outLen2) == 1;

  EVP_CIPHER_CTX_free(ctx);
  OPENSSL_cleanse(key.data(), key.size());
  bauth_detail::cleanseString(plain);

  if (!ok) return VaultError::IoError;
  blob.resize(bauth_detail::kHeaderLen + static_cast<size_t>(outLen1) +
              static_cast<size_t>(outLen2) + bauth_detail::kTagLen);

  if (!bauth_detail::writeFileAtomic0600(path, blob.data(), blob.size())) {
    return VaultError::IoError;
  }
  return VaultError::Ok;
}

/** Read and AES-256-GCM decrypt entries from vault.enc. */
inline VaultError loadEncryptedBAuthVault(const std::string& path,
                                          const std::string& masterPin,
                                          std::vector<BAuthEntry>* outEntries) {
  if (!outEntries) return VaultError::IoError;
  int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    return (errno == ENOENT) ? VaultError::NotFound : VaultError::IoError;
  }
  struct stat st {};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    ::close(fd);
    return VaultError::IoError;
  }
  if (st.st_size <
      static_cast<off_t>(bauth_detail::kHeaderLen + bauth_detail::kTagLen) ||
      st.st_size > 4 * 1024 * 1024) {
    ::close(fd);
    return VaultError::Corrupt;
  }
  std::vector<uint8_t> blob(static_cast<size_t>(st.st_size));
  size_t off = 0;
  while (off < blob.size()) {
    ssize_t r = ::read(fd, blob.data() + off, blob.size() - off);
    if (r < 0) {
      if (errno == EINTR) continue;
      ::close(fd);
      return VaultError::IoError;
    }
    if (r == 0) break;
    off += static_cast<size_t>(r);
  }
  ::close(fd);
  if (off != blob.size()) return VaultError::Corrupt;
  if (std::memcmp(blob.data(), bauth_detail::kVaultMagic, 8) != 0) {
    return VaultError::Corrupt;
  }

  uint32_t iters = bauth_detail::readBe32(blob.data() + 8);
  if (iters < bauth_detail::kMinPbkdf2Iters ||
      iters > bauth_detail::kMaxPbkdf2Iters) {
    return VaultError::Corrupt;
  }
  if (!isValidMasterPinFormat(masterPin)) return VaultError::WrongPin;

  const uint8_t* salt = blob.data() + 12;
  const uint8_t* iv = salt + bauth_detail::kSaltLen;
  const uint8_t* ct = blob.data() + bauth_detail::kHeaderLen;
  size_t ctLen = blob.size() - bauth_detail::kHeaderLen - bauth_detail::kTagLen;
  const uint8_t* tag = ct + ctLen;

  std::array<uint8_t, 32> key{};
  if (PKCS5_PBKDF2_HMAC(masterPin.data(), static_cast<int>(masterPin.size()),
                        salt, static_cast<int>(bauth_detail::kSaltLen),
                        static_cast<int>(iters), EVP_sha256(),
                        static_cast<int>(key.size()), key.data()) != 1) {
    OPENSSL_cleanse(key.data(), key.size());
    return VaultError::IoError;
  }

  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (!ctx) {
    OPENSSL_cleanse(key.data(), key.size());
    return VaultError::IoError;
  }

  std::string plain(ctLen + 32, '\0');
  int outLen1 = 0;
  int outLen2 = 0;
  bool ok =
      EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) ==
          1 &&
      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN,
                          static_cast<int>(bauth_detail::kIvLen), nullptr) ==
          1 &&
      EVP_DecryptInit_ex(ctx, nullptr, nullptr, key.data(), iv) == 1 &&
      EVP_DecryptUpdate(ctx, nullptr, &outLen1, blob.data(),
                        static_cast<int>(bauth_detail::kHeaderLen)) == 1 &&
      EVP_DecryptUpdate(ctx, reinterpret_cast<uint8_t*>(&plain[0]), &outLen1,
                        ct, static_cast<int>(ctLen)) == 1 &&
      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG,
                          static_cast<int>(bauth_detail::kTagLen),
                          const_cast<uint8_t*>(tag)) == 1 &&
      EVP_DecryptFinal_ex(
          ctx, reinterpret_cast<uint8_t*>(&plain[0]) + outLen1, &outLen2) == 1;

  EVP_CIPHER_CTX_free(ctx);
  OPENSSL_cleanse(key.data(), key.size());

  if (!ok) {
    bauth_detail::cleanseString(plain);
    return VaultError::WrongPin;
  }
  plain.resize(static_cast<size_t>(outLen1 + outLen2));
  bool parsed = bauth_detail::deserializeEntries(plain, outEntries);
  bauth_detail::cleanseString(plain);
  if (!parsed) {
    wipeBAuthEntries(*outEntries);
    return VaultError::Corrupt;
  }
  return VaultError::Ok;
}

}  // namespace bananarchy

#endif  // BANANARCHY_BAUTH_TOTP_H
