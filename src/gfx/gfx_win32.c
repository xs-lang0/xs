/* Windows on Windows: user32 and gdi32, which every install has. */
#if defined(_WIN32)
#include "gfx/gfx_platform.h"
#include "gfx/gfx_keys.h"

#include <windows.h>
#include <stdlib.h>
#include <string.h>

struct GfxWindow {
    HWND       hwnd;
    int        w, h, scale;
    uint32_t  *last;          /* the last frame, for WM_PAINT */
    GfxEvent  *q;
    int        nq, capq, at;
    WCHAR      hi_surrogate;
    int        buttons;
    const char *held[32];     /* keys down, to let go of if focus goes */
    int        nheld;
};

/* keys by scan code, so a key's name is where it is on the keyboard */
static const char *key_name(LPARAM lp) {
    return gfx_key_pc((unsigned)(lp >> 16) & 0xff, (int)((lp >> 24) & 1));
}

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

static void push_named(GfxWindow *w, int kind, const char *k) {
    GfxEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = kind;
    strncpy(ev.key, k, sizeof ev.key - 1);
    push(w, &ev);
}

static void push_key(GfxWindow *w, int kind, LPARAM lp) {
    const char *k = key_name(lp);
    if (!k) return;
    int at = -1;
    for (int i = 0; i < w->nheld; i++) if (w->held[i] == k) at = i;
    if (kind == GFX_EV_KEY_DOWN && at < 0 && w->nheld < 32) w->held[w->nheld++] = k;
    if (kind == GFX_EV_KEY_UP && at >= 0) w->held[at] = w->held[--w->nheld];
    push_named(w, kind, k);
}

static void push_mouse(GfxWindow *w, int kind, LPARAM lp, int button) {
    GfxEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = kind;
    ev.x = (short)LOWORD(lp) / w->scale;
    ev.y = (short)HIWORD(lp) / w->scale;
    ev.button = button;
    push(w, &ev);
}

static void paint(GfxWindow *w, HDC dc) {
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w->w;
    bi.bmiHeader.biHeight = -w->h;     /* top row first, as the canvas */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, 0, 0, w->w * w->scale, w->h * w->scale, 0, 0, w->w, w->h,
                  w->last, &bi, DIB_RGB_COLORS, SRCCOPY);
}

static void mouse_button(GfxWindow *w, HWND hwnd, int kind, LPARAM lp, int button) {
    if (kind == GFX_EV_MOUSE_DOWN) {
        if (!w->buttons) SetCapture(hwnd);
        w->buttons |= 1 << button;
    } else {
        w->buttons &= ~(1 << button);
        if (!w->buttons) ReleaseCapture();
    }
    push_mouse(w, kind, lp, button);
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    GfxWindow *w = (GfxWindow *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!w) return DefWindowProcW(hwnd, msg, wp, lp);
    GfxEvent ev;
    memset(&ev, 0, sizeof ev);
    switch (msg) {
    case WM_CLOSE:
        ev.kind = GFX_EV_QUIT;
        push(w, &ev);
        return 0;                       /* xs closes it */
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        paint(w, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:          /* PrintWindow, screen grabbers */
        paint(w, (HDC)wp);
        return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (!(lp & (1 << 30))) push_key(w, GFX_EV_KEY_DOWN, lp);   /* not a repeat */
        if (msg == WM_SYSKEYDOWN && wp == VK_F4) break;          /* alt-f4 still closes */
        return 0;                                                /* and alt / f10 open no menu */
    case WM_KEYUP: case WM_SYSKEYUP:
        push_key(w, GFX_EV_KEY_UP, lp);
        return 0;
    case WM_CHAR: {
        WCHAR c = (WCHAR)wp;
        if (c >= 0xD800 && c <= 0xDBFF) { w->hi_surrogate = c; return 0; }
        WCHAR s[2] = { c, 0 };
        int n = 1;
        if (c >= 0xDC00 && c <= 0xDFFF && w->hi_surrogate) { s[0] = w->hi_surrogate; s[1] = c; n = 2; }
        w->hi_surrogate = 0;
        if (n == 1 && (c < 32 || c == 127)) return 0;     /* control keys come as keys */
        ev.kind = GFX_EV_TEXT;
        WideCharToMultiByte(CP_UTF8, 0, s, n, ev.text, (int)sizeof ev.text - 1, NULL, NULL);
        push(w, &ev);
        return 0;
    }
    case WM_MOUSEMOVE: push_mouse(w, GFX_EV_MOUSE_MOVE, lp, 0); return 0;
    case WM_LBUTTONDOWN: mouse_button(w, hwnd, GFX_EV_MOUSE_DOWN, lp, 1); return 0;
    case WM_LBUTTONUP:   mouse_button(w, hwnd, GFX_EV_MOUSE_UP, lp, 1); return 0;
    case WM_RBUTTONDOWN: mouse_button(w, hwnd, GFX_EV_MOUSE_DOWN, lp, 2); return 0;
    case WM_RBUTTONUP:   mouse_button(w, hwnd, GFX_EV_MOUSE_UP, lp, 2); return 0;
    case WM_MBUTTONDOWN: mouse_button(w, hwnd, GFX_EV_MOUSE_DOWN, lp, 3); return 0;
    case WM_MBUTTONUP:   mouse_button(w, hwnd, GFX_EV_MOUSE_UP, lp, 3); return 0;
    case WM_MOUSEWHEEL:
        ev.kind = GFX_EV_WHEEL;
        ev.dy = (double)GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
        push(w, &ev);
        return 0;
    case WM_MOUSEHWHEEL:
        ev.kind = GFX_EV_WHEEL;
        ev.dx = (double)GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
        push(w, &ev);
        return 0;
    case WM_KILLFOCUS:
        /* keys held as focus goes would otherwise stay down */
        while (w->nheld) push_named(w, GFX_EV_KEY_UP, w->held[--w->nheld]);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static const WCHAR CLASS_NAME[] = L"xs-gfx";

static WCHAR *widen(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    WCHAR *wtitle = malloc((size_t)(n > 0 ? n : 1) * sizeof(WCHAR));
    if (!wtitle) return NULL;
    if (n <= 0) wtitle[0] = 0;
    else MultiByteToWideChar(CP_UTF8, 0, s, -1, wtitle, n);
    return wtitle;
}

static GfxWindow *win_open(int width, int height, int scale, const char *title, const char **err) {
    static int registered = 0;
    HINSTANCE inst = GetModuleHandleW(NULL);
    if (!registered) {
        /* scale means screen pixels: no blurry stretching by Windows on top */
        HMODULE u = GetModuleHandleW(L"user32.dll");
        BOOL (WINAPI *aware)(void) = u ? (BOOL (WINAPI *)(void))(void *)GetProcAddress(u, "SetProcessDPIAware") : NULL;
        if (aware) aware();
        WNDCLASSEXW wc;
        memset(&wc, 0, sizeof wc);
        wc.cbSize = sizeof wc;
        wc.style = CS_OWNDC;
        wc.lpfnWndProc = wndproc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
        wc.lpszClassName = CLASS_NAME;
        if (!RegisterClassExW(&wc)) { *err = "can't register a window class"; return NULL; }
        registered = 1;
    }
    GfxWindow *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->w = width; w->h = height; w->scale = scale;
    w->last = calloc((size_t)width * (size_t)height, sizeof(uint32_t));
    if (!w->last) { free(w); return NULL; }
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = { 0, 0, width * scale, height * scale };
    AdjustWindowRect(&r, style, FALSE);
    WCHAR *wtitle = widen(title);
    w->hwnd = CreateWindowExW(0, CLASS_NAME, wtitle ? wtitle : L"xs", style,
                              CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                              NULL, NULL, inst, NULL);
    free(wtitle);
    if (!w->hwnd) { free(w->last); free(w); *err = "can't create a window"; return NULL; }
    SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, (LONG_PTR)w);
    /* a process's first ShowWindow takes how its launcher asked it to
       start (a hidden console, say); the second does as it's told */
    ShowWindow(w->hwnd, SW_SHOWNORMAL);
    if (!IsWindowVisible(w->hwnd)) ShowWindow(w->hwnd, SW_SHOWNORMAL);
    UpdateWindow(w->hwnd);
    return w;
}

static void win_present(GfxWindow *w, const GfxCanvas *c) {
    if (c->w == w->w && c->h == w->h)
        memcpy(w->last, c->px, (size_t)c->w * (size_t)c->h * sizeof(uint32_t));
    HDC dc = GetDC(w->hwnd);
    paint(w, dc);
    ReleaseDC(w->hwnd, dc);
}

static int win_poll(GfxWindow *w, GfxEvent *ev) {
    if (w->at >= w->nq) {
        w->nq = w->at = 0;
        MSG msg;
        while (PeekMessageW(&msg, w->hwnd, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!w->nq) return 0;
    }
    *ev = w->q[w->at++];
    return 1;
}

static void win_title(GfxWindow *w, const char *title) {
    WCHAR *t = widen(title);
    if (t) { SetWindowTextW(w->hwnd, t); free(t); }
}

static void win_close(GfxWindow *w) {
    SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, 0);
    DestroyWindow(w->hwnd);
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
    free(w->last);
    free(w->q);
    free(w);
}

static const GfxBackend WIN32_BACKEND = { "win32", win_open, win_present, win_poll, win_title, win_close };

const GfxBackend *gfx_win32_backend(void) { return &WIN32_BACKEND; }
#endif
