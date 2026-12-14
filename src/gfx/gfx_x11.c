/* Windows on X11, talking the X protocol over the server's socket. No
   Xlib: the handful of requests a window needs are written out here, so
   an xs binary runs on any X server without anything installed. */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(__wasi__) && !defined(__EMSCRIPTEN__) && !defined(__ANDROID__)
#define _DEFAULT_SOURCE
#include "gfx/gfx_platform.h"
#include "gfx/gfx_keys.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* a server that's gone mustn't take the program with it by SIGPIPE */
#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif

struct GfxWindow {
    int        fd;
    uint32_t   seq;                /* requests sent */
    uint32_t   id_base, id_mask, next_id;
    uint32_t   root, wid, gc;
    int        max_req;            /* bytes */
    int        w, h, scale;
    uint32_t   atom_protocols, atom_delete, atom_utf8, atom_net_name;
    uint8_t    min_keycode;
    int        syms_per_code;
    uint32_t  *keysyms;
    int        nkeysyms;
    unsigned char *in;             /* bytes read, not yet taken */
    size_t     nin, capin;
    uint32_t  *frame;              /* the last frame, scaled, for Expose */
    GfxEvent  *q;
    int        nq, capq, at;
    const char *held[32];
    int        nheld;
    int        dead;               /* the server or the window went away */
};

/* ---- the socket ------------------------------------------------------ */

static int send_all(GfxWindow *w, const void *p, size_t n) {
    const unsigned char *b = p;
    if (w->dead) return -1;
    while (n) {
        ssize_t k = send(w->fd, b, n, SEND_FLAGS);
        if (k < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pf = { w->fd, POLLOUT, 0 };
                poll(&pf, 1, 1000);
                continue;
            }
            if (!w->dead) w->dead = 1;
            return -1;
        }
        b += k;
        n -= (size_t)k;
    }
    return 0;
}

/* read what's there (block: wait up to timeout_ms for something) */
static int fill(GfxWindow *w, int timeout_ms) {
    if (w->dead) return 0;
    if (timeout_ms) {
        struct pollfd pf = { w->fd, POLLIN, 0 };
        if (poll(&pf, 1, timeout_ms) <= 0) return 0;
    }
    if (w->capin - w->nin < 4096) {
        size_t cap = w->capin ? w->capin * 2 : 16384;
        unsigned char *b = realloc(w->in, cap);
        if (!b) return -1;
        w->in = b;
        w->capin = cap;
    }
    ssize_t k = read(w->fd, w->in + w->nin, w->capin - w->nin);
    if (k > 0) { w->nin += (size_t)k; return 1; }
    if (k == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) w->dead = 1;
    return 0;
}

static void drop(GfxWindow *w, size_t n) {
    memmove(w->in, w->in + n, w->nin - n);
    w->nin -= n;
}

/* the size of the message at the front, or 0 if it isn't all here */
static size_t front_len(GfxWindow *w) {
    if (w->nin < 32) return 0;
    size_t n = 32;
    if (w->in[0] == 1) {   /* a reply carries more after its 32 bytes */
        uint32_t extra;
        memcpy(&extra, w->in + 4, 4);
        n += (size_t)extra * 4;
    }
    return w->nin >= n ? n : 0;
}

static uint16_t u16(const unsigned char *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t u32(const unsigned char *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* ---- requests -------------------------------------------------------- */

typedef struct { unsigned char *b; size_t n, cap; } Req;

static void r_bytes(Req *r, const void *p, size_t n) {
    if (r->n + n > r->cap) {
        size_t cap = r->cap ? r->cap * 2 : 256;
        while (cap < r->n + n) cap *= 2;
        r->b = realloc(r->b, cap);
        r->cap = cap;
    }
    memcpy(r->b + r->n, p, n);
    r->n += n;
}
static void r8(Req *r, uint8_t v) { r_bytes(r, &v, 1); }
static void r16(Req *r, uint16_t v) { r_bytes(r, &v, 2); }
static void r32(Req *r, uint32_t v) { r_bytes(r, &v, 4); }
static void rpad(Req *r) { while (r->n % 4) r8(r, 0); }

static void req_begin(Req *r, uint8_t op, uint8_t data) {
    r->n = 0;
    r8(r, op);
    r8(r, data);
    r16(r, 0);       /* length, filled in by req_send */
}

static int req_send(GfxWindow *w, Req *r) {
    rpad(r);
    uint16_t len = (uint16_t)(r->n / 4);
    memcpy(r->b + 2, &len, 2);
    w->seq++;
    return send_all(w, r->b, r->n);
}

/* the reply to the request just sent; events that come first wait their turn */
static unsigned char *await_reply(GfxWindow *w, size_t *len) {
    for (int tries = 0; tries < 500; ) {
        size_t at = 0;
        while (at + 32 <= w->nin) {
            unsigned char *m = w->in + at;
            size_t n = 32;
            if (m[0] == 1) n += (size_t)u32(m + 4) * 4;
            if (at + n > w->nin) break;
            if ((m[0] == 1 || m[0] == 0) && u16(m + 2) == (uint16_t)w->seq) {
                if (m[0] == 0) { memmove(m, m + n, w->nin - at - n); w->nin -= n; return NULL; }
                unsigned char *out = malloc(n);
                if (!out) return NULL;
                memcpy(out, m, n);
                memmove(m, m + n, w->nin - at - n);
                w->nin -= n;
                *len = n;
                return out;
            }
            at += n;
        }
        if (fill(w, 20) == 0) tries++;
    }
    return NULL;
}

static uint32_t intern(GfxWindow *w, Req *r, const char *name) {
    req_begin(r, 16, 0);              /* InternAtom */
    r16(r, (uint16_t)strlen(name));
    r16(r, 0);
    r_bytes(r, name, strlen(name));
    if (req_send(w, r)) return 0;
    size_t n;
    unsigned char *rep = await_reply(w, &n);
    uint32_t a = rep ? u32(rep + 8) : 0;
    free(rep);
    return a;
}

static void set_prop(GfxWindow *w, Req *r, uint32_t prop, uint32_t type, int format,
                     const void *data, uint32_t count) {
    req_begin(r, 18, 0);              /* ChangeProperty, replace */
    r32(r, w->wid);
    r32(r, prop);
    r32(r, type);
    r8(r, (uint8_t)format);
    r8(r, 0); r16(r, 0);
    r32(r, count);
    r_bytes(r, data, (size_t)count * (size_t)(format / 8));
    req_send(w, r);
}

/* ---- connecting ------------------------------------------------------ */

static int open_socket(const char *display, int *dnum) {
    const char *colon = strrchr(display, ':');
    if (!colon) return -1;
    *dnum = atoi(colon + 1);
    char host[256];
    size_t hl = (size_t)(colon - display);
    if (hl >= sizeof host) return -1;
    memcpy(host, display, hl);
    host[hl] = '\0';
    if (hl == 0 || !strcmp(host, "unix")) {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        struct sockaddr_un a;
        memset(&a, 0, sizeof a);
        a.sun_family = AF_UNIX;
        snprintf(a.sun_path, sizeof a.sun_path, "/tmp/.X11-unix/X%d", *dnum);
        if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0) return fd;
        /* Linux servers also listen in the abstract namespace */
        memset(a.sun_path, 0, sizeof a.sun_path);
        int len = snprintf(a.sun_path + 1, sizeof a.sun_path - 1, "/tmp/.X11-unix/X%d", *dnum);
        if (connect(fd, (struct sockaddr *)&a, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + (size_t)len)) == 0)
            return fd;
        close(fd);
        return -1;
    }
    char port[16];
    snprintf(port, sizeof port, "%d", 6000 + *dnum);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0) return -1;
    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

/* the MIT-MAGIC-COOKIE-1 for display dnum from the Xauthority file, if any */
static int read_cookie(int dnum, unsigned char cookie[16]) {
    char path[1024];
    const char *xa = getenv("XAUTHORITY");
    if (xa && *xa) snprintf(path, sizeof path, "%s", xa);
    else {
        const char *home = getenv("HOME");
        if (!home) return 0;
        snprintf(path, sizeof path, "%s/.Xauthority", home);
    }
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char want[16];
    snprintf(want, sizeof want, "%d", dnum);
    int found = 0;
    for (;;) {
        unsigned char hdr[2];
        if (fread(hdr, 1, 2, f) != 2) break;
        char field[4][256];
        size_t flen[4];
        int ok = 1;
        for (int k = 0; k < 4 && ok; k++) {
            unsigned char l[2];
            if (fread(l, 1, 2, f) != 2) { ok = 0; break; }
            flen[k] = (size_t)(l[0] << 8 | l[1]);
            if (flen[k] >= sizeof field[k] || fread(field[k], 1, flen[k], f) != flen[k]) { ok = 0; break; }
            field[k][flen[k]] = '\0';
        }
        if (!ok) break;
        /* fields: address, display number, auth name, auth data */
        if ((flen[1] == 0 || !strcmp(field[1], want)) &&
            !strcmp(field[2], "MIT-MAGIC-COOKIE-1") && flen[3] == 16) {
            memcpy(cookie, field[3], 16);
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}

static void x_close_partial(GfxWindow *w) {
    if (w->fd >= 0) close(w->fd);
    free(w->in);
    free(w->keysyms);
    free(w->frame);
    free(w->q);
    free(w);
}

static GfxWindow *x_open(int width, int height, int scale, const char *title, const char **err) {
    const char *display = getenv("DISPLAY");
    if (!display || !*display) { *err = "no DISPLAY"; return NULL; }
    GfxWindow *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    int dnum = 0;
    w->fd = open_socket(display, &dnum);
    if (w->fd < 0) { free(w); *err = "can't reach the X server"; return NULL; }
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(w->fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    w->w = width; w->h = height; w->scale = scale;

    /* the connection setup, little-endian, with the cookie if there is one */
    unsigned char cookie[16];
    int have = read_cookie(dnum, cookie);
    Req r = { 0 };
    r8(&r, 'l'); r8(&r, 0); r16(&r, 11); r16(&r, 0);
    r16(&r, have ? 18 : 0); r16(&r, have ? 16 : 0); r16(&r, 0);
    if (have) { r_bytes(&r, "MIT-MAGIC-COOKIE-1", 18); rpad(&r); r_bytes(&r, cookie, 16); }
    if (send_all(w, r.b, r.n)) goto fail;
    while (w->nin < 8) if (fill(w, 3000) <= 0) goto fail;
    size_t setup_len = 8 + (size_t)u16(w->in + 6) * 4;
    while (w->nin < setup_len) if (fill(w, 3000) <= 0) goto fail;
    if (w->in[0] != 1) { *err = "the X server refused the connection"; goto fail; }
    const unsigned char *s = w->in;
    w->id_base = u32(s + 12);
    w->id_mask = u32(s + 16);
    uint16_t vendor_len = u16(s + 24);
    w->max_req = u16(s + 26) * 4;
    int nformats = s[29];
    int image_order = s[30];
    w->min_keycode = s[34];
    uint8_t max_keycode = s[35];
    size_t at = 40 + ((vendor_len + 3u) & ~3u);
    int bpp24 = 0;
    for (int k = 0; k < nformats; k++, at += 8)
        if (s[at] == 24) bpp24 = s[at + 1];
    /* the first screen: its root, and the root visual must be 24-bit
       true colour laid out as our pixels are */
    w->root = u32(s + at);
    uint32_t root_visual = u32(s + at + 32);
    int root_depth = s[at + 38];
    int ndepths = s[at + 39];
    at += 40;
    int visual_ok = 0;
    for (int d = 0; d < ndepths && at + 8 <= setup_len; d++) {
        int depth = s[at];
        int nvis = u16(s + at + 2);
        at += 8;
        for (int v = 0; v < nvis; v++, at += 24) {
            if (u32(s + at) == root_visual && depth == 24 && s[at + 4] == 4 &&
                u32(s + at + 8) == 0xff0000 && u32(s + at + 12) == 0xff00 && u32(s + at + 16) == 0xff)
                visual_ok = 1;
        }
    }
    if (!visual_ok || root_depth != 24 || bpp24 != 32 || image_order != 0) {
        *err = "the X server's screen isn't 24-bit true colour";
        goto fail;
    }
    drop(w, setup_len);
    fcntl(w->fd, F_SETFL, fcntl(w->fd, F_GETFL) | O_NONBLOCK);
    w->wid = w->id_base | (w->next_id++ & w->id_mask);
    w->gc = w->id_base | (w->next_id++ & w->id_mask);

    req_begin(&r, 1, 24);                         /* CreateWindow */
    r32(&r, w->wid); r32(&r, w->root);
    r16(&r, 0); r16(&r, 0);
    r16(&r, (uint16_t)(width * scale)); r16(&r, (uint16_t)(height * scale));
    r16(&r, 0); r16(&r, 1);                       /* no border, InputOutput */
    r32(&r, 0);                                   /* the parent's visual */
    r32(&r, 0x2 | 0x800);                         /* background pixel, event mask */
    r32(&r, 0);
    r32(&r, 0x1 | 0x2 | 0x4 | 0x8 | 0x40 | 0x8000 | 0x20000 | 0x200000);
    req_send(w, &r);

    w->atom_protocols = intern(w, &r, "WM_PROTOCOLS");
    w->atom_delete = intern(w, &r, "WM_DELETE_WINDOW");
    w->atom_utf8 = intern(w, &r, "UTF8_STRING");
    w->atom_net_name = intern(w, &r, "_NET_WM_NAME");
    if (w->atom_protocols && w->atom_delete)
        set_prop(w, &r, w->atom_protocols, 4 /* ATOM */, 32, &w->atom_delete, 1);
    set_prop(w, &r, 39 /* WM_NAME */, 31 /* STRING */, 8, title, (uint32_t)strlen(title));
    if (w->atom_net_name && w->atom_utf8)
        set_prop(w, &r, w->atom_net_name, w->atom_utf8, 8, title, (uint32_t)strlen(title));
    set_prop(w, &r, 67 /* WM_CLASS */, 31, 8, "xs\0xs", 6);
    /* not resizable: the same minimum and maximum size */
    uint32_t hints[18] = { 0 };
    hints[0] = 16 | 32;
    hints[5] = hints[7] = (uint32_t)(width * scale);
    hints[6] = hints[8] = (uint32_t)(height * scale);
    set_prop(w, &r, 40 /* WM_NORMAL_HINTS */, 41 /* WM_SIZE_HINTS */, 32, hints, 18);

    req_begin(&r, 55, 0);                         /* CreateGC */
    r32(&r, w->gc); r32(&r, w->wid); r32(&r, 0);
    req_send(w, &r);

    /* the keyboard map, for the text a key types */
    int count = max_keycode - w->min_keycode + 1;
    req_begin(&r, 101, 0);                        /* GetKeyboardMapping */
    r8(&r, w->min_keycode); r8(&r, (uint8_t)count); r16(&r, 0);
    req_send(w, &r);
    size_t rn;
    unsigned char *rep = await_reply(w, &rn);
    if (rep && rn >= 32) {
        w->syms_per_code = rep[1];
        w->nkeysyms = (int)((rn - 32) / 4);
        w->keysyms = malloc((size_t)w->nkeysyms * 4 + 4);
        if (w->keysyms) memcpy(w->keysyms, rep + 32, (size_t)w->nkeysyms * 4);
    }
    free(rep);

    req_begin(&r, 8, 0);                          /* MapWindow */
    r32(&r, w->wid);
    req_send(w, &r);
    free(r.b);
    w->frame = calloc((size_t)width * scale * (size_t)height * scale, 4);
    if (!w->frame) { *err = "out of memory"; x_close_partial(w); return NULL; }
    return w;
fail:
    free(r.b);
    if (!*err) *err = "can't set up the X connection";
    x_close_partial(w);
    return NULL;
}

/* ---- frames ---------------------------------------------------------- */

static void put_frame(GfxWindow *w) {
    int fw = w->w * w->scale, fh = w->h * w->scale;
    int per = (w->max_req - 24) / (fw * 4);   /* rows a request can carry */
    if (per < 1) per = 1;
    Req r = { 0 };
    for (int y = 0; y < fh; y += per) {
        int rows = fh - y < per ? fh - y : per;
        req_begin(&r, 72, 2);                 /* PutImage, ZPixmap */
        r32(&r, w->wid); r32(&r, w->gc);
        r16(&r, (uint16_t)fw); r16(&r, (uint16_t)rows);
        r16(&r, 0); r16(&r, (uint16_t)y);
        r8(&r, 0); r8(&r, 24); r16(&r, 0);
        /* our 0xAARRGGBB words are already the server's BGRX bytes */
        r_bytes(&r, w->frame + (size_t)y * (size_t)fw, (size_t)rows * (size_t)fw * 4);
        if (req_send(w, &r)) break;
    }
    free(r.b);
}

static void x_present(GfxWindow *w, const GfxCanvas *c) {
    if (c->w != w->w || c->h != w->h) return;
    int s = w->scale, fw = w->w * s;
    if (s == 1) memcpy(w->frame, c->px, (size_t)c->w * (size_t)c->h * 4);
    else
        for (int y = 0; y < c->h; y++) {
            uint32_t *row = w->frame + (size_t)y * s * (size_t)fw;
            for (int x = 0; x < c->w; x++) {
                uint32_t v = c->px[(size_t)y * (size_t)c->w + (size_t)x];
                for (int k = 0; k < s; k++) row[x * s + k] = v;
            }
            for (int k = 1; k < s; k++) memcpy(row + (size_t)k * (size_t)fw, row, (size_t)fw * 4);
        }
    put_frame(w);
}

/* ---- input ----------------------------------------------------------- */

static void push(GfxWindow *w, const GfxEvent *ev) {
    if (w->nq == w->capq) {
        int cap = w->capq ? w->capq * 2 : 64;
        GfxEvent *q = realloc(w->q, (size_t)cap * sizeof *q);
        if (!q) return;
        w->q = q;
        w->capq = cap;
    }
    w->q[w->nq++] = *ev;
}

static void push_key(GfxWindow *w, int kind, const char *k) {
    int at = -1;
    for (int i = 0; i < w->nheld; i++) if (w->held[i] == k) at = i;
    if (kind == GFX_EV_KEY_DOWN && at < 0 && w->nheld < 32) w->held[w->nheld++] = k;
    if (kind == GFX_EV_KEY_UP && at >= 0) w->held[at] = w->held[--w->nheld];
    GfxEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = kind;
    snprintf(ev.key, sizeof ev.key, "%s", k);
    push(w, &ev);
}

static int utf8_put(char *o, uint32_t cp) {
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 63)); return 2; }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | cp >> 12); o[1] = (char)(0x80 | (cp >> 6 & 63)); o[2] = (char)(0x80 | (cp & 63));
        return 3;
    }
    o[0] = (char)(0xF0 | cp >> 18); o[1] = (char)(0x80 | (cp >> 12 & 63));
    o[2] = (char)(0x80 | (cp >> 6 & 63)); o[3] = (char)(0x80 | (cp & 63));
    return 4;
}

/* the text a key types: Latin-1 keysyms are their code point, Unicode
   ones carry it in the low bits */
static void push_text(GfxWindow *w, uint8_t keycode, uint16_t state) {
    if (!w->keysyms || w->syms_per_code < 1 || keycode < w->min_keycode) return;
    if (state & 0x4) return;                      /* ctrl: a shortcut, not text */
    int base = (keycode - w->min_keycode) * w->syms_per_code;
    if (base + w->syms_per_code > w->nkeysyms) return;
    uint32_t lower = w->keysyms[base];
    uint32_t upper = w->syms_per_code > 1 && w->keysyms[base + 1] ? w->keysyms[base + 1] : lower;
    int is_letter = (lower >= 'a' && lower <= 'z') || (lower >= 0xe0 && lower <= 0xfe && lower != 0xf7);
    int shift = (state & 1) != 0;
    if (is_letter && (state & 2)) shift = !shift;   /* caps lock */
    uint32_t sym = shift ? upper : lower;
    if (shift && sym == lower && is_letter) sym = lower - 32;
    uint32_t cp;
    if ((sym >= 0x20 && sym <= 0x7e) || (sym >= 0xa0 && sym <= 0xff)) cp = sym;
    else if (sym >= 0x01000100 && sym <= 0x0110ffff) cp = sym - 0x01000000;
    else return;
    GfxEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = GFX_EV_TEXT;
    ev.text[utf8_put(ev.text, cp)] = '\0';
    push(w, &ev);
}

static void mouse(GfxWindow *w, int kind, const unsigned char *m, int button) {
    GfxEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = kind;
    ev.x = (int16_t)u16(m + 24) / w->scale;
    ev.y = (int16_t)u16(m + 26) / w->scale;
    ev.button = button;
    push(w, &ev);
}

static void handle(GfxWindow *w, const unsigned char *m, const unsigned char *next) {
    int type = m[0] & 0x7f;
    GfxEvent ev;
    memset(&ev, 0, sizeof ev);
    switch (type) {
    case 2: {                                     /* KeyPress */
        const char *k = m[1] >= 8 ? gfx_key_evdev(m[1] - 8u) : NULL;
        int held = 0;
        for (int i = 0; k && i < w->nheld; i++) if (w->held[i] == k) held = 1;
        if (k && !held) push_key(w, GFX_EV_KEY_DOWN, k);
        push_text(w, m[1], u16(m + 28));
        break;
    }
    case 3: {                                     /* KeyRelease */
        /* auto-repeat comes as a release and a press at the same time:
           the key is still down, so neither counts */
        if (next && (next[0] & 0x7f) == 2 && next[1] == m[1] && u32(next + 4) == u32(m + 4)) break;
        const char *k = m[1] >= 8 ? gfx_key_evdev(m[1] - 8u) : NULL;
        if (k) push_key(w, GFX_EV_KEY_UP, k);
        break;
    }
    case 4: case 5: {                             /* ButtonPress, ButtonRelease */
        int b = m[1];
        if (b >= 4 && b <= 7) {                   /* wheel steps come as buttons */
            if (type == 4) {
                ev.kind = GFX_EV_WHEEL;
                if (b == 4) ev.dy = 1; else if (b == 5) ev.dy = -1;
                else if (b == 6) ev.dx = -1; else ev.dx = 1;
                push(w, &ev);
            }
            break;
        }
        int ours = b == 1 ? 1 : b == 3 ? 2 : b == 2 ? 3 : 0;
        if (ours) mouse(w, type == 4 ? GFX_EV_MOUSE_DOWN : GFX_EV_MOUSE_UP, m, ours);
        break;
    }
    case 6: mouse(w, GFX_EV_MOUSE_MOVE, m, 0); break;   /* MotionNotify */
    case 10:                                       /* FocusOut: let go of held keys */
        while (w->nheld) { const char *k = w->held[w->nheld - 1]; push_key(w, GFX_EV_KEY_UP, k); }
        break;
    case 12: put_frame(w); break;                  /* Expose */
    case 17:                                       /* DestroyNotify: closed from outside */
        if (u32(m + 8) == w->wid && !w->dead) w->dead = 1;
        break;
    case 33:                                       /* ClientMessage */
        if (u32(m + 8) == w->atom_protocols && u32(m + 12) == w->atom_delete) {
            ev.kind = GFX_EV_QUIT;
            push(w, &ev);
        }
        break;
    }
}

static int x_poll(GfxWindow *w, GfxEvent *out) {
    if (w->at >= w->nq) {
        w->nq = w->at = 0;
        while (fill(w, 0) > 0) {}
        size_t n;
        while ((n = front_len(w)) > 0) {
            if (w->in[0] >= 2) {
                /* the event after this one, to spot key repeat */
                const unsigned char *next = w->nin >= n + 32 && w->in[n] >= 2 ? w->in + n : NULL;
                handle(w, w->in, next);
            }
            drop(w, n);   /* errors (0) and stray replies (1) are dropped */
        }
        if (w->dead == 1) {
            GfxEvent ev;
            memset(&ev, 0, sizeof ev);
            ev.kind = GFX_EV_QUIT;
            push(w, &ev);
            w->dead = 2;                           /* say so once */
        }
        if (!w->nq) return 0;
    }
    *out = w->q[w->at++];
    return 1;
}

static void x_title(GfxWindow *w, const char *title) {
    Req r = { 0 };
    set_prop(w, &r, 39, 31, 8, title, (uint32_t)strlen(title));
    if (w->atom_net_name && w->atom_utf8)
        set_prop(w, &r, w->atom_net_name, w->atom_utf8, 8, title, (uint32_t)strlen(title));
    free(r.b);
}

static void x_close(GfxWindow *w) {
    Req r = { 0 };
    req_begin(&r, 60, 0); r32(&r, w->gc); req_send(w, &r);       /* FreeGC */
    req_begin(&r, 4, 0); r32(&r, w->wid); req_send(w, &r);       /* DestroyWindow */
    free(r.b);
    x_close_partial(w);
}

static const GfxBackend X11 = { "x11", x_open, x_present, x_poll, x_title, x_close };

const GfxBackend *gfx_x11_backend(void) { return &X11; }
#endif
