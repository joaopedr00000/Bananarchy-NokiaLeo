#ifndef BANANARCHY_ADAPTIVE_MENU_H
#define BANANARCHY_ADAPTIVE_MENU_H

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define ADAPTIVE_MAX_ENTRIES 256
#define ADAPTIVE_KEY_MAX     160
#define ADAPTIVE_PATH_MAX    512

enum {
  ADAPT_PIN_TOP = 0,
  ADAPT_NORMAL = 1,
  ADAPT_PIN_BOTTOM = 2
};

struct adaptive_item_meta {
  int pin_role;
  uint32_t use_count;
  int64_t last_used;
  int base_order;
  int match_tier;
};

struct adaptive_usage_entry {
  char title[ADAPTIVE_KEY_MAX];
  uint32_t use_count;
  int64_t last_used;
};

struct adaptive_usage_table {
  struct adaptive_usage_entry entries[ADAPTIVE_MAX_ENTRIES];
  size_t count;
  char cached_path[ADAPTIVE_PATH_MAX];
  int loaded;
  int has_stat;
  time_t mtime_sec;
  long mtime_nsec;
};

static struct adaptive_usage_table g_adaptive_table;

static inline uint32_t
adaptive_decode_utf8_cp(const char *s, size_t *out_len)
{
  const unsigned char *p = (const unsigned char *)s;
  if (!p || !p[0]) {
    if (out_len)
      *out_len = 0;
    return 0;
  }
  if (p[0] < 0x80) {
    if (out_len)
      *out_len = 1;
    return p[0];
  }
  if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
    if (out_len)
      *out_len = 2;
    return ((uint32_t)(p[0] & 0x1F) << 6) | (uint32_t)(p[1] & 0x3F);
  }
  if ((p[0] & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 &&
      (p[2] & 0xC0) == 0x80) {
    if (out_len)
      *out_len = 3;
    return ((uint32_t)(p[0] & 0x0F) << 12) |
           ((uint32_t)(p[1] & 0x3F) << 6) |
           (uint32_t)(p[2] & 0x3F);
  }
  if ((p[0] & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 &&
      (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) {
    if (out_len)
      *out_len = 4;
    return ((uint32_t)(p[0] & 0x07) << 18) |
           ((uint32_t)(p[1] & 0x3F) << 12) |
           ((uint32_t)(p[2] & 0x3F) << 6) |
           (uint32_t)(p[3] & 0x3F);
  }
  if (out_len)
    *out_len = 1;
  return p[0];
}

static inline uint32_t
adaptive_fold_cp(uint32_t cp)
{
  if (cp >= 'A' && cp <= 'Z')
    return cp + 32U;
  if ((cp >= 0xC0U && cp <= 0xD6U) || (cp >= 0xD8U && cp <= 0xDEU))
    return cp + 32U;
  if (cp == 0x178U)
    return 0xFFU;
  if (cp >= 0x100U && cp <= 0x137U && (cp & 1U) == 0U)
    return cp + 1U;
  if (cp >= 0x139U && cp <= 0x148U && (cp & 1U) == 1U)
    return cp + 1U;
  if (cp >= 0x14AU && cp <= 0x177U && (cp & 1U) == 0U)
    return cp + 1U;
  if (cp >= 0x179U && cp <= 0x17EU && (cp & 1U) == 1U)
    return cp + 1U;
  if (cp >= 0x410U && cp <= 0x42FU)
    return cp + 0x20U;
  if (cp >= 0x400U && cp <= 0x40FU)
    return cp + 0x50U;
  if (cp == 0x490U)
    return 0x491U;
  return cp;
}

static inline int
adaptive_utf8_casecmp_n(const char *a, const char *b, size_t b_bytes, int exact_len)
{
  const char *pa = a ? a : "";
  const char *pb = b ? b : "";
  const char *pb_end = exact_len ? (pb + strlen(pb)) : (pb + b_bytes);
  while (pb < pb_end && *pb && *pa) {
    size_t la = 0, lb = 0;
    uint32_t ca = adaptive_fold_cp(adaptive_decode_utf8_cp(pa, &la));
    uint32_t cb = adaptive_fold_cp(adaptive_decode_utf8_cp(pb, &lb));
    if (la == 0 || lb == 0 || pb + lb > pb_end)
      break;
    if (ca != cb)
      return (ca < cb) ? -1 : 1;
    pa += la;
    pb += lb;
  }
  if (pb < pb_end && *pb)
    return -1;
  if (exact_len && *pa)
    return 1;
  return 0;
}

static inline void
adaptive_extract_clean_title(const char *raw, char *out, size_t out_sz)
{
  if (!out || out_sz == 0)
    return;
  out[0] = '\0';
  if (!raw || !raw[0])
    return;

  const char *p = raw;
  while (*p == ' ' || *p == '\t')
    p++;

  /* Skip leading Nerd Font PUA / UI glyph prefix only when followed by space */
  size_t cplen = 0;
  uint32_t cp = adaptive_decode_utf8_cp(p, &cplen);
  if (cp >= 0x2000 && cplen > 0 && (p[cplen] == ' ' || p[cplen] == '\t')) {
    p += cplen;
    while (*p == ' ' || *p == '\t')
      p++;
  }

  size_t len = 0;
  while (*p && len + 1 < out_sz) {
    char c = *p++;
    if (c == '\t' || c == '\r' || c == '\n')
      c = ' ';
    out[len++] = c;
  }
  out[len] = '\0';

  /* Strip trailing spaces and dynamic toggle state icons (U+F204 / U+F205) */
  for (;;) {
    while (len > 0 && (out[len - 1] == ' ' || out[len - 1] == '\t'))
      out[--len] = '\0';
    if (len >= 3 &&
        (unsigned char)out[len - 3] == 0xEF &&
        (unsigned char)out[len - 2] == 0x88 &&
        ((unsigned char)out[len - 1] == 0x84 ||
         (unsigned char)out[len - 1] == 0x85)) {
      len -= 3;
      out[len] = '\0';
      continue;
    }
    break;
  }
}

static inline int
adaptive_classify_item(const char *text, const char *action)
{
  char clean[ADAPTIVE_KEY_MAX];
  adaptive_extract_clean_title(text ? text : "", clean, sizeof(clean));

  if (action && action[0]) {
    if (strcmp(action, "@plugin:callscreen") == 0 ||
        strcmp(action, "/usr/bin/sxmo_timer.sh stop") == 0 ||
        strcmp(action, "xalarm dismiss") == 0 ||
        strcmp(action, "xalarm snooze") == 0 ||
        strcmp(action, "xcalendar dismiss") == 0 ||
        strcmp(action, "@menu:notifications") == 0 ||
        strcmp(action, "@toggle:notif_clear_all") == 0 ||
        strcmp(action, "sxmo_notifs.sh menu") == 0) {
      return ADAPT_PIN_TOP;
    }
    if (strcmp(action, "@close") == 0 ||
        strcmp(action, "quit") == 0 ||
        strcmp(action, "@menu:sys") == 0 ||
        strcmp(action, "sxmo_appmenu.sh sys") == 0) {
      return ADAPT_PIN_BOTTOM;
    }
  }

  if (clean[0]) {
    if (strcmp(clean, "Incoming Call") == 0 ||
        strcmp(clean, "Call Screen") == 0 ||
        strcmp(clean, "Stop Alarm") == 0 ||
        strcmp(clean, "Snooze Alarm") == 0 ||
        strcmp(clean, "Dismiss Reminder") == 0 ||
        strcmp(clean, "Clear Notification") == 0 ||
        strncmp(clean, "Stop Timer", 10) == 0 ||
        strncmp(clean, "Cancel Timer", 12) == 0 ||
        strncmp(clean, "Notifications (", 15) == 0) {
      return ADAPT_PIN_TOP;
    }
    if (strcmp(clean, "Close Menu") == 0 ||
        strcmp(clean, "System Menu") == 0) {
      return ADAPT_PIN_BOTTOM;
    }
  }

  return ADAPT_NORMAL;
}

static inline void
adaptive_resolve_usage_path(char *out, size_t out_sz)
{
  if (!out || out_sz == 0)
    return;
  const char *override_path = getenv("BANANARCHY_MENU_USAGE_FILE");
  if (override_path && override_path[0]) {
    snprintf(out, out_sz, "%s", override_path);
    return;
  }
  if (access("/tmp/bananarchy_duress_mode", F_OK) == 0) {
    snprintf(out, out_sz,
             "/tmp/duress_home/.local/share/bananarchy/menu_usage.tsv");
    return;
  }
  const char *home = getenv("HOME");
  if (!home || !home[0])
    home = "/home/user";
  snprintf(out, out_sz, "%s/.local/share/bananarchy/menu_usage.tsv", home);
}

static inline void
adaptive_mkdir_parents(const char *file_path)
{
  char buf[ADAPTIVE_PATH_MAX];
  snprintf(buf, sizeof(buf), "%s", file_path);
  for (char *p = buf + 1; *p; p++) {
    if (*p == '/') {
      *p = '\0';
      (void)mkdir(buf, 0700);
      *p = '/';
    }
  }
}

static inline void
adaptive_ensure_loaded(const char *path)
{
  struct stat st;
  int have_stat = (stat(path, &st) == 0);

  if (g_adaptive_table.loaded &&
      strcmp(g_adaptive_table.cached_path, path) == 0) {
    if (!have_stat && !g_adaptive_table.has_stat)
      return;
    if (have_stat && g_adaptive_table.has_stat &&
        st.st_mtim.tv_sec == g_adaptive_table.mtime_sec &&
        st.st_mtim.tv_nsec == g_adaptive_table.mtime_nsec) {
      return;
    }
  }

  g_adaptive_table.count = 0;
  snprintf(g_adaptive_table.cached_path, sizeof(g_adaptive_table.cached_path),
           "%s", path);
  g_adaptive_table.loaded = 1;
  g_adaptive_table.has_stat = have_stat;
  g_adaptive_table.mtime_sec = have_stat ? st.st_mtim.tv_sec : 0;
  g_adaptive_table.mtime_nsec = have_stat ? st.st_mtim.tv_nsec : 0;

  if (!have_stat)
    return;

  FILE *fp = fopen(path, "r");
  if (!fp)
    return;

  char line[512];
  while (fgets(line, sizeof(line), fp)) {
    char *nl = strpbrk(line, "\r\n");
    if (nl)
      *nl = '\0';
    if (!line[0] || line[0] == '#')
      continue;

    char *t1 = strchr(line, '\t');
    if (!t1)
      continue;
    *t1 = '\0';
    char *t2 = strchr(t1 + 1, '\t');
    if (!t2)
      continue;
    *t2 = '\0';

    const char *title = line;
    if (!title[0])
      continue;

    char *end1 = NULL;
    unsigned long cnt_ul = strtoul(t1 + 1, &end1, 10);
    if (!end1 || *end1 != '\0' || cnt_ul == 0)
      continue;

    char *end2 = NULL;
    long long ts_ll = strtoll(t2 + 1, &end2, 10);
    if (!end2 || *end2 != '\0' || ts_ll < 0)
      continue;

    uint32_t cnt = (cnt_ul > 100000UL) ? 100000U : (uint32_t)cnt_ul;
    int64_t ts = (int64_t)ts_ll;

    size_t existing = g_adaptive_table.count;
    for (size_t i = 0; i < g_adaptive_table.count; i++) {
      if (strcmp(g_adaptive_table.entries[i].title, title) == 0) {
        existing = i;
        break;
      }
    }
    if (existing < g_adaptive_table.count) {
      if (cnt > g_adaptive_table.entries[existing].use_count)
        g_adaptive_table.entries[existing].use_count = cnt;
      if (ts > g_adaptive_table.entries[existing].last_used)
        g_adaptive_table.entries[existing].last_used = ts;
    } else if (g_adaptive_table.count < ADAPTIVE_MAX_ENTRIES) {
      struct adaptive_usage_entry *ent =
          &g_adaptive_table.entries[g_adaptive_table.count++];
      size_t tlen = strlen(title);
      if (tlen >= sizeof(ent->title))
        tlen = sizeof(ent->title) - 1;
      memcpy(ent->title, title, tlen);
      ent->title[tlen] = '\0';
      ent->use_count = cnt;
      ent->last_used = ts;
    }
  }
  fclose(fp);
}

static inline int
adaptive_save_table(const char *path)
{
  char tmp_path[ADAPTIVE_PATH_MAX + 16];
  adaptive_mkdir_parents(path);
  snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);

  int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0)
    return 0;

  FILE *fp = fdopen(fd, "w");
  if (!fp) {
    close(fd);
    unlink(tmp_path);
    return 0;
  }

  for (size_t i = 0; i < g_adaptive_table.count; i++) {
    const struct adaptive_usage_entry *ent = &g_adaptive_table.entries[i];
    if (ent->use_count == 0 || !ent->title[0])
      continue;
    fprintf(fp, "%s\t%u\t%lld\n", ent->title, (unsigned int)ent->use_count,
            (long long)ent->last_used);
  }
  if (ferror(fp) || fclose(fp) != 0) {
    unlink(tmp_path);
    return 0;
  }
  (void)chmod(tmp_path, 0600);
  if (rename(tmp_path, path) != 0) {
    unlink(tmp_path);
    return 0;
  }
  (void)chmod(path, 0600);

  struct stat st;
  if (stat(path, &st) == 0) {
    g_adaptive_table.has_stat = 1;
    g_adaptive_table.mtime_sec = st.st_mtim.tv_sec;
    g_adaptive_table.mtime_nsec = st.st_mtim.tv_nsec;
  }
  return 1;
}

static inline void
adaptive_lookup_usage_key(const char *canon_key, const char *fallback_label,
                          uint32_t *out_count, int64_t *out_last_used)
{
  char key_clean[ADAPTIVE_KEY_MAX] = "";
  char fb_clean[ADAPTIVE_KEY_MAX] = "";
  char path[ADAPTIVE_PATH_MAX];
  if (out_count)
    *out_count = 0;
  if (out_last_used)
    *out_last_used = 0;
  if (canon_key && canon_key[0])
    adaptive_extract_clean_title(canon_key, key_clean, sizeof(key_clean));
  if (fallback_label && fallback_label[0])
    adaptive_extract_clean_title(fallback_label, fb_clean, sizeof(fb_clean));
  if (!key_clean[0] && !fb_clean[0])
    return;

  adaptive_resolve_usage_path(path, sizeof(path));
  adaptive_ensure_loaded(path);

  if (key_clean[0]) {
    for (size_t i = 0; i < g_adaptive_table.count; i++) {
      if (strcmp(g_adaptive_table.entries[i].title, key_clean) == 0) {
        if (out_count)
          *out_count = g_adaptive_table.entries[i].use_count;
        if (out_last_used)
          *out_last_used = g_adaptive_table.entries[i].last_used;
        return;
      }
    }
  }
  if (fb_clean[0]) {
    for (size_t i = 0; i < g_adaptive_table.count; i++) {
      if (strcmp(g_adaptive_table.entries[i].title, fb_clean) == 0) {
        if (out_count)
          *out_count = g_adaptive_table.entries[i].use_count;
        if (out_last_used)
          *out_last_used = g_adaptive_table.entries[i].last_used;
        return;
      }
    }
  }
}

static inline void
adaptive_lookup_usage(const char *raw_text, uint32_t *out_count,
                      int64_t *out_last_used)
{
  adaptive_lookup_usage_key(NULL, raw_text, out_count, out_last_used);
}

static inline void
adaptive_record_usage_key(const char *canon_key, const char *fallback_label,
                          const char *action, int64_t now_sec)
{
  const char *classify_src = (canon_key && canon_key[0]) ? canon_key : fallback_label;
  if (adaptive_classify_item(classify_src, action) != ADAPT_NORMAL)
    return;
  if (fallback_label && fallback_label[0] &&
      adaptive_classify_item(fallback_label, action) != ADAPT_NORMAL)
    return;

  char clean[ADAPTIVE_KEY_MAX];
  adaptive_extract_clean_title(classify_src ? classify_src : "", clean, sizeof(clean));
  if (!clean[0])
    return;

  char path[ADAPTIVE_PATH_MAX];
  adaptive_resolve_usage_path(path, sizeof(path));
  adaptive_ensure_loaded(path);

  int64_t max_ts = 0;
  size_t match_idx = g_adaptive_table.count;
  for (size_t i = 0; i < g_adaptive_table.count; i++) {
    if (g_adaptive_table.entries[i].last_used > max_ts)
      max_ts = g_adaptive_table.entries[i].last_used;
    if (strcmp(g_adaptive_table.entries[i].title, clean) == 0)
      match_idx = i;
  }

  /* Guarantee strictly monotonic recency even on multiple opens per second */
  int64_t next_ts = (now_sec > max_ts) ? now_sec : (max_ts + 1);

  if (match_idx < g_adaptive_table.count) {
    struct adaptive_usage_entry *ent = &g_adaptive_table.entries[match_idx];
    ent->use_count += 1U;
    ent->last_used = next_ts;
    if (ent->use_count >= 10000U) {
      for (size_t i = 0; i < g_adaptive_table.count; i++) {
        g_adaptive_table.entries[i].use_count =
            (g_adaptive_table.entries[i].use_count + 1U) / 2U;
      }
    }
  } else {
    size_t dst_idx = g_adaptive_table.count;
    if (dst_idx < ADAPTIVE_MAX_ENTRIES) {
      g_adaptive_table.count++;
    } else {
      dst_idx = 0;
      for (size_t i = 1; i < g_adaptive_table.count; i++) {
        const struct adaptive_usage_entry *cand = &g_adaptive_table.entries[i];
        const struct adaptive_usage_entry *best =
            &g_adaptive_table.entries[dst_idx];
        if (cand->use_count < best->use_count ||
            (cand->use_count == best->use_count &&
             cand->last_used < best->last_used)) {
          dst_idx = i;
        }
      }
    }
    struct adaptive_usage_entry *ent = &g_adaptive_table.entries[dst_idx];
    snprintf(ent->title, sizeof(ent->title), "%s", clean);
    ent->use_count = 1U;
    ent->last_used = next_ts;
  }

  (void)adaptive_save_table(path);
}

static inline void
adaptive_record_usage(const char *text, const char *action, int64_t now_sec)
{
  adaptive_record_usage_key(NULL, text, action, now_sec);
}

static inline int
adaptive_cmp_meta(const struct adaptive_item_meta *a,
                  const struct adaptive_item_meta *b)
{
  if (a->pin_role != b->pin_role)
    return (a->pin_role < b->pin_role) ? -1 : 1;
  if (a->pin_role == ADAPT_NORMAL) {
    if (a->use_count != b->use_count)
      return (a->use_count > b->use_count) ? -1 : 1;
    if (a->last_used != b->last_used)
      return (a->last_used > b->last_used) ? -1 : 1;
  }
  if (a->base_order != b->base_order)
    return (a->base_order < b->base_order) ? -1 : 1;
  return 0;
}

static inline int
adaptive_match_tier(const char *raw_text, const char *full_query,
                    const char *first_tok, int case_insensitive)
{
  if (!full_query || !full_query[0] || !first_tok || !first_tok[0])
    return 0;

  char clean[ADAPTIVE_KEY_MAX];
  adaptive_extract_clean_title(raw_text ? raw_text : "", clean, sizeof(clean));
  if (!clean[0])
    return 3;

  if ((case_insensitive ? adaptive_utf8_casecmp_n(clean, full_query, 0, 1)
                        : strcmp(clean, full_query)) == 0) {
    return 0;
  }

  size_t tlen = strlen(first_tok);
  if ((case_insensitive ? adaptive_utf8_casecmp_n(clean, first_tok, tlen, 0)
                        : strncmp(clean, first_tok, tlen)) == 0) {
    return 1;
  }

  size_t clen = strlen(clean);
  for (size_t i = 1; i < clen; i++) {
    char prev_ch = clean[i - 1];
    if (prev_ch == ' ' || prev_ch == '(' || prev_ch == '/' || prev_ch == '-') {
      if ((case_insensitive
               ? adaptive_utf8_casecmp_n(clean + i, first_tok, tlen, 0)
               : (i + tlen <= clen && strncmp(clean + i, first_tok, tlen) == 0)) == 0) {
        return 2;
      }
    }
  }
  return 3;
}

static inline int
adaptive_cmp_search(const struct adaptive_item_meta *a,
                    const struct adaptive_item_meta *b)
{
  if (a->pin_role != b->pin_role)
    return (a->pin_role < b->pin_role) ? -1 : 1;
  if (a->pin_role == ADAPT_NORMAL) {
    if (a->use_count != b->use_count)
      return (a->use_count > b->use_count) ? -1 : 1;
    if (a->match_tier != b->match_tier)
      return (a->match_tier < b->match_tier) ? -1 : 1;
    if (a->last_used != b->last_used)
      return (a->last_used > b->last_used) ? -1 : 1;
  }
  if (a->base_order != b->base_order)
    return (a->base_order < b->base_order) ? -1 : 1;
  return 0;
}

#endif  /* BANANARCHY_ADAPTIVE_MENU_H */
