#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/* Compiled side-volume-key reader for nokia-beatles. No Python in the idle path. */
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "common.h"

#define VOLUME_LOCK "/run/bananarchy-volume-keys.lock"
#define LID_STATE_FILE "/run/bananarchy/lid-state"
#define LID_CLIENT_SOCKET "/run/bananarchy/volume-lid-client.sock"
#define COVER_SOCKET "/run/bananarchy/cover.sock"

#ifndef EV_KEY
#define EV_KEY 0x01
#endif
#ifndef KEY_VOLUMEDOWN
#define KEY_VOLUMEDOWN 114
#endif
#ifndef KEY_VOLUMEUP
#define KEY_VOLUMEUP 115
#endif

#ifndef KEY_POWER
#define KEY_POWER 116
#endif
#ifndef KEY_CAMERA
#define KEY_CAMERA 212
#endif

static char *const session_env[] = {
  (char *)"PATH=/home/user/.local/bin:/home/user/.config/sxmo/hooks:/usr/share/sxmo/default_hooks:/usr/local/bin:/usr/bin:/bin:/sbin:/usr/sbin",
  (char *)"HOME=/home/user",
  (char *)"USER=user",
  (char *)"DISPLAY=:0",
  (char *)"XDG_RUNTIME_DIR=/run/user/10000",
  (char *)"SHELL=/bin/sh",
  NULL
};

static const char *lid_state_path(void)
{
  const char *override = getenv("BANANARCHY_LID_STATE");
  return (override && *override) ? override : LID_STATE_FILE;
}

static const char *cover_socket_path(void)
{
  const char *override = getenv("BANANARCHY_COVER_SOCKET");
  return (override && *override) ? override : COVER_SOCKET;
}

static const char *client_socket_path(void)
{
  const char *override = getenv("BANANARCHY_VOLUME_CLIENT_SOCKET");
  return (override && *override) ? override : LID_CLIENT_SOCKET;
}

static int lid_is_closed(void)
{
  char buf[32] = "";
  FILE *handle = fopen(lid_state_path(), "r");
  if(!handle)
    return 0;
  if(!fgets(buf, sizeof(buf), handle))
    buf[0] = '\0';
  fclose(handle);
  return strncmp(buf, "closed", 6) == 0;
}

/* While the flip is closed the external side keys are cover-display wake
 * or incoming-call action buttons, not volume controls. The cover daemon is
 * a 0%-CPU datagram server; a failed send just means it is not running on this
 * target. */
static void cover_button(const char *cmd)
{
  const char *client_path = client_socket_path();
  const char *remote_path = cover_socket_path();
  const char *payload = (cmd && *cmd) ? cmd : "BUTTON\n";
  int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  struct sockaddr_un local;
  struct sockaddr_un remote;
  if(fd < 0)
    return;
  if(strcmp(client_path, LID_CLIENT_SOCKET) == 0)
    mkdir("/run/bananarchy", 0755);
  unlink(client_path);
  memset(&local, 0, sizeof(local));
  local.sun_family = AF_UNIX;
  snprintf(local.sun_path, sizeof(local.sun_path), "%s", client_path);
  if(bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0) {
    close(fd);
    return;
  }
  memset(&remote, 0, sizeof(remote));
  remote.sun_family = AF_UNIX;
  snprintf(remote.sun_path, sizeof(remote.sun_path), "%s", remote_path);
  sendto(fd, payload, strlen(payload), 0, (struct sockaddr *)&remote, sizeof(remote));
  close(fd);
  unlink(client_path);
}

static void apply_volume(const char *action)
{
  char *const argv[] = {
    (char *)"/usr/bin/sxmo_audio.sh", (char *)"vol", (char *)action,
    (char *)"5", NULL
  };
  daemon_spawn_env(argv, (char *const *)session_env);
}

static int stale_errno(int value)
{
  return value == ENODEV || value == EIO || value == EBADF ||
         value == EINVAL;
}

static void read_ready(struct watch_list *list, struct pollfd *fds, int nfds)
{
  int i;
  for(i = 0; i < nfds; i++) {
    struct input_event ev;
    ssize_t nread;
    if(fds[i].revents & (POLLHUP | POLLERR | POLLNVAL)) {
      drop_device(list, fds[i].fd);
      continue;
    }
    if(!(fds[i].revents & POLLIN))
      continue;
    while((nread = read(fds[i].fd, &ev, sizeof(ev))) == (ssize_t)sizeof(ev)) {
      if(ev.type != EV_KEY || ev.value != 1)
        continue;
      if(ev.code != KEY_VOLUMEUP && ev.code != KEY_VOLUMEDOWN &&
         ev.code != KEY_POWER && ev.code != KEY_CAMERA)
        continue;
      if(lid_is_closed()) {
        if(ev.code == KEY_VOLUMEUP)
          cover_button("BUTTON VOLUP\n");
        else if(ev.code == KEY_VOLUMEDOWN)
          cover_button("BUTTON VOLDOWN\n");
        else
          cover_button("BUTTON POWER\n");
        continue;
      }
      if(ev.code == KEY_VOLUMEUP)
        apply_volume("up");
      else if(ev.code == KEY_VOLUMEDOWN)
        apply_volume("down");
    }
    if(nread < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
       errno != EINTR) {
      if(stale_errno(errno))
        drop_device(list, fds[i].fd);
      else
        drop_device(list, fds[i].fd);
    }
  }
}

int main(void)
{
  const char *lock_override = getenv("BANANARCHY_VOLUME_LOCK");
  const char *glob_override = getenv("BANANARCHY_INPUT_GLOB");
  int has_glob_override = glob_override && *glob_override;
  int lock_fd;
  int inotify_fd;
  int need_scan = 1;
  struct watch_list list;
  long long last_scan = 0;
  if(is_non_flip_profile())
    return 0;
  lock_fd = lock_singleton(
    (lock_override && *lock_override) ? lock_override : VOLUME_LOCK);
  if(lock_fd < 0)
    return 1;
  install_reaper();
  memset(&list, 0, sizeof(list));
  inotify_fd = open_input_inotify();
  while(1) {
    long long now = now_ms();
    struct pollfd fds[WATCH_MAX + 1];
    int nfds = 0;
    int poll_nfds;
    int timeout_ms;
    int prev_count;
    int i;
    if(need_scan ||
       ((inotify_fd < 0 || list.count == 0) && now - last_scan >= 2000)) {
      scan_devices(&list, WATCH_VOLUME_KEYS);
      last_scan = now;
      need_scan = 0;
    }
    if(list.count == 0 && inotify_fd < 0) {
      poll(NULL, 0, 500);
      continue;
    }
    for(i = 0; i < list.count; i++) {
      fds[nfds].fd = list.devs[i].fd;
      fds[nfds].events = POLLIN;
      fds[nfds].revents = 0;
      nfds++;
    }
    poll_nfds = nfds;
    if(inotify_fd >= 0) {
      fds[poll_nfds].fd = inotify_fd;
      fds[poll_nfds].events = POLLIN;
      fds[poll_nfds].revents = 0;
      poll_nfds++;
    }
    if(list.count == 0)
      timeout_ms = 500;
    else if(has_glob_override || inotify_fd < 0)
      timeout_ms = 1000;
    else
      timeout_ms = -1;
    if(poll(fds, (nfds_t)poll_nfds, timeout_ms) < 0 && errno != EINTR) {
      for(i = list.count - 1; i >= 0; i--)
        drop_device(&list, list.devs[i].fd);
      need_scan = 1;
    }
    prev_count = list.count;
    if(nfds > 0)
      read_ready(&list, fds, nfds);
    if(list.count < prev_count)
      need_scan = 1;
    if(inotify_fd >= 0 && (fds[nfds].revents & POLLIN) &&
       drain_inotify(inotify_fd)) {
      need_scan = 1;
    }
  }
  return 0;
}
