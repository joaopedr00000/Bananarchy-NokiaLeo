// SPDX-License-Identifier: CC0-1.0 OR GPL-2.0-only
// scoundrel.cpp - Native 240x320 X11/NeoUI port of the Scoundrel roguelike
// solitaire card game for Bananarchy Linux.
// Based on the official Scoundrel ruleset (Zach Gage & Kurt Bieg, 2011) and
// the C89/Game Boy ports by Luxferre (2026).

#include <neoui.h>

#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/XF86keysym.h>
#ifndef _EVDEVK
#define _EVDEVK(_v) (0x10081000 + (_v))
#endif

#include <algorithm>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <poll.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

using namespace bananarchy;

namespace {

volatile sig_atomic_t gRunning = 1;
volatile sig_atomic_t gReloadTheme = 0;

void handleTerm(int) {
  gRunning = 0;
}

void handleUsr1(int) {
  gReloadTheme = 1;
}

bool isDuressActive() {
  return ::access("/tmp/bananarchy_duress_mode", F_OK) == 0;
}

std::string getScoreFilePath() {
  if (isDuressActive()) {
    ::mkdir("/tmp/duress_home", 0700);
    ::mkdir("/tmp/duress_home/.local", 0700);
    ::mkdir("/tmp/duress_home/.local/share", 0700);
    return "/tmp/duress_home/.local/share/scoundrel_scores.txt";
  }
  const char* home = std::getenv("HOME");
  std::string base = (home && home[0]) ? home : "/home/user";
  std::string localDir = base + "/.local";
  std::string shareDir = localDir + "/share";
  ::mkdir(localDir.c_str(), 0755);
  ::mkdir(shareDir.c_str(), 0755);
  return shareDir + "/scoundrel_scores.txt";
}

struct SavedStats {
  int bestScore = -208;
  int gamesPlayed = 0;
  int gamesWon = 0;
};

SavedStats loadStats() {
  SavedStats st;
  std::ifstream in(getScoreFilePath());
  if (in.is_open()) {
    in >> st.bestScore >> st.gamesPlayed >> st.gamesWon;
  }
  return st;
}

void saveStats(const SavedStats& st) {
  std::ofstream out(getScoreFilePath(), std::ios::trunc);
  if (out.is_open()) {
    out << st.bestScore << " " << st.gamesPlayed << " " << st.gamesWon << "\n";
  }
}

enum class CardType {
  Empty = 0,
  MonsterSpade,
  MonsterClub,
  WeaponDiamond,
  PotionHeart
};

struct CardInfo {
  CardType type = CardType::Empty;
  int level = 0;
  std::string rankStr;
};

// Deck encoding matching Luxferre's scoundrel.c:
//   0        : empty
//   1 .. 13  : Monster (Spades, level = code + 1 -> 2..14)
//   14 .. 22 : Weapon  (Diamonds, level = code - 12 -> 2..10)
//   23 .. 31 : Potion  (Hearts, level = code - 21 -> 2..10)
//   32 .. 44 : Monster (Clubs, level = code - 30 -> 2..14)
CardInfo decodeCard(int code) {
  CardInfo info;
  if (code <= 0) {
    return info;
  }
  if (code >= 1 && code <= 13) {
    info.type = CardType::MonsterSpade;
    info.level = code + 1;
  } else if (code >= 14 && code <= 22) {
    info.type = CardType::WeaponDiamond;
    info.level = code - 12;
  } else if (code >= 23 && code <= 31) {
    info.type = CardType::PotionHeart;
    info.level = code - 21;
  } else if (code >= 32 && code <= 44) {
    info.type = CardType::MonsterClub;
    info.level = code - 30;
  }
  switch (info.level) {
    case 11: info.rankStr = "J"; break;
    case 12: info.rankStr = "Q"; break;
    case 13: info.rankStr = "K"; break;
    case 14: info.rankStr = "A"; break;
    default: info.rankStr = std::to_string(info.level); break;
  }
  return info;
}

const char* monsterNameForLevel(int level) {
  switch (level) {
    case 2: return "Rat";
    case 3: return "Bat";
    case 4: return "Kobold";
    case 5: return "Goblin";
    case 6: return "Skeleton";
    case 7: return "Orc";
    case 8: return "Bandit";
    case 9: return "Wraith";
    case 10: return "Gargoyle";
    case 11: return "Troll (J)";
    case 12: return "Vampire (Q)";
    case 13: return "Lich (K)";
    case 14: return "Dragon (A)";
    default: return "Monster";
  }
}

const char* weaponNameForLevel(int level) {
  switch (level) {
    case 2: return "Dagger";
    case 3: return "Shortsword";
    case 4: return "Mace";
    case 5: return "Scimitar";
    case 6: return "Broadsword";
    case 7: return "Warhammer";
    case 8: return "Halberd";
    case 9: return "Greatsword";
    case 10: return "Runeblade";
    default: return "Weapon";
  }
}

const char* winRankForScore(int score) {
  if (score > 29) return "God";
  if (score > 24) return "Legend";
  if (score > 19) return "Epic";
  if (score > 9) return "Master";
  return "Survivor";
}

enum class UiModal {
  Idle = 0,
  WeaponPrompt,
  RulesHelp,
  QuitConfirm,
  GameOver
};

class ScoundrelGame {
 public:
  int deck[44] {};
  int room[4] {};
  int deckIdx = 0;
  int hp = 20;
  int weapon = 0;
  int durability = 0;
  bool canRun = true;
  int engaged = 0;
  bool potionDrank = false;
  int lastPotionVal = 0;
  int roomsCleared = 0;
  int score = -208;
  bool lastRoom = false;
  bool lastRoomClr = false;
  bool wonGame = false;

  int selectedSlot = 0;
  int pendingMonsterSlot = -1;
  int pendingMonsterLevel = 0;
  int weaponChoiceIdx = 0; // 0 = Use Weapon, 1 = Barehanded
  int menuChoiceIdx = 0;   // 0 = Resume, 1 = New Game, 2 = Rules, 3 = Quit
  UiModal modal = UiModal::Idle;
  std::string statusLine1;
  std::string statusLine2;
  SavedStats stats;

  ScoundrelGame() {
    seedRng();
    stats = loadStats();
    startNewGame();
  }

  void seedRng() {
    unsigned int seed = static_cast<unsigned int>(std::time(nullptr)) ^
                        static_cast<unsigned int>(::getpid());
    std::FILE* urnd = std::fopen("/dev/urandom", "rb");
    if (urnd) {
      (void)std::fread(&seed, sizeof(seed), 1, urnd);
      std::fclose(urnd);
    }
    std::srand(seed);
  }

  static void shuffleArray(int* arr, int n) {
    if (n > 1) {
      for (int i = n - 1; i > 0; --i) {
        int j = std::rand() % (i + 1);
        int tmp = arr[j];
        arr[j] = arr[i];
        arr[i] = tmp;
      }
    }
  }

  int remainingDeckCards() const {
    int count = 0;
    for (int i = 0; i < 44; ++i) {
      if (deck[i] != 0) {
        ++count;
      }
    }
    return count;
  }

  int remainingRoomCards() const {
    int count = 0;
    for (int i = 0; i < 4; ++i) {
      if (room[i] != 0) {
        ++count;
      }
    }
    return count;
  }

  void ensureValidSelection() {
    if (selectedSlot >= 0 && selectedSlot < 4 && room[selectedSlot] != 0) {
      return;
    }
    for (int i = 0; i < 4; ++i) {
      if (room[i] != 0) {
        selectedSlot = i;
        return;
      }
    }
    selectedSlot = 0;
  }

  void dealRoomIfNeeded() {
    if (!engaged) {
      for (int i = 0; i < 4; ++i) {
        if (!room[i]) {
          if (deckIdx >= 44 || deck[deckIdx] == 0) {
            lastRoom = true;
            canRun = false;
          } else {
            room[i] = deck[deckIdx];
            deck[deckIdx] = 0;
            ++deckIdx;
            if (deckIdx >= 44 || deck[deckIdx] == 0) {
              lastRoom = true;
              canRun = false;
            }
          }
        }
      }
    }
    ensureValidSelection();
  }

  void startNewGame() {
    deckIdx = 0;
    for (int i = 0; i < 13; ++i) {
      deck[i] = i + 1;       // Spades Monsters (2..14)
      deck[i + 13] = i + 32; // Clubs Monsters (2..14)
    }
    for (int i = 26; i < 44; ++i) {
      deck[i] = i - 12;      // 14..22 Weapons (2..10), 23..31 Potions (2..10)
    }
    shuffleArray(deck, 44);

    hp = 20;
    weapon = 0;
    durability = 0;
    canRun = true;
    engaged = 0;
    potionDrank = false;
    lastPotionVal = 0;
    roomsCleared = 0;
    score = -208;
    lastRoom = false;
    lastRoomClr = false;
    wonGame = false;
    modal = UiModal::Idle;
    pendingMonsterSlot = -1;
    pendingMonsterLevel = 0;
    for (int i = 0; i < 4; ++i) {
      room[i] = 0;
    }
    dealRoomIfNeeded();
    statusLine1 = "Pick 3 of 4 room cards.";
    statusLine2 = "1-4/OK:Play *:Run #:Help";
  }

  void finishGame(bool won) {
    wonGame = won;
    if (won && hp > 0) {
      score = hp;
      if (hp == 20) {
        score += lastPotionVal;
      }
    }
    stats.gamesPlayed++;
    if (won) {
      stats.gamesWon++;
    }
    if (stats.gamesPlayed == 1 || score > stats.bestScore) {
      stats.bestScore = score;
    }
    saveStats(stats);
    modal = UiModal::GameOver;
  }

  void checkRoomAdvance() {
    int roomSum = 0;
    for (int i = 0; i < 4; ++i) {
      roomSum += room[i];
    }
    if (hp <= 0) {
      finishGame(false);
      return;
    }
    if (roomSum == 0) {
      if (lastRoom) {
        lastRoomClr = true;
        finishGame(true);
        return;
      }
      engaged = 0;
      potionDrank = false;
      canRun = true;
      ++roomsCleared;
      statusLine2 = "Room cleared! Deeper...";
      dealRoomIfNeeded();
    } else if (!lastRoom && engaged == 3) {
      engaged = 0;
      potionDrank = false;
      canRun = true;
      ++roomsCleared;
      statusLine2 = "Room cleared! 1 card kept";
      dealRoomIfNeeded();
    } else {
      ensureValidSelection();
    }
  }

  void resolveMonsterCombat(int slot, int val, bool useWeapon) {
    room[slot] = 0;
    ++engaged;
    canRun = false;

    int healthLost = val;
    if (useWeapon && weapon > 0 && val <= durability) {
      int diff = val - weapon;
      if (diff < 0) diff = 0;
      healthLost = diff;
      durability = val - 1;
      if (durability < 2) {
        statusLine2 = "Weapon broke after hit!";
        durability = 0;
        weapon = 0;
      } else {
        statusLine2 = "Weapon Max Lv now " + std::to_string(durability) + ".";
      }
    } else {
      statusLine2 = "Barehanded (-" + std::to_string(healthLost) + " HP).";
    }

    hp -= healthLost;
    if (hp < 0) hp = 0;
    score += val;
    statusLine1 = std::string("Slain ") + monsterNameForLevel(val) +
                  ": -" + std::to_string(healthLost) + " HP";
    checkRoomAdvance();
  }

  void playSlot(int slot) {
    if (slot < 0 || slot >= 4 || room[slot] == 0) {
      statusLine2 = "Empty card slot!";
      return;
    }
    selectedSlot = slot;
    CardInfo ci = decodeCard(room[slot]);

    if (ci.type == CardType::MonsterSpade || ci.type == CardType::MonsterClub) {
      if (weapon > 0 && ci.level <= durability) {
        pendingMonsterSlot = slot;
        pendingMonsterLevel = ci.level;
        weaponChoiceIdx = 0;
        modal = UiModal::WeaponPrompt;
        return;
      }
      resolveMonsterCombat(slot, ci.level, false);
    } else if (ci.type == CardType::WeaponDiamond) {
      room[slot] = 0;
      ++engaged;
      canRun = false;
      weapon = ci.level;
      durability = 14;
      statusLine1 = std::string("Equipped ") + weaponNameForLevel(weapon) +
                    " (+" + std::to_string(weapon) + ")";
      statusLine2 = "Weapon Max Lv reset: 14.";
      checkRoomAdvance();
    } else if (ci.type == CardType::PotionHeart) {
      room[slot] = 0;
      ++engaged;
      canRun = false;
      if (potionDrank) {
        statusLine1 = "Potion wasted (max 1/rm)";
        statusLine2 = "Already healed this room";
      } else {
        potionDrank = true;
        int prevHp = hp;
        hp += ci.level;
        if (hp > 20) hp = 20;
        if (deckIdx >= 44 || deck[deckIdx] == 0) {
          lastPotionVal = ci.level;
        }
        statusLine1 = "Potion +" + std::to_string(hp - prevHp) +
                      " HP (Lv." + std::to_string(ci.level) + ")";
        statusLine2 = "Health is now " + std::to_string(hp) + "/20 HP.";
      }
      checkRoomAdvance();
    }
  }

  void runFromRoom() {
    if (!canRun || engaged > 0 || lastRoom) {
      if (lastRoom) {
        statusLine2 = "No running in last room!";
      } else if (engaged > 0) {
        statusLine2 = "Can't run mid-room!";
      } else {
        statusLine2 = "Can't run 2x in a row!";
      }
      return;
    }

    int tempDeck[44] {};
    int tIdx = 0;
    for (int i = 0; i < 44; ++i) {
      if (deck[i] != 0) {
        tempDeck[tIdx++] = deck[i];
      }
    }
    shuffleArray(room, 4);
    for (int i = 0; i < 4; ++i) {
      if (room[i] != 0) {
        tempDeck[tIdx++] = room[i];
        room[i] = 0;
      }
    }
    std::memset(deck, 0, sizeof(deck));
    for (int i = 0; i < tIdx; ++i) {
      deck[i] = tempDeck[i];
    }

    deckIdx = 0;
    canRun = false;
    engaged = 0;
    lastRoom = false;
    dealRoomIfNeeded();
    statusLine1 = "Fled! 4 cards -> bottom.";
    statusLine2 = "Clear room to run again.";
  }
};

void drawSuitSymbol(Display* dpy, Drawable d, GC gc, CardType type, int cx, int cy, int r) {
  if (type == CardType::WeaponDiamond) {
    XPoint pts[4] = {
      {static_cast<short>(cx), static_cast<short>(cy - r)},
      {static_cast<short>(cx + r), static_cast<short>(cy)},
      {static_cast<short>(cx), static_cast<short>(cy + r)},
      {static_cast<short>(cx - r), static_cast<short>(cy)}
    };
    XFillPolygon(dpy, d, gc, pts, 4, Convex, CoordModeOrigin);
  } else if (type == CardType::PotionHeart) {
    int hr = std::max(2, r / 2);
    XFillArc(dpy, d, gc, cx - r, cy - r + 1, r, r, 0, 360 * 64);
    XFillArc(dpy, d, gc, cx, cy - r + 1, r, r, 0, 360 * 64);
    XPoint pts[3] = {
      {static_cast<short>(cx - r), static_cast<short>(cy - hr + 2)},
      {static_cast<short>(cx + r), static_cast<short>(cy - hr + 2)},
      {static_cast<short>(cx), static_cast<short>(cy + r)}
    };
    XFillPolygon(dpy, d, gc, pts, 3, Convex, CoordModeOrigin);
  } else if (type == CardType::MonsterSpade) {
    XPoint pts[3] = {
      {static_cast<short>(cx), static_cast<short>(cy - r)},
      {static_cast<short>(cx - r), static_cast<short>(cy + 1)},
      {static_cast<short>(cx + r), static_cast<short>(cy + 1)}
    };
    XFillPolygon(dpy, d, gc, pts, 3, Convex, CoordModeOrigin);
    XFillArc(dpy, d, gc, cx - r, cy - 2, r, r - 1, 0, 360 * 64);
    XFillArc(dpy, d, gc, cx, cy - 2, r, r - 1, 0, 360 * 64);
    XFillRectangle(dpy, d, gc, cx - 2, cy + 2, 4, r - 1);
  } else if (type == CardType::MonsterClub) {
    int cr = std::max(3, (r * 3) / 5);
    XFillArc(dpy, d, gc, cx - cr, cy - r, cr * 2, cr * 2, 0, 360 * 64);
    XFillArc(dpy, d, gc, cx - r, cy - 2, cr * 2, cr * 2, 0, 360 * 64);
    XFillArc(dpy, d, gc, cx + r - cr * 2, cy - 2, cr * 2, cr * 2, 0, 360 * 64);
    XFillRectangle(dpy, d, gc, cx - 2, cy + 1, 4, r);
  }
}

void drawCardIllustration(Display* dpy, Drawable d, GC gc, const PluginTheme& theme,
                          const CardInfo& ci, int x, int y, int w, int h) {
  int cx = x + w / 2;
  int cy = y + h / 2;
  if (ci.type == CardType::MonsterSpade || ci.type == CardType::MonsterClub) {
    // Stylized monster skull / helm emblem
    XSetForeground(dpy, gc, theme.spec.danger);
    XFillArc(dpy, d, gc, cx - 12, cy - 13, 24, 20, 0, 360 * 64);
    XFillRectangle(dpy, d, gc, cx - 8, cy + 1, 16, 8);
    // Horns for high-level monsters (J/Q/K/A)
    if (ci.level >= 11) {
      XPoint lHorn[3] = {
        {static_cast<short>(cx - 10), static_cast<short>(cy - 8)},
        {static_cast<short>(cx - 18), static_cast<short>(cy - 16)},
        {static_cast<short>(cx - 6), static_cast<short>(cy - 12)}
      };
      XPoint rHorn[3] = {
        {static_cast<short>(cx + 10), static_cast<short>(cy - 8)},
        {static_cast<short>(cx + 18), static_cast<short>(cy - 16)},
        {static_cast<short>(cx + 6), static_cast<short>(cy - 12)}
      };
      XFillPolygon(dpy, d, gc, lHorn, 3, Convex, CoordModeOrigin);
      XFillPolygon(dpy, d, gc, rHorn, 3, Convex, CoordModeOrigin);
    }
    // Eyes and jaw teeth
    XSetForeground(dpy, gc, theme.spec.bgMain);
    XFillRectangle(dpy, d, gc, cx - 7, cy - 5, 5, 4);
    XFillRectangle(dpy, d, gc, cx + 2, cy - 5, 5, 4);
    XDrawLine(dpy, d, gc, cx - 4, cy + 4, cx - 4, cy + 8);
    XDrawLine(dpy, d, gc, cx, cy + 4, cx, cy + 8);
    XDrawLine(dpy, d, gc, cx + 4, cy + 4, cx + 4, cy + 8);
  } else if (ci.type == CardType::WeaponDiamond) {
    // Stylized crossed sword / blade emblem
    XSetForeground(dpy, gc, theme.spec.info);
    XPoint blade[4] = {
      {static_cast<short>(cx), static_cast<short>(cy - 15)},
      {static_cast<short>(cx + 5), static_cast<short>(cy - 8)},
      {static_cast<short>(cx + 3), static_cast<short>(cy + 5)},
      {static_cast<short>(cx - 3), static_cast<short>(cy + 5)}
    };
    XFillPolygon(dpy, d, gc, blade, 4, Convex, CoordModeOrigin);
    XSetForeground(dpy, gc, theme.spec.warning);
    XFillRectangle(dpy, d, gc, cx - 10, cy + 5, 20, 3);
    XFillRectangle(dpy, d, gc, cx - 2, cy + 8, 4, 6);
    XFillArc(dpy, d, gc, cx - 4, cy + 12, 8, 5, 0, 360 * 64);
  } else if (ci.type == CardType::PotionHeart) {
    // Stylized healing potion flask
    XSetForeground(dpy, gc, theme.spec.fgMain);
    XFillRectangle(dpy, d, gc, cx - 4, cy - 15, 8, 4);
    XFillRectangle(dpy, d, gc, cx - 3, cy - 11, 6, 4);
    XSetForeground(dpy, gc, theme.spec.success);
    XFillArc(dpy, d, gc, cx - 12, cy - 7, 24, 22, 0, 360 * 64);
    // Plus cross inside flask
    XSetForeground(dpy, gc, theme.spec.bgMain);
    XFillRectangle(dpy, d, gc, cx - 2, cy - 1, 4, 10);
    XFillRectangle(dpy, d, gc, cx - 5, cy + 2, 10, 4);
  }
}

}  // namespace

int main() {
  struct sigaction sa {};
  sa.sa_handler = handleTerm;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, nullptr);
  sigaction(SIGINT, &sa, nullptr);

  struct sigaction saUsr1 {};
  saUsr1.sa_handler = handleUsr1;
  sigemptyset(&saUsr1.sa_mask);
  sigaction(SIGUSR1, &saUsr1, nullptr);

  NeoWindow neo;
  if (!neo.create("scoundrel", "Scoundrel", "Scoundrel",
                  0, 24, 240, 296, true)) {
    return 1;
  }

  Display* dpy = neo.dpy;
  Window win = neo.win;
  Pixmap pix = neo.pix;
  GC gc = neo.gc;
  PangoLayout* layoutMain = neo.layoutMain;
  PangoLayout* layoutSmall = neo.layoutSmall;
  PluginTheme& theme = neo.theme;

  Atom wmDelete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
  XSetWMProtocols(dpy, win, &wmDelete, 1);

  neo.bindAsActiveContext();
  neoui_show();

  ScoundrelGame game;

  auto render = [&]() {
    constexpr int W = 240;
    constexpr int H = 296;

    XSetForeground(dpy, gc, theme.spec.bgMain);
    XFillRectangle(dpy, pix, gc, 0, 0, W, H);

    // 1. Top HUD Bar (Y=0..36)
    XSetForeground(dpy, gc, theme.spec.bgHeader);
    XFillRectangle(dpy, pix, gc, 0, 0, W, 36);
    XSetForeground(dpy, gc, theme.spec.border);
    XFillRectangle(dpy, pix, gc, 0, 35, W, 1);

    // HP Bar + Value
    XftColor* hpCol = (game.hp >= 12) ? &theme.colGreen
                                      : ((game.hp >= 6) ? &theme.colYellow : &theme.colRed);
    std::string hpText = "HP " + std::to_string(game.hp) + "/20";
    neo.drawPango(layoutSmall, hpCol, 6, 2, 16, hpText, 78);

    int barX = 6, barY = 20, barW = 74, barH = 10;
    XSetForeground(dpy, gc, theme.spec.bgAltOdd);
    XFillRectangle(dpy, pix, gc, barX, barY, barW, barH);
    int fillW = ( std::clamp(game.hp, 0, 20) * (barW - 2) ) / 20;
    unsigned long hpPx = (game.hp >= 12) ? theme.spec.success
                                         : ((game.hp >= 6) ? theme.spec.warning : theme.spec.danger);
    if (fillW > 0) {
      XSetForeground(dpy, gc, hpPx);
      XFillRectangle(dpy, pix, gc, barX + 1, barY + 1, fillW, barH - 2);
    }
    XSetForeground(dpy, gc, theme.spec.border);
    XDrawRectangle(dpy, pix, gc, barX, barY, barW - 1, barH - 1);

    // Center: Deck & Rooms cleared
    std::string deckStr = "DECK: " + std::to_string(game.remainingDeckCards());
    std::string rmStr = "ROOM: " + std::to_string(game.roomsCleared);
    neo.drawPango(layoutSmall, &theme.colLight, 84, 2, 16, deckStr, 72, 1);
    neo.drawPango(layoutSmall, &theme.colMuted, 84, 18, 16, rmStr, 72, 1);

    // Right: Equipped Weapon & Durability
    if (game.weapon > 0) {
      std::string wpnStr = "WPN +" + std::to_string(game.weapon);
      std::string durStr = "MAX:" + std::to_string(game.durability);
      neo.drawPango(layoutSmall, &theme.colBlue, 158, 2, 16, wpnStr, 76, 2);
      neo.drawPango(layoutSmall, &theme.colYellow, 158, 18, 16, durStr, 76, 2);
    } else {
      neo.drawPango(layoutSmall, &theme.colMuted, 158, 2, 16, "NO WEAP", 76, 2);
      neo.drawPango(layoutSmall, &theme.colMuted, 158, 18, 16, "BAREHAND", 76, 2);
    }

    // 2. Dungeon Room (4 Cards side-by-side, Y=42..166)
    constexpr int cardY = 42;
    constexpr int cardW = 54;
    constexpr int cardH = 122;
    for (int i = 0; i < 4; ++i) {
      int cardX = 6 + i * 58;
      int code = game.room[i];
      bool isSel = (i == game.selectedSlot && game.modal == UiModal::Idle);

      if (code == 0) {
        XSetForeground(dpy, gc, theme.spec.bgAltEven);
        XFillRectangle(dpy, pix, gc, cardX, cardY, cardW, cardH);
        XSetForeground(dpy, gc, theme.spec.border);
        XDrawRectangle(dpy, pix, gc, cardX, cardY, cardW - 1, cardH - 1);
        neo.drawPango(layoutSmall, &theme.colMuted, cardX, cardY + 50, 20,
                      "EMPTY", cardW, 1);
        continue;
      }

      CardInfo ci = decodeCard(code);
      unsigned long cardBg = isSel ? theme.spec.bgInputFocus : theme.spec.bgAltOdd;
      XSetForeground(dpy, gc, cardBg);
      XFillRectangle(dpy, pix, gc, cardX, cardY, cardW, cardH);

      unsigned long borderPx = theme.spec.border;
      XftColor* suitCol = &theme.colWhite;
      unsigned long suitPx = theme.spec.fgBright;
      std::string typeTag;
      if (ci.type == CardType::MonsterSpade || ci.type == CardType::MonsterClub) {
        suitCol = &theme.colRed;
        suitPx = theme.spec.danger;
        typeTag = "MNST";
      } else if (ci.type == CardType::WeaponDiamond) {
        suitCol = &theme.colBlue;
        suitPx = theme.spec.info;
        typeTag = "WEAP";
      } else if (ci.type == CardType::PotionHeart) {
        suitCol = &theme.colGreen;
        suitPx = theme.spec.success;
        typeTag = "HEAL";
      }

      if (isSel) {
        borderPx = theme.spec.accent;
        XSetForeground(dpy, gc, borderPx);
        XDrawRectangle(dpy, pix, gc, cardX, cardY, cardW - 1, cardH - 1);
        XDrawRectangle(dpy, pix, gc, cardX + 1, cardY + 1, cardW - 3, cardH - 3);
      } else {
        XSetForeground(dpy, gc, borderPx);
        XDrawRectangle(dpy, pix, gc, cardX, cardY, cardW - 1, cardH - 1);
      }

      // Top-left rank + top-right suit symbol
      neo.drawPango(layoutMain, suitCol, cardX + 4, cardY + 2, 20, ci.rankStr, 28);
      XSetForeground(dpy, gc, suitPx);
      drawSuitSymbol(dpy, pix, gc, ci.type, cardX + cardW - 12, cardY + 12, 6);

      // Center illustration
      drawCardIllustration(dpy, pix, gc, theme, ci, cardX, cardY + 24, cardW, 44);

      // Type label & value
      neo.drawPango(layoutSmall, &theme.colLight, cardX + 2, cardY + 72, 16,
                    typeTag, cardW - 4, 1);

      std::string effectStr;
      XftColor* effCol = &theme.colYellow;
      if (ci.type == CardType::MonsterSpade || ci.type == CardType::MonsterClub) {
        if (game.weapon > 0 && ci.level <= game.durability) {
          int dmg = std::max(0, ci.level - game.weapon);
          effectStr = "-" + std::to_string(dmg) + " HP";
          effCol = &theme.colYellow;
        } else {
          effectStr = "-" + std::to_string(ci.level) + " HP";
          effCol = &theme.colRed;
        }
      } else if (ci.type == CardType::WeaponDiamond) {
        effectStr = "ATK " + std::to_string(ci.level);
        effCol = &theme.colBlue;
      } else if (ci.type == CardType::PotionHeart) {
        effectStr = game.potionDrank ? "WASTE" : ("+" + std::to_string(ci.level) + " HP");
        effCol = game.potionDrank ? &theme.colMuted : &theme.colGreen;
      }
      neo.drawPango(layoutSmall, effCol, cardX + 2, cardY + 87, 16,
                    effectStr, cardW - 4, 1);

      // Key badge [1]..[4] at bottom of card
      XSetForeground(dpy, gc, isSel ? theme.spec.selBg : theme.spec.bgAltOdd);
      XFillRectangle(dpy, pix, gc, cardX + 2, cardY + cardH - 17, cardW - 4, 15);
      std::string keyBadge = "[" + std::to_string(i + 1) + "]";
      neo.drawPango(layoutSmall, isSel ? &theme.colWhite : &theme.colMuted,
                    cardX + 2, cardY + cardH - 17, 15, keyBadge, cardW - 4, 1);
    }

    // 3. Selected Card Inspector & Dungeon Log Panel (Y=170..268)
    XSetForeground(dpy, gc, theme.spec.bgAltEven);
    XFillRectangle(dpy, pix, gc, 6, 170, W - 12, 96);
    XSetForeground(dpy, gc, theme.spec.border);
    XDrawRectangle(dpy, pix, gc, 6, 170, W - 13, 95);

    std::string inspectHeader = "[" + std::to_string(game.selectedSlot + 1) + "] ";
    int selCode = (game.selectedSlot >= 0 && game.selectedSlot < 4)
                      ? game.room[game.selectedSlot]
                      : 0;
    if (selCode == 0) {
      inspectHeader += "Empty Slot";
    } else {
      CardInfo sci = decodeCard(selCode);
      if (sci.type == CardType::MonsterSpade || sci.type == CardType::MonsterClub) {
        inspectHeader += std::string(monsterNameForLevel(sci.level)) +
                         " Lv." + std::to_string(sci.level);
      } else if (sci.type == CardType::WeaponDiamond) {
        inspectHeader += std::string(weaponNameForLevel(sci.level)) +
                         " +" + std::to_string(sci.level) + " ATK";
      } else if (sci.type == CardType::PotionHeart) {
        inspectHeader += "Potion (+" + std::to_string(sci.level) + " HP)";
      }
    }
    neo.drawPango(layoutSmall, &theme.colYellow, 10, 174, 18, inspectHeader, W - 20);

    // Progress in current room + Run availability + Score
    int cardsNeeded = game.lastRoom ? game.remainingRoomCards() : (3 - game.engaged);
    if (cardsNeeded < 0) cardsNeeded = 0;
    std::string roomProg = "Cards: " + std::to_string(game.engaged) + "/3 (" +
                           std::to_string(cardsNeeded) + " left) ";
    if (game.canRun && game.engaged == 0 && !game.lastRoom) {
      roomProg += "*:Run";
    } else {
      roomProg += "NoRun";
    }
    neo.drawPango(layoutSmall, &theme.colLight, 10, 193, 18, roomProg, W - 20);

    XSetForeground(dpy, gc, theme.spec.border);
    XDrawLine(dpy, pix, gc, 10, 213, W - 11, 213);

    neo.drawPango(layoutSmall, &theme.colWhite, 10, 216, 18, game.statusLine1, W - 20);
    neo.drawPango(layoutSmall, &theme.colMuted, 10, 234, 18, game.statusLine2, W - 20);

    std::string scoreFooter = "Scr:" + std::to_string(game.score) +
                              " Best:" + std::to_string(game.stats.bestScore) +
                              " W:" + std::to_string(game.stats.gamesWon) +
                              "/" + std::to_string(game.stats.gamesPlayed);
    neo.drawPango(layoutSmall, &theme.colBlue, 10, 250, 15, scoreFooter, W - 20);

    // 4. Modals
    if (game.modal == UiModal::WeaponPrompt) {
      int mx = 10, my = 54, mw = W - 20, mh = 178;
      XSetForeground(dpy, gc, theme.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, mx, my, mw, mh);
      XSetForeground(dpy, gc, theme.spec.accent);
      XDrawRectangle(dpy, pix, gc, mx, my, mw - 1, mh - 1);
      XDrawRectangle(dpy, pix, gc, mx + 1, my + 1, mw - 3, mh - 3);

      std::string title = std::string("Fight ") +
                          monsterNameForLevel(game.pendingMonsterLevel);
      neo.drawPango(layoutMain, &theme.colYellow, mx + 8, my + 8, 22, title, mw - 16, 1);

      int wpnDmg = std::max(0, game.pendingMonsterLevel - game.weapon);
      int newDur = game.pendingMonsterLevel - 1;
      std::string durEffect = (newDur < 2)
                                  ? "Breaks!"
                                  : ("MaxLv->" + std::to_string(newDur));

      for (int opt = 0; opt < 2; ++opt) {
        int oy = my + 40 + opt * 56;
        bool sel = (game.weaponChoiceIdx == opt);
        XSetForeground(dpy, gc, sel ? theme.spec.selBg : theme.spec.bgAltOdd);
        XFillRectangle(dpy, pix, gc, mx + 8, oy, mw - 16, 48);
        XSetForeground(dpy, gc, sel ? theme.spec.accent : theme.spec.border);
        XDrawRectangle(dpy, pix, gc, mx + 8, oy, mw - 17, 47);

        if (opt == 0) {
          std::string l1 = "[1] Weapon (+" + std::to_string(game.weapon) + " ATK)";
          std::string l2 = "-" + std::to_string(wpnDmg) + " HP | " + durEffect;
          neo.drawPango(layoutMain, &theme.colWhite, mx + 14, oy + 4, 20, l1, mw - 28);
          neo.drawPango(layoutSmall, &theme.colYellow, mx + 14, oy + 25, 18, l2, mw - 28);
        } else {
          std::string l1 = "[2] Barehanded";
          std::string l2 = "-" + std::to_string(game.pendingMonsterLevel) +
                           " HP | Keep Weapon";
          neo.drawPango(layoutMain, &theme.colWhite, mx + 14, oy + 4, 20, l1, mw - 28);
          neo.drawPango(layoutSmall, &theme.colRed, mx + 14, oy + 25, 18, l2, mw - 28);
        }
      }
      neo.drawSoftbar("Confirm", "Select", "Cancel", &theme.colYellow);
    } else if (game.modal == UiModal::RulesHelp) {
      int mx = 6, my = 36, mw = W - 12, mh = 230;
      XSetForeground(dpy, gc, theme.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, mx, my, mw, mh);
      XSetForeground(dpy, gc, theme.spec.accent);
      XDrawRectangle(dpy, pix, gc, mx, my, mw - 1, mh - 1);

      neo.drawPango(layoutMain, &theme.colYellow, mx + 6, my + 5, 20,
                    "Scoundrel Rules", mw - 12, 1);
      static const char* kRules[12] = {
        "Deck: 26 Monsters (2-14)",
        "9 Weaps, 9 Potions (2-10)",
        "Play 3 of 4 cards/room;",
        "4th card stays for next.",
        "Weapon cuts Monster dmg",
        "if Monster Lv <= Max Lv",
        "(last slain Lv minus 1).",
        "Max 1 Potion heals/room.",
        "*: Run (4 cards->bottom,",
        "no running 2x in a row).",
        "1-4/OK:Play *:Run 0:New",
        "By Z.Gage,K.Bieg/Luxferre"
      };
      for (int i = 0; i < 12; ++i) {
        XftColor* lineCol = (i == 10)
                                ? &theme.colYellow
                                : ((i == 11) ? &theme.colBlue : &theme.colLight);
        neo.drawPango(layoutSmall, lineCol, mx + 6, my + 27 + i * 16,
                      16, kRules[i], mw - 12);
      }
      neo.drawSoftbar("Resume", "OK", "Close", &theme.colYellow);
    } else if (game.modal == UiModal::QuitConfirm) {
      int mx = 20, my = 62, mw = W - 40, mh = 152;
      XSetForeground(dpy, gc, theme.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, mx, my, mw, mh);
      XSetForeground(dpy, gc, theme.spec.accent);
      XDrawRectangle(dpy, pix, gc, mx, my, mw - 1, mh - 1);

      neo.drawPango(layoutMain, &theme.colYellow, mx + 8, my + 8, 22,
                    "Scoundrel Menu", mw - 16, 1);
      static const char* kMenuItems[4] = {
        "[1] Resume Game",
        "[2] New Game",
        "[3] Rules & Help",
        "[4] Quit Game"
      };
      for (int mi = 0; mi < 4; ++mi) {
        int ry = my + 34 + mi * 27;
        bool isSel = (game.menuChoiceIdx == mi);
        if (isSel) {
          XSetForeground(dpy, gc, theme.spec.selBg);
          XFillRectangle(dpy, pix, gc, mx + 8, ry, mw - 16, 25);
          XSetForeground(dpy, gc, theme.spec.accent);
          XFillRectangle(dpy, pix, gc, mx + 8, ry, 3, 25);
        }
        XftColor* itemCol = (mi == 3)
                                ? &theme.colRed
                                : (isSel ? &theme.colWhite : &theme.colLight);
        neo.drawPango(layoutSmall, itemCol, mx + 16, ry + 3, 19,
                      kMenuItems[mi], mw - 28);
      }
      neo.drawSoftbar("Select", "OK", "Back", &theme.colYellow);
    } else if (game.modal == UiModal::GameOver) {
      int mx = 10, my = 42, mw = W - 20, mh = 208;
      XSetForeground(dpy, gc, theme.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, mx, my, mw, mh);
      unsigned long frameCol = game.wonGame ? theme.spec.success : theme.spec.danger;
      XSetForeground(dpy, gc, frameCol);
      XDrawRectangle(dpy, pix, gc, mx, my, mw - 1, mh - 1);
      XDrawRectangle(dpy, pix, gc, mx + 1, my + 1, mw - 3, mh - 3);

      neo.drawPango(layoutMain, game.wonGame ? &theme.colGreen : &theme.colRed,
                    mx + 8, my + 8, 22,
                    game.wonGame ? "DUNGEON CLEARED!" : "YOU DIED!", mw - 16, 1);

      std::string subtitle = game.wonGame
                                 ? (std::string("Rank: ") + winRankForScore(game.score))
                                 : game.statusLine1;
      neo.drawPango(layoutSmall, &theme.colYellow, mx + 8, my + 32, 18,
                    subtitle, mw - 16, 1);

      std::string scStr = "Final Score: " + std::to_string(game.score);
      std::string bestStr = "Best Score:  " + std::to_string(game.stats.bestScore);
      std::string rmStr2 = "Rooms Cleared: " + std::to_string(game.roomsCleared);
      std::string winRate = "Wins: " + std::to_string(game.stats.gamesWon) +
                            " / " + std::to_string(game.stats.gamesPlayed);

      neo.drawPango(layoutMain, &theme.colWhite, mx + 14, my + 60, 20, scStr, mw - 28);
      neo.drawPango(layoutSmall, &theme.colBlue, mx + 14, my + 84, 18, bestStr, mw - 28);
      neo.drawPango(layoutSmall, &theme.colLight, mx + 14, my + 104, 18, rmStr2, mw - 28);
      neo.drawPango(layoutSmall, &theme.colMuted, mx + 14, my + 124, 18, winRate, mw - 28);

      XSetForeground(dpy, gc, theme.spec.border);
      XDrawLine(dpy, pix, gc, mx + 12, my + 148, mx + mw - 13, my + 148);

      neo.drawPango(layoutSmall, &theme.colYellow, mx + 8, my + 154, 17,
                    "Game: Z. Gage & K. Bieg", mw - 16, 1);
      neo.drawPango(layoutSmall, &theme.colLight, mx + 8, my + 172, 17,
                    "Port: Luxferre", mw - 16, 1);

      neo.drawSoftbar("New Game", "Play", "Quit", &theme.colGreen);
    } else {
      neo.drawSoftbar((game.canRun && game.engaged == 0 && !game.lastRoom) ? "Run (*)" : "Rules (#)",
                      "Play",
                      "Menu",
                      &theme.colYellow);
    }

    neo.present();
  };

  render();

  while (gRunning) {
    if (gReloadTheme) {
      gReloadTheme = 0;
      neo.reloadTheme();
      render();
    }

    int evType = neoui_poll_event(250);
    if (evType == NEO_EV_NONE) {
      continue;
    }
    if (evType == NEO_EV_CLOSE_REQ) {
      if (neoui_event_keysym() == XF86XK_PowerOff ||
          neoui_event_keycode() == 124) {
        ::usleep(80000);
        while (::access("/tmp/dwm_plugin_dmenu.active", F_OK) == 0 ||
               ::access("/tmp/bananarchy_screen_locked", F_OK) == 0) {
          ::usleep(50000);
        }
        neoui_raise_and_grab();
        render();
        continue;
      }
      gRunning = 0;
      break;
    }
    if (evType == NEO_EV_THEME_RELOAD) {
      render();
      continue;
    }
    if (evType == NEO_EV_EXPOSE) {
      neo.present();
      continue;
    }
    if (evType == NEO_EV_SOFTKEY_CHORD) {
      ::usleep(80000);
      while (::access("/run/user/10000/xdrawer.pid", F_OK) == 0 ||
             ::access("/tmp/xdrawer.pid", F_OK) == 0 ||
             ::access("/tmp/bananarchy_screen_locked", F_OK) == 0) {
        ::usleep(50000);
      }
      neoui_raise_and_grab();
      render();
      continue;
    }
    if (evType != NEO_EV_KEY_PRESS &&
        evType != NEO_EV_SOFTKEY_LEFT &&
        evType != NEO_EV_SOFTKEY_RIGHT) {
      continue;
    }

    int nkey = neoui_event_key();
    KeySym ks = static_cast<KeySym>(neoui_event_keysym());
    bool isLeftSoft = (evType == NEO_EV_SOFTKEY_LEFT || nkey == NEO_KEY_SOFT_LEFT);
    bool isRightSoft = (evType == NEO_EV_SOFTKEY_RIGHT ||
                        nkey == NEO_KEY_SOFT_RIGHT || nkey == NEO_KEY_BACK);
    bool isOk = (nkey == NEO_KEY_OK || ks == XK_Return ||
                 ks == XK_KP_Enter || ks == XK_space);
    bool isEnd = (nkey == NEO_KEY_END || ks == XK_Escape);
    bool isUp = (nkey == NEO_KEY_UP || ks == XK_Up);
    bool isDown = (nkey == NEO_KEY_DOWN || ks == XK_Down);
    bool isLeft = (nkey == NEO_KEY_LEFT || ks == XK_Left);
    bool isRight = (nkey == NEO_KEY_RIGHT || ks == XK_Right);

    if (game.modal == UiModal::WeaponPrompt) {
      if (isUp || isDown || isLeft || isRight) {
        game.weaponChoiceIdx = 1 - game.weaponChoiceIdx;
      } else if (nkey == NEO_KEY_1 || ks == XK_1) {
        game.modal = UiModal::Idle;
        game.resolveMonsterCombat(game.pendingMonsterSlot,
                                  game.pendingMonsterLevel, true);
      } else if (nkey == NEO_KEY_2 || ks == XK_2) {
        game.modal = UiModal::Idle;
        game.resolveMonsterCombat(game.pendingMonsterSlot,
                                  game.pendingMonsterLevel, false);
      } else if (isOk || nkey == NEO_KEY_5 || ks == XK_5 || isLeftSoft) {
        bool useWpn = (game.weaponChoiceIdx == 0);
        game.modal = UiModal::Idle;
        game.resolveMonsterCombat(game.pendingMonsterSlot,
                                  game.pendingMonsterLevel, useWpn);
      } else if (isRightSoft || isEnd) {
        game.modal = UiModal::Idle;
      }
      render();
      continue;
    }

    if (game.modal == UiModal::RulesHelp) {
      if (isOk || isLeftSoft || isRightSoft || isEnd ||
          nkey == NEO_KEY_HASH || ks == XK_numbersign) {
        game.modal = UiModal::Idle;
        render();
      }
      continue;
    }

    if (game.modal == UiModal::QuitConfirm) {
      auto execMenuOption = [&](int opt) {
        if (opt == 0) {
          game.modal = UiModal::Idle;
        } else if (opt == 1) {
          game.startNewGame();
        } else if (opt == 2) {
          game.modal = UiModal::RulesHelp;
        } else if (opt == 3) {
          gRunning = 0;
        }
      };

      if (isUp) {
        game.menuChoiceIdx = (game.menuChoiceIdx + 3) % 4;
        render();
      } else if (isDown) {
        game.menuChoiceIdx = (game.menuChoiceIdx + 1) % 4;
        render();
      } else if (nkey == NEO_KEY_1 || ks == XK_1) {
        execMenuOption(0);
        render();
      } else if (nkey == NEO_KEY_2 || ks == XK_2) {
        execMenuOption(1);
        render();
      } else if (nkey == NEO_KEY_3 || ks == XK_3) {
        execMenuOption(2);
        render();
      } else if (nkey == NEO_KEY_4 || ks == XK_4 || ks == XK_q || ks == XK_Q) {
        execMenuOption(3);
      } else if (isOk || nkey == NEO_KEY_5 || ks == XK_5 || isLeftSoft) {
        execMenuOption(game.menuChoiceIdx);
        if (gRunning) {
          render();
        }
      } else if (isRightSoft || isEnd) {
        game.modal = UiModal::Idle;
        render();
      }
      continue;
    }

    if (game.modal == UiModal::GameOver) {
      if (isOk || nkey == NEO_KEY_5 || ks == XK_5 ||
          nkey == NEO_KEY_1 || ks == XK_1 || isLeftSoft) {
        game.startNewGame();
        render();
      } else if (isRightSoft || isEnd || ks == XK_q || ks == XK_Q) {
        gRunning = 0;
        break;
      }
      continue;
    }

    // Normal gameplay state
    if (isLeft) {
      for (int step = 1; step <= 4; ++step) {
        int cand = (game.selectedSlot + 4 - step) % 4;
        if (game.room[cand] != 0) {
          game.selectedSlot = cand;
          break;
        }
      }
    } else if (isRight) {
      for (int step = 1; step <= 4; ++step) {
        int cand = (game.selectedSlot + step) % 4;
        if (game.room[cand] != 0) {
          game.selectedSlot = cand;
          break;
        }
      }
    } else if (isUp) {
      game.selectedSlot = (game.selectedSlot + 3) % 4;
    } else if (isDown) {
      game.selectedSlot = (game.selectedSlot + 1) % 4;
    } else if (nkey == NEO_KEY_1 || ks == XK_1 || ks == XK_a || ks == XK_A) {
      game.playSlot(0);
    } else if (nkey == NEO_KEY_2 || ks == XK_2 || ks == XK_b || ks == XK_B) {
      game.playSlot(1);
    } else if (nkey == NEO_KEY_3 || ks == XK_3 || ks == XK_c || ks == XK_C) {
      game.playSlot(2);
    } else if (nkey == NEO_KEY_4 || ks == XK_4 || ks == XK_d || ks == XK_D) {
      game.playSlot(3);
    } else if (isOk || nkey == NEO_KEY_5 || ks == XK_5) {
      game.playSlot(game.selectedSlot);
    } else if (nkey == NEO_KEY_STAR || ks == XK_asterisk || ks == XK_r || ks == XK_R) {
      game.runFromRoom();
    } else if (nkey == NEO_KEY_0 || ks == XK_0) {
      game.menuChoiceIdx = 0;
      game.modal = UiModal::QuitConfirm;
    } else if (nkey == NEO_KEY_HASH || ks == XK_numbersign || ks == XK_h || ks == XK_H) {
      game.modal = UiModal::RulesHelp;
    } else if (isLeftSoft) {
      if (game.canRun && game.engaged == 0 && !game.lastRoom) {
        game.runFromRoom();
      } else {
        game.modal = UiModal::RulesHelp;
      }
    } else if (isRightSoft || isEnd || ks == XK_q || ks == XK_Q) {
      game.menuChoiceIdx = 0;
      game.modal = UiModal::QuitConfirm;
    }

    render();
  }

  neoui_hide();
  neo.destroy();
  return 0;
}
