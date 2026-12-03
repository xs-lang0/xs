#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE
#include "everywhere.h"
#include "gzip.h"
#include "core/xs_compat.h"
#include "core/lexer.h"
#include "pkg/pkg_http.h"
#include "tls/bearssl/bearssl_hash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>
#include <dirent.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#ifndef XS_VERSION
#define XS_VERSION "dev"
#endif

/* how a file built this way is laid out, start to end:
 *
 *   MZxs='           Windows reads "MZ"; sh starts a quoted assignment
 *   <noembed>        browsers stop rendering from here on
 *   e_lfanew         at 0x3c, inside the quotes
 *   '  launcher      sh: pick the runtime for this OS, unpack, exec
 *   PE headers ...   the windows xs.exe, its headers moved up to make room
 *   runtimes         linux / macos xs binaries, gzipped (the launcher
 *                    unpacks them with gzip -dc)
 *   </noembed>       the page: gzipped xs.wasm, the gzipped bundle (the
 *                    app's files) and a WASI host in js, all base64
 *   <!--xs-app ...-->  where the bundle's base64 is, read from the end by
 *                    xs itself, so the bundle is only stored once
 */

#define APP_MARK "<!--xs-app "

/* ---- small helpers ---------------------------------------------------- */

typedef struct { unsigned char *d; size_t n, cap; } Buf;

static void buf_add(Buf *b, const void *p, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 4096;
        while (c < b->n + n + 1) c *= 2;
        b->d = realloc(b->d, c);
        b->cap = c;
    }
    if (n) memcpy(b->d + b->n, p, n);
    b->n += n;
    b->d[b->n] = 0;
}
static void buf_str(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }
static void buf_fmt(Buf *b, const char *fmt, ...) {
    char tmp[4096];
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (k > 0) buf_add(b, tmp, (size_t)k < sizeof tmp ? (size_t)k : sizeof tmp - 1);
}
static void buf_pad(Buf *b, size_t to, int c) {
    while (b->n < to) { unsigned char ch = (unsigned char)c; buf_add(b, &ch, 1); }
}

static unsigned char *read_whole(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    Buf b = {0};
    char tmp[65536];
    size_t k;
    while ((k = fread(tmp, 1, sizeof tmp, f)) > 0) buf_add(&b, tmp, k);
    fclose(f);
    if (!b.d) buf_add(&b, "", 0);
    *len = b.n;
    return b.d;
}

static int is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static int is_file(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISREG(st.st_mode); }

static void slashes(char *p) { for (; *p; p++) if (*p == '\\') *p = '/'; }

static int make_dir(const char *p) {
#ifdef _WIN32
    return _mkdir(p);
#else
    return mkdir(p, 0755);
#endif
}

static int mkdirs(const char *path) {
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        if (p > tmp && p[-1] == ':') continue; /* C:/ */
        *p = 0;
        if (!is_dir(tmp) && make_dir(tmp) != 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    if (!is_dir(tmp) && make_dir(tmp) != 0 && errno != EEXIST) return -1;
    return 0;
}

static int write_whole(const char *path, const void *d, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t w = fwrite(d, 1, n, f);
    if (fclose(f) != 0 || w != n) return -1;
    return 0;
}

static int abs_path(const char *p, char *out, size_t cap) {
#ifdef _WIN32
    if (!_fullpath(out, p, cap)) return -1;
#else
    char *r = realpath(p, NULL);
    if (!r) return -1;
    snprintf(out, cap, "%s", r);
    free(r);
#endif
    slashes(out);
    return 0;
}

static const char *home_dir(void) {
#ifdef _WIN32
    const char *h = getenv("USERPROFILE");
    if (h && *h) return h;
#endif
    const char *e = getenv("HOME");
    return e && *e ? e : NULL;
}

static void hex(const unsigned char *d, size_t n, char *out) {
    static const char *x = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) { out[i * 2] = x[d[i] >> 4]; out[i * 2 + 1] = x[d[i] & 15]; }
    out[n * 2] = 0;
}

static uint16_t rd16(const unsigned char *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const unsigned char *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t rd32be(const unsigned char *p) { return (uint32_t)p[3] | (uint32_t)p[2] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24; }
static void wr32(unsigned char *p, uint32_t v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24); }

static int has_bytes(const unsigned char *d, size_t n, const char *s) {
    size_t k = strlen(s);
    for (size_t i = 0; i + k <= n; i++)
        if (d[i] == (unsigned char)s[0] && memcmp(d + i, s, k) == 0) return 1;
    return 0;
}

/* ---- the app bundle --------------------------------------------------- */

typedef struct { char *abs, *rel; unsigned char *data; size_t len; int pkg; } BFile;
typedef struct {
    BFile *f; int n, cap;
    char **pkgs; int npkgs;
    int failed;
    char cwd[4096];     /* set with --include: the app starts in this folder */
    char skip[4096];    /* the output file, in case an include covers it */
} Bundle;

static int bundle_find(Bundle *b, const char *abs) {
    for (int i = 0; i < b->n; i++) if (strcmp(b->f[i].abs, abs) == 0) return i;
    return -1;
}

static void scan_file(Bundle *b, int idx);

static void add_file(Bundle *b, const char *path, const char *pkg_rel) {
    char abs[4096];
    if (abs_path(path, abs, sizeof abs) != 0) return;
    if (bundle_find(b, abs) >= 0 || strcmp(abs, b->skip) == 0) return;
    size_t len;
    unsigned char *data = read_whole(abs, &len);
    if (!data) { fprintf(stderr, "xs build: cannot read %s\n", abs); b->failed = 1; return; }
    if (b->n == b->cap) { b->cap = b->cap ? b->cap * 2 : 16; b->f = realloc(b->f, sizeof(BFile) * (size_t)b->cap); }
    BFile *f = &b->f[b->n++];
    f->abs = strdup(abs);
    f->rel = pkg_rel ? strdup(pkg_rel) : NULL;
    f->data = data;
    f->len = len;
    f->pkg = pkg_rel != NULL;
    size_t al = strlen(abs);
    if (al > 3 && strcmp(abs + al - 3, ".xs") == 0) scan_file(b, b->n - 1);
}

static void add_tree(Bundle *b, const char *dir, const char *rel) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char p[4096], r[4096];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        snprintf(r, sizeof r, "%s/%s", rel, e->d_name);
        if (is_dir(p)) add_tree(b, p, r);
        else if (is_file(p)) add_file(b, p, r);
    }
    closedir(d);
}

/* --include: a file, or a folder taken whole (minus dot entries) */
static void add_include(Bundle *b, const char *path) {
    if (is_file(path)) { add_file(b, path, NULL); return; }
    DIR *d = opendir(path);
    if (!d) { fprintf(stderr, "xs build: cannot include %s\n", path); b->failed = 1; return; }
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char p[4096];
        snprintf(p, sizeof p, "%s/%s", path, e->d_name);
        if (is_dir(p) || is_file(p)) add_include(b, p);
    }
    closedir(d);
}

/* packages resolve like the interpreter does: ./.xs_lib, ./xs_lib,
   ~/.xs/lib, $XS_LIB_PATH. They ship under xs_lib/ and the app points
   XS_LIB_PATH there. */
static int add_package(Bundle *b, const char *name) {
    for (int i = 0; i < b->npkgs; i++) if (strcmp(b->pkgs[i], name) == 0) return 1;
    char dirs[4][4096];
    int nd = 0;
    snprintf(dirs[nd++], 4096, ".xs_lib/%s", name);
    snprintf(dirs[nd++], 4096, "xs_lib/%s", name);
    const char *h = getenv("HOME");
    if (h) snprintf(dirs[nd++], 4096, "%s/.xs/lib/%s", h, name);
    const char *lp = getenv("XS_LIB_PATH");
    if (lp) snprintf(dirs[nd++], 4096, "%s/%s", lp, name);
    for (int i = 0; i < nd; i++) {
        if (!is_dir(dirs[i])) continue;
        b->pkgs = realloc(b->pkgs, sizeof(char *) * (size_t)(b->npkgs + 1));
        b->pkgs[b->npkgs++] = strdup(name);
        char rel[4096];
        snprintf(rel, sizeof rel, "xs_lib/%s", name);
        add_tree(b, dirs[i], rel);
        return 1;
    }
    return 0;
}

static void add_dep(Bundle *b, const char *from, const char *p, int is_load) {
    int bare = !strchr(p, '/') && !strstr(p, ".xs");
    if (bare && !is_load) {
        /* `use "http"` is usually a built-in module; only a package by
           that name needs shipping */
        add_package(b, p);
        return;
    }
    char cand[4096];
    if (p[0] == '/' || (isalpha((unsigned char)p[0]) && p[1] == ':')) {
        snprintf(cand, sizeof cand, "%s", p);
    } else {
        const char *sl = strrchr(from, '/');
        snprintf(cand, sizeof cand, "%.*s/%s", sl ? (int)(sl - from) : 1, sl ? from : ".", p);
    }
    size_t cl = strlen(cand);
    if (cl && cand[cl - 1] == '/') cand[--cl] = 0;
    if (is_dir(cand)) {
        char t[4096];
        snprintf(t, sizeof t, "%s/mod.xs", cand);
        if (!is_file(t)) snprintf(t, sizeof t, "%s/index.xs", cand);
        snprintf(cand, sizeof cand, "%s", t);
    }
    if (is_file(cand)) { add_file(b, cand, NULL); return; }

    char name[4096];
    snprintf(name, sizeof name, "%s", p);
    size_t nl = strlen(name);
    if (nl > 3 && strcmp(name + nl - 3, ".xs") == 0) name[nl - 3] = 0;
    if (!strchr(name, '/') && add_package(b, name)) return;
    fprintf(stderr, "xs build: warning: cannot find \"%s\" (from %s), leaving it out\n", p, from);
}

static void scan_file(Bundle *b, int idx) {
    char *src = malloc(b->f[idx].len + 1);
    memcpy(src, b->f[idx].data, b->f[idx].len);
    src[b->f[idx].len] = 0;
    char *from = strdup(b->f[idx].abs);
    Lexer lex;
    lexer_init(&lex, src, from);
    TokenArray ta = lexer_tokenize(&lex);
    for (int i = 0; i + 1 < ta.len; i++) {
        Token *t = &ta.items[i];
        if (t->kind != TK_USE && t->kind != TK_LOAD) continue;
        int j = i + 1, is_load = t->kind == TK_LOAD;
        if (t->kind == TK_USE && ta.items[j].kind == TK_IDENT && ta.items[j].sval &&
            strcmp(ta.items[j].sval, "plugin") == 0) { j++; is_load = 1; }
        if (j < ta.len && ta.items[j].kind == TK_STRING && ta.items[j].sval)
            add_dep(b, from, ta.items[j].sval, is_load);
    }
    token_array_free(&ta);
    comment_list_free(&lex.comments);
    free(from);
    free(src);
}

/* user files go under their deepest common directory, so `use "../x"`
   still points at the right place once unpacked */
static int bundle_finish(Bundle *b, Buf *out) {
    const char *r = b->f[0].abs;
    size_t root = (size_t)(strrchr(r, '/') - r);
    /* the starting folder has to be inside the bundle as well */
    char cwd_file[4200] = "";
    if (b->cwd[0]) snprintf(cwd_file, sizeof cwd_file, "%s/.", b->cwd);
    for (int i = 1; i <= b->n; i++) {
        const char *a = i < b->n ? b->f[i].abs : cwd_file;
        if ((i < b->n && b->f[i].pkg) || !a[0]) continue;
        while (!(strncmp(a, r, root) == 0 && a[root] == '/')) {
            size_t k = root;
            while (k > 0 && r[k - 1] != '/') k--;
            if (k == 0) {
                fprintf(stderr, "xs build: %s and %s share no directory\n", r, a);
                return -1;
            }
            root = k - 1;
        }
    }
    for (int i = 0; i < b->n; i++)
        if (!b->f[i].pkg) b->f[i].rel = strdup(b->f[i].abs + root + 1);
    const char *cwd_rel = NULL;
    if (b->cwd[0]) cwd_rel = strlen(b->cwd) > root ? b->cwd + root + 1 : ".";
    for (int i = 0; i < b->n; i++) {
        if (strchr(b->f[i].rel, '\n')) {
            fprintf(stderr, "xs build: file name with a newline: %s\n", b->f[i].abs);
            return -1;
        }
    }
    buf_str(out, "xs-app 1\n");
    buf_fmt(out, "main %s\n", b->f[0].rel);
    if (cwd_rel) buf_fmt(out, "cwd %s\n", cwd_rel);
    for (int i = 0; i < b->n; i++) {
        buf_fmt(out, "file %zu %s\n", b->f[i].len, b->f[i].rel);
        buf_add(out, b->f[i].data, b->f[i].len);
    }
    buf_str(out, "end\n");
    return 0;
}

/* ---- runtimes --------------------------------------------------------- */

enum { RT_WIN, RT_LINUX_X64, RT_LINUX_ARM64, RT_MAC_ARM64, RT_MAC_X64, RT_WASM, RT_COUNT };

static const struct { const char *key, *asset, *uname; } RT[RT_COUNT] = {
    { "windows-x86_64", "xs-windows-x86_64.exe", NULL },
    { "linux-x86_64",   "xs-linux-x86_64",       "\"Linux x86_64\"|\"Linux amd64\"" },
    { "linux-aarch64",  "xs-linux-aarch64",      "\"Linux aarch64\"|\"Linux arm64\"" },
    { "macos-arm64",    "xs-macos-arm64",        "\"Darwin arm64\"" },
    { "macos-x86_64",   "xs-macos-x86_64",       "\"Darwin x86_64\"" },
    { "browser",        "xs-browser.wasm",       NULL },
};

typedef struct {
    unsigned char *d; size_t n;     /* as found */
    unsigned char *z; size_t zn;    /* gzipped, as stored */
    char from[512];
    size_t off;
    int shared;
} Runtime;

/* which platforms a binary runs on, from its own headers */
static unsigned classify(const unsigned char *d, size_t n) {
    if (n > 0x40 && d[0] == 'M' && d[1] == 'Z') {
        uint32_t pe = rd32(d + 0x3c);
        if (pe + 6 < n && memcmp(d + pe, "PE\0\0", 4) == 0 && rd16(d + pe + 4) == 0x8664)
            return 1u << RT_WIN;
        return 0;
    }
    if (n > 20 && memcmp(d, "\x7f" "ELF", 4) == 0 && d[4] == 2) {
        uint16_t m = rd16(d + 18);
        if (m == 62) return 1u << RT_LINUX_X64;
        if (m == 183) return 1u << RT_LINUX_ARM64;
        return 0;
    }
    if (n > 8 && rd32(d) == 0xfeedfacf) {
        uint32_t cpu = rd32(d + 4);
        if (cpu == 0x01000007) return 1u << RT_MAC_X64;
        if (cpu == 0x0100000c) return 1u << RT_MAC_ARM64;
        return 0;
    }
    if (n > 8 && rd32be(d) == 0xcafebabe && rd32be(d + 4) < 8) {
        unsigned m = 0;
        uint32_t cnt = rd32be(d + 4);
        for (uint32_t i = 0; i < cnt && 8 + i * 20 + 4 <= n; i++) {
            uint32_t cpu = rd32be(d + 8 + i * 20);
            if (cpu == 0x01000007) m |= 1u << RT_MAC_X64;
            if (cpu == 0x0100000c) m |= 1u << RT_MAC_ARM64;
        }
        return m;
    }
    if (n > 8 && memcmp(d, "\0asm", 4) == 0) return 1u << RT_WASM;
    return 0;
}

static int self_exe(char *out, size_t cap) {
#if defined(_WIN32)
    DWORD k = GetModuleFileNameA(NULL, out, (DWORD)cap);
    return k == 0 || k >= cap ? -1 : 0;
#elif defined(__linux__)
    ssize_t k = readlink("/proc/self/exe", out, cap - 1);
    if (k <= 0) return -1;
    out[k] = 0;
    return 0;
#elif defined(__APPLE__)
    uint32_t k = (uint32_t)cap;
    return _NSGetExecutablePath(out, &k) == 0 ? 0 : -1;
#else
    (void)out; (void)cap;
    return -1;
#endif
}

/* offer a binary for every slot it fits that's still empty */
static void offer(Runtime *rt, unsigned char *d, size_t n, const char *from) {
    unsigned m = classify(d, n);
    int used = 0;
    for (int k = 0; k < RT_COUNT; k++) {
        if (!(m & (1u << k)) || rt[k].d) continue;
        /* native runtimes have to know how to find the app in the file */
        if (k != RT_WASM && !has_bytes(d, n, APP_MARK)) {
            fprintf(stderr, "xs build: %s is an older xs, it can't run apps; ignoring it\n", from);
            break;
        }
        rt[k].d = d;
        rt[k].n = n;
        rt[k].shared = used;
        snprintf(rt[k].from, sizeof rt[k].from, "%s", from);
        used = 1;
    }
    if (!used) free(d);
}

static int sha256_matches(const unsigned char *d, size_t n, const char *sumfile) {
    unsigned char dig[32];
    char hx[65];
    br_sha256_context c;
    br_sha256_init(&c);
    br_sha256_update(&c, d, n);
    br_sha256_out(&c, dig);
    hex(dig, 32, hx);
    return strncmp(sumfile, hx, 64) == 0;
}

static void collect_runtimes(Runtime *rt, const char *dir, int offline) {
    if (dir) {
        DIR *dd = opendir(dir);
        if (!dd) fprintf(stderr, "xs build: cannot open %s\n", dir);
        struct dirent *e;
        while (dd && (e = readdir(dd)) != NULL) {
            char p[4096];
            snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
            if (e->d_name[0] == '.' || !is_file(p)) continue;
            size_t n;
            unsigned char *d = read_whole(p, &n);
            if (d) offer(rt, d, n, p);
        }
        if (dd) closedir(dd);
    }

    char self[4096];
    if (self_exe(self, sizeof self) == 0) {
        size_t n;
        unsigned char *d = read_whole(self, &n);
        if (d) offer(rt, d, n, "this xs");
    }

    const char *home = home_dir();
    char cache[4096];
    snprintf(cache, sizeof cache, "%s/.xs/runtimes/%s", home ? home : ".", XS_VERSION);
    slashes(cache);
    for (int k = 0; k < RT_COUNT; k++) {
        if (rt[k].d) continue;
        char p[4200];
        snprintf(p, sizeof p, "%s/%s", cache, RT[k].asset);
        size_t n;
        unsigned char *d = read_whole(p, &n);
        if (d) offer(rt, d, n, p);
    }

    if (offline || strcmp(XS_VERSION, "dev") == 0) return;
    for (int k = 0; k < RT_COUNT; k++) {
        if (rt[k].d) continue;
        char url[512];
        snprintf(url, sizeof url, "https://github.com/xs-lang0/xs/releases/download/v%s/%s",
                 XS_VERSION, RT[k].asset);
        fprintf(stderr, "downloading %s\n", url);
        PkgHttpResponse r = {0, NULL, 0};
        if (pkg_http_request("GET", url, NULL, 0, NULL, 0, &r) != 0 || r.status != 200) {
            fprintf(stderr, "xs build: no %s for v%s (HTTP %d)\n", RT[k].asset, XS_VERSION, r.status);
            pkg_http_response_free(&r);
            continue;
        }
        char sumurl[600];
        snprintf(sumurl, sizeof sumurl, "%s.sha256", url);
        PkgHttpResponse s = {0, NULL, 0};
        int ok = pkg_http_request("GET", sumurl, NULL, 0, NULL, 0, &s) == 0 && s.status == 200 &&
                 s.body_len >= 64 && sha256_matches((unsigned char *)r.body, r.body_len, s.body);
        pkg_http_response_free(&s);
        if (!ok) {
            fprintf(stderr, "xs build: %s failed its checksum, not using it\n", RT[k].asset);
            pkg_http_response_free(&r);
            continue;
        }
        unsigned char *d = malloc(r.body_len);
        memcpy(d, r.body, r.body_len);
        offer(rt, d, r.body_len, url);
        if (rt[k].d == d) {
            /* keep it for next time, but only if it was any use */
            char p[4200];
            snprintf(p, sizeof p, "%s/%s", cache, RT[k].asset);
            if (mkdirs(cache) == 0) write_whole(p, r.body, r.body_len);
        }
        pkg_http_response_free(&r);
    }
}

/* ---- the windows exe ---------------------------------------------------- */

/* Copies a PE with its headers moved up so [0, *room) is free for the
   launcher. Everything after the headers shifts by whole file-alignment
   units; the image itself (RVAs, code) is untouched. */
static int pe_rehead(const unsigned char *pe, size_t n, Buf *out, size_t *room) {
    uint32_t L = rd32(pe + 0x3c);
    const unsigned char *coff = pe + L + 4;
    uint16_t nsec = rd16(coff + 2);
    uint16_t optsz = rd16(coff + 16);
    const unsigned char *opt = coff + 20;
    if (rd16(opt) != 0x20b) { fprintf(stderr, "xs build: windows runtime isn't PE32+\n"); return -1; }
    uint32_t falign = rd32(opt + 36);
    uint32_t oldh = rd32(opt + 60);
    size_t ntsize = 24 + optsz + 40u * nsec;
    const unsigned char *sec = opt + optsz;
    uint32_t v0 = 0xffffffffu;
    for (int i = 0; i < nsec; i++) {
        uint32_t va = rd32(sec + i * 40 + 12);
        if (va && va < v0) v0 = va;
    }
    /* the headers have to stay below the first section once mapped */
    size_t s = (v0 - ntsize) & ~(size_t)7;
    while (s > 0x200 && (((s + ntsize + falign - 1) & ~(size_t)(falign - 1)) > v0 ||
                         ((s >> 0) & 0xff) == '\'' || ((s >> 8) & 0xff) == '\''))
        s -= 8;
    size_t newh = (s + ntsize + falign - 1) & ~(size_t)(falign - 1);
    if (s <= 0x200 || newh > v0 || newh < oldh) {
        fprintf(stderr, "xs build: no room in the windows runtime's headers\n");
        return -1;
    }
    uint32_t delta = (uint32_t)(newh - oldh);

    buf_pad(out, s, 0);
    buf_add(out, pe + L, ntsize);
    buf_pad(out, newh, 0);
    buf_add(out, pe + oldh, n - oldh);

    unsigned char *nt = out->d + s;
    unsigned char *ncoff = nt + 4, *nopt = ncoff + 20, *nsecs = nopt + optsz;
    wr32(out->d + 0x3c, (uint32_t)s);
    wr32(nopt + 60, (uint32_t)newh);
    if (rd32(ncoff + 8)) wr32(ncoff + 8, rd32(ncoff + 8) + delta);   /* symbol table */
    for (int i = 0; i < nsec; i++) {
        unsigned char *sh = nsecs + i * 40;
        for (int f = 20; f <= 28; f += 4)                            /* raw data, relocs, lines */
            if (rd32(sh + f)) wr32(sh + f, rd32(sh + f) + delta);
    }
    uint32_t ndirs = rd32(nopt + 108);
    if (ndirs > 4 && rd32(nopt + 112 + 4 * 8)) {
        fprintf(stderr, "xs build: note: the windows runtime's signature can't survive this, dropping it\n");
        wr32(nopt + 112 + 4 * 8, 0);
        wr32(nopt + 112 + 4 * 8 + 4, 0);
    }
    if (ndirs > 6 && rd32(nopt + 112 + 6 * 8)) {
        /* debug directory entries point at file offsets too */
        uint32_t rva = rd32(nopt + 112 + 6 * 8), size = rd32(nopt + 112 + 6 * 8 + 4);
        for (int i = 0; i < nsec; i++) {
            unsigned char *sh = nsecs + i * 40;
            uint32_t va = rd32(sh + 12), vs = rd32(sh + 8), raw = rd32(sh + 20);
            if (rva < va || rva >= va + vs || !raw) continue;
            for (uint32_t e = 0; e + 28 <= size; e += 28) {
                size_t at = raw + (rva - va) + e + 24;
                if (at + 4 <= out->n && rd32(out->d + at)) wr32(out->d + at, rd32(out->d + at) + delta);
            }
        }
    }
    *room = s;
    return 0;
}

static void pe_checksum(unsigned char *d, size_t n, size_t at) {
    uint64_t sum = 0;
    for (size_t i = 0; i < n; i += 2) {
        if (i == at || i == at + 2) continue;
        uint32_t w = d[i] | (i + 1 < n ? d[i + 1] << 8 : 0);
        sum += w;
        sum = (sum & 0xffff) + (sum >> 16);
    }
    sum = (sum & 0xffff) + (sum >> 16);
    wr32(d + at, (uint32_t)(sum + n));
}

/* ---- the page ----------------------------------------------------------- */

static void b64(Buf *out, const unsigned char *d, size_t n) {
    static const char *t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char q[4];
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)d[i] << 16 | (i + 1 < n ? d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        q[0] = t[v >> 18 & 63];
        q[1] = t[v >> 12 & 63];
        q[2] = i + 1 < n ? t[v >> 6 & 63] : '=';
        q[3] = i + 2 < n ? t[v & 63] : '=';
        buf_add(out, q, 4);
        if ((i / 3) % 19 == 18) buf_add(out, "\n", 1);
    }
}

extern const char *const xs_everywhere_page[];

/* the page, with the gzipped runtime and bundle in base64; *app_at and
   *app_len say where the bundle's base64 landed in out */
static void write_page(Buf *out, const Runtime *wasm, const unsigned char *app, size_t app_n,
                       size_t *app_at, size_t *app_len) {
    for (int i = 0; xs_everywhere_page[i]; i++) {
        const char *l = xs_everywhere_page[i];
        if (strcmp(l, "@RUNTIME@") == 0) {
            if (wasm->z) b64(out, wasm->z, wasm->zn);
        } else if (strcmp(l, "@APP@") == 0) {
            *app_at = out->n;
            b64(out, app, app_n);
            *app_len = out->n - *app_at;
        } else {
            buf_str(out, l);
            buf_add(out, "\n", 1);
        }
    }
}

/* ---- build -------------------------------------------------------------- */

int xs_build_everywhere(const char *src, const char *out_path, const char *runtimes_dir,
                        const char *const *includes, int nincludes, int offline) {
    static Bundle b;
    memset(&b, 0, sizeof b);
    char outabs[4096];
    /* the output may not exist yet: resolve its folder instead */
    snprintf(outabs, sizeof outabs, "%s", out_path);
    char *osl = strrchr(outabs, '/');
#ifdef _WIN32
    char *obs = strrchr(outabs, '\\');
    if (obs && (!osl || obs > osl)) osl = obs;
#endif
    char odir[4096], oabs[2048];
    snprintf(odir, sizeof odir, "%s", osl ? outabs : ".");
    if (osl) odir[osl - outabs] = 0;
    if (abs_path(odir[0] ? odir : "/", oabs, sizeof oabs) == 0)
        snprintf(b.skip, sizeof b.skip, "%s/%.2000s", oabs, osl ? osl + 1 : out_path);

    add_file(&b, src, NULL);
    if (b.n == 0 || b.failed) return 1;
    if (nincludes > 0) {
        if (abs_path(".", b.cwd, sizeof b.cwd) != 0) return 1;
        for (int i = 0; i < nincludes; i++) add_include(&b, includes[i]);
        if (b.failed) return 1;
    }
    Buf bundle = {0};
    if (bundle_finish(&b, &bundle) != 0) return 1;

    Runtime rt[RT_COUNT];
    memset(rt, 0, sizeof rt);
    collect_runtimes(rt, runtimes_dir, offline);

    /* id: changes whenever the app or any runtime does */
    unsigned char dig[32];
    char id[65];
    br_sha256_context hc;
    br_sha256_init(&hc);
    br_sha256_update(&hc, bundle.d, bundle.n);
    for (int k = 0; k < RT_COUNT; k++) if (rt[k].d) br_sha256_update(&hc, rt[k].d, rt[k].n);
    br_sha256_out(&hc, dig);
    hex(dig, 8, id);

    Buf f = {0};
    size_t room = 4096;
    if (rt[RT_WIN].d) {
        if (pe_rehead(rt[RT_WIN].d, rt[RT_WIN].n, &f, &room) != 0) return 1;
    } else {
        buf_pad(&f, room, 0);
    }
    buf_pad(&f, (f.n + 15) & ~(size_t)15, 0);
    /* the windows runtime has to stay as it is to load; everything else
       is stored gzipped */
    for (int k = RT_LINUX_X64; k <= RT_WASM; k++) {
        if (!rt[k].d) continue;
        int same = -1;
        for (int j = RT_LINUX_X64; j < k; j++) if (rt[j].d == rt[k].d) same = j;
        if (same >= 0) {
            rt[k].z = rt[same].z;
            rt[k].zn = rt[same].zn;
            rt[k].off = rt[same].off;
            continue;
        }
        rt[k].z = xs_gzip(rt[k].d, rt[k].n, &rt[k].zn);
        if (!rt[k].z) { fprintf(stderr, "xs build: out of memory compressing %s\n", RT[k].key); return 1; }
        if (k == RT_WASM) continue;   /* lives in the page */
        rt[k].off = f.n;
        buf_add(&f, rt[k].z, rt[k].zn);
    }
    size_t app_zn;
    unsigned char *app_z = xs_gzip(bundle.d, bundle.n, &app_zn);
    if (!app_z) { fprintf(stderr, "xs build: out of memory compressing the app\n"); return 1; }

    /* the launcher */
    Buf sh = {0};
    buf_str(&sh, "MZxs='\n<noembed>");
    buf_pad(&sh, 0x3c, ' ');
    unsigned char lfanew[4];
    wr32(lfanew, rt[RT_WIN].d ? (uint32_t)room : 0);
    buf_add(&sh, lfanew, 4);
    buf_str(&sh, "'\n");
    buf_str(&sh, "k=\ncase \"$(uname -s) $(uname -m)\" in\n");
    for (int k = RT_LINUX_X64; k <= RT_MAC_X64; k++)
        if (rt[k].d)
            buf_fmt(&sh, "%s) o=%zu n=%zu m=%zu k=%s;;\n", RT[k].uname, rt[k].off + 1, rt[k].zn,
                    rt[k].n, RT[k].key);
    buf_str(&sh, "esac\n"
        "if [ -z \"$k\" ]; then\n"
        "  echo \"$0: this file has no build for $(uname -s) $(uname -m)\" >&2\n"
        "  exit 1\n"
        "fi\n");
    buf_fmt(&sh, "d=\"${HOME:-/tmp}/.xs/run/%s\"\n", id);
    buf_str(&sh, "r=\"$d/$k\"\n"
        "if [ ! -x \"$r\" ]; then\n"
        "  if ! command -v gzip > /dev/null 2>&1; then\n"
        "    echo \"$0: needs gzip to unpack itself the first time\" >&2\n"
        "    exit 1\n"
        "  fi\n"
        "  mkdir -p \"$d\" && tail -c +$o \"$0\" | head -c $n | gzip -dc > \"$r.$$\" &&\n"
        "  s=$(wc -c < \"$r.$$\") && [ $s -eq $m ] && chmod +x \"$r.$$\" && mv -f \"$r.$$\" \"$r\" || {\n"
        "    rm -f \"$r.$$\"\n"
        "    echo \"$0: could not unpack into $d\" >&2\n"
        "    exit 1\n"
        "  }\n"
        "fi\n"
        "XS_APP=\"$0\" exec \"$r\" \"$@\"\n"
        "exit 1\n");
    if (sh.n > room) {
        fprintf(stderr, "xs build: launcher is %zu bytes, only %zu fit\n", sh.n, room);
        return 1;
    }
    buf_pad(&sh, room, '\n');
    for (size_t i = 6; i < 0x40; i++)
        if (sh.d[i] == '\'') { fprintf(stderr, "xs build: bad header offset\n"); return 1; }
    memcpy(f.d, sh.d, room);

    /* everything so far is raw text inside <noembed>; only its end tag
       could cut it short */
    for (size_t i = 0; i + 9 <= f.n; i++) {
        if (f.d[i] == '<' && f.d[i + 1] == '/' && (f.d[i + 2] | 0x20) == 'n') {
            char t[8];
            for (int j = 0; j < 7; j++) t[j] = (char)(f.d[i + 2 + j] | 0x20);
            t[7] = 0;
            if (strcmp(t, "noembed") == 0) {
                fprintf(stderr, "xs build: a runtime contains a noembed end tag at %zu\n", i);
                return 1;
            }
        }
    }

    buf_str(&f, "\n</");
    buf_str(&f, "noembed>\n");
    size_t app_at = 0, app_len = 0;
    write_page(&f, &rt[RT_WASM], app_z, app_zn, &app_at, &app_len);
    buf_fmt(&f, APP_MARK "id=%s bundle=%zu,%zu -->\n", id, app_at, app_len);

    if (rt[RT_WIN].d) pe_checksum(f.d, f.n, room + 24 + 64);

    if (write_whole(out_path, f.d, f.n) != 0) {
        fprintf(stderr, "xs build: cannot write %s\n", out_path);
        return 1;
    }
#ifndef _WIN32
    chmod(out_path, 0755);
#endif

    fprintf(stderr, "built %s (%zu bytes, %d file%s)\n", out_path, f.n, b.n, b.n == 1 ? "" : "s");
    int missing = 0;
    for (int k = 0; k < RT_COUNT; k++) {
        if (rt[k].d) fprintf(stderr, "  %-15s %s\n", RT[k].key, rt[k].from);
        else { fprintf(stderr, "  %-15s missing\n", RT[k].key); missing = 1; }
    }
    if (missing)
        fprintf(stderr, "add the missing ones with --runtimes <dir> (xs release binaries)\n");
    return 0;
}

/* ---- running ------------------------------------------------------------ */

static int unpack(const unsigned char *d, size_t n, const char *dir, char *main_rel, size_t cap,
                  char *cwd_rel, size_t cwd_cap) {
    const char *p = (const char *)d, *end = p + n;
    const char *nl = memchr(p, '\n', (size_t)(end - p));
    if (!nl || strncmp(p, "xs-app 1\n", 9) != 0) return -1;
    p = nl + 1;
    while (p < end) {
        nl = memchr(p, '\n', (size_t)(end - p));
        if (!nl) return -1;
        size_t ll = (size_t)(nl - p);
        if (ll == 3 && strncmp(p, "end", 3) == 0) return 0;
        if (ll > 5 && strncmp(p, "main ", 5) == 0) {
            snprintf(main_rel, cap, "%.*s", (int)(ll - 5), p + 5);
            p = nl + 1;
            continue;
        }
        if (ll > 4 && strncmp(p, "cwd ", 4) == 0) {
            snprintf(cwd_rel, cwd_cap, "%.*s", (int)(ll - 4), p + 4);
            p = nl + 1;
            continue;
        }
        if (ll < 6 || strncmp(p, "file ", 5) != 0) return -1;
        char *sp;
        unsigned long long sz = strtoull(p + 5, &sp, 10);
        if (*sp != ' ' || sp >= nl) return -1;
        char rel[4096], path[8400];
        snprintf(rel, sizeof rel, "%.*s", (int)(nl - sp - 1), sp + 1);
        if (strstr(rel, "..") && (strncmp(rel, "../", 3) == 0 || strstr(rel, "/../"))) return -1;
        p = nl + 1;
        if ((size_t)(end - p) < sz) return -1;
        snprintf(path, sizeof path, "%s/%s", dir, rel);
        char *sl = strrchr(path, '/');
        *sl = 0;
        if (mkdirs(path) != 0) return -1;
        *sl = '/';
        if (write_whole(path, p, (size_t)sz) != 0) return -1;
        p += sz;
    }
    return -1;
}

/* base64 text (with line breaks) back to bytes */
static unsigned char *unbase64(const unsigned char *s, size_t n, size_t *out_n) {
    unsigned char *o = malloc(n / 4 * 3 + 3);
    if (!o) return NULL;
    uint32_t acc = 0;
    int bits = 0;
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        int c = s[i], v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+') v = 62;
        else if (c == '/') v = 63;
        else continue;
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) { bits -= 8; o[k++] = (unsigned char)(acc >> bits); }
    }
    *out_n = k;
    return o;
}

static int set_env(const char *k, const char *v) {
#ifdef _WIN32
    return _putenv_s(k, v);
#else
    return setenv(k, v, 1);
#endif
}

int xs_app_prepare(int *pargc, char ***pargv) {
    char self[4096];
#ifdef _WIN32
    DWORD k = GetModuleFileNameA(NULL, self, sizeof self);
    if (k == 0 || k >= sizeof self) return 0;
#else
    const char *e = getenv("XS_APP");
    if (!e || !*e) return 0;
    snprintf(self, sizeof self, "%s", e);
    unsetenv("XS_APP");
#endif

    FILE *f = fopen(self, "rb");
    if (!f) {
#ifdef _WIN32
        return 0;
#else
        fprintf(stderr, "xs: cannot open %s\n", self);
        exit(1);
#endif
    }
    char tail[257];
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    long at = sz > 256 ? sz - 256 : 0;
    fseek(f, at, SEEK_SET);
    size_t got = fread(tail, 1, 256, f);
    tail[got] = 0;
    for (size_t i = 0; i < got; i++) if (!tail[i]) tail[i] = ' ';
    char *m = strstr(tail, APP_MARK);
    char id[33];
    unsigned long long boff = 0, blen = 0;
    if (!m || sscanf(m + strlen(APP_MARK), "id=%32[0-9a-f] bundle=%llu,%llu", id, &boff, &blen) != 3) {
        fclose(f);
#ifdef _WIN32
        return 0;   /* a plain xs.exe */
#else
        fprintf(stderr, "xs: %s isn't an xs app\n", self);
        exit(1);
#endif
    }

    const char *home = home_dir();
    char base[4000], dir[4096], done[4200];
    snprintf(base, sizeof base, "%s/.xs/run/%s", home ? home : ".", id);
    slashes(base);
    snprintf(dir, sizeof dir, "%s/src", base);
    snprintf(done, sizeof done, "%s/.unpacked", dir);

    char main_rel[4096] = "", cwd_rel[4096] = "";
    char mainfile[4200], cwdfile[4200];
    snprintf(mainfile, sizeof mainfile, "%s/.main", dir);
    snprintf(cwdfile, sizeof cwdfile, "%s/.cwd", dir);
    if (!is_file(done)) {
        /* the bundle is the page's base64 copy: gzip inside base64 */
        unsigned char *t = malloc((size_t)blen + 1), *z = NULL, *d = NULL;
        size_t zn = 0, dn = 0;
        if (t && fseek(f, (long)boff, SEEK_SET) == 0 && fread(t, 1, (size_t)blen, f) == blen &&
            (z = unbase64(t, (size_t)blen, &zn)) != NULL)
            d = xs_gunzip(z, zn, &dn);
        free(t);
        free(z);
        if (!d) {
            fprintf(stderr, "xs: %s is damaged\n", self);
            exit(1);
        }
        /* unpack next to the final place, then move it in whole, so two
           first runs at once can't see half an app */
        char tmp[4300];
        snprintf(tmp, sizeof tmp, "%s/src.%d", base, (int)getpid());
        if (mkdirs(tmp) != 0 ||
            unpack(d, dn, tmp, main_rel, sizeof main_rel, cwd_rel, sizeof cwd_rel) != 0) {
            fprintf(stderr, "xs: could not unpack %s into %s\n", self, tmp);
            exit(1);
        }
        char tmpmain[4400], tmpcwd[4400], tmpdone[4400];
        snprintf(tmpmain, sizeof tmpmain, "%s/.main", tmp);
        snprintf(tmpcwd, sizeof tmpcwd, "%s/.cwd", tmp);
        snprintf(tmpdone, sizeof tmpdone, "%s/.unpacked", tmp);
        write_whole(tmpmain, main_rel, strlen(main_rel));
        if (cwd_rel[0]) write_whole(tmpcwd, cwd_rel, strlen(cwd_rel));
        write_whole(tmpdone, "", 0);
        if (rename(tmp, dir) != 0 && !is_file(done)) {
            fprintf(stderr, "xs: could not unpack %s into %s\n", self, dir);
            exit(1);
        }
        free(d);
    }
    fclose(f);
    size_t ml;
    unsigned char *mr = read_whole(mainfile, &ml);
    if (!mr) { fprintf(stderr, "xs: %s is damaged\n", dir); exit(1); }
    snprintf(main_rel, sizeof main_rel, "%.*s", (int)ml, (char *)mr);
    free(mr);
    cwd_rel[0] = 0;
    if ((mr = read_whole(cwdfile, &ml)) != NULL) {
        snprintf(cwd_rel, sizeof cwd_rel, "%.*s", (int)ml, (char *)mr);
        free(mr);
    }

    char lib[4200];
    snprintf(lib, sizeof lib, "%s/xs_lib", dir);
    if (is_dir(lib)) set_env("XS_LIB_PATH", lib);

    /* with bundled files the app starts where they are, like it did on
       the machine that built it; where the user was stays in XS_APP_CWD */
    if (cwd_rel[0]) {
        char here[4096], there[8400];
        if (getcwd(here, sizeof here)) set_env("XS_APP_CWD", here);
        snprintf(there, sizeof there, "%s/%s", dir, cwd_rel);
        if (chdir(there) != 0) {
            fprintf(stderr, "xs: cannot enter %s\n", there);
            exit(1);
        }
    }

    int argc = *pargc;
    char **nv = malloc(sizeof(char *) * (size_t)(argc + 3));
    char *mp = malloc(strlen(dir) + strlen(main_rel) + 2);
    sprintf(mp, "%s/%s", dir, main_rel);
    nv[0] = (*pargv)[0];
    nv[1] = "--";
    nv[2] = mp;
    for (int i = 1; i < argc; i++) nv[i + 2] = (*pargv)[i];
    nv[argc + 2] = NULL;
    *pargc = argc + 2;
    *pargv = nv;
    return 1;
}
