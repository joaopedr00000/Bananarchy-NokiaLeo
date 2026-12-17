// SPDX-License-Identifier: GPL-2.0-only
// Native 240x320 QR code scanner DWM plugin (qr.so / xqr / qr).
// Scans live /dev/video0 frames or saved image files via libzbar.so.0,
// classifies URLs for Webarchy / Kopher (zero-shell launch), hands off
// otpauth:// keys to BAuth, and displays/copies raw text or binary dumps.

#include "bauth_totp.h"
#include "phone_data.h"
#include "qr_decode.h"
#include "../neoui/neoui.h"
#include "../sxmo-dwm/dwm_plugin.h"
#include "plugin_i18n.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <clocale>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace bananarchy;

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) { gRunning = 0; }

constexpr int kCamW = 800;
constexpr int kCamH = 600;
constexpr size_t kCamFrameBytes = kCamW * kCamH * 3;
constexpr int kVfW = 240;
constexpr int kVfH = 180;

constexpr const char* kIconScan = "\xf3\xb0\x9a\xab";   // U+F06AB
constexpr const char* kIconGlobe = "\xef\x82\xac";      // U+F0AC
constexpr const char* kIcon2fa = "\xf3\xb0\xa6\xaf";    // U+F09AF
constexpr const char* kIconFile = "\xef\x85\x9c";       // U+F15C
constexpr const char* kIconFolder = "\xef\x81\xbc";     // U+F07C
constexpr const char* kIconCopy = "\xef\x83\x85";       // U+F0C5

enum class ViewMode {
  CameraScan = 0,
  Result = 1,
  FilePicker = 2,
};

struct PickerItem {
  std::string name;
  std::string fullPath;
  bool isDir = false;
  bool isParent = false;
  off_t size = 0;
};

const char* getTorchBrightnessPath() {
  if (::access("/sys/class/leds/camera:flash/brightness", R_OK) == 0) {
    return "/sys/class/leds/camera:flash/brightness";
  }
  if (::access("/sys/class/leds/white:torch/brightness", R_OK) == 0) {
    return "/sys/class/leds/white:torch/brightness";
  }
  if (::access("/sys/class/leds/white:flash/brightness", R_OK) == 0) {
    return "/sys/class/leds/white:flash/brightness";
  }
  return nullptr;
}

bool getTorchState() {
  const char* p = getTorchBrightnessPath();
  return p ? (readIntFile(p, 0) > 0) : false;
}

void setTorchState(bool on) {
  const char* p = getTorchBrightnessPath();
  if (p) writeIntFile(p, on ? 1 : 0);
}

bool isSupportedImageName(const std::string& name) {
  std::string low = toLowerStr(name);
  const char* exts[] = {".png", ".jpg", ".jpeg", ".bmp", ".webp", ".gif",
                        ".ppm"};
  for (const char* ext : exts) {
    size_t el = std::strlen(ext);
    if (low.size() > el && low.compare(low.size() - el, el, ext) == 0) {
      return true;
    }
  }
  return false;
}

std::vector<PickerItem> listImageDirectory(const std::string& dirPath) {
  std::vector<PickerItem> dirs;
  std::vector<PickerItem> files;
  std::string cleanDir = dirPath.empty() ? "/" : dirPath;
  if (cleanDir.size() > 1 && cleanDir.back() == '/') cleanDir.pop_back();

  if (cleanDir != "/") {
    size_t sl = cleanDir.rfind('/');
    std::string parent =
        (sl == std::string::npos || sl == 0) ? "/" : cleanDir.substr(0, sl);
    dirs.push_back({"..", parent, true, true, 0});
  }

  DIR* d = ::opendir(cleanDir.c_str());
  if (!d) return dirs;
  struct dirent* ent;
  while ((ent = ::readdir(d)) != nullptr) {
    std::string name = ent->d_name;
    if (name.empty() || name[0] == '.') continue;
    std::string full =
        (cleanDir == "/") ? ("/" + name) : (cleanDir + "/" + name);
    struct stat st {};
    if (::stat(full.c_str(), &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      dirs.push_back({name, full, true, false, 0});
    } else if (S_ISREG(st.st_mode) && isSupportedImageName(name)) {
      files.push_back({name, full, false, false, st.st_size});
    }
  }
  ::closedir(d);

  auto byName = [](const PickerItem& a, const PickerItem& b) {
    if (a.isParent != b.isParent) return a.isParent;
    return toLowerStr(a.name) < toLowerStr(b.name);
  };
  std::sort(dirs.begin(), dirs.end(), byName);
  std::sort(files.begin(), files.end(), byName);
  dirs.insert(dirs.end(), files.begin(), files.end());
  return dirs;
}

bool appendQrLogToFile(const std::string& text) {
  std::string path = getHomeDir() + "/qr_scans.txt";
  int fd = ::open(path.c_str(),
                  O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) return false;
  (void)::fchmod(fd, 0600);
  time_t nowSec = std::time(nullptr);
  struct tm tmNow {};
  localtime_r(&nowSec, &tmNow);
  char ts[40];
  std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmNow);
  std::string entry = std::string("[") + ts + "]\n" + text + "\n---\n";
  size_t off = 0;
  while (off < entry.size()) {
    ssize_t w = ::write(fd, entry.data() + off, entry.size() - off);
    if (w <= 0) break;
    off += static_cast<size_t>(w);
  }
  ::close(fd);
  return off == entry.size();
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

int qr_run_main(int argc, char** argv) {
  bool isPreload = false;
  std::string startupArg;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i] ? argv[i] : "";
    if (a == "--preload") {
      isPreload = true;
    } else if (!a.empty() && startupArg.empty()) {
      startupArg = a;
    }
  }
  // 0 MB idle RAM: do not spawn or stay resident on --preload.
  if (isPreload) {
    return 0;
  }

  std::setlocale(LC_ALL, "");
  std::setlocale(LC_NUMERIC, "C");
  std::signal(SIGTERM, handleSignal);
  std::signal(SIGINT, handleSignal);

  int lockFd = acquirePluginDaemonLock("qr");
  if (lockFd < 0) {
    if (startupArg == "close") {
      sendPluginCommand("qr", "CLOSE");
    } else if (!startupArg.empty()) {
      sendPluginCommand("qr", "OPEN " + startupArg);
    } else {
      sendPluginCommand("qr", "OPEN");
    }
    return 0;
  }

  const std::string daemonPidPath = getPluginDaemonPidPath("qr");
  const std::string activePidPath = getRuntimeFile("xqr.pid");
  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));

  int fifoFd = setupPluginDaemonFifo("qr");
  std::string fifoCarry;

  int vfPipe[2] = {-1, -1};
  if (::pipe2(vfPipe, O_NONBLOCK | O_CLOEXEC) != 0) {
    ::pipe(vfPipe);
    if (vfPipe[0] >= 0) ::fcntl(vfPipe[0], F_SETFL, O_NONBLOCK);
    if (vfPipe[1] >= 0) ::fcntl(vfPipe[1], F_SETFL, O_NONBLOCK);
  }

  std::unique_ptr<NeoWindow> neo = std::make_unique<NeoWindow>();
  if (!neo->create("xqr", "XQr", _("QR Scanner"))) {
    if (fifoFd >= 0) ::close(fifoFd);
    if (vfPipe[0] >= 0) ::close(vfPipe[0]);
    if (vfPipe[1] >= 0) ::close(vfPipe[1]);
    ::unlink(getPluginFifoPath("qr").c_str());
    ::unlink(daemonPidPath.c_str());
    ::flock(lockFd, LOCK_UN);
    ::close(lockFd);
    return 1;
  }
  neo->bindAsActiveContext();
  initPluginI18n(&neo->theme);
  neoui_set_chord_xdrawer(1);

  std::vector<uint32_t> vfFront(kVfW * kVfH, 0x101010);
  std::vector<uint32_t> vfBack(kVfW * kVfH, 0x101010);
  XImage* xImgVf = XCreateImage(
      neo->dpy, neo->visual, DefaultDepth(neo->dpy, neo->screen), ZPixmap, 0,
      reinterpret_cast<char*>(vfFront.data()), kVfW, kVfH, 32, kVfW * 4);

  QrScanner qrScanner;
  std::mutex frameMutex;
  std::atomic<bool> vfThreadRunning{false};
  std::atomic<bool> vfShouldStop{false};
  std::atomic<int> zoomFactor{1};
  std::thread vfThread;

  bool cameraReady = false;
  std::string cameraStatus = N_("Starting /dev/video0...");
  std::string decodedFromThread;
  bool decodeFailedImage = false;
  std::string failedImagePath;

  ViewMode mode = ViewMode::CameraScan;
  bool forBAuth = false;
  bool visible = false;
  bool torchOn = false;
  bool torchRestoredOnClose = false;

  QrClassification resultCls;
  BAuthEntry parsedOtp;
  bool hasParsedOtp = false;
  bool showRawOtpUri = false;
  int resultScroll = 0;
  int lastResultLines = 0;

  bool menuOpen = false;
  int menuSel = 0;

  std::string pickerDir = getHomeDir() + "/Pictures";
  if (::access(pickerDir.c_str(), R_OK | X_OK) != 0) {
    pickerDir = getHomeDir();
  }
  std::vector<PickerItem> pickerItems;
  int pickerSel = 0;
  int pickerScroll = 0;

  auto restoreTorchIfOwned = [&]() {
    if (torchOn && torchRestoredOnClose) {
      setTorchState(false);
      torchOn = false;
      torchRestoredOnClose = false;
    }
  };

  auto stopCameraThread = [&]() {
    vfShouldStop = true;
    if (vfThread.joinable()) {
      vfThread.join();
    }
    vfThreadRunning = false;
  };

  auto startCameraThread = [&]() {
    stopCameraThread();
    // Wait briefly if xcamera is still releasing /dev/video0 during async close.
    for (int i = 0; i < 25 && isPidFileAlive(getRuntimeFile("xcamera.pid"));
         ++i) {
      ::usleep(20000);
    }
    vfShouldStop = false;
    vfThreadRunning = true;
    std::fill(vfFront.begin(), vfFront.end(), 0x101010);
    {
      std::lock_guard<std::mutex> lk(frameMutex);
      cameraReady = false;
      cameraStatus = N_("Starting /dev/video0...");
      decodedFromThread.clear();
    }

    int writePipe = vfPipe[1];
    vfThread = std::thread([&, writePipe]() {
      int fd = ::open("/dev/video0", O_RDWR | O_CLOEXEC);
      if (fd < 0) {
        std::lock_guard<std::mutex> lk(frameMutex);
        cameraReady = false;
        cameraStatus = N_("/dev/video0 unavailable");
        if (writePipe >= 0) {
          char c = 'E';
          (void)::write(writePipe, &c, 1);
        }
        vfThreadRunning = false;
        return;
      }

      struct v4l2_format fmt {};
      fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
      fmt.fmt.pix.width = kCamW;
      fmt.fmt.pix.height = kCamH;
      fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_RGB24;
      fmt.fmt.pix.field = V4L2_FIELD_NONE;
      (void)::ioctl(fd, VIDIOC_S_FMT, &fmt);

      bool useMmap = false;
      void* mmapPtr = MAP_FAILED;
      size_t mmapLen = 0;
      struct v4l2_requestbuffers req {};
      req.count = 1;
      req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
      req.memory = V4L2_MEMORY_MMAP;
      if (::ioctl(fd, VIDIOC_REQBUFS, &req) == 0 && req.count >= 1) {
        struct v4l2_buffer buf {};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = 0;
        if (::ioctl(fd, VIDIOC_QUERYBUF, &buf) == 0) {
          mmapLen = buf.length;
          mmapPtr = ::mmap(nullptr, mmapLen, PROT_READ | PROT_WRITE, MAP_SHARED,
                           fd, buf.m.offset);
          if (mmapPtr != MAP_FAILED) {
            enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            if (::ioctl(fd, VIDIOC_STREAMON, &type) == 0) {
              useMmap = true;
            }
          }
        }
      }

      std::vector<uint8_t> localRgb;
      if (!useMmap) localRgb.resize(kCamFrameBytes);
      QrScanner threadScanner;
      int frameIdx = 0;

      while (!vfShouldStop && gRunning) {
        const uint8_t* framePtr = nullptr;
        if (useMmap) {
          struct v4l2_buffer buf {};
          buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
          buf.memory = V4L2_MEMORY_MMAP;
          buf.index = 0;
          if (::ioctl(fd, VIDIOC_QBUF, &buf) == 0 &&
              ::ioctl(fd, VIDIOC_DQBUF, &buf) == 0) {
            framePtr = static_cast<const uint8_t*>(mmapPtr);
          }
        } else {
          ::lseek(fd, 0, SEEK_SET);
          ssize_t r = ::read(fd, localRgb.data(), kCamFrameBytes);
          if (r == static_cast<ssize_t>(kCamFrameBytes)) {
            framePtr = localRgb.data();
          }
        }

        if (framePtr) {
          int zf = zoomFactor.load();
          downscaleViewfinder800x600To240x180(framePtr, vfBack.data(), zf);
          {
            std::lock_guard<std::mutex> lk(frameMutex);
            vfFront.swap(vfBack);
            if (xImgVf) xImgVf->data = reinterpret_cast<char*>(vfFront.data());
            cameraReady = true;
            cameraStatus.clear();
          }
          if ((frameIdx % 2) == 0 && !vfShouldStop && gRunning) {
            std::string payload;
            if (threadScanner.decodeCamera800x600Rgb(framePtr, zf * 100,
                                                     &payload)) {
              {
                std::lock_guard<std::mutex> lk(frameMutex);
                decodedFromThread = std::move(payload);
              }
              if (writePipe >= 0) {
                char c = 'Q';
                (void)::write(writePipe, &c, 1);
              }
              break;
            }
          }
          ++frameIdx;
          if (writePipe >= 0) {
            char c = 'F';
            (void)::write(writePipe, &c, 1);
          }
          struct timespec ts {0, 12 * 1000 * 1000};
          nanosleep(&ts, nullptr);
        } else {
          struct timespec ts {0, 50 * 1000 * 1000};
          nanosleep(&ts, nullptr);
        }
      }

      if (useMmap) {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        (void)::ioctl(fd, VIDIOC_STREAMOFF, &type);
      }
      if (mmapPtr != MAP_FAILED) {
        ::munmap(mmapPtr, mmapLen);
      }
      ::close(fd);
      vfThreadRunning = false;
    });
  };

  auto notifyBAuthScanCancel = [&]() {
    if (forBAuth && !isDuressMode()) {
      (void)sendPluginCommand("bauth", "QR_SCAN_CANCEL");
    }
  };

  auto closeWindowAndExit = [&](bool notifyCancelIfBAuth) {
    stopCameraThread();
    restoreTorchIfOwned();
    if (notifyCancelIfBAuth) notifyBAuthScanCancel();
    if (visible) {
      neoui_hide();
      visible = false;
    }
    ::unlink(activePidPath.c_str());
    gRunning = 0;
  };

  auto completeBAuthScan = [&](const std::string& payload) {
    stopCameraThread();
    restoreTorchIfOwned();
    if (!writePendingBAuthQrPayload(payload)) {
      neoui_show_toast(_("Failed to write BAuth handoff"), 1600);
      return;
    }
    if (visible) {
      neoui_hide();
      visible = false;
    }
    ::unlink(activePidPath.c_str());
    if (!sendPluginCommand("bauth", "QR_SCAN_DONE")) {
      runAsyncArgv("xbauth", "--import-pending");
    }
    gRunning = 0;
  };

  auto handleDecodedPayload = [&](const std::string& payload) {
    neoui_vibrate(60);
    if (forBAuth && !isDuressMode()) {
      completeBAuthScan(payload);
      return;
    }
    stopCameraThread();
    restoreTorchIfOwned();
    decodeFailedImage = false;
    failedImagePath.clear();
    menuOpen = false;
    resultScroll = 0;
    showRawOtpUri = false;
    wipeBAuthEntry(parsedOtp);
    hasParsedOtp = false;

    resultCls = classifyQrPayload(payload);
    if (resultCls.kind == QrPayloadKind::OtpAuthUri) {
      if (isDuressMode()) {
        resultCls.kind = QrPayloadKind::RawText;
      } else {
        hasParsedOtp = parseOtpAuthUri(resultCls.rawData, &parsedOtp);
      }
    }
    mode = ViewMode::Result;
  };

  auto scanImageFile = [&](const std::string& path) {
    stopCameraThread();
    restoreTorchIfOwned();
    std::vector<uint8_t> rgb;
    int imgW = 0;
    int imgH = 0;
    std::string payload;
    bool ok = loadImageRgb24(path, &rgb, &imgW, &imgH);
    if (ok) {
      std::vector<uint8_t> gray;
      rgb24ToGray8(rgb.data(), imgW, imgH, &gray);
      std::string err;
      if (!qrScanner.init(&err)) {
        neoui_show_toast(err.c_str(), 1800);
      } else if (qrScanner.decodeGray8(gray.data(), imgW, imgH, &payload,
                                       true)) {
        handleDecodedPayload(payload);
        return;
      }
    }
    if (mode == ViewMode::FilePicker) {
      neoui_show_toast(ok ? _("No QR code found in image") : _("Cannot load image"),
                       1600);
      return;
    }
    decodeFailedImage = true;
    failedImagePath = path;
    resultCls = QrClassification{};
    resultCls.kind = QrPayloadKind::RawText;
    resultCls.displayText =
        std::string(ok ? _("No QR code detected in:\n") : _("Failed to load image:\n")) +
        path;
    resultScroll = 0;
    mode = ViewMode::Result;
  };

  auto openBrowserForResult = [&]() {
    if (resultCls.kind == QrPayloadKind::WebUrl) {
      std::string url = resultCls.actionUrl;
      closeWindowAndExit(false);
      if (!sendPluginCommand("webarchy", "OPEN " + url)) {
        runAsyncArgv("xwebarchy", url.c_str());
      }
    } else if (resultCls.kind == QrPayloadKind::SmallWebUrl) {
      std::string url = resultCls.actionUrl;
      closeWindowAndExit(false);
      if (!sendPluginCommand("smallweb", "OPEN " + url)) {
        runAsyncArgv("xsmallweb", url.c_str());
      }
    }
  };

  auto enterFilePicker = [&]() {
    stopCameraThread();
    restoreTorchIfOwned();
    pickerItems = listImageDirectory(pickerDir);
    pickerSel = 0;
    pickerScroll = 0;
    menuOpen = false;
    mode = ViewMode::FilePicker;
  };

  auto openWindowWithArg = [&](const std::string& argStr) {
    if (isPhonePasscodeLocked()) return;
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    closeOtherPlugins("qr");
    torchOn = getTorchState();
    torchRestoredOnClose = !torchOn;

    visible = true;
    neoui_show();

    if (argStr == "--for-bauth") {
      forBAuth = !isDuressMode();
      decodeFailedImage = false;
      mode = ViewMode::CameraScan;
      startCameraThread();
    } else if (!argStr.empty() && argStr[0] == '/') {
      forBAuth = false;
      mode = ViewMode::Result;
      scanImageFile(argStr);
    } else {
      forBAuth = false;
      decodeFailedImage = false;
      mode = ViewMode::CameraScan;
      startCameraThread();
    }
  };

  auto render = [&]() {
    if (!visible || !neo) return;
    neo->bindAsActiveContext();
    neoui_begin_frame();

    if (mode == ViewMode::CameraScan) {
      neoui_draw_header(kIconScan, NEO_TEXT_BLUE,
                        forBAuth ? _("Scan 2FA QR") : _("QR Scanner"),
                        forBAuth ? "BAUTH" : _("CAM"));

      const int vfY = 34;
      bool ready = false;
      std::string errMsg;
      {
        std::lock_guard<std::mutex> lk(frameMutex);
        ready = cameraReady;
        errMsg = cameraStatus;
        if (xImgVf) {
          XPutImage(neo->dpy, neo->pix, neo->gc, xImgVf, 0, 0, 0, vfY, kVfW,
                    kVfH);
        }
      }
      if (!ready && !errMsg.empty()) {
        neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_LIGHT, 12, vfY + 76,
                                 216, 24, _(errMsg.c_str()));
      } else {
        // Framing corner brackets (112x112 target box in center of 240x180).
        int bx = (kVfW - 112) / 2;
        int by = vfY + (kVfH - 112) / 2;
        int bs = 112;
        int cl = 18;
        uint32_t col = neo->theme.spec.accent;
        // Top-left
        neoui_draw_line(bx, by, bx + cl, by, col);
        neoui_draw_line(bx, by, bx, by + cl, col);
        // Top-right
        neoui_draw_line(bx + bs - cl, by, bx + bs, by, col);
        neoui_draw_line(bx + bs, by, bx + bs, by + cl, col);
        // Bottom-left
        neoui_draw_line(bx, by + bs, bx + cl, by + bs, col);
        neoui_draw_line(bx, by + bs - cl, bx, by + bs, col);
        // Bottom-right
        neoui_draw_line(bx + bs - cl, by + bs, bx + bs, by + bs, col);
        neoui_draw_line(bx + bs, by + bs - cl, bx + bs, by + bs, col);
      }

      const int ctlY = 216;
      neoui_fill_rect(0, ctlY, NEO_WIN_W, 54, neo->theme.spec.bgAltOdd);
      neoui_draw_line(0, ctlY, NEO_WIN_W, ctlY, neo->theme.spec.border);

      std::string torchLbl =
          trFmt(_("[0/*] Torch: %s"), torchOn ? _("ON") : _("OFF"));
      std::string zoomLbl = trFmt(_("[U/D] Zoom: %dx"), zoomFactor.load());
      neoui_fill_rect(6, ctlY + 4, 110, 22,
                      torchOn ? neo->theme.spec.bgInputFocus
                              : neo->theme.spec.bgButton);
      neoui_draw_text(NEO_FONT_SMALL,
                      torchOn ? NEO_TEXT_YELLOW : NEO_TEXT_LIGHT, 10, ctlY + 4,
                      22, torchLbl.c_str(), 102);

      neoui_fill_rect(124, ctlY + 4, 110, 22, neo->theme.spec.bgButton);
      neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_BLUE, 128, ctlY + 4, 22,
                      zoomLbl.c_str(), 102);

      neoui_draw_text_centered(
          NEO_FONT_SMALL, NEO_TEXT_MUTED, 6, ctlY + 29, NEO_WIN_W - 12, 20,
          forBAuth ? _("Point camera at 2FA QR code  [#] Image")
                   : _("Auto-scans QR codes  [#] Pick Image"));
      neoui_draw_softkeys(_("Image"), _("Torch"), _("Close"));

    } else if (mode == ViewMode::FilePicker) {
      int cntItems = static_cast<int>(pickerItems.size());
      std::string countBadge = trFmt(
          P_("%d item", "%d items", cntItems), cntItems);
      neoui_draw_header(kIconFolder, NEO_TEXT_YELLOW, _("Pick QR Image"),
                        countBadge.c_str());

      std::string dirDisp = neo->pangoWidth(neo->layoutSmall, pickerDir) > 224
                                ? tailFitPangoText(neo->layoutSmall, pickerDir, 224)
                                : pickerDir;
      neoui_fill_rect(0, 34, NEO_WIN_W, 20, neo->theme.spec.bgAltEven);
      neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_BLUE, 6, 34, 20, dirDisp.c_str(),
                      228);

      const int listY = 56;
      const int rowH = 34;
      const int maxVis = 6;
      if (pickerItems.empty()) {
        neoui_draw_text_centered(NEO_FONT_MAIN, NEO_TEXT_MUTED, 12, 130, 216,
                                 26, _("No images found"));
      } else {
        int nItems = static_cast<int>(pickerItems.size());
        pickerSel = std::clamp(pickerSel, 0, nItems - 1);
        if (pickerSel < pickerScroll) pickerScroll = pickerSel;
        if (pickerSel >= pickerScroll + maxVis) {
          pickerScroll = pickerSel - maxVis + 1;
        }
        pickerScroll = std::clamp(pickerScroll, 0, std::max(0, nItems - maxVis));
        for (int i = 0; i < maxVis && (pickerScroll + i) < nItems; ++i) {
          int idx = pickerScroll + i;
          const auto& it = pickerItems[idx];
          std::string sub =
              it.isParent ? _("Parent folder")
                          : (it.isDir ? _("Folder") : formatFileSize(it.size));
          neoui_draw_list_row(
              idx, listY + i * rowH, rowH, idx == pickerSel ? 1 : 0,
              it.isDir ? kIconFolder : kIconFile,
              it.isDir ? NEO_TEXT_YELLOW : NEO_TEXT_GREEN, it.name.c_str(),
              sub.c_str(), "");
        }
        neoui_draw_scrollbar(236, listY, maxVis * rowH, nItems, maxVis,
                             pickerScroll);
      }
      neoui_draw_softkeys(_("Camera"), _("Scan"), _("Back"));

    } else if (mode == ViewMode::Result) {
      if (decodeFailedImage) {
        neoui_draw_header(kIconScan, NEO_TEXT_RED, _("Scan Failed"), _("IMG"));
        neoui_set_clip(6, 42, 224, 214);
        lastResultLines = neoui_draw_text_wrapped(
            NEO_FONT_MAIN, NEO_TEXT_LIGHT, 8, 46, 218, 204,
            resultCls.displayText.c_str(), resultScroll);
        neoui_reset_clip();
        neoui_draw_softkeys(_("Camera"), _("Pick Img"), _("Close"));
      } else if (resultCls.kind == QrPayloadKind::WebUrl ||
                 resultCls.kind == QrPayloadKind::SmallWebUrl) {
        bool isWeb = (resultCls.kind == QrPayloadKind::WebUrl);
        neoui_draw_header(kIconGlobe, NEO_TEXT_GREEN, _("URL Detected"),
                          isWeb ? "Webarchy" : "Kopher");

        neoui_fill_rect(6, 40, 224, 174, neo->theme.spec.bgAltEven);
        neoui_draw_rect(6, 40, 223, 173, neo->theme.spec.border);
        neoui_set_clip(10, 44, 212, 166);
        lastResultLines = neoui_draw_text_wrapped(
            NEO_FONT_MAIN, NEO_TEXT_WHITE, 12, 46, 208, 162,
            resultCls.displayText.c_str(), resultScroll);
        neoui_reset_clip();
        neoui_draw_scrollbar(234, 40, 174, std::max(1, lastResultLines), 8,
                             resultScroll);

        neoui_fill_rect(6, 220, 228, 44, neo->theme.spec.bgInputFocus);
        neoui_draw_rect(6, 220, 227, 43, neo->theme.spec.accent);
        neoui_draw_text_centered(
            NEO_FONT_MAIN, NEO_TEXT_YELLOW, 10, 222, 220, 22,
            isWeb ? _("Open URL in Webarchy?") : _("Open URL in Kopher?"));
        neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_LIGHT, 10, 243, 220,
                                 18, _("[OK/1] Open  [2] Copy  [*] Re-scan"));
        neoui_draw_softkeys_ex(_("Actions"), _("OPEN URL"), _("Close"), NEO_TEXT_GREEN);

      } else if (resultCls.kind == QrPayloadKind::OtpAuthUri && hasParsedOtp &&
                 !isDuressMode()) {
        neoui_draw_header(kIcon2fa, NEO_TEXT_YELLOW, _("2FA Key Found"), "BAuth");

        neoui_fill_rect(6, 40, 228, 86, neo->theme.spec.bgAltEven);
        neoui_draw_rect(6, 40, 227, 85, neo->theme.spec.border);
        neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_MUTED, 12, 44, 16, _("Issuer:"),
                        216);
        neoui_draw_text(NEO_FONT_MAIN, NEO_TEXT_WHITE, 12, 60, 22,
                        parsedOtp.issuer.c_str(), 216);
        neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_MUTED, 12, 86, 16,
                        _("Account:"), 216);
        neoui_draw_text(
            NEO_FONT_MAIN, NEO_TEXT_YELLOW, 12, 102, 22,
            parsedOtp.account.empty() ? _("(none)") : parsedOtp.account.c_str(),
            216);

        if (showRawOtpUri) {
          neoui_fill_rect(6, 132, 222, 82, neo->theme.spec.bgInput);
          neoui_set_clip(10, 134, 214, 78);
          lastResultLines = neoui_draw_text_wrapped(
              NEO_FONT_SMALL, NEO_TEXT_LIGHT, 12, 136, 210, 74,
              resultCls.rawData.c_str(), resultScroll);
          neoui_reset_clip();
        } else {
          neoui_fill_rect(6, 132, 228, 82, neo->theme.spec.bgInput);
          neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_MUTED, 12, 150, 216,
                                   22, _("Provisioning key secret is hidden"));
          neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_BLUE, 12, 174, 216,
                                   22, _("Press [#] to reveal raw URI"));
          lastResultLines = 1;
        }
        neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_GREEN, 8, 224, 224,
                                 38, _("Import this key into encrypted BAuth?"));
        neoui_draw_softkeys_ex(_("Actions"), _("ADD 2FA"), _("Close"), NEO_TEXT_GREEN);

      } else {
        bool isBin = (resultCls.kind == QrPayloadKind::BinaryData);
        std::string badge = trFmt(_("%d B"), static_cast<int>(resultCls.rawData.size()));
        neoui_draw_header(isBin ? kIconFile : kIconScan,
                          isBin ? NEO_TEXT_ORANGE : NEO_TEXT_BLUE,
                          isBin ? _("QR Binary") : _("QR Text"), badge.c_str());
        neoui_fill_rect(6, 40, 224, 200, neo->theme.spec.bgAltEven);
        neoui_draw_rect(6, 40, 223, 199, neo->theme.spec.border);
        neoui_set_clip(10, 44, 212, 192);
        lastResultLines = neoui_draw_text_wrapped(
            isBin ? NEO_FONT_SMALL : NEO_FONT_MAIN, NEO_TEXT_WHITE, 12, 46, 208,
            188, resultCls.displayText.c_str(), resultScroll);
        neoui_reset_clip();
        neoui_draw_scrollbar(234, 40, 200, std::max(1, lastResultLines), 9,
                             resultScroll);
        neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_MUTED, 8, 245, 224,
                                 20, _("[OK] Copy  [U/D] Scroll  [*] Re-scan"));
        neoui_draw_softkeys_ex(_("Actions"), _("COPY"), _("Close"), NEO_TEXT_BLUE);
      }

      if (menuOpen) {
        if (resultCls.kind == QrPayloadKind::WebUrl ||
            resultCls.kind == QrPayloadKind::SmallWebUrl) {
          neoui_draw_menu_popup(
              _("Open in Browser|Copy URL|Save to ~/qr_scans.txt|Scan Another QR|Pick Image File"),
              nullptr, menuSel, 5);
        } else if (resultCls.kind == QrPayloadKind::OtpAuthUri && hasParsedOtp &&
                   !isDuressMode()) {
          std::string items =
              trFmt("%s|%s|%s", _("Import into BAuth"),
                    showRawOtpUri ? _("Hide Raw URI") : _("Show Raw URI"),
                    _("Copy Raw URI|Scan Another QR|Pick Image File"));
          neoui_draw_menu_popup(items.c_str(), nullptr, menuSel, 5);
        } else {
          neoui_draw_menu_popup(
              _("Copy to Clipboard|Save to ~/qr_scans.txt|Scan Another QR|Pick Image File"),
              nullptr, menuSel, 4);
        }
      }
    }

    neoui_end_frame();
  };

  auto runMenuAction = [&]() {
    menuOpen = false;
    if (resultCls.kind == QrPayloadKind::WebUrl ||
        resultCls.kind == QrPayloadKind::SmallWebUrl) {
      if (menuSel == 0) {
        openBrowserForResult();
      } else if (menuSel == 1) {
        neoui_show_toast(copyTextToX11Clipboard(resultCls.actionUrl)
                             ? _("Copied URL to clipboard")
                             : _("Clipboard copy failed"),
                         1400);
      } else if (menuSel == 2) {
        neoui_show_toast(appendQrLogToFile(resultCls.displayText)
                             ? _("Saved to ~/qr_scans.txt")
                             : _("Save failed"),
                         1400);
      } else if (menuSel == 3) {
        mode = ViewMode::CameraScan;
        startCameraThread();
      } else if (menuSel == 4) {
        enterFilePicker();
      }
    } else if (resultCls.kind == QrPayloadKind::OtpAuthUri && hasParsedOtp &&
               !isDuressMode()) {
      if (menuSel == 0) {
        completeBAuthScan(resultCls.rawData);
      } else if (menuSel == 1) {
        showRawOtpUri = !showRawOtpUri;
        resultScroll = 0;
      } else if (menuSel == 2) {
        neoui_show_toast(copyTextToX11Clipboard(resultCls.rawData)
                             ? _("Copied URI to clipboard")
                             : _("Clipboard copy failed"),
                         1400);
      } else if (menuSel == 3) {
        mode = ViewMode::CameraScan;
        startCameraThread();
      } else if (menuSel == 4) {
        enterFilePicker();
      }
    } else {
      if (menuSel == 0) {
        neoui_show_toast(copyTextToX11Clipboard(resultCls.displayText)
                             ? _("Copied to clipboard")
                             : _("Clipboard copy failed"),
                         1400);
      } else if (menuSel == 1) {
        neoui_show_toast(appendQrLogToFile(resultCls.displayText)
                             ? _("Saved to ~/qr_scans.txt")
                             : _("Save failed"),
                         1400);
      } else if (menuSel == 2) {
        mode = ViewMode::CameraScan;
        startCameraThread();
      } else if (menuSel == 3) {
        enterFilePicker();
      }
    }
  };

  openWindowWithArg(startupArg);
  if (!visible) {
    closeWindowAndExit(true);
  } else {
    render();
  }

  while (gRunning) {
    std::vector<std::string> fifoCmds;
    readFifoAccumulateLines(fifoFd, fifoCarry, &fifoCmds);
    for (const auto& cmd : fifoCmds) {
      if (cmd == "NOP") continue;
      if (cmd == "CLOSE" || cmd == "HIDE" || cmd == "QUIT" || cmd == "EXIT") {
        closeWindowAndExit(true);
        break;
      } else if (cmd == "RELOAD_THEME") {
        if (neo) neo->checkReloadTheme();
        if (isDuressMode() && hasParsedOtp) {
          wipeBAuthEntry(parsedOtp);
          hasParsedOtp = false;
        }
        render();
      } else if (cmd == "RELOAD_LOCALE" || cmd == "RELOAD_KBD") {
        if (neo) neo->bindAsActiveContext();
        handlePluginCommonFifoCmd(cmd, neo ? &neo->theme : nullptr);
        render();
      } else if (cmd == "OPEN" || cmd == "SHOW") {
        openWindowWithArg("");
        render();
      } else if (cmd.rfind("OPEN ", 0) == 0) {
        std::string arg = trimStr(cmd.substr(5));
        if (arg == "close") {
          closeWindowAndExit(true);
          break;
        }
        openWindowWithArg(arg);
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
          render();
        } else if (ev == NEO_EV_CLOSE_REQ) {
          closeWindowAndExit(true);
          break;
        } else if (ev == NEO_EV_SOFTKEY_CHORD) {
          menuOpen = false;
          render();
        } else if (ev == NEO_EV_SOFTKEY_RIGHT) {
          if (menuOpen) {
            menuOpen = false;
            render();
          } else if (mode == ViewMode::FilePicker) {
            mode = ViewMode::CameraScan;
            startCameraThread();
            render();
          } else {
            closeWindowAndExit(true);
            break;
          }
        } else if (ev == NEO_EV_SOFTKEY_LEFT) {
          if (mode == ViewMode::CameraScan) {
            enterFilePicker();
            render();
          } else if (mode == ViewMode::FilePicker) {
            mode = ViewMode::CameraScan;
            startCameraThread();
            render();
          } else if (mode == ViewMode::Result) {
            if (decodeFailedImage) {
              mode = ViewMode::CameraScan;
              startCameraThread();
            } else {
              menuOpen = !menuOpen;
              menuSel = 0;
            }
            render();
          }
        } else if (ev == NEO_EV_KEY_PRESS) {
          int k = neoui_event_key();
          if (mode == ViewMode::CameraScan) {
            if (k == NEO_KEY_END || k == NEO_KEY_BACK) {
              closeWindowAndExit(true);
              break;
            } else if (k == NEO_KEY_0 || k == NEO_KEY_STAR ||
                       k == NEO_KEY_OK) {
              torchOn = !torchOn;
              setTorchState(torchOn);
              render();
            } else if (k == NEO_KEY_UP || k == NEO_KEY_2) {
              int z = zoomFactor.load();
              zoomFactor.store(z == 1 ? 2 : (z == 2 ? 4 : 4));
              render();
            } else if (k == NEO_KEY_DOWN || k == NEO_KEY_8) {
              int z = zoomFactor.load();
              zoomFactor.store(z == 4 ? 2 : (z == 2 ? 1 : 1));
              render();
            } else if (k == NEO_KEY_HASH) {
              enterFilePicker();
              render();
            }
          } else if (mode == ViewMode::FilePicker) {
            if (k == NEO_KEY_END) {
              closeWindowAndExit(true);
              break;
            } else if (k == NEO_KEY_BACK) {
              if (!pickerItems.empty() && pickerItems[0].isParent) {
                pickerDir = pickerItems[0].fullPath;
                pickerItems = listImageDirectory(pickerDir);
                pickerSel = 0;
                pickerScroll = 0;
              } else {
                mode = ViewMode::CameraScan;
                startCameraThread();
              }
              render();
            } else if (k == NEO_KEY_UP && !pickerItems.empty()) {
              pickerSel =
                  (pickerSel > 0)
                      ? pickerSel - 1
                      : static_cast<int>(pickerItems.size()) - 1;
              render();
            } else if (k == NEO_KEY_DOWN && !pickerItems.empty()) {
              pickerSel =
                  (pickerSel + 1) % static_cast<int>(pickerItems.size());
              render();
            } else if ((k == NEO_KEY_OK || k == NEO_KEY_5 ||
                        k == NEO_KEY_CALL) &&
                       !pickerItems.empty()) {
              const auto& it = pickerItems[pickerSel];
              if (it.isDir) {
                pickerDir = it.fullPath;
                pickerItems = listImageDirectory(pickerDir);
                pickerSel = 0;
                pickerScroll = 0;
                render();
              } else {
                scanImageFile(it.fullPath);
                render();
              }
            }
          } else if (mode == ViewMode::Result) {
            if (menuOpen) {
              int nMenu = (resultCls.kind == QrPayloadKind::WebUrl ||
                           resultCls.kind == QrPayloadKind::SmallWebUrl ||
                           (resultCls.kind == QrPayloadKind::OtpAuthUri &&
                            hasParsedOtp && !isDuressMode()))
                              ? 5
                              : 4;
              if (k == NEO_KEY_UP) {
                menuSel = (menuSel > 0) ? menuSel - 1 : nMenu - 1;
              } else if (k == NEO_KEY_DOWN) {
                menuSel = (menuSel + 1) % nMenu;
              } else if (k == NEO_KEY_BACK || k == NEO_KEY_END) {
                menuOpen = false;
              } else if (k == NEO_KEY_OK || k == NEO_KEY_5) {
                runMenuAction();
              }
              render();
            } else if (k == NEO_KEY_END) {
              closeWindowAndExit(true);
              break;
            } else if (k == NEO_KEY_BACK || k == NEO_KEY_STAR) {
              mode = ViewMode::CameraScan;
              startCameraThread();
              render();
            } else if (k == NEO_KEY_UP) {
              resultScroll = std::max(0, resultScroll - 1);
              render();
            } else if (k == NEO_KEY_DOWN) {
              resultScroll = std::min(std::max(0, lastResultLines - 1),
                                      resultScroll + 1);
              render();
            } else if (k == NEO_KEY_LEFT) {
              resultScroll = std::max(0, resultScroll - 6);
              render();
            } else if (k == NEO_KEY_RIGHT) {
              resultScroll = std::min(std::max(0, lastResultLines - 1),
                                      resultScroll + 6);
              render();
            } else if (k == NEO_KEY_HASH &&
                       resultCls.kind == QrPayloadKind::OtpAuthUri &&
                       hasParsedOtp && !isDuressMode()) {
              showRawOtpUri = !showRawOtpUri;
              resultScroll = 0;
              render();
            } else if (decodeFailedImage && (k == NEO_KEY_OK || k == NEO_KEY_5)) {
              enterFilePicker();
              render();
            } else if (resultCls.kind == QrPayloadKind::WebUrl ||
                       resultCls.kind == QrPayloadKind::SmallWebUrl) {
              if (k == NEO_KEY_OK || k == NEO_KEY_5 || k == NEO_KEY_CALL ||
                  k == NEO_KEY_1) {
                openBrowserForResult();
              } else if (k == NEO_KEY_2) {
                neoui_show_toast(copyTextToX11Clipboard(resultCls.actionUrl)
                                     ? _("Copied URL to clipboard")
                                     : _("Clipboard copy failed"),
                                 1400);
                render();
              }
            } else if (resultCls.kind == QrPayloadKind::OtpAuthUri &&
                       hasParsedOtp && !isDuressMode()) {
              if (k == NEO_KEY_OK || k == NEO_KEY_5 || k == NEO_KEY_CALL ||
                  k == NEO_KEY_1) {
                completeBAuthScan(resultCls.rawData);
              }
            } else if (k == NEO_KEY_OK || k == NEO_KEY_5) {
              neoui_show_toast(copyTextToX11Clipboard(resultCls.displayText)
                                   ? _("Copied to clipboard")
                                   : _("Clipboard copy failed"),
                               1400);
              render();
            }
          }
        }
        ev = neoui_poll_event(0);
      }
    }

    if (!gRunning) break;

    std::vector<struct pollfd> pfds;
    if (neo && neo->dpy) pfds.push_back({ConnectionNumber(neo->dpy), POLLIN, 0});
    if (fifoFd >= 0) pfds.push_back({fifoFd, POLLIN, 0});
    if (vfPipe[0] >= 0) pfds.push_back({vfPipe[0], POLLIN, 0});
    if (pfds.empty()) break;

    int timeoutMs = visible ? neoui_next_timeout_ms(-1) : -1;
    int pr = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeoutMs);
    if (pr > 0 && vfPipe[0] >= 0) {
      bool pipeHit = false;
      for (const auto& p : pfds) {
        if (p.fd == vfPipe[0] && (p.revents & POLLIN)) {
          pipeHit = true;
          break;
        }
      }
      if (pipeHit) {
        bool hasQr = false;
        char buf[64];
        for (;;) {
          ssize_t r = ::read(vfPipe[0], buf, sizeof(buf));
          if (r <= 0) break;
          for (ssize_t i = 0; i < r; ++i) {
            if (buf[i] == 'Q') hasQr = true;
          }
        }
        if (hasQr) {
          std::string decoded;
          {
            std::lock_guard<std::mutex> lk(frameMutex);
            decoded = std::move(decodedFromThread);
            decodedFromThread.clear();
          }
          if (!decoded.empty()) {
            handleDecodedPayload(decoded);
          }
        }
        if (visible && gRunning) render();
      }
    } else if (pr == 0 && visible) {
      render();
    }
  }

  stopCameraThread();
  restoreTorchIfOwned();
  wipeBAuthEntry(parsedOtp);
  if (xImgVf) {
    xImgVf->data = nullptr;
    XDestroyImage(xImgVf);
  }
  neo.reset();
  if (fifoFd >= 0) ::close(fifoFd);
  if (vfPipe[0] >= 0) ::close(vfPipe[0]);
  if (vfPipe[1] >= 0) ::close(vfPipe[1]);
  ::unlink(getPluginFifoPath("qr").c_str());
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
        "qr",
        "QR code scanner for URLs, raw text, data, and BAuth 2FA keys",
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        qr_run_main,
};
