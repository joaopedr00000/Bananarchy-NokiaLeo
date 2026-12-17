// SPDX-License-Identifier: GPL-2.0-only
// Shared QR code decoder (runtime-loaded libzbar.so.0), payload classifier,
// and safe X11 clipboard helper for Bananarchy plugins (qr / bauth).

#ifndef BANANARCHY_QR_DECODE_H
#define BANANARCHY_QR_DECODE_H

#include <dlfcn.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace bananarchy {

/** Classified payload categories for decoded QR codes. */
enum class QrPayloadKind {
  WebUrl = 0,
  SmallWebUrl = 1,
  OtpAuthUri = 2,
  RawText = 3,
  BinaryData = 4,
};

/** Classified QR result ready for safe UI rendering and dispatch. */
struct QrClassification {
  QrPayloadKind kind = QrPayloadKind::RawText;
  std::string rawData;
  std::string actionUrl;
  std::string displayText;
  bool isValidUtf8 = true;
};

namespace qr_detail {

inline bool startsWithCaseInsensitive(const std::string& s,
                                      const char* prefix) {
  if (!prefix) return false;
  size_t plen = std::strlen(prefix);
  if (s.size() < plen) return false;
  for (size_t i = 0; i < plen; ++i) {
    unsigned char a = static_cast<unsigned char>(s[i]);
    unsigned char b = static_cast<unsigned char>(prefix[i]);
    if (std::tolower(a) != std::tolower(b)) return false;
  }
  return true;
}

inline std::string trimAsciiWhitespace(const std::string& s) {
  size_t b = 0;
  while (b < s.size() &&
         (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) {
    ++b;
  }
  size_t e = s.size();
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' ||
                   s[e - 1] == '\n')) {
    --e;
  }
  return s.substr(b, e - b);
}

inline bool hasWhitespaceOrControl(const std::string& s) {
  for (unsigned char c : s) {
    if (c <= 0x20 || c == 0x7f) return true;
  }
  return false;
}

inline bool hasNonEmptyAuthorityOrTarget(const std::string& url,
                                         size_t schemeLen) {
  if (url.size() <= schemeLen) return false;
  std::string rest = url.substr(schemeLen);
  if (rest.empty() || rest[0] == '/') return false;
  size_t slash = rest.find('/');
  std::string host = (slash == std::string::npos) ? rest : rest.substr(0, slash);
  return !host.empty() && host.find("..") == std::string::npos;
}

inline bool looksLikeWwwDomain(const std::string& s) {
  if (!startsWithCaseInsensitive(s, "www.") || hasWhitespaceOrControl(s)) {
    return false;
  }
  size_t slash = s.find('/');
  std::string host = (slash == std::string::npos) ? s : s.substr(0, slash);
  size_t dot1 = host.find('.');
  size_t dot2 = (dot1 == std::string::npos) ? std::string::npos
                                            : host.find('.', dot1 + 1);
  if (dot2 == std::string::npos || dot2 + 2 >= host.size()) return false;
  for (unsigned char c : host) {
    if (!(std::isalnum(c) || c == '.' || c == '-' || c == ':')) return false;
  }
  return true;
}

inline bool isStrictValidUtf8Text(const std::string& s) {
  size_t i = 0;
  while (i < s.size()) {
    unsigned char b0 = static_cast<unsigned char>(s[i]);
    if (b0 == 0x00) return false;
    if (b0 < 0x80) {
      if (b0 < 0x20 && b0 != '\t' && b0 != '\n' && b0 != '\r') return false;
      if (b0 == 0x7f) return false;
      ++i;
      continue;
    }
    int need = 0;
    uint32_t cp = 0;
    uint32_t minCp = 0;
    if ((b0 & 0xe0) == 0xc0) {
      need = 1;
      cp = b0 & 0x1f;
      minCp = 0x80;
    } else if ((b0 & 0xf0) == 0xe0) {
      need = 2;
      cp = b0 & 0x0f;
      minCp = 0x800;
    } else if ((b0 & 0xf8) == 0xf0) {
      need = 3;
      cp = b0 & 0x07;
      minCp = 0x10000;
    } else {
      return false;
    }
    if (i + static_cast<size_t>(need) >= s.size()) return false;
    for (int j = 1; j <= need; ++j) {
      unsigned char bj = static_cast<unsigned char>(s[i + j]);
      if ((bj & 0xc0) != 0x80) return false;
      cp = (cp << 6) | (bj & 0x3f);
    }
    if (cp < minCp || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
      return false;
    }
    i += static_cast<size_t>(need + 1);
  }
  return true;
}

inline std::string formatBinaryHexDump(const std::string& raw) {
  std::string out =
      "Binary payload (" + std::to_string(raw.size()) + " bytes):\n";
  char buf[32];
  for (size_t off = 0; off < raw.size(); off += 16) {
    std::snprintf(buf, sizeof(buf), "%04zx: ", off);
    out += buf;
    std::string ascii;
    size_t lineEnd = std::min(raw.size(), off + 16);
    for (size_t i = off; i < off + 16; ++i) {
      if (i < lineEnd) {
        unsigned char c = static_cast<unsigned char>(raw[i]);
        std::snprintf(buf, sizeof(buf), "%02x ", c);
        out += buf;
        ascii.push_back((c >= 0x20 && c < 0x7f) ? static_cast<char>(c) : '.');
      } else {
        out += "   ";
      }
      if (i == off + 7) out += ' ';
    }
    out += " |";
    out += ascii;
    out += "|\n";
  }
  return out;
}

inline void invertGrayBuffer(const uint8_t* src, int w, int h,
                             std::vector<uint8_t>* dst) {
  size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
  dst->resize(n);
  for (size_t i = 0; i < n; ++i) {
    (*dst)[i] = static_cast<uint8_t>(255u - src[i]);
  }
}

inline void stretchAndSharpenCrop(const uint8_t* src, int srcW, int srcH,
                                  int cropX, int cropY, int cropW, int cropH,
                                  std::vector<uint8_t>* outGray) {
  cropX = std::clamp(cropX, 0, std::max(0, srcW - 1));
  cropY = std::clamp(cropY, 0, std::max(0, srcH - 1));
  cropW = std::clamp(cropW, 1, srcW - cropX);
  cropH = std::clamp(cropH, 1, srcH - cropY);
  size_t n = static_cast<size_t>(cropW) * static_cast<size_t>(cropH);
  std::vector<uint8_t> stretched(n);
  uint32_t hist[256] = {};
  for (int y = 0; y < cropH; ++y) {
    const uint8_t* srow = src + static_cast<size_t>(cropY + y) * srcW + cropX;
    for (int x = 0; x < cropW; ++x) {
      ++hist[srow[x]];
    }
  }
  uint32_t loTarget = static_cast<uint32_t>(n / 50);
  uint32_t hiTarget = static_cast<uint32_t>(n - (n / 50));
  uint32_t acc = 0;
  int lo = 0;
  int hi = 255;
  bool loSet = false;
  for (int v = 0; v < 256; ++v) {
    acc += hist[v];
    if (!loSet && acc >= loTarget) {
      lo = v;
      loSet = true;
    }
    if (acc >= hiTarget) {
      hi = v;
      break;
    }
  }
  int span = std::max(16, hi - lo);
  for (int y = 0; y < cropH; ++y) {
    const uint8_t* srow = src + static_cast<size_t>(cropY + y) * srcW + cropX;
    uint8_t* drow = stretched.data() + static_cast<size_t>(y) * cropW;
    for (int x = 0; x < cropW; ++x) {
      int scaled = ((static_cast<int>(srow[x]) - lo) * 255) / span;
      drow[x] = static_cast<uint8_t>(std::clamp(scaled, 0, 255));
    }
  }

  outGray->resize(n);
  for (int y = 0; y < cropH; ++y) {
    int ym = std::max(0, y - 1);
    int yp = std::min(cropH - 1, y + 1);
    for (int x = 0; x < cropW; ++x) {
      int xm = std::max(0, x - 1);
      int xp = std::min(cropW - 1, x + 1);
      int center = stretched[static_cast<size_t>(y) * cropW + x];
      int neighbors =
          stretched[static_cast<size_t>(ym) * cropW + x] +
          stretched[static_cast<size_t>(yp) * cropW + x] +
          stretched[static_cast<size_t>(y) * cropW + xm] +
          stretched[static_cast<size_t>(y) * cropW + xp];
      int sharp = 5 * center - neighbors;
      (*outGray)[static_cast<size_t>(y) * cropW + x] =
          static_cast<uint8_t>(std::clamp(sharp, 0, 255));
    }
  }
}

inline void addWhiteBorderAndMaybeUpscale2x(const uint8_t* src, int w, int h,
                                            bool upscale2x,
                                            std::vector<uint8_t>* outGray,
                                            int* outW, int* outH) {
  int scale = upscale2x ? 2 : 1;
  int pad = 16;
  int dw = w * scale + 2 * pad;
  int dh = h * scale + 2 * pad;
  outGray->assign(static_cast<size_t>(dw) * static_cast<size_t>(dh), 255);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      uint8_t v = src[static_cast<size_t>(y) * w + x];
      for (int dy = 0; dy < scale; ++dy) {
        uint8_t* drow =
            outGray->data() + static_cast<size_t>(pad + y * scale + dy) * dw;
        for (int dx = 0; dx < scale; ++dx) {
          drow[pad + x * scale + dx] = v;
        }
      }
    }
  }
  *outW = dw;
  *outH = dh;
}

}  // namespace qr_detail

/** Classify decoded QR payload into URL/OTP/text/binary without shell calls. */
inline QrClassification classifyQrPayload(const std::string& raw) {
  QrClassification res;
  res.rawData = raw;
  if (!qr_detail::isStrictValidUtf8Text(raw)) {
    res.kind = QrPayloadKind::BinaryData;
    res.isValidUtf8 = false;
    res.displayText = qr_detail::formatBinaryHexDump(raw);
    return res;
  }

  res.isValidUtf8 = true;
  std::string trimmed = qr_detail::trimAsciiWhitespace(raw);
  if (!trimmed.empty() && !qr_detail::hasWhitespaceOrControl(trimmed)) {
    if ((qr_detail::startsWithCaseInsensitive(trimmed, "https://") &&
         qr_detail::hasNonEmptyAuthorityOrTarget(trimmed, 8)) ||
        (qr_detail::startsWithCaseInsensitive(trimmed, "http://") &&
         qr_detail::hasNonEmptyAuthorityOrTarget(trimmed, 7))) {
      res.kind = QrPayloadKind::WebUrl;
      res.actionUrl = trimmed;
      res.displayText = trimmed;
      return res;
    }
    if (qr_detail::looksLikeWwwDomain(trimmed)) {
      res.kind = QrPayloadKind::WebUrl;
      res.actionUrl = "https://" + trimmed;
      res.displayText = trimmed;
      return res;
    }
    const char* smallSchemes[] = {"gemini://", "gopher://", "gophers://",
                                  "spartan://", "nex://"};
    for (const char* sch : smallSchemes) {
      if (qr_detail::startsWithCaseInsensitive(trimmed, sch) &&
          qr_detail::hasNonEmptyAuthorityOrTarget(trimmed, std::strlen(sch))) {
        res.kind = QrPayloadKind::SmallWebUrl;
        res.actionUrl = trimmed;
        res.displayText = trimmed;
        return res;
      }
    }
    if (qr_detail::startsWithCaseInsensitive(trimmed, "otpauth://totp/") ||
        qr_detail::startsWithCaseInsensitive(trimmed, "otpauth://hotp/")) {
      res.kind = QrPayloadKind::OtpAuthUri;
      res.actionUrl = trimmed;
      res.displayText = trimmed;
      return res;
    }
  }

  res.kind = QrPayloadKind::RawText;
  res.displayText = raw;
  return res;
}

/** Rotate canonical 800x600 V4L2 RGB24 90 deg CW into 600x800 Y800 grayscale. */
inline void rotate800x600RgbTo600x800Gray(const uint8_t* rgb800x600,
                                          std::vector<uint8_t>* outGray600x800) {
  if (!rgb800x600 || !outGray600x800) return;
  outGray600x800->resize(600u * 800u);
  for (int rotY = 0; rotY < 800; ++rotY) {
    int sx = rotY;
    uint8_t* dstRow = outGray600x800->data() + static_cast<size_t>(rotY) * 600;
    for (int rotX = 0; rotX < 600; ++rotX) {
      int sy = 599 - rotX;
      const uint8_t* px =
          rgb800x600 + (static_cast<size_t>(sy) * 800 + sx) * 3;
      dstRow[rotX] = static_cast<uint8_t>(
          (77u * px[0] + 150u * px[1] + 29u * px[2]) >> 8);
    }
  }
}

/** Convert linear RGB24 image buffer to Y800 grayscale. */
inline void rgb24ToGray8(const uint8_t* rgb, int w, int h,
                         std::vector<uint8_t>* outGray) {
  if (!rgb || !outGray || w <= 0 || h <= 0) return;
  size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
  outGray->resize(n);
  for (size_t i = 0; i < n; ++i) {
    const uint8_t* px = rgb + i * 3;
    (*outGray)[i] = static_cast<uint8_t>(
        (77u * px[0] + 150u * px[1] + 29u * px[2]) >> 8);
  }
}

/** Copy text into both X11 PRIMARY and CLIPBOARD selections via xclip. */
inline bool copyTextToX11Clipboard(const std::string& text) {
  const char* selections[2] = {"primary", "clipboard"};
  bool anyOk = false;
  for (const char* sel : selections) {
    int pipeFd[2] = {-1, -1};
    if (::pipe2(pipeFd, O_CLOEXEC) != 0) {
      if (::pipe(pipeFd) != 0) continue;
    }
    pid_t pid = ::fork();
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
      ::execlp("xclip", "xclip", "-i", "-selection", sel,
               static_cast<char*>(nullptr));
      ::execl("/usr/bin/xclip", "xclip", "-i", "-selection", sel,
              static_cast<char*>(nullptr));
      ::_exit(127);
    }
    ::close(pipeFd[0]);
    if (pid > 0) {
      size_t off = 0;
      while (off < text.size()) {
        ssize_t w = ::write(pipeFd[1], text.data() + off, text.size() - off);
        if (w <= 0) break;
        off += static_cast<size_t>(w);
      }
      ::close(pipeFd[1]);
      int st = 0;
      (void)::waitpid(pid, &st, 0);
      if (WIFEXITED(st) && WEXITSTATUS(st) == 0 && off == text.size()) {
        anyOk = true;
      }
    } else {
      ::close(pipeFd[1]);
    }
  }
  return anyOk;
}

/** Runtime libzbar.so.0 QR scanner with multi-pass contrast/inverse recovery. */
class QrScanner {
 public:
  QrScanner() = default;
  ~QrScanner() { shutdown(); }

  QrScanner(const QrScanner&) = delete;
  QrScanner& operator=(const QrScanner&) = delete;

  bool init(std::string* errOut = nullptr) {
    if (scanner_) return true;

    const char* envLib = std::getenv("BANANARCHY_LIBZBAR_PATH");
    if (envLib && envLib[0]) {
      lib_ = ::dlopen(envLib, RTLD_LAZY | RTLD_LOCAL);
    }
    if (!lib_) {
      lib_ = ::dlopen("libzbar.so.0", RTLD_LAZY | RTLD_LOCAL);
    }
    if (!lib_) {
      lib_ = ::dlopen("/usr/lib/libzbar.so.0", RTLD_LAZY | RTLD_LOCAL);
    }
    if (!lib_) {
      lib_ = ::dlopen("libzbar.so", RTLD_LAZY | RTLD_LOCAL);
    }
    if (!lib_) {
      if (errOut) *errOut = "libzbar.so.0 not available";
      return false;
    }

    if (!loadSym(fnScannerCreate_, "zbar_image_scanner_create") ||
        !loadSym(fnScannerDestroy_, "zbar_image_scanner_destroy") ||
        !loadSym(fnScannerSetConfig_, "zbar_image_scanner_set_config") ||
        !loadSym(fnImageCreate_, "zbar_image_create") ||
        !loadSym(fnImageDestroy_, "zbar_image_destroy") ||
        !loadSym(fnImageSetFormat_, "zbar_image_set_format") ||
        !loadSym(fnImageSetSize_, "zbar_image_set_size") ||
        !loadSym(fnImageSetData_, "zbar_image_set_data") ||
        !loadSym(fnScanImage_, "zbar_scan_image") ||
        !loadSym(fnFirstSymbol_, "zbar_image_first_symbol") ||
        !loadSym(fnSymbolNext_, "zbar_symbol_next") ||
        !loadSym(fnSymbolType_, "zbar_symbol_get_type") ||
        !loadSym(fnSymbolData_, "zbar_symbol_get_data") ||
        !loadSym(fnSymbolDataLen_, "zbar_symbol_get_data_length")) {
      shutdown();
      if (errOut) *errOut = "missing libzbar symbol";
      return false;
    }

    scanner_ = fnScannerCreate_();
    if (!scanner_) {
      shutdown();
      if (errOut) *errOut = "zbar_image_scanner_create failed";
      return false;
    }
    // Disable all symbologies, enable only ZBAR_QRCODE (64) at full density.
    fnScannerSetConfig_(scanner_, 0, 0, 0);
    fnScannerSetConfig_(scanner_, 64, 0, 1);
    fnScannerSetConfig_(scanner_, 0, 0x100, 1);
    fnScannerSetConfig_(scanner_, 0, 0x101, 1);
    return true;
  }

  void shutdown() {
    if (scanner_ && fnScannerDestroy_) {
      fnScannerDestroy_(scanner_);
    }
    scanner_ = nullptr;
    if (lib_) {
      ::dlclose(lib_);
      lib_ = nullptr;
    }
  }

  bool scanSingleGrayPass(const uint8_t* gray, int w, int h,
                          std::string* outPayload) {
    if (!gray || w <= 0 || h <= 0 || !outPayload) return false;
    if (!init()) return false;
    void* img = fnImageCreate_();
    if (!img) return false;

    constexpr unsigned long kFourccY800 =
        static_cast<unsigned long>('Y') |
        (static_cast<unsigned long>('8') << 8) |
        (static_cast<unsigned long>('0') << 16) |
        (static_cast<unsigned long>('0') << 24);
    fnImageSetFormat_(img, kFourccY800);
    fnImageSetSize_(img, static_cast<unsigned int>(w),
                    static_cast<unsigned int>(h));
    fnImageSetData_(img, gray, static_cast<unsigned long>(w) * h, nullptr);

    bool found = false;
    int rc = fnScanImage_(scanner_, img);
    if (rc > 0) {
      for (const void* sym = fnFirstSymbol_(img); sym != nullptr;
           sym = fnSymbolNext_(sym)) {
        if (fnSymbolType_(sym) == 64) {
          const char* data = fnSymbolData_(sym);
          unsigned int dlen = fnSymbolDataLen_(sym);
          if (data && dlen > 0) {
            outPayload->assign(data, dlen);
            found = true;
            break;
          }
        }
      }
    }
    fnImageDestroy_(img);
    return found;
  }

  bool decodeGray8(const uint8_t* gray, int w, int h, std::string* outPayload,
                   bool thorough = false) {
    if (!gray || w <= 8 || h <= 8 || !outPayload) return false;
    if (!init()) return false;

    // Pass 1: raw grayscale image.
    if (scanSingleGrayPass(gray, w, h, outPayload)) return true;

    // Pass 2: inverted grayscale (dark-mode QR codes).
    qr_detail::invertGrayBuffer(gray, w, h, &workInv_);
    if (scanSingleGrayPass(workInv_.data(), w, h, outPayload)) return true;

    // Pass 3: centered reticle crop (or full small image) with contrast stretch
    // and mild unsharp mask, plus its inverse.
    int cx = 0;
    int cy = 0;
    int cw = w;
    int ch = h;
    if (w >= 360 && h >= 360) {
      int side = (std::min(w, h) * 2) / 3;
      cw = side;
      ch = side;
      cx = (w - cw) / 2;
      cy = (h - ch) / 2;
    }
    qr_detail::stretchAndSharpenCrop(gray, w, h, cx, cy, cw, ch, &workSharp_);
    if (scanSingleGrayPass(workSharp_.data(), cw, ch, outPayload)) return true;
    qr_detail::invertGrayBuffer(workSharp_.data(), cw, ch, &workSharpInv_);
    if (scanSingleGrayPass(workSharpInv_.data(), cw, ch, outPayload)) {
      return true;
    }

    // Pass 4: padded quiet-zone border (and 2x upscale for small screenshots).
    if (thorough || w < 320 || h < 320) {
      bool up2 = (w < 320 || h < 320);
      int pw = 0;
      int ph = 0;
      qr_detail::addWhiteBorderAndMaybeUpscale2x(workSharp_.data(), cw, ch, up2,
                                                &workPad_, &pw, &ph);
      if (scanSingleGrayPass(workPad_.data(), pw, ph, outPayload)) return true;

      qr_detail::addWhiteBorderAndMaybeUpscale2x(workSharpInv_.data(), cw, ch,
                                                up2, &workPad_, &pw, &ph);
      if (scanSingleGrayPass(workPad_.data(), pw, ph, outPayload)) return true;
    }
    return false;
  }

  bool decodeCamera800x600Rgb(const uint8_t* rgb800x600, int zoomPct,
                              std::string* outPayload) {
    if (!rgb800x600 || !outPayload) return false;
    rotate800x600RgbTo600x800Gray(rgb800x600, &camGray600x800_);
    int z = std::clamp(zoomPct, 100, 400);
    if (z > 100) {
      int cropW = std::clamp((600 * 100) / z, 150, 600);
      int cropH = std::clamp((800 * 100) / z, 200, 800);
      int sx = (600 - cropW) / 2;
      int sy = (800 - cropH) / 2;
      camCrop_.resize(static_cast<size_t>(cropW) * static_cast<size_t>(cropH));
      for (int y = 0; y < cropH; ++y) {
        std::memcpy(
            camCrop_.data() + static_cast<size_t>(y) * cropW,
            camGray600x800_.data() + static_cast<size_t>(sy + y) * 600 + sx,
            static_cast<size_t>(cropW));
      }
      return decodeGray8(camCrop_.data(), cropW, cropH, outPayload, false);
    }
    return decodeGray8(camGray600x800_.data(), 600, 800, outPayload, false);
  }

 private:
  template <typename Fn>
  bool loadSym(Fn& out, const char* name) {
    void* sym = ::dlsym(lib_, name);
    if (!sym) return false;
    std::memcpy(&out, &sym, sizeof(sym));
    return true;
  }

  void* lib_ = nullptr;
  void* scanner_ = nullptr;

  void* (*fnScannerCreate_)(void) = nullptr;
  void (*fnScannerDestroy_)(void*) = nullptr;
  int (*fnScannerSetConfig_)(void*, int, int, int) = nullptr;
  void* (*fnImageCreate_)(void) = nullptr;
  void (*fnImageDestroy_)(void*) = nullptr;
  void (*fnImageSetFormat_)(void*, unsigned long) = nullptr;
  void (*fnImageSetSize_)(void*, unsigned int, unsigned int) = nullptr;
  void (*fnImageSetData_)(void*, const void*, unsigned long,
                          void (*)(void*)) = nullptr;
  int (*fnScanImage_)(void*, void*) = nullptr;
  const void* (*fnFirstSymbol_)(const void*) = nullptr;
  const void* (*fnSymbolNext_)(const void*) = nullptr;
  int (*fnSymbolType_)(const void*) = nullptr;
  const char* (*fnSymbolData_)(const void*) = nullptr;
  unsigned int (*fnSymbolDataLen_)(const void*) = nullptr;

  std::vector<uint8_t> camGray600x800_;
  std::vector<uint8_t> camCrop_;
  std::vector<uint8_t> workInv_;
  std::vector<uint8_t> workSharp_;
  std::vector<uint8_t> workSharpInv_;
  std::vector<uint8_t> workPad_;
};

}  // namespace bananarchy

#endif  // BANANARCHY_QR_DECODE_H
