/* See LICENSE file for copyright and license details. */
#include <X11/XF86keysym.h>
#ifndef _EVDEVK
#define _EVDEVK(_v) (0x10081000 + (_v))
#endif
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#ifdef XINERAMA
#include <X11/extensions/Xinerama.h>
#endif
#include <X11/Xft/Xft.h>
#include <X11/Xresource.h>

#include "drw.h"
#include "util.h"
#include "../sxmo-dwm/dwm_plugin.h"
#include "adaptive_menu.h"
#include "neoui.h"
#include "dmenu_t9_cycle.h"

#ifndef N_
#define N_(s) (s)
#endif

#define INTERSECT(x,y,w,h,r)  (MAX(0, MIN((x)+(w),(r).x_org+(r).width)  - MAX((x),(r).x_org)) \
                             * MAX(0, MIN((y)+(h),(r).y_org+(r).height) - MAX((y),(r).y_org)))
#define LENGTH(X)             (sizeof X / sizeof X[0])
#define TEXTW(X)              (drw_fontset_getwidth(drw, (X)) + lrpad)
#define NUMBERSMAXDIGITS      100
#define NUMBERSBUFSIZE        (NUMBERSMAXDIGITS * 2) + 1

#define DMENU_PID_PATH        "/tmp/dwm_plugin_dmenu.pid"
#define DMENU_LOCK_PATH       "/tmp/dwm_plugin_dmenu.lock"
#define DMENU_FIFO_PATH       "/tmp/dwm_plugin_dmenu.fifo"
#define DMENU_SOCK_PATH       "/tmp/dwm_plugin_dmenu.sock"
#define DMENU_ACTIVE_PATH     "/tmp/dwm_plugin_dmenu.active"

enum { SchemeNorm, SchemeSel, SchemeOut, SchemeNormHighlight, SchemeSelHighlight, SchemeLast };
enum { MODE_NONE = 0, MODE_CLIENT = 1, MODE_BUILTIN = 2 };

struct item {
  char *text;
  char *canon_key;
  char *action;
  int loop;
  struct item *left, *right;
  int out;
  struct adaptive_item_meta adapt;
};

static char numbers[NUMBERSBUFSIZE] = "";
static char text[BUFSIZ] = "";
static char *embed;
static int bh, item_bh, mw, mh;
static int win_x = 0, win_y = 24, win_w = 0, win_h = 0;
static int default_lines = 10;
static int input_rows;
static int avail_h_cached = 296;
static int inputw = 0, promptw;
static int lrpad;
static size_t cursor;
static struct item *items = NULL;
static size_t items_count = 0;
static size_t items_cap = 0;
static struct item *matches, *matchend;
static struct item *prev, *curr, *next, *sel, *nav;
static int mon = -1, screen;
static int use_text_input = 0; /* selection/output mode: with -t, Shift inverts item vs typed text */
static int engage_ime = 0;     /* built-in zero-lag multi-tap T9 by default; -ime enables XIM */
static int initialindex = 0;
static int managed = 0;
static int curpos = 0, oldcurlen = 0;

#define T9_KEY_STAR  10
#define T9_KEY_POUND 11

static int t9_mode = T9_LOWER;
static int t9_prev_mode = T9_LOWER;
static int t9_layout_start = 0;
static int t9_layout_idx = 0;
static int t9_prev_layout_idx = 0;
static int t9_last_key = -1;
static int t9_tap_idx = 0;
static int t9_last_upper = 0;
static long long t9_last_ms = 0;
static int dmenu_render_opcode = -1;
static int (*dmenu_xerror_prev)(Display *, XErrorEvent *) = NULL;

static int
dmenu_xerror(Display *disp, XErrorEvent *ee)
{
  if (ee->error_code == BadWindow || ee->error_code == BadDrawable)
    return 0;
  if (dmenu_render_opcode > 0 && ee->request_code == dmenu_render_opcode) {
    static unsigned int render_err_logged = 0;
    if (render_err_logged < 8) {
      render_err_logged++;
      fprintf(stderr, "dmenu: ignoring non-fatal RENDER error: minor=%d, error=%d\n",
              ee->minor_code, ee->error_code);
    }
    return 0;
  }
  {
    static int in_xerror = 0;
    if (in_xerror)
      return 0;
    in_xerror = 1;
    if (dmenu_xerror_prev && dmenu_xerror_prev != dmenu_xerror) {
      int rc = dmenu_xerror_prev(disp, ee);
      in_xerror = 0;
      return rc;
    }
    in_xerror = 0;
    return 0;
  }
}
static int t9_held_key = -1;
static long long t9_held_since_ms = 0;
static int t9_longpress_done = 0;

static int daemon_mode = 0;
static int menu_active = 0;
static int menu_mode = MODE_NONE;
static int active_client_fd = -1;
static char parents[16][64], settings_return[64];
static int settings_pos;
static int parent_pos[16], depth;
static char current_builtin_menu[64] = "";
static int adaptive_menu_active = 0;
static char pending_keep_key[ADAPTIVE_KEY_MAX] = "";
static char *session_prompt = NULL;

static int soft_pending = 0;
static long long soft_deadline = 0;
static long long start_ignore = 0;
static int initial_released = 1;
static int init_soft_mask = 0;
static long long init_soft_ms = 0;

static Atom clip, utf8;
static Display *dpy;
static Window root, parentwin, win;
static Window prevfocuswin = None;
static XIC xic;

static Drw *drw;
static Clr *scheme[SchemeLast];

static char *colors[SchemeLast][2];
static const char *fonts[3] = { NULL, NULL, NULL };
static char xres_font_main[256] = "";
static char xres_font_icon[256] = "";
static time_t last_xres_mtime = 0;
static long last_xres_nsec = 0;

#include "config.h"

static int (*fstrncmp)(const char *, const char *, size_t) = strncmp;
static char *(*fstrstr)(const char *, const char *) = strstr;

/* Sxmo Nerd Font Icons */
static const char *ICON_ARD = "\xe2\x86\x93";
static const char *ICON_ARU = "\xe2\x86\x91";
static const char *ICON_BEL = "\xef\x83\xb3";
static const char *ICON_BTH = "\xef\x8a\x93";
static const char *ICON_CAM = "\xef\x80\xb0";
static const char *ICON_CFG = "\xee\x98\x95";
static const char *ICON_CLK = "\xf3\xb0\xa5\x94";
static const char *ICON_CAL = "\xef\x81\xb3";
static const char *ICON_CLS = "\xf3\xb0\x85\x96";
static const char *ICON_DIR = "\xef\x81\xbc";
static const char *ICON_FLL = "\xf3\xb0\x89\x84";
static const char *ICON_GRD = "\xf3\xb0\x80\xbb";
static const char *ICON_INF = "\xef\x84\xa9";
static const char *ICON_LCK = "\xef\x80\xa3";
static const char *ICON_MNU = "\xef\x83\x89";
static const char *ICON_MSG = "\xf3\xb0\x8d\xa6";
static const char *ICON_MUS = "\xf3\xb0\x8e\x88";
static const char *ICON_NET = "\xf3\xb0\x80\x82";
static const char *ICON_OUT = "\xf3\xb0\x8d\x83";
static const char *ICON_PHL = "\xf3\xb0\x8f\xb9";
static const char *ICON_PHN = "\xf3\xb0\x8f\xb2";
static const char *ICON_PLK = "\xf3\xb0\x8f\xb8";
static const char *ICON_PWR = "\xe2\x8f\xbb";
static const char *ICON_RLD = "\xef\x80\xa1";
static const char *ICON_TOF = "\xef\x88\x84";
static const char *ICON_TON = "\xef\x88\x85";
static const char *ICON_TRM = "\xee\x9e\xa2";
static const char *ICON_USR = "\xf3\xb0\x80\x84";
static const char *ICON_WIN = "\xef\x8b\x90";
static const char *ICON_ZZZ = "\xef\x86\x86";
static const char *ICON_SAV = "\xf3\xb0\x86\x93";
static const char *ICON_PST = "\xef\x83\xaa";
static const char *ICON_ITM = "\xef\x83\x9a";
static const char *ICON_CPY = "\xef\x83\x85";
static const char *ICON_ZMI = "\xf3\xb0\x9b\xad";
static const char *ICON_ZMO = "\xf3\xb0\x9b\xac";
static const char *ICON_A2X = "\xe2\x87\x84";
static const char *ICON_KBD = "\xef\x84\x9c";
static const char *ICON_THM = "\xf3\xb0\x8f\x98";
static const char *ICON_GAM = "\xf3\xb0\x8a\xb4";
static const char *ICON_EML = "\xf3\xb0\x87\xae";
static const char *ICON_GLB = "\xef\x82\xac";
static const char *ICON_MAP = "\xf3\xb0\x8d\x8d";
static const char *ICON_SHD = "\xef\x84\xb2";
static const char *ICON_PLN = "\xf3\xb0\x80\x9d";
static const char *ICON_MDD = "\xf3\xb0\x84\xa2";
static const char *ICON_SCN = "\xf3\xb0\x9a\xab";
static const char *ICON_2FA = "\xf3\xb0\xa6\xaf";
static const char *ICON_CLC = "\xf3\xb0\x83\xac";

static void drawmenu(void);
static void show_menu(void);
static void hide_menu(void);
static void open_builtin_menu(const char *menu_name, int keep_idx);
static void load_dmenu_xresources(void);
static void reload_dmenu_theme(void);

static char *
cistrstr(const char *s, const char *sub)
{
  if (!s || !sub)
    return NULL;
  if (!sub[0])
    return (char *)s;

  for (const char *p = s; *p; ) {
    const char *a = p;
    const char *b = sub;
    while (*a && *b) {
      size_t la = 0, lb = 0;
      uint32_t ca = adaptive_fold_cp(adaptive_decode_utf8_cp(a, &la));
      uint32_t cb = adaptive_fold_cp(adaptive_decode_utf8_cp(b, &lb));
      if (la == 0 || lb == 0 || ca != cb)
        break;
      a += la;
      b += lb;
    }
    if (!*b)
      return (char *)p;
    size_t step = 0;
    (void)adaptive_decode_utf8_cp(p, &step);
    p += (step > 0) ? step : 1;
  }
  return NULL;
}

static void
appenditem(struct item *item, struct item **list, struct item **last)
{
  if (*last)
    (*last)->right = item;
  else
    *list = item;

  item->left = *last;
  item->right = NULL;
  *last = item;
}

static void
free_items(void)
{
  if (items) {
    for (size_t i = 0; i < items_count; i++) {
      free(items[i].text);
      free(items[i].canon_key);
      free(items[i].action);
    }
    free(items);
  }
  items = NULL;
  items_count = 0;
  items_cap = 0;
  matches = matchend = prev = curr = next = sel = NULL;
}

static void
add_menu_item_key(const char *label, const char *canon_key, const char *action, int loop)
{
  if (items_count + 2 > items_cap) {
    size_t new_cap = items_cap ? items_cap * 2 : 64;
    struct item *nitems = realloc(items, new_cap * sizeof(*items));
    if (!nitems)
      return;
    items = nitems;
    items_cap = new_cap;
  }
  items[items_count].text = strdup(label ? label : "");
  items[items_count].canon_key = (canon_key && canon_key[0]) ? strdup(canon_key) : NULL;
  items[items_count].action = action ? strdup(action) : NULL;
  items[items_count].loop = loop;
  items[items_count].out = 0;
  items[items_count].left = NULL;
  items[items_count].right = NULL;
  memset(&items[items_count].adapt, 0, sizeof(items[items_count].adapt));
  items[items_count].adapt.pin_role = ADAPT_NORMAL;
  items_count++;
  items[items_count].text = NULL;
  items[items_count].canon_key = NULL;
  items[items_count].action = NULL;
  items[items_count].loop = 0;
  items[items_count].out = 0;
  items[items_count].left = NULL;
  items[items_count].right = NULL;
  memset(&items[items_count].adapt, 0, sizeof(items[items_count].adapt));
  items[items_count].adapt.pin_role = ADAPT_NORMAL;
}

static void
add_menu_item(const char *label, const char *action, int loop)
{
  add_menu_item_key(label, NULL, action, loop);
}

static int
has_item_clean_title(const char *clean_title)
{
  if (!clean_title || !clean_title[0])
    return 0;
  char existing[ADAPTIVE_KEY_MAX];
  for (size_t i = 0; i < items_count; i++) {
    if (items[i].text) {
      adaptive_extract_clean_title(items[i].text, existing, sizeof(existing));
      if (strcmp(existing, clean_title) == 0)
        return 1;
    }
    if (items[i].canon_key) {
      adaptive_extract_clean_title(items[i].canon_key, existing, sizeof(existing));
      if (strcmp(existing, clean_title) == 0)
        return 1;
    }
  }
  return 0;
}

static int
adaptive_cmp_items(const void *pa, const void *pb)
{
  const struct item *a = (const struct item *)pa;
  const struct item *b = (const struct item *)pb;
  return adaptive_cmp_meta(&a->adapt, &b->adapt);
}

static int
adaptive_cmp_search_ptrs(const void *pa, const void *pb)
{
  const struct item *a = *(const struct item *const *)pa;
  const struct item *b = *(const struct item *const *)pb;
  return adaptive_cmp_search(&a->adapt, &b->adapt);
}

static void
apply_adaptive_menu_sort(const char *keep_clean_key, int *io_keep_idx)
{
  adaptive_menu_active = 1;
  if (items_count > 0) {
    for (size_t i = 0; i < items_count; i++) {
      items[i].adapt.base_order = (int)i;
      items[i].adapt.pin_role =
          adaptive_classify_item(items[i].text, items[i].action);
      items[i].adapt.use_count = 0;
      items[i].adapt.last_used = 0;
      items[i].adapt.match_tier = 0;
      if (items[i].adapt.pin_role == ADAPT_NORMAL) {
        adaptive_lookup_usage_key(items[i].canon_key, items[i].text,
                                  &items[i].adapt.use_count,
                                  &items[i].adapt.last_used);
      }
    }
    qsort(items, items_count, sizeof(*items), adaptive_cmp_items);
  }
  if (keep_clean_key && keep_clean_key[0] && io_keep_idx) {
    char clean[ADAPTIVE_KEY_MAX];
    char ckey[ADAPTIVE_KEY_MAX];
    for (size_t i = 0; i < items_count; i++) {
      adaptive_extract_clean_title(items[i].text, clean, sizeof(clean));
      ckey[0] = '\0';
      if (items[i].canon_key && items[i].canon_key[0])
        adaptive_extract_clean_title(items[i].canon_key, ckey, sizeof(ckey));
      if (strcmp(clean, keep_clean_key) == 0 ||
          (ckey[0] && strcmp(ckey, keep_clean_key) == 0)) {
        *io_keep_idx = (int)i;
        break;
      }
    }
  }
}

static int
dmenu_has_external_keyboard(void)
{
  static time_t last_dev_sec = 0;
  static long last_dev_nsec = 0;
  static int cached = 0;
  struct stat st;
  if (stat("/dev/input", &st) == 0) {
    if (st.st_mtim.tv_sec == last_dev_sec &&
        st.st_mtim.tv_nsec == last_dev_nsec) {
      return cached;
    }
    last_dev_sec = st.st_mtim.tv_sec;
    last_dev_nsec = st.st_mtim.tv_nsec;
  }
  FILE *fp = fopen("/proc/bus/input/devices", "r");
  if (!fp) {
    cached = 0;
    return 0;
  }
  char line[512];
  int is_ext_bus = 0;
  int has_kbd = 0;
  int has_qwerty = 0;
  int found = 0;
  while (fgets(line, sizeof(line), fp)) {
    if (line[0] == '\n' || line[0] == '\r') {
      if (is_ext_bus && has_kbd && has_qwerty) {
        found = 1;
        break;
      }
      is_ext_bus = 0;
      has_kbd = 0;
      has_qwerty = 0;
      continue;
    }
    if (strncmp(line, "I: ", 3) == 0) {
      if (strstr(line, "Bus=0005") || strstr(line, "Bus=0003"))
        is_ext_bus = 1;
    } else if (is_ext_bus && strncmp(line, "H: Handlers=", 12) == 0) {
      if (strstr(line + 12, "kbd"))
        has_kbd = 1;
    } else if (is_ext_bus && strncmp(line, "B: KEY=", 7) == 0) {
      const char *p = line + 7;
      const char *last_tok = p;
      while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '\n' || *p == '\r') break;
        last_tok = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') p++;
      }
      unsigned long long mask = strtoull(last_tok, NULL, 16);
      if ((mask & 0x3ffc0000ULL) == 0x3ffc0000ULL)
        has_qwerty = 1;
    }
  }
  if (!found && is_ext_bus && has_kbd && has_qwerty)
    found = 1;
  fclose(fp);
  cached = found;
  return cached;
}

static void
sync_t9_layout_from_config(int reset_to_active)
{
  int cnt = neoui_kbd_layout_count();
  int act = neoui_kbd_active_index();
  if (cnt < 1)
    cnt = 1;
  if (act < 0 || act >= cnt)
    act = 0;
  if (reset_to_active || t9_layout_start < 0 || t9_layout_start >= cnt)
    t9_layout_start = act;
  if (reset_to_active || t9_layout_idx < 0 || t9_layout_idx >= cnt)
    t9_layout_idx = t9_layout_start;
  if (reset_to_active || t9_prev_layout_idx < 0 || t9_prev_layout_idx >= cnt)
    t9_prev_layout_idx = t9_layout_idx;
  if ((!neoui_kbd_is_cased_at(t9_layout_idx) ||
       neoui_kbd_is_pinyin_at(t9_layout_idx)) &&
      (t9_mode == T9_SHIFT || t9_mode == T9_UPPER)) {
    t9_mode = T9_LOWER;
  }
}

static void
apply_dmenu_xkb(const char *xkb_layout)
{
  if (!xkb_layout || !xkb_layout[0])
    return;
  pid_t pid = fork();
  if (pid == 0) {
    if (fork() == 0) {
      setsid();
      int nfd = open("/dev/null", O_RDWR);
      if (nfd >= 0) {
        dup2(nfd, STDIN_FILENO);
        dup2(nfd, STDOUT_FILENO);
        dup2(nfd, STDERR_FILENO);
        if (nfd > 2)
          close(nfd);
      }
      execlp("setxkbmap", "setxkbmap", xkb_layout, (char *)NULL);
      _exit(0);
    }
    _exit(0);
  } else if (pid > 0) {
    int st = 0;
    (void)waitpid(pid, &st, 0);
  }
}

static const char *
t9_mode_badge(int mode)
{
  static char badge_buf[32];
  const char *lay = neoui_kbd_layout_at(t9_layout_idx);
  const char *short_id = neoui_kbd_layout_badge_at(t9_layout_idx);
  if (!lay || !lay[0])
    lay = "us";
  if (!short_id || !short_id[0])
    short_id = lay;
  if (dmenu_has_external_keyboard()) {
    if (strcmp(lay, "us") == 0)
      return "[KBD]";
    snprintf(badge_buf, sizeof(badge_buf), "[KBD:%s]", short_id);
    return badge_buf;
  }
  if (mode == T9_SYM)
    return "[Sym]";
  if (mode == T9_NUM)
    return "[123]";
  if (strcmp(lay, "us") == 0) {
    switch (mode) {
    case T9_SHIFT: return "[Abc]";
    case T9_UPPER: return "[ABC]";
    default:       return "[abc]";
    }
  }
  if (!neoui_kbd_is_cased_at(t9_layout_idx) || neoui_kbd_is_pinyin_at(t9_layout_idx)) {
    snprintf(badge_buf, sizeof(badge_buf), "[%s]", short_id);
  } else if (strcmp(lay, "ru") == 0 || strcmp(lay, "ua") == 0) {
    const char *c = (mode == T9_SHIFT) ? "Абв" : (mode == T9_UPPER ? "АБВ" : "абв");
    snprintf(badge_buf, sizeof(badge_buf), "[%s:%s]", short_id, c);
  } else {
    const char *c = (mode == T9_SHIFT) ? "Abc" : (mode == T9_UPPER ? "ABC" : "abc");
    snprintf(badge_buf, sizeof(badge_buf), "[%s:%s]", short_id, c);
  }
  return badge_buf;
}

static void
refresh_status_time(const char *status_dir)
{
  char path[512], tbuf[128];
  const char *fmt = getenv("SXMO_STATUS_DATE_FORMAT");
  time_t now;
  struct tm lt;
  FILE *fp;

  if (!fmt || !*fmt)
    fmt = "%H:%M";
  now = time(NULL);
  if (!localtime_r(&now, &lt))
    return;
  if (!strftime(tbuf, sizeof(tbuf), fmt, &lt))
    return;
  snprintf(path, sizeof(path), "%s/099-time", status_dir);
  fp = fopen(path, "w");
  if (fp) {
    fprintf(fp, " %s\n", tbuf);
    fclose(fp);
  }
}

static void
write_status_cache(const char *base, const char *status_line)
{
  char path[512];
  FILE *fp;

  snprintf(path, sizeof(path), "%s/sxmo_status_bar_cache", base);
  fp = fopen(path, "w");
  if (fp) {
    fprintf(fp, "%s\n", status_line);
    fclose(fp);
  }
}

static void
update_t9_status_indicator(void)
{
  const char *rdir = getenv("XDG_RUNTIME_DIR");
  const char *base = (rdir && rdir[0]) ? rdir : "/run/user/10000";
  const char *status_name = getenv("SXMO_STATUS_NAME");
  const char *badge = t9_mode_badge(t9_mode);
  char path[512], status_dir[512];
  FILE *fp;

  if (!status_name || !*status_name)
    status_name = "default";
  snprintf(path, sizeof(path), "%s/sxmo_status", base);
  mkdir(path, 0755);
  snprintf(status_dir, sizeof(status_dir), "%s/sxmo_status/%s", base,
           status_name);
  mkdir(status_dir, 0755);

  snprintf(path, sizeof(path), "%s/sxmo_t9_mode", base);
  fp = fopen(path, "w");
  if (fp) {
    fprintf(fp, "%s\n", badge);
    fclose(fp);
  }
  snprintf(path, sizeof(path), "%s/005-input-method", status_dir);
  fp = fopen(path, "w");
  if (fp) {
    fprintf(fp, "%s\n", badge);
    fclose(fp);
  }

  /* The statusbar hook skips periodics while the panel is dark. Refresh the
   * clock here so opening dmenu or changing T9 mode after unlock cannot
   * republish a stale root WM_NAME from the cached status files. */
  refresh_status_time(status_dir);

  if (dpy && root) {
    DIR *dir = opendir(status_dir);
    if (dir) {
      char names[32][64];
      int count = 0;
      struct dirent *ent;
      while ((ent = readdir(dir)) != NULL && count < 32) {
        if (ent->d_name[0] == '.')
          continue;
        snprintf(names[count], sizeof(names[count]), "%s", ent->d_name);
        count++;
      }
      closedir(dir);
      for (int i = 0; i < count - 1; i++) {
        for (int j = i + 1; j < count; j++) {
          if (strcmp(names[i], names[j]) > 0) {
            char tmp[64];
            memcpy(tmp, names[i], sizeof(tmp));
            memcpy(names[i], names[j], sizeof(names[i]));
            memcpy(names[j], tmp, sizeof(names[j]));
          }
        }
      }
      char status_line[512];
      size_t pos = 0;
      status_line[0] = '\0';
      for (int i = 0; i < count; i++) {
        char fpath[640];
        snprintf(fpath, sizeof(fpath), "%s/%s", status_dir, names[i]);
        FILE *sfp = fopen(fpath, "r");
        if (!sfp)
          continue;
        char lbuf[128];
        if (fgets(lbuf, sizeof(lbuf), sfp)) {
          size_t len = strlen(lbuf);
          while (len > 0 && (lbuf[len - 1] == '\n' || lbuf[len - 1] == '\r'))
            lbuf[--len] = '\0';
          if (len > 0 && pos + len + 2 < sizeof(status_line)) {
            if (pos > 0)
              status_line[pos++] = ' ';
            memcpy(status_line + pos, lbuf, len);
            pos += len;
            status_line[pos] = '\0';
          }
        }
        fclose(sfp);
      }
      if (pos > 0) {
        write_status_cache(base, status_line);
        XStoreName(dpy, root, status_line);
        XFlush(dpy);
      }
    }
  }
}

static void
reset_t9_state(void)
{
  t9_last_key = -1;
  t9_tap_idx = 0;
  t9_last_ms = 0;
  t9_held_key = -1;
  t9_held_since_ms = 0;
  t9_longpress_done = 0;
}

static void
reset_session_defaults(int case_insensitive, const char *new_prompt)
{
  free_items();
  adaptive_menu_active = 0;
  topbar = 1;
  centered = 0;
  input_rows = 0;
  use_text_input = 0;
  initialindex = 0;
  fstrncmp = case_insensitive ? strncasecmp : strncmp;
  fstrstr = case_insensitive ? cistrstr : strstr;
  free(session_prompt);
  session_prompt = new_prompt ? strdup(new_prompt) : NULL;
  prompt = session_prompt;
  text[0] = '\0';
  cursor = 0;
  curpos = 0;
  oldcurlen = 0;
  inputw = 0;
  reset_t9_state();
  if (prompt && (strstr(prompt, "PIN") || strstr(prompt, "PUK") || strstr(prompt, "DDMMAAAA") || strstr(prompt, "HHMM")))
    t9_mode = T9_NUM;
  else
    t9_mode = T9_LOWER;
}

static void
calcoffsets(void)
{
  int i, n;

  if (lines > 0)
    n = MAX(1, (int)lines - input_rows) * bh;
  else
    n = mw - (promptw + inputw + TEXTW("<") + TEXTW(">"));
  for (i = 0, next = curr; next; next = next->right)
    if ((i += (lines > 0) ? bh : MIN(TEXTW(next->text), n)) > n)
      break;
  for (i = 0, prev = curr; prev && prev->left; prev = prev->left)
    if ((i += (lines > 0) ? bh : MIN(TEXTW(prev->left->text), n)) > n)
      break;
}

static int
ignore_xerror(Display *d, XErrorEvent *ee)
{
  (void)d;
  (void)ee;
  return 0;
}

static void
mark_menu_active(int active)
{
  if (active) {
    int fd = open(DMENU_ACTIVE_PATH, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) {
      (void)write(fd, "1\n", 2);
      close(fd);
    }
  } else {
    unlink(DMENU_ACTIVE_PATH);
  }
}

static void
cleanup(void)
{
  size_t i;

  mark_menu_active(0);
  if (xic) {
    XUnsetICFocus(xic);
    XDestroyIC(xic);
    xic = NULL;
  }
  XUngrabKey(dpy, AnyKey, AnyModifier, root);
  XUngrabKeyboard(dpy, CurrentTime);
  XSetErrorHandler(ignore_xerror);
  if (prevfocuswin && prevfocuswin != win && prevfocuswin != PointerRoot)
    XSetInputFocus(dpy, prevfocuswin, RevertToParent, CurrentTime);
  free_items();
  free(session_prompt);
  session_prompt = NULL;
  for (i = 0; i < SchemeLast; i++)
    free(scheme[i]);
  drw_free(drw);
  XSync(dpy, False);
  XCloseDisplay(dpy);
}

static void
drawhighlights(struct item *item, int x, int y, int maxw)
{
  char restorechar, tokens[sizeof text], *highlight, *token;
  int indentx, highlightlen;

  if (drw->rtl || neoui_text_is_rtl(item->text))
    return;

  drw_setscheme(drw, scheme[item == sel ? SchemeSelHighlight : SchemeNormHighlight]);
  strcpy(tokens, text);
  for (token = strtok(tokens, " "); token; token = strtok(NULL, " ")) {
    highlight = fstrstr(item->text, token);
    while (highlight) {
      highlightlen = highlight - item->text;
      restorechar = *highlight;
      item->text[highlightlen] = '\0';
      indentx = TEXTW(item->text);
      item->text[highlightlen] = restorechar;

      restorechar = highlight[strlen(token)];
      highlight[strlen(token)] = '\0';
      drw_text(
        drw,
        x + indentx - (lrpad / 2) - 1,
        y,
        MIN(maxw - indentx, TEXTW(highlight) - lrpad),
        (lines > 0 ? item_bh : bh), 0, highlight, 0
      );
      highlight[strlen(token)] = restorechar;

      if (strlen(highlight) - strlen(token) < strlen(token))
        break;
      highlight = fstrstr(highlight + strlen(token), token);
    }
  }
}

static long long dmenu_now_ms(void);
static char marquee_label[1024];
static struct item *marquee_item;
static long long marquee_start, marquee_last_draw;
static int marquee_active;
static int
marquee_offset(struct item *item, int overflow)
{
  long long now = dmenu_now_ms();
  if (marquee_item != item || strcmp(marquee_label, item->text) != 0) {
    marquee_item = item;
    snprintf(marquee_label, sizeof(marquee_label), "%s", item->text);
    marquee_start = now;
  }
  marquee_active = 1;
  long long travel = (long long)overflow * 1000 / 35;
  if (travel < 1) travel = 1;
  long long t = (now - marquee_start) % (2 * travel + 1800);
  if (t < 900) return 0;
  t -= 900;
  if (t < travel) return (int)(t * overflow / travel);
  t -= travel;
  if (t < 900) return overflow;
  t -= 900;
  return MAX(0, overflow - (int)(t * overflow / travel));
}

/* Decorate at paint time so script choices, search and saved usage keys
 * retain their original values. Keep existing Nerd Font and symbol prefixes. */
static const char *
leo_row_icon(const struct item *item)
{
  const char *s = item->text;
  if (!s || !*s) return NULL;
  gunichar first = g_utf8_get_char_validated(s, -1);
  if (g_unichar_type(first) == G_UNICODE_PRIVATE_USE ||
      (first >= 0x2190 && first <= 0x2bff)) return NULL;
  if (menu_mode == MODE_BUILTIN) {
    if (!strcmp(current_builtin_menu, "timezone")) return ICON_CLK;
    if (!strcmp(current_builtin_menu, "sthotkeys")) return ICON_KBD;
    if (!strncmp(current_builtin_menu, "confirm_", 8))
      return !strcmp(s, neoui_tr("Yes")) ? neoui_icon("check") : ICON_CLS;
    if (!strcmp(current_builtin_menu, "wm")) return ICON_WIN;
    if (!strcmp(current_builtin_menu, "scripts")) return ICON_TRM;
    if (!strcmp(current_builtin_menu, "applications")) return ICON_GRD;
  }
  if (!strcmp(s, "Sim") || !strcmp(s, "Instalar")) return neoui_icon("check");
  if (!strcmp(s, "Não") || !strcmp(s, "Voltar")) return ICON_CLS;
  if (prompt && !strncmp(prompt, "CPU:", 4)) return ICON_CFG;
  if (prompt && !strcmp(prompt, "Loja de aplicativos")) return ICON_GRD;
  return ICON_ITM;
}

static int
drawitem(struct item *item, int x, int y, int w)
{
  if (item == sel)
    drw_setscheme(drw, scheme[SchemeSel]);
  else if (item->out)
    drw_setscheme(drw, scheme[SchemeOut]);
  else
    drw_setscheme(drw, scheme[SchemeNorm]);

  const char *icon = lines > 0 ? leo_row_icon(item) : NULL;
  if (icon && w > 48) {
    drw_text(drw, x, y, 24, item_bh, 4, icon, 0);
    x += 24;
    w -= 24;
  }
  int overflow = (int)TEXTW(item->text) - w;
  if (item == sel && lines > 0 && w > 0 && overflow > 0 && strlen(item->text) < sizeof(marquee_label))
    return drw_text_scroll(drw, x, y, w, item_bh, lrpad / 2, item->text, marquee_offset(item, overflow));
  int r = drw_text(drw, x, y, w, (lines > 0 ? item_bh : bh), lrpad / 2, item->text, 0);
  drawhighlights(item, x, y, w);
  return r;
}

static void
recalculatenumbers(void)
{
  unsigned int numer = 0, denom = 0;
  struct item *item;
  if (matchend) {
    numer++;
    for (item = matchend; item && item->left; item = item->left)
      numer++;
  }
  for (item = items; item && item->text; item++)
    denom++;
  if (!engage_ime) {
    const char *badge = t9_mode_badge(t9_mode);
    if (numer == denom)
      snprintf(numbers, NUMBERSBUFSIZE, "%s %d", badge, numer);
    else
      snprintf(numbers, NUMBERSBUFSIZE, "%s %d/%d", badge, numer, denom);
  } else {
    if (numer == denom)
      snprintf(numbers, NUMBERSBUFSIZE, "%d", numer);
    else
      snprintf(numbers, NUMBERSBUFSIZE, "%d/%d", numer, denom);
  }
}

/* LEO quick panel: six tiles and two +/- control rows.  The original
 * item/action table remains authoritative, including toggle refresh. */
static int
leo_quick_panel(void)
{
  return menu_mode == MODE_BUILTIN && strcmp(current_builtin_menu, "quick") == 0
      && items_count == 11 && mw >= 180 && mh >= 180 && !text[0];
}

static int leo_brightness, leo_volume, leo_music;
static const int leo_quick_order[] = {0, 1, 2, 3, 4, 5, 7, 6, 9, 8, 10};

static int
leo_quick_position(void)
{
  for (int i = 0; i < 11; ++i)
    if (sel == &items[leo_quick_order[i]]) return i;
  return 0;
}

static void
leo_quick_center(int x, int y, int w, int h, const char *str)
{
  int pad = MAX(0, (w - (int)drw_fontset_getwidth(drw, str)) / 2);
  drw_text(drw, x, y, w, h, pad, str, 0);
}

static int leo_grid(void)
{
  return menu_mode == MODE_BUILTIN && !strcmp(current_builtin_menu,"sys")
      && items_count == 12 && !text[0] && mw >= 180 && mh >= 200;
}

static void leo_grid_draw(void)
{
  const char *pt[] = {"Telefone","SMS","Contatos","Internet","Mídia","Arquivos",
                      "Agenda","Apps","Loja","Jogos","Config.","Mais"};
  const char *en[] = {"Phone","Texts","Contacts","Internet","Media","Files",
                      "Planner","Apps","Store","Games","Settings","More"};
  const char **labels = !strncmp(neoui_i18n_locale(),"pt",2) ? pt : en;
  PangoLayout *layout = drw->fonts->layout;
  PangoFontDescription *old = pango_font_description_copy(pango_layout_get_font_description(layout));
  PangoFontDescription *font = pango_font_description_from_string("DejaVuSansM Nerd Font 36px");
  PangoFontDescription *small = pango_font_description_from_string("Sans 13px");
  drw_setscheme(drw, scheme[SchemeNorm]);
  drw_rect(drw,0,0,mw,mh,1,1);
  for (int i=0;i<12;i++) {
    int x=i%3*mw/3+2, y=i/3*mh/4+2, w=mw/3-4, h=mh/4-4;
    drw_setscheme(drw, scheme[sel==items+i ? SchemeSel : SchemeOut]);
    drw_rect(drw,x,y,w,h,1,1);
    char icon[16];
    snprintf(icon,sizeof icon,"%.*s",(int)strcspn(items[i].text," "),items[i].text);
    pango_layout_set_font_description(layout,font);
    leo_quick_center(x,y,w,h-21,icon);
    pango_layout_set_font_description(layout,small);
    leo_quick_center(x,y+h-21,w,21,labels[i]);
    if(sel==items+i) drw_rect(drw,x,y,w-1,h-1,0,0);
  }
  pango_layout_set_font_description(layout,old);
  pango_font_description_free(old);
  pango_font_description_free(font);
  pango_font_description_free(small);
  drw_map(drw,win,0,0,mw,mh);
}

static void
leo_quick_bounds(int i, int *x, int *y, int *w, int *h)
{
  int gap = 6, margin = 8, header = MAX(24, bh);
  int controls = MAX(22, bh);
  int tile_h = MAX(32, (mh - header - 3 * controls - 4 * gap) / 2);
  int tile_w = (mw - 2 * margin - 2 * gap) / 3;
  int lower = header + 2 * tile_h + 3 * gap;
  if (i < 6) {
    *x = margin + (i % 3) * (tile_w + gap);
    *y = header + gap + (i / 3) * (tile_h + gap);
    *w = tile_w; *h = tile_h;
  } else if (i < 10) {
    *w = MAX(26, mw / 7);
    *x = mw - margin - (2 - ((i - 6) % 2)) * (*w + gap) + gap;
    *y = lower + ((i - 6) / 2) * (controls + 2);
    *h = controls;
  } else {
    *x = margin; *y = lower + 2 * (controls + 2);
    *w = mw - 2 * margin; *h = MAX(1, MIN(controls, mh - *y));
  }
}

/* X11 primitives keep the panel independent of private-use font coverage. */
static void
leo_quick_icon(int i, int x, int y)
{
  Drawable dst = drw->drawable;
  GC gc = drw->gc;
  XSetForeground(dpy, gc, drw->scheme[ColFg].pixel);
  XSetLineAttributes(dpy, gc, 2, LineSolid, CapRound, JoinRound);
#define LINE(a,b,c,d) XDrawLine(dpy, dst, gc, x+(a), y+(b), x+(c), y+(d))
#define CIRCLE(r) XDrawArc(dpy, dst, gc, x-(r), y-(r), 2*(r), 2*(r), 0, 360*64)
  switch (i) {
  case 0:
    for (int r = 7; r <= 19; r += 6)
      XDrawArc(dpy, dst, gc, x-r, y+9-r, 2*r, 2*r, 45*64, 90*64);
    XFillArc(dpy, dst, gc, x-2, y+7, 5, 5, 0, 360*64);
    break;
  case 1:
    LINE(-8,-7,7,6); LINE(7,6,0,12); LINE(0,12,0,-12);
    LINE(0,-12,7,-6); LINE(7,-6,-8,7);
    break;
  case 2:
    CIRCLE(9); CIRCLE(3);
    LINE(0,-13,0,-8); LINE(0,8,0,13); LINE(-13,0,-8,0); LINE(8,0,13,0);
    break;
  case 3:
    XDrawRectangle(dpy, dst, gc, x-4, y-1, 8, 13);
    LINE(-4,-1,-8,-7); LINE(4,-1,8,-7); LINE(-8,-7,8,-7);
    LINE(0,-11,0,-14); LINE(-6,-11,-8,-13); LINE(6,-11,8,-13);
    LINE(0,3,0,5);
    break;
  case 4:
    LINE(0,-12,0,9); LINE(-11,4,0,-4); LINE(0,-4,11,4);
    LINE(-5,12,0,9); LINE(0,9,5,12);
    break;
  case 5:
    for (int j = -1; j <= 1; j++) {
      int k = j ? -5 : 5;
      LINE(-11,j*8,k-3,j*8); LINE(k+3,j*8,11,j*8);
      XDrawArc(dpy, dst, gc, x+k-3, y+j*8-3, 6, 6, 0, 360*64);
    }
    break;
  }
#undef CIRCLE
#undef LINE
  XSetLineAttributes(dpy, gc, 1, LineSolid, CapButt, JoinMiter);
}

static void
leo_quick_draw(void)
{
  const int pt = strncmp(neoui_i18n_locale(), "pt", 2) == 0;
  PangoLayout *layout = drw->fonts->layout;
  PangoFontDescription *normal = pango_font_description_copy(pango_layout_get_font_description(layout));
  PangoFontDescription *tile = pango_font_description_from_string("Sans 13px");
  const char *names[] = {"Wi-Fi", "Bluetooth", "GPS",
                        pt ? "Lanterna" : "Torch", pt ? "Avião" : "Airplane",
                        pt ? "Config." : "Settings"};
  drw_setscheme(drw, scheme[SchemeNorm]);
  drw_rect(drw, 0, 0, mw, mh, 1, 1);
  drw_text(drw, 8, 0, mw - 16, MAX(24, bh), 0, prompt ? prompt : "", 0);
  for (int i = 0; i < 11; ++i) {
    int x, y, w, h;
    leo_quick_bounds(i, &x, &y, &w, &h);
    struct item *it = &items[leo_quick_order[i]];
    int selected = it == sel;
    int enabled = i < 6 && strstr(it->text, ICON_TON) != NULL;
    drw_setscheme(drw, scheme[selected ? SchemeSel : SchemeOut]);
    drw_rect(drw, x, y, w, h, 1, 1);
    if (i < 6) {
      int ih = h * 3 / 5;
      leo_quick_icon(i, x + w / 2, y + ih / 2 + 2);
      pango_layout_set_font_description(layout, tile);
      leo_quick_center(x + 2, y + ih, w - 4, h - ih - 2, names[i]);
      pango_layout_set_font_description(layout, normal);
      /* A filled dot means on, a ring means off, a dash means unavailable. */
      XSetForeground(dpy, drw->gc, drw->scheme[ColFg].pixel);
      if (enabled)
        XFillArc(dpy, drw->drawable, drw->gc, x+w-14, y+6, 8, 8, 0, 360*64);
      else if (strstr(it->text, ICON_TOF))
        XDrawArc(dpy, drw->drawable, drw->gc, x+w-14, y+6, 7, 7, 0, 360*64);
      else if (i != 5)
        drw_rect(drw, x+w-14, y+9, 8, 2, 1, 0);
    } else {
      const char *label = i == 10 ? (leo_music ? (pt ? "Música" : "Music") : (pt ? "Fechar" : "Close")) : (i % 2 ? "+" : "-");
      leo_quick_center(x + 2, y + 1, w - 4, h - 2, label);
      if (i == 6 || i == 8) {
        drw_setscheme(drw, scheme[SchemeNorm]);
        char value[48];
        snprintf(value, sizeof(value), "%s %d%%", i == 6 ? (pt ? "Brilho" : "Brightness") : "Volume",
                 i == 6 ? leo_brightness : leo_volume);
        pango_layout_set_font_description(layout, tile);
        if (i == 6) {
          drw_text(drw, 5, y, 24, h, 1, neoui_icon("brightness"), 0);
        } else {
          int cy = y + h/2;
          XPoint horn[] = {{5,cy-3},{9,cy-3},{14,cy-8},{14,cy+8},{9,cy+3},{5,cy+3}};
          XSetForeground(dpy, drw->gc, drw->scheme[ColFg].pixel);
          XFillPolygon(dpy, drw->drawable, drw->gc, horn, 6, Nonconvex, CoordModeOrigin);
          if (!leo_volume) {
            XDrawLine(dpy,drw->drawable,drw->gc,17,cy-4,24,cy+4);
            XDrawLine(dpy,drw->drawable,drw->gc,17,cy+4,24,cy-4);
          }
          for (int k=0; k<3 && leo_volume>33*k; k++) {
            int r=4+3*k;
            XDrawArc(dpy,drw->drawable,drw->gc,14-r,cy-r,2*r,2*r,-45*64,90*64);
          }
        }
        drw_text(drw, 29, y, MAX(1, x - 31), h, 0, value, 0);
        pango_layout_set_font_description(layout, normal);
      }
    }
    if (selected) {
      drw_setscheme(drw, scheme[SchemeSel]);
      drw_rect(drw, x, y, w - 1, h - 1, 0, 0);
    }
  }
  pango_font_description_free(tile);
  pango_font_description_free(normal);
  drw_map(drw, win, 0, 0, mw, mh);
}

static int
leo_quick_move(KeySym key)
{
  int p = leo_quick_position();
  switch (key) {
    case XK_Left: if (p > 0) --p; break;
    case XK_Right: if (p < 10) ++p; break;
    case XK_Up:
      if (p >= 3 && p < 6) p -= 3;
      else if (p == 6 || p == 7) p = p == 6 ? 4 : 5;
      else if (p == 8 || p == 9) p -= 2;
      else if (p == 10) p = 8;
      break;
    case XK_Down:
      if (p < 3) p += 3;
      else if (p < 6) p = p == 5 ? 7 : 6;
      else if (p < 8) p += 2;
      else p = 10;
      break;
    default: return 0;
  }
  sel = &items[leo_quick_order[p]];
  return 1;
}

static void
drawmenu(void)
{
  struct item *item;
  int x = 0, y = 0, fh = drw->fonts->h, w;
  int curlen, rcurlen;
  marquee_active = 0;
  marquee_last_draw = dmenu_now_ms();
  if (leo_grid()) { leo_grid_draw(); return; }
  if (leo_quick_panel()) { leo_quick_draw(); return; }

  drw_setscheme(drw, scheme[SchemeNorm]);
  drw_rect(drw, 0, 0, mw, mh, 1, 1);

  drw_setscheme(drw, scheme[SchemeOut]);
  drw_rect(drw, 0, 0, mw, bh, 1, 1);

  if (prompt && *prompt) {
    if (colorprompt)
      drw_setscheme(drw, scheme[SchemeSel]);
    x = drw_text(drw, x, 0, promptw, bh, lrpad / 2, prompt, 0);
  }

  recalculatenumbers();

  w = (lines > 0 || !matches) ? mw - x : inputw;
  w -= lrpad / 2;
  x += lrpad / 2;

  int rows = 0;
  if (lines > 1 && text[0] &&
      ((int)TEXTW(text) + (int)TEXTW(numbers) + 2 > w || strchr(text, '\n')))
    rows = matches ? MIN(3, (int)lines - 1) : (int)lines;
  if (rows != input_rows) {
    input_rows = rows;
    calcoffsets();
  }
  if (input_rows) {
    drw_setscheme(drw, scheme[SchemeOut]);
    drw_rect(drw, 0, bh, mw, input_rows * item_bh, 1, 1);
    drw_input_wrapped(drw, 6, bh + 1, mw - 12, input_rows * item_bh - 2, text, cursor);
  } else if (drw->rtl || neoui_text_is_rtl(text)) {
    int avail_w = MAX(0, (int)w - (int)TEXTW(numbers));
    drw_setscheme(drw, scheme[SchemeOut]);
    drw_text(drw, x, 0, avail_w, bh, lrpad / 2, text, 0);
    rcurlen = drw_fontset_getwidth(drw, text + cursor);
    curlen = MAX(0, (int)drw_fontset_getwidth(drw, text) - rcurlen);
    int inner_w = MAX(0, avail_w - (int)lrpad);
    int cur_x = x + avail_w - (int)(lrpad / 2) - MIN(inner_w, curlen);
    if (cur_x < x) cur_x = x;
    drw_rect(drw, cur_x, 2 + (bh - fh) / 2, 2, fh - 4, 1, 0);
  } else {
    rcurlen = drw_fontset_getwidth(drw, text + cursor);
    curlen = drw_fontset_getwidth(drw, text) - rcurlen;
    curpos += curlen - oldcurlen;
    curpos = MIN(w - TEXTW(numbers), MAX(0, curpos));
    curpos = MAX(curpos, w - rcurlen - TEXTW(numbers));
    curpos = MIN(curpos, curlen);
    oldcurlen = curlen;

    drw_setscheme(drw, scheme[SchemeOut]);
    drw_text_align(drw, x, 0, curpos, bh, text, cursor, AlignR);
    drw_text_align(drw, x + curpos, 0, w - curpos - TEXTW(numbers), bh, text + cursor, strlen(text) - cursor, AlignL);
    drw_rect(drw, x + curpos - 1, 2 + (bh - fh) / 2, 2, fh - 4, 1, 0);
  }

  if (lines > 0) {
    x -= lrpad / 2;
    y = bh + input_rows * item_bh;
    for (item = curr; item != next; item = item->right) {
      drawitem(item, 0, y, mw);
      y += item_bh;
    }
  } else if (matches) {
    x += inputw;
    w = TEXTW("<");
    if (curr->left) {
      drw_setscheme(drw, scheme[SchemeNorm]);
      drw_text(drw, x, 0, w, bh, lrpad / 2, "<", 0);
    }
    x += w;
    for (item = curr; item != next; item = item->right)
      x = drawitem(item, x, 0, MIN(TEXTW(item->text), mw - x - TEXTW(">") - TEXTW(numbers)));
    if (next) {
      w = TEXTW(">");
      drw_setscheme(drw, scheme[SchemeNorm]);
      drw_text(drw, mw - w - TEXTW(numbers), 0, w, bh, lrpad / 2, ">", 0);
    }
  }
  drw_setscheme(drw, scheme[SchemeOut]);
  drw_text(drw, mw - TEXTW(numbers), 0, TEXTW(numbers), bh, lrpad / 2, numbers, 0);
  drw_map(drw, win, 0, 0, mw, mh);
  if (!marquee_active) { marquee_item = NULL; marquee_label[0] = 0; }
}

static void
grabfocus(void)
{
  struct timespec ts = { .tv_sec = 0, .tv_nsec = 1000000 };
  Window focuswin;
  int i, revertwin;

  for (i = 0; i < 100; ++i) {
    XGetInputFocus(dpy, &focuswin, &revertwin);
    if (focuswin == win)
      return;
    if (!prevfocuswin && focuswin != None && focuswin != PointerRoot && focuswin != win)
      prevfocuswin = focuswin;
    XSetInputFocus(dpy, win, RevertToParent, CurrentTime);
    XGetInputFocus(dpy, &focuswin, &revertwin);
    if (focuswin == win)
      return;
    nanosleep(&ts, NULL);
  }
}

static void
grabkeyboard(void)
{
  struct timespec ts = { .tv_sec = 0, .tv_nsec = 3000000 };
  Window grabwin;
  int i;

  if (embed || managed)
    return;
  grabwin = daemon_mode ? win : DefaultRootWindow(dpy);
  for (i = 0; i < 40; i++) {
    if (XGrabKeyboard(dpy, grabwin, True, GrabModeAsync,
                      GrabModeAsync, CurrentTime) == GrabSuccess)
      break;
    nanosleep(&ts, NULL);
  }
  if (win)
    XSetInputFocus(dpy, win, RevertToPointerRoot, CurrentTime);
}

static void
match(void)
{
  static char **tokv = NULL;
  static int tokn = 0;

  char buf[sizeof text], *s;
  int i, tokc = 0;
  size_t len, textsize;
  struct item *item, *lprefix, *lsubstr, *prefixend, *substrend;

  strcpy(buf, text);
  for (s = strtok(buf, " "); s; tokv[tokc - 1] = s, s = strtok(NULL, " "))
    if (++tokc > tokn && !(tokv = realloc(tokv, ++tokn * sizeof *tokv)))
      die("cannot realloc %u bytes:", tokn * sizeof *tokv);
  len = tokc ? strlen(tokv[0]) : 0;

  matches = lprefix = lsubstr = matchend = prefixend = substrend = NULL;
  textsize = strlen(text) + 1;
  if (adaptive_menu_active) {
    if (tokc == 0) {
      for (item = items; item && item->text; item++)
        appenditem(item, &matches, &matchend);
    } else {
      struct item **matched = malloc((items_count + 1) * sizeof(*matched));
      size_t matched_n = 0;
      if (matched) {
        int ci = (fstrncmp == strncasecmp);
        for (item = items; item && item->text; item++) {
          for (i = 0; i < tokc; i++)
            if (!fstrstr(item->text, tokv[i]))
              break;
          if (i != tokc)
            continue;
          item->adapt.match_tier =
              adaptive_match_tier(item->text, text, tokv[0], ci);
          matched[matched_n++] = item;
        }
        if (matched_n > 1)
          qsort(matched, matched_n, sizeof(*matched), adaptive_cmp_search_ptrs);
        for (size_t j = 0; j < matched_n; j++)
          appenditem(matched[j], &matches, &matchend);
        free(matched);
      }
    }
    curr = sel = matches;
    calcoffsets();
    return;
  }
  for (item = items; item && item->text; item++) {
    for (i = 0; i < tokc; i++)
      if (!fstrstr(item->text, tokv[i]))
        break;
    if (i != tokc)
      continue;
    if (!tokc || !fstrncmp(text, item->text, textsize))
      appenditem(item, &matches, &matchend);
    else if (!fstrncmp(tokv[0], item->text, len))
      appenditem(item, &lprefix, &prefixend);
    else
      appenditem(item, &lsubstr, &substrend);
  }
  if (lprefix) {
    if (matches) {
      matchend->right = lprefix;
      lprefix->left = matchend;
    } else
      matches = lprefix;
    matchend = prefixend;
  }
  if (lsubstr) {
    if (matches) {
      matchend->right = lsubstr;
      lsubstr->left = matchend;
    } else
      matches = lsubstr;
    matchend = substrend;
  }
  curr = sel = matches;
  calcoffsets();
}

static void
insert(const char *str, ssize_t n)
{
  if (strlen(text) + n > sizeof text - 1)
    return;
  memmove(&text[cursor + n], &text[cursor], sizeof text - cursor - MAX(n, 0));
  if (n > 0)
    memcpy(&text[cursor], str, n);
  cursor += n;
  match();
}

static size_t
nextrune(int inc)
{
  ssize_t n;

  for (n = cursor + inc; n + inc >= 0 && (text[n] & 0xc0) == 0x80; n += inc)
    ;
  return n;
}

static void
movewordedge(int dir)
{
  if (dir < 0) {
    while (cursor > 0 && strchr(worddelimiters, text[nextrune(-1)]))
      cursor = nextrune(-1);
    while (cursor > 0 && !strchr(worddelimiters, text[nextrune(-1)]))
      cursor = nextrune(-1);
  } else {
    while (text[cursor] && strchr(worddelimiters, text[cursor]))
      cursor = nextrune(+1);
    while (text[cursor] && !strchr(worddelimiters, text[cursor]))
      cursor = nextrune(+1);
  }
}

static int
current_sel_index(void)
{
  int idx = 0;
  for (struct item *it = matches; it; it = it->right, idx++) {
    if (it == sel)
      return idx;
  }
  return 0;
}

static int
issoftkey(unsigned int keycode)
{
  return keycode == 124 || keycode == 135 || keycode == 166 || keycode == 177;
}

static long long
dmenu_now_ms(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

static void
write_softkey_suppress(long long until_ms)
{
  char buf[32];
  int fd = open("/tmp/sxmo_softkey_suppress", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd >= 0) {
    int len = snprintf(buf, sizeof(buf), "%lld\n", until_ms);
    (void)write(fd, buf, len);
    close(fd);
  }
}

static int
query_softkeys_down(void)
{
  char km[32];
  int mask = 0;
  if (!XQueryKeymap(dpy, km))
    return 0;
  if (km[135 / 8] & (1 << (135 % 8)))
    mask |= 1;
  if (km[166 / 8] & (1 << (166 % 8)))
    mask |= 2;
  return mask;
}

static int
query_trigger_keys_down(void)
{
  char km[32];
  int mask = 0;
  if (!XQueryKeymap(dpy, km))
    return 0;
  if (km[135 / 8] & (1 << (135 % 8)))
    mask |= 1;
  if (km[166 / 8] & (1 << (166 % 8)))
    mask |= 2;
  if (km[36 / 8] & (1 << (36 % 8)))
    mask |= 4;
  if (km[104 / 8] & (1 << (104 % 8)))
    mask |= 8;
  if (km[124 / 8] & (1 << (124 % 8)))
    mask |= 16;
  return mask;
}

static void
read_softkey_state(int *mask_out, long long *ms_out)
{
  char buf[64];
  int fd = open("/tmp/sxmo_softkey_state", O_RDONLY | O_CLOEXEC);
  *mask_out = 0;
  *ms_out = 0;
  if (fd >= 0) {
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n > 0) {
      buf[n] = '\0';
      sscanf(buf, "%d %lld", mask_out, ms_out);
    }
  }
}

static void
clear_softkey_state(void)
{
  int fd = open("/tmp/sxmo_softkey_state", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd >= 0) {
    (void)write(fd, "0 0\n", 4);
    close(fd);
  }
}

static void
spawn_detached_sh(const char *cmd)
{
  if (!cmd || !cmd[0])
    return;
  if (access("/tmp/bananarchy_duress_mode", F_OK) == 0) {
    if (strncmp(cmd, "st ", 3) == 0 || strcmp(cmd, "st") == 0 ||
        strstr(cmd, "sxmo_terminal.sh") != NULL)
      return;
  }
  if (fork() == 0) {
    if (dpy)
      close(ConnectionNumber(dpy));
    int nullfd = open("/dev/null", O_RDWR);
    if (nullfd >= 0) {
      dup2(nullfd, 0);
      dup2(nullfd, 1);
      dup2(nullfd, 2);
      if (nullfd > 2)
        close(nullfd);
    }
    setsid();
    execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
    _exit(0);
  }
}

static void
trigger_plugin_open(const char *plugin_spec)
{
  if (!plugin_spec || !plugin_spec[0])
    return;
  char plugin_name[64];
  const char *arg = NULL;
  const char *colon = strchr(plugin_spec, ':');
  if (colon) {
    size_t nlen = (size_t)(colon - plugin_spec);
    if (nlen >= sizeof(plugin_name))
      nlen = sizeof(plugin_name) - 1;
    memcpy(plugin_name, plugin_spec, nlen);
    plugin_name[nlen] = '\0';
    arg = colon + 1;
  } else {
    snprintf(plugin_name, sizeof(plugin_name), "%s", plugin_spec);
  }

  if (access("/tmp/bananarchy_duress_mode", F_OK) == 0 &&
      (strcmp(plugin_name, "passcode") == 0 ||
       strcmp(plugin_name, "tox") == 0 ||
       strcmp(plugin_name, "irc") == 0 ||
       strcmp(plugin_name, "sip") == 0 ||
       strcmp(plugin_name, "engmenu") == 0 ||
       strcmp(plugin_name, "privacy") == 0 ||
       strcmp(plugin_name, "quagr") == 0 ||
       strcmp(plugin_name, "bauth") == 0 ||
       strcmp(plugin_name, "yab") == 0)) {
    return;
  }

  char fifo_path[128];
  snprintf(fifo_path, sizeof(fifo_path), "/tmp/dwm_plugin_%s.fifo", plugin_name);
  int fd = open(fifo_path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd >= 0) {
    char msg[128];
    if (strcmp(plugin_name, "xdrawer") == 0)
      snprintf(msg, sizeof(msg), "TOGGLE\n");
    else if (arg && arg[0])
      snprintf(msg, sizeof(msg), "OPEN %s\n", arg);
    else
      snprintf(msg, sizeof(msg), "OPEN\n");
    if (write(fd, msg, strlen(msg)) > 0) {
      close(fd);
      return;
    }
    close(fd);
  }
  char cmd[160];
  if (arg && arg[0])
    snprintf(cmd, sizeof(cmd), "dwm-plugin %s %s", plugin_name, arg);
  else
    snprintf(cmd, sizeof(cmd), "dwm-plugin %s", plugin_name);
  spawn_detached_sh(cmd);
}

static void
send_dwm_cmd(long op, long argval)
{
  if (!dpy)
    return;
  Atom cmd_atom = XInternAtom(dpy, "_BANANARCHY_DWM_CMD", False);
  XClientMessageEvent cme;
  memset(&cme, 0, sizeof(cme));
  cme.type = ClientMessage;
  cme.display = dpy;
  cme.window = root;
  cme.message_type = cmd_atom;
  cme.format = 32;
  cme.data.l[0] = op;
  cme.data.l[1] = argval;
  int (*prev_err)(Display *, XErrorEvent *) = XSetErrorHandler(ignore_xerror);
  XSendEvent(dpy, root, False, SubstructureRedirectMask | SubstructureNotifyMask, (XEvent *)&cme);
  XSync(dpy, False);
  XSetErrorHandler(prev_err ? prev_err : dmenu_xerror);
}

static void
send_key_to_window(Window target, KeySym ksym, unsigned int mod_state)
{
  if (!target || target == None || target == PointerRoot)
    return;
  KeyCode kc = XKeysymToKeycode(dpy, ksym);
  if (!kc)
    return;
  XKeyEvent kev;
  memset(&kev, 0, sizeof(kev));
  kev.type = KeyPress;
  kev.display = dpy;
  kev.window = target;
  kev.root = root;
  kev.subwindow = None;
  kev.time = CurrentTime;
  kev.state = mod_state;
  kev.keycode = kc;
  kev.same_screen = True;
  int (*prev_err)(Display *, XErrorEvent *) = XSetErrorHandler(ignore_xerror);
  XSendEvent(dpy, target, True, KeyPressMask, (XEvent *)&kev);
  kev.type = KeyRelease;
  XSendEvent(dpy, target, True, KeyReleaseMask, (XEvent *)&kev);
  XFlush(dpy);
  XSetErrorHandler(prev_err ? prev_err : dmenu_xerror);
}

static void
handle_synth_key_action(const char *spec, Window target)
{
  unsigned int mods = 0;
  const char *keyname = spec;
  if (strncmp(spec, "ctrl_shift:", 11) == 0) {
    mods = ControlMask | ShiftMask;
    keyname = spec + 11;
  } else if (strncmp(spec, "ctrl:", 5) == 0) {
    mods = ControlMask;
    keyname = spec + 5;
  } else if (strncmp(spec, "none:", 5) == 0) {
    mods = 0;
    keyname = spec + 5;
  }
  KeySym ks = XStringToKeysym(keyname);
  if (ks != NoSymbol)
    send_key_to_window(target, ks, mods);
}

static int
read_first_line(const char *path, char *buf, size_t bufsz)
{
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return 0;
  ssize_t n = read(fd, buf, bufsz - 1);
  close(fd);
  if (n <= 0)
    return 0;
  buf[n] = '\0';
  char *nl = strpbrk(buf, "\r\n");
  if (nl)
    *nl = '\0';
  return 1;
}

static int
write_str_file(const char *path, const char *val)
{
  int fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC);
  if (fd < 0)
    return 0;
  ssize_t n = write(fd, val, strlen(val));
  close(fd);
  return n > 0;
}

static int
sdcard_is_mounted_fast(void)
{
  FILE *fp = fopen("/proc/mounts", "r");
  if (!fp)
    return 0;
  char line[512];
  int mounted = 0;
  while (fgets(line, sizeof(line), fp)) {
    if (strstr(line, " /media/sdcard ") != NULL) {
      mounted = 1;
      break;
    }
  }
  fclose(fp);
  return mounted;
}

static int
dunst_window_visible(void)
{
  if (!dpy)
    return 0;
  Window r_ret, p_ret, *children = NULL;
  unsigned int nchildren = 0;
  int found = 0;
  if (!XQueryTree(dpy, root, &r_ret, &p_ret, &children, &nchildren) || !children)
    return 0;
  for (unsigned int i = 0; i < nchildren; i++) {
    XWindowAttributes wa;
    if (!XGetWindowAttributes(dpy, children[i], &wa) || wa.map_state != IsViewable)
      continue;
    XClassHint ch = { NULL, NULL };
    if (XGetClassHint(dpy, children[i], &ch)) {
      if ((ch.res_class && strcasecmp(ch.res_class, "Dunst") == 0) ||
          (ch.res_name && strcasecmp(ch.res_name, "dunst") == 0))
        found = 1;
      if (ch.res_name)
        XFree(ch.res_name);
      if (ch.res_class)
        XFree(ch.res_class);
      if (found)
        break;
    }
  }
  XFree(children);
  return found;
}

static void
unmap_dunst_windows(void)
{
  if (!dpy)
    return;
  Window r_ret, p_ret, *children = NULL;
  unsigned int nchildren = 0;
  int unmapped = 0;
  if (!XQueryTree(dpy, root, &r_ret, &p_ret, &children, &nchildren) || !children)
    return;
  for (unsigned int i = 0; i < nchildren; i++) {
    XClassHint ch = { NULL, NULL };
    if (XGetClassHint(dpy, children[i], &ch)) {
      if ((ch.res_class && strcasecmp(ch.res_class, "Dunst") == 0) ||
          (ch.res_name && strcasecmp(ch.res_name, "dunst") == 0)) {
        XUnmapWindow(dpy, children[i]);
        unmapped = 1;
      }
      if (ch.res_name)
        XFree(ch.res_name);
      if (ch.res_class)
        XFree(ch.res_class);
    }
  }
  XFree(children);
  if (unmapped)
    XFlush(dpy);
}

static void
clear_all_notifications_now(void)
{
  const char *ndir = getenv("SXMO_NOTIFDIR");
  char default_dir[256];
  if (!ndir || !ndir[0]) {
    const char *home = getenv("HOME");
    snprintf(default_dir, sizeof(default_dir), "%s/.local/share/sxmo/notifications",
             (home && home[0]) ? home : "/home/user");
    ndir = default_dir;
  }
  DIR *d = opendir(ndir);
  if (d) {
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
      if (ent->d_name[0] == '.')
        continue;
      char fpath[512];
      snprintf(fpath, sizeof(fpath), "%s/%s", ndir, ent->d_name);
      unlink(fpath);
    }
    closedir(d);
  }
  unmap_dunst_windows();
  spawn_detached_sh(
    "dunstctl close-all >/dev/null 2>&1; "
    "dunstctl history-clear >/dev/null 2>&1; "
    "pkill -x dunstify >/dev/null 2>&1; "
    "/usr/bin/sxmo_timer.sh stop_ringing >/dev/null 2>&1; "
    "sxmo_hook_statusbar.sh notifications >/dev/null 2>&1");
}

/* Defined with the Config-menu helpers below; used by the time source toggle. */
static void time_source_path(char *path, size_t len);
static const char *read_time_source(void);

static void
handle_builtin_toggle(const char *toggle_name)
{
  if (!strncmp(toggle_name,"music_",6)) {
    int fd=open("/tmp/dwm_plugin_music.fifo",O_WRONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
    if (fd>=0) {
      char line[32];
      snprintf(line,sizeof(line),"%s\n",toggle_name+6);
      (void)write(fd,line,strlen(line));
      close(fd);
    }
  } else if (strcmp(toggle_name, "leo_wifi") == 0) {
    if (access("/run/bananarchy/airplane-mode", F_OK) != 0)
      (void)system("if LC_ALL=C nmcli radio wifi 2>/dev/null | grep -qx enabled; then doas -n /usr/bin/sxmo_wifitoggle.sh off; else doas -n /usr/bin/sxmo_wifitoggle.sh on; fi");
    spawn_detached_sh("sxmo_hook_statusbar.sh wifi");
  } else if (strcmp(toggle_name, "leo_vol_up") == 0 || strcmp(toggle_name, "leo_vol_down") == 0) {
    (void)system(strcmp(toggle_name, "leo_vol_up") == 0 ? "sxmo_audio.sh vol up 5" : "sxmo_audio.sh vol down 5");
  } else if (strcmp(toggle_name, "flashlight") == 0) {
    (void)system("sh /usr/bin/leo-torch-toggle.sh");
  } else if (strcmp(toggle_name, "bright_up") == 0 || strcmp(toggle_name, "bright_down") == 0) {
    char cur_s[32] = "", max_s[32] = "";
    const char *bpath = "/sys/class/backlight/backlight/brightness";
    const char *mpath = "/sys/class/backlight/backlight/max_brightness";
    if (read_first_line(bpath, cur_s, sizeof(cur_s)) && read_first_line(mpath, max_s, sizeof(max_s))) {
      int cur = atoi(cur_s);
      int maxv = atoi(max_s);
      if (maxv <= 0)
        maxv = 255;
      int step = MAX(1, maxv / 14);
      int nextv = (strcmp(toggle_name, "bright_up") == 0) ? MIN(maxv, cur + step) : MAX(1, cur - step);
      char out[32];
      snprintf(out, sizeof(out), "%d\n", nextv);
      write_str_file("/tmp/sxmo_saved_brightness", out);
      const char *home = getenv("HOME");
      if (!home || !home[0])
        home = "/home/user";
      char cfgdir[256], cfgpath[256];
      snprintf(cfgdir, sizeof(cfgdir), "%s/.config/sxmo", home);
      mkdir(cfgdir, 0755);
      snprintf(cfgpath, sizeof(cfgpath), "%s/brightness", cfgdir);
      write_str_file(cfgpath, out);
      if (!write_str_file(bpath, out))
        spawn_detached_sh(strcmp(toggle_name, "bright_up") == 0 ? "sxmo_brightness.sh up" : "sxmo_brightness.sh down");
    } else {
      spawn_detached_sh(strcmp(toggle_name, "bright_up") == 0 ? "sxmo_brightness.sh up" : "sxmo_brightness.sh down");
    }
  } else if (strcmp(toggle_name, "autosuspend") == 0) {
    const char *home = getenv("HOME");
    if (!home || !home[0])
      home = "/home/user";
    char path[256];
    snprintf(path, sizeof(path), "%s/.cache/sxmo/sxmo.nosuspend", home);
    if (access(path, F_OK) == 0) {
      unlink(path);
    } else {
      char dir[256];
      snprintf(dir, sizeof(dir), "%s/.cache/sxmo", home);
      mkdir(dir, 0755);
      int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
      if (fd >= 0)
        close(fd);
    }
  } else if (strcmp(toggle_name, "bluetooth") == 0) {
    if (access("/run/bananarchy/airplane-mode", F_OK) == 0)
      return;
    int rc = system("SXMO_OS=alpine doas -n sxmo_bluetoothtoggle.sh >/dev/null 2>&1");
    (void)rc;
    spawn_detached_sh("sxmo_hook_statusbar.sh bluetooth");
  } else if (strcmp(toggle_name, "airplane") == 0) {
    int rc = system("doas -n /usr/bin/bananarchy-airplane-ctl airplane toggle >/dev/null 2>&1");
    (void)rc;
  } else if (strcmp(toggle_name, "cell_off") == 0) {
    int rc = system("doas -n /usr/bin/bananarchy-airplane-ctl cell-off toggle >/dev/null 2>&1");
    (void)rc;
  } else if (strcmp(toggle_name, "ring") == 0) {
    const char *home = getenv("HOME");
    if (!home || !home[0])
      home = "/home/user";
    char dir[256], path[256];
    snprintf(dir, sizeof(dir), "%s/.config/sxmo", home);
    snprintf(path, sizeof(path), "%s/.noring", dir);
    if (access(path, F_OK) == 0) {
      unlink(path);
    } else {
      mkdir(dir, 0755);
      int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
      if (fd >= 0)
        close(fd);
    }
    spawn_detached_sh("sxmo_hook_statusbar.sh audio");
  } else if (strcmp(toggle_name, "vibrate") == 0) {
    const char *home = getenv("HOME");
    if (!home || !home[0])
      home = "/home/user";
    char dir[256], path[256];
    snprintf(dir, sizeof(dir), "%s/.config/sxmo", home);
    snprintf(path, sizeof(path), "%s/.novibrate", dir);
    if (access(path, F_OK) == 0) {
      unlink(path);
    } else {
      mkdir(dir, 0755);
      int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
      if (fd >= 0)
        close(fd);
    }
    spawn_detached_sh("sxmo_hook_statusbar.sh audio");
  } else if (strcmp(toggle_name, "dnd") == 0) {
    const char *rdir = getenv("XDG_RUNTIME_DIR");
    char path[256];
    snprintf(path, sizeof(path), "%s/sxmo.busy", (rdir && rdir[0]) ? rdir : "/run/user/10000");
    if (access(path, F_OK) == 0) {
      unlink(path);
    } else {
      int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
      if (fd >= 0)
        close(fd);
    }
    spawn_detached_sh("sxmo_hook_statusbar.sh audio");
  } else if (strcmp(toggle_name, "ext_logging") == 0) {
    int rc = system("doas -n /usr/bin/bananarchy-engmenu-ctl logging toggle >/dev/null 2>&1 || /usr/bin/bananarchy-engmenu-ctl logging toggle >/dev/null 2>&1");
    (void)rc;
  } else if (strcmp(toggle_name, "time_source") == 0) {
    /* Config -> Time source: switch between NTP and GPS-only datetime sync. */
    char path[256], dir[256], value[16];
    const char *home = getenv("HOME");
    const char *next = strcmp(read_time_source(), "gps") == 0 ? "network" : "gps";
    if (!home || !home[0])
      home = "/home/user";
    snprintf(dir, sizeof(dir), "%s/.config/sxmo", home);
    mkdir(dir, 0755);
    time_source_path(path, sizeof(path));
    snprintf(value, sizeof(value), "%s\n", next);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) {
      (void)!write(fd, value, strlen(value));
      close(fd);
      spawn_detached_sh(
          "doas -n /usr/bin/bananarchy-gps-time-sync.sh apply >/dev/null 2>&1 || "
          "/usr/bin/bananarchy-gps-time-sync.sh apply >/dev/null 2>&1 || true");
    }
  } else if (strcmp(toggle_name, "notif_clear_all") == 0) {
    clear_all_notifications_now();
  }
}

static void
finish_client_session(int exit_code, const char *selected_line)
{
  char outbuf[BUFSIZ + 4];
  size_t outlen = 0;

  outbuf[0] = (char)(exit_code & 0xff);
  outlen = 1;
  if (exit_code == 0 && selected_line) {
    size_t slen = strlen(selected_line);
    if (slen > BUFSIZ)
      slen = BUFSIZ;
    memcpy(outbuf + 1, selected_line, slen);
    outbuf[1 + slen] = '\n';
    outlen = 1 + slen + 1;
  }

  hide_menu();

  if (active_client_fd >= 0) {
    (void)write(active_client_fd, outbuf, outlen);
    close(active_client_fd);
    active_client_fd = -1;
  }
  menu_mode = MODE_NONE;
}

static void
activate_selection(unsigned int ev_state)
{
  if (!daemon_mode) {
    int used_item = (sel != NULL) &&
        (use_text_input ? ((ev_state & ShiftMask) != 0)
                        : ((ev_state & ShiftMask) == 0));
    if (adaptive_menu_active && used_item)
      adaptive_record_usage_key(sel->canon_key, sel->text, sel->action, (int64_t)time(NULL));
    if (use_text_input)
      puts((sel && (ev_state & ShiftMask)) ? sel->text : text);
    else
      puts((sel && !(ev_state & ShiftMask)) ? sel->text : text);
    if (!(ev_state & ControlMask)) {
      cleanup();
      exit(0);
    }
    if (sel)
      sel->out = 1;
    return;
  }

  if (menu_mode == MODE_CLIENT) {
    int used_item = (sel != NULL) &&
        (use_text_input ? ((ev_state & ShiftMask) != 0)
                        : ((ev_state & ShiftMask) == 0));
    if (adaptive_menu_active && used_item)
      adaptive_record_usage_key(sel->canon_key, sel->text, sel->action, (int64_t)time(NULL));
    const char *out = use_text_input
      ? ((sel && (ev_state & ShiftMask)) ? sel->text : text)
      : ((sel && !(ev_state & ShiftMask)) ? sel->text : text);
    finish_client_session(0, out ? out : "");
    return;
  }

  if (menu_mode == MODE_BUILTIN) {
    if (!sel || !sel->action) {
      hide_menu();
      menu_mode = MODE_NONE;
      return;
    }
    char act[512];
    char sel_text[256];
    char sel_canon[256];
    snprintf(act, sizeof(act), "%s", sel->action);
    snprintf(sel_text, sizeof(sel_text), "%s", sel->text ? sel->text : "");
    snprintf(sel_canon, sizeof(sel_canon), "%s", sel->canon_key ? sel->canon_key : "");
    int loop = sel->loop;
    int cur_idx = current_sel_index();
    Window target_win = prevfocuswin;

    if (strcmp(act, "@close") == 0 || strcmp(act, "quit") == 0) {
      hide_menu();
      menu_mode = MODE_NONE;
      return;
    }
    if (adaptive_menu_active)
      adaptive_record_usage_key(sel_canon, sel_text, act, (int64_t)time(NULL));
    if (strncmp(act, "@menu:", 6) == 0) {
      if (!strcmp(act+6, "sys")) depth = 0;
      else if (depth && !strcmp(act+6, parents[depth-1])) --depth;
      else if (depth < 16 && strcmp(act+6, current_builtin_menu)) {
        strcpy(parents[depth], current_builtin_menu);
        parent_pos[depth++] = cur_idx;
      }
      open_builtin_menu(act + 6, 0);
      return;
    }
    if (strncmp(act, "@plugin:", 8) == 0) {
      settings_return[0] = 0;
      if (!strncmp(current_builtin_menu,"leo_cfg_",8) || !strcmp(current_builtin_menu,"sdcard")) {
        strcpy(settings_return,current_builtin_menu);
        settings_pos=cur_idx;
      }
      if (strncmp(act + 8, "locker", 6) == 0) {
        int lfd = open("/tmp/bananarchy_screen_locked",
                       O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (lfd >= 0) {
          (void)write(lfd, "1\n", 2);
          close(lfd);
        }
        prevfocuswin = None;
      }
      hide_menu();
      menu_mode = MODE_NONE;
      trigger_plugin_open(act + 8);
      return;
    }
    if (strncmp(act, "@notif_open:", 12) == 0) {
      const char *fpath = act + 12;
      char action_cmd[512] = "";
      FILE *fp = fopen(fpath, "r");
      if (fp) {
        char line1[256];
        if (fgets(line1, sizeof(line1), fp) && fgets(action_cmd, sizeof(action_cmd), fp)) {
          char *nl = strpbrk(action_cmd, "\r\n");
          if (nl)
            *nl = '\0';
        }
        fclose(fp);
      }
      unlink(fpath);
      unmap_dunst_windows();
      spawn_detached_sh(
        "dunstctl close-all >/dev/null 2>&1; "
        "sxmo_hook_statusbar.sh notifications >/dev/null 2>&1");
      hide_menu();
      menu_mode = MODE_NONE;
      if (action_cmd[0] && strcmp(action_cmd, "none") != 0)
        spawn_detached_sh(action_cmd);
      return;
    }
    if (strncmp(act, "@toggle:", 8) == 0) {
      handle_builtin_toggle(act + 8);
      if (!strcmp(act + 8,"music_QUIT") || strcmp(act + 8, "notif_clear_all") == 0) {
        hide_menu();
        menu_mode = MODE_NONE;
        return;
      }
      char cur_menu[64];
      snprintf(cur_menu, sizeof(cur_menu), "%s", current_builtin_menu);
      if (adaptive_menu_active)
        adaptive_extract_clean_title(sel_canon[0] ? sel_canon : sel_text, pending_keep_key, sizeof(pending_keep_key));
      open_builtin_menu(cur_menu, cur_idx);
      return;
    }
    if (strncmp(act, "@key:", 5) == 0) {
      if (loop) {
        handle_synth_key_action(act + 5, target_win);
      } else {
        hide_menu();
        menu_mode = MODE_NONE;
        handle_synth_key_action(act + 5, target_win);
      }
      return;
    }
    if (strncmp(act, "@wm:", 4) == 0) {
      const char *wm_act = act + 4;
      hide_menu();
      menu_mode = MODE_NONE;
      if (strncmp(wm_act, "move:", 5) == 0) {
        send_dwm_cmd(1, atoi(wm_act + 5));
      } else if (strncmp(wm_act, "view:", 5) == 0) {
        send_dwm_cmd(2, atoi(wm_act + 5));
      } else if (strcmp(wm_act, "focusnext") == 0) {
        send_dwm_cmd(3, 1);
      } else if (strcmp(wm_act, "togglelayout") == 0) {
        send_dwm_cmd(4, 1);
      } else if (strcmp(wm_act, "kill") == 0) {
        send_dwm_cmd(5, (long)target_win);
      } else if (strcmp(wm_act, "pushstack") == 0) {
        send_dwm_cmd(6, 1);
      } else if (strncmp(wm_act, "shiftview:", 10) == 0) {
        send_dwm_cmd(7, atoi(wm_act + 10));
      } else if (strncmp(wm_act, "tagpush:", 8) == 0) {
        send_dwm_cmd(8, atoi(wm_act + 8));
      }
      return;
    }

    if (loop) {
      spawn_detached_sh(act);
      char cur_menu[64];
      snprintf(cur_menu, sizeof(cur_menu), "%s", current_builtin_menu);
      if (adaptive_menu_active)
        adaptive_extract_clean_title(sel_canon[0] ? sel_canon : sel_text, pending_keep_key, sizeof(pending_keep_key));
      open_builtin_menu(cur_menu, cur_idx);
    } else {
      hide_menu();
      menu_mode = MODE_NONE;
      spawn_detached_sh(act);
    }
  }
}

static void
cancel_session(void)
{
  if (!daemon_mode) {
    cleanup();
    exit(1);
  }
  if (menu_mode == MODE_BUILTIN) {
    if (depth) {
      --depth;
      open_builtin_menu(parents[depth], parent_pos[depth]);
      return;
    }
    if (strncmp(current_builtin_menu, "leo_cfg_", 8) == 0 || strcmp(current_builtin_menu, "leo_config_all") == 0) {
      open_builtin_menu("config", 0);
      return;
    }
    if (strncmp(current_builtin_menu, "leo_", 4) == 0 || strcmp(current_builtin_menu, "config") == 0) {
      open_builtin_menu("sys", 0);
      return;
    }
    if (strcmp(current_builtin_menu, "timezone") == 0 || strcmp(current_builtin_menu, "ntp_server") == 0) {
      open_builtin_menu("leo_cfg_time", 0);
      return;
    }
    if (strcmp(current_builtin_menu, "idle_blank") == 0) {
      open_builtin_menu("leo_cfg_screen", 0);
      return;
    }
  }
  if (menu_mode == MODE_CLIENT) {
    finish_client_session(1, NULL);
  } else {
    hide_menu();
    menu_mode = MODE_NONE;
  }
}

static void
spawn_xdrawer_and_close(void)
{
  clear_softkey_state();
  write_softkey_suppress(dmenu_now_ms() + 500);
  if (!daemon_mode) {
    cleanup();
    trigger_plugin_open("xdrawer");
    exit(1);
  }
  if (menu_mode == MODE_CLIENT) {
    finish_client_session(1, NULL);
  } else {
    hide_menu();
    menu_mode = MODE_NONE;
  }
  trigger_plugin_open("xdrawer");
}

static int
map_t9_key(XKeyEvent *ev)
{
  if (ev->state & (ControlMask | Mod1Mask | Mod4Mask))
    return -1;
  KeySym ks = XLookupKeysym(ev, 0);
  unsigned int kc = ev->keycode;
  if (kc == 530 || kc == 63 || ks == XK_asterisk ||
      ks == XK_KP_Multiply || (unsigned int)ks == 0x1008ffaa)
    return T9_KEY_STAR;
  if (kc == 531 || kc == 106 || ks == XK_numbersign ||
      ks == XK_KP_Divide || (unsigned int)ks == 0x1008ffab)
    return T9_KEY_POUND;
  if (kc >= 10 && kc <= 18)
    return (int)(kc - 9);
  if (kc == 19)
    return 0;
  if (ks >= XK_0 && ks <= XK_9)
    return (int)(ks - XK_0);
  if (ks >= XK_KP_0 && ks <= XK_KP_9)
    return (int)(ks - XK_KP_0);
  return -1;
}

static int
dmenu_utf8_cp_count(const char *s)
{
  int cnt = 0;
  const unsigned char *p = (const unsigned char *)(s ? s : "");
  while (*p) {
    size_t clen = 1;
    if ((*p & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) clen = 2;
    else if ((*p & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) clen = 3;
    else if ((*p & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) clen = 4;
    p += clen;
    cnt++;
  }
  return cnt;
}

static const char *
dmenu_utf8_nth_cp(const char *s, int target_idx, size_t *out_len)
{
  int idx = 0;
  const unsigned char *p = (const unsigned char *)(s ? s : "");
  while (*p) {
    size_t clen = 1;
    if ((*p & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) clen = 2;
    else if ((*p & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) clen = 3;
    else if ((*p & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) clen = 4;
    if (idx == target_idx) {
      if (out_len)
        *out_len = clen;
      return (const char *)p;
    }
    p += clen;
    idx++;
  }
  if (out_len)
    *out_len = 0;
  return NULL;
}

static void
dmenu_replace_prev_rune(const char *utf8_ch, size_t ch_len)
{
  if (cursor > 0)
    insert(NULL, nextrune(-1) - cursor);
  if (utf8_ch && ch_len > 0)
    insert(utf8_ch, (ssize_t)ch_len);
}

static const char *
get_t9_chars(int key_id, int mode, int upper)
{
  if (mode == T9_SYM) {
    switch (key_id) {
    case 0: return " 0";
    case 1: return ".,!?:;-_1";
    case 2: return "@#$%^&2";
    case 3: return "()[]{}<>3";
    case 4: return "+-*/=_4";
    case 5: return "|\\~`'\"5";
    case 6: return "'\"`~^6";
    case 7: return "/\\|_-+7";
    case 8: return "<>!=?&8";
    case 9: return "$%^&*#@9";
    case T9_KEY_STAR: return "*#+-=_/\\|~`@$%^&()[]{}<>'\".,!?:;";
    default: return "";
    }
  }
  if ((key_id >= 0 && key_id <= 9) || key_id == T9_KEY_STAR)
    return neoui_kbd_tap_chars_at(t9_layout_idx, key_id, upper ? 1 : 0);
  return "";
}

static void
handle_t9_longpress(int key_id)
{
  if (key_id < 0 || t9_longpress_done)
    return;
  t9_longpress_done = 1;
  t9_last_key = -1;
  t9_tap_idx = 0;

  if (key_id >= 0 && key_id <= 9) {
    if (t9_mode != T9_NUM && cursor > 0) {
      char dch = (char)('0' + key_id);
      dmenu_replace_prev_rune(&dch, 1);
      match();
      if (menu_active || !daemon_mode)
        drawmenu();
    }
  } else if (key_id == T9_KEY_STAR) {
    if (t9_mode == T9_NUM && cursor > 0) {
      dmenu_replace_prev_rune(".", 1);
      match();
      if (menu_active || !daemon_mode)
        drawmenu();
    }
  } else if (key_id == T9_KEY_POUND) {
    t9_mode = t9_prev_mode;
    t9_layout_idx = t9_prev_layout_idx;
    update_t9_status_indicator();
    insert("#", 1);
    if (menu_active || !daemon_mode)
      drawmenu();
  }
}

static void
check_t9_longpress_timeout(void)
{
  if (engage_ime || t9_held_key < 0 || t9_longpress_done || t9_held_since_ms <= 0)
    return;
  if (dmenu_now_ms() - t9_held_since_ms >= 500)
    handle_t9_longpress(t9_held_key);
}

static void
handle_t9_keypress(int key_id)
{
  long long now = dmenu_now_ms();
  if (t9_held_key == key_id) {
    if (!t9_longpress_done && (now - t9_held_since_ms) >= 500)
      handle_t9_longpress(key_id);
    return;
  }
  t9_held_key = key_id;
  t9_held_since_ms = now;
  t9_longpress_done = 0;

  if (key_id == T9_KEY_POUND) {
    t9_last_key = -1;
    t9_tap_idx = 0;
    t9_prev_mode = t9_mode;
    t9_prev_layout_idx = t9_layout_idx;
    sync_t9_layout_from_config(0);
    int cur_cased = neoui_kbd_is_cased_at(t9_layout_idx) &&
                    !neoui_kbd_is_pinyin_at(t9_layout_idx);
    dmenu_t9_cycle_next(&t9_mode, &t9_layout_idx, t9_layout_start,
                        neoui_kbd_layout_count(), cur_cased);
    update_t9_status_indicator();
    if (menu_active || !daemon_mode)
      drawmenu();
    return;
  }

  if (t9_mode == T9_NUM) {
    char ch = (key_id == T9_KEY_STAR) ? '*' : (char)('0' + key_id);
    t9_last_key = -1;
    t9_tap_idx = 0;
    insert(&ch, 1);
    if (menu_active || !daemon_mode)
      drawmenu();
    return;
  }

  int same_key = (key_id == t9_last_key && (now - t9_last_ms) <= 850 && cursor > 0);
  if (same_key) {
    const char *chars = get_t9_chars(key_id, t9_mode, t9_last_upper);
    int ccnt = dmenu_utf8_cp_count(chars);
    if (ccnt > 0) {
      t9_tap_idx = (t9_tap_idx + 1) % ccnt;
      size_t ch_len = 0;
      const char *ch_ptr = dmenu_utf8_nth_cp(chars, t9_tap_idx, &ch_len);
      if (ch_ptr && ch_len > 0) {
        dmenu_replace_prev_rune(ch_ptr, ch_len);
        match();
      }
    }
  } else {
    t9_last_key = key_id;
    t9_tap_idx = 0;
    t9_last_upper = neoui_kbd_is_cased_at(t9_layout_idx) &&
                    !neoui_kbd_is_pinyin_at(t9_layout_idx) &&
                    (t9_mode == T9_SHIFT || t9_mode == T9_UPPER);
    const char *chars = get_t9_chars(key_id, t9_mode, t9_last_upper);
    if (t9_mode == T9_SHIFT) {
      t9_mode = T9_LOWER;
      update_t9_status_indicator();
    }
    size_t ch_len = 0;
    const char *ch_ptr = dmenu_utf8_nth_cp(chars, 0, &ch_len);
    if (ch_ptr && ch_len > 0)
      insert(ch_ptr, (ssize_t)ch_len);
  }
  t9_last_ms = now;
  if (menu_active || !daemon_mode)
    drawmenu();
}

static int has_tracked_calls(void);

static void
keypress(XKeyEvent *ev)
{
  char buf[32];
  int len;
  KeySym ksym;
  Status status;

  int t9_was_active = 0;

  if (!leo_quick_panel() && !engage_ime && !dmenu_has_external_keyboard()) {
    int t9k = map_t9_key(ev);
    if (t9k >= 0) {
      handle_t9_keypress(t9k);
      return;
    }
    t9_was_active = (t9_last_key >= 0 && (dmenu_now_ms() - t9_last_ms) <= 850);
    reset_t9_state();
  }

  ksym = NoSymbol;
  if (xic && ev->keycode == 0)
    len = Xutf8LookupString(xic, ev, buf, sizeof buf, &ksym, &status);
  else {
    len = XLookupString(ev, buf, sizeof buf, &ksym, NULL);
    if (ksym == NoSymbol && ev->keycode == 124)
      ksym = XF86XK_PowerOff;
    if (len == 0 && ksym != NoSymbol &&
        !(ev->state & (ControlMask | Mod1Mask | Mod4Mask))) {
      int ulen = neoui_kbd_keysym_to_utf8((unsigned long)ksym, buf, (int)sizeof(buf));
      if (ulen > 0)
        len = ulen;
    }
    status = (len > 0 && ksym != NoSymbol) ? XLookupBoth :
             (len > 0) ? XLookupChars :
             (ksym != NoSymbol) ? XLookupKeySym : XLookupNone;
  }
  switch (status) {
  default:
    return;
  case XLookupChars:
    goto insert;
  case XLookupKeySym:
  case XLookupBoth:
    break;
  }

  if (leo_grid() && (ksym==XK_Left || ksym==XK_Right || ksym==XK_Up || ksym==XK_Down)) {
    int i=sel ? (int)(sel-items) : 0;
    int delta=ksym==XK_Left ? -1 : ksym==XK_Right ? 1 : ksym==XK_Up ? -3 : 3;
    sel=items+(i+delta+12)%12;
    drawmenu();
    return;
  }
  if (leo_quick_panel() && leo_quick_move(ksym)) { drawmenu(); return; }
  if (ksym == XK_F10 && !leo_quick_panel() && (use_text_input || text[0]))
    ksym = XK_BackSpace;
  if (leo_quick_panel() && len > 0 && ksym != XK_Return && ksym != XK_KP_Enter && ksym != XK_Escape && ksym != XK_F10 && ksym != XK_BackSpace) return;

  if (ev->state & ControlMask) {
    switch(ksym) {
    case XK_a: ksym = XK_Home;      break;
    case XK_b: ksym = XK_Left;      break;
    case XK_c: ksym = XK_Escape;    break;
    case XK_d: ksym = XK_Delete;    break;
    case XK_e: ksym = XK_End;       break;
    case XK_f: ksym = XK_Right;     break;
    case XK_g: ksym = XK_Escape;    break;
    case XK_h: ksym = XK_BackSpace; break;
    case XK_i: ksym = XK_Tab;       break;
    case XK_j:
    case XK_J:
    case XK_m:
    case XK_M: ksym = XK_Return; ev->state &= ~ControlMask; break;
    case XK_n: ksym = XK_Down;      break;
    case XK_p: ksym = XK_Up;        break;

    case XK_k:
      text[cursor] = '\0';
      match();
      break;
    case XK_u:
      insert(NULL, 0 - cursor);
      break;
    case XK_w:
      while (cursor > 0 && strchr(worddelimiters, text[nextrune(-1)]))
        insert(NULL, nextrune(-1) - cursor);
      while (cursor > 0 && !strchr(worddelimiters, text[nextrune(-1)]))
        insert(NULL, nextrune(-1) - cursor);
      break;
    case XK_y:
    case XK_Y:
      XConvertSelection(dpy, (ev->state & ShiftMask) ? clip : XA_PRIMARY,
                        utf8, utf8, win, CurrentTime);
      return;
    case XK_Left:
      movewordedge(-1);
      goto draw;
    case XK_Right:
      movewordedge(+1);
      goto draw;
    case XK_Return:
    case XK_KP_Enter:
      break;
    case XK_bracketleft:
      cancel_session();
      return;
    case XK_space:
      if (neoui_kbd_layout_count() > 1) {
        neoui_kbd_cycle_layout();
        sync_t9_layout_from_config(1);
        if (dmenu_has_external_keyboard())
          apply_dmenu_xkb(neoui_kbd_xkb_at(t9_layout_idx));
        if (!engage_ime)
          update_t9_status_indicator();
        goto draw;
      }
      return;
    default:
      return;
    }
  } else if (ev->state & Mod1Mask) {
    switch(ksym) {
    case XK_b:
      movewordedge(-1);
      goto draw;
    case XK_f:
      movewordedge(+1);
      goto draw;
    case XK_g: ksym = XK_Home;  break;
    case XK_G: ksym = XK_End;   break;
    case XK_h: ksym = XK_Up;    break;
    case XK_j: ksym = XK_Next;  break;
    case XK_k: ksym = XK_Prior; break;
    case XK_l: ksym = XK_Down;  break;
    default:
      return;
    }
  }

  switch(ksym) {
  default:
insert:
    if (len > 0 && !iscntrl((unsigned char)*buf))
      insert(buf, len);
    break;
  case XK_F8:
    if (neoui_kbd_layout_count() > 1) {
      neoui_kbd_cycle_layout();
      sync_t9_layout_from_config(1);
      if (dmenu_has_external_keyboard())
        apply_dmenu_xkb(neoui_kbd_xkb_at(t9_layout_idx));
      if (!engage_ime)
        update_t9_status_indicator();
    }
    break;
  case XK_Delete:
    if (text[cursor] == '\0')
      return;
    cursor = nextrune(+1);
    /* fallthrough */
  case XK_BackSpace:
    if (cursor == 0)
      return;
    insert(NULL, nextrune(-1) - cursor);
    break;
  case XK_End:
    if (text[cursor] != '\0') {
      cursor = strlen(text);
      break;
    }
    if (next) {
      curr = matchend;
      calcoffsets();
      curr = prev;
      calcoffsets();
      while (next && (curr = curr->right))
        calcoffsets();
    }
    sel = matchend;
    break;
  case XK_F10: /* Dedicated LEO Return */
  case XK_Escape:
    cancel_session();
    return;
  case XF86XK_Stop:
  case XF86XK_PowerOff:
    if (has_tracked_calls()) {
      int cfd = open("/tmp/dwm_plugin_callscreen.fifo",
                     O_WRONLY | O_NONBLOCK | O_CLOEXEC);
      if (cfd >= 0) {
        (void)write(cfd, "HANGUP\n", 7);
        close(cfd);
      }
      cancel_session();
      return;
    }
    if (ksym == XF86XK_Stop && daemon_mode) {
      if (menu_mode == MODE_CLIENT) finish_client_session(1, NULL);
      else { hide_menu(); menu_mode = MODE_NONE; }
      return;
    }
    if (ksym != XF86XK_Stop && daemon_mode &&
        (menu_mode != MODE_BUILTIN || strcmp(current_builtin_menu, "power") != 0)) {
      if (active_client_fd >= 0)
        finish_client_session(1, NULL);
      open_builtin_menu("power", 0);
      return;
    }
    cancel_session();
    return;
  case XF86XK_Back:
  case XF86XK_KbdLcdMenu2:
    return;
  case XK_Home:
    if (cursor > 0) {
      cursor = 0;
      break;
    }
    sel = curr = matches;
    calcoffsets();
    break;
  case XK_Left:
    if (cursor > 0) {
      cursor = nextrune(-1);
      break;
    }
    if (lines > 0)
      return;
    /* fallthrough */
  case XF86XK_AudioRaiseVolume:
  case XK_Up:
    if (sel && sel->left) {
      sel = sel->left;
      if (sel->right == curr) {
        curr = prev;
        calcoffsets();
      }
    } else if (wrap_around) {
      curr = matchend;
      calcoffsets();
      curr = prev;
      calcoffsets();
      while (next && (curr = curr->right))
        calcoffsets();
      sel = matchend;
    }
    break;
  case XK_Next:
    if (!next)
      return;
    sel = curr = next;
    calcoffsets();
    break;
  case XK_Prior:
    if (!prev)
      return;
    sel = curr = prev;
    calcoffsets();
    break;
  case XK_Menu:
  case XF86XK_KbdLcdMenu1:
    return;
  case XF86XK_Phone:
  case XF86XK_PickupPhone:
  case XK_Return:
  case XK_KP_Enter:
    activate_selection(ev->state);
    if (!menu_active)
      return;
    break;
  case XK_Right:
    if (t9_was_active)
      break;
    if (text[cursor] != '\0') {
      cursor = nextrune(+1);
      break;
    }
    if (lines > 0)
      return;
    /* fallthrough */
  case XF86XK_AudioLowerVolume:
  case XK_Down:
    if (sel && sel->right) {
      sel = sel->right;
      if (sel == next) {
        curr = next;
      }
    } else if (wrap_around) {
      sel = curr = matches;
    }
    calcoffsets();
    break;
  case XK_Tab:
    if (!sel)
      return;
    strncpy(text, sel->text, sizeof text - 1);
    text[sizeof text - 1] = '\0';
    cursor = strlen(text);
    match();
    break;
  }

draw:
  if (menu_active || !daemon_mode)
    drawmenu();
}

static void
motionnotify(XEvent *e)
{
  struct item *item;
  XMotionEvent *ev = &e->xmotion;
  int y = 0, h = bh;
  char *pageup = "Page up", *pagedown = "Page down";
  char *gotop = "Go to top", *gobottom = "Go to bottom";
  char *alreadytop = "Already at top", *alreadybottom = "Already at bottom";

  if (ev->window != win)
    return;
  if (ev->state & ~Button1Mask)
    return;
  if (leo_grid() || leo_quick_panel()) return;

  if (lines > 0) {
    y = bh + input_rows * item_bh;
    for (item = curr; item != next; item = item->right) {
      if (ev->y >= y && ev->y < (y + item_bh)) {
        sel = item;
        drawmenu();
        return;
      }
      y += item_bh;
    }
    if (ev->y > mh || ev->y < 0) {
      if (ev->y >= mh && ev->y <= (mh + bh * scrollregion)) {
        nav->text = next ? pagedown : alreadybottom;
        drw_setscheme(drw, scheme[SchemeSel]);
        y = mh - bh;
      } else if (ev->y >= (mh + bh * scrollregion) && ev->y < (mh + bh * scrollregion * 2)) {
        nav->text = next ? gobottom : alreadybottom;
        drw_setscheme(drw, scheme[SchemeSel]);
        y = mh - bh;
      } else if (ev->y >= (0 - h * scrollregion) && ev->y <= 0) {
        nav->text = curr != matches ? pageup : alreadytop;
        drw_setscheme(drw, scheme[SchemeSel]);
        y = 0 + bh;
      } else if (ev->y >= (0 - h * scrollregion * 2) && ev->y <= (0 - h * scrollregion)) {
        nav->text = curr != matches ? gotop : alreadytop;
        drw_setscheme(drw, scheme[SchemeSel]);
        y = 0 + bh;
      } else {
        drawmenu();
        return;
      }
      drw_setscheme(drw, scheme[SchemeOut]);
      drw_text(drw, 0, y, mw, bh, lrpad / 2, nav->text, 0);
      drw_map(drw, win, 0, 0, mw, mh);
      XFlush(dpy);
      return;
    }
  }
}

static void
buttonpress(XEvent *e)
{
  struct item *item;
  XButtonPressedEvent *ev = &e->xbutton;
  int x = 0, y = 0, h = bh, w;

  if (ev->window != win)
    return;

  if (ev->button == Button3) {
    cancel_session();
    return;
  }

  if (leo_grid()) {
    int i=ev->y*4/mh*3+ev->x*3/mw;
    if (i>=0 && i<12) { sel=items+i; drawmenu(); }
    return;
  }
  if (leo_quick_panel()) {
    if (ev->button == Button1) {
      for (int i = 0; i < 11; ++i) {
        int tx, ty, tw, th;
        leo_quick_bounds(i, &tx, &ty, &tw, &th);
        if (ev->x >= tx && ev->x < tx + tw && ev->y >= ty && ev->y < ty + th) {
          sel = &items[leo_quick_order[i]];
          activate_selection(ev->state);
          return;
        }
      }
    }
    return;
  }

  if (prompt && *prompt)
    x += promptw;

  w = (lines > 0 || !matches) ? mw - x : inputw;

  if (ev->button == Button1 &&
     ((lines <= 0 && ev->x >= 0 && ev->x <= x + w +
     ((!prev || !curr->left) ? TEXTW("<") : 0)) ||
     (lines > 0 && ev->y >= y && ev->y <= y + h))) {
    insert(NULL, -cursor);
    drawmenu();
    return;
  }
  if (ev->button == Button2) {
    XConvertSelection(dpy, (ev->state & ShiftMask) ? clip : XA_PRIMARY,
                      utf8, utf8, win, CurrentTime);
    drawmenu();
    return;
  }
  if (ev->y >= (0 - h * scrollregion * 2) && ev->y <= (0 - h * scrollregion)) {
    sel = curr = matches;
    calcoffsets();
    drawmenu();
    return;
  }
  if ((ev->button == Button4 && prev) || (ev->y >= (0 - h * scrollregion) && ev->y <= 0)) {
    sel = curr = prev;
    calcoffsets();
    drawmenu();
    return;
  }
  if ((ev->button == Button5 && next) || (ev->y >= mh && ev->y <= (mh + bh * scrollregion))) {
    if (next)
      sel = curr = next;
    calcoffsets();
    drawmenu();
    return;
  }
  if (ev->y >= (mh + bh * scrollregion) && ev->y < (mh + bh * scrollregion * 2)) {
    if (next) {
      curr = matchend;
      calcoffsets();
      curr = prev;
      calcoffsets();
      while (next && (curr = curr->right))
        calcoffsets();
    }
    sel = matchend;
    drawmenu();
    return;
  }

  if (ev->button != Button1)
    return;
  if (ev->state & ~ControlMask & ~Button1Mask)
    return;
  if (lines > 0) {
    y = bh + input_rows * item_bh;
    for (item = curr; item != next; item = item->right) {
      if (ev->y >= y && ev->y < (y + item_bh)) {
        sel = item;
        activate_selection(ev->state);
        return;
      }
      y += item_bh;
    }
  } else if (matches) {
    x += inputw;
    w = TEXTW("<");
    if (prev && curr->left) {
      if (ev->x >= x && ev->x <= x + w) {
        sel = curr = prev;
        calcoffsets();
        drawmenu();
        return;
      }
    }
    for (item = curr; item != next; item = item->right) {
      x += w;
      w = MIN(TEXTW(item->text), mw - x - TEXTW(">"));
      if (ev->x >= x && ev->x <= x + w) {
        sel = item;
        activate_selection(ev->state);
        return;
      }
    }
    w = TEXTW(">");
    x = mw - w;
    if (next && ev->x >= x && ev->x <= x + w) {
      sel = curr = next;
      calcoffsets();
      drawmenu();
      return;
    }
  }
}

static void
paste(void)
{
  char *p, *q;
  int di;
  unsigned long dl;
  Atom da;

  if (XGetWindowProperty(dpy, win, utf8, 0, (sizeof text / 4) + 1, False,
                     utf8, &da, &di, &dl, &dl, (unsigned char **)&p)
      == Success && p) {
    insert(p, (q = strchr(p, '\n')) ? q - p : (ssize_t)strlen(p));
    XFree(p);
  }
  drawmenu();
}

static void
readstdin(void)
{
  char buf[sizeof text], *p;
  size_t i, imax = 0;
  unsigned int tmpmax = 0;

  free_items();
  for (i = 0; fgets(buf, sizeof buf, stdin); i++) {
    if ((p = strchr(buf, '\n')))
      *p = '\0';
    add_menu_item(buf, NULL, 0);
    if (lines == 0 && !centered) {
      drw_font_getexts(drw->fonts, buf, strlen(buf), &tmpmax, NULL);
      if (tmpmax > (unsigned int)inputw) {
        inputw = tmpmax;
        imax = i;
      }
    }
  }
  inputw = (items && items_count > 0 && lines == 0 && !centered) ? TEXTW(items[imax].text) : 0;
  if (prompt && (strcmp(prompt, "Sys") == 0 || strcmp(prompt, "Apps") == 0))
    apply_adaptive_menu_sort(NULL, &initialindex);
}

/* Built-in Sxmo Menu Builders */
static int
bt_is_unblocked_fast(void)
{
  if (access("/run/bluetoothd.pid", F_OK) != 0)
    return 0;
  DIR *d = opendir("/sys/class/rfkill");
  if (!d)
    return 0;
  struct dirent *ent;
  int unblocked = 0;
  while ((ent = readdir(d)) != NULL) {
    if (strncmp(ent->d_name, "rfkill", 6) != 0)
      continue;
    char path[256], rtype[32] = "", soft[16] = "0", hard[16] = "0";
    snprintf(path, sizeof(path), "/sys/class/rfkill/%s/type", ent->d_name);
    if (!read_first_line(path, rtype, sizeof(rtype)) || strcmp(rtype, "bluetooth") != 0)
      continue;
    snprintf(path, sizeof(path), "/sys/class/rfkill/%s/soft", ent->d_name);
    read_first_line(path, soft, sizeof(soft));
    snprintf(path, sizeof(path), "/sys/class/rfkill/%s/hard", ent->d_name);
    read_first_line(path, hard, sizeof(hard));
    if (strcmp(soft, "0") == 0 && strcmp(hard, "0") == 0)
      unblocked = 1;
    break;
  }
  closedir(d);
  return unblocked;
}

static int
timer_menu_state(char *desc, size_t desc_len)
{
  if (desc && desc_len > 0)
    desc[0] = '\0';

  const char *rdir = getenv("XDG_RUNTIME_DIR");
  const char *roots[3];
  int nroots = 0;
  if (rdir && rdir[0])
    roots[nroots++] = rdir;
  if (!rdir || strcmp(rdir, "/run/user/10000") != 0)
    roots[nroots++] = "/run/user/10000";
  if (!rdir || strcmp(rdir, "/tmp") != 0)
    roots[nroots++] = "/tmp";

  int state = 0;
  for (int i = 0; i < nroots && state < 2; i++) {
    char tdir[256];
    snprintf(tdir, sizeof(tdir), "%s/sxmo_timers", roots[i]);
    DIR *d = opendir(tdir);
    if (!d)
      continue;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
      size_t nlen = strlen(ent->d_name);
      if (nlen <= 6 || strcmp(ent->d_name + nlen - 6, ".timer") != 0)
        continue;
      char *endp = NULL;
      long pid = strtol(ent->d_name, &endp, 10);
      if (!endp || strcmp(endp, ".timer") != 0 || pid <= 0 ||
          kill((pid_t)pid, 0) != 0)
        continue;
      char fpath[384];
      snprintf(fpath, sizeof(fpath), "%s/%s", tdir, ent->d_name);
      char line[128] = "";
      if (!read_first_line(fpath, line, sizeof(line)))
        continue;
      char tmode[32] = "", tend[32] = "", tlabel[64] = "";
      int nf = sscanf(line, "%31s %31s %63[^\n]", tmode, tend, tlabel);
      if (nf >= 1 && strcmp(tmode, "ringing") == 0) {
        state = 2;
        if (desc && desc_len > 0 && tlabel[0])
          snprintf(desc, desc_len, "%s", tlabel);
        break;
      }
      if (nf >= 1 && strcmp(tmode, "running") == 0 && state == 0) {
        state = 1;
        if (desc && desc_len > 0 && tlabel[0])
          snprintf(desc, desc_len, "%s", tlabel);
      }
    }
    closedir(d);
  }

  if (state < 2 && access("/tmp/sxmo_timer_ringing", F_OK) == 0) {
    char rbuf[32] = "";
    if (read_first_line("/tmp/sxmo_timer_ringing", rbuf, sizeof(rbuf))) {
      long rpid = strtol(rbuf, NULL, 10);
      if (rpid > 0 && kill((pid_t)rpid, 0) == 0)
        state = 2;
    }
  }
  return state;
}

static int
count_notifications(void)
{
  const char *ndir = getenv("SXMO_NOTIFDIR");
  char default_dir[256];
  if (!ndir || !ndir[0]) {
    const char *home = getenv("HOME");
    if (!home || !home[0])
      home = "/home/user";
    snprintf(default_dir, sizeof(default_dir), "%s/.local/share/sxmo/notifications", home);
    ndir = default_dir;
  }
  DIR *d = opendir(ndir);
  if (!d)
    return 0;
  int n = 0;
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (ent->d_name[0] == '.')
      continue;
    char fpath[512];
    snprintf(fpath, sizeof(fpath), "%s/%s", ndir, ent->d_name);
    struct stat st;
    if (stat(fpath, &st) == 0 && S_ISREG(st.st_mode))
      n++;
  }
  closedir(d);
  return n;
}

static int
is_live_sxmo_call_file(const char *cdir, const char *name)
{
  if (!name || name[0] == '\0' || name[0] == '.')
    return 0;
  const char *dot = strrchr(name, '.');
  if (!dot || dot == name || dot[1] == '\0')
    return 0;
  const char *ext = dot + 1;
  static const char *const live_exts[] = {
    "pickedupcall", "initiatedcall", "ringing-in", "dialing",
    "ringing-out", "active", "held", "waiting",
  };
  for (size_t i = 0; i < sizeof(live_exts) / sizeof(live_exts[0]); i++) {
    if (strcmp(ext, live_exts[i]) == 0)
      return 1;
  }
  if (strcmp(ext, "monitoredcall") == 0) {
    static const char *const term_exts[] = {
      "discardedcall", "hangedupcall", "terminated", "blockedcall",
    };
    char p[512];
    int blen = (int)(dot - name);
    for (size_t i = 0; i < sizeof(term_exts) / sizeof(term_exts[0]); i++) {
      int n = snprintf(p, sizeof(p), "%s/%.*s.%s", cdir, blen, name, term_exts[i]);
      if (n > 0 && (size_t)n < sizeof(p) && access(p, F_OK) == 0)
        return 0;
    }
    return 1;
  }
  return 0;
}

static int
has_tracked_calls(void)
{
  if (access("/tmp/sxmo_call_ringing", F_OK) == 0 ||
      access("/tmp/sxmo_active_call", F_OK) == 0)
    return 1;
  const char *rdir = getenv("XDG_RUNTIME_DIR");
  char cdir[256];
  snprintf(cdir, sizeof(cdir), "%s/sxmo_calls", (rdir && rdir[0]) ? rdir : "/run/user/10000");
  DIR *d = opendir(cdir);
  if (!d)
    return 0;
  struct dirent *ent;
  int found = 0;
  while ((ent = readdir(d)) != NULL) {
    if (is_live_sxmo_call_file(cdir, ent->d_name)) {
      found = 1;
      break;
    }
  }
  closedir(d);
  return found;
}

static void
trim_inplace(char *s)
{
  if (!s)
    return;
  char *p = s;
  while (*p && isspace((unsigned char)*p))
    p++;
  if (p != s)
    memmove(s, p, strlen(p) + 1);
  size_t len = strlen(s);
  while (len > 0 && isspace((unsigned char)s[len - 1]))
    s[--len] = '\0';
}

static void
add_parsed_choice_line(const char *line)
{
  if (!line || !line[0])
    return;
  char buf[1024];
  snprintf(buf, sizeof(buf), "%s", line);
  char *c1 = strchr(buf, '^');
  if (!c1)
    return;
  *c1 = '\0';
  char *c2 = strchr(c1 + 1, '^');
  if (!c2)
    return;
  *c2 = '\0';
  char *label = buf;
  char *loop_str = c1 + 1;
  char *cmd = c2 + 1;
  trim_inplace(label);
  trim_inplace(loop_str);
  trim_inplace(cmd);
  if (!label[0] || !cmd[0])
    return;
  if (access("/tmp/bananarchy_duress_mode", F_OK) == 0) {
    if (strstr(label, "Bantam") || strstr(label, "SIP") ||
        strstr(label, "IRC") || strstr(label, "Tox") ||
        strstr(label, "Quagr") ||
        strstr(label, "BAuth") || strstr(label, "Yabasic") ||
        strstr(label, "Passcode") || strstr(label, "Terminal") ||
        strstr(cmd, "xsip") || strstr(cmd, "xirc") ||
        strstr(cmd, "xtox") || strstr(cmd, "xquagr") ||
        strstr(cmd, "xbauth") || strstr(cmd, "xyab") ||
        strstr(cmd, "xpasscode") ||
        strstr(cmd, "sxmo_terminal.sh") || strncmp(cmd, "st ", 3) == 0 ||
        strcmp(cmd, "st") == 0)
      return;
  }
  char clean_lbl[ADAPTIVE_KEY_MAX];
  adaptive_extract_clean_title(label, clean_lbl, sizeof(clean_lbl));
  if (has_item_clean_title(clean_lbl))
    return;
  for (size_t i = 0; i < items_count; i++) {
    if (items[i].text && strcmp(items[i].text, label) == 0)
      return;
    if (items[i].text && strstr(label, "Themes") && strstr(items[i].text, "Themes"))
      return;
    if (items[i].text && strstr(label, "Bantam") && strstr(items[i].text, "Bantam"))
      return;
    if (items[i].text && strstr(label, "ReMEdy") && strstr(items[i].text, "ReMEdy"))
      return;
    if (items[i].text && strstr(label, "Scoundrel") && strstr(items[i].text, "Scoundrel"))
      return;
    if (items[i].text && strstr(label, "Passcode") && strstr(items[i].text, "Passcode"))
      return;
    if (items[i].text && strstr(label, "SIP VoIP") && strstr(items[i].text, "SIP VoIP"))
      return;
    if (items[i].text && strstr(label, "Email") && strstr(items[i].text, "Email"))
      return;
    if (items[i].text && strstr(label, "IRC Chat") && strstr(items[i].text, "IRC Chat"))
      return;
    if (items[i].text && strstr(label, "Tox Messenger") && strstr(items[i].text, "Tox Messenger"))
      return;
    if (items[i].text && strstr(label, "Quagr") && strstr(items[i].text, "Quagr"))
      return;
    if (items[i].text && strstr(label, "Kopher") && strstr(items[i].text, "Kopher"))
      return;
    if (items[i].text && strstr(label, "GPS & Maps") && strstr(items[i].text, "GPS & Maps"))
      return;
    if (items[i].text && strstr(label, "QR Scanner") && strstr(items[i].text, "QR Scanner"))
      return;
    if (items[i].text && strstr(label, "BAuth") && strstr(items[i].text, "BAuth"))
      return;
    if (items[i].text && strstr(label, "Yabasic IDE") && strstr(items[i].text, "Yabasic IDE"))
      return;
  }
  char tr_label[1024];
  const char *use_label = label;
  const char *use_canon = clean_lbl[0] ? clean_lbl : NULL;
  if (clean_lbl[0]) {
    const char *tr = neoui_tr(clean_lbl);
    if (tr && strcmp(tr, clean_lbl) != 0) {
      size_t cplen = 0;
      uint32_t cp = adaptive_decode_utf8_cp(label, &cplen);
      if (cp >= 0x2000 && cplen > 0 && cplen < 16 &&
          (label[cplen] == ' ' || label[cplen] == '\t')) {
        snprintf(tr_label, sizeof(tr_label), "%.*s %s", (int)cplen, label, tr);
      } else {
        snprintf(tr_label, sizeof(tr_label), "%s", tr);
      }
      use_label = tr_label;
    }
  }
  int loop = (strchr(loop_str, '1') != NULL) ? 1 : 0;
  if (strncmp(cmd, "sxmo_appmenu.sh ", 16) == 0) {
    const char *sub = cmd + 16;
    while (*sub && isspace((unsigned char)*sub))
      sub++;
    char act[128];
    snprintf(act, sizeof(act), "@menu:%s", sub);
    add_menu_item_key(use_label, use_canon, act, 1);
  } else if (strcmp(cmd, "quit") == 0) {
    add_menu_item_key(use_label, use_canon, "@close", 0);
  } else {
    add_menu_item_key(use_label, use_canon, cmd, loop);
  }
}

static void
append_active_call_entries(void)
{
  if (!has_tracked_calls())
    return;
  char label[128];
  if (access("/tmp/sxmo_call_ringing", F_OK) == 0) {
    snprintf(label, sizeof(label), "%s %s", ICON_PHN, neoui_tr("Incoming Call"));
    add_menu_item_key(label, "Incoming Call", "@plugin:callscreen", 0);
  } else {
    snprintf(label, sizeof(label), "%s %s", ICON_PHN, neoui_tr("Call Screen"));
    add_menu_item_key(label, "Call Screen", "@plugin:callscreen", 0);
  }
}

static void
load_cache_or_hook(const char *cache_name, const char *hook_cmd)
{
  const char *rdir = getenv("XDG_RUNTIME_DIR");
  char path[256];
  snprintf(path, sizeof(path), "%s/%s", (rdir && rdir[0]) ? rdir : "/run/user/10000", cache_name);
  FILE *fp = fopen(path, "r");
  if (!fp) {
    snprintf(path, sizeof(path), "/tmp/%s", cache_name);
    fp = fopen(path, "r");
  }
  if (!fp) {
    fp = popen(hook_cmd, "r");
    if (!fp)
      return;
    char line[1024];
    while (fgets(line, sizeof(line), fp))
      add_parsed_choice_line(line);
    pclose(fp);
    return;
  }
  char line[1024];
  while (fgets(line, sizeof(line), fp))
    add_parsed_choice_line(line);
  fclose(fp);
}

static void
populate_notifications_menu(void)
{
  const char *ndir = getenv("SXMO_NOTIFDIR");
  char default_dir[256];
  if (!ndir || !ndir[0]) {
    const char *home = getenv("HOME");
    snprintf(default_dir, sizeof(default_dir), "%s/.local/share/sxmo/notifications",
             (home && home[0]) ? home : "/home/user");
    ndir = default_dir;
  }
  DIR *d = opendir(ndir);
  if (!d)
    return;

  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (ent->d_name[0] == '.')
      continue;
    char fpath[512];
    snprintf(fpath, sizeof(fpath), "%s/%s", ndir, ent->d_name);
    struct stat st;
    if (stat(fpath, &st) != 0 || !S_ISREG(st.st_mode))
      continue;

    FILE *fp = fopen(fpath, "r");
    if (!fp)
      continue;
    char l1[256] = "", l2[256] = "", l3[512] = "";
    (void)fgets(l1, sizeof(l1), fp);
    (void)fgets(l2, sizeof(l2), fp);
    if (fgets(l3, sizeof(l3), fp)) {
      char *nl = strpbrk(l3, "\r\n");
      if (nl)
        *nl = '\0';
    }
    fclose(fp);
    if (!l3[0])
      snprintf(l3, sizeof(l3), "%s", ent->d_name);

    char label[560], act[560];
    snprintf(label, sizeof(label), "%s %s", ICON_BEL, l3);
    snprintf(act, sizeof(act), "@notif_open:%s", fpath);
    add_menu_item(label, act, 0);
  }
  closedir(d);
}

static int
cmp_cstr_ptr(const void *a, const void *b)
{
  const char *sa = *(const char *const *)a;
  const char *sb = *(const char *const *)b;
  return strcmp(sa, sb);
}

static void
scan_zoneinfo_recursive(const char *base_dir, const char *rel_dir,
                        char ***list_io, size_t *count_io, size_t *cap_io)
{
  char full_dir[512];
  if (rel_dir && rel_dir[0])
    snprintf(full_dir, sizeof(full_dir), "%s/%s", base_dir, rel_dir);
  else
    snprintf(full_dir, sizeof(full_dir), "%s", base_dir);

  DIR *d = opendir(full_dir);
  if (!d)
    return;

  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    const char *nm = ent->d_name;
    if (nm[0] == '.' || strcmp(nm, "posix") == 0 || strcmp(nm, "right") == 0 ||
        strcmp(nm, "zone.tab") == 0 || strcmp(nm, "zone1970.tab") == 0 ||
        strcmp(nm, "iso3166.tab") == 0 || strcmp(nm, "leapseconds") == 0 ||
        strcmp(nm, "tzdata.zi") == 0 || strcmp(nm, "localtime") == 0 ||
        strcmp(nm, "posixrules") == 0)
      continue;

    char rel_path[512], child_full[512];
    if (rel_dir && rel_dir[0])
      snprintf(rel_path, sizeof(rel_path), "%s/%s", rel_dir, nm);
    else
      snprintf(rel_path, sizeof(rel_path), "%s", nm);
    snprintf(child_full, sizeof(child_full), "%s/%s", base_dir, rel_path);

    struct stat st;
    if (stat(child_full, &st) != 0)
      continue;
    if (S_ISDIR(st.st_mode)) {
      scan_zoneinfo_recursive(base_dir, rel_path, list_io, count_io, cap_io);
    } else if (S_ISREG(st.st_mode)) {
      if (*count_io >= *cap_io) {
        size_t ncap = (*cap_io == 0) ? 256 : (*cap_io * 2);
        char **nlist = realloc(*list_io, ncap * sizeof(char *));
        if (!nlist)
          break;
        *list_io = nlist;
        *cap_io = ncap;
      }
      (*list_io)[*count_io] = strdup(rel_path);
      if ((*list_io)[*count_io])
        (*count_io)++;
    }
  }
  closedir(d);
}

/* U1: Config-menu idle-blank timeout helpers. */
static int
read_idle_blank_secs(void)
{
  const char *home = getenv("HOME");
  char path[256], buf[32];
  if (!home || !home[0])
    home = "/home/user";
  snprintf(path, sizeof(path), "%s/.config/sxmo/idle_blank_timeout", home);
  if (!read_first_line(path, buf, sizeof(buf)))
    return 15;
  char *end = NULL;
  long v = strtol(buf, &end, 10);
  if (end == buf || v < 0 || v > 86400)
    return 15;
  return (int)v;
}

static const char *
idle_blank_label(int secs)
{
  static char out[48];
  if (secs <= 0)
    return neoui_tr("Off");
  if (secs < 60) {
    snprintf(out, sizeof(out), neoui_tr("%d s"), secs);
    return out;
  }
  if (secs % 60 == 0) {
    snprintf(out, sizeof(out), neoui_tr("%d min"), secs / 60);
    return out;
  }
  snprintf(out, sizeof(out), neoui_tr("%d min %d s"), secs / 60, secs % 60);
  return out;
}

/* Config-menu time source (NTP network vs GNSS only) helpers. */
static void
time_source_path(char *path, size_t len)
{
  const char *home = getenv("HOME");
  if (!home || !home[0])
    home = "/home/user";
  snprintf(path, len, "%s/.config/sxmo/time_source", home);
}

static const char *
read_time_source(void)
{
  char path[256], buf[32] = "";
  time_source_path(path, sizeof(path));
  if (read_first_line(path, buf, sizeof(buf)) && strcmp(buf, "gps") == 0)
    return "gps";
  return "network";
}

static const char *
read_ntp_server(void)
{
  static char buf[128];
  buf[0] = '\0';
  if (read_first_line("/etc/bananarchy/ntp-servers", buf, sizeof(buf)) && buf[0])
    return buf;
  return "default";
}

static void
populate_timezone_menu(void)
{
  char **tz_list = NULL;
  size_t tz_count = 0, tz_cap = 0;
  scan_zoneinfo_recursive("/usr/share/zoneinfo", "", &tz_list, &tz_count, &tz_cap);
  if (tz_count > 1)
    qsort(tz_list, tz_count, sizeof(char *), cmp_cstr_ptr);

  for (size_t i = 0; i < tz_count; i++) {
    char cmd[768];
    snprintf(cmd, sizeof(cmd),
             "doas -n setup-timezone -z '%s' >/dev/null 2>&1; "
             "sxmo_hook_statusbar.sh time >/dev/null 2>&1; "
             "[ -p /tmp/dwm_plugin_locker.fifo ] && timeout 1 printf 'REFRESH_TIME\\n' > /tmp/dwm_plugin_locker.fifo 2>/dev/null || true; "
             "bananarchy-coverctl REFRESH >/dev/null 2>&1 || true; "
             "killall -q -USR1 bananarchy-run-aligned >/dev/null 2>&1 || true",
             tz_list[i]);
    add_menu_item(tz_list[i], cmd, 0);
    free(tz_list[i]);
  }
  free(tz_list);
}

static void
open_builtin_menu(const char *menu_name, int keep_idx)
{
  char label[256], cmd[512];

  if (!menu_name || !menu_name[0] || strcmp(menu_name, "ctx") == 0) {
    const char *rdir = getenv("XDG_RUNTIME_DIR");
    char fpath[256];
    snprintf(fpath, sizeof(fpath), "%s/sxmo.focusedwin", (rdir && rdir[0]) ? rdir : "/run/user/10000");
    FILE *fp = fopen(fpath, "r");
    char cls[128] = "", ttl[256] = "";
    if (fp) {
      if (fgets(cls, sizeof(cls), fp))
        trim_inplace(cls);
      if (fgets(ttl, sizeof(ttl), fp))
        trim_inplace(ttl);
      fclose(fp);
    }
    if (!cls[0] || strcmp(cls, "sys") == 0) {
      menu_name = "sys";
    } else if (strcmp(cls, "st") == 0 || strncmp(cls, "st-", 3) == 0) {
      if (strstr(ttl, "nano"))
        menu_name = "nano";
      else
        menu_name = "st";
    } else {
      menu_name = "wm";
    }
  }

  snprintf(current_builtin_menu, sizeof(current_builtin_menu), "%s", menu_name);
  menu_mode = MODE_BUILTIN;
  int duress = (access("/tmp/bananarchy_duress_mode", F_OK) == 0);

  /* LEO grouped menus. Reuse existing native plugins and handlers. */
#define LEO_MENU(icon, title, action, loop) do { \
    snprintf(label, sizeof(label), "%s %s", (icon), (title)); \
    add_menu_item(label, (action), (loop)); \
  } while (0)
#define LEO_LOCAL(pt, en) (strncmp(neoui_i18n_locale(), "pt", 2) == 0 ? (pt) : (en))
  if (strcmp(menu_name, "quick") == 0) {
    reset_session_defaults(1, LEO_LOCAL("Atalhos rápidos", "Quick settings"));
    /* The preloaded daemon ignores SIGCHLD. Read stdout instead of relying
     * on system() to collect the exit status of an auto-reaped child. */
    char radio[32] = "";
    FILE *state = popen("LC_ALL=C timeout 1 nmcli radio wifi 2>/dev/null", "r");
    if (state) {
      if (!fgets(radio, sizeof(radio), state)) radio[0] = 0;
      pclose(state);
    }
    int wifi = !strncmp(radio, "enabled", 7);
    snprintf(label, sizeof(label), "%s Wi-Fi %s", ICON_NET, wifi ? ICON_TON : (radio[0] ? ICON_TOF : ""));
    add_menu_item(label, "@toggle:leo_wifi", 1);
    snprintf(label, sizeof(label), "%s %s %s", ICON_BTH, neoui_tr("Bluetooth"), bt_is_unblocked_fast() ? ICON_TON : ICON_TOF);
    add_menu_item(label, "@toggle:bluetooth", 1);
    const char *gps = "";
    state = popen("LC_ALL=C timeout 1 /usr/bin/bananarchy-gps-modem.sh status 2>/dev/null", "r");
    if (state) {
      char line[256];
      while (fgets(line, sizeof(line), state))
        if (strstr(line, "enabled:"))
          gps = strstr(line, "gps-") ? ICON_TON : ICON_TOF;
      pclose(state);
    }
    snprintf(label, sizeof(label), "%s GPS %s", ICON_MAP, gps);
    add_menu_item(label, "@plugin:gps", 0);
    char torch[32] = "";
    if (read_first_line("/sys/class/leds/white:torch/brightness", torch, sizeof(torch)) ||
        read_first_line("/sys/class/leds/white:flash/brightness", torch, sizeof(torch))) {
      snprintf(label, sizeof(label), "%s %s %s", ICON_FLL, neoui_tr("Flashlight"), atoi(torch) > 0 ? ICON_TON : ICON_TOF);
      add_menu_item(label, "@toggle:flashlight", 1);
    } else {
      LEO_MENU(ICON_FLL, LEO_LOCAL("Lanterna indisponível", "Flashlight unavailable"), "@menu:quick", 1);
    }
    snprintf(label, sizeof(label), "%s %s %s", ICON_PLN, neoui_tr("Airplane mode"), access("/run/bananarchy/airplane-mode", F_OK) == 0 ? ICON_TON : ICON_TOF);
    add_menu_item(label, "@toggle:airplane", 1);
    LEO_MENU(ICON_CFG, neoui_tr("Config"), "@menu:config", 1);
    char br[32] = "0", mx[32] = "1";
    read_first_line("/sys/class/backlight/backlight/brightness", br, sizeof(br));
    read_first_line("/sys/class/backlight/backlight/max_brightness", mx, sizeof(mx));
    leo_brightness = 100 * atoi(br) / MAX(1, atoi(mx));
    FILE *vol = popen("timeout 1 sxmo_audio.sh vol get 2>/dev/null", "r");
    if (vol) {
      char pct[24];
      if (fgets(pct, sizeof(pct), vol)) leo_volume = MIN(100, MAX(0, atoi(pct)));
      pclose(vol);
    }
    leo_music = access("/tmp/bananarchy_music_playing.pid", F_OK)==0 ||
                access("/tmp/bananarchy_music_paused.pid", F_OK)==0;
    snprintf(label, sizeof(label), "%s %s + (%d%%)", ICON_ARU, neoui_tr("Brightness"), 100 * atoi(br) / MAX(1, atoi(mx)));
    add_menu_item(label, "@toggle:bright_up", 1);
    LEO_MENU(ICON_ARD, LEO_LOCAL("Brilho -", "Brightness -"), "@toggle:bright_down", 1);
    LEO_MENU(ICON_MUS, "Volume +5%", "@toggle:leo_vol_up", 1);
    LEO_MENU(ICON_MUS, "Volume -5%", "@toggle:leo_vol_down", 1);
    if (leo_music) LEO_MENU(ICON_MUS, neoui_tr("Music"), "@menu:leo_player", 1);
    else LEO_MENU(ICON_CLS, neoui_tr("Close Menu"), "@close", 0);
  } else if (!strcmp(menu_name, "leo_player")) {
    reset_session_defaults(1, neoui_tr("Music"));
    LEO_MENU(ICON_MUS, LEO_LOCAL("Pausar / reproduzir","Pause / play"), "@toggle:music_PLAYPAUSE", 1);
    LEO_MENU(ICON_MUS, LEO_LOCAL("Anterior","Previous"), "@toggle:music_PREV", 1);
    LEO_MENU(ICON_MUS, LEO_LOCAL("Próxima","Next"), "@toggle:music_NEXT", 1);
    LEO_MENU(ICON_CLS, LEO_LOCAL("Fechar player","Close player"), "@toggle:music_QUIT", 0);
  } else if (strcmp(menu_name, "sys") == 0) {
    reset_session_defaults(1, LEO_LOCAL("Menu principal", "Main menu"));
    append_active_call_entries();
    LEO_MENU(ICON_PHN, LEO_LOCAL("Telefone", "Phone"), "@menu:leo_phone", 1);
    LEO_MENU(ICON_MSG, neoui_tr("Texts"), "@plugin:sms", 0);
    LEO_MENU(ICON_USR, neoui_tr("Contacts"), "@plugin:contacts", 0);
    LEO_MENU(ICON_GLB, LEO_LOCAL("Internet", "Internet"), "@menu:leo_internet", 1);
    LEO_MENU(ICON_CAM, LEO_LOCAL("Multimídia", "Media"), "@menu:leo_media", 1);
    LEO_MENU(ICON_DIR, neoui_tr("Files"), "@plugin:files", 0);
    LEO_MENU(ICON_CAL, LEO_LOCAL("Organizador", "Organizer"), "@menu:leo_tools", 1);
    LEO_MENU(ICON_GRD, neoui_tr("Apps"), "@menu:applications", 1);
    if (!duress) LEO_MENU("\xef\x81\xba", LEO_LOCAL("Loja de aplicativos", "App store"), "@menu:leo_store", 1);
    LEO_MENU(ICON_GAM, neoui_tr("Games"), "@menu:games", 1);
    LEO_MENU(ICON_CFG, neoui_tr("Config"), "@menu:config", 1);
    LEO_MENU(ICON_MNU, LEO_LOCAL("Todos os recursos", "All features"), "@menu:leo_all", 1);
  } else if (!duress && !strcmp(menu_name,"leo_store")) {
    reset_session_defaults(1, LEO_LOCAL("Loja","Store"));
    LEO_MENU(ICON_GLB, "Internet", "@menu:store_net", 1);
    LEO_MENU(ICON_DIR, neoui_tr("Files"), "@menu:store_files", 1);
    LEO_MENU(ICON_CAL, LEO_LOCAL("Organizador","Organizer"), "@menu:store_tools", 1);
    LEO_MENU(ICON_CFG, LEO_LOCAL("Atualizar","Refresh"), "sxmo_terminal.sh sh -c 'doas -n /usr/bin/leo-app-install.sh update; read -r _'", 0);
  } else if (!duress && !strncmp(menu_name,"store_",6)) {
    reset_session_defaults(1, LEO_LOCAL("Loja","Store"));
    const char *packages[]={"lynx","mc","nnn","ncdu","calcurse","irssi"};
    const char *descs[]={"Navegador","Arquivos","Explorador","Espaço","Agenda","IRC"};
    for (int i=0;i<6;i++) {
      if (strcmp(menu_name,(i==0||i==5)?"store_net":(i==4?"store_tools":"store_files"))) continue;
      snprintf(cmd,sizeof cmd,"sh /usr/bin/leo-app-store.sh %s",packages[i]);
      snprintf(label,sizeof label,"%s %s - %s",ICON_GRD,packages[i],descs[i]);
      add_menu_item(label,cmd,0);
    }
  } else if (strcmp(menu_name, "leo_phone") == 0) {
    reset_session_defaults(1, LEO_LOCAL("Telefone", "Phone"));
    LEO_MENU(ICON_PHN, neoui_tr("Dialer"), "@plugin:dialer", 0);
    LEO_MENU(ICON_PHL, neoui_tr("Call Log"), "@plugin:calllog", 0);
    LEO_MENU(ICON_PHN, neoui_tr("Modem"), "@plugin:modem", 0);
    if (!duress) LEO_MENU(ICON_PHN, neoui_tr("SIP VoIP"), "@plugin:sip", 0);
  } else if (strcmp(menu_name, "leo_internet") == 0) {
    reset_session_defaults(1, "Internet");
    LEO_MENU(ICON_GLB, neoui_tr("Webarchy Browser"), "@plugin:webarchy", 0);
    LEO_MENU(ICON_GLB, neoui_tr("Kopher (SmallWeb)"), "@plugin:smallweb", 0);
    LEO_MENU(ICON_EML, neoui_tr("Email"), "@plugin:email", 0);
    LEO_MENU(ICON_NET, neoui_tr("Networks"), "@plugin:networks", 0);
  } else if (strcmp(menu_name, "leo_media") == 0) {
    reset_session_defaults(1, LEO_LOCAL("Multimídia", "Media"));
    LEO_MENU(ICON_CAM, neoui_tr("Camera"), "@plugin:camera", 0);
    LEO_MENU(ICON_MUS, neoui_tr("Music"), "@plugin:music", 0);
    LEO_MENU(ICON_SCN, neoui_tr("QR Scanner"), "@plugin:qr", 0);
  } else if (strcmp(menu_name, "leo_tools") == 0) {
    reset_session_defaults(1, LEO_LOCAL("Organizador", "Organizer"));
    LEO_MENU(ICON_CAL, neoui_tr("Calendar"), "@plugin:calendar", 0);
    LEO_MENU(ICON_BEL, neoui_tr("Alarms"), "@plugin:alarm", 0);
    LEO_MENU(ICON_CLC, neoui_tr("Calculator"), "@plugin:rpn", 0);
    LEO_MENU(ICON_MAP, neoui_tr("GPS & Maps"), "@plugin:gps", 0);
  } else if (strcmp(menu_name, "config") == 0) {
    reset_session_defaults(1, neoui_tr("Config"));
    if (!duress) LEO_MENU(ICON_KBD, LEO_LOCAL("Botões da tela inicial","Home keys"), "sh /usr/bin/leo-home-keys.sh", 0);
    LEO_MENU(ICON_NET, LEO_LOCAL("Conectividade", "Connectivity"), "@menu:leo_cfg_network", 1);
    LEO_MENU(ICON_MUS, LEO_LOCAL("Sons e vibração", "Sound and vibration"), "@menu:leo_cfg_audio", 1);
    LEO_MENU(ICON_THM, neoui_tr("Screen"), "@menu:leo_cfg_screen", 1);
    LEO_MENU(ICON_CLK, LEO_LOCAL("Data e hora", "Date and time"), "@menu:leo_cfg_time", 1);
    LEO_MENU(ICON_KBD, LEO_LOCAL("Idioma e teclado", "Language and keyboard"), "@menu:leo_cfg_input", 1);
    if (!duress) {
      LEO_MENU(ICON_DIR, LEO_LOCAL("Armazenamento", "Storage"), "@menu:sdcard", 1);
      LEO_MENU(ICON_SHD, LEO_LOCAL("Segurança e privacidade", "Security and privacy"), "@menu:leo_cfg_security", 1);
    }
    LEO_MENU(ICON_PWR, neoui_tr("Power"), "@menu:power", 1);
    LEO_MENU(ICON_INF, neoui_tr("System"), "@menu:leo_cfg_system", 1);
    LEO_MENU(ICON_CLS, neoui_tr("Back"), "@menu:sys", 1);
  } else if (strcmp(menu_name, "leo_cfg_network") == 0) {
    reset_session_defaults(1, LEO_LOCAL("Conectividade", "Connectivity"));
    LEO_MENU(ICON_NET, "Wi-Fi / 4G / APN", "@plugin:networks", 0);
    LEO_MENU(ICON_BTH, neoui_tr("Bluetooth"), "@plugin:networks:bluetooth", 0);
    LEO_MENU(ICON_PLN, neoui_tr("Airplane mode"), "@toggle:airplane", 1);
    LEO_MENU(ICON_MDD, neoui_tr("Cell-off mode"), "@toggle:cell_off", 1);
    LEO_MENU(ICON_MAP, neoui_tr("GPS & Maps"), "@plugin:gps", 0);
  } else if (strcmp(menu_name, "leo_cfg_audio") == 0) {
    reset_session_defaults(1, LEO_LOCAL("Sons e vibração", "Sound and vibration"));
    LEO_MENU(ICON_MUS, neoui_tr("Audio"), "@menu:audio", 1);
    LEO_MENU(ICON_BEL, neoui_tr("Ringtones"), "@plugin:ringtones", 0);
  } else if (strcmp(menu_name, "leo_cfg_screen") == 0) {
    reset_session_defaults(1, neoui_tr("Screen"));
    LEO_MENU(ICON_ARU, LEO_LOCAL("Brilho +", "Brightness +"), "@toggle:bright_up", 1);
    LEO_MENU(ICON_ARD, LEO_LOCAL("Brilho -", "Brightness -"), "@toggle:bright_down", 1);
    LEO_MENU(ICON_THM, neoui_tr("Themes"), "@plugin:themes", 0);
    LEO_MENU(ICON_THM, neoui_tr("Wallpapers"), "@plugin:wallpapers", 0);
    LEO_MENU(ICON_CLK, neoui_tr("Screen blank"), "@menu:idle_blank", 1);
  } else if (strcmp(menu_name, "leo_cfg_time") == 0) {
    reset_session_defaults(1, LEO_LOCAL("Data e hora", "Date and time"));
    LEO_MENU(ICON_CLK, LEO_LOCAL("Ajustar manualmente", "Set manually"), "sh /usr/bin/leo-manual-time.sh", 0);
    LEO_MENU(ICON_CLK, neoui_tr("Change Timezone"), "@menu:timezone", 1);
    LEO_MENU(ICON_CLK, neoui_tr("Sync net time"), "/usr/bin/bananarchy-sync-net-time.sh", 0);
    LEO_MENU(ICON_CLK, neoui_tr("NTP server"), "@menu:ntp_server", 1);
    snprintf(label, sizeof(label), "%s %s: %s", ICON_CLK, neoui_tr("Time source"), strcmp(read_time_source(), "gps") == 0 ? neoui_tr("GPS only") : neoui_tr("Network (NTP)"));
    add_menu_item(label, "@toggle:time_source", 1);
    LEO_MENU(ICON_MAP, LEO_LOCAL("Sincronizar por GPS", "Sync GPS time"), "/usr/bin/bananarchy-sync-gps-time.sh", 0);
  } else if (strcmp(menu_name, "leo_cfg_input") == 0) {
    reset_session_defaults(1, LEO_LOCAL("Idioma e teclado", "Language and keyboard"));
    LEO_MENU(ICON_GLB, neoui_tr("Language"), "@plugin:locale", 0);
    LEO_MENU(ICON_KBD, neoui_tr("Keyboard"), "@plugin:kbd", 0);
    if (!duress) LEO_MENU(ICON_KBD, LEO_LOCAL("Debounce após reiniciar","Debounce after reboot"), "@menu:leo_debounce", 1);
  } else if (!duress && (!strcmp(menu_name,"leo_debounce") || !strcmp(menu_name,"leo_saver"))) {
    int keys = !strcmp(menu_name,"leo_debounce");
    int values[] = {45,55,80,120,160};
    reset_session_defaults(1, keys ? LEO_LOCAL("Após reiniciar","After reboot") : LEO_LOCAL("Economia","Battery saver"));
    for (int i=0; i < (keys ? 5 : 6); ++i) {
      int v = keys ? values[i] : (i+1)*5;
      snprintf(label,sizeof(label),"%s %d%s",keys ? ICON_KBD : ICON_PWR,v,keys ? " ms" : "%");
      snprintf(cmd,sizeof(cmd),"doas -n /usr/bin/leo-cpu-governor.sh %s %d",keys ? "debounce" : "threshold",v);
      add_menu_item(label,cmd,0);
    }
  } else if (strcmp(menu_name, "leo_cfg_security") == 0) {
    reset_session_defaults(1, LEO_LOCAL("Segurança e privacidade", "Security and privacy"));
    if (!duress) {
      LEO_MENU(ICON_PLK, neoui_tr("Passcode"), "@plugin:passcode", 0);
      LEO_MENU(ICON_SHD, neoui_tr("Privacy Center"), "@plugin:privacy", 0);
    }
  } else if (strcmp(menu_name, "leo_cfg_system") == 0) {
    reset_session_defaults(1, neoui_tr("System"));
    if (!duress) LEO_MENU(ICON_CFG, LEO_LOCAL("Governors da CPU", "CPU governors"), "sh /usr/bin/leo-cpu-governor-menu.sh", 0);
    if (!duress) LEO_MENU(ICON_PWR, LEO_LOCAL("Economia automática","Automatic saver"), "@menu:leo_saver", 1);
    LEO_MENU(ICON_INF, LEO_LOCAL("Monitor de tarefas", "Task monitor"), "/usr/bin/leo-tasks.py", 0);
    LEO_MENU(ICON_INF, "Htop", "sxmo_terminal.sh htop", 0);
    LEO_MENU(ICON_DIR, LEO_LOCAL("Uso do armazenamento", "Storage usage"), "sxmo_terminal.sh sh -c 'df -h; read -r _'", 0);
    LEO_MENU(ICON_INF, neoui_tr("Version"), "sxmo_terminal.sh sxmo_version.sh --block", 0);
    if (!duress) {
      LEO_MENU(ICON_SHD, neoui_tr("Blackbox"), "@plugin:blackbox", 0);
      LEO_MENU(ICON_INF, LEO_LOCAL("Ferramentas avançadas", "Advanced tools"), "@menu:leo_config_all", 1);
      LEO_MENU(ICON_TRM, neoui_tr("Terminal"), "st", 0);
    }
  } else if (strcmp(menu_name, "leo_all") == 0) {
    reset_session_defaults(1, neoui_tr("Sys"));
    LEO_MENU(ICON_PWR, neoui_tr("Power"), "@menu:power", 1);
    LEO_MENU(ICON_BEL, neoui_tr("Notifications"), "@menu:notifications", 1);
    append_active_call_entries();
    char tdesc[64] = "";
    int tstate = timer_menu_state(tdesc, sizeof(tdesc));
    if (tstate == 2) {
      if (tdesc[0])
        snprintf(label, sizeof(label), "%s %s (%s)", ICON_CLK, neoui_tr("Stop Timer"), tdesc);
      else
        snprintf(label, sizeof(label), "%s %s", ICON_CLK, neoui_tr("Stop Timer"));
      add_menu_item_key(label, "Stop Timer", "/usr/bin/sxmo_timer.sh stop", 0);
    } else if (tstate == 1) {
      if (tdesc[0])
        snprintf(label, sizeof(label), "%s %s (%s)", ICON_CLK, neoui_tr("Cancel Timer"), tdesc);
      else
        snprintf(label, sizeof(label), "%s %s", ICON_CLK, neoui_tr("Cancel Timer"));
      add_menu_item_key(label, "Cancel Timer", "/usr/bin/sxmo_timer.sh stop", 0);
    }
    if (access("/tmp/xalarm_ringing.pid", F_OK) == 0) {
      snprintf(label, sizeof(label), "%s %s", ICON_BEL, neoui_tr("Stop Alarm"));
      add_menu_item_key(label, "Stop Alarm", "xalarm dismiss", 0);
      snprintf(label, sizeof(label), "%s %s", ICON_CLK, neoui_tr("Snooze Alarm"));
      add_menu_item_key(label, "Snooze Alarm", "xalarm snooze", 0);
    }
    if (access("/tmp/xcalendar_alarm.pid", F_OK) == 0) {
      snprintf(label, sizeof(label), "%s %s", ICON_CAL, neoui_tr("Dismiss Reminder"));
      add_menu_item_key(label, "Dismiss Reminder", "xcalendar dismiss", 0);
    }
    int nnotifs = count_notifications();
    int dunst_vis = dunst_window_visible();
    if (nnotifs > 0) {
      snprintf(label, sizeof(label), "%s %s (%d)", ICON_BEL, neoui_tr("Notifications"), nnotifs);
      add_menu_item_key(label, "Notifications", "@menu:notifications", 1);
    } else if (dunst_vis) {
      snprintf(label, sizeof(label), "%s %s", ICON_BEL, neoui_tr("Clear Notification"));
      add_menu_item_key(label, "Clear Notification", "@toggle:notif_clear_all", 0);
    }
    if (!duress) {
      const char *sh = getenv("SHELL");
      if (!sh || !sh[0])
        sh = "/bin/sh";
      snprintf(label, sizeof(label), "%s %s", ICON_TRM, neoui_tr("Terminal"));
      snprintf(cmd, sizeof(cmd), "st -e %s", sh);
      add_menu_item_key(label, "Terminal", cmd, 0);
    }

    if (!duress) {
      snprintf(label, sizeof(label), "%s %s", ICON_GRD, neoui_tr("Scripts"));
      add_menu_item_key(label, "Scripts", "@menu:scripts", 1);
    }

    if (!duress) {
      snprintf(label, sizeof(label), "%s %s %s", ICON_DIR, neoui_tr("SD Card"), sdcard_is_mounted_fast() ? ICON_TON : ICON_TOF);
      add_menu_item_key(label, "SD Card", "@menu:sdcard", 1);
    }

    snprintf(label, sizeof(label), "%s %s", ICON_PHN, neoui_tr("Dialer"));
    add_menu_item_key(label, "Dialer", "@plugin:dialer", 0);

    snprintf(label, sizeof(label), "%s %s", ICON_PHL, neoui_tr("Call Log"));
    add_menu_item_key(label, "Call Log", "@plugin:calllog", 0);

    snprintf(label, sizeof(label), "%s %s", ICON_BEL, neoui_tr("Alarms"));
    add_menu_item_key(label, "Alarms", "@plugin:alarm", 0);

    snprintf(label, sizeof(label), "%s %s", ICON_CAL, neoui_tr("Calendar"));
    add_menu_item_key(label, "Calendar", "@plugin:calendar", 0);

    if (!duress) {
      snprintf(label, sizeof(label), "%s %s", ICON_PHN, neoui_tr("SIP VoIP"));
      add_menu_item_key(label, "SIP VoIP", "@plugin:sip", 0);
    }

    snprintf(label, sizeof(label), "%s %s", ICON_EML, neoui_tr("Email"));
    add_menu_item_key(label, "Email", "@plugin:email", 0);

    if (!duress) {
      snprintf(label, sizeof(label), "%s %s", ICON_MSG, neoui_tr("IRC Chat"));
      add_menu_item_key(label, "IRC Chat", "@plugin:irc", 0);

      snprintf(label, sizeof(label), "%s %s", ICON_MSG, neoui_tr("Tox Messenger"));
      add_menu_item_key(label, "Tox Messenger", "@plugin:tox", 0);

      snprintf(label, sizeof(label), "%s %s", ICON_BEL, neoui_tr("Quagr Pager"));
      add_menu_item_key(label, "Quagr Pager", "@plugin:quagr", 0);
    }

    snprintf(label, sizeof(label), "%s %s", ICON_GLB, neoui_tr("Webarchy Browser"));
    add_menu_item_key(label, "Webarchy Browser", "@plugin:webarchy", 0);

    snprintf(label, sizeof(label), "%s %s", ICON_GLB, neoui_tr("Kopher (SmallWeb)"));
    add_menu_item_key(label, "Kopher (SmallWeb)", "@plugin:smallweb", 0);

    snprintf(label, sizeof(label), "%s %s", ICON_MAP, neoui_tr("GPS & Maps"));
    add_menu_item_key(label, "GPS & Maps", "@plugin:gps", 0);

    if (bt_is_unblocked_fast()) {
      snprintf(label, sizeof(label), "%s %s", ICON_BTH, neoui_tr("Bluetooth"));
      add_menu_item_key(label, "Bluetooth", "@plugin:networks:bluetooth", 0);
    }

    snprintf(label, sizeof(label), "%s %s", ICON_CAM, neoui_tr("Camera"));
    add_menu_item_key(label, "Camera", "@plugin:camera", 0);

    snprintf(label, sizeof(label), "%s %s", ICON_SCN, neoui_tr("QR Scanner"));
    add_menu_item_key(label, "QR Scanner", "@plugin:qr", 0);

    if (!duress) {
      snprintf(label, sizeof(label), "%s %s", ICON_2FA, neoui_tr("BAuth 2FA"));
      add_menu_item_key(label, "BAuth 2FA", "@plugin:bauth", 0);
    }

    snprintf(label, sizeof(label), "%s %s", ICON_CLC, neoui_tr("Calculator"));
    add_menu_item_key(label, "Calculator", "@plugin:rpn", 0);

    if (!duress) {
      snprintf(label, sizeof(label), "%s %s", ICON_TRM, neoui_tr("Yabasic IDE"));
      add_menu_item_key(label, "Yabasic IDE", "@plugin:yab", 0);
    }

    snprintf(label, sizeof(label), "%s %s", ICON_MUS, neoui_tr("Music"));
    add_menu_item_key(label, "Music", "@plugin:music", 0);

    snprintf(label, sizeof(label), "%s %s", ICON_THM, neoui_tr("Themes"));
    add_menu_item_key(label, "Themes", "@plugin:themes", 0);

    snprintf(label, sizeof(label), "%s %s", ICON_THM, neoui_tr("Wallpapers"));
    add_menu_item_key(label, "Wallpapers", "@plugin:wallpapers", 0);

    snprintf(label, sizeof(label), "%s %s", ICON_BEL, neoui_tr("Ringtones"));
    add_menu_item_key(label, "Ringtones", "@plugin:ringtones", 0);

    char bl_buf[32] = "";
    if (read_first_line("/sys/class/leds/white:torch/brightness", bl_buf, sizeof(bl_buf)) ||
        read_first_line("/sys/class/leds/white:flash/brightness", bl_buf, sizeof(bl_buf))) {
      int bl = atoi(bl_buf);
      snprintf(label, sizeof(label), "%s %s %s", ICON_FLL, neoui_tr("Flashlight"), bl > 0 ? ICON_TON : ICON_TOF);
      add_menu_item_key(label, "Flashlight", "@toggle:flashlight", 1);
    }

    snprintf(label, sizeof(label), "%s %s", ICON_NET, neoui_tr("Networks"));
    add_menu_item_key(label, "Networks", "@plugin:networks", 0);

    if (!duress) {
      snprintf(label, sizeof(label), "%s %s", ICON_SHD, neoui_tr("Privacy Center"));
      add_menu_item_key(label, "Privacy Center", "@plugin:privacy", 0);
    }

    snprintf(label, sizeof(label), "%s %s", ICON_MUS, neoui_tr("Audio"));
    add_menu_item_key(label, "Audio", "@menu:audio", 1);

    snprintf(label, sizeof(label), "%s %s", ICON_PHN, neoui_tr("Modem"));
    add_menu_item_key(label, "Modem", "@plugin:modem", 0);

    snprintf(label, sizeof(label), "%s %s", ICON_WIN, neoui_tr("Windows"));
    add_menu_item_key(label, "Windows", "@menu:wm", 1);

    snprintf(label, sizeof(label), "%s %s", ICON_PWR, neoui_tr("Power"));
    add_menu_item_key(label, "Power", "@menu:power", 1);

    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item_key(label, "Close Menu", "@close", 0);
    apply_adaptive_menu_sort(pending_keep_key, &keep_idx);
  } else if (strcmp(menu_name, "applications") == 0) {
    reset_session_defaults(1, neoui_tr("Apps"));
    append_active_call_entries();
    const char *home = getenv("HOME");
    char bpath[256];
    snprintf(bpath, sizeof(bpath), "%s/.local/bin/bantam", (home && home[0]) ? home : "/home/user");
    if (!duress && (access("/usr/bin/bantam", X_OK) == 0 || access("/usr/local/bin/bantam", X_OK) == 0 || access(bpath, X_OK) == 0)) {
      snprintf(label, sizeof(label), "%s %s", ICON_TRM, neoui_tr("Bantam"));
      add_menu_item_key(label, "Bantam", "cd \"$HOME\" && sxmo_terminal.sh bantam", 0);
    }
    if (access("/usr/bin/remedy", X_OK) == 0) {
      snprintf(label, sizeof(label), "%s %s", ICON_GAM, (!strncmp(neoui_i18n_locale(),"pt",2) ? "Jogos J2ME" : neoui_tr("ReMEdy (J2ME)")));
      add_menu_item_key(label, "ReMEdy (J2ME)", "remedy", 0);
    }
    if (!duress) {
      snprintf(label, sizeof(label), "%s %s", ICON_PHN, neoui_tr("SIP VoIP"));
      add_menu_item_key(label, "SIP VoIP", "@plugin:sip", 0);
    }
    snprintf(label, sizeof(label), "%s %s", ICON_EML, neoui_tr("Email"));
    add_menu_item_key(label, "Email", "@plugin:email", 0);
    if (!duress) {
      snprintf(label, sizeof(label), "%s %s", ICON_MSG, neoui_tr("IRC Chat"));
      add_menu_item_key(label, "IRC Chat", "@plugin:irc", 0);
      snprintf(label, sizeof(label), "%s %s", ICON_MSG, neoui_tr("Tox Messenger"));
      add_menu_item_key(label, "Tox Messenger", "@plugin:tox", 0);
      snprintf(label, sizeof(label), "%s %s", ICON_BEL, neoui_tr("Quagr Pager"));
      add_menu_item_key(label, "Quagr Pager", "@plugin:quagr", 0);
      snprintf(label, sizeof(label), "%s %s", ICON_SHD, neoui_tr("Privacy Center"));
      add_menu_item_key(label, "Privacy Center", "@plugin:privacy", 0);
    }
    snprintf(label, sizeof(label), "%s %s", ICON_GLB, neoui_tr("Webarchy Browser"));
    add_menu_item_key(label, "Webarchy Browser", "@plugin:webarchy", 0);

    snprintf(label, sizeof(label), "%s %s", ICON_GLB, neoui_tr("Kopher (SmallWeb)"));
    add_menu_item_key(label, "Kopher (SmallWeb)", "@plugin:smallweb", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_MAP, neoui_tr("GPS & Maps"));
    add_menu_item_key(label, "GPS & Maps", "@plugin:gps", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_BEL, neoui_tr("Alarms"));
    add_menu_item_key(label, "Alarms", "@plugin:alarm", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_CAL, neoui_tr("Calendar"));
    add_menu_item_key(label, "Calendar", "@plugin:calendar", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_SCN, neoui_tr("QR Scanner"));
    add_menu_item_key(label, "QR Scanner", "@plugin:qr", 0);
    if (!duress) {
      snprintf(label, sizeof(label), "%s %s", ICON_2FA, neoui_tr("BAuth 2FA"));
      add_menu_item_key(label, "BAuth 2FA", "@plugin:bauth", 0);
    }

    snprintf(label, sizeof(label), "%s %s", ICON_CLC, neoui_tr("Calculator"));
    add_menu_item_key(label, "Calculator", "@plugin:rpn", 0);

    if (!duress) {
      snprintf(label, sizeof(label), "%s %s", ICON_TRM, neoui_tr("Yabasic IDE"));
      add_menu_item_key(label, "Yabasic IDE", "@plugin:yab", 0);
    }
    load_cache_or_hook("sxmo_apps.cache", "sxmo_hook_apps.sh");
    if (!has_item_clean_title("Themes")) {
      snprintf(label, sizeof(label), "%s %s", ICON_THM, neoui_tr("Themes"));
      add_menu_item_key(label, "Themes", "@plugin:themes", 0);
    }
    if (!has_item_clean_title("Wallpapers")) {
      snprintf(label, sizeof(label), "%s %s", ICON_THM, neoui_tr("Wallpapers"));
      add_menu_item_key(label, "Wallpapers", "@plugin:wallpapers", 0);
    }
    if (!has_item_clean_title("Ringtones")) {
      snprintf(label, sizeof(label), "%s %s", ICON_BEL, neoui_tr("Ringtones"));
      add_menu_item_key(label, "Ringtones", "@plugin:ringtones", 0);
    }
    if (!has_item_clean_title("Music")) {
      snprintf(label, sizeof(label), "%s %s", ICON_MUS, neoui_tr("Music"));
      add_menu_item_key(label, "Music", "@plugin:music", 0);
    }
    snprintf(label, sizeof(label), "%s %s", ICON_MNU, neoui_tr("System Menu"));
    add_menu_item_key(label, "System Menu", "@menu:sys", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item_key(label, "Close Menu", "@close", 0);
    apply_adaptive_menu_sort(pending_keep_key, &keep_idx);
  } else if (strcmp(menu_name, "games") == 0) {
    reset_session_defaults(1, neoui_tr("Games"));
    append_active_call_entries();
    if (access("/usr/bin/snake", X_OK) == 0) {
      snprintf(label, sizeof(label), "%s %s", ICON_GAM, neoui_tr("Snake"));
      add_menu_item(label, "snake", 0);
    }
    if (access("/usr/bin/tetris", X_OK) == 0) {
      snprintf(label, sizeof(label), "%s %s", ICON_GAM, neoui_tr("Tetris"));
      add_menu_item(label, "tetris", 0);
    }
    if (access("/usr/bin/scoundrel", X_OK) == 0) {
      snprintf(label, sizeof(label), "%s %s", ICON_GAM, neoui_tr("Scoundrel"));
      add_menu_item(label, "scoundrel", 0);
    }
    if (access("/usr/bin/gambatte", X_OK) == 0) {
      snprintf(label, sizeof(label), "%s %s", ICON_GAM, neoui_tr("Game Boy (Gambatte)"));
      add_menu_item(label, "gambatte", 0);
    }
    if (access("/usr/bin/remedy", X_OK) == 0) {
      snprintf(label, sizeof(label), "%s %s", ICON_GAM, (!strncmp(neoui_i18n_locale(),"pt",2) ? "Jogos J2ME" : neoui_tr("ReMEdy (J2ME)")));
      add_menu_item(label, "remedy", 0);
    }
    const char *rdir = getenv("XDG_RUNTIME_DIR");
    char gcache[256];
    snprintf(gcache, sizeof(gcache), "%s/sxmo_games.cache", (rdir && rdir[0]) ? rdir : "/run/user/10000");
    if (access(gcache, R_OK) == 0 || access("/tmp/sxmo_games.cache", R_OK) == 0)
      load_cache_or_hook("sxmo_games.cache", "sxmo_hook_games.sh");
    else
      spawn_detached_sh("sxmo_hook_games.sh >/dev/null 2>&1");
    snprintf(label, sizeof(label), "%s %s", ICON_MNU, neoui_tr("System Menu"));
    add_menu_item(label, "@menu:sys", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item(label, "@close", 0);
  } else if (strcmp(menu_name, "scripts") == 0) {
    reset_session_defaults(1, neoui_tr("Scripts"));
    append_active_call_entries();
    load_cache_or_hook("sxmo_scripts.cache", "sxmo_hook_scripts.sh");
    snprintf(label, sizeof(label), "%s %s", ICON_MNU, neoui_tr("System Menu"));
    add_menu_item(label, "@menu:sys", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item(label, "@close", 0);
  } else if (strcmp(menu_name, "modem") == 0) {
    reset_session_defaults(1, neoui_tr("Modem"));
    append_active_call_entries();
    snprintf(label, sizeof(label), "%s %s", ICON_PHN, neoui_tr("SIM & Dual-SIM Manager"));
    add_menu_item(label, "@plugin:modem", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_PLK, neoui_tr("Unlock SIM (PIN / PUK)"));
    add_menu_item(label, "@plugin:modem:unlock", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_INF, neoui_tr("Modem & Radio Status"));
    add_menu_item(label, "@plugin:modem:info", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_PHN, neoui_tr("Send USSD Code"));
    add_menu_item(label, "@plugin:modem:ussd", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_TRM, neoui_tr("AT Command Console"));
    add_menu_item(label, "@plugin:modem:at", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_PHL, neoui_tr("Modem Event Log"));
    add_menu_item(label, "@plugin:modem:log", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_MNU, neoui_tr("System Menu"));
    add_menu_item(label, "@menu:sys", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item(label, "@close", 0);
  } else if (strcmp(menu_name, "audio") == 0) {
    reset_session_defaults(1, neoui_tr("Audio"));
    append_active_call_entries();
    const char *home = getenv("HOME");
    if (!home || !home[0])
      home = "/home/user";
    const char *rdir = getenv("XDG_RUNTIME_DIR");
    if (!rdir || !rdir[0])
      rdir = "/run/user/10000";
    char pbuf[256];

    snprintf(label, sizeof(label), "%s %s", ICON_MUS, neoui_tr("Music Player"));
    add_menu_item(label, "@plugin:music", 0);

    snprintf(label, sizeof(label), "%s %s", ICON_MUS, neoui_tr("Volume & Controls (XDrawer)"));
    add_menu_item(label, "@plugin:xdrawer", 0);

    snprintf(label, sizeof(label), "%s %s", ICON_BEL, neoui_tr("Ringtones & Ringer"));
    add_menu_item(label, "@plugin:ringtones", 0);

    snprintf(pbuf, sizeof(pbuf), "%s/.config/sxmo/.noring", home);
    snprintf(label, sizeof(label), "%s %s %s", ICON_BEL, neoui_tr("Ring"), (access(pbuf, F_OK) == 0) ? ICON_TOF : ICON_TON);
    add_menu_item(label, "@toggle:ring", 1);

    snprintf(pbuf, sizeof(pbuf), "%s/.config/sxmo/.novibrate", home);
    snprintf(label, sizeof(label), "%s %s %s", ICON_BEL, neoui_tr("Vibrate"), (access(pbuf, F_OK) == 0) ? ICON_TOF : ICON_TON);
    add_menu_item(label, "@toggle:vibrate", 1);

    snprintf(pbuf, sizeof(pbuf), "%s/sxmo.busy", rdir);
    snprintf(label, sizeof(label), "%s %s %s", ICON_ZZZ, neoui_tr("Do Not Disturb"), (access(pbuf, F_OK) == 0) ? ICON_TON : ICON_TOF);
    add_menu_item(label, "@toggle:dnd", 1);

    char out_dev[64] = "Speaker";
    if (!read_first_line("/tmp/sxmo_audio_out_device", out_dev, sizeof(out_dev))) {
      snprintf(pbuf, sizeof(pbuf), "%s/.config/sxmo/audio_out_device", home);
      read_first_line(pbuf, out_dev, sizeof(out_dev));
    }
    int is_ear = (strstr(out_dev, "Earpiece") != NULL || strstr(out_dev, "earpiece") != NULL);
    int is_hp = (strstr(out_dev, "Headphone") != NULL || strstr(out_dev, "headphone") != NULL ||
                 strstr(out_dev, "Headset") != NULL || strstr(out_dev, "headset") != NULL);
    int is_bt = (strstr(out_dev, "Bluetooth") != NULL || strstr(out_dev, "bluetooth") != NULL ||
                 strstr(out_dev, "bluez") != NULL);
    int is_spk = (!is_ear && !is_hp && !is_bt);

    snprintf(label, sizeof(label), "%s %s %s", ICON_BTH, neoui_tr("Route to Bluetooth"), is_bt ? ICON_TON : ICON_TOF);
    add_menu_item(label, "printf 'Bluetooth\\n' > /tmp/sxmo_audio_out_device; sxmo_audio.sh device set Bluetooth >/dev/null 2>&1", 1);

    snprintf(label, sizeof(label), "%s %s %s", ICON_MUS, neoui_tr("Route to Speaker"), is_spk ? ICON_TON : ICON_TOF);
    add_menu_item(label, "printf 'Speaker\\n' > /tmp/sxmo_audio_out_device; sxmo_audio.sh device set Speaker >/dev/null 2>&1", 1);

    snprintf(label, sizeof(label), "%s %s %s", ICON_PHN, neoui_tr("Route to Earpiece"), is_ear ? ICON_TON : ICON_TOF);
    add_menu_item(label, "printf 'Earpiece\\n' > /tmp/sxmo_audio_out_device; sxmo_audio.sh device set Earpiece >/dev/null 2>&1", 1);

    snprintf(label, sizeof(label), "%s %s %s", ICON_MUS, neoui_tr("Route to Headphones"), is_hp ? ICON_TON : ICON_TOF);
    add_menu_item(label, "printf 'Headphones\\n' > /tmp/sxmo_audio_out_device; sxmo_audio.sh device set Headphones >/dev/null 2>&1", 1);

    snprintf(label, sizeof(label), "%s %s", ICON_MNU, neoui_tr("System Menu"));
    add_menu_item(label, "@menu:sys", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item(label, "@close", 0);
  } else if (strcmp(menu_name, "notifications") == 0) {
    reset_session_defaults(1, neoui_tr("Notifs"));
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Clear All Notifications"));
    add_menu_item(label, "@toggle:notif_clear_all", 0);
    populate_notifications_menu();
    snprintf(label, sizeof(label), "%s %s", ICON_BEL, neoui_tr("Notification Sound"));
    add_menu_item(label, "@plugin:ringtones:notif", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_MNU, neoui_tr("System Menu"));
    add_menu_item(label, "@menu:sys", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item(label, "@close", 0);
  } else if (strcmp(menu_name, "wm") == 0) {
    reset_session_defaults(1, neoui_tr("WM Menu"));
    for (int ws = 1; ws <= 4; ws++) {
      snprintf(label, sizeof(label), "%d %s %d", ws, neoui_tr("Move to WS"), ws);
      snprintf(cmd, sizeof(cmd), "@wm:move:%d", ws);
      add_menu_item(label, cmd, 0);
    }
    snprintf(label, sizeof(label), "%s %s", ICON_RLD, neoui_tr("Shift stack"));
    add_menu_item(label, "@wm:focusnext", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_A2X, neoui_tr("Swap stack"));
    add_menu_item(label, "@wm:pushstack", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_GRD, neoui_tr("Toggle Layout"));
    add_menu_item(label, "@wm:togglelayout", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Kill window"));
    add_menu_item(label, "@wm:kill", 0);
    for (int ws = 1; ws <= 4; ws++) {
      snprintf(label, sizeof(label), "%s %s %d", ICON_WIN, neoui_tr("Go to WS"), ws);
      snprintf(cmd, sizeof(cmd), "@wm:view:%d", ws);
      add_menu_item(label, cmd, 0);
    }
    snprintf(label, sizeof(label), "%s %s", ICON_MNU, neoui_tr("System Menu"));
    add_menu_item(label, "@menu:sys", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item(label, "@close", 0);
  } else if (strcmp(menu_name, "timezone") == 0) {
    reset_session_defaults(1, neoui_tr("Timezone"));
    snprintf(label, sizeof(label), "%s %s", ICON_CFG, neoui_tr("Back to Config"));
    add_menu_item(label, "@menu:config", 1);
    populate_timezone_menu();
  } else if (strcmp(menu_name, "sdcard") == 0) {
    if (duress) {
      hide_menu();
      menu_mode = MODE_NONE;
      return;
    }
    reset_session_defaults(1, neoui_tr("SD Card"));
    append_active_call_entries();
    int mounted = sdcard_is_mounted_fast();
    snprintf(label, sizeof(label), "%s %s: %s %s", ICON_DIR, neoui_tr("Status"),
             mounted ? neoui_tr("Mounted (/media/sdcard)") : neoui_tr("Unmounted"),
             mounted ? ICON_TON : ICON_TOF);
    add_menu_item(label, mounted ? "sxmo_sdcard.sh unmount >/dev/null 2>&1" : "sxmo_sdcard.sh mount >/dev/null 2>&1", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_DIR, neoui_tr("Open SD Card in Files"));
    add_menu_item(label, "@plugin:files:/media/sdcard", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_DIR, neoui_tr("Mount SD Card"));
    add_menu_item(label, "sxmo_sdcard.sh mount >/dev/null 2>&1", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_OUT, neoui_tr("Unmount / Eject SD Card"));
    add_menu_item(label, "sxmo_sdcard.sh unmount >/dev/null 2>&1", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_RLD, neoui_tr("Rescan SD Card Slot"));
    add_menu_item(label, "sxmo_sdcard.sh rescan >/dev/null 2>&1", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_MNU, neoui_tr("System Menu"));
    add_menu_item(label, "@menu:sys", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item(label, "@close", 0);
  } else if (strcmp(menu_name, "leo_config_all") == 0) {
    reset_session_defaults(1, neoui_tr("Config"));
    append_active_call_entries();
    const char *home = getenv("HOME");
    if (!home || !home[0])
      home = "/home/user";

    if (!duress) {
      snprintf(label, sizeof(label), "%s %s", ICON_PLK, neoui_tr("Passcode"));
      add_menu_item(label, "@plugin:passcode", 0);
      snprintf(label, sizeof(label), "%s %s", ICON_SHD, neoui_tr("Privacy Center"));
      add_menu_item(label, "@plugin:privacy", 0);
    }

    snprintf(label, sizeof(label), "%s %s", ICON_SHD, neoui_tr("Blackbox"));
    add_menu_item(label, "@plugin:blackbox", 0);

    snprintf(label, sizeof(label), "%s %s", ICON_GLB, neoui_tr("Language"));
    add_menu_item(label, "@plugin:locale", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_KBD, neoui_tr("Keyboard"));
    add_menu_item(label, "@plugin:kbd", 0);

    snprintf(label, sizeof(label), "%s %s", ICON_THM, neoui_tr("Themes"));
    add_menu_item(label, "@plugin:themes", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_THM, neoui_tr("Wallpapers"));
    add_menu_item(label, "@plugin:wallpapers", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_BEL, neoui_tr("Ringtones"));
    add_menu_item(label, "@plugin:ringtones", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_ARU, neoui_tr("Brightness"));
    add_menu_item(label, "@toggle:bright_up", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_ARD, neoui_tr("Brightness"));
    add_menu_item(label, "@toggle:bright_down", 1);

    snprintf(label, sizeof(label), "%s %s %s", ICON_PLN, neoui_tr("Airplane mode"),
             access("/run/bananarchy/airplane-mode", F_OK) == 0 ? ICON_TON : ICON_TOF);
    add_menu_item(label, "@toggle:airplane", 1);
    snprintf(label, sizeof(label), "%s %s %s", ICON_MDD, neoui_tr("Cell-off mode"),
             access("/run/bananarchy/cell-off", F_OK) == 0 ? ICON_TON : ICON_TOF);
    add_menu_item(label, "@toggle:cell_off", 1);

    snprintf(label, sizeof(label), "%s %s %s", ICON_BTH, neoui_tr("Bluetooth"), bt_is_unblocked_fast() ? ICON_TON : ICON_TOF);
    add_menu_item(label, "@toggle:bluetooth", 1);

    if (!duress) {
      snprintf(label, sizeof(label), "%s %s %s", ICON_DIR, neoui_tr("SD Card"), sdcard_is_mounted_fast() ? ICON_TON : ICON_TOF);
      add_menu_item(label, "@menu:sdcard", 1);
    }

    snprintf(label, sizeof(label), "%s %s", ICON_CLK, neoui_tr("Change Timezone"));
    add_menu_item(label, "@menu:timezone", 1);

    /* Config -> Sync net time: manual fallback when boot-time DNS is late. */
    snprintf(label, sizeof(label), "%s %s", ICON_CLK, neoui_tr("Sync net time"));
    add_menu_item(label, "/usr/bin/bananarchy-sync-net-time.sh", 0);

    snprintf(label, sizeof(label), "%s %s: %s", ICON_CLK, neoui_tr("NTP server"),
             strcmp(read_ntp_server(), "default") == 0 ? neoui_tr("default") : read_ntp_server());
    add_menu_item(label, "@menu:ntp_server", 1);

    /* Time source: NTP or GNSS only; Sync GPS time works in either mode. */
    snprintf(label, sizeof(label), "%s %s: %s", ICON_CLK, neoui_tr("Time source"),
             strcmp(read_time_source(), "gps") == 0 ? neoui_tr("GPS only") : neoui_tr("Network (NTP)"));
    add_menu_item(label, "@toggle:time_source", 1);
    snprintf(label, sizeof(label), neoui_tr("%s Sync GPS time"), ICON_CLK);
    add_menu_item(label, "/usr/bin/bananarchy-sync-gps-time.sh", 0);

    snprintf(label, sizeof(label), "%s %s: %s", ICON_CLK, neoui_tr("Screen blank"),
             idle_blank_label(read_idle_blank_secs()));
    add_menu_item(label, "@menu:idle_blank", 1);

    if (!duress) {
      int ext_log_on = (access("/tmp/bananarchy_ext_logging", F_OK) == 0 ||
                        access("/etc/bananarchy/ext_logging", F_OK) == 0);
      snprintf(label, sizeof(label), "%s %s %s", ICON_INF, neoui_tr("Extended Logging"),
               ext_log_on ? ICON_TON : ICON_TOF);
      add_menu_item(label, "@toggle:ext_logging", 1);
      snprintf(label, sizeof(label), "%s %s", ICON_TRM, neoui_tr("Hooks"));
      add_menu_item(label, "sxmo_hookmenu.sh", 0);
      if (ext_log_on) {
        snprintf(label, sizeof(label), "%s %s", ICON_INF, neoui_tr("Log"));
        add_menu_item(label, "sxmo_terminal.sh tail -n 100 -f /tmp/sxmo.log", 0);
      }
      snprintf(label, sizeof(label), "%s %s", ICON_INF, neoui_tr("Version"));
      add_menu_item(label, "sxmo_terminal.sh sxmo_version.sh --block", 0);
    }

    snprintf(label, sizeof(label), "%s %s", ICON_MNU, neoui_tr("System Menu"));
    add_menu_item(label, "@menu:sys", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item(label, "@close", 0);
  } else if (strcmp(menu_name, "ntp_server") == 0) {
    reset_session_defaults(1, neoui_tr("NTP server"));
    const char *cur = read_ntp_server();
    static const struct { const char *host; const char *name; } srv_opts[] = {
      { "default", N_("Default (NTP Pool)") },
      { "time.cloudflare.com", N_("Cloudflare (time.cloudflare.com)") },
      { "time.google.com", N_("Google (time.google.com)") },
      { "time.nist.gov", N_("NIST (time.nist.gov)") }
    };
    for (size_t i = 0; i < sizeof(srv_opts) / sizeof(srv_opts[0]); i++) {
      snprintf(label, sizeof(label), "%s %s",
               strcmp(cur, srv_opts[i].host) == 0 ? ICON_TON : ICON_TOF,
               neoui_tr(srv_opts[i].name));
      snprintf(cmd, sizeof(cmd), "/usr/bin/bananarchy-time-sync.sh set-server %s",
               srv_opts[i].host);
      add_menu_item(label, cmd, 1);
    }
    snprintf(label, sizeof(label), "%s %s", ICON_CLK, neoui_tr("Custom server..."));
    add_menu_item(label, "/usr/bin/bananarchy-ntp-server-prompt.sh", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_CFG, neoui_tr("Back to Config"));
    add_menu_item(label, "@menu:config", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item(label, "@close", 0);
  } else if (strcmp(menu_name, "idle_blank") == 0) {
    reset_session_defaults(1, neoui_tr("Screen blank"));
    int cur = read_idle_blank_secs();
    static const struct { int secs; const char *name; } opts[] = {
      { 0, N_("Off") }, { 15, N_("15 s") }, { 30, N_("30 seconds") }, { 60, N_("1 minute") },
      { 300, N_("5 minutes") }, { 600, N_("10 minutes") }, { 1800, N_("30 minutes") }
    };
    for (size_t i = 0; i < sizeof(opts) / sizeof(opts[0]); i++) {
      snprintf(label, sizeof(label), "%s %s",
               opts[i].secs == cur ? ICON_TON : ICON_TOF, neoui_tr(opts[i].name));
      snprintf(cmd, sizeof(cmd), "bananarchy-idle-timeout.sh set %d", opts[i].secs);
      add_menu_item(label, cmd, 1);
    }
    snprintf(label, sizeof(label), "%s %s", ICON_CFG, neoui_tr("Back to Config"));
    add_menu_item(label, "@menu:config", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item(label, "@close", 0);
  } else if (strcmp(menu_name, "power") == 0) {
    reset_session_defaults(1, neoui_tr("Power"));
    append_active_call_entries();
    snprintf(label, sizeof(label), "%s %s", ICON_LCK, neoui_tr("Lock"));
    add_menu_item(label, "@plugin:locker:screenoff", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_LCK, neoui_tr("Lock (Screen off)"));
    add_menu_item(label, "@plugin:locker:screenoff", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_RLD, neoui_tr("Reboot"));
    add_menu_item(label, "@menu:confirm_reboot", 1);
    snprintf(label, sizeof(label), neoui_tr("%s Reboot to loader"), ICON_RLD);
    add_menu_item(label, "@menu:confirm_bootloader", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_PWR, neoui_tr("Poweroff"));
    add_menu_item(label, "@menu:confirm_poweroff", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_MNU, neoui_tr("System Menu"));
    add_menu_item(label, "@menu:sys", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item(label, "@close", 0);
  } else if (strcmp(menu_name, "confirm_reboot") == 0) {
    reset_session_defaults(1, neoui_tr("Confirm Reboot"));
    add_menu_item(neoui_tr("Yes"), "sxmo_power.sh reboot", 0);
    add_menu_item(neoui_tr("No"), "@menu:power", 1);
  } else if (strcmp(menu_name, "confirm_bootloader") == 0) {
    reset_session_defaults(1, neoui_tr("Confirm Bootloader"));
    add_menu_item(neoui_tr("Yes"), "sxmo_power.sh bootloader", 0);
    add_menu_item(neoui_tr("No"), "@menu:power", 1);
  } else if (strcmp(menu_name, "confirm_poweroff") == 0) {
    reset_session_defaults(1, neoui_tr("Confirm Poweroff"));
    add_menu_item(neoui_tr("Yes"), "sxmo_power.sh poweroff", 0);
    add_menu_item(neoui_tr("No"), "@menu:power", 1);
  } else if (strcmp(menu_name, "st") == 0) {
    if (duress) {
      hide_menu();
      menu_mode = MODE_NONE;
      return;
    }
    reset_session_defaults(1, neoui_tr("St"));
    append_active_call_entries();
    snprintf(label, sizeof(label), "%s %s", ICON_TRM, neoui_tr("New Terminal"));
    add_menu_item(label, "sxmo_terminal.sh", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Terminal"));
    add_menu_item(label, "@wm:kill", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_WIN, neoui_tr("Windows"));
    add_menu_item(label, "@menu:wm", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_ITM, neoui_tr("Type complete"));
    add_menu_item(label, "@key:ctrl_shift:u", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_ITM, neoui_tr("Toggle Selmode"));
    add_menu_item(label, "@key:ctrl_shift:s", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_CPY, neoui_tr("Copy complete"));
    add_menu_item(label, "@key:ctrl_shift:i", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_CPY, neoui_tr("Copy selection"));
    add_menu_item(label, "@key:ctrl_shift:c", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_PST, neoui_tr("Paste"));
    add_menu_item(label, "@key:ctrl_shift:v", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_ZMI, neoui_tr("Zoom in"));
    add_menu_item(label, "@key:ctrl_shift:Prior", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_ZMO, neoui_tr("Zoom out"));
    add_menu_item(label, "@key:ctrl_shift:Next", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_ARU, neoui_tr("Scroll up"));
    add_menu_item(label, "@key:ctrl_shift:b", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_ARD, neoui_tr("Scroll down"));
    add_menu_item(label, "@key:ctrl_shift:f", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_A2X, neoui_tr("Invert"));
    add_menu_item(label, "@key:ctrl_shift:x", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_KBD, neoui_tr("Hotkeys"));
    add_menu_item(label, "@menu:sthotkeys", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_MNU, neoui_tr("System Menu"));
    add_menu_item(label, "@menu:sys", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item(label, "@close", 0);
  } else if (strcmp(menu_name, "nano") == 0) {
    if (duress) {
      hide_menu();
      menu_mode = MODE_NONE;
      return;
    }
    reset_session_defaults(1, neoui_tr("Nano"));
    append_active_call_entries();
    snprintf(label, sizeof(label), "%s %s", ICON_ARU, neoui_tr("Scroll up"));
    add_menu_item(label, "@key:none:Prior", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_ARD, neoui_tr("Scroll down"));
    add_menu_item(label, "@key:none:Next", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_SAV, neoui_tr("Save"));
    add_menu_item(label, "@key:ctrl:o", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Quit"));
    add_menu_item(label, "@key:ctrl:x", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_PST, neoui_tr("Paste"));
    add_menu_item(label, "@key:ctrl:u", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_ITM, neoui_tr("Type complete"));
    add_menu_item(label, "@key:ctrl_shift:u", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_CPY, neoui_tr("Copy complete"));
    add_menu_item(label, "@key:ctrl_shift:i", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_ZMI, neoui_tr("Zoom in"));
    add_menu_item(label, "@key:none:Prior", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_ZMO, neoui_tr("Zoom out"));
    add_menu_item(label, "@key:none:Next", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_MNU, neoui_tr("Terminal menu"));
    add_menu_item(label, "@menu:st", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_WIN, neoui_tr("Windows"));
    add_menu_item(label, "@menu:wm", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_MNU, neoui_tr("System Menu"));
    add_menu_item(label, "@menu:sys", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item(label, "@close", 0);
  } else if (strcmp(menu_name, "sthotkeys") == 0) {
    if (duress) {
      hide_menu();
      menu_mode = MODE_NONE;
      return;
    }
    reset_session_defaults(1, neoui_tr("St"));
    append_active_call_entries();
    add_menu_item(neoui_tr("Send Ctrl-C"), "@key:ctrl:c", 0);
    add_menu_item(neoui_tr("Send Ctrl-Z"), "@key:ctrl:z", 0);
    add_menu_item(neoui_tr("Send Ctrl-L"), "@key:ctrl:l", 0);
    add_menu_item(neoui_tr("Send Ctrl-D"), "@key:ctrl:d", 0);
    add_menu_item(neoui_tr("Send Ctrl-A"), "@key:ctrl:a", 0);
    add_menu_item(neoui_tr("Send Ctrl-B"), "@key:ctrl:b", 0);
    add_menu_item(neoui_tr("Send ESC:w"), "sxmo_type.sh -s 100 -k Escape -s 150 -M Shift -k semicolon -m Shift -k w -k Return", 0);
    add_menu_item(neoui_tr("Send ESC:wq"), "sxmo_type.sh -s 100 -k Escape -s 150 -M Shift -k semicolon -m Shift -k w -k q -k Return", 0);
    add_menu_item(neoui_tr("Send ESC:wq!"), "sxmo_type.sh -s 100 -k Escape -s 150 -M Shift -k semicolon -m Shift -k q -k exclam -k Return", 0);
    snprintf(label, sizeof(label), "%s %s", ICON_MNU, neoui_tr("System Menu"));
    add_menu_item(label, "@menu:sys", 1);
    snprintf(label, sizeof(label), "%s %s", ICON_CLS, neoui_tr("Close Menu"));
    add_menu_item(label, "@close", 0);
  } else {
    hide_menu();
    menu_mode = MODE_NONE;
    snprintf(cmd, sizeof(cmd), "sxmo_appmenu.sh --fallback '%s'", menu_name);
    spawn_detached_sh(cmd);
    return;
  }

  pending_keep_key[0] = '\0';
  initialindex = keep_idx;
  show_menu();
}

static int
any_other_plugin_active(void)
{
  if (access("/tmp/bananarchy_screen_locked", F_OK) == 0)
    return 1;
  static const char *pid_files[] = {
    "xlocker.pid",
    "xdrawer.pid",
    "xdialer.pid",
    "xcalllog.pid",
    "xcallscreen.pid",
    "xcontacts.pid",
    "xsms.pid",
    "xfiles.pid",
    "xcamera.pid",
    "xthemes.pid",
    "xmodem.pid",
    "xnetworks.pid",
    "xringtones.pid",
    "xwallpapers.pid",
    "xmusic.pid",
    "xsip.pid",
    "xemail.pid",
    "xirc.pid",
    "xtox.pid",
    "xsmallweb.pid",
    "xwebarchy.pid",
    "xgps.pid",
    "xpasscode.pid",
    "xengmenu.pid",
    "xprivacy.pid",
    "xquagr.pid",
    "xalarm.pid",
    "xcalendar.pid",
    "xqr.pid",
    "xbauth.pid",
    "xrpn.pid",
    "xyab.pid",
    "xlocale.pid",
    "xkbd.pid",
    "xblackbox.pid",
  };
  const char *rdir = getenv("XDG_RUNTIME_DIR");
  const char *base = (rdir && rdir[0]) ? rdir : "/run/user/10000";
  for (size_t i = 0; i < LENGTH(pid_files); i++) {
    char ppath[256];
    snprintf(ppath, sizeof(ppath), "%s/%s", base, pid_files[i]);
    if (access(ppath, F_OK) != 0)
      snprintf(ppath, sizeof(ppath), "/tmp/%s", pid_files[i]);
    if (access(ppath, F_OK) == 0) {
      FILE *pf = fopen(ppath, "r");
      if (pf) {
        int pid = -1;
        if (fscanf(pf, "%d", &pid) == 1 && pid > 0 && kill(pid, 0) == 0) {
          fclose(pf);
          return 1;
        }
        fclose(pf);
      }
    }
  }
  return 0;
}

static void
close_other_active_plugins(void)
{
  static const struct {
    const char *pid_file;
    const char *fifo_path;
  } plugins[] = {
    { "xdrawer.pid", "/tmp/dwm_plugin_xdrawer.fifo" },
    { "xdialer.pid", "/tmp/dwm_plugin_dialer.fifo" },
    { "xcalllog.pid", "/tmp/dwm_plugin_calllog.fifo" },
    { "xcallscreen.pid", "/tmp/dwm_plugin_callscreen.fifo" },
    { "xcontacts.pid", "/tmp/dwm_plugin_contacts.fifo" },
    { "xsms.pid", "/tmp/dwm_plugin_sms.fifo" },
    { "xfiles.pid", "/tmp/dwm_plugin_files.fifo" },
    { "xcamera.pid", "/tmp/dwm_plugin_camera.fifo" },
    { "xthemes.pid", "/tmp/dwm_plugin_themes.fifo" },
    { "xmodem.pid", "/tmp/dwm_plugin_modem.fifo" },
    { "xnetworks.pid", "/tmp/dwm_plugin_networks.fifo" },
    { "xringtones.pid", "/tmp/dwm_plugin_ringtones.fifo" },
    { "xwallpapers.pid", "/tmp/dwm_plugin_wallpapers.fifo" },
    { "xmusic.pid", "/tmp/dwm_plugin_music.fifo" },
    { "xsip.pid", "/tmp/dwm_plugin_sip.fifo" },
    { "xemail.pid", "/tmp/dwm_plugin_email.fifo" },
    { "xirc.pid", "/tmp/dwm_plugin_irc.fifo" },
    { "xtox.pid", "/tmp/dwm_plugin_tox.fifo" },
    { "xsmallweb.pid", "/tmp/dwm_plugin_smallweb.fifo" },
    { "xwebarchy.pid", "/tmp/dwm_plugin_webarchy.fifo" },
    { "xgps.pid", "/tmp/dwm_plugin_gps.fifo" },
    { "xpasscode.pid", "/tmp/dwm_plugin_passcode.fifo" },
    { "xengmenu.pid", "/tmp/dwm_plugin_engmenu.fifo" },
    { "xprivacy.pid", "/tmp/dwm_plugin_privacy.fifo" },
    { "xquagr.pid", "/tmp/dwm_plugin_quagr.fifo" },
    { "xqr.pid", "/tmp/dwm_plugin_qr.fifo" },
    { "xbauth.pid", "/tmp/dwm_plugin_bauth.fifo" },
    { "xrpn.pid", "/tmp/dwm_plugin_rpn.fifo" },
    { "xyab.pid", "/tmp/dwm_plugin_yab.fifo" },
    { "xalarm.pid", "/tmp/dwm_plugin_alarm.fifo" },
    { "xcalendar.pid", "/tmp/dwm_plugin_calendar.fifo" },
    { "xlocale.pid", "/tmp/dwm_plugin_locale.fifo" },
    { "xkbd.pid", "/tmp/dwm_plugin_kbd.fifo" },
    { "xblackbox.pid", "/tmp/dwm_plugin_blackbox.fifo" },
  };
  const char *rdir = getenv("XDG_RUNTIME_DIR");
  const char *base = (rdir && rdir[0]) ? rdir : "/run/user/10000";
  for (size_t i = 0; i < LENGTH(plugins); i++) {
    char ppath[256];
    snprintf(ppath, sizeof(ppath), "%s/%s", base, plugins[i].pid_file);
    if (access(ppath, F_OK) != 0)
      snprintf(ppath, sizeof(ppath), "/tmp/%s", plugins[i].pid_file);
    if (access(ppath, F_OK) == 0) {
      int fd = open(plugins[i].fifo_path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
      if (fd >= 0) {
        (void)write(fd, "CLOSE\n", 6);
        close(fd);
      }
    }
  }
}

static const char *
dmenu_xrm_lookup(XrmDatabase xdb, const char *k1, const char *k2, const char *k3)
{
  char *type = NULL;
  XrmValue xval;

  if (k1 && XrmGetResource(xdb, k1, "*", &type, &xval) && xval.addr && xval.addr[0])
    return xval.addr;
  if (k2 && XrmGetResource(xdb, k2, "*", &type, &xval) && xval.addr && xval.addr[0])
    return xval.addr;
  if (k3 && XrmGetResource(xdb, k3, "*", &type, &xval) && xval.addr && xval.addr[0])
    return xval.addr;
  return NULL;
}

static void
dmenu_set_color(int scm, int col, const char *val)
{
  if (!val || !val[0])
    return;
  free(colors[scm][col]);
  colors[scm][col] = strdup(val);
}

static void
load_dmenu_xresources(void)
{
  XrmInitialize();

  const char *home = getenv("HOME");
  if (access("/tmp/bananarchy_duress_mode", F_OK) == 0)
    home = "/tmp/duress_home";
  char path[512];
  snprintf(path, sizeof(path), "%s/.Xresources", (home && home[0]) ? home : "/home/user");
  struct stat st;
  if (stat(path, &st) == 0) {
    last_xres_mtime = st.st_mtim.tv_sec;
    last_xres_nsec = st.st_mtim.tv_nsec;
  }

  XrmDatabase xdb = XrmGetFileDatabase(path);
  Atom actual_type = None;
  int actual_format = 0;
  unsigned long nitems = 0, bytes_after = 0;
  unsigned char *prop = NULL;

  if (!xdb && XGetWindowProperty(dpy, root, XA_RESOURCE_MANAGER, 0L, 65536L, False,
                         XA_STRING, &actual_type, &actual_format,
                         &nitems, &bytes_after, &prop) == Success && prop) {
    if (actual_type == XA_STRING && actual_format == 8 && nitems > 0)
      xdb = XrmGetStringDatabase((const char *)prop);
    XFree(prop);
  }
  if (!xdb) {
    char *xrm = XResourceManagerString(dpy);
    if (xrm)
      xdb = XrmGetStringDatabase(xrm);
  }

  if (xdb) {
    const char *ff = dmenu_xrm_lookup(xdb, "theme.fontFace", NULL, NULL);
    const char *icf = dmenu_xrm_lookup(xdb, "theme.iconFontFace", NULL, NULL);
    const char *bsz = dmenu_xrm_lookup(xdb, "theme.baseFontSize", NULL, NULL);
    const char *dmf = dmenu_xrm_lookup(xdb, "dmenu.font", NULL, NULL);

    if (ff || bsz) {
      int base_sz = bsz ? atoi(bsz) : 15;
      if (base_sz < 8 || base_sz > 32)
        base_sz = 15;
      int large_sz = (base_sz * 18 + 7) / 15;
      snprintf(xres_font_main, sizeof(xres_font_main),
               "%s, Droid Arabic Naskh, Droid Sans Hebrew, Droid Sans Fallback %dpx",
               ff ? ff : "Fira Code", large_sz);
      snprintf(xres_font_icon, sizeof(xres_font_icon),
               "%s %dpx",
               icf ? icf : "DejaVuSansM Nerd Font", large_sz);
      fonts[0] = xres_font_main;
      fonts[1] = xres_font_icon;
    } else if (dmf) {
      snprintf(xres_font_main, sizeof(xres_font_main), "%s", dmf);
      fonts[0] = xres_font_main;
      fonts[1] = defaultfonts[1];
    }

    dmenu_set_color(SchemeNorm, ColBg,
                    dmenu_xrm_lookup(xdb, "theme.bgHeader", "theme.bgMain", "dmenu.background"));
    dmenu_set_color(SchemeNorm, ColFg,
                    dmenu_xrm_lookup(xdb, "theme.fgBright", "theme.fgMain", "dmenu.foreground"));

    dmenu_set_color(SchemeSel, ColBg,
                    dmenu_xrm_lookup(xdb, "theme.selBg", "dmenu.selbackground", NULL));
    dmenu_set_color(SchemeSel, ColFg,
                    dmenu_xrm_lookup(xdb, "theme.selFg", "dmenu.selforeground", NULL));

    dmenu_set_color(SchemeOut, ColBg,
                    dmenu_xrm_lookup(xdb, "theme.bgSearch", "dmenu.outbackground", "theme.bgInputFocus"));
    dmenu_set_color(SchemeOut, ColFg,
                    dmenu_xrm_lookup(xdb, "theme.fgBright", "dmenu.outforeground", "theme.fgMain"));

    dmenu_set_color(SchemeNormHighlight, ColBg,
                    dmenu_xrm_lookup(xdb, "theme.bgHeader", "theme.bgMain", "dmenu.background"));
    dmenu_set_color(SchemeNormHighlight, ColFg,
                    dmenu_xrm_lookup(xdb, "theme.highlight", "theme.accent", "dmenu.normhlforeground"));

    dmenu_set_color(SchemeSelHighlight, ColBg,
                    dmenu_xrm_lookup(xdb, "theme.selBg", "dmenu.selbackground", NULL));
    dmenu_set_color(SchemeSelHighlight, ColFg,
                    dmenu_xrm_lookup(xdb, "theme.highlight", "theme.accent", "dmenu.selhlforeground"));

    XrmDestroyDatabase(xdb);
  }
}

static void
reload_dmenu_theme(void)
{
  int i;

  load_dmenu_xresources();
  for (i = 0; i < SchemeLast; ++i) {
    if (!colors[i][ColBg])
      colors[i][ColBg] = strdup(defaultcolors[i][ColBg]);
    if (!colors[i][ColFg])
      colors[i][ColFg] = strdup(defaultcolors[i][ColFg]);
  }

  if (drw->fonts) {
    drw_fontset_free(drw->fonts);
    drw->fonts = NULL;
  }
  if (!fonts[0]) {
    fonts[0] = defaultfonts[0];
    fonts[1] = defaultfonts[1];
  }
  if (!drw_fontset_create(drw, fonts, 2))
    drw_fontset_create(drw, defaultfonts, 2);

  lrpad = drw->fonts->h / 2;
  bh = drw->fonts->h + 2;
  bh = MAX(bh, (int)lineheight);
  default_lines = MAX(1, (avail_h_cached / (int)bh) - 1);

  for (i = 0; i < SchemeLast; i++) {
    free(scheme[i]);
    scheme[i] = drw_scm_create(drw, (const char **)colors[i], 2);
  }
  for (i = 0; i < SchemeLast; ++i) {
    free(colors[i][ColFg]);
    free(colors[i][ColBg]);
    colors[i][ColFg] = NULL;
    colors[i][ColBg] = NULL;
  }

  if (win) {
    XSetWindowBackground(dpy, win, scheme[SchemeNorm][ColBg].pixel);
    XSetWindowBorder(dpy, win, scheme[SchemeSel][ColBg].pixel);
  }
  if (menu_active)
    drawmenu();
}

static void
check_dmenu_xres_changed(void)
{
  const char *home = getenv("HOME");
  if (access("/tmp/bananarchy_duress_mode", F_OK) == 0)
    home = "/tmp/duress_home";
  char path[512];
  snprintf(path, sizeof(path), "%s/.Xresources", (home && home[0]) ? home : "/home/user");
  struct stat st;
  if (stat(path, &st) == 0) {
    if (st.st_mtim.tv_sec != last_xres_mtime || st.st_mtim.tv_nsec != last_xres_nsec)
      reload_dmenu_theme();
  }
}
static void
show_menu(void)
{
  const int bar_h = 24;
  int target_y;

  if (access("/tmp/bananarchy_screen_locked", F_OK) == 0) {
    menu_mode = MODE_NONE;
    return;
  }

  check_dmenu_xres_changed();
  neoui_kbd_reload();
  sync_t9_layout_from_config(1);

  promptw = (prompt && *prompt) ? TEXTW(prompt) - lrpad / 4 : 0;
  if (lines > 0) {
    lines = default_lines;
    mh = avail_h_cached;
    item_bh = (mh - bh) / (int)lines;
  } else {
    mh = bh;
    item_bh = bh;
  }
  target_y = topbar ? bar_h : MAX(bar_h, (int)avail_h_cached + bar_h - (int)mh);
  if (win_w != mw || win_h != mh || win_y != target_y) {
    drw_resize(drw, mw, mh);
    XMoveResizeWindow(dpy, win, win_x, target_y, mw, mh);
    win_y = target_y;
    win_w = mw;
    win_h = mh;
  }

  inputw = MIN(inputw, mw / 3);
  if (xic && engage_ime) {
    char *r = Xutf8ResetIC(xic);
    if (r)
      XFree(r);
  }
  match();

  for (int i = 0; i < initialindex; i++) {
    if (sel && sel->right && (sel = sel->right) == next) {
      curr = next;
      calcoffsets();
    }
  }

  soft_pending = 0;
  soft_deadline = 0;
  reset_t9_state();
  if (!engage_ime)
    update_t9_status_indicator();

  int keep_plugins_open =
    (strcmp(current_builtin_menu, "power") == 0 ||
     strncmp(current_builtin_menu, "confirm_", 8) == 0);

  if (!menu_active) {
    menu_active = 1;
    mark_menu_active(1);
    if (!keep_plugins_open)
      close_other_active_plugins();
    prevfocuswin = None;
    Window fw = None;
    int rev = 0;
    XGetInputFocus(dpy, &fw, &rev);
    if (fw != None && fw != PointerRoot && fw != root && fw != win)
      prevfocuswin = fw;
    if (prevfocuswin == None) {
      Atom net_active = XInternAtom(dpy, "_NET_ACTIVE_WINDOW", False);
      Atom actual_type = None;
      int actual_fmt = 0;
      unsigned long nitems = 0, bytes_after = 0;
      unsigned char *prop = NULL;
      if (XGetWindowProperty(dpy, root, net_active, 0L, 1L, False, XA_WINDOW,
                             &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == Success && prop) {
        if (actual_type == XA_WINDOW && actual_fmt == 32 && nitems >= 1) {
          Window aw = *(Window *)prop;
          if (aw != None && aw != PointerRoot && aw != root && aw != win)
            prevfocuswin = aw;
        }
        XFree(prop);
      }
    }

    XEvent ev;
    while (XPending(dpy))
      XNextEvent(dpy, &ev);

    read_softkey_state(&init_soft_mask, &init_soft_ms);
    start_ignore = dmenu_now_ms() + 180;
    initial_released = (query_trigger_keys_down() == 0);
    drawmenu();
    XMapRaised(dpy, win);
    drawmenu();
    grabkeyboard();
    if (!daemon_mode)
      grabfocus();
    if (xic && engage_ime)
      XSetICFocus(xic);
    XFlush(dpy);
  } else {
    if (!keep_plugins_open)
      close_other_active_plugins();
    init_soft_mask = 0;
    init_soft_ms = 0;
    start_ignore = dmenu_now_ms() + 60;
    initial_released = (query_trigger_keys_down() == 0);
    XRaiseWindow(dpy, win);
    grabkeyboard();
    drawmenu();
    if (xic && engage_ime)
      XSetICFocus(xic);
    XFlush(dpy);
  }
}

static void
hide_menu(void)
{
  if (!menu_active) {
    free_items();
    return;
  }
  menu_active = 0;
  mark_menu_active(0);
  soft_pending = 0;
  soft_deadline = 0;
  reset_t9_state();

  if (xic && engage_ime) {
    char *r = Xutf8ResetIC(xic);
    if (r)
      XFree(r);
    XUnsetICFocus(xic);
  }
  XUngrabKeyboard(dpy, CurrentTime);
  int (*prev_err)(Display *, XErrorEvent *) = XSetErrorHandler(ignore_xerror);
  if (prevfocuswin && prevfocuswin != win && prevfocuswin != PointerRoot &&
      access("/tmp/bananarchy_screen_locked", F_OK) != 0) {
    XWindowAttributes wa;
    if (XGetWindowAttributes(dpy, prevfocuswin, &wa) && wa.map_state == IsViewable)
      XSetInputFocus(dpy, prevfocuswin, RevertToParent, CurrentTime);
  }
  XUnmapWindow(dpy, win);
  prevfocuswin = None;
  XSync(dpy, False);
  XSetErrorHandler(prev_err ? prev_err : dmenu_xerror);

  XEvent ev;
  while (XPending(dpy))
    XNextEvent(dpy, &ev);

  t9_layout_idx = t9_layout_start;
  t9_mode = T9_LOWER;
  if (!engage_ime && access("/tmp/bananarchy_screen_locked", F_OK) != 0)
    update_t9_status_indicator();

  free_items();
}

static void
handle_client_socket(int sock_fd)
{
  int cfd = accept(sock_fd, NULL, NULL);
  if (cfd < 0)
    return;

  size_t cap = 8192;
  size_t len = 0;
  char *buf = malloc(cap);
  if (!buf) {
    close(cfd);
    return;
  }

  for (;;) {
    struct pollfd pfd = { cfd, POLLIN, 0 };
    int pr = poll(&pfd, 1, 5000);
    if (pr <= 0)
      break;
    if (len + 4096 > cap) {
      size_t ncap = cap * 2;
      if (ncap > 1024 * 1024)
        break;
      char *nbuf = realloc(buf, ncap);
      if (!nbuf)
        break;
      buf = nbuf;
      cap = ncap;
    }
    ssize_t n = read(cfd, buf + len, cap - len - 1);
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN)
        continue;
      break;
    }
    if (n == 0)
      break;
    len += (size_t)n;
  }
  buf[len] = '\0';

  if (len < sizeof(uint32_t)) {
    free(buf);
    close(cfd);
    return;
  }

  if (active_client_fd >= 0) {
    char cancel_byte = 1;
    (void)write(active_client_fd, &cancel_byte, 1);
    close(active_client_fd);
    active_client_fd = -1;
  }

  size_t pos = 0;
  uint32_t c_argc = 0;
  memcpy(&c_argc, buf + pos, sizeof(uint32_t));
  pos += sizeof(uint32_t);
  if (c_argc > 128)
    c_argc = 128;

  char *c_argv[129];
  uint32_t actual_argc = 0;
  for (uint32_t i = 0; i < c_argc; i++) {
    if (pos + sizeof(uint32_t) > len)
      break;
    uint32_t slen = 0;
    memcpy(&slen, buf + pos, sizeof(uint32_t));
    pos += sizeof(uint32_t);
    if (pos + slen > len)
      break;
    c_argv[actual_argc] = malloc(slen + 1);
    if (!c_argv[actual_argc])
      break;
    memcpy(c_argv[actual_argc], buf + pos, slen);
    c_argv[actual_argc][slen] = '\0';
    pos += slen;
    actual_argc++;
  }

  reset_session_defaults(0, NULL);

  for (uint32_t i = 1; i < actual_argc; i++) {
    if (!strcmp(c_argv[i], "-b"))
      topbar = 0;
    else if (!strcmp(c_argv[i], "-f"))
      ;
    else if (!strcmp(c_argv[i], "-nc"))
      centered = 0;
    else if (!strcmp(c_argv[i], "-c"))
      centered = 1;
    else if (!strcmp(c_argv[i], "-i")) {
      fstrncmp = strncasecmp;
      fstrstr = cistrstr;
    } else if (!strcmp(c_argv[i], "-t"))
      use_text_input = 1;
    else if (!strcmp(c_argv[i], "-ime"))
      engage_ime = 1;
    else if (!strcmp(c_argv[i], "-noime"))
      engage_ime = 0;
    else if (!strcmp(c_argv[i], "-l") && i + 1 < actual_argc)
      lines = atoi(c_argv[++i]);
    else if (!strcmp(c_argv[i], "-H") && i + 1 < actual_argc)
      ++i;
    else if (!strcmp(c_argv[i], "-m") && i + 1 < actual_argc)
      ++i;
    else if (!strcmp(c_argv[i], "-p") && i + 1 < actual_argc) {
      free(session_prompt);
      session_prompt = strdup(c_argv[++i]);
      prompt = session_prompt;
      if (prompt && (strstr(prompt, "PIN") || strstr(prompt, "PUK") || strstr(prompt, "DDMMAAAA") || strstr(prompt, "HHMM")))
        t9_mode = T9_NUM;
    } else if ((!strcmp(c_argv[i], "-fn") || !strcmp(c_argv[i], "-nb") ||
                !strcmp(c_argv[i], "-nf") || !strcmp(c_argv[i], "-sb") ||
                !strcmp(c_argv[i], "-sf") || !strcmp(c_argv[i], "-w")) &&
               i + 1 < actual_argc) {
      ++i;
    } else if ((!strcmp(c_argv[i], "--index") || !strcmp(c_argv[i], "-I")) && i + 1 < actual_argc)
      initialindex = atoi(c_argv[++i]);
    else if (!strcmp(c_argv[i], "-idx") && i + 1 < actual_argc)
      initialindex = atoi(c_argv[++i]) - 1;
  }

  for (uint32_t i = 0; i < actual_argc; i++)
    free(c_argv[i]);

  char *stdin_data = buf + pos;
  size_t imax = 0, idx = 0;
  unsigned int tmpmax = 0;
  char *line = stdin_data;
  while (line && *line) {
    char *nl = strchr(line, '\n');
    if (nl)
      *nl = '\0';
    add_menu_item(line, NULL, 0);
    if (lines == 0 && !centered) {
      drw_font_getexts(drw->fonts, line, strlen(line), &tmpmax, NULL);
      if (tmpmax > (unsigned int)inputw) {
        inputw = tmpmax;
        imax = idx;
      }
    }
    idx++;
    if (!nl)
      break;
    line = nl + 1;
  }
  inputw = (items && items_count > 0 && lines == 0 && !centered) ? TEXTW(items[imax].text) : 0;
  if (prompt && (strcmp(prompt, "Sys") == 0 || strcmp(prompt, "Apps") == 0))
    apply_adaptive_menu_sort(NULL, &initialindex);
  free(buf);

  active_client_fd = cfd;
  menu_mode = MODE_CLIENT;
  show_menu();
}

static void
handle_fifo_commands(int fifo_fd)
{
  char buf[512];
  ssize_t n = read(fifo_fd, buf, sizeof(buf) - 1);
  if (n <= 0)
    return;
  buf[n] = '\0';

  char *saveptr = NULL;
  for (char *line = strtok_r(buf, "\r\n", &saveptr); line; line = strtok_r(NULL, "\r\n", &saveptr)) {
    if (strcmp(line, "CLOSE") == 0) {
      if (menu_active)
        cancel_session();
    } else if (strcmp(line, "RELOAD_THEME") == 0) {
      reload_dmenu_theme();
    } else if (strcmp(line, "RELOAD_LOCALE") == 0) {
      neoui_i18n_reload();
      setlocale(LC_NUMERIC, "C");
      drw_set_rtl(drw, neoui_i18n_is_rtl(), neoui_i18n_locale());
      if (menu_active && menu_mode == MODE_BUILTIN && current_builtin_menu[0]) {
        char cur_menu[64];
        int cur_idx = current_sel_index();
        snprintf(cur_menu, sizeof(cur_menu), "%s", current_builtin_menu);
        open_builtin_menu(cur_menu, cur_idx);
      } else if (menu_active) {
        drawmenu();
      }
    } else if (strcmp(line, "RELOAD_KBD") == 0) {
      neoui_kbd_reload();
      sync_t9_layout_from_config(1);
      if (!engage_ime)
        update_t9_status_indicator();
      if (menu_active)
        drawmenu();
    } else if (!strcmp(line, "RESUME_SETTINGS")) {
      if (!menu_active && settings_return[0] && active_client_fd < 0 &&
          access("/tmp/bananarchy_duress_mode",F_OK) != 0) {
        open_builtin_menu(settings_return, settings_pos);
      }
      settings_return[0]=0;
    } else if (strcmp(line, "OPEN") == 0) {
      if (active_client_fd >= 0)
        finish_client_session(1, NULL);
      settings_return[0]=0;
      depth = 0;
      open_builtin_menu("sys", 0);
    } else if (strncmp(line, "OPEN ", 5) == 0) {
      const char *arg = line + 5;
      while (*arg && isspace((unsigned char)*arg))
        arg++;
      if (active_client_fd >= 0)
        finish_client_session(1, NULL);
      settings_return[0]=0;
      depth = 0;
      open_builtin_menu(arg[0] ? arg : "sys", 0);
    }
  }
}

static void
process_x11_events(void)
{
  XEvent ev;

  if (!initial_released && query_trigger_keys_down() == 0)
    initial_released = 1;

  while (XPending(dpy)) {
    if (XNextEvent(dpy, &ev))
      return;
    if (!menu_active && daemon_mode)
      continue;
    if (!initial_released && query_trigger_keys_down() == 0)
      initial_released = 1;
    if (ev.type == KeyPress || ev.type == KeyRelease) {
      KeySym ks = XLookupKeysym(&ev.xkey, 0);
      int is_left = (ks == XK_Menu || ks == XF86XK_KbdLcdMenu1 || ev.xkey.keycode == 135);
      int is_right = (ks == XF86XK_Back || ks == XF86XK_KbdLcdMenu2 || ev.xkey.keycode == 166);
      int is_enter = (ks == XK_Return || ks == XK_KP_Enter ||
                      ks == XF86XK_Phone || ks == XF86XK_PickupPhone ||
                      ev.xkey.keycode == 36 || ev.xkey.keycode == 104);
      if (ks == XF86XK_PowerOff || ev.xkey.keycode == 124 || ks == XK_F9 || ks == XK_F11) continue; // central LEO evdev handler
      int is_power = (ks == XF86XK_Stop || ev.xkey.keycode == 136);
      if (is_left || is_right) {
        long long now = dmenu_now_ms();
        int which = (is_left ? 1 : 0) | (is_right ? 2 : 0);
        if (ev.type == KeyPress && init_soft_mask != 0 &&
            (init_soft_mask | which) == 3 &&
            (now - init_soft_ms) <= 320) {
          spawn_xdrawer_and_close();
          if (!menu_active && daemon_mode)
            return;
        }
        if (ev.type == KeyRelease) {
          initial_released = 1;
          continue;
        }
        if (!initial_released || now < start_ignore)
          continue;
        soft_pending |= which | query_softkeys_down();
        if (soft_pending == 3) {
          spawn_xdrawer_and_close();
          if (!menu_active && daemon_mode)
            return;
        }
        if (soft_deadline == 0)
          soft_deadline = now + 30;
        continue;
      }
      if (is_enter || is_power) {
        if (ev.type == KeyRelease) {
          initial_released = 1;
          continue;
        }
        if (!initial_released || dmenu_now_ms() < start_ignore)
          continue;
      }
      if (!engage_ime && ev.type == KeyRelease) {
        int t9k = map_t9_key(&ev.xkey);
        if (t9k >= 0) {
          if (XEventsQueued(dpy, QueuedAfterReading) > 0) {
            XEvent nev;
            XPeekEvent(dpy, &nev);
            if (nev.type == KeyPress && nev.xkey.time == ev.xkey.time &&
                nev.xkey.keycode == ev.xkey.keycode) {
              XNextEvent(dpy, &nev);
              if (!t9_longpress_done && (dmenu_now_ms() - t9_held_since_ms) >= 450)
                handle_t9_longpress(t9k);
              continue;
            }
          }
          if (t9_held_key == t9k) {
            t9_held_key = -1;
            t9_held_since_ms = 0;
            t9_longpress_done = 0;
          }
          continue;
        }
      }
      if (engage_ime && !issoftkey(ev.xkey.keycode) && !(is_enter && items)) {
        ev.xkey.window = win;
        if (XFilterEvent(&ev, None))
          continue;
      }
    } else if (engage_ime && XFilterEvent(&ev, None)) {
      continue;
    }
    switch (ev.type) {
    case MotionNotify:
      motionnotify(&ev);
      break;
    case ButtonRelease:
      buttonpress(&ev);
      break;
    case DestroyNotify:
      if (ev.xdestroywindow.window != win)
        break;
      cleanup();
      exit(1);
    case Expose:
      if (ev.xexpose.count == 0 && (menu_active || !daemon_mode))
        drw_map(drw, win, 0, 0, mw, mh);
      break;
    case VisibilityNotify:
      if (ev.xvisibility.state != VisibilityUnobscured &&
          (menu_active || !daemon_mode)) {
        if (any_other_plugin_active()) {
          if (daemon_mode)
            cancel_session();
        } else if (ev.xvisibility.state == VisibilityFullyObscured) {
          XRaiseWindow(dpy, win);
          grabkeyboard();
          drw_map(drw, win, 0, 0, mw, mh);
        }
      }
      break;
    case FocusIn:
      if (menu_active || !daemon_mode) {
        if (!daemon_mode && ev.xfocus.window != win)
          grabfocus();
        if (xic && engage_ime)
          XSetICFocus(xic);
      }
      break;
    case KeyPress:
      keypress(&ev.xkey);
      break;
    case SelectionNotify:
      if (ev.xselection.property == utf8)
        paste();
      break;
    }
  }
}

static void
check_softkey_timeout(void)
{
  if (!soft_pending || soft_deadline <= 0)
    return;
  long long now = dmenu_now_ms();
  int hw_down = query_softkeys_down();
  soft_pending |= hw_down;
  if (soft_pending == 3) {
    spawn_xdrawer_and_close();
    return;
  }
  long long rem = soft_deadline - now;
  if (rem <= 0) {
    int action = soft_pending;
    soft_pending = 0;
    soft_deadline = 0;
    clear_softkey_state();
    write_softkey_suppress(now + 250);
    if (action == 1 && menu_mode == MODE_BUILTIN && !strcmp(current_builtin_menu,"leo_store")) {
      hide_menu();
      menu_mode=MODE_NONE;
      spawn_detached_sh("sxmo_terminal.sh sh -c 'doas -n /usr/bin/leo-app-install.sh update; read -r _'");
    } else if (action == 1) {
      activate_selection(0);
    } else {
      cancel_session();
    }
  }
}

static void
run_standalone(void)
{
  int xfd = ConnectionNumber(dpy);
  soft_pending = 0;
  soft_deadline = 0;
  reset_t9_state();
  if (!engage_ime)
    update_t9_status_indicator();
  start_ignore = dmenu_now_ms() + 40;
  initial_released = (query_softkeys_down() == 0);
  read_softkey_state(&init_soft_mask, &init_soft_ms);

  for (;;) {
    process_x11_events();
    check_softkey_timeout();
    check_t9_longpress_timeout();
    int timeout_ms = initial_released ? -1 : 40;
    if (soft_pending && soft_deadline > 0) {
      int rem = (int)MAX(1LL, soft_deadline - dmenu_now_ms());
      if (timeout_ms < 0 || rem < timeout_ms)
        timeout_ms = rem;
    }
    if (!engage_ime && t9_held_key >= 0 && !t9_longpress_done && t9_held_since_ms > 0) {
      int rem = (int)MAX(1LL, (t9_held_since_ms + 500) - dmenu_now_ms());
      if (timeout_ms < 0 || rem < timeout_ms)
        timeout_ms = rem;
    }
    if (marquee_active) {
      if (dmenu_now_ms() - marquee_last_draw >= 80) drawmenu();
      if (timeout_ms < 0 || timeout_ms > 80) timeout_ms = 80;
    }
    struct pollfd pfd = { xfd, POLLIN, 0 };
    poll(&pfd, 1, timeout_ms);
  }
}

static void
run_daemon_loop(int fifo_fd, int sock_fd)
{
  int xfd = ConnectionNumber(dpy);

  for (;;) {
    process_x11_events();
    if (menu_active) {
      check_softkey_timeout();
      check_t9_longpress_timeout();
    }

    int timeout_ms = -1;
    if (menu_active) {
      if (soft_pending && soft_deadline > 0)
        timeout_ms = (int)MAX(1LL, soft_deadline - dmenu_now_ms());
      else if (!initial_released)
        timeout_ms = 40;
      if (!engage_ime && t9_held_key >= 0 && !t9_longpress_done && t9_held_since_ms > 0) {
        int rem = (int)MAX(1LL, (t9_held_since_ms + 500) - dmenu_now_ms());
        if (timeout_ms < 0 || rem < timeout_ms)
          timeout_ms = rem;
      }
    }

    if (menu_active && marquee_active) {
      if (dmenu_now_ms() - marquee_last_draw >= 80) drawmenu();
      if (timeout_ms < 0 || timeout_ms > 80) timeout_ms = 80;
    }
    struct pollfd pfds[3];
    pfds[0].fd = xfd;
    pfds[0].events = POLLIN;
    pfds[0].revents = 0;
    pfds[1].fd = fifo_fd;
    pfds[1].events = POLLIN;
    pfds[1].revents = 0;
    pfds[2].fd = sock_fd;
    pfds[2].events = POLLIN;
    pfds[2].revents = 0;

    int pr = poll(pfds, 3, timeout_ms);
    if (pr < 0) {
      if (errno == EINTR)
        continue;
      break;
    }
    if (pfds[1].revents & POLLIN)
      handle_fifo_commands(fifo_fd);
    if (pfds[2].revents & POLLIN)
      handle_client_socket(sock_fd);
  }
}

static void
setup(int map_immediately)
{
  int x, y, i, j;
  unsigned int du;
  XSetWindowAttributes swa;
  XIM xim;
  Window w, dw, *dws;
  XWindowAttributes wa;
  XClassHint ch = {"dmenu", "dmenu"};
#ifdef XINERAMA
  XineramaScreenInfo *info;
  Window pw;
  int a, di, n, area = 0;
#endif
  for (j = 0; j < SchemeLast; j++)
    scheme[j] = drw_scm_create(drw, (const char**)colors[j], 2);
  for (j = 0; j < SchemeLast; ++j) {
    free(colors[j][ColFg]);
    free(colors[j][ColBg]);
    colors[j][ColFg] = NULL;
    colors[j][ColBg] = NULL;
  }

  clip = XInternAtom(dpy, "CLIPBOARD", False);
  utf8 = XInternAtom(dpy, "UTF8_STRING", False);

  const int bar_h = 24;
  bh = drw->fonts->h + 2;
  bh = MAX(bh, (int)lineheight);
  item_bh = bh;
  lines = MAX(lines, 0);
  mh = (lines + 1) * bh;
  promptw = (prompt && *prompt) ? TEXTW(prompt) - lrpad / 4 : 0;
#ifdef XINERAMA
  i = 0;
  if (parentwin == root && (info = XineramaQueryScreens(dpy, &n))) {
    int avail_h;
    XGetInputFocus(dpy, &w, &di);
    if (mon >= 0 && mon < n)
      i = mon;
    else if (w != root && w != PointerRoot && w != None) {
      do {
        if (XQueryTree(dpy, (pw = w), &dw, &w, &dws, &du) && dws)
          XFree(dws);
      } while (w != root && w != pw);
      if (XGetWindowAttributes(dpy, pw, &wa))
        for (j = 0; j < n; j++)
          if ((a = INTERSECT(wa.x, wa.y, wa.width, wa.height, info[j])) > area) {
            area = a;
            i = j;
          }
    }
    if (mon < 0 && !area && XQueryPointer(dpy, root, &dw, &dw, &x, &y, &di, &di, &du))
      for (i = 0; i < n; i++)
        if (INTERSECT(x, y, 1, 1, info[i]))
          break;

    avail_h = MAX((int)bh * 2, (int)info[i].height - bar_h);
    avail_h_cached = avail_h;
    default_lines = MAX(1, (avail_h / (int)bh) - 1);
    if (daemon_mode || lines > 0) {
      lines = default_lines;
      mh = avail_h;
      item_bh = (mh - bh) / (int)lines;
    }
    x = info[i].x_org;
    mw = info[i].width;
    y = info[i].y_org + (topbar ? bar_h : MAX(bar_h, (int)info[i].height - (int)mh));

    XFree(info);
  } else
#endif
  {
    int avail_h;
    if (!XGetWindowAttributes(dpy, parentwin, &wa))
      die("could not get embedding window attributes: 0x%lx", parentwin);

    avail_h = MAX((int)bh * 2, (int)wa.height - bar_h);
    avail_h_cached = avail_h;
    default_lines = MAX(1, (avail_h / (int)bh) - 1);
    if (daemon_mode || lines > 0) {
      lines = default_lines;
      mh = avail_h;
      item_bh = (mh - bh) / (int)lines;
    }
    x = 0;
    mw = wa.width;
    y = topbar ? bar_h : MAX(bar_h, (int)wa.height - (int)mh);
  }
  win_x = x;
  win_y = y;
  win_w = mw;
  win_h = mh;
  inputw = MIN(inputw, mw / 3);
  match();

  swa.override_redirect = managed ? False : True;
  swa.background_pixel = scheme[SchemeNorm][ColBg].pixel;
  swa.event_mask = ExposureMask | KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask | ButtonMotionMask | VisibilityChangeMask;
  win = XCreateWindow(dpy, parentwin, x, y, mw, mh, border_width,
                      CopyFromParent, CopyFromParent, CopyFromParent,
                      CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
  XSetWindowBorder(dpy, win, scheme[SchemeSel][ColBg].pixel);
  XSetClassHint(dpy, win, &ch);

  drw_resize(drw, mw, mh);
  calcoffsets();

  /* Pre-warm font glyphs into offscreen pixmap */
  if (daemon_mode) {
    drw_setscheme(drw, scheme[SchemeNorm]);
    drw_rect(drw, 0, 0, mw, mh, 1, 1);
    drw_text(drw, 0, 0, mw, bh, lrpad / 2, "Sys Apps Terminal", 0);
    XSync(dpy, False);
  }

  for (i = 0; i < initialindex; i++) {
    if (sel && sel->right && (sel = sel->right) == next) {
      curr = next;
      calcoffsets();
    }
  }

  XSetLocaleModifiers("");
  if ((xim = XOpenIM(dpy, NULL, NULL, NULL)) == NULL) {
    XSetLocaleModifiers("@im=local");
    if ((xim = XOpenIM(dpy, NULL, NULL, NULL)) == NULL) {
      XSetLocaleModifiers("@im=");
      xim = XOpenIM(dpy, NULL, NULL, NULL);
    }
  }

  if (xim) {
    xic = XCreateIC(xim, XNInputStyle, XIMPreeditNothing | XIMStatusNothing,
                    XNClientWindow, win, XNFocusWindow, win, NULL);
  }

  if (!(nav = malloc(sizeof *nav)))
    die("cannot malloc %u bytes:", sizeof *nav);
  nav->out = 1;

  if (map_immediately) {
    mark_menu_active(1);
    XMapRaised(dpy, win);
    drawmenu();
    XFlush(dpy);

    if (managed) {
      XTextProperty prop;
      char *windowtitle = prompt != NULL ? (char *)prompt : "dmenu";
      Xutf8TextListToTextProperty(dpy, &windowtitle, 1, XUTF8StringStyle, &prop);
      XSetWMName(dpy, win, &prop);
      XSetTextProperty(dpy, win, &prop, XInternAtom(dpy, "_NET_WM_NAME", False));
      XFree(prop.value);
    } else {
      grabkeyboard();
      grabfocus();
    }
    if (xic && engage_ime)
      XSetICFocus(xic);
  }
}

static void
usage(void)
{
  fputs("usage: dmenu [-bfiv] [-l lines] [-H height] [-p prompt] [-fn font] [-m monitor]\n"
        "             [-nb color] [-nf color] [-sb color] [-sf color] [-w windowid]\n", stderr);
  exit(1);
}

static void
prewarm_sxmo_caches(void)
{
  if (fork() == 0) {
    if (dpy)
      close(ConnectionNumber(dpy));
    int nullfd = open("/dev/null", O_RDWR);
    if (nullfd >= 0) {
      dup2(nullfd, 0);
      dup2(nullfd, 1);
      dup2(nullfd, 2);
      if (nullfd > 2)
        close(nullfd);
    }
    setsid();
    execl("/bin/sh", "sh", "-c",
          "sxmo_hook_apps.sh >/dev/null 2>&1; sxmo_hook_scripts.sh >/dev/null 2>&1",
          (char *)NULL);
    _exit(0);
  }
}

static int
dmenu_run_main(int argc, char *argv[])
{
  XWindowAttributes wa;
  int i;
  int preload = 0;
  const char *initial_builtin = NULL;

  for (i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--preload")) {
      preload = 1;
    } else if (!strcmp(argv[i], "sys") || !strcmp(argv[i], "ctx") ||
               !strcmp(argv[i], "applications") || !strcmp(argv[i], "games") ||
               !strcmp(argv[i], "scripts") || !strcmp(argv[i], "modem") ||
               !strcmp(argv[i], "audio") || !strcmp(argv[i], "notifications") ||
               !strcmp(argv[i], "wm") || !strcmp(argv[i], "timezone") ||
               !strcmp(argv[i], "config") || !strcmp(argv[i], "quick") || !strcmp(argv[i], "power") ||
               !strcmp(argv[i], "st") || !strcmp(argv[i], "nano") ||
               !strcmp(argv[i], "sthotkeys")) {
      preload = 1;
      initial_builtin = argv[i];
    } else if (!strcmp(argv[i], "-v")) {
      puts("dmenu-"VERSION);
      return 0;
    } else if (!strcmp(argv[i], "-b"))
      topbar = 0;
    else if (!strcmp(argv[i], "-f"))
      ;
    else if (!strcmp(argv[i], "-nc"))
      centered = 0;
    else if (!strcmp(argv[i], "-c"))
      centered = 1;
    else if (!strcmp(argv[i], "-i")) {
      fstrncmp = strncasecmp;
      fstrstr = cistrstr;
    } else if (!strcmp(argv[i], "-t"))
      use_text_input = 1;
    else if (!strcmp(argv[i], "-ime"))
      engage_ime = 1;
    else if (!strcmp(argv[i], "-noime"))
      engage_ime = 0;
    else if (!strcmp(argv[i], "-wm"))
      managed = 1;
    else if (i + 1 == argc)
      usage();
    else if (!strcmp(argv[i], "-l"))
      lines = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-H")) {
      lineheight = atoi(argv[++i]);
      lineheight = MAX(lineheight, min_lineheight);
    } else if (!strcmp(argv[i], "-m"))
      mon = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-p"))
      prompt = argv[++i];
    else if (!strcmp(argv[i], "-fn"))
      fonts[0] = strdup(argv[++i]);
    else if (!strcmp(argv[i], "-nb"))
      colors[SchemeNorm][ColBg] = strdup(argv[++i]);
    else if (!strcmp(argv[i], "-nf"))
      colors[SchemeNorm][ColFg] = strdup(argv[++i]);
    else if (!strcmp(argv[i], "-sb"))
      colors[SchemeSel][ColBg] = strdup(argv[++i]);
    else if (!strcmp(argv[i], "-sf"))
      colors[SchemeSel][ColFg] = strdup(argv[++i]);
    else if (!strcmp(argv[i], "-w"))
      embed = argv[++i];
    else if (!strcmp(argv[i], "--index") || !strcmp(argv[i], "-I"))
      initialindex = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-idx"))
      initialindex = atoi(argv[++i]) - 1;
    else
      usage();
  }

  if (getenv("DMENU_WRAP_AROUND"))
    wrap_around = 1;

  const char *cur_path = getenv("PATH");
  if (!cur_path || !strstr(cur_path, "/home/user/.local/bin")) {
    char new_path[1024];
    snprintf(new_path, sizeof(new_path),
             "/home/user/.config/sxmo/hooks:/home/user/.local/bin:/usr/share/sxmo/default_hooks:%s",
             (cur_path && cur_path[0]) ? cur_path : "/usr/local/bin:/usr/bin:/bin:/sbin:/usr/sbin");
    setenv("PATH", new_path, 1);
  }
  if (!getenv("DISPLAY"))
    setenv("DISPLAY", ":0", 0);
  if (!getenv("XDG_RUNTIME_DIR"))
    setenv("XDG_RUNTIME_DIR", "/run/user/10000", 0);
  if (!getenv("SXMO_WM"))
    setenv("SXMO_WM", "dwm", 0);
  if (!getenv("SXMO_MENU"))
    setenv("SXMO_MENU", "dmenu", 0);
  if (!getenv("SXMO_TERMINAL"))
    setenv("SXMO_TERMINAL", "st", 0);
  setenv("LANG", "C.UTF-8", 1);
  setenv("LC_ALL", "C.UTF-8", 1);
  setenv("XMODIFIERS", "@im=fcitx", 1);
  setenv("GTK_IM_MODULE", "fcitx", 1);
  setenv("QT_IM_MODULE", "fcitx", 1);
  if (!getenv("DBUS_SESSION_BUS_ADDRESS")) {
    const char *rdir = getenv("XDG_RUNTIME_DIR");
    char bpath[256], bbuf[256];
    snprintf(bpath, sizeof(bpath), "%s/dbus.bus",
             (rdir && rdir[0]) ? rdir : "/run/user/10000");
    if (read_first_line(bpath, bbuf, sizeof(bbuf)) && bbuf[0])
      setenv("DBUS_SESSION_BUS_ADDRESS", bbuf, 1);
  }

  int lock_fd = -1;
  int fifo_fd = -1;
  int sock_fd = -1;

  if (preload) {
    lock_fd = open(DMENU_LOCK_PATH, O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    if (lock_fd < 0 || flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
      if (lock_fd >= 0)
        close(lock_fd);
      if (initial_builtin) {
        for (int wait_i = 0; wait_i < 40; wait_i++) {
          int ffd = open(DMENU_FIFO_PATH, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
          if (ffd >= 0) {
            char msg[128];
            int mlen = snprintf(msg, sizeof(msg), "OPEN %s\n", initial_builtin);
            (void)write(ffd, msg, mlen);
            close(ffd);
            break;
          }
          usleep(10000);
        }
      }
      return 0;
    }

    daemon_mode = 1;
    signal(SIGCHLD, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);

    int pfd = open(DMENU_PID_PATH, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (pfd >= 0) {
      char pbuf[32];
      int plen = snprintf(pbuf, sizeof(pbuf), "%d\n", (int)getpid());
      (void)write(pfd, pbuf, plen);
      close(pfd);
    }

    unlink(DMENU_FIFO_PATH);
    mkfifo(DMENU_FIFO_PATH, 0666);
    chmod(DMENU_FIFO_PATH, 0666);
    fifo_fd = open(DMENU_FIFO_PATH, O_RDWR | O_NONBLOCK | O_CLOEXEC);

    unlink(DMENU_SOCK_PATH);
    sock_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (sock_fd >= 0) {
      struct sockaddr_un addr;
      memset(&addr, 0, sizeof(addr));
      addr.sun_family = AF_UNIX;
      strncpy(addr.sun_path, DMENU_SOCK_PATH, sizeof(addr.sun_path) - 1);
      if (bind(sock_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
        chmod(DMENU_SOCK_PATH, 0666);
        listen(sock_fd, 8);
      }
    }
  }

  if (!setlocale(LC_CTYPE, "") || !XSupportsLocale())
    fputs("warning: no locale support\n", stderr);
  neoui_i18n_init("bananarchy", NULL);
  setlocale(LC_NUMERIC, "C");
  neoui_kbd_reload();
  sync_t9_layout_from_config(1);
  XSetLocaleModifiers("");
  if (!(dpy = XOpenDisplay(NULL)))
    die("cannot open display");
  {
    int (*prev_err)(Display *, XErrorEvent *) = XSetErrorHandler(dmenu_xerror);
    if (prev_err && prev_err != dmenu_xerror)
      dmenu_xerror_prev = prev_err;
    int rev = 0, rerr = 0;
    if (!XQueryExtension(dpy, "RENDER", &dmenu_render_opcode, &rev, &rerr))
      dmenu_render_opcode = -1;
  }
  screen = DefaultScreen(dpy);
  root = RootWindow(dpy, screen);
  if (!embed || !(parentwin = strtol(embed, NULL, 0)))
    parentwin = root;
  if (!XGetWindowAttributes(dpy, parentwin, &wa))
    die("could not get embedding window attributes: 0x%lx", parentwin);
  drw = drw_create(dpy, screen, root, wa.width, wa.height);
  drw_set_rtl(drw, neoui_i18n_is_rtl(), neoui_i18n_locale());

  load_dmenu_xresources();

  if (!fonts[0]) {
    fonts[0] = defaultfonts[0];
    fonts[1] = defaultfonts[1];
  } else {
    fonts[1] = defaultfonts[1];
  }
  for (i = 0; i < SchemeLast; ++i) {
    if (!colors[i][ColBg])
      colors[i][ColBg] = strdup(defaultcolors[i][ColBg]);
    if (!colors[i][ColFg])
      colors[i][ColFg] = strdup(defaultcolors[i][ColFg]);
  }

  if (!drw_fontset_create(drw, fonts, 2))
    die("no fonts could be loaded.");

  lrpad = drw->fonts->h / 2;

  if (preload) {
    setup(0);
    prewarm_sxmo_caches();

    if (initial_builtin)
      open_builtin_menu(initial_builtin, 0);

    run_daemon_loop(fifo_fd, sock_fd);
    cleanup();
    return 0;
  }

  readstdin();
  setup(1);
  run_standalone();
  return 1;
}

static int
dmenu_plugin_init(const DwmHostApi *host)
{
  if (host && host->spawn_plugin)
    host->spawn_plugin("dmenu", "--preload");
  return 0;
}

static void
dmenu_plugin_cleanup(void)
{
  char buf[64] = "";
  if (read_first_line(DMENU_PID_PATH, buf, sizeof(buf))) {
    int pid = atoi(buf);
    if (pid > 1)
      kill((pid_t)pid, SIGTERM);
  }
  unlink(DMENU_PID_PATH);
  unlink(DMENU_LOCK_PATH);
  unlink(DMENU_FIFO_PATH);
  unlink(DMENU_SOCK_PATH);
  unlink(DMENU_ACTIVE_PATH);
}

const DwmPlugin dwm_plugin_entry = {
  .api_version = DWM_PLUGIN_API_VERSION,
  .name = "dmenu",
  .description = "Zero-lag Sxmo & DWM menu plugin",
  .init = dmenu_plugin_init,
  .cleanup = dmenu_plugin_cleanup,
  .on_softkey_chord = NULL,
  .on_idle_key = NULL,
  .on_global_key = NULL,
  .run_main = dmenu_run_main,
};

int
main(int argc, char *argv[])
{
  return dmenu_run_main(argc, argv);
}
