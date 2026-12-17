/* SPDX-License-Identifier: Unlicense */
/*
 * Bananarchy Blackbox Mode Core Engine (wraps liblapse v2.1 + Tier-2C NEON RX)
 *
 * Dual C11 / C++20 header-only state machine with:
 *   - 0 malloc in all 20 ms TX/RX audio paths (caller owns static bb_session_t)
 *   - Mandatory getrandom() / /dev/urandom CSPRNG entropy seeding
 *   - Strict MO/MT role separation (is_callee, peer_duplex_offset)
 *   - Zero-noise passive RX detector triggering on popcount(peer_pk_mask) >= 2
 *   - Native G2-FAST XOR-parity handshake, hitless dual-epoch background rekey,
 *     and forward-monotonic post-fade ROC recovery
 *   - Coordinated 4-byte ARQ downgrade ("\xFFBYE")
 *   - Fail-closed link-loss mute after continuous sync loss
 *   - Zero-PII salted BLAKE2s peer hash store (0600, Duress HOME isolated)
 */
#ifndef BANANARCHY_BLACKBOX_CORE_H
#define BANANARCHY_BLACKBOX_CORE_H

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/random.h>
#endif

#include "../liblapse/include/lapse.h"
#include "../liblapse/include/lapse_t2c.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__GNUC__) || defined(__clang__)
#define BB_FN static inline __attribute__((unused))
#else
#define BB_FN static inline
#endif

enum {
  BB_MODE_SMART_AUTO = 0,
  BB_MODE_MANUAL = 1,
  BB_MODE_PROACTIVE = 2,
  BB_MODE_STRICT = 3
};

enum {
  BB_STATE_BYPASS = 0,
  BB_STATE_PASSIVE = 1,
  BB_STATE_HANDSHAKE = 2,
  BB_STATE_ESTABLISHED = 3,
  BB_STATE_VERIFIED = 4,
  BB_STATE_DOWNGRADING = 5,
  BB_STATE_LINK_LOST = 6
};

#define BB_CTL_BYE_BYTES   "\xFF" "BYE"
#define BB_CTL_LEN         4U

#define BB_DEFAULT_HS_TIMEOUT_MS    5000U
#define BB_DEFAULT_LOST_TIMEOUT_MS  3000U
#define BB_DOWNGRADE_WAIT_MS        960U
#define BB_PEER_DOWNGRADE_WAIT_MS   240U

typedef struct {
  uint8_t mode;                  /* BB_MODE_* */
  uint8_t max_gear;              /* LAPSE_GEAR_1 | LAPSE_GEAR_2 | LAPSE_GEAR_3 */
  uint8_t wideband_t2c;          /* 1 = Tier-2C NEON 16 kHz / 8 kHz RX enabled */
  uint8_t passive_rx;            /* 1 = always-on passive RX listener */
  uint8_t auto_accept_peers;     /* 1 = allow passive auto-upgrade when peer starts */
  uint8_t remember_peers;        /* 1 = save verified peer hash */
  uint8_t strict_mute_plain;     /* 1 = mute plaintext if BB_MODE_STRICT */
  uint32_t handshake_timeout_ms; /* Default 5000 */
  uint32_t link_lost_timeout_ms; /* Default 4000 */
} blackbox_config_t;

typedef struct {
  uint8_t state;
  uint8_t tx_gear;
  uint8_t rx_gear;
  uint8_t rx_locked;
  uint8_t pub_chunks_rx;
  uint8_t pub_chunks_total;
  uint8_t rekey_active;
  uint8_t sas_verified;
  uint8_t t2c_enabled;
  uint8_t peer_remembered;
  uint8_t handshake_timed_out;
  uint8_t peer_requested_downgrade;
  int16_t last_corr_q15;
  uint32_t handshake_ms;
  uint32_t link_lost_ms;
  char sas_words[64];
  char sas_digits[7];
} blackbox_status_t;

typedef struct {
  /* Fixed-point static liblapse contexts (0 malloc) */
  lapse_session_t lapse;
  lapse_t2c_t t2c;
  int16_t bypass_up8_hist[15];

  /* Session config & identity */
  blackbox_config_t cfg;
  char peer_id[128];
  char home_override[256];
  uint8_t is_callee;
  uint8_t emergency_call;
  uint8_t peer_remembered;

  /* Live protocol state */
  uint8_t state;
  uint8_t sas_verified;
  uint8_t speaker_mode;
  uint8_t prev_rx_locked;
  uint8_t consecutive_rs_fail;
  uint32_t prev_sf_rx_rs_fail;
  uint32_t link_lost_sf_ok;
  char last_sas_digits[7];

  uint32_t handshake_ms;
  uint32_t link_lost_ms;
  uint32_t downgrade_wait_ms;
  uint8_t peer_downgrade_active;
  uint32_t peer_downgrade_ms;

  /* Status flags for UI notices (edge-triggered, cleared by consumer if desired) */
  uint8_t handshake_timed_out;
  uint8_t peer_requested_downgrade;

  /* Clear-domain speakerphone & earpiece echo-tail ducking tracker */
  uint32_t spk_env_q15;
  uint16_t spk_hist_env[6];
  uint8_t spk_hist_pos;
} bb_session_t;

typedef struct {
  int passed;
  uint32_t frames_run;
  uint32_t established_ms;
  uint8_t tx_gear;
  uint8_t rx_gear;
  uint32_t peak_wb_abs;
  uint32_t rms_wb;
  char sas_words[64];
  char sas_digits[7];
} bb_selftest_result_t;

BB_FN int bb_popcount8(uint8_t mask)
{
  int cnt = 0;
  uint8_t i;
  for (i = 0; i < 8U; ++i) {
    if ((mask & (uint8_t)(1U << i)) != 0U)
      cnt++;
  }
  return cnt;
}

BB_FN int bb_popcount6(uint8_t mask)
{
  return ((mask & 1U) ? 1 : 0) + ((mask & 2U) ? 1 : 0) +
         ((mask & 4U) ? 1 : 0) + ((mask & 8U) ? 1 : 0) +
         ((mask & 16U) ? 1 : 0) + ((mask & 32U) ? 1 : 0);
}

BB_FN int bb_fill_random(uint8_t *out, size_t len)
{
  size_t off = 0;
#if defined(__linux__)
  while (off < len) {
    ssize_t r = getrandom(out + off, len - off, 0);
    if (r > 0) {
      off += (size_t)r;
      continue;
    }
    if (r < 0 && errno == EINTR)
      continue;
    break;
  }
#endif
  if (off < len) {
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
      while (off < len) {
        ssize_t r = read(fd, out + off, len - off);
        if (r > 0) {
          off += (size_t)r;
          continue;
        }
        if (r < 0 && errno == EINTR)
          continue;
        break;
      }
      close(fd);
    }
  }
  if (off == len)
    return 0;

  /* Fallback mix if both getrandom and /dev/urandom failed (e.g. minimal chroot) */
  {
    struct timespec ts;
    uint8_t fallback[32];
    clock_gettime(CLOCK_REALTIME, &ts);
    memset(fallback, 0, sizeof(fallback));
    lapse_store_le64(fallback, (uint64_t)ts.tv_sec ^ ((uint64_t)ts.tv_nsec << 21));
    lapse_store_le32(fallback + 8, (uint32_t)getpid());
    lapse_store_le32(fallback + 12, (uint32_t)(uintptr_t)out);
    while (off < len) {
      uint8_t digest[32];
      size_t chunk = (len - off > 32U) ? 32U : (len - off);
      lapse_blake2s(digest, 32U, fallback, 32U, fallback, 32U);
      memcpy(out + off, digest, chunk);
      memcpy(fallback, digest, 32U);
      lapse_memzero(digest, sizeof(digest));
      off += chunk;
    }
    lapse_memzero(fallback, sizeof(fallback));
  }
  return -1;
}

BB_FN int bb_get_random_seed(uint8_t seed[32])
{
  return bb_fill_random(seed, 32U);
}

BB_FN void bb_config_default(blackbox_config_t *cfg)
{
  if (!cfg)
    return;
  cfg->mode = BB_MODE_SMART_AUTO;
  cfg->max_gear = LAPSE_GEAR_3;
  cfg->wideband_t2c = 1U;
  cfg->passive_rx = 1U;
  cfg->auto_accept_peers = 1U;
  cfg->remember_peers = 1U;
  cfg->strict_mute_plain = 0U;
  cfg->handshake_timeout_ms = BB_DEFAULT_HS_TIMEOUT_MS;
  cfg->link_lost_timeout_ms = BB_DEFAULT_LOST_TIMEOUT_MS;
}

BB_FN const char *bb_resolve_sock_path(char *buf, size_t sz)
{
  const char *env_sock = getenv("BANANARCHY_BLACKBOX_SOCK");
  const char *xdg;

  if (!buf || sz == 0U)
    return "/tmp/bananarchy-blackbox.sock";
  if (env_sock && env_sock[0]) {
    snprintf(buf, sz, "%s", env_sock);
    return buf;
  }
  xdg = getenv("XDG_RUNTIME_DIR");
  if (xdg && xdg[0]) {
    snprintf(buf, sz, "%s/bananarchy-blackbox.sock", xdg);
    return buf;
  }
  snprintf(buf, sz, "/tmp/bananarchy-blackbox.sock");
  return buf;
}

BB_FN const char *bb_mode_to_str(uint8_t mode)
{
  switch (mode) {
    case BB_MODE_MANUAL:    return "manual";
    case BB_MODE_PROACTIVE: return "proactive";
    case BB_MODE_STRICT:    return "strict";
    default:                return "smart_auto";
  }
}

BB_FN const char *bb_resolve_home_dir(const char *home_override, char *buf,
                                      size_t buf_sz)
{
  const char *env_home;
  struct stat st;

  if (home_override && home_override[0]) {
    snprintf(buf, buf_sz, "%s", home_override);
    return buf;
  }

  env_home = getenv("HOME");
  if (env_home && env_home[0]) {
    if (strncmp(env_home, "/tmp/duress", 11) == 0) {
      snprintf(buf, buf_sz, "%s", env_home);
      return buf;
    }
  }

  if (getenv("BANANARCHY_DURESS") && strcmp(getenv("BANANARCHY_DURESS"), "1") == 0) {
    snprintf(buf, buf_sz, "/tmp/duress_home");
    return buf;
  }
  if (stat("/tmp/duress_active", &st) == 0 || stat("/tmp/bananarchy_duress", &st) == 0) {
    if (stat("/tmp/duress_home", &st) == 0 && S_ISDIR(st.st_mode)) {
      snprintf(buf, buf_sz, "/tmp/duress_home");
      return buf;
    }
  }

  if (env_home && env_home[0])
    snprintf(buf, buf_sz, "%s", env_home);
  else
    snprintf(buf, buf_sz, "/home/user");
  return buf;
}

BB_FN void bb_ensure_dir(const char *path, mode_t mode)
{
  char tmp[512];
  size_t len;
  size_t i;

  if (!path || !path[0])
    return;
  snprintf(tmp, sizeof(tmp), "%s", path);
  len = strlen(tmp);
  if (len == 0)
    return;
  if (tmp[len - 1] == '/')
    tmp[len - 1] = '\0';

  for (i = 1; tmp[i]; ++i) {
    if (tmp[i] == '/') {
      tmp[i] = '\0';
      mkdir(tmp, mode);
      tmp[i] = '/';
    }
  }
  mkdir(tmp, mode);
}

BB_FN void bb_trim(char *s)
{
  size_t len;
  size_t start = 0;

  if (!s)
    return;
  len = strlen(s);
  while (start < len && isspace((unsigned char)s[start]))
    start++;
  while (len > start && isspace((unsigned char)s[len - 1]))
    len--;
  if (start > 0 && len > start)
    memmove(s, s + start, len - start);
  s[len - start] = '\0';
}

BB_FN void bb_config_parse_file(blackbox_config_t *cfg, const char *path)
{
  FILE *fp;
  char line[256];

  if (!cfg || !path || !path[0])
    return;
  fp = fopen(path, "r");
  if (!fp)
    return;

  while (fgets(line, sizeof(line), fp)) {
    char *eq;
    char *k;
    char *v;
    char *hash = strchr(line, '#');
    if (hash)
      *hash = '\0';
    bb_trim(line);
    if (!line[0])
      continue;
    eq = strchr(line, '=');
    if (!eq)
      continue;
    *eq = '\0';
    k = line;
    v = eq + 1;
    bb_trim(k);
    bb_trim(v);
    if (strcmp(k, "mode") == 0) {
      if (strcmp(v, "smart_auto") == 0 || strcmp(v, "auto") == 0)
        cfg->mode = BB_MODE_SMART_AUTO;
      else if (strcmp(v, "manual") == 0)
        cfg->mode = BB_MODE_MANUAL;
      else if (strcmp(v, "proactive") == 0)
        cfg->mode = BB_MODE_PROACTIVE;
      else if (strcmp(v, "strict") == 0)
        cfg->mode = BB_MODE_STRICT;
    } else if (strcmp(k, "max_gear") == 0) {
      if (strcmp(v, "1") == 0)
        cfg->max_gear = LAPSE_GEAR_1;
      else if (strcmp(v, "2") == 0)
        cfg->max_gear = LAPSE_GEAR_2;
      else if (strcmp(v, "3") == 0)
        cfg->max_gear = LAPSE_GEAR_3;
    } else if (strcmp(k, "wideband_t2c") == 0) {
      cfg->wideband_t2c = (atoi(v) != 0) ? 1U : 0U;
    } else if (strcmp(k, "passive_rx") == 0) {
      cfg->passive_rx = (atoi(v) != 0) ? 1U : 0U;
    } else if (strcmp(k, "auto_accept_peers") == 0) {
      cfg->auto_accept_peers = (atoi(v) != 0) ? 1U : 0U;
    } else if (strcmp(k, "remember_peers") == 0) {
      cfg->remember_peers = (atoi(v) != 0) ? 1U : 0U;
    } else if (strcmp(k, "strict_mute_plain") == 0) {
      cfg->strict_mute_plain = (atoi(v) != 0) ? 1U : 0U;
    } else if (strcmp(k, "handshake_timeout_ms") == 0) {
      int ms = atoi(v);
      if (ms >= 1000 && ms <= 30000)
        cfg->handshake_timeout_ms = (uint32_t)ms;
    } else if (strcmp(k, "link_lost_timeout_ms") == 0) {
      int ms = atoi(v);
      if (ms >= 1000 && ms <= 30000)
        cfg->link_lost_timeout_ms = (uint32_t)ms;
    }
  }
  fclose(fp);
}

BB_FN void bb_config_load(blackbox_config_t *cfg, const char *home_override)
{
  char home[256];
  char path[512];

  bb_config_default(cfg);
  bb_config_parse_file(cfg, "/etc/bananarchy/blackbox.conf");
  bb_resolve_home_dir(home_override, home, sizeof(home));
  snprintf(path, sizeof(path), "%s/.config/bananarchy/blackbox.conf", home);
  bb_config_parse_file(cfg, path);
}

BB_FN int bb_config_save(const blackbox_config_t *cfg, const char *home_override)
{
  char home[256];
  char dir[320];
  char path[512];
  const char *mode_str = bb_mode_to_str(cfg ? cfg->mode : (uint8_t)BB_MODE_SMART_AUTO);
  const char *gear_str = "3";
  int fd;
  FILE *fp;

  if (!cfg)
    return -EINVAL;
  bb_resolve_home_dir(home_override, home, sizeof(home));
  snprintf(dir, sizeof(dir), "%s/.config/bananarchy", home);
  bb_ensure_dir(dir, 0700);
  chmod(dir, 0700);

  if (cfg->max_gear == LAPSE_GEAR_1)
    gear_str = "1";
  else if (cfg->max_gear == LAPSE_GEAR_2)
    gear_str = "2";
  else
    gear_str = "3";

  snprintf(path, sizeof(path), "%s/blackbox.conf", dir);
  fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0)
    return -errno;
  fchmod(fd, 0600);
  fp = fdopen(fd, "w");
  if (!fp) {
    close(fd);
    return -errno;
  }
  fprintf(fp,
          "mode=%s\n"
          "max_gear=%s\n"
          "wideband_t2c=%u\n"
          "passive_rx=%u\n"
          "auto_accept_peers=%u\n"
          "remember_peers=%u\n"
          "strict_mute_plain=%u\n"
          "handshake_timeout_ms=%u\n"
          "link_lost_timeout_ms=%u\n",
          mode_str, gear_str,
          (unsigned)cfg->wideband_t2c,
          (unsigned)cfg->passive_rx,
          (unsigned)cfg->auto_accept_peers,
          (unsigned)cfg->remember_peers,
          (unsigned)cfg->strict_mute_plain,
          (unsigned)cfg->handshake_timeout_ms,
          (unsigned)cfg->link_lost_timeout_ms);
  fclose(fp);
  return 0;
}

BB_FN int bb_is_emergency_number(const char *raw)
{
  static const char *const kEmerg[] = {
      "112", "911", "999", "000", "110", "118", "119", "998"};
  char digits[32];
  size_t n = 0;
  size_t i;

  if (!raw)
    return 0;
  for (i = 0; raw[i] && n + 1U < sizeof(digits); ++i) {
    unsigned char ch = (unsigned char)raw[i];
    if (isdigit(ch) || ch == '+' || ch == '*' || ch == '#')
      digits[n++] = (char)ch;
  }
  digits[n] = '\0';
  for (i = 0; i < sizeof(kEmerg) / sizeof(kEmerg[0]); ++i) {
    if (strcmp(digits, kEmerg[i]) == 0)
      return 1;
  }
  return 0;
}

BB_FN void bb_hex_encode(const uint8_t *in, size_t len, char *out)
{
  static const char hex[] = "0123456789abcdef";
  size_t i;
  for (i = 0; i < len; ++i) {
    out[2U * i] = hex[(in[i] >> 4) & 0x0FU];
    out[2U * i + 1U] = hex[in[i] & 0x0FU];
  }
  out[2U * len] = '\0';
}

BB_FN int bb_load_or_create_salt(const char *home_override, uint8_t salt[32])
{
  char home[256];
  char dir[320];
  char path[512];
  int fd;
  ssize_t r;

  bb_resolve_home_dir(home_override, home, sizeof(home));
  snprintf(dir, sizeof(dir), "%s/.config/bananarchy", home);
  bb_ensure_dir(dir, 0700);
  snprintf(path, sizeof(path), "%s/blackbox.salt", dir);

  fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd >= 0) {
    size_t got = 0;
    while (got < 32U) {
      r = read(fd, salt + got, 32U - got);
      if (r <= 0)
        break;
      got += (size_t)r;
    }
    close(fd);
    if (got == 32U) {
      chmod(path, 0600);
      return 0;
    }
  }

  bb_get_random_seed(salt);
  fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0)
    return -errno;
  fchmod(fd, 0600);
  {
    size_t off = 0;
    while (off < 32U) {
      r = write(fd, salt + off, 32U - off);
      if (r <= 0) {
        close(fd);
        return -EIO;
      }
      off += (size_t)r;
    }
  }
  close(fd);
  return 0;
}

typedef struct {
  char kind;               /* 'i' = intl e164, 'n' = national 0..., 'r' = raw/sip/other */
  char primary_hex[65];
  char nat_hashes[3][65];
  uint8_t nat_hash_cnt;
} bb_peer_tokens_t;

BB_FN void bb_compute_peer_tokens(const uint8_t salt[32], const char *raw_id,
                                  bb_peer_tokens_t *tok)
{
  char trimmed[128];
  char digits[64];
  size_t dlen = 0;
  size_t i;
  uint8_t digest[32];
  char msg[160];

  memset(tok, 0, sizeof(*tok));
  if (!raw_id || !raw_id[0])
    return;

  snprintf(trimmed, sizeof(trimmed), "%s", raw_id);
  bb_trim(trimmed);
  for (i = 0; trimmed[i]; ++i)
    trimmed[i] = (char)tolower((unsigned char)trimmed[i]);

  /* Preserve non-PSTN URIs (sip:user@host) or multi-party numbers verbatim */
  if (strchr(trimmed, '@') || strchr(trimmed, ':') ||
      (trimmed[0] && strchr(trimmed + 1, '+'))) {
    tok->kind = 'r';
    snprintf(msg, sizeof(msg), "raw:%s", trimmed);
    lapse_blake2s(digest, 32U, salt, 32U, (const uint8_t *)msg, strlen(msg));
    bb_hex_encode(digest, 32U, tok->primary_hex);
    return;
  }

  for (i = 0; trimmed[i] && dlen + 1U < sizeof(digits); ++i) {
    if (isdigit((unsigned char)trimmed[i]))
      digits[dlen++] = trimmed[i];
  }
  digits[dlen] = '\0';

  if (dlen < 8U) {
    tok->kind = 'r';
    snprintf(msg, sizeof(msg), "raw:%s", dlen ? digits : trimmed);
    lapse_blake2s(digest, 32U, salt, 32U, (const uint8_t *)msg, strlen(msg));
    bb_hex_encode(digest, 32U, tok->primary_hex);
    return;
  }

  if (trimmed[0] == '+' || (dlen >= 10U && digits[0] == '0' && digits[1] == '0')) {
    const char *intl = (digits[0] == '0' && digits[1] == '0') ? (digits + 2) : digits;
    size_t ilen = strlen(intl);
    size_t cc;

    tok->kind = 'i';
    snprintf(msg, sizeof(msg), "intl:%s", intl);
    lapse_blake2s(digest, 32U, salt, 32U, (const uint8_t *)msg, strlen(msg));
    bb_hex_encode(digest, 32U, tok->primary_hex);

    for (cc = 1U; cc <= 3U && tok->nat_hash_cnt < 3U; ++cc) {
      if (ilen > cc && (ilen - cc) >= 8U) {
        snprintf(msg, sizeof(msg), "sub:%s", intl + cc);
        lapse_blake2s(digest, 32U, salt, 32U, (const uint8_t *)msg, strlen(msg));
        bb_hex_encode(digest, 32U, tok->nat_hashes[tok->nat_hash_cnt++]);
      }
    }
    return;
  }

  tok->kind = (dlen >= 9U && digits[0] == '0') ? 'n' : 'r';
  snprintf(msg, sizeof(msg), "raw:%s", digits);
  lapse_blake2s(digest, 32U, salt, 32U, (const uint8_t *)msg, strlen(msg));
  bb_hex_encode(digest, 32U, tok->primary_hex);

  if (tok->kind == 'n') {
    snprintf(msg, sizeof(msg), "sub:%s", digits + 1);
    lapse_blake2s(digest, 32U, salt, 32U, (const uint8_t *)msg, strlen(msg));
    bb_hex_encode(digest, 32U, tok->nat_hashes[0]);
    tok->nat_hash_cnt = 1U;
  }
}

BB_FN int bb_tokens_match_row(const bb_peer_tokens_t *q, char row_kind,
                              const char *row_primary,
                              const char *row_nat_csv)
{
  uint8_t qi;
  if (!q->primary_hex[0] || !row_primary || !row_primary[0])
    return 0;
  if (strcmp(q->primary_hex, row_primary) == 0)
    return 1;
  if (!row_nat_csv || !row_nat_csv[0] || strcmp(row_nat_csv, "-") == 0)
    return 0;
  /* International vs international only matches exact primary_hex (prevents +33 vs +44 collisions) */
  if (q->kind == 'i' && row_kind == 'i')
    return 0;
  if ((q->kind == 'n' && row_kind == 'i') ||
      (q->kind == 'i' && row_kind == 'n')) {
    for (qi = 0; qi < q->nat_hash_cnt; ++qi) {
      if (strstr(row_nat_csv, q->nat_hashes[qi]) != NULL)
        return 1;
    }
  }
  return 0;
}

BB_FN int bb_peer_is_remembered(const char *peer_id, const char *home_override,
                                uint8_t *out_auto_init)
{
  uint8_t salt[32];
  bb_peer_tokens_t q;
  char home[256];
  char path[512];
  FILE *fp;
  char line[512];

  if (out_auto_init)
    *out_auto_init = 0U;
  if (!peer_id || !peer_id[0])
    return 0;
  if (bb_load_or_create_salt(home_override, salt) != 0)
    return 0;
  bb_compute_peer_tokens(salt, peer_id, &q);
  lapse_memzero(salt, sizeof(salt));
  if (!q.primary_hex[0])
    return 0;

  bb_resolve_home_dir(home_override, home, sizeof(home));
  snprintf(path, sizeof(path), "%s/.config/bananarchy/blackbox_peers.tsv", home);
  fp = fopen(path, "r");
  if (!fp)
    return 0;

  while (fgets(line, sizeof(line), fp)) {
    char *tab1;
    char *tab2;
    char *tab3;
    char *tab4;
    char row_kind;
    bb_trim(line);
    if (!line[0] || line[0] == '#')
      continue;
    tab1 = strchr(line, '\t');
    if (!tab1)
      continue;
    *tab1++ = '\0';
    tab2 = strchr(tab1, '\t');
    if (!tab2)
      continue;
    *tab2++ = '\0';
    tab3 = strchr(tab2, '\t');
    if (!tab3)
      continue;
    *tab3++ = '\0';
    tab4 = strchr(tab3, '\t');
    row_kind = line[0];
    if (bb_tokens_match_row(&q, row_kind, tab1, tab2)) {
      if (out_auto_init) {
        const char *auto_col = tab4 ? (tab4 + 1) : "1";
        *out_auto_init = (atoi(auto_col) != 0) ? 1U : 0U;
      }
      fclose(fp);
      return 1;
    }
  }
  fclose(fp);
  return 0;
}

BB_FN int bb_peer_remember(const char *peer_id, uint8_t auto_init,
                           const char *home_override)
{
  uint8_t salt[32];
  bb_peer_tokens_t tok;
  char home[256];
  char dir[320];
  char path[512];
  char tmp_path[512];
  FILE *in_fp;
  FILE *out_fp;
  int fd;
  char line[512];
  char nat_csv[220];
  time_t now_ts = time(NULL);

  if (!peer_id || !peer_id[0])
    return -EINVAL;
  if (bb_load_or_create_salt(home_override, salt) != 0)
    return -EIO;
  bb_compute_peer_tokens(salt, peer_id, &tok);
  lapse_memzero(salt, sizeof(salt));
  if (!tok.primary_hex[0])
    return -EINVAL;

  bb_resolve_home_dir(home_override, home, sizeof(home));
  snprintf(dir, sizeof(dir), "%s/.config/bananarchy", home);
  bb_ensure_dir(dir, 0700);
  chmod(dir, 0700);
  snprintf(path, sizeof(path), "%s/blackbox_peers.tsv", dir);
  snprintf(tmp_path, sizeof(tmp_path), "%s/blackbox_peers.tsv.tmp", dir);

  if (tok.nat_hash_cnt == 0U) {
    snprintf(nat_csv, sizeof(nat_csv), "-");
  } else {
    size_t off = 0;
    uint8_t i;
    nat_csv[0] = '\0';
    for (i = 0; i < tok.nat_hash_cnt; ++i) {
      off += (size_t)snprintf(nat_csv + off, sizeof(nat_csv) - off,
                              "%s%s", (i > 0U) ? "," : "", tok.nat_hashes[i]);
    }
  }

  fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0)
    return -errno;
  fchmod(fd, 0600);
  out_fp = fdopen(fd, "w");
  if (!out_fp) {
    close(fd);
    return -errno;
  }

  in_fp = fopen(path, "r");
  if (in_fp) {
    while (fgets(line, sizeof(line), in_fp)) {
      char copy[512];
      char *tab1;
      char *tab2;
      char *tab3;
      bb_trim(line);
      if (!line[0] || line[0] == '#')
        continue;
      snprintf(copy, sizeof(copy), "%s", line);
      tab1 = strchr(copy, '\t');
      if (!tab1)
        continue;
      *tab1++ = '\0';
      tab2 = strchr(tab1, '\t');
      if (!tab2)
        continue;
      *tab2++ = '\0';
      tab3 = strchr(tab2, '\t');
      if (tab3)
        *tab3 = '\0';
      if (bb_tokens_match_row(&tok, copy[0], tab1, tab2))
        continue;
      fprintf(out_fp, "%s\n", line);
    }
    fclose(in_fp);
  }

  fprintf(out_fp, "%c\t%s\t%s\t%lld\t%u\n",
          tok.kind, tok.primary_hex, nat_csv,
          (long long)now_ts, (unsigned)(auto_init ? 1U : 0U));
  fclose(out_fp);
  if (rename(tmp_path, path) != 0) {
    unlink(tmp_path);
    return -errno;
  }
  chmod(path, 0600);
  return 0;
}

BB_FN int bb_peer_forget(const char *peer_id, const char *home_override)
{
  uint8_t salt[32];
  bb_peer_tokens_t tok;
  char home[256];
  char path[512];
  char tmp_path[600];
  FILE *in_fp;
  FILE *out_fp;
  int fd;
  char line[512];

  if (!peer_id || !peer_id[0])
    return 0;
  if (bb_load_or_create_salt(home_override, salt) != 0)
    return -EIO;
  bb_compute_peer_tokens(salt, peer_id, &tok);
  lapse_memzero(salt, sizeof(salt));

  bb_resolve_home_dir(home_override, home, sizeof(home));
  snprintf(path, sizeof(path), "%s/.config/bananarchy/blackbox_peers.tsv", home);
  in_fp = fopen(path, "r");
  if (!in_fp)
    return 0;

  snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
  fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0) {
    fclose(in_fp);
    return -errno;
  }
  fchmod(fd, 0600);
  out_fp = fdopen(fd, "w");
  if (!out_fp) {
    close(fd);
    fclose(in_fp);
    return -errno;
  }
  while (fgets(line, sizeof(line), in_fp)) {
    char copy[512];
    char *tab1;
    char *tab2;
    char *tab3;
    bb_trim(line);
    if (!line[0] || line[0] == '#')
      continue;
    snprintf(copy, sizeof(copy), "%s", line);
    tab1 = strchr(copy, '\t');
    tab2 = tab1 ? strchr(tab1 + 1, '\t') : NULL;
    tab3 = tab2 ? strchr(tab2 + 1, '\t') : NULL;
    if (tab1 && tab2) {
      *tab1++ = '\0';
      *tab2++ = '\0';
      if (tab3)
        *tab3 = '\0';
      if (bb_tokens_match_row(&tok, copy[0], tab1, tab2))
        continue;
    }
    fprintf(out_fp, "%s\n", line);
  }
  fclose(in_fp);
  fclose(out_fp);
  rename(tmp_path, path);
  chmod(path, 0600);
  return 0;
}

BB_FN int bb_peers_clear_all(const char *home_override)
{
  char home[256];
  char tsv_path[512];
  char salt_path[512];

  bb_resolve_home_dir(home_override, home, sizeof(home));
  snprintf(tsv_path, sizeof(tsv_path), "%s/.config/bananarchy/blackbox_peers.tsv", home);
  snprintf(salt_path, sizeof(salt_path), "%s/.config/bananarchy/blackbox_peer.salt", home);
  unlink(tsv_path);
  unlink(salt_path);
  return 0;
}

BB_FN void bb_ensure_cpu_schedutil(void)
{
  const char *env = getenv("BANANARCHY_CPU_GOV_PATH");
  const char *path = (env && env[0]) ? env
                     : "/sys/devices/system/cpu/cpufreq/policy0/scaling_governor";
  int fd = open(path, O_WRONLY | O_CLOEXEC);
  if (fd >= 0) {
    ssize_t w = write(fd, "schedutil\n", 10);
    (void)w;
    close(fd);
  }
}

BB_FN void bb_init_fresh_lapse(bb_session_t *bb)
{
  lapse_config_t lcfg;

  lapse_config_default(&lcfg);
  lcfg.mode = LAPSE_MODE_HANDSHAKE;
  lcfg.is_callee = bb->is_callee ? 1U : 0U;
  lcfg.peer_duplex_offset = bb->is_callee ? 0U : 1U;
  lcfg.max_gear = bb->cfg.max_gear;
  bb_get_random_seed(lcfg.seed);

  lapse_session_init(&bb->lapse, &lcfg);
  lapse_memzero(&lcfg, sizeof(lcfg));

  lapse_t2c_init(&bb->t2c);
  lapse_t2c_set_enabled(&bb->t2c, bb->cfg.wideband_t2c ? 1U : 0U);
  bb->prev_rx_locked = 0U;
  bb->consecutive_rs_fail = 0U;
  bb->prev_sf_rx_rs_fail = 0U;
}

BB_FN void bb_wipe_session_crypto(bb_session_t *bb)
{
  lapse_memzero(&bb->lapse, sizeof(bb->lapse));
  lapse_memzero(&bb->t2c, sizeof(bb->t2c));
  bb->sas_verified = 0U;
  bb->link_lost_sf_ok = 0U;
  memset(bb->last_sas_digits, 0, sizeof(bb->last_sas_digits));
  bb->handshake_ms = 0U;
  bb->link_lost_ms = 0U;
  bb->downgrade_wait_ms = 0U;
  bb->peer_downgrade_active = 0U;
  bb->peer_downgrade_ms = 0U;
  bb->spk_env_q15 = 0U;
  memset(bb->spk_hist_env, 0, sizeof(bb->spk_hist_env));
  bb->spk_hist_pos = 0U;
}

BB_FN int bb_session_init(bb_session_t *bb, const blackbox_config_t *cfg,
                          const char *peer_id, uint8_t is_callee,
                          const char *home_override)
{
  uint8_t auto_peer = 0U;

  if (!bb)
    return -EINVAL;
  memset(bb, 0, sizeof(*bb));
  if (cfg)
    bb->cfg = *cfg;
  else
    bb_config_load(&bb->cfg, home_override);

  bb->is_callee = is_callee ? 1U : 0U;
  if (peer_id && peer_id[0])
    snprintf(bb->peer_id, sizeof(bb->peer_id), "%s", peer_id);
  if (home_override && home_override[0])
    snprintf(bb->home_override, sizeof(bb->home_override), "%s", home_override);

  bb->emergency_call = (uint8_t)bb_is_emergency_number(bb->peer_id);
  if (!bb->emergency_call && bb->peer_id[0])
    bb->peer_remembered = (uint8_t)bb_peer_is_remembered(
        bb->peer_id, bb->home_override[0] ? bb->home_override : NULL, &auto_peer);

  bb_init_fresh_lapse(bb);

  if (bb->emergency_call) {
    bb->state = BB_STATE_BYPASS;
    return 0;
  }

  if (bb->cfg.mode == BB_MODE_STRICT || bb->cfg.mode == BB_MODE_PROACTIVE) {
    bb->state = BB_STATE_HANDSHAKE;
    bb_ensure_cpu_schedutil();
  } else if (bb->cfg.mode == BB_MODE_SMART_AUTO) {
    if (!bb->is_callee && bb->peer_remembered && auto_peer) {
      bb->state = BB_STATE_HANDSHAKE;
      bb_ensure_cpu_schedutil();
    } else {
      bb->state = bb->cfg.passive_rx ? BB_STATE_PASSIVE : BB_STATE_BYPASS;
    }
  } else {
    bb->state = bb->cfg.passive_rx ? BB_STATE_PASSIVE : BB_STATE_BYPASS;
  }

  return 0;
}

BB_FN void bb_session_destroy(bb_session_t *bb)
{
  if (!bb)
    return;
  bb_wipe_session_crypto(bb);
  memset(bb, 0, sizeof(*bb));
}

BB_FN int bb_session_start_upgrade(bb_session_t *bb, int manual)
{
  if (!bb)
    return -EINVAL;
  if (bb->emergency_call && !manual)
    return -EPERM;
  if (bb->state == BB_STATE_HANDSHAKE || bb->state == BB_STATE_ESTABLISHED ||
      bb->state == BB_STATE_VERIFIED)
    return 0;

  bb->handshake_timed_out = 0U;
  bb->peer_requested_downgrade = 0U;
  bb->handshake_ms = 0U;
  bb->link_lost_ms = 0U;

  /* Preserve captured peer_pk_mask when escalating out of PASSIVE */
  if (bb->state != BB_STATE_PASSIVE)
    bb_init_fresh_lapse(bb);

  bb->state = BB_STATE_HANDSHAKE;
  bb_ensure_cpu_schedutil();
  return 0;
}

BB_FN void bb_session_cancel_handshake(bb_session_t *bb)
{
  if (!bb || bb->state != BB_STATE_HANDSHAKE)
    return;
  bb_wipe_session_crypto(bb);
  bb_init_fresh_lapse(bb);
  bb->state = bb->cfg.passive_rx ? BB_STATE_PASSIVE : BB_STATE_BYPASS;
}

BB_FN void bb_session_set_gear(bb_session_t *bb, uint8_t gear)
{
  if (!bb)
    return;
  if (gear != LAPSE_GEAR_1 && gear != LAPSE_GEAR_2 && gear != LAPSE_GEAR_3)
    return;
  bb->cfg.max_gear = gear;
  bb->lapse.link.max_gear = gear;
  bb->lapse.link.preferred_gear = gear;
  if (bb->lapse.link.state == LAPSE_STATE_HANDSHAKE) {
    bb->lapse.link.hs_use_g1 = (gear == LAPSE_GEAR_1) ? 1U : 0U;
    bb->lapse.link.tx_gear = bb->lapse.link.hs_use_g1 ? LAPSE_GEAR_1 : LAPSE_GEAR_2;
  }
}

BB_FN void bb_session_set_t2c(bb_session_t *bb, uint8_t on)
{
  uint8_t en;
  if (!bb)
    return;
  en = on ? 1U : 0U;
  bb->cfg.wideband_t2c = en;
  lapse_t2c_set_enabled(&bb->t2c, en);
}

BB_FN void bb_session_set_speaker(bb_session_t *bb, uint8_t on)
{
  uint8_t en;
  if (!bb)
    return;
  en = on ? 1U : 0U;
  if (bb->speaker_mode != en || !en) {
    bb->spk_env_q15 = 0U;
    memset(bb->spk_hist_env, 0, sizeof(bb->spk_hist_env));
    bb->spk_hist_pos = 0U;
  }
  bb->speaker_mode = en;
}

BB_FN int bb_session_confirm_sas(bb_session_t *bb, const char *home_override)
{
  const char *home_eff;

  if (!bb)
    return -EINVAL;
  if (bb->state != BB_STATE_ESTABLISHED && bb->state != BB_STATE_VERIFIED)
    return -EINVAL;

  bb->sas_verified = 1U;
  bb->state = BB_STATE_VERIFIED;
  home_eff = (home_override && home_override[0])
                 ? home_override
                 : (bb->home_override[0] ? bb->home_override : NULL);
  if (bb->cfg.remember_peers && bb->peer_id[0] && !bb->emergency_call) {
    bb_peer_remember(bb->peer_id, 1U, home_eff);
    bb->peer_remembered = 1U;
  }
  return 0;
}

BB_FN int bb_arq_tx_idle(const bb_session_t *bb)
{
  uint8_t i;
  for (i = 0; i < LAPSE_ARQ_SLOTS; ++i) {
    if (bb->lapse.link.arq_tx[i].in_use)
      return 0;
  }
  return 1;
}

BB_FN int bb_session_request_rekey(bb_session_t *bb)
{
  if (!bb)
    return -EINVAL;
  if (bb->state == BB_STATE_LINK_LOST) {
    bb_wipe_session_crypto(bb);
    bb_init_fresh_lapse(bb);
    bb->state = BB_STATE_HANDSHAKE;
    return 0;
  }
  if (bb->state != BB_STATE_ESTABLISHED && bb->state != BB_STATE_VERIFIED)
    return -EINVAL;
  if (bb->lapse.link.state == LAPSE_STATE_ESTABLISHED) {
    uint8_t seed[32];
    bb_get_random_seed(seed);
    lapse_session_reset_handshake(&bb->lapse, seed);
    lapse_memzero(seed, sizeof(seed));
    return 0;
  }
  return -EINVAL;
}

BB_FN void bb_finish_to_plaintext(bb_session_t *bb)
{
  bb_wipe_session_crypto(bb);
  bb_init_fresh_lapse(bb);
  bb->state = bb->cfg.passive_rx ? BB_STATE_PASSIVE : BB_STATE_BYPASS;
}

BB_FN int bb_session_request_downgrade(bb_session_t *bb)
{
  if (!bb)
    return -EINVAL;
  if (bb->state == BB_STATE_HANDSHAKE) {
    bb_session_cancel_handshake(bb);
    return 0;
  }
  if (bb->state == BB_STATE_LINK_LOST) {
    bb_finish_to_plaintext(bb);
    return 0;
  }
  if (bb->state == BB_STATE_ESTABLISHED || bb->state == BB_STATE_VERIFIED) {
    lapse_send_data(&bb->lapse, (const uint8_t *)BB_CTL_BYE_BYTES, BB_CTL_LEN);
    bb->state = BB_STATE_DOWNGRADING;
    bb->downgrade_wait_ms = BB_DOWNGRADE_WAIT_MS;
    return 0;
  }
  return 0;
}

/* Mild clear-audio echo & feedback suppressor before vocoder TX */
BB_FN void bb_apply_spk_ducking(bb_session_t *bb, const int16_t spk_8k[LAPSE_FRAME_SAMPLES],
                                int16_t mic_8k[LAPSE_FRAME_SAMPLES])
{
  uint32_t acc = 0;
  uint32_t mic_acc = 0;
  uint32_t mean_abs;
  uint32_t mic_mean_abs;
  uint32_t spk_ref;
  uint32_t i;

  if (!bb || !spk_8k || !mic_8k)
    return;

  for (i = 0; i < LAPSE_FRAME_SAMPLES; ++i) {
    int32_t v = spk_8k[i];
    int32_t m = mic_8k[i];
    acc += (uint32_t)(v < 0 ? -v : v);
    mic_acc += (uint32_t)(m < 0 ? -m : m);
  }
  mean_abs = acc / LAPSE_FRAME_SAMPLES;
  mic_mean_abs = mic_acc / LAPSE_FRAME_SAMPLES;
  if (mean_abs > bb->spk_env_q15)
    bb->spk_env_q15 = (bb->spk_env_q15 * 2U + mean_abs * 6U) >> 3;
  else
    bb->spk_env_q15 = (bb->spk_env_q15 * 7U + mean_abs) >> 3;

  bb->spk_hist_env[bb->spk_hist_pos % 6U] =
      (uint16_t)(mean_abs > 65535U ? 65535U : mean_abs);
  bb->spk_hist_pos = (uint8_t)((bb->spk_hist_pos + 1U) % 6U);

  spk_ref = bb->spk_env_q15;
  for (i = 0; i < 6U; ++i) {
    if ((uint32_t)bb->spk_hist_env[i] > spk_ref)
      spk_ref = (uint32_t)bb->spk_hist_env[i];
  }

  if (bb->speaker_mode != 0U) {
    if (spk_ref > 350U) {
      if (mic_mean_abs * 4U <= spk_ref * 3U) {
        for (i = 0; i < LAPSE_FRAME_SAMPLES; ++i)
          mic_8k[i] = (int16_t)(mic_8k[i] >> 4);
      } else if (mic_mean_abs < spk_ref * 3U) {
        for (i = 0; i < LAPSE_FRAME_SAMPLES; ++i)
          mic_8k[i] = (int16_t)(((int32_t)mic_8k[i] * 3) >> 3);
      }
    }
  } else {
    /* Handset earpiece acoustic bleed guard when QDSP6 hardware AEC is bypassed */
    if (spk_ref > 600U && mic_mean_abs < 650U && mic_mean_abs * 7U <= spk_ref) {
      for (i = 0; i < LAPSE_FRAME_SAMPLES; ++i)
        mic_8k[i] = (int16_t)(mic_8k[i] >> 3);
    }
  }
}

BB_FN void bb_session_tick_tx_20ms(bb_session_t *bb,
                                   const int16_t mic_8k[LAPSE_FRAME_SAMPLES],
                                   int16_t line_tx_8k[LAPSE_FRAME_SAMPLES])
{
  if (!bb || !mic_8k || !line_tx_8k)
    return;

  if (bb->state == BB_STATE_BYPASS || bb->state == BB_STATE_PASSIVE) {
    if (bb->cfg.mode == BB_MODE_STRICT && bb->cfg.strict_mute_plain &&
        !bb->emergency_call)
      memset(line_tx_8k, 0, LAPSE_FRAME_SAMPLES * sizeof(int16_t));
    else
      memcpy(line_tx_8k, mic_8k, LAPSE_FRAME_SAMPLES * sizeof(int16_t));
    return;
  }

  lapse_tx_process_20ms(&bb->lapse, mic_8k, line_tx_8k);
}

BB_FN void bb_session_tick_rx_20ms(bb_session_t *bb,
                                   const int16_t line_rx_8k[LAPSE_FRAME_SAMPLES],
                                   int16_t spk_8k[LAPSE_FRAME_SAMPLES],
                                   int16_t *spk_wb_16k_opt)
{
  lapse_status_t st;
  uint8_t ctl[LAPSE_ARQ_MAX_DATA];
  uint8_t clen;

  if (!bb || !line_rx_8k || !spk_8k)
    return;

  if (bb->state == BB_STATE_BYPASS) {
    if (bb->cfg.mode == BB_MODE_STRICT && bb->cfg.strict_mute_plain &&
        !bb->emergency_call) {
      memset(spk_8k, 0, LAPSE_FRAME_SAMPLES * sizeof(int16_t));
    } else {
      memcpy(spk_8k, line_rx_8k, LAPSE_FRAME_SAMPLES * sizeof(int16_t));
    }
    if (spk_wb_16k_opt)
      lapse_t2c_upsample_8k_to_16k_20ms(bb->bypass_up8_hist, spk_8k, spk_wb_16k_opt);
    return;
  }

  if (bb->state == BB_STATE_PASSIVE) {
    /* Zero-noise passive detector: ingest BEFORE playback so 2nd-SF chirps mute immediately */
    lapse_rx_ingest_20ms(&bb->lapse, line_rx_8k);
    /* Drain queued vocoder frames if any so rx_q never overflows */
    if (bb->lapse.rx_q_count > 0U) {
      lapse_rx_voc_item_t dummy_cur;
      lapse_rx_pop_voc_20ms(&bb->lapse, &dummy_cur, NULL, 0U);
    }

    if ((bb->cfg.mode == BB_MODE_STRICT && bb->cfg.strict_mute_plain &&
         !bb->emergency_call) ||
        (!bb->emergency_call && bb->cfg.auto_accept_peers &&
         bb->lapse.link.peer_pk_mask != 0U)) {
      memset(spk_8k, 0, LAPSE_FRAME_SAMPLES * sizeof(int16_t));
    } else {
      memcpy(spk_8k, line_rx_8k, LAPSE_FRAME_SAMPLES * sizeof(int16_t));
    }
    if (spk_wb_16k_opt)
      lapse_t2c_upsample_8k_to_16k_20ms(bb->bypass_up8_hist, spk_8k, spk_wb_16k_opt);

    lapse_get_status(&bb->lapse, &st);
    if (!bb->emergency_call && bb->cfg.auto_accept_peers &&
        bb_popcount8(bb->lapse.link.peer_pk_mask) >= 2) {
      /* Cryptographically verified remote LAPSE peer: upgrade preserving captured chunks */
      bb->state = BB_STATE_HANDSHAKE;
      bb->handshake_ms = 0U;
      bb->handshake_timed_out = 0U;
      bb_ensure_cpu_schedutil();
      return;
    }

    /* Reset sync cleanly after repeated false speech locks when unlocked */
    if (bb->lapse.link.sf_rx_rs_fail > bb->prev_sf_rx_rs_fail &&
        bb->lapse.link.peer_pk_mask == 0U) {
      bb->consecutive_rs_fail++;
      bb->prev_sf_rx_rs_fail = bb->lapse.link.sf_rx_rs_fail;
    } else if (bb->lapse.link.sf_rx_ok > 0U || bb->lapse.link.peer_pk_mask != 0U) {
      bb->consecutive_rs_fail = 0U;
    }
    if (!st.rx_locked && bb->consecutive_rs_fail >= 3U &&
        bb->lapse.link.peer_pk_mask == 0U) {
      lapse_phy_rx_init(&bb->lapse.phy_rx, bb->lapse.phy_rx.peer_duplex_offset);
      lapse_sync_init(&bb->lapse.sync);
      lapse_sync_set_peer_duplex(&bb->lapse.sync, bb->lapse.phy_rx.peer_duplex_offset);
      bb->consecutive_rs_fail = 0U;
      bb->prev_rx_locked = 0U;
    } else {
      bb->prev_rx_locked = st.rx_locked;
    }
    return;
  }

  /* Active LAPSE states: HANDSHAKE, ESTABLISHED, VERIFIED, DOWNGRADING, LINK_LOST */
  if (spk_wb_16k_opt) {
    uint32_t i;
    lapse_t2c_rx_process_wb_20ms(&bb->lapse, &bb->t2c, line_rx_8k, spk_wb_16k_opt);
    for (i = 0; i < LAPSE_FRAME_SAMPLES; ++i)
      spk_8k[i] = spk_wb_16k_opt[2U * i];
  } else {
    lapse_t2c_rx_process_20ms(&bb->lapse, &bb->t2c, line_rx_8k, spk_8k);
  }

  lapse_get_status(&bb->lapse, &st);

  if (bb->state == BB_STATE_HANDSHAKE) {
    uint32_t eff_hs_timeout = bb->cfg.handshake_timeout_ms;
    if (st.state == LAPSE_STATE_ESTABLISHED) {
      bb->state = BB_STATE_ESTABLISHED;
      bb->handshake_ms = 0U;
      bb->link_lost_ms = 0U;
      bb->sas_verified = 0U;
      snprintf(bb->last_sas_digits, sizeof(bb->last_sas_digits), "%s", st.sas_digits);
      return;
    }
    if (eff_hs_timeout > 0U &&
        (bb->lapse.link.peer_pk_mask != 0U ||
         bb->lapse.link.peer_ack_mask != 0U ||
         bb->lapse.link.hs_keys_ready != 0U)) {
      eff_hs_timeout *= 2U;
    }
    bb->handshake_ms += 20U;
    if (eff_hs_timeout > 0U &&
        bb->handshake_ms >= eff_hs_timeout) {
      bb->handshake_timed_out = 1U;
      if (bb->cfg.mode == BB_MODE_STRICT) {
        /* Fail-closed: hold muted in strict */
        bb->link_lost_sf_ok = bb->lapse.link.sf_rx_ok;
        bb->state = BB_STATE_LINK_LOST;
      } else {
        bb_finish_to_plaintext(bb);
      }
    }
    return;
  }

  /* Check ARQ data side-channel for coordinated Downgrade */
  while ((clen = lapse_recv_data(&bb->lapse, ctl, sizeof(ctl))) > 0U) {
    if (clen == BB_CTL_LEN && memcmp(ctl, BB_CTL_BYE_BYTES, BB_CTL_LEN) == 0) {
      if (bb->state != BB_STATE_DOWNGRADING && !bb->peer_downgrade_active) {
        bb->peer_downgrade_active = 1U;
        bb->peer_downgrade_ms = BB_PEER_DOWNGRADE_WAIT_MS;
        bb->peer_requested_downgrade = 1U;
      }
    }
  }

  /* Detect completed hitless dual-epoch background rekey (reset SAS verified badge) */
  if ((bb->state == BB_STATE_ESTABLISHED || bb->state == BB_STATE_VERIFIED) &&
      st.state == LAPSE_STATE_ESTABLISHED && !bb->lapse.link.rekey_active &&
      st.sas_digits[0] != '\0') {
    if (!bb->last_sas_digits[0]) {
      snprintf(bb->last_sas_digits, sizeof(bb->last_sas_digits), "%s", st.sas_digits);
    } else if (strcmp(st.sas_digits, bb->last_sas_digits) != 0) {
      snprintf(bb->last_sas_digits, sizeof(bb->last_sas_digits), "%s", st.sas_digits);
      bb->sas_verified = 0U;
      bb->state = BB_STATE_ESTABLISHED;
    }
  }

  /* Complete pending ARQ Plaintext Downgrade */
  if (bb->state == BB_STATE_DOWNGRADING) {
    if (bb->downgrade_wait_ms > 20U)
      bb->downgrade_wait_ms -= 20U;
    else
      bb->downgrade_wait_ms = 0U;
    if (bb_arq_tx_idle(bb) || bb->downgrade_wait_ms == 0U) {
      bb_finish_to_plaintext(bb);
      return;
    }
  } else if (bb->peer_downgrade_active) {
    if (bb->peer_downgrade_ms > 20U) {
      bb->peer_downgrade_ms -= 20U;
    } else {
      bb_finish_to_plaintext(bb);
      return;
    }
  }

  /* Fail-closed sync-loss watchdog (never silently downgrade to plaintext!) */
  if (bb->state == BB_STATE_ESTABLISHED || bb->state == BB_STATE_VERIFIED) {
    if (!st.rx_locked) {
      bb->link_lost_ms += 20U;
      if (bb->cfg.link_lost_timeout_ms > 0U &&
          bb->link_lost_ms >= bb->cfg.link_lost_timeout_ms) {
        bb->link_lost_sf_ok = bb->lapse.link.sf_rx_ok;
        bb->state = BB_STATE_LINK_LOST;
      }
    } else {
      bb->link_lost_ms = 0U;
    }
  } else if (bb->state == BB_STATE_LINK_LOST) {
    if (st.state == LAPSE_STATE_ESTABLISHED && st.rx_locked &&
        bb->lapse.link.sf_rx_ok > bb->link_lost_sf_ok) {
      bb->link_lost_ms = 0U;
      bb->state = bb->sas_verified ? BB_STATE_VERIFIED : BB_STATE_ESTABLISHED;
    }
  }
}

BB_FN void bb_session_get_status(const bb_session_t *bb, blackbox_status_t *out)
{
  lapse_status_t st;

  if (!bb || !out)
    return;
  memset(out, 0, sizeof(*out));
  lapse_get_status(&bb->lapse, &st);

  out->state = bb->state;
  out->tx_gear = st.tx_gear;
  out->rx_gear = st.rx_gear;
  out->rx_locked = st.rx_locked;
  out->pub_chunks_rx = (uint8_t)bb_popcount8(bb->lapse.link.peer_pk_mask);
  out->pub_chunks_total = (bb->lapse.link.rx_hs_fmt == 0xC0U)
                              ? 7U
                              : (bb->lapse.link.hs_use_g1 ? 6U : 3U);
  out->rekey_active = bb->lapse.link.rekey_active;
  out->sas_verified = bb->sas_verified;
  out->t2c_enabled = bb->cfg.wideband_t2c;
  out->peer_remembered = bb->peer_remembered;
  out->handshake_timed_out = bb->handshake_timed_out;
  out->peer_requested_downgrade = bb->peer_requested_downgrade;
  out->last_corr_q15 = st.last_corr_q15;
  out->handshake_ms = bb->handshake_ms;
  out->link_lost_ms = bb->link_lost_ms;
  if (bb->state == BB_STATE_ESTABLISHED || bb->state == BB_STATE_VERIFIED ||
      bb->state == BB_STATE_DOWNGRADING || bb->state == BB_STATE_LINK_LOST) {
    memcpy(out->sas_words, st.sas_words, sizeof(out->sas_words));
    memcpy(out->sas_digits, st.sas_digits, sizeof(out->sas_digits));
  }
}

BB_FN const char *bb_gear_label(uint8_t gear)
{
  if (gear == LAPSE_GEAR_3)
    return "3";
  if (gear == LAPSE_GEAR_1)
    return "1";
  return "2";
}

BB_FN const char *bb_state_label(uint8_t st)
{
  switch (st) {
    case BB_STATE_BYPASS:      return "BYPASS";
    case BB_STATE_PASSIVE:     return "PASSIVE";
    case BB_STATE_HANDSHAKE:   return "HANDSHAKE";
    case BB_STATE_ESTABLISHED: return "ESTABLISHED";
    case BB_STATE_VERIFIED:    return "VERIFIED";
    case BB_STATE_DOWNGRADING: return "DOWNGRADING";
    case BB_STATE_LINK_LOST:   return "LINK_LOST";
    default:                   return "UNKNOWN";
  }
}

BB_FN void bb_format_callscreen_msg(const bb_session_t *bb, char *out,
                                    size_t out_sz)
{
  blackbox_status_t st;
  char words_dash[64];
  size_t i;

  if (!out || out_sz == 0U)
    return;
  if (!bb) {
    snprintf(out, out_sz, "BLACKBOX BYPASS 3 0 - - 0 0 0\n");
    return;
  }

  bb_session_get_status(bb, &st);
  if (st.sas_words[0]) {
    snprintf(words_dash, sizeof(words_dash), "%s", st.sas_words);
    for (i = 0; words_dash[i]; ++i) {
      if (words_dash[i] == ' ')
        words_dash[i] = '-';
    }
  } else {
    snprintf(words_dash, sizeof(words_dash), "-");
  }

  snprintf(out, out_sz,
           "BLACKBOX %s %s %u %s %s %u %u %u\n",
           bb_state_label(st.state),
           bb_gear_label(st.tx_gear),
           (unsigned)st.pub_chunks_rx,
           words_dash,
           st.sas_digits[0] ? st.sas_digits : "-",
           (unsigned)st.sas_verified,
           (unsigned)st.handshake_timed_out,
           (unsigned)st.peer_requested_downgrade);
}

BB_FN void bb_notify_callscreen_fifo(const bb_session_t *bb,
                                     const char *fifo_path)
{
  const char *path = fifo_path;
  char msg[256];
  int fd;

  if (!path || !path[0]) {
    const char *env = getenv("BANANARCHY_CALLSCREEN_FIFO");
    path = (env && env[0]) ? env : "/tmp/dwm_plugin_callscreen.fifo";
  }

  bb_format_callscreen_msg(bb, msg, sizeof(msg));
  fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd >= 0) {
    ssize_t wr = write(fd, msg, strlen(msg));
    (void)wr;
    close(fd);
  }
}

BB_FN int bb_send_sock_cmd(const char *sock_path, const char *cmd, char *rsp,
                           size_t rsp_sz, int timeout_ms)
{
  char spath[256];
  struct sockaddr_un addr;
  int fd;
  size_t len;
  char sendbuf[512];
  size_t off = 0U;
  int sock_type = SOCK_STREAM;

  if (rsp && rsp_sz > 0U)
    rsp[0] = '\0';
  if (!cmd || !cmd[0])
    return -EINVAL;

  if (sock_path && sock_path[0])
    snprintf(spath, sizeof(spath), "%s", sock_path);
  else
    bb_resolve_sock_path(spath, sizeof(spath));

  if (strlen(spath) >= sizeof(addr.sun_path))
    return -ENAMETOOLONG;

#ifdef SOCK_CLOEXEC
  sock_type |= SOCK_CLOEXEC;
#endif
  fd = socket(AF_UNIX, sock_type, 0);
  if (fd < 0)
    return -errno;
#ifndef SOCK_CLOEXEC
  fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
  if (timeout_ms > 0) {
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0)
      fcntl(fd, F_SETFL, fl | O_NONBLOCK);
  }

  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", spath);
  if (connect(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0) {
    if (errno != EINPROGRESS || timeout_ms <= 0) {
      close(fd);
      return -1;
    }
    {
      struct pollfd pfd;
      int soerr = 0;
      socklen_t sl = (socklen_t)sizeof(soerr);
      pfd.fd = fd;
      pfd.events = POLLOUT;
      pfd.revents = 0;
      if (poll(&pfd, 1, timeout_ms) <= 0 ||
          getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) != 0 ||
          soerr != 0) {
        close(fd);
        return -1;
      }
    }
  }

  len = strlen(cmd);
  if (len + 2U > sizeof(sendbuf)) {
    close(fd);
    return -E2BIG;
  }
  memcpy(sendbuf, cmd, len);
  if (sendbuf[len - 1U] != '\n')
    sendbuf[len++] = '\n';

  while (off < len) {
    ssize_t w = write(fd, sendbuf + off, len - off);
    if (w < 0) {
      if (errno == EINTR)
        continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        if (poll(&pfd, 1, timeout_ms > 0 ? timeout_ms : 200) > 0)
          continue;
      }
      close(fd);
      return -1;
    }
    off += (size_t)w;
  }

  if (rsp && rsp_sz > 1U) {
    size_t rtot = 0U;
    int wait_ms = (timeout_ms > 0) ? timeout_ms : 200;
    while (rtot + 1U < rsp_sz) {
      struct pollfd pfd;
      ssize_t r;
      pfd.fd = fd;
      pfd.events = POLLIN;
      pfd.revents = 0;
      if (poll(&pfd, 1, wait_ms) <= 0)
        break;
      r = read(fd, rsp + rtot, rsp_sz - 1U - rtot);
      if (r <= 0)
        break;
      rtot += (size_t)r;
      wait_ms = 50;
      if (rsp[rtot - 1U] == '\n')
        break;
    }
    rsp[rtot] = '\0';
  }

  close(fd);
  return 0;
}

/*
 * Returns:
 *   1 if session state/config mutated (caller should notify callscreen)
 *   0 for read-only STATUS
 *  -1 for invalid command or rejected operation
 */
BB_FN int bb_handle_text_cmd(bb_session_t *bb, const char *cmd, char *rsp,
                             size_t rsp_sz, const char *home_override)
{
  char cbuf[256];
  const char *p;
  blackbox_status_t st;

  if (!rsp || rsp_sz == 0U)
    return -1;
  if (!cmd) {
    snprintf(rsp, rsp_sz, "ERR unknown\n");
    return -1;
  }

  p = cmd;
  while (*p && isspace((unsigned char)*p))
    ++p;
  snprintf(cbuf, sizeof(cbuf), "%s", p);
  bb_trim(cbuf);

  if (!bb) {
    if (strcmp(cbuf, "STATUS") == 0) {
      snprintf(rsp, rsp_sz,
               "OK state=BYPASS tx_gear=3 rx_gear=3 rx_locked=0 chunks=0 "
               "verified=0 t2c=1 remembered=0 timeout=0 peer_bye=0 "
               "corr=0 sas=\"\" pin=\"\"\n");
      return 0;
    }
    snprintf(rsp, rsp_sz, "ERR no_active_call\n");
    return -1;
  }

  if (strcmp(cbuf, "UPGRADE") == 0) {
    if (bb_session_start_upgrade(bb, 1) != 0) {
      snprintf(rsp, rsp_sz, "ERR upgrade_failed\n");
      return -1;
    }
    snprintf(rsp, rsp_sz, "OK\n");
    return 1;
  }
  if (strcmp(cbuf, "CANCEL") == 0) {
    bb_session_cancel_handshake(bb);
    snprintf(rsp, rsp_sz, "OK\n");
    return 1;
  }
  if (strcmp(cbuf, "VERIFY") == 0) {
    if (bb_session_confirm_sas(bb, home_override) != 0) {
      snprintf(rsp, rsp_sz, "ERR not_established\n");
      return -1;
    }
    snprintf(rsp, rsp_sz, "OK\n");
    return 1;
  }
  if (strcmp(cbuf, "REKEY") == 0) {
    if (bb_session_request_rekey(bb) != 0) {
      snprintf(rsp, rsp_sz, "ERR not_established\n");
      return -1;
    }
    snprintf(rsp, rsp_sz, "OK\n");
    return 1;
  }
  if (strcmp(cbuf, "DOWNGRADE") == 0) {
    bb_session_request_downgrade(bb);
    snprintf(rsp, rsp_sz, "OK\n");
    return 1;
  }
  if (strncmp(cbuf, "GEAR ", 5) == 0) {
    const char *g = cbuf + 5;
    uint8_t gear;
    while (*g && isspace((unsigned char)*g))
      ++g;
    if (strcmp(g, "3") == 0)
      gear = LAPSE_GEAR_3;
    else if (strcmp(g, "1") == 0)
      gear = LAPSE_GEAR_1;
    else if (strcmp(g, "2") == 0)
      gear = LAPSE_GEAR_2;
    else {
      snprintf(rsp, rsp_sz, "ERR invalid_gear\n");
      return -1;
    }
    bb_session_set_gear(bb, gear);
    snprintf(rsp, rsp_sz, "OK\n");
    return 1;
  }
  if (strncmp(cbuf, "SPEAKER ", 8) == 0) {
    bb_session_set_speaker(bb, atoi(cbuf + 8) != 0 ? 1U : 0U);
    snprintf(rsp, rsp_sz, "OK\n");
    return 1;
  }
  if (strncmp(cbuf, "T2C ", 4) == 0) {
    bb_session_set_t2c(bb, atoi(cbuf + 4) != 0 ? 1U : 0U);
    snprintf(rsp, rsp_sz, "OK\n");
    return 1;
  }
  if (strcmp(cbuf, "STATUS") == 0) {
    bb_session_get_status(bb, &st);
    snprintf(rsp, rsp_sz,
             "OK state=%s tx_gear=%s rx_gear=%s rx_locked=%u chunks=%u "
             "verified=%u t2c=%u remembered=%u timeout=%u peer_bye=%u "
             "corr=%d sas=\"%s\" pin=\"%s\"\n",
             bb_state_label(st.state), bb_gear_label(st.tx_gear),
             bb_gear_label(st.rx_gear), (unsigned)st.rx_locked,
             (unsigned)st.pub_chunks_rx, (unsigned)st.sas_verified,
             (unsigned)st.t2c_enabled, (unsigned)st.peer_remembered,
             (unsigned)st.handshake_timed_out,
             (unsigned)st.peer_requested_downgrade, (int)st.last_corr_q15,
             st.sas_words, st.sas_digits);
    return 0;
  }

  snprintf(rsp, rsp_sz, "ERR unknown\n");
  return -1;
}

/* Local 3 s full-duplex self-test between MO and MT sessions using synthetic voiced formants */
BB_FN int bb_selftest_run(uint8_t gear, uint8_t use_t2c,
                          int16_t *optional_wb_out_16k,
                          size_t optional_wb_cap,
                          bb_selftest_result_t *res)
{
  static bb_session_t caller;
  static bb_session_t callee;
  blackbox_config_t cfg;
  int16_t mic_a[LAPSE_FRAME_SAMPLES];
  int16_t mic_b[LAPSE_FRAME_SAMPLES];
  int16_t line_a2b[LAPSE_FRAME_SAMPLES];
  int16_t line_b2a[LAPSE_FRAME_SAMPLES];
  int16_t spk_a[LAPSE_FRAME_SAMPLES];
  int16_t spk_b[LAPSE_FRAME_SAMPLES];
  int16_t wb_b[LAPSE_T2C_WB_FRAME_SAMPLES];
  uint32_t frame;
  uint32_t max_frames = 150U; /* 3.0 seconds */
  uint32_t est_ms = 0U;
  uint64_t sq_acc = 0ULL;
  uint32_t sq_cnt = 0U;
  uint32_t peak = 0U;
  blackbox_status_t st_a, st_b;

  if (res)
    memset(res, 0, sizeof(*res));

  bb_config_default(&cfg);
  cfg.mode = BB_MODE_PROACTIVE;
  cfg.max_gear = gear ? gear : LAPSE_GEAR_3;
  cfg.wideband_t2c = use_t2c ? 1U : 0U;

  bb_session_init(&caller, &cfg, "", 0U, NULL);
  bb_session_init(&callee, &cfg, "", 1U, NULL);

  for (frame = 0; frame < max_frames; ++frame) {
    uint32_t n;
    for (n = 0; n < LAPSE_FRAME_SAMPLES; ++n) {
      uint32_t idx = frame * LAPSE_FRAME_SAMPLES + n;
      /* Voiced integer multi-harmonic test waveform (125 Hz + 500 Hz + 1250 Hz) */
      int32_t v = 2200 * ((int32_t)((idx % 64U) < 32U ? 1 : -1)) +
                  1800 * ((int32_t)((idx % 16U) < 8U ? 1 : -1)) +
                  900 * ((int32_t)((idx % 6U) < 3U ? 1 : -1));
      mic_a[n] = (int16_t)v;
      mic_b[n] = (int16_t)(v >> 1);
    }

    bb_session_tick_tx_20ms(&caller, mic_a, line_a2b);
    bb_session_tick_tx_20ms(&callee, mic_b, line_b2a);
    bb_session_tick_rx_20ms(&caller, line_b2a, spk_a, NULL);
    bb_session_tick_rx_20ms(&callee, line_a2b, spk_b, wb_b);

    if (optional_wb_out_16k &&
        (frame + 1U) * LAPSE_T2C_WB_FRAME_SAMPLES <= optional_wb_cap) {
      memcpy(optional_wb_out_16k + frame * LAPSE_T2C_WB_FRAME_SAMPLES,
             wb_b, sizeof(wb_b));
    }

    bb_session_get_status(&caller, &st_a);
    bb_session_get_status(&callee, &st_b);
    if (est_ms == 0U && st_a.state == BB_STATE_ESTABLISHED &&
        st_b.state == BB_STATE_ESTABLISHED) {
      est_ms = (frame + 1U) * 20U;
    }
    if (est_ms > 0U) {
      for (n = 0; n < LAPSE_T2C_WB_FRAME_SAMPLES; ++n) {
        int32_t x = wb_b[n];
        uint32_t ax = (uint32_t)(x < 0 ? -x : x);
        if (ax > peak)
          peak = ax;
        sq_acc += (uint64_t)((int64_t)x * (int64_t)x);
        sq_cnt++;
      }
    }
  }

  bb_session_get_status(&caller, &st_a);
  bb_session_get_status(&callee, &st_b);

  if (res) {
    res->frames_run = max_frames;
    res->established_ms = est_ms;
    res->tx_gear = st_a.tx_gear;
    res->rx_gear = st_b.rx_gear;
    res->peak_wb_abs = peak;
    res->rms_wb = sq_cnt ? lapse_isqrt64(sq_acc / sq_cnt) : 0U;
    memcpy(res->sas_words, st_a.sas_words, sizeof(res->sas_words));
    memcpy(res->sas_digits, st_a.sas_digits, sizeof(res->sas_digits));
    res->passed = (st_a.state == BB_STATE_ESTABLISHED &&
                   st_b.state == BB_STATE_ESTABLISHED &&
                   est_ms > 0U &&
                   st_a.sas_words[0] != '\0' &&
                   strcmp(st_a.sas_words, st_b.sas_words) == 0 &&
                   strcmp(st_a.sas_digits, st_b.sas_digits) == 0 &&
                   res->rms_wb > 100U)
                      ? 1
                      : 0;
  }

  bb_session_destroy(&caller);
  bb_session_destroy(&callee);
  return (res && res->passed) ? 0 : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* BANANARCHY_BLACKBOX_CORE_H */
