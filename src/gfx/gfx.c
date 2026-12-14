#include "gfx/gfx.h"
#include "gzip.h"

#include <stdlib.h>
#include <string.h>

GfxCanvas *gfx_canvas_new(int w, int h) {
    if (w < 0) w = 0;
    if (h < 0) h = 0;
    GfxCanvas *c = malloc(sizeof *c);
    if (!c) return NULL;
    c->w = w;
    c->h = h;
    c->px = calloc((size_t)w * (size_t)h + 1, sizeof(uint32_t));
    if (!c->px) { free(c); return NULL; }
    return c;
}

void gfx_canvas_free(GfxCanvas *c) {
    if (!c) return;
    free(c->px);
    free(c);
}

GfxCanvas *gfx_canvas_copy(const GfxCanvas *c) {
    GfxCanvas *n = gfx_canvas_new(c->w, c->h);
    if (n) memcpy(n->px, c->px, (size_t)c->w * (size_t)c->h * sizeof(uint32_t));
    return n;
}

/* ---- pixels ---------------------------------------------------------- */

/* src over dst, colours not premultiplied; alpha 255 replaces, 0 leaves
   dst alone */
static inline uint32_t blend(uint32_t dst, uint32_t src) {
    uint32_t a = src >> 24, da = dst >> 24;
    if (a == 255 || da == 0) return src;
    if (a == 0) return dst;
    uint32_t na = 255 - a;
    if (da == 255) {
        uint32_t r = (((src >> 16) & 255) * a + ((dst >> 16) & 255) * na + 127) / 255;
        uint32_t g = (((src >> 8) & 255) * a + ((dst >> 8) & 255) * na + 127) / 255;
        uint32_t b = ((src & 255) * a + (dst & 255) * na + 127) / 255;
        return 0xff000000u | r << 16 | g << 8 | b;
    }
    /* both see-through: weigh each colour by how much of it shows */
    uint32_t wd = da * na;                    /* dst's share, times 255 */
    uint32_t ws = a * 255;                    /* src's share, times 255 */
    uint32_t sum = ws + wd;                   /* the result's alpha, times 255 */
    uint32_t r = (((src >> 16) & 255) * ws + ((dst >> 16) & 255) * wd + sum / 2) / sum;
    uint32_t g = (((src >> 8) & 255) * ws + ((dst >> 8) & 255) * wd + sum / 2) / sum;
    uint32_t b = ((src & 255) * ws + (dst & 255) * wd + sum / 2) / sum;
    uint32_t oa = (sum + 127) / 255;
    return oa << 24 | r << 16 | g << 8 | b;
}

static inline void put(GfxCanvas *c, int x, int y, uint32_t color) {
    if ((unsigned)x >= (unsigned)c->w || (unsigned)y >= (unsigned)c->h) return;
    uint32_t *p = &c->px[(size_t)y * (size_t)c->w + (size_t)x];
    *p = blend(*p, color);
}

/* x0..x1 inclusive on row y, clipped */
static void hspan(GfxCanvas *c, int x0, int x1, int y, uint32_t color) {
    if ((unsigned)y >= (unsigned)c->h) return;
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    if (x0 < 0) x0 = 0;
    if (x1 >= c->w) x1 = c->w - 1;
    if (x0 > x1) return;
    uint32_t *p = &c->px[(size_t)y * (size_t)c->w];
    if (color >> 24 == 255) {
        for (int x = x0; x <= x1; x++) p[x] = color;
    } else if (color >> 24) {
        for (int x = x0; x <= x1; x++) p[x] = blend(p[x], color);
    }
}

void gfx_clear(GfxCanvas *c, uint32_t color) {
    size_t n = (size_t)c->w * (size_t)c->h;
    for (size_t i = 0; i < n; i++) c->px[i] = color;
}

/* sets the pixel outright, alpha and all, so get() gives back what was put */
void gfx_pixel(GfxCanvas *c, int x, int y, uint32_t color) {
    if ((unsigned)x >= (unsigned)c->w || (unsigned)y >= (unsigned)c->h) return;
    c->px[(size_t)y * (size_t)c->w + (size_t)x] = color;
}

uint32_t gfx_get(const GfxCanvas *c, int x, int y) {
    if ((unsigned)x >= (unsigned)c->w || (unsigned)y >= (unsigned)c->h) return 0;
    return c->px[(size_t)y * (size_t)c->w + (size_t)x];
}

/* ---- shapes ---------------------------------------------------------- */

void gfx_line(GfxCanvas *c, int x0, int y0, int x1, int y1, uint32_t color) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        put(c, x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void gfx_rect(GfxCanvas *c, int x, int y, int w, int h, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    int y0 = y < 0 ? 0 : y, y1 = y + h > c->h ? c->h : y + h;
    for (int yy = y0; yy < y1; yy++) hspan(c, x, x + w - 1, yy, color);
}

void gfx_frame(GfxCanvas *c, int x, int y, int w, int h, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    hspan(c, x, x + w - 1, y, color);
    if (h > 1) hspan(c, x, x + w - 1, y + h - 1, color);
    for (int yy = y + 1; yy < y + h - 1; yy++) {
        put(c, x, yy, color);
        if (w > 1) put(c, x + w - 1, yy, color);
    }
}

static int isqrt(long long v) {
    if (v <= 0) return 0;
    long long r = 0, bit = 1LL << 62;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return (int)r;
}

/* how far a disc of radius r reaches across on row dy (the rows past r: -1) */
static int disc_half(int r, int dy) {
    if (dy < 0) dy = -dy;
    if (dy > r) return -1;
    return isqrt((long long)r * r + r - (long long)dy * dy);
}

void gfx_circle(GfxCanvas *c, int cx, int cy, int r, uint32_t color) {
    if (r < 0) return;
    for (int dy = -r; dy <= r; dy++) {
        int h = disc_half(r, dy);
        hspan(c, cx - h, cx + h, cy + dy, color);
    }
}

/* the disc of radius r less the disc of r - 1: one pixel wide, each
   pixel drawn once, so a translucent ring has no darker spots */
void gfx_ring(GfxCanvas *c, int cx, int cy, int r, uint32_t color) {
    if (r < 0) return;
    for (int dy = -r; dy <= r; dy++) {
        int o = disc_half(r, dy);
        int in = r > 0 ? disc_half(r - 1, dy) : -1;
        if (in < 0) { hspan(c, cx - o, cx + o, cy + dy, color); continue; }
        if (o <= in) continue;
        hspan(c, cx - o, cx - in - 1, cy + dy, color);
        hspan(c, cx + in + 1, cx + o, cy + dy, color);
    }
}

void gfx_ellipse(GfxCanvas *c, int cx, int cy, int rx, int ry, uint32_t color) {
    if (rx < 0 || ry < 0) return;
    if (ry == 0) { hspan(c, cx - rx, cx + rx, cy, color); return; }
    for (int dy = -ry; dy <= ry; dy++) {
        /* x^2/rx^2 + y^2/ry^2 <= 1, with the same half-pixel slack as discs */
        long long num = (long long)rx * rx * ((long long)ry * ry + ry - (long long)dy * dy);
        int h = num <= 0 ? 0 : isqrt(num / ((long long)ry * ry));
        hspan(c, cx - h, cx + h, cy + dy, color);
    }
}

/* which side of a->b the point p (in half pixels) is on */
static long long edge_fn(int ax, int ay, int bx, int by, long long px, long long py) {
    return (long long)(bx - ax) * (py - 2LL * ay) - (long long)(by - ay) * (px - 2LL * ax);
}

void gfx_triangle(GfxCanvas *c, int x0, int y0, int x1, int y1, int x2, int y2, uint32_t color) {
    long long area = (long long)(x1 - x0) * (y2 - y0) - (long long)(y1 - y0) * (x2 - x0);
    if (area == 0) return;
    if (area < 0) { int t = x1; x1 = x2; x2 = t; t = y1; y1 = y2; y2 = t; }
    int minx = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    int maxx = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    int miny = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    int maxy = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    if (minx < 0) minx = 0;
    if (miny < 0) miny = 0;
    if (maxx > c->w - 1) maxx = c->w - 1;
    if (maxy > c->h - 1) maxy = c->h - 1;
    int ex[3][4] = { { x0, y0, x1, y1 }, { x1, y1, x2, y2 }, { x2, y2, x0, y0 } };
    /* a centre exactly on an edge belongs to one of the two triangles
       sharing it: the one whose edge runs down (or right, when flat) */
    int owns[3];
    for (int k = 0; k < 3; k++) {
        int dx = ex[k][2] - ex[k][0], dy = ex[k][3] - ex[k][1];
        owns[k] = dy > 0 || (dy == 0 && dx > 0);
    }
    for (int y = miny; y <= maxy; y++) {
        int start = -1;
        for (int x = minx; x <= maxx; x++) {
            long long px = 2LL * x + 1, py = 2LL * y + 1;
            int in = 1;
            for (int k = 0; k < 3 && in; k++) {
                long long e = edge_fn(ex[k][0], ex[k][1], ex[k][2], ex[k][3], px, py);
                if (e < 0 || (e == 0 && !owns[k])) in = 0;
            }
            if (in && start < 0) start = x;
            if (!in && start >= 0) { hspan(c, start, x - 1, y, color); start = -1; }
        }
        if (start >= 0) hspan(c, start, maxx, y, color);
    }
}

/* ---- text ------------------------------------------------------------ */

static const uint8_t FONT[95][7] = {
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04},
    {0x0a, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x0a, 0x0a, 0x1f, 0x0a, 0x1f, 0x0a, 0x0a},
    {0x04, 0x0f, 0x14, 0x0e, 0x05, 0x1e, 0x04},
    {0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03},
    {0x0c, 0x12, 0x14, 0x08, 0x15, 0x12, 0x0d},
    {0x04, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02},
    {0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08},
    {0x00, 0x04, 0x15, 0x0e, 0x15, 0x04, 0x00},
    {0x00, 0x04, 0x04, 0x1f, 0x04, 0x04, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x06, 0x04, 0x08},
    {0x00, 0x00, 0x00, 0x1f, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x0c},
    {0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x00},
    {0x0e, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0e},
    {0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e},
    {0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f},
    {0x1e, 0x01, 0x01, 0x0e, 0x01, 0x01, 0x1e},
    {0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02},
    {0x1f, 0x10, 0x1e, 0x01, 0x01, 0x11, 0x0e},
    {0x06, 0x08, 0x10, 0x1e, 0x11, 0x11, 0x0e},
    {0x1f, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
    {0x0e, 0x11, 0x11, 0x0e, 0x11, 0x11, 0x0e},
    {0x0e, 0x11, 0x11, 0x0f, 0x01, 0x02, 0x0c},
    {0x00, 0x0c, 0x0c, 0x00, 0x0c, 0x0c, 0x00},
    {0x00, 0x0c, 0x0c, 0x00, 0x0c, 0x04, 0x08},
    {0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02},
    {0x00, 0x00, 0x1f, 0x00, 0x1f, 0x00, 0x00},
    {0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08},
    {0x0e, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04},
    {0x0e, 0x11, 0x17, 0x15, 0x17, 0x10, 0x0e},
    {0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11},
    {0x1e, 0x11, 0x11, 0x1e, 0x11, 0x11, 0x1e},
    {0x0e, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0e},
    {0x1c, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1c},
    {0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f},
    {0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x10},
    {0x0e, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0f},
    {0x11, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11},
    {0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e},
    {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0c},
    {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11},
    {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f},
    {0x11, 0x1b, 0x15, 0x15, 0x11, 0x11, 0x11},
    {0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11},
    {0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e},
    {0x1e, 0x11, 0x11, 0x1e, 0x10, 0x10, 0x10},
    {0x0e, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0d},
    {0x1e, 0x11, 0x11, 0x1e, 0x14, 0x12, 0x11},
    {0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e},
    {0x1f, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04},
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e},
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x0a, 0x04},
    {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0a},
    {0x11, 0x11, 0x0a, 0x04, 0x0a, 0x11, 0x11},
    {0x11, 0x11, 0x11, 0x0a, 0x04, 0x04, 0x04},
    {0x1f, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1f},
    {0x0e, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0e},
    {0x00, 0x10, 0x08, 0x04, 0x02, 0x01, 0x00},
    {0x0e, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0e},
    {0x04, 0x0a, 0x11, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1f},
    {0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x0e, 0x01, 0x0f, 0x11, 0x0f},
    {0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x1e},
    {0x00, 0x00, 0x0e, 0x10, 0x10, 0x11, 0x0e},
    {0x01, 0x01, 0x0d, 0x13, 0x11, 0x11, 0x0f},
    {0x00, 0x00, 0x0e, 0x11, 0x1f, 0x10, 0x0e},
    {0x06, 0x09, 0x08, 0x1c, 0x08, 0x08, 0x08},
    {0x00, 0x0f, 0x11, 0x11, 0x0f, 0x01, 0x0e},
    {0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x11},
    {0x04, 0x00, 0x0c, 0x04, 0x04, 0x04, 0x0e},
    {0x02, 0x00, 0x06, 0x02, 0x02, 0x12, 0x0c},
    {0x10, 0x10, 0x12, 0x14, 0x18, 0x14, 0x12},
    {0x0c, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e},
    {0x00, 0x00, 0x1a, 0x15, 0x15, 0x11, 0x11},
    {0x00, 0x00, 0x16, 0x19, 0x11, 0x11, 0x11},
    {0x00, 0x00, 0x0e, 0x11, 0x11, 0x11, 0x0e},
    {0x00, 0x00, 0x1e, 0x11, 0x1e, 0x10, 0x10},
    {0x00, 0x00, 0x0d, 0x13, 0x0f, 0x01, 0x01},
    {0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10},
    {0x00, 0x00, 0x0e, 0x10, 0x0e, 0x01, 0x1e},
    {0x08, 0x08, 0x1c, 0x08, 0x08, 0x09, 0x06},
    {0x00, 0x00, 0x11, 0x11, 0x11, 0x13, 0x0d},
    {0x00, 0x00, 0x11, 0x11, 0x11, 0x0a, 0x04},
    {0x00, 0x00, 0x11, 0x11, 0x15, 0x15, 0x0a},
    {0x00, 0x00, 0x11, 0x0a, 0x04, 0x0a, 0x11},
    {0x00, 0x00, 0x11, 0x11, 0x0f, 0x01, 0x0e},
    {0x00, 0x00, 0x1f, 0x02, 0x04, 0x08, 0x1f},
    {0x02, 0x04, 0x04, 0x08, 0x04, 0x04, 0x02},
    {0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04},
    {0x08, 0x04, 0x04, 0x02, 0x04, 0x04, 0x08},
    {0x00, 0x00, 0x08, 0x15, 0x02, 0x00, 0x00},
};

void gfx_text_size(const char *s, int size, int *w, int *h) {
    if (size < 1) size = 1;
    int lines = 1, col = 0, widest = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '\n') { lines++; col = 0; continue; }
        if (*p >= 0x80 && (*p & 0xC0) == 0x80) continue;   /* rest of a UTF-8 sequence */
        col += *p == '\t' ? 4 - col % 4 : 1;
        if (col > widest) widest = col;
    }
    *w = widest ? (widest * 6 - 1) * size : 0;
    *h = (lines * 8 - 1) * size;
}

void gfx_text(GfxCanvas *c, int x, int y, const char *s, uint32_t color, int size) {
    if (size < 1) size = 1;
    int cx = x, col = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned ch = *p;
        if (ch == '\n') { y += 8 * size; cx = x; col = 0; continue; }
        if (ch == '\t') { int n = 4 - col % 4; cx += 6 * size * n; col += n; continue; }
        if (ch >= 0x80) {
            if ((ch & 0xC0) == 0x80) continue;   /* one box per character, not per byte */
            ch = '?';
        }
        if (ch < 32 || ch > 126) ch = '?';
        const uint8_t *g = FONT[ch - 32];
        for (int row = 0; row < 7; row++)
            for (int bit = 0; bit < 5; bit++)
                if (g[row] & (0x10 >> bit))
                    gfx_rect(c, cx + bit * size, y + row * size, size, size, color);
        cx += 6 * size;
        col++;
    }
}

/* ---- images ---------------------------------------------------------- */

void gfx_blit(GfxCanvas *dst, const GfxCanvas *src, int x, int y,
              int sx, int sy, int sw, int sh) {
    /* clip the source part to the source, then the result to dst */
    if (sx < 0) { sw += sx; x -= sx; sx = 0; }
    if (sy < 0) { sh += sy; y -= sy; sy = 0; }
    if (sx + sw > src->w) sw = src->w - sx;
    if (sy + sh > src->h) sh = src->h - sy;
    if (x < 0) { sw += x; sx -= x; x = 0; }
    if (y < 0) { sh += y; sy -= y; y = 0; }
    if (x + sw > dst->w) sw = dst->w - x;
    if (y + sh > dst->h) sh = dst->h - y;
    if (sw <= 0 || sh <= 0) return;
    for (int row = 0; row < sh; row++) {
        const uint32_t *s = &src->px[(size_t)(sy + row) * (size_t)src->w + (size_t)sx];
        uint32_t *d = &dst->px[(size_t)(y + row) * (size_t)dst->w + (size_t)x];
        for (int col = 0; col < sw; col++) d[col] = blend(d[col], s[col]);
    }
}

GfxCanvas *gfx_scaled(const GfxCanvas *c, int w, int h) {
    GfxCanvas *n = gfx_canvas_new(w, h);
    if (!n || !c->w || !c->h) return n;
    for (int y = 0; y < h; y++) {
        int syy = (int)((long long)y * c->h / h);
        for (int x = 0; x < w; x++) {
            int sxx = (int)((long long)x * c->w / w);
            n->px[(size_t)y * (size_t)w + (size_t)x] = c->px[(size_t)syy * (size_t)c->w + (size_t)sxx];
        }
    }
    return n;
}

GfxCanvas *gfx_flipped(const GfxCanvas *c, int horizontal) {
    GfxCanvas *n = gfx_canvas_new(c->w, c->h);
    if (!n) return NULL;
    for (int y = 0; y < c->h; y++)
        for (int x = 0; x < c->w; x++) {
            int fx = horizontal ? c->w - 1 - x : x;
            int fy = horizontal ? y : c->h - 1 - y;
            n->px[(size_t)y * (size_t)c->w + (size_t)x] = c->px[(size_t)fy * (size_t)c->w + (size_t)fx];
        }
    return n;
}

/* ---- PNG ------------------------------------------------------------- */

static uint32_t be32(const unsigned char *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static int paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    if (pa <= pb && pa <= pc) return a;
    return pb <= pc ? b : c;
}

/* undo the filter on each of h rows of rowbytes (bpp bytes a pixel) */
static int unfilter(unsigned char *d, size_t avail, int rowbytes, int h, int bpp, unsigned char *out) {
    unsigned char *prev = NULL;
    for (int y = 0; y < h; y++) {
        size_t at = (size_t)y * (size_t)(rowbytes + 1);
        if (at + (size_t)rowbytes + 1 > avail) return -1;
        int ft = d[at];
        unsigned char *row = d + at + 1, *o = out + (size_t)y * (size_t)rowbytes;
        for (int i = 0; i < rowbytes; i++) {
            int a = i >= bpp ? o[i - bpp] : 0;
            int b = prev ? prev[i] : 0;
            int c = prev && i >= bpp ? prev[i - bpp] : 0;
            int v = row[i];
            switch (ft) {
            case 0: break;
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) / 2; break;
            case 4: v += paeth(a, b, c); break;
            default: return -1;
            }
            o[i] = (unsigned char)v;
        }
        prev = o;
    }
    return 0;
}

static GfxCanvas *decode_png(const unsigned char *d, size_t n, const char **err) {
    *err = "not a PNG it can read";
    size_t p = 8;
    int w = 0, h = 0, depth = 0, ctype = 0, interlace = 0;
    unsigned char pal[256][4];
    int npal = 0, have_key = 0;
    int key[3] = { 0, 0, 0 };
    unsigned char *idat = NULL;
    size_t nidat = 0;
    for (int i = 0; i < 256; i++) { pal[i][0] = pal[i][1] = pal[i][2] = 0; pal[i][3] = 255; }
    while (p + 12 <= n) {
        uint32_t len = be32(d + p);
        const unsigned char *type = d + p + 4, *body = d + p + 8;
        if (len > n - p - 12) { free(idat); return NULL; }
        if (!memcmp(type, "IHDR", 4) && len >= 13) {
            w = (int)be32(body); h = (int)be32(body + 4);
            depth = body[8]; ctype = body[9]; interlace = body[12];
        } else if (!memcmp(type, "PLTE", 4)) {
            npal = (int)(len / 3) > 256 ? 256 : (int)(len / 3);
            for (int i = 0; i < npal; i++) { pal[i][0] = body[i*3]; pal[i][1] = body[i*3+1]; pal[i][2] = body[i*3+2]; }
        } else if (!memcmp(type, "tRNS", 4)) {
            if (ctype == 3) for (uint32_t i = 0; i < len && i < 256; i++) pal[i][3] = body[i];
            else if (ctype == 0 && len >= 2) { have_key = 1; key[0] = body[0] << 8 | body[1]; }
            else if (ctype == 2 && len >= 6) {
                have_key = 1;
                for (int k = 0; k < 3; k++) key[k] = body[k*2] << 8 | body[k*2+1];
            }
        } else if (!memcmp(type, "IDAT", 4)) {
            unsigned char *g = realloc(idat, nidat + len + 1);
            if (!g) { free(idat); *err = "out of memory"; return NULL; }
            idat = g;
            memcpy(idat + nidat, body, len);
            nidat += len;
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        }
        p += 12 + len;
    }
    int chans = ctype == 0 ? 1 : ctype == 2 ? 3 : ctype == 3 ? 1 : ctype == 4 ? 2 : ctype == 6 ? 4 : 0;
    if (!chans || w <= 0 || h <= 0 || !idat || nidat < 2 || (idat[0] & 15) != 8 ||
        !(depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16) ||
        (long long)w * h > (1LL << 28)) {
        free(idat);
        return NULL;
    }
    size_t raw_n = 0;
    unsigned char *raw = xs_inflate(idat + 2, nidat - 2, &raw_n);
    free(idat);
    if (!raw) { *err = "PNG data is corrupt"; return NULL; }
    GfxCanvas *c = gfx_canvas_new(w, h);
    if (!c) { free(raw); *err = "out of memory"; return NULL; }

    int bitspp = chans * depth, bpp = bitspp >= 8 ? bitspp / 8 : 1;
    static const int A7[7][4] = { {0,0,8,8}, {4,0,8,8}, {0,4,4,8}, {2,0,4,4}, {0,2,2,4}, {1,0,2,2}, {0,1,1,2} };
    static const int ONE[1][4] = { {0,0,1,1} };
    const int (*passes)[4] = interlace ? A7 : ONE;
    int npass = interlace ? 7 : 1;
    size_t at = 0;
    int maxv = (1 << (depth < 8 ? depth : 8)) - 1;
    for (int ps = 0; ps < npass; ps++) {
        int x0 = passes[ps][0], y0 = passes[ps][1], dx = passes[ps][2], dy = passes[ps][3];
        int pw = (w - x0 + dx - 1) / dx, ph = (h - y0 + dy - 1) / dy;
        if (pw <= 0 || ph <= 0) continue;
        int rowbytes = (int)(((long long)pw * bitspp + 7) / 8);
        unsigned char *out = malloc((size_t)rowbytes * (size_t)ph + 1);
        if (!out || unfilter(raw + at, raw_n - at, rowbytes, ph, bpp, out) != 0) {
            free(out); free(raw); gfx_canvas_free(c); *err = "PNG data is corrupt"; return NULL;
        }
        at += (size_t)ph * (size_t)(rowbytes + 1);
        for (int y = 0; y < ph; y++) {
            const unsigned char *row = out + (size_t)y * (size_t)rowbytes;
            for (int x = 0; x < pw; x++) {
                int s[4];
                for (int k = 0; k < chans; k++) {
                    if (depth == 16) s[k] = row[(x * chans + k) * 2] << 8 | row[(x * chans + k) * 2 + 1];
                    else if (depth == 8) s[k] = row[x * chans + k];
                    else {
                        int bit = (x * chans + k) * depth;
                        s[k] = (row[bit >> 3] >> (8 - depth - (bit & 7))) & maxv;
                    }
                }
                int r, g, b, a = 255;
                if (ctype == 3) {
                    r = pal[s[0]][0]; g = pal[s[0]][1]; b = pal[s[0]][2]; a = pal[s[0]][3];
                } else {
                    int k8[4];
                    for (int k = 0; k < chans; k++)
                        k8[k] = depth == 16 ? s[k] >> 8 : depth == 8 ? s[k] : s[k] * 255 / maxv;
                    if (ctype == 0 || ctype == 4) { r = g = b = k8[0]; if (ctype == 4) a = k8[1]; }
                    else { r = k8[0]; g = k8[1]; b = k8[2]; if (ctype == 6) a = k8[3]; }
                    if (have_key && ((ctype == 0 && s[0] == key[0]) ||
                                     (ctype == 2 && s[0] == key[0] && s[1] == key[1] && s[2] == key[2])))
                        a = 0;
                }
                int X = x0 + x * dx, Y = y0 + y * dy;
                c->px[(size_t)Y * (size_t)w + (size_t)X] = gfx_rgba(r, g, b, a);
            }
        }
        free(out);
    }
    free(raw);
    return c;
}

static void put32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v;
}

static unsigned char *chunk(unsigned char *o, const char *type, const unsigned char *body, uint32_t len) {
    put32(o, len);
    memcpy(o + 4, type, 4);
    if (len) memcpy(o + 8, body, len);
    put32(o + 8 + len, xs_crc32(o + 4, len + 4));
    return o + 12 + len;
}

unsigned char *gfx_encode_png(const GfxCanvas *c, size_t *out_len) {
    int w = c->w, h = c->h, rowbytes = w * 4;
    size_t rawn = (size_t)h * (size_t)(rowbytes + 1);
    unsigned char *raw = malloc(rawn + 1), *cur = malloc((size_t)rowbytes + 1),
                  *prev = calloc((size_t)rowbytes + 1, 1), *best = malloc((size_t)rowbytes + 1),
                  *trial = malloc((size_t)rowbytes + 1);
    if (!raw || !cur || !prev || !best || !trial) {
        free(raw); free(cur); free(prev); free(best); free(trial);
        return NULL;
    }
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t v = c->px[(size_t)y * (size_t)w + (size_t)x];
            cur[x*4] = (unsigned char)(v >> 16); cur[x*4+1] = (unsigned char)(v >> 8);
            cur[x*4+2] = (unsigned char)v; cur[x*4+3] = (unsigned char)(v >> 24);
        }
        /* each row gets the filter whose bytes add up smallest (as signed) */
        long best_sum = -1;
        int best_ft = 0;
        for (int ft = 0; ft < 5; ft++) {
            long sum = 0;
            for (int i = 0; i < rowbytes; i++) {
                int a = i >= 4 ? cur[i - 4] : 0, b = prev[i], cc = i >= 4 ? prev[i - 4] : 0;
                int pred = ft == 0 ? 0 : ft == 1 ? a : ft == 2 ? b : ft == 3 ? (a + b) / 2 : paeth(a, b, cc);
                unsigned char v = (unsigned char)(cur[i] - pred);
                trial[i] = v;
                sum += v < 128 ? v : 256 - v;
            }
            if (best_sum < 0 || sum < best_sum) {
                best_sum = sum; best_ft = ft;
                memcpy(best, trial, (size_t)rowbytes);
            }
        }
        unsigned char *r = raw + (size_t)y * (size_t)(rowbytes + 1);
        r[0] = (unsigned char)best_ft;
        memcpy(r + 1, best, (size_t)rowbytes);
        unsigned char *t = prev; prev = cur; cur = t;
    }
    free(cur); free(prev); free(best); free(trial);

    size_t zn = 0;
    unsigned char *z = xs_deflate(raw, rawn, &zn);
    if (!z) { free(raw); return NULL; }
    uint32_t s1 = 1, s2 = 0;
    for (size_t i = 0; i < rawn; i++) { s1 = (s1 + raw[i]) % 65521; s2 = (s2 + s1) % 65521; }
    free(raw);

    unsigned char *o = malloc(8 + 25 + 12 + zn + 6 + 12);
    if (!o) { free(z); return NULL; }
    static const unsigned char sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    memcpy(o, sig, 8);
    unsigned char ihdr[13];
    put32(ihdr, (uint32_t)w); put32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    unsigned char *q = chunk(o + 8, "IHDR", ihdr, 13);
    /* the IDAT body is the zlib stream: a header, the deflate data, adler-32 */
    unsigned char *idat = malloc(zn + 6);
    if (!idat) { free(z); free(o); return NULL; }
    idat[0] = 0x78; idat[1] = 0xDA;
    memcpy(idat + 2, z, zn);
    put32(idat + 2 + zn, s2 << 16 | s1);
    free(z);
    q = chunk(q, "IDAT", idat, (uint32_t)(zn + 6));
    free(idat);
    q = chunk(q, "IEND", NULL, 0);
    *out_len = (size_t)(q - o);
    return o;
}

/* ---- BMP ------------------------------------------------------------- */

static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* one channel out of a packed pixel, scaled to 0..255 */
static int mask_chan(uint32_t v, uint32_t mask, int none) {
    if (!mask) return none;
    int shift = 0;
    while (!(mask >> shift & 1)) shift++;
    uint32_t max = mask >> shift;
    return (int)((uint64_t)((v & mask) >> shift) * 255 / max);
}

static GfxCanvas *decode_bmp(const unsigned char *d, size_t n, const char **err) {
    *err = "not a BMP it can read (uncompressed 8, 16, 24 or 32 bit)";
    if (n < 54) return NULL;
    uint32_t off = le32(d + 10), hsize = le32(d + 14);
    int w = (int)le32(d + 18), h = (int)le32(d + 22);
    int bits = d[28] | d[29] << 8;
    uint32_t comp = le32(d + 30);
    int top_down = h < 0;
    if (top_down) h = -h;
    if (hsize < 40 || hsize > n - 14) return NULL;
    if (w <= 0 || h <= 0 || (long long)w * h > (1LL << 28)) return NULL;
    if (bits != 8 && bits != 16 && bits != 24 && bits != 32) return NULL;
    if (!(comp == 0 || (comp == 3 && (bits == 16 || bits == 32)))) return NULL;
    size_t stride = ((size_t)w * (size_t)bits / 8 + 3) & ~(size_t)3;
    if (off > n || stride * (size_t)h > n - off) return NULL;
    /* where the colours sit in 16 and 32 bit pixels: masks after a plain
       header, inside a bigger one, or the defaults */
    uint32_t m[4] = { 0x7c00, 0x3e0, 0x1f, 0 };
    if (bits == 32) { m[0] = 0xff0000; m[1] = 0xff00; m[2] = 0xff; m[3] = 0xff000000u; }
    if (comp == 3) {
        const unsigned char *mp = d + 14 + 40;
        if (mp + 12 > d + n) return NULL;
        for (int k = 0; k < 3; k++) m[k] = le32(mp + k * 4);
        m[3] = hsize >= 56 ? le32(mp + 12) : 0;
        if (!m[0] || !m[1] || !m[2]) return NULL;
    }
    const unsigned char *pal = d + 14 + hsize;
    GfxCanvas *c = gfx_canvas_new(w, h);
    if (!c) { *err = "out of memory"; return NULL; }
    /* plenty of 32 bit files leave the fourth byte at 0: then it isn't alpha */
    if (bits == 32 && m[3]) {
        int any = 0;
        for (int y = 0; y < h && !any; y++)
            for (int x = 0; x < w; x++)
                if (le32(d + off + (size_t)y * stride + (size_t)x * 4) & m[3]) { any = 1; break; }
        if (!any) m[3] = 0;
    }
    for (int y = 0; y < h; y++) {
        const unsigned char *row = d + off + (size_t)(top_down ? y : h - 1 - y) * stride;
        for (int x = 0; x < w; x++) {
            int r, g, b, a = 255;
            if (bits == 8) {
                const unsigned char *e = pal + row[x] * 4;
                if (e + 4 > d + n) { gfx_canvas_free(c); return NULL; }
                b = e[0]; g = e[1]; r = e[2];
            } else if (bits == 24) {
                const unsigned char *px = row + (size_t)x * 3;
                b = px[0]; g = px[1]; r = px[2];
            } else {
                uint32_t v = bits == 16 ? (uint32_t)(row[x * 2] | row[x * 2 + 1] << 8) : le32(row + (size_t)x * 4);
                r = mask_chan(v, m[0], 0); g = mask_chan(v, m[1], 0); b = mask_chan(v, m[2], 0);
                a = mask_chan(v, m[3], 255);
            }
            c->px[(size_t)y * (size_t)w + (size_t)x] = gfx_rgba(r, g, b, a);
        }
    }
    return c;
}

GfxCanvas *gfx_decode_image(const unsigned char *d, size_t n, const char **err) {
    static const unsigned char sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    if (n >= 8 && !memcmp(d, sig, 8)) return decode_png(d, n, err);
    if (n >= 2 && d[0] == 'B' && d[1] == 'M') return decode_bmp(d, n, err);
    *err = "not a PNG or BMP image";
    return NULL;
}
