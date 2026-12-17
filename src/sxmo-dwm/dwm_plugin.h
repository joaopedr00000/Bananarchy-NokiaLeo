#ifndef DWM_PLUGIN_H
#define DWM_PLUGIN_H

#include <X11/Xlib.h>
#include <X11/keysym.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DWM_PLUGIN_API_VERSION 1

typedef struct DwmHostApi {
  int api_version;
  Display *dpy;
  Window root;
  int screen;
  int sw;
  int sh;
  int bh;
  int (*is_idle_desktop)(void);
  int (*is_phone_locked)(void);
  void (*spawn_command)(const char *const *argv);
  void (*spawn_plugin)(const char *plugin_name, const char *arg);
} DwmHostApi;

typedef struct DwmPlugin {
  int api_version;
  const char *name;
  const char *description;
  int (*init)(const DwmHostApi *host);
  void (*cleanup)(void);
  int (*on_softkey_chord)(const DwmHostApi *host);
  int (*on_idle_key)(const DwmHostApi *host, KeySym keysym, unsigned int keycode, unsigned int state);
  int (*on_global_key)(const DwmHostApi *host, KeySym keysym, unsigned int keycode, unsigned int state, int is_press);
  int (*run_main)(int argc, char **argv);
} DwmPlugin;

#define DWM_PLUGIN_ENTRY_SYMBOL "dwm_plugin_entry"

#ifdef __cplusplus
}
#endif

#endif /* DWM_PLUGIN_H */
