#ifndef SAVEHUB_GFX_H
#define SAVEHUB_GFX_H

#include <switch.h>
#include <stdint.h>
#include <stdbool.h>

#define SCREEN_W 1280
#define SCREEN_H 720

#define RGBA(r,g,b,a) ((uint32_t)(r) | ((uint32_t)(g) << 8) | ((uint32_t)(b) << 16) | ((uint32_t)(a) << 24))

typedef enum { FONT_SMALL = 0, FONT_BODY = 1, FONT_HEAD = 2, FONT_HERO = 3, FONT_COUNT = 4 } FontId;

typedef struct {
    uint8_t* px;   /* RGBA */
    int w, h;
} Image;

typedef struct {
    Image* frames;
    int* delays; /* ms per frame */
    int count;
    uint8_t* data; /* backing buffer for all frames */
} Gif;

int  gfx_init(void);
void gfx_exit(void);
uint32_t* gfx_begin(void);
void gfx_end(void);
void gfx_set_clip(int x, int y, int w, int h);
void gfx_reset_clip(void);

void gfx_fill(int x, int y, int w, int h, uint32_t color);
void gfx_rect(int x, int y, int w, int h, uint32_t color, int thickness);
void gfx_rrect(int x, int y, int w, int h, int radius, uint32_t color);
void gfx_rrect_line(int x, int y, int w, int h, int radius, uint32_t color, int thickness);
void gfx_gradient_h(int x, int y, int w, int h, uint32_t c1, uint32_t c2);

void gfx_text(int x, int y, FontId font, const char* text, uint32_t color);
int  gfx_text_width(FontId font, const char* text);
int  gfx_line_height(FontId font);
void gfx_text_wrap(int x, int y, int max_w, FontId font, const char* text, uint32_t color, int max_lines);
int  gfx_text_ellipsis(int x, int y, int max_w, FontId font, const char* text, uint32_t color);

bool gfx_image_load_file(const char* path, Image* out);
bool gfx_image_load_mem(const uint8_t* data, int len, Image* out, int target_size);
void gfx_image_free(Image* img);
bool gfx_gif_load_file(const char* path, Gif* out);
void gfx_gif_free(Gif* gif);
void gfx_image_draw(const Image* img, int x, int y, int w, int h);
void gfx_image_draw_round(const Image* img, int x, int y, int w, int h, int radius);
void gfx_cover(const Image* img, int x, int y, int w, int h, int radius);

#endif
