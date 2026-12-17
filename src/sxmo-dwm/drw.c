/* See LICENSE file for copyright and license details. */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fontconfig/fontconfig.h>
#include <X11/Xlib.h>
#include <X11/Xft/Xft.h>
#include <pango/pango.h>
#include <pango/pangoxft.h>

#include "drw.h"
#include "util.h"

#ifdef FC_COLOR
static void
drw_fc_substitute(FcPattern *pattern, gpointer data)
{
	(void)data;
	FcPatternDel(pattern, FC_COLOR);
	FcPatternAddBool(pattern, FC_COLOR, FcFalse);
}
#endif

static size_t
drw_sanitize_utf8(char *dst, size_t dst_sz, const char *src, size_t src_len)
{
	size_t i = 0, o = 0;

	if (!dst || dst_sz == 0)
		return 0;
	if (!src) {
		dst[0] = '\0';
		return 0;
	}
	while (i < src_len && o + 1 < dst_sz) {
		unsigned char c = (unsigned char)src[i];
		if (c == '\0')
			break;
		if (c < 0x80) {
			dst[o++] = (char)c;
			i++;
		} else if (c >= 0xC2 && c <= 0xDF) {
			if (i + 1 < src_len && ((unsigned char)src[i + 1] & 0xC0) == 0x80) {
				if (o + 2 >= dst_sz)
					break;
				dst[o++] = (char)c;
				dst[o++] = src[i + 1];
				i += 2;
			} else {
				dst[o++] = '?';
				i++;
			}
		} else if (c >= 0xE0 && c <= 0xEF) {
			if (i + 2 < src_len) {
				unsigned char c1 = (unsigned char)src[i + 1];
				unsigned char c2 = (unsigned char)src[i + 2];
				int ok = ((c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80);
				if (ok && c == 0xE0 && c1 < 0xA0) ok = 0;
				if (ok && c == 0xED && c1 > 0x9F) ok = 0;
				if (ok) {
					if (o + 3 >= dst_sz)
						break;
					dst[o++] = (char)c;
					dst[o++] = (char)c1;
					dst[o++] = (char)c2;
					i += 3;
					continue;
				}
			}
			dst[o++] = '?';
			i++;
		} else if (c >= 0xF0 && c <= 0xF4) {
			if (i + 3 < src_len) {
				unsigned char c1 = (unsigned char)src[i + 1];
				unsigned char c2 = (unsigned char)src[i + 2];
				unsigned char c3 = (unsigned char)src[i + 3];
				int ok = ((c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80 && (c3 & 0xC0) == 0x80);
				if (ok && c == 0xF0 && c1 < 0x90) ok = 0;
				if (ok && c == 0xF4 && c1 > 0x8F) ok = 0;
				if (ok) {
					if (o + 4 >= dst_sz)
						break;
					dst[o++] = (char)c;
					dst[o++] = (char)c1;
					dst[o++] = (char)c2;
					dst[o++] = (char)c3;
					i += 4;
					continue;
				}
			}
			dst[o++] = '?';
			i++;
		} else {
			dst[o++] = '?';
			i++;
		}
	}
	dst[o] = '\0';
	return o;
}

Drw *
drw_create(Display *dpy, int screen, Window root, unsigned int w, unsigned int h)
{
	Drw *drw = ecalloc(1, sizeof(Drw));

	drw->dpy = dpy;
	drw->screen = screen;
	drw->root = root;
	drw->w = w;
	drw->h = h;
	drw->drawable = XCreatePixmap(dpy, root, w, h, DefaultDepth(dpy, screen));
	drw->gc = XCreateGC(dpy, root, 0, NULL);
	XSetLineAttributes(dpy, drw->gc, 1, LineSolid, CapButt, JoinMiter);

	return drw;
}

void
drw_resize(Drw *drw, unsigned int w, unsigned int h)
{
	if (!drw)
		return;

	drw->w = w;
	drw->h = h;
	if (drw->drawable)
		XFreePixmap(drw->dpy, drw->drawable);
	drw->drawable = XCreatePixmap(drw->dpy, drw->root, w, h, DefaultDepth(drw->dpy, drw->screen));
}

void
drw_free(Drw *drw)
{
	XFreePixmap(drw->dpy, drw->drawable);
	XFreeGC(drw->dpy, drw->gc);
	drw_font_free(drw->font);
	free(drw);
}

/* This function is an implementation detail. Library users should use
 * drw_font_create instead.
 */
static Fnt *
xfont_create(Drw *drw, const char *fontname)
{
	Fnt *font;
	PangoFontMap *fontmap;
	PangoContext *context;
	PangoFontDescription *desc;
	PangoFontMetrics *metrics;

	if (!fontname) {
		die("no font specified.");
	}

	font = ecalloc(1, sizeof(Fnt));
	font->dpy = drw->dpy;

	fontmap = pango_xft_get_font_map(drw->dpy, drw->screen);
#ifdef FC_COLOR
#if PANGO_VERSION_CHECK(1, 48, 0)
	pango_fc_font_map_set_default_substitute(PANGO_FC_FONT_MAP(fontmap),
	                                         drw_fc_substitute, NULL, NULL);
#else
	pango_xft_set_default_substitute(drw->dpy, drw->screen,
	                                 drw_fc_substitute, NULL, NULL);
#endif
#endif
	context = pango_font_map_create_context(fontmap);
	desc = pango_font_description_from_string(fontname);
	font->layout = pango_layout_new(context);
	pango_layout_set_font_description(font->layout, desc);

	metrics = pango_context_get_metrics(context, desc, NULL);
	font->h = pango_font_metrics_get_height(metrics) / PANGO_SCALE;

	pango_font_metrics_unref(metrics);
	pango_font_description_free(desc);
	g_object_unref(context);

	return font;
}

static void
xfont_free(Fnt *font)
{
	if (!font)
		return;
	if (font->layout)
		g_object_unref(font->layout);
	free(font);
}

Fnt*
drw_font_create(Drw* drw, const char font[])
{
	Fnt *fnt = NULL;

	if (!drw || !font)
		return NULL;

	fnt = xfont_create(drw, font);

	return (drw->font = fnt);
}

void
drw_font_free(Fnt *font)
{
	if (font) {
		xfont_free(font);
	}
}

void
drw_clr_create(Drw *drw, Clr *dest, const char *clrname)
{
	if (!drw || !dest || !clrname)
		return;

	if (!XftColorAllocName(drw->dpy, DefaultVisual(drw->dpy, drw->screen),
	                       DefaultColormap(drw->dpy, drw->screen),
	                       clrname, dest))
		die("error, cannot allocate color '%s'", clrname);
}

/* Wrapper to create color schemes. The caller has to call free(3) on the
 * returned color scheme when done using it. */
Clr *
drw_scm_create(Drw *drw, const char *clrnames[], size_t clrcount)
{
	size_t i;
	Clr *ret;

	/* need at least two colors for a scheme */
	if (!drw || !clrnames || clrcount < 2 || !(ret = ecalloc(clrcount, sizeof(XftColor))))
		return NULL;

	for (i = 0; i < clrcount; i++)
		drw_clr_create(drw, &ret[i], clrnames[i]);
	return ret;
}

void
drw_setscheme(Drw *drw, Clr *scm)
{
	if (drw)
		drw->scheme = scm;
}

void
drw_set_locale(Drw *drw, int rtl, const char *lang)
{
	if (!drw || !drw->font || !drw->font->layout)
		return;
	PangoContext *ctx = pango_layout_get_context(drw->font->layout);
	if (ctx) {
		pango_context_set_base_dir(
		    ctx, rtl ? PANGO_DIRECTION_RTL : PANGO_DIRECTION_LTR);
		pango_context_set_language(
		    ctx, (lang && lang[0]) ? pango_language_from_string(lang) : NULL);
	}
	pango_layout_set_auto_dir(drw->font->layout, TRUE);
	pango_layout_context_changed(drw->font->layout);
}

void
drw_rect(Drw *drw, int x, int y, unsigned int w, unsigned int h, int filled, int invert)
{
	if (!drw || !drw->scheme)
		return;
	XSetForeground(drw->dpy, drw->gc, invert ? drw->scheme[ColBg].pixel : drw->scheme[ColFg].pixel);
	if (filled)
		XFillRectangle(drw->dpy, drw->drawable, drw->gc, x, y, w, h);
	else
		XDrawRectangle(drw->dpy, drw->drawable, drw->gc, x, y, w - 1, h - 1);
}

int
drw_text(Drw *drw, int x, int y, unsigned int w, unsigned int h, unsigned int lpad, const char *text, int invert, Bool markup)
{
	char buf[1024];
	int orig_x = x;
	unsigned int orig_w = w;
	int ty;
	unsigned int ew = 0, eh = 0;
	XftDraw *d = NULL;
	size_t slen;

	int render = x || y || w || h;

	if (!drw || (render && !drw->scheme) || !text || !drw->font)
		return 0;

	if (!render) {
		w = ~0U;
	} else {
		XSetForeground(drw->dpy, drw->gc, drw->scheme[invert ? ColFg : ColBg].pixel);
		XFillRectangle(drw->dpy, drw->drawable, drw->gc, x, y, w, h);
		d = XftDrawCreate(drw->dpy, drw->drawable,
		                  DefaultVisual(drw->dpy, drw->screen),
		                  DefaultColormap(drw->dpy, drw->screen));
		x += (int)lpad;
		w = (w > lpad) ? (w - lpad) : 0;
	}

	slen = drw_sanitize_utf8(buf, sizeof(buf), text, strlen(text));

	if (slen > 0 && w > 0) {
		if (!render) {
			drw_font_getexts(drw->font, buf, (unsigned int)slen, &ew, &eh, markup);
			x += (int)ew;
		} else if (d) {
			PangoLayout *layout = drw->font->layout;
			PangoRectangle r;
			int max_w = (w > (unsigned int)(INT_MAX / PANGO_SCALE))
			              ? (INT_MAX / PANGO_SCALE) : (int)w;
			pango_layout_set_single_paragraph_mode(layout, TRUE);
			pango_layout_set_width(layout, max_w * PANGO_SCALE);
			pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
			if (markup)
				pango_layout_set_markup(layout, buf, (int)slen);
			else
				pango_layout_set_text(layout, buf, (int)slen);
			pango_layout_get_extents(layout, NULL, &r);
			ew = (unsigned int)((r.width + PANGO_SCALE - 1) / PANGO_SCALE);
			eh = (unsigned int)((r.height + PANGO_SCALE - 1) / PANGO_SCALE);
			if (eh == 0)
				eh = drw->font->h;
			if (ew <= w || w >= 12) {
				ty = y + (int)(h - eh) / 2;
				if (ty < y)
					ty = y;
				pango_xft_render_layout(d, &drw->scheme[invert ? ColBg : ColFg],
				                        layout, x * PANGO_SCALE, ty * PANGO_SCALE);
			}
			pango_layout_set_width(layout, -1);
			pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
			pango_layout_set_single_paragraph_mode(layout, FALSE);
			if (markup)
				pango_layout_set_attributes(layout, NULL);
			x += (int)ew;
		}
	}

	if (d)
		XftDrawDestroy(d);

	return render ? (orig_x + (int)orig_w) : x;
}

void
drw_map(Drw *drw, Window win, int x, int y, unsigned int w, unsigned int h)
{
	if (!drw)
		return;

	XCopyArea(drw->dpy, drw->drawable, win, drw->gc, x, y, w, h, x, y);
	XSync(drw->dpy, False);
}

unsigned int
drw_font_getwidth(Drw *drw, const char *text, Bool markup)
{
	if (!drw || !drw->font || !text)
		return 0;
	return drw_text(drw, 0, 0, 0, 0, 0, text, 0, markup);
}

void
drw_font_getexts(Fnt *font, const char *text, unsigned int len, unsigned int *w, unsigned int *h, Bool markup)
{
	char buf[1024];
	PangoRectangle r;
	size_t slen;

	if (!font || !text) {
		if (w) *w = 0;
		if (h) *h = 0;
		return;
	}

	slen = drw_sanitize_utf8(buf, sizeof(buf), text, (size_t)len);
	pango_layout_set_single_paragraph_mode(font->layout, FALSE);
	pango_layout_set_width(font->layout, -1);
	pango_layout_set_ellipsize(font->layout, PANGO_ELLIPSIZE_NONE);
	if (markup)
		pango_layout_set_markup(font->layout, buf, (int)slen);
	else
		pango_layout_set_text(font->layout, buf, (int)slen);
	pango_layout_get_extents(font->layout, 0, &r);
	if (markup) /* clear markup attributes */
		pango_layout_set_attributes(font->layout, NULL);
	if (w)
		*w = (unsigned int)((r.width + PANGO_SCALE - 1) / PANGO_SCALE);
	if (h) {
		*h = (unsigned int)((r.height + PANGO_SCALE - 1) / PANGO_SCALE);
		if (*h == 0)
			*h = font->h;
	}
}

Cur *
drw_cur_create(Drw *drw, int shape)
{
  Cur *cur;
  Pixmap src, msk;
  XColor fg, bg;
  static const char src_bits[32] = {
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x06, 0x00,
    0x0e, 0x00, 0x1e, 0x00, 0x3e, 0x00, 0x7e, 0x00,
    0xfe, 0x00, 0x3e, 0x00, 0x36, 0x00, 0x62, 0x00,
    0x60, 0x00, 0xc0, 0x00, 0xc0, 0x00, 0x00, 0x00
  };
  static const char msk_bits[32] = {
    0x01, 0x00, 0x03, 0x00, 0x07, 0x00, 0x0f, 0x00,
    0x1f, 0x00, 0x3f, 0x00, 0x7f, 0x00, 0xff, 0x00,
    0xff, 0x01, 0xff, 0x03, 0x7f, 0x00, 0xf7, 0x00,
    0xf3, 0x00, 0xe1, 0x01, 0xe0, 0x01, 0xc0, 0x00
  };

  (void)shape;
  if (!drw || !(cur = ecalloc(1, sizeof(Cur))))
    return NULL;

  memset(&fg, 0, sizeof(fg));
  fg.red = 65535;
  fg.green = 65535;
  fg.blue = 65535;
  fg.flags = DoRed | DoGreen | DoBlue;
  memset(&bg, 0, sizeof(bg));
  bg.flags = DoRed | DoGreen | DoBlue;

  src = XCreateBitmapFromData(drw->dpy, drw->root, src_bits, 16, 16);
  msk = XCreateBitmapFromData(drw->dpy, drw->root, msk_bits, 16, 16);
  cur->cursor = XCreatePixmapCursor(drw->dpy, src, msk, &fg, &bg, 0, 0);
  XFreePixmap(drw->dpy, src);
  XFreePixmap(drw->dpy, msk);

  return cur;
}

void
drw_cur_free(Drw *drw, Cur *cursor)
{
	if (!cursor)
		return;

	XFreeCursor(drw->dpy, cursor->cursor);
	free(cursor);
}
