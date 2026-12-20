/* Crisp UTF-8 + Japanese CJK text rendering via FreeType2 + Fontconfig -> SDL3. */

#include "font_util.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include <fontconfig/fontconfig.h>

#include <stdlib.h>
#include <string.h>

#define TEXT_CACHE_CAP 192

typedef struct {
    char         text[256];
    int          px_size;
    uint32_t     color_key;
    SDL_Texture *tex;
    int          w, h;
    uint64_t     last_used;
} cache_entry;

struct font_ctx {
    FT_Library   ft;
    FT_Face      face_ui;
    FT_Face      face_cjk;
    cache_entry  cache[TEXT_CACHE_CAP];
    uint64_t     tick;
};

static char *find_font_path(const char *family_hint, const char *lang) {
    FcPattern *pat = FcPatternCreate();
    if (family_hint) FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)family_hint);
    if (lang) FcPatternAddString(pat, FC_LANG, (const FcChar8 *)lang);
    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);

    FcResult res;
    FcPattern *match = FcFontMatch(NULL, pat, &res);
    char *out = NULL;
    if (match) {
        FcChar8 *file = NULL;
        if (FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch && file)
            out = strdup((const char *)file);
        FcPatternDestroy(match);
    }
    FcPatternDestroy(pat);
    return out;
}

font_ctx *font_init(void) {
    font_ctx *fc = (font_ctx *)calloc(1, sizeof(*fc));
    if (!fc) return NULL;
    if (FT_Init_FreeType(&fc->ft) != 0) { free(fc); return NULL; }

    FcInit();
    char *cjk_path = find_font_path("Noto Sans CJK JP", "ja");
    char *ui_path  = find_font_path("DejaVu Sans", NULL);
    if (!ui_path) ui_path = find_font_path("sans-serif", NULL);

    if (ui_path) {
        FT_New_Face(fc->ft, ui_path, 0, &fc->face_ui);
        free(ui_path);
    }
    if (cjk_path) {
        FT_New_Face(fc->ft, cjk_path, 0, &fc->face_cjk);
        free(cjk_path);
    }
    if (!fc->face_ui && fc->face_cjk) {
        fc->face_ui = fc->face_cjk;
        fc->face_cjk = NULL;
    }
    if (!fc->face_ui) {
        FT_Done_FreeType(fc->ft);
        free(fc);
        return NULL;
    }
    return fc;
}

void font_free(font_ctx *fc) {
    if (!fc) return;
    for (int i = 0; i < TEXT_CACHE_CAP; i++) {
        if (fc->cache[i].tex) SDL_DestroyTexture(fc->cache[i].tex);
    }
    if (fc->face_cjk && fc->face_cjk != fc->face_ui) FT_Done_Face(fc->face_cjk);
    if (fc->face_ui) FT_Done_Face(fc->face_ui);
    FT_Done_FreeType(fc->ft);
    free(fc);
}

static uint32_t utf8_next(const char **s) {
    const unsigned char *p = (const unsigned char *)*s;
    if (!*p) return 0;
    uint32_t cp = 0;
    if (p[0] < 0x80) { cp = p[0]; *s += 1; }
    else if ((p[0] & 0xE0) == 0xC0 && p[1]) { cp = ((p[0] & 0x1F) << 6) | (p[1] & 0x3F); *s += 2; }
    else if ((p[0] & 0xF0) == 0xE0 && p[1] && p[2]) {
        cp = ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        *s += 3;
    } else if ((p[0] & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
        cp = ((p[0] & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
        *s += 4;
    } else {
        cp = '?'; *s += 1;
    }
    return cp;
}

static FT_Face pick_face(font_ctx *fc, uint32_t cp) {
    FT_UInt g = FT_Get_Char_Index(fc->face_ui, cp);
    if (g != 0) return fc->face_ui;
    if (fc->face_cjk && FT_Get_Char_Index(fc->face_cjk, cp) != 0)
        return fc->face_cjk;
    return fc->face_ui;
}

int font_measure(font_ctx *fc, const char *utf8, int px_size) {
    if (!fc || !utf8 || !*utf8) return 0;
    FT_Set_Pixel_Sizes(fc->face_ui, 0, (FT_UInt)px_size);
    if (fc->face_cjk) FT_Set_Pixel_Sizes(fc->face_cjk, 0, (FT_UInt)px_size);

    int w = 0;
    const char *p = utf8;
    uint32_t cp;
    while ((cp = utf8_next(&p)) != 0) {
        FT_Face f = pick_face(fc, cp);
        if (FT_Load_Char(f, cp, FT_LOAD_DEFAULT) == 0)
            w += (int)(f->glyph->advance.x >> 6);
    }
    return w;
}

static cache_entry *render_to_cache(font_ctx *fc, SDL_Renderer *r, const char *utf8,
                                    int px_size, SDL_Color color) {
    uint32_t ckey = ((uint32_t)color.r << 24) | ((uint32_t)color.g << 16) |
                    ((uint32_t)color.b << 8) | (uint32_t)color.a;
    int slot = 0;
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < TEXT_CACHE_CAP; i++) {
        if (fc->cache[i].tex && fc->cache[i].px_size == px_size &&
            fc->cache[i].color_key == ckey &&
            strncmp(fc->cache[i].text, utf8, 255) == 0) {
            fc->cache[i].last_used = ++fc->tick;
            return &fc->cache[i];
        }
        if (fc->cache[i].last_used < oldest) {
            oldest = fc->cache[i].last_used;
            slot = i;
        }
    }

    FT_Set_Pixel_Sizes(fc->face_ui, 0, (FT_UInt)px_size);
    if (fc->face_cjk) FT_Set_Pixel_Sizes(fc->face_cjk, 0, (FT_UInt)px_size);

    int w = font_measure(fc, utf8, px_size) + 4;
    int h = (int)(px_size * 1.45f) + 4;
    if (w < 4) w = 4;
    if (h < 4) h = 4;

    uint32_t *pix = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!pix) return NULL;

    int baseline = (int)(px_size * 1.08f) + 2;
    int pen_x = 2;
    const char *p = utf8;
    uint32_t cp;
    while ((cp = utf8_next(&p)) != 0) {
        FT_Face f = pick_face(fc, cp);
        if (FT_Load_Char(f, cp, FT_LOAD_RENDER) != 0) continue;
        FT_GlyphSlot g = f->glyph;
        int gx = pen_x + g->bitmap_left;
        int gy = baseline - g->bitmap_top;
        for (unsigned row = 0; row < g->bitmap.rows; row++) {
            int dy = gy + (int)row;
            if (dy < 0 || dy >= h) continue;
            for (unsigned col = 0; col < g->bitmap.width; col++) {
                int dx = gx + (int)col;
                if (dx < 0 || dx >= w) continue;
                uint8_t cov = g->bitmap.buffer[row * (unsigned)g->bitmap.pitch + col];
                if (cov == 0) continue;
                uint8_t a = (uint8_t)((cov * color.a) / 255);
                /* SDL_PIXELFORMAT_RGBA32 on little-endian stores bytes R,G,B,A */
                uint32_t val = (uint32_t)color.r | ((uint32_t)color.g << 8) |
                               ((uint32_t)color.b << 16) | ((uint32_t)a << 24);
                pix[dy * w + dx] = val;
            }
        }
        pen_x += (int)(g->advance.x >> 6);
    }

    cache_entry *e = &fc->cache[slot];
    if (e->tex) SDL_DestroyTexture(e->tex);
    e->tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!e->tex) { free(pix); return NULL; }
    SDL_SetTextureBlendMode(e->tex, SDL_BLENDMODE_BLEND);
    SDL_UpdateTexture(e->tex, NULL, pix, w * 4);
    free(pix);

    strncpy(e->text, utf8, 255);
    e->text[255] = '\0';
    e->px_size = px_size;
    e->color_key = ckey;
    e->w = w;
    e->h = h;
    e->last_used = ++fc->tick;
    return e;
}

int font_draw(font_ctx *fc, SDL_Renderer *r, const char *utf8,
              float x, float y, int px_size, SDL_Color color, int align) {
    if (!fc || !r || !utf8 || !*utf8) return 0;
    cache_entry *e = render_to_cache(fc, r, utf8, px_size, color);
    if (!e || !e->tex) return 0;
    float dx = x;
    if (align == 1) dx -= (float)e->w * 0.5f;
    else if (align == 2) dx -= (float)e->w;
    SDL_FRect dst = { dx, y, (float)e->w, (float)e->h };
    SDL_RenderTexture(r, e->tex, NULL, &dst);
    return e->w;
}
