/* Windows in the browser. xs.wasm has no imports beyond WASI, so a window
   is the file /dev/gfx, which the page's runtime (xs.js) provides: a
   write is a command (open, a frame, a title), a read gets the input
   events that came since. Under a WASI host without it (wasmtime, CI)
   the open fails and windows run without a display. */
#if defined(__wasi__)
#include "gfx/gfx_platform.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { OP_OPEN = 1, OP_FRAME = 2, OP_TITLE = 3 };

/* what a read gives, one per event: all little-endian */
typedef struct {
    int32_t kind, button, x, y;
    float   dx, dy;
    char    key[16];
    char    text[8];
} WireEvent;

struct GfxWindow {
    int            fd;
    unsigned char *buf;
    size_t         cap;
    WireEvent      pending[32];
    int            npending, at;
};

static void put32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}

static unsigned char *room(GfxWindow *w, size_t n) {
    if (n > w->cap) {
        unsigned char *b = realloc(w->buf, n);
        if (!b) return NULL;
        w->buf = b;
        w->cap = n;
    }
    return w->buf;
}

/* one command in one write: the runtime never sees half a packet */
static void send_cmd(GfxWindow *w, uint32_t op, const unsigned char *body, size_t n) {
    unsigned char *p = room(w, 8 + n);
    if (!p) return;
    put32(p, op);
    put32(p + 4, (uint32_t)n);
    if (n) memcpy(p + 8, body, n);
    size_t off = 0, total = 8 + n;
    while (off < total) {
        ssize_t k = write(w->fd, p + off, total - off);
        if (k <= 0) return;
        off += (size_t)k;
    }
}

static GfxWindow *web_open(int width, int height, int scale, const char *title, const char **err) {
    int fd = open("/dev/gfx", O_RDWR);
    if (fd < 0) {
        *err = errno == ENOTSUP ? "this browser can't show a window from a page (it needs WebAssembly JSPI)"
                                : "no display in this WASI host";
        return NULL;
    }
    GfxWindow *w = calloc(1, sizeof *w);
    if (!w) { close(fd); return NULL; }
    w->fd = fd;
    size_t tl = strlen(title);
    unsigned char *body = malloc(12 + tl);
    if (!body) { close(fd); free(w); return NULL; }
    put32(body, (uint32_t)width);
    put32(body + 4, (uint32_t)height);
    put32(body + 8, (uint32_t)scale);
    memcpy(body + 12, title, tl);
    send_cmd(w, OP_OPEN, body, 12 + tl);
    free(body);
    return w;
}

static void web_present(GfxWindow *w, const GfxCanvas *c) {
    size_t n = (size_t)c->w * (size_t)c->h;
    unsigned char *p = room(w, 8 + 8 + n * 4);
    if (!p) return;
    unsigned char *body = p + 8;
    put32(body, (uint32_t)c->w);
    put32(body + 4, (uint32_t)c->h);
    unsigned char *px = body + 8;
    for (size_t i = 0; i < n; i++) {   /* the canvas's ARGB words to the page's RGBA bytes */
        uint32_t v = c->px[i];
        px[i * 4] = (unsigned char)(v >> 16);
        px[i * 4 + 1] = (unsigned char)(v >> 8);
        px[i * 4 + 2] = (unsigned char)v;
        px[i * 4 + 3] = (unsigned char)(v >> 24);
    }
    put32(p, OP_FRAME);
    put32(p + 4, (uint32_t)(8 + n * 4));
    size_t off = 0, total = 8 + 8 + n * 4;
    while (off < total) {
        ssize_t k = write(w->fd, p + off, total - off);
        if (k <= 0) return;
        off += (size_t)k;
    }
}

static int web_poll(GfxWindow *w, GfxEvent *ev) {
    if (w->at >= w->npending) {
        ssize_t k = read(w->fd, w->pending, sizeof w->pending);
        w->npending = k > 0 ? (int)(k / (ssize_t)sizeof(WireEvent)) : 0;
        w->at = 0;
        if (!w->npending) return 0;
    }
    const WireEvent *e = &w->pending[w->at++];
    memset(ev, 0, sizeof *ev);
    ev->kind = e->kind;
    ev->button = e->button;
    ev->x = e->x;
    ev->y = e->y;
    ev->dx = e->dx;
    ev->dy = e->dy;
    memcpy(ev->key, e->key, sizeof ev->key);
    ev->key[sizeof ev->key - 1] = '\0';
    memcpy(ev->text, e->text, sizeof ev->text);
    ev->text[sizeof ev->text - 1] = '\0';
    return 1;
}

static void web_title(GfxWindow *w, const char *title) {
    send_cmd(w, OP_TITLE, (const unsigned char *)title, strlen(title));
}

static void web_close(GfxWindow *w) {
    close(w->fd);
    free(w->buf);
    free(w);
}

static const GfxBackend WEB = { "web", web_open, web_present, web_poll, web_title, web_close };

const GfxBackend *gfx_web_backend(void) { return &WEB; }
#endif
