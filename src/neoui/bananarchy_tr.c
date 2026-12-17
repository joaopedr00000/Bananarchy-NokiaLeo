/* SPDX-License-Identifier: GPL-2.0-only */
/* Tiny libneoui CLI helper for shell script translations & RTL detection. */

#include "neoui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_usage(void) {
  fprintf(stderr,
          "Usage: bananarchy-tr [-d domain] [-l locale] [-c ctx] [-n plural N] MSGID\n"
          "       bananarchy-tr --is-rtl [LOCALE]\n"
          "       bananarchy-tr --text-is-rtl TEXT\n"
          "       bananarchy-tr --locale\n");
}

int main(int argc, char **argv) {
  const char *domain = NULL;
  const char *locale = NULL;
  const char *ctx = NULL;
  const char *plural = NULL;
  long count = 1;
  int have_plural = 0;
  int mode_is_rtl = 0;
  int mode_text_rtl = 0;
  int mode_locale = 0;
  const char *pos_args[4];
  int npos = 0;

  for (int i = 1; i < argc; i++) {
    const char *a = argv[i];
    if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
      print_usage();
      return 0;
    } else if (strcmp(a, "--is-rtl") == 0) {
      mode_is_rtl = 1;
    } else if (strcmp(a, "--text-is-rtl") == 0) {
      mode_text_rtl = 1;
    } else if (strcmp(a, "--locale") == 0) {
      mode_locale = 1;
    } else if (strcmp(a, "-d") == 0 && i + 1 < argc) {
      domain = argv[++i];
    } else if (strcmp(a, "-l") == 0 && i + 1 < argc) {
      locale = argv[++i];
    } else if (strcmp(a, "-c") == 0 && i + 1 < argc) {
      ctx = argv[++i];
    } else if (strcmp(a, "-n") == 0 && i + 2 < argc) {
      plural = argv[++i];
      count = strtol(argv[++i], NULL, 10);
      have_plural = 1;
    } else if (strcmp(a, "--") == 0) {
      while (++i < argc && npos < 4) {
        pos_args[npos++] = argv[i];
      }
      break;
    } else if (npos < 4) {
      pos_args[npos++] = a;
    }
  }

  neoui_i18n_init(domain ? domain : "bananarchy", NULL);
  if (locale && locale[0]) {
    neoui_i18n_set_locale(locale);
  }

  if (mode_locale) {
    printf("%s\n", neoui_i18n_locale());
    return 0;
  }
  if (mode_is_rtl) {
    int rtl = (npos > 0 && pos_args[0][0])
                  ? neoui_locale_is_rtl(pos_args[0])
                  : neoui_i18n_is_rtl();
    printf("%d\n", rtl ? 1 : 0);
    return 0;
  }
  if (mode_text_rtl) {
    int rtl = (npos > 0) ? neoui_text_is_rtl(pos_args[0]) : 0;
    printf("%d\n", rtl ? 1 : 0);
    return 0;
  }

  if (npos == 0) {
    print_usage();
    return 1;
  }
  const char *msgid = pos_args[0];
  unsigned long un = (count < 0) ? (unsigned long)(-count) : (unsigned long)count;
  const char *res;
  if (have_plural) {
    res = neoui_dtrn_ctx(domain, ctx, msgid, plural, un);
  } else {
    res = neoui_dtr_ctx(domain, ctx, msgid);
  }
  fputs(res ? res : msgid, stdout);
  putchar('\n');
  return 0;
}
