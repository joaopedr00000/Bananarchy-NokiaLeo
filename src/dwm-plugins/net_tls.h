// SPDX-License-Identifier: GPL-2.0-only
// Shared C++20 TCP / OpenSSL TLS / STARTTLS / Digest / MIME / HTTPS helpers
// for Bananarchy NeoUI DWM plugins (SIP, Email, IRC, SmallWeb, GPS/OSM).

#ifndef DWM_PLUGINS_NET_TLS_H
#define DWM_PLUGINS_NET_TLS_H

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sstream>
#include <string>
#include <vector>

#include "phone_data.h"

namespace bananarchy {

inline void ensureOpenSslInit() {
  static bool initialized = false;
  if (!initialized) {
    OPENSSL_init_ssl(OPENSSL_INIT_LOAD_SSL_STRINGS |
                         OPENSSL_INIT_LOAD_CRYPTO_STRINGS,
                     nullptr);
    initialized = true;
  }
}

inline std::string md5Hex(const std::string& input) {
  ensureOpenSslInit();
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int digestLen = 0;
  EVP_MD_CTX* ctx = EVP_MD_CTX_new();
  if (!ctx) {
    return "";
  }
  if (EVP_DigestInit_ex(ctx, EVP_md5(), nullptr) != 1 ||
      EVP_DigestUpdate(ctx, input.data(), input.size()) != 1 ||
      EVP_DigestFinal_ex(ctx, digest, &digestLen) != 1) {
    EVP_MD_CTX_free(ctx);
    return "";
  }
  EVP_MD_CTX_free(ctx);
  char hex[64];
  for (unsigned int i = 0; i < digestLen && i < 16; ++i) {
    std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
  }
  hex[digestLen * 2] = '\0';
  return std::string(hex);
}

inline std::string randomHexToken(size_t numBytes = 8) {
  ensureOpenSslInit();
  std::vector<unsigned char> buf(numBytes);
  if (RAND_bytes(buf.data(), static_cast<int>(numBytes)) != 1) {
    uint64_t t = static_cast<uint64_t>(nowMs()) ^
                 (static_cast<uint64_t>(::getpid()) << 16);
    for (size_t i = 0; i < numBytes; ++i) {
      buf[i] = static_cast<unsigned char>((t >> ((i % 8) * 8)) & 0xff);
      t = t * 6364136223846793005ULL + 1442695040888963407ULL;
    }
  }
  std::string out;
  out.reserve(numBytes * 2);
  char tmp[4];
  for (size_t i = 0; i < numBytes; ++i) {
    std::snprintf(tmp, sizeof(tmp), "%02x", buf[i]);
    out += tmp;
  }
  return out;
}

inline std::string base64Encode(const void* rawData, size_t len) {
  static constexpr char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const auto* in = static_cast<const unsigned char*>(rawData);
  std::string out;
  out.reserve(((len + 2) / 3) * 4);
  for (size_t i = 0; i < len; i += 3) {
    uint32_t v = static_cast<uint32_t>(in[i]) << 16;
    if (i + 1 < len) v |= static_cast<uint32_t>(in[i + 1]) << 8;
    if (i + 2 < len) v |= static_cast<uint32_t>(in[i + 2]);
    out.push_back(kTable[(v >> 18) & 0x3f]);
    out.push_back(kTable[(v >> 12) & 0x3f]);
    out.push_back((i + 1 < len) ? kTable[(v >> 6) & 0x3f] : '=');
    out.push_back((i + 2 < len) ? kTable[v & 0x3f] : '=');
  }
  return out;
}

inline std::string base64EncodeStr(const std::string& s) {
  return base64Encode(s.data(), s.size());
}

inline std::string base64Decode(const std::string& input) {
  std::string out;
  out.reserve((input.size() * 3) / 4);
  uint32_t val = 0;
  int valb = -8;
  for (unsigned char c : input) {
    int d = -1;
    if (c >= 'A' && c <= 'Z') d = c - 'A';
    else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
    else if (c >= '0' && c <= '9') d = c - '0' + 52;
    else if (c == '+') d = 62;
    else if (c == '/') d = 63;
    else if (c == '=') break;
    else continue;
    val = (val << 6) + static_cast<uint32_t>(d);
    valb += 6;
    if (valb >= 0) {
      out.push_back(static_cast<char>((val >> valb) & 0xff));
      valb -= 8;
    }
  }
  return out;
}

inline std::string decodeQuotedPrintable(const std::string& input,
                                         bool underscoreAsSpace = false) {
  std::string out;
  out.reserve(input.size());
  for (size_t i = 0; i < input.size(); ++i) {
    if (input[i] == '=' && i + 1 < input.size()) {
      if (input[i + 1] == '\r' && i + 2 < input.size() && input[i + 2] == '\n') {
        i += 2;
        continue;
      }
      if (input[i + 1] == '\n') {
        i += 1;
        continue;
      }
      if (i + 2 < input.size()) {
        int hi = themeHexNibble(input[i + 1]);
        int lo = themeHexNibble(input[i + 2]);
        if (hi >= 0 && lo >= 0) {
          out.push_back(static_cast<char>((hi << 4) | lo));
          i += 2;
          continue;
        }
      }
    } else if (underscoreAsSpace && input[i] == '_') {
      out.push_back(' ');
      continue;
    }
    out.push_back(input[i]);
  }
  return out;
}

// Decode RFC 2047 encoded words (=?utf-8?B?...?= or =?utf-8?Q?...?=)
inline std::string decodeMimeHeader(const std::string& raw) {
  std::string out;
  size_t pos = 0;
  while (pos < raw.size()) {
    size_t start = raw.find("=?", pos);
    if (start == std::string::npos) {
      out.append(raw.substr(pos));
      break;
    }
    std::string between = raw.substr(pos, start - pos);
    bool onlySpace = !out.empty();
    for (char c : between) {
      if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
        onlySpace = false;
        break;
      }
    }
    if (!onlySpace) {
      out.append(between);
    }
    size_t q1 = raw.find('?', start + 2);
    if (q1 == std::string::npos || q1 + 3 >= raw.size() || raw[q1 + 2] != '?') {
      out.append(raw.substr(start, 2));
      pos = start + 2;
      continue;
    }
    char enc = static_cast<char>(std::toupper(static_cast<unsigned char>(raw[q1 + 1])));
    size_t end = raw.find("?=", q1 + 3);
    if (end == std::string::npos) {
      out.append(raw.substr(start));
      break;
    }
    std::string payload = raw.substr(q1 + 3, end - (q1 + 3));
    if (enc == 'B') {
      out.append(base64Decode(payload));
    } else if (enc == 'Q') {
      out.append(decodeQuotedPrintable(payload, true));
    } else {
      out.append(payload);
    }
    pos = end + 2;
  }
  // Strip CR/LF in single-line headers
  std::string clean;
  clean.reserve(out.size());
  for (char c : out) {
    if (c == '\r' || c == '\n') {
      if (!clean.empty() && clean.back() != ' ') {
        clean.push_back(' ');
      }
    } else {
      clean.push_back(c);
    }
  }
  return trimStr(clean);
}

inline std::string stripHtmlTags(const std::string& html) {
  std::string out;
  out.reserve(html.size());
  bool inTag = false;
  bool inStyleOrScript = false;
  std::string tagName;
  for (size_t i = 0; i < html.size(); ++i) {
    char c = html[i];
    if (c == '<') {
      inTag = true;
      tagName.clear();
      continue;
    }
    if (c == '>') {
      inTag = false;
      std::string low = toLowerStr(trimStr(tagName));
      if (low.rfind("script", 0) == 0 || low.rfind("style", 0) == 0) {
        inStyleOrScript = true;
      } else if (low.rfind("/script", 0) == 0 || low.rfind("/style", 0) == 0) {
        inStyleOrScript = false;
      } else if (low == "br" || low == "br/" || low == "p" || low == "/p" ||
                 low == "div" || low == "/div" || low == "li" || low == "tr") {
        if (!out.empty() && out.back() != '\n') {
          out.push_back('\n');
        }
      }
      continue;
    }
    if (inTag) {
      if (tagName.size() < 24) {
        tagName.push_back(c);
      }
      continue;
    }
    if (inStyleOrScript) {
      continue;
    }
    if (c == '&') {
      size_t semi = html.find(';', i + 1);
      if (semi != std::string::npos && semi - i <= 10) {
        std::string ent = toLowerStr(html.substr(i + 1, semi - i - 1));
        if (ent == "amp") { out.push_back('&'); i = semi; continue; }
        if (ent == "lt") { out.push_back('<'); i = semi; continue; }
        if (ent == "gt") { out.push_back('>'); i = semi; continue; }
        if (ent == "quot") { out.push_back('"'); i = semi; continue; }
        if (ent == "apos" || ent == "#39") { out.push_back('\''); i = semi; continue; }
        if (ent == "nbsp") { out.push_back(' '); i = semi; continue; }
      }
    }
    out.push_back(c);
  }
  return trimStr(out);
}

class NetStream {
 public:
  NetStream() = default;
  ~NetStream() { close(); }

  NetStream(const NetStream&) = delete;
  NetStream& operator=(const NetStream&) = delete;

  int fd() const { return fd_; }
  bool isConnected() const { return fd_ >= 0; }
  bool isTls() const { return ssl_ != nullptr; }
  const std::string& lastError() const { return lastErr_; }

  void close() {
    if (ssl_) {
      SSL_shutdown(ssl_);
      SSL_free(ssl_);
      ssl_ = nullptr;
    }
    if (ctx_) {
      SSL_CTX_free(ctx_);
      ctx_ = nullptr;
    }
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
    rxBuf_.clear();
  }

  bool connectTcp(const std::string& host, int port, int timeoutMs = 6000) {
    close();
    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    char portStr[16];
    std::snprintf(portStr, sizeof(portStr), "%d", port);
    int rc = ::getaddrinfo(host.c_str(), portStr, &hints, &res);
    if (rc != 0 || !res) {
      lastErr_ = std::string("DNS failed: ") + host;
      return false;
    }

    int sock = -1;
    for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
      sock = ::socket(p->ai_family, p->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC,
                      p->ai_protocol);
      if (sock < 0) continue;
      int one = 1;
      ::setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
      int c = ::connect(sock, p->ai_addr, p->ai_addrlen);
      if (c == 0) {
        break;
      }
      if (errno == EINPROGRESS) {
        struct pollfd pfd { sock, POLLOUT, 0 };
        if (::poll(&pfd, 1, timeoutMs) > 0 && (pfd.revents & POLLOUT)) {
          int soErr = 0;
          socklen_t sl = sizeof(soErr);
          if (::getsockopt(sock, SOL_SOCKET, SO_ERROR, &soErr, &sl) == 0 &&
              soErr == 0) {
            break;
          }
        }
      }
      ::close(sock);
      sock = -1;
    }
    ::freeaddrinfo(res);

    if (sock < 0) {
      lastErr_ = "Connection failed to " + host + ":" + portStr;
      return false;
    }
    fd_ = sock;
    return true;
  }

  bool startTls(const std::string& serverName, int timeoutMs = 6000) {
    if (fd_ < 0) {
      lastErr_ = "Socket not connected";
      return false;
    }
    ensureOpenSslInit();
    ctx_ = SSL_CTX_new(TLS_client_method());
    if (!ctx_) {
      lastErr_ = "SSL_CTX_new failed";
      return false;
    }
    SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER, nullptr);
    if (serverName.empty() || !SSL_CTX_set_default_verify_paths(ctx_)) {
      lastErr_ = "Missing TLS hostname or certificate store";
      return false;
    }
    SSL_CTX_set_min_proto_version(ctx_, TLS1_2_VERSION);

    ssl_ = SSL_new(ctx_);
    if (!ssl_) {
      lastErr_ = "SSL_new failed";
      return false;
    }
    if (!X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl_), serverName.c_str()) &&
        (!SSL_set1_host(ssl_, serverName.c_str()) ||
         !SSL_set_tlsext_host_name(ssl_, serverName.c_str()))) {
      lastErr_ = "Invalid TLS hostname";
      return false;
    }
    SSL_set_fd(ssl_, fd_);

    int64_t deadline = nowMs() + timeoutMs;
    while (nowMs() < deadline) {
      int r = SSL_connect(ssl_);
      if (r == 1) {
        return true;
      }
      int err = SSL_get_error(ssl_, r);
      if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
        struct pollfd pfd {
          fd_, static_cast<short>(err == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT), 0
        };
        int waitMs = static_cast<int>(std::max<int64_t>(10, deadline - nowMs()));
        if (::poll(&pfd, 1, std::min(waitMs, 250)) < 0 && errno != EINTR) {
          break;
        }
        continue;
      }
      break;
    }
    lastErr_ = "TLS handshake failed with " + serverName;
    return false;
  }

  bool sendAll(const void* data, size_t len, int timeoutMs = 5000) {
    if (fd_ < 0) return false;
    const auto* ptr = static_cast<const char*>(data);
    size_t sent = 0;
    int64_t deadline = nowMs() + timeoutMs;
    while (sent < len && nowMs() < deadline) {
      if (ssl_) {
        int w = SSL_write(ssl_, ptr + sent, static_cast<int>(len - sent));
        if (w > 0) {
          sent += static_cast<size_t>(w);
          continue;
        }
        int err = SSL_get_error(ssl_, w);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
          struct pollfd pfd {
            fd_, static_cast<short>(err == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT), 0
          };
          ::poll(&pfd, 1, 100);
          continue;
        }
        lastErr_ = "TLS write failed";
        return false;
      } else {
        ssize_t w = ::send(fd_, ptr + sent, len - sent, MSG_NOSIGNAL);
        if (w > 0) {
          sent += static_cast<size_t>(w);
          continue;
        }
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
          struct pollfd pfd { fd_, POLLOUT, 0 };
          ::poll(&pfd, 1, 100);
          continue;
        }
        lastErr_ = "Socket write failed";
        return false;
      }
    }
    return sent == len;
  }

  bool sendStr(const std::string& s, int timeoutMs = 5000) {
    return sendAll(s.data(), s.size(), timeoutMs);
  }

  // Pump non-blocking incoming bytes into rxBuf_. Returns <0 on EOF/error.
  int pumpRx(int waitMs = 0) {
    if (fd_ < 0) return -1;
    if (waitMs > 0 && (!ssl_ || SSL_pending(ssl_) == 0)) {
      struct pollfd pfd { fd_, POLLIN, 0 };
      int pr = ::poll(&pfd, 1, waitMs);
      if (pr == 0) return 0;
      if (pr < 0) return (errno == EINTR) ? 0 : -1;
    }
    int totalAdded = 0;
    char buf[4096];
    while (true) {
      if (ssl_) {
        int n = SSL_read(ssl_, buf, sizeof(buf));
        if (n > 0) {
          rxBuf_.append(buf, static_cast<size_t>(n));
          totalAdded += n;
          continue;
        }
        int err = SSL_get_error(ssl_, n);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
          break;
        }
        return totalAdded > 0 ? totalAdded : -1;
      } else {
        ssize_t n = ::recv(fd_, buf, sizeof(buf), 0);
        if (n > 0) {
          rxBuf_.append(buf, static_cast<size_t>(n));
          totalAdded += static_cast<int>(n);
          continue;
        }
        if (n == 0) {
          return totalAdded > 0 ? totalAdded : -1;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
          break;
        }
        return totalAdded > 0 ? totalAdded : -1;
      }
    }
    return totalAdded;
  }

  bool popLine(std::string& outLine) {
    size_t nl = rxBuf_.find('\n');
    if (nl == std::string::npos) {
      return false;
    }
    outLine = rxBuf_.substr(0, nl);
    if (!outLine.empty() && outLine.back() == '\r') {
      outLine.pop_back();
    }
    rxBuf_.erase(0, nl + 1);
    return true;
  }

  bool readLine(std::string& outLine, int timeoutMs = 5000) {
    if (popLine(outLine)) {
      return true;
    }
    int64_t deadline = nowMs() + timeoutMs;
    while (nowMs() < deadline) {
      int waitMs = static_cast<int>(std::min<int64_t>(150, deadline - nowMs()));
      int r = pumpRx(std::max(1, waitMs));
      if (popLine(outLine)) {
        return true;
      }
      if (r < 0) {
        if (!rxBuf_.empty()) {
          outLine = rxBuf_;
          if (!outLine.empty() && outLine.back() == '\r') outLine.pop_back();
          rxBuf_.clear();
          return true;
        }
        return false;
      }
    }
    return popLine(outLine);
  }

  bool readUntilClose(std::string& outData, size_t maxBytes = 2 * 1024 * 1024,
                      int timeoutMs = 8000) {
    int64_t deadline = nowMs() + timeoutMs;
    while (nowMs() < deadline && rxBuf_.size() < maxBytes) {
      int waitMs = static_cast<int>(std::min<int64_t>(200, deadline - nowMs()));
      int r = pumpRx(std::max(1, waitMs));
      if (r < 0) {
        break;
      }
    }
    outData = std::move(rxBuf_);
    rxBuf_.clear();
    return !outData.empty();
  }

  std::string& rxBuffer() { return rxBuf_; }

 private:
  int fd_ = -1;
  SSL_CTX* ctx_ = nullptr;
  SSL* ssl_ = nullptr;
  std::string rxBuf_;
  std::string lastErr_;
};

struct ParsedUrl {
  std::string scheme;
  std::string host;
  int port = 0;
  std::string path;
  char gopherType = '1';
  std::string gopherSelector;
};

inline ParsedUrl parseUrl(const std::string& rawUrl,
                          const std::string& defaultScheme = "gopher") {
  ParsedUrl u;
  std::string s = trimStr(rawUrl);
  size_t schemeEnd = s.find("://");
  std::string rest;
  if (schemeEnd != std::string::npos) {
    u.scheme = toLowerStr(s.substr(0, schemeEnd));
    rest = s.substr(schemeEnd + 3);
  } else {
    u.scheme = toLowerStr(defaultScheme);
    rest = s;
  }

  size_t slash = rest.find('/');
  std::string hostPort = (slash == std::string::npos) ? rest : rest.substr(0, slash);
  u.path = (slash == std::string::npos) ? "/" : rest.substr(slash);

  if (!hostPort.empty() && hostPort.front() == '[') {
    size_t rb = hostPort.find(']');
    if (rb != std::string::npos) {
      u.host = hostPort.substr(1, rb - 1);
      if (rb + 1 < hostPort.size() && hostPort[rb + 1] == ':') {
        u.port = std::atoi(hostPort.substr(rb + 2).c_str());
      }
    } else {
      u.host = hostPort;
    }
  } else {
    size_t colon = hostPort.rfind(':');
    if (colon != std::string::npos) {
      u.host = hostPort.substr(0, colon);
      u.port = std::atoi(hostPort.substr(colon + 1).c_str());
    } else {
      u.host = hostPort;
    }
  }

  if (u.port <= 0) {
    if (u.scheme == "gopher" || u.scheme == "gophers") u.port = 70;
    else if (u.scheme == "gemini") u.port = 1965;
    else if (u.scheme == "spartan") u.port = 300;
    else if (u.scheme == "nex") u.port = 1900;
    else if (u.scheme == "https") u.port = 443;
    else if (u.scheme == "http") u.port = 80;
    else u.port = 70;
  }

  if (u.scheme == "gopher" || u.scheme == "gophers") {
    if (u.path.size() >= 2 && u.path[0] == '/') {
      u.gopherType = u.path[1];
      u.gopherSelector = u.path.substr(2);
    } else {
      u.gopherType = '1';
      u.gopherSelector = "";
    }
  }
  return u;
}

// Minimal HTTP/1.1 + HTTPS GET client (handles Content-Length, chunked, redirects)
inline bool httpGet(const std::string& url, std::string& outBody,
                    std::string* outContentType = nullptr,
                    int timeoutMs = 7000,
                    const std::string& userAgent = "Bananarchy/1.0 (Linux armv7)") {
  std::string currentUrl = url;
  for (int redirects = 0; redirects < 4; ++redirects) {
    ParsedUrl u = parseUrl(currentUrl, "https");
    if (u.host.empty()) return false;
    NetStream net;
    if (!net.connectTcp(u.host, u.port, timeoutMs)) {
      return false;
    }
    if (u.scheme == "https" && !net.startTls(u.host, timeoutMs)) {
      return false;
    }
    std::ostringstream req;
    req << "GET " << (u.path.empty() ? "/" : u.path) << " HTTP/1.1\r\n"
        << "Host: " << u.host << "\r\n"
        << "User-Agent: " << userAgent << "\r\n"
        << "Accept: */*\r\n"
        << "Connection: close\r\n\r\n";
    if (!net.sendStr(req.str(), timeoutMs)) {
      return false;
    }
    std::string raw;
    if (!net.readUntilClose(raw, 4 * 1024 * 1024, timeoutMs)) {
      return false;
    }
    size_t hdrEnd = raw.find("\r\n\r\n");
    size_t sepLen = 4;
    if (hdrEnd == std::string::npos) {
      hdrEnd = raw.find("\n\n");
      sepLen = 2;
    }
    if (hdrEnd == std::string::npos) {
      return false;
    }
    std::string hdrs = raw.substr(0, hdrEnd);
    std::string body = raw.substr(hdrEnd + sepLen);

    int statusCode = 0;
    {
      std::istringstream hss(hdrs);
      std::string httpVer;
      hss >> httpVer >> statusCode;
    }

    bool chunked = false;
    std::string location;
    std::istringstream lss(hdrs);
    std::string line;
    while (std::getline(lss, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      size_t colon = line.find(':');
      if (colon == std::string::npos) continue;
      std::string k = toLowerStr(trimStr(line.substr(0, colon)));
      std::string v = trimStr(line.substr(colon + 1));
      if (k == "transfer-encoding" && toLowerStr(v).find("chunked") != std::string::npos) {
        chunked = true;
      } else if (k == "location") {
        location = v;
      } else if (k == "content-type" && outContentType) {
        *outContentType = v;
      }
    }

    if ((statusCode == 301 || statusCode == 302 || statusCode == 303 ||
         statusCode == 307 || statusCode == 308) && !location.empty()) {
      if (location.rfind("http://", 0) == 0 || location.rfind("https://", 0) == 0) {
        currentUrl = location;
      } else if (!location.empty() && location[0] == '/') {
        currentUrl = u.scheme + "://" + u.host + location;
      } else {
        currentUrl = u.scheme + "://" + u.host + "/" + location;
      }
      continue;
    }
    if (statusCode < 200 || statusCode >= 300) {
      return false;
    }

    if (chunked) {
      std::string unchunked;
      size_t pos = 0;
      while (pos < body.size()) {
        size_t crlf = body.find("\r\n", pos);
        if (crlf == std::string::npos) break;
        std::string hexLen = trimStr(body.substr(pos, crlf - pos));
        size_t semi = hexLen.find(';');
        if (semi != std::string::npos) hexLen = hexLen.substr(0, semi);
        unsigned long chunkLen = std::strtoul(hexLen.c_str(), nullptr, 16);
        pos = crlf + 2;
        if (chunkLen == 0) break;
        if (pos + chunkLen > body.size()) {
          unchunked.append(body.substr(pos));
          break;
        }
        unchunked.append(body.substr(pos, chunkLen));
        pos += chunkLen + 2;
      }
      outBody = std::move(unchunked);
    } else {
      outBody = std::move(body);
    }
    return true;
  }
  return false;
}

}  // namespace bananarchy

#endif  // DWM_PLUGINS_NET_TLS_H
