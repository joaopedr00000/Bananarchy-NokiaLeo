#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/* Compiled X11 session supervisor loop replacing bananarchy-x11-session.sh tail. */
#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <time.h>

#include "common.h"

static volatile sig_atomic_t stop_requested = 0;
static volatile pid_t dwm_pid = -1;

static void handle_signal(int sig)
{
  pid_t child = dwm_pid;
  (void)sig;
  stop_requested = 1;
  if(child > 0)
    kill(child, SIGTERM);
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

static int run_sync_quiet(char *const argv[])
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
  if(pid < 0)
    return -1;
  while(waitpid(pid, &st, 0) < 0) {
    if(errno != EINTR)
      return -1;
  }
  return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int proc_is_running(const char *target)
{
  DIR *dir = opendir("/proc");
  struct dirent *de;
  size_t tlen = strlen(target);

  if(!dir)
    return 0;
  while((de = readdir(dir)) != NULL) {
    char comm_path[300];
    char buf[64];
    int n;
    FILE *f;
    if(!isdigit((unsigned char)de->d_name[0]))
      continue;
    snprintf(comm_path, sizeof(comm_path), "/proc/%s/comm", de->d_name);
    f = fopen(comm_path, "r");
    if(!f)
      continue;
    if(!fgets(buf, sizeof(buf), f))
      buf[0] = '\0';
    fclose(f);
    n = (int)strlen(buf);
    while(n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
      buf[--n] = '\0';
    if((size_t)n == tlen && strcmp(buf, target) == 0) {
      closedir(dir);
      return 1;
    }
  }
  closedir(dir);
  return 0;
}

static int session_pid_matches(const char *pid_file)
{
  char buf[64];
  long val;
  if(read_first_line(pid_file, buf, sizeof(buf)) < 0 || buf[0] == '\0')
    return 0;
  val = strtol(buf, NULL, 10);
  return val == (long)getpid();
}

static int screen_is_dark(void)
{
  char buf[32];
  if(read_first_line("/sys/class/backlight/backlight/brightness",
                     buf, sizeof(buf)) == 0 &&
     strcmp(buf, "0") == 0) {
    return 1;
  }
  return 0;
}

static void resolve_wallpaper(char *wp_file, size_t wp_len,
                              char *wp_flag, size_t flag_len)
{
  const char *xdg_cfg = getenv("XDG_CONFIG_HOME");
  const char *home = getenv("HOME");
  char cfg_base[PATH_MAX];
  char path_buf[PATH_MAX + 64];
  char line[PATH_MAX];

  safe_copy(wp_file, wp_len, "/usr/share/wallpapers/bananarchy.png");
  safe_copy(wp_flag, flag_len, "--bg-fill");

  if(xdg_cfg && *xdg_cfg) {
    safe_copy(cfg_base, sizeof(cfg_base), xdg_cfg);
  } else {
    snprintf(cfg_base, sizeof(cfg_base), "%s/.config",
             (home && *home) ? home : "/home/user");
  }

  snprintf(path_buf, sizeof(path_buf), "%s/sxmo/wallpaper", cfg_base);
  if(read_first_line(path_buf, line, sizeof(line)) == 0 && line[0] != '\0') {
    if(access(line, F_OK) == 0)
      safe_copy(wp_file, wp_len, line);
  }

  snprintf(path_buf, sizeof(path_buf), "%s/sxmo/wallpaper_mode", cfg_base);
  if(read_first_line(path_buf, line, sizeof(line)) == 0) {
    if(strcmp(line, "scale") == 0 || strcmp(line, "--bg-scale") == 0)
      safe_copy(wp_flag, flag_len, "--bg-scale");
    else if(strcmp(line, "max") == 0 || strcmp(line, "--bg-max") == 0)
      safe_copy(wp_flag, flag_len, "--bg-max");
    else if(strcmp(line, "center") == 0 || strcmp(line, "--bg-center") == 0)
      safe_copy(wp_flag, flag_len, "--bg-center");
    else if(strcmp(line, "tile") == 0 || strcmp(line, "--bg-tile") == 0)
      safe_copy(wp_flag, flag_len, "--bg-tile");
  }
}

int main(int argc, char **argv)
{
  const char *xdg_rt = getenv("XDG_RUNTIME_DIR");
  const char *home = getenv("HOME");
  char default_pid_file[PATH_MAX];
  const char *pid_file;
  struct sigaction sa;
  int first_iter = 1;

  if(argc >= 2 && argv[1][0] != '\0') {
    pid_file = argv[1];
  } else {
    snprintf(default_pid_file, sizeof(default_pid_file),
             "%s/bananarchy-x11-session.pid",
             (xdg_rt && *xdg_rt) ? xdg_rt : "/run/user/10000");
    pid_file = default_pid_file;
  }

  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = handle_signal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);

  while(!stop_requested && session_pid_matches(pid_file)) {
    char wp_file[PATH_MAX];
    char wp_flag[32];
    int dark;
    pid_t child;

    if(proc_is_running("dwm"))
      return 0;

    dark = screen_is_dark();
    if(!dark) {
      char xres[PATH_MAX];
      snprintf(xres, sizeof(xres), "%s/.Xresources",
               (home && *home) ? home : "/home/user");
      char *const xrdb_argv[] = {
        (char *)"xrdb", (char *)"-merge", xres, NULL
      };
      char *const dunst_argv[] = {
        (char *)"/usr/bin/bananarchy-sync-dunst-theme",
        (char *)"--no-restart", NULL
      };
      run_sync_quiet(xrdb_argv);
      run_sync_quiet(dunst_argv);
    }

    resolve_wallpaper(wp_file, sizeof(wp_file), wp_flag, sizeof(wp_flag));
    if(!dark) {
      char *const feh_argv[] = {
        (char *)"feh", (char *)"--no-fehbg", wp_flag, wp_file, NULL
      };
      spawn_detached(feh_argv);
    }

    if(!first_iter && !proc_is_running("fcitx5")) {
      char *const super_argv[] = {
        (char *)"superctl", (char *)"start", (char *)"fcitx5", NULL
      };
      if(run_sync_quiet(super_argv) != 0) {
        char *const fcitx_argv[] = {
          (char *)"/usr/bin/bananarchy-fcitx5.sh", NULL
        };
        spawn_detached(fcitx_argv);
      }
    }
    first_iter = 0;

    child = fork();
    if(child == 0) {
      int fd;
      if(access("/tmp/bananarchy_ext_logging", F_OK) == 0) {
        fd = open("/tmp/dwm.log", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
      } else {
        fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
      }
      if(fd >= 0) {
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        if(fd > STDERR_FILENO)
          close(fd);
      }
      execlp("dwm", "dwm", (char *)NULL);
      _exit(127);
    }
    if(child > 0) {
      int st;
      pid_t w;
      dwm_pid = child;
      for(;;) {
        w = waitpid(-1, &st, 0);
        if(w == child)
          break;
        if(w < 0 && errno != EINTR)
          break;
      }
      dwm_pid = -1;
    }

    if(stop_requested || !session_pid_matches(pid_file) || proc_is_running("dwm"))
      return 0;

    {
      struct timespec req = { 0, 200000000L };
      nanosleep(&req, NULL);
    }
  }

  return 0;
}
