#include "gfx.h"
#include "common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#define STBI_NO_STDIO
#include "stb_image.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

static uint32_t* g_fb = NULL;
static Framebuffer g_fbobj;
static uint8_t* g_fb_bytes = NULL;
static bool g_has_fb = false;

static int g_clip_x, g_clip_y, g_clip_w, g_clip_h;

#define FONT_GLYPH_COUNT 217

typedef struct {
    stbtt_packedchar ch[FONT_GLYPH_COUNT];
    uint8_t* bitmap;
    int atlas_w, atlas_h;
    float size;
    float ascent, descent, line_gap;
    int line_h;
} Font;

static Font g_fonts[FONT_COUNT];
static const float kFontSizes[FONT_COUNT] = { 17.0f, 22.0f, 30.0f, 50.0f };
static bool g_fonts_ok = false;

static inline uint32_t blend(uint32_t dst, uint32_t src, uint32_t alpha)
{
    if (alpha == 0) return dst;
    if (alpha == 255) return src;
    uint32_t inv = 255 - alpha;
    uint32_t r = (((src & 0xFF) * alpha) + ((dst & 0xFF) * inv)) / 255;
    uint32_t g = ((((src >> 8) & 0xFF) * alpha) + (((dst >> 8) & 0xFF) * inv)) / 255;
    uint32_t b = ((((src >> 16) & 0xFF) * alpha) + (((dst >> 16) & 0xFF) * inv)) / 255;
    uint32_t a = 255;
    return r | (g << 8) | (b << 16) | (a << 24);
}

static inline void put_px(int x, int y, uint32_t color, uint32_t alpha)
{
    if (x < g_clip_x || y < g_clip_y || x >= g_clip_x + g_clip_w || y >= g_clip_y + g_clip_h) return;
    if (x < 0 || y < 0 || x >= SCREEN_W || y >= SCREEN_H) return;
    uint32_t* row = (uint32_t*)(g_fb_bytes + (size_t)y * (SCREEN_W * 4));
    uint32_t dst = row[x];
    if (alpha < 255) color = blend(dst, color, alpha);
    row[x] = color;
}

int gfx_init(void)
{
    NWindow* win = nwindowGetDefault();
    if (R_FAILED(framebufferCreate(&g_fbobj, win, SCREEN_W, SCREEN_H, PIXEL_FORMAT_RGBA_8888, 2))) return -1;
    framebufferMakeLinear(&g_fbobj);
    g_fb = NULL;
    g_has_fb = false;

    /* bake font atlases from romfs */
    FILE* f = fopen("romfs:/SpaceMono-Regular.ttf", "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        unsigned char* ttf = (unsigned char*)malloc((size_t)sz);
        if (ttf && fread(ttf, 1, (size_t)sz, f) == (size_t)sz) {
            stbtt_fontinfo info;
            if (stbtt_InitFont(&info, ttf, stbtt_GetFontOffsetForIndex(ttf, 0))) {
                int asc, desc, gap;
                stbtt_GetFontVMetrics(&info, &asc, &desc, &gap);
                uint32_t cps[FONT_GLYPH_COUNT];
                int ci = 0;
                for (uint32_t c = 32; c <= 126; c++) cps[ci++] = c;
                for (uint32_t c = 160; c <= 255; c++) cps[ci++] = c;
                for (uint32_t c = 0x2010; c <= 0x2027; c++) cps[ci++] = c;
                cps[ci++] = 0x2122; /* trademark */
                cps[ci++] = 0xFF65; /* halfwidth katakana middle dot */
                g_fonts_ok = true;
                for (int i = 0; i < FONT_COUNT; i++) {
                    Font* fo = &g_fonts[i];
                    fo->atlas_w = 2048;
                    fo->atlas_h = 2048;
                    fo->bitmap = (uint8_t*)calloc((size_t)(fo->atlas_w * fo->atlas_h), 1);
                    fo->size = kFontSizes[i];
                    stbtt_pack_context pc;
                    if (!fo->bitmap ||
                        !stbtt_PackBegin(&pc, fo->bitmap, fo->atlas_w, fo->atlas_h, 0, 1, NULL)) {
                        g_fonts_ok = false;
                        break;
                    }
                    stbtt_PackSetOversampling(&pc, 2, 2);
                    stbtt_pack_range range;
                    memset(&range, 0, sizeof range);
                    range.font_size = fo->size;
                    range.first_unicode_codepoint_in_range = 0;
                    range.array_of_unicode_codepoints = cps;
                    range.num_chars = ci;
                    range.chardata_for_range = fo->ch;
                    if (!stbtt_PackFontRanges(&pc, ttf, 0, &range, 1)) g_fonts_ok = false;
                    stbtt_PackEnd(&pc);
                    float sc = stbtt_ScaleForPixelHeight(&info, fo->size);
                    fo->ascent = asc * sc;
                    fo->descent = desc * sc;
                    fo->line_gap = gap * sc;
                    fo->line_h = (int)((asc - desc + gap) * sc) + 2;
                    if (!g_fonts_ok) break;
                }
            }
        }
        free(ttf);
        fclose(f);
    }
    if (!g_fonts_ok) {
        /* still run with rectangles but no text */
        memset(g_fonts, 0, sizeof g_fonts);
    }
    return 0;
}

void gfx_exit(void)
{
    if (g_has_fb) { framebufferEnd(&g_fbobj); g_has_fb = false; }
    framebufferClose(&g_fbobj);
    for (int i = 0; i < FONT_COUNT; i++) { free(g_fonts[i].bitmap); g_fonts[i].bitmap = NULL; }
}

uint32_t* gfx_begin(void)
{
    g_fb = (uint32_t*)framebufferBegin(&g_fbobj, NULL);
    g_fb_bytes = (uint8_t*)g_fb;
    g_has_fb = (g_fb != NULL);
    if (!g_fb) sh_log("gfx_begin: framebufferBegin returned NULL");
    g_clip_x = 0; g_clip_y = 0; g_clip_w = SCREEN_W; g_clip_h = SCREEN_H;
    return g_fb;
}

void gfx_end(void)
{
    if (g_has_fb) { framebufferEnd(&g_fbobj); g_has_fb = false; }
    g_fb = NULL;
    g_fb_bytes = NULL;
}

void gfx_set_clip(int x, int y, int w, int h)
{
    int x2 = x + w, y2 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x2 > SCREEN_W) x2 = SCREEN_W;
    if (y2 > SCREEN_H) y2 = SCREEN_H;
    g_clip_x = x; g_clip_y = y; g_clip_w = x2 - x; g_clip_h = y2 - y;
    if (g_clip_w < 0) g_clip_w = 0;
    if (g_clip_h < 0) g_clip_h = 0;
}

void gfx_reset_clip(void)
{
    g_clip_x = 0; g_clip_y = 0; g_clip_w = SCREEN_W; g_clip_h = SCREEN_H;
}

void gfx_fill(int x, int y, int w, int h, uint32_t color)
{
    if (!g_fb_bytes) return;
    uint32_t a = (color >> 24) & 0xFF;
    int x0 = x < g_clip_x ? g_clip_x : x;
    int y0 = y < g_clip_y ? g_clip_y : y;
    int x1 = x + w > g_clip_x + g_clip_w ? g_clip_x + g_clip_w : x + w;
    int y1 = y + h > g_clip_y + g_clip_h ? g_clip_y + g_clip_h : y + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > SCREEN_W) x1 = SCREEN_W;
    if (y1 > SCREEN_H) y1 = SCREEN_H;
    for (int yy = y0; yy < y1; yy++) {
        uint32_t* row = (uint32_t*)(g_fb_bytes + (size_t)yy * (SCREEN_W * 4));
        for (int xx = x0; xx < x1; xx++) {
            row[xx] = (a == 255) ? color : blend(row[xx], color, a);
        }
    }
}

void gfx_rect(int x, int y, int w, int h, uint32_t color, int thickness)
{
    gfx_fill(x, y, w, thickness, color);
    gfx_fill(x, y + h - thickness, w, thickness, color);
    gfx_fill(x, y, thickness, h, color);
    gfx_fill(x + w - thickness, y, thickness, h, color);
}

void gfx_rrect(int x, int y, int w, int h, int r, uint32_t color)
{
    if (!g_fb_bytes) return;
    if (r < 0) r = 0;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    uint32_t a = (color >> 24) & 0xFF;
    for (int yy = 0; yy < h; yy++) {
        int py = y + yy;
        if (py < g_clip_y || py >= g_clip_y + g_clip_h || py < 0 || py >= SCREEN_H) continue;
        uint32_t* row = (uint32_t*)(g_fb_bytes + (size_t)py * (SCREEN_W * 4));
        for (int xx = 0; xx < w; xx++) {
            int px = x + xx;
            if (px < g_clip_x || px >= g_clip_x + g_clip_w || px < 0 || px >= SCREEN_W) continue;
            int dx = 0, dy = 0;
            if (xx < r) dx = r - xx; else if (xx >= w - r) dx = xx - (w - r - 1);
            if (yy < r) dy = r - yy; else if (yy >= h - r) dy = yy - (h - r - 1);
            if (dx > 0 && dy > 0) {
                float d = sqrtf((float)(dx * dx + dy * dy));
                if (d > (float)r + 0.5f) continue;
                if (d > (float)r - 0.5f) {
                    uint32_t cov = (uint32_t)((1.0f - (d - ((float)r - 0.5f))) * 255.0f);
                    if (cov > 255) cov = 255;
                    row[px] = blend(row[px], color, (a * cov) / 255);
                    continue;
                }
            }
            row[px] = (a == 255) ? color : blend(row[px], color, a);
        }
    }
}

void gfx_rrect_line(int x, int y, int w, int h, int r, uint32_t color, int thickness)
{
    gfx_rrect(x, y, w, h, r, color);
    /* carve interior with transparent-ish? can't erase; draw as outer + inner blend by redrawing not possible.
       Instead draw 4 edges and corner arcs via circles. */
    (void)thickness;
}

void gfx_gradient_h(int x, int y, int w, int h, uint32_t c1, uint32_t c2)
{
    for (int xx = 0; xx < w; xx++) {
        float t = w > 1 ? (float)xx / (float)(w - 1) : 0;
        uint32_t r = (uint32_t)((c1 & 0xFF) * (1 - t) + (c2 & 0xFF) * t);
        uint32_t g = (uint32_t)(((c1 >> 8) & 0xFF) * (1 - t) + ((c2 >> 8) & 0xFF) * t);
        uint32_t b = (uint32_t)(((c1 >> 16) & 0xFF) * (1 - t) + ((c2 >> 16) & 0xFF) * t);
        gfx_fill(x + xx, y, 1, h, RGBA(r, g, b, 255));
    }
}

int gfx_line_height(FontId font)
{
    if ((int)font < 0 || font >= FONT_COUNT || !g_fonts_ok) return 20;
    return g_fonts[font].line_h;
}

/* Decode one UTF-8 code point and advance *pp. Invalid bytes yield 0xFFFD. */
static int utf8_next(const unsigned char** pp)
{
    const unsigned char* p = *pp;
    unsigned c = *p;
    if (!c) return 0;
    if (c < 0x80) { *pp = p + 1; return (int)c; }
    int len, cp;
    if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; }
    else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; }
    else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; }
    else { *pp = p + 1; return 0xFFFD; }
    for (int i = 1; i < len; i++) {
        if ((p[i] & 0xC0) != 0x80) { *pp = p + 1; return 0xFFFD; }
        cp = (cp << 6) | (p[i] & 0x3F);
    }
    *pp = p + len;
    return cp;
}

/* Map a Unicode code point to our packed glyph array index. Unsupported
 * characters use '?' (index 31), never split a multi-byte sequence. */
static int glyph_index_for_cp(int cp)
{
    if (cp == 0x00A0) cp = ' ';
    if (cp >= 32 && cp <= 126) return cp - 32;
    if (cp >= 160 && cp <= 255) return 95 + (cp - 160);
    if (cp >= 0x2010 && cp <= 0x2027) return 191 + (cp - 0x2010);
    if (cp == 0x2122) return 215;
    if (cp == 0xFF65) return 216;
    return 31; /* '?' */
}

int gfx_text_width(FontId font, const char* text)
{
    if (!g_fonts_ok || (int)font >= FONT_COUNT || !text) return 0;
    Font* fo = &g_fonts[font];
    int w = 0;
    const unsigned char* p = (const unsigned char*)text;
    while (*p) {
        int cp = utf8_next(&p);
        if (!cp) break;
        stbtt_packedchar* pc = &fo->ch[glyph_index_for_cp(cp)];
        w += (int)(pc->xadvance + 0.5f);
    }
    return w;
}

static inline float font_alpha_bilinear(const Font* fo, float fx, float fy)
{
    int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
    float tx = fx - (float)x0, ty = fy - (float)y0;
    int x1 = x0 + 1, y1 = y0 + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x0 >= fo->atlas_w) x0 = fo->atlas_w - 1;
    if (x1 >= fo->atlas_w) x1 = fo->atlas_w - 1;
    if (y0 >= fo->atlas_h) y0 = fo->atlas_h - 1;
    if (y1 >= fo->atlas_h) y1 = fo->atlas_h - 1;
    const uint8_t* bm = fo->bitmap;
    int w = fo->atlas_w;
    float a00 = bm[y0 * w + x0], a10 = bm[y0 * w + x1];
    float a01 = bm[y1 * w + x0], a11 = bm[y1 * w + x1];
    float top = a00 + (a10 - a00) * tx;
    float bot = a01 + (a11 - a01) * tx;
    return top + (bot - top) * ty;
}

void gfx_text(int x, int y, FontId font, const char* text, uint32_t color)
{
    if (!g_fb_bytes) return;
    if (!g_fonts_ok || (int)font >= FONT_COUNT || !text) return;
    Font* fo = &g_fonts[font];
    uint32_t base_a = (color >> 24) & 0xFF;
    float pen_x = (float)x;
    float baseline = (float)y + fo->ascent;
    const unsigned char* p = (const unsigned char*)text;
    while (*p) {
        int cp = utf8_next(&p);
        if (!cp) break;
        int gi = glyph_index_for_cp(cp);
        stbtt_aligned_quad q;
        float px = pen_x;
        stbtt_GetPackedQuad(fo->ch, fo->atlas_w, fo->atlas_h, gi, &px, &baseline, &q, 1);
        pen_x = px;
        int x0 = (int)floorf(q.x0), y0 = (int)floorf(q.y0);
        int x1 = (int)ceilf(q.x1), y1 = (int)ceilf(q.y1);
        if (x0 < g_clip_x || y0 < g_clip_y || x1 > g_clip_x + g_clip_w || y1 > g_clip_y + g_clip_h) {
            if (x0 >= g_clip_x + g_clip_w || y0 >= g_clip_y + g_clip_h || x1 <= g_clip_x || y1 <= g_clip_y) continue;
        }
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > SCREEN_W) x1 = SCREEN_W;
        if (y1 > SCREEN_H) y1 = SCREEN_H;
        float qw = q.x1 - q.x0, qh = q.y1 - q.y0;
        if (qw <= 0 || qh <= 0) continue;
        float sspan = (q.s1 - q.s0) * fo->atlas_w;
        float tspan = (q.t1 - q.t0) * fo->atlas_h;
        float sbase = q.s0 * fo->atlas_w - 0.5f;
        float tbase = q.t0 * fo->atlas_h - 0.5f;
        uint32_t rgb = (color & 0x00FFFFFFu) | 0xFF000000u;
        for (int yy = y0; yy < y1; yy++) {
            if (yy < g_clip_y || yy >= g_clip_y + g_clip_h) continue;
            float v = (yy + 0.5f - q.y0) / qh;
            float fy = tbase + v * tspan;
            uint32_t* row = (uint32_t*)(g_fb_bytes + (size_t)yy * (SCREEN_W * 4));
            for (int xx = x0; xx < x1; xx++) {
                if (xx < g_clip_x || xx >= g_clip_x + g_clip_w) continue;
                float u = (xx + 0.5f - q.x0) / qw;
                float fx = sbase + u * sspan;
                float av = font_alpha_bilinear(fo, fx, fy);
                uint32_t a = ((uint32_t)(av + 0.5f) * base_a) / 255;
                if (a) row[xx] = blend(row[xx], rgb, a);
            }
        }
    }
}

void gfx_text_wrap(int x, int y, int max_w, FontId font, const char* text, uint32_t color, int max_lines)
{
    if (!text || max_lines <= 0) return;
    int lh = gfx_line_height(font) + 2;
    char line[512];
    size_t lo = 0;
    int lines = 0;
    const char* p = text;
    while (*p && lines < max_lines) {
        const char* word_end = p;
        while (*word_end && *word_end != ' ' && *word_end != '\n') word_end++;
        size_t wl = (size_t)(word_end - p);
        if (lo + wl + 1 >= sizeof line) {
            line[lo] = 0;
            gfx_text(x, y + lines * lh, font, line, color);
            lines++; lo = 0;
            if (lines >= max_lines) break;
        }
        if (lo > 0) {
            /* test adding space + word */
            line[lo] = ' ';
            memcpy(line + lo + 1, p, wl);
            line[lo + 1 + wl] = 0;
            if (gfx_text_width(font, line) > max_w) {
                line[lo] = 0;
                gfx_text(x, y + lines * lh, font, line, color);
                lines++; lo = 0;
                continue;
            }
            lo += 1 + wl;
        } else {
            memcpy(line, p, wl);
            lo = wl;
            line[lo] = 0;
        }
        if (*word_end == '\n') {
            line[lo] = 0;
            gfx_text(x, y + lines * lh, font, line, color);
            lines++; lo = 0;
            p = word_end + 1;
        } else {
            p = word_end;
            if (*p == ' ') p++;
        }
    }
    if (lo > 0 && lines < max_lines) {
        line[lo] = 0;
        gfx_text(x, y + lines * lh, font, line, color);
    }
}

int gfx_text_ellipsis(int x, int y, int max_w, FontId font, const char* text, uint32_t color)
{
    if (!text) return 0;
    if (gfx_text_width(font, text) <= max_w) {
        gfx_text(x, y, font, text, color);
        return gfx_text_width(font, text);
    }
    char buf[512];
    sh_strcpy(buf, sizeof buf, text);
    size_t n = strlen(buf);
    while (n > 1) {
        n--;
        while (n > 0 && (((unsigned char)buf[n] & 0xC0) == 0x80)) n--;
        buf[n] = 0;
        char test[520];
        snprintf(test, sizeof test, "%s...", buf);
        if (gfx_text_width(font, test) <= max_w) {
            gfx_text(x, y, font, test, color);
            return gfx_text_width(font, test);
        }
    }
    return 0;
}

bool gfx_image_load_file(const char* path, Image* out)
{
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 8 * 1024 * 1024) { fclose(f); return false; }
    uint8_t* buf = (uint8_t*)malloc((size_t)sz);
    if (!buf) { fclose(f); return false; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return false; }
    fclose(f);
    bool ok = gfx_image_load_mem(buf, (int)sz, out, 0);
    free(buf);
    return ok;
}

bool gfx_image_load_mem(const uint8_t* data, int len, Image* out, int target_size)
{
    int w, h, comp;
    unsigned char* px = stbi_load_from_memory(data, len, &w, &h, &comp, 4);
    if (!px) return false;
    if (target_size > 0 && (w != target_size || h != target_size)) {
        uint8_t* dst = (uint8_t*)malloc((size_t)target_size * (size_t)target_size * 4);
        if (!dst) { stbi_image_free(px); return false; }
        for (int y = 0; y < target_size; y++) {
            for (int x = 0; x < target_size; x++) {
                float sx = ((float)x + 0.5f) * (float)w / (float)target_size - 0.5f;
                float sy = ((float)y + 0.5f) * (float)h / (float)target_size - 0.5f;
                int x0 = (int)floorf(sx), y0 = (int)floorf(sy);
                float fx = sx - x0, fy = sy - y0;
                float r = 0, g = 0, b = 0, a = 0;
                for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) {
                    int xi = x0 + i, yi = y0 + j;
                    if (xi < 0) xi = 0; if (xi >= w) xi = w - 1;
                    if (yi < 0) yi = 0; if (yi >= h) yi = h - 1;
                    float wgt = (i ? fx : 1 - fx) * (j ? fy : 1 - fy);
                    const uint8_t* p = px + ((size_t)yi * w + xi) * 4;
                    r += p[0] * wgt; g += p[1] * wgt; b += p[2] * wgt; a += p[3] * wgt;
                }
                uint8_t* d = dst + ((size_t)y * target_size + x) * 4;
                d[0] = (uint8_t)r; d[1] = (uint8_t)g; d[2] = (uint8_t)b; d[3] = (uint8_t)a;
            }
        }
        stbi_image_free(px);
        out->px = dst; out->w = target_size; out->h = target_size;
    } else {
        out->px = px; out->w = w; out->h = h;
    }
    return true;
}

void gfx_image_free(Image* img)
{
    if (img && img->px) { free(img->px); img->px = NULL; img->w = img->h = 0; }
}

bool gfx_gif_load_file(const char* path, Gif* out)
{
    if (!out) return false;
    memset(out, 0, sizeof *out);
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 8 * 1024 * 1024) { fclose(f); return false; }
    uint8_t* buf = (uint8_t*)malloc((size_t)sz);
    if (!buf) { fclose(f); return false; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return false; }
    fclose(f);

    int w = 0, h = 0, z = 0, comp = 0;
    int* delays = NULL;
    unsigned char* px = stbi_load_gif_from_memory(buf, (int)sz, &delays, &w, &h, &z, &comp, 4);
    free(buf);
    if (!px || w <= 0 || h <= 0 || z <= 0) {
        if (px) stbi_image_free(px);
        free(delays);
        return false;
    }
    out->frames = (Image*)calloc((size_t)z, sizeof(Image));
    out->delays = (int*)calloc((size_t)z, sizeof(int));
    if (!out->frames || !out->delays) {
        stbi_image_free(px);
        free(delays);
        free(out->frames);
        free(out->delays);
        memset(out, 0, sizeof *out);
        return false;
    }
    out->data = px;
    out->count = z;
    size_t stride = (size_t)w * (size_t)h * 4;
    for (int i = 0; i < z; i++) {
        out->frames[i].px = px + (size_t)i * stride;
        out->frames[i].w = w;
        out->frames[i].h = h;
        out->delays[i] = (delays && delays[i] > 0) ? delays[i] : 80;
    }
    free(delays);
    return true;
}

void gfx_gif_free(Gif* gif)
{
    if (!gif) return;
    free(gif->frames);
    free(gif->delays);
    if (gif->data) stbi_image_free(gif->data);
    memset(gif, 0, sizeof *gif);
}

void gfx_image_draw(const Image* img, int x, int y, int w, int h)
{
    if (!g_fb_bytes) return;
    if (!img || !img->px || img->w <= 0 || img->h <= 0) return;
    for (int yy = 0; yy < h; yy++) {
        int py = y + yy;
        if (py < g_clip_y || py >= g_clip_y + g_clip_h || py < 0 || py >= SCREEN_H) continue;
        uint32_t* row = (uint32_t*)(g_fb_bytes + (size_t)py * (SCREEN_W * 4));
        int sy = yy * img->h / h;
        for (int xx = 0; xx < w; xx++) {
            int px = x + xx;
            if (px < g_clip_x || px >= g_clip_x + g_clip_w || px < 0 || px >= SCREEN_W) continue;
            int sx = xx * img->w / w;
            const uint8_t* p = img->px + ((size_t)sy * img->w + sx) * 4;
            uint32_t color = RGBA(p[0], p[1], p[2], 255);
            row[px] = (p[3] == 255) ? color : blend(row[px], color, p[3]);
        }
    }
}

void gfx_image_draw_round(const Image* img, int x, int y, int w, int h, int r)
{
    if (!g_fb_bytes) return;
    if (!img || !img->px) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    for (int yy = 0; yy < h; yy++) {
        int py = y + yy;
        if (py < g_clip_y || py >= g_clip_y + g_clip_h || py < 0 || py >= SCREEN_H) continue;
        uint32_t* row = (uint32_t*)(g_fb_bytes + (size_t)py * (SCREEN_W * 4));
        int sy = yy * img->h / h;
        for (int xx = 0; xx < w; xx++) {
            int px = x + xx;
            if (px < g_clip_x || px >= g_clip_x + g_clip_w || px < 0 || px >= SCREEN_W) continue;
            int dx = 0, dy = 0;
            if (xx < r) dx = r - xx; else if (xx >= w - r) dx = xx - (w - r - 1);
            if (yy < r) dy = r - yy; else if (yy >= h - r) dy = yy - (h - r - 1);
            if (dx > 0 && dy > 0) {
                float d = sqrtf((float)(dx * dx + dy * dy));
                if (d > (float)r + 0.5f) continue;
            }
            int sx = xx * img->w / w;
            const uint8_t* p = img->px + ((size_t)sy * img->w + sx) * 4;
            if (p[3] == 0) continue;
            row[px] = blend(row[px], RGBA(p[0], p[1], p[2], 255), p[3]);
        }
    }
}

void gfx_cover(const Image* img, int x, int y, int w, int h, int r)
{
    (void)r;
    if (!g_fb_bytes) return;
    if (!img || !img->px) return;
    /* center-crop cover */
    float scale = (float)w / (float)img->w;
    if ((float)h / (float)img->h > scale) scale = (float)h / (float)img->h;
    int sw = (int)(w / scale);
    int sh = (int)(h / scale);
    int ox = (img->w - sw) / 2;
    int oy = (img->h - sh) / 2;
    for (int yy = 0; yy < h; yy++) {
        int py = y + yy;
        if (py < g_clip_y || py >= g_clip_y + g_clip_h || py < 0 || py >= SCREEN_H) continue;
        uint32_t* row = (uint32_t*)(g_fb_bytes + (size_t)py * (SCREEN_W * 4));
        int sy = oy + yy * sh / h;
        for (int xx = 0; xx < w; xx++) {
            int px = x + xx;
            if (px < g_clip_x || px >= g_clip_x + g_clip_w || px < 0 || px >= SCREEN_W) continue;
            int sx = ox + xx * sw / w;
            const uint8_t* p = img->px + ((size_t)sy * img->w + sx) * 4;
            if (p[3] == 0) continue;
            row[px] = blend(row[px], RGBA(p[0], p[1], p[2], 255), p[3]);
        }
    }
}
