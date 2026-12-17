// SPDX-License-Identifier: GPL-2.0-only
// vCard (2.1 / 3.0 / 4.0) parser and serializer for Contacts (contacts.so).
#pragma once

#include "phone_data.h"

#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace bananarchy {
namespace vcard {

struct VCardPhone {
  std::string number;
  std::string typeLabel;
};

struct VCardEntry {
  std::string version = "3.0";
  std::string fn;
  std::string nFamily;
  std::string nGiven;
  std::string nAdditional;
  std::vector<VCardPhone> phones;

  std::string displayName() const {
    std::string s = trimStr(fn);
    if (!s.empty()) return s;
    std::string combined;
    auto appendPart = [&](const std::string& p) {
      std::string t = trimStr(p);
      if (!t.empty()) {
        if (!combined.empty()) combined.push_back(' ');
        combined += t;
      }
    };
    appendPart(nGiven);
    appendPart(nAdditional);
    appendPart(nFamily);
    if (!combined.empty()) return combined;
    if (!phones.empty()) return trimStr(phones[0].number);
    return {};
  }
};

inline std::string sanitizeSingleLine(const std::string& raw) {
  std::string out;
  out.reserve(raw.size());
  bool prevSpace = false;
  for (unsigned char ch : raw) {
    if (ch < 0x20 || ch == 0x7f) {
      if (!out.empty() && !prevSpace) {
        out.push_back(' ');
        prevSpace = true;
      }
    } else if (ch == ' ') {
      if (!out.empty() && !prevSpace) {
        out.push_back(' ');
        prevSpace = true;
      }
    } else {
      out.push_back(static_cast<char>(ch));
      prevSpace = false;
    }
  }
  return trimStr(out);
}

inline int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

inline std::string decodeQuotedPrintable(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '=') {
      if (i + 1 < in.size() && in[i + 1] == '\r') {
        i += (i + 2 < in.size() && in[i + 2] == '\n') ? 2 : 1;
        continue;
      }
      if (i + 1 < in.size() && in[i + 1] == '\n') {
        ++i;
        continue;
      }
      if (i + 2 < in.size()) {
        int h1 = hexVal(in[i + 1]);
        int h2 = hexVal(in[i + 2]);
        if (h1 >= 0 && h2 >= 0) {
          out.push_back(static_cast<char>((h1 << 4) | h2));
          i += 2;
          continue;
        }
      }
    }
    out.push_back(in[i]);
  }
  return out;
}

inline std::string unescapeVCardValue(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '\\' && i + 1 < in.size()) {
      char nxt = in[i + 1];
      if (nxt == 'n' || nxt == 'N') {
        out.push_back(' ');
        ++i;
        continue;
      }
      if (nxt == ',' || nxt == ';' || nxt == ':' || nxt == '\\') {
        out.push_back(nxt);
        ++i;
        continue;
      }
    }
    out.push_back(in[i]);
  }
  return out;
}

inline std::vector<std::string> splitSemicolonUnescaped(const std::string& s) {
  std::vector<std::string> parts;
  std::string cur;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\\' && i + 1 < s.size()) {
      cur.push_back(s[i]);
      cur.push_back(s[i + 1]);
      ++i;
    } else if (s[i] == ';') {
      parts.push_back(unescapeVCardValue(cur));
      cur.clear();
    } else {
      cur.push_back(s[i]);
    }
  }
  parts.push_back(unescapeVCardValue(cur));
  return parts;
}

inline std::string extractTelTypeLabel(const std::string& upperParams) {
  if (upperParams.find("CELL") != std::string::npos ||
      upperParams.find("MOBILE") != std::string::npos) {
    return "Mobile";
  }
  if (upperParams.find("WORK") != std::string::npos) return "Work";
  if (upperParams.find("HOME") != std::string::npos) return "Home";
  if (upperParams.find("FAX") != std::string::npos) return "Fax";
  if (upperParams.find("PAGER") != std::string::npos) return "Pager";
  return "";
}

inline std::vector<std::string> unfoldVcfLines(const std::string& content) {
  std::vector<std::string> rawLines;
  size_t pos = 0;
  while (pos < content.size()) {
    size_t eol = content.find_first_of("\r\n", pos);
    if (eol == std::string::npos) {
      rawLines.push_back(content.substr(pos));
      break;
    }
    rawLines.push_back(content.substr(pos, eol - pos));
    if (content[eol] == '\r' && eol + 1 < content.size() && content[eol + 1] == '\n') {
      pos = eol + 2;
    } else {
      pos = eol + 1;
    }
  }

  std::vector<std::string> unfolded;
  bool prevQuotedPrintable = false;
  bool prevQpSoftBreak = false;
  for (const std::string& raw : rawLines) {
    if (raw.empty()) {
      prevQuotedPrintable = false;
      prevQpSoftBreak = false;
      continue;
    }
    if (prevQpSoftBreak && !unfolded.empty()) {
      if (!unfolded.back().empty() && unfolded.back().back() == '=') {
        unfolded.back().pop_back();
      }
      unfolded.back() += raw;
      prevQpSoftBreak = (!raw.empty() && raw.back() == '=');
      continue;
    }
    if ((raw[0] == ' ' || raw[0] == '\t') && !unfolded.empty()) {
      unfolded.back() += raw.substr(1);
      if (prevQuotedPrintable) {
        prevQpSoftBreak = (!unfolded.back().empty() && unfolded.back().back() == '=');
      }
      continue;
    }
    unfolded.push_back(raw);
    size_t colon = raw.find(':');
    std::string head = (colon == std::string::npos) ? raw : raw.substr(0, colon);
    std::string upperHead;
    upperHead.reserve(head.size());
    for (char c : head) {
      upperHead.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    prevQuotedPrintable = (upperHead.find("QUOTED-PRINTABLE") != std::string::npos);
    prevQpSoftBreak = prevQuotedPrintable && !raw.empty() && raw.back() == '=';
  }
  return unfolded;
}

inline std::vector<VCardEntry> parseVcfString(const std::string& content) {
  std::vector<VCardEntry> cards;
  VCardEntry current;
  bool inCard = false;

  auto flushCard = [&]() {
    if (!inCard) return;
    if (!current.phones.empty()) {
      cards.push_back(current);
    }
    current = VCardEntry{};
    inCard = false;
  };

  for (const std::string& line : unfoldVcfLines(content)) {
    size_t colon = line.find(':');
    if (colon == std::string::npos) continue;

    std::string header = line.substr(0, colon);
    std::string value = line.substr(colon + 1);

    size_t semi = header.find(';');
    std::string prop = (semi == std::string::npos) ? header : header.substr(0, semi);
    std::string params = (semi == std::string::npos) ? "" : header.substr(semi + 1);

    // Strip RFC 6350 property group prefixes such as "item1.TEL"
    size_t dot = prop.rfind('.');
    if (dot != std::string::npos) {
      prop = prop.substr(dot + 1);
    }

    std::string propUpper;
    propUpper.reserve(prop.size());
    for (char c : prop) {
      propUpper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    std::string paramsUpper;
    paramsUpper.reserve(params.size());
    for (char c : params) {
      paramsUpper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }

    if (propUpper == "BEGIN" && toLowerStr(trimStr(value)) == "vcard") {
      flushCard();
      current = VCardEntry{};
      inCard = true;
      continue;
    }
    if (propUpper == "END" && toLowerStr(trimStr(value)) == "vcard") {
      flushCard();
      continue;
    }
    if (!inCard) continue;

    if (paramsUpper.find("QUOTED-PRINTABLE") != std::string::npos) {
      value = decodeQuotedPrintable(value);
    }

    if (propUpper == "VERSION") {
      current.version = trimStr(value);
    } else if (propUpper == "FN") {
      std::string cleaned = sanitizeSingleLine(unescapeVCardValue(value));
      if (!cleaned.empty()) {
        current.fn = cleaned;
      }
    } else if (propUpper == "N") {
      auto parts = splitSemicolonUnescaped(value);
      if (parts.size() >= 1 && current.nFamily.empty()) {
        current.nFamily = sanitizeSingleLine(parts[0]);
      }
      if (parts.size() >= 2 && current.nGiven.empty()) {
        current.nGiven = sanitizeSingleLine(parts[1]);
      }
      if (parts.size() >= 3 && current.nAdditional.empty()) {
        current.nAdditional = sanitizeSingleLine(parts[2]);
      }
    } else if (propUpper == "TEL") {
      std::string rawNum = trimStr(unescapeVCardValue(value));
      if (rawNum.size() >= 4 && toLowerStr(rawNum.substr(0, 4)) == "tel:") {
        rawNum = trimStr(rawNum.substr(4));
      }
      size_t semiExt = rawNum.find(';');
      if (semiExt != std::string::npos) {
        rawNum = trimStr(rawNum.substr(0, semiExt));
      }
      std::string norm = normalizePhone(rawNum);
      if (!norm.empty()) {
        VCardPhone vp;
        vp.number = norm;
        vp.typeLabel = extractTelTypeLabel(paramsUpper);
        bool dupNorm = false;
        for (const auto& ex : current.phones) {
          if (ex.number == vp.number) {
            dupNorm = true;
            break;
          }
        }
        if (!dupNorm) {
          current.phones.push_back(vp);
        }
      }
    }
  }
  flushCard();
  return cards;
}

inline bool parseVcfFile(const std::string& path,
                         std::vector<VCardEntry>& outCards,
                         std::string* errOut = nullptr) {
  outCards.clear();
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    if (errOut) *errOut = "Cannot open vCard file";
    return false;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  outCards = parseVcfString(ss.str());
  return true;
}

inline std::vector<std::pair<std::string, std::string>> flattenVCardContacts(
    const std::vector<VCardEntry>& cards) {
  std::vector<std::pair<std::string, std::string>> items;
  for (const auto& card : cards) {
    if (card.phones.empty()) continue;
    std::string baseName = card.displayName();
    if (baseName.empty()) baseName = card.phones[0].number;
    if (card.phones.size() == 1) {
      items.push_back({card.phones[0].number, baseName});
      continue;
    }
    for (size_t i = 0; i < card.phones.size(); ++i) {
      std::string nm = baseName;
      if (!card.phones[i].typeLabel.empty()) {
        nm += " (" + card.phones[i].typeLabel + ")";
      } else {
        nm += " (" + std::to_string(i + 1) + ")";
      }
      items.push_back({card.phones[i].number, nm});
    }
  }
  return items;
}

inline std::string escapeVCardText(const std::string& raw) {
  std::string clean = sanitizeSingleLine(raw);
  std::string out;
  out.reserve(clean.size() + 8);
  for (char c : clean) {
    if (c == '\\' || c == ',' || c == ';') {
      out.push_back('\\');
    }
    out.push_back(c);
  }
  return out;
}

inline std::string serializeVcfContacts(const std::vector<ContactEntry>& contacts) {
  std::ostringstream out;
  for (const auto& c : contacts) {
    std::string num = normalizePhone(c.number);
    if (num.empty()) num = trimStr(c.number);
    if (num.empty()) continue;
    std::string name = sanitizeSingleLine(c.name.empty() ? num : c.name);
    std::string esc = escapeVCardText(name);

    std::string given = name;
    std::string family;
    size_t sp = name.rfind(' ');
    if (sp != std::string::npos && sp > 0 && sp + 1 < name.size()) {
      given = trimStr(name.substr(0, sp));
      family = trimStr(name.substr(sp + 1));
    }

    out << "BEGIN:VCARD\r\n"
        << "VERSION:3.0\r\n"
        << "FN:" << esc << "\r\n"
        << "N:" << escapeVCardText(family) << ";" << escapeVCardText(given) << ";;;\r\n"
        << "TEL;TYPE=CELL:" << num << "\r\n"
        << "END:VCARD\r\n";
  }
  return out.str();
}

inline bool writeVcfFileAtomic(const std::string& path,
                               const std::vector<ContactEntry>& contacts,
                               std::string* errOut = nullptr) {
  ContactBook::ensureParentDir(path);
  std::string payload = serializeVcfContacts(contacts);
  std::string tmpPath = path + ".tmp." + std::to_string(::getpid());
  {
    std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      if (errOut) *errOut = "Cannot write temporary file";
      return false;
    }
    out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    out.flush();
    if (!out.good()) {
      out.close();
      ::unlink(tmpPath.c_str());
      if (errOut) *errOut = "Write error saving vCard";
      return false;
    }
  }
  if (::rename(tmpPath.c_str(), path.c_str()) != 0) {
    ::unlink(tmpPath.c_str());
    if (errOut) *errOut = "Rename failed saving vCard";
    return false;
  }
  return true;
}

}  // namespace vcard
}  // namespace bananarchy
