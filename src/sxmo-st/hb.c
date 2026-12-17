#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <X11/Xft/Xft.h>
#include <hb.h>
#include <hb-ft.h>

#include "st.h"
#include "hb.h"

#define FEATURE(c1,c2,c3,c4) { .tag = HB_TAG(c1,c2,c3,c4), .value = 1, .start = HB_FEATURE_GLOBAL_START, .end = HB_FEATURE_GLOBAL_END }

typedef struct {
  XftFont *match;
  hb_font_t *font;
} HbFontMatch;

static int hbfontslen = 0;
static HbFontMatch *hbfontcache = NULL;
static hb_buffer_t *hbbuffer = NULL;

static hb_feature_t features[] = {
  FEATURE('l','i','g','a'),
  FEATURE('c','a','l','t'),
  FEATURE('c','l','i','g'),
  FEATURE('d','l','i','g'),
};

void
hbunloadfonts(void)
{
  for (int i = 0; i < hbfontslen; i++) {
    hb_font_destroy(hbfontcache[i].font);
    XftUnlockFace(hbfontcache[i].match);
  }
  if (hbfontcache != NULL) {
    free(hbfontcache);
    hbfontcache = NULL;
  }
  hbfontslen = 0;
}

static hb_font_t *
hbfindfont(XftFont *match)
{
  for (int i = 0; i < hbfontslen; i++) {
    if (hbfontcache[i].match == match)
      return hbfontcache[i].font;
  }

  hbfontcache = xrealloc(hbfontcache, sizeof(HbFontMatch) * (hbfontslen + 1));
  FT_Face face = XftLockFace(match);
  hb_font_t *font = hb_ft_font_create(face, NULL);
  if (font == NULL)
    die("Failed to load HarfBuzz font.");

  hbfontcache[hbfontslen].match = match;
  hbfontcache[hbfontslen].font = font;
  hbfontslen += 1;

  return font;
}

static void
hbtransformsegment(XftFont *xfont, const Glyph *string, hb_codepoint_t *codepoints, int start, int length)
{
  hb_font_t *font = hbfindfont(xfont);
  if (font == NULL)
    return;

  if (hbbuffer == NULL)
    hbbuffer = hb_buffer_create();
  hb_buffer_reset(hbbuffer);
  hb_buffer_set_direction(hbbuffer, HB_DIRECTION_LTR);
  hb_buffer_set_script(hbbuffer, HB_SCRIPT_LATIN);

  for (int i = start; i < (start + length); i++) {
    Rune rune = string[i].u;
    if (string[i].mode & ATTR_WDUMMY)
      rune = 0x0020;
    hb_buffer_add_codepoints(hbbuffer, &rune, 1, 0, 1);
  }

  hb_shape(font, hbbuffer, features, sizeof(features) / sizeof(hb_feature_t));

  unsigned int glyph_count = 0;
  hb_glyph_info_t *info = hb_buffer_get_glyph_infos(hbbuffer, &glyph_count);

  if ((int)glyph_count == length) {
    for (int i = 0; i < length; i++)
      codepoints[start + i] = info[i].codepoint;
  } else if (glyph_count > 0 && (int)glyph_count < length) {
    for (int i = 0; i < length; i++)
      codepoints[start + i] = 0;
    for (unsigned int g = 0; g < glyph_count; g++) {
      uint32_t c = info[g].cluster;
      if ((int)c < length)
        codepoints[start + c] = info[g].codepoint;
    }
  }
}

void
hbtransform(XftGlyphFontSpec *specs, const Glyph *glyphs, size_t len, int x, int y)
{
  int start = 0, length = 1, gstart = 0;
  hb_codepoint_t *codepoints = calloc(len, sizeof(hb_codepoint_t));
  if (!codepoints)
    return;

  for (int idx = 1, specidx = 1; idx < (int)len; idx++) {
    if (glyphs[idx].mode & ATTR_WDUMMY) {
      length += 1;
      continue;
    }

    if (specs[specidx].font != specs[start].font || ATTRCMP(glyphs[gstart], glyphs[idx])) {
      hbtransformsegment(specs[start].font, glyphs, codepoints, gstart, length);
      length = 1;
      start = specidx;
      gstart = idx;
    } else {
      length += 1;
    }

    specidx++;
  }

  hbtransformsegment(specs[start].font, glyphs, codepoints, gstart, length);

  for (int i = 0, specidx = 0; i < (int)len; i++) {
    if (glyphs[i].mode & ATTR_WDUMMY)
      continue;
    if (codepoints[i] != 0 && codepoints[i] != specs[specidx].glyph)
      specs[specidx].glyph = codepoints[i];
    specidx++;
  }

  free(codepoints);
}
