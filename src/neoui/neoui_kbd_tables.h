// SPDX-License-Identifier: GPL-2.0-only
// Shared UTF-8 keyboard layout tables, X11 KeySym->UTF-8 converter, and
// ~/.config/bananarchy/keyboard.conf reader shared by libneoui & fcitx5-t9.

#ifndef BANANARCHY_NEOUI_KBD_TABLES_H
#define BANANARCHY_NEOUI_KBD_TABLES_H

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

namespace bananarchy::kbd {

inline constexpr const char* kMultiTapPunct1 =
    ".,-_!?/@:;'\"+=*#$%^&()[]{}<>|\\~`1";
inline constexpr const char* kMultiTapStar =
    "*#+-=_/\\|~`@$%^&()[]{}<>'\".,!?:;";

inline constexpr const char* kSymTapTable[11] = {
  " _0",
  ".,:;!?-_1",
  "\"'`~@#2",
  "()[]{}<>3",
  "+-*/=%4",
  "|&^#$5",
  "_\\/$@6",
  "=<>!~7",
  "();,\"8",
  "{}[]#9",
  kMultiTapStar
};

struct NeoKbdLayout {
  const char* id;
  const char* nativeName;
  const char* xkbLayout;
  const char* shortBadge;
  bool isRtl;
  bool isCased;
  bool isPinyin;
  const char* lower[11];  // 0..9, 10='*'
  const char* upper[11];  // 0..9, 10='*'
};

inline const NeoKbdLayout kLayouts[] = {
  {
    "us", "English (US)", "us", "EN", false, true, false,
    {
      " 0+", kMultiTapPunct1, "abc2", "def3", "ghi4", "jkl5",
      "mno6", "pqrs7", "tuv8", "wxyz9", kMultiTapStar
    },
    {
      " 0+", kMultiTapPunct1, "ABC2", "DEF3", "GHI4", "JKL5",
      "MNO6", "PQRS7", "TUV8", "WXYZ9", kMultiTapStar
    }
  },
  {
    "es", "Español", "es", "ES", false, true, false,
    {
      " 0+", ".,¿¡-_!?/@:;'\"1", "aábc2", "deéf3", "ghií4", "jkl5",
      "mnñoó6", "pqrs7", "tuúüv8", "wxyz9", kMultiTapStar
    },
    {
      " 0+", ".,¿¡-_!?/@:;'\"1", "AÁBC2", "DEÉF3", "GHIÍ4", "JKL5",
      "MNÑOÓ6", "PQRS7", "TUÚÜV8", "WXYZ9", kMultiTapStar
    }
  },
  {
    "de", "Deutsch", "de", "DE", false, true, false,
    {
      " 0+", kMultiTapPunct1, "aäbc2", "def3", "ghi4", "jkl5",
      "mnoö6", "pqrsß7", "tuüv8", "wxyz9", kMultiTapStar
    },
    {
      " 0+", kMultiTapPunct1, "AÄBC2", "DEF3", "GHI4", "JKL5",
      "MNOÖ6", "PQRSß7", "TUÜV8", "WXYZ9", kMultiTapStar
    }
  },
  {
    "fr", "Français", "fr", "FR", false, true, false,
    {
      " 0+", kMultiTapPunct1, "aàâæbcç2", "deéèêëf3", "ghiîï4", "jkl5",
      "mnoôœ6", "pqrs7", "tuùûüv8", "wxyÿz9", kMultiTapStar
    },
    {
      " 0+", kMultiTapPunct1, "AÀÂÆBCÇ2", "DEÉÈÊËF3", "GHIÎÏ4", "JKL5",
      "MNOÔŒ6", "PQRS7", "TUÙÛÜV8", "WXYŸZ9", kMultiTapStar
    }
  },
  {
    "nl", "Nederlands", "nl", "NL", false, true, false,
    {
      " 0+", kMultiTapPunct1, "aábc2", "deéëf3", "ghiï4", "jkl5",
      "mnoóö6", "pqrs7", "tuüv8", "wxyz9", kMultiTapStar
    },
    {
      " 0+", kMultiTapPunct1, "AÁBC2", "DEÉËF3", "GHIÏ4", "JKL5",
      "MNOÓÖ6", "PQRS7", "TUÜV8", "WXYZ9", kMultiTapStar
    }
  },
  {
    "pt", "Português", "pt", "PT", false, true, false,
    {
      " 0+", kMultiTapPunct1, "aáàâãbcç2", "deéêf3", "ghií4", "jkl5",
      "mnoóôõ6", "pqrs7", "tuúv8", "wxyz9", kMultiTapStar
    },
    {
      " 0+", kMultiTapPunct1, "AÁÀÂÃBCÇ2", "DEÉÊF3", "GHIÍ4", "JKL5",
      "MNOÓÔÕ6", "PQRS7", "TUÚV8", "WXYZ9", kMultiTapStar
    }
  },
  {
    "br", "Português (BR)", "br", "BR", false, true, false,
    {
      " 0+", kMultiTapPunct1, "aáàâãbcç2", "deéêf3", "ghií4", "jkl5",
      "mnoóôõ6", "pqrs7", "tuúv8", "wxyz9", kMultiTapStar
    },
    {
      " 0+", kMultiTapPunct1, "AÁÀÂÃBCÇ2", "DEÉÊF3", "GHIÍ4", "JKL5",
      "MNOÓÔÕ6", "PQRS7", "TUÚV8", "WXYZ9", kMultiTapStar
    }
  },
  {
    "ru", "Русский", "ru", "RU", false, true, false,
    {
      " 0+", ".,-_!?/@:;'\"()1", "абвг2", "деёжз3", "ийкл4", "мноп5",
      "рсту6", "фхцч7", "шщъы8", "ьэюя9", kMultiTapStar
    },
    {
      " 0+", ".,-_!?/@:;'\"()1", "АБВГ2", "ДЕЁЖЗ3", "ИЙКЛ4", "МНОП5",
      "РСТУ6", "ФХЦЧ7", "ШЩЪЫ8", "ЬЭЮЯ9", kMultiTapStar
    }
  },
  {
    "ua", "Українська", "ua", "UA", false, true, false,
    {
      " 0+", ".,-_!?/@:;'\"()1", "абвгґ2", "деєжз3", "иіїйкл4", "мноп5",
      "рсту6", "фхцч7", "шщью8", "я9", kMultiTapStar
    },
    {
      " 0+", ".,-_!?/@:;'\"()1", "АБВГҐ2", "ДЕЄЖЗ3", "ИІЇЙКЛ4", "МНОП5",
      "РСТУ6", "ФХЦЧ7", "ШЩЬЮ8", "Я9", kMultiTapStar
    }
  },
  {
    "zh_pinyin", "简体中文 (拼音)", "us", "拼", false, false, true,
    {
      " 0+", kMultiTapPunct1, "abc2", "def3", "ghi4", "jkl5",
      "mno6", "pqrs7", "tuv8", "wxyz9", kMultiTapStar
    },
    {
      " 0+", kMultiTapPunct1, "abc2", "def3", "ghi4", "jkl5",
      "mno6", "pqrs7", "tuv8", "wxyz9", kMultiTapStar
    }
  },
  {
    "ara", "العربية", "ara", "ع", true, false, false,
    {
      " 0+", ".,؟،؛!-_/@:1", "بتثة2", "اأإآء3", "سشصض4", "دذرز5",
      "جحخ6", "نهوىيئؤ7", "فقكلم8", "طظعغ9", kMultiTapStar
    },
    {
      " 0+", ".,؟،؛!-_/@:1", "بتثة2", "اأإآء3", "سشصض4", "دذرز5",
      "جحخ6", "نهوىيئؤ7", "فقكلم8", "طظعغ9", kMultiTapStar
    }
  },
  {
    "il", "עברית", "il", "עב", true, false, false,
    {
      " 0+", ".,!?-_/@:;'\"1", "דהו2", "אבג3", "מםנן4", "יכלך5",
      "זחט6", "רשת7", "צץק8", "סעפף9", kMultiTapStar
    },
    {
      " 0+", ".,!?-_/@:;'\"1", "דהו2", "אבג3", "מםנן4", "יכלך5",
      "זחט6", "רשת7", "צץק8", "סעפף9", kMultiTapStar
    }
  },
  {
    "ir", "فارسی", "ir", "فا", true, false, false,
    {
      " 0+", ".,؟،؛!-_/@:1", "بپتث2", "اآأإء3", "سشصض4", "دذرزژ5",
      "جچحخ6", "نهویئؤ7", "فقکگلم8", "طظعغ9", kMultiTapStar
    },
    {
      " 0+", ".,؟،؛!-_/@:1", "بپتث2", "اآأإء3", "سشصض4", "دذرزژ5",
      "جچحخ6", "نهویئؤ7", "فقکگلم8", "طظعغ9", kMultiTapStar
    }
  }
};

inline constexpr size_t kLayoutCount = sizeof(kLayouts) / sizeof(kLayouts[0]);

inline const NeoKbdLayout* findLayout(const std::string& id) {
  std::string norm = id;
  for (char& c : norm) {
    if (c == '-') c = '_';
    else c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  if (norm == "en" || norm == "en_us") norm = "us";
  else if (norm == "ar") norm = "ara";
  else if (norm == "he" || norm == "iw") norm = "il";
  else if (norm == "fa") norm = "ir";
  else if (norm == "uk" || norm == "uk_ua") norm = "ua";
  else if (norm == "zh" || norm == "zh_cn" || norm == "pinyin") norm = "zh_pinyin";
  else if (norm == "pt_br") norm = "br";
  else if (norm == "pt_pt") norm = "pt";

  for (size_t i = 0; i < kLayoutCount; ++i) {
    if (norm == kLayouts[i].id) return &kLayouts[i];
  }
  return &kLayouts[0];
}

inline std::vector<std::string> splitUtf8Codepoints(const char* s) {
  std::vector<std::string> out;
  if (!s) return out;
  const unsigned char* p = reinterpret_cast<const unsigned char*>(s);
  while (*p) {
    size_t clen = 1;
    if ((*p & 0xE0u) == 0xC0u && (p[1] & 0xC0u) == 0x80u) clen = 2;
    else if ((*p & 0xF0u) == 0xE0u && (p[1] & 0xC0u) == 0x80u &&
             (p[2] & 0xC0u) == 0x80u) clen = 3;
    else if ((*p & 0xF8u) == 0xF0u && (p[1] & 0xC0u) == 0x80u &&
             (p[2] & 0xC0u) == 0x80u && (p[3] & 0xC0u) == 0x80u) clen = 4;
    out.emplace_back(reinterpret_cast<const char*>(p), clen);
    p += clen;
  }
  return out;
}

inline void encodeUtf8Codepoint(uint32_t cp, std::string& out) {
  if (cp == 0 || cp > 0x10FFFFu) return;
  if (cp < 0x80u) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800u) {
    out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp < 0x10000u) {
    out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else {
    out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  }
}

inline std::string keysymToUtf8(uint32_t ks) {
  if (ks == 0) return "";
  std::string out;
  if ((ks >= 0x0020u && ks <= 0x007Eu) || (ks >= 0x00A0u && ks <= 0x00FFu)) {
    encodeUtf8Codepoint(ks, out);
    return out;
  }
  if ((ks & 0xFF000000u) == 0x01000000u) {
    uint32_t cp = ks & 0x00FFFFFFu;
    if (cp >= 0x20u && cp <= 0x10FFFFu) encodeUtf8Codepoint(cp, out);
    return out;
  }
  // X11 Cyrillic keysyms (0x06a1..0x06ff)
  if (ks >= 0x06A1u && ks <= 0x06FFu) {
    static const uint16_t kCyrillic[95] = {
      0x0452,0x0453,0x0451,0x0454,0x0455,0x0456,0x0457,0x0458,
      0x0459,0x045A,0x045B,0x045C,0x0000,0x045E,0x045F,0x2116,
      0x0402,0x0403,0x0401,0x0404,0x0405,0x0406,0x0407,0x0408,
      0x0409,0x040A,0x040B,0x040C,0x0000,0x040E,0x040F,0x044E,
      0x0430,0x0431,0x0446,0x0434,0x0435,0x0444,0x0433,0x0445,
      0x0438,0x0439,0x043A,0x043B,0x043C,0x043D,0x043E,0x043F,
      0x044F,0x0440,0x0441,0x0442,0x0443,0x0436,0x0432,0x044C,
      0x044B,0x0437,0x0448,0x044D,0x0449,0x0447,0x044A,0x042E,
      0x0410,0x0411,0x0426,0x0414,0x0415,0x0424,0x0413,0x0425,
      0x0418,0x0419,0x041A,0x041B,0x041C,0x041D,0x041E,0x041F,
      0x042F,0x0420,0x0421,0x0422,0x0423,0x0416,0x0412,0x042C,
      0x042B,0x0417,0x0428,0x042D,0x0429,0x0427,0x042A
    };
    uint16_t cp = kCyrillic[ks - 0x06A1u];
    if (cp) encodeUtf8Codepoint(cp, out);
    return out;
  }
  // X11 Hebrew keysyms (0x0ce0..0x0cfa)
  if (ks >= 0x0CE0u && ks <= 0x0CFAu) {
    encodeUtf8Codepoint(0x05D0u + (ks - 0x0CE0u), out);
    return out;
  }
  // X11 Arabic keysyms (0x05a0..0x05ff)
  if (ks >= 0x05A0u && ks <= 0x05FFu) {
    uint32_t cp = 0;
    if (ks == 0x05ACu) cp = 0x060Cu;       // ،
    else if (ks == 0x05BBu) cp = 0x061Bu;  // ؛
    else if (ks == 0x05BFu) cp = 0x061Fu;  // ؟
    else if (ks >= 0x05C1u && ks <= 0x05DAu) cp = 0x0621u + (ks - 0x05C1u);
    else if (ks >= 0x05E0u && ks <= 0x05F2u) cp = 0x0640u + (ks - 0x05E0u);
    if (cp) encodeUtf8Codepoint(cp, out);
    return out;
  }
  // Common Latin-2 / European keysyms
  if (ks == 0x01F3u) { encodeUtf8Codepoint(0x0153u, out); return out; } // œ
  if (ks == 0x01E3u) { encodeUtf8Codepoint(0x0152u, out); return out; } // Œ
  if (ks == 0x20ACu) { encodeUtf8Codepoint(0x20ACu, out); return out; } // €
  return out;
}

inline std::string kbdConfigPath() {
  const char* home = std::getenv("HOME");
  if (::access("/tmp/bananarchy_duress_mode", F_OK) == 0) {
    home = "/tmp/duress_home";
  }
  if (!home || !home[0]) home = "/home/user";
  return std::string(home) + "/.config/bananarchy/keyboard.conf";
}

struct KbdConfigState {
  std::vector<std::string> layouts;
  int activeIdx = 0;
  std::string xkbOptions;
  time_t lastMtimeSec = -1;
  long lastMtimeNsec = -1;
  bool loaded = false;

  const NeoKbdLayout* currentLayout() const {
    if (layouts.empty()) return &kLayouts[0];
    int idx = std::clamp(activeIdx, 0, static_cast<int>(layouts.size()) - 1);
    return findLayout(layouts[idx]);
  }

  bool reload(bool force = false) {
    std::string p = kbdConfigPath();
    struct stat st {};
    int sr = ::stat(p.c_str(), &st);
    if (sr != 0) {
      p = "/etc/bananarchy/keyboard.conf";
      sr = ::stat(p.c_str(), &st);
    }
    if (sr == 0) {
      if (!force && loaded &&
          st.st_mtim.tv_sec == lastMtimeSec &&
          st.st_mtim.tv_nsec == lastMtimeNsec) {
        return false;
      }
      lastMtimeSec = st.st_mtim.tv_sec;
      lastMtimeNsec = st.st_mtim.tv_nsec;
    } else if (!force && loaded) {
      return false;
    }

    layouts.clear();
    activeIdx = 0;
    xkbOptions.clear();

    if (sr == 0) {
      if (FILE* fp = std::fopen(p.c_str(), "r")) {
        char line[256];
        while (std::fgets(line, sizeof(line), fp)) {
          char* nl = std::strpbrk(line, "\r\n");
          if (nl) *nl = '\0';
          if (!line[0] || line[0] == '#') continue;
          if (std::strncmp(line, "layouts=", 8) == 0) {
            std::stringstream ss(line + 8);
            std::string tok;
            while (std::getline(ss, tok, ',')) {
              if (!tok.empty()) {
                const NeoKbdLayout* l = findLayout(tok);
                if (std::find(layouts.begin(), layouts.end(), l->id) == layouts.end()) {
                  layouts.push_back(l->id);
                }
              }
            }
          } else if (std::strncmp(line, "active=", 7) == 0) {
            activeIdx = std::atoi(line + 7);
          } else if (std::strncmp(line, "xkb_options=", 12) == 0) {
            xkbOptions = line + 12;
          }
        }
        std::fclose(fp);
      }
    }
    if (layouts.empty()) {
      layouts.push_back("us");
      activeIdx = 0;
    }
    activeIdx = std::clamp(activeIdx, 0, static_cast<int>(layouts.size()) - 1);
    loaded = true;
    return true;
  }

  bool saveActiveIndex(int newIdx) {
    if (layouts.empty()) layouts.push_back("us");
    activeIdx = std::clamp(newIdx, 0, static_cast<int>(layouts.size()) - 1);
    std::string p = kbdConfigPath();
    std::string dir = p.substr(0, p.rfind('/'));
    std::string pdir = dir.substr(0, dir.rfind('/'));
    ::mkdir(pdir.c_str(), 0755);
    ::mkdir(dir.c_str(), 0755);
    FILE* fp = std::fopen(p.c_str(), "w");
    if (!fp) return false;
    std::string joined;
    for (size_t i = 0; i < layouts.size(); ++i) {
      if (i > 0) joined.push_back(',');
      joined += layouts[i];
    }
    std::fprintf(fp, "layouts=%s\nactive=%d\nxkb_options=%s\n",
                 joined.c_str(), activeIdx, xkbOptions.c_str());
    std::fclose(fp);
    struct stat st {};
    if (::stat(p.c_str(), &st) == 0) {
      lastMtimeSec = st.st_mtim.tv_sec;
      lastMtimeNsec = st.st_mtim.tv_nsec;
    }
    return true;
  }
};

}  // namespace bananarchy::kbd

#endif  // BANANARCHY_NEOUI_KBD_TABLES_H
