// SPDX-License-Identifier: GPL-2.0-only
// Bananarchy shadow passcode & duress passcode manager/verifier.

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#include <crypt.h>
#include <ctype.h>
#include <fcntl.h>
#include <pwd.h>
#include <shadow.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *kDuressHashPath = "/etc/bananarchy_duress.hash";
static const char *kDuressModeFlag = "/tmp/bananarchy_duress_mode";

static int constant_time_eq(const char *a, const char *b) {
  if (!a || !b) {
    return 0;
  }
  size_t la = strlen(a);
  size_t lb = strlen(b);
  if (la == 0 || la != lb) {
    return 0;
  }
  unsigned char diff = 0;
  for (size_t i = 0; i < la; ++i) {
    diff |= (unsigned char)(a[i] ^ b[i]);
  }
  return diff == 0;
}

static void trim_crlf(char *s) {
  if (!s) {
    return;
  }
  size_t len = strlen(s);
  while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r')) {
    s[--len] = '\0';
  }
}

static int is_valid_numeric_passcode(const char *s) {
  if (!s) {
    return 0;
  }
  size_t len = strlen(s);
  if (len < 4 || len > 32) {
    return 0;
  }
  for (size_t i = 0; i < len; ++i) {
    if (s[i] < '0' || s[i] > '9') {
      return 0;
    }
  }
  return 1;
}

static int read_duress_hash(char *out, size_t out_sz) {
  if (!out || out_sz == 0) {
    return 0;
  }
  out[0] = '\0';
  FILE *fp = fopen(kDuressHashPath, "r");
  if (!fp) {
    return 0;
  }
  if (!fgets(out, (int)out_sz, fp)) {
    fclose(fp);
    out[0] = '\0';
    return 0;
  }
  fclose(fp);
  trim_crlf(out);
  if (out[0] != '$' || strlen(out) < 12) {
    out[0] = '\0';
    return 0;
  }
  return 1;
}

static int verify_against_hash(const char *candidate, const char *hash) {
  if (!candidate || !candidate[0] || !hash || hash[0] != '$') {
    return 0;
  }
  char *calc = crypt(candidate, hash);
  if (!calc) {
    return 0;
  }
  return constant_time_eq(calc, hash);
}

static int check_duress_conflict(const char *candidate_pass) {
  if (!candidate_pass || !candidate_pass[0]) {
    return 0;
  }
  FILE *fp = fopen(kDuressHashPath, "r");
  if (!fp) {
    return 0;
  }
  size_t clen = strlen(candidate_pass);
  char line[256];
  while (fgets(line, sizeof(line), fp)) {
    trim_crlf(line);
    if (line[0] != '$' || strlen(line) < 12) {
      continue;
    }
    char prefix[64];
    for (size_t plen = 4; plen <= clen && plen < sizeof(prefix); ++plen) {
      memcpy(prefix, candidate_pass, plen);
      prefix[plen] = '\0';
      if (verify_against_hash(prefix, line)) {
        memset(prefix, 0, sizeof(prefix));
        fclose(fp);
        return 1;
      }
    }
    memset(prefix, 0, sizeof(prefix));
  }
  fclose(fp);
  return 0;
}

static int generate_sha512_salt(char *salt_out, size_t salt_sz) {
  static const char kSaltChars[] =
      "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
  if (!salt_out || salt_sz < 21) {
    return 0;
  }
  unsigned char rnd[16];
  int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return 0;
  }
  ssize_t n = read(fd, rnd, sizeof(rnd));
  close(fd);
  if (n != (ssize_t)sizeof(rnd)) {
    return 0;
  }
  salt_out[0] = '$';
  salt_out[1] = '6';
  salt_out[2] = '$';
  for (int i = 0; i < 16; ++i) {
    salt_out[3 + i] = kSaltChars[rnd[i] & 0x3F];
  }
  salt_out[19] = '$';
  salt_out[20] = '\0';
  return 1;
}

static int update_shadow_hash(const char *username, const char *new_hash) {
  struct stat st;
  int have_stat = (stat("/etc/shadow", &st) == 0);

  FILE *in = fopen("/etc/shadow", "r");
  if (!in) {
    return 0;
  }
  const char *tmp_path = "/etc/shadow.bananarchy.tmp";
  int tfd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (tfd < 0) {
    fclose(in);
    return 0;
  }
  FILE *out = fdopen(tfd, "w");
  if (!out) {
    close(tfd);
    fclose(in);
    unlink(tmp_path);
    return 0;
  }

  size_t ulen = strlen(username);
  int updated = 0;
  char line[2048];
  while (fgets(line, sizeof(line), in)) {
    if (strncmp(line, username, ulen) == 0 && line[ulen] == ':') {
      const char *rest = strchr(line + ulen + 1, ':');
      if (rest) {
        fprintf(out, "%s:%s%s", username, new_hash, rest);
        updated = 1;
        continue;
      }
    }
    fputs(line, out);
  }
  fflush(out);
  fsync(tfd);
  fclose(out);
  fclose(in);

  if (!updated) {
    unlink(tmp_path);
    return 0;
  }
  if (have_stat) {
    (void)chown(tmp_path, st.st_uid, st.st_gid);
    (void)chmod(tmp_path, st.st_mode & 07777);
  } else {
    (void)chmod(tmp_path, 0640);
  }
  if (rename(tmp_path, "/etc/shadow") != 0) {
    unlink(tmp_path);
    return 0;
  }
  return 1;
}

int main(int argc, char **argv) {
  int print_hash = 0;
  int print_hashes = 0;
  int has_duress = 0;
  int set_user_pass = 0;
  int set_duress_pass = 0;
  int clear_duress_pass = 0;
  const char *username = "user";

  for (int i = 1; i < argc; ++i) {
    if (strcmp(argv[i], "--print-hash") == 0) {
      print_hash = 1;
    } else if (strcmp(argv[i], "--print-hashes") == 0) {
      print_hashes = 1;
    } else if (strcmp(argv[i], "--has-duress") == 0) {
      has_duress = 1;
    } else if (strcmp(argv[i], "--set-user-pass") == 0) {
      set_user_pass = 1;
    } else if (strcmp(argv[i], "--set-duress-pass") == 0) {
      set_duress_pass = 1;
    } else if (strcmp(argv[i], "--clear-duress-pass") == 0) {
      clear_duress_pass = 1;
    } else if (argv[i][0] != '-') {
      username = argv[i];
    }
  }

  if (strcmp(username, "user") != 0 && strcmp(username, "root") != 0) {
    return 2;
  }

  char duress_hash[256];
  int duress_configured = read_duress_hash(duress_hash, sizeof(duress_hash));

  if (has_duress) {
    return duress_configured ? 0 : 1;
  }

  struct spwd *sp = getspnam(username);
  const char *hash = (sp && sp->sp_pwdp) ? sp->sp_pwdp : NULL;
  if (!hash || !hash[0]) {
    struct passwd *pw = getpwnam(username);
    hash = (pw && pw->pw_passwd) ? pw->pw_passwd : NULL;
  }
  if (!hash || !hash[0] || hash[0] == '!' || hash[0] == '*') {
    return 1;
  }

  if (print_hash) {
    puts(hash);
    return 0;
  }

  if (print_hashes) {
    printf("USER_HASH=%s\n", hash);
    printf("DURESS_HASH=%s\n", duress_configured ? duress_hash : "");
    return 0;
  }

  if (set_user_pass || set_duress_pass || clear_duress_pass) {
    if (access(kDuressModeFlag, F_OK) == 0) {
      puts("Operation unavailable");
      return 5;
    }
    char cur_pass[128];
    if (!fgets(cur_pass, sizeof(cur_pass), stdin)) {
      puts("Missing current passcode");
      return 2;
    }
    trim_crlf(cur_pass);
    if (!verify_against_hash(cur_pass, hash)) {
      memset(cur_pass, 0, sizeof(cur_pass));
      puts("Current passcode is incorrect");
      return 2;
    }

    if (clear_duress_pass) {
      memset(cur_pass, 0, sizeof(cur_pass));
      unlink(kDuressHashPath);
      puts("Duress passcode cleared");
      return 0;
    }

    char new_pass[128];
    if (!fgets(new_pass, sizeof(new_pass), stdin)) {
      memset(cur_pass, 0, sizeof(cur_pass));
      puts("Missing new passcode");
      return 3;
    }
    trim_crlf(new_pass);
    if (!is_valid_numeric_passcode(new_pass)) {
      memset(cur_pass, 0, sizeof(cur_pass));
      memset(new_pass, 0, sizeof(new_pass));
      puts("Passcode must be 4-32 numeric digits (0-9)");
      return 3;
    }

    if (set_user_pass) {
      if (duress_configured && check_duress_conflict(new_pass)) {
        memset(cur_pass, 0, sizeof(cur_pass));
        memset(new_pass, 0, sizeof(new_pass));
        puts("New passcode conflicts with duress passcode");
        return 4;
      }
      char salt[32];
      if (!generate_sha512_salt(salt, sizeof(salt))) {
        memset(cur_pass, 0, sizeof(cur_pass));
        memset(new_pass, 0, sizeof(new_pass));
        puts("Failed to generate cryptographic salt");
        return 6;
      }
      char *new_hash = crypt(new_pass, salt);
      memset(cur_pass, 0, sizeof(cur_pass));
      memset(new_pass, 0, sizeof(new_pass));
      if (!new_hash || new_hash[0] != '$') {
        puts("Failed to hash new passcode");
        return 6;
      }
      if (!update_shadow_hash(username, new_hash)) {
        puts("Failed to update /etc/shadow");
        return 6;
      }
      puts("User passcode updated");
      return 0;
    }

    if (set_duress_pass) {
      size_t ulen = strlen(cur_pass);
      size_t dlen = strlen(new_pass);
      size_t min_len = (ulen < dlen) ? ulen : dlen;
      if (strncmp(cur_pass, new_pass, min_len) == 0) {
        memset(cur_pass, 0, sizeof(cur_pass));
        memset(new_pass, 0, sizeof(new_pass));
        puts("Duress passcode cannot match or prefix user passcode");
        return 4;
      }
      char salt[32];
      if (!generate_sha512_salt(salt, sizeof(salt))) {
        memset(cur_pass, 0, sizeof(cur_pass));
        memset(new_pass, 0, sizeof(new_pass));
        puts("Failed to generate cryptographic salt");
        return 6;
      }
      char *new_hash = crypt(new_pass, salt);
      if (!new_hash || new_hash[0] != '$') {
        memset(cur_pass, 0, sizeof(cur_pass));
        memset(new_pass, 0, sizeof(new_pass));
        puts("Failed to hash duress passcode");
        return 6;
      }
      char main_hash_copy[256];
      snprintf(main_hash_copy, sizeof(main_hash_copy), "%s", new_hash);

      const char *tmp_duress = "/etc/bananarchy_duress.hash.tmp";
      int fd = open(tmp_duress, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
      if (fd < 0) {
        memset(cur_pass, 0, sizeof(cur_pass));
        memset(new_pass, 0, sizeof(new_pass));
        puts("Failed to write duress hash");
        return 6;
      }
      size_t hlen = strlen(main_hash_copy);
      ssize_t w1 = write(fd, main_hash_copy, hlen);
      ssize_t w2 = write(fd, "\n", 1);
      for (size_t plen = 4; plen < dlen && plen < 64; ++plen) {
        char psalt[32];
        if (generate_sha512_salt(psalt, sizeof(psalt))) {
          char pbuf[64];
          memcpy(pbuf, new_pass, plen);
          pbuf[plen] = '\0';
          char *ph = crypt(pbuf, psalt);
          memset(pbuf, 0, sizeof(pbuf));
          if (ph && ph[0] == '$') {
            (void)write(fd, ph, strlen(ph));
            (void)write(fd, "\n", 1);
          }
        }
      }
      memset(cur_pass, 0, sizeof(cur_pass));
      memset(new_pass, 0, sizeof(new_pass));
      fsync(fd);
      close(fd);
      if (w1 != (ssize_t)hlen || w2 != 1 ||
          rename(tmp_duress, kDuressHashPath) != 0) {
        unlink(tmp_duress);
        puts("Failed to save duress hash");
        return 6;
      }
      puts("Duress passcode updated");
      return 0;
    }
  }

  char pass[128];
  if (!fgets(pass, sizeof(pass), stdin)) {
    return 1;
  }
  trim_crlf(pass);
  if (pass[0] == '\0') {
    return 1;
  }

  int ok_user = verify_against_hash(pass, hash);
  int ok_duress = (!ok_user && duress_configured)
                      ? verify_against_hash(pass, duress_hash)
                      : 0;
  memset(pass, 0, sizeof(pass));

  if (ok_user) {
    return 0;
  }
  if (ok_duress) {
    return 10;
  }
  return 1;
}
