#ifndef PSP_FONT_UTIL_H
#define PSP_FONT_UTIL_H

#include <SDL3/SDL.h>
#include <stdint.h>

typedef struct font_ctx font_ctx;

font_ctx *font_init(void);
void      font_free(font_ctx *fc);

/* Draw UTF-8 string (supports ASCII + Japanese CJK via Fontconfig fallback).
 * align: 0 = left, 1 = center, 2 = right.
 * Returns rendered text width in pixels. */
int font_draw(font_ctx *fc, SDL_Renderer *r, const char *utf8,
              float x, float y, int px_size, SDL_Color color, int align);

/* Measure UTF-8 string width without drawing. */
int font_measure(font_ctx *fc, const char *utf8, int px_size);

#endif
