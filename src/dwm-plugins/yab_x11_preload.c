// SPDX-License-Identifier: GPL-2.0-only
// LD_PRELOAD shim for /usr/bin/yabasic X11 graphics windows (`open window`).
// 1. Centers non-override windows <= 240x296 below the 24px dwm status bar.
// 2. Isolates the forked Expose redraw-coprocess onto its own X11 Display*
//    connection and GC so it cannot share the parent socket or overwrite the
//    parent's event_mask to ExposureMask while discarding KeyPress events.
// 3. Upgrades XSelectInput(dpy, g_win, 0) in the parent to KeyPressMask |
//    ButtonPressMask | ButtonReleaseMask so the first inkey$ never deadlocks.
// 4. Translates Nokia keypad hardware keycodes (Left/Right softkeys, Call,
//    Power/End) in XCheckWindowEvent so Yabasic's win_inkey() returns
//    f1 / esc / enter cleanly.

#define _GNU_SOURCE

#include <X11/XF86keysym.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#ifndef _EVDEVK
#define _EVDEVK(_v) (0x10081000UL + (_v))
#endif
#include <dlfcn.h>
#include <sys/types.h>
#include <unistd.h>

static pid_t g_owner_pid = 0;
static Window g_win = None;
static Display* g_child_dpy = NULL;
static GC g_child_gc = NULL;

static int is_child_proc(void) {
  return g_owner_pid > 0 && getpid() != g_owner_pid;
}

static Display* ensure_child_display(Display* orig_dpy) {
  if (!g_child_dpy) {
    const char* ds = (orig_dpy && DisplayString(orig_dpy))
                         ? DisplayString(orig_dpy)
                         : NULL;
    g_child_dpy = XOpenDisplay(ds);
  }
  if (g_child_dpy && g_win != None && !g_child_gc) {
    g_child_gc = XCreateGC(g_child_dpy, g_win, 0, NULL);
  }
  return g_child_dpy ? g_child_dpy : orig_dpy;
}

Window XCreateWindow(Display* display, Window parent, int x, int y,
                     unsigned int width, unsigned int height,
                     unsigned int border_width, int depth, unsigned int clazz,
                     Visual* visual, unsigned long valuemask,
                     XSetWindowAttributes* attributes) {
  typedef Window (*OrigFn)(Display*, Window, int, int, unsigned int,
                           unsigned int, unsigned int, int, unsigned int,
                           Visual*, unsigned long, XSetWindowAttributes*);
  static OrigFn orig = NULL;
  if (!orig) orig = (OrigFn)dlsym(RTLD_NEXT, "XCreateWindow");
  if (!orig) return None;

  int ov = (attributes && (valuemask & CWOverrideRedirect) &&
            attributes->override_redirect);
  if (display && !ov && parent == DefaultRootWindow(display) &&
      x == 0 && y == 0 && width > 0 && height > 0 &&
      width <= 240 && height <= 296) {
    x = (240 - (int)width) / 2;
    y = 24 + (296 - (int)height) / 2;
  }

  Window w = orig(display, parent, x, y, width, height, border_width, depth,
                  clazz, visual, valuemask, attributes);
  if (w != None && display && !ov && parent == DefaultRootWindow(display)) {
    g_owner_pid = getpid();
    g_win = w;
  }
  return w;
}

int XSelectInput(Display* display, Window w, long event_mask) {
  typedef int (*OrigFn)(Display*, Window, long);
  static OrigFn orig = NULL;
  if (!orig) orig = (OrigFn)dlsym(RTLD_NEXT, "XSelectInput");
  if (!orig) return 0;

  if (is_child_proc()) {
    Display* cd = ensure_child_display(display);
    return orig(cd, w, event_mask);
  }
  if (w == g_win && g_win != None && event_mask == 0) {
    int rc = orig(display, w, KeyPressMask | ButtonPressMask | ButtonReleaseMask);
    XFlush(display);
    return rc;
  }
  return orig(display, w, event_mask);
}

int XNextEvent(Display* display, XEvent* event_return) {
  typedef int (*OrigFn)(Display*, XEvent*);
  static OrigFn orig = NULL;
  if (!orig) orig = (OrigFn)dlsym(RTLD_NEXT, "XNextEvent");
  if (!orig) return 0;

  if (is_child_proc()) {
    return orig(ensure_child_display(display), event_return);
  }
  return orig(display, event_return);
}

Status XGetGCValues(Display* display, GC gc, unsigned long valuemask,
                    XGCValues* values_return) {
  typedef Status (*OrigFn)(Display*, GC, unsigned long, XGCValues*);
  static OrigFn orig = NULL;
  if (!orig) orig = (OrigFn)dlsym(RTLD_NEXT, "XGetGCValues");
  if (!orig) return 0;
  return orig(display, gc, valuemask, values_return);
}

XImage* XGetImage(Display* display, Drawable d, int x, int y,
                  unsigned int width, unsigned int height,
                  unsigned long plane_mask, int format) {
  typedef XImage* (*OrigFn)(Display*, Drawable, int, int, unsigned int,
                            unsigned int, unsigned long, int);
  static OrigFn orig = NULL;
  if (!orig) orig = (OrigFn)dlsym(RTLD_NEXT, "XGetImage");
  if (!orig) return NULL;

  if (is_child_proc()) {
    return orig(ensure_child_display(display), d, x, y, width, height,
                plane_mask, format);
  }
  return orig(display, d, x, y, width, height, plane_mask, format);
}

int XPutImage(Display* display, Drawable d, GC gc, XImage* image,
              int src_x, int src_y, int dest_x, int dest_y,
              unsigned int width, unsigned int height) {
  typedef int (*OrigFn)(Display*, Drawable, GC, XImage*, int, int, int, int,
                        unsigned int, unsigned int);
  static OrigFn orig = NULL;
  if (!orig) orig = (OrigFn)dlsym(RTLD_NEXT, "XPutImage");
  if (!orig) return 0;

  if (is_child_proc()) {
    Display* cd = ensure_child_display(display);
    int rc = orig(cd, d, g_child_gc ? g_child_gc : gc, image, src_x, src_y,
                  dest_x, dest_y, width, height);
    XFlush(cd);
    return rc;
  }
  return orig(display, d, gc, image, src_x, src_y, dest_x, dest_y, width,
              height);
}

Bool XCheckWindowEvent(Display* display, Window w, long event_mask,
                       XEvent* event_return) {
  typedef Bool (*OrigFn)(Display*, Window, long, XEvent*);
  static OrigFn orig = NULL;
  if (!orig) orig = (OrigFn)dlsym(RTLD_NEXT, "XCheckWindowEvent");
  if (!orig) return False;

  if (is_child_proc()) {
    return orig(ensure_child_display(display), w, event_mask, event_return);
  }

  Bool ok = orig(display, w, event_mask, event_return);
  if (ok && event_return && event_return->type == KeyPress) {
    unsigned int kc = event_return->xkey.keycode;
    KeySym ks = XLookupKeysym(&event_return->xkey, 0);
    KeySym target = NoSymbol;
    if (kc == 135 || ks == XK_Menu || ks == XK_Super_L ||
        ks == (KeySym)XF86XK_KbdLcdMenu1) {
      target = XK_F1;
    } else if (kc == 166 || kc == 124 || ks == (KeySym)XF86XK_Back ||
               ks == (KeySym)XF86XK_KbdLcdMenu2 ||
               ks == (KeySym)XF86XK_PowerOff ||
               ks == (KeySym)XF86XK_HangupPhone) {
      target = XK_Escape;
    } else if (kc == 177 || kc == 239 || kc == 172 ||
               ks == (KeySym)XF86XK_PickupPhone ||
               ks == (KeySym)XF86XK_Send ||
               ks == (KeySym)XF86XK_Phone || ks == XK_F3) {
      target = XK_Return;
    }
    if (target != NoSymbol) {
      KeyCode mapped = XKeysymToKeycode(display, target);
      if (mapped != 0) event_return->xkey.keycode = mapped;
    }
  }
  return ok;
}

int XDestroyWindow(Display* display, Window w) {
  typedef int (*OrigFn)(Display*, Window);
  static OrigFn orig = NULL;
  if (!orig) orig = (OrigFn)dlsym(RTLD_NEXT, "XDestroyWindow");
  if (!orig) return 0;

  if (!is_child_proc() && w == g_win) {
    g_win = None;
  }
  return orig(display, w);
}
