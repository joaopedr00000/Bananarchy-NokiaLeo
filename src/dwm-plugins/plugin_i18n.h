// SPDX-License-Identifier: GPL-2.0-only
// Shared NeoUI localization, RTL Pango alignment, UTF-8, and Multi-Tap / Pinyin
// input helpers for all DWM plugins and applets.

#ifndef DWM_PLUGINS_PLUGIN_I18N_H
#define DWM_PLUGINS_PLUGIN_I18N_H

#ifndef NEOUI_I18N_SHORT_MACROS
#define NEOUI_I18N_SHORT_MACROS
#endif
#include "../neoui/neoui.h"
#include "../neoui/neoui_kbd_tables.h"
#include "../neoui/neoui_pinyin_data.h"

#ifndef _
#define _(s) neoui_tr(s)
#endif
#ifndef N_
#define N_(s) (s)
#endif
#ifndef C_
#define C_(ctx, s) neoui_tr_ctx((ctx), (s))
#endif
#ifndef P_
#define P_(s, p, n) neoui_trn((s), (p), (n))
#endif
#ifndef CP_
#define CP_(ctx, s, p, n) neoui_trn_ctx((ctx), (s), (p), (n))
#endif

#include <pango/pango.h>
#include <pango/pangoxft.h>

#include <algorithm>
#include <clocale>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace bananarchy {

inline std::string trFmt(const char* fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap);
  va_end(ap);
  return std::string(buf);
}

inline void initPluginI18n(PluginTheme* theme = nullptr) {
  std::setlocale(LC_ALL, "");
  neoui_i18n_init("bananarchy", nullptr);
  std::setlocale(LC_NUMERIC, "C");
  neoui_kbd_reload();
  if (theme) theme->syncLocale();
}

inline bool handlePluginCommonFifoCmd(const std::string& cmd,
                                      PluginTheme* theme = nullptr) {
  if (cmd == "RELOAD_LOCALE") {
    neoui_i18n_reload();
    std::setlocale(LC_NUMERIC, "C");
    if (theme) theme->syncLocale();
    return true;
  }
  if (cmd == "RELOAD_KBD") {
    neoui_kbd_reload();
    return true;
  }
  return false;
}

inline size_t clampUtf8Cursor(const std::string& s, size_t pos) {
  if (pos > s.size()) pos = s.size();
  while (pos > 0 && pos < s.size() &&
         (static_cast<unsigned char>(s[pos]) & 0xC0u) == 0x80u) {
    --pos;
  }
  return pos;
}

inline size_t prevUtf8Boundary(const std::string& s, size_t pos) {
  pos = clampUtf8Cursor(s, pos);
  if (pos == 0) return 0;
  --pos;
  while (pos > 0 &&
         (static_cast<unsigned char>(s[pos]) & 0xC0u) == 0x80u) {
    --pos;
  }
  return pos;
}

inline size_t nextUtf8Boundary(const std::string& s, size_t pos) {
  pos = clampUtf8Cursor(s, pos);
  if (pos >= s.size()) return s.size();
  ++pos;
  while (pos < s.size() &&
         (static_cast<unsigned char>(s[pos]) & 0xC0u) == 0x80u) {
    ++pos;
  }
  return pos;
}

inline void popUtf8Char(std::string& s) {
  while (!s.empty() &&
         (static_cast<unsigned char>(s.back()) & 0xC0u) == 0x80u) {
    s.pop_back();
  }
  if (!s.empty()) s.pop_back();
}

inline size_t utf8CharCount(const std::string& s) {
  size_t count = 0;
  for (unsigned char c : s) {
    if ((c & 0xC0u) != 0x80u) ++count;
  }
  return count;
}

inline void setPangoAutoDirAlign(PangoLayout* layout, const std::string& text,
                                 int widthPx = -1,
                                 bool fallbackUiRtl = false) {
  if (!layout) return;
  pango_layout_set_auto_dir(layout, TRUE);
  if (widthPx > 0) {
    pango_layout_set_width(layout, widthPx * PANGO_SCALE);
  }
  bool hasBox = (pango_layout_get_width(layout) > 0);
  bool rtl = hasBox && ((neoui_text_is_rtl(text.c_str()) != 0) ||
                        (fallbackUiRtl && neoui_i18n_is_rtl() != 0));
  pango_layout_set_alignment(layout, rtl ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
}

inline void restorePangoAlignLeft(PangoLayout* layout) {
  if (!layout) return;
  pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
}

struct TextCursor {
  static size_t insertAt(std::string& s, size_t& cur, const std::string& ins,
                         size_t maxBytes = 0) {
    cur = clampUtf8Cursor(s, cur);
    if (ins.empty()) return 0;
    if (maxBytes != 0 && s.size() + ins.size() > maxBytes) return 0;
    s.insert(cur, ins);
    cur += ins.size();
    return ins.size();
  }

  static bool backspaceAt(std::string& s, size_t& cur) {
    cur = clampUtf8Cursor(s, cur);
    if (cur == 0) return false;
    size_t prev = prevUtf8Boundary(s, cur);
    s.erase(prev, cur - prev);
    cur = prev;
    return true;
  }

  static bool deleteAt(std::string& s, size_t& cur) {
    cur = clampUtf8Cursor(s, cur);
    if (cur >= s.size()) return false;
    size_t nxt = nextUtf8Boundary(s, cur);
    s.erase(cur, nxt - cur);
    return true;
  }

  static bool moveLeft(const std::string& s, size_t& cur) {
    cur = clampUtf8Cursor(s, cur);
    if (cur == 0) return false;
    cur = prevUtf8Boundary(s, cur);
    return true;
  }

  static bool moveRight(const std::string& s, size_t& cur) {
    cur = clampUtf8Cursor(s, cur);
    if (cur >= s.size()) return false;
    cur = nextUtf8Boundary(s, cur);
    return true;
  }

  static bool moveHome(size_t& cur) {
    bool moved = (cur != 0);
    cur = 0;
    return moved;
  }

  static bool moveEnd(const std::string& s, size_t& cur) {
    bool moved = (cur != s.size());
    cur = s.size();
    return moved;
  }
};

inline int measurePangoWidth(PangoLayout* layout, const std::string& text) {
  if (!layout || text.empty()) return 0;
  pango_layout_set_auto_dir(layout, TRUE);
  pango_layout_set_width(layout, -1);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_text(layout, text.c_str(), static_cast<int>(text.size()));
  PangoRectangle ink{}, logical{};
  pango_layout_get_pixel_extents(layout, &ink, &logical);
  return logical.width;
}

// The same pixel budget must drive line breaks, caret movement and painting.
inline void layoutEditableText(PangoLayout* layout, const std::string& text, int widthPx) {
  pango_layout_set_single_paragraph_mode(layout, FALSE);
  pango_layout_set_auto_dir(layout, TRUE);
  pango_layout_set_width(layout, std::max(1, widthPx - 2) * PANGO_SCALE);
  pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_text(layout, text.c_str(), static_cast<int>(text.size()));
}

inline bool moveCursorVertically(PangoLayout* layout, const std::string& text,
                                 int widthPx, size_t& cursorByte,
                                 int deltaLines) {
  if (!layout || widthPx <= 0 || deltaLines == 0) return false;
  cursorByte = clampUtf8Cursor(text, cursorByte);
  layoutEditableText(layout, text, widthPx);

  int lineIdx = 0;
  int xPos = 0;
  pango_layout_index_to_line_x(layout, static_cast<int>(cursorByte), FALSE,
                               &lineIdx, &xPos);
  int totalLines = pango_layout_get_line_count(layout);
  int targetLine = lineIdx + deltaLines;
  bool moved = true;
  if (targetLine < 0 || targetLine >= totalLines) {
    moved = false;
  } else {
    PangoLayoutLine* pl = pango_layout_get_line_readonly(layout, targetLine);
    int newIdx = static_cast<int>(cursorByte);
    int trailing = 0;
    if (pl && pango_layout_line_x_to_index(pl, xPos, &newIdx, &trailing)) {
      cursorByte = static_cast<size_t>(std::max(0, newIdx));
      while (trailing-- > 0) {
        cursorByte = nextUtf8Boundary(text, cursorByte);
      }
      cursorByte = clampUtf8Cursor(text, cursorByte);
    } else if (pl) {
      cursorByte = clampUtf8Cursor(
          text, static_cast<size_t>(std::max(0, pl->start_index + pl->length)));
    }
  }
  pango_layout_set_width(layout, -1);
  return moved;
}

inline void drawEditableSingleLine(
    Display* dpy, Pixmap pix, GC gc, XftDraw* xftDraw, PangoLayout* layout,
    XftColor* textCol, XftColor* placeholderCol, int x, int y, int w, int h,
    const std::string& value, size_t cursorByte, bool isFocused,
    uint32_t caretRgb, const std::string& placeholder = "",
    bool passwordMask = false, int rightAlign = 0,
    const std::string& composingSuffix = "") {
  if (!dpy || !xftDraw || !layout || !textCol || w <= 4 || h <= 4) return;
  if (isFocused) editingFrame() = true;
  size_t clampedCur = clampUtf8Cursor(value, cursorByte);
  if (value.empty() && (!isFocused || composingSuffix.empty())) {
    if (!placeholder.empty() && placeholderCol) {
      pango_layout_set_auto_dir(layout, TRUE);
      pango_layout_set_width(layout, std::max(8, w) * PANGO_SCALE);
      pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
      pango_layout_set_alignment(
          layout, rightAlign == 2 ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
      pango_layout_set_text(layout, placeholder.c_str(),
                            static_cast<int>(placeholder.size()));
      PangoRectangle ink{}, logical{};
      pango_layout_get_pixel_extents(layout, &ink, &logical);
      int ty = y + (h - logical.height) / 2;
      pango_xft_render_layout(xftDraw, placeholderCol, layout, x * PANGO_SCALE,
                              ty * PANGO_SCALE);
      pango_layout_set_width(layout, -1);
      pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
      pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
    }
    if (isFocused) {
      bool phRtl = (rightAlign == 2) || (neoui_i18n_is_rtl() != 0);
      int ch = std::max(10, std::min(h - 4, 16));
      int cx = phRtl ? (x + w - 2) : x;
      int cy = y + (h - ch) / 2;
      XSetForeground(dpy, gc, caretRgb);
      XFillRectangle(dpy, pix, gc, cx, cy, 2, ch);
    }
    return;
  }

  std::string disp;
  size_t dispCur = 0;
  if (passwordMask) {
    size_t totalCp = 0, curCp = 0;
    for (size_t i = 0; i < value.size(); ++i) {
      if ((static_cast<unsigned char>(value[i]) & 0xC0u) != 0x80u) {
        ++totalCp;
        if (i < clampedCur) ++curCp;
      }
    }
    disp.assign(totalCp, '*');
    dispCur = curCp;
  } else {
    disp = value;
    dispCur = clampedCur;
    if (isFocused && !composingSuffix.empty()) {
      disp.insert(dispCur, composingSuffix);
      dispCur += composingSuffix.size();
    }
  }

  int availW = std::max(8, w - 2);
  std::string visStr = disp;
  size_t visCur = dispCur;
  if (measurePangoWidth(layout, disp) > availW) {
    std::vector<size_t> bounds;
    bounds.reserve(disp.size() + 1);
    size_t curIdx = 0;
    for (size_t i = 0; i <= disp.size(); ++i) {
      if (i == disp.size() ||
          (static_cast<unsigned char>(disp[i]) & 0xC0u) != 0x80u) {
        if (i == dispCur) curIdx = bounds.size();
        bounds.push_back(i);
      }
    }
    size_t numCp = bounds.size() - 1;
    size_t lo = curIdx;
    size_t hi = curIdx;
    auto makeSlice = [&](size_t l, size_t r) -> std::string {
      std::string s;
      if (l > 0) s = "..";
      s.append(disp, bounds[l], bounds[r] - bounds[l]);
      return s;
    };
    int rightTarget = availW / 3;
    while (hi < numCp) {
      std::string cand = disp.substr(bounds[lo], bounds[hi + 1] - bounds[lo]);
      if (measurePangoWidth(layout, cand) > rightTarget) break;
      ++hi;
    }
    while (lo > 0) {
      std::string cand = makeSlice(lo - 1, hi);
      if (measurePangoWidth(layout, cand) > availW) break;
      --lo;
    }
    while (hi < numCp) {
      std::string cand = makeSlice(lo, hi + 1);
      if (measurePangoWidth(layout, cand) > availW) break;
      ++hi;
    }
    visStr = makeSlice(lo, hi);
    visCur = (lo > 0 ? 2 : 0) + (dispCur - bounds[lo]);
  }

  bool rtl = !passwordMask &&
             ((rightAlign == 2) ||
              (!value.empty() && neoui_text_is_rtl(value.c_str()) != 0));
  pango_layout_set_auto_dir(layout, TRUE);
  pango_layout_set_width(layout, rtl ? (availW * PANGO_SCALE) : -1);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_alignment(layout, rtl ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
  pango_layout_set_text(layout, visStr.c_str(), static_cast<int>(visStr.size()));

  PangoRectangle ink{}, logical{}, strongPos{};
  pango_layout_get_pixel_extents(layout, &ink, &logical);
  pango_layout_index_to_pos(layout, static_cast<int>(visCur), &strongPos);

  XRectangle clipRect{};
  clipRect.x = static_cast<short>(x - 1);
  clipRect.y = static_cast<short>(y);
  clipRect.width = static_cast<unsigned short>(w + 2);
  clipRect.height = static_cast<unsigned short>(h);
  XSetClipRectangles(dpy, gc, 0, 0, &clipRect, 1, YXBanded);
  XftDrawSetClipRectangles(xftDraw, 0, 0, &clipRect, 1);

  int ty = y + (h - logical.height) / 2;
  pango_xft_render_layout(xftDraw, textCol, layout, x * PANGO_SCALE,
                          ty * PANGO_SCALE);
  if (isFocused) {
    int cH = std::max(10, std::min(h - 2, std::max(logical.height, strongPos.height / PANGO_SCALE)));
    int cx = std::clamp(x + (strongPos.x / PANGO_SCALE), x, x + w - 2);
    int cy = y + (h - cH) / 2;
    XSetForeground(dpy, gc, caretRgb);
    XFillRectangle(dpy, pix, gc, cx, cy, 2, cH);
  }

  XSetClipMask(dpy, gc, static_cast<Pixmap>(0));
  XftDrawSetClip(xftDraw, nullptr);
  pango_layout_set_width(layout, -1);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
}

inline void drawEditableMultiLine(
    Display* dpy, Pixmap pix, GC gc, XftDraw* xftDraw, PangoLayout* layout,
    XftColor* textCol, XftColor* placeholderCol, int x, int y, int w, int h,
    const std::string& value, size_t cursorByte, bool isFocused,
    uint32_t caretRgb, const std::string& placeholder = "",
    const std::string& composingSuffix = "") {
  if (!dpy || !xftDraw || !layout || !textCol || w <= 8 || h <= 8) return;
  if (isFocused) editingFrame() = true;
  size_t clampedCur = clampUtf8Cursor(value, cursorByte);
  if (value.empty() && (!isFocused || composingSuffix.empty())) {
    if (!placeholder.empty() && placeholderCol) {
      bool phRtl = (neoui_i18n_is_rtl() != 0) ||
                   (neoui_text_is_rtl(placeholder.c_str()) != 0);
      pango_layout_set_auto_dir(layout, TRUE);
      pango_layout_set_width(layout, w * PANGO_SCALE);
      pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
      pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
      pango_layout_set_alignment(
          layout, phRtl ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
      pango_layout_set_text(layout, placeholder.c_str(),
                            static_cast<int>(placeholder.size()));
      XRectangle clipRect{};
      clipRect.x = static_cast<short>(x);
      clipRect.y = static_cast<short>(y);
      clipRect.width = static_cast<unsigned short>(w);
      clipRect.height = static_cast<unsigned short>(h);
      XSetClipRectangles(dpy, gc, 0, 0, &clipRect, 1, YXBanded);
      XftDrawSetClipRectangles(xftDraw, 0, 0, &clipRect, 1);
      PangoLayoutIter* it = pango_layout_get_iter(layout);
      if (it) {
        int layoutW = pango_layout_get_width(layout);
        PangoAlignment pAlign = pango_layout_get_alignment(layout);
        do {
          PangoRectangle llog{};
          pango_layout_iter_get_line_extents(it, nullptr, &llog);
          int lBot = (llog.y + llog.height) / PANGO_SCALE;
          int lTop = llog.y / PANGO_SCALE;
          if (lBot <= 0) continue;
          if (lTop >= h) break;
          PangoLayoutLine* pl = pango_layout_iter_get_line_readonly(it);
          int base = pango_layout_iter_get_baseline(it) / PANGO_SCALE;
          int lineX = x;
          if (layoutW > 0 && pAlign == PANGO_ALIGN_RIGHT) {
            lineX = x + std::max(0, (layoutW - llog.width) / PANGO_SCALE);
          }
          pango_xft_render_layout_line(xftDraw, placeholderCol, pl,
                                       lineX * PANGO_SCALE,
                                       (y + base) * PANGO_SCALE);
        } while (pango_layout_iter_next_line(it));
        pango_layout_iter_free(it);
      }
      XSetClipMask(dpy, gc, None);
      XftDrawSetClip(xftDraw, nullptr);
      pango_layout_set_width(layout, -1);
      pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
      pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
    }
    if (isFocused) {
      int ch = 15;
      int cx = (neoui_i18n_is_rtl() != 0) ? (x + w - 2) : x;
      XSetForeground(dpy, gc, caretRgb);
      XFillRectangle(dpy, pix, gc, cx, y + 1, 2, ch);
    }
    return;
  }

  std::string disp = value;
  size_t dispCur = clampedCur;
  if (isFocused && !composingSuffix.empty()) {
    disp.insert(dispCur, composingSuffix);
    dispCur += composingSuffix.size();
  }

  bool valRtl = (!value.empty() && neoui_text_is_rtl(value.c_str()) != 0) ||
                (value.empty() && neoui_i18n_is_rtl() != 0);
  layoutEditableText(layout, disp, w);
  pango_layout_set_alignment(layout, valRtl ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);

  PangoRectangle strongPos{};
  pango_layout_get_cursor_pos(layout, static_cast<int>(dispCur), &strongPos, nullptr);
  int cRelX = strongPos.x / PANGO_SCALE;
  int cRelY = strongPos.y / PANGO_SCALE;
  int cH = std::min(h, std::max(14, strongPos.height / PANGO_SCALE));
  int scrollY = 0;
  if (cRelY + cH > h) scrollY = (cRelY + cH) - h;

  XRectangle clipRect{};
  clipRect.x = static_cast<short>(x);
  clipRect.y = static_cast<short>(y);
  clipRect.width = static_cast<unsigned short>(w);
  clipRect.height = static_cast<unsigned short>(h);
  XSetClipRectangles(dpy, gc, 0, 0, &clipRect, 1, YXBanded);
  XftDrawSetClipRectangles(xftDraw, 0, 0, &clipRect, 1);

  int drawY = y - scrollY;
  PangoLayoutIter* it = pango_layout_get_iter(layout);
  if (it) {
    int layoutW = pango_layout_get_width(layout);
    PangoAlignment pAlign = pango_layout_get_alignment(layout);
    do {
      PangoRectangle llog{};
      pango_layout_iter_get_line_extents(it, nullptr, &llog);
      int lTop = (llog.y / PANGO_SCALE) - scrollY;
      int lBot = ((llog.y + llog.height) / PANGO_SCALE) - scrollY;
      if (lBot <= 0) continue;
      if (lTop >= h) break;
      PangoLayoutLine* pl = pango_layout_iter_get_line_readonly(it);
      int base = pango_layout_iter_get_baseline(it) / PANGO_SCALE;
      int lineX = x;
      if (layoutW > 0 && pAlign == PANGO_ALIGN_RIGHT) {
        lineX = x + std::max(0, (layoutW - llog.width) / PANGO_SCALE);
      }
      pango_xft_render_layout_line(xftDraw, textCol, pl, lineX * PANGO_SCALE,
                                   (drawY + base) * PANGO_SCALE);
    } while (pango_layout_iter_next_line(it));
    pango_layout_iter_free(it);
  }
  if (isFocused) {
    int cx = std::clamp(x + cRelX, x, x + w - 2);
    int cy = std::clamp(drawY + cRelY, y, y + h - cH);
    XSetForeground(dpy, gc, caretRgb);
    XFillRectangle(dpy, pix, gc, cx, cy, 2, cH);
  }

  XSetClipMask(dpy, gc, static_cast<Pixmap>(0));
  XftDrawSetClip(xftDraw, nullptr);
  pango_layout_set_width(layout, -1);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
}

struct PhoneMultiTap {
  std::string text;
  size_t cursor = 0;
  int mode = 0;         // 0=Abc, 1=abc, 2=ABC, 3=123, 4=sym (when allowSym)
  int lastKey = -1;
  int cycleIdx = 0;
  int64_t lastTapMs = 0;
  bool tapActive = false;
  bool allowSym = false;
  bool latinFallback = false;
  bool titleCaseWords = false;
  int layoutIdx = -1;
  int startLayoutIdx = -1;
  uint32_t kbdConfigGen = 0;
  std::string pinyinBuf;
  std::vector<std::string> pinyinCands;
  int pinyinCandIdx = 0;
  bool pinyinComposing = false;

  static int64_t nowMs() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000LL + ts.tv_nsec / 1000000LL;
  }

  static void popUtf8Char(std::string& s) {
    bananarchy::popUtf8Char(s);
  }

  static bool canAppendBytes(const std::string& dst, size_t addLen,
                             size_t maxBytes) {
    return maxBytes == 0 || (dst.size() + addLen <= maxBytes);
  }

  void syncKbdGen() {
    uint32_t gen = neoui_kbd_generation();
    int cnt = std::max(1, neoui_kbd_layout_count());
    if (kbdConfigGen != gen || layoutIdx < 0 || layoutIdx >= cnt ||
        startLayoutIdx < 0 || startLayoutIdx >= cnt) {
      startLayoutIdx = std::clamp(neoui_kbd_active_index(), 0, cnt - 1);
      layoutIdx = startLayoutIdx;
      latinFallback = false;
      kbdConfigGen = gen;
    }
  }

  int effectiveLayoutIdx() const {
    uint32_t gen = neoui_kbd_generation();
    int cnt = std::max(1, neoui_kbd_layout_count());
    if (kbdConfigGen == gen && layoutIdx >= 0 && layoutIdx < cnt) {
      return layoutIdx;
    }
    return std::clamp(neoui_kbd_active_index(), 0, cnt - 1);
  }

  const char* tapCharsFor(int digit0to10, bool upper) const {
    if (mode == 4 && digit0to10 >= 0 && digit0to10 <= 10) {
      return bananarchy::kbd::kSymTapTable[digit0to10];
    }
    if (latinFallback && digit0to10 >= 0 && digit0to10 <= 10) {
      return bananarchy::kbd::kLayouts[0].lower[digit0to10];
    }
    return neoui_kbd_tap_chars_at(effectiveLayoutIdx(), digit0to10,
                                    upper ? 1 : 0);
  }

  void syncCursor(const std::string& dst, bool moveEnd = false) {
    if (moveEnd) cursor = dst.size();
    else cursor = clampUtf8Cursor(dst, cursor);
  }

  void reset(const std::string& initText = "", int initMode = 0) {
    text = initText;
    cursor = text.size();
    mode = initMode;
    lastKey = -1;
    cycleIdx = 0;
    lastTapMs = 0;
    tapActive = false;
    latinFallback = false;
    layoutIdx = -1;
    startLayoutIdx = -1;
    kbdConfigGen = 0;
    syncKbdGen();
    pinyinBuf.clear();
    pinyinCands.clear();
    pinyinCandIdx = 0;
    pinyinComposing = false;
  }

  void commitTap() {
    tapActive = false;
    lastKey = -1;
    cycleIdx = 0;
  }

  bool commitPinyinInto(std::string& dst, size_t maxBytes = 0) {
    cursor = clampUtf8Cursor(dst, cursor);
    if (!pinyinComposing || pinyinBuf.empty()) return false;
    std::string chosen =
        (!pinyinCands.empty() && pinyinCandIdx >= 0 &&
         pinyinCandIdx < static_cast<int>(pinyinCands.size()))
            ? pinyinCands[pinyinCandIdx]
            : pinyinBuf;
    if (canAppendBytes(dst, chosen.size(), maxBytes)) {
      dst.insert(cursor, chosen);
      cursor += chosen.size();
    }
    pinyinBuf.clear();
    pinyinCands.clear();
    pinyinCandIdx = 0;
    pinyinComposing = false;
    tapActive = false;
    lastKey = -1;
    cycleIdx = 0;
    return true;
  }

  bool commitPinyin() { return commitPinyinInto(text); }

  bool moveLeftInto(std::string& dst) {
    if (pinyinComposing && !pinyinBuf.empty() && !pinyinCands.empty()) {
      int n = static_cast<int>(pinyinCands.size());
      pinyinCandIdx = (pinyinCandIdx - 1 + n) % n;
      commitTap();
      return true;
    }
    commitTap();
    return TextCursor::moveLeft(dst, cursor);
  }

  bool moveLeft() { return moveLeftInto(text); }

  bool moveRightInto(std::string& dst) {
    if (pinyinComposing && !pinyinBuf.empty() && !tapActive &&
        !pinyinCands.empty()) {
      int n = static_cast<int>(pinyinCands.size());
      pinyinCandIdx = (pinyinCandIdx + 1) % n;
      return true;
    }
    if (tapActive) {
      commitTap();
      return true;
    }
    return TextCursor::moveRight(dst, cursor);
  }

  bool moveRight() { return moveRightInto(text); }

  bool moveHomeInto(std::string& dst) {
    bool had = tapActive || (pinyinComposing && !pinyinBuf.empty());
    commitPinyinInto(dst);
    commitTap();
    return TextCursor::moveHome(cursor) || had;
  }

  bool moveEndInto(std::string& dst) {
    bool had = tapActive || (pinyinComposing && !pinyinBuf.empty());
    commitPinyinInto(dst);
    commitTap();
    return TextCursor::moveEnd(dst, cursor) || had;
  }

  void cycleLayoutInto(std::string& dst) {
    commitPinyinInto(dst);
    commitTap();
    latinFallback = false;
    neoui_kbd_cycle_layout();
    layoutIdx = -1;
    startLayoutIdx = -1;
    kbdConfigGen = 0;
    syncKbdGen();
  }

  void cycleLayout() { cycleLayoutInto(text); }

  bool checkTimeoutInto(std::string& dst, int64_t timeoutMs = 850) {
    (void)dst;
    if (tapActive && (nowMs() - lastTapMs) >= timeoutMs) {
      syncKbdGen();
      if (neoui_kbd_is_pinyin_at(effectiveLayoutIdx()) && mode != 3 &&
          mode != 4 && !pinyinBuf.empty()) {
        pinyinCands = bananarchy::pinyin::lookupCandidates(pinyinBuf, 24);
        pinyinCandIdx = 0;
        pinyinComposing = true;
      }
      tapActive = false;
      lastKey = -1;
      cycleIdx = 0;
      return true;
    }
    return false;
  }

  bool checkTimeout(int64_t timeoutMs = 850) {
    return checkTimeoutInto(text, timeoutMs);
  }

  void cycleModeInto(std::string& dst) {
    commitPinyinInto(dst);
    tapActive = false;
    lastKey = -1;
    cycleIdx = 0;
    syncKbdGen();
    int n = std::max(1, neoui_kbd_layout_count());
    int start = std::clamp(startLayoutIdx, 0, n - 1);
    int cur = std::clamp(layoutIdx, 0, n - 1);
    const char* lid = neoui_kbd_layout_at(cur);
    const auto* layout = bananarchy::kbd::findLayout(lid ? lid : "us");
    const char* slid = neoui_kbd_layout_at(start);
    const auto* startLay = bananarchy::kbd::findLayout(slid ? slid : "us");

    auto advanceLayoutOr123 = [&]() {
      int nxt = (cur + 1) % n;
      if (n > 1 && nxt != start) {
        layoutIdx = nxt;
        const char* nlid = neoui_kbd_layout_at(nxt);
        const auto* nxtLay = bananarchy::kbd::findLayout(nlid ? nlid : "us");
        mode = (nxtLay->isCased && !nxtLay->isPinyin) ? 0 : 1;
      } else if (n == 1 && (!layout->isCased || layout->isPinyin ||
                            std::strcmp(layout->id, "ru") == 0 ||
                            std::strcmp(layout->id, "ua") == 0)) {
        latinFallback = true;
        mode = 1;
      } else {
        layoutIdx = start;
        mode = 3;
      }
    };

    if (mode == 3) {
      if (allowSym) {
        mode = 4;
      } else {
        latinFallback = false;
        layoutIdx = start;
        mode = (startLay->isCased && !startLay->isPinyin) ? 0 : 1;
      }
    } else if (mode == 4) {
      latinFallback = false;
      layoutIdx = start;
      mode = (startLay->isCased && !startLay->isPinyin) ? 0 : 1;
    } else if (latinFallback) {
      latinFallback = false;
      layoutIdx = start;
      mode = 3;
    } else if (layout->isCased && !layout->isPinyin) {
      if (mode == 0) mode = 1;
      else if (mode == 1) mode = 2;
      else advanceLayoutOr123();
    } else {
      advanceLayoutOr123();
    }
  }

  void cycleMode() { cycleModeInto(text); }

  std::string modeBadge(bool extKbd = false) const {
    if (extKbd) return "[KBD]";
    if (mode == 3) return "[123]";
    if (mode == 4) return "[sym]";
    if (latinFallback) return "[EN:abc]";
    int lidx = effectiveLayoutIdx();
    if (neoui_kbd_is_pinyin_at(lidx)) return "[拼]";
    const char* lid = neoui_kbd_layout_at(lidx);
    if (!lid || std::strcmp(lid, "us") == 0) {
      if (mode == 0) return "[Abc]";
      if (mode == 2) return "[ABC]";
      return "[abc]";
    }
    const auto* l = bananarchy::kbd::findLayout(lid);
    if (!neoui_kbd_is_cased_at(lidx)) {
      return std::string("[") + l->shortBadge + "]";
    }
    return std::string("[") + l->shortBadge + ":" +
           (mode == 0 ? "Abc" : (mode == 2 ? "ABC" : "abc")) + "]";
  }

  void appendUtf8Into(std::string& dst, const std::string& utf8,
                      size_t maxBytes = 0) {
    if (utf8.empty()) return;
    commitPinyinInto(dst, maxBytes);
    commitTap();
    TextCursor::insertAt(dst, cursor, utf8, maxBytes);
  }

  void appendUtf8(const std::string& utf8) { appendUtf8Into(text, utf8); }

  bool backspaceInto(std::string& dst) {
    if (pinyinComposing && !pinyinBuf.empty()) {
      pinyinBuf.pop_back();
      if (pinyinBuf.empty()) {
        pinyinCands.clear();
        pinyinCandIdx = 0;
        pinyinComposing = false;
      } else {
        pinyinCands = bananarchy::pinyin::lookupCandidates(pinyinBuf, 24);
        pinyinCandIdx = 0;
      }
      tapActive = false;
      lastKey = -1;
      return true;
    }
    tapActive = false;
    lastKey = -1;
    cycleIdx = 0;
    return TextCursor::backspaceAt(dst, cursor);
  }

  bool backspace() { return backspaceInto(text); }

  bool deleteForwardInto(std::string& dst) {
    if (pinyinComposing && !pinyinBuf.empty()) {
      pinyinBuf.clear();
      pinyinCands.clear();
      pinyinCandIdx = 0;
      pinyinComposing = false;
      commitTap();
      return true;
    }
    commitTap();
    return TextCursor::deleteAt(dst, cursor);
  }

  bool deleteForward() { return deleteForwardInto(text); }

  bool wantUpperNext(const std::string& prior) const {
    if (latinFallback || !neoui_kbd_is_cased_at(effectiveLayoutIdx()) ||
        mode == 3 || mode == 4) {
      return false;
    }
    if (mode == 2) return true;
    if (mode == 1) return false;
    if (titleCaseWords) {
      return prior.empty() || prior.back() == ' ';
    }
    if (prior.empty()) return true;
    for (size_t i = prior.size(); i > 0; --i) {
      char c = prior[i - 1];
      if (c == ' ') continue;
      return (c == '.' || c == '!' || c == '?' || c == '\n');
    }
    return true;
  }

  bool handleNavWhilePinyinInto(std::string& dst, bool isLeft, bool isRight,
                                bool isOk, size_t maxBytes = 0) {
    if (!pinyinComposing || pinyinBuf.empty()) return false;
    if (isOk) {
      commitPinyinInto(dst, maxBytes);
      return true;
    }
    if (!pinyinCands.empty()) {
      int n = static_cast<int>(pinyinCands.size());
      if (isLeft) {
        pinyinCandIdx = (pinyinCandIdx - 1 + n) % n;
        return true;
      }
      if (isRight) {
        pinyinCandIdx = (pinyinCandIdx + 1) % n;
        return true;
      }
    }
    return false;
  }

  bool handleNavWhilePinyin(bool isLeft, bool isRight, bool isOk) {
    return handleNavWhilePinyinInto(text, isLeft, isRight, isOk);
  }

  void feedKeypadDigitInto(std::string& dst, int digit0to10,
                           size_t maxBytes = 0) {
    syncKbdGen();
    cursor = clampUtf8Cursor(dst, cursor);
    if (mode == 3 && digit0to10 >= 0 && digit0to10 <= 9) {
      commitPinyinInto(dst, maxBytes);
      tapActive = false;
      lastKey = -1;
      TextCursor::insertAt(dst, cursor,
                           std::string(1, static_cast<char>('0' + digit0to10)),
                           maxBytes);
      return;
    }
    if (pinyinComposing && digit0to10 == 0) {
      commitPinyinInto(dst, maxBytes);
      return;
    }
    bool inPinyin = (neoui_kbd_is_pinyin_at(effectiveLayoutIdx()) != 0) &&
                    !latinFallback && (mode != 3) && (mode != 4) &&
                    (digit0to10 >= 2 && digit0to10 <= 9);
    if (!inPinyin && pinyinComposing) {
      commitPinyinInto(dst, maxBytes);
    }
    int64_t now = nowMs();

    if (inPinyin) {
      const char* rawPinTbl =
          (digit0to10 >= 0 && digit0to10 <= 10)
              ? bananarchy::kbd::kLayouts[0].lower[digit0to10]
              : "";
      std::vector<std::string> pinCps =
          bananarchy::kbd::splitUtf8Codepoints(rawPinTbl);
      if (pinCps.empty()) return;
      if (tapActive && lastKey == digit0to10 && (now - lastTapMs) <= 850 &&
          !pinyinBuf.empty()) {
        cycleIdx = (cycleIdx + 1) % static_cast<int>(pinCps.size());
        bananarchy::popUtf8Char(pinyinBuf);
      } else {
        lastKey = digit0to10;
        cycleIdx = 0;
      }
      const std::string& chosen = pinCps[cycleIdx];
      if (chosen.size() == 1 &&
          std::isalpha(static_cast<unsigned char>(chosen[0]))) {
        pinyinBuf += chosen[0];
        pinyinComposing = true;
        tapActive = (pinCps.size() > 1);
        lastTapMs = now;
        pinyinCands = bananarchy::pinyin::lookupCandidates(pinyinBuf, 24);
        pinyinCandIdx = 0;
      } else {
        commitPinyinInto(dst, maxBytes);
        pinyinBuf.clear();
        pinyinCands.clear();
        pinyinCandIdx = 0;
        pinyinComposing = false;
        tapActive = false;
        lastKey = -1;
        cycleIdx = 0;
        TextCursor::insertAt(dst, cursor, chosen, maxBytes);
      }
      return;
    }

    if (tapActive && lastKey == digit0to10 && (now - lastTapMs) <= 850 &&
        cursor > 0) {
      size_t prev = prevUtf8Boundary(dst, cursor);
      std::string prior = dst.substr(0, prev);
      bool u = wantUpperNext(prior);
      std::vector<std::string> cps =
          bananarchy::kbd::splitUtf8Codepoints(tapCharsFor(digit0to10, u));
      if (cps.empty()) return;
      cycleIdx = (cycleIdx + 1) % static_cast<int>(cps.size());
      size_t oldCpLen = cursor - prev;
      if (maxBytes == 0 ||
          (dst.size() - oldCpLen + cps[cycleIdx].size() <= maxBytes)) {
        dst.replace(prev, oldCpLen, cps[cycleIdx]);
        cursor = prev + cps[cycleIdx].size();
      }
    } else {
      bool u = wantUpperNext(dst.substr(0, cursor));
      std::vector<std::string> cps =
          bananarchy::kbd::splitUtf8Codepoints(tapCharsFor(digit0to10, u));
      if (cps.empty()) return;
      lastKey = digit0to10;
      cycleIdx = 0;
      tapActive = true;
      TextCursor::insertAt(dst, cursor, cps[0], maxBytes);
    }
    lastTapMs = now;
  }

  void feedKeypadDigit(int digit0to10) {
    feedKeypadDigitInto(text, digit0to10);
  }

  bool feedXKeyEventInto(std::string& dst, XKeyEvent* ev, XIC xic = nullptr,
                         KeySym* outSym = nullptr, size_t maxBytes = 0) {
    std::string utf8 = neoLookupEventUtf8(ev, xic, outSym);
    if (!utf8.empty()) {
      appendUtf8Into(dst, utf8, maxBytes);
      return true;
    }
    return false;
  }

  bool feedXKeyEvent(XKeyEvent* ev, XIC xic = nullptr, KeySym* outSym = nullptr) {
    return feedXKeyEventInto(text, ev, xic, outSym);
  }

  std::string candidateBarFor(const std::string& dst,
                              const std::string& idleHint = "",
                              bool extKbd = false) const {
    if (pinyinComposing && !pinyinBuf.empty()) {
      std::string bar = modeBadge(extKbd) + " " + pinyinBuf + ":";
      if (pinyinCands.empty()) return bar + " (?)";
      int start = std::max(0, pinyinCandIdx - 2);
      int end = std::min(static_cast<int>(pinyinCands.size()), start + 6);
      for (int i = start; i < end; ++i) {
        if (i == pinyinCandIdx) bar += "[" + pinyinCands[i] + "]";
        else bar += " " + pinyinCands[i] + " ";
      }
      return bar;
    }
    if (tapActive && lastKey >= 0 && lastKey <= 10) {
      size_t cur = clampUtf8Cursor(dst, cursor);
      size_t prev = prevUtf8Boundary(dst, cur);
      std::string prior = dst.substr(0, prev);
      bool u = wantUpperNext(prior);
      const char* tbl = tapCharsFor(lastKey, u);
      return formatMultiTapBarUtf8(modeBadge(extKbd) + " ", tbl, cycleIdx, u,
                                   7, 21);
    }
    return modeBadge(extKbd) + " " +
           (idleHint.empty() ? std::string(neoui_tr("#:Mode | Back:Del"))
                             : idleHint);
  }

  std::string candidateBar(const std::string& idleHint = "",
                           bool extKbd = false) const {
    return candidateBarFor(text, idleHint, extKbd);
  }
};

}  // namespace bananarchy

#endif  // DWM_PLUGINS_PLUGIN_I18N_H
