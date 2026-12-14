/* gfx: windows, drawing and input. Every canvas is a pixel buffer drawn
   by gfx/gfx.c; a window shows its canvas through whatever backend the
   platform has (gfx_platform.h), or runs without a display. */
#define _POSIX_C_SOURCE 200809L
#include "core/xs_compat.h"
#include "runtime/interp.h"
#include "runtime/builtins.h"
#include "runtime/error.h"
#include "runtime/concurrent.h"
#include "core/value.h"
#include "gfx/gfx.h"
#include "gfx/gfx_platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

/* ---- the objects behind canvas and window values ----------------------
   A value holds a handle (slot and generation) instead of a pointer, so
   one copied after its original was freed finds nothing instead of
   freed memory. */

#define GFX_KEYS 64

typedef struct {
    int        is_window;
    GfxCanvas *c;
    /* windows only */
    const GfxBackend *be;
    GfxWindow  *win;
    int         open;
    char        keys[GFX_KEYS][16];   /* held down */
    int         nkeys;
    int         mx, my, buttons;      /* buttons: bit 0 left, 1 right, 2 middle */
    GfxEvent   *queue;
    int         nqueue, capqueue;
    double      last, start;
    double      dt;
    int         frames, fps_frames, fps;
    double      fps_at;
    int         limit;                /* frames a second, 0 for no limit */
    int         max_frames;           /* XS_GFX_FRAMES: close after this many */
} GfxObj;

typedef struct { GfxObj *o; uint32_t gen; } Slot;
static Slot *g_slots;
static int   g_nslots, g_capslots;

static int64_t obj_add(GfxObj *o) {
    int idx = -1;
    for (int k = 0; k < g_nslots; k++) if (!g_slots[k].o) { idx = k; break; }
    if (idx < 0) {
        if (g_nslots == g_capslots) {
            g_capslots = g_capslots ? g_capslots * 2 : 16;
            g_slots = xs_realloc(g_slots, (size_t)g_capslots * sizeof(Slot));
        }
        idx = g_nslots++;
        g_slots[idx].gen = 0;
    }
    g_slots[idx].o = o;
    g_slots[idx].gen++;
    return (int64_t)g_slots[idx].gen << 32 | (int64_t)idx;
}

static GfxObj *obj_get(int64_t h) {
    int idx = (int)(h & 0xffffffff);
    uint32_t gen = (uint32_t)(h >> 32);
    if (idx < 0 || idx >= g_nslots || !g_slots[idx].o || g_slots[idx].gen != gen) return NULL;
    return g_slots[idx].o;
}

static void window_shutdown(GfxObj *o);

static void obj_release(int64_t h) {
    GfxObj *o = obj_get(h);
    if (!o) return;
    g_slots[(int)(h & 0xffffffff)].o = NULL;
    if (o->is_window) window_shutdown(o);
    gfx_canvas_free(o->c);
    free(o->queue);
    free(o);
}

static void obj_on_free(XSMap *m) {
    Value *h = map_get(m, "_h");
    if (h && VAL_IS_INT(h)) obj_release(VAL_INT(h));
}

static Value *gfx_error(const char *fmt, const char *a) {
    xs_runtime_error(span_zero(), "GfxError", NULL, fmt, a);
    return value_incref(XS_NULL_VAL);
}

/* the object a method was called on */
static GfxObj *self_obj(Value **a, int n, int want_window) {
    if (n < 1 || VAL_TAG(a[0]) != XS_MAP) return NULL;
    Value *h = map_get(a[0]->map, "_h");
    GfxObj *o = h && VAL_IS_INT(h) ? obj_get(VAL_INT(h)) : NULL;
    if (!o) return NULL;
    if (want_window && !o->is_window) return NULL;
    return o;
}

#define SELF(want_window) \
    GfxObj *o = self_obj(a, n, want_window); \
    if (!o) return gfx_error("%s", want_window ? "not an open gfx window" : "not a gfx canvas"); \
    (void)o

static int is_num(Value *v) { return v && (VAL_IS_INT(v) || VAL_TAG(v) == XS_FLOAT); }

static int64_t num_i(Value *v) {
    if (!v) return 0;
    if (VAL_IS_INT(v)) return VAL_INT(v);
    if (VAL_TAG(v) == XS_FLOAT) return (int64_t)v->f;
    if (VAL_TAG(v) == XS_BOOL) return VAL_INT(v);
    return 0;
}

/* argument k after self (a[0]); def when it isn't there */
static int64_t arg_i(Value **a, int n, int k, int64_t def) {
    return k < n && a[k] && VAL_TAG(a[k]) != XS_NULL ? num_i(a[k]) : def;
}

static uint32_t arg_color(Value **a, int n, int k, uint32_t def) {
    return k < n && a[k] && VAL_TAG(a[k]) != XS_NULL ? (uint32_t)num_i(a[k]) : def;
}

/* ---- time ---------------------------------------------------------- */

static double now_seconds(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
}

/* ---- values -------------------------------------------------------- */

static void add_drawing_methods(XSMap *m);
static void add_window_methods(XSMap *m);

static Value *wrap(GfxObj *o) {
    Value *v = xs_map_new();
    XSMap *m = v->map;
    map_take(m, "__type", xs_str(o->is_window ? "Window" : "Canvas"));
    map_take(m, "_h", xs_int(obj_add(o)));
    add_drawing_methods(m);
    if (o->is_window) add_window_methods(m);
    m->on_free = obj_on_free;
    return v;
}

static Value *wrap_canvas(GfxCanvas *c) {
    if (!c) return gfx_error("%s", "out of memory");
    GfxObj *o = xs_calloc(1, sizeof *o);
    o->c = c;
    return wrap(o);
}

static int size_ok(int64_t w, int64_t h) {
    return w > 0 && h > 0 && w <= 32768 && h <= 32768 && w * h <= (1LL << 28);
}

static Value *native_canvas(Interp *ig, Value **a, int n) {
    (void)ig;
    if (n < 2 || !is_num(a[0]) || !is_num(a[1]))
        return gfx_error("%s", "gfx.canvas(width, height) takes two numbers");
    int64_t w = num_i(a[0]), h = num_i(a[1]);
    if (!size_ok(w, h)) return gfx_error("%s", "a canvas needs a width and height from 1 to 32768");
    return wrap_canvas(gfx_canvas_new((int)w, (int)h));
}

static Value *native_load(Interp *ig, Value **a, int n) {
    (void)ig;
    if (n < 1 || VAL_TAG(a[0]) != XS_STR) return gfx_error("%s", "gfx.load(path) takes the path of a PNG or BMP");
    FILE *f = fopen(a[0]->s, "rb");
    if (!f) return gfx_error("can't open '%s'", a[0]->s);
    size_t cap = 1 << 16, len = 0;
    unsigned char *d = xs_malloc(cap);
    size_t got;
    while ((got = fread(d + len, 1, cap - len, f)) > 0) {
        len += got;
        if (len == cap) { cap *= 2; d = xs_realloc(d, cap); }
    }
    fclose(f);
    const char *err = NULL;
    GfxCanvas *c = gfx_decode_image(d, len, &err);
    free(d);
    if (!c) {
        char msg[512];
        snprintf(msg, sizeof msg, "%s: %s", a[0]->s, err ? err : "can't read it");
        return gfx_error("%s", msg);
    }
    return wrap_canvas(c);
}

static Value *native_rgb(Interp *ig, Value **a, int n) {
    (void)ig;
    return xs_int(gfx_rgba((int)arg_i(a, n, 0, 0), (int)arg_i(a, n, 1, 0), (int)arg_i(a, n, 2, 0), 255));
}

static Value *native_rgba(Interp *ig, Value **a, int n) {
    (void)ig;
    return xs_int(gfx_rgba((int)arg_i(a, n, 0, 0), (int)arg_i(a, n, 1, 0), (int)arg_i(a, n, 2, 0),
                           (int)arg_i(a, n, 3, 255)));
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* "#rgb", "#rrggbb" or "#rrggbbaa" (the # optional) */
static Value *native_hex(Interp *ig, Value **a, int n) {
    (void)ig;
    if (n < 1 || VAL_TAG(a[0]) != XS_STR) return gfx_error("%s", "gfx.hex(\"#rrggbb\") takes a string");
    const char *s = a[0]->s;
    if (*s == '#') s++;
    size_t len = strlen(s);
    int v[8];
    for (size_t k = 0; k < len && k < 8; k++) v[k] = hexval(s[k]);
    for (size_t k = 0; k < len && k < 8; k++)
        if (v[k] < 0) return gfx_error("'%s' isn't a hex colour", a[0]->s);
    if (len == 3) return xs_int(gfx_rgba(v[0] * 17, v[1] * 17, v[2] * 17, 255));
    if (len == 6 || len == 8)
        return xs_int(gfx_rgba(v[0] * 16 + v[1], v[2] * 16 + v[3], v[4] * 16 + v[5],
                               len == 8 ? v[6] * 16 + v[7] : 255));
    return gfx_error("'%s' isn't a hex colour", a[0]->s);
}

static Value *pair(int64_t x, int64_t y) {
    Value *t = xs_tuple_new();
    array_take(t->arr, xs_int(x));
    array_take(t->arr, xs_int(y));
    return t;
}

static Value *native_text_size(Interp *ig, Value **a, int n) {
    (void)ig;
    if (n < 1 || VAL_TAG(a[0]) != XS_STR) return gfx_error("%s", "gfx.text_size(text, size) takes a string");
    int w, h;
    gfx_text_size(a[0]->s, (int)arg_i(a, n, 1, 1), &w, &h);
    return pair(w, h);
}

/* ---- drawing: canvases and windows alike --------------------------- */

static Value *m_width(Interp *ig, Value **a, int n)  { (void)ig; SELF(0); return xs_int(o->c->w); }
static Value *m_height(Interp *ig, Value **a, int n) { (void)ig; SELF(0); return xs_int(o->c->h); }

static Value *m_clear(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    gfx_clear(o->c, arg_color(a, n, 1, 0xff000000u));
    return value_incref(XS_NULL_VAL);
}

static Value *m_pixel(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    gfx_pixel(o->c, (int)arg_i(a, n, 1, 0), (int)arg_i(a, n, 2, 0), arg_color(a, n, 3, 0xffffffffu));
    return value_incref(XS_NULL_VAL);
}

static Value *m_get(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    return xs_int(gfx_get(o->c, (int)arg_i(a, n, 1, 0), (int)arg_i(a, n, 2, 0)));
}

static Value *m_line(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    gfx_line(o->c, (int)arg_i(a, n, 1, 0), (int)arg_i(a, n, 2, 0), (int)arg_i(a, n, 3, 0),
             (int)arg_i(a, n, 4, 0), arg_color(a, n, 5, 0xffffffffu));
    return value_incref(XS_NULL_VAL);
}

static Value *m_rect(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    gfx_rect(o->c, (int)arg_i(a, n, 1, 0), (int)arg_i(a, n, 2, 0), (int)arg_i(a, n, 3, 0),
             (int)arg_i(a, n, 4, 0), arg_color(a, n, 5, 0xffffffffu));
    return value_incref(XS_NULL_VAL);
}

static Value *m_frame(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    gfx_frame(o->c, (int)arg_i(a, n, 1, 0), (int)arg_i(a, n, 2, 0), (int)arg_i(a, n, 3, 0),
              (int)arg_i(a, n, 4, 0), arg_color(a, n, 5, 0xffffffffu));
    return value_incref(XS_NULL_VAL);
}

static Value *m_circle(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    gfx_circle(o->c, (int)arg_i(a, n, 1, 0), (int)arg_i(a, n, 2, 0), (int)arg_i(a, n, 3, 0),
               arg_color(a, n, 4, 0xffffffffu));
    return value_incref(XS_NULL_VAL);
}

static Value *m_ring(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    gfx_ring(o->c, (int)arg_i(a, n, 1, 0), (int)arg_i(a, n, 2, 0), (int)arg_i(a, n, 3, 0),
             arg_color(a, n, 4, 0xffffffffu));
    return value_incref(XS_NULL_VAL);
}

static Value *m_ellipse(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    gfx_ellipse(o->c, (int)arg_i(a, n, 1, 0), (int)arg_i(a, n, 2, 0), (int)arg_i(a, n, 3, 0),
                (int)arg_i(a, n, 4, 0), arg_color(a, n, 5, 0xffffffffu));
    return value_incref(XS_NULL_VAL);
}

static Value *m_triangle(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    gfx_triangle(o->c, (int)arg_i(a, n, 1, 0), (int)arg_i(a, n, 2, 0), (int)arg_i(a, n, 3, 0),
                 (int)arg_i(a, n, 4, 0), (int)arg_i(a, n, 5, 0), (int)arg_i(a, n, 6, 0),
                 arg_color(a, n, 7, 0xffffffffu));
    return value_incref(XS_NULL_VAL);
}

static Value *m_text(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    if (n < 4) return gfx_error("%s", "text(x, y, text, color, size) needs a position and the text");
    char *owned = NULL;
    const char *s = VAL_TAG(a[3]) == XS_STR ? a[3]->s : (owned = value_str(a[3]));
    gfx_text(o->c, (int)arg_i(a, n, 1, 0), (int)arg_i(a, n, 2, 0), s,
             arg_color(a, n, 4, 0xffffffffu), (int)arg_i(a, n, 5, 1));
    free(owned);
    return value_incref(XS_NULL_VAL);
}

/* draw(image, x, y) or draw(image, x, y, sx, sy, sw, sh) for part of it */
static Value *m_draw(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    Value *img[1] = { n > 1 ? a[1] : NULL };
    GfxObj *src = self_obj(img, n > 1 ? 1 : 0, 0);
    if (!src) return gfx_error("%s", "draw(image, x, y) takes a canvas or a loaded image");
    gfx_blit(o->c, src->c, (int)arg_i(a, n, 2, 0), (int)arg_i(a, n, 3, 0),
             (int)arg_i(a, n, 4, 0), (int)arg_i(a, n, 5, 0),
             (int)arg_i(a, n, 6, src->c->w), (int)arg_i(a, n, 7, src->c->h));
    return value_incref(XS_NULL_VAL);
}

static Value *m_save(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    if (n < 2 || VAL_TAG(a[1]) != XS_STR) return gfx_error("%s", "save(path) takes a file name");
    size_t len = 0;
    unsigned char *png = gfx_encode_png(o->c, &len);
    if (!png) return gfx_error("%s", "out of memory");
    FILE *f = fopen(a[1]->s, "wb");
    if (!f) { free(png); return gfx_error("can't write '%s'", a[1]->s); }
    size_t put = fwrite(png, 1, len, f);
    int bad = fclose(f) != 0 || put != len;
    free(png);
    if (bad) return gfx_error("can't write '%s'", a[1]->s);
    return value_incref(XS_NULL_VAL);
}

static Value *m_copy(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    return wrap_canvas(gfx_canvas_copy(o->c));
}

static Value *m_scaled(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    int64_t w = arg_i(a, n, 1, 0), h = arg_i(a, n, 2, 0);
    if (!size_ok(w, h)) return gfx_error("%s", "scaled(width, height) needs sizes from 1 to 32768");
    return wrap_canvas(gfx_scaled(o->c, (int)w, (int)h));
}

static Value *m_flipped(Interp *ig, Value **a, int n) {
    (void)ig; SELF(0);
    int horizontal = n > 1 && a[1] && VAL_TAG(a[1]) != XS_NULL ? value_truthy(a[1]) : 1;
    return wrap_canvas(gfx_flipped(o->c, horizontal));
}

static void add_drawing_methods(XSMap *m) {
    map_take(m, "width",    xs_native(m_width));
    map_take(m, "height",   xs_native(m_height));
    map_take(m, "clear",    xs_native(m_clear));
    map_take(m, "pixel",    xs_native(m_pixel));
    map_take(m, "get",      xs_native(m_get));
    map_take(m, "line",     xs_native(m_line));
    map_take(m, "rect",     xs_native(m_rect));
    map_take(m, "frame",    xs_native(m_frame));
    map_take(m, "circle",   xs_native(m_circle));
    map_take(m, "ring",     xs_native(m_ring));
    map_take(m, "ellipse",  xs_native(m_ellipse));
    map_take(m, "triangle", xs_native(m_triangle));
    map_take(m, "text",     xs_native(m_text));
    map_take(m, "draw",     xs_native(m_draw));
    map_take(m, "save",     xs_native(m_save));
    map_take(m, "copy",     xs_native(m_copy));
    map_take(m, "scaled",   xs_native(m_scaled));
    map_take(m, "flipped",  xs_native(m_flipped));
}

/* ---- windows ------------------------------------------------------- */

static int want_headless(void) {
    const char *want = getenv("XS_GFX");
    return want && (!strcmp(want, "headless") || !strcmp(want, "none"));
}

static void queue_push(GfxObj *o, const GfxEvent *ev) {
    if (o->nqueue == o->capqueue) {
        o->capqueue = o->capqueue ? o->capqueue * 2 : 32;
        o->queue = xs_realloc(o->queue, (size_t)o->capqueue * sizeof(GfxEvent));
    }
    o->queue[o->nqueue++] = *ev;
}

static void key_set(GfxObj *o, const char *k, int down) {
    for (int i = 0; i < o->nkeys; i++)
        if (!strcmp(o->keys[i], k)) {
            if (!down) memcpy(o->keys[i], o->keys[--o->nkeys], 16);
            return;
        }
    if (down && o->nkeys < GFX_KEYS)
        snprintf(o->keys[o->nkeys++], sizeof o->keys[0], "%s", k);
}

/* take what the backend has into the queue and the held-key state */
static void pump(GfxObj *o) {
    if (!o->be || !o->win) return;
    GfxEvent ev;
    while (o->be->poll(o->win, &ev)) {
        switch (ev.kind) {
        case GFX_EV_QUIT: o->open = 0; break;
        case GFX_EV_KEY_DOWN: key_set(o, ev.key, 1); break;
        case GFX_EV_KEY_UP: key_set(o, ev.key, 0); break;
        case GFX_EV_MOUSE_MOVE: o->mx = ev.x; o->my = ev.y; break;
        case GFX_EV_MOUSE_DOWN: o->mx = ev.x; o->my = ev.y;
            if (ev.button >= 1 && ev.button <= 3) o->buttons |= 1 << (ev.button - 1);
            break;
        case GFX_EV_MOUSE_UP: o->mx = ev.x; o->my = ev.y;
            if (ev.button >= 1 && ev.button <= 3) o->buttons &= ~(1 << (ev.button - 1));
            break;
        default: break;
        }
        queue_push(o, &ev);
    }
}

static void save_shot(GfxObj *o) {
    const char *shot = getenv("XS_GFX_SHOT");
    if (!shot || !*shot) return;
    size_t len = 0;
    unsigned char *png = gfx_encode_png(o->c, &len);
    if (!png) return;
    FILE *f = fopen(shot, "wb");
    if (f) { fwrite(png, 1, len, f); fclose(f); }
    free(png);
}

static void window_shutdown(GfxObj *o) {
    if (o->open) save_shot(o);
    o->open = 0;
    if (o->be && o->win) o->be->close(o->win);
    o->win = NULL;
}

/* gfx.window(width, height, title, scale) */
static Value *native_window(Interp *ig, Value **a, int n) {
    (void)ig;
    if (n < 2 || !is_num(a[0]) || !is_num(a[1]))
        return gfx_error("%s", "gfx.window(width, height, title, scale) takes a size");
    int64_t w = num_i(a[0]), h = num_i(a[1]);
    if (!size_ok(w, h)) return gfx_error("%s", "a window needs a width and height from 1 to 32768");
    char *owned = NULL;
    const char *title = n > 2 && a[2] && VAL_TAG(a[2]) != XS_NULL
        ? (VAL_TAG(a[2]) == XS_STR ? a[2]->s : (owned = value_str(a[2]))) : "xs";
    int64_t scale = n > 3 && a[3] && VAL_TAG(a[3]) != XS_NULL ? num_i(a[3]) : 1;
    if (scale < 1) scale = 1;
    if (scale > 16) scale = 16;

    GfxObj *o = xs_calloc(1, sizeof *o);
    o->is_window = 1;
    o->c = gfx_canvas_new((int)w, (int)h);
    if (!o->c) { free(o); free(owned); return gfx_error("%s", "out of memory"); }
    gfx_clear(o->c, 0xff000000u);
    if (!want_headless()) {
        const char *err = "this platform has no window system xs can use";
        o->be = gfx_native_backend();
        if (o->be) o->win = o->be->open((int)w, (int)h, (int)scale, title, &err);
        if (!o->win) {
            char msg[256];
            snprintf(msg, sizeof msg, "can't open a window: %s%s", err ? err : "the window system said no",
#if defined(__wasi__)
                     ""
#else
                     " (XS_GFX=headless runs without one)"
#endif
                     );
            gfx_canvas_free(o->c);
            free(o);
            free(owned);
            return gfx_error("%s", msg);
        }
    }
    free(owned);
    o->open = 1;
    o->limit = 60;
    o->start = o->last = o->fps_at = now_seconds();
    const char *mf = getenv("XS_GFX_FRAMES");
    o->max_frames = mf ? atoi(mf) : 0;
    return wrap(o);
}

static Value *w_open(Interp *ig, Value **a, int n) {
    (void)ig;
    GfxObj *o = self_obj(a, n, 1);
    if (!o) return value_incref(XS_FALSE_VAL);
    pump(o);
    if (!o->open && o->win) window_shutdown(o);
    return value_incref(o->open ? XS_TRUE_VAL : XS_FALSE_VAL);
}

static Value *w_close(Interp *ig, Value **a, int n) {
    (void)ig; SELF(1);
    window_shutdown(o);
    return value_incref(XS_NULL_VAL);
}

/* show the frame, then wait out the rest of it to keep to the limit */
static Value *w_present(Interp *ig, Value **a, int n) {
    (void)ig; SELF(1);
    if (!o->open) return value_incref(XS_NULL_VAL);
    if (o->be && o->win) o->be->present(o->win, o->c);
    o->frames++;
    o->fps_frames++;
    double t = now_seconds();
    if (o->be && o->limit > 0) {
        double next = o->last + 1.0 / o->limit;
        if (t < next) { xs_sleep_seconds(next - t); t = now_seconds(); }
    }
    o->dt = t - o->last;
    o->last = t;
    if (t - o->fps_at >= 1.0) {
        o->fps = (int)(o->fps_frames / (t - o->fps_at) + 0.5);
        o->fps_frames = 0;
        o->fps_at = t;
    }
    pump(o);
    if (o->max_frames > 0 && o->frames >= o->max_frames) window_shutdown(o);
    return value_incref(XS_NULL_VAL);
}

static const char *kind_name(int k) {
    switch (k) {
    case GFX_EV_QUIT: return "quit";
    case GFX_EV_KEY_DOWN: return "key_down";
    case GFX_EV_KEY_UP: return "key_up";
    case GFX_EV_MOUSE_MOVE: return "mouse_move";
    case GFX_EV_MOUSE_DOWN: return "mouse_down";
    case GFX_EV_MOUSE_UP: return "mouse_up";
    case GFX_EV_WHEEL: return "wheel";
    case GFX_EV_TEXT: return "text";
    }
    return "unknown";
}

/* every event since the last call, oldest first */
static Value *w_events(Interp *ig, Value **a, int n) {
    (void)ig; SELF(1);
    pump(o);
    Value *arr = xs_array_new();
    for (int i = 0; i < o->nqueue; i++) {
        GfxEvent *ev = &o->queue[i];
        Value *e = xs_map_new();
        map_take(e->map, "kind", xs_str(kind_name(ev->kind)));
        switch (ev->kind) {
        case GFX_EV_KEY_DOWN: case GFX_EV_KEY_UP:
            map_take(e->map, "key", xs_str(ev->key));
            break;
        case GFX_EV_TEXT:
            map_take(e->map, "text", xs_str(ev->text));
            break;
        case GFX_EV_MOUSE_DOWN: case GFX_EV_MOUSE_UP:
            map_take(e->map, "button", xs_int(ev->button));
            /* fall through */
        case GFX_EV_MOUSE_MOVE:
            map_take(e->map, "x", xs_int(ev->x));
            map_take(e->map, "y", xs_int(ev->y));
            break;
        case GFX_EV_WHEEL:
            map_take(e->map, "dx", xs_float(ev->dx));
            map_take(e->map, "dy", xs_float(ev->dy));
            break;
        }
        array_take(arr->arr, e);
    }
    o->nqueue = 0;
    return arr;
}

static Value *w_key_down(Interp *ig, Value **a, int n) {
    (void)ig; SELF(1);
    if (n < 2 || VAL_TAG(a[1]) != XS_STR) return gfx_error("%s", "key_down(name) takes a key name like \"left\" or \"a\"");
    pump(o);
    for (int i = 0; i < o->nkeys; i++)
        if (!strcmp(o->keys[i], a[1]->s)) return value_incref(XS_TRUE_VAL);
    return value_incref(XS_FALSE_VAL);
}

static Value *w_mouse(Interp *ig, Value **a, int n) {
    (void)ig; SELF(1);
    pump(o);
    return pair(o->mx, o->my);
}

static Value *w_mouse_down(Interp *ig, Value **a, int n) {
    (void)ig; SELF(1);
    pump(o);
    int64_t b = arg_i(a, n, 1, 1);
    int on = b >= 1 && b <= 3 && (o->buttons & (1 << (b - 1)));
    return value_incref(on ? XS_TRUE_VAL : XS_FALSE_VAL);
}

static Value *w_fps(Interp *ig, Value **a, int n)    { (void)ig; SELF(1); return xs_int(o->fps); }
static Value *w_delta(Interp *ig, Value **a, int n)  { (void)ig; SELF(1); return xs_float(o->dt); }
static Value *w_frames(Interp *ig, Value **a, int n) { (void)ig; SELF(1); return xs_int(o->frames); }
static Value *w_time(Interp *ig, Value **a, int n)   { (void)ig; SELF(1); return xs_float(now_seconds() - o->start); }

static Value *w_limit(Interp *ig, Value **a, int n) {
    (void)ig; SELF(1);
    int64_t f = arg_i(a, n, 1, 60);
    o->limit = f < 0 ? 0 : (int)f;
    return value_incref(XS_NULL_VAL);
}

static Value *w_title(Interp *ig, Value **a, int n) {
    (void)ig; SELF(1);
    if (n < 2) return value_incref(XS_NULL_VAL);
    char *owned = NULL;
    const char *s = VAL_TAG(a[1]) == XS_STR ? a[1]->s : (owned = value_str(a[1]));
    if (o->be && o->win && o->be->set_title) o->be->set_title(o->win, s);
    free(owned);
    return value_incref(XS_NULL_VAL);
}

static void add_window_methods(XSMap *m) {
    map_take(m, "open",       xs_native(w_open));
    map_take(m, "close",      xs_native(w_close));
    map_take(m, "present",    xs_native(w_present));
    map_take(m, "events",     xs_native(w_events));
    map_take(m, "key_down",   xs_native(w_key_down));
    map_take(m, "mouse",      xs_native(w_mouse));
    map_take(m, "mouse_down", xs_native(w_mouse_down));
    map_take(m, "fps",        xs_native(w_fps));
    map_take(m, "delta",      xs_native(w_delta));
    map_take(m, "frames",     xs_native(w_frames));
    map_take(m, "time",       xs_native(w_time));
    map_take(m, "limit",      xs_native(w_limit));
    map_take(m, "title",      xs_native(w_title));
}

static Value *native_backend(Interp *ig, Value **a, int n) {
    (void)ig; (void)a; (void)n;
    if (want_headless()) return xs_str("headless");
    const GfxBackend *be = gfx_native_backend();
    return xs_str(be ? be->name : "none");
}

Value *make_gfx_module(void) {
    XSMap *m = map_new();
    map_take(m, "window",    xs_native(native_window));
    map_take(m, "canvas",    xs_native(native_canvas));
    map_take(m, "load",      xs_native(native_load));
    map_take(m, "rgb",       xs_native(native_rgb));
    map_take(m, "rgba",      xs_native(native_rgba));
    map_take(m, "hex",       xs_native(native_hex));
    map_take(m, "text_size", xs_native(native_text_size));
    map_take(m, "backend",   xs_native(native_backend));
    static const struct { const char *name; uint32_t c; } named[] = {
        { "BLACK",   0xff000000u }, { "WHITE",  0xffffffffu }, { "GRAY",    0xff808080u },
        { "RED",     0xffff0000u }, { "GREEN",  0xff00ff00u }, { "BLUE",    0xff0000ffu },
        { "YELLOW",  0xffffff00u }, { "CYAN",   0xff00ffffu }, { "MAGENTA", 0xffff00ffu },
        { "ORANGE",  0xffff8000u }, { "CLEAR",  0x00000000u },
    };
    for (size_t k = 0; k < sizeof named / sizeof named[0]; k++)
        map_take(m, named[k].name, xs_int(named[k].c));
    return xs_module(m);
}
