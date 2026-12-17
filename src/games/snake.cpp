// snake.cpp - classic Nokia-style Snake for Bananarchy (Sxmo/dwm, 240x296)
// Standalone X11 application in C++. Self-contained: uses a built-in 5x7
// bitmap font so it has no font-file dependency.
//
// Controls (Nokia keypad + D-pad):
//   2 / Up         -> turn up        8 / Down      -> turn down
//   4 / Left       -> turn left      6 / Right     -> turn right
//   5 / OK / Enter -> pause / restart (after game over)
//   # / * / P      -> pause / resume
//   Back / Esc     -> quit
//
// Build: g++ -O2 snake.cpp -lX11 -o snake

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/XF86keysym.h>
#ifndef _EVDEVK
#define _EVDEVK(_v) (0x10081000 + (_v))
#endif
#include <X11/Xatom.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cstdint>
#include <cerrno>
#include <unistd.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/timerfd.h>

static const int TOPBAR = 24;
static const int COLS = 24;
static const int ROWS = 28;

// ---- 5x7 bitmap font (rows are 5-bit patterns, MSB = leftmost pixel) ----
struct Glyph { char ch; unsigned char r[7]; };
static const Glyph GLYPHS[] = {
  {' ', {0,0,0,0,0,0,0}},
  {'!', {0b00100,0b00100,0b00100,0b00100,0b00100,0,0b00100}},
  {'.', {0,0,0,0,0,0b00100,0b00100}},
  {'-', {0,0,0,0b11111,0,0,0}},
  {':', {0,0b00100,0b00100,0,0b00100,0b00100,0}},
  {'?', {0b01110,0b10001,0b00001,0b00110,0b00100,0,0b00100}},
  {'A', {0b01110,0b10001,0b10001,0b11111,0b10001,0b10001,0b10001}},
  {'B', {0b11110,0b10001,0b10001,0b11110,0b10001,0b10001,0b11110}},
  {'C', {0b01110,0b10001,0b10000,0b10000,0b10000,0b10001,0b01110}},
  {'D', {0b11110,0b10001,0b10001,0b10001,0b10001,0b10001,0b11110}},
  {'E', {0b11111,0b10000,0b10000,0b11110,0b10000,0b10000,0b11111}},
  {'F', {0b11111,0b10000,0b10000,0b11110,0b10000,0b10000,0b10000}},
  {'G', {0b01110,0b10001,0b10000,0b10111,0b10001,0b10001,0b01111}},
  {'H', {0b10001,0b10001,0b10001,0b11111,0b10001,0b10001,0b10001}},
  {'I', {0b01110,0b00100,0b00100,0b00100,0b00100,0b00100,0b01110}},
  {'J', {0b00010,0b00010,0b00010,0b00010,0b10010,0b10010,0b01100}},
  {'K', {0b10001,0b10010,0b10100,0b11000,0b10100,0b10010,0b10001}},
  {'L', {0b10000,0b10000,0b10000,0b10000,0b10000,0b10000,0b11111}},
  {'M', {0b10001,0b11011,0b10101,0b10101,0b10001,0b10001,0b10001}},
  {'N', {0b10001,0b10001,0b11001,0b10101,0b10011,0b10001,0b10001}},
  {'O', {0b01110,0b10001,0b10001,0b10001,0b10001,0b10001,0b01110}},
  {'P', {0b11110,0b10001,0b10001,0b11110,0b10000,0b10000,0b10000}},
  {'Q', {0b01110,0b10001,0b10001,0b10001,0b10101,0b10010,0b01101}},
  {'R', {0b11110,0b10001,0b10001,0b11110,0b10100,0b10010,0b10001}},
  {'S', {0b01111,0b10000,0b10000,0b01110,0b00001,0b00001,0b11110}},
  {'T', {0b11111,0b00100,0b00100,0b00100,0b00100,0b00100,0b00100}},
  {'U', {0b10001,0b10001,0b10001,0b10001,0b10001,0b10001,0b01110}},
  {'V', {0b10001,0b10001,0b10001,0b10001,0b10001,0b01010,0b00100}},
  {'W', {0b10001,0b10001,0b10001,0b10101,0b10101,0b11011,0b10001}},
  {'X', {0b10001,0b10001,0b01010,0b00100,0b01010,0b10001,0b10001}},
  {'Y', {0b10001,0b10001,0b01010,0b00100,0b00100,0b00100,0b00100}},
  {'Z', {0b11111,0b00010,0b00100,0b01000,0b10000,0b10000,0b11111}},
  {'0', {0b01110,0b10011,0b10101,0b10101,0b11001,0b10001,0b01110}},
  {'1', {0b00100,0b01100,0b00100,0b00100,0b00100,0b00100,0b01110}},
  {'2', {0b01110,0b10001,0b00001,0b00110,0b01000,0b10000,0b11111}},
  {'3', {0b11110,0b00001,0b00001,0b01110,0b00001,0b00001,0b11110}},
  {'4', {0b00010,0b00110,0b01010,0b10010,0b11111,0b00010,0b00010}},
  {'5', {0b11111,0b10000,0b11110,0b00001,0b00001,0b10001,0b01110}},
  {'6', {0b00110,0b01000,0b10000,0b11110,0b10001,0b10001,0b01110}},
  {'7', {0b11111,0b00001,0b00010,0b00100,0b01000,0b01000,0b01000}},
  {'8', {0b01110,0b10001,0b10001,0b01110,0b10001,0b10001,0b01110}},
  {'9', {0b01110,0b10001,0b10001,0b01111,0b00001,0b00010,0b01100}},
  {'/', {0b00001,0b00010,0b00100,0b00100,0b01000,0b01000,0b10000}},
  {'#', {0b01010,0b01010,0b11111,0b01010,0b11111,0b01010,0b01010}},
  {'*', {0b00100,0b01010,0b11111,0b01010,0b00100,0b00000,0b00000}},
  {'+', {0b00000,0b00100,0b00100,0b11111,0b00100,0b00100,0b00000}},
  {'=', {0b00000,0b00000,0b11111,0b00000,0b11111,0b00000,0b00000}},
};
static const int NGLYPH = int(sizeof(GLYPHS) / sizeof(GLYPHS[0]));
static unsigned char GLYPH_LUT[128][7];

static void init_glyph_lut() {
  memset(GLYPH_LUT, 0, sizeof(GLYPH_LUT));
  for (int i = 0; i < NGLYPH; i++) {
    unsigned char idx = (unsigned char)GLYPHS[i].ch;
    if (idx < 128) memcpy(GLYPH_LUT[idx], GLYPHS[i].r, 7);
  }
}

static inline const unsigned char* glyph(char c) {
  unsigned char idx = (unsigned char)c;
  return (idx < 128) ? GLYPH_LUT[idx] : GLYPH_LUT[(unsigned char)' '];
}

// ---- X11 state ----
static Display* dpy = nullptr;
static Window win;
static GC gc;
static Pixmap back;
static int screen;
static int cell, gx0, gy0, gw, gh;
static int winW = 240, winH = 296;  // overridden at runtime from the actual screen
static Atom wmDeleteAtom = None;

// ---- colors (Nokia green monochrome) ----
static unsigned long C_BG, C_FG, C_HEAD, C_FOOD, C_DIM;

// ---- game state ----
enum State { PLAYING, PAUSED, GAMEOVER };
static State state = PLAYING;
static int snake[COLS * ROWS][2]; // x,y per segment (0 = tail)
static int snakelen = 4;
static int dirx = 1, diry = 0;     // current direction
static int tqx[2], tqy[2];         // turn queue (max 2 pending turns)
static int tqn = 0;                // number of queued turns
static int foodx, foody;
static int score = 0;
static int best = 0;
static int speed = 100;            // ms per step (derived from pps below)
static int pps = 90;               // base speed px/sec; +1 px/sec per 5 food eaten
static bool running = true;
static bool dirty = true;
static bool resyncTimer = false;
static int64_t lastStepNs = 0;

static int64_t now_ns() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static inline int64_t step_ns() {
  return (int64_t)speed * 1000000LL;
}

// Derive the per-step delay (ms) from the target pixels/second. The snake
// advances one cell (cell pixels) per step, so step time = cell / pps.
static void update_speed() {
  int ms = (cell * 1000) / pps;
  if (ms < 40) ms = 40;            // cap so the snake never becomes uncontrollable
  speed = ms;
}

static void compute_grid() {
  int m = 2;
  int topH = 14; // reserved status strip for SCORE/BEST
  int aw = winW - 2 * m;
  int ah = winH - topH - m;
  cell = aw / COLS;
  if ((ah / ROWS) < cell) cell = ah / ROWS;
  if (cell < 4) cell = 4;
  gw = cell * COLS;
  gh = cell * ROWS;
  gx0 = (winW - gw) / 2;
  gy0 = topH + (ah - gh) / 2;
}

static void place_food() {
  bool occ[COLS * ROWS];
  for (int i = 0; i < COLS * ROWS; i++) occ[i] = false;
  for (int i = 0; i < snakelen; i++) occ[snake[i][0] + snake[i][1] * COLS] = true;
  int freecnt = 0;
  for (int i = 0; i < COLS * ROWS; i++) if (!occ[i]) freecnt++;
  if (freecnt == 0) { foodx = -1; foody = -1; return; }
  int pick = (int)(rand() % freecnt);
  int idx = 0;
  for (int i = 0; i < COLS * ROWS; i++) {
    if (!occ[i]) {
      if (idx == pick) { foodx = i % COLS; foody = i / COLS; return; }
      idx++;
    }
  }
}

static void reset_game() {
  snakelen = 4;
  int cx = COLS / 2, cy = ROWS / 2;
  for (int i = 0; i < snakelen; i++) {
    snake[i][0] = cx - (snakelen - 1 - i); // head at cx, tail to the left
    snake[i][1] = cy;
  }
  dirx = 1; diry = 0;
  tqn = 0;
  score = 0;
  pps = 90;
  update_speed();
  place_food();
  state = PLAYING;
  lastStepNs = now_ns();
  resyncTimer = true;
  dirty = true;
}

// Queue a pending direction change; rapid key presses are stored so none are lost.
// Filters reversals and duplicates against the last queued (or current) direction.
static bool tq_push(int dx, int dy) {
  int refx = (tqn > 0) ? tqx[tqn - 1] : dirx;
  int refy = (tqn > 0) ? tqy[tqn - 1] : diry;
  if (dx == -refx && dy == -refy) return false;  // reversal
  if (dx == refx && dy == refy) return false;    // duplicate (including X11 key repeat)
  if (tqn < 2) {
    tqx[tqn] = dx;
    tqy[tqn] = dy;
    tqn++;
    return true;
  }
  return false;
}

static void step() {
  // apply queued turn (no reversing); rapid presses are not lost
  if (tqn > 0) {
    int dx = tqx[0], dy = tqy[0];
    tqx[0] = tqx[1]; tqy[0] = tqy[1];
    tqn--;
    if (!(dx == -dirx && dy == -diry) && !(dx == 0 && dy == 0)) {
      dirx = dx; diry = dy;
    }
  }
  int hx = snake[snakelen - 1][0] + dirx;
  int hy = snake[snakelen - 1][1] + diry;
  // wrap through the opposite edge instead of dying at the wall
  hx = (hx + COLS) % COLS;
  hy = (hy + ROWS) % ROWS;
  // self collision (ignore current tail cell since it will move, unless growing)
  for (int i = 0; i < snakelen - 1; i++) {
    if (snake[i][0] == hx && snake[i][1] == hy) {
      state = GAMEOVER;
      dirty = true;
      return;
    }
  }
  bool ate = (hx == foodx && hy == foody);
  if (!ate) {
    for (int i = 0; i < snakelen - 1; i++) {
      snake[i][0] = snake[i + 1][0];
      snake[i][1] = snake[i + 1][1];
    }
  } else {
    if (snakelen < COLS * ROWS) snakelen++;
  }
  snake[snakelen - 1][0] = hx;
  snake[snakelen - 1][1] = hy;
  if (ate) {
    score += 10;
    if (score > best) best = score;
    int food = score / 10;        // food items eaten so far
    pps = 90 + food / 5;          // +1 px/sec per 5 food eaten (progressive difficulty)
    update_speed();
    place_food();
  }
  lastStepNs = now_ns();
  dirty = true;
}

// Batched text rendering: coalesces horizontal pixel runs in each glyph row
// and emits a single XFillRectangles call per string.
static void draw_text(int x, int y, int scale, unsigned long col, const char* s) {
  XRectangle rects[512];
  int nrects = 0;
  int cx = x;
  for (const char* p = s; *p; p++) {
    const unsigned char* g = glyph(*p);
    for (int r = 0; r < 7; r++) {
      unsigned char row = g[r];
      if (!row) continue;
      int b = 0;
      while (b < 5) {
        if (row & (1 << (4 - b))) {
          int start = b;
          while (b < 5 && (row & (1 << (4 - b)))) b++;
          if (nrects < (int)(sizeof(rects) / sizeof(rects[0]))) {
            rects[nrects].x = (short)(cx + start * scale);
            rects[nrects].y = (short)(y + r * scale);
            rects[nrects].width = (unsigned short)((b - start) * scale);
            rects[nrects].height = (unsigned short)scale;
            nrects++;
          }
        } else {
          b++;
        }
      }
    }
    cx += 6 * scale;
  }
  if (nrects > 0) {
    XSetForeground(dpy, gc, col);
    XFillRectangles(dpy, back, gc, rects, nrects);
  }
}

static void render() {
  XSetForeground(dpy, gc, C_BG);
  XFillRectangle(dpy, back, gc, 0, 0, winW, winH);

  if (state == PLAYING) {
    // border framing the whole window (adapts to the actual screen size)
    XSetForeground(dpy, gc, C_DIM);
    XDrawRectangle(dpy, back, gc, 2, 2, winW - 4, winH - 4);
    // food
    if (foodx >= 0) {
      XSetForeground(dpy, gc, C_FOOD);
      XFillRectangle(dpy, back, gc, gx0 + foodx * cell, gy0 + foody * cell, cell, cell);
    }
    // snake body (batched for speed)
    XRectangle bodyRects[COLS * ROWS];
    int nbody = 0;
    for (int i = 0; i < snakelen - 1; i++) {
      bodyRects[nbody].x = (short)(gx0 + snake[i][0] * cell);
      bodyRects[nbody].y = (short)(gy0 + snake[i][1] * cell);
      bodyRects[nbody].width = (unsigned short)cell;
      bodyRects[nbody].height = (unsigned short)cell;
      nbody++;
    }
    if (nbody > 0) {
      XSetForeground(dpy, gc, C_FG);
      XFillRectangles(dpy, back, gc, bodyRects, nbody);
    }
    // head
    XSetForeground(dpy, gc, C_HEAD);
    XFillRectangle(dpy, back, gc, gx0 + snake[snakelen - 1][0] * cell,
                   gy0 + snake[snakelen - 1][1] * cell, cell, cell);
    // bright frame around the playfield (1px outside the cell grid so row 0 / col 0 are not overlapped)
    XSetForeground(dpy, gc, C_FG);
    XDrawRectangle(dpy, back, gc, gx0 - 1, gy0 - 1, gw + 1, gh + 1);

    // score / best sit in the margin between the window frame (outer) and the
    // playfield frame (inner), vertically centred there
    int scoreY = (2 + gy0 - 1) / 2 - 3;
    char buf[32];
    snprintf(buf, sizeof(buf), "SCORE %d", score);
    draw_text(gx0, scoreY, 1, C_DIM, buf);
    if (best > 0) {
      snprintf(buf, sizeof(buf), "BEST %d", best);
      int bw = (int)strlen(buf) * 6;
      draw_text(gx0 + gw - bw, scoreY, 1, C_DIM, buf);
    }
  } else if (state == PAUSED) {
    XSetForeground(dpy, gc, C_DIM);
    XDrawRectangle(dpy, back, gc, 2, 2, winW - 4, winH - 4);
    draw_text(winW / 2 - 5 * 6, winH / 2 - 7 * 2, 2, C_FG, "PAUSE");
    draw_text(winW / 2 - 4 * 6, winH / 2 + 7 * 2, 1, C_DIM, "5 RESUME");
  } else if (state == GAMEOVER) {
    XSetForeground(dpy, gc, C_DIM);
    XDrawRectangle(dpy, back, gc, 2, 2, winW - 4, winH - 4);
    draw_text(winW / 2 - 9 * 6, winH / 2 - 14, 2, C_FG, "GAME OVER");
    char buf[32];
    snprintf(buf, sizeof(buf), "SCORE %d", score);
    draw_text(winW / 2 - (int)strlen(buf) * 3, winH / 2 + 4, 1, C_DIM, buf);
    draw_text(winW / 2 - 5 * 6, winH / 2 + 4 + 9, 1, C_DIM, "5 NEW GAME");
  }

  XCopyArea(dpy, back, win, gc, 0, 0, winW, winH, 0, 0);
  XFlush(dpy);
  dirty = false;
}

static void handle_turn(int dx, int dy) {
  if (state != PLAYING) return;
  if (tq_push(dx, dy)) {
    // If this is the first queued turn and at least half a step interval has
    // already elapsed since the previous step, execute the turn immediately
    // and re-anchor the step timer so turns feel instantaneous (< 1ms latency)
    // without allowing rapid key mashing or U-turns to jump 2 cells at once.
    if (tqn == 1 && (now_ns() - lastStepNs) >= (step_ns() / 2)) {
      step();
      resyncTimer = true;
    }
  }
}

static void handle_key(KeySym ks) {
  switch (ks) {
    case XK_Up: case XK_w: case XK_KP_Up: case XK_2: case XK_KP_2:
      handle_turn(0, -1);
      break;
    case XK_Down: case XK_s: case XK_KP_Down: case XK_8: case XK_KP_8: case XK_x:
      handle_turn(0, 1);
      break;
    case XK_Left: case XK_a: case XK_KP_Left: case XK_4: case XK_KP_4:
      handle_turn(-1, 0);
      break;
    case XK_Right: case XK_d: case XK_KP_Right: case XK_6: case XK_KP_6:
      handle_turn(1, 0);
      break;
    case XK_p: case XK_numbersign: case XK_slash: case XK_KP_Divide:
    case XK_asterisk: case XK_KP_Multiply:
      if (state == PLAYING) { state = PAUSED; dirty = true; }
      else if (state == PAUSED) { state = PLAYING; lastStepNs = now_ns(); resyncTimer = true; dirty = true; }
      break;
    case XK_5: case XK_KP_5: case XK_Return: case XK_KP_Enter: case XK_space:
      if (state == PLAYING) { state = PAUSED; dirty = true; }
      else if (state == PAUSED) { state = PLAYING; lastStepNs = now_ns(); resyncTimer = true; dirty = true; }
      else if (state == GAMEOVER) reset_game();
      break;
    case XK_Escape: case XK_BackSpace: case XK_Delete: case XK_End:
    case XK_Menu: case XF86XK_Back: case XF86XK_KbdLcdMenu2:
      running = false;
      break;
    default:
      break;
  }
}

static void setup_window() {
  dpy = XOpenDisplay(nullptr);
  if (!dpy) { fprintf(stderr, "snake: cannot open display\n"); exit(1); }
  screen = DefaultScreen(dpy);
  int sw = DisplayWidth(dpy, screen);
  int scrH = DisplayHeight(dpy, screen);
  // dwm draws a `borderpx` border around every client (src/sxmo-dwm/config.h).
  // Size/position the window so that, once dwm adds its border back on each
  // side, the framed window exactly meets the screen edges and the native
  // border stays fully visible instead of being clipped off the right/bottom.
  int bw = 1;                       // must match dwm borderpx
  winW = sw - 3 * bw;
  winH = (scrH - TOPBAR) - 3 * bw;  // room for the status bar + border
  if (winW < 96) winW = 96;
  if (winH < 96) winH = 96;
  win = XCreateWindow(dpy, RootWindow(dpy, screen), bw, TOPBAR + bw, winW, winH, 0,
                      CopyFromParent, InputOutput, CopyFromParent, 0, nullptr);
  XStoreName(dpy, win, "Snake");
  XClassHint* ch = XAllocClassHint();
  if (ch) {
    ch->res_name = (char*)"snake";
    ch->res_class = (char*)"snake";
    XSetClassHint(dpy, win, ch);
    XFree(ch);
  }

  // float as a dialog so dwm doesn't tile it
  Atom wtype = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False);
  Atom dialog = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DIALOG", False);
  XChangeProperty(dpy, win, wtype, XA_ATOM, 32, PropModeReplace, (unsigned char*)&dialog, 1);

  // fixed size hints
  XSizeHints sh;
  sh.flags = PMinSize | PMaxSize | PSize;
  sh.min_width = sh.max_width = winW;
  sh.min_height = sh.max_height = winH;
  XSetWMNormalHints(dpy, win, &sh);

  wmDeleteAtom = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
  XSetWMProtocols(dpy, win, &wmDeleteAtom, 1);

  gc = XCreateGC(dpy, win, 0, nullptr);
  // CRITICAL: disable GraphicsExposures so XCopyArea does not emit a NoExpose
  // event on every frame (which previously woke select() in an infinite 100%
  // CPU redraw storm).
  XSetGraphicsExposures(dpy, gc, False);
  back = XCreatePixmap(dpy, win, winW, winH, DefaultDepth(dpy, screen));

  C_BG = BlackPixel(dpy, screen);
  // Nokia green monochrome
  C_FG = 0x33ff33;
  C_HEAD = 0x99ff99;
  C_FOOD = 0x66ff66;
  C_DIM = 0x2f9f2f;

  XSelectInput(dpy, win, KeyPressMask | StructureNotifyMask | ExposureMask | FocusChangeMask);
  XMapWindow(dpy, win);
  compute_grid();
}

static void handle_event(XEvent& e) {
  if (e.type == ClientMessage) {
    if ((Atom)e.xclient.data.l[0] == wmDeleteAtom) running = false;
  } else if (e.type == ConfigureNotify) {
    if (e.xconfigure.width != winW || e.xconfigure.height != winH) {
      winW = e.xconfigure.width;
      winH = e.xconfigure.height;
      if (back) XFreePixmap(dpy, back);
      back = XCreatePixmap(dpy, win, winW, winH, DefaultDepth(dpy, screen));
      compute_grid();
      dirty = true;
    }
  } else if (e.type == Expose) {
    if (e.xexpose.count == 0) dirty = true;
  } else if (e.type == FocusOut) {
    if ((e.xfocus.mode == NotifyNormal || e.xfocus.mode == NotifyGrab ||
         e.xfocus.mode == NotifyWhileGrabbed) &&
        state == PLAYING) {
      state = PAUSED;
      dirty = true;
    }
  } else if (e.type == KeyPress) {
    char buf[8];
    KeySym ks = 0;
    XLookupString(&e.xkey, buf, sizeof(buf), &ks, nullptr);
    if (ks == NoSymbol) ks = XLookupKeysym(&e.xkey, 0);
    if (ks == XK_q || ks == XK_Q) { running = false; return; }
    handle_key(ks);
  }
}

int main() {
  srand((unsigned)time(nullptr) ^ (unsigned)getpid());
  init_glyph_lut();
  setup_window();
  reset_game();
  render();

  int xfd = ConnectionNumber(dpy);
  int tfd = -1;
#if defined(__linux__)
  tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
#endif

  int64_t nextStep = now_ns() + step_ns();
  State prevState = PLAYING;
  resyncTimer = false;

  auto arm_timer = [&](int64_t deadline_ns) {
    if (tfd < 0) return;
    struct itimerspec its;
    its.it_interval.tv_sec = 0;
    its.it_interval.tv_nsec = 0;
    its.it_value.tv_sec = (time_t)(deadline_ns / 1000000000LL);
    its.it_value.tv_nsec = (long)(deadline_ns % 1000000000LL);
    timerfd_settime(tfd, TFD_TIMER_ABSTIME, &its, nullptr);
  };
  auto disarm_timer = [&]() {
    if (tfd < 0) return;
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    timerfd_settime(tfd, 0, &its, nullptr);
  };

  arm_timer(nextStep);

  while (running) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(xfd, &fds);
    int nfds = xfd + 1;
    struct timeval tvbuf, *tvp = nullptr;

    if (tfd >= 0) {
      if (state == PLAYING) {
        FD_SET(tfd, &fds);
        if (tfd + 1 > nfds) nfds = tfd + 1;
      }
    } else if (state == PLAYING) {
      int64_t remNs = nextStep - now_ns();
      if (remNs < 0) remNs = 0;
      tvbuf.tv_sec = (time_t)(remNs / 1000000000LL);
      tvbuf.tv_usec = (suseconds_t)((remNs % 1000000000LL) / 1000LL);
      tvp = &tvbuf;
    }

    int r = select(nfds, &fds, nullptr, nullptr, tvp);
    if (r < 0) { if (errno == EINTR) continue; break; }

    // 1) Drain pending input first so key presses are never delayed.
    if (FD_ISSET(xfd, &fds) || XPending(dpy)) {
      while (XPending(dpy)) {
        XEvent e;
        XNextEvent(dpy, &e);
        handle_event(e);
        if (!running) break;
      }
      if (!running) break;
    }

    // 2) Resync timer on state transitions or immediate turn steps.
    if (state != prevState || resyncTimer) {
      if (state == PLAYING) {
        nextStep = now_ns() + step_ns();
        arm_timer(nextStep);
      } else {
        disarm_timer();
      }
      prevState = state;
      resyncTimer = false;
    } else if (state == PLAYING) {
      // 3) Advance simulation on scheduled timer expiration.
      bool due = false;
      if (tfd >= 0) {
        if (FD_ISSET(tfd, &fds)) {
          uint64_t expirations = 0;
          ssize_t n = read(tfd, &expirations, sizeof(expirations));
          (void)n;
          due = true;
        }
      } else {
        if (now_ns() >= nextStep) due = true;
      }
      if (due) {
        step();
        if (state == PLAYING) {
          nextStep += step_ns();
          int64_t now = now_ns();
          if (now - nextStep > step_ns()) nextStep = now + step_ns();
          arm_timer(nextStep);
        } else {
          disarm_timer();
          prevState = state;
        }
      }
    }

    // 4) Repaint only when visual state actually changed.
    if (dirty) render();
  }

  if (tfd >= 0) close(tfd);
  XFreeGC(dpy, gc);
  XFreePixmap(dpy, back);
  XDestroyWindow(dpy, win);
  XCloseDisplay(dpy);
  return 0;
}
