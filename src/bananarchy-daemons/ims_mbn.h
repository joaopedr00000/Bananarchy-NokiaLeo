#ifndef BANANARCHY_IMS_MBN_H
#define BANANARCHY_IMS_MBN_H

/* Qualcomm ELF32 MCFG (.mbn) parser, SHA-1 helper, profile store, and IMS config/state helpers. */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IMS_MBN_MAX_BYTES (4U * 1024U * 1024U)
#define IMS_MAX_MBN_PLMNS 64
#define IMS_MAX_PROFILES 64

#define IMS_DEFAULT_CONF_PATH "/etc/bananarchy/ims.conf"
#define IMS_DEFAULT_STATE_DIR "/run/bananarchy/ims"
#define IMS_DEFAULT_LIB_DIR "/var/lib/bananarchy/ims"
#define IMS_DEFAULT_PROFILES_DIR "/var/lib/bananarchy/ims/profiles"

struct ims_config {
  char volte_mode[16];     /* auto | on | off */
  char vowifi_mode[16];    /* auto | on | off */
  char volte_backend[16];  /* auto | baseband | userspace */
  char epdg_server[128];   /* empty = auto 3GPP FQDN */
  char ims_apn[64];        /* default: ims */
  int ims_sim_slot;        /* 1 | 2 */
  char active_mbn[64];     /* active ba_<hex> or PDC id */
  int auto_install_mbn;    /* 0 | 1 */
  int vowifi_roaming;      /* 0 | 1 */
  char wfc_preference[24]; /* cellular_preferred | wifi_preferred | wifi_only */
  char vowifi_codec[16];   /* amr-wb | amr-nb | pcmu | pcma */
  char sip_realm[128];     /* empty = auto ims.mncXXX.mccYYY.3gppnetwork.org */
  char pcscf_override[128];
  char sip_transport[16];  /* auto | udp | tcp */
  char sip_ipsec[16];      /* auto | on | off */
  int keep_lte_on_screen_off; /* 0 | 1 */
  char volte_auto_plmns[256]; /* comma-separated MCC-MNC for LTE-first VoLTE auto */
};

struct ims_runtime_state {
  char volte_mode[16];
  char volte_backend[16];
  int volte_active;
  int volte_registered;
  int volte_capable;
  int network_4g_only;
  char access_tech[32];
  char vowifi_mode[16];
  int vowifi_active;
  int vowifi_registered;
  int vowifi_ipv6_epdg;
  int vowifi_sim;
  char active_mbn[64];
  char mbn_description[128];
  char mbn_version[32];
  char epdg_host[128];
  char pcscf_addr[64];
  char tun_ip[64];
  char tun_iface[32];
  char ims_apn_iface[32];
  char ims_apn_ip[64];
  char mcc[8];
  char mnc[8];
  char last_error[128];
};

struct ims_mbn_plmn {
  char mcc[4];
  char mnc[4];
};

struct ims_mbn_info {
  int valid;
  int is_sw_config;
  uint32_t config_type;      /* 0 = HW, 1 = SW, 0xFFFFFFFF = unknown */
  uint32_t mcfg_format_ver;
  uint32_t num_items;
  size_t file_size;
  uint8_t sha1_bytes[20];
  char sha1_hex[41];
  char id[24];               /* ba_<16hex> */
  uint32_t version_u32;
  char version_str[32];
  char description[128];
  size_t plmn_count;
  struct ims_mbn_plmn plmns[IMS_MAX_MBN_PLMNS];
  int has_nv_67218;
  int has_nv_66048;
  int has_ims_efs;
  int nv_ims_enabled;        /* -1 unknown, 0 off, 1 on */
  uint32_t trl_flags;        /* MCFG_TRL TLV 0x07 bitmask (0x04 = commercial VoLTE, 0x08 = lab/test) */
  int is_wildcard_plmn;
  size_t ims_efs_count;
  char filename[NAME_MAX + 1];
  char path[PATH_MAX];
  char err[128];
};

static inline int ims_mbn_is_ims_capable(const struct ims_mbn_info *info) {
  if (!info || !info->valid || !info->is_sw_config) {
    return 0;
  }
  if (info->nv_ims_enabled == 0 && info->ims_efs_count == 0 &&
      (info->trl_flags & 0x04U) == 0U) {
    return 0;
  }
  return (info->has_ims_efs || info->has_nv_67218 || (info->trl_flags & 0x04U) != 0U) ? 1 : 0;
}

static inline uint16_t ims_read_le16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t ims_read_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void ims_str_copy(char *dst, size_t dst_len, const char *src) {
  if (!dst || dst_len == 0) {
    return;
  }
  if (!src) {
    dst[0] = '\0';
    return;
  }
  size_t n = strlen(src);
  if (n >= dst_len) {
    n = dst_len - 1;
  }
  memcpy(dst, src, n);
  dst[n] = '\0';
}

static inline void ims_trim_ascii(char *s) {
  if (!s) {
    return;
  }
  size_t len = strlen(s);
  while (len > 0 && isspace((unsigned char)s[len - 1])) {
    s[--len] = '\0';
  }
  size_t start = 0;
  while (s[start] && isspace((unsigned char)s[start])) {
    start++;
  }
  if (start > 0) {
    memmove(s, s + start, len - start + 1);
  }
}

static inline int ims_mkdir_p(const char *path, mode_t mode) {
  char tmp[PATH_MAX];
  size_t len;
  if (!path || !*path) {
    return -1;
  }
  ims_str_copy(tmp, sizeof(tmp), path);
  len = strlen(tmp);
  if (len == 0) {
    return -1;
  }
  if (len > 1 && tmp[len - 1] == '/') {
    tmp[len - 1] = '\0';
  }
  for (char *p = tmp + 1; *p; p++) {
    if (*p == '/') {
      *p = '\0';
      if (mkdir(tmp, mode) != 0 && errno != EEXIST) {
        return -1;
      }
      *p = '/';
    }
  }
  if (mkdir(tmp, mode) != 0 && errno != EEXIST) {
    return -1;
  }
  return 0;
}

static inline const char *ims_conf_path(void) {
  const char *env = getenv("BANANARCHY_IMS_CONF_PATH");
  return (env && *env) ? env : IMS_DEFAULT_CONF_PATH;
}

static inline const char *ims_state_dir(void) {
  const char *env = getenv("BANANARCHY_IMS_STATE_DIR");
  return (env && *env) ? env : IMS_DEFAULT_STATE_DIR;
}

static inline const char *ims_lib_dir(void) {
  const char *env = getenv("BANANARCHY_IMS_LIB_DIR");
  return (env && *env) ? env : IMS_DEFAULT_LIB_DIR;
}

static inline const char *ims_profiles_dir(void) {
  const char *env = getenv("BANANARCHY_IMS_PROFILES_DIR");
  return (env && *env) ? env : IMS_DEFAULT_PROFILES_DIR;
}

static inline void ims_state_file_path(char *out, size_t out_len, const char *name) {
  snprintf(out, out_len, "%s/%s", ims_state_dir(), name);
}

static inline int ims_write_atomic(const char *path, const char *content, mode_t mode) {
  char dir_buf[PATH_MAX];
  char tmp[PATH_MAX];
  const char *slash = strrchr(path, '/');
  if (slash && slash > path) {
    size_t dlen = (size_t)(slash - path);
    if (dlen >= sizeof(dir_buf)) {
      return -1;
    }
    memcpy(dir_buf, path, dlen);
    dir_buf[dlen] = '\0';
    if (ims_mkdir_p(dir_buf, 0755) != 0) {
      return -1;
    }
  }
  if (snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid()) >= (int)sizeof(tmp)) {
    return -1;
  }
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
  if (fd < 0) {
    return -1;
  }
  size_t len = strlen(content);
  size_t off = 0;
  while (off < len) {
    ssize_t w = write(fd, content + off, len - off);
    if (w < 0) {
      if (errno == EINTR) {
        continue;
      }
      close(fd);
      unlink(tmp);
      return -1;
    }
    off += (size_t)w;
  }
  (void)fchmod(fd, mode);
  (void)fsync(fd);
  if (close(fd) != 0 || rename(tmp, path) != 0) {
    unlink(tmp);
    return -1;
  }
  return 0;
}

/* Pure C11 SHA-1 (RFC 3174) for MBN identification without external libs. */
struct ims_sha1_ctx {
  uint32_t state[5];
  uint64_t count;
  uint8_t buf[64];
};

static inline uint32_t ims_rol32(uint32_t v, int bits) {
  return (v << bits) | (v >> (32 - bits));
}

static inline void ims_sha1_transform(uint32_t state[5], const uint8_t block[64]) {
  uint32_t w[80];
  for (int i = 0; i < 16; i++) {
    w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
           ((uint32_t)block[i * 4 + 2] << 8) | ((uint32_t)block[i * 4 + 3]);
  }
  for (int i = 16; i < 80; i++) {
    w[i] = ims_rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  }
  uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
  for (int i = 0; i < 80; i++) {
    uint32_t f, k;
    if (i < 20) {
      f = (b & c) | ((~b) & d);
      k = 0x5A827999U;
    } else if (i < 40) {
      f = b ^ c ^ d;
      k = 0x6ED9EBA1U;
    } else if (i < 60) {
      f = (b & c) | (b & d) | (c & d);
      k = 0x8F1BBCDCU;
    } else {
      f = b ^ c ^ d;
      k = 0xCA62C1D6U;
    }
    uint32_t temp = ims_rol32(a, 5) + f + e + k + w[i];
    e = d;
    d = c;
    c = ims_rol32(b, 30);
    b = a;
    a = temp;
  }
  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
  state[4] += e;
}

static inline void ims_sha1(const uint8_t *data, size_t len, uint8_t digest[20]) {
  struct ims_sha1_ctx ctx;
  ctx.state[0] = 0x67452301U;
  ctx.state[1] = 0xEFCDAB89U;
  ctx.state[2] = 0x98BADCFEU;
  ctx.state[3] = 0x10325476U;
  ctx.state[4] = 0xC3D2E1F0U;
  ctx.count = 0;

  size_t off = 0;
  while (off < len) {
    size_t idx = (size_t)(ctx.count & 63U);
    size_t take = 64U - idx;
    if (take > len - off) {
      take = len - off;
    }
    memcpy(ctx.buf + idx, data + off, take);
    ctx.count += (uint64_t)take;
    off += take;
    if ((ctx.count & 63U) == 0) {
      ims_sha1_transform(ctx.state, ctx.buf);
    }
  }

  uint64_t total_bits = ctx.count * 8U;
  uint8_t pad = 0x80;
  size_t idx = (size_t)(ctx.count & 63U);
  ctx.buf[idx++] = pad;
  if (idx > 56) {
    memset(ctx.buf + idx, 0, 64 - idx);
    ims_sha1_transform(ctx.state, ctx.buf);
    idx = 0;
  }
  memset(ctx.buf + idx, 0, 56 - idx);
  for (int i = 0; i < 8; i++) {
    ctx.buf[56 + i] = (uint8_t)((total_bits >> ((7 - i) * 8)) & 0xFFU);
  }
  ims_sha1_transform(ctx.state, ctx.buf);

  for (int i = 0; i < 5; i++) {
    digest[i * 4] = (uint8_t)((ctx.state[i] >> 24) & 0xFFU);
    digest[i * 4 + 1] = (uint8_t)((ctx.state[i] >> 16) & 0xFFU);
    digest[i * 4 + 2] = (uint8_t)((ctx.state[i] >> 8) & 0xFFU);
    digest[i * 4 + 3] = (uint8_t)(ctx.state[i] & 0xFFU);
  }
}

static inline void ims_hex_encode(const uint8_t *in, size_t len, char *out) {
  static const char hex[] = "0123456789abcdef";
  for (size_t i = 0; i < len; i++) {
    out[i * 2] = hex[(in[i] >> 4) & 0x0F];
    out[i * 2 + 1] = hex[in[i] & 0x0F];
  }
  out[len * 2] = '\0';
}

static inline const uint8_t *ims_find_bytes(const uint8_t *hay, size_t hay_len,
                                            const void *needle, size_t needle_len) {
  if (!hay || !needle || needle_len == 0 || hay_len < needle_len) {
    return NULL;
  }
  const uint8_t *nd = (const uint8_t *)needle;
  size_t limit = hay_len - needle_len;
  for (size_t i = 0; i <= limit; i++) {
    if (hay[i] == nd[0] && memcmp(hay + i, nd, needle_len) == 0) {
      return hay + i;
    }
  }
  return NULL;
}

static inline int ims_ci_contains(const char *hay, const char *needle) {
  if (!hay || !needle || !*needle) {
    return 0;
  }
  size_t nlen = strlen(needle);
  for (const char *p = hay; *p; p++) {
    size_t i = 0;
    while (i < nlen && p[i] &&
           tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
      i++;
    }
    if (i == nlen) {
      return 1;
    }
  }
  return 0;
}

static inline void ims_mbn_add_plmn(struct ims_mbn_info *info, uint16_t mcc_num,
                                    uint16_t mnc_num, int mnc_3digit) {
  if (!info || info->plmn_count >= IMS_MAX_MBN_PLMNS) {
    return;
  }
  if (mcc_num == 0 || mcc_num == 0xFFFFU || mcc_num > 999U || mnc_num == 0xFFFFU || mnc_num > 999U) {
    return;
  }
  char mcc_s[4], mnc_s[4];
  snprintf(mcc_s, sizeof(mcc_s), "%03u", (unsigned)mcc_num);
  if (mnc_3digit || mnc_num >= 100U) {
    snprintf(mnc_s, sizeof(mnc_s), "%03u", (unsigned)mnc_num);
  } else {
    snprintf(mnc_s, sizeof(mnc_s), "%02u", (unsigned)mnc_num);
  }
  for (size_t i = 0; i < info->plmn_count; i++) {
    if (strcmp(info->plmns[i].mcc, mcc_s) == 0 && strcmp(info->plmns[i].mnc, mnc_s) == 0) {
      return;
    }
  }
  ims_str_copy(info->plmns[info->plmn_count].mcc, 4, mcc_s);
  ims_str_copy(info->plmns[info->plmn_count].mnc, 4, mnc_s);
  info->plmn_count++;
}

static inline void ims_copy_printable_ascii(char *dst, size_t dst_len,
                                            const uint8_t *val, size_t val_len) {
  if (!dst || dst_len == 0) {
    return;
  }
  size_t copy_n = val_len < (dst_len - 1) ? val_len : (dst_len - 1);
  size_t out_i = 0;
  for (size_t j = 0; j < copy_n && val[j] != '\0'; j++) {
    if (isprint((unsigned char)val[j])) {
      dst[out_i++] = (char)val[j];
    }
  }
  dst[out_i] = '\0';
  ims_trim_ascii(dst);
}

static inline int ims_has_token_ci(const char *hay, const char *tok) {
  if (!hay || !*hay || !tok || !*tok) {
    return 0;
  }
  size_t tlen = strlen(tok);
  for (size_t i = 0; hay[i]; i++) {
    size_t j = 0;
    while (j < tlen && hay[i + j] &&
           tolower((unsigned char)hay[i + j]) == tolower((unsigned char)tok[j])) {
      j++;
    }
    if (j == tlen) {
      int prev_ok = (i == 0) || !isalnum((unsigned char)hay[i - 1]);
      int next_ok = (!hay[i + tlen]) || !isalnum((unsigned char)hay[i + tlen]);
      if (prev_ok && next_ok) {
        return 1;
      }
    }
  }
  return 0;
}

static inline void ims_mbn_set_version_u32(struct ims_mbn_info *info, uint32_t ver,
                                           int overwrite) {
  if (!info || ver == 0U) {
    return;
  }
  if (!overwrite && info->version_u32 != 0U) {
    return;
  }
  info->version_u32 = ver;
  snprintf(info->version_str, sizeof(info->version_str), "%u.%u.%u.%u",
           (unsigned)((ver >> 24) & 0xFFU), (unsigned)((ver >> 16) & 0xFFU),
           (unsigned)((ver >> 8) & 0xFFU), (unsigned)(ver & 0xFFU));
}

static inline void ims_mbn_add_mnoid_tlvs(struct ims_mbn_info *info, const uint8_t *val,
                                          size_t t_len) {
  if (!info || !val || t_len < 2U) {
    return;
  }
  uint8_t flags = val[0];
  uint8_t count_hdr = val[1];
  if (count_hdr == 0U && t_len == 2U && (flags & 0x01U)) {
    info->is_wildcard_plmn = 1;
    return;
  }
  if ((size_t)count_hdr * 4U + 2U <= t_len) {
    int mnc3 = (flags & 0x01U) ? 1 : 0;
    for (size_t j = 0; j < count_hdr; j++) {
      uint16_t mcc = ims_read_le16(val + 2U + j * 4U);
      uint16_t mnc = ims_read_le16(val + 4U + j * 4U);
      ims_mbn_add_plmn(info, mcc, mnc, mnc3);
    }
  } else if (t_len >= 4U) {
    size_t n = t_len / 4U;
    for (size_t j = 0; j < n; j++) {
      uint16_t mcc = ims_read_le16(val + j * 4U);
      uint16_t mnc = ims_read_le16(val + j * 4U + 2U);
      ims_mbn_add_plmn(info, mcc, mnc, 0);
    }
  }
}

static inline void ims_mbn_parse_trailer_ex(struct ims_mbn_info *info, const uint8_t *trl,
                                            size_t trl_max_len, int is_qcom_framed,
                                            uint16_t qcom_clen) {
  if (!info || !trl || trl_max_len < 10U || memcmp(trl, "MCFG_TRL", 8) != 0) {
    return;
  }
  /* Distinguish real Qualcomm MCFG_TRL (TLV 0x00 start = 0x0001 right at +8, content_len
     before "MCFG_TRL") from legacy synthetic trailers ([payload_len u16] at +8). */
  int qcom_mode = is_qcom_framed ||
                  (trl_max_len >= 13U && trl[8] == 0x00U &&
                   ims_read_le16(trl + 9) == 2U &&
                   trl[11] == 0x00U && trl[12] == 0x01U);

  size_t off;
  size_t end;
  if (qcom_mode) {
    off = 8U;
    end = (qcom_clen >= 8U && (size_t)qcom_clen <= trl_max_len)
            ? (size_t)qcom_clen
            : trl_max_len;
  } else {
    size_t payload_len = ims_read_le16(trl + 8);
    if (10U + payload_len > trl_max_len) {
      payload_len = trl_max_len - 10U;
    }
    off = 10U;
    end = 10U + payload_len;
  }

  while (off + 3U <= end) {
    uint8_t t_type = trl[off];
    uint16_t t_len = ims_read_le16(trl + off + 1U);
    off += 3U;
    if (off + t_len > end) {
      break;
    }
    const uint8_t *val = trl + off;
    if (qcom_mode) {
      if (t_type == 0x09U) {
        break;
      } else if (t_type == 0x01U && t_len >= 4U) {
        ims_mbn_set_version_u32(info, ims_read_le32(val), 1);
      } else if (t_type == 0x05U && t_len >= 4U) {
        ims_mbn_set_version_u32(info, ims_read_le32(val), 0);
      } else if (t_type == 0x03U && t_len > 0U) {
        ims_copy_printable_ascii(info->description, sizeof(info->description), val, t_len);
      } else if (t_type == 0x06U && t_len >= 2U) {
        ims_mbn_add_mnoid_tlvs(info, val, t_len);
      } else if (t_type == 0x07U && t_len >= 4U) {
        info->trl_flags = ims_read_le32(val);
      }
      /* Note: TLV 0x02 in real Qualcomm trailers is applicable_mcc_mnc region metadata,
         not a SIM PLMN allowlist (e.g., CMCC sets op2=(460,1) while PLMNs are in op6). */
    } else {
      if (t_type == 0x01U && t_len > 0U) {
        ims_copy_printable_ascii(info->description, sizeof(info->description), val, t_len);
      } else if (t_type == 0x02U && t_len >= 4U) {
        ims_mbn_set_version_u32(info, ims_read_le32(val), 1);
      } else if (t_type == 0x03U && t_len >= 4U) {
        ims_mbn_add_mnoid_tlvs(info, val, t_len);
      } else if ((t_type == 0x04U || t_type == 0x05U) && info->description[0] == '\0' && t_len > 0U) {
        ims_copy_printable_ascii(info->description, sizeof(info->description), val, t_len);
      }
    }
    off += t_len;
  }
}

static inline void ims_mbn_parse_trailer(struct ims_mbn_info *info, const uint8_t *trl,
                                         size_t trl_max_len) {
  ims_mbn_parse_trailer_ex(info, trl, trl_max_len, 0, 0U);
}

static inline void ims_mbn_scan_items(struct ims_mbn_info *info, const uint8_t *seg,
                                      size_t seg_len) {
  if (!info || !seg || seg_len < 16U || memcmp(seg, "MCFG", 4) != 0) {
    return;
  }
  info->mcfg_format_ver = ims_read_le16(seg + 4);
  info->config_type = ims_read_le16(seg + 6);
  info->is_sw_config = (info->config_type == 1U);
  info->num_items = ims_read_le32(seg + 8);

  /* Real Qualcomm MCFG segments include a 24-byte header: version_id=4995 at +16,
     version_size at +18, and version value at +20. Synthetic test fixtures start at +16. */
  size_t pos = 16U;
  if (seg_len >= 24U && ims_read_le16(seg + 16) == 4995U) {
    uint16_t ver_sz = ims_read_le16(seg + 18);
    if (20U + (size_t)ver_sz <= seg_len) {
      if (ver_sz >= 4U) {
        ims_mbn_set_version_u32(info, ims_read_le32(seg + 20), 0);
      }
      pos = 20U + (size_t)ver_sz;
    }
  }

  while (pos + 8U <= seg_len) {
    uint32_t item_len = ims_read_le32(seg + pos);
    uint8_t item_type = seg[pos + 4U];
    if (item_len < 8U || pos + (size_t)item_len > seg_len) {
      break;
    }
    const uint8_t *payload = seg + pos + 8U;
    size_t plen = (size_t)item_len - 8U;

    if (item_type == 1U && plen >= 4U) {
      uint32_t nv_id = ims_read_le32(payload);
      uint16_t nv_id16 = ims_read_le16(payload);
      if (nv_id == 67218U || nv_id16 == 0x0692U) {
        info->has_nv_67218 = 1;
        info->has_ims_efs = 1;
        if (plen >= 5U) {
          info->nv_ims_enabled = payload[4] ? 1 : 0;
        }
      } else if (nv_id == 66048U) {
        info->has_nv_66048 = 1;
      }
    } else if ((item_type == 2U || item_type == 4U || item_type == 5U) && plen >= 4U) {
      char path_buf[192];
      path_buf[0] = '\0';
      int is_ims_enable_file = 0;
      if (plen >= 8U && ims_read_le16(payload) == 1U) {
        /* Real Qualcomm EFS item: u16 magic=1, u16 fname_len, path, u16 magic=2, u16 dlen, data. */
        uint16_t fname_len = ims_read_le16(payload + 2U);
        if ((size_t)fname_len > 0U && 4U + (size_t)fname_len <= plen) {
          size_t cp = (size_t)fname_len < sizeof(path_buf) - 1U
                        ? (size_t)fname_len
                        : sizeof(path_buf) - 1U;
          memcpy(path_buf, payload + 4U, cp);
          path_buf[cp] = '\0';
          if (ims_ci_contains(path_buf, "IMS_enable") || ims_ci_contains(path_buf, "67218")) {
            is_ims_enable_file = 1;
            info->has_nv_67218 = 1;
            size_t doff = 4U + (size_t)fname_len;
            if (doff + 4U <= plen && ims_read_le16(payload + doff) == 2U) {
              uint16_t dlen = ims_read_le16(payload + doff + 2U);
              const uint8_t *fdata = payload + doff + 4U;
              if (dlen >= 1U && doff + 4U + (size_t)dlen <= plen) {
                uint8_t en = (dlen >= 2U && fdata[0] == 7U) ? fdata[1] : fdata[0];
                info->nv_ims_enabled = en ? 1 : 0;
              }
            }
          }
        }
      } else {
        size_t start = (ims_read_le16(payload) > 0U && ims_read_le16(payload) < plen) ? 2U : 0U;
        size_t n = plen - start;
        if (n >= sizeof(path_buf)) {
          n = sizeof(path_buf) - 1U;
        }
        memcpy(path_buf, payload + start, n);
        path_buf[n] = '\0';
        if (ims_ci_contains(path_buf, "IMS_enable") || ims_ci_contains(path_buf, "67218")) {
          is_ims_enable_file = 1;
          info->has_nv_67218 = 1;
        }
      }
      if (is_ims_enable_file) {
        if (info->nv_ims_enabled != 0) {
          info->has_ims_efs = 1;
          info->ims_efs_count++;
        }
      } else if (ims_ci_contains(path_buf, "ims") || ims_ci_contains(path_buf, "volte") ||
                 ims_ci_contains(path_buf, "vowifi") || ims_ci_contains(path_buf, "qp_ims")) {
        info->has_ims_efs = 1;
        info->ims_efs_count++;
      }
    } else if (item_type == 10U) {
      if (plen >= 12U && ims_read_le16(payload) == 0x00A1U &&
          memcmp(payload + 4U, "MCFG_TRL", 8) == 0) {
        ims_mbn_parse_trailer_ex(info, payload + 4U, plen - 4U, 1, ims_read_le16(payload + 2U));
      } else if (plen >= 10U && memcmp(payload, "MCFG_TRL", 8) == 0) {
        ims_mbn_parse_trailer_ex(info, payload, plen, 0, 0U);
      }
    }

    pos += (size_t)item_len;
  }

  /* Fallback search for MCFG_TRL inside the MCFG segment if item framing differs across MPSS builds. */
  if (info->description[0] == '\0' || info->plmn_count == 0U) {
    const uint8_t *trl = ims_find_bytes(seg, seg_len, "MCFG_TRL", 8);
    if (trl) {
      size_t rem = (size_t)(seg + seg_len - trl);
      if (trl >= seg + 4U && ims_read_le16(trl - 4U) == 0x00A1U) {
        ims_mbn_parse_trailer_ex(info, trl, rem, 1, ims_read_le16(trl - 2U));
      } else {
        ims_mbn_parse_trailer_ex(info, trl, rem, 0, 0U);
      }
    }
  }

  if (info->nv_ims_enabled == 0 && info->ims_efs_count == 0 &&
      (info->trl_flags & 0x04U) == 0U) {
    info->has_ims_efs = 0;
  }
}

static inline int ims_mbn_parse_buffer(const uint8_t *buf, size_t len, const char *label,
                                       struct ims_mbn_info *out) {
  if (!out) {
    return -1;
  }
  memset(out, 0, sizeof(*out));
  out->config_type = 0xFFFFFFFFU;
  out->nv_ims_enabled = -1;
  out->file_size = len;
  if (label) {
    ims_str_copy(out->filename, sizeof(out->filename), label);
  }

  if (!buf || len < 64) {
    ims_str_copy(out->err, sizeof(out->err), "MBN file too small");
    return -1;
  }
  if (len > IMS_MBN_MAX_BYTES) {
    ims_str_copy(out->err, sizeof(out->err), "MBN file exceeds 4 MiB limit");
    return -1;
  }

  /* Validate ELF32 LE header. */
  if (buf[0] != 0x7FU || buf[1] != 'E' || buf[2] != 'L' || buf[3] != 'F') {
    ims_str_copy(out->err, sizeof(out->err), "Not an ELF container");
    return -1;
  }
  if (buf[4] != 1 || buf[5] != 1) {
    ims_str_copy(out->err, sizeof(out->err), "Expected 32-bit little-endian ELF");
    return -1;
  }

  uint32_t e_phoff = ims_read_le32(buf + 28);
  uint16_t e_phentsize = ims_read_le16(buf + 42);
  uint16_t e_phnum = ims_read_le16(buf + 44);
  if (e_phentsize < 32 || e_phnum == 0 || e_phnum > 64) {
    ims_str_copy(out->err, sizeof(out->err), "Invalid ELF program header table");
    return -1;
  }
  if ((uint64_t)e_phoff + (uint64_t)e_phentsize * (uint64_t)e_phnum > (uint64_t)len) {
    ims_str_copy(out->err, sizeof(out->err), "Truncated ELF program headers");
    return -1;
  }

  ims_sha1(buf, len, out->sha1_bytes);
  ims_hex_encode(out->sha1_bytes, 20, out->sha1_hex);
  memcpy(out->id, "ba_", 3);
  memcpy(out->id + 3, out->sha1_hex, 16);
  out->id[19] = '\0';

  int found_mcfg = 0;
  for (uint16_t i = 0; i < e_phnum; i++) {
    const uint8_t *ph = buf + e_phoff + (size_t)i * e_phentsize;
    uint32_t p_offset = ims_read_le32(ph + 4);
    uint32_t p_filesz = ims_read_le32(ph + 16);
    if (p_filesz < 16 || (uint64_t)p_offset + (uint64_t)p_filesz > (uint64_t)len) {
      continue;
    }
    const uint8_t *seg = buf + p_offset;
    const uint8_t *mcfg = NULL;
    if (memcmp(seg, "MCFG", 4) == 0) {
      mcfg = seg;
    } else if (p_filesz >= 64) {
      const uint8_t *hit = ims_find_bytes(seg, p_filesz < 256 ? p_filesz : 256, "MCFG", 4);
      if (hit && hit + 16 <= seg + p_filesz) {
        mcfg = hit;
      }
    }
    if (mcfg) {
      found_mcfg = 1;
      size_t mcfg_len = (size_t)(seg + p_filesz - mcfg);
      ims_mbn_scan_items(out, mcfg, mcfg_len);
      break;
    }
  }

  if (!found_mcfg) {
    ims_str_copy(out->err, sizeof(out->err), "Missing MCFG segment in ELF");
    return -1;
  }

  if (out->description[0] == '\0' && label && *label) {
    const char *base = strrchr(label, '/');
    ims_str_copy(out->description, sizeof(out->description), base ? base + 1 : label);
  }
  if (out->version_str[0] == '\0') {
    ims_str_copy(out->version_str, sizeof(out->version_str), "unknown");
  }

  /* Heuristic IMS scan if structured stream did not flag it. */
  if (!out->has_ims_efs && ims_find_bytes(buf, len, "qp_ims", 6) != NULL) {
    out->has_ims_efs = 1;
  }

  out->valid = 1;
  return 0;
}

static inline int ims_mbn_inspect_file(const char *path, struct ims_mbn_info *out) {
  if (!out) {
    return -1;
  }
  memset(out, 0, sizeof(*out));
  if (!path || !*path) {
    ims_str_copy(out->err, sizeof(out->err), "Empty MBN path");
    return -1;
  }
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    snprintf(out->err, sizeof(out->err), "Open failed: %s", strerror(errno));
    return -1;
  }
  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    close(fd);
    ims_str_copy(out->err, sizeof(out->err), "Not a regular file");
    return -1;
  }
  if (st.st_size < 64 || (uint64_t)st.st_size > IMS_MBN_MAX_BYTES) {
    close(fd);
    ims_str_copy(out->err, sizeof(out->err), "Invalid MBN file size");
    return -1;
  }
  size_t sz = (size_t)st.st_size;
  uint8_t *buf = (uint8_t *)malloc(sz);
  if (!buf) {
    close(fd);
    ims_str_copy(out->err, sizeof(out->err), "Out of memory");
    return -1;
  }
  size_t off = 0;
  while (off < sz) {
    ssize_t r = read(fd, buf + off, sz - off);
    if (r < 0) {
      if (errno == EINTR) {
        continue;
      }
      free(buf);
      close(fd);
      ims_str_copy(out->err, sizeof(out->err), "Read failed");
      return -1;
    }
    if (r == 0) {
      break;
    }
    off += (size_t)r;
  }
  close(fd);

  const char *base = strrchr(path, '/');
  int rc = ims_mbn_parse_buffer(buf, off, base ? base + 1 : path, out);
  free(buf);
  ims_str_copy(out->path, sizeof(out->path), path);
  return rc;
}

static inline int ims_is_valid_profile_id(const char *id) {
  if (!id || strncmp(id, "ba_", 3) != 0 || strlen(id) != 19) {
    return 0;
  }
  for (size_t i = 3; i < 19; i++) {
    if (!isxdigit((unsigned char)id[i])) {
      return 0;
    }
  }
  return 1;
}

static inline int ims_mbn_meta_write(const char *mbn_path, const struct ims_mbn_info *info) {
  char meta_path[PATH_MAX];
  char buf[1024];
  char plmn_list[512];
  if (snprintf(meta_path, sizeof(meta_path), "%s.meta", mbn_path) >= (int)sizeof(meta_path)) {
    return -1;
  }
  plmn_list[0] = '\0';
  size_t poff = 0;
  for (size_t i = 0; i < info->plmn_count; i++) {
    int n = snprintf(plmn_list + poff, sizeof(plmn_list) - poff, "%s%s-%s",
                     i == 0 ? "" : ",", info->plmns[i].mcc, info->plmns[i].mnc);
    if (n < 0 || poff + (size_t)n >= sizeof(plmn_list)) {
      break;
    }
    poff += (size_t)n;
  }
  snprintf(buf, sizeof(buf),
           "id=%s\n"
           "description=%s\n"
           "version=%s\n"
           "sha1=%s\n"
           "config_type=%u\n"
           "ims_capable=%d\n"
           "trl_flags=0x%x\n"
           "plmns=%s\n",
           info->id, info->description, info->version_str, info->sha1_hex,
           (unsigned)info->config_type, ims_mbn_is_ims_capable(info),
           (unsigned)info->trl_flags, plmn_list);
  return ims_write_atomic(meta_path, buf, 0644);
}

static inline int ims_profile_install(const char *src_path, struct ims_mbn_info *out_info) {
  struct ims_mbn_info local;
  struct ims_mbn_info *info = out_info ? out_info : &local;
  if (ims_mbn_inspect_file(src_path, info) != 0) {
    return -1;
  }
  if (!info->is_sw_config) {
    ims_str_copy(info->err, sizeof(info->err),
                 "Rejected non-SW MBN profile (config_type must be 1)");
    return -1;
  }

  if (ims_mkdir_p(ims_profiles_dir(), 0755) != 0) {
    ims_str_copy(info->err, sizeof(info->err), "Failed to create profile store directory");
    return -1;
  }

  int fd = open(src_path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    ims_str_copy(info->err, sizeof(info->err), "Failed to reopen source MBN");
    return -1;
  }
  uint8_t *buf = (uint8_t *)malloc(info->file_size);
  if (!buf) {
    close(fd);
    ims_str_copy(info->err, sizeof(info->err), "Out of memory");
    return -1;
  }
  size_t off = 0;
  while (off < info->file_size) {
    ssize_t r = read(fd, buf + off, info->file_size - off);
    if (r <= 0) {
      if (r < 0 && errno == EINTR) {
        continue;
      }
      break;
    }
    off += (size_t)r;
  }
  close(fd);
  if (off != info->file_size) {
    free(buf);
    ims_str_copy(info->err, sizeof(info->err), "Short read copying MBN");
    return -1;
  }

  char dst[PATH_MAX];
  char tmp[PATH_MAX];
  if (snprintf(dst, sizeof(dst), "%s/%s.mbn", ims_profiles_dir(), info->id) >= (int)sizeof(dst) ||
      snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", dst, (long)getpid()) >= (int)sizeof(tmp)) {
    free(buf);
    ims_str_copy(info->err, sizeof(info->err), "Path too long");
    return -1;
  }
  int out_fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (out_fd < 0) {
    free(buf);
    ims_str_copy(info->err, sizeof(info->err), "Cannot write profile destination");
    return -1;
  }
  size_t woff = 0;
  while (woff < off) {
    ssize_t w = write(out_fd, buf + woff, off - woff);
    if (w < 0) {
      if (errno == EINTR) {
        continue;
      }
      free(buf);
      close(out_fd);
      unlink(tmp);
      ims_str_copy(info->err, sizeof(info->err), "Write failed");
      return -1;
    }
    woff += (size_t)w;
  }
  free(buf);
  (void)fchmod(out_fd, 0644);
  (void)fsync(out_fd);
  if (close(out_fd) != 0 || rename(tmp, dst) != 0) {
    unlink(tmp);
    ims_str_copy(info->err, sizeof(info->err), "Atomic rename failed");
    return -1;
  }
  ims_str_copy(info->path, sizeof(info->path), dst);
  snprintf(info->filename, sizeof(info->filename), "%s.mbn", info->id);
  (void)ims_mbn_meta_write(dst, info);
  return 0;
}

static inline int ims_profile_cmp(const void *a, const void *b) {
  const struct ims_mbn_info *pa = (const struct ims_mbn_info *)a;
  const struct ims_mbn_info *pb = (const struct ims_mbn_info *)b;
  return strcmp(pa->id, pb->id);
}

static inline size_t ims_profile_list(struct ims_mbn_info *out, size_t max_items) {
  if (!out || max_items == 0) {
    return 0;
  }
  DIR *d = opendir(ims_profiles_dir());
  if (!d) {
    return 0;
  }
  size_t count = 0;
  struct dirent *de;
  while (count < max_items && (de = readdir(d)) != NULL) {
    size_t nlen = strlen(de->d_name);
    if (nlen < 5 || strcmp(de->d_name + nlen - 4, ".mbn") != 0) {
      continue;
    }
    char full[PATH_MAX];
    if (snprintf(full, sizeof(full), "%s/%s", ims_profiles_dir(), de->d_name) >= (int)sizeof(full)) {
      continue;
    }
    if (ims_mbn_inspect_file(full, &out[count]) == 0 && out[count].valid) {
      count++;
    }
  }
  closedir(d);
  if (count > 1) {
    qsort(out, count, sizeof(out[0]), ims_profile_cmp);
  }
  return count;
}

static inline int ims_profile_remove(const char *id_or_file, char *err, size_t err_len) {
  if (!id_or_file || !*id_or_file || strchr(id_or_file, '/') || strstr(id_or_file, "..")) {
    ims_str_copy(err, err_len, "Invalid profile id");
    return -1;
  }
  char clean_id[32];
  ims_str_copy(clean_id, sizeof(clean_id), id_or_file);
  size_t len = strlen(clean_id);
  if (len > 4 && strcmp(clean_id + len - 4, ".mbn") == 0) {
    clean_id[len - 4] = '\0';
  }
  if (!ims_is_valid_profile_id(clean_id)) {
    ims_str_copy(err, err_len, "Invalid profile id format");
    return -1;
  }
  char p[PATH_MAX], mp[PATH_MAX];
  if (snprintf(p, sizeof(p), "%s/%s.mbn", ims_profiles_dir(), clean_id) >= (int)sizeof(p)) {
    ims_str_copy(err, err_len, "Path too long");
    return -1;
  }
  if (unlink(p) != 0) {
    snprintf(err, err_len, "Remove failed: %s", strerror(errno));
    return -1;
  }
  if (snprintf(mp, sizeof(mp), "%s.meta", p) < (int)sizeof(mp)) {
    unlink(mp);
  }
  return 0;
}

static inline int ims_is_ascii_digits(const char *s, size_t max_len) {
  if (!s || !*s) {
    return 0;
  }
  size_t n = 0;
  for (; s[n]; n++) {
    if (!isdigit((unsigned char)s[n]) || n >= max_len) {
      return 0;
    }
  }
  return n > 0;
}

static inline int ims_mbn_matches_plmn(const struct ims_mbn_info *info, const char *mcc,
                                       const char *mnc) {
  if (!info || !ims_is_ascii_digits(mcc, 3U) || !ims_is_ascii_digits(mnc, 3U)) {
    return 0;
  }
  char mcc3[4];
  char mnc_pad3[4];
  char mnc_trim[4];
  snprintf(mcc3, sizeof(mcc3), "%03u", (unsigned)atoi(mcc));
  snprintf(mnc_trim, sizeof(mnc_trim), "%02u", (unsigned)atoi(mnc));
  snprintf(mnc_pad3, sizeof(mnc_pad3), "%03u", (unsigned)atoi(mnc));
  for (size_t j = 0; j < info->plmn_count; j++) {
    if (strcmp(info->plmns[j].mcc, mcc3) == 0 &&
        (strcmp(info->plmns[j].mnc, mnc) == 0 ||
         strcmp(info->plmns[j].mnc, mnc_trim) == 0 ||
         strcmp(info->plmns[j].mnc, mnc_pad3) == 0)) {
      return 1;
    }
  }
  return 0;
}

static inline int ims_plmn_list_matches(const char *list, const char *mcc, const char *mnc) {
  if (!list || !*list || strcasecmp(list, "none") == 0) {
    return 0;
  }
  if (!ims_is_ascii_digits(mcc, 3U) || !ims_is_ascii_digits(mnc, 3U)) {
    return 0;
  }
  char mcc3[4];
  char mnc_trim[4];
  char mnc_pad3[4];
  snprintf(mcc3, sizeof(mcc3), "%03u", (unsigned)atoi(mcc));
  snprintf(mnc_trim, sizeof(mnc_trim), "%02u", (unsigned)atoi(mnc));
  snprintf(mnc_pad3, sizeof(mnc_pad3), "%03u", (unsigned)atoi(mnc));

  char buf[256];
  size_t blen = strlen(list);
  if (blen >= sizeof(buf)) {
    blen = sizeof(buf) - 1U;
  }
  memcpy(buf, list, blen);
  buf[blen] = '\0';

  char *p = buf;
  while (*p) {
    while (*p && (*p == ',' || *p == ';' || isspace((unsigned char)*p))) {
      p++;
    }
    if (!*p) {
      break;
    }
    char *tok = p;
    while (*p && *p != ',' && *p != ';' && !isspace((unsigned char)*p)) {
      p++;
    }
    if (*p) {
      *p++ = '\0';
    }
    char *sep = strchr(tok, '-');
    if (!sep) {
      sep = strchr(tok, ':');
    }
    if (!sep) {
      continue;
    }
    *sep = '\0';
    const char *tmcc = tok;
    const char *tmnc = sep + 1;
    if (!ims_is_ascii_digits(tmcc, 3U) || !ims_is_ascii_digits(tmnc, 3U)) {
      continue;
    }
    char tmcc3[4];
    snprintf(tmcc3, sizeof(tmcc3), "%03u", (unsigned)atoi(tmcc));
    if (strcmp(tmcc3, mcc3) == 0 &&
        (strcmp(tmnc, mnc) == 0 ||
         strcmp(tmnc, mnc_trim) == 0 ||
         strcmp(tmnc, mnc_pad3) == 0)) {
      return 1;
    }
  }
  return 0;
}

static inline int ims_mbn_is_lab_profile(const struct ims_mbn_info *info,
                                         const char *path_hint) {
  if (info && (info->trl_flags & 0x08U) != 0U) {
    return 1;
  }
  const char *desc = info ? info->description : "";
  const char *fields[2] = { path_hint ? path_hint : "", desc };
  for (int i = 0; i < 2; i++) {
    if (ims_has_token_ci(fields[i], "lab") ||
        ims_has_token_ci(fields[i], "test") ||
        ims_has_token_ci(fields[i], "cta")) {
      return 1;
    }
  }
  return 0;
}

static inline int ims_mbn_is_non_volte_profile(const struct ims_mbn_info *info,
                                               const char *path_hint) {
  if (info && info->nv_ims_enabled == 0 && !ims_mbn_is_ims_capable(info)) {
    return 1;
  }
  const char *desc = info ? info->description : "";
  const char *fields[2] = { path_hint ? path_hint : "", desc };
  for (int i = 0; i < 2; i++) {
    if (ims_ci_contains(fields[i], "non_volte") ||
        ims_ci_contains(fields[i], "non-volte") ||
        ims_ci_contains(fields[i], "novolte") ||
        ims_ci_contains(fields[i], "nov_open") ||
        ims_ci_contains(fields[i], "no_volte")) {
      return 1;
    }
  }
  return 0;
}

static inline int ims_mbn_score_match(const struct ims_mbn_info *info,
                                      const char *path_hint,
                                      int from_installed_store) {
  if (!info || !info->valid || !info->is_sw_config) {
    return INT_MIN;
  }
  const char *p = path_hint ? path_hint : "";
  const char *d = info->description;
  int non_volte = ims_mbn_is_non_volte_profile(info, p);
  int score = 0;

  if (ims_mbn_is_ims_capable(info)) {
    score += 1000;
  }
  if ((info->trl_flags & 0x04U) != 0U) {
    score += 400;
  }
  if (info->nv_ims_enabled == 1) {
    score += 200;
  } else if (info->nv_ims_enabled == 0) {
    score -= 800;
  }
  if (info->ims_efs_count > 1U) {
    score += 150;
  }
  if (ims_mbn_is_lab_profile(info, p)) {
    score -= 700;
  }
  if (non_volte) {
    score -= 600;
  }
  if ((info->trl_flags & 0x02U) != 0U ||
      ims_ci_contains(p, "subsidiz") || ims_ci_contains(d, "subsidiz")) {
    score -= 150;
  }
  if (ims_ci_contains(p, "commerci") || ims_ci_contains(d, "commerci")) {
    score += 120;
  }
  if (!non_volte && (ims_ci_contains(p, "volte") || ims_ci_contains(d, "volte"))) {
    score += 180;
  }
  if (ims_ci_contains(p, "vowifi") || ims_ci_contains(d, "vowifi")) {
    score += 20;
  }
  if (ims_ci_contains(p, "openmkt") || ims_ci_contains(d, "openmkt")) {
    score += 15;
  }
  if (from_installed_store) {
    score += 50;
  }
  return score;
}

static inline int ims_profile_match_plmn(const char *mcc, const char *mnc,
                                         struct ims_mbn_info *out) {
  if (!ims_is_ascii_digits(mcc, 3U) || !ims_is_ascii_digits(mnc, 3U) || !out) {
    return 0;
  }
  struct ims_mbn_info *items = (struct ims_mbn_info *)calloc(IMS_MAX_PROFILES, sizeof(*items));
  if (!items) {
    return 0;
  }
  size_t n = ims_profile_list(items, IMS_MAX_PROFILES);
  int found = 0;
  int best_score = INT_MIN;
  for (size_t i = 0; i < n; i++) {
    if (!items[i].is_sw_config || !ims_mbn_matches_plmn(&items[i], mcc, mnc)) {
      continue;
    }
    int sc = ims_mbn_score_match(&items[i], items[i].description, 1);
    if (!found || sc > best_score) {
      best_score = sc;
      *out = items[i];
      found = 1;
    }
  }
  free(items);
  return found;
}

#define IMS_FW_WALK_MAX_DEPTH 8
#define IMS_FW_WALK_MAX_FILES 512

struct ims_fw_walk_ctx {
  const char *mcc;
  const char *mnc;
  size_t root_len;
  int found;
  int best_score;
  size_t files_scanned;
  struct ims_mbn_info cur;
  struct ims_mbn_info best;
};

static inline void ims_fw_walk_dir(const char *dir, int depth, struct ims_fw_walk_ctx *ctx) {
  if (!dir || !*dir || !ctx || depth > IMS_FW_WALK_MAX_DEPTH ||
      ctx->files_scanned >= IMS_FW_WALK_MAX_FILES) {
    return;
  }
  DIR *d = opendir(dir);
  if (!d) {
    return;
  }
  struct dirent *de;
  while (ctx->files_scanned < IMS_FW_WALK_MAX_FILES && (de = readdir(d)) != NULL) {
    if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
      continue;
    }
    char child[PATH_MAX];
    if (snprintf(child, sizeof(child), "%s/%s", dir, de->d_name) >= (int)sizeof(child)) {
      continue;
    }
    struct stat st;
    if (lstat(child, &st) != 0 || S_ISLNK(st.st_mode)) {
      continue;
    }
    if (S_ISDIR(st.st_mode)) {
      if (ims_ci_contains(de->d_name, "mcfg_hw")) {
        continue;
      }
      ims_fw_walk_dir(child, depth + 1, ctx);
    } else if (S_ISREG(st.st_mode)) {
      size_t nlen = strlen(de->d_name);
      if (nlen < 5U || !ims_ci_contains(de->d_name + nlen - 4U, ".mbn")) {
        continue;
      }
      ctx->files_scanned++;
      if (ims_mbn_inspect_file(child, &ctx->cur) != 0 ||
          !ctx->cur.valid || !ctx->cur.is_sw_config) {
        continue;
      }
      const char *rel = (strlen(child) > ctx->root_len) ? (child + ctx->root_len) : child;
      if (*rel == '/') {
        rel++;
      }
      if (ims_mbn_is_lab_profile(&ctx->cur, rel) ||
          ims_mbn_is_non_volte_profile(&ctx->cur, rel) ||
          !ims_mbn_matches_plmn(&ctx->cur, ctx->mcc, ctx->mnc)) {
        continue;
      }
      int sc = ims_mbn_score_match(&ctx->cur, rel, 0);
      if (!ctx->found || sc > ctx->best_score) {
        ctx->best_score = sc;
        ctx->best = ctx->cur;
        ctx->found = 1;
      }
    }
  }
  closedir(d);
}

static inline int ims_firmware_find_match_plmn(const char *mcc, const char *mnc,
                                               struct ims_mbn_info *out_best) {
  if (!ims_is_ascii_digits(mcc, 3U) || !ims_is_ascii_digits(mnc, 3U) || !out_best) {
    return 0;
  }
  struct ims_fw_walk_ctx *ctx = (struct ims_fw_walk_ctx *)calloc(1, sizeof(*ctx));
  if (!ctx) {
    return 0;
  }
  ctx->mcc = mcc;
  ctx->mnc = mnc;
  ctx->best_score = INT_MIN;

  const char *env_dirs = getenv("BANANARCHY_IMS_FIRMWARE_DIRS");
  if (env_dirs && *env_dirs) {
    char *copy = strdup(env_dirs);
    if (copy) {
      char *save = NULL;
      for (char *tok = strtok_r(copy, ":", &save); tok; tok = strtok_r(NULL, ":", &save)) {
        ims_trim_ascii(tok);
        if (tok[0]) {
          ctx->root_len = strlen(tok);
          ims_fw_walk_dir(tok, 0, ctx);
        }
      }
      free(copy);
    }
  } else {
    static const char *const default_roots[] = {
      "/run/msm-firmware-loader/mnt/modem/image/modem_pr/mcfg/configs/mcfg_sw",
      "/run/msm-firmware-loader/mnt/modem_a/image/modem_pr/mcfg/configs/mcfg_sw",
      "/run/msm-firmware-loader/mnt/modem_b/image/modem_pr/mcfg/configs/mcfg_sw",
      "/lib/firmware/postmarketos/modem_pr/mcfg/configs/mcfg_sw",
      "/lib/firmware/modem_pr/mcfg/configs/mcfg_sw",
      "/firmware/image/modem_pr/mcfg/configs/mcfg_sw",
      "/vendor/firmware_mnt/image/modem_pr/mcfg/configs/mcfg_sw",
    };
    for (size_t i = 0; i < sizeof(default_roots) / sizeof(default_roots[0]); i++) {
      ctx->root_len = strlen(default_roots[i]);
      ims_fw_walk_dir(default_roots[i], 0, ctx);
    }
  }

  int found = ctx->found;
  if (found) {
    *out_best = ctx->best;
  }
  free(ctx);
  return found;
}

static inline int ims_profile_auto_match_or_install(const char *mcc, const char *mnc,
                                                    int allow_fw_install,
                                                    struct ims_mbn_info *out,
                                                    int *out_installed_from_fw) {
  if (out_installed_from_fw) {
    *out_installed_from_fw = 0;
  }
  if (!out || !ims_is_ascii_digits(mcc, 3U) || !ims_is_ascii_digits(mnc, 3U)) {
    return 0;
  }
  if (ims_profile_match_plmn(mcc, mnc, out)) {
    return 1;
  }
  if (!allow_fw_install) {
    return 0;
  }
  struct ims_mbn_info *fw_cand = (struct ims_mbn_info *)calloc(1, sizeof(*fw_cand));
  if (!fw_cand) {
    return 0;
  }
  int matched = 0;
  if (ims_firmware_find_match_plmn(mcc, mnc, fw_cand)) {
    if (ims_profile_install(fw_cand->path, out) == 0) {
      if (out_installed_from_fw) {
        *out_installed_from_fw = 1;
      }
      matched = 1;
    }
  }
  free(fw_cand);
  return matched;
}

static inline int ims_profile_auto_match_imsi(const char *imsi, int allow_fw_install,
                                              struct ims_mbn_info *out,
                                              char *out_mcc, char *out_mnc,
                                              int *out_installed_from_fw) {
  if (out_installed_from_fw) {
    *out_installed_from_fw = 0;
  }
  if (!imsi || !out) {
    return 0;
  }
  for (int i = 0; i < 6; i++) {
    if (!isdigit((unsigned char)imsi[i])) {
      return 0;
    }
  }
  char mcc[4];
  char mnc3[4];
  char mnc2[3];
  memcpy(mcc, imsi, 3U);
  mcc[3] = '\0';
  memcpy(mnc3, imsi + 3, 3U);
  mnc3[3] = '\0';
  memcpy(mnc2, imsi + 3, 2U);
  mnc2[2] = '\0';

  if (ims_profile_auto_match_or_install(mcc, mnc3, allow_fw_install, out, out_installed_from_fw)) {
    if (out_mcc) ims_str_copy(out_mcc, 8U, mcc);
    if (out_mnc) ims_str_copy(out_mnc, 8U, mnc3);
    return 1;
  }
  if (ims_profile_auto_match_or_install(mcc, mnc2, allow_fw_install, out, out_installed_from_fw)) {
    if (out_mcc) ims_str_copy(out_mcc, 8U, mcc);
    if (out_mnc) ims_str_copy(out_mnc, 8U, mnc2);
    return 1;
  }
  return 0;
}

static inline void ims_config_defaults(struct ims_config *cfg) {
  if (!cfg) {
    return;
  }
  memset(cfg, 0, sizeof(*cfg));
  ims_str_copy(cfg->volte_mode, sizeof(cfg->volte_mode), "auto");
  ims_str_copy(cfg->vowifi_mode, sizeof(cfg->vowifi_mode), "auto");
  ims_str_copy(cfg->volte_backend, sizeof(cfg->volte_backend), "auto");
  ims_str_copy(cfg->ims_apn, sizeof(cfg->ims_apn), "ims");
  cfg->ims_sim_slot = 1;
  cfg->auto_install_mbn = 1;
  cfg->vowifi_roaming = 0;
  ims_str_copy(cfg->wfc_preference, sizeof(cfg->wfc_preference), "cellular_preferred");
  ims_str_copy(cfg->vowifi_codec, sizeof(cfg->vowifi_codec), "amr-wb");
  ims_str_copy(cfg->sip_transport, sizeof(cfg->sip_transport), "auto");
  ims_str_copy(cfg->sip_ipsec, sizeof(cfg->sip_ipsec), "auto");
  cfg->keep_lte_on_screen_off = 1;
  ims_str_copy(cfg->volte_auto_plmns, sizeof(cfg->volte_auto_plmns), "208-15,208-16");
}

static inline int ims_config_set_kv(struct ims_config *cfg, const char *key, const char *val) {
  if (!cfg || !key || !val) {
    return -1;
  }
  if (strcmp(key, "volte_mode") == 0) {
    if (strcmp(val, "auto") && strcmp(val, "on") && strcmp(val, "off")) {
      return -1;
    }
    ims_str_copy(cfg->volte_mode, sizeof(cfg->volte_mode), val);
  } else if (strcmp(key, "vowifi_mode") == 0) {
    if (strcmp(val, "auto") && strcmp(val, "on") && strcmp(val, "off")) {
      return -1;
    }
    ims_str_copy(cfg->vowifi_mode, sizeof(cfg->vowifi_mode), val);
  } else if (strcmp(key, "volte_backend") == 0) {
    if (strcmp(val, "auto") && strcmp(val, "baseband") && strcmp(val, "userspace")) {
      return -1;
    }
    ims_str_copy(cfg->volte_backend, sizeof(cfg->volte_backend), val);
  } else if (strcmp(key, "epdg_server") == 0) {
    ims_str_copy(cfg->epdg_server, sizeof(cfg->epdg_server), val);
  } else if (strcmp(key, "ims_apn") == 0) {
    if (!*val) {
      return -1;
    }
    ims_str_copy(cfg->ims_apn, sizeof(cfg->ims_apn), val);
  } else if (strcmp(key, "ims_sim_slot") == 0) {
    int s = atoi(val);
    if (s != 1 && s != 2) {
      return -1;
    }
    cfg->ims_sim_slot = s;
  } else if (strcmp(key, "active_mbn") == 0) {
    ims_str_copy(cfg->active_mbn, sizeof(cfg->active_mbn), val);
  } else if (strcmp(key, "auto_install_mbn") == 0) {
    cfg->auto_install_mbn = (strcmp(val, "1") == 0 || strcmp(val, "true") == 0) ? 1 : 0;
  } else if (strcmp(key, "vowifi_roaming") == 0) {
    cfg->vowifi_roaming = (strcmp(val, "1") == 0 || strcmp(val, "true") == 0) ? 1 : 0;
  } else if (strcmp(key, "wfc_preference") == 0) {
    if (strcmp(val, "cellular_preferred") && strcmp(val, "wifi_preferred") &&
        strcmp(val, "wifi_only")) {
      return -1;
    }
    ims_str_copy(cfg->wfc_preference, sizeof(cfg->wfc_preference), val);
  } else if (strcmp(key, "vowifi_codec") == 0) {
    if (strcmp(val, "amr-wb") && strcmp(val, "amr-nb") && strcmp(val, "pcmu") &&
        strcmp(val, "pcma")) {
      return -1;
    }
    ims_str_copy(cfg->vowifi_codec, sizeof(cfg->vowifi_codec), val);
  } else if (strcmp(key, "sip_realm") == 0) {
    ims_str_copy(cfg->sip_realm, sizeof(cfg->sip_realm), val);
  } else if (strcmp(key, "pcscf_override") == 0) {
    ims_str_copy(cfg->pcscf_override, sizeof(cfg->pcscf_override), val);
  } else if (strcmp(key, "sip_transport") == 0) {
    if (strcmp(val, "auto") && strcmp(val, "udp") && strcmp(val, "tcp")) {
      return -1;
    }
    ims_str_copy(cfg->sip_transport, sizeof(cfg->sip_transport), val);
  } else if (strcmp(key, "sip_ipsec") == 0) {
    if (strcmp(val, "auto") && strcmp(val, "on") && strcmp(val, "off")) {
      return -1;
    }
    ims_str_copy(cfg->sip_ipsec, sizeof(cfg->sip_ipsec), val);
  } else if (strcmp(key, "keep_lte_on_screen_off") == 0) {
    cfg->keep_lte_on_screen_off = (strcmp(val, "0") != 0 && strcmp(val, "false") != 0) ? 1 : 0;
  } else if (strcmp(key, "volte_auto_plmns") == 0) {
    if (strcasecmp(val, "none") == 0) {
      cfg->volte_auto_plmns[0] = '\0';
    } else {
      char cleaned[sizeof(cfg->volte_auto_plmns)];
      ims_str_copy(cleaned, sizeof(cleaned), val);
      ims_trim_ascii(cleaned);
      ims_str_copy(cfg->volte_auto_plmns, sizeof(cfg->volte_auto_plmns), cleaned);
    }
  } else {
    return -1;
  }
  return 0;
}

static inline int ims_config_load(struct ims_config *cfg, const char *path_override) {
  ims_config_defaults(cfg);
  const char *p = path_override ? path_override : ims_conf_path();
  FILE *fp = fopen(p, "r");
  if (!fp) {
    return -1;
  }
  char line[512];
  while (fgets(line, sizeof(line), fp) != NULL) {
    char *hash = strchr(line, '#');
    if (hash) {
      *hash = '\0';
    }
    ims_trim_ascii(line);
    if (line[0] == '\0' || line[0] == '[') {
      continue;
    }
    char *eq = strchr(line, '=');
    if (!eq) {
      continue;
    }
    *eq = '\0';
    char *k = line;
    char *v = eq + 1;
    ims_trim_ascii(k);
    ims_trim_ascii(v);
    size_t vlen = strlen(v);
    if (vlen >= 2 && ((v[0] == '"' && v[vlen - 1] == '"') ||
                      (v[0] == '\'' && v[vlen - 1] == '\''))) {
      v[vlen - 1] = '\0';
      v++;
    }
    (void)ims_config_set_kv(cfg, k, v);
  }
  fclose(fp);
  return 0;
}

static inline int ims_config_save(const struct ims_config *cfg, const char *path_override) {
  if (!cfg) {
    return -1;
  }
  const char *p = path_override ? path_override : ims_conf_path();
  char buf[2048];
  snprintf(buf, sizeof(buf),
           "# Bananarchy IMS / VoLTE / VoWiFi configuration\n"
           "volte_mode=%s\n"
           "vowifi_mode=%s\n"
           "volte_backend=%s\n"
           "epdg_server=%s\n"
           "ims_apn=%s\n"
           "ims_sim_slot=%d\n"
           "active_mbn=%s\n"
           "auto_install_mbn=%d\n"
           "vowifi_roaming=%d\n"
           "wfc_preference=%s\n"
           "vowifi_codec=%s\n"
           "sip_realm=%s\n"
           "pcscf_override=%s\n"
           "sip_transport=%s\n"
           "sip_ipsec=%s\n"
           "keep_lte_on_screen_off=%d\n"
           "volte_auto_plmns=%s\n",
           cfg->volte_mode, cfg->vowifi_mode, cfg->volte_backend, cfg->epdg_server,
           cfg->ims_apn, cfg->ims_sim_slot, cfg->active_mbn, cfg->auto_install_mbn,
           cfg->vowifi_roaming, cfg->wfc_preference, cfg->vowifi_codec, cfg->sip_realm,
           cfg->pcscf_override, cfg->sip_transport, cfg->sip_ipsec,
           cfg->keep_lte_on_screen_off, cfg->volte_auto_plmns);
  return ims_write_atomic(p, buf, 0644);
}

static inline void ims_state_defaults(struct ims_runtime_state *st) {
  if (!st) {
    return;
  }
  memset(st, 0, sizeof(*st));
  ims_str_copy(st->volte_mode, sizeof(st->volte_mode), "auto");
  ims_str_copy(st->volte_backend, sizeof(st->volte_backend), "none");
  ims_str_copy(st->vowifi_mode, sizeof(st->vowifi_mode), "auto");
  ims_str_copy(st->access_tech, sizeof(st->access_tech), "unknown");
  st->vowifi_sim = 1;
}

static inline void ims_sanitize_env_val(char *dst, size_t dst_len, const char *src) {
  size_t j = 0;
  if (!dst || dst_len == 0) {
    return;
  }
  for (size_t i = 0; src && src[i] && j + 1 < dst_len; i++) {
    unsigned char ch = (unsigned char)src[i];
    if (ch == '\'' || ch == '"' || ch == '$' || ch == '`' || ch == '\\' ||
        ch == '\n' || ch == '\r') {
      continue;
    }
    if (ch >= 0x20) {
      dst[j++] = (char)ch;
    }
  }
  dst[j] = '\0';
}

static inline int ims_state_write(const struct ims_runtime_state *st) {
  if (!st) {
    return -1;
  }
  char path[PATH_MAX];
  ims_state_file_path(path, sizeof(path), "state.env");

  char desc[128], ver[32], epdg[128], pcscf[64], tip[64], tiface[32];
  char apn_if[32], apn_ip[64], err[128], mbn[64], tech[32];
  ims_sanitize_env_val(desc, sizeof(desc), st->mbn_description);
  ims_sanitize_env_val(ver, sizeof(ver), st->mbn_version);
  ims_sanitize_env_val(epdg, sizeof(epdg), st->epdg_host);
  ims_sanitize_env_val(pcscf, sizeof(pcscf), st->pcscf_addr);
  ims_sanitize_env_val(tip, sizeof(tip), st->tun_ip);
  ims_sanitize_env_val(tiface, sizeof(tiface), st->tun_iface);
  ims_sanitize_env_val(apn_if, sizeof(apn_if), st->ims_apn_iface);
  ims_sanitize_env_val(apn_ip, sizeof(apn_ip), st->ims_apn_ip);
  ims_sanitize_env_val(err, sizeof(err), st->last_error);
  ims_sanitize_env_val(mbn, sizeof(mbn), st->active_mbn);
  ims_sanitize_env_val(tech, sizeof(tech), st->access_tech);

  char buf[2048];
  snprintf(buf, sizeof(buf),
           "VOLTE_MODE=%s\n"
           "VOLTE_BACKEND=%s\n"
           "VOLTE_ACTIVE=%d\n"
           "VOLTE_REGISTERED=%d\n"
           "VOLTE_CAPABLE=%d\n"
           "NETWORK_4G_ONLY=%d\n"
           "ACCESS_TECH=%s\n"
           "VOWIFI_MODE=%s\n"
           "VOWIFI_ACTIVE=%d\n"
           "VOWIFI_REGISTERED=%d\n"
           "VOWIFI_IPV6_EPDG=%d\n"
           "VOWIFI_SIM=%d\n"
           "ACTIVE_MBN=%s\n"
           "MBN_DESCRIPTION='%s'\n"
           "MBN_VERSION='%s'\n"
           "EPDG_HOST='%s'\n"
           "PCSCF_ADDR='%s'\n"
           "TUN_IP='%s'\n"
           "TUN_IFACE='%s'\n"
           "IMS_APN_IFACE='%s'\n"
           "IMS_APN_IP='%s'\n"
           "MCC=%s\n"
           "MNC=%s\n"
           "LAST_ERROR='%s'\n",
           st->volte_mode, st->volte_backend, st->volte_active, st->volte_registered,
           st->volte_capable, st->network_4g_only, tech, st->vowifi_mode, st->vowifi_active,
           st->vowifi_registered, st->vowifi_ipv6_epdg, st->vowifi_sim, mbn, desc, ver,
           epdg, pcscf, tip, tiface, apn_if, apn_ip, st->mcc, st->mnc, err);
  return ims_write_atomic(path, buf, 0644);
}

static inline int ims_state_read(struct ims_runtime_state *st) {
  ims_state_defaults(st);
  char path[PATH_MAX];
  ims_state_file_path(path, sizeof(path), "state.env");
  FILE *fp = fopen(path, "r");
  if (!fp) {
    return -1;
  }
  char line[512];
  while (fgets(line, sizeof(line), fp) != NULL) {
    ims_trim_ascii(line);
    char *eq = strchr(line, '=');
    if (!eq) {
      continue;
    }
    *eq = '\0';
    char *k = line;
    char *v = eq + 1;
    size_t vlen = strlen(v);
    if (vlen >= 2 && v[0] == '\'' && v[vlen - 1] == '\'') {
      v[vlen - 1] = '\0';
      v++;
    }
    if (strcmp(k, "VOLTE_MODE") == 0) {
      ims_str_copy(st->volte_mode, sizeof(st->volte_mode), v);
    } else if (strcmp(k, "VOLTE_BACKEND") == 0) {
      ims_str_copy(st->volte_backend, sizeof(st->volte_backend), v);
    } else if (strcmp(k, "VOLTE_ACTIVE") == 0) {
      st->volte_active = atoi(v);
    } else if (strcmp(k, "VOLTE_REGISTERED") == 0) {
      st->volte_registered = atoi(v);
    } else if (strcmp(k, "VOLTE_CAPABLE") == 0) {
      st->volte_capable = atoi(v);
    } else if (strcmp(k, "NETWORK_4G_ONLY") == 0) {
      st->network_4g_only = atoi(v);
    } else if (strcmp(k, "ACCESS_TECH") == 0) {
      ims_str_copy(st->access_tech, sizeof(st->access_tech), v);
    } else if (strcmp(k, "VOWIFI_MODE") == 0) {
      ims_str_copy(st->vowifi_mode, sizeof(st->vowifi_mode), v);
    } else if (strcmp(k, "VOWIFI_ACTIVE") == 0) {
      st->vowifi_active = atoi(v);
    } else if (strcmp(k, "VOWIFI_REGISTERED") == 0) {
      st->vowifi_registered = atoi(v);
    } else if (strcmp(k, "VOWIFI_IPV6_EPDG") == 0) {
      st->vowifi_ipv6_epdg = atoi(v);
    } else if (strcmp(k, "VOWIFI_SIM") == 0) {
      st->vowifi_sim = atoi(v);
    } else if (strcmp(k, "ACTIVE_MBN") == 0) {
      ims_str_copy(st->active_mbn, sizeof(st->active_mbn), v);
    } else if (strcmp(k, "MBN_DESCRIPTION") == 0) {
      ims_str_copy(st->mbn_description, sizeof(st->mbn_description), v);
    } else if (strcmp(k, "MBN_VERSION") == 0) {
      ims_str_copy(st->mbn_version, sizeof(st->mbn_version), v);
    } else if (strcmp(k, "EPDG_HOST") == 0) {
      ims_str_copy(st->epdg_host, sizeof(st->epdg_host), v);
    } else if (strcmp(k, "PCSCF_ADDR") == 0) {
      ims_str_copy(st->pcscf_addr, sizeof(st->pcscf_addr), v);
    } else if (strcmp(k, "TUN_IP") == 0) {
      ims_str_copy(st->tun_ip, sizeof(st->tun_ip), v);
    } else if (strcmp(k, "TUN_IFACE") == 0) {
      ims_str_copy(st->tun_iface, sizeof(st->tun_iface), v);
    } else if (strcmp(k, "IMS_APN_IFACE") == 0) {
      ims_str_copy(st->ims_apn_iface, sizeof(st->ims_apn_iface), v);
    } else if (strcmp(k, "IMS_APN_IP") == 0) {
      ims_str_copy(st->ims_apn_ip, sizeof(st->ims_apn_ip), v);
    } else if (strcmp(k, "MCC") == 0) {
      ims_str_copy(st->mcc, sizeof(st->mcc), v);
    } else if (strcmp(k, "MNC") == 0) {
      ims_str_copy(st->mnc, sizeof(st->mnc), v);
    } else if (strcmp(k, "LAST_ERROR") == 0) {
      ims_str_copy(st->last_error, sizeof(st->last_error), v);
    }
  }
  fclose(fp);
  return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* BANANARCHY_IMS_MBN_H */
