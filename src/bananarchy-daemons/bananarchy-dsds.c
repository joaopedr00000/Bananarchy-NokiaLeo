#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/* Compiled DSDS Secondary GW QMI SMS + Voice daemon replacing python3 dsds-daemon. */
#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/un.h>
#if defined(__has_include) && __has_include(<linux/qrtr.h>)
#include <linux/qrtr.h>
#else
struct sockaddr_qrtr {
  sa_family_t sq_family;
  uint32_t sq_node;
  uint32_t sq_port;
};
#endif

#include "common.h"

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif
#ifndef QRTR_PORT_CTRL
#define QRTR_PORT_CTRL 0xfffffffeU
#endif
#ifndef QRTR_TYPE_NEW_SERVER
#define QRTR_TYPE_NEW_SERVER 4U
#endif
#ifndef QRTR_TYPE_NEW_LOOKUP
#define QRTR_TYPE_NEW_LOOKUP 10U
#endif

#define QMI_SERVICE_WMS 5U
#define QMI_SERVICE_VOICE 9U
#define QMI_SERVICE_UIM 11U

#define CALLS_DIR "/run/user/10000/sxmo_calls"
#define LOG_DIR "/home/user/.local/share/sxmo/modem"
#define MODEMLOG "/home/user/.local/share/sxmo/modem/modemlog.tsv"
#define BLOCK_FILE "/home/user/.config/sxmo/block.tsv"
#define BLOCK_DIR "/home/user/.local/share/sxmo/block"
#define LOCK_PATH "/tmp/dsds_daemon.lock"
#define HANGUP_PATH "/tmp/sxmo_hangup_requested"

#define MAX_PENDING_INDS 32
#define MAX_MULTIPART_MSGS 16
#define MAX_MULTIPART_SEGS 16
#define MAX_DEDUP_ENTRIES 64
#define MAX_CALLS 16

static volatile sig_atomic_t stop_requested = 0;
static uid_t user_uid = SESSION_UID;
static gid_t user_gid = SESSION_GID;

static BA_UNUSED void handle_signal(int sig)
{
  (void)sig;
  stop_requested = 1;
}

static BA_UNUSED uint16_t get_le16(const uint8_t *p)
{
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static BA_UNUSED uint32_t get_le32(const uint8_t *p)
{
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static BA_UNUSED void put_le16(uint8_t *p, uint16_t v)
{
  p[0] = (uint8_t)(v & 0xFF);
  p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static BA_UNUSED void put_le32(uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)(v & 0xFF);
  p[1] = (uint8_t)((v >> 8) & 0xFF);
  p[2] = (uint8_t)((v >> 16) & 0xFF);
  p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static BA_UNUSED void sleep_ms(int ms)
{
  struct timespec ts;
  ts.tv_sec = ms / 1000;
  ts.tv_nsec = (long)(ms % 1000) * 1000000L;
  while(nanosleep(&ts, &ts) < 0 && errno == EINTR && !stop_requested) {
  }
}

static void format_now_iso(char *out, size_t len)
{
  time_t now;
  struct tm tm_now;
  char base[32];
  char tz[16];
  ba_refresh_tz();
  now = time(NULL);
  localtime_r(&now, &tm_now);
  strftime(base, sizeof(base), "%Y-%m-%dT%H:%M:%S", &tm_now);
  strftime(tz, sizeof(tz), "%z", &tm_now);
  if(strlen(tz) == 5 && (tz[0] == '+' || tz[0] == '-')) {
    snprintf(out, len, "%s%c%c%c:%c%c", base, tz[0], tz[1], tz[2], tz[3], tz[4]);
  } else {
    safe_copy(out, len, base);
  }
}

static void chown_user_if_root(const char *path)
{
  if(geteuid() == 0) {
    if(chown(path, user_uid, user_gid) < 0) {
    }
  }
}

static void ensure_user_dir(const char *path, const char *stop_at)
{
  char buf[PATH_MAX];
  char *parts[32];
  int count = 0;
  int i;
  safe_copy(buf, sizeof(buf), path);
  while(buf[0] != '\0' && strcmp(buf, stop_at) != 0 && strcmp(buf, "/") != 0 &&
        count < 32) {
    char *slash;
    parts[count++] = strdup(buf);
    slash = strrchr(buf, '/');
    if(!slash || slash == buf)
      break;
    *slash = '\0';
  }
  for(i = count - 1; i >= 0; i--) {
    struct stat st;
    if(mkdir(parts[i], 0755) < 0 && errno != EEXIST) {
      free(parts[i]);
      continue;
    }
    if(stat(parts[i], &st) == 0 && st.st_uid == 0)
      chown_user_if_root(parts[i]);
    free(parts[i]);
  }
}

static BA_UNUSED void repair_tree_ownership(const char *root_dir)
{
  DIR *dir = opendir(root_dir);
  struct dirent *de;
  if(!dir)
    return;
  while((de = readdir(dir)) != NULL) {
    char sub[PATH_MAX];
    struct stat st;
    if(strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
      continue;
    snprintf(sub, sizeof(sub), "%s/%s", root_dir, de->d_name);
    if(lstat(sub, &st) == 0) {
      if(st.st_uid == 0)
        chown_user_if_root(sub);
      if(S_ISDIR(st.st_mode))
        repair_tree_ownership(sub);
    }
  }
  closedir(dir);
}

static void append_line_fsync_owned(const char *dir_path, const char *file_path,
                                    const char *text, int do_fsync)
{
  int fd;
  size_t len = strlen(text);
  size_t off = 0;
  ensure_user_dir(dir_path, "/home/user");
  fd = open(file_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
  if(fd < 0)
    return;
  while(off < len) {
    ssize_t n = write(fd, text + off, len - off);
    if(n <= 0)
      break;
    off += (size_t)n;
  }
  if(do_fsync)
    fsync(fd);
  close(fd);
  chown_user_if_root(file_path);
}

static void append_modemlog(const char *line)
{
  append_line_fsync_owned(LOG_DIR, MODEMLOG, line, 1);
}

static void run_user_sh_async(const char *cmd, const char *sms_sender,
                              const char *sms_text)
{
  pid_t mid = fork();
  if(mid == 0) {
    pid_t leaf;
    setsid();
    leaf = fork();
    if(leaf == 0) {
      int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
      if(nullfd >= 0) {
        dup2(nullfd, STDIN_FILENO);
        dup2(nullfd, STDOUT_FILENO);
        dup2(nullfd, STDERR_FILENO);
        if(nullfd > STDERR_FILENO)
          close(nullfd);
      }
      if(geteuid() == 0) {
        if(setgid(user_gid) != 0 || setuid(user_uid) != 0)
          _exit(127);
      }
      setenv("DISPLAY", ":0", 1);
      setenv("XDG_RUNTIME_DIR", "/run/user/10000", 1);
      setenv("HOME", "/home/user", 1);
      setenv("USER", "user", 1);
      setenv("PATH",
             "/usr/share/sxmo/default_hooks:/usr/bin:/bin:/usr/sbin:/sbin", 1);
      if(sms_sender)
        setenv("SXMO_SMS_SENDER", sms_sender, 1);
      if(sms_text)
        setenv("SXMO_SMS_TEXT", sms_text, 1);
      execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
      _exit(127);
    }
    _exit(0);
  }
  if(mid > 0) {
    int st;
    while(waitpid(mid, &st, 0) < 0 && errno == EINTR) {
    }
  }
}

static BA_UNUSED void run_dbus_voice_signal(const char *member)
{
  pid_t pid = fork();
  if(pid == 0) {
    int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
    char sig_arg[128];
    if(nullfd >= 0) {
      dup2(nullfd, STDIN_FILENO);
      dup2(nullfd, STDOUT_FILENO);
      dup2(nullfd, STDERR_FILENO);
      if(nullfd > STDERR_FILENO)
        close(nullfd);
    }
    snprintf(sig_arg, sizeof(sig_arg), "org.ofono.VoiceCallManager.%s", member);
    execlp("dbus-send", "dbus-send", "--system", "--type=signal", "/",
           sig_arg, (char *)NULL);
    _exit(127);
  }
  if(pid > 0) {
    int st;
    while(waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
  }
}

static void send_fifo_line(const char *fifo_path, const char *line)
{
  struct stat st;
  int fd;
  char msg[512];
  size_t len;
  if(stat(fifo_path, &st) < 0)
    return;
  fd = open(fifo_path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
  if(fd < 0)
    return;
  snprintf(msg, sizeof(msg), "%s\n", line);
  len = strlen(msg);
  if(write(fd, msg, len) < 0) {
  }
  close(fd);
}

/* ==================== 3GPP SMS-DELIVER PDU Decoder ==================== */

static const uint16_t gsm7_basic_ucs[128] = {
  0x0040, 0x00A3, 0x0024, 0x00A5, 0x00E8, 0x00E9, 0x00F9, 0x00EC,
  0x00F2, 0x00C7, 0x000A, 0x00D8, 0x00F8, 0x000D, 0x00C5, 0x00E5,
  0x0394, 0x005F, 0x03A6, 0x0393, 0x039B, 0x03A9, 0x03A0, 0x03A8,
  0x03A3, 0x0398, 0x039E, 0x001B, 0x00C6, 0x00E6, 0x00DF, 0x00C9,
  0x0020, 0x0021, 0x0022, 0x0023, 0x00A4, 0x0025, 0x0026, 0x0027,
  0x0028, 0x0029, 0x002A, 0x002B, 0x002C, 0x002D, 0x002E, 0x002F,
  0x0030, 0x0031, 0x0032, 0x0033, 0x0034, 0x0035, 0x0036, 0x0037,
  0x0038, 0x0039, 0x003A, 0x003B, 0x003C, 0x003D, 0x003E, 0x003F,
  0x00A1, 0x0041, 0x0042, 0x0043, 0x0044, 0x0045, 0x0046, 0x0047,
  0x0048, 0x0049, 0x004A, 0x004B, 0x004C, 0x004D, 0x004E, 0x004F,
  0x0050, 0x0051, 0x0052, 0x0053, 0x0054, 0x0055, 0x0056, 0x0057,
  0x0058, 0x0059, 0x005A, 0x00C4, 0x00D6, 0x00D1, 0x00DC, 0x00A7,
  0x00BF, 0x0061, 0x0062, 0x0063, 0x0064, 0x0065, 0x0066, 0x0067,
  0x0068, 0x0069, 0x006A, 0x006B, 0x006C, 0x006D, 0x006E, 0x006F,
  0x0070, 0x0071, 0x0072, 0x0073, 0x0074, 0x0075, 0x0076, 0x0077,
  0x0078, 0x0079, 0x007A, 0x00E4, 0x00F6, 0x00F1, 0x00FC, 0x00E0
};

static uint16_t gsm7_ext_ucs(uint8_t code)
{
  switch(code) {
    case 0x0A: return 0x000C;
    case 0x14: return 0x005E;
    case 0x28: return 0x007B;
    case 0x29: return 0x007D;
    case 0x2F: return 0x005C;
    case 0x3C: return 0x005B;
    case 0x3D: return 0x007E;
    case 0x3E: return 0x005D;
    case 0x40: return 0x007C;
    case 0x65: return 0x20AC;
    default: return 0;
  }
}

static size_t append_utf8(char *out, size_t cap, size_t pos, uint32_t cp)
{
  if(cp <= 0x7F) {
    if(pos + 1 < cap)
      out[pos++] = (char)cp;
  } else if(cp <= 0x7FF) {
    if(pos + 2 < cap) {
      out[pos++] = (char)(0xC0 | (cp >> 6));
      out[pos++] = (char)(0x80 | (cp & 0x3F));
    }
  } else if(cp <= 0xFFFF) {
    if(pos + 3 < cap) {
      out[pos++] = (char)(0xE0 | (cp >> 12));
      out[pos++] = (char)(0x80 | ((cp >> 6) & 0x3F));
      out[pos++] = (char)(0x80 | (cp & 0x3F));
    }
  } else if(cp <= 0x10FFFF) {
    if(pos + 4 < cap) {
      out[pos++] = (char)(0xF0 | (cp >> 18));
      out[pos++] = (char)(0x80 | ((cp >> 12) & 0x3F));
      out[pos++] = (char)(0x80 | ((cp >> 6) & 0x3F));
      out[pos++] = (char)(0x80 | (cp & 0x3F));
    }
  }
  out[pos] = '\0';
  return pos;
}

static void decode_gsm7_range(const uint8_t *data, size_t data_len,
                              int start_septet, int total_septets,
                              char *out, size_t cap, char ext_fallback)
{
  int i;
  int esc = 0;
  size_t pos = 0;
  out[0] = '\0';
  for(i = start_septet; i < total_septets; i++) {
    int bit_off = i * 7;
    size_t byte_idx = (size_t)(bit_off / 8);
    int shift = bit_off % 8;
    uint8_t val;
    if(byte_idx >= data_len)
      break;
    val = (uint8_t)((data[byte_idx] >> shift) & 0x7F);
    if(shift > 1 && (byte_idx + 1) < data_len)
      val |= (uint8_t)((data[byte_idx + 1] << (8 - shift)) & 0x7F);
    if(esc) {
      uint16_t ucs = gsm7_ext_ucs(val);
      esc = 0;
      if(ucs != 0)
        pos = append_utf8(out, cap, pos, ucs);
      else if(ext_fallback != '\0')
        pos = append_utf8(out, cap, pos, (uint32_t)(unsigned char)ext_fallback);
    } else if(val == 0x1B) {
      esc = 1;
    } else {
      pos = append_utf8(out, cap, pos, gsm7_basic_ucs[val & 0x7F]);
    }
  }
  out[pos] = '\0';
}

static void decode_ucs2_be(const uint8_t *data, size_t len,
                           char *out, size_t cap)
{
  size_t i = 0;
  size_t pos = 0;
  size_t usable = len & ~1U;
  out[0] = '\0';
  while(i + 1 < usable) {
    uint16_t u = ((uint16_t)data[i] << 8) | (uint16_t)data[i + 1];
    i += 2;
    if(u >= 0xD800 && u <= 0xDBFF) {
      if(i + 1 < usable) {
        uint16_t u2 = ((uint16_t)data[i] << 8) | (uint16_t)data[i + 1];
        if(u2 >= 0xDC00 && u2 <= 0xDFFF) {
          uint32_t cp = 0x10000U + (((uint32_t)(u - 0xD800) << 10) |
                                    (uint32_t)(u2 - 0xDC00));
          pos = append_utf8(out, cap, pos, cp);
          i += 2;
          continue;
        }
      }
      pos = append_utf8(out, cap, pos, 0xFFFD);
    } else if(u >= 0xDC00 && u <= 0xDFFF) {
      pos = append_utf8(out, cap, pos, 0xFFFD);
    } else {
      pos = append_utf8(out, cap, pos, u);
    }
  }
  out[pos] = '\0';
}

static void decode_utf8_replace(const uint8_t *data, size_t len,
                                char *out, size_t cap)
{
  size_t i = 0;
  size_t pos = 0;
  out[0] = '\0';
  while(i < len) {
    uint8_t b0 = data[i];
    if(b0 < 0x80) {
      pos = append_utf8(out, cap, pos, b0);
      i++;
    } else if((b0 & 0xE0) == 0xC0 && i + 1 < len &&
              (data[i + 1] & 0xC0) == 0x80) {
      uint32_t cp = ((uint32_t)(b0 & 0x1F) << 6) | (data[i + 1] & 0x3F);
      pos = append_utf8(out, cap, pos, (cp >= 0x80) ? cp : 0xFFFD);
      i += 2;
    } else if((b0 & 0xF0) == 0xE0 && i + 2 < len &&
              (data[i + 1] & 0xC0) == 0x80 &&
              (data[i + 2] & 0xC0) == 0x80) {
      uint32_t cp = ((uint32_t)(b0 & 0x0F) << 12) |
                    ((uint32_t)(data[i + 1] & 0x3F) << 6) |
                    (data[i + 2] & 0x3F);
      if(cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))
        cp = 0xFFFD;
      pos = append_utf8(out, cap, pos, cp);
      i += 3;
    } else if((b0 & 0xF8) == 0xF0 && i + 3 < len &&
              (data[i + 1] & 0xC0) == 0x80 &&
              (data[i + 2] & 0xC0) == 0x80 &&
              (data[i + 3] & 0xC0) == 0x80) {
      uint32_t cp = ((uint32_t)(b0 & 0x07) << 18) |
                    ((uint32_t)(data[i + 1] & 0x3F) << 12) |
                    ((uint32_t)(data[i + 2] & 0x3F) << 6) |
                    (data[i + 3] & 0x3F);
      if(cp < 0x10000 || cp > 0x10FFFF)
        cp = 0xFFFD;
      pos = append_utf8(out, cap, pos, cp);
      i += 4;
    } else {
      pos = append_utf8(out, cap, pos, 0xFFFD);
      i++;
    }
  }
  out[pos] = '\0';
}

static void decode_bcd_addr(const uint8_t *data, size_t data_len,
                            int num_digits, uint8_t ton_npi,
                            char *out, size_t cap)
{
  int ton = (ton_npi >> 4) & 0x07;
  size_t pos = 0;
  size_t i;
  int dcount = 0;
  out[0] = '\0';
  if(ton == 5) {
    int total_septets = (num_digits * 4) / 7;
    size_t len;
    decode_gsm7_range(data, data_len, 0, total_septets, out, cap, '\0');
    len = strlen(out);
    while(len > 0 && (out[len - 1] == '@' || out[len - 1] == ' '))
      out[--len] = '\0';
    while(out[0] == '@' || out[0] == ' ') {
      memmove(out, out + 1, strlen(out));
    }
    return;
  }
  if(ton == 1 && pos + 1 < cap)
    out[pos++] = '+';
  for(i = 0; i < data_len && dcount < num_digits && pos + 1 < cap; i++) {
    uint8_t lo = data[i] & 0x0F;
    uint8_t hi = (data[i] >> 4) & 0x0F;
    if(lo < 10) {
      out[pos++] = (char)('0' + lo);
      dcount++;
    }
    if(hi < 10 && dcount < num_digits && pos + 1 < cap) {
      out[pos++] = (char)('0' + hi);
      dcount++;
    }
  }
  out[pos] = '\0';
}

static int unbcd(uint8_t b)
{
  uint8_t lo = b & 0x0F;
  uint8_t hi = (b >> 4) & 0x0F;
  if(lo > 9 || hi > 9)
    return -1;
  return (int)(lo * 10 + hi);
}

struct decoded_sms {
  char sender[64];
  char time_iso[32];
  char text[2048];
  int has_ref;
  uint16_t csms_ref;
  uint8_t csms_total;
  uint8_t csms_seq;
};

static int parse_deliver_tpdu(const uint8_t *pdu, size_t pdu_len, size_t pos,
                              struct decoded_sms *out)
{
  uint8_t first_octet;
  int udhi;
  uint8_t oa_digits;
  uint8_t oa_ton_npi;
  size_t oa_byte_len;
  char raw_sender[64];
  uint8_t dcs;
  const uint8_t *scts;
  uint8_t udl;
  const uint8_t *ud;
  size_t ud_len;
  int yr, mo, dy, hr, mi, sc;
  size_t udh_bytes = 0;
  int has_ref = 0;
  uint16_t csms_ref = 0;
  uint8_t csms_total = 1;
  uint8_t csms_seq = 1;
  int alphabet;
  size_t j = 0;
  size_t k;

  if(pos + 12 > pdu_len)
    return -1;
  first_octet = pdu[pos];
  if((first_octet & 0x03) != 0)
    return -1;
  udhi = (first_octet & 0x40) != 0;
  pos += 1;

  oa_digits = pdu[pos];
  oa_ton_npi = pdu[pos + 1];
  if(oa_digits > 24 || (oa_ton_npi & 0x80) == 0)
    return -1;
  oa_byte_len = (size_t)((oa_digits + 1) / 2);
  if(pos + 2 + oa_byte_len + 10 > pdu_len)
    return -1;
  decode_bcd_addr(pdu + pos + 2, oa_byte_len, oa_digits, oa_ton_npi,
                  raw_sender, sizeof(raw_sender));
  pos += 2 + oa_byte_len;

  /* pdu[pos] is PID */
  dcs = pdu[pos + 1];
  scts = pdu + pos + 2;
  udl = pdu[pos + 9];
  ud = pdu + pos + 10;
  ud_len = pdu_len - (pos + 10);

  yr = unbcd(scts[0]);
  mo = unbcd(scts[1]);
  dy = unbcd(scts[2]);
  hr = unbcd(scts[3]);
  mi = unbcd(scts[4]);
  sc = unbcd(scts[5]);
  if(yr < 0 || mo < 1 || mo > 12 || dy < 1 || dy > 31 ||
     hr < 0 || hr > 23 || mi < 0 || mi > 59 || sc < 0 || sc > 59) {
    return -1;
  }
  yr += 2000;
  snprintf(out->time_iso, sizeof(out->time_iso),
           "%04d-%02d-%02dT%02d:%02d:%02d", yr, mo, dy, hr, mi, sc);

  if(udhi && ud_len >= 1) {
    uint8_t udh_len = ud[0];
    size_t upos = 1;
    udh_bytes = 1U + (size_t)udh_len;
    if(udh_bytes > ud_len)
      return -1;
    while(upos + 2 <= udh_bytes) {
      uint8_t iei = ud[upos];
      uint8_t ielen = ud[upos + 1];
      const uint8_t *iedata = ud + upos + 2;
      if(upos + 2 + ielen > udh_bytes)
        break;
      if(iei == 0x00 && ielen >= 3) {
        has_ref = 1;
        csms_ref = iedata[0];
        csms_total = iedata[1];
        csms_seq = iedata[2];
      } else if(iei == 0x08 && ielen >= 4) {
        has_ref = 1;
        csms_ref = (uint16_t)(((uint16_t)iedata[0] << 8) | iedata[1]);
        csms_total = iedata[2];
        csms_seq = iedata[3];
      }
      upos += 2 + ielen;
    }
    if(has_ref && (csms_total < 1 || csms_seq < 1 || csms_seq > csms_total)) {
      has_ref = 0;
      csms_ref = 0;
      csms_total = 1;
      csms_seq = 1;
    }
  }

  if((dcs & 0xC0) == 0x00 || (dcs & 0xC0) == 0x40) {
    alphabet = (dcs >> 2) & 0x03;
    if(alphabet == 3)
      alphabet = 0;
  } else if((dcs & 0xF0) == 0xE0) {
    alphabet = 2;
  } else if((dcs & 0xF0) == 0xC0 || (dcs & 0xF0) == 0xD0) {
    alphabet = 0;
  } else if((dcs & 0xF0) == 0xF0) {
    alphabet = (dcs & 0x04) ? 1 : 0;
  } else {
    alphabet = 0;
  }

  if(alphabet == 2) {
    size_t end_byte = ((size_t)udl < ud_len) ? (size_t)udl : ud_len;
    size_t plen = (end_byte > udh_bytes) ? (end_byte - udh_bytes) : 0;
    decode_ucs2_be(ud + udh_bytes, plen, out->text, sizeof(out->text));
  } else if(alphabet == 1) {
    size_t end_byte = ((size_t)udl < ud_len) ? (size_t)udl : ud_len;
    size_t plen = (end_byte > udh_bytes) ? (end_byte - udh_bytes) : 0;
    decode_utf8_replace(ud + udh_bytes, plen, out->text, sizeof(out->text));
  } else {
    int fill_bits = (udh_bytes > 0) ? (int)((7 - ((udh_bytes * 8) % 7)) % 7) : 0;
    int start_septet = ((int)udh_bytes * 8 + fill_bits) / 7;
    decode_gsm7_range(ud, ud_len, start_septet, (int)udl,
                      out->text, sizeof(out->text), ' ');
  }

  for(k = 0; raw_sender[k] && j + 1 < sizeof(out->sender); k++) {
    unsigned char ch = (unsigned char)raw_sender[k];
    if(ch < 32 || ch == '/' || ch == '\t' || ch == '\r' || ch == '\n')
      continue;
    out->sender[j++] = (char)ch;
  }
  out->sender[j] = '\0';
  while(j > 0 && out->sender[j - 1] == ' ')
    out->sender[--j] = '\0';
  while(out->sender[0] == ' ')
    memmove(out->sender, out->sender + 1, strlen(out->sender));
  if(out->sender[0] == '\0')
    safe_copy(out->sender, sizeof(out->sender), "Unknown");

  out->has_ref = has_ref;
  out->csms_ref = csms_ref;
  out->csms_total = csms_total;
  out->csms_seq = csms_seq;
  return 0;
}

static int decode_sms_deliver(const uint8_t *pdu, size_t pdu_len,
                              int only_tpdu, struct decoded_sms *out)
{
  uint8_t smsc_len;
  if(!pdu || pdu_len < 12)
    return -1;
  if(only_tpdu) {
    if(parse_deliver_tpdu(pdu, pdu_len, 0, out) == 0)
      return 0;
    smsc_len = pdu[0];
    if(smsc_len <= 12 && (smsc_len == 0 || (pdu[1] & 0x80) != 0))
      return parse_deliver_tpdu(pdu, pdu_len, 1U + smsc_len, out);
    return -1;
  }
  smsc_len = pdu[0];
  if(smsc_len <= 12 && (smsc_len == 0 || (pdu[1] & 0x80) != 0)) {
    if(parse_deliver_tpdu(pdu, pdu_len, 1U + smsc_len, out) == 0)
      return 0;
  }
  return parse_deliver_tpdu(pdu, pdu_len, 0, out);
}

/* ==================== Blocklist, CSMS Multipart, Delivery ==================== */

struct dedup_entry {
  int used;
  long long ts_ms;
  char sender[64];
  char time_iso[32];
  int is_csms_done;
  uint16_t ref;
  uint8_t total;
  uint8_t seq;
  char text[512];
};

struct csms_slot {
  int used;
  long long ts_ms;
  int sim_slot;
  char sender[64];
  char time_iso[32];
  uint16_t ref;
  uint8_t total;
  int have_seg[MAX_MULTIPART_SEGS];
  char segs[MAX_MULTIPART_SEGS][512];
};

static struct dedup_entry dedup_table[MAX_DEDUP_ENTRIES];
static struct csms_slot multipart_table[MAX_MULTIPART_MSGS];

static int is_sender_blocked(const char *sender)
{
  FILE *f = fopen(BLOCK_FILE, "r");
  char norm[64];
  size_t npos = 0;
  const char *sfx = NULL;
  char line[512];
  size_t i;

  if(!f)
    return 0;
  for(i = 0; sender[i] && npos + 1 < sizeof(norm); i++) {
    if(isdigit((unsigned char)sender[i]) || sender[i] == '+')
      norm[npos++] = sender[i];
  }
  norm[npos] = '\0';
  if(npos == 0) {
    safe_copy(norm, sizeof(norm), sender);
    npos = strlen(norm);
    while(npos > 0 && isspace((unsigned char)norm[npos - 1]))
      norm[--npos] = '\0';
    while(norm[0] && isspace((unsigned char)norm[0])) {
      memmove(norm, norm + 1, strlen(norm));
      npos--;
    }
  }
  if(npos >= 7)
    sfx = norm + (npos - 7);

  while(fgets(line, sizeof(line), f)) {
    char *tab = strchr(line, '\t');
    char r_norm[64];
    size_t rpos = 0;
    if(tab)
      *tab = '\0';
    for(i = 0; line[i] && rpos + 1 < sizeof(r_norm); i++) {
      if(isdigit((unsigned char)line[i]) || line[i] == '+' || line[i] == '*')
        r_norm[rpos++] = line[i];
    }
    r_norm[rpos] = '\0';
    if(rpos == 0)
      continue;
    if(r_norm[rpos - 1] == '*' && rpos > 1) {
      if(strncmp(norm, r_norm, rpos - 1) == 0) {
        fclose(f);
        return 1;
      }
    } else if(strcmp(r_norm, norm) == 0 ||
              (sfx && rpos >= 7 && strcmp(r_norm + (rpos - 7), sfx) == 0)) {
      fclose(f);
      return 1;
    }
  }
  fclose(f);
  return 0;
}

static void flatten_tsv_text(const char *in, char *out, size_t cap)
{
  size_t i = 0;
  while(in[i] && i + 1 < cap) {
    char c = in[i];
    out[i] = (c == '\t' || c == '\r' || c == '\n') ? ' ' : c;
    i++;
  }
  out[i] = '\0';
}

static void deliver_sms_to_sxmo(const char *sender, const char *text,
                                int sim_slot)
{
  char now_str[40];
  char tsv_text[2048];
  char num_dir[512];
  char sms_file[PATH_MAX];
  char header[2560];
  char log_line[2560];

  format_now_iso(now_str, sizeof(now_str));
  flatten_tsv_text(text, tsv_text, sizeof(tsv_text));

  if(is_sender_blocked(sender)) {
    char blk_log[PATH_MAX];
    snprintf(num_dir, sizeof(num_dir), "%s/%s", BLOCK_DIR, sender);
    ensure_user_dir(num_dir, "/home/user");
    snprintf(sms_file, sizeof(sms_file), "%s/sms.txt", num_dir);
    snprintf(header, sizeof(header), "Received from %s [SIM %d] at %s:\n%s\n\n",
             sender, sim_slot, now_str, text);
    append_line_fsync_owned(num_dir, sms_file, header, 0);
    snprintf(blk_log, sizeof(blk_log), "%s/modemlog.tsv", BLOCK_DIR);
    snprintf(log_line, sizeof(log_line), "%s\trecv_txt\t%s\t[SIM %d] %s\n",
             now_str, sender, sim_slot, tsv_text);
    append_line_fsync_owned(BLOCK_DIR, blk_log, log_line, 0);
    send_fifo_line("/tmp/dwm_plugin_sms.fifo", "REFRESH");
    return;
  }

  snprintf(num_dir, sizeof(num_dir), "%s/%s", LOG_DIR, sender);
  ensure_user_dir(num_dir, "/home/user");
  snprintf(sms_file, sizeof(sms_file), "%s/sms.txt", num_dir);
  snprintf(header, sizeof(header), "Received from %s [SIM %d] at %s:\n%s\n\n",
           sender, sim_slot, now_str, text);
  append_line_fsync_owned(num_dir, sms_file, header, 1);

  snprintf(log_line, sizeof(log_line), "%s\trecv_txt\t%s\t[SIM %d] %s\n",
           now_str, sender, sim_slot, tsv_text);
  append_modemlog(log_line);
  send_fifo_line("/tmp/dwm_plugin_sms.fifo", "REFRESH");
  run_user_sh_async(
    "CONTACTNAME=\"$(sxmo_contacts.sh --name-or-number \"$SXMO_SMS_SENDER\" 2>/dev/null || printf \"%s\" \"$SXMO_SMS_SENDER\")\"; "
    "sxmo_notifs.sh new -g \"incoming-message-$SXMO_SMS_SENDER\" \"xsms tailtextlog '$SXMO_SMS_SENDER'\" \"$CONTACTNAME: $SXMO_SMS_TEXT\" >/dev/null 2>&1 || true; "
    "sxmo_hook_sms.sh \"$CONTACTNAME\" \"$SXMO_SMS_TEXT\"",
    sender, text);
}

static void prune_dedup(long long now)
{
  int i;
  for(i = 0; i < MAX_DEDUP_ENTRIES; i++) {
    if(dedup_table[i].used && (now - dedup_table[i].ts_ms) > 120000LL)
      dedup_table[i].used = 0;
  }
}

static void record_dedup_done(long long now, const char *sender,
                              uint16_t ref, uint8_t total)
{
  int i, slot = 0;
  long long oldest = LLONG_MAX;
  for(i = 0; i < MAX_DEDUP_ENTRIES; i++) {
    if(!dedup_table[i].used) {
      slot = i;
      break;
    }
    if(dedup_table[i].ts_ms < oldest) {
      oldest = dedup_table[i].ts_ms;
      slot = i;
    }
  }
  memset(&dedup_table[slot], 0, sizeof(dedup_table[slot]));
  dedup_table[slot].used = 1;
  dedup_table[slot].is_csms_done = 1;
  dedup_table[slot].ts_ms = now;
  safe_copy(dedup_table[slot].sender, sizeof(dedup_table[slot].sender), sender);
  dedup_table[slot].ref = ref;
  dedup_table[slot].total = total;
}

static int check_and_add_seg_dedup(long long now, const struct decoded_sms *info)
{
  int i, slot = 0;
  long long oldest = LLONG_MAX;
  prune_dedup(now);
  for(i = 0; i < MAX_DEDUP_ENTRIES; i++) {
    if(!dedup_table[i].used) {
      slot = i;
      continue;
    }
    if(!dedup_table[i].is_csms_done &&
       dedup_table[i].ref == info->csms_ref &&
       dedup_table[i].total == info->csms_total &&
       dedup_table[i].seq == info->csms_seq &&
       strcmp(dedup_table[i].sender, info->sender) == 0 &&
       strcmp(dedup_table[i].time_iso, info->time_iso) == 0 &&
       strncmp(dedup_table[i].text, info->text, 511) == 0 &&
       (now - dedup_table[i].ts_ms) < 15000LL) {
      return 1;
    }
    if(dedup_table[i].ts_ms < oldest) {
      oldest = dedup_table[i].ts_ms;
      slot = i;
    }
  }
  for(i = 0; i < MAX_DEDUP_ENTRIES; i++) {
    if(!dedup_table[i].used) {
      slot = i;
      break;
    }
  }
  memset(&dedup_table[slot], 0, sizeof(dedup_table[slot]));
  dedup_table[slot].used = 1;
  dedup_table[slot].ts_ms = now;
  safe_copy(dedup_table[slot].sender, sizeof(dedup_table[slot].sender),
            info->sender);
  safe_copy(dedup_table[slot].time_iso, sizeof(dedup_table[slot].time_iso),
            info->time_iso);
  dedup_table[slot].ref = info->csms_ref;
  dedup_table[slot].total = info->csms_total;
  dedup_table[slot].seq = info->csms_seq;
  safe_copy(dedup_table[slot].text, sizeof(dedup_table[slot].text), info->text);
  return 0;
}

static int is_csms_done(const char *sender, uint16_t ref, uint8_t total)
{
  int i;
  for(i = 0; i < MAX_DEDUP_ENTRIES; i++) {
    if(dedup_table[i].used && dedup_table[i].is_csms_done &&
       dedup_table[i].ref == ref && dedup_table[i].total == total &&
       strcmp(dedup_table[i].sender, sender) == 0) {
      return 1;
    }
  }
  return 0;
}

static BA_UNUSED int has_pending_multipart(void)
{
  int i;
  for(i = 0; i < MAX_MULTIPART_MSGS; i++) {
    if(multipart_table[i].used)
      return 1;
  }
  return 0;
}

typedef void (*sms_emit_fn)(const char *sender, const char *text, int sim_slot);
static sms_emit_fn active_sms_emitter = deliver_sms_to_sxmo;

static void assemble_slot_text(const struct csms_slot *cs, char *out, size_t cap)
{
  uint8_t s;
  out[0] = '\0';
  for(s = 1; s <= cs->total && s <= MAX_MULTIPART_SEGS; s++) {
    if(cs->have_seg[s - 1]) {
      size_t cur = strlen(out);
      if(cur + 1 < cap)
        snprintf(out + cur, cap - cur, "%s", cs->segs[s - 1]);
    }
  }
}

static void handle_decoded_sms(const struct decoded_sms *info, int sim_slot,
                               long long now)
{
  int i, free_idx = -1, oldest_idx = 0;
  long long oldest = LLONG_MAX;

  if(!info)
    return;
  if(check_and_add_seg_dedup(now, info))
    return;

  if(info->has_ref && info->csms_total > 1 &&
     info->csms_total <= MAX_MULTIPART_SEGS) {
    struct csms_slot *cs = NULL;
    int got_cnt = 0;
    if(is_csms_done(info->sender, info->csms_ref, info->csms_total))
      return;
    for(i = 0; i < MAX_MULTIPART_MSGS; i++) {
      if(multipart_table[i].used) {
        if(multipart_table[i].ref == info->csms_ref &&
           multipart_table[i].total == info->csms_total &&
           strcmp(multipart_table[i].sender, info->sender) == 0) {
          cs = &multipart_table[i];
          break;
        }
        if(multipart_table[i].ts_ms < oldest) {
          oldest = multipart_table[i].ts_ms;
          oldest_idx = i;
        }
      } else if(free_idx < 0) {
        free_idx = i;
      }
    }
    if(!cs) {
      int idx = (free_idx >= 0) ? free_idx : oldest_idx;
      cs = &multipart_table[idx];
      memset(cs, 0, sizeof(*cs));
      cs->used = 1;
      cs->ref = info->csms_ref;
      cs->total = info->csms_total;
      safe_copy(cs->sender, sizeof(cs->sender), info->sender);
      safe_copy(cs->time_iso, sizeof(cs->time_iso), info->time_iso);
    }
    cs->ts_ms = now;
    cs->sim_slot = sim_slot;
    cs->have_seg[info->csms_seq - 1] = 1;
    safe_copy(cs->segs[info->csms_seq - 1], sizeof(cs->segs[0]), info->text);

    for(i = 0; i < cs->total; i++) {
      if(cs->have_seg[i])
        got_cnt++;
    }
    if(got_cnt >= cs->total) {
      char full_text[4096];
      char sender_copy[64];
      assemble_slot_text(cs, full_text, sizeof(full_text));
      safe_copy(sender_copy, sizeof(sender_copy), cs->sender);
      record_dedup_done(now, cs->sender, cs->ref, cs->total);
      cs->used = 0;
      active_sms_emitter(sender_copy, full_text, sim_slot);
    }
  } else {
    active_sms_emitter(info->sender, info->text, sim_slot);
  }
}

/* ==================== QMI / QRTR Transport ==================== */
#ifndef BANANARCHY_DSDS_SELFTEST

struct pending_ind {
  int sock;
  size_t len;
  uint8_t data[4096];
};

static struct pending_ind pending_inds[MAX_PENDING_INDS];
static int pending_ind_count = 0;

struct qmi_tlv {
  uint8_t type;
  uint16_t len;
  const uint8_t *val;
};

static int parse_tlvs(const uint8_t *pkt, size_t pkt_len,
                      struct qmi_tlv *out, int max_tlvs)
{
  size_t pos = 7;
  int count = 0;
  while(pos + 3 <= pkt_len && count < max_tlvs) {
    uint8_t tt = pkt[pos];
    uint16_t tl = get_le16(pkt + pos + 1);
    pos += 3;
    if(pos + tl > pkt_len)
      break;
    out[count].type = tt;
    out[count].len = tl;
    out[count].val = pkt + pos;
    count++;
    pos += tl;
  }
  return count;
}

static const struct qmi_tlv *find_tlv(const struct qmi_tlv *tlvs, int n,
                                      uint8_t type)
{
  int i;
  for(i = 0; i < n; i++) {
    if(tlvs[i].type == type)
      return &tlvs[i];
  }
  return NULL;
}

static int lookup_srv(uint32_t sid, struct sockaddr_qrtr *out_addr)
{
  int ls = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  struct sockaddr_qrtr self_addr;
  socklen_t slen = sizeof(self_addr);
  struct sockaddr_qrtr ctrl;
  uint8_t pkt[20];
  int found = 0;

  if(ls < 0)
    return -1;
  memset(&self_addr, 0, sizeof(self_addr));
  if(getsockname(ls, (struct sockaddr *)&self_addr, &slen) < 0) {
    close(ls);
    return -1;
  }
  memset(&ctrl, 0, sizeof(ctrl));
  ctrl.sq_family = AF_QIPCRTR;
  ctrl.sq_node = self_addr.sq_node;
  ctrl.sq_port = QRTR_PORT_CTRL;

  put_le32(pkt + 0, QRTR_TYPE_NEW_LOOKUP);
  put_le32(pkt + 4, sid);
  put_le32(pkt + 8, 0);
  put_le32(pkt + 12, 0);
  put_le32(pkt + 16, 0);
  if(sendto(ls, pkt, sizeof(pkt), 0, (struct sockaddr *)&ctrl,
            sizeof(ctrl)) < 0) {
    close(ls);
    return -1;
  }

  for(;;) {
    struct pollfd pfd;
    uint8_t rbuf[256];
    ssize_t n;
    pfd.fd = ls;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if(poll(&pfd, 1, 200) <= 0)
      break;
    n = recvfrom(ls, rbuf, sizeof(rbuf), 0, NULL, NULL);
    if(n >= 20) {
      uint32_t cmd = get_le32(rbuf + 0);
      uint32_t srv = get_le32(rbuf + 4);
      uint32_t srv_node = get_le32(rbuf + 12);
      uint32_t srv_port = get_le32(rbuf + 16);
      if(cmd == QRTR_TYPE_NEW_SERVER) {
        if(srv == sid && srv_port != 0) {
          memset(out_addr, 0, sizeof(*out_addr));
          out_addr->sq_family = AF_QIPCRTR;
          out_addr->sq_node = srv_node;
          out_addr->sq_port = srv_port;
          found = 1;
        }
        if(srv == 0 && srv_node == 0 && srv_port == 0)
          break;
      }
    }
  }
  close(ls);
  return found ? 0 : -1;
}

static int qmi_req(int sock, const struct sockaddr_qrtr *addr, uint16_t txn,
                   uint16_t msg_id, const uint8_t *tlvs, size_t tlvs_len,
                   int timeout_ms, uint8_t *resp_buf, size_t resp_cap,
                   size_t *resp_len)
{
  uint8_t req[2048];
  long long deadline;
  *resp_len = 0;
  if(7 + tlvs_len > sizeof(req))
    return -1;
  req[0] = 0x00;
  put_le16(req + 1, txn);
  put_le16(req + 3, msg_id);
  put_le16(req + 5, (uint16_t)tlvs_len);
  if(tlvs_len > 0)
    memcpy(req + 7, tlvs, tlvs_len);
  if(sendto(sock, req, 7 + tlvs_len, 0,
            addr ? (const struct sockaddr *)addr : NULL,
            addr ? (socklen_t)sizeof(*addr) : 0) < 0) {
    return -1;
  }

  deadline = now_ms() + timeout_ms;
  for(;;) {
    long long now = now_ms();
    int rem = (deadline > now) ? (int)(deadline - now) : 0;
    struct pollfd pfd;
    ssize_t n;
    if(rem <= 0)
      break;
    if(rem < 50 && timeout_ms >= 50)
      rem = 50;
    pfd.fd = sock;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if(poll(&pfd, 1, rem) <= 0)
      break;
    n = recvfrom(sock, resp_buf, resp_cap, 0, NULL, NULL);
    if(n < 7)
      continue;
    if(resp_buf[0] == 0x04) {
      if(pending_ind_count < MAX_PENDING_INDS) {
        struct pending_ind *pi = &pending_inds[pending_ind_count++];
        pi->sock = sock;
        pi->len = (size_t)n;
        memcpy(pi->data, resp_buf, (size_t)n);
      }
      continue;
    }
    if(resp_buf[0] == 0x02) {
      uint16_t r_txn = get_le16(resp_buf + 1);
      uint16_t r_msg = get_le16(resp_buf + 3);
      if(r_txn == txn && r_msg == msg_id) {
        *resp_len = (size_t)n;
        return 0;
      }
    }
  }
  return -1;
}

static int query_sec_slot(int has_uim, const struct sockaddr_qrtr *uim_addr,
                          int fallback)
{
  int us;
  uint8_t resp[512];
  size_t rlen = 0;
  struct qmi_tlv tlvs[16];
  const struct qmi_tlv *t;
  int n;
  if(!has_uim)
    return fallback;
  us = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if(us < 0)
    return fallback;
  if(qmi_req(us, uim_addr, 1, 0x002F, NULL, 0, 80, resp, sizeof(resp),
             &rlen) == 0) {
    n = parse_tlvs(resp, rlen, tlvs, 16);
    t = find_tlv(tlvs, n, 0x10);
    if(t && t->len >= 8) {
      uint16_t sec_gw_idx = get_le16(t->val + 4);
      if(sec_gw_idx != 0xFFFF) {
        close(us);
        return ((sec_gw_idx >> 8) & 0xFF) + 1;
      }
    }
  }
  close(us);
  return fallback;
}

static uint16_t poll_stored_sms(int ws, const struct sockaddr_qrtr *wms_addr,
                                uint16_t txn, int sim_slot)
{
  int pass;
  for(pass = 0; pass < 3; pass++) {
    int found_any = 0;
    struct decoded_sms batch[64];
    int batch_cnt = 0;
    uint8_t stype;
    for(stype = 0; stype <= 1; stype++) {
      uint8_t list_req[8] = {
        0x01, 0x01, 0x00, stype, 0x11, 0x01, 0x00, 0x01
      };
      uint8_t resp[4096];
      size_t rlen = 0;
      struct qmi_tlv tlvs[16];
      const struct qmi_tlv *t;
      int n;
      uint32_t cnt, off, k;

      if(qmi_req(ws, wms_addr, txn, 0x0031, list_req, sizeof(list_req), 1000,
                 resp, sizeof(resp), &rlen) < 0) {
        txn = (uint16_t)((txn % 60000) + 1);
        continue;
      }
      txn = (uint16_t)((txn % 60000) + 1);
      n = parse_tlvs(resp, rlen, tlvs, 16);
      t = find_tlv(tlvs, n, 0x01);
      if(!t || t->len < 4)
        continue;
      cnt = get_le32(t->val);
      off = 4;
      for(k = 0; k < cnt; k++) {
        uint32_t idx;
        uint8_t tag;
        if(off + 5 > t->len)
          break;
        idx = get_le32(t->val + off);
        tag = t->val[off + 4];
        off += 5;
        if(tag == 0 || tag == 1) {
          uint8_t read_req[12];
          uint8_t del_req[15];
          uint8_t rresp[4096];
          size_t rrlen = 0;
          uint8_t dresp[256];
          size_t drlen = 0;
          struct qmi_tlv rtlvs[16];
          const struct qmi_tlv *rt;
          int rn;

          found_any = 1;
          read_req[0] = 0x01;
          put_le16(read_req + 1, 5);
          read_req[3] = stype;
          put_le32(read_req + 4, idx);
          read_req[8] = 0x10;
          put_le16(read_req + 9, 1);
          read_req[11] = 0x01;
          qmi_req(ws, wms_addr, txn, 0x0022, read_req, sizeof(read_req), 1000,
                  rresp, sizeof(rresp), &rrlen);
          txn = (uint16_t)((txn % 60000) + 1);

          del_req[0] = 0x01;
          put_le16(del_req + 1, 1);
          del_req[3] = stype;
          del_req[4] = 0x10;
          put_le16(del_req + 5, 4);
          put_le32(del_req + 7, idx);
          del_req[11] = 0x12;
          put_le16(del_req + 12, 1);
          del_req[14] = 0x01;
          qmi_req(ws, wms_addr, txn, 0x0024, del_req, sizeof(del_req), 1000,
                  dresp, sizeof(dresp), &drlen);
          txn = (uint16_t)((txn % 60000) + 1);

          if(rrlen >= 7) {
            rn = parse_tlvs(rresp, rrlen, rtlvs, 16);
            rt = find_tlv(rtlvs, rn, 0x01);
            if(rt && rt->len >= 4) {
              uint16_t dlen = get_le16(rt->val + 2);
              if(4U + dlen <= rt->len && batch_cnt < 64) {
                if(decode_sms_deliver(rt->val + 4, dlen, 0,
                                      &batch[batch_cnt]) == 0) {
                  batch_cnt++;
                }
              }
            }
          }
        }
      }
    }
    {
      int b;
      long long now = now_ms();
      for(b = 0; b < batch_cnt; b++)
        handle_decoded_sms(&batch[b], sim_slot, now);
    }
    if(!found_any)
      break;
  }
  return txn;
}

static uint16_t flush_stale_multipart(int ws,
                                      const struct sockaddr_qrtr *wms_addr,
                                      uint16_t txn, int sim_slot)
{
  long long now = now_ms();
  int i, expired = 0;
  for(i = 0; i < MAX_MULTIPART_MSGS; i++) {
    if(multipart_table[i].used && (now - multipart_table[i].ts_ms) >= 45000LL) {
      expired = 1;
      break;
    }
  }
  if(expired && ws >= 0 && wms_addr) {
    txn = poll_stored_sms(ws, wms_addr, txn, sim_slot);
    now = now_ms();
  }
  for(i = 0; i < MAX_MULTIPART_MSGS; i++) {
    struct csms_slot *cs = &multipart_table[i];
    if(cs->used && (now - cs->ts_ms) >= 45000LL) {
      char full_text[4096];
      char sender_copy[64];
      int slot = cs->sim_slot ? cs->sim_slot : sim_slot;
      assemble_slot_text(cs, full_text, sizeof(full_text));
      safe_copy(sender_copy, sizeof(sender_copy), cs->sender);
      record_dedup_done(now, cs->sender, cs->ref, cs->total);
      cs->used = 0;
      if(full_text[0] != '\0')
        active_sms_emitter(sender_copy, full_text, slot);
    }
  }
  return txn;
}

/* ==================== Voice Call State Machine ==================== */

struct voice_call {
  int present;
  uint8_t id;
  uint8_t state;
  uint8_t dir;
  char num[64];
};

struct tracked_call {
  int used;
  uint8_t id;
  uint8_t dir;
  char state_str[24];
  char num[64];
};

static struct tracked_call active_calls[MAX_CALLS];
static int audio_opened = 0;

static const char *call_state_name(uint8_t st)
{
  switch(st) {
    case 1: return "dialing";
    case 2: return "ringing-in";
    case 3: return "active";
    case 4: return "dialing";
    case 5: return "ringing-out";
    case 6: return "held";
    case 7: return "waiting";
    case 8: return "terminated";
    case 9: return "terminated";
    case 10: return "setup";
    default: return "unknown";
  }
}

static int parse_call_info(const uint8_t *pkt, size_t pkt_len,
                           struct voice_call *out, int max_calls)
{
  struct qmi_tlv tlvs[16];
  int n = parse_tlvs(pkt, pkt_len, tlvs, 16);
  const struct qmi_tlv *t_ci = find_tlv(tlvs, n, 0x01);
  const struct qmi_tlv *t_num;
  int has_01 = (t_ci != NULL);
  int count = 0;
  int i;

  if(!t_ci)
    t_ci = find_tlv(tlvs, n, 0x10);
  if(t_ci && t_ci->len >= 1) {
    uint8_t cnt = t_ci->val[0];
    size_t off = 1;
    for(i = 0; i < cnt && count < max_calls; i++) {
      if(off + 7 > t_ci->len)
        break;
      out[count].present = 1;
      out[count].id = t_ci->val[off + 0];
      out[count].state = t_ci->val[off + 1];
      out[count].dir = t_ci->val[off + 3];
      out[count].num[0] = '\0';
      count++;
      off += 7;
    }
  }

  t_num = find_tlv(tlvs, n, has_01 ? 0x10 : 0x11);
  if(t_num && t_num->len >= 1) {
    uint8_t cnt = t_num->val[0];
    size_t off = 1;
    for(i = 0; i < cnt; i++) {
      uint8_t cid, nlen;
      size_t j;
      if(off + 3 > t_num->len)
        break;
      cid = t_num->val[off + 0];
      nlen = t_num->val[off + 2];
      off += 3;
      if(off + nlen > t_num->len)
        break;
      for(j = 0; j < (size_t)count; j++) {
        if(out[j].id == cid) {
          size_t copy_len = (nlen < sizeof(out[j].num) - 1) ?
                            nlen : sizeof(out[j].num) - 1;
          size_t dst = 0, src = 0;
          while(src < copy_len) {
            uint8_t ch = t_num->val[off + src++];
            if(ch >= 32 && ch < 127 && ch != ' ')
              out[j].num[dst++] = (char)ch;
          }
          out[j].num[dst] = '\0';
        }
      }
      off += nlen;
    }
  }
  return count;
}

static int is_live_call_entry(const char *cdir, const char *name)
{
  const char *dot;
  const char *ext;
  size_t i;
  static const char *const live_exts[] = {
    "pickedupcall", "initiatedcall", "ringing-in", "dialing",
    "ringing-out", "active", "held", "waiting",
  };
  static const char *const term_exts[] = {
    "discardedcall", "hangedupcall", "terminated", "blockedcall",
  };

  if(!name || name[0] == '\0' || name[0] == '.')
    return 0;
  dot = strrchr(name, '.');
  if(!dot || dot == name || dot[1] == '\0')
    return 0;
  ext = dot + 1;
  for(i = 0; i < sizeof(live_exts) / sizeof(live_exts[0]); i++) {
    if(strcmp(ext, live_exts[i]) == 0)
      return 1;
  }
  if(strcmp(ext, "monitoredcall") == 0) {
    char p[PATH_MAX];
    int blen = (int)(dot - name);
    for(i = 0; i < sizeof(term_exts) / sizeof(term_exts[0]); i++) {
      int n = snprintf(p, sizeof(p), "%s/%.*s.%s", cdir, blen, name, term_exts[i]);
      if(n > 0 && (size_t)n < sizeof(p) && access(p, F_OK) == 0)
        return 0;
    }
    return 1;
  }
  return 0;
}

static int has_sub1_call_files(void)
{
  DIR *dir = opendir(CALLS_DIR);
  struct dirent *de;
  if(!dir)
    return 0;
  while((de = readdir(dir)) != NULL) {
    if(strncmp(de->d_name, "sub1_", 5) == 0 &&
       is_live_call_entry(CALLS_DIR, de->d_name)) {
      closedir(dir);
      return 1;
    }
  }
  closedir(dir);
  return 0;
}

static int has_mm_call_files(void)
{
  DIR *dir = opendir(CALLS_DIR);
  struct dirent *de;
  if(!dir)
    return 0;
  while((de = readdir(dir)) != NULL) {
    if(isdigit((unsigned char)de->d_name[0]) &&
       is_live_call_entry(CALLS_DIR, de->d_name)) {
      closedir(dir);
      return 1;
    }
  }
  closedir(dir);
  return 0;
}

static int has_active_calls(void)
{
  int i;
  for(i = 0; i < MAX_CALLS; i++) {
    if(active_calls[i].used)
      return 1;
  }
  return 0;
}

static int is_hangup_requested(void)
{
  struct stat st;
  if(stat(HANGUP_PATH, &st) < 0)
    return 0;
  return (time(NULL) - st.st_mtime) < 4;
}

static void stop_ringing_user(void)
{
  run_user_sh_async(
    "rm -f /tmp/sxmo_call_ringing; "
    "sxmo_jobs.sh stop ringing >/dev/null 2>&1; "
    "killall -q -TERM sxmo_hook_ring.sh sxmo_vibrate 2>/dev/null || true",
    NULL, NULL);
}

static void set_q6voiced_audio(int enable)
{
  if(enable && !audio_opened) {
    audio_opened = 1;
    run_dbus_voice_signal("CallAdded");
    run_user_sh_async("sxmo_modemaudio.sh setup_audio", NULL, NULL);
  } else if(!enable && audio_opened) {
    audio_opened = 0;
    run_dbus_voice_signal("CallRemoved");
    run_user_sh_async("sxmo_modemaudio.sh reset_audio", NULL, NULL);
  }
}

static struct tracked_call *find_tracked(uint8_t cid)
{
  int i;
  for(i = 0; i < MAX_CALLS; i++) {
    if(active_calls[i].used && active_calls[i].id == cid)
      return &active_calls[i];
  }
  return NULL;
}

static struct tracked_call *alloc_tracked(uint8_t cid)
{
  int i;
  struct tracked_call *tc = find_tracked(cid);
  if(tc)
    return tc;
  for(i = 0; i < MAX_CALLS; i++) {
    if(!active_calls[i].used) {
      memset(&active_calls[i], 0, sizeof(active_calls[i]));
      active_calls[i].used = 1;
      active_calls[i].id = cid;
      return &active_calls[i];
    }
  }
  return NULL;
}

static void cleanup_call_files_for_key(const char *call_key, int all_for_key)
{
  DIR *dir = opendir(CALLS_DIR);
  struct dirent *de;
  size_t klen = strlen(call_key);
  if(!dir)
    return;
  while((de = readdir(dir)) != NULL) {
    char fp[PATH_MAX];
    const char *fn = de->d_name;
    int match = 0;
    if(all_for_key) {
      if(strncmp(fn, call_key, klen) == 0 && fn[klen] == '.')
        match = 1;
    } else {
      if(strcmp(fn, "sub1_dialing.initiatedcall") == 0) {
        match = 1;
      } else if(strncmp(fn, call_key, klen) == 0 && fn[klen] == '.') {
        size_t flen = strlen(fn);
        if(!(flen >= 14 && strcmp(fn + flen - 14, ".initiatedcall") == 0) &&
           !(flen >= 13 && strcmp(fn + flen - 13, ".pickedupcall") == 0) &&
           !(flen >= 10 && strcmp(fn + flen - 10, ".mutedring") == 0)) {
          match = 1;
        }
      }
    }
    if(match) {
      snprintf(fp, sizeof(fp), "%s/%s", CALLS_DIR, fn);
      unlink(fp);
    }
  }
  closedir(dir);
}

static void send_cover_call_event(const char *status, const char *num, int sim_slot)
{
  struct sockaddr_un addr;
  char clean[96];
  char msg[192];
  size_t i = 0;
  int fd;
  int n;
  if(is_non_flip_profile() || !status || !*status)
    return;
  if(num) {
    for(; num[i] && i + 1 < sizeof(clean); i++) {
      char c = num[i];
      clean[i] = (c == '|' || c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
    }
  }
  clean[i] = '\0';
  fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if(fd < 0)
    return;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", "/run/bananarchy/cover.sock");
  if(sim_slot == 1 || sim_slot == 2) {
    n = snprintf(msg, sizeof(msg), "CALL %s|%s||SIM%d\n", status, clean, sim_slot);
  } else {
    n = snprintf(msg, sizeof(msg), "CALL %s|%s||\n", status, clean);
  }
  if(n > 0) {
    size_t len = (size_t)n < sizeof(msg) ? (size_t)n : sizeof(msg) - 1;
    (void)sendto(fd, msg, len, MSG_DONTWAIT | MSG_NOSIGNAL,
                 (const struct sockaddr *)&addr, sizeof(addr));
  }
  close(fd);
}

static void sync_sub1_calls(struct voice_call *calls, int n_calls, int sim_slot,
                            int vs, const struct sockaddr_qrtr *voice_addr)
{
  char now_str[40];
  int hangup_req = is_hangup_requested();
  int sent_ended = 0;
  int i, has_live = 0;

  format_now_iso(now_str, sizeof(now_str));

  if(hangup_req) {
    for(i = 0; i < n_calls; i++) {
      if(calls[i].state != 8 && calls[i].state != 9) {
        if(vs >= 0 && voice_addr) {
          uint8_t end_req[4] = { 0x01, 0x01, 0x00, calls[i].id };
          uint8_t eresp[256];
          size_t erlen = 0;
          qmi_req(vs, voice_addr, (uint16_t)(55000 + (calls[i].id % 100)),
                  0x0021, end_req, sizeof(end_req), 200,
                  eresp, sizeof(eresp), &erlen);
        }
        calls[i].state = 9;
      }
    }
  }

  for(i = 0; i < MAX_CALLS; i++) {
    int found = 0, j;
    if(!active_calls[i].used)
      continue;
    for(j = 0; j < n_calls; j++) {
      if(calls[j].id == active_calls[i].id) {
        found = 1;
        break;
      }
    }
    if(!found) {
      if(strcmp(active_calls[i].state_str, "terminated") == 0) {
        active_calls[i].used = 0;
      } else if(n_calls < MAX_CALLS) {
        calls[n_calls].present = 1;
        calls[n_calls].id = active_calls[i].id;
        calls[n_calls].state = 9;
        calls[n_calls].dir = active_calls[i].dir ? active_calls[i].dir : 1;
        calls[n_calls].num[0] = '\0';
        n_calls++;
      }
    }
  }

  for(i = 0; i < n_calls; i++) {
    const char *st = call_state_name(calls[i].state);
    struct tracked_call *tc = find_tracked(calls[i].id);
    char num[64];
    char prev[24] = "";
    char call_key[32];

    if(strcmp(st, "setup") == 0) {
      if(calls[i].dir == 1 && has_sub1_call_files() && !hangup_req)
        st = "dialing";
      else
        continue;
    }

    if(!tc) {
      if(strcmp(st, "terminated") == 0 || hangup_req)
        continue;
      if(calls[i].dir == 1 && !has_sub1_call_files())
        continue;
      if(calls[i].dir == 2) {
        sleep_ms(350);
        if(has_mm_call_files())
          continue;
      }
    }

    if(calls[i].num[0] != '\0')
      safe_copy(num, sizeof(num), calls[i].num);
    else if(tc && tc->num[0] != '\0')
      safe_copy(num, sizeof(num), tc->num);
    else
      safe_copy(num, sizeof(num), "Unknown");

    if(strcmp(num, "Unknown") != 0 && num[0] != '+' && strlen(num) >= 10) {
      char prefixed[66];
      snprintf(prefixed, sizeof(prefixed), "+%s", num);
      safe_copy(num, sizeof(num), prefixed);
    }

    if(tc)
      safe_copy(prev, sizeof(prev), tc->state_str);

    snprintf(call_key, sizeof(call_key), "sub1_%u", calls[i].id);
    cleanup_call_files_for_key(call_key, 0);

    if(strcmp(st, "terminated") != 0 && !hangup_req) {
      char fp[PATH_MAX];
      int cfd;
      snprintf(fp, sizeof(fp), "%s/%s.%s", CALLS_DIR, call_key, st);
      cfd = open(fp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
      if(cfd >= 0) {
        close(cfd);
        chown_user_if_root(fp);
      }
    } else {
      cleanup_call_files_for_key(call_key, 1);
    }

    if(strcmp(st, prev) == 0)
      continue;

    tc = alloc_tracked(calls[i].id);
    if(tc) {
      tc->dir = calls[i].dir;
      safe_copy(tc->state_str, sizeof(tc->state_str), st);
      safe_copy(tc->num, sizeof(tc->num), num);
    }

    if(strcmp(st, "ringing-in") == 0) {
      char fifo_msg[128];
      char log_line[256];
      char ring_cmd[256];
      if(has_mm_call_files()) {
        if(tc)
          tc->used = 0;
        continue;
      }
      snprintf(log_line, sizeof(log_line), "%s\tcall_ring\t%s\t[SIM %d]\n",
               now_str, num, sim_slot);
      append_modemlog(log_line);
      snprintf(fifo_msg, sizeof(fifo_msg), "INCOMING %s %s SIM%d",
               call_key, num, sim_slot);
      send_fifo_line("/tmp/dwm_plugin_callscreen.fifo", fifo_msg);
      send_cover_call_event("incoming", num, sim_slot);
      snprintf(ring_cmd, sizeof(ring_cmd),
               "sxmo_jobs.sh start --group ringing sxmo_hook_ring.sh '%s'",
               num);
      run_user_sh_async(ring_cmd, NULL, NULL);
    } else if(strcmp(st, "dialing") == 0 || strcmp(st, "ringing-out") == 0) {
      char fifo_msg[128];
      set_q6voiced_audio(1);
      if(strcmp(prev, "dialing") != 0 && strcmp(prev, "ringing-out") != 0) {
        char log_line[256];
        snprintf(log_line, sizeof(log_line), "%s\tcall_dial\t%s\t[SIM %d]\n",
                 now_str, num, sim_slot);
        append_modemlog(log_line);
      }
      snprintf(fifo_msg, sizeof(fifo_msg), "OUTGOING %s %s SIM%d",
               call_key, num, sim_slot);
      send_fifo_line("/tmp/dwm_plugin_callscreen.fifo", fifo_msg);
    } else if(strcmp(st, "active") == 0) {
      char fifo_msg[128];
      char log_line[256];
      stop_ringing_user();
      set_q6voiced_audio(1);
      snprintf(log_line, sizeof(log_line), "%s\tcall_start\t%s\t[SIM %d]\n",
               now_str, num, sim_slot);
      append_modemlog(log_line);
      snprintf(fifo_msg, sizeof(fifo_msg), "ACTIVE %s %s SIM%d",
               call_key, num, sim_slot);
      send_fifo_line("/tmp/dwm_plugin_callscreen.fifo", fifo_msg);
      send_cover_call_event("active", num, sim_slot);
    } else if(strcmp(st, "terminated") == 0) {
      char log_line[256];
      const char *evt = (strcmp(prev, "ringing-in") == 0) ?
                        "call_missed" : "call_hangup";
      stop_ringing_user();
      snprintf(log_line, sizeof(log_line), "%s\t%s\t%s\t[SIM %d]\n",
               now_str, evt, num, sim_slot);
      append_modemlog(log_line);
      send_cover_call_event(strcmp(prev, "ringing-in") == 0 ? "missed" : "none",
                            num, sim_slot);
      if(!hangup_req)
        send_fifo_line("/tmp/dwm_plugin_callscreen.fifo", "ENDED CALL ENDED");
      sent_ended = 1;
    }
  }

  for(i = 0; i < MAX_CALLS; i++) {
    const char *s = active_calls[i].state_str;
    if(!active_calls[i].used)
      continue;
    if(strcmp(s, "dialing") == 0 || strcmp(s, "ringing-out") == 0 ||
       strcmp(s, "active") == 0 || strcmp(s, "held") == 0 ||
       strcmp(s, "ringing-in") == 0 || strcmp(s, "waiting") == 0) {
      has_live = 1;
      break;
    }
  }

  if(!has_live) {
    DIR *dir = opendir(CALLS_DIR);
    struct dirent *de;
    int removed_stale = 0;
    if(dir) {
      while((de = readdir(dir)) != NULL) {
        if(strncmp(de->d_name, "sub1_", 5) == 0) {
          char fp[PATH_MAX];
          snprintf(fp, sizeof(fp), "%s/%s", CALLS_DIR, de->d_name);
          if(unlink(fp) == 0)
            removed_stale = 1;
        }
      }
      closedir(dir);
    }
    if(removed_stale) {
      stop_ringing_user();
      send_cover_call_event("none", "", 0);
      if(!sent_ended && !hangup_req)
        send_fifo_line("/tmp/dwm_plugin_callscreen.fifo", "ENDED CALL ENDED");
    }
    if(audio_opened)
      set_q6voiced_audio(0);
  }
}

static int screen_is_idle(void)
{
  char buf[32];
  if(access("/tmp/bananarchy_screen_locked", F_OK) == 0 ||
     access("/tmp/bananarchy_screen_blanked", F_OK) == 0) {
    return 1;
  }
  if(read_first_line("/sys/class/backlight/backlight/bl_power",
                     buf, sizeof(buf)) == 0 && strcmp(buf, "0") != 0) {
    return 1;
  }
  if(read_first_line("/sys/class/backlight/backlight/brightness",
                     buf, sizeof(buf)) == 0 && atoi(buf) <= 0) {
    return 1;
  }
  return 0;
}
#endif

#ifdef BANANARCHY_DSDS_SELFTEST
static int hex_val(char c)
{
  if(c >= '0' && c <= '9') return c - '0';
  if(c >= 'a' && c <= 'f') return c - 'a' + 10;
  if(c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static void selftest_emit(const char *sender, const char *text, int sim_slot)
{
  printf("DELIVER\t%d\t%s\t%s\n", sim_slot, sender, text);
}

int main(int argc, char **argv)
{
  int i;
  long long fake_now = 1000000LL;
  active_sms_emitter = selftest_emit;
  if(argc < 2)
    return 1;
  for(i = 1; i < argc; i++) {
    uint8_t buf[512];
    size_t blen = 0;
    const char *hex = argv[i];
    int only_tpdu = 0;
    struct decoded_sms info;
    if(strncmp(hex, "tpdu:", 5) == 0) {
      only_tpdu = 1;
      hex += 5;
    }
    while(hex[0] && hex[1] && blen < sizeof(buf)) {
      int hi = hex_val(hex[0]);
      int lo = hex_val(hex[1]);
      if(hi < 0 || lo < 0)
        return 2;
      buf[blen++] = (uint8_t)((hi << 4) | lo);
      hex += 2;
    }
    if(decode_sms_deliver(buf, blen, only_tpdu, &info) != 0) {
      printf("DECODE_ERR\n");
      continue;
    }
    printf("SEG\t%s\t%s\thas_ref=%d\tref=%u\ttotal=%u\tseq=%u\t%s\n",
           info.sender, info.time_iso, info.has_ref, info.csms_ref,
           info.csms_total, info.csms_seq, info.text);
    handle_decoded_sms(&info, 2, fake_now);
    fake_now += 1000LL;
  }
  return 0;
}
#else
static int apply_sig_hysteresis(const char *mode)
{
  const char *mock_path = getenv("BANANARCHY_DSDS_SIG_MOCK_SOCK");
  struct sockaddr_qrtr nas_addr;
  const struct sockaddr_qrtr *target = NULL;
  int dark, ns, sub;
  uint16_t txn = 1;

  if(strcmp(mode, "dark") == 0)
    dark = 1;
  else if(strcmp(mode, "wake") == 0)
    dark = 0;
  else
    return 1;

  if(mock_path && *mock_path) {
    struct sockaddr_un sun;
    size_t mlen = strlen(mock_path);
    if(mlen >= sizeof(sun.sun_path))
      return 1;
    ns = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if(ns < 0)
      return 0;
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    memcpy(sun.sun_path, mock_path, mlen + 1);
    if(connect(ns, (const struct sockaddr *)&sun, sizeof(sun)) < 0) {
      close(ns);
      return 0;
    }
  } else {
    if(lookup_srv(3, &nas_addr) < 0)
      return 0;
    ns = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if(ns < 0)
      return 0;
    target = &nas_addr;
  }

  for(sub = 0; sub <= 1; sub++) {
    uint8_t bind_tlv[4] = { 0x01, 0x01, 0x00, (uint8_t)sub };
    uint8_t resp[256];
    size_t rlen = 0;

    qmi_req(ns, target, txn++, 0x0045, bind_tlv, sizeof(bind_tlv), 150,
            resp, sizeof(resp), &rlen);

    if(dark) {
      /* Coarse thresholds + rate=0 (threshold-only, avg=5 s) over RSSI, WCDMA
       * RSCP, and LTE RSRP so minor standby fluctuations do not wake APSS. */
      uint8_t sig_tlvs[] = {
        0x10, 0x03, 0x00, 0x02, (uint8_t)(int8_t)-105, (uint8_t)(int8_t)-75,
        0x18, 0x03, 0x00, 0x02, (uint8_t)(int8_t)-110, (uint8_t)(int8_t)-80,
        0x16, 0x05, 0x00, 0x02, 0x88, 0xff, 0xa6, 0xff,
        0x17, 0x02, 0x00, 0x00, 0x05
      };
      qmi_req(ns, target, txn++, 0x0050, sig_tlvs, sizeof(sig_tlvs), 150,
              resp, sizeof(resp), &rlen);
    } else {
      uint8_t sig_tlvs[] = {
        0x10, 0x06, 0x00, 0x05,
        (uint8_t)(int8_t)-108, (uint8_t)(int8_t)-98, (uint8_t)(int8_t)-88,
        (uint8_t)(int8_t)-78, (uint8_t)(int8_t)-68,
        0x18, 0x06, 0x00, 0x05,
        (uint8_t)(int8_t)-112, (uint8_t)(int8_t)-102, (uint8_t)(int8_t)-92,
        (uint8_t)(int8_t)-82, (uint8_t)(int8_t)-72,
        0x16, 0x0b, 0x00, 0x05,
        0x88, 0xff, 0x92, 0xff, 0x9c, 0xff, 0xa6, 0xff, 0xb0, 0xff,
        0x17, 0x02, 0x00, 0x00, 0x01
      };
      qmi_req(ns, target, txn++, 0x0050, sig_tlvs, sizeof(sig_tlvs), 150,
              resp, sizeof(resp), &rlen);
    }
  }

  close(ns);
  return 0;
}

int main(int argc, char **argv)
{
  int lock_fd;
  struct sigaction sa;
  struct passwd *pw;
  struct stat st;

  if(argc >= 3 && strcmp(argv[1], "--sig-hysteresis") == 0)
    return apply_sig_hysteresis(argv[2]);

  lock_fd = lock_singleton(LOCK_PATH);
  if(lock_fd < 0)
    return 0;
  chmod(LOCK_PATH, 0666);

  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = handle_signal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
  signal(SIGPIPE, SIG_IGN);

  pw = getpwnam("user");
  if(pw) {
    user_uid = pw->pw_uid;
    user_gid = pw->pw_gid;
  }

  if(stat("/run/user/10000", &st) == 0 && S_ISDIR(st.st_mode))
    ensure_user_dir(CALLS_DIR, "/run/user/10000");
  ensure_user_dir(LOG_DIR, "/home/user");
  repair_tree_ownership(LOG_DIR);

  while(!stop_requested) {
    struct sockaddr_qrtr wms_addr, voice_addr, uim_addr;
    int has_wms, has_voice, has_uim;
    int ws = -1, vs = -1;
    uint16_t w_txn = 1, v_txn = 1;
    int sec_slot = 2;
    long long last_poll;

    has_wms = (lookup_srv(QMI_SERVICE_WMS, &wms_addr) == 0);
    has_voice = (lookup_srv(QMI_SERVICE_VOICE, &voice_addr) == 0);
    has_uim = (lookup_srv(QMI_SERVICE_UIM, &uim_addr) == 0);
    if(!has_wms || !has_voice) {
      sleep_ms(3000);
      continue;
    }

    sec_slot = query_sec_slot(has_uim, &uim_addr, 2);

    ws = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    vs = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if(ws < 0 || vs < 0) {
      if(ws >= 0) close(ws);
      if(vs >= 0) close(vs);
      sleep_ms(5000);
      continue;
    }

    {
      uint8_t sub1[4] = { 0x01, 0x01, 0x00, 0x01 };
      uint8_t ev_on[4] = { 0x10, 0x01, 0x00, 0x01 };
      uint8_t voice_ev[4] = { 0x13, 0x01, 0x00, 0x01 };
      static const uint8_t route_tlvs[] = {
        0x01, 0x19, 0x00, 0x06, 0x00,
        0x00, 0x00, 0x00, 0x03,
        0x00, 0x01, 0x00, 0x01,
        0x00, 0x02, 0x00, 0x01,
        0x00, 0x03, 0x00, 0x01,
        0x00, 0x04, 0x00, 0x01,
        0x00, 0x05, 0xFF, 0x02,
        0x10, 0x01, 0x00, 0x00
      };
      uint8_t rbuf[512];
      size_t rlen = 0;

      qmi_req(ws, &wms_addr, w_txn++, 0x004C, sub1, sizeof(sub1), 1000,
              rbuf, sizeof(rbuf), &rlen);
      qmi_req(ws, &wms_addr, w_txn++, 0x0001, ev_on, sizeof(ev_on), 1000,
              rbuf, sizeof(rbuf), &rlen);
      qmi_req(ws, &wms_addr, w_txn++, 0x0032, route_tlvs, sizeof(route_tlvs),
              1000, rbuf, sizeof(rbuf), &rlen);

      qmi_req(vs, &voice_addr, v_txn++, 0x0044, sub1, sizeof(sub1), 1000,
              rbuf, sizeof(rbuf), &rlen);
      qmi_req(vs, &voice_addr, v_txn++, 0x0003, voice_ev, sizeof(voice_ev),
              1000, rbuf, sizeof(rbuf), &rlen);
    }

    w_txn = poll_stored_sms(ws, &wms_addr, w_txn, sec_slot);
    last_poll = now_ms();

    while(!stop_requested) {
      struct pollfd pfds[2];
      int timeout_ms;
      int rc;
      int got_voice_ind = 0;
      struct pending_ind events[MAX_PENDING_INDS + 8];
      int nevents = 0;
      int idx;

      if(pending_ind_count > 0)
        timeout_ms = 0;
      else if(has_active_calls() || has_sub1_call_files())
        timeout_ms = 1000;
      else if(has_pending_multipart())
        timeout_ms = 2000;
      else if(screen_is_idle())
        timeout_ms = -1;
      else
        timeout_ms = 1800000;

      pfds[0].fd = ws;
      pfds[0].events = POLLIN;
      pfds[0].revents = 0;
      pfds[1].fd = vs;
      pfds[1].events = POLLIN;
      pfds[1].revents = 0;

      rc = poll(pfds, 2, timeout_ms);
      if(rc < 0) {
        if(errno == EINTR)
          continue;
        break;
      }
      if(stop_requested)
        break;

      if((pfds[0].revents & (POLLERR | POLLHUP)) ||
         (pfds[1].revents & (POLLERR | POLLHUP))) {
        break;
      }

      for(idx = 0; idx < pending_ind_count && nevents < MAX_PENDING_INDS; idx++)
        events[nevents++] = pending_inds[idx];
      pending_ind_count = 0;

      for(idx = 0; idx < 2; idx++) {
        if(pfds[idx].revents & POLLIN) {
          uint8_t pkt[4096];
          ssize_t n = recvfrom(pfds[idx].fd, pkt, sizeof(pkt), 0, NULL, NULL);
          if(n < 0) {
            rc = -1;
            break;
          }
          if(n > 0 && nevents < MAX_PENDING_INDS + 8) {
            events[nevents].sock = pfds[idx].fd;
            events[nevents].len = (size_t)n;
            memcpy(events[nevents].data, pkt, (size_t)n);
            nevents++;
          }
        }
      }
      if(rc < 0)
        break;

      for(idx = 0; idx < nevents; idx++) {
        const uint8_t *pkt = events[idx].data;
        size_t plen = events[idx].len;
        uint8_t flags;
        uint16_t mid;
        struct qmi_tlv tlvs[16];
        int ntlvs;
        if(plen < 7)
          continue;
        flags = pkt[0];
        mid = get_le16(pkt + 3);
        if(flags != 0x04)
          continue;
        ntlvs = parse_tlvs(pkt, plen, tlvs, 16);
        if(events[idx].sock == ws && mid == 0x0001) {
          const struct qmi_tlv *t11 = find_tlv(tlvs, ntlvs, 0x11);
          const struct qmi_tlv *t10 = find_tlv(tlvs, ntlvs, 0x10);
          sec_slot = query_sec_slot(has_uim, &uim_addr, sec_slot);
          if(t11 && t11->len >= 8) {
            uint8_t ack_ind = t11->val[0];
            uint32_t mt_txn_id = get_le32(t11->val + 1);
            uint16_t dlen = get_le16(t11->val + 6);
            if(ack_ind == 0) {
              uint8_t ack_tlvs[17];
              uint8_t aresp[256];
              size_t arlen = 0;
              ack_tlvs[0] = 0x01;
              put_le16(ack_tlvs + 1, 6);
              put_le32(ack_tlvs + 3, mt_txn_id);
              ack_tlvs[7] = 1;
              ack_tlvs[8] = 1;
              ack_tlvs[9] = 0x10;
              put_le16(ack_tlvs + 10, 5);
              put_le16(ack_tlvs + 12, 0x0000);
              ack_tlvs[14] = 2;
              ack_tlvs[15] = 0x00;
              ack_tlvs[16] = 0x00;
              qmi_req(ws, &wms_addr, w_txn, 0x0026, ack_tlvs,
                      sizeof(ack_tlvs), 1000, aresp, sizeof(aresp), &arlen);
              w_txn = (uint16_t)((w_txn % 60000) + 1);
            }
            if(8U + dlen <= t11->len) {
              struct decoded_sms info;
              if(decode_sms_deliver(t11->val + 8, dlen, 1, &info) == 0)
                handle_decoded_sms(&info, sec_slot, now_ms());
            }
          }
          if(t10)
            w_txn = poll_stored_sms(ws, &wms_addr, w_txn, sec_slot);
        } else if(events[idx].sock == vs && mid == 0x002E) {
          struct voice_call calls[MAX_CALLS];
          int n_calls;
          int j, any_num = 0;
          got_voice_ind = 1;
          sec_slot = query_sec_slot(has_uim, &uim_addr, sec_slot);
          memset(calls, 0, sizeof(calls));
          n_calls = parse_call_info(pkt, plen, calls, MAX_CALLS);
          for(j = 0; j < n_calls; j++) {
            if(calls[j].num[0] != '\0') {
              any_num = 1;
              break;
            }
          }
          if(!any_num) {
            uint8_t fresp[4096];
            size_t frlen = 0;
            if(qmi_req(vs, &voice_addr, v_txn, 0x002F, NULL, 0, 1000,
                       fresp, sizeof(fresp), &frlen) == 0) {
              struct voice_call full_calls[MAX_CALLS];
              int nf, a, b;
              memset(full_calls, 0, sizeof(full_calls));
              nf = parse_call_info(fresp, frlen, full_calls, MAX_CALLS);
              for(a = 0; a < n_calls; a++) {
                for(b = 0; b < nf; b++) {
                  if(calls[a].id == full_calls[b].id &&
                     full_calls[b].num[0] != '\0') {
                    safe_copy(calls[a].num, sizeof(calls[a].num),
                              full_calls[b].num);
                  }
                }
              }
            }
            v_txn = (uint16_t)((v_txn % 60000) + 1);
          }
          sync_sub1_calls(calls, n_calls, sec_slot, vs, &voice_addr);
        }
      }

      if(has_pending_multipart()) {
        w_txn = poll_stored_sms(ws, &wms_addr, w_txn, sec_slot);
        w_txn = flush_stale_multipart(ws, &wms_addr, w_txn, sec_slot);
      }

      if(!got_voice_ind && (has_active_calls() || has_sub1_call_files())) {
        uint8_t fresp[4096];
        size_t frlen = 0;
        sec_slot = query_sec_slot(has_uim, &uim_addr, sec_slot);
        if(qmi_req(vs, &voice_addr, v_txn, 0x002F, NULL, 0, 1000,
                   fresp, sizeof(fresp), &frlen) == 0 && frlen >= 7) {
          struct voice_call full_calls[MAX_CALLS];
          int nf;
          memset(full_calls, 0, sizeof(full_calls));
          nf = parse_call_info(fresp, frlen, full_calls, MAX_CALLS);
          sync_sub1_calls(full_calls, nf, sec_slot, vs, &voice_addr);
        }
        v_txn = (uint16_t)((v_txn % 60000) + 1);
      }

      if(!screen_is_idle() && (now_ms() - last_poll) >= 1800000LL) {
        w_txn = poll_stored_sms(ws, &wms_addr, w_txn, sec_slot);
        last_poll = now_ms();
      }
    }

    close(ws);
    close(vs);
    if(!stop_requested)
      sleep_ms(30000);
  }

  close(lock_fd);
  return 0;
}
#endif
