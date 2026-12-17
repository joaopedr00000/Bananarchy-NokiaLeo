/* Shared helpers for the compiled Bananarchy idle daemons. */
#ifndef BANANARCHY_DAEMONS_COMMON_H
#define BANANARCHY_DAEMONS_COMMON_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <signal.h>
#include <sys/time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define WATCH_MAX 32
#define SESSION_UID 10000
#define SESSION_GID 10000
#define BA_UNUSED __attribute__((unused))

#define EV_KEY 0x01
#define EV_SW 0x05
#define KEY_MAX 0x2ff
#define SW_LID 0x00
#define SW_HEADPHONE_INSERT 0x02
#define SW_MICROPHONE_INSERT 0x04
#define SW_KEYPAD_SLIDE 0x0a
#define SW_MAX 0x0f
#define KEY_VOLUMEDOWN 114
#define KEY_VOLUMEUP 115
#ifndef KEY_POWER
#define KEY_POWER 116
#endif
#ifndef KEY_CAMERA
#define KEY_CAMERA 212
#endif
#define BA_IOC(dir, type, nr, size) \
  (((unsigned int)(dir) << 30) | ((unsigned int)(type) << 8) | \
   ((unsigned int)(nr) << 0) | ((unsigned int)(size) << 16))
#define BA_EVIOCGBIT(ev, len) \
  BA_IOC(2U, 'E', 0x20U + (unsigned int)(ev), (unsigned int)(len))
#define BA_EVIOCGSW(len) \
  BA_IOC(2U, 'E', 0x1bU, (unsigned int)(len))

/* Match the kernel evdev record layout (__kernel_ulong_t sec/usec), not musl
 * time64 struct timeval: on 32-bit armv7 musl, struct timeval is 16 bytes
 * while the kernel writes 8-byte sec/usec (16-byte input_event total). */
struct input_event {
  unsigned long tv_sec;
  unsigned long tv_usec;
  uint16_t type;
  uint16_t code;
  int32_t value;
};

typedef char ba_input_event_abi[
  (sizeof(struct input_event) == 2 * sizeof(unsigned long) + 8) ? 1 : -1];

enum watch_filter {
  WATCH_ALL = 0,
  WATCH_SWITCHES,
  WATCH_VOLUME_KEYS,
};

struct watch_dev {
  int fd;
  ino_t ino;
  char path[64];
};

struct watch_list {
  struct watch_dev devs[WATCH_MAX];
  int count;
};

static BA_UNUSED void safe_copy(char *dst, size_t len, const char *src)
{
  size_t n;
  if(len == 0)
    return;
  n = strlen(src);
  if(n >= len)
    n = len - 1;
  memcpy(dst, src, n);
  dst[n] = '\0';
}

static BA_UNUSED int write_text_file(const char *path, const char *value)
{
  int fd = open(path, O_WRONLY | O_CLOEXEC);
  if(fd < 0)
    return -1;
  if(write(fd, value, strlen(value)) < 0) {
    close(fd);
    return -1;
  }
  close(fd);
  return 0;
}

static BA_UNUSED int lock_singleton(const char *path)
{
  int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0644);
  if(fd < 0)
    return -1;
  if(flock(fd, LOCK_EX | LOCK_NB) < 0) {
    close(fd);
    return -1;
  }
  return fd;
}

static BA_UNUSED void reap_children(int sig)
{
  int saved = errno;
  (void)sig;
  while(waitpid(-1, NULL, WNOHANG) > 0) {
  }
  errno = saved;
}

static BA_UNUSED void install_reaper(void)
{
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = reap_children;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_NOCLDSTOP | SA_RESTART;
  sigaction(SIGCHLD, &sa, NULL);
}

static BA_UNUSED void daemon_spawn_env(char *const argv[], char *const envp[])
{
  pid_t pid = fork();
  if(pid < 0)
    return;
  if(pid > 0)
    return;
  int nullfd = open("/dev/null", O_RDWR);
  if(nullfd >= 0) {
    dup2(nullfd, STDIN_FILENO);
    dup2(nullfd, STDOUT_FILENO);
    dup2(nullfd, STDERR_FILENO);
    if(nullfd > STDERR_FILENO)
      close(nullfd);
  }
  if(setgid(SESSION_GID) == 0 && setuid(SESSION_UID) == 0)
    execve(argv[0], argv, envp);
  _exit(127);
}

static BA_UNUSED void drop_device(struct watch_list *list, int fd)
{
  int i;
  for(i = 0; i < list->count; i++) {
    if(list->devs[i].fd != fd)
      continue;
    close(list->devs[i].fd);
    memmove(&list->devs[i], &list->devs[i + 1],
            sizeof(list->devs[0]) * (size_t)(list->count - i - 1));
    list->count--;
    return;
  }
}

static BA_UNUSED int device_has_code(int fd, unsigned int ev, unsigned int code)
{
  unsigned char bits[(KEY_MAX + 7) / 8 + 1];
  memset(bits, 0, sizeof(bits));
  if(ioctl(fd, BA_EVIOCGBIT(ev, sizeof(bits)), bits) < 0)
    return 0;
  if(code >= sizeof(bits) * 8)
    return 0;
  return (bits[code / 8] & (1u << (code % 8))) != 0;
}

static BA_UNUSED int wanted_device(int fd, enum watch_filter filter)
{
  const char *glob_override = getenv("BANANARCHY_INPUT_GLOB");
  if(glob_override && *glob_override)
    return 1;
  if(filter == WATCH_ALL)
    return 1;
  if(filter == WATCH_SWITCHES) {
    return device_has_code(fd, EV_SW, SW_LID) ||
           device_has_code(fd, EV_SW, SW_KEYPAD_SLIDE);
  }
  /* The End/Power key lives on a KEY_POWER-only device (pm8941_pwrkey) and
   * the left-side button on 2720 Flip emits KEY_CAMERA on the matrix keypad,
   * so watch both alongside the volume keys. */
  return device_has_code(fd, EV_KEY, KEY_VOLUMEUP) ||
         device_has_code(fd, EV_KEY, KEY_VOLUMEDOWN) ||
         device_has_code(fd, EV_KEY, KEY_POWER) ||
         device_has_code(fd, EV_KEY, KEY_CAMERA);
}

static BA_UNUSED void prune_devices(struct watch_list *list)
{
  int i;
  for(i = list->count - 1; i >= 0; i--) {
    struct stat st;
    if(stat(list->devs[i].path, &st) == 0 && st.st_ino == list->devs[i].ino)
      continue;
    drop_device(list, list->devs[i].fd);
  }
}

static BA_UNUSED void scan_devices(struct watch_list *list, enum watch_filter filter)
{
  const char *pattern = getenv("BANANARCHY_INPUT_GLOB");
  glob_t gl;
  size_t i;
  prune_devices(list);
  if(!pattern || !*pattern)
    pattern = "/dev/input/event*";
  if(glob(pattern, 0, NULL, &gl) != 0)
    return;
  for(i = 0; i < gl.gl_pathc && list->count < WATCH_MAX; i++) {
    const char *path = gl.gl_pathv[i];
    struct stat st;
    int j;
    int fd;
    int seen = 0;
    if(stat(path, &st) < 0)
      continue;
    for(j = 0; j < list->count; j++) {
      if(list->devs[j].ino == st.st_ino) {
        seen = 1;
        break;
      }
    }
    if(seen)
      continue;
    fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if(fd < 0)
      continue;
    if(!wanted_device(fd, filter)) {
      close(fd);
      continue;
    }
    list->devs[list->count].fd = fd;
    list->devs[list->count].ino = st.st_ino;
    strncpy(list->devs[list->count].path, path,
            sizeof(list->devs[list->count].path) - 1);
    list->devs[list->count].path[sizeof(list->devs[0].path) - 1] = '\0';
    list->count++;
  }
  globfree(&gl);
}

static BA_UNUSED int open_input_inotify(void)
{
  const char *override = getenv("BANANARCHY_INPUT_GLOB");
  int fd;
  if(override && *override)
    return -1;
  fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if(fd < 0)
    return -1;
  if(inotify_add_watch(fd, "/dev/input",
                       IN_CREATE | IN_DELETE | IN_ATTRIB | IN_MOVED_TO) < 0) {
    close(fd);
    return -1;
  }
  return fd;
}

static BA_UNUSED int drain_inotify(int fd)
{
  char buf[512];
  int got = 0;
  if(fd < 0)
    return 0;
  while(read(fd, buf, sizeof(buf)) > 0)
    got = 1;
  return got;
}

static BA_UNUSED int is_non_flip_profile(void)
{
  const char *override = getenv("BANANARCHY_LID_PROFILE");
  const char *path = (override && *override) ? override :
                     "/usr/share/bananarchy/lid-profile";
  FILE *handle = fopen(path, "r");
  char buf[32] = "";
  if(!handle)
    return 0;
  if(!fgets(buf, sizeof(buf), handle))
    buf[0] = '\0';
  fclose(handle);
  buf[strcspn(buf, " \t\r\n")] = '\0';
  return buf[0] != '\0' && strcmp(buf, "flip") != 0;
}

static BA_UNUSED long long now_ms(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static BA_UNUSED int read_first_line(const char *path, char *buf, size_t len)
{
  FILE *f;
  size_t n;
  if(!buf || len == 0)
    return -1;
  buf[0] = '\0';
  f = fopen(path, "r");
  if(!f)
    return -1;
  if(!fgets(buf, (int)len, f)) {
    fclose(f);
    buf[0] = '\0';
    return -1;
  }
  fclose(f);
  n = strlen(buf);
  while(n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
    buf[--n] = '\0';
  return 0;
}

static BA_UNUSED pid_t spawn_async_cmd(char *const argv[])
{
  pid_t pid = fork();
  int nullfd;
  if(pid != 0)
    return pid;
  nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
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

/* Force musl/glibc to reload timezone rules when /etc/localtime or /etc/timezone changes. */
static BA_UNUSED void ba_refresh_tz(void)
{
  const char *lt_env = getenv("BANANARCHY_TZ_LOCALTIME");
  const char *tf_env = getenv("BANANARCHY_TZ_FILE");
  const char *lt_path = (lt_env && *lt_env) ? lt_env : "/etc/localtime";
  const char *tf_path = (tf_env && *tf_env) ? tf_env : "/etc/timezone";
  struct stat st;
  struct stat lst;
  struct stat tf_st;
  char linkbuf[512];
  char tf_buf[128];
  ssize_t linklen;
  int have_lt;
  int have_lst;
  int have_tf;
  int tf_is_tzif = 0;
  char sig[1024];
  static char last_sig[1024];
  static int tz_toggle = 0;

  memset(&st, 0, sizeof(st));
  memset(&lst, 0, sizeof(lst));
  memset(&tf_st, 0, sizeof(tf_st));
  linkbuf[0] = '\0';
  tf_buf[0] = '\0';

  have_lt = (stat(lt_path, &st) == 0);
  have_lst = (lstat(lt_path, &lst) == 0);
  linklen = readlink(lt_path, linkbuf, sizeof(linkbuf) - 1);
  if (linklen >= 0) {
    linkbuf[linklen] = '\0';
  } else {
    linkbuf[0] = '\0';
  }

  have_tf = (stat(tf_path, &tf_st) == 0);
  if (have_tf) {
    int fd = open(tf_path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
      ssize_t n = read(fd, tf_buf, sizeof(tf_buf) - 1);
      close(fd);
      if (n >= 4 && memcmp(tf_buf, "TZif", 4) == 0) {
        tf_is_tzif = 1;
        tf_buf[0] = '\0';
      } else if (n > 0) {
        size_t len = (size_t)n;
        tf_buf[len] = '\0';
        while (len > 0 && (tf_buf[len - 1] == '\n' || tf_buf[len - 1] == '\r' ||
                           tf_buf[len - 1] == ' ' || tf_buf[len - 1] == '\t')) {
          tf_buf[--len] = '\0';
        }
      }
    }
  }

  /* Avoid clearing cached timezone if setup-timezone is mid-rm/ln. */
  if (!have_lt && !have_tf && last_sig[0] != '\0')
    return;

  snprintf(sig, sizeof(sig),
           "%d|%d|%s|%llu|%lld|%ld|%llu|%llu|%lld|%ld|%llu|%d|%d|%s|%lld|%ld|%llu",
           have_lt, have_lst, linkbuf,
           (unsigned long long)st.st_ino, (long long)st.st_mtime,
           (long)st.st_mtim.tv_nsec, (unsigned long long)st.st_size,
           (unsigned long long)lst.st_ino, (long long)lst.st_mtime,
           (long)lst.st_mtim.tv_nsec,
           (unsigned long long)tf_st.st_size, have_tf, tf_is_tzif, tf_buf,
           (long long)tf_st.st_mtime, (long)tf_st.st_mtim.tv_nsec,
           (unsigned long long)tf_st.st_ino);

  if (strcmp(sig, last_sig) == 0)
    return;
  snprintf(last_sig, sizeof(last_sig), "%s", sig);

  tz_toggle ^= 1;
  if ((!lt_env || !*lt_env) && tf_env && *tf_env && have_tf) {
    char tz_val[600];
    if (tf_is_tzif) {
      if (tf_path[0] == '/') {
        snprintf(tz_val, sizeof(tz_val), "%s%s", tz_toggle ? ":" : ":/.", tf_path);
      } else {
        snprintf(tz_val, sizeof(tz_val), "%s%s", tz_toggle ? ":" : ":./", tf_path);
      }
      setenv("TZ", tz_val, 1);
    } else if (tf_buf[0]) {
      setenv("TZ", tf_buf, 1);
    }
    tzset();
    return;
  }

  /* With a copied zoneinfo file, glibc can cache the reused inode even
   * when the pathname spelling changes. Prefer the explicit IANA name
   * written alongside the copy, if it resolves to a zoneinfo file. */
  if (have_lt && linklen < 0 && tf_buf[0] && tf_buf[0] != '/' &&
      !strstr(tf_buf, "..")) {
    char zone_path[256];
    snprintf(zone_path, sizeof(zone_path), "/usr/share/zoneinfo/%s", tf_buf);
    if (access(zone_path, R_OK) == 0) {
      setenv("TZ", tf_buf, 1);
      tzset();
      return;
    }
  }
  if (have_lt) {
    char tz_val[600];
    if (lt_path[0] == '/') {
      snprintf(tz_val, sizeof(tz_val), "%s%s", tz_toggle ? ":" : ":/.", lt_path);
    } else {
      snprintf(tz_val, sizeof(tz_val), "%s%s", tz_toggle ? ":" : ":./", lt_path);
    }
    setenv("TZ", tz_val, 1);
  } else if (tf_buf[0]) {
    setenv("TZ", tf_buf, 1);
  }
  tzset();
}

#define BA_AUDIO_ACTIVE_PIDFILE "/tmp/bananarchy_music_playing.pid"

static BA_UNUSED int ba_pid_is_alive_non_zombie(pid_t pid)
{
  char proc_path[64];
  char buf[512];
  int fd;
  ssize_t n;
  char *rparen;

  if(pid <= 1 || kill(pid, 0) != 0)
    return 0;
  snprintf(proc_path, sizeof(proc_path), "/proc/%ld/stat", (long)pid);
  fd = open(proc_path, O_RDONLY | O_CLOEXEC);
  if(fd < 0)
    return 0;
  n = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  if(n <= 0)
    return 0;
  buf[n] = '\0';
  rparen = strrchr(buf, ')');
  if(rparen && rparen[1] == ' ' && (rparen[2] == 'Z' || rparen[2] == 'X'))
    return 0;
  return 1;
}

static BA_UNUSED int ba_pidfile_active(const char *path)
{
  char buf[64];
  char *end = NULL;
  long val;

  if(!path || !*path)
    return 0;
  if(read_first_line(path, buf, sizeof(buf)) < 0 || !buf[0])
    return 0;
  errno = 0;
  val = strtol(buf, &end, 10);
  if(errno != 0 || end == buf || val <= 1)
    return 0;
  return ba_pid_is_alive_non_zombie((pid_t)val);
}

static BA_UNUSED int ba_alsa_playback_running(const char *asound_dir)
{
  char pattern[512];
  glob_t gl;
  size_t i;
  int active = 0;

  if(!asound_dir || !*asound_dir)
    return 0;
  if(snprintf(pattern, sizeof(pattern), "%s/card*/pcm*p/sub*/status",
              asound_dir) >= (int)sizeof(pattern))
    return 0;
  if(glob(pattern, 0, NULL, &gl) != 0)
    return 0;
  for(i = 0; i < gl.gl_pathc; i++) {
    int fd = open(gl.gl_pathv[i], O_RDONLY | O_CLOEXEC);
    char buf[256];
    ssize_t n;
    if(fd < 0)
      continue;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if(n <= 0)
      continue;
    buf[n] = '\0';
    if(strstr(buf, "state: RUNNING") || strstr(buf, "state: DRAINING")) {
      active = 1;
      break;
    }
  }
  globfree(&gl);
  return active;
}

static BA_UNUSED int ba_audio_playback_active(int host_test_mode)
{
  const char *pid_env = getenv("BANANARCHY_AUDIO_ACTIVE_PIDFILE");
  const char *alsa_env = getenv("BANANARCHY_ASOUND_DIR");
  const char *pid_path = (pid_env && *pid_env) ? pid_env
                         : (host_test_mode ? NULL : BA_AUDIO_ACTIVE_PIDFILE);
  const char *alsa_dir = (alsa_env && *alsa_env) ? alsa_env
                         : (host_test_mode ? NULL : "/proc/asound");
  return ba_pidfile_active(pid_path) || ba_alsa_playback_running(alsa_dir);
}

#endif
