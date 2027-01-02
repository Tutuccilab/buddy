/* font.h - text without the fonts of the system: the outlines of DejaVu Sans are part of the program (font_data.c)
   and are turned into small grey images here, once per character and size. */
#ifndef FONT_H
#define FONT_H
#include "base.h"

typedef struct {
    int w, h;                      /* size of the image */
    int left, top;                 /* where it goes: pen x + left, baseline - top */
    u8 *cov;                       /* 0..255 per pixel, how much of it the character covers */
} FontGlyph;

u32 utf8_next(const char **s);                              /* the next character; bad bytes come out as U+FFFD */
int utf8_put(u32 code, char out[5]);                        /* returns the number of bytes */
bool font_has(u32 code);
double font_size_snap(double size);                         /* a size near `size` (pixels per em) at which small letters end on a pixel row */
double font_advance(u32 code, double size);
double font_text_width(const char *text, int bytes, double size);   /* bytes < 0: up to the 0 */
const FontGlyph *font_glyph(u32 code, double size, int phase);      /* phase 0..3: the pen is phase / 4 pixel right of a pixel edge */
int font_ascent_px(double size);
int font_descent_px(double size);

/* font_data.c */
extern const int font_units, font_ascent, font_descent, font_xheight, font_capheight, font_glyph_count;
extern const unsigned short font_codes[];
extern const int font_offsets[];
extern const short font_points[];
#endif
