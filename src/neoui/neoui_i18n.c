/* SPDX-License-Identifier: GPL-2.0-only */
/* Native C11 GNU gettext (.mo/.po) localization & RTL engine for Bananarchy NeoUI.
 * Ported from libgemui's gemui_i18n.c with zero libintl dependency, plus
 * Bananarchy locale.conf auto-detection, UAX #9 first-strong text RTL detection,
 * and localized calendar/date formatting.
 */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "neoui.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef NEOUI_LOCALEDIR
#define NEOUI_LOCALEDIR "/usr/share/locale"
#endif

#define I18N_MAX_FILE_SIZE  (32u * 1024u * 1024u)
#define I18N_MAX_STRINGS    1000000u
#define I18N_MAX_PLURALS    64u
#define I18N_MAX_PO_FORMS   16
#define I18N_MAX_EXPR_DEPTH 64
#define I18N_MAX_FALLBACKS  64

typedef enum {
  I18N_CHARSET_UTF8 = 0,
  I18N_CHARSET_LATIN1 = 1,
  I18N_CHARSET_UNSUPPORTED = 2
} i18n_charset_t;

typedef struct {
  char *data;
  size_t len;
  size_t cap;
  bool oom;
} i18n_buf_t;

typedef struct {
  const char *key;      /* "msgid" or "msgctxt\x04msgid" */
  const char *trans;    /* NUL-separated plural forms */
  uint32_t trans_len;   /* bytes excluding trailing NUL */
  uint16_t num_plurals; /* >= 1 */
  uint32_t hash;        /* FNV-1a 32-bit hash of key */
} neo_msg_entry_t;

struct NeoCatalog {
  char *arena;
  size_t arena_size;
  neo_msg_entry_t *entries;
  size_t count;
  uint32_t *buckets;    /* 1-based index into entries[]; 0 = empty */
  size_t bucket_mask;
  char language[64];
  char *plural_expr;    /* NULL => default (n != 1) */
  unsigned long nplurals;
};

typedef struct {
  NeoCatalog *cat;
  bool owned;
} i18n_active_cat_t;

typedef struct {
  char locale[64];
  NeoCatalog *cat;
} i18n_embedded_t;

typedef struct {
  char name[64];
  char *localedir;      /* NULL => search global dirs */
  i18n_active_cat_t *active;
  size_t active_count;
  size_t active_cap;
  i18n_embedded_t *embedded;
  size_t embedded_count;
  size_t embedded_cap;
} i18n_domain_t;

typedef void (*neoui_i18n_hook_t)(void);
static neoui_i18n_hook_t g_change_hook = NULL;

void neoui_i18n_set_change_hook(neoui_i18n_hook_t cb) {
  g_change_hook = cb;
}

static void i18n_notify_change(void) {
  if (g_change_hook) {
    g_change_hook();
  }
}

/* -------------------------------------------------------------------------- */
/* String / Buffer / UTF-8 Helpers                                            */
/* -------------------------------------------------------------------------- */

static int i18n_tolower_ascii(unsigned char c) {
  if (c >= 'A' && c <= 'Z') return c + ('a' - 'A');
  return c;
}

static int i18n_strncasecmp(const char *a, const char *b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    unsigned char ca = (unsigned char)a[i];
    unsigned char cb = (unsigned char)b[i];
    int da = i18n_tolower_ascii(ca);
    int db = i18n_tolower_ascii(cb);
    if (da != db) return da - db;
    if (ca == '\0') return 0;
  }
  return 0;
}

static int i18n_strcasecmp(const char *a, const char *b) {
  while (*a && *b) {
    int da = i18n_tolower_ascii((unsigned char)*a);
    int db = i18n_tolower_ascii((unsigned char)*b);
    if (da != db) return da - db;
    a++;
    b++;
  }
  return i18n_tolower_ascii((unsigned char)*a) -
         i18n_tolower_ascii((unsigned char)*b);
}

static char *i18n_strndup(const char *s, size_t n) {
  if (!s) return NULL;
  char *out = (char *)malloc(n + 1);
  if (!out) return NULL;
  if (n > 0) memcpy(out, s, n);
  out[n] = '\0';
  return out;
}

static char *i18n_strdup(const char *s) {
  return s ? i18n_strndup(s, strlen(s)) : NULL;
}

static void i18n_copy_str(char *dst, size_t dst_sz, const char *src) {
  if (!dst || dst_sz == 0) return;
  if (!src) {
    dst[0] = '\0';
    return;
  }
  size_t n = strlen(src);
  if (n >= dst_sz) n = dst_sz - 1;
  if (n > 0) memcpy(dst, src, n);
  dst[n] = '\0';
}

static bool i18n_buf_reserve(i18n_buf_t *b, size_t extra) {
  if (b->oom) return false;
  if (extra > SIZE_MAX - b->len) {
    b->oom = true;
    return false;
  }
  size_t need = b->len + extra;
  if (need <= b->cap) return true;
  size_t ncap = b->cap ? b->cap : 64;
  while (ncap < need) {
    if (ncap > SIZE_MAX / 2) {
      ncap = need;
      break;
    }
    ncap *= 2;
  }
  char *ndata = (char *)realloc(b->data, ncap);
  if (!ndata) {
    b->oom = true;
    return false;
  }
  b->data = ndata;
  b->cap = ncap;
  return true;
}

static bool i18n_buf_push_byte(i18n_buf_t *b, char ch) {
  if (!i18n_buf_reserve(b, 1)) return false;
  b->data[b->len++] = ch;
  return true;
}

static bool i18n_buf_push_bytes(i18n_buf_t *b, const void *src, size_t n) {
  if (n == 0) return true;
  if (!i18n_buf_reserve(b, n)) return false;
  memcpy(b->data + b->len, src, n);
  b->len += n;
  return true;
}

static void i18n_buf_free(i18n_buf_t *b) {
  free(b->data);
  b->data = NULL;
  b->len = 0;
  b->cap = 0;
  b->oom = false;
}

static bool i18n_utf8_valid(const char *s, size_t len) {
  const unsigned char *p = (const unsigned char *)s;
  size_t i = 0;
  while (i < len) {
    unsigned char b0 = p[i];
    if (b0 <= 0x7Fu) {
      i++;
    } else if (b0 >= 0xC2u && b0 <= 0xDFu) {
      if (i + 1 >= len || (p[i + 1] & 0xC0u) != 0x80u) return false;
      i += 2;
    } else if (b0 == 0xE0u) {
      if (i + 2 >= len || p[i + 1] < 0xA0u || p[i + 1] > 0xBFu ||
          (p[i + 2] & 0xC0u) != 0x80u) {
        return false;
      }
      i += 3;
    } else if ((b0 >= 0xE1u && b0 <= 0xECu) || (b0 >= 0xEEu && b0 <= 0xEFu)) {
      if (i + 2 >= len || (p[i + 1] & 0xC0u) != 0x80u ||
          (p[i + 2] & 0xC0u) != 0x80u) {
        return false;
      }
      i += 3;
    } else if (b0 == 0xEDu) {
      if (i + 2 >= len || p[i + 1] < 0x80u || p[i + 1] > 0x9Fu ||
          (p[i + 2] & 0xC0u) != 0x80u) {
        return false;
      }
      i += 3;
    } else if (b0 == 0xF0u) {
      if (i + 3 >= len || p[i + 1] < 0x90u || p[i + 1] > 0xBFu ||
          (p[i + 2] & 0xC0u) != 0x80u || (p[i + 3] & 0xC0u) != 0x80u) {
        return false;
      }
      i += 4;
    } else if (b0 >= 0xF1u && b0 <= 0xF3u) {
      if (i + 3 >= len || (p[i + 1] & 0xC0u) != 0x80u ||
          (p[i + 2] & 0xC0u) != 0x80u || (p[i + 3] & 0xC0u) != 0x80u) {
        return false;
      }
      i += 4;
    } else if (b0 == 0xF4u) {
      if (i + 3 >= len || p[i + 1] < 0x80u || p[i + 1] > 0x8Fu ||
          (p[i + 2] & 0xC0u) != 0x80u || (p[i + 3] & 0xC0u) != 0x80u) {
        return false;
      }
      i += 4;
    } else {
      return false;
    }
  }
  return true;
}

static bool i18n_latin1_append_utf8(i18n_buf_t *dst, const uint8_t *src, size_t len) {
  for (size_t i = 0; i < len; i++) {
    uint8_t b = src[i];
    if (b < 0x80u) {
      if (!i18n_buf_push_byte(dst, (char)b)) return false;
    } else {
      if (!i18n_buf_push_byte(dst, (char)(0xC0u | (b >> 6)))) return false;
      if (!i18n_buf_push_byte(dst, (char)(0x80u | (b & 0x3Fu)))) return false;
    }
  }
  return true;
}

static uint32_t i18n_fnv1a_update(uint32_t h, const char *s) {
  const unsigned char *p = (const unsigned char *)s;
  while (*p) {
    h ^= (uint32_t)*p++;
    h *= 16777619u;
  }
  return h;
}

static uint32_t i18n_hash_key(const char *msgctxt, const char *msgid) {
  uint32_t h = 2166136261u;
  if (msgctxt && msgctxt[0]) {
    h = i18n_fnv1a_update(h, msgctxt);
    h ^= 0x04u;
    h *= 16777619u;
  }
  return i18n_fnv1a_update(h, msgid);
}

/* -------------------------------------------------------------------------- */
/* Plural Expression Parser & Safe Evaluator                                  */
/* -------------------------------------------------------------------------- */

typedef struct {
  const char *pos;
  unsigned long n;
  int depth;
  bool err;
} i18n_expr_parser_t;

static unsigned long i18n_expr_ternary(i18n_expr_parser_t *p, bool eval);

static void i18n_expr_skip_ws(i18n_expr_parser_t *p) {
  while (*p->pos == ' ' || *p->pos == '\t' || *p->pos == '\r' || *p->pos == '\n') {
    p->pos++;
  }
}

static unsigned long i18n_expr_primary(i18n_expr_parser_t *p, bool eval) {
  if (p->err || p->depth >= I18N_MAX_EXPR_DEPTH) {
    p->err = true;
    return 0;
  }
  i18n_expr_skip_ws(p);
  char ch = *p->pos;
  if (ch == '(') {
    p->pos++;
    p->depth++;
    unsigned long v = i18n_expr_ternary(p, eval);
    p->depth--;
    i18n_expr_skip_ws(p);
    if (*p->pos != ')') {
      p->err = true;
      return 0;
    }
    p->pos++;
    return v;
  }
  if (ch == 'n' && !isalnum((unsigned char)p->pos[1]) && p->pos[1] != '_') {
    p->pos++;
    return eval ? p->n : 0;
  }
  if (ch >= '0' && ch <= '9') {
    unsigned long v = 0;
    while (*p->pos >= '0' && *p->pos <= '9') {
      v = v * 10UL + (unsigned long)(*p->pos - '0');
      p->pos++;
    }
    if (isalpha((unsigned char)*p->pos) || *p->pos == '_') {
      p->err = true;
      return 0;
    }
    return eval ? v : 0;
  }
  p->err = true;
  return 0;
}

static unsigned long i18n_expr_unary(i18n_expr_parser_t *p, bool eval) {
  if (p->err || p->depth >= I18N_MAX_EXPR_DEPTH) {
    p->err = true;
    return 0;
  }
  i18n_expr_skip_ws(p);
  if (*p->pos == '!') {
    p->pos++;
    p->depth++;
    unsigned long v = i18n_expr_unary(p, eval);
    p->depth--;
    return eval ? (v == 0 ? 1UL : 0UL) : 0UL;
  }
  if (*p->pos == '+') {
    p->pos++;
    p->depth++;
    unsigned long v = i18n_expr_unary(p, eval);
    p->depth--;
    return v;
  }
  if (*p->pos == '-') {
    p->pos++;
    p->depth++;
    unsigned long v = i18n_expr_unary(p, eval);
    p->depth--;
    return eval ? (0UL - v) : 0UL;
  }
  return i18n_expr_primary(p, eval);
}

static unsigned long i18n_expr_mul(i18n_expr_parser_t *p, bool eval) {
  unsigned long lhs = i18n_expr_unary(p, eval);
  while (!p->err) {
    i18n_expr_skip_ws(p);
    char op = *p->pos;
    if (op != '*' && op != '/' && op != '%') break;
    p->pos++;
    unsigned long rhs = i18n_expr_unary(p, eval);
    if (p->err) return 0;
    if (eval) {
      if (op == '*') {
        lhs = lhs * rhs;
      } else if (rhs == 0) {
        p->err = true;
        return 0;
      } else if (op == '/') {
        lhs = lhs / rhs;
      } else {
        lhs = lhs % rhs;
      }
    }
  }
  return lhs;
}

static unsigned long i18n_expr_add(i18n_expr_parser_t *p, bool eval) {
  unsigned long lhs = i18n_expr_mul(p, eval);
  while (!p->err) {
    i18n_expr_skip_ws(p);
    char op = *p->pos;
    if (op != '+' && op != '-') break;
    p->pos++;
    unsigned long rhs = i18n_expr_mul(p, eval);
    if (p->err) return 0;
    if (eval) {
      lhs = (op == '+') ? (lhs + rhs) : (lhs - rhs);
    }
  }
  return lhs;
}

static unsigned long i18n_expr_rel(i18n_expr_parser_t *p, bool eval) {
  unsigned long lhs = i18n_expr_add(p, eval);
  while (!p->err) {
    i18n_expr_skip_ws(p);
    int op = 0;
    if (p->pos[0] == '<' && p->pos[1] == '=') {
      op = 1;
      p->pos += 2;
    } else if (p->pos[0] == '>' && p->pos[1] == '=') {
      op = 2;
      p->pos += 2;
    } else if (p->pos[0] == '<') {
      op = 3;
      p->pos += 1;
    } else if (p->pos[0] == '>') {
      op = 4;
      p->pos += 1;
    } else {
      break;
    }
    unsigned long rhs = i18n_expr_add(p, eval);
    if (p->err) return 0;
    if (eval) {
      if (op == 1) lhs = (lhs <= rhs) ? 1UL : 0UL;
      else if (op == 2) lhs = (lhs >= rhs) ? 1UL : 0UL;
      else if (op == 3) lhs = (lhs < rhs) ? 1UL : 0UL;
      else lhs = (lhs > rhs) ? 1UL : 0UL;
    }
  }
  return lhs;
}

static unsigned long i18n_expr_eq(i18n_expr_parser_t *p, bool eval) {
  unsigned long lhs = i18n_expr_rel(p, eval);
  while (!p->err) {
    i18n_expr_skip_ws(p);
    bool is_eq;
    if (p->pos[0] == '=' && p->pos[1] == '=') {
      is_eq = true;
      p->pos += 2;
    } else if (p->pos[0] == '!' && p->pos[1] == '=') {
      is_eq = false;
      p->pos += 2;
    } else {
      break;
    }
    unsigned long rhs = i18n_expr_rel(p, eval);
    if (p->err) return 0;
    if (eval) {
      lhs = is_eq ? (lhs == rhs ? 1UL : 0UL) : (lhs != rhs ? 1UL : 0UL);
    }
  }
  return lhs;
}

static unsigned long i18n_expr_and(i18n_expr_parser_t *p, bool eval) {
  unsigned long lhs = i18n_expr_eq(p, eval);
  while (!p->err) {
    i18n_expr_skip_ws(p);
    if (!(p->pos[0] == '&' && p->pos[1] == '&')) break;
    p->pos += 2;
    unsigned long rhs = i18n_expr_eq(p, eval && (lhs != 0));
    if (p->err) return 0;
    if (eval) {
      lhs = (lhs != 0 && rhs != 0) ? 1UL : 0UL;
    }
  }
  return lhs;
}

static unsigned long i18n_expr_or(i18n_expr_parser_t *p, bool eval) {
  unsigned long lhs = i18n_expr_and(p, eval);
  while (!p->err) {
    i18n_expr_skip_ws(p);
    if (!(p->pos[0] == '|' && p->pos[1] == '|')) break;
    p->pos += 2;
    unsigned long rhs = i18n_expr_and(p, eval && (lhs == 0));
    if (p->err) return 0;
    if (eval) {
      lhs = (lhs != 0 || rhs != 0) ? 1UL : 0UL;
    }
  }
  return lhs;
}

static unsigned long i18n_expr_ternary(i18n_expr_parser_t *p, bool eval) {
  if (p->err || p->depth >= I18N_MAX_EXPR_DEPTH) {
    p->err = true;
    return 0;
  }
  unsigned long cond = i18n_expr_or(p, eval);
  if (p->err) return 0;
  i18n_expr_skip_ws(p);
  if (*p->pos == '?') {
    p->pos++;
    p->depth++;
    unsigned long tval = i18n_expr_ternary(p, eval && (cond != 0));
    i18n_expr_skip_ws(p);
    if (*p->pos != ':') {
      p->depth--;
      p->err = true;
      return 0;
    }
    p->pos++;
    unsigned long fval = i18n_expr_ternary(p, eval && (cond == 0));
    p->depth--;
    if (p->err) return 0;
    return eval ? ((cond != 0) ? tval : fval) : 0UL;
  }
  return cond;
}

static bool i18n_eval_plural(const char *expr, unsigned long n, unsigned long *out) {
  if (!expr || !expr[0]) return false;
  i18n_expr_parser_t p = { .pos = expr, .n = n, .depth = 0, .err = false };
  unsigned long v = i18n_expr_ternary(&p, true);
  i18n_expr_skip_ws(&p);
  if (p.err || *p.pos != '\0') return false;
  if (out) *out = v;
  return true;
}

static bool i18n_validate_plural_expr(const char *expr) {
  if (!expr || !expr[0]) return false;
  i18n_expr_parser_t p = { .pos = expr, .n = 1, .depth = 0, .err = false };
  i18n_expr_ternary(&p, false);
  i18n_expr_skip_ws(&p);
  if (p.err || *p.pos != '\0') return false;
  unsigned long dummy = 0;
  if (!i18n_eval_plural(expr, 1UL, &dummy)) {
    i18n_expr_parser_t p0 = { .pos = expr, .n = 0, .depth = 0, .err = false };
    i18n_expr_ternary(&p0, true);
    if (p0.err) return false;
  }
  return true;
}

/* -------------------------------------------------------------------------- */
/* Header Metadata Parsing                                                    */
/* -------------------------------------------------------------------------- */

static i18n_charset_t i18n_parse_charset(const char *val) {
  const char *cs = val;
  while (*cs) {
    if (i18n_strncasecmp(cs, "charset=", 8) == 0) {
      cs += 8;
      while (*cs == ' ' || *cs == '\t' || *cs == '"') cs++;
      const char *end = cs;
      while (*end && *end != ';' && *end != ' ' && *end != '\t' &&
             *end != '\r' && *end != '\n' && *end != '"') {
        end++;
      }
      size_t len = (size_t)(end - cs);
      if (len == 0) return I18N_CHARSET_UTF8;
      if ((len == 5 && i18n_strncasecmp(cs, "utf-8", 5) == 0) ||
          (len == 4 && i18n_strncasecmp(cs, "utf8", 4) == 0) ||
          (len == 5 && i18n_strncasecmp(cs, "ascii", 5) == 0) ||
          (len == 8 && i18n_strncasecmp(cs, "us-ascii", 8) == 0)) {
        return I18N_CHARSET_UTF8;
      }
      if ((len == 10 && i18n_strncasecmp(cs, "iso-8859-1", 10) == 0) ||
          (len == 9 && i18n_strncasecmp(cs, "iso8859-1", 9) == 0) ||
          (len == 6 && i18n_strncasecmp(cs, "latin1", 6) == 0) ||
          (len == 7 && i18n_strncasecmp(cs, "latin-1", 7) == 0)) {
        return I18N_CHARSET_LATIN1;
      }
      return I18N_CHARSET_UNSUPPORTED;
    }
    cs++;
  }
  return I18N_CHARSET_UTF8;
}

static void i18n_parse_plural_forms_hdr(const char *val, NeoCatalog *cat) {
  unsigned long nplurals = 2;
  bool have_nplurals = false;
  char *expr = NULL;

  const char *p = val;
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == ';') p++;
    if (!*p) break;
    if (i18n_strncasecmp(p, "nplurals", 8) == 0) {
      const char *q = p + 8;
      while (*q == ' ' || *q == '\t') q++;
      if (*q == '=') {
        q++;
        while (*q == ' ' || *q == '\t') q++;
        if (*q >= '0' && *q <= '9') {
          unsigned long v = strtoul(q, NULL, 10);
          if (v >= 1 && v <= I18N_MAX_PLURALS) {
            nplurals = v;
            have_nplurals = true;
          }
        }
      }
    } else if (i18n_strncasecmp(p, "plural", 6) == 0) {
      const char *q = p + 6;
      while (*q == ' ' || *q == '\t') q++;
      if (*q == '=') {
        q++;
        while (*q == ' ' || *q == '\t') q++;
        const char *end = q;
        while (*end && *end != ';' && *end != '\r' && *end != '\n') end++;
        while (end > q && (end[-1] == ' ' || end[-1] == '\t')) end--;
        if (end > q) {
          free(expr);
          expr = i18n_strndup(q, (size_t)(end - q));
        }
      }
    }
    while (*p && *p != ';') p++;
  }

  if (expr && i18n_validate_plural_expr(expr)) {
    free(cat->plural_expr);
    cat->plural_expr = expr;
    cat->nplurals = have_nplurals ? nplurals : 2;
  } else {
    free(expr);
    if (have_nplurals && !cat->plural_expr) {
      if (nplurals == 1) {
        cat->plural_expr = i18n_strdup("0");
        cat->nplurals = 1;
      } else {
        cat->nplurals = 2;
      }
    }
  }
}

static i18n_charset_t i18n_parse_header_str(const char *hdr, NeoCatalog *cat) {
  i18n_charset_t cs = I18N_CHARSET_UTF8;
  if (!hdr || !hdr[0]) return cs;

  const char *p = hdr;
  while (*p) {
    const char *line = p;
    while (*p && *p != '\n') p++;
    size_t len = (size_t)(p - line);
    if (*p == '\n') p++;
    while (len > 0 && line[len - 1] == '\r') len--;
    if (len == 0) continue;

    i18n_buf_t folded = {0};
    i18n_buf_push_bytes(&folded, line, len);
    while (*p == ' ' || *p == '\t') {
      const char *cl = p;
      while (*p && *p != '\n') p++;
      size_t clen = (size_t)(p - cl);
      if (*p == '\n') p++;
      while (clen > 0 && cl[clen - 1] == '\r') clen--;
      i18n_buf_push_byte(&folded, ' ');
      i18n_buf_push_bytes(&folded, cl, clen);
    }
    i18n_buf_push_byte(&folded, '\0');
    if (folded.oom || !folded.data) {
      i18n_buf_free(&folded);
      continue;
    }

    const char *f = folded.data;
    if (i18n_strncasecmp(f, "Content-Type:", 13) == 0) {
      i18n_charset_t parsed = i18n_parse_charset(f + 13);
      if (parsed != I18N_CHARSET_UTF8) cs = parsed;
    } else if (i18n_strncasecmp(f, "Language:", 9) == 0) {
      const char *v = f + 9;
      while (*v == ' ' || *v == '\t') v++;
      size_t vlen = strlen(v);
      while (vlen > 0 && (v[vlen - 1] == ' ' || v[vlen - 1] == '\t')) vlen--;
      if (vlen >= sizeof(cat->language)) vlen = sizeof(cat->language) - 1;
      memcpy(cat->language, v, vlen);
      cat->language[vlen] = '\0';
    } else if (i18n_strncasecmp(f, "Plural-Forms:", 13) == 0) {
      i18n_parse_plural_forms_hdr(f + 13, cat);
    }
    i18n_buf_free(&folded);
  }
  return cs;
}

/* -------------------------------------------------------------------------- */
/* Catalog Hash Table & Lookup                                                */
/* -------------------------------------------------------------------------- */

static bool i18n_key_eq(const char *entry_key, const char *msgctxt, const char *msgid) {
  if (msgctxt && msgctxt[0]) {
    size_t clen = strlen(msgctxt);
    if (strncmp(entry_key, msgctxt, clen) != 0) return false;
    if (entry_key[clen] != '\x04') return false;
    return strcmp(entry_key + clen + 1, msgid) == 0;
  }
  return strcmp(entry_key, msgid) == 0;
}

static bool i18n_catalog_build_hash(NeoCatalog *cat) {
  if (cat->count == 0) return true;
  if (cat->count > SIZE_MAX / 4) return false;
  size_t cap = 16;
  while (cap < cat->count * 2) cap *= 2;

  uint32_t *buckets = (uint32_t *)calloc(cap, sizeof(uint32_t));
  if (!buckets) return false;
  size_t mask = cap - 1;

  for (size_t i = 0; i < cat->count; i++) {
    neo_msg_entry_t *e = &cat->entries[i];
    e->hash = i18n_hash_key(NULL, e->key);
    size_t slot = (size_t)e->hash & mask;
    while (buckets[slot] != 0) {
      uint32_t prev_idx = buckets[slot] - 1;
      if (cat->entries[prev_idx].hash == e->hash &&
          strcmp(cat->entries[prev_idx].key, e->key) == 0) {
        break;
      }
      slot = (slot + 1) & mask;
    }
    buckets[slot] = (uint32_t)(i + 1);
  }

  free(cat->buckets);
  cat->buckets = buckets;
  cat->bucket_mask = mask;
  return true;
}

static const neo_msg_entry_t *i18n_catalog_find(const NeoCatalog *cat,
                                                const char *msgctxt,
                                                const char *msgid) {
  if (!cat || !cat->buckets || cat->count == 0 || !msgid) return NULL;
  uint32_t h = i18n_hash_key(msgctxt, msgid);
  size_t slot = (size_t)h & cat->bucket_mask;
  while (cat->buckets[slot] != 0) {
    uint32_t idx = cat->buckets[slot] - 1;
    const neo_msg_entry_t *e = &cat->entries[idx];
    if (e->hash == h && i18n_key_eq(e->key, msgctxt, msgid)) {
      return e;
    }
    slot = (slot + 1) & cat->bucket_mask;
  }
  return NULL;
}

static const char *i18n_catalog_pick_plural(const NeoCatalog *cat,
                                            const neo_msg_entry_t *e,
                                            unsigned long n) {
  if (!e || !e->trans || e->trans_len == 0) return NULL;
  unsigned long idx = 0;
  if (cat->plural_expr) {
    if (!i18n_eval_plural(cat->plural_expr, n, &idx)) idx = 0;
  } else {
    idx = (n != 1UL) ? 1UL : 0UL;
  }
  if (idx >= cat->nplurals) idx = 0;
  if (idx >= e->num_plurals) idx = (unsigned long)(e->num_plurals - 1);

  const char *p = e->trans;
  const char *end = e->trans + e->trans_len;
  for (unsigned long form = 0; form < idx && p < end; form++) {
    size_t slen = strlen(p);
    p += slen + 1;
  }
  if (p < end && p[0] != '\0') return p;
  if (e->trans[0] != '\0') return e->trans;
  return NULL;
}

/* -------------------------------------------------------------------------- */
/* Binary .mo Loader                                                          */
/* -------------------------------------------------------------------------- */

static uint32_t i18n_read_u32(const uint8_t *p, bool le) {
  if (le) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
  }
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static bool i18n_bytes_all_nul(const uint8_t *p, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (p[i] != 0) return false;
  }
  return true;
}

static uint16_t i18n_count_plurals(const char *s, size_t len) {
  uint16_t cnt = 1;
  for (size_t i = 0; i < len; i++) {
    if (s[i] == '\0' && cnt < UINT16_MAX) cnt++;
  }
  return cnt;
}

NeoCatalog *neoui_catalog_load_mo(const void *data, size_t size) {
  if (!data || size < 28 || size > I18N_MAX_FILE_SIZE) return NULL;
  const uint8_t *bytes = (const uint8_t *)data;

  uint32_t magic_le = i18n_read_u32(bytes, true);
  bool le;
  if (magic_le == 0x950412deu) {
    le = true;
  } else if (magic_le == 0xde120495u) {
    le = false;
  } else {
    return NULL;
  }

  uint32_t rev = i18n_read_u32(bytes + 4, le);
  if ((rev >> 16) > 1u) return NULL;

  uint32_t num_strings = i18n_read_u32(bytes + 8, le);
  uint32_t orig_tab_off = i18n_read_u32(bytes + 12, le);
  uint32_t trans_tab_off = i18n_read_u32(bytes + 16, le);

  if (num_strings > I18N_MAX_STRINGS) return NULL;
  if ((uint64_t)orig_tab_off + (uint64_t)num_strings * 8ULL > (uint64_t)size) return NULL;
  if ((uint64_t)trans_tab_off + (uint64_t)num_strings * 8ULL > (uint64_t)size) return NULL;

  NeoCatalog *cat = (NeoCatalog *)calloc(1, sizeof(*cat));
  if (!cat) return NULL;
  cat->nplurals = 2;

  i18n_charset_t charset = I18N_CHARSET_UTF8;
  bool found_header = false;
  size_t usable = 0;

  for (uint32_t i = 0; i < num_strings; i++) {
    uint32_t olen = i18n_read_u32(bytes + orig_tab_off + i * 8u, le);
    uint32_t ooff = i18n_read_u32(bytes + orig_tab_off + i * 8u + 4u, le);
    uint32_t tlen = i18n_read_u32(bytes + trans_tab_off + i * 8u, le);
    uint32_t toff = i18n_read_u32(bytes + trans_tab_off + i * 8u + 4u, le);

    if ((uint64_t)ooff + (uint64_t)olen >= (uint64_t)size || bytes[ooff + olen] != '\0') {
      neoui_catalog_free(cat);
      return NULL;
    }
    if ((uint64_t)toff + (uint64_t)tlen >= (uint64_t)size || bytes[toff + tlen] != '\0') {
      neoui_catalog_free(cat);
      return NULL;
    }

    if (olen == 0) {
      if (!found_header) {
        found_header = true;
        charset = i18n_parse_header_str((const char *)(bytes + toff), cat);
      }
      continue;
    }
    if (bytes[ooff] == '\0' || tlen == 0 || i18n_bytes_all_nul(bytes + toff, tlen)) {
      continue;
    }
    usable++;
  }

  if (charset == I18N_CHARSET_UNSUPPORTED) {
    neoui_catalog_free(cat);
    return NULL;
  }

  if (usable == 0) {
    return cat;
  }

  cat->entries = (neo_msg_entry_t *)calloc(usable, sizeof(neo_msg_entry_t));
  if (!cat->entries) {
    neoui_catalog_free(cat);
    return NULL;
  }

  if (charset == I18N_CHARSET_UTF8) {
    cat->arena = (char *)malloc(size);
    if (!cat->arena) {
      neoui_catalog_free(cat);
      return NULL;
    }
    memcpy(cat->arena, bytes, size);
    cat->arena_size = size;

    size_t idx = 0;
    for (uint32_t i = 0; i < num_strings; i++) {
      uint32_t olen = i18n_read_u32(bytes + orig_tab_off + i * 8u, le);
      uint32_t ooff = i18n_read_u32(bytes + orig_tab_off + i * 8u + 4u, le);
      uint32_t tlen = i18n_read_u32(bytes + trans_tab_off + i * 8u, le);
      uint32_t toff = i18n_read_u32(bytes + trans_tab_off + i * 8u + 4u, le);
      if (olen == 0 || bytes[ooff] == '\0' || tlen == 0 ||
          i18n_bytes_all_nul(bytes + toff, tlen)) {
        continue;
      }
      if (!i18n_utf8_valid(cat->arena + ooff, olen) ||
          !i18n_utf8_valid(cat->arena + toff, tlen)) {
        neoui_catalog_free(cat);
        return NULL;
      }
      cat->entries[idx].key = cat->arena + ooff;
      cat->entries[idx].trans = cat->arena + toff;
      cat->entries[idx].trans_len = tlen;
      cat->entries[idx].num_plurals = i18n_count_plurals(cat->arena + toff, tlen);
      idx++;
    }
    cat->count = idx;
  } else {
    i18n_buf_t arena = {0};
    size_t *key_offs = (size_t *)malloc(usable * sizeof(size_t));
    size_t *trans_offs = (size_t *)malloc(usable * sizeof(size_t));
    if (!key_offs || !trans_offs) {
      free(key_offs);
      free(trans_offs);
      neoui_catalog_free(cat);
      return NULL;
    }

    size_t idx = 0;
    for (uint32_t i = 0; i < num_strings; i++) {
      uint32_t olen = i18n_read_u32(bytes + orig_tab_off + i * 8u, le);
      uint32_t ooff = i18n_read_u32(bytes + orig_tab_off + i * 8u + 4u, le);
      uint32_t tlen = i18n_read_u32(bytes + trans_tab_off + i * 8u, le);
      uint32_t toff = i18n_read_u32(bytes + trans_tab_off + i * 8u + 4u, le);
      if (olen == 0 || bytes[ooff] == '\0' || tlen == 0 ||
          i18n_bytes_all_nul(bytes + toff, tlen)) {
        continue;
      }
      key_offs[idx] = arena.len;
      i18n_latin1_append_utf8(&arena, bytes + ooff, olen);
      i18n_buf_push_byte(&arena, '\0');

      trans_offs[idx] = arena.len;
      size_t tstart = arena.len;
      i18n_latin1_append_utf8(&arena, bytes + toff, tlen);
      size_t new_tlen = arena.len - tstart;
      i18n_buf_push_byte(&arena, '\0');

      if (arena.oom || new_tlen > UINT32_MAX) {
        i18n_buf_free(&arena);
        free(key_offs);
        free(trans_offs);
        neoui_catalog_free(cat);
        return NULL;
      }
      cat->entries[idx].trans_len = (uint32_t)new_tlen;
      cat->entries[idx].num_plurals = i18n_count_plurals(arena.data + tstart, new_tlen);
      idx++;
    }
    cat->arena = arena.data;
    cat->arena_size = arena.len;
    cat->count = idx;
    for (size_t i = 0; i < idx; i++) {
      cat->entries[i].key = cat->arena + key_offs[i];
      cat->entries[i].trans = cat->arena + trans_offs[i];
    }
    free(key_offs);
    free(trans_offs);
  }

  if (!i18n_catalog_build_hash(cat)) {
    neoui_catalog_free(cat);
    return NULL;
  }
  return cat;
}

/* -------------------------------------------------------------------------- */
/* Plain-Text .po Loader                                                      */
/* -------------------------------------------------------------------------- */

typedef enum {
  PO_FIELD_NONE = 0,
  PO_FIELD_MSGCTXT,
  PO_FIELD_MSGID,
  PO_FIELD_MSGID_PLURAL,
  PO_FIELD_MSGSTR,
  PO_FIELD_MSGSTR_PLURAL
} po_field_t;

typedef struct {
  i18n_buf_t msgctxt;
  i18n_buf_t msgid;
  i18n_buf_t msgid_plural;
  i18n_buf_t msgstr;
  i18n_buf_t msgstr_forms[I18N_MAX_PO_FORMS];
  bool has_msgctxt;
  bool has_msgid;
  bool has_msgid_plural;
  bool has_msgstr;
  bool is_plural;
  bool fuzzy;
  int active_plural_idx;
  po_field_t active_field;
} po_entry_t;

typedef struct {
  size_t key_off;
  size_t key_len;
  size_t trans_off;
  uint32_t trans_len;
  uint16_t num_plurals;
} po_raw_item_t;

static void po_entry_reset(po_entry_t *e) {
  e->msgctxt.len = 0;
  e->msgid.len = 0;
  e->msgid_plural.len = 0;
  e->msgstr.len = 0;
  for (int i = 0; i < I18N_MAX_PO_FORMS; i++) {
    e->msgstr_forms[i].len = 0;
  }
  e->has_msgctxt = false;
  e->has_msgid = false;
  e->has_msgid_plural = false;
  e->has_msgstr = false;
  e->is_plural = false;
  e->fuzzy = false;
  e->active_plural_idx = 0;
  e->active_field = PO_FIELD_NONE;
}

static void po_entry_free(po_entry_t *e) {
  i18n_buf_free(&e->msgctxt);
  i18n_buf_free(&e->msgid);
  i18n_buf_free(&e->msgid_plural);
  i18n_buf_free(&e->msgstr);
  for (int i = 0; i < I18N_MAX_PO_FORMS; i++) {
    i18n_buf_free(&e->msgstr_forms[i]);
  }
}

static bool po_has_fuzzy_flag(const char *s, size_t len) {
  for (size_t i = 0; i + 5 <= len; i++) {
    if (memcmp(s + i, "fuzzy", 5) == 0) {
      bool left_ok = (i == 0) || s[i - 1] == ',' || s[i - 1] == ' ' || s[i - 1] == '\t';
      bool right_ok = (i + 5 == len) || s[i + 5] == ',' || s[i + 5] == ' ' ||
                      s[i + 5] == '\t' || s[i + 5] == '\r' || s[i + 5] == '\n';
      if (left_ok && right_ok) return true;
    }
  }
  return false;
}

static int po_hex_digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static bool po_parse_quoted(const char **pp, const char *end, i18n_buf_t *dst) {
  const char *p = *pp;
  while (p < end && (*p == ' ' || *p == '\t')) p++;
  if (p >= end || *p != '"') return false;
  p++;

  while (p < end && *p != '"') {
    char c = *p++;
    if (c == '\n' || c == '\r') return false;
    if (c == '\\') {
      if (p >= end) return false;
      char esc = *p++;
      switch (esc) {
        case 'n':  c = '\n'; break;
        case 'r':  c = '\r'; break;
        case 't':  c = '\t'; break;
        case '"':  c = '"'; break;
        case '\\': c = '\\'; break;
        case 'a':  c = '\a'; break;
        case 'b':  c = '\b'; break;
        case 'f':  c = '\f'; break;
        case 'v':  c = '\v'; break;
        case '\'': c = '\''; break;
        case '?':  c = '?'; break;
        case 'x': {
          if (p >= end) return false;
          int d1 = po_hex_digit(*p);
          if (d1 < 0) return false;
          p++;
          int val = d1;
          if (p < end) {
            int d2 = po_hex_digit(*p);
            if (d2 >= 0) {
              val = (val << 4) | d2;
              p++;
            }
          }
          c = (char)(unsigned char)val;
          break;
        }
        default:
          if (esc >= '0' && esc <= '7') {
            int val = esc - '0';
            for (int k = 0; k < 2 && p < end && *p >= '0' && *p <= '7'; k++) {
              val = (val << 3) | (*p - '0');
              p++;
            }
            c = (char)(unsigned char)(val & 0xFF);
          } else {
            return false;
          }
          break;
      }
    }
    if (!i18n_buf_push_byte(dst, c)) return false;
  }
  if (p >= end || *p != '"') return false;
  p++;
  while (p < end && (*p == ' ' || *p == '\t' || *p == '\r')) p++;
  if (p < end && *p == '#') {
    while (p < end && *p != '\n') p++;
  }
  if (p < end && *p != '\n') return false;
  *pp = p;
  return true;
}

static bool po_flush_entry(po_entry_t *e, NeoCatalog *cat,
                           i18n_charset_t *charset, bool *found_header,
                           i18n_buf_t *raw_arena,
                           po_raw_item_t **items, size_t *item_count, size_t *item_cap) {
  if (!e->has_msgid) {
    if (e->has_msgctxt || e->has_msgid_plural || e->has_msgstr || e->is_plural) {
      return false;
    }
    po_entry_reset(e);
    return true;
  }
  if (!e->has_msgstr && !e->is_plural) {
    return false;
  }

  if (e->msgid.len == 0 && !e->has_msgctxt && !e->has_msgid_plural && !e->is_plural) {
    if (!*found_header && e->msgstr.len > 0) {
      *found_header = true;
      if (i18n_buf_push_byte(&e->msgstr, '\0')) {
        *charset = i18n_parse_header_str(e->msgstr.data, cat);
      }
    }
    po_entry_reset(e);
    return true;
  }

  if (e->fuzzy || e->msgid.len == 0) {
    po_entry_reset(e);
    return true;
  }

  bool has_trans = false;
  int max_form = -1;
  if (!e->is_plural) {
    has_trans = (e->msgstr.len > 0);
  } else {
    for (int i = 0; i < I18N_MAX_PO_FORMS; i++) {
      if (e->msgstr_forms[i].len > 0) {
        has_trans = true;
        max_form = i;
      }
    }
  }
  if (!has_trans) {
    po_entry_reset(e);
    return true;
  }

  if (*item_count == *item_cap) {
    size_t ncap = *item_cap ? (*item_cap * 2) : 64;
    po_raw_item_t *grown = (po_raw_item_t *)realloc(*items, ncap * sizeof(po_raw_item_t));
    if (!grown) return false;
    *items = grown;
    *item_cap = ncap;
  }

  size_t key_off = raw_arena->len;
  if (e->has_msgctxt && e->msgctxt.len > 0) {
    i18n_buf_push_bytes(raw_arena, e->msgctxt.data, e->msgctxt.len);
    i18n_buf_push_byte(raw_arena, '\x04');
  }
  i18n_buf_push_bytes(raw_arena, e->msgid.data, e->msgid.len);
  size_t key_len = raw_arena->len - key_off;
  i18n_buf_push_byte(raw_arena, '\0');

  size_t trans_off = raw_arena->len;
  uint16_t num_plurals = 1;
  if (!e->is_plural) {
    i18n_buf_push_bytes(raw_arena, e->msgstr.data, e->msgstr.len);
  } else {
    num_plurals = (uint16_t)(max_form + 1);
    for (int i = 0; i <= max_form; i++) {
      if (i > 0) i18n_buf_push_byte(raw_arena, '\0');
      i18n_buf_push_bytes(raw_arena, e->msgstr_forms[i].data, e->msgstr_forms[i].len);
    }
  }
  size_t trans_len = raw_arena->len - trans_off;
  i18n_buf_push_byte(raw_arena, '\0');

  if (raw_arena->oom || trans_len > UINT32_MAX) return false;

  po_raw_item_t *it = &(*items)[(*item_count)++];
  it->key_off = key_off;
  it->key_len = key_len;
  it->trans_off = trans_off;
  it->trans_len = (uint32_t)trans_len;
  it->num_plurals = num_plurals;

  po_entry_reset(e);
  return true;
}

static bool po_kw_match(const char *p, const char *end, const char *kw, size_t kwlen) {
  if ((size_t)(end - p) < kwlen) return false;
  if (memcmp(p, kw, kwlen) != 0) return false;
  if (p + kwlen == end) return true;
  char next = p[kwlen];
  return next == ' ' || next == '\t' || next == '"';
}

NeoCatalog *neoui_catalog_load_po(const char *data, size_t size) {
  if (!data || size > I18N_MAX_FILE_SIZE) return NULL;
  if (size > 0 && memchr(data, '\0', size) != NULL) return NULL;

  const char *p = data;
  const char *end = data + size;
  if (size >= 3 && (unsigned char)p[0] == 0xEFu &&
      (unsigned char)p[1] == 0xBBu && (unsigned char)p[2] == 0xBFu) {
    p += 3;
  }

  NeoCatalog *cat = (NeoCatalog *)calloc(1, sizeof(*cat));
  if (!cat) return NULL;
  cat->nplurals = 2;

  i18n_charset_t charset = I18N_CHARSET_UTF8;
  bool found_header = false;
  po_entry_t cur;
  memset(&cur, 0, sizeof(cur));
  i18n_buf_t raw_arena = {0};
  po_raw_item_t *items = NULL;
  size_t item_count = 0, item_cap = 0;
  bool ok = true;

  while (p < end && ok) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    if (p >= end) break;

    if (*p == '#') {
      if (cur.has_msgstr || cur.is_plural) {
        if (!po_flush_entry(&cur, cat, &charset, &found_header,
                            &raw_arena, &items, &item_count, &item_cap)) {
          ok = false;
          break;
        }
      }
      const char *line = p;
      while (p < end && *p != '\n') p++;
      size_t llen = (size_t)(p - line);
      if (llen >= 2 && line[1] == ',') {
        if (po_has_fuzzy_flag(line + 2, llen - 2)) {
          cur.fuzzy = true;
        }
      }
      if (p < end && *p == '\n') p++;
      continue;
    }

    if (*p == '"') {
      i18n_buf_t *target = NULL;
      switch (cur.active_field) {
        case PO_FIELD_MSGCTXT:       target = &cur.msgctxt; break;
        case PO_FIELD_MSGID:         target = &cur.msgid; break;
        case PO_FIELD_MSGID_PLURAL:  target = &cur.msgid_plural; break;
        case PO_FIELD_MSGSTR:        target = &cur.msgstr; break;
        case PO_FIELD_MSGSTR_PLURAL: target = &cur.msgstr_forms[cur.active_plural_idx]; break;
        default: break;
      }
      if (!target || !po_parse_quoted(&p, end, target)) {
        ok = false;
        break;
      }
      continue;
    }

    if (po_kw_match(p, end, "msgctxt", 7)) {
      if (cur.has_msgctxt || cur.has_msgid || cur.has_msgid_plural ||
          cur.has_msgstr || cur.is_plural) {
        if (!po_flush_entry(&cur, cat, &charset, &found_header,
                            &raw_arena, &items, &item_count, &item_cap)) {
          ok = false;
          break;
        }
      }
      p += 7;
      cur.has_msgctxt = true;
      cur.active_field = PO_FIELD_MSGCTXT;
      if (!po_parse_quoted(&p, end, &cur.msgctxt)) {
        ok = false;
        break;
      }
    } else if (po_kw_match(p, end, "msgid_plural", 12)) {
      if (!cur.has_msgid || cur.has_msgid_plural || cur.has_msgstr || cur.is_plural) {
        ok = false;
        break;
      }
      p += 12;
      cur.has_msgid_plural = true;
      cur.active_field = PO_FIELD_MSGID_PLURAL;
      if (!po_parse_quoted(&p, end, &cur.msgid_plural)) {
        ok = false;
        break;
      }
    } else if (po_kw_match(p, end, "msgid", 5)) {
      if (cur.has_msgid || cur.has_msgid_plural || cur.has_msgstr || cur.is_plural) {
        if (!po_flush_entry(&cur, cat, &charset, &found_header,
                            &raw_arena, &items, &item_count, &item_cap)) {
          ok = false;
          break;
        }
      }
      p += 5;
      cur.has_msgid = true;
      cur.active_field = PO_FIELD_MSGID;
      if (!po_parse_quoted(&p, end, &cur.msgid)) {
        ok = false;
        break;
      }
    } else if ((size_t)(end - p) >= 8 && memcmp(p, "msgstr[", 7) == 0) {
      if (!cur.has_msgid || cur.has_msgstr) {
        ok = false;
        break;
      }
      p += 7;
      if (p >= end || *p < '0' || *p > '9') {
        ok = false;
        break;
      }
      int idx = 0;
      while (p < end && *p >= '0' && *p <= '9') {
        idx = idx * 10 + (*p - '0');
        if (idx >= I18N_MAX_PO_FORMS) {
          ok = false;
          break;
        }
        p++;
      }
      if (!ok || p >= end || *p != ']') {
        ok = false;
        break;
      }
      p++;
      if (p < end && *p != ' ' && *p != '\t' && *p != '"') {
        ok = false;
        break;
      }
      cur.is_plural = true;
      cur.active_plural_idx = idx;
      cur.active_field = PO_FIELD_MSGSTR_PLURAL;
      if (!po_parse_quoted(&p, end, &cur.msgstr_forms[idx])) {
        ok = false;
        break;
      }
    } else if (po_kw_match(p, end, "msgstr", 6)) {
      if (!cur.has_msgid || cur.has_msgstr || cur.is_plural) {
        ok = false;
        break;
      }
      p += 6;
      cur.has_msgstr = true;
      cur.active_field = PO_FIELD_MSGSTR;
      if (!po_parse_quoted(&p, end, &cur.msgstr)) {
        ok = false;
        break;
      }
    } else {
      ok = false;
      break;
    }
  }

  if (ok) {
    ok = po_flush_entry(&cur, cat, &charset, &found_header,
                        &raw_arena, &items, &item_count, &item_cap);
  }
  po_entry_free(&cur);

  if (!ok || charset == I18N_CHARSET_UNSUPPORTED) {
    free(items);
    i18n_buf_free(&raw_arena);
    neoui_catalog_free(cat);
    return NULL;
  }

  if (item_count == 0) {
    free(items);
    i18n_buf_free(&raw_arena);
    return cat;
  }

  cat->entries = (neo_msg_entry_t *)calloc(item_count, sizeof(neo_msg_entry_t));
  if (!cat->entries) {
    free(items);
    i18n_buf_free(&raw_arena);
    neoui_catalog_free(cat);
    return NULL;
  }

  if (charset == I18N_CHARSET_UTF8) {
    for (size_t i = 0; i < item_count; i++) {
      if (!i18n_utf8_valid(raw_arena.data + items[i].key_off, items[i].key_len) ||
          !i18n_utf8_valid(raw_arena.data + items[i].trans_off, items[i].trans_len)) {
        free(items);
        i18n_buf_free(&raw_arena);
        neoui_catalog_free(cat);
        return NULL;
      }
    }
    cat->arena = raw_arena.data;
    cat->arena_size = raw_arena.len;
    cat->count = item_count;
    for (size_t i = 0; i < item_count; i++) {
      cat->entries[i].key = cat->arena + items[i].key_off;
      cat->entries[i].trans = cat->arena + items[i].trans_off;
      cat->entries[i].trans_len = items[i].trans_len;
      cat->entries[i].num_plurals = items[i].num_plurals;
    }
  } else {
    i18n_buf_t utf8_arena = {0};
    size_t *koffs = (size_t *)malloc(item_count * sizeof(size_t));
    size_t *toffs = (size_t *)malloc(item_count * sizeof(size_t));
    if (!koffs || !toffs) {
      free(koffs);
      free(toffs);
      free(items);
      i18n_buf_free(&raw_arena);
      neoui_catalog_free(cat);
      return NULL;
    }

    for (size_t i = 0; i < item_count; i++) {
      koffs[i] = utf8_arena.len;
      i18n_latin1_append_utf8(&utf8_arena,
                              (const uint8_t *)(raw_arena.data + items[i].key_off),
                              items[i].key_len);
      i18n_buf_push_byte(&utf8_arena, '\0');

      toffs[i] = utf8_arena.len;
      size_t tstart = utf8_arena.len;
      i18n_latin1_append_utf8(&utf8_arena,
                              (const uint8_t *)(raw_arena.data + items[i].trans_off),
                              items[i].trans_len);
      size_t ntlen = utf8_arena.len - tstart;
      i18n_buf_push_byte(&utf8_arena, '\0');
      if (utf8_arena.oom || ntlen > UINT32_MAX) {
        free(koffs);
        free(toffs);
        free(items);
        i18n_buf_free(&raw_arena);
        i18n_buf_free(&utf8_arena);
        neoui_catalog_free(cat);
        return NULL;
      }
      cat->entries[i].trans_len = (uint32_t)ntlen;
      cat->entries[i].num_plurals = items[i].num_plurals;
    }
    i18n_buf_free(&raw_arena);
    cat->arena = utf8_arena.data;
    cat->arena_size = utf8_arena.len;
    cat->count = item_count;
    for (size_t i = 0; i < item_count; i++) {
      cat->entries[i].key = cat->arena + koffs[i];
      cat->entries[i].trans = cat->arena + toffs[i];
    }
    free(koffs);
    free(toffs);
  }

  free(items);
  if (!i18n_catalog_build_hash(cat)) {
    neoui_catalog_free(cat);
    return NULL;
  }
  return cat;
}

/* -------------------------------------------------------------------------- */
/* File Loader & Public Catalog API                                           */
/* -------------------------------------------------------------------------- */

NeoCatalog *neoui_catalog_load_file(const char *path) {
  if (!path || !path[0]) return NULL;
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;

  struct stat st;
  if (fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode) ||
      st.st_size < 0 || (uint64_t)st.st_size > I18N_MAX_FILE_SIZE) {
    fclose(f);
    return NULL;
  }

  size_t sz = (size_t)st.st_size;
  char *buf = (char *)malloc(sz > 0 ? sz : 1);
  if (!buf) {
    fclose(f);
    return NULL;
  }
  size_t got = 0;
  while (got < sz) {
    size_t n = fread(buf + got, 1, sz - got, f);
    if (n == 0) break;
    got += n;
  }
  bool io_err = ferror(f) != 0;
  fclose(f);
  if (io_err || got != sz) {
    free(buf);
    return NULL;
  }

  NeoCatalog *cat = NULL;
  if (sz >= 4) {
    uint32_t magic_le = i18n_read_u32((const uint8_t *)buf, true);
    if (magic_le == 0x950412deu || magic_le == 0xde120495u) {
      cat = neoui_catalog_load_mo(buf, sz);
      free(buf);
      return cat;
    }
  }
  cat = neoui_catalog_load_po(buf, sz);
  free(buf);
  return cat;
}

int neoui_catalog_free(NeoCatalog *cat) {
  if (!cat) return 1;
  free(cat->buckets);
  free(cat->entries);
  free(cat->arena);
  free(cat->plural_expr);
  free(cat);
  return 1;
}

const char *neoui_catalog_lookup(const NeoCatalog *cat, const char *msgctxt,
                                 const char *msgid) {
  if (!msgid) return NULL;
  const neo_msg_entry_t *e = i18n_catalog_find(cat, msgctxt, msgid);
  if (!e || !e->trans || e->trans[0] == '\0') return msgid;
  return e->trans;
}

const char *neoui_catalog_lookup_plural(const NeoCatalog *cat, const char *msgctxt,
                                        const char *msgid, const char *msgid_plural,
                                        unsigned long n) {
  const char *fallback = (n == 1UL) ? msgid : (msgid_plural ? msgid_plural : msgid);
  if (!msgid) return fallback;
  const neo_msg_entry_t *e = i18n_catalog_find(cat, msgctxt, msgid);
  if (!e) return fallback;
  const char *picked = i18n_catalog_pick_plural(cat, e, n);
  return picked ? picked : fallback;
}

/* -------------------------------------------------------------------------- */
/* Locale Normalization, Fallback Expansion & RTL Detection                   */
/* -------------------------------------------------------------------------- */

static bool i18n_is_c_locale(const char *s) {
  if (!s || !s[0]) return false;
  if (strcmp(s, "C") == 0 || strcmp(s, "POSIX") == 0) return true;
  if ((s[0] == 'C' && s[1] == '.') || (strncmp(s, "POSIX.", 6) == 0)) return true;
  return false;
}

static bool i18n_normalize_locale(const char *in, char *out, size_t out_sz) {
  if (!in || !out || out_sz < 2) return false;
  while (*in == ' ' || *in == '\t') in++;
  size_t len = strlen(in);
  while (len > 0 && (in[len - 1] == ' ' || in[len - 1] == '\t' ||
                     in[len - 1] == '\r' || in[len - 1] == '\n')) {
    len--;
  }
  if (len == 0) return false;

  char tmp[128];
  if (len >= sizeof(tmp)) len = sizeof(tmp) - 1;
  memcpy(tmp, in, len);
  tmp[len] = '\0';

  if (i18n_is_c_locale(tmp)) {
    i18n_copy_str(out, out_sz, "C");
    return true;
  }

  const char *at = strchr(tmp, '@');
  const char *dot = strchr(tmp, '.');
  size_t base_end = len;
  if (dot && (!at || dot < at)) {
    base_end = (size_t)(dot - tmp);
  } else if (at) {
    base_end = (size_t)(at - tmp);
  }

  size_t j = 0;
  for (size_t i = 0; i < base_end && j + 1 < out_sz; i++) {
    char c = tmp[i];
    if (c == '-') c = '_';
    out[j++] = c;
  }
  if (at) {
    size_t mlen = strlen(at);
    for (size_t i = 0; i < mlen && j + 1 < out_sz; i++) {
      out[j++] = at[i];
    }
  }
  out[j] = '\0';
  return j > 0;
}

int neoui_locale_is_rtl(const char *locale) {
  if (!locale || !locale[0] || i18n_is_c_locale(locale)) return 0;

  char norm[128];
  if (!i18n_normalize_locale(locale, norm, sizeof(norm))) return 0;
  if (strcmp(norm, "C") == 0) return 0;

  char *at = strchr(norm, '@');
  const char *mod = NULL;
  if (at) {
    *at = '\0';
    mod = at + 1;
  }

  char lang[16] = {0};
  char script[16] = {0};
  char terr[16] = {0};
  int tok_idx = 0;
  const char *p = norm;
  while (*p) {
    const char *sep = strchr(p, '_');
    size_t tlen = sep ? (size_t)(sep - p) : strlen(p);
    if (tlen > 0) {
      if (tok_idx == 0) {
        size_t cl = tlen < sizeof(lang) - 1 ? tlen : sizeof(lang) - 1;
        for (size_t i = 0; i < cl; i++) lang[i] = (char)i18n_tolower_ascii((unsigned char)p[i]);
        lang[cl] = '\0';
      } else if (tlen == 4 && !script[0]) {
        for (size_t i = 0; i < 4; i++) script[i] = (char)i18n_tolower_ascii((unsigned char)p[i]);
        script[4] = '\0';
      } else if (!terr[0]) {
        size_t cl = tlen < sizeof(terr) - 1 ? tlen : sizeof(terr) - 1;
        for (size_t i = 0; i < cl; i++) terr[i] = (char)i18n_tolower_ascii((unsigned char)p[i]);
        terr[cl] = '\0';
      }
      tok_idx++;
    }
    if (!sep) break;
    p = sep + 1;
  }

  if (mod && mod[0]) {
    if (i18n_strcasecmp(mod, "arab") == 0 || i18n_strcasecmp(mod, "hebr") == 0) return 1;
    if (i18n_strcasecmp(mod, "latin") == 0 || i18n_strcasecmp(mod, "latn") == 0 ||
        i18n_strcasecmp(mod, "cyrl") == 0 || i18n_strcasecmp(mod, "deva") == 0) {
      return 0;
    }
  }
  if (script[0]) {
    if (strcmp(script, "arab") == 0 || strcmp(script, "hebr") == 0) return 1;
    if (strcmp(script, "latn") == 0 || strcmp(script, "cyrl") == 0 ||
        strcmp(script, "deva") == 0) {
      return 0;
    }
  }

  static const char *const rtl_langs[] = {
    "ar", "arc", "ckb", "dv", "fa", "he", "iw", "khw",
    "ks", "ps", "sd", "syr", "ug", "ur", "yi", "ji"
  };
  for (size_t i = 0; i < sizeof(rtl_langs) / sizeof(rtl_langs[0]); i++) {
    if (strcmp(lang, rtl_langs[i]) == 0) return 1;
  }
  if (strcmp(lang, "ku") == 0 && (strcmp(terr, "iq") == 0 || strcmp(terr, "ir") == 0)) {
    return 1;
  }
  return 0;
}

static uint32_t i18n_next_utf8_cp(const unsigned char **pp) {
  const unsigned char *p = *pp;
  unsigned char b0 = p[0];
  if (b0 == 0) return 0;
  if (b0 < 0x80u) {
    *pp = p + 1;
    return b0;
  }
  if ((b0 & 0xE0u) == 0xC0u && (p[1] & 0xC0u) == 0x80u) {
    *pp = p + 2;
    return ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
  }
  if ((b0 & 0xF0u) == 0xE0u && (p[1] & 0xC0u) == 0x80u &&
      (p[2] & 0xC0u) == 0x80u) {
    *pp = p + 3;
    return ((uint32_t)(b0 & 0x0Fu) << 12) |
           ((uint32_t)(p[1] & 0x3Fu) << 6) |
           (uint32_t)(p[2] & 0x3Fu);
  }
  if ((b0 & 0xF8u) == 0xF0u && (p[1] & 0xC0u) == 0x80u &&
      (p[2] & 0xC0u) == 0x80u && (p[3] & 0xC0u) == 0x80u) {
    *pp = p + 4;
    return ((uint32_t)(b0 & 0x07u) << 18) |
           ((uint32_t)(p[1] & 0x3Fu) << 12) |
           ((uint32_t)(p[2] & 0x3Fu) << 6) |
           (uint32_t)(p[3] & 0x3Fu);
  }
  *pp = p + 1;
  return b0;
}

/* Unicode UAX #9 P2/P3 first-strong-character detector, skipping Nerd-PUA icons */
int neoui_text_is_rtl(const char *text) {
  if (!text || !text[0]) return 0;
  const unsigned char *p = (const unsigned char *)text;
  while (*p) {
    uint32_t cp = i18n_next_utf8_cp(&p);
    /* Explicit BiDi directional marks / isolates */
    if (cp == 0x200Fu || cp == 0x202Bu || cp == 0x202Eu || cp == 0x2067u) {
      return 1;
    }
    if (cp == 0x200Eu || cp == 0x202Au || cp == 0x202Du || cp == 0x2066u) {
      return 0;
    }
    /* Strong RTL scripts: Hebrew, Arabic, Syriac, Thaana, N'Ko, Samaritan,
     * Arabic Presentation Forms A/B, Hebrew Presentation Forms, Adlam, etc. */
    if ((cp >= 0x0590u && cp <= 0x08FFu) ||
        (cp >= 0xFB1Du && cp <= 0xFDFFu) ||
        (cp >= 0xFE70u && cp <= 0xFEFFu) ||
        (cp >= 0x10800u && cp <= 0x10FFFu) ||
        (cp >= 0x1E800u && cp <= 0x1EFFFu)) {
      return 1;
    }
    /* Skip Private Use Area glyphs (Nerd Font icons U+E000..U+F8FF, U+F0000+) */
    if ((cp >= 0xE000u && cp <= 0xF8FFu) || cp >= 0xF0000u) {
      continue;
    }
    /* Strong LTR scripts: Latin, Greek, Cyrillic, Armenian, Georgian, CJK, Kana, Hangul, Indic, etc. */
    if ((cp >= 'A' && cp <= 'Z') ||
        (cp >= 'a' && cp <= 'z') ||
        (cp >= 0x00C0u && cp <= 0x058Fu && cp != 0x00D7u && cp != 0x00F7u) ||
        (cp >= 0x0900u && cp <= 0x1FFFu) ||
        (cp >= 0x2C00u && cp <= 0xD7FFu)) {
      return 0;
    }
  }
  return 0;
}

/* -------------------------------------------------------------------------- */
/* Domain Registry, Fallback Chains & Config/File Discovery                   */
/* -------------------------------------------------------------------------- */

static bool g_initialized = false;
static char g_default_domain[64] = {0};
static char g_effective_locale[64] = "C";
static char g_fallbacks[I18N_MAX_FALLBACKS][64];
static size_t g_fallback_count = 0;

static char **g_extra_dirs = NULL;
static size_t g_extra_dir_count = 0;
static size_t g_extra_dir_cap = 0;

static i18n_domain_t *g_domains = NULL;
static size_t g_domain_count = 0;
static size_t g_domain_cap = 0;

static void i18n_push_fallback(const char *tag) {
  if (!tag || !tag[0]) return;
  for (size_t i = 0; i < g_fallback_count; i++) {
    if (strcmp(g_fallbacks[i], tag) == 0) return;
  }
  if (g_fallback_count < I18N_MAX_FALLBACKS) {
    i18n_copy_str(g_fallbacks[g_fallback_count++], 64, tag);
  }
}

static void i18n_expand_tag(const char *norm) {
  if (!norm || !norm[0] || strcmp(norm, "C") == 0) return;

  const char *at = strchr(norm, '@');
  const char *mod = at ? at : "";
  size_t base_len = at ? (size_t)(at - norm) : strlen(norm);

  const char *us = (const char *)memchr(norm, '_', base_len);
  size_t lang_len = us ? (size_t)(us - norm) : base_len;

  char buf[64];
  i18n_push_fallback(norm);

  if (us && at) {
    if (base_len < sizeof(buf)) {
      memcpy(buf, norm, base_len);
      buf[base_len] = '\0';
      i18n_push_fallback(buf);
    }
  }
  if (at && lang_len + strlen(mod) < sizeof(buf)) {
    memcpy(buf, norm, lang_len);
    memcpy(buf + lang_len, mod, strlen(mod) + 1);
    i18n_push_fallback(buf);
  }
  if (us && lang_len < sizeof(buf)) {
    memcpy(buf, norm, lang_len);
    buf[lang_len] = '\0';
    i18n_push_fallback(buf);
  }
}

static void i18n_set_locale_list(const char *spec) {
  g_fallback_count = 0;
  i18n_copy_str(g_effective_locale, sizeof(g_effective_locale), "en");
  if (!spec || !spec[0]) return;

  const char *p = spec;
  bool first = true;
  while (*p) {
    const char *colon = strchr(p, ':');
    size_t len = colon ? (size_t)(colon - p) : strlen(p);
    if (len > 0) {
      char item[128];
      if (len >= sizeof(item)) len = sizeof(item) - 1;
      memcpy(item, p, len);
      item[len] = '\0';
      char norm[64];
      if (i18n_normalize_locale(item, norm, sizeof(norm))) {
        if (strcmp(norm, "C") == 0) {
          if (first) i18n_copy_str(g_effective_locale, sizeof(g_effective_locale), "en");
          break;
        }
        if (first) {
          i18n_copy_str(g_effective_locale, sizeof(g_effective_locale), norm);
          first = false;
        }
        i18n_expand_tag(norm);
      }
    }
    if (!colon) break;
    p = colon + 1;
  }
}

static bool i18n_read_locale_conf_file(const char *path, char *out, size_t out_sz) {
  if (!path || !path[0]) return false;
  FILE *fp = fopen(path, "r");
  if (!fp) return false;
  char line[256];
  bool found = false;
  while (fgets(line, sizeof(line), fp)) {
    char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '\0' || *p == '#' || *p == '\n' || *p == '\r') continue;
    const char *val = NULL;
    if (strncmp(p, "locale=", 7) == 0) {
      val = p + 7;
    } else if (strncmp(p, "LANG_OVERRIDE=", 14) == 0) {
      val = p + 14;
    } else if (strncmp(p, "LANG_CODE=", 10) == 0) {
      val = p + 10;
    } else if (strncmp(p, "BANANARCHY_LANG=", 16) == 0) {
      val = p + 16;
    } else if (strncmp(p, "LANG=", 5) == 0) {
      val = p + 5;
    }
    if (val) {
      while (*val == ' ' || *val == '\t' || *val == '"' || *val == '\'') val++;
      size_t n = strlen(val);
      while (n > 0 && (val[n - 1] == '\n' || val[n - 1] == '\r' ||
                       val[n - 1] == ' ' || val[n - 1] == '\t' ||
                       val[n - 1] == '"' || val[n - 1] == '\'')) {
        n--;
      }
      if (n > 0) {
        if (n >= out_sz) n = out_sz - 1;
        memcpy(out, val, n);
        out[n] = '\0';
        found = true;
      }
    }
  }
  fclose(fp);
  return found && out[0] != '\0';
}

static void i18n_detect_env_locale(void) {
  const char *home = NULL;
  if (access("/tmp/bananarchy_duress_mode", F_OK) == 0) {
    home = "/tmp/duress_home";
  } else {
    home = getenv("BANANARCHY_HOME");
    if (!home || !home[0]) home = getenv("HOME");
    if (!home || !home[0] || strcmp(home, "/") == 0 || strcmp(home, "/root") == 0) {
      if (access("/home/user", F_OK) == 0) home = "/home/user";
    }
    if (!home || !home[0]) home = "/home/user";
  }

  char conf_path[512];
  char conf_val[128] = {0};
  snprintf(conf_path, sizeof(conf_path), "%s/.config/bananarchy/locale.conf", home);
  if (!i18n_read_locale_conf_file(conf_path, conf_val, sizeof(conf_val))) {
    (void)i18n_read_locale_conf_file("/etc/bananarchy/locale.conf", conf_val, sizeof(conf_val));
  }
  if (conf_val[0] && i18n_strcasecmp(conf_val, "auto") != 0) {
    if (i18n_is_c_locale(conf_val)) {
      g_fallback_count = 0;
      i18n_copy_str(g_effective_locale, sizeof(g_effective_locale), "en");
      return;
    }
    i18n_set_locale_list(conf_val);
    return;
  }

  const char *ba = getenv("BANANARCHY_LANG");
  if (ba && ba[0] && i18n_strcasecmp(ba, "auto") != 0) {
    i18n_set_locale_list(ba);
    return;
  }

  const char *primary = getenv("LC_ALL");
  if (!primary || !primary[0]) primary = getenv("LC_MESSAGES");
  if (!primary || !primary[0]) primary = getenv("LANG");

  if (primary && primary[0] && i18n_is_c_locale(primary)) {
    g_fallback_count = 0;
    i18n_copy_str(g_effective_locale, sizeof(g_effective_locale), "en");
    return;
  }

  const char *language = getenv("LANGUAGE");
  if (language && language[0]) {
    i18n_set_locale_list(language);
    return;
  }

  if (primary && primary[0]) {
    i18n_set_locale_list(primary);
    return;
  }

  const char *cur = setlocale(LC_MESSAGES, NULL);
  if (cur && cur[0] && !i18n_is_c_locale(cur)) {
    i18n_set_locale_list(cur);
    return;
  }

  g_fallback_count = 0;
  i18n_copy_str(g_effective_locale, sizeof(g_effective_locale), "en");
}

static i18n_domain_t *i18n_find_domain(const char *name) {
  if (!name || !name[0]) return NULL;
  for (size_t i = 0; i < g_domain_count; i++) {
    if (strcmp(g_domains[i].name, name) == 0) return &g_domains[i];
  }
  return NULL;
}

static i18n_domain_t *i18n_get_or_create_domain(const char *name) {
  i18n_domain_t *d = i18n_find_domain(name);
  if (d) return d;
  if (g_domain_count == g_domain_cap) {
    size_t ncap = g_domain_cap ? g_domain_cap * 2 : 8;
    i18n_domain_t *grown = (i18n_domain_t *)realloc(g_domains, ncap * sizeof(*g_domains));
    if (!grown) return NULL;
    g_domains = grown;
    g_domain_cap = ncap;
  }
  d = &g_domains[g_domain_count++];
  memset(d, 0, sizeof(*d));
  i18n_copy_str(d->name, sizeof(d->name), name);
  return d;
}

static bool i18n_is_shared_locale_dir(const char *dir) {
  if (!dir) return false;
  size_t len = strlen(dir);
  while (len > 1 && dir[len - 1] == '/') len--;
  if (len == 12 && strncmp(dir, "share/locale", 12) == 0) return true;
  if (len >= 13 && strncmp(dir + len - 13, "/share/locale", 13) == 0) return true;
  return false;
}

static void i18n_push_cand_dir(const char *dir, const char *list[], size_t *cnt,
                               size_t max_cnt, char storage[][512]) {
  if (!dir || !dir[0] || *cnt >= max_cnt) return;
  size_t len = strlen(dir);
  while (len > 1 && dir[len - 1] == '/') len--;
  if (len >= 512) return;
  memcpy(storage[*cnt], dir, len);
  storage[*cnt][len] = '\0';
  for (size_t i = 0; i < *cnt; i++) {
    if (strcmp(list[i], storage[*cnt]) == 0) return;
  }
  list[*cnt] = storage[*cnt];
  (*cnt)++;
}

static void i18n_push_colon_dirs(const char *spec, const char *list[], size_t *cnt,
                                 size_t max_cnt, char storage[][512]) {
  if (!spec || !spec[0]) return;
  const char *p = spec;
  while (*p && *cnt < max_cnt) {
    const char *colon = strchr(p, ':');
    size_t len = colon ? (size_t)(colon - p) : strlen(p);
    if (len > 0 && len < 512) {
      char tmp[512];
      memcpy(tmp, p, len);
      tmp[len] = '\0';
      i18n_push_cand_dir(tmp, list, cnt, max_cnt, storage);
    }
    if (!colon) break;
    p = colon + 1;
  }
}

static NeoCatalog *i18n_try_load_in_dir(const char *dir, const char *domain,
                                        const char *loc, bool allow_flat_loc) {
  char path[1024];
  const char *exts[2] = { ".mo", ".po" };

  for (int e = 0; e < 2; e++) {
    int n = snprintf(path, sizeof(path), "%s/%s/LC_MESSAGES/%s%s", dir, loc, domain, exts[e]);
    if (n > 0 && (size_t)n < sizeof(path)) {
      NeoCatalog *c = neoui_catalog_load_file(path);
      if (c) return c;
    }
  }
  for (int e = 0; e < 2; e++) {
    int n = snprintf(path, sizeof(path), "%s/%s/%s%s", dir, loc, domain, exts[e]);
    if (n > 0 && (size_t)n < sizeof(path)) {
      NeoCatalog *c = neoui_catalog_load_file(path);
      if (c) return c;
    }
  }
  for (int e = 0; e < 2; e++) {
    int n = snprintf(path, sizeof(path), "%s/%s_%s%s", dir, domain, loc, exts[e]);
    if (n > 0 && (size_t)n < sizeof(path)) {
      NeoCatalog *c = neoui_catalog_load_file(path);
      if (c) return c;
    }
  }
  if (allow_flat_loc && !i18n_is_shared_locale_dir(dir)) {
    for (int e = 0; e < 2; e++) {
      int n = snprintf(path, sizeof(path), "%s/%s%s", dir, loc, exts[e]);
      if (n > 0 && (size_t)n < sizeof(path)) {
        NeoCatalog *c = neoui_catalog_load_file(path);
        if (c) return c;
      }
    }
  }
  return NULL;
}

static void i18n_domain_clear_active(i18n_domain_t *d) {
  for (size_t i = 0; i < d->active_count; i++) {
    if (d->active[i].owned) {
      neoui_catalog_free(d->active[i].cat);
    }
  }
  d->active_count = 0;
}

static bool i18n_domain_push_active(i18n_domain_t *d, NeoCatalog *cat, bool owned) {
  if (!cat) return true;
  if (d->active_count == d->active_cap) {
    size_t ncap = d->active_cap ? d->active_cap * 2 : 4;
    i18n_active_cat_t *grown = (i18n_active_cat_t *)realloc(
        d->active, ncap * sizeof(i18n_active_cat_t));
    if (!grown) return false;
    d->active = grown;
    d->active_cap = ncap;
  }
  d->active[d->active_count].cat = cat;
  d->active[d->active_count].owned = owned;
  d->active_count++;
  return true;
}

static void i18n_reload_domain(i18n_domain_t *d) {
  if (!d) return;
  i18n_domain_clear_active(d);
  if (g_fallback_count == 0) return;

  enum { MAX_CAND_DIRS = 48 };
  const char *dirs[MAX_CAND_DIRS];
  char storage[MAX_CAND_DIRS][512];
  size_t dir_cnt = 0;

  const char *env_dir = getenv("BANANARCHY_LOCALE_DIR");
  if (!env_dir || !env_dir[0]) env_dir = getenv("NEOUI_LOCALEDIR");
  if (env_dir && env_dir[0]) {
    i18n_push_colon_dirs(env_dir, dirs, &dir_cnt, MAX_CAND_DIRS, storage);
  }
  if (d->localedir && d->localedir[0]) {
    i18n_push_colon_dirs(d->localedir, dirs, &dir_cnt, MAX_CAND_DIRS, storage);
  } else {
    for (size_t i = 0; i < g_extra_dir_count; i++) {
      i18n_push_cand_dir(g_extra_dirs[i], dirs, &dir_cnt, MAX_CAND_DIRS, storage);
    }
    const char *home = getenv("HOME");
    if (home && home[0]) {
      char user_loc[512];
      snprintf(user_loc, sizeof(user_loc), "%s/.local/share/locale", home);
      i18n_push_cand_dir(user_loc, dirs, &dir_cnt, MAX_CAND_DIRS, storage);
    }
    i18n_push_cand_dir("/usr/share/bananarchy/locale", dirs, &dir_cnt, MAX_CAND_DIRS, storage);
    i18n_push_cand_dir(NEOUI_LOCALEDIR, dirs, &dir_cnt, MAX_CAND_DIRS, storage);
    i18n_push_cand_dir("/usr/local/share/locale", dirs, &dir_cnt, MAX_CAND_DIRS, storage);
  }

  bool allow_flat = (d->localedir != NULL) || (strcmp(d->name, "libneoui") != 0);

  for (size_t fi = 0; fi < g_fallback_count; fi++) {
    const char *loc = g_fallbacks[fi];
    for (size_t di = 0; di < dir_cnt; di++) {
      NeoCatalog *c = i18n_try_load_in_dir(dirs[di], d->name, loc, allow_flat);
      if (c) {
        if (!i18n_domain_push_active(d, c, true)) {
          neoui_catalog_free(c);
        }
        break;
      }
    }
    for (size_t ei = 0; ei < d->embedded_count; ei++) {
      if (strcmp(d->embedded[ei].locale, loc) == 0) {
        i18n_domain_push_active(d, d->embedded[ei].cat, false);
        break;
      }
    }
  }
}

static void i18n_reload_all(void) {
  for (size_t i = 0; i < g_domain_count; i++) {
    i18n_reload_domain(&g_domains[i]);
  }
}

static void i18n_ensure_init(void) {
  if (!g_initialized) {
    g_initialized = true;
    i18n_copy_str(g_default_domain, sizeof(g_default_domain), "bananarchy");
    i18n_detect_env_locale();
    i18n_domain_t *def = i18n_get_or_create_domain("bananarchy");
    if (def) i18n_reload_domain(def);
    i18n_domain_t *lib = i18n_get_or_create_domain("libneoui");
    if (lib) i18n_reload_domain(lib);
    setlocale(LC_NUMERIC, "C");
  }
}

int neoui_i18n_init(const char *domain, const char *locale_dir) {
  const char *use_dom = (domain && domain[0]) ? domain : "bananarchy";
  i18n_ensure_init();
  i18n_domain_t *d = i18n_get_or_create_domain(use_dom);
  if (!d) return 0;
  char *ndir = (locale_dir && locale_dir[0]) ? i18n_strdup(locale_dir) : NULL;
  if (locale_dir && locale_dir[0] && !ndir) return 0;
  free(d->localedir);
  d->localedir = ndir;
  i18n_copy_str(g_default_domain, sizeof(g_default_domain), use_dom);
  i18n_reload_domain(d);
  i18n_notify_change();
  return 1;
}

int neoui_i18n_bind_domain(const char *domain, const char *locale_dir) {
  if (!domain || !domain[0]) return 0;
  i18n_ensure_init();
  i18n_domain_t *d = i18n_get_or_create_domain(domain);
  if (!d) return 0;
  char *ndir = (locale_dir && locale_dir[0]) ? i18n_strdup(locale_dir) : NULL;
  if (locale_dir && locale_dir[0] && !ndir) return 0;
  free(d->localedir);
  d->localedir = ndir;
  i18n_reload_domain(d);
  return 1;
}

int neoui_i18n_set_domain(const char *domain) {
  if (!domain || !domain[0]) return 0;
  i18n_ensure_init();
  bool existed = (i18n_find_domain(domain) != NULL);
  i18n_domain_t *d = i18n_get_or_create_domain(domain);
  if (!d) return 0;
  i18n_copy_str(g_default_domain, sizeof(g_default_domain), domain);
  if (!existed) {
    i18n_reload_domain(d);
  }
  return 1;
}

const char *neoui_i18n_domain(void) {
  i18n_ensure_init();
  return g_default_domain[0] ? g_default_domain : "bananarchy";
}

int neoui_i18n_add_dir(const char *locale_dir) {
  if (!locale_dir || !locale_dir[0]) return 0;
  i18n_ensure_init();

  const char *p = locale_dir;
  bool added = false;
  while (*p) {
    const char *colon = strchr(p, ':');
    size_t len = colon ? (size_t)(colon - p) : strlen(p);
    if (len > 0) {
      while (len > 1 && p[len - 1] == '/') len--;
      char *copy = i18n_strndup(p, len);
      if (!copy) return 0;
      bool dup = false;
      for (size_t i = 0; i < g_extra_dir_count; i++) {
        if (strcmp(g_extra_dirs[i], copy) == 0) {
          dup = true;
          break;
        }
      }
      if (dup) {
        free(copy);
      } else {
        if (g_extra_dir_count == g_extra_dir_cap) {
          size_t ncap = g_extra_dir_cap ? g_extra_dir_cap * 2 : 8;
          char **grown = (char **)realloc(g_extra_dirs, ncap * sizeof(char *));
          if (!grown) {
            free(copy);
            return 0;
          }
          g_extra_dirs = grown;
          g_extra_dir_cap = ncap;
        }
        g_extra_dirs[g_extra_dir_count++] = copy;
        added = true;
      }
    }
    if (!colon) break;
    p = colon + 1;
  }

  if (added) {
    for (size_t i = 0; i < g_domain_count; i++) {
      if (!g_domains[i].localedir) i18n_reload_domain(&g_domains[i]);
    }
  }
  return 1;
}

int neoui_i18n_set_locale(const char *locale) {
  if (!g_initialized) {
    g_initialized = true;
    i18n_copy_str(g_default_domain, sizeof(g_default_domain), "bananarchy");
    i18n_get_or_create_domain("bananarchy");
    i18n_get_or_create_domain("libneoui");
  }
  if (!locale || !locale[0] || i18n_strcasecmp(locale, "auto") == 0) {
    i18n_detect_env_locale();
  } else {
    i18n_set_locale_list(locale);
  }
  setlocale(LC_NUMERIC, "C");
  i18n_reload_all();
  i18n_notify_change();
  return 1;
}

int neoui_i18n_reload(void) {
  if (!g_initialized) {
    i18n_ensure_init();
  } else {
    i18n_detect_env_locale();
    setlocale(LC_NUMERIC, "C");
    i18n_reload_all();
  }
  i18n_notify_change();
  return 1;
}

const char *neoui_i18n_locale(void) {
  i18n_ensure_init();
  return g_effective_locale;
}

int neoui_i18n_register_catalog(const char *domain, const char *locale,
                                NeoCatalog *cat) {
  if (!domain || !domain[0] || !locale || !locale[0] || !cat) return 0;
  i18n_ensure_init();

  char norm[64];
  if (!i18n_normalize_locale(locale, norm, sizeof(norm)) || strcmp(norm, "C") == 0) {
    return 0;
  }
  i18n_domain_t *d = i18n_get_or_create_domain(domain);
  if (!d) return 0;

  for (size_t i = 0; i < d->embedded_count; i++) {
    if (strcmp(d->embedded[i].locale, norm) == 0) {
      i18n_domain_clear_active(d);
      neoui_catalog_free(d->embedded[i].cat);
      d->embedded[i].cat = cat;
      i18n_reload_domain(d);
      return 1;
    }
  }

  if (d->embedded_count == d->embedded_cap) {
    size_t ncap = d->embedded_cap ? d->embedded_cap * 2 : 8;
    i18n_embedded_t *grown = (i18n_embedded_t *)realloc(
        d->embedded, ncap * sizeof(i18n_embedded_t));
    if (!grown) return 0;
    d->embedded = grown;
    d->embedded_cap = ncap;
  }

  i18n_embedded_t *emb = &d->embedded[d->embedded_count++];
  i18n_copy_str(emb->locale, sizeof(emb->locale), norm);
  emb->cat = cat;
  i18n_reload_domain(d);
  return 1;
}

int neoui_i18n_direction(void) {
  return neoui_i18n_is_rtl() ? NEO_DIR_RTL : NEO_DIR_LTR;
}

int neoui_i18n_is_rtl(void) {
  return neoui_locale_is_rtl(neoui_i18n_locale());
}

/* -------------------------------------------------------------------------- */
/* Translation Lookups                                                        */
/* -------------------------------------------------------------------------- */

static const char *i18n_domain_lookup(const i18n_domain_t *d, const char *msgctxt,
                                      const char *msgid) {
  if (!d || !msgid) return NULL;
  for (size_t i = 0; i < d->active_count; i++) {
    const NeoCatalog *cat = d->active[i].cat;
    const neo_msg_entry_t *e = i18n_catalog_find(cat, msgctxt, msgid);
    if (e && e->trans && e->trans[0] != '\0') return e->trans;
  }
  return NULL;
}

static const char *i18n_domain_lookup_n(const i18n_domain_t *d, const char *msgctxt,
                                        const char *msgid, unsigned long n) {
  if (!d || !msgid) return NULL;
  for (size_t i = 0; i < d->active_count; i++) {
    const NeoCatalog *cat = d->active[i].cat;
    const neo_msg_entry_t *e = i18n_catalog_find(cat, msgctxt, msgid);
    if (e) {
      const char *picked = i18n_catalog_pick_plural(cat, e, n);
      if (picked && picked[0] != '\0') return picked;
    }
  }
  return NULL;
}

const char *neoui_dtr_ctx(const char *domain, const char *msgctxt, const char *msgid) {
  if (!msgid) return "";
  i18n_ensure_init();
  const char *target = (domain && domain[0]) ? domain : g_default_domain;
  const char *res = i18n_domain_lookup(i18n_find_domain(target), msgctxt, msgid);
  if ((!domain || !domain[0]) && !res && strcmp(target, "bananarchy") != 0) {
    res = i18n_domain_lookup(i18n_find_domain("bananarchy"), msgctxt, msgid);
  }
  return res ? res : msgid;
}

const char *neoui_dtr(const char *domain, const char *msgid) {
  return neoui_dtr_ctx(domain, NULL, msgid);
}

const char *neoui_dtrn_ctx(const char *domain, const char *msgctxt, const char *msgid,
                           const char *msgid_plural, unsigned long n) {
  const char *fallback = (n == 1UL) ? msgid : (msgid_plural ? msgid_plural : msgid);
  if (!fallback) fallback = "";
  if (!msgid) return fallback;
  i18n_ensure_init();
  const char *target = (domain && domain[0]) ? domain : g_default_domain;
  const char *res = i18n_domain_lookup_n(i18n_find_domain(target), msgctxt, msgid, n);
  if ((!domain || !domain[0]) && !res && strcmp(target, "bananarchy") != 0) {
    res = i18n_domain_lookup_n(i18n_find_domain("bananarchy"), msgctxt, msgid, n);
  }
  return res ? res : fallback;
}

const char *neoui_dtrn(const char *domain, const char *msgid,
                       const char *msgid_plural, unsigned long n) {
  return neoui_dtrn_ctx(domain, NULL, msgid, msgid_plural, n);
}

const char *neoui_tr(const char *msgid) {
  return neoui_dtr_ctx(NULL, NULL, msgid);
}

const char *neoui_tr_ctx(const char *msgctxt, const char *msgid) {
  return neoui_dtr_ctx(NULL, msgctxt, msgid);
}

const char *neoui_trn(const char *msgid, const char *msgid_plural, int n) {
  unsigned long un = (n < 0) ? (unsigned long)(-(long long)n) : (unsigned long)n;
  return neoui_dtrn_ctx(NULL, NULL, msgid, msgid_plural, un);
}

const char *neoui_trn_ctx(const char *msgctxt, const char *msgid,
                          const char *msgid_plural, int n) {
  unsigned long un = (n < 0) ? (unsigned long)(-(long long)n) : (unsigned long)n;
  return neoui_dtrn_ctx(NULL, msgctxt, msgid, msgid_plural, un);
}

const char *neoui_tr_noop(const char *msgid) {
  return msgid ? msgid : "";
}

/* -------------------------------------------------------------------------- */
/* Localized Weekday, Month & Short Date Formatting                           */
/* -------------------------------------------------------------------------- */

const char *neoui_weekday_name(int wday_0_sun, int abbr) {
  static const char *const kFull[7] = {
    "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"
  };
  static const char *const kAbbr[7] = {
    "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
  };
  int idx = ((wday_0_sun % 7) + 7) % 7;
  return abbr ? neoui_tr_ctx("weekday_abbr", kAbbr[idx])
              : neoui_tr_ctx("weekday", kFull[idx]);
}

const char *neoui_month_name(int mon_0_jan, int abbr) {
  static const char *const kFull[12] = {
    "January", "February", "March", "April", "May", "June",
    "July", "August", "September", "October", "November", "December"
  };
  static const char *const kAbbr[12] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
  };
  int idx = ((mon_0_jan % 12) + 12) % 12;
  return abbr ? neoui_tr_ctx("month_abbr", kAbbr[idx])
              : neoui_tr_ctx("month", kFull[idx]);
}

const char *neoui_format_date_short(int wday_0_sun, int mday, int mon_0_jan, int year) {
  static char ring[4][128];
  static int ring_idx = 0;
  char *out = ring[ring_idx];
  ring_idx = (ring_idx + 1) & 3;

  const char *wname = neoui_weekday_name(wday_0_sun, 1);
  const char *mname = neoui_month_name(mon_0_jan, 1);
  const char *tpl = neoui_tr_ctx("date_fmt", "%W %D %M %Y");

  char dbuf[16], nmbuf[16], ybuf[16];
  snprintf(dbuf, sizeof(dbuf), "%02d", mday);
  snprintf(nmbuf, sizeof(nmbuf), "%d", ((mon_0_jan % 12) + 12) % 12 + 1);
  snprintf(ybuf, sizeof(ybuf), "%04d", year);

  size_t pos = 0;
  const char *p = tpl;
  while (*p && pos + 1 < 128) {
    if (p[0] == '%' && p[1] != '\0') {
      const char *rep = NULL;
      switch (p[1]) {
        case 'W': rep = wname; break;
        case 'D': rep = dbuf; break;
        case 'M': rep = mname; break;
        case 'N': rep = nmbuf; break;
        case 'Y': rep = ybuf; break;
        case '%': rep = "%"; break;
        default: break;
      }
      if (rep) {
        size_t rlen = strlen(rep);
        if (pos + rlen >= 128) rlen = 127 - pos;
        memcpy(out + pos, rep, rlen);
        pos += rlen;
        p += 2;
        continue;
      }
    }
    out[pos++] = *p++;
  }
  out[pos] = '\0';
  return out;
}
