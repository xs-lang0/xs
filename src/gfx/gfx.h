#ifndef XS_GFX_H
#define XS_GFX_H

#include <stdint.h>
#include <stddef.h>

/* Pixels are 0xAARRGGBB. Everything draws into a canvas in memory; a
   window only shows one (see gfx_platform.h). */
typedef struct {
    int       w, h;
    uint32_t *px;
} GfxCanvas;

GfxCanvas *gfx_canvas_new(int w, int h);
void       gfx_canvas_free(GfxCanvas *c);
GfxCanvas *gfx_canvas_copy(const GfxCanvas *c);

static inline uint32_t gfx_rgba(int r, int g, int b, int a) {
    #define GFX_CLAMP(v) ((v) < 0 ? 0 : (v) > 255 ? 255 : (v))
    return (uint32_t)GFX_CLAMP(a) << 24 | (uint32_t)GFX_CLAMP(r) << 16 |
           (uint32_t)GFX_CLAMP(g) << 8 | (uint32_t)GFX_CLAMP(b);
    #undef GFX_CLAMP
}

void gfx_clear(GfxCanvas *c, uint32_t color);
void gfx_pixel(GfxCanvas *c, int x, int y, uint32_t color);
uint32_t gfx_get(const GfxCanvas *c, int x, int y);
void gfx_line(GfxCanvas *c, int x0, int y0, int x1, int y1, uint32_t color);
void gfx_rect(GfxCanvas *c, int x, int y, int w, int h, uint32_t color);
void gfx_frame(GfxCanvas *c, int x, int y, int w, int h, uint32_t color);
void gfx_circle(GfxCanvas *c, int cx, int cy, int r, uint32_t color);
void gfx_ring(GfxCanvas *c, int cx, int cy, int r, uint32_t color);
void gfx_ellipse(GfxCanvas *c, int cx, int cy, int rx, int ry, uint32_t color);
void gfx_triangle(GfxCanvas *c, int x0, int y0, int x1, int y1, int x2, int y2, uint32_t color);

/* the built-in 5x7 font: glyphs advance 6 pixels, lines 8, times size */
void gfx_text(GfxCanvas *c, int x, int y, const char *s, uint32_t color, int size);
void gfx_text_size(const char *s, int size, int *w, int *h);

/* src (or the part sx, sy, sw, sh of it) onto dst at x, y */
void gfx_blit(GfxCanvas *dst, const GfxCanvas *src, int x, int y,
              int sx, int sy, int sw, int sh);
GfxCanvas *gfx_scaled(const GfxCanvas *c, int w, int h);
GfxCanvas *gfx_flipped(const GfxCanvas *c, int horizontal);

/* PNG or BMP from memory; NULL (with a reason in *err) if it can't be read */
GfxCanvas *gfx_decode_image(const unsigned char *d, size_t n, const char **err);
/* a PNG of the canvas, malloc'd */
unsigned char *gfx_encode_png(const GfxCanvas *c, size_t *out_len);

#endif
