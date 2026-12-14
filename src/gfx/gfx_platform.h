#ifndef XS_GFX_PLATFORM_H
#define XS_GFX_PLATFORM_H

#include "gfx/gfx.h"

/* What a window backend does: show a canvas and report input. Drawing
   never happens here, so every backend shows the same pixels. */

enum {
    GFX_EV_QUIT = 1,      /* the window's close button */
    GFX_EV_KEY_DOWN,
    GFX_EV_KEY_UP,
    GFX_EV_MOUSE_MOVE,
    GFX_EV_MOUSE_DOWN,
    GFX_EV_MOUSE_UP,
    GFX_EV_WHEEL,
    GFX_EV_TEXT,          /* a character typed, after layout and dead keys */
};

typedef struct {
    int    kind;
    char   key[16];       /* key events: "a", "7", "space", "left", "f1", ... */
    char   text[8];       /* GFX_EV_TEXT: one character, UTF-8 */
    int    x, y;          /* mouse position in canvas pixels */
    int    button;        /* 1 left, 2 right, 3 middle */
    double dx, dy;        /* wheel: positive is right / away from the user */
} GfxEvent;

typedef struct GfxWindow GfxWindow;

typedef struct {
    const char *name;
    /* a window showing a w x h canvas, each pixel scale x scale on screen */
    GfxWindow *(*open)(int w, int h, int scale, const char *title, const char **err);
    void (*present)(GfxWindow *win, const GfxCanvas *c);
    /* 1 and the next event in *ev, or 0 when there is none waiting */
    int  (*poll)(GfxWindow *win, GfxEvent *ev);
    void (*set_title)(GfxWindow *win, const char *title);
    void (*close)(GfxWindow *win);
} GfxBackend;

/* the backend this build and this machine can show windows with, or NULL
   (no display: windows then run without one) */
const GfxBackend *gfx_native_backend(void);

#endif
