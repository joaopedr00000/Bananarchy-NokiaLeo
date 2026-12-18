#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/* Compiled notification monitor replacing sxmo_notifs.sh monitor. */
#include <dirent.h>
#include <limits.h>
#include <poll.h>

#include "common.h"

static volatile sig_atomic_t stop_requested = 0;

static void handle_signal(int sig)
{
  (void)sig;
  stop_requested = 1;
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

static void mkdir_p(const char *path)
{
  char buf[PATH_MAX];
  char *p;
  safe_copy(buf, sizeof(buf), path);
  for(p = buf + 1; *p; p++) {
    if(*p == '/') {
      *p = '\0';
      mkdir(buf, 0755);
      *p = '/';
    }
  }
  mkdir(buf, 0755);
}

static int notif_path(char *out, size_t len, const char *dir, const char *name)
{
  size_t d = strlen(dir), n = strlen(name);
  if(d >= len || len - d < 2 || n >= len - d - 1) {
    fprintf(stderr, "Notification path exceeds buffer limit\n");
    return -1;
  }
  memcpy(out, dir, d);
  out[d] = '/';
  memcpy(out + d + 1, name, n + 1);
  return 0;
}

static int resolve_notifdir(char *out, size_t len)
{
  const char *env_dir = getenv("SXMO_NOTIFDIR");
  const char *xdg_data = getenv("XDG_DATA_HOME");
  const char *home = getenv("HOME");
  if(env_dir && *env_dir && strcmp(env_dir, "/") != 0) {
    if(strlen(env_dir) >= len) {
      fprintf(stderr, "SXMO_NOTIFDIR exceeds buffer limit\n");
      return -1;
    }
    safe_copy(out, len, env_dir);
    return 0;
  }
  if(xdg_data && *xdg_data)
    return notif_path(out, len, xdg_data, "sxmo/notifications");
  return notif_path(out, len, (home && *home) ? home : "/home/user",
                    ".local/share/sxmo/notifications");
}

static void strip_eol(char *s)
{
  size_t n = strlen(s);
  while(n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r'))
    s[--n] = '\0';
}

static void clear_notif_group(const char *notifdir, const char *group)
{
  DIR *dir;
  struct dirent *de;
  if(!group || !*group)
    return;
  dir = opendir(notifdir);
  if(!dir)
    return;
  while((de = readdir(dir)) != NULL) {
    char path[PATH_MAX];
    char line[512];
    struct stat st;
    if(de->d_name[0] == '.')
      continue;
    if(notif_path(path, sizeof(path), notifdir, de->d_name) < 0)
      continue;
    if(stat(path, &st) < 0 || !S_ISREG(st.st_mode))
      continue;
    if(read_first_line(path, line, sizeof(line)) == 0 &&
       strcmp(line, group) == 0) {
      unlink(path);
    }
  }
  closedir(dir);
}

static void notifications_hook(const char *notifdir)
{
  DIR *dir = opendir(notifdir);
  struct dirent *de;
  int count = 0;
  char count_str[32];

  if(dir) {
    while((de = readdir(dir)) != NULL) {
      char path[PATH_MAX];
      struct stat st;
      if(de->d_name[0] == '.')
        continue;
      if(notif_path(path, sizeof(path), notifdir, de->d_name) < 0)
        continue;
      if(stat(path, &st) == 0 && S_ISREG(st.st_mode))
        count++;
    }
    closedir(dir);
  }
  snprintf(count_str, sizeof(count_str), "%d", count);
  {
    char *const argv[] = {
      (char *)"sxmo_hook_notifications.sh", count_str, NULL
    };
    spawn_detached(argv);
  }
}

static void run_dunstify_worker(const char *notifdir, const char *group,
                                const char *action, const char *msg)
{
  pid_t mid = fork();
  if(mid == 0) {
    pid_t leaf;
    setsid();
    leaf = fork();
    if(leaf == 0) {
      int pipefd[2];
      pid_t dpid;
      char out[128] = "";
      ssize_t total = 0;
      if(pipe2(pipefd, O_CLOEXEC) < 0)
        _exit(1);
      dpid = fork();
      if(dpid == 0) {
        int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        if(pipefd[1] > STDERR_FILENO)
          close(pipefd[1]);
        if(nullfd >= 0) {
          dup2(nullfd, STDIN_FILENO);
          dup2(nullfd, STDERR_FILENO);
          if(nullfd > STDERR_FILENO)
            close(nullfd);
        }
        execlp("dunstify", "dunstify", "--action=default,Open", msg, (char *)NULL);
        _exit(127);
      }
      close(pipefd[1]);
      if(dpid > 0) {
        ssize_t n;
        int st;
        while(total < (ssize_t)sizeof(out) - 1 &&
              (n = read(pipefd[0], out + total, sizeof(out) - 1 - (size_t)total)) > 0) {
          total += n;
        }
        out[total] = '\0';
        while(waitpid(dpid, &st, 0) < 0 && errno == EINTR) {
        }
      }
      close(pipefd[0]);
      strip_eol(out);
      if(strcmp(out, "default") == 0) {
        clear_notif_group(notifdir, group);
        {
          char *const sb_argv[] = {
            (char *)"sxmo_hook_statusbar.sh", (char *)"notifications", NULL
          };
          spawn_detached(sb_argv);
        }
        if(action[0] != '\0' && strcmp(action, "none") != 0) {
          char *const act_argv[] = {
            (char *)"/bin/sh", (char *)"-c", (char *)action, NULL
          };
          spawn_detached(act_argv);
        }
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

static void handle_new_notif_file(const char *notifdir, const char *path,
                                  int is_boot)
{
  const char *base = strrchr(path, '/');
  struct stat st;
  FILE *f;
  char group[512] = "";
  char action[1024] = "";
  char msg[320] = "";
  int nl_count = 0;
  int ch;
  size_t msg_len = 0;
  size_t msg_cp = 0;

  base = base ? base + 1 : path;
  if(base[0] == '.')
    return;
  if(stat(path, &st) < 0 || !S_ISREG(st.st_mode))
    return;

  f = fopen(path, "r");
  if(!f)
    return;
  while((ch = fgetc(f)) != EOF) {
    if(ch == '\n')
      nl_count++;
  }
  if(nl_count < 3) {
    fclose(f);
    unlink(path);
    return;
  }
  rewind(f);
  if(!fgets(group, sizeof(group), f))
    group[0] = '\0';
  if(!fgets(action, sizeof(action), f))
    action[0] = '\0';
  while(msg_cp < 70 && (ch = fgetc(f)) != EOF) {
    unsigned char b0;
    size_t seq_len = 1;
    char cp[4];
    size_t i;
    int truncated_utf8 = 0;
    int hit_newline = 0;
    if(ch == '\r')
      continue;
    if(ch == '\n') {
      if(msg_len > 0)
        break;
      continue;
    }
    b0 = (unsigned char)ch;
    cp[0] = (char)b0;
    if((b0 & 0x80u) == 0u) {
      seq_len = 1;
    } else if((b0 & 0xE0u) == 0xC0u) {
      seq_len = 2;
    } else if((b0 & 0xF0u) == 0xE0u) {
      seq_len = 3;
    } else if((b0 & 0xF8u) == 0xF0u) {
      seq_len = 4;
    } else {
      continue;
    }
    if(msg_len + seq_len >= sizeof(msg) - 4)
      break;
    for(i = 1; i < seq_len; i++) {
      int cnext = fgetc(f);
      if(cnext == EOF || cnext == '\n' || cnext == '\r' ||
         (((unsigned char)cnext & 0xC0u) != 0x80u)) {
        if(cnext == '\n')
          hit_newline = 1;
        else if(cnext != EOF && cnext != '\r')
          ungetc(cnext, f);
        truncated_utf8 = 1;
        break;
      }
      cp[i] = (char)(unsigned char)cnext;
    }
    if(truncated_utf8) {
      if(hit_newline && msg_len > 0)
        break;
      continue;
    }
    memcpy(msg + msg_len, cp, seq_len);
    msg_len += seq_len;
    msg_cp++;
  }
  msg[msg_len] = '\0';
  fclose(f);

  strip_eol(group);
  strip_eol(action);

  if(!is_boot) {
    char path_copy[PATH_MAX];
    safe_copy(path_copy, sizeof(path_copy), path);
    char *const hook_argv[] = {
      (char *)"sxmo_hook_notification.sh", path_copy, NULL
    };
    spawn_detached(hook_argv);
  }
  run_dunstify_worker(notifdir, group, action, msg);
}

int main(void)
{
  char notifdir[PATH_MAX];
  int ifd;
  DIR *dir;
  struct dirent *de;
  struct sigaction sa;
  struct pollfd pfd;

  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = handle_signal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
  signal(SIGPIPE, SIG_IGN);

  if(resolve_notifdir(notifdir, sizeof(notifdir)) < 0)
    return 1;
  mkdir_p(notifdir);

  dir = opendir(notifdir);
  if(dir) {
    while((de = readdir(dir)) != NULL) {
      char path[PATH_MAX];
      if(de->d_name[0] == '.')
        continue;
      if(notif_path(path, sizeof(path), notifdir, de->d_name) < 0)
        continue;
      handle_new_notif_file(notifdir, path, 1);
    }
    closedir(dir);
  }
  notifications_hook(notifdir);

  ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if(ifd < 0)
    return 1;
  if(inotify_add_watch(ifd, notifdir,
                       IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE) < 0) {
    close(ifd);
    return 1;
  }

  pfd.fd = ifd;
  pfd.events = POLLIN;
  while(!stop_requested) {
    char buf[4096];
    ssize_t n;
    int off = 0;
    int rc = poll(&pfd, 1, -1);
    if(rc < 0) {
      if(errno == EINTR)
        continue;
      break;
    }
    n = read(ifd, buf, sizeof(buf));
    if(n <= 0)
      continue;
    while(off < n) {
      const struct inotify_event *ev =
        (const struct inotify_event *)(buf + off);
      if(ev->len > 0 && ev->name[0] != '.' &&
         (ev->mask & (IN_CLOSE_WRITE | IN_MOVED_TO))) {
        char path[PATH_MAX];
        if(notif_path(path, sizeof(path), notifdir, ev->name) == 0)
          handle_new_notif_file(notifdir, path, 0);
      }
      off += (int)(sizeof(*ev) + ev->len);
    }
    notifications_hook(notifdir);
  }

  close(ifd);
  return 0;
}
