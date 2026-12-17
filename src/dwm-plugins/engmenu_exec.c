// SPDX-License-Identifier: GPL-2.0-only
// Root privilege launcher for Bananarchy engineering menu items.

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
  if (access("/tmp/bananarchy_duress_mode", F_OK) == 0 ||
      access("/tmp/bananarchy_screen_locked", F_OK) == 0) {
    return 1;
  }

  uid_t caller = getuid();
  if (caller != 0) {
    struct passwd *pw = getpwnam("user");
    if (!pw || pw->pw_uid != caller) {
      return 1;
    }
  }

  if (argc < 3) {
    return 1;
  }

  if (setgid(0) != 0 || setuid(0) != 0) {
    return 1;
  }

  if (!getenv("DISPLAY")) {
    setenv("DISPLAY", ":0", 1);
  }
  if (!getenv("XAUTHORITY")) {
    setenv("XAUTHORITY", "/home/user/.Xauthority", 1);
  }
  setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);

  if (strcmp(argv[1], "--term") == 0) {
    if (argc < 4) {
      return 1;
    }
    const char *title = argv[2];
    const char *cmd = argv[3];
    execl("/usr/bin/st", "st", "-t", title, "-e", "/bin/sh", "-c", cmd,
          (char *)NULL);
    return 1;
  }

  if (strcmp(argv[1], "--exec") == 0) {
    const char *cmd = argv[2];
    execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
    return 1;
  }

  return 1;
}
