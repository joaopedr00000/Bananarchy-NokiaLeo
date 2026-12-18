/* See LICENSE file for copyright and license details. */
#include <ctype.h>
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
#include "neoui.h"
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

/* Convert legacy Xft colon font specs ("Fira Code:pixelsize=18:...") or plain
 * Pango strings into a Pango font description string with non-Latin + Nerd
 * Font fallbacks appended. */
static void
drw_build_pango_desc(const char *fonts[], size_t fontcount, char *out, size_t out_sz)
{
	char families[512] = "";
	int size_px = 18;
	int bold = 0;
	int i;

	out[0] = '\0';
	for (i = 0; i < (int)fontcount; i++) {
		const char *spec = fonts[i];
		char tmp[256];
		char *colon;
		if (!spec || !spec[0])
			continue;
		snprintf(tmp, sizeof(tmp), "%s", spec);
		colon = strchr(tmp, ':');
		if (colon) {
			char *px = strstr(colon, "pixelsize=");
			char *pt = strstr(colon, "size=");
			if (px)
				size_px = atoi(px + 10);
			else if (pt && i == 0)
				size_px = (atoi(pt + 5) * 4 + 1) / 3;
			if (strstr(colon, ":bold") || strstr(colon, "style=Bold"))
				bold = 1;
			*colon = '\0';
		} else if (i == 0) {
			/* Plain Pango string e.g. "Fira Code, Droid Arabic Naskh 18px" */
			size_t len = strlen(tmp);
			while (len > 0 && isspace((unsigned char)tmp[len - 1]))
				tmp[--len] = '\0';
			if (len >= 2 && tmp[len - 2] == 'p' && tmp[len - 1] == 'x') {
				size_t p = len - 2;
				while (p > 0 && isdigit((unsigned char)tmp[p - 1]))
					p--;
				if (p < len - 2 && p > 0 && isspace((unsigned char)tmp[p - 1])) {
					size_px = atoi(tmp + p);
					while (p > 0 && isspace((unsigned char)tmp[p - 1]))
						tmp[--p] = '\0';
				}
			}
			if (strstr(tmp, "Bold"))
				bold = 1;
		}
		if (tmp[0] && !strstr(families, tmp)) {
			if (families[0])
				strncat(families, ", ", sizeof(families) - strlen(families) - 1);
			strncat(families, tmp, sizeof(families) - strlen(families) - 1);
		}
	}
	if (!families[0])
		snprintf(families, sizeof(families), "Fira Code");
	if (size_px < 8 || size_px > 48)
		size_px = 18;

	{
		static const char *const kFallbacks[] = {
			"Droid Arabic Naskh",
			"Droid Sans Hebrew",
			"Droid Sans Fallback",
			"DejaVuSansM Nerd Font"
		};
		size_t k;
		for (k = 0; k < sizeof(kFallbacks) / sizeof(kFallbacks[0]); k++) {
			if (!strstr(families, kFallbacks[k])) {
				strncat(families, ", ", sizeof(families) - strlen(families) - 1);
				strncat(families, kFallbacks[k], sizeof(families) - strlen(families) - 1);
			}
		}
	}

	snprintf(out, out_sz, "%s%s %dpx", families, bold ? " Bold" : "", size_px);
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
	if (!drw)
		return;
	if (drw->drawable)
		XFreePixmap(drw->dpy, drw->drawable);
	if (drw->gc)
		XFreeGC(drw->dpy, drw->gc);
	drw_fontset_free(drw->fonts);
	free(drw);
}

void
drw_set_rtl(Drw *drw, int rtl, const char *lang)
{
	if (!drw)
		return;
	drw->rtl = (rtl != 0);
	drw->lang = (lang && lang[0]) ? pango_language_from_string(lang) : NULL;
	if (drw->fonts && drw->fonts->layout) {
		PangoContext *ctx = pango_layout_get_context(drw->fonts->layout);
		if (ctx) {
			pango_context_set_base_dir(
			    ctx, drw->rtl ? PANGO_DIRECTION_RTL : PANGO_DIRECTION_LTR);
			pango_context_set_language(ctx, drw->lang);
		}
		pango_layout_set_auto_dir(drw->fonts->layout, TRUE);
		pango_layout_context_changed(drw->fonts->layout);
	}
}

Fnt *
drw_fontset_create(Drw *drw, const char *fonts[], size_t fontcount)
{
	Fnt *font;
	PangoFontMap *fontmap;
	PangoContext *context;
	PangoFontDescription *desc;
	PangoFontMetrics *metrics;
	char desc_str[768];

	if (!drw || !fonts || fontcount == 0)
		return NULL;

	drw_build_pango_desc(fonts, fontcount, desc_str, sizeof(desc_str));

	font = ecalloc(1, sizeof(Fnt));
	font->dpy = drw->dpy;
	font->next = NULL;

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
	pango_context_set_base_dir(
	    context, drw->rtl ? PANGO_DIRECTION_RTL : PANGO_DIRECTION_LTR);
	if (drw->lang)
		pango_context_set_language(context, drw->lang);

	desc = pango_font_description_from_string(desc_str);
	font->layout = pango_layout_new(context);
	pango_layout_set_font_description(font->layout, desc);
	pango_layout_set_auto_dir(font->layout, TRUE);

	metrics = pango_context_get_metrics(context, desc, drw->lang);
	font->h = (unsigned int)(pango_font_metrics_get_height(metrics) / PANGO_SCALE);
	if (font->h == 0)
		font->h = 18;

	pango_font_metrics_unref(metrics);
	pango_font_description_free(desc);
	g_object_unref(context);

	return (drw->fonts = font);
}

void
drw_fontset_free(Fnt *font)
{
	if (!font)
		return;
	if (font->next)
		drw_fontset_free(font->next);
	if (font->layout)
		g_object_unref(font->layout);
	free(font);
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

Clr *
drw_scm_create(Drw *drw, const char *clrnames[], size_t clrcount)
{
	size_t i;
	Clr *ret;

	if (!drw || !clrnames || clrcount < 2 || !(ret = ecalloc(clrcount, sizeof(XftColor))))
		return NULL;

	for (i = 0; i < clrcount; i++)
		drw_clr_create(drw, &ret[i], clrnames[i]);
	return ret;
}

void
drw_setfontset(Drw *drw, Fnt *set)
{
	if (drw)
		drw->fonts = set;
}

void
drw_setscheme(Drw *drw, Clr *scm)
{
	if (drw)
		drw->scheme = scm;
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
drw_text(Drw *drw, int x, int y, unsigned int w, unsigned int h, unsigned int lpad, const char *text, int invert)
{
	char buf[1024];
	int orig_x = x;
	unsigned int orig_w = w;
	int ty;
	unsigned int ew = 0, eh = 0;
	XftDraw *d = NULL;
	size_t slen;
	int render = x || y || w || h;

	if (!drw || (render && !drw->scheme) || !text || !drw->fonts || !drw->fonts->layout)
		return 0;

	slen = drw_sanitize_utf8(buf, sizeof(buf), text, strlen(text));
	int text_rtl = drw->rtl || (slen > 0 && neoui_text_is_rtl(buf));

	if (!render) {
		w = ~0U;
	} else {
		XSetForeground(drw->dpy, drw->gc, drw->scheme[invert ? ColFg : ColBg].pixel);
		XFillRectangle(drw->dpy, drw->drawable, drw->gc, x, y, w, h);
		d = XftDrawCreate(drw->dpy, drw->drawable,
		                  DefaultVisual(drw->dpy, drw->screen),
		                  DefaultColormap(drw->dpy, drw->screen));
		if (!text_rtl) {
			x += (int)lpad;
		}
		w = (w > lpad) ? (w - lpad) : 0;
	}

	if (slen > 0 && w > 0) {
		if (!render) {
			drw_font_getexts(drw->fonts, buf, (unsigned int)slen, &ew, &eh);
			x += (int)ew;
		} else if (d) {
			PangoLayout *layout = drw->fonts->layout;
			PangoContext *ctx = pango_layout_get_context(layout);
			PangoRectangle r;
			int max_w = (w > (unsigned int)(INT_MAX / PANGO_SCALE))
			              ? (INT_MAX / PANGO_SCALE) : (int)w;
			if (ctx) {
				pango_context_set_base_dir(
				    ctx, drw->rtl ? PANGO_DIRECTION_RTL : PANGO_DIRECTION_LTR);
			}
			pango_layout_set_auto_dir(layout, TRUE);
			pango_layout_set_single_paragraph_mode(layout, TRUE);
			pango_layout_set_width(layout, max_w * PANGO_SCALE);
			pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
			pango_layout_set_alignment(layout, text_rtl ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
			pango_layout_set_text(layout, buf, (int)slen);
			pango_layout_get_extents(layout, NULL, &r);
			ew = (unsigned int)((r.width + PANGO_SCALE - 1) / PANGO_SCALE);
			eh = (unsigned int)((r.height + PANGO_SCALE - 1) / PANGO_SCALE);
			if (eh == 0)
				eh = drw->fonts->h;
			if (ew <= w || w >= 12) {
				ty = y + (int)(h - eh) / 2;
				if (ty < y)
					ty = y;
				pango_xft_render_layout(d, &drw->scheme[invert ? ColBg : ColFg],
				                        layout, x * PANGO_SCALE, ty * PANGO_SCALE);
			}
			pango_layout_set_width(layout, -1);
			pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
			pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
			pango_layout_set_single_paragraph_mode(layout, FALSE);
			x += (int)ew;
		}
	}

	if (d)
		XftDrawDestroy(d);

	return render ? (orig_x + (int)orig_w) : x;
}

/* Full shaped text with a row-local clip, for the selected menu marquee. */
int
drw_text_scroll(Drw *drw, int x, int y, unsigned int w, unsigned int h,
                unsigned int pad, const char *text, int offset)
{
  char buf[1024];
  if (!drw || !drw->scheme || !drw->fonts || !drw->fonts->layout || !w || !h)
    return x + (int)w;
  size_t len = drw_sanitize_utf8(buf, sizeof(buf), text, strlen(text));
  XSetForeground(drw->dpy, drw->gc, drw->scheme[ColBg].pixel);
  XFillRectangle(drw->dpy, drw->drawable, drw->gc, x, y, w, h);
  XftDraw *d = XftDrawCreate(drw->dpy, drw->drawable,
                            DefaultVisual(drw->dpy, drw->screen),
                            DefaultColormap(drw->dpy, drw->screen));
  if (!d) return x + (int)w;
  XRectangle clip = { (short)x, (short)y, (unsigned short)w, (unsigned short)h };
  XftDrawSetClipRectangles(d, 0, 0, &clip, 1);
  PangoLayout *layout = drw->fonts->layout;
  pango_layout_set_width(layout, -1);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_single_paragraph_mode(layout, TRUE);
  pango_layout_set_auto_dir(layout, TRUE);
  pango_layout_set_text(layout, buf, (int)len);
  int tw, th;
  pango_layout_get_pixel_size(layout, &tw, &th);
  int top = y + ((int)h > th ? ((int)h - th) / 2 : 0);
  int left = x + (int)pad - offset;
  if (drw->rtl || neoui_text_is_rtl(buf))
    left = x + (int)w - (int)pad - tw + offset;
  pango_xft_render_layout(d, &drw->scheme[ColFg], layout,
                          left * PANGO_SCALE, top * PANGO_SCALE);
  pango_layout_set_single_paragraph_mode(layout, FALSE);
  XftDrawDestroy(d);
  return x + (int)w;
}

static size_t
drw_utf8_step_fwd(const char *s, size_t len, size_t pos)
{
	if (pos >= len)
		return len;
	pos++;
	while (pos < len && ((unsigned char)s[pos] & 0xC0) == 0x80)
		pos++;
	return pos;
}

static size_t
drw_utf8_step_back(const char *s, size_t pos)
{
	if (pos == 0)
		return 0;
	pos--;
	while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80)
		pos--;
	return pos;
}

int
drw_text_align(Drw *drw, int x, int y, unsigned int w, unsigned int h, const char *text, int textlen, int align)
{
	char buf[1024];
	size_t slen;
	XftDraw *d = NULL;
	unsigned int ew = 0, eh = 0;
	int render = x || y || w || h;

	if (!drw || (render && !drw->scheme) || !text || !drw->fonts || !drw->fonts->layout ||
	    textlen <= 0 || (align != AlignL && align != AlignR))
		return 0;

	slen = drw_sanitize_utf8(buf, sizeof(buf), text, (size_t)textlen);
	if (!render) {
		drw_font_getexts(drw->fonts, buf, (unsigned int)slen, &ew, NULL);
		return x + ((align == AlignL) ? (int)ew : -(int)ew);
	}

	XSetForeground(drw->dpy, drw->gc, drw->scheme[ColBg].pixel);
	XFillRectangle(drw->dpy, drw->drawable, drw->gc, x, y, w, h);

	if (slen == 0 || w == 0)
		return x;

	const char *slice = buf;
	size_t slice_len = slen;
	drw_font_getexts(drw->fonts, slice, (unsigned int)slice_len, &ew, &eh);
	if (align == AlignL) {
		while (slice_len > 0 && ew > w) {
			slice_len = drw_utf8_step_back(slice, slice_len);
			drw_font_getexts(drw->fonts, slice, (unsigned int)slice_len, &ew, &eh);
		}
	} else {
		while (slice_len > 0 && ew > w) {
			size_t adv = drw_utf8_step_fwd(slice, slice_len, 0);
			slice += adv;
			slice_len -= adv;
			drw_font_getexts(drw->fonts, slice, (unsigned int)slice_len, &ew, &eh);
		}
	}

	if (slice_len > 0 && ew <= w) {
		d = XftDrawCreate(drw->dpy, drw->drawable,
		                  DefaultVisual(drw->dpy, drw->screen),
		                  DefaultColormap(drw->dpy, drw->screen));
		if (d) {
			PangoLayout *layout = drw->fonts->layout;
			PangoContext *ctx = pango_layout_get_context(layout);
			if (ctx) {
				pango_context_set_base_dir(
				    ctx, drw->rtl ? PANGO_DIRECTION_RTL : PANGO_DIRECTION_LTR);
			}
			pango_layout_set_auto_dir(layout, TRUE);
			pango_layout_set_single_paragraph_mode(layout, TRUE);
			pango_layout_set_width(layout, -1);
			pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
			pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
			pango_layout_set_text(layout, slice, (int)slice_len);
			int tx = (align == AlignL) ? x : (x + (int)w - (int)ew);
			int ty = y + (int)(h - eh) / 2;
			if (ty < y)
				ty = y;
			pango_xft_render_layout(d, &drw->scheme[ColFg], layout,
			                        tx * PANGO_SCALE, ty * PANGO_SCALE);
			pango_layout_set_single_paragraph_mode(layout, FALSE);
			XftDrawDestroy(d);
		}
		x += (align == AlignL) ? (int)ew : -(int)ew;
	}

	return x;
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
drw_fontset_getwidth(Drw *drw, const char *text)
{
	if (!drw || !drw->fonts || !text)
		return 0;
	return (unsigned int)drw_text(drw, 0, 0, 0, 0, 0, text, 0);
}

void
drw_font_getexts(Fnt *font, const char *text, unsigned int len, unsigned int *w, unsigned int *h)
{
	char buf[1024];
	PangoRectangle r;
	size_t slen;

	if (!font || !font->layout || !text) {
		if (w) *w = 0;
		if (h) *h = 0;
		return;
	}

	slen = drw_sanitize_utf8(buf, sizeof(buf), text, (size_t)len);
	pango_layout_set_single_paragraph_mode(font->layout, TRUE);
	pango_layout_set_width(font->layout, -1);
	pango_layout_set_ellipsize(font->layout, PANGO_ELLIPSIZE_NONE);
	pango_layout_set_text(font->layout, buf, (int)slen);
	pango_layout_get_extents(font->layout, NULL, &r);
	pango_layout_set_single_paragraph_mode(font->layout, FALSE);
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

/* Wrap only the display. Selection output and UTF-8 byte offsets stay intact. */
void
drw_input_wrapped(Drw *drw, int x, int y, int w, int h, const char *text, int cursor)
{
  if (w < 3 || h < 1) return;
  XftDraw *d = XftDrawCreate(drw->dpy, drw->drawable,
                             DefaultVisual(drw->dpy, drw->screen),
                             DefaultColormap(drw->dpy, drw->screen));
  if (!d) return;
  XRectangle clip = { x, y, w, h };
  XftDrawSetClipRectangles(d, 0, 0, &clip, 1);
  PangoLayout *layout = pango_layout_copy(drw->fonts->layout);
  pango_layout_set_single_paragraph_mode(layout, FALSE);
  pango_layout_set_width(layout, (w - 2) * PANGO_SCALE);
  pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_text(layout, text, -1);
  PangoRectangle caret;
  pango_layout_get_cursor_pos(layout, cursor, &caret, NULL);
  int cy = caret.y / PANGO_SCALE;
  int ch = CLAMP(caret.height / PANGO_SCALE, 1, h);
  int top = y - MAX(0, cy + ch - h);
  PangoLayoutIter *it = pango_layout_get_iter(layout);
  do {
    PangoRectangle rect;
    pango_layout_iter_get_line_extents(it, NULL, &rect);
    if (top + rect.y / PANGO_SCALE >= y + h) break;
    if (top + (rect.y + rect.height) / PANGO_SCALE <= y) continue;
    pango_xft_render_layout_line(d, &drw->scheme[ColFg],
        pango_layout_iter_get_line_readonly(it), x * PANGO_SCALE + rect.x,
        top * PANGO_SCALE + pango_layout_iter_get_baseline(it));
  } while (pango_layout_iter_next_line(it));
  pango_layout_iter_free(it);
  drw_rect(drw, x + CLAMP(caret.x / PANGO_SCALE, 0, w - 2), top + cy, 2, ch, 1, 0);
  g_object_unref(layout);
  XftDrawDestroy(d);
}
