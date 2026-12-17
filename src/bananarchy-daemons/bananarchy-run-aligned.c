#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/* Wall-clock aligned periodic runner replacing sxmo_run_aligned.sh + sxmo_aligned_sleep. */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t stop_requested = 0;
static volatile sig_atomic_t realign_requested = 0;
static volatile pid_t active_child = -1;

static void handle_stop(int sig)
{
  pid_t child = active_child;
  (void)sig;
  stop_requested = 1;
  if(child > 0)
    kill(child, SIGTERM);
}

static void handle_realign(int sig)
{
  (void)sig;
  realign_requested = 1;
}

static void aligned_sleep(long interval)
{
  struct timespec now;
  struct timespec req;
  long long rem_ns;
  long long rem_s;

  if(clock_gettime(CLOCK_REALTIME, &now) < 0) {
    req.tv_sec = (time_t)interval;
    req.tv_nsec = 0;
  } else {
    rem_ns = 1000000000LL - (long long)now.tv_nsec;
    rem_s = (interval - 1LL) - ((long long)now.tv_sec % interval);
    if(rem_s < 0)
      rem_s += interval;
    if(rem_ns >= 1000000000LL) {
      rem_ns -= 1000000000LL;
      rem_s += 1LL;
    }
    req.tv_sec = (time_t)rem_s;
    req.tv_nsec = (long)rem_ns;
  }

  realign_requested = 0;
  while(!stop_requested) {
    if(nanosleep(&req, &req) == 0)
      break;
    if(realign_requested) {
      realign_requested = 0;
      break;
    }
    if(errno != EINTR)
      break;
  }
}

static int read_small_file(const char *path, char *buf, size_t len)
{
  FILE *f = fopen(path, "r");
  size_t n;
  if(!f)
    return 0;
  n = fread(buf, 1, len - 1, f);
  fclose(f);
  buf[n] = '\0';
  return n > 0;
}

/* Skip periodic background ticks while the device is dark or the flip is closed
 * so idle statusbar/helper forks do not wake APSS every minute in standby. */
static int should_skip_while_dark(void)
{
  const char *always = getenv("BANANARCHY_RUN_ALIGNED_ALWAYS");
  const char *lid_path = getenv("BANANARCHY_LID_STATE_PATH");
  const char *blp_path = getenv("BANANARCHY_BL_POWER_PATH");
  const char *br_path = getenv("BANANARCHY_BL_BRIGHTNESS_PATH");
  char buf[64];
  char *p;

  if(always && strcmp(always, "1") == 0)
    return 0;

  if(!lid_path || !lid_path[0])
    lid_path = "/run/bananarchy/lid-state";
  if(read_small_file(lid_path, buf, sizeof(buf))) {
    p = buf;
    while(*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
      p++;
    if(strncmp(p, "closed", 6) == 0)
      return 1;
  }

  if(!blp_path || !blp_path[0])
    blp_path = "/sys/class/backlight/backlight/bl_power";
  if(read_small_file(blp_path, buf, sizeof(buf))) {
    p = buf;
    while(*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
      p++;
    if(*p >= '1' && *p <= '9')
      return 1;
  }

  if(!br_path || !br_path[0])
    br_path = "/sys/class/backlight/backlight/brightness";
  if(read_small_file(br_path, buf, sizeof(buf))) {
    char *end = NULL;
    long v;
    p = buf;
    while(*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
      p++;
    if(*p != '\0') {
      v = strtol(p, &end, 10);
      if(end != p && v <= 0)
        return 1;
    }
  }

  return 0;
}

int main(int argc, char **argv)
{
  struct sigaction sa;
  char *endptr = NULL;
  long interval;
  int first_run = 1;

  if(argc < 3) {
    fprintf(stderr, "Usage: %s <interval_sec> <cmd> [args...]\n", argv[0]);
    return 1;
  }

  interval = strtol(argv[1], &endptr, 10);
  if(!endptr || *endptr != '\0' || interval <= 0) {
    fprintf(stderr, "%s: invalid interval '%s'\n", argv[0], argv[1]);
    return 1;
  }

  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = handle_stop;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
  sa.sa_handler = handle_realign;
  sigaction(SIGUSR1, &sa, NULL);

  while(!stop_requested) {
    if(first_run || !should_skip_while_dark()) {
      pid_t pid = fork();
      if(pid == 0) {
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        sa.sa_handler = SIG_DFL;
        sa.sa_flags = 0;
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGUSR1, &sa, NULL);
        execvp(argv[2], &argv[2]);
        _exit(127);
      }
      if(pid > 0) {
        int status;
        active_child = pid;
        while(waitpid(pid, &status, 0) < 0) {
          if(errno != EINTR)
            break;
        }
        active_child = -1;
      }
    }
    first_run = 0;
    if(stop_requested)
      break;
    aligned_sleep(interval);
  }

  return 0;
}
