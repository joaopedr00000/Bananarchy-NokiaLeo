// SPDX-License-Identifier: GPL-2.0-only
// ReMEdy J2ME (MIDP 2.0 / CLDC 1.1) Emulator for Bananarchy Linux
// Part 4A: MIDP 2.0 LCDUI (240x320 Canvas, GameCanvas, Nokia UI, and NeoUI-Themed Forms/Lists)

#ifndef BANANARCHY_REMEDY_LCDUI_HPP
#define BANANARCHY_REMEDY_LCDUI_HPP

#include "remedy_cldc_net_media.hpp"
#include "../../neoui/neoui.h"

#include <jpeglib.h>
#include <png.h>

namespace remedy {

// ---------------------------------------------------------------------------
// Built-in 5x7 ASCII Bitmap Font for Fast Canvas / Offscreen Image Text
// ---------------------------------------------------------------------------
inline const uint8_t* glyph5x7(char c) {
  static const uint8_t kFont[96][5] = {
    {0x00,0x00,0x00,0x00,0x00}, {0x00,0x00,0x5F,0x00,0x00},
    {0x00,0x07,0x00,0x07,0x00}, {0x14,0x7F,0x14,0x7F,0x14},
    {0x24,0x2A,0x7F,0x2A,0x12}, {0x23,0x13,0x08,0x64,0x62},
    {0x36,0x49,0x55,0x22,0x50}, {0x00,0x05,0x03,0x00,0x00},
    {0x00,0x1C,0x22,0x41,0x00}, {0x00,0x41,0x22,0x1C,0x00},
    {0x14,0x08,0x3E,0x08,0x14}, {0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00}, {0x08,0x08,0x08,0x08,0x08},
    {0x00,0x60,0x60,0x00,0x00}, {0x20,0x10,0x08,0x04,0x02},
    {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00},
    {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39},
    {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E},
    {0x00,0x36,0x36,0x00,0x00}, {0x00,0x56,0x36,0x00,0x00},
    {0x08,0x14,0x22,0x41,0x00}, {0x14,0x14,0x14,0x14,0x14},
    {0x00,0x41,0x22,0x14,0x08}, {0x02,0x01,0x51,0x09,0x06},
    {0x32,0x49,0x79,0x41,0x3E}, {0x7E,0x11,0x11,0x11,0x7E},
    {0x7F,0x49,0x49,0x49,0x36}, {0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C}, {0x7F,0x49,0x49,0x49,0x41},
    {0x7F,0x09,0x09,0x09,0x01}, {0x3E,0x41,0x49,0x49,0x7A},
    {0x7F,0x08,0x08,0x08,0x7F}, {0x00,0x41,0x7F,0x41,0x00},
    {0x20,0x40,0x41,0x3F,0x01}, {0x7F,0x08,0x14,0x22,0x41},
    {0x7F,0x40,0x40,0x40,0x40}, {0x7F,0x02,0x0C,0x02,0x7F},
    {0x7F,0x04,0x08,0x10,0x7F}, {0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06}, {0x3E,0x41,0x51,0x21,0x5E},
    {0x7F,0x09,0x19,0x29,0x46}, {0x46,0x49,0x49,0x49,0x31},
    {0x01,0x01,0x7F,0x01,0x01}, {0x3F,0x40,0x40,0x40,0x3F},
    {0x1F,0x20,0x40,0x20,0x1F}, {0x3F,0x40,0x38,0x40,0x3F},
    {0x63,0x14,0x08,0x14,0x63}, {0x07,0x08,0x70,0x08,0x07},
    {0x61,0x51,0x49,0x45,0x43}, {0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20}, {0x00,0x41,0x41,0x7F,0x00},
    {0x04,0x02,0x01,0x02,0x04}, {0x40,0x40,0x40,0x40,0x40},
    {0x00,0x01,0x02,0x04,0x00}, {0x20,0x54,0x54,0x54,0x78},
    {0x7F,0x48,0x44,0x44,0x38}, {0x38,0x44,0x44,0x44,0x20},
    {0x38,0x44,0x44,0x48,0x7F}, {0x38,0x54,0x54,0x54,0x18},
    {0x08,0x7E,0x09,0x01,0x02}, {0x0C,0x52,0x52,0x52,0x3E},
    {0x7F,0x08,0x04,0x04,0x78}, {0x00,0x44,0x7D,0x40,0x00},
    {0x20,0x40,0x44,0x3D,0x00}, {0x7F,0x10,0x28,0x44,0x00},
    {0x00,0x41,0x7F,0x40,0x00}, {0x7C,0x04,0x18,0x04,0x78},
    {0x7C,0x08,0x04,0x04,0x78}, {0x38,0x44,0x44,0x44,0x38},
    {0x7C,0x14,0x14,0x14,0x08}, {0x08,0x14,0x14,0x18,0x7C},
    {0x7C,0x08,0x04,0x04,0x08}, {0x48,0x54,0x54,0x54,0x20},
    {0x04,0x3F,0x44,0x40,0x20}, {0x3C,0x40,0x40,0x20,0x7C},
    {0x1C,0x20,0x40,0x20,0x1C}, {0x3C,0x40,0x30,0x40,0x3C},
    {0x44,0x28,0x10,0x28,0x44}, {0x0C,0x50,0x50,0x50,0x3C},
    {0x44,0x64,0x54,0x4C,0x44}, {0x00,0x08,0x36,0x41,0x00},
    {0x00,0x00,0x7F,0x00,0x00}, {0x00,0x41,0x36,0x08,0x00},
    {0x10,0x08,0x08,0x10,0x08}, {0x7F,0x7F,0x7F,0x7F,0x7F}
  };
  unsigned char uc = static_cast<unsigned char>(c);
  if (uc < 32 || uc > 127) uc = '?';
  return kFont[uc - 32];
}

// ---------------------------------------------------------------------------
// 2D ARGB8888 Image & Graphics Surface
// ---------------------------------------------------------------------------
struct NativeImageSurface {
  int width = 240;
  int height = 320;
  bool mutableImg = true;
  bool isMutable = true;
  int maxDrawnX = 0;
  int maxDrawnY = 0;
  std::vector<uint32_t> pixels;  // 0xAARRGGBB

  NativeImageSurface(int w = 240, int h = 320, uint32_t fill = 0xFFFFFFFFu)
      : width(std::max(1, w)),
        height(std::max(1, h)),
        pixels(static_cast<size_t>(width) * height, fill) {}

  NativeImageSurface(int w, int h, bool mut, uint32_t fill = 0xFFFFFFFFu)
      : width(std::max(1, w)),
        height(std::max(1, h)),
        mutableImg(mut),
        isMutable(mut),
        pixels(static_cast<size_t>(width) * height, fill) {}

  void clear(uint32_t fill = 0xFF000000u) {
    std::fill(pixels.begin(), pixels.end(), fill);
    maxDrawnX = 0;
    maxDrawnY = 0;
  }

  void resize(int w, int h, uint32_t fill = 0xFF000000u) {
    width = std::max(1, w);
    height = std::max(1, h);
    maxDrawnX = 0;
    maxDrawnY = 0;
    pixels.assign(static_cast<size_t>(width) * height, fill);
  }

  static bool DecodeFromMemory(const uint8_t* data, size_t len,
                               NativeImageSurface* out);

  inline uint32_t getPixel(int x, int y) const {
    if (x < 0 || y < 0 || x >= width || y >= height) return 0;
    return pixels[static_cast<size_t>(y) * width + x];
  }

  inline void blendPixel(int x, int y, uint32_t srcArgb) {
    if (x < 0 || y < 0 || x >= width || y >= height) return;
    uint32_t a = (srcArgb >> 24) & 0xFFu;
    if (a == 0) return;
    if (x > maxDrawnX) maxDrawnX = x;
    if (y > maxDrawnY) maxDrawnY = y;
    uint32_t& dst = pixels[static_cast<size_t>(y) * width + x];
    if (a == 255) {
      dst = srcArgb | 0xFF000000u;
      return;
    }
    uint32_t invA = 255u - a;
    uint32_t r = (((srcArgb >> 16) & 0xFFu) * a + ((dst >> 16) & 0xFFu) * invA) >> 8;
    uint32_t g = (((srcArgb >> 8) & 0xFFu) * a + ((dst >> 8) & 0xFFu) * invA) >> 8;
    uint32_t b = ((srcArgb & 0xFFu) * a + (dst & 0xFFu) * invA) >> 8;
    dst = 0xFF000000u | (r << 16) | (g << 8) | b;
  }
};

// PNG & JPEG decoding from memory
inline bool decodeImageBytes(const uint8_t* data, size_t len,
                             NativeImageSurface* out) {
  if (!data || len < 8 || !out) return false;

  // 1. Check PNG signature
  if (png_sig_cmp(data, 0, 8) == 0) {
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr,
                                             nullptr, nullptr);
    if (!png) return false;
    png_infop info = png_create_info_struct(png);
    if (!info) {
      png_destroy_read_struct(&png, nullptr, nullptr);
      return false;
    }
    if (setjmp(png_jmpbuf(png))) {
      png_destroy_read_struct(&png, &info, nullptr);
      return false;
    }
    struct MemReader {
      const uint8_t* ptr;
      size_t size;
      size_t pos;
    } reader{data, len, 0};

    png_set_read_fn(png, &reader,
                    [](png_structp p, png_bytep dst, png_size_t count) {
                      auto* r = static_cast<MemReader*>(png_get_io_ptr(p));
                      size_t avail = (r->size > r->pos) ? (r->size - r->pos) : 0;
                      size_t n = std::min<size_t>(count, avail);
                      if (n > 0) std::memcpy(dst, r->ptr + r->pos, n);
                      r->pos += n;
                    });
    png_read_info(png, info);
    png_uint_32 w = png_get_image_width(png, info);
    png_uint_32 h = png_get_image_height(png, info);
    png_byte colorType = png_get_color_type(png, info);
    png_byte bitDepth = png_get_bit_depth(png, info);

    if (bitDepth == 16) png_set_strip_16(png);
    if (colorType == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (colorType == PNG_COLOR_TYPE_GRAY && bitDepth < 8) {
      png_set_expand_gray_1_2_4_to_8(png);
    }
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
    if (colorType == PNG_COLOR_TYPE_RGB || colorType == PNG_COLOR_TYPE_GRAY ||
        colorType == PNG_COLOR_TYPE_PALETTE) {
      png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
    }
    if (colorType == PNG_COLOR_TYPE_GRAY ||
        colorType == PNG_COLOR_TYPE_GRAY_ALPHA) {
      png_set_gray_to_rgb(png);
    }
    png_read_update_info(png, info);

    out->resize(static_cast<int>(w), static_cast<int>(h), 0);
    out->mutableImg = false;
    std::vector<uint8_t> row(w * 4);
    for (png_uint_32 y = 0; y < h; ++y) {
      png_read_row(png, row.data(), nullptr);
      uint32_t* dst = out->pixels.data() + static_cast<size_t>(y) * w;
      for (png_uint_32 x = 0; x < w; ++x) {
        uint32_t r = row[x * 4 + 0];
        uint32_t g = row[x * 4 + 1];
        uint32_t b = row[x * 4 + 2];
        uint32_t a = row[x * 4 + 3];
        dst[x] = (a << 24) | (r << 16) | (g << 8) | b;
      }
    }
    png_destroy_read_struct(&png, &info, nullptr);
    return true;
  }

  // 2. Check JPEG signature (FF D8)
  if (data[0] == 0xFF && data[1] == 0xD8) {
    struct jpeg_decompress_struct cinfo {};
    struct jpeg_error_mgr jerr {};
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, const_cast<unsigned char*>(data), len);
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
      jpeg_destroy_decompress(&cinfo);
      return false;
    }
    cinfo.out_color_space = JCS_RGB;
    jpeg_start_decompress(&cinfo);
    int w = static_cast<int>(cinfo.output_width);
    int h = static_cast<int>(cinfo.output_height);
    out->resize(w, h, 0xFF000000u);
    out->mutableImg = false;
    std::vector<uint8_t> row(static_cast<size_t>(w) * 3);
    while (cinfo.output_scanline < cinfo.output_height) {
      int y = static_cast<int>(cinfo.output_scanline);
      JSAMPROW rowPtr = row.data();
      jpeg_read_scanlines(&cinfo, &rowPtr, 1);
      uint32_t* dst = out->pixels.data() + static_cast<size_t>(y) * w;
      for (int x = 0; x < w; ++x) {
        dst[x] = 0xFF000000u |
                 (static_cast<uint32_t>(row[x * 3 + 0]) << 16) |
                 (static_cast<uint32_t>(row[x * 3 + 1]) << 8) |
                 static_cast<uint32_t>(row[x * 3 + 2]);
      }
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    return true;
  }

  return false;
}

inline bool NativeImageSurface::DecodeFromMemory(const uint8_t* data,
                                                 size_t len,
                                                 NativeImageSurface* out) {
  return decodeImageBytes(data, len, out);
}

struct NativeGraphicsState {
  std::shared_ptr<NativeImageSurface> target;
  int transX = 0;
  int transY = 0;
  int clipX = 0;
  int clipY = 0;
  int clipW = 240;
  int clipH = 320;
  uint32_t colorArgb = 0xFF000000u;
  int strokeStyle = 0;  // 0=SOLID, 1=DOTTED
  int fontSize = 0;     // 8=SMALL, 0=MEDIUM, 16=LARGE
  int fontStyle = 0;    // 0=PLAIN, 1=BOLD, 2=ITALIC, 4=UNDERLINED
  uint32_t fontRef = 0;

  void resetTarget(NativeImageSurface* surf) {
    if (surf) {
      target = std::shared_ptr<NativeImageSurface>(
          surf, [](NativeImageSurface*) {});
      clipX = 0;
      clipY = 0;
      clipW = surf->width;
      clipH = surf->height;
    } else {
      target.reset();
    }
    transX = 0;
    transY = 0;
    colorArgb = 0xFF000000u;
    strokeStyle = 0;
  }

  static int FontPixelHeight(int sz) {
    if (sz == 8) return 9;
    if (sz == 16) return 16;
    return 12;
  }

  static int MeasureTextWidth(const std::string& s, int sz, int /*st*/) {
    int adv = (sz == 8) ? 6 : (sz == 16 ? 12 : 7);
    return static_cast<int>(s.size()) * adv;
  }

  int scaleForFont() const {
    if (fontSize == 8) return 1;   // SMALL: 6x9
    if (fontSize == 16) return 2;  // LARGE: 12x16
    return 1;                      // MEDIUM: 7x11
  }

  int fontPixelHeight() const {
    if (fontSize == 8) return 9;
    if (fontSize == 16) return 16;
    return 12;
  }

  int charAdvance() const {
    if (fontSize == 8) return 6;
    if (fontSize == 16) return 12;
    return 7;
  }

  inline void putClipped(int x, int y, uint32_t argb) {
    if (!target) return;
    if (x < clipX || y < clipY || x >= clipX + clipW || y >= clipY + clipH) {
      return;
    }
    target->blendPixel(x, y, argb);
  }

  void fillRect(int x, int y, int w, int h) {
    if (!target || w <= 0 || h <= 0) return;
    x += transX;
    y += transY;
    int x0 = std::max({0, clipX, x});
    int y0 = std::max({0, clipY, y});
    int x1 = std::min({target->width, clipX + clipW, x + w});
    int y1 = std::min({target->height, clipY + clipH, y + h});
    if (x0 >= x1 || y0 >= y1) return;
    if (x1 - 1 > target->maxDrawnX) target->maxDrawnX = x1 - 1;
    if (y1 - 1 > target->maxDrawnY) target->maxDrawnY = y1 - 1;
    uint32_t a = (colorArgb >> 24) & 0xFFu;
    for (int py = y0; py < y1; ++py) {
      uint32_t* row = target->pixels.data() + static_cast<size_t>(py) * target->width;
      if (a == 255) {
        uint32_t c = colorArgb | 0xFF000000u;
        for (int px = x0; px < x1; ++px) row[px] = c;
      } else {
        for (int px = x0; px < x1; ++px) target->blendPixel(px, py, colorArgb);
      }
    }
  }

  void drawLine(int x1, int y1, int x2, int y2) {
    if (!target) return;
    x1 += transX;
    y1 += transY;
    x2 += transX;
    y2 += transY;
    int dx = std::abs(x2 - x1), sx = x1 < x2 ? 1 : -1;
    int dy = -std::abs(y2 - y1), sy = y1 < y2 ? 1 : -1;
    int err = dx + dy;
    int step = 0;
    while (true) {
      if (strokeStyle == 0 || ((step & 2) == 0)) {
        putClipped(x1, y1, colorArgb);
      }
      if (x1 == x2 && y1 == y2) break;
      int e2 = 2 * err;
      if (e2 >= dy) {
        err += dy;
        x1 += sx;
      }
      if (e2 <= dx) {
        err += dx;
        y1 += sy;
      }
      ++step;
    }
  }

  void drawRect(int x, int y, int w, int h) {
    if (w < 0 || h < 0) return;
    drawLine(x, y, x + w, y);
    drawLine(x + w, y, x + w, y + h);
    drawLine(x + w, y + h, x, y + h);
    drawLine(x, y + h, x, y);
  }

  void drawRoundRect(int x, int y, int w, int h, int /*arcW*/, int /*arcH*/) {
    drawRect(x, y, w, h);
  }

  void fillRoundRect(int x, int y, int w, int h, int /*arcW*/, int /*arcH*/) {
    fillRect(x, y, w, h);
  }

  void drawImage(const NativeImageSurface& src, int x, int y, int anchor) {
    drawRegion(src, 0, 0, src.width, src.height, 0, x, y, anchor);
  }

  void fillTriangle(int x1, int y1, int x2, int y2, int x3, int y3) {
    if (!target) return;
    x1 += transX; y1 += transY;
    x2 += transX; y2 += transY;
    x3 += transX; y3 += transY;
    int minX = std::max({0, clipX, std::min({x1, x2, x3})});
    int maxX = std::min({target->width - 1, clipX + clipW - 1, std::max({x1, x2, x3})});
    int minY = std::max({0, clipY, std::min({y1, y2, y3})});
    int maxY = std::min({target->height - 1, clipY + clipH - 1, std::max({y1, y2, y3})});
    auto edge = [](int ax, int ay, int bx, int by, int px, int py) {
      return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
    };
    int area = edge(x1, y1, x2, y2, x3, y3);
    if (area == 0) {
      drawLine(x1 - transX, y1 - transY, x2 - transX, y2 - transY);
      return;
    }
    for (int py = minY; py <= maxY; ++py) {
      for (int px = minX; px <= maxX; ++px) {
        int w0 = edge(x2, y2, x3, y3, px, py);
        int w1 = edge(x3, y3, x1, y1, px, py);
        int w2 = edge(x1, y1, x2, y2, px, py);
        if ((w0 >= 0 && w1 >= 0 && w2 >= 0) ||
            (w0 <= 0 && w1 <= 0 && w2 <= 0)) {
          target->blendPixel(px, py, colorArgb);
        }
      }
    }
  }

  void fillArc(int x, int y, int w, int h, int /*startAngle*/, int /*arcAngle*/) {
    if (!target || w <= 0 || h <= 0) return;
    x += transX;
    y += transY;
    float rx = w * 0.5f;
    float ry = h * 0.5f;
    float cx = x + rx;
    float cy = y + ry;
    for (int py = y; py < y + h; ++py) {
      for (int px = x; px < x + w; ++px) {
        float dx = (px + 0.5f - cx) / rx;
        float dy = (py + 0.5f - cy) / ry;
        if (dx * dx + dy * dy <= 1.0f) {
          putClipped(px, py, colorArgb);
        }
      }
    }
  }

  void drawArc(int x, int y, int w, int h, int /*startAngle*/, int /*arcAngle*/) {
    if (!target || w <= 0 || h <= 0) return;
    x += transX;
    y += transY;
    float rx = w * 0.5f;
    float ry = h * 0.5f;
    float cx = x + rx;
    float cy = y + ry;
    for (int a = 0; a < 360; a += 2) {
      float rad = a * 0.0174532925f;
      int px = static_cast<int>(cx + rx * std::cos(rad));
      int py = static_cast<int>(cy - ry * std::sin(rad));
      putClipped(px, py, colorArgb);
    }
  }

  void drawString(const std::string& text, int x, int y, int anchor) {
    if (!target || text.empty()) return;
    int sc = scaleForFont();
    int adv = charAdvance();
    int fh = fontPixelHeight();
    int tw = static_cast<int>(text.size()) * adv;

    int drawX = x + transX;
    int drawY = y + transY;
    // Horizontal anchor: HCENTER=1, LEFT=4, RIGHT=8
    if (anchor & 1) drawX -= tw / 2;
    else if (anchor & 8) drawX -= tw;
    // Vertical anchor: VCENTER=2, TOP=16, BOTTOM=32, BASELINE=64
    if (anchor & 2) drawY -= fh / 2;
    else if (anchor & (32 | 64)) drawY -= fh;

    int padY = (fh - 7 * sc) / 2;
    bool bold = (fontStyle & 1) != 0;
    for (size_t i = 0; i < text.size(); ++i) {
      const uint8_t* g = glyph5x7(text[i]);
      int cx = drawX + static_cast<int>(i) * adv;
      for (int col = 0; col < 5; ++col) {
        uint8_t bits = g[col];
        for (int row = 0; row < 7; ++row) {
          if (bits & (1u << row)) {
            for (int sy = 0; sy < sc; ++sy) {
              for (int sx = 0; sx < sc + (bold ? 1 : 0); ++sx) {
                putClipped(cx + col * sc + sx, drawY + padY + row * sc + sy,
                           colorArgb);
              }
            }
          }
        }
      }
    }
    if (fontStyle & 4) {  // UNDERLINED
      for (int ux = 0; ux < tw; ++ux) {
        putClipped(drawX + ux, drawY + fh - 1, colorArgb);
      }
    }
  }

  // MIDP 2.0 drawRegion with all 8 Sprite transforms:
  // 0=NONE, 1=MIRROR_ROT180, 2=MIRROR, 3=ROT180,
  // 4=MIRROR_ROT270, 5=ROT90, 6=ROT270, 7=MIRROR_ROT90
  void drawRegion(const NativeImageSurface& src, int xSrc, int ySrc,
                  int width, int height, int transform, int xDest, int yDest,
                  int anchor) {
    if (!target || width <= 0 || height <= 0) return;
    bool swapWH = (transform >= 4 && transform <= 7);
    int dstW = swapWH ? height : width;
    int dstH = swapWH ? width : height;

    int dx = xDest + transX;
    int dy = yDest + transY;
    if (anchor & 1) dx -= dstW / 2;
    else if (anchor & 8) dx -= dstW;
    if (anchor & 2) dy -= dstH / 2;
    else if (anchor & (32 | 64)) dy -= dstH;

    for (int oy = 0; oy < dstH; ++oy) {
      for (int ox = 0; ox < dstW; ++ox) {
        int sx = ox, sy = oy;
        switch (transform) {
          case 0: sx = ox; sy = oy; break;                        // TRANS_NONE
          case 1: sx = ox; sy = height - 1 - oy; break;           // TRANS_MIRROR_ROT180
          case 2: sx = width - 1 - ox; sy = oy; break;            // TRANS_MIRROR
          case 3: sx = width - 1 - ox; sy = height - 1 - oy; break; // TRANS_ROT180
          case 4: sx = oy; sy = ox; break;                        // TRANS_MIRROR_ROT270
          case 5: sx = oy; sy = height - 1 - ox; break;           // TRANS_ROT90
          case 6: sx = width - 1 - oy; sy = ox; break;            // TRANS_ROT270
          case 7: sx = width - 1 - oy; sy = height - 1 - ox; break; // TRANS_MIRROR_ROT90
        }
        int rx = xSrc + sx;
        int ry = ySrc + sy;
        if (rx >= 0 && ry >= 0 && rx < src.width && ry < src.height) {
          putClipped(dx + ox, dy + oy,
                     src.pixels[static_cast<size_t>(ry) * src.width + rx]);
        }
      }
    }
  }
};

// ---------------------------------------------------------------------------
// High-Level LCDUI Command & Screen State (Rendered with NeoUI!)
// ---------------------------------------------------------------------------
struct LcduiCommandInfo {
  uint32_t cmdRef = 0;
  std::string label;
  int type = 1;  // 1=SCREEN, 2=BACK, 3=CANCEL, 4=OK, 5=HELP, 6=STOP, 7=EXIT, 8=ITEM
  int priority = 1;
};

struct LcduiScreenState {
  std::string title;
  std::string tickerText;
  uint32_t listenerRef = 0;
  uint32_t selectCommandRef = 0;
  std::vector<LcduiCommandInfo> commands;
  bool fullScreen = true;
  int selectedIdx = 0;
  int scrollOffset = 0;
  // For List / ChoiceGroup:
  int choiceType = 1;  // 1=EXCLUSIVE, 2=MULTIPLE, 3=IMPLICIT
  std::vector<std::string> listItems;
  std::vector<uint32_t> listItemRefs;
  std::vector<uint32_t> listImages;
  std::vector<bool> listSelected;
  // For Form:
  std::vector<uint32_t> formItemRefs;
  // For TextBox / Alert:
  std::string textContent;
  int maxSize = 256;
  int alertTimeoutMs = 3000;
  uint32_t alertNextDisplayableRef = 0;
  int64_t alertShownAtMs = 0;
};

}  // namespace remedy

#endif  // BANANARCHY_REMEDY_LCDUI_HPP
