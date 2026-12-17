// SPDX-License-Identifier: GPL-2.0-only
#ifndef DWM_PLUGINS_IRC_WRAP_H
#define DWM_PLUGINS_IRC_WRAP_H

#include <pango/pango.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <vector>

namespace bananarchy {

inline std::string sanitizeIrcDisplayText(const std::string& raw) {
  std::string out;
  out.reserve(raw.size());
  size_t i = 0;
  const size_t n = raw.size();
  while (i < n) {
    unsigned char b = static_cast<unsigned char>(raw[i]);
    if (b < 0x80) {
      if (b == 0x03) {
        ++i;
        for (int d = 0; d < 2 && i < n &&
                        std::isdigit(static_cast<unsigned char>(raw[i]));
             ++d, ++i) {
        }
        if (i + 1 < n && raw[i] == ',' &&
            std::isdigit(static_cast<unsigned char>(raw[i + 1]))) {
          ++i;
          for (int d = 0; d < 2 && i < n &&
                          std::isdigit(static_cast<unsigned char>(raw[i]));
               ++d, ++i) {
          }
        }
        continue;
      }
      if (b == 0x04) {
        ++i;
        for (int d = 0; d < 6 && i < n &&
                        std::isxdigit(static_cast<unsigned char>(raw[i]));
             ++d, ++i) {
        }
        if (i + 1 < n && raw[i] == ',' &&
            std::isxdigit(static_cast<unsigned char>(raw[i + 1]))) {
          ++i;
          for (int d = 0; d < 6 && i < n &&
                          std::isxdigit(static_cast<unsigned char>(raw[i]));
               ++d, ++i) {
          }
        }
        continue;
      }
      if (b == 0x02 || b == 0x1d || b == 0x1f || b == 0x1e ||
          b == 0x11 || b == 0x16 || b == 0x0f) {
        ++i;
        continue;
      }
      if (b == '\t' || b == '\r' || b == '\n') {
        out.push_back(' ');
        ++i;
        continue;
      }
      if (b < 0x20 || b == 0x7f) {
        ++i;
        continue;
      }
      out.push_back(static_cast<char>(b));
      ++i;
      continue;
    }

    if (b >= 0xc2 && b <= 0xdf && i + 1 < n) {
      unsigned char b1 = static_cast<unsigned char>(raw[i + 1]);
      if ((b1 & 0xc0) == 0x80) {
        out.append(raw, i, 2);
        i += 2;
        continue;
      }
    } else if (b >= 0xe0 && b <= 0xef && i + 2 < n) {
      unsigned char b1 = static_cast<unsigned char>(raw[i + 1]);
      unsigned char b2 = static_cast<unsigned char>(raw[i + 2]);
      if ((b1 & 0xc0) == 0x80 && (b2 & 0xc0) == 0x80 &&
          !(b == 0xe0 && b1 < 0xa0) && !(b == 0xed && b1 > 0x9f)) {
        out.append(raw, i, 3);
        i += 3;
        continue;
      }
    } else if (b >= 0xf0 && b <= 0xf4 && i + 3 < n) {
      unsigned char b1 = static_cast<unsigned char>(raw[i + 1]);
      unsigned char b2 = static_cast<unsigned char>(raw[i + 2]);
      unsigned char b3 = static_cast<unsigned char>(raw[i + 3]);
      if ((b1 & 0xc0) == 0x80 && (b2 & 0xc0) == 0x80 && (b3 & 0xc0) == 0x80 &&
          !(b == 0xf0 && b1 < 0x90) && !(b == 0xf4 && b1 > 0x8f)) {
        out.append(raw, i, 4);
        i += 4;
        continue;
      }
    }
    out.push_back('?');
    ++i;
  }
  return out;
}

inline std::string formatIrcMessageText(const std::string& timeStr,
                                        const std::string& sender,
                                        const std::string& text) {
  std::string cleanTime = sanitizeIrcDisplayText(timeStr);
  std::string cleanSender = sanitizeIrcDisplayText(sender);
  std::string cleanText = sanitizeIrcDisplayText(text);
  if (cleanSender == "*") {
    return cleanTime + " * " + cleanText;
  }
  return cleanTime + " <" + cleanSender + "> " + cleanText;
}

inline std::vector<std::string> wrapIrcMessageWithPango(
    PangoLayout* layout,
    const std::string& text,
    int maxWidthPx,
    int contIndentPx = 8) {
  std::vector<std::string> out;
  if (!layout || maxWidthPx <= 0) {
    out.push_back(text);
    return out;
  }
  int indentPx = std::clamp(contIndentPx, 0, std::max(0, maxWidthPx / 2 - 1));
  pango_layout_set_width(layout, maxWidthPx * PANGO_SCALE);
  pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_indent(layout, -indentPx * PANGO_SCALE);
  pango_layout_set_text(layout, text.c_str(), static_cast<int>(text.size()));

  int lineCount = pango_layout_get_line_count(layout);
  for (int li = 0; li < lineCount; ++li) {
    PangoLayoutLine* pl = pango_layout_get_line_readonly(layout, li);
    if (!pl) continue;
    size_t start = std::min<size_t>(
        text.size(), static_cast<size_t>(std::max(0, pl->start_index)));
    size_t len = std::min<size_t>(
        text.size() - start, static_cast<size_t>(std::max(0, pl->length)));
    std::string seg = text.substr(start, len);
    while (!seg.empty() && (seg.back() == '\r' || seg.back() == '\n' ||
                            (li + 1 < lineCount && seg.back() == ' '))) {
      seg.pop_back();
    }
    out.push_back(std::move(seg));
  }

  pango_layout_set_indent(layout, 0);
  pango_layout_set_width(layout, -1);
  if (out.empty()) {
    out.push_back("");
  }
  return out;
}

inline int computeChatViewport(int totalRows, int maxLines,
                               int& chatScrollBack) {
  int visLines = std::max(1, maxLines);
  chatScrollBack =
      std::clamp(chatScrollBack, 0, std::max(0, totalRows - visLines));
  return std::max(0, totalRows - visLines - chatScrollBack);
}

}  // namespace bananarchy

#endif  // DWM_PLUGINS_IRC_WRAP_H
