/* Windows on macOS, through AppKit, called from C via the Objective-C
   runtime. AppKit is loaded when the first window opens rather than
   linked, so programs that never open one don't pay for it at startup. */
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if defined(__APPLE__) && TARGET_OS_OSX
#include "gfx/gfx_platform.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct objc_object *id;
typedef struct objc_selector *SEL;
typedef struct objc_class *Class;
typedef struct objc_ivar *Ivar;
typedef void (*IMP)(void);
#if defined(__arm64__) || defined(__aarch64__)
typedef bool OBool;
#else
typedef signed char OBool;
#endif

typedef struct { double x, y; } XPoint;
typedef struct { double w, h; } XSize;
typedef struct { XPoint o; XSize s; } XRect;

static struct {
    int ok;
    Class (*getClass)(const char *);
    SEL (*sel)(const char *);
    void (*msg)(void);
    Class (*allocClass)(Class, const char *, size_t);
    void (*registerClass)(Class);
    OBool (*addMethod)(Class, SEL, IMP, const char *);
    OBool (*addIvar)(Class, const char *, size_t, uint8_t, const char *);
    Ivar (*getIvar)(Class, const char *);
    ptrdiff_t (*ivarOffset)(Ivar);
    void *(*poolPush)(void);
    void (*poolPop)(void *);
    void *(*csRGB)(void);
    void (*csRelease)(void *);
    void *(*provider)(void *, const void *, size_t, void *);
    void (*providerRelease)(void *);
    void *(*image)(size_t, size_t, size_t, size_t, size_t, void *, uint32_t, void *,
                   const double *, bool, int32_t);
    void (*imageRelease)(void *);
    void (*drawImage)(void *, XRect, void *);
    void (*interp)(void *, int32_t);
    id *runLoopMode;
    id app;
    Class view_class, delegate_class;
    ptrdiff_t view_win, delegate_win;
} ns;

/* message sends, cast to each shape they're called with */
#define SEND0(ret) ((ret (*)(id, SEL))ns.msg)
#define SEND(ret, ...) ((ret (*)(id, SEL, __VA_ARGS__))ns.msg)
#define S(name) ns.sel(name)
#define CLS(name) ((id)ns.getClass(name))

struct GfxWindow {
    id         win, view, delegate;
    int        w, h, scale;
    uint32_t  *px;
    GfxEvent  *q;
    int        nq, capq, at;
    const char *held[32];
    int        nheld;
};

#define MAX_WINDOWS 16
static GfxWindow *g_open[MAX_WINDOWS];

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
    if (kind == GFX_EV_KEY_DOWN) {
        if (at >= 0) return;
        if (w->nheld < 32) w->held[w->nheld++] = k;
    } else {
        if (at < 0) return;
        w->held[at] = w->held[--w->nheld];
    }
    GfxEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = kind;
    snprintf(ev.key, sizeof ev.key, "%s", k);
    push(w, &ev);
}

/* virtual key codes: where a key is on the keyboard, as everywhere else */
static const char *key_name(unsigned code) {
    static const char *const names[0x80] = {
        [0x00] = "a", [0x01] = "s", [0x02] = "d", [0x03] = "f", [0x04] = "h", [0x05] = "g",
        [0x06] = "z", [0x07] = "x", [0x08] = "c", [0x09] = "v", [0x0B] = "b", [0x0C] = "q",
        [0x0D] = "w", [0x0E] = "e", [0x0F] = "r", [0x10] = "y", [0x11] = "t", [0x12] = "1",
        [0x13] = "2", [0x14] = "3", [0x15] = "4", [0x16] = "6", [0x17] = "5", [0x18] = "=",
        [0x19] = "9", [0x1A] = "7", [0x1B] = "-", [0x1C] = "8", [0x1D] = "0", [0x1E] = "]",
        [0x1F] = "o", [0x20] = "u", [0x21] = "[", [0x22] = "i", [0x23] = "p", [0x24] = "enter",
        [0x25] = "l", [0x26] = "j", [0x27] = "'", [0x28] = "k", [0x29] = ";", [0x2A] = "\\",
        [0x2B] = ",", [0x2C] = "/", [0x2D] = "n", [0x2E] = "m", [0x2F] = ".", [0x30] = "tab",
        [0x31] = "space", [0x32] = "`", [0x33] = "backspace", [0x35] = "escape",
        [0x36] = "meta", [0x37] = "meta", [0x38] = "shift", [0x39] = "capslock",
        [0x3A] = "alt", [0x3B] = "ctrl", [0x3C] = "shift", [0x3D] = "alt", [0x3E] = "ctrl",
        [0x4B] = "/", [0x4C] = "enter",
        [0x52] = "0", [0x53] = "1", [0x54] = "2", [0x55] = "3", [0x56] = "4", [0x57] = "5",
        [0x58] = "6", [0x59] = "7", [0x5B] = "8", [0x5C] = "9",
        [0x60] = "f5", [0x61] = "f6", [0x62] = "f7", [0x63] = "f3", [0x64] = "f8",
        [0x65] = "f9", [0x67] = "f11", [0x69] = "f13", [0x6A] = "f16", [0x6B] = "f14",
        [0x6D] = "f10", [0x6F] = "f12", [0x71] = "f15", [0x72] = "insert", [0x73] = "home",
        [0x74] = "pageup", [0x75] = "delete", [0x76] = "f4", [0x77] = "end", [0x78] = "f2",
        [0x79] = "pagedown", [0x7A] = "f1", [0x7B] = "left", [0x7C] = "right",
        [0x7D] = "down", [0x7E] = "up",
    };
    return code < 0x80 ? names[code] : NULL;
}

/* which side's bit in the device-dependent modifier flags a modifier key has */
static unsigned long modifier_bit(unsigned code) {
    switch (code) {
    case 0x38: return 0x2;      /* left shift */
    case 0x3C: return 0x4;      /* right shift */
    case 0x3B: return 0x1;      /* left control */
    case 0x3E: return 0x2000;   /* right control */
    case 0x3A: return 0x20;     /* left option */
    case 0x3D: return 0x40;     /* right option */
    case 0x37: return 0x8;      /* left command */
    case 0x36: return 0x10;     /* right command */
    }
    return 0;
}

static GfxWindow *ivar_win(id obj, ptrdiff_t off) {
    return *(GfxWindow **)((char *)obj + off);
}

static void view_draw(id self, SEL cmd, XRect dirty) {
    (void)cmd; (void)dirty;
    GfxWindow *w = ivar_win(self, ns.view_win);
    if (!w || !w->px) return;
    id gc = SEND0(id)(CLS("NSGraphicsContext"), S("currentContext"));
    void *ctx = gc ? SEND0(void *)(gc, S("CGContext")) : NULL;
    if (!ctx) return;
    size_t bytes = (size_t)w->w * (size_t)w->h * 4;
    void *cs = ns.csRGB();
    void *dp = ns.provider(NULL, w->px, bytes, NULL);
    /* 32-bit little-endian words, alpha ignored: our 0xAARRGGBB as is */
    void *img = ns.image((size_t)w->w, (size_t)w->h, 8, 32, (size_t)w->w * 4, cs,
                         (2u << 12) | 6u, dp, NULL, false, 0);
    if (img) {
        ns.interp(ctx, 1);   /* none: keep pixels square */
        XRect r = { { 0, 0 }, { (double)w->w * w->scale, (double)w->h * w->scale } };
        ns.drawImage(ctx, r, img);
        ns.imageRelease(img);
    }
    ns.providerRelease(dp);
    ns.csRelease(cs);
}

static OBool yes(id self, SEL cmd) { (void)self; (void)cmd; return 1; }
static OBool yes_arg(id self, SEL cmd, id a) { (void)self; (void)cmd; (void)a; return 1; }
static void ignore(id self, SEL cmd, id a) { (void)self; (void)cmd; (void)a; }

static OBool should_close(id self, SEL cmd, id sender) {
    (void)cmd; (void)sender;
    GfxWindow *w = ivar_win(self, ns.delegate_win);
    if (w) {
        GfxEvent ev;
        memset(&ev, 0, sizeof ev);
        ev.kind = GFX_EV_QUIT;
        push(w, &ev);
    }
    return 0;   /* xs closes it */
}

static void resign_key(id self, SEL cmd, id note) {
    (void)cmd; (void)note;
    GfxWindow *w = ivar_win(self, ns.delegate_win);
    while (w && w->nheld) push_key(w, GFX_EV_KEY_UP, w->held[w->nheld - 1]);
}

#define LOOK(field, name) do { \
        *(void **)&ns.field = dlsym(RTLD_DEFAULT, name); \
        if (!ns.field) { *err = "AppKit is missing " name; return 0; } \
    } while (0)

static int load(const char **err) {
    if (ns.ok) return 1;
    if (!pthread_main_np()) { *err = "on macOS windows open on the main thread only"; return 0; }
    if (!dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_LAZY | RTLD_GLOBAL) ||
        !dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics", RTLD_LAZY | RTLD_GLOBAL)) {
        *err = "can't load AppKit";
        return 0;
    }
    LOOK(getClass, "objc_getClass");
    LOOK(sel, "sel_registerName");
    LOOK(msg, "objc_msgSend");
    LOOK(allocClass, "objc_allocateClassPair");
    LOOK(registerClass, "objc_registerClassPair");
    LOOK(addMethod, "class_addMethod");
    LOOK(addIvar, "class_addIvar");
    LOOK(getIvar, "class_getInstanceVariable");
    LOOK(ivarOffset, "ivar_getOffset");
    LOOK(poolPush, "objc_autoreleasePoolPush");
    LOOK(poolPop, "objc_autoreleasePoolPop");
    LOOK(csRGB, "CGColorSpaceCreateDeviceRGB");
    LOOK(csRelease, "CGColorSpaceRelease");
    LOOK(provider, "CGDataProviderCreateWithData");
    LOOK(providerRelease, "CGDataProviderRelease");
    LOOK(image, "CGImageCreate");
    LOOK(imageRelease, "CGImageRelease");
    LOOK(drawImage, "CGContextDrawImage");
    LOOK(interp, "CGContextSetInterpolationQuality");
    LOOK(runLoopMode, "NSDefaultRunLoopMode");

    Class v = ns.allocClass(ns.getClass("NSView"), "XSGfxView", 0);
    if (v) {
        ns.addIvar(v, "xs_win", sizeof(void *), sizeof(void *) == 8 ? 3 : 2, "^v");
        ns.addMethod(v, S("drawRect:"), (IMP)view_draw, "v@:{CGRect={CGPoint=dd}{CGSize=dd}}");
        ns.addMethod(v, S("acceptsFirstResponder"), (IMP)yes, "c@:");
        ns.addMethod(v, S("acceptsFirstMouse:"), (IMP)yes_arg, "c@:@");
        /* keys are read off the queue; handled here they'd beep */
        ns.addMethod(v, S("keyDown:"), (IMP)ignore, "v@:@");
        ns.addMethod(v, S("keyUp:"), (IMP)ignore, "v@:@");
        ns.addMethod(v, S("flagsChanged:"), (IMP)ignore, "v@:@");
        ns.registerClass(v);
    } else v = ns.getClass("XSGfxView");
    Class d = ns.allocClass(ns.getClass("NSObject"), "XSGfxDelegate", 0);
    if (d) {
        ns.addIvar(d, "xs_win", sizeof(void *), sizeof(void *) == 8 ? 3 : 2, "^v");
        ns.addMethod(d, S("windowShouldClose:"), (IMP)should_close, "c@:@");
        ns.addMethod(d, S("windowDidResignKey:"), (IMP)resign_key, "v@:@");
        ns.registerClass(d);
    } else d = ns.getClass("XSGfxDelegate");
    if (!v || !d) { *err = "can't make the window classes"; return 0; }
    ns.view_class = v;
    ns.delegate_class = d;
    ns.view_win = ns.ivarOffset(ns.getIvar(v, "xs_win"));
    ns.delegate_win = ns.ivarOffset(ns.getIvar(d, "xs_win"));

    ns.app = SEND0(id)(CLS("NSApplication"), S("sharedApplication"));
    SEND(OBool, long)(ns.app, S("setActivationPolicy:"), 0);   /* a regular app, with a Dock icon */
    SEND0(void)(ns.app, S("finishLaunching"));
    ns.ok = 1;
    return 1;
}

static id ns_string(const char *s) {
    return SEND(id, const char *)(CLS("NSString"), S("stringWithUTF8String:"), s);
}

static GfxWindow *c_open(int width, int height, int scale, const char *title, const char **err) {
    if (!load(err)) return NULL;
    int slot = -1;
    for (int i = 0; i < MAX_WINDOWS; i++) if (!g_open[i]) { slot = i; break; }
    if (slot < 0) { *err = "too many windows open"; return NULL; }
    GfxWindow *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->w = width; w->h = height; w->scale = scale;
    w->px = calloc((size_t)width * (size_t)height, 4);
    if (!w->px) { free(w); return NULL; }
    for (size_t i = 0; i < (size_t)width * (size_t)height; i++) w->px[i] = 0xff000000u;
    void *pool = ns.poolPush();
    XRect r = { { 0, 0 }, { (double)width * scale, (double)height * scale } };
    w->win = SEND(id, XRect, unsigned long, unsigned long, OBool)(
        SEND0(id)(CLS("NSWindow"), S("alloc")),
        S("initWithContentRect:styleMask:backing:defer:"),
        r, 1 | 2 | 4 /* titled, closable, miniaturizable */, 2 /* buffered */, 0);
    w->view = SEND(id, XRect)(SEND0(id)((id)ns.view_class, S("alloc")), S("initWithFrame:"), r);
    w->delegate = SEND0(id)(SEND0(id)((id)ns.delegate_class, S("alloc")), S("init"));
    if (!w->win || !w->view || !w->delegate) {
        ns.poolPop(pool);
        free(w->px);
        free(w);
        *err = "can't create a window";
        return NULL;
    }
    *(GfxWindow **)((char *)w->view + ns.view_win) = w;
    *(GfxWindow **)((char *)w->delegate + ns.delegate_win) = w;
    SEND(void, OBool)(w->win, S("setReleasedWhenClosed:"), 0);
    SEND(void, id)(w->win, S("setTitle:"), ns_string(title));
    SEND(void, id)(w->win, S("setContentView:"), w->view);
    SEND(void, id)(w->win, S("setDelegate:"), w->delegate);
    SEND(void, OBool)(w->win, S("setAcceptsMouseMovedEvents:"), 1);
    SEND0(void)(w->win, S("center"));
    SEND(void, id)(w->win, S("makeKeyAndOrderFront:"), NULL);
    SEND(void, id)(w->win, S("makeFirstResponder:"), w->view);
    /* started from a terminal, the app would otherwise open behind it */
    SEND(void, OBool)(ns.app, S("activateIgnoringOtherApps:"), 1);
    ns.poolPop(pool);
    g_open[slot] = w;
    return w;
}

static void c_present(GfxWindow *w, const GfxCanvas *c) {
    if (c->w != w->w || c->h != w->h) return;
    memcpy(w->px, c->px, (size_t)c->w * (size_t)c->h * 4);
    void *pool = ns.poolPush();
    SEND(void, OBool)(w->view, S("setNeedsDisplay:"), 1);
    SEND0(void)(w->view, S("displayIfNeeded"));
    ns.poolPop(pool);
}

static GfxWindow *owner(id nswin) {
    if (!nswin) return NULL;
    for (int i = 0; i < MAX_WINDOWS; i++) if (g_open[i] && g_open[i]->win == nswin) return g_open[i];
    return NULL;
}

static void mouse(GfxWindow *w, int kind, id ev, int button) {
    XPoint p = SEND0(XPoint)(ev, S("locationInWindow"));
    double y = (double)w->h * w->scale - p.y;
    if (kind == GFX_EV_MOUSE_DOWN && (p.x < 0 || y < 0)) return;   /* the title bar */
    GfxEvent e;
    memset(&e, 0, sizeof e);
    e.kind = kind;
    e.x = (int)(p.x / w->scale);
    e.y = (int)(y / w->scale);
    if (p.x < 0) e.x = -1;
    if (y < 0) e.y = -1;
    e.button = button;
    push(w, &e);
}

/* one event off the app's queue: ours are queued, the rest go on to AppKit */
static void take(id ev) {
    unsigned long type = SEND0(unsigned long)(ev, S("type"));
    GfxWindow *w = owner(SEND0(id)(ev, S("window")));
    if (w) {
        switch (type) {
        case 10: case 11: {                         /* key down, key up */
            unsigned code = SEND0(unsigned short)(ev, S("keyCode"));
            unsigned long flags = SEND0(unsigned long)(ev, S("modifierFlags"));
            if (type == 10 && (flags & (1ul << 20))) break;   /* command: leave shortcuts to AppKit */
            const char *k = key_name(code);
            if (k) push_key(w, type == 10 ? GFX_EV_KEY_DOWN : GFX_EV_KEY_UP, k);
            if (type == 10) {
                id chars = SEND0(id)(ev, S("characters"));
                const char *s = chars ? SEND0(const char *)(chars, S("UTF8String")) : NULL;
                const unsigned char *u = (const unsigned char *)s;
                /* control characters, and the private-use codes arrows and
                   function keys type, aren't text */
                int text = u && u[0] >= 32 && u[0] != 127 &&
                           !(u[0] == 0xEF && u[1] >= 0x9C && u[1] <= 0xA3) && !(flags & (1ul << 18));
                if (text && strlen(s) < sizeof ((GfxEvent *)0)->text) {
                    GfxEvent e;
                    memset(&e, 0, sizeof e);
                    e.kind = GFX_EV_TEXT;
                    memcpy(e.text, s, strlen(s) + 1);
                    push(w, &e);
                }
            }
            return;
        }
        case 12: {                                  /* a modifier changed */
            unsigned code = SEND0(unsigned short)(ev, S("keyCode"));
            unsigned long flags = SEND0(unsigned long)(ev, S("modifierFlags"));
            const char *k = key_name(code);
            if (!k) break;
            if (code == 0x39) {                     /* caps lock: a press each time */
                push_key(w, GFX_EV_KEY_DOWN, k);
                push_key(w, GFX_EV_KEY_UP, k);
            } else push_key(w, (flags & modifier_bit(code)) ? GFX_EV_KEY_DOWN : GFX_EV_KEY_UP, k);
            return;
        }
        case 1: mouse(w, GFX_EV_MOUSE_DOWN, ev, 1); break;
        case 2: mouse(w, GFX_EV_MOUSE_UP, ev, 1); break;
        case 3: mouse(w, GFX_EV_MOUSE_DOWN, ev, 2); break;
        case 4: mouse(w, GFX_EV_MOUSE_UP, ev, 2); break;
        case 25: mouse(w, GFX_EV_MOUSE_DOWN, ev, 3); break;
        case 26: mouse(w, GFX_EV_MOUSE_UP, ev, 3); break;
        case 5: case 6: case 7: case 27: mouse(w, GFX_EV_MOUSE_MOVE, ev, 0); break;
        case 22: {                                  /* scroll wheel */
            double dx = SEND0(double)(ev, S("scrollingDeltaX"));
            double dy = SEND0(double)(ev, S("scrollingDeltaY"));
            if (SEND0(OBool)(ev, S("hasPreciseScrollingDeltas"))) { dx /= 10; dy /= 10; }
            if (dx == 0 && dy == 0) break;
            GfxEvent e;
            memset(&e, 0, sizeof e);
            e.kind = GFX_EV_WHEEL;
            e.dx = -dx;
            e.dy = dy;
            push(w, &e);
            break;
        }
        }
    }
    SEND(void, id)(ns.app, S("sendEvent:"), ev);
}

static void drain(void) {
    void *pool = ns.poolPush();
    id past = SEND0(id)(CLS("NSDate"), S("distantPast"));
    for (;;) {
        id ev = SEND(id, unsigned long, id, id, OBool)(
            ns.app, S("nextEventMatchingMask:untilDate:inMode:dequeue:"),
            ~0ul, past, *ns.runLoopMode, 1);
        if (!ev) break;
        take(ev);
    }
    SEND0(void)(ns.app, S("updateWindows"));
    ns.poolPop(pool);
}

static int c_poll(GfxWindow *w, GfxEvent *ev) {
    if (w->at >= w->nq) {
        w->nq = w->at = 0;
        drain();
        if (!w->nq) return 0;
    }
    *ev = w->q[w->at++];
    return 1;
}

static void c_title(GfxWindow *w, const char *title) {
    void *pool = ns.poolPush();
    SEND(void, id)(w->win, S("setTitle:"), ns_string(title));
    ns.poolPop(pool);
}

static void c_close(GfxWindow *w) {
    for (int i = 0; i < MAX_WINDOWS; i++) if (g_open[i] == w) g_open[i] = NULL;
    void *pool = ns.poolPush();
    *(GfxWindow **)((char *)w->view + ns.view_win) = NULL;
    *(GfxWindow **)((char *)w->delegate + ns.delegate_win) = NULL;
    SEND(void, id)(w->win, S("setDelegate:"), NULL);
    SEND0(void)(w->win, S("close"));
    SEND0(void)(w->win, S("release"));
    SEND0(void)(w->view, S("release"));
    SEND0(void)(w->delegate, S("release"));
    ns.poolPop(pool);
    drain();
    free(w->px);
    free(w->q);
    free(w);
}

static const GfxBackend COCOA = { "cocoa", c_open, c_present, c_poll, c_title, c_close };

const GfxBackend *gfx_cocoa_backend(void) { return &COCOA; }
#endif
