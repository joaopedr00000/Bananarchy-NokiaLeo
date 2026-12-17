#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/* Compiled ModemManager D-Bus monitor & DSDS supervisor replacing sxmo_modemmonitor.sh. */
#include <dirent.h>
#include <limits.h>
#include <poll.h>
#include <regex.h>

#include "common.h"

static volatile sig_atomic_t stop_requested = 0;
static volatile pid_t mm_pid = -1;
static volatile pid_t mms_pid = -1;
static volatile pid_t vvm_pid = -1;
static volatile pid_t dsds_pid = -1;
static int sig_pipe[2] = { -1, -1 };

static void handle_stop(int sig)
{
  (void)sig;
  stop_requested = 1;
  if(sig_pipe[1] >= 0) {
    char b = 'q';
    ssize_t r = write(sig_pipe[1], &b, 1);
    (void)r;
  }
}

static void handle_sigchld(int sig)
{
  (void)sig;
  if(sig_pipe[1] >= 0) {
    char b = 'c';
    ssize_t r = write(sig_pipe[1], &b, 1);
    (void)r;
  }
}

static void spawn_detached(char *const argv[])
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
      execvp(argv[0], argv);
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

static void run_sync_quiet(char *const argv[])
{
  pid_t pid = fork();
  int st = 0;
  if(pid == 0) {
    int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
    if(nullfd >= 0) {
      dup2(nullfd, STDIN_FILENO);
      dup2(nullfd, STDOUT_FILENO);
      dup2(nullfd, STDERR_FILENO);
      if(nullfd > STDERR_FILENO)
        close(nullfd);
    }
    execvp(argv[0], argv);
    _exit(127);
  }
  if(pid > 0) {
    while(waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
  }
}

static int run_capture(char *const argv[], char *out, size_t out_len)
{
  int pfd[2];
  pid_t pid;
  size_t total = 0;
  int st = 0;
  if(!out || out_len == 0)
    return -1;
  out[0] = '\0';
  if(pipe2(pfd, O_CLOEXEC) < 0)
    return -1;
  pid = fork();
  if(pid == 0) {
    int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
    close(pfd[0]);
    dup2(pfd[1], STDOUT_FILENO);
    if(pfd[1] > STDERR_FILENO)
      close(pfd[1]);
    if(nullfd >= 0) {
      dup2(nullfd, STDIN_FILENO);
      dup2(nullfd, STDERR_FILENO);
      if(nullfd > STDERR_FILENO)
        close(nullfd);
    }
    execvp(argv[0], argv);
    _exit(127);
  }
  close(pfd[1]);
  if(pid < 0) {
    close(pfd[0]);
    return -1;
  }
  while(total < out_len - 1) {
    ssize_t n = read(pfd[0], out + total, out_len - 1 - total);
    if(n > 0) {
      total += (size_t)n;
      continue;
    }
    if(n < 0 && errno == EINTR)
      continue;
    break;
  }
  out[total] = '\0';
  close(pfd[0]);
  while(waitpid(pid, &st, 0) < 0 && errno == EINTR) {
  }
  return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void resolve_notifdir(char *out, size_t len)
{
  const char *env_dir = getenv("SXMO_NOTIFDIR");
  const char *xdg_data = getenv("XDG_DATA_HOME");
  const char *home = getenv("HOME");
  if(env_dir && *env_dir && strcmp(env_dir, "/") != 0) {
    safe_copy(out, len, env_dir);
    return;
  }
  if(xdg_data && *xdg_data) {
    snprintf(out, len, "%s/sxmo/notifications", xdg_data);
    return;
  }
  snprintf(out, len, "%s/.local/share/sxmo/notifications",
           (home && *home) ? home : "/home/user");
}

static void cleanup_session_files(void)
{
  const char *xdg_rt = getenv("XDG_RUNTIME_DIR");
  const char *rt = (xdg_rt && *xdg_rt) ? xdg_rt : "/run/user/10000";
  char dir_path[PATH_MAX];
  char notif_dir[PATH_MAX];
  DIR *dir;
  struct dirent *de;

  snprintf(dir_path, sizeof(dir_path), "%s/sxmo_calls", rt);
  dir = opendir(dir_path);
  if(dir) {
    while((de = readdir(dir)) != NULL) {
      if(strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
        continue;
      unlinkat(dirfd(dir), de->d_name, 0);
    }
    closedir(dir);
  }

  snprintf(dir_path, sizeof(dir_path), "%s/sxmo.ring.pid", rt);
  unlink(dir_path);

  resolve_notifdir(notif_dir, sizeof(notif_dir));
  dir = opendir(notif_dir);
  if(dir) {
    while((de = readdir(dir)) != NULL) {
      if(strncmp(de->d_name, "incomingcall", 12) != 0)
        continue;
      unlinkat(dirfd(dir), de->d_name, 0);
    }
    closedir(dir);
  }
}

static const char *statenum_to_name(const char *s)
{
  while(*s == ' ' || *s == '\t')
    s++;
  if(strcmp(s, "int32 -1") == 0) return "failed";
  if(strcmp(s, "int32 0") == 0) return "unknown";
  if(strcmp(s, "int32 1") == 0) return "initializing";
  if(strcmp(s, "int32 2") == 0) return "locked";
  if(strcmp(s, "int32 3") == 0) return "disabled";
  if(strcmp(s, "int32 4") == 0) return "disabling";
  if(strcmp(s, "int32 5") == 0) return "enabling";
  if(strcmp(s, "int32 6") == 0) return "enabled";
  if(strcmp(s, "int32 7") == 0) return "searching";
  if(strcmp(s, "int32 8") == 0) return "registered";
  if(strcmp(s, "int32 9") == 0) return "disconnecting";
  if(strcmp(s, "int32 10") == 0) return "connecting";
  if(strcmp(s, "int32 11") == 0) return "connected";
  return "ERROR";
}

static void get_mm_state(char *out, size_t len)
{
  char raw[4096];
  char *line;
  char *save = NULL;
  char *const argv[] = {
    (char *)"mmcli", (char *)"-m", (char *)"any", (char *)"-K", NULL
  };
  out[0] = '\0';
  if(run_capture(argv, raw, sizeof(raw)) != 0)
    return;
  for(line = strtok_r(raw, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
    if(strncmp(line, "modem.generic.state ", 20) == 0) {
      char *colon = strchr(line, ':');
      if(colon) {
        colon++;
        while(*colon == ' ' || *colon == '\t')
          colon++;
        safe_copy(out, len, colon);
      }
      break;
    }
  }
}

static int grep_regex(const char *text, const char *pattern)
{
  regex_t re;
  int rc;
  if(regcomp(&re, pattern, REG_EXTENDED | REG_NOSUB | REG_NEWLINE) != 0)
    return 0;
  rc = regexec(&re, text, 0, NULL, 0);
  regfree(&re);
  return rc == 0;
}

static void spawn_uim_cmd(const char *subcmd, char *out, size_t out_len)
{
  if(geteuid() == 0) {
    char *const argv[] = {
      (char *)"/usr/libexec/msm-modem-uim-selection", (char *)subcmd, NULL
    };
    if(out)
      run_capture(argv, out, out_len);
    else
      run_sync_quiet(argv);
  } else {
    char *const argv[] = {
      (char *)"doas", (char *)"-n",
      (char *)"/usr/libexec/msm-modem-uim-selection", (char *)subcmd, NULL
    };
    if(out)
      run_capture(argv, out, out_len);
    else
      run_sync_quiet(argv);
  }
}

static void spawn_boot_probe(void)
{
  pid_t mid = fork();
  if(mid == 0) {
    pid_t leaf;
    setsid();
    leaf = fork();
    if(leaf == 0) {
      char newstate[64] = "";
      char uim_st[2048] = "";
      int tries;
      for(tries = 0; tries < 15; tries++) {
        get_mm_state(newstate, sizeof(newstate));
        if(newstate[0] != '\0')
          break;
        sleep(2);
      }
      spawn_uim_cmd("status", uim_st, sizeof(uim_st));
      if(grep_regex(uim_st, "SLOT[12]_STATE=(present|error)") &&
         (grep_regex(uim_st, "^PRIMARY_GW_SLOT=0$") ||
          (strcmp(newstate, "failed") == 0 && grep_regex(uim_st, "^MODEM_AVAILABLE=1$")))) {
        spawn_uim_cmd("boot", NULL, 0);
        spawn_uim_cmd("status", uim_st, sizeof(uim_st));
        get_mm_state(newstate, sizeof(newstate));
      } else if(grep_regex(uim_st, "^SLOT1_STATE=present$") &&
                grep_regex(uim_st, "^SLOT2_STATE=present$") &&
                grep_regex(uim_st, "^SECONDARY_GW_SLOT=0$")) {
        spawn_uim_cmd("boot", NULL, 0);
        spawn_uim_cmd("status", uim_st, sizeof(uim_st));
      }
      if(grep_regex(uim_st,
                    "SLOT[12]_PIN1_STATE=(enabled-not-verified|blocked)|"
                    "SLOT[12]_APP_STATE=(pin1|puk1)")) {
        safe_copy(newstate, sizeof(newstate), "locked");
      } else if(strcmp(newstate, "locked") == 0 &&
                grep_regex(uim_st, "^MODEM_AVAILABLE=1$")) {
        get_mm_state(newstate, sizeof(newstate));
        if(strcmp(newstate, "locked") == 0)
          safe_copy(newstate, sizeof(newstate), "disabled");
      }
      if(newstate[0] != '\0') {
        char *const hook_argv[] = {
          (char *)"sxmo_hook_modem.sh", (char *)"boot",
          newstate, (char *)"0", NULL
        };
        char *const sb_argv[] = {
          (char *)"sxmo_hook_statusbar.sh", (char *)"modem", NULL
        };
        run_sync_quiet(hook_argv);
        run_sync_quiet(sb_argv);
      }
      _exit(0);
    }
    _exit(0);
  }
  if(mid > 0) {
    int st;
    while(waitpid(mid, &st, 0) < 0 && errno == EINTR) {
    }
  }
}

static void dispatch_modem_state_async(const char *oldstate,
                                       const char *newstate,
                                       const char *reason)
{
  pid_t mid = fork();
  if(mid == 0) {
    pid_t leaf;
    setsid();
    leaf = fork();
    if(leaf == 0) {
      char old_copy[64];
      char new_copy[64];
      char reason_copy[64];
      const char *p = reason;
      if(strncmp(p, "uint32 ", 7) == 0)
        p += 7;
      safe_copy(old_copy, sizeof(old_copy), oldstate);
      safe_copy(new_copy, sizeof(new_copy), newstate);
      safe_copy(reason_copy, sizeof(reason_copy), p);
      {
        char *const hook_argv[] = {
          (char *)"sxmo_hook_modem.sh", old_copy, new_copy, reason_copy, NULL
        };
        char *const sb_argv[] = {
          (char *)"sxmo_hook_statusbar.sh", (char *)"modem", NULL
        };
        run_sync_quiet(hook_argv);
        run_sync_quiet(sb_argv);
      }
      _exit(0);
    }
    _exit(0);
  }
  if(mid > 0) {
    int st;
    while(waitpid(mid, &st, 0) < 0 && errno == EINTR) {
    }
  }
}

static int start_dbus_pipe(char *const argv[], volatile pid_t *out_pid)
{
  int pfd[2];
  pid_t pid;
  if(pipe2(pfd, O_NONBLOCK | O_CLOEXEC) < 0)
    return -1;
  pid = fork();
  if(pid == 0) {
    int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
    close(pfd[0]);
    dup2(pfd[1], STDOUT_FILENO);
    if(pfd[1] > STDERR_FILENO)
      close(pfd[1]);
    if(nullfd >= 0) {
      dup2(nullfd, STDIN_FILENO);
      dup2(nullfd, STDERR_FILENO);
      if(nullfd > STDERR_FILENO)
        close(nullfd);
    }
    execvp(argv[0], argv);
    _exit(127);
  }
  close(pfd[1]);
  if(pid < 0) {
    close(pfd[0]);
    return -1;
  }
  *out_pid = pid;
  return pfd[0];
}

struct mm_parser {
  int state_stage;
  char old_line[128];
  char new_line[128];
  char cur_modem[128];
};

static void mm_process_line(struct mm_parser *mp, const char *line)
{
  if(mp->state_stage == 1) {
    safe_copy(mp->old_line, sizeof(mp->old_line), line);
    mp->state_stage = 2;
    return;
  }
  if(mp->state_stage == 2) {
    safe_copy(mp->new_line, sizeof(mp->new_line), line);
    mp->state_stage = 3;
    return;
  }
  if(mp->state_stage == 3) {
    mp->state_stage = 0;
    dispatch_modem_state_async(statenum_to_name(mp->old_line),
                               statenum_to_name(mp->new_line), line);
    return;
  }

  if(strncmp(line, "signal", 6) == 0 &&
     strstr(line, "interface=org.freedesktop.ModemManager1.Modem.Voice") &&
     strstr(line, "member=CallAdded")) {
    char *const argv[] = {
      (char *)"sxmo_modem.sh", (char *)"checkforincomingcalls", NULL
    };
    spawn_detached(argv);
  } else if(strncmp(line, "signal", 6) == 0 &&
            strstr(line, "interface=org.freedesktop.ModemManager1.Modem.Messaging") &&
            strstr(line, "member=Added")) {
    char *const argv[] = {
      (char *)"sxmo_modem.sh", (char *)"checkfornewtexts", NULL
    };
    spawn_detached(argv);
  } else if(strncmp(line, "signal", 6) == 0 &&
            strstr(line, "path=/org/freedesktop/ModemManager1/SMS/") &&
            strstr(line, "member=PropertiesChanged")) {
    char *const argv[] = {
      (char *)"sxmo_modem.sh", (char *)"checkfornewtexts", NULL
    };
    spawn_detached(argv);
  } else if(strncmp(line, "signal", 6) == 0 &&
            strstr(line, "path=/org/freedesktop/ModemManager1/Call/") &&
            strstr(line, "member=PropertiesChanged")) {
    char *const argv[] = {
      (char *)"sxmo_modem.sh", (char *)"checkforfinishedcalls", NULL
    };
    spawn_detached(argv);
  } else if(strncmp(line, "signal", 6) == 0 &&
            strstr(line, "interface=org.freedesktop.ModemManager1.Modem;") &&
            strstr(line, "member=StateChanged")) {
    mp->state_stage = 1;
  } else if(strncmp(line, "signal", 6) == 0 &&
            strstr(line, "path=/org/freedesktop/ModemManager1/Modem/") &&
            strstr(line, "member=PropertiesChanged")) {
    const char *p = strstr(line, "path=");
    if(p) {
      const char *semi;
      p += 5;
      semi = strchr(p, ';');
      if(semi && (size_t)(semi - p) < sizeof(mp->cur_modem)) {
        memcpy(mp->cur_modem, p, (size_t)(semi - p));
        mp->cur_modem[semi - p] = '\0';
      }
    }
  } else if(strstr(line, "string \"NetworkNotification\"") &&
            mp->cur_modem[0] != '\0') {
    char *const argv[] = {
      (char *)"sxmo_ussd.sh", mp->cur_modem,
      (char *)"NetworkNotification", (char *)"", NULL
    };
    spawn_detached(argv);
  } else if(strstr(line, "string \"NetworkRequest\"") &&
            mp->cur_modem[0] != '\0') {
    char *const argv[] = {
      (char *)"sxmo_ussd.sh", mp->cur_modem,
      (char *)"NetworkRequest", (char *)"", NULL
    };
    spawn_detached(argv);
  }
}

struct aux_parser {
  char mms_path[256];
  int vvm_start;
  char vvm_date[128];
  char vvm_sender[128];
  char vvm_id[128];
  char vvm_attach[256];
};

static void extract_quoted(const char *line, char *out, size_t len)
{
  const char *q1 = strchr(line, '"');
  const char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
  if(!q1 || !q2 || q2 <= q1 + 1) {
    out[0] = '\0';
    return;
  }
  {
    size_t n = (size_t)(q2 - q1 - 1);
    if(n >= len)
      n = len - 1;
    memcpy(out, q1 + 1, n);
    out[n] = '\0';
  }
}

static void mms_process_line(struct aux_parser *ap, const char *line)
{
  const char *p = line;
  while(*p == ' ' || *p == '\t')
    p++;
  if(strncmp(p, "object path", 11) == 0) {
    extract_quoted(p, ap->mms_path, sizeof(ap->mms_path));
  } else if(strstr(p, "string \"received\"") && ap->mms_path[0] != '\0') {
    char *const argv[] = {
      (char *)"sxmo_mms.sh", (char *)"processmms", ap->mms_path, NULL
    };
    spawn_detached(argv);
  }
}

static void vvm_process_line(struct aux_parser *ap, const char *line)
{
  static int vvm_field = 0;
  const char *p = line;
  while(*p == ' ' || *p == '\t')
    p++;
  if(vvm_field == 1) {
    extract_quoted(p, ap->vvm_date, sizeof(ap->vvm_date));
    vvm_field = 0;
    return;
  }
  if(vvm_field == 2) {
    extract_quoted(p, ap->vvm_sender, sizeof(ap->vvm_sender));
    vvm_field = 0;
    return;
  }
  if(vvm_field == 3) {
    extract_quoted(p, ap->vvm_attach, sizeof(ap->vvm_attach));
    vvm_field = 0;
    return;
  }
  if(strncmp(p, "object path", 11) == 0) {
    char obj[256];
    const char *slash;
    extract_quoted(p, obj, sizeof(obj));
    slash = strrchr(obj, '/');
    safe_copy(ap->vvm_id, sizeof(ap->vvm_id), slash ? slash + 1 : obj);
    ap->vvm_start = 1;
  } else if(p[0] == ']') {
    ap->vvm_start = 0;
    {
      char *const argv[] = {
        (char *)"sxmo_vvm.sh", (char *)"processvvm",
        ap->vvm_date, ap->vvm_sender, ap->vvm_id, ap->vvm_attach, NULL
      };
      spawn_detached(argv);
    }
  } else if(ap->vvm_start) {
    if(strncmp(p, "string \"Date\"", 13) == 0)
      vvm_field = 1;
    else if(strncmp(p, "string \"Sender\"", 15) == 0)
      vvm_field = 2;
    else if(strncmp(p, "string \"Attachments\"", 20) == 0)
      vvm_field = 3;
  }
}

typedef void (*line_cb_fn)(void *ctx, const char *line);

static int drain_pipe_lines(int fd, char *buf, size_t buf_cap, size_t *len,
                            line_cb_fn cb, void *ctx)
{
  for(;;) {
    ssize_t n;
    char *nl;
    if(*len >= buf_cap - 1)
      *len = 0;
    n = read(fd, buf + *len, buf_cap - 1 - *len);
    if(n > 0) {
      *len += (size_t)n;
      buf[*len] = '\0';
      while((nl = strchr(buf, '\n')) != NULL) {
        size_t rest;
        *nl = '\0';
        cb(ctx, buf);
        rest = (size_t)(buf + *len - (nl + 1));
        memmove(buf, nl + 1, rest);
        *len = rest;
        buf[*len] = '\0';
      }
      continue;
    }
    if(n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK))
      return -1;
    break;
  }
  return 0;
}

static int dsds_lock_held(void)
{
  int fd = open("/tmp/dsds_daemon.lock", O_RDONLY | O_CLOEXEC);
  int held = 0;
  if(fd < 0)
    return 0;
  if(flock(fd, LOCK_EX | LOCK_NB) < 0) {
    if(errno == EWOULDBLOCK || errno == EAGAIN)
      held = 1;
  } else {
    flock(fd, LOCK_UN);
  }
  close(fd);
  return held;
}

static void maybe_start_dsds(long long *due_ms)
{
  char active[16] = "";
  if(access("/tmp/sxmo_dsds_active", F_OK) != 0)
    spawn_uim_cmd("status", NULL, 0);
  if(read_first_line("/tmp/sxmo_dsds_active", active, sizeof(active)) != 0 ||
     strcmp(active, "1") != 0) {
    *due_ms = -1;
    return;
  }
  if(dsds_pid > 0) {
    *due_ms = -1;
    return;
  }
  if(dsds_lock_held()) {
    *due_ms = now_ms() + 30000;
    return;
  }
  {
    pid_t pid = fork();
    if(pid == 0) {
      int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
      if(nullfd >= 0) {
        dup2(nullfd, STDIN_FILENO);
        dup2(nullfd, STDOUT_FILENO);
        dup2(nullfd, STDERR_FILENO);
        if(nullfd > STDERR_FILENO)
          close(nullfd);
      }
      if(geteuid() == 0) {
        execl("/usr/bin/bananarchy-dsds", "bananarchy-dsds", (char *)NULL);
      } else {
        execlp("doas", "doas", "-n", "/usr/bin/bananarchy-dsds", (char *)NULL);
      }
      _exit(127);
    }
    if(pid > 0) {
      dsds_pid = pid;
      *due_ms = -1;
    } else {
      *due_ms = now_ms() + 30000;
    }
  }
}

int main(void)
{
  struct sigaction sa;
  const char *home = getenv("HOME");
  char mms_flag[PATH_MAX];
  char vvm_flag[PATH_MAX];
  int mm_fd;
  int mms_fd = -1;
  int vvm_fd = -1;
  int tmp_ifd;
  int wd = -1;
  char mm_buf[4096];
  char mms_buf[2048];
  char vvm_buf[2048];
  size_t mm_len = 0;
  size_t mms_len = 0;
  size_t vvm_len = 0;
  struct mm_parser mp;
  struct aux_parser ap;
  long long dsds_due_ms;

  memset(&mp, 0, sizeof(mp));
  memset(&ap, 0, sizeof(ap));

  if(pipe2(sig_pipe, O_NONBLOCK | O_CLOEXEC) < 0)
    return 1;

  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = handle_stop;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
  sa.sa_handler = handle_sigchld;
  sa.sa_flags = SA_NOCLDSTOP | SA_RESTART;
  sigaction(SIGCHLD, &sa, NULL);
  signal(SIGPIPE, SIG_IGN);

  cleanup_session_files();
  spawn_boot_probe();

  {
    char *const mm_argv[] = {
      (char *)"dbus-monitor", (char *)"--system",
      (char *)"interface='org.freedesktop.ModemManager1.Modem.Voice',type='signal',member='CallAdded'",
      (char *)"interface='org.freedesktop.ModemManager1.Modem.Messaging',type='signal',member='Added'",
      (char *)"interface='org.freedesktop.DBus.Properties',member='PropertiesChanged',arg0='org.freedesktop.ModemManager1.Sms'",
      (char *)"interface='org.freedesktop.DBus.Properties',member='PropertiesChanged',arg0='org.freedesktop.ModemManager1.Call'",
      (char *)"interface='org.freedesktop.ModemManager1.Modem',type='signal',member='StateChanged'",
      (char *)"interface='org.freedesktop.DBus.Properties',member='PropertiesChanged',arg0='org.freedesktop.ModemManager1.Modem.Modem3gpp.Ussd'",
      NULL
    };
    mm_fd = start_dbus_pipe(mm_argv, &mm_pid);
  }

  snprintf(mms_flag, sizeof(mms_flag), "%s/.mms/modemmanager/mms",
           (home && *home) ? home : "/home/user");
  if(access(mms_flag, F_OK) == 0) {
    char *const mms_argv[] = {
      (char *)"dbus-monitor",
      (char *)"interface='org.ofono.mms.Service',type='signal',member='MessageAdded'",
      NULL
    };
    mms_fd = start_dbus_pipe(mms_argv, &mms_pid);
  }

  snprintf(vvm_flag, sizeof(vvm_flag), "%s/.vvm/modemmanager/vvm",
           (home && *home) ? home : "/home/user");
  if(access(vvm_flag, F_OK) == 0) {
    char *const vvm_argv[] = {
      (char *)"dbus-monitor",
      (char *)"interface='org.kop316.vvm.Service',type='signal',member='MessageAdded'",
      NULL
    };
    vvm_fd = start_dbus_pipe(vvm_argv, &vvm_pid);
  }

  tmp_ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if(tmp_ifd >= 0) {
    wd = inotify_add_watch(tmp_ifd, "/tmp",
                           IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE);
    (void)wd;
  }

  dsds_due_ms = now_ms() + 4000;

  while(!stop_requested) {
    struct pollfd fds[5];
    int nfds = 0;
    int idx_sig = -1, idx_mm = -1, idx_mms = -1, idx_vvm = -1, idx_tmp = -1;
    int timeout_ms = -1;
    long long now = now_ms();

    idx_sig = nfds;
    fds[nfds].fd = sig_pipe[0];
    fds[nfds].events = POLLIN;
    fds[nfds].revents = 0;
    nfds++;

    if(mm_fd >= 0) {
      idx_mm = nfds;
      fds[nfds].fd = mm_fd;
      fds[nfds].events = POLLIN;
      fds[nfds].revents = 0;
      nfds++;
    }
    if(mms_fd >= 0) {
      idx_mms = nfds;
      fds[nfds].fd = mms_fd;
      fds[nfds].events = POLLIN;
      fds[nfds].revents = 0;
      nfds++;
    }
    if(vvm_fd >= 0) {
      idx_vvm = nfds;
      fds[nfds].fd = vvm_fd;
      fds[nfds].events = POLLIN;
      fds[nfds].revents = 0;
      nfds++;
    }
    if(tmp_ifd >= 0) {
      idx_tmp = nfds;
      fds[nfds].fd = tmp_ifd;
      fds[nfds].events = POLLIN;
      fds[nfds].revents = 0;
      nfds++;
    }

    if(dsds_due_ms >= 0) {
      long long rem = dsds_due_ms - now;
      timeout_ms = (rem > 0) ? (int)rem : 0;
    }

    if(poll(fds, (nfds_t)nfds, timeout_ms) < 0) {
      if(errno == EINTR)
        continue;
      break;
    }

    if(stop_requested)
      break;

    if(idx_sig >= 0 && (fds[idx_sig].revents & POLLIN)) {
      char sbuf[64];
      int st;
      while(read(sig_pipe[0], sbuf, sizeof(sbuf)) > 0) {
      }
      if(dsds_pid > 0 && waitpid(dsds_pid, &st, WNOHANG) > 0) {
        char active[16] = "";
        dsds_pid = -1;
        if(read_first_line("/tmp/sxmo_dsds_active", active, sizeof(active)) == 0 &&
           strcmp(active, "1") == 0) {
          dsds_due_ms = now_ms() + 30000;
        }
      }
      if(mm_pid > 0 && waitpid(mm_pid, &st, WNOHANG) > 0)
        mm_pid = -1;
      if(mms_pid > 0 && waitpid(mms_pid, &st, WNOHANG) > 0)
        mms_pid = -1;
      if(vvm_pid > 0 && waitpid(vvm_pid, &st, WNOHANG) > 0)
        vvm_pid = -1;
    }

    if(idx_mm >= 0 && (fds[idx_mm].revents & (POLLIN | POLLERR | POLLHUP))) {
      if(drain_pipe_lines(mm_fd, mm_buf, sizeof(mm_buf), &mm_len,
                          (line_cb_fn)mm_process_line, &mp) < 0) {
        close(mm_fd);
        mm_fd = -1;
        break;
      }
    }

    if(idx_mms >= 0 && (fds[idx_mms].revents & (POLLIN | POLLERR | POLLHUP))) {
      if(drain_pipe_lines(mms_fd, mms_buf, sizeof(mms_buf), &mms_len,
                          (line_cb_fn)mms_process_line, &ap) < 0) {
        close(mms_fd);
        mms_fd = -1;
      }
    }

    if(idx_vvm >= 0 && (fds[idx_vvm].revents & (POLLIN | POLLERR | POLLHUP))) {
      if(drain_pipe_lines(vvm_fd, vvm_buf, sizeof(vvm_buf), &vvm_len,
                          (line_cb_fn)vvm_process_line, &ap) < 0) {
        close(vvm_fd);
        vvm_fd = -1;
      }
    }

    if(idx_tmp >= 0 && (fds[idx_tmp].revents & POLLIN)) {
      char ibuf[4096];
      ssize_t n;
      while((n = read(tmp_ifd, ibuf, sizeof(ibuf))) > 0) {
        ssize_t off = 0;
        while(off < n) {
          const struct inotify_event *ev =
            (const struct inotify_event *)(ibuf + off);
          if(ev->len > 0 && strcmp(ev->name, "sxmo_dsds_active") == 0) {
            char active[16] = "";
            if(read_first_line("/tmp/sxmo_dsds_active", active, sizeof(active)) == 0 &&
               strcmp(active, "1") == 0) {
              if(dsds_pid <= 0)
                dsds_due_ms = now_ms() + 200;
            } else {
              dsds_due_ms = -1;
            }
          }
          off += (ssize_t)(sizeof(*ev) + ev->len);
        }
      }
    }

    if(dsds_due_ms >= 0 && now_ms() >= dsds_due_ms)
      maybe_start_dsds(&dsds_due_ms);
  }

  if(mm_pid > 0) {
    int st;
    kill(mm_pid, SIGTERM);
    waitpid(mm_pid, &st, 0);
  }
  if(mms_pid > 0) {
    int st;
    kill(mms_pid, SIGTERM);
    waitpid(mms_pid, &st, 0);
  }
  if(vvm_pid > 0) {
    int st;
    kill(vvm_pid, SIGTERM);
    waitpid(vvm_pid, &st, 0);
  }
  if(dsds_pid > 0) {
    int st;
    kill(dsds_pid, SIGTERM);
    waitpid(dsds_pid, &st, 0);
  }
  if(mm_fd >= 0) close(mm_fd);
  if(mms_fd >= 0) close(mms_fd);
  if(vvm_fd >= 0) close(vvm_fd);
  if(tmp_ifd >= 0) close(tmp_ifd);
  close(sig_pipe[0]);
  close(sig_pipe[1]);
  return 0;
}
