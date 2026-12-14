#include "transpiler/c_runtime.h"
#include "core/xs.h"
#include <stddef.h>
#include <string.h>

/* The C runtime of --emit c, in pieces: c_gen.c puts in the ones a program
   uses. Each entry is one top-level declaration (or an #if around a few),
   the names it gives, and the part it belongs to; a part other than core
   only goes in when the program needs it. Comments stay here. */

/* Calls instead of a table: every pointer in a table is one more for the
   loader to fix up, each time xs starts. */
static CRuntimePart *g_parts;
static int g_n_parts, g_cap_parts;
static void add_part(const char *part, const char *defs, const char *text) {
    if (g_n_parts == g_cap_parts) {
        g_cap_parts = g_cap_parts ? g_cap_parts * 2 : 1024;
        g_parts = xs_realloc(g_parts, (size_t)g_cap_parts * sizeof *g_parts);
    }
    g_parts[g_n_parts++] = (CRuntimePart){ part, defs, text };
}

const CRuntimePart *c_runtime_parts(void) {
    if (g_parts) return g_parts;
    add_part("re", "", "#define XS_WITH_RE\n");
    add_part("task", "", "#define XS_WITH_TASK\n");
    add_part("collections", "", "#define XS_WITH_COLL\n");
    add_part("reactive", "", "#define XS_WITH_REACTIVE\n");
    /* ---------------- core ---------------- */
    add_part("core", "WIN32_LEAN_AND_MEAN _DARWIN_C_SOURCE _DEFAULT_SOURCE _POSIX_C_SOURCE _XOPEN_SOURCE __USE_MINGW_ANSI_STDIO",
      "#if defined(_WIN32)\n"
      "#  define __USE_MINGW_ANSI_STDIO 1\n"
      "#  define WIN32_LEAN_AND_MEAN\n"
      "#  define _CRT_SECURE_NO_WARNINGS\n"
      "#  define _CRT_NONSTDC_NO_WARNINGS\n"
      "#  define _USE_MATH_DEFINES\n"
      "#else\n"
      "#  define _POSIX_C_SOURCE 200809L\n"
      "#  define _XOPEN_SOURCE 700\n"
      "#  define _DEFAULT_SOURCE\n"
      "#  define _DARWIN_C_SOURCE\n"
      "#endif\n");
    add_part("core", "",
      "#include <stdio.h>\n");
    add_part("core", "",
      "#include <stdlib.h>\n");
    add_part("core", "",
      "#include <string.h>\n");
    add_part("core", "",
      "#include <stdint.h>\n");
    add_part("core", "",
      "#include <stdarg.h>\n");
    add_part("core", "",
      "#include <ctype.h>\n");
    add_part("core", "",
      "#include <math.h>\n");
    add_part("core", "",
      "#include <time.h>\n");
    add_part("core", "",
      "#include <errno.h>\n");
    add_part("core", "",
      "#include <sys/stat.h>\n");
    add_part("core", "",
      "#include <sys/types.h>\n");
    add_part("core", "",
      "#if defined(_WIN32)\n"
      "#  include <windows.h>\n"
      "#  include <direct.h>\n"
      "#  include <io.h>\n"
      "#  include <fcntl.h>\n"
      "#else\n"
      "#  include <unistd.h>\n"
      "#  include <dirent.h>\n"
      "#  include <sys/time.h>\n"
      "#  include <sys/resource.h>\n"
      "#endif\n");
    add_part("core", "",
      "#if defined(_MSC_VER) && !defined(__clang__)\n"
      "#  include <intrin.h>\n"
      "#  define __builtin_expect(x, v) (x)\n"
      "static __forceinline int xs_addo(int64_t a, int64_t b, int64_t *r) {\n"
      "    *r = (int64_t)((uint64_t)a + (uint64_t)b);\n"
      "    return ((a ^ *r) & (b ^ *r)) < 0;\n"
      "}\n"
      "static __forceinline int xs_subo(int64_t a, int64_t b, int64_t *r) {\n"
      "    *r = (int64_t)((uint64_t)a - (uint64_t)b);\n"
      "    return ((a ^ b) & (a ^ *r)) < 0;\n"
      "}\n"
      "static __forceinline int xs_mulo(int64_t a, int64_t b, int64_t *r) {\n"
      "    int64_t hi = __mulh(a, b);\n"
      "    *r = (int64_t)((uint64_t)a * (uint64_t)b);\n"
      "    return hi != (*r >> 63);\n"
      "}\n"
      "#  define __builtin_add_overflow(a, b, r) xs_addo(a, b, r)\n"
      "#  define __builtin_sub_overflow(a, b, r) xs_subo(a, b, r)\n"
      "#  define __builtin_mul_overflow(a, b, r) xs_mulo(a, b, r)\n"
      "#  ifndef S_ISDIR\n"
      "#    define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)\n"
      "#    define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)\n"
      "#  endif\n"
      "#endif\n");
    add_part("core", "XT_ARR XT_BIG XT_BOOL XT_CHAR XT_DEL XT_DUR XT_EXIT XT_FLOAT XT_FN XT_INT XT_MAP XT_MOD XT_NAT XT_NULL XT_OVL XT_RANGE XT_RE XT_RES XT_SIGNAL XT_STR XT_TUP XT_UNSET",
      "/* ---- values ---- */\n"
      "enum { XT_NULL, XT_BOOL, XT_INT, XT_BIG, XT_FLOAT, XT_STR, XT_CHAR, XT_ARR, XT_MAP, XT_TUP,\n"
      "       XT_NAT = 11, XT_RES = 13, XT_RANGE = 16, XT_SIGNAL = 17, XT_RE = 19, XT_MOD = 20,\n"
      "       XT_OVL = 21, XT_DUR = 22, XT_FN = 23, XT_UNSET = 30, XT_DEL = 31, XT_EXIT = 32 };\n");
    add_part("core", "xs_val",
      "typedef struct xs_val xs_val;\n");
    add_part("core", "xs_nat",
      "typedef xs_val (*xs_nat)(xs_val *a, int n);\n");
    add_part("core", "xs_arr",
      "typedef struct { xs_val *v; int n, cap; } xs_arr;\n");
    add_part("core", "xs_map",
      "typedef struct xs_map { char **k; xs_val *v; uint32_t *h; int *ord; int len, cap; struct xs_map *proto; } xs_map;\n");
    add_part("core", "xs_rng",
      "typedef struct { int64_t a, b, step; int incl; } xs_rng;\n");
    add_part("core", "xs_val",
      "struct xs_val { int tag; union { int64_t i; double f; char *s; xs_arr *a; xs_map *m; xs_rng *r;\n"
      "    struct xs_res *e; struct xs_sig *g; struct xs_clo *c; xs_nat n; void *p; }; };\n");
    add_part("core", "xs_res",
      "/* Ok(x), Err(x), Some(x) */\n"
      "typedef struct xs_res { const char *var; xs_val v; } xs_res;\n");
    add_part("core", "xs_sig",
      "typedef struct xs_sig { xs_val v, compute; xs_arr subs; int busy; } xs_sig;\n");
    add_part("core", "xs_proto",
      "typedef struct xs_proto {\n"
      "    const char *name;\n"
      "    xs_val (*fn)(struct xs_clo *c, xs_val *a, uint64_t given);\n"
      "    int arity;              /* parameters, the rest one not counted */\n"
      "    int np, rest, self, pure, min;\n"
      "    const char *const *pn;  /* parameter names */\n"
      "} xs_proto;\n");
    add_part("core", "xs_clo",
      "typedef struct xs_clo { const xs_proto *p; xs_val **up; } xs_clo;\n");
    add_part("core", "xs_key",
      "/* a name the program uses: a field, a method or a global */\n"
      "typedef struct { const char *s; uint32_t h; int id; int at; xs_val *pre; } xs_key;\n");
    add_part("core", "XS_NULL",
      "#define XS_NULL     ((xs_val){.tag = XT_NULL})\n");
    add_part("core", "XS_INT",
      "#define XS_INT(x)   ((xs_val){.tag = XT_INT, .i = (x)})\n");
    add_part("core", "XS_FLOAT",
      "#define XS_FLOAT(x) ((xs_val){.tag = XT_FLOAT, .f = (x)})\n");
    add_part("core", "XS_BOOL",
      "#define XS_BOOL(x)  ((xs_val){.tag = XT_BOOL, .i = (x) ? 1 : 0})\n");
    add_part("core", "XS_STR",
      "#define XS_STR(x)   ((xs_val){.tag = XT_STR, .s = (char *)(x)})\n");
    add_part("core", "XS_DUR",
      "#define XS_DUR(x)   ((xs_val){.tag = XT_DUR, .i = (x)})\n");
    add_part("core", "XS_BIG",
      "#define XS_BIG(x)   ((xs_val){.tag = XT_BIG, .s = (char *)(x)})\n");
    add_part("core", "XS_NAT",
      "#define XS_NAT(x)   ((xs_val){.tag = XT_NAT, .n = (x)})\n");
    add_part("core", "XS_LIKELY",
      "#define XS_LIKELY(x)   __builtin_expect(!!(x), 1)\n");
    add_part("core", "XS_UNLIKELY",
      "#define XS_UNLIKELY(x) __builtin_expect(!!(x), 0)\n");
    add_part("core", "XS_UNUSED xs_blk xs_blk_end",
      "#if defined(__GNUC__)\n"
      "#  define XS_UNUSED __attribute__((unused))\n"
      "#else\n"
      "#  define XS_UNUSED\n"
      "#endif\n"
      "\n"
      "/* ---- memory: nothing is freed, so it comes from blocks ---- */\n"
      "static char *xs_blk, *xs_blk_end;\n");
    add_part("core", "xs_oom",
      "static void xs_oom(void) { fflush(stdout); fprintf(stderr, \"xs: out of memory\\n\"); exit(1); }\n");
    add_part("core", "xs_alloc",
      "static void *xs_alloc(size_t n) {\n"
      "    n = (n + 15) & ~(size_t)15;\n"
      "    if (XS_UNLIKELY((size_t)(xs_blk_end - xs_blk) < n)) {\n"
      "        if (n > 65536) { void *p = calloc(1, n); if (!p) xs_oom(); return p; }\n"
      "        xs_blk = calloc(1, 1 << 20);\n"
      "        if (!xs_blk) xs_oom();\n"
      "        xs_blk_end = xs_blk + (1 << 20);\n"
      "    }\n"
      "    void *p = xs_blk;\n"
      "    xs_blk += n;\n"
      "    return p;\n"
      "}\n");
    add_part("core", "xs_realloc",
      "static void *xs_realloc(void *p, size_t n) { p = realloc(p, n ? n : 1); if (!p) xs_oom(); return p; }\n");
    add_part("core", "xs_sdupn",
      "static char *xs_sdupn(const char *s, size_t n) {\n"
      "    char *r = xs_alloc(n + 1);\n"
      "    memcpy(r, s, n);\n"
      "    r[n] = 0;\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_sdup",
      "static char *xs_sdup(const char *s) { return xs_sdupn(s, strlen(s)); }\n");
    add_part("core", "xs_strn",
      "static xs_val xs_strn(const char *s, size_t n) { return XS_STR(xs_sdupn(s, n)); }\n");
    add_part("core", "xs_str",
      "static xs_val xs_str(const char *s) { return XS_STR(xs_sdup(s)); }\n");
    add_part("core", "xs_sb",
      "/* text being put together */\n"
      "typedef struct { char *s; size_t n, cap; } xs_sb;\n");
    add_part("core", "xs_sbn",
      "static void xs_sbn(xs_sb *b, const char *s, size_t n) {\n"
      "    if (b->n + n + 1 > b->cap) {\n"
      "        b->cap = b->cap ? b->cap : 32;\n"
      "        while (b->n + n + 1 > b->cap) b->cap *= 2;\n"
      "        b->s = xs_realloc(b->s, b->cap);\n"
      "    }\n"
      "    memcpy(b->s + b->n, s, n);\n"
      "    b->n += n;\n"
      "    b->s[b->n] = 0;\n"
      "}\n");
    add_part("core", "xs_sbs",
      "static void xs_sbs(xs_sb *b, const char *s) { xs_sbn(b, s, strlen(s)); }\n");
    add_part("core", "xs_sbc",
      "static void xs_sbc(xs_sb *b, char c) { xs_sbn(b, &c, 1); }\n");
    add_part("core", "xs_sbz",
      "static char *xs_sbz(xs_sb *b) {\n"
      "    char *r = xs_sdupn(b->s ? b->s : \"\", b->n);\n"
      "    free(b->s);\n"
      "    b->s = NULL; b->n = b->cap = 0;\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_arr_new",
      "/* ---- arrays and maps ---- */\n"
      "static xs_val xs_arr_new(int cap) {\n"
      "    xs_arr *a = xs_alloc(sizeof *a);\n"
      "    if (cap > 0) { a->v = xs_realloc(NULL, (size_t)cap * sizeof(xs_val)); a->cap = cap; }\n"
      "    return (xs_val){.tag = XT_ARR, .a = a};\n"
      "}\n");
    add_part("core", "xs_push",
      "static void xs_push(xs_arr *a, xs_val v) {\n"
      "    if (a->n == a->cap) {\n"
      "        a->cap = a->cap ? a->cap * 2 : 4;\n"
      "        a->v = xs_realloc(a->v, (size_t)a->cap * sizeof(xs_val));\n"
      "    }\n"
      "    a->v[a->n++] = v;\n"
      "}\n");
    add_part("core", "xs_arr_of",
      "static xs_val xs_arr_of(int tag, const xs_val *v, int n) {\n"
      "    xs_val r = xs_arr_new(n);\n"
      "    if (n) memcpy(r.a->v, v, (size_t)n * sizeof(xs_val));\n"
      "    r.a->n = n;\n"
      "    r.tag = tag;\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_pair",
      "static xs_val xs_pair(xs_val x, xs_val y) { return xs_arr_of(XT_TUP, (xs_val[]){x, y}, 2); }\n");
    add_part("core", "xs_hash",
      "static uint32_t xs_hash(const char *s) {\n"
      "    uint32_t h = 5381;\n"
      "    unsigned char c;\n"
      "    while ((c = (unsigned char)*s++)) h = ((h << 5) + h) + c;\n"
      "    return h;\n"
      "}\n");
    add_part("core", "xs_map_tables",
      "static void xs_map_tables(xs_map *m, int cap) {\n"
      "    m->cap = cap;\n"
      "    m->k = xs_alloc((size_t)cap * (sizeof(char *) + sizeof(xs_val) + sizeof(uint32_t) + sizeof(int)));\n"
      "    m->v = (xs_val *)(m->k + cap);\n"
      "    m->h = (uint32_t *)(m->v + cap);\n"
      "    m->ord = (int *)(m->h + cap);\n"
      "}\n");
    add_part("core", "xs_mapm",
      "static xs_map *xs_mapm(void) { xs_map *m = xs_alloc(sizeof *m); xs_map_tables(m, 8); return m; }\n");
    add_part("core", "xs_map_new",
      "static xs_val xs_map_new(void) { return (xs_val){.tag = XT_MAP, .m = xs_mapm()}; }\n");
    add_part("core", "xs_find",
      "static int xs_find(const xs_map *m, const char *k, uint32_t h) {\n"
      "    uint32_t mask = (uint32_t)m->cap - 1, i = h & mask;\n"
      "    for (int t = 0; t < m->cap; t++) {\n"
      "        const char *b = m->k[i];\n"
      "        if (!b) return -1;\n"
      "        if (m->h[i] == h && (b == k || strcmp(b, k) == 0)) return (int)i;\n"
      "        i = (i + 1) & mask;\n"
      "    }\n"
      "    return -1;\n"
      "}\n");
    add_part("core", "xs_map_grow",
      "static void xs_map_grow(xs_map *m) {\n"
      "    xs_map o = *m;\n"
      "    int n = 0;\n"
      "    xs_map_tables(m, o.cap * 2);\n"
      "    for (int q = 0; q < o.len; q++) {\n"
      "        int b = o.ord[q];\n"
      "        uint32_t mask = (uint32_t)m->cap - 1, i = o.h[b] & mask;\n"
      "        while (m->k[i]) i = (i + 1) & mask;\n"
      "        m->k[i] = o.k[b]; m->v[i] = o.v[b]; m->h[i] = o.h[b];\n"
      "        m->ord[n++] = (int)i;\n"
      "    }\n"
      "}\n");
    add_part("core", "xs_seth",
      "/* strings never change, so the key is kept as it is */\n"
      "static void xs_seth(xs_map *m, const char *k, uint32_t h, xs_val v) {\n"
      "    if ((m->len + 1) * 10 > m->cap * 7) xs_map_grow(m);\n"
      "    int at = xs_find(m, k, h);\n"
      "    if (at >= 0) { m->v[at] = v; return; }\n"
      "    uint32_t mask = (uint32_t)m->cap - 1, i = h & mask;\n"
      "    while (m->k[i]) i = (i + 1) & mask;\n"
      "    m->k[i] = (char *)k; m->v[i] = v; m->h[i] = h;\n"
      "    m->ord[m->len++] = (int)i;\n"
      "}\n");
    add_part("core", "xs_set",
      "static void xs_set(xs_map *m, const char *k, xs_val v) { xs_seth(m, k, xs_hash(k), v); }\n");
    add_part("core", "xs_geth",
      "static xs_val *xs_geth(const xs_map *m, const char *k, uint32_t h) {\n"
      "    int at = xs_find(m, k, h);\n"
      "    if (at >= 0) return &m->v[at];\n"
      "    if (m->proto && (at = xs_find(m->proto, k, h)) >= 0) return &m->proto->v[at];\n"
      "    return NULL;\n"
      "}\n");
    add_part("core", "xs_get",
      "static xs_val *xs_get(const xs_map *m, const char *k) {\n"
      "    if (!m->len && !m->proto) return NULL;\n"
      "    return xs_geth(m, k, xs_hash(k));\n"
      "}\n");
    add_part("core", "xs_del",
      "static void xs_del(xs_map *m, const char *k) {\n"
      "    int at = xs_find(m, k, xs_hash(k));\n"
      "    if (at < 0) return;\n"
      "    m->k[at] = NULL;\n"
      "    for (int q = 0; q < m->len; q++)\n"
      "        if (m->ord[q] == at) {\n"
      "            for (; q + 1 < m->len; q++) m->ord[q] = m->ord[q + 1];\n"
      "            break;\n"
      "        }\n"
      "    m->len--;\n"
      "    uint32_t mask = (uint32_t)m->cap - 1, j = ((uint32_t)at + 1) & mask;\n"
      "    while (m->k[j]) {\n"
      "        uint32_t i = m->h[j] & mask;\n"
      "        while (i != j && m->k[i]) i = (i + 1) & mask;\n"
      "        if (i != j) {\n"
      "            m->k[i] = m->k[j]; m->v[i] = m->v[j]; m->h[i] = m->h[j];\n"
      "            m->k[j] = NULL;\n"
      "            for (int q = 0; q < m->len; q++) if (m->ord[q] == (int)j) { m->ord[q] = (int)i; break; }\n"
      "        }\n"
      "        j = (j + 1) & mask;\n"
      "    }\n"
      "}\n");
    add_part("core", "XS_EACH",
      "/* for each entry of m, in the order they were added: key K, value V */\n"
      "#define XS_EACH(m, K, V) for (int q_ = 0; q_ < (m)->len; q_++) \\\n"
      "    for (char *K = (m)->k[(m)->ord[q_]]; K; K = NULL) for (xs_val V = (m)->v[(m)->ord[q_]]; K; K = NULL)\n");
    add_part("core", "xs_is_map",
      "static int xs_is_map(xs_val v) { return v.tag == XT_MAP || v.tag == XT_MOD; }\n");
    add_part("core", "xs_sget",
      "static const char *xs_sget(const xs_map *m, const char *k) {\n"
      "    xs_val *v = xs_get(m, k);\n"
      "    return v && v->tag == XT_STR ? v->s : NULL;\n"
      "}\n");
    add_part("core", "xs_err",
      "/* ---- errors: xs_err is set and everything returns until a handler;\n"
      "   2 is a handle leaving a body it won't go back to ---- */\n"
      "static int xs_err;\n");
    add_part("core", "xs_exc",
      "static xs_val xs_exc;\n");
    add_part("core", "xs_depth",
      "static int xs_depth;\n");
    add_part("core", "xs_throw",
      "static xs_val xs_throw(xs_val v) {\n"
      "    if (!xs_err) { xs_err = v.tag == XT_EXIT ? 2 : 1; xs_exc = v; }\n"
      "    return XS_NULL;\n"
      "}\n");
    add_part("core", "xs_error_new",
      "static xs_val xs_error_new(const char *kind, const char *msg) {\n"
      "    xs_val e = xs_map_new();\n"
      "    xs_set(e.m, \"kind\", xs_str(kind));\n"
      "    xs_set(e.m, \"message\", xs_str(msg));\n"
      "    return e;\n"
      "}\n");
    add_part("core", "xs_fail",
      "static xs_val xs_fail(const char *kind, const char *fmt, ...) {\n"
      "    char b[512];\n"
      "    va_list ap;\n"
      "    va_start(ap, fmt);\n"
      "    vsnprintf(b, sizeof b, fmt, ap);\n"
      "    va_end(ap);\n"
      "    return xs_throw(xs_error_new(kind, b));\n"
      "}\n");
    add_part("core", "xs_catch",
      "static xs_val xs_catch(void) { xs_val e = xs_exc; xs_err = 0; return e; }\n");
    add_part("core", "xs_call",
      "static xs_val xs_call(xs_val f, xs_val *a, int n);\n");
    add_part("core", "xs_show",
      "static char *xs_show(xs_val v);\n");
    add_part("core", "xs_text",
      "static char *xs_text(xs_val v);\n");
    add_part("core", "xs_mcall",
      "static xs_val xs_mcall(xs_val o, xs_key *k, xs_val *a, int n);\n");
    add_part("core", "",
      "/* ---- integers past 64 bits: decimal strings, '-' in front ---- */\n");
    add_part("core", "xs_mdup",
      "static char *xs_mdup(const char *s) { size_t n = strlen(s) + 1; return memcpy(xs_realloc(NULL, n), s, n); }\n");
    add_part("core", "xs_bi_from_i64",
      "static char *xs_bi_from_i64(int64_t v) {\n"
      "    char buf[32];\n"
      "    snprintf(buf, sizeof buf, \"%lld\", (long long)v);\n"
      "    return xs_mdup(buf);\n"
      "}\n");
    add_part("core", "xs_bi_str",
      "static const char *xs_bi_str(xs_val v) {\n"
      "    if (v.tag == XT_BIG) return v.s ? v.s : \"0\";\n"
      "    if (v.tag == XT_INT) {\n"
      "        static char bufs[4][32]; static int k = 0;\n"
      "        char *buf = bufs[k++ & 3];\n"
      "        snprintf(buf, 32, \"%lld\", (long long)v.i);\n"
      "        return buf;\n"
      "    }\n"
      "    return \"0\";\n"
      "}\n");
    add_part("core", "xs_bi_split",
      "static void xs_bi_split(const char *s, int *neg, const char **m, size_t *len) {\n"
      "    if (!s) s = \"0\";\n"
      "    *neg = (*s == '-');\n"
      "    if (*s == '-' || *s == '+') s++;\n"
      "    while (*s == '0' && s[1]) s++;\n"
      "    *m = s; *len = strlen(s);\n"
      "    if (*len == 1 && *s == '0') *neg = 0;\n"
      "}\n");
    add_part("core", "xs_bi_mag_cmp",
      "static int xs_bi_mag_cmp(const char *a, size_t la, const char *b, size_t lb) {\n"
      "    if (la != lb) return la < lb ? -1 : 1;\n"
      "    int c = memcmp(a, b, la);\n"
      "    return (c > 0) - (c < 0);\n"
      "}\n");
    add_part("core", "xs_bi_finish",
      "static char *xs_bi_finish(char *out, size_t n) {\n"
      "    while (n > 1 && out[n - 1] == '0') n--;\n"
      "    out[n] = 0;\n"
      "    for (size_t i = 0, j = n - 1; i < j; i++, j--) { char t = out[i]; out[i] = out[j]; out[j] = t; }\n"
      "    return out;\n"
      "}\n");
    add_part("core", "xs_bi_mag_add",
      "static char *xs_bi_mag_add(const char *a, size_t la, const char *b, size_t lb) {\n"
      "    size_t lmax = la > lb ? la : lb;\n"
      "    char *out = malloc(lmax + 2);\n"
      "    int carry = 0; size_t k = 0;\n"
      "    for (size_t i = 0; i < lmax; i++) {\n"
      "        int s = (i < la ? a[la - 1 - i] - '0' : 0) + (i < lb ? b[lb - 1 - i] - '0' : 0) + carry;\n"
      "        out[k++] = (char)('0' + s % 10);\n"
      "        carry = s / 10;\n"
      "    }\n"
      "    if (carry) out[k++] = (char)('0' + carry);\n"
      "    return xs_bi_finish(out, k);\n"
      "}\n");
    add_part("core", "xs_bi_mag_sub",
      "static char *xs_bi_mag_sub(const char *a, size_t la, const char *b, size_t lb) {\n"
      "    char *out = malloc(la + 1);\n"
      "    int borrow = 0;\n"
      "    for (size_t i = 0; i < la; i++) {\n"
      "        int d = (a[la - 1 - i] - '0') - (i < lb ? b[lb - 1 - i] - '0' : 0) - borrow;\n"
      "        borrow = d < 0;\n"
      "        if (d < 0) d += 10;\n"
      "        out[i] = (char)('0' + d);\n"
      "    }\n"
      "    return xs_bi_finish(out, la);\n"
      "}\n");
    add_part("core", "xs_bi_mag_mul",
      "static char *xs_bi_mag_mul(const char *a, size_t la, const char *b, size_t lb) {\n"
      "    size_t n = la + lb;\n"
      "    int *d = calloc(n + 1, sizeof(int));\n"
      "    for (size_t i = 0; i < la; i++)\n"
      "        for (size_t j = 0; j < lb; j++)\n"
      "            d[i + j] += (a[la - 1 - i] - '0') * (b[lb - 1 - j] - '0');\n"
      "    for (size_t i = 0; i < n; i++) { d[i + 1] += d[i] / 10; d[i] %= 10; }\n"
      "    char *out = malloc(n + 2);\n"
      "    for (size_t i = 0; i < n; i++) out[i] = (char)('0' + d[i]);\n"
      "    free(d);\n"
      "    return xs_bi_finish(out, n);\n"
      "}\n");
    add_part("core", "xs_bi_mag_divmod",
      "static void xs_bi_mag_divmod(const char *a, size_t la, const char *b, size_t lb,\n"
      "                             char **q_out, char **r_out) {\n"
      "    char *q = malloc(la + 2);\n"
      "    char *r = malloc(la + lb + 2);\n"
      "    size_t rl = 0;\n"
      "    r[0] = '0';\n"
      "    for (size_t i = 0; i < la; i++) {\n"
      "        if (rl == 1 && r[0] == '0') rl = 0;\n"
      "        r[rl++] = a[i];\n"
      "        int digit = 0;\n"
      "        while (xs_bi_mag_cmp(r, rl, b, lb) >= 0) {\n"
      "            char *t = xs_bi_mag_sub(r, rl, b, lb);\n"
      "            rl = strlen(t);\n"
      "            memcpy(r, t, rl);\n"
      "            free(t);\n"
      "            if (rl == 1 && r[0] == '0') rl = 1;\n"
      "            digit++;\n"
      "        }\n"
      "        q[i] = (char)('0' + digit);\n"
      "        if (rl == 0) { r[0] = '0'; rl = 1; }\n"
      "    }\n"
      "    q[la] = 0;\n"
      "    r[rl] = 0;\n"
      "    const char *qs; size_t ql; int qn;\n"
      "    xs_bi_split(q, &qn, &qs, &ql);\n"
      "    char *qq = xs_mdup(qs);\n"
      "    free(q);\n"
      "    *q_out = qq;\n"
      "    *r_out = r;\n"
      "}\n");
    add_part("core", "xs_bi_join",
      "static char *xs_bi_join(int neg, char *mag) {\n"
      "    if (!neg || (mag[0] == '0' && !mag[1])) return mag;\n"
      "    size_t l = strlen(mag);\n"
      "    char *out = malloc(l + 2);\n"
      "    out[0] = '-';\n"
      "    memcpy(out + 1, mag, l + 1);\n"
      "    free(mag);\n"
      "    return out;\n"
      "}\n");
    add_part("core", "xs_bi_add_signed",
      "static char *xs_bi_add_signed(const char *a, const char *b, int negate_b) {\n"
      "    int an, bn; const char *am, *bm; size_t la, lb;\n"
      "    xs_bi_split(a, &an, &am, &la);\n"
      "    xs_bi_split(b, &bn, &bm, &lb);\n"
      "    if (negate_b && !(lb == 1 && bm[0] == '0')) bn = !bn;\n"
      "    if (an == bn) return xs_bi_join(an, xs_bi_mag_add(am, la, bm, lb));\n"
      "    int c = xs_bi_mag_cmp(am, la, bm, lb);\n"
      "    if (c == 0) return xs_mdup(\"0\");\n"
      "    if (c > 0) return xs_bi_join(an, xs_bi_mag_sub(am, la, bm, lb));\n"
      "    return xs_bi_join(bn, xs_bi_mag_sub(bm, lb, am, la));\n"
      "}\n");
    add_part("core", "xs_bi_mul_signed",
      "static char *xs_bi_mul_signed(const char *a, const char *b) {\n"
      "    int an, bn; const char *am, *bm; size_t la, lb;\n"
      "    xs_bi_split(a, &an, &am, &la);\n"
      "    xs_bi_split(b, &bn, &bm, &lb);\n"
      "    return xs_bi_join(an != bn, xs_bi_mag_mul(am, la, bm, lb));\n"
      "}\n");
    add_part("core", "xs_bi_div_signed",
      "static char *xs_bi_div_signed(const char *a, const char *b, int mode) {\n"
      "    int an, bn; const char *am, *bm; size_t la, lb;\n"
      "    xs_bi_split(a, &an, &am, &la);\n"
      "    xs_bi_split(b, &bn, &bm, &lb);\n"
      "    char *q, *r;\n"
      "    xs_bi_mag_divmod(am, la, bm, lb, &q, &r);\n"
      "    int r_zero = (r[0] == '0' && !r[1]);\n"
      "    if (mode == 2) { free(q); return xs_bi_join(an, r); }\n"
      "    free(r);\n"
      "    if (mode == 1 && an != bn && !r_zero) {\n"
      "        char *t = xs_bi_mag_add(q, strlen(q), \"1\", 1);\n"
      "        free(q); q = t;\n"
      "    }\n"
      "    return xs_bi_join(an != bn, q);\n"
      "}\n");
    add_part("core", "xs_bi_cmp_signed",
      "static int xs_bi_cmp_signed(const char *a, const char *b) {\n"
      "    int an, bn; const char *am, *bm; size_t la, lb;\n"
      "    xs_bi_split(a, &an, &am, &la);\n"
      "    xs_bi_split(b, &bn, &bm, &lb);\n"
      "    if (an != bn) return an ? -1 : 1;\n"
      "    int c = xs_bi_mag_cmp(am, la, bm, lb);\n"
      "    return an ? -c : c;\n"
      "}\n");
    add_part("core", "xs_bi_val",
      "static xs_val xs_bi_val(char *s) {\n"
      "    int neg; const char *m; size_t l;\n"
      "    xs_bi_split(s, &neg, &m, &l);\n"
      "    if (l < 19 || (l == 19 && memcmp(m, neg ? \"9223372036854775808\" : \"9223372036854775807\", 19) <= 0)) {\n"
      "        long long v = strtoll(s, NULL, 10);\n"
      "        if (neg && l == 19 && memcmp(m, \"9223372036854775808\", 19) == 0) v = INT64_MIN;\n"
      "        free(s);\n"
      "        return XS_INT(v);\n"
      "    }\n"
      "    return XS_BIG(s);\n"
      "}\n");
    add_part("core", "xs_bi_is_int",
      "static int xs_bi_is_int(xs_val v) { return v.tag == XT_INT || v.tag == XT_BIG; }\n");
    add_part("core", "xs_bi_divide",
      "static xs_val xs_bi_divide(xs_val a, xs_val b, int mode) {\n"
      "    return xs_bi_val(xs_bi_div_signed(xs_bi_str(a), xs_bi_str(b), mode));\n"
      "}\n");
    add_part("core", "xs_pow",
      "static xs_val xs_pow(xs_val a, xs_val b);\n");
    add_part("core", "xs_bi_twos",
      "static uint32_t *xs_bi_twos(xs_val v, int n) {\n"
      "    uint32_t *w = calloc((size_t)n, sizeof(uint32_t));\n"
      "    int neg;\n"
      "    const char *m; size_t l;\n"
      "    char tmp[32];\n"
      "    if (v.tag == XT_INT) { snprintf(tmp, sizeof tmp, \"%lld\", (long long)v.i); xs_bi_split(tmp, &neg, &m, &l); }\n"
      "    else xs_bi_split(v.s, &neg, &m, &l);\n"
      "    for (size_t k = 0; k < l; k++) {\n"
      "        uint64_t carry = (uint64_t)(m[k] - '0');\n"
      "        for (int i = 0; i < n; i++) {\n"
      "            uint64_t t = (uint64_t)w[i] * 10 + carry;\n"
      "            w[i] = (uint32_t)t;\n"
      "            carry = t >> 32;\n"
      "        }\n"
      "    }\n"
      "    if (neg) {\n"
      "        uint64_t carry = 1;\n"
      "        for (int i = 0; i < n; i++) { uint64_t t = (uint64_t)(uint32_t)~w[i] + carry; w[i] = (uint32_t)t; carry = t >> 32; }\n"
      "    }\n"
      "    return w;\n"
      "}\n");
    add_part("core", "xs_bi_from_twos",
      "static xs_val xs_bi_from_twos(uint32_t *w, int n) {\n"
      "    int neg = n > 0 && (w[n - 1] & 0x80000000u);\n"
      "    if (neg) {\n"
      "        uint64_t carry = 1;\n"
      "        for (int i = 0; i < n; i++) { uint64_t t = (uint64_t)(uint32_t)~w[i] + carry; w[i] = (uint32_t)t; carry = t >> 32; }\n"
      "    }\n"
      "    char *digits = malloc((size_t)n * 10 + 3);\n"
      "    int dl = 0, top = n;\n"
      "    while (top > 0 && w[top - 1] == 0) top--;\n"
      "    if (top == 0) digits[dl++] = '0';\n"
      "    while (top > 0) {\n"
      "        uint64_t rem = 0;\n"
      "        for (int i = top - 1; i >= 0; i--) {\n"
      "            uint64_t cur = (rem << 32) | w[i];\n"
      "            w[i] = (uint32_t)(cur / 1000000000u);\n"
      "            rem = cur % 1000000000u;\n"
      "        }\n"
      "        while (top > 0 && w[top - 1] == 0) top--;\n"
      "        for (int k = 0; k < 9; k++) {\n"
      "            digits[dl++] = (char)('0' + rem % 10);\n"
      "            rem /= 10;\n"
      "            if (top == 0 && rem == 0) break;\n"
      "        }\n"
      "    }\n"
      "    char *s = malloc((size_t)dl + 2);\n"
      "    int p = 0;\n"
      "    if (neg) s[p++] = '-';\n"
      "    while (dl > 0) s[p++] = digits[--dl];\n"
      "    s[p] = 0;\n"
      "    free(digits);\n"
      "    return xs_bi_val(s);\n"
      "}\n");
    add_part("core", "xs_bi_limbs_for",
      "static int xs_bi_limbs_for(xs_val v) {\n"
      "    if (v.tag == XT_INT) return 3;\n"
      "    return (int)(strlen(v.s) * 10 / 96) + 3;\n"
      "}\n");
    add_part("core", "xs_bi_bitop",
      "static xs_val xs_bi_bitop(int op, xs_val a, xs_val b) {\n"
      "    if (op == '<' || op == '>') {\n"
      "        xs_val p = xs_pow(XS_INT(2), b);\n"
      "        const char *ps = p.tag == XT_INT ? xs_bi_from_i64(p.i) : p.s;\n"
      "        const char *as = a.tag == XT_INT ? xs_bi_from_i64(a.i) : a.s;\n"
      "        return xs_bi_val(op == '<' ? xs_bi_mul_signed(as, ps) : xs_bi_div_signed(as, ps, 1));\n"
      "    }\n"
      "    int na = xs_bi_limbs_for(a), nb = xs_bi_limbs_for(b);\n"
      "    int n = na > nb ? na : nb;\n"
      "    uint32_t *x = xs_bi_twos(a, n), *y = xs_bi_twos(b, n);\n"
      "    for (int i = 0; i < n; i++)\n"
      "        x[i] = op == '&' ? (x[i] & y[i]) : op == '|' ? (x[i] | y[i]) : (x[i] ^ y[i]);\n"
      "    xs_val r = xs_bi_from_twos(x, n);\n"
      "    free(x); free(y);\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_is_num",
      "/* ---- numbers ---- */\n"
      "static int xs_is_num(xs_val v) { return v.tag == XT_INT || v.tag == XT_FLOAT || v.tag == XT_BIG; }\n");
    add_part("core", "xs_d",
      "static double xs_d(xs_val v) {\n"
      "    return v.tag == XT_FLOAT ? v.f : v.tag == XT_BIG ? strtod(v.s, NULL)\n"
      "         : v.tag == XT_INT || v.tag == XT_BOOL || v.tag == XT_DUR ? (double)v.i : 0.0;\n"
      "}\n");
    add_part("core", "xs_from_double",
      "static xs_val xs_from_double(double f) {\n"
      "    if (isnan(f) || isinf(f)) return XS_FLOAT(f);\n"
      "    f = trunc(f);\n"
      "    if (f >= -9223372036854775808.0 && f < 9223372036854775808.0) return XS_INT((int64_t)f);\n"
      "    char b[400];\n"
      "    snprintf(b, sizeof b, \"%.0f\", f);\n"
      "    return xs_bi_val(xs_mdup(b));\n"
      "}\n");
    add_part("core", "xs_round_away",
      "/* not round(), which some C libraries have wrong just below a half */\n"
      "static double xs_round_away(double x) {\n"
      "    if (isnan(x) || isinf(x)) return x;\n"
      "    double t = trunc(x), d = x - t;\n"
      "    return d >= 0.5 ? t + 1.0 : d <= -0.5 ? t - 1.0 : t;\n"
      "}\n");
    add_part("core", "xs_typename",
      "/* what type() says */\n"
      "static const char *xs_typename(xs_val v) {\n"
      "    switch (v.tag) {\n"
      "    case XT_NULL: return \"null\";\n"
      "    case XT_BOOL: return \"bool\";\n"
      "    case XT_INT: case XT_BIG: return \"int\";\n"
      "    case XT_FLOAT: return \"float\";\n"
      "    case XT_DUR: return \"duration\";\n"
      "    case XT_STR: return \"str\";\n"
      "    case XT_CHAR: return \"char\";\n"
      "    case XT_ARR: return \"array\";\n"
      "    case XT_TUP: return \"tuple\";\n"
      "    case XT_NAT: case XT_FN: case XT_OVL: return \"fn\";\n"
      "    case XT_RES: return v.e->var;\n"
      "    case XT_RANGE: return \"range\";\n"
      "    case XT_SIGNAL: return \"signal\";\n"
      "    case XT_RE: return \"re\";\n"
      "    case XT_MOD: return \"module\";\n"
      "    case XT_MAP: {\n"
      "        const char *t = xs_sget(v.m, \"__type\");\n"
      "        if (t && t[0]) return t;\n"
      "        xs_val *c = xs_get(v.m, \"_chan_id\");\n"
      "        return c && c->tag == XT_INT ? \"channel\" : \"map\";\n"
      "    }\n"
      "    default: return \"unknown\";\n"
      "    }\n"
      "}\n");
    add_part("core", "xs_show",
      "/* the same with what's inside, for messages */\n"
      "static char *xs_show(xs_val v);\n");
    add_part("core", "xs_tstr",
      "static const char *xs_tstr(xs_val v) {\n"
      "    xs_sb b = {0};\n"
      "    if (v.tag == XT_RE) return \"regex\";\n"
      "    if (v.tag == XT_ARR || v.tag == XT_MAP) {\n"
      "        int n = v.tag == XT_ARR ? v.a->n : v.m->len, same = 1;\n"
      "        const char *first = \"?\";\n"
      "        for (int i = 0; i < n && same; i++) {\n"
      "            const char *t = xs_tstr(v.tag == XT_ARR ? v.a->v[i] : v.m->v[v.m->ord[i]]);\n"
      "            if (!i) first = t; else same = !strcmp(first, t);\n"
      "        }\n"
      "        xs_sbs(&b, v.tag == XT_ARR ? \"[\" : n ? \"map<str, \" : \"map<?, \");\n"
      "        xs_sbs(&b, same ? first : \"mixed\");\n"
      "        xs_sbs(&b, v.tag == XT_ARR ? \"]\" : \">\");\n"
      "        return xs_sbz(&b);\n"
      "    }\n"
      "    if (v.tag == XT_TUP) {\n"
      "        xs_sbs(&b, \"(\");\n"
      "        for (int i = 0; i < v.a->n; i++) { if (i) xs_sbs(&b, \", \"); xs_sbs(&b, xs_tstr(v.a->v[i])); }\n"
      "        xs_sbs(&b, \")\");\n"
      "        return xs_sbz(&b);\n"
      "    }\n"
      "    return xs_typename(v);\n"
      "}\n");
    add_part("core", "xs_truthy_slow",
      "static int xs_truthy_slow(xs_val v) {\n"
      "    switch (v.tag) {\n"
      "    case XT_NULL: return 0;\n"
      "    case XT_BOOL: case XT_INT: case XT_DUR: return v.i != 0;\n"
      "    case XT_FLOAT: return v.f != 0.0;\n"
      "    case XT_STR: case XT_CHAR: return v.s[0] != 0;\n"
      "    case XT_ARR: case XT_TUP: return v.a->n > 0;\n"
      "    case XT_MAP: return v.m->len > 0;\n"
      "    default: return 1;\n"
      "    }\n"
      "}\n");
    add_part("core", "xs_truthy",
      "static inline int xs_truthy(xs_val v) { return XS_LIKELY(v.tag == XT_BOOL) ? (int)v.i : xs_truthy_slow(v); }\n");
    add_part("core", "xs_eq",
      "static int xs_eq(xs_val a, xs_val b) {\n"
      "    if (a.tag == XT_INT && b.tag == XT_INT) return a.i == b.i;\n"
      "    if (xs_is_num(a) && xs_is_num(b)) {\n"
      "        if (a.tag == XT_FLOAT || b.tag == XT_FLOAT) return xs_d(a) == xs_d(b);\n"
      "        return xs_bi_cmp_signed(xs_bi_str(a), xs_bi_str(b)) == 0;\n"
      "    }\n"
      "    if ((a.tag == XT_STR || a.tag == XT_CHAR) && (b.tag == XT_STR || b.tag == XT_CHAR))\n"
      "        return a.s == b.s || strcmp(a.s, b.s) == 0;\n"
      "    if (a.tag != b.tag) return 0;\n"
      "    switch (a.tag) {\n"
      "    case XT_NULL: return 1;\n"
      "    case XT_BOOL: case XT_DUR: return a.i == b.i;\n"
      "    case XT_ARR: case XT_TUP:\n"
      "        if (a.a == b.a) return 1;\n"
      "        if (a.a->n != b.a->n) return 0;\n"
      "        for (int i = 0; i < a.a->n; i++) if (!xs_eq(a.a->v[i], b.a->v[i])) return 0;\n"
      "        return 1;\n"
      "    case XT_MAP: {\n"
      "        if (a.m == b.m) return 1;\n"
      "        if (a.m->len != b.m->len) return 0;\n"
      "        for (int q = 0; q < a.m->len; q++) {\n"
      "            int i = a.m->ord[q];\n"
      "            xs_val *o = xs_geth(b.m, a.m->k[i], a.m->h[i]);\n"
      "            if (!o || !xs_eq(a.m->v[i], *o)) return 0;\n"
      "        }\n"
      "        return 1;\n"
      "    }\n"
      "    case XT_RES: return a.e == b.e || (strcmp(a.e->var, b.e->var) == 0 && xs_eq(a.e->v, b.e->v));\n"
      "    case XT_NAT: return a.n == b.n;\n"
      "    default: return a.p == b.p;\n"
      "    }\n"
      "}\n");
    add_part("core", "xs_cmp",
      "static int xs_cmp(xs_val a, xs_val b) {\n"
      "    if (a.tag == XT_INT && b.tag == XT_INT) return (a.i > b.i) - (a.i < b.i);\n"
      "    if (a.tag == XT_DUR && b.tag == XT_DUR) return (a.i > b.i) - (a.i < b.i);\n"
      "    if (xs_is_num(a) && xs_is_num(b)) {\n"
      "        if (a.tag == XT_FLOAT || b.tag == XT_FLOAT) {\n"
      "            double x = xs_d(a), y = xs_d(b);\n"
      "            return (x > y) - (x < y);\n"
      "        }\n"
      "        return xs_bi_cmp_signed(xs_bi_str(a), xs_bi_str(b));\n"
      "    }\n"
      "    if (a.tag == b.tag && (a.tag == XT_STR || a.tag == XT_CHAR)) { int c = strcmp(a.s, b.s); return (c > 0) - (c < 0); }\n"
      "    if (a.tag == b.tag && (a.tag == XT_ARR || a.tag == XT_TUP)) {\n"
      "        for (int i = 0; i < a.a->n && i < b.a->n; i++) {\n"
      "            int c = xs_cmp(a.a->v[i], b.a->v[i]);\n"
      "            if (c) return c;\n"
      "        }\n"
      "        return (a.a->n > b.a->n) - (a.a->n < b.a->n);\n"
      "    }\n"
      "    return (a.tag > b.tag) - (a.tag < b.tag);\n"
      "}\n");
    add_part("core", "xs_orderable",
      "static int xs_orderable(xs_val a, xs_val b) {\n"
      "    if (xs_is_num(a) && xs_is_num(b)) return 1;\n"
      "    return a.tag == b.tag && (a.tag == XT_STR || a.tag == XT_CHAR || a.tag == XT_ARR ||\n"
      "                              a.tag == XT_TUP || a.tag == XT_DUR);\n"
      "}\n");
    add_part("core", "xs_cat",
      "static xs_val xs_cat(xs_val a, xs_val b) {\n"
      "    const char *x = a.tag == XT_STR ? a.s : xs_show(a), *y = b.tag == XT_STR ? b.s : xs_show(b);\n"
      "    size_t l = strlen(x), m = strlen(y);\n"
      "    char *r = xs_alloc(l + m + 1);\n"
      "    memcpy(r, x, l);\n"
      "    memcpy(r + l, y, m + 1);\n"
      "    return XS_STR(r);\n"
      "}\n");
    add_part("core", "xs_arr_cat",
      "static xs_val xs_arr_cat(xs_val a, xs_val b) {\n"
      "    xs_val r = xs_arr_new(a.a->n + b.a->n);\n"
      "    for (int i = 0; i < a.a->n; i++) r.a->v[r.a->n++] = a.a->v[i];\n"
      "    for (int i = 0; i < b.a->n; i++) r.a->v[r.a->n++] = b.a->v[i];\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_type_slot",
      "/* the operator a type defines itself: __add__ or an impl's + */\n"
      "static xs_val *xs_type_slot(const char *name);\n");
    add_part("core", "xs_op_of",
      "static int xs_op_of(xs_val o, const char *dunder, const char *op, xs_val *f) {\n"
      "    if (o.tag != XT_MAP) return 0;\n"
      "    xs_val *v = dunder ? xs_get(o.m, dunder) : NULL, *t;\n"
      "    if (!v && dunder && (t = xs_get(o.m, \"__methods\")) && t->tag == XT_MAP) v = xs_get(t->m, dunder);\n"
      "    if (!v || (v->tag != XT_FN && v->tag != XT_NAT)) {\n"
      "        v = NULL;\n"
      "        const char *tn = xs_sget(o.m, \"__type\");\n"
      "        if (tn && (t = xs_type_slot(tn)) && xs_is_map(*t) && (t = xs_get(t->m, \"__methods\")) && t->tag == XT_MAP)\n"
      "            v = xs_get(t->m, op);\n"
      "        if (!v || (v->tag != XT_FN && v->tag != XT_NAT)) return 0;\n"
      "    }\n"
      "    *f = *v;\n"
      "    return 1;\n"
      "}\n");
    add_part("core", "xs_overloaded",
      "/* a op b when a (or b, with a as the argument) defines it */\n"
      "static int xs_overloaded(xs_val a, xs_val b, const char *dunder, const char *op, int both, xs_val *r) {\n"
      "    xs_val f;\n"
      "    if (a.tag == XT_MAP && xs_op_of(a, dunder, op, &f)) { *r = xs_call(f, (xs_val[]){a, b}, 2); return 1; }\n"
      "    if (both && b.tag == XT_MAP && xs_op_of(b, NULL, op, &f)) { *r = xs_call(f, (xs_val[]){b, a}, 2); return 1; }\n"
      "    return 0;\n"
      "}\n");
    add_part("core", "xs_div_zero",
      "static xs_val xs_div_zero(void) { return xs_fail(\"division by zero\", \"cannot divide by zero\"); }\n");
    add_part("core", "xs_add_slow",
      "static xs_val xs_add_slow(xs_val a, xs_val b) {\n"
      "    xs_val r;\n"
      "    if (a.tag == XT_DUR && b.tag == XT_DUR) return XS_DUR(a.i + b.i);\n"
      "    if (a.tag == XT_FLOAT && b.tag == XT_FLOAT) return XS_FLOAT(a.f + b.f);\n"
      "    if (xs_bi_is_int(a) && xs_bi_is_int(b))\n"
      "        return xs_bi_val(xs_bi_add_signed(xs_bi_str(a), xs_bi_str(b), 0));\n"
      "    if (a.tag == XT_STR || b.tag == XT_STR) return xs_cat(a, b);\n"
      "    if (a.tag == XT_ARR && b.tag == XT_ARR) return xs_arr_cat(a, b);\n"
      "    if (xs_overloaded(a, b, \"__add__\", \"+\", 1, &r)) return r;\n"
      "    if (xs_is_num(a) && xs_is_num(b)) return XS_FLOAT(xs_d(a) + xs_d(b));\n"
      "    return xs_fail(\"type mismatch\", \"cannot add %s and %s\", xs_tstr(a), xs_tstr(b));\n"
      "}\n");
    add_part("core", "xs_sub_slow",
      "static xs_val xs_sub_slow(xs_val a, xs_val b) {\n"
      "    xs_val r;\n"
      "    if (a.tag == XT_DUR && b.tag == XT_DUR) return XS_DUR(a.i - b.i);\n"
      "    if (a.tag == XT_FLOAT && b.tag == XT_FLOAT) return XS_FLOAT(a.f - b.f);\n"
      "    if (xs_bi_is_int(a) && xs_bi_is_int(b))\n"
      "        return xs_bi_val(xs_bi_add_signed(xs_bi_str(a), xs_bi_str(b), 1));\n"
      "    if (xs_overloaded(a, b, \"__sub__\", \"-\", 1, &r)) return r;\n"
      "    if (xs_is_num(a) && xs_is_num(b)) return XS_FLOAT(xs_d(a) - xs_d(b));\n"
      "    return xs_fail(\"type mismatch\", \"cannot subtract %s and %s\", xs_tstr(a), xs_tstr(b));\n"
      "}\n");
    add_part("core", "xs_mul_slow",
      "static xs_val xs_mul_slow(xs_val a, xs_val b) {\n"
      "    xs_val r;\n"
      "    if (a.tag == XT_FLOAT && b.tag == XT_FLOAT) return XS_FLOAT(a.f * b.f);\n"
      "    if (a.tag == XT_DUR && (b.tag == XT_INT || b.tag == XT_FLOAT)) return XS_DUR((int64_t)((double)a.i * xs_d(b)));\n"
      "    if (b.tag == XT_DUR && (a.tag == XT_INT || a.tag == XT_FLOAT)) return XS_DUR((int64_t)(xs_d(a) * (double)b.i));\n"
      "    if (xs_bi_is_int(a) && xs_bi_is_int(b)) return xs_bi_val(xs_bi_mul_signed(xs_bi_str(a), xs_bi_str(b)));\n"
      "    if (xs_overloaded(a, b, \"__mul__\", \"*\", 1, &r)) return r;\n"
      "    if (a.tag == XT_INT && (b.tag == XT_STR || b.tag == XT_ARR)) { xs_val t = a; a = b; b = t; }\n"
      "    if (a.tag == XT_STR && b.tag == XT_INT) {\n"
      "        size_t l = strlen(a.s), n = b.i > 0 ? (size_t)b.i : 0;\n"
      "        char *s = xs_alloc(l * n + 1);\n"
      "        for (size_t i = 0; i < n; i++) memcpy(s + l * i, a.s, l);\n"
      "        return XS_STR(s);\n"
      "    }\n"
      "    if (a.tag == XT_ARR && b.tag == XT_INT) {\n"
      "        r = xs_arr_new(0);\n"
      "        for (int64_t i = 0; i < b.i; i++) for (int j = 0; j < a.a->n; j++) xs_push(r.a, a.a->v[j]);\n"
      "        return r;\n"
      "    }\n"
      "    if (xs_is_num(a) && xs_is_num(b)) return XS_FLOAT(xs_d(a) * xs_d(b));\n"
      "    return xs_fail(\"type mismatch\", \"cannot multiply %s and %s\", xs_tstr(a), xs_tstr(b));\n"
      "}\n");
    add_part("core", "xs_add",
      "static inline xs_val xs_add(xs_val a, xs_val b) {\n"
      "    int64_t r;\n"
      "    if (XS_LIKELY(a.tag == XT_INT && b.tag == XT_INT && !__builtin_add_overflow(a.i, b.i, &r))) return XS_INT(r);\n"
      "    return xs_add_slow(a, b);\n"
      "}\n");
    add_part("core", "xs_sub",
      "static inline xs_val xs_sub(xs_val a, xs_val b) {\n"
      "    int64_t r;\n"
      "    if (XS_LIKELY(a.tag == XT_INT && b.tag == XT_INT && !__builtin_sub_overflow(a.i, b.i, &r))) return XS_INT(r);\n"
      "    return xs_sub_slow(a, b);\n"
      "}\n");
    add_part("core", "xs_mul",
      "static inline xs_val xs_mul(xs_val a, xs_val b) {\n"
      "    int64_t r;\n"
      "    if (XS_LIKELY(a.tag == XT_INT && b.tag == XT_INT && !__builtin_mul_overflow(a.i, b.i, &r))) return XS_INT(r);\n"
      "    return xs_mul_slow(a, b);\n"
      "}\n");
    add_part("core", "xs_div",
      "static xs_val xs_div(xs_val a, xs_val b) {\n"
      "    xs_val r;\n"
      "    if (a.tag == XT_INT && b.tag == XT_INT) {\n"
      "        if (b.i == 0) return xs_div_zero();\n"
      "        if (b.i == -1) return xs_sub(XS_INT(0), a);\n"
      "        return XS_INT(a.i / b.i);\n"
      "    }\n"
      "    if (a.tag == XT_DUR && b.tag == XT_DUR) return b.i ? XS_FLOAT((double)a.i / (double)b.i) : xs_div_zero();\n"
      "    if (a.tag == XT_DUR && (b.tag == XT_INT || b.tag == XT_FLOAT))\n"
      "        return xs_d(b) == 0.0 ? xs_div_zero() : XS_DUR((int64_t)((double)a.i / xs_d(b)));\n"
      "    if (xs_bi_is_int(a) && xs_bi_is_int(b)) {\n"
      "        if (b.tag == XT_INT && b.i == 0) return xs_div_zero();\n"
      "        return xs_bi_divide(a, b, 0);\n"
      "    }\n"
      "    if (xs_overloaded(a, b, \"__div__\", \"/\", 1, &r)) return r;\n"
      "    if (xs_is_num(a) && xs_is_num(b)) return XS_FLOAT(xs_d(a) / xs_d(b));\n"
      "    return xs_fail(\"type mismatch\", \"cannot divide %s and %s\", xs_tstr(a), xs_tstr(b));\n"
      "}\n");
    add_part("core", "xs_mod",
      "static xs_val xs_mod(xs_val a, xs_val b) {\n"
      "    xs_val r;\n"
      "    if ((a.tag == XT_INT && b.tag == XT_INT) || (a.tag == XT_DUR && b.tag == XT_DUR)) {\n"
      "        if (b.i == 0) return xs_fail(\"modulo by zero\", \"cannot take modulo with zero divisor\");\n"
      "        r = XS_INT(b.i == -1 ? 0 : a.i % b.i);\n"
      "        r.tag = a.tag;\n"
      "        return r;\n"
      "    }\n"
      "    if (xs_overloaded(a, b, \"__mod__\", \"%\", 1, &r)) return r;\n"
      "    if (xs_bi_is_int(a) && xs_bi_is_int(b)) {\n"
      "        if (b.tag == XT_INT && b.i == 0) return xs_fail(\"modulo by zero\", \"cannot take modulo with zero divisor\");\n"
      "        return xs_bi_divide(a, b, 2);\n"
      "    }\n"
      "    if (xs_is_num(a) && xs_is_num(b)) return XS_FLOAT(fmod(xs_d(a), xs_d(b)));\n"
      "    return xs_fail(\"type mismatch\", \"operator '%%' is not defined for %s and %s\", xs_tstr(a), xs_tstr(b));\n"
      "}\n");
    add_part("core", "xs_fdiv",
      "static xs_val xs_fdiv(xs_val a, xs_val b) {\n"
      "    if (xs_bi_is_int(a) && xs_bi_is_int(b)) {\n"
      "        if (b.tag == XT_INT && b.i == 0) return xs_div_zero();\n"
      "        if (a.tag == XT_BIG || b.tag == XT_BIG || b.i == -1) return xs_bi_divide(a, b, 1);\n"
      "        int64_t q = a.i / b.i;\n"
      "        if (a.i % b.i != 0 && (a.i ^ b.i) < 0) q--;\n"
      "        return XS_INT(q);\n"
      "    }\n"
      "    if (xs_is_num(a) && xs_is_num(b)) return XS_FLOAT(floor(xs_d(a) / xs_d(b)));\n"
      "    return xs_fail(\"type mismatch\", \"operator '//' is not defined for these operands\");\n"
      "}\n");
    add_part("core", "xs_pow",
      "static xs_val xs_pow(xs_val a, xs_val b) {\n"
      "    if (xs_bi_is_int(a) && b.tag == XT_INT) {\n"
      "        int64_t e = b.i;\n"
      "        if (e < 0) {\n"
      "            if (a.tag == XT_BIG) return XS_INT(0);\n"
      "            if (a.i == 1) return XS_INT(1);\n"
      "            if (a.i == -1) return XS_INT(e & 1 ? -1 : 1);\n"
      "            return XS_FLOAT(pow((double)a.i, (double)e));\n"
      "        }\n"
      "        xs_val r = XS_INT(1);\n"
      "        if (a.tag == XT_INT && (a.i == 0 || a.i == 1 || a.i == -1))\n"
      "            return XS_INT(e == 0 ? 1 : a.i == -1 && !(e & 1) ? 1 : a.i);\n"
      "        for (;;) {\n"
      "            if (e & 1) r = xs_mul(r, a);\n"
      "            e >>= 1;\n"
      "            if (!e) return r;\n"
      "            a = xs_mul(a, a);\n"
      "        }\n"
      "    }\n"
      "    if (xs_bi_is_int(a) && xs_bi_is_int(b)) return XS_INT(0);\n"
      "    if (xs_is_num(a) && xs_is_num(b)) return XS_FLOAT(pow(xs_d(a), xs_d(b)));\n"
      "    return xs_fail(\"type mismatch\", \"operator '**' is not defined for %s and %s\", xs_tstr(a), xs_tstr(b));\n"
      "}\n");
    add_part("core", "xs_neg",
      "static xs_val xs_neg(xs_val a) {\n"
      "    if (a.tag == XT_INT) return xs_sub(XS_INT(0), a);\n"
      "    if (a.tag == XT_BIG) return xs_bi_val(xs_bi_add_signed(\"0\", a.s, 1));\n"
      "    if (a.tag == XT_FLOAT) return XS_FLOAT(-a.f);\n"
      "    if (a.tag == XT_DUR) return XS_DUR(-a.i);\n"
      "    return xs_fail(\"type mismatch\", \"operator '-' is not defined for %s\", xs_tstr(a));\n"
      "}\n");
    add_part("core", "xs_bitop",
      "static xs_val xs_bitop(int op, xs_val a, xs_val b) {\n"
      "    if (a.tag == XT_INT && b.tag == XT_INT) {\n"
      "        if (op == '&') return XS_INT(a.i & b.i);\n"
      "        if (op == '|') return XS_INT(a.i | b.i);\n"
      "        if (op == '^') return XS_INT(a.i ^ b.i);\n"
      "        if (b.i < 0) return xs_fail(\"ValueError\", \"shift count cannot be negative\");\n"
      "        if (op == '>') return XS_INT(b.i >= 64 ? (a.i < 0 ? -1 : 0) : a.i >> b.i);\n"
      "        if (a.i != 0 && (b.i >= 64 || (b.i > 0 && (a.i >> (63 - b.i)) != 0 && (a.i >> (63 - b.i)) != -1)))\n"
      "            return xs_bi_bitop(op, a, b);\n"
      "        return XS_INT(b.i >= 64 ? 0 : (int64_t)((uint64_t)a.i << b.i));\n"
      "    }\n"
      "    if (xs_bi_is_int(a) && xs_bi_is_int(b)) {\n"
      "        if ((op == '<' || op == '>') && (b.tag == XT_BIG || b.i < 0))\n"
      "            return xs_fail(\"ValueError\", b.tag == XT_BIG ? \"shift count too large\" : \"shift count cannot be negative\");\n"
      "        return xs_bi_bitop(op, a, b);\n"
      "    }\n"
      "    const char *os = op == '<' ? \"<<\" : op == '>' ? \">>\" : op == '&' ? \"&\" : op == '|' ? \"|\" : \"^\";\n"
      "    return xs_fail(\"type mismatch\", \"operator '%s' is not defined for %s and %s\", os, xs_tstr(a), xs_tstr(b));\n"
      "}\n");
    add_part("core", "xs_bnot",
      "static xs_val xs_bnot(xs_val a) {\n"
      "    if (a.tag == XT_INT) return XS_INT(~a.i);\n"
      "    if (a.tag == XT_BIG) return xs_sub(xs_neg(a), XS_INT(1));\n"
      "    return xs_fail(\"type mismatch\", \"operator '~' is not defined for %s\", xs_tstr(a));\n"
      "}\n");
    add_part("core", "xs_equal",
      "static xs_val xs_equal(xs_val a, xs_val b, int want) {\n"
      "    xs_val r;\n"
      "    if (a.tag == XT_MAP) {\n"
      "        if (want) { if (xs_overloaded(a, b, \"__eq__\", \"==\", 0, &r)) return r; }\n"
      "        else {\n"
      "            if (xs_overloaded(a, b, \"__ne__\", \"!=\", 0, &r)) return r;\n"
      "            if (xs_overloaded(a, b, \"__eq__\", \"==\", 0, &r)) return XS_BOOL(!xs_truthy(r));\n"
      "        }\n"
      "    }\n"
      "    return XS_BOOL(xs_eq(a, b) == want);\n"
      "}\n");
    add_part("core", "XO_GE XO_GT XO_LE XO_LT",
      "enum { XO_LT, XO_GT, XO_LE, XO_GE };\n");
    add_part("core", "xs_order",
      "static xs_val xs_order(xs_val a, xs_val b, int op) {\n"
      "    static const char *const sym[] = { \"<\", \">\", \"<=\", \">=\" }, *const dn[] = { \"__lt__\", \"__gt__\", \"__le__\", \"__ge__\" };\n"
      "    xs_val r;\n"
      "    if (a.tag == XT_MAP && xs_overloaded(a, b, dn[op], sym[op], 0, &r)) return r;\n"
      "    if (!xs_orderable(a, b)) return xs_fail(\"type mismatch\", \"operator '%s' is not defined for these operands\", sym[op]);\n"
      "    int c = xs_cmp(a, b);\n"
      "    return XS_BOOL(op == XO_LT ? c < 0 : op == XO_GT ? c > 0 : op == XO_LE ? c <= 0 : c >= 0);\n"
      "}\n");
    add_part("core", "XS_ORD",
      "#define XS_ORD(name, op, idx) static inline xs_val name(xs_val a, xs_val b) { \\\n"
      "    if (XS_LIKELY(a.tag == XT_INT && b.tag == XT_INT)) return XS_BOOL(a.i op b.i); \\\n"
      "    return xs_order(a, b, idx); }\n");
    add_part("core", "xs_lt",
      "XS_ORD(xs_lt, <, XO_LT)\n");
    add_part("core", "xs_gt",
      "XS_ORD(xs_gt, >, XO_GT)\n");
    add_part("core", "xs_le",
      "XS_ORD(xs_le, <=, XO_LE)\n");
    add_part("core", "xs_ge",
      "XS_ORD(xs_ge, >=, XO_GE)\n");
    add_part("core", "xs_concat",
      "static xs_val xs_concat(xs_val a, xs_val b) {\n"
      "    xs_val r;\n"
      "    if (a.tag == XT_ARR && b.tag == XT_ARR) return xs_arr_cat(a, b);\n"
      "    /* a type's own ++ before two maps merge */\n"
      "    if (a.tag == XT_MAP && xs_overloaded(a, b, NULL, \"++\", 0, &r)) return r;\n"
      "    if (a.tag == XT_MAP && b.tag == XT_MAP && !xs_get(a.m, \"_type\") && !xs_get(b.m, \"_type\")) {\n"
      "        xs_val r = xs_map_new();\n"
      "        XS_EACH(a.m, k, v) xs_set(r.m, k, v);\n"
      "        XS_EACH(b.m, k, v) xs_set(r.m, k, v);\n"
      "        return r;\n"
      "    }\n"
      "    if (a.tag == XT_STR || b.tag == XT_STR || a.tag == XT_CHAR || b.tag == XT_CHAR) return xs_cat(a, b);\n"
      "    return xs_fail(\"type mismatch\", \"operator '++' is not defined for these operands\");\n"
      "}\n");
    add_part("core", "xs_dur_text",
      "/* ---- text of a value ---- */\n"
      "static void xs_dur_text(xs_sb *b, int64_t ns) {\n"
      "    static const int64_t unit[] = { 86400000000000LL, 3600000000000LL, 60000000000LL };\n"
      "    char t[64];\n"
      "    if (ns == 0) { xs_sbs(b, \"0s\"); return; }\n"
      "    if (ns < 0) { xs_sbc(b, '-'); ns = -ns; }\n"
      "    int64_t div = ns < 1000 ? 1 : ns < 1000000 ? 1000 : ns < 1000000000 ? 1000000 : 1000000000;\n"
      "    int digits = div == 1 ? 0 : div == 1000 ? 3 : div == 1000000 ? 6 : 9;\n"
      "    if (digits == 9) {\n"
      "        for (int u = 0; u < 3; u++) {\n"
      "            if (ns / unit[u]) { snprintf(t, sizeof t, \"%lld%c\", (long long)(ns / unit[u]), \"dhm\"[u]); xs_sbs(b, t); }\n"
      "            ns %= unit[u];\n"
      "        }\n"
      "        if (!ns) return;\n"
      "    }\n"
      "    if (ns % div == 0) snprintf(t, sizeof t, \"%lld\", (long long)(ns / div));\n"
      "    else {\n"
      "        snprintf(t, sizeof t, \"%lld.%0*lld\", (long long)(ns / div), digits, (long long)(ns % div));\n"
      "        size_t l = strlen(t);\n"
      "        while (t[l - 1] == '0') t[--l] = 0;\n"
      "    }\n"
      "    xs_sbs(b, t);\n"
      "    xs_sbs(b, digits == 0 ? \"ns\" : digits == 3 ? \"us\" : digits == 6 ? \"ms\" : \"s\");\n"
      "}\n");
    add_part("core", "xs_float_text",
      "static void xs_float_text(xs_sb *b, double f) {\n"
      "    char t[64];\n"
      "    double a = fabs(f);\n"
      "    if (f != f) { xs_sbs(b, \"NaN\"); return; }\n"
      "    if (isinf(f)) { xs_sbs(b, f > 0 ? \"Infinity\" : \"-Infinity\"); return; }\n"
      "    int ok = 0;\n"
      "    if (a == 0.0 || (a >= 1e-4 && a < 1e21))\n"
      "        for (int p = 0; p <= 17 && !ok; p++) { snprintf(t, sizeof t, \"%.*f\", p, f); ok = strtod(t, NULL) == f; }\n"
      "    for (int p = 1; p <= 17 && !ok; p++) { snprintf(t, sizeof t, \"%.*g\", p, f); ok = strtod(t, NULL) == f; }\n"
      "    xs_sbs(b, t);\n"
      "    if (!strpbrk(t, \".eE\")) xs_sbs(b, \".0\");\n"
      "}\n");
    add_part("core", "xs_put",
      "static void xs_put(xs_sb *b, xs_val v, int depth) {\n"
      "    char t[128];\n"
      "    if (depth > 64) { xs_sbs(b, \"...\"); return; }\n"
      "    switch (v.tag) {\n"
      "    case XT_NULL: xs_sbs(b, \"null\"); return;\n"
      "    case XT_BOOL: xs_sbs(b, v.i ? \"true\" : \"false\"); return;\n"
      "    case XT_INT: snprintf(t, sizeof t, \"%lld\", (long long)v.i); xs_sbs(b, t); return;\n"
      "    case XT_FLOAT: xs_float_text(b, v.f); return;\n"
      "    case XT_DUR: xs_dur_text(b, v.i); return;\n"
      "    case XT_BIG: case XT_STR: case XT_CHAR: xs_sbs(b, v.s); return;\n"
      "    case XT_RE: xs_sbc(b, '/'); xs_sbs(b, v.s); xs_sbc(b, '/'); return;\n"
      "    case XT_ARR: case XT_TUP:\n"
      "        xs_sbc(b, v.tag == XT_TUP ? '(' : '[');\n"
      "        for (int i = 0; i < v.a->n; i++) { if (i) xs_sbs(b, \", \"); xs_put(b, v.a->v[i], depth + 1); }\n"
      "        xs_sbc(b, v.tag == XT_TUP ? ')' : ']');\n"
      "        return;\n"
      "    case XT_RANGE:\n"
      "        snprintf(t, sizeof t, \"%lld%s%lld\", (long long)v.r->a, v.r->incl ? \"..=\" : \"..\", (long long)v.r->b);\n"
      "        xs_sbs(b, t);\n"
      "        return;\n"
      "    case XT_NAT: xs_sbs(b, \"<native fn>\"); return;\n"
      "    case XT_FN: xs_sbs(b, \"<closure>\"); return;\n"
      "    case XT_OVL: snprintf(t, sizeof t, \"<overloaded fn (%d variants)>\", v.a->n); xs_sbs(b, t); return;\n"
      "    case XT_SIGNAL: xs_sbs(b, \"Signal(\"); xs_put(b, v.g->v, depth + 1); xs_sbc(b, ')'); return;\n"
      "    case XT_RES: xs_sbs(b, v.e->var); xs_sbc(b, '('); xs_put(b, v.e->v, depth + 1); xs_sbc(b, ')'); return;\n"
      "    case XT_MOD: {\n"
      "        const char *en = xs_sget(v.m, \"__enum\");\n"
      "        if (en) { xs_sbs(b, \"<enum \"); xs_sbs(b, en); xs_sbc(b, '>'); } else xs_sbs(b, \"<module>\");\n"
      "        return;\n"
      "    }\n"
      "    case XT_MAP: break;\n"
      "    default: xs_sbs(b, \"<value>\"); return;\n"
      "    }\n"
      "    xs_map *m = v.m;\n"
      "    const char *tag = xs_sget(m, \"_tag\"), *type = xs_sget(m, \"__type\"), *s;\n"
      "    if (tag && type) {\n"
      "        xs_val *p = xs_get(m, \"_val\");\n"
      "        xs_sbs(b, type); xs_sbs(b, \"::\"); xs_sbs(b, tag);\n"
      "        if (p && p->tag == XT_TUP) xs_put(b, *p, depth + 1);\n"
      "        else if (p && p->tag != XT_NULL) { xs_sbc(b, '('); xs_put(b, *p, depth + 1); xs_sbc(b, ')'); }\n"
      "        return;\n"
      "    }\n"
      "    if ((s = xs_sget(m, \"__enum\"))) { xs_sbs(b, \"<enum \"); xs_sbs(b, s); xs_sbc(b, '>'); return; }\n"
      "    if (xs_get(m, \"__fields\") && xs_get(m, \"__methods\")) {\n"
      "        const char *n = xs_sget(m, \"__name\");\n"
      "        if (n && xs_get(m, \"__bases\")) { xs_sbs(b, \"<class \"); xs_sbs(b, n); xs_sbc(b, '>'); return; }\n"
      "        if (type || n) { xs_sbs(b, \"<struct \"); xs_sbs(b, type ? type : n); xs_sbc(b, '>'); return; }\n"
      "    }\n"
      "    int inst = type && type[0], first = 1;\n"
      "    if (inst) { xs_sbs(b, type); xs_sbc(b, ' '); }\n"
      "    xs_sbc(b, '{');\n"
      "    XS_EACH(m, k, x) {\n"
      "        if (inst && (!strcmp(k, \"__type\") || !strcmp(k, \"__bases\") || !strcmp(k, \"__name\") || !strcmp(k, \"super\") ||\n"
      "                     x.tag == XT_FN || x.tag == XT_NAT)) continue;\n"
      "        if (!first) xs_sbs(b, \", \");\n"
      "        else if (inst) xs_sbc(b, ' ');\n"
      "        first = 0;\n"
      "        xs_sbs(b, k); xs_sbs(b, \": \");\n"
      "        xs_put(b, x, depth + 1);\n"
      "    }\n"
      "    if (inst && !first) xs_sbc(b, ' ');\n"
      "    xs_sbc(b, '}');\n"
      "}\n");
    add_part("core", "xs_show",
      "static char *xs_show(xs_val v) {\n"
      "    if (v.tag == XT_STR || v.tag == XT_CHAR || v.tag == XT_BIG) return v.s;\n"
      "    xs_sb b = {0};\n"
      "    xs_put(&b, v, 0);\n"
      "    return xs_sbz(&b);\n"
      "}\n");
    add_part("core", "xs_text",
      "/* the same, with the __str__ an instance has */\n"
      "static char *xs_text(xs_val v) {\n"
      "    if (v.tag == XT_MAP && xs_get(v.m, \"__type\")) {\n"
      "        xs_val *f = xs_get(v.m, \"__str__\");\n"
      "        if (!f) f = xs_get(v.m, \"to_string\");\n"
      "        if (f && (f->tag == XT_FN || f->tag == XT_NAT)) {\n"
      "            xs_val r = xs_call(*f, &v, 1);\n"
      "            if (r.tag == XT_STR) return r.s;\n"
      "        }\n"
      "    }\n"
      "    return xs_show(v);\n"
      "}\n");
    add_part("core", "xs_callable",
      "/* ---- types ---- */\n"
      "static int xs_callable(xs_val v) {\n"
      "    return v.tag == XT_FN || v.tag == XT_NAT || v.tag == XT_OVL || (v.tag == XT_MAP && xs_get(v.m, \"_wrap_kind\"));\n"
      "}\n");
    add_part("core", "xs_inst_is",
      "/* an instance is of its own type, one it inherits from, or a trait\n"
      "   either of them implements */\n"
      "static int xs_inst_is(xs_val v, const char *type) {\n"
      "    char mark[160];\n"
      "    const char *tn = xs_sget(v.m, \"__type\");\n"
      "    snprintf(mark, sizeof mark, \"__is_%s\", type);\n"
      "    if (!tn) return 0;\n"
      "    if (strcmp(tn, type) == 0 || xs_get(v.m, mark)) return 1;\n"
      "    xs_val q[64], *bs = xs_get(v.m, \"__bases\");\n"
      "    int head = 0, tail = 0;\n"
      "    for (;;) {\n"
      "        for (int i = 0; bs && bs->tag == XT_ARR && i < bs->a->n && tail < 64; i++) q[tail++] = bs->a->v[i];\n"
      "        if (head == tail) return 0;\n"
      "        xs_val b = q[head++];\n"
      "        bs = NULL;\n"
      "        if (b.tag != XT_MAP) continue;\n"
      "        const char *n = xs_sget(b.m, \"__name\");\n"
      "        if (n && strcmp(n, type) == 0) return 1;\n"
      "        xs_val *ms = xs_get(b.m, \"__methods\");\n"
      "        if (ms && ms->tag == XT_MAP && xs_get(ms->m, mark)) return 1;\n"
      "        bs = xs_get(b.m, \"__bases\");\n"
      "    }\n"
      "}\n");
    add_part("core", "xs_is",
      "static int xs_is(xs_val v, const char *t) {\n"
      "    static const struct { const char *name; int a, b; } ty[] = {\n"
      "        { \"int\", XT_INT, XT_BIG }, { \"i64\", XT_INT, XT_BIG }, { \"float\", XT_FLOAT, -1 }, { \"f64\", XT_FLOAT, -1 },\n"
      "        { \"str\", XT_STR, -1 }, { \"string\", XT_STR, -1 }, { \"bool\", XT_BOOL, -1 }, { \"char\", XT_CHAR, -1 },\n"
      "        { \"array\", XT_ARR, -1 }, { \"map\", XT_MAP, -1 }, { \"tuple\", XT_TUP, -1 }, { \"range\", XT_RANGE, -1 },\n"
      "        { \"null\", XT_NULL, -1 }, { \"duration\", XT_DUR, -1 }, { \"re\", XT_RE, -1 }, { \"regex\", XT_RE, -1 },\n"
      "        { \"<array-like>\", XT_ARR, -1 }, { \"<tuple-like>\", XT_TUP, -1 }, { \"<map-like>\", XT_MAP, XT_MOD },\n"
      "    };\n"
      "    for (size_t i = 0; i < sizeof ty / sizeof *ty; i++)\n"
      "        if (strcmp(ty[i].name, t) == 0) return v.tag == ty[i].a || v.tag == ty[i].b;\n"
      "    if (!strcmp(t, \"fn\") || !strcmp(t, \"function\")) return xs_callable(v);\n"
      "    if (!strcmp(t, \"any\")) return 1;\n"
      "    if (v.tag == XT_RES) return strcmp(v.e->var, t) == 0;\n"
      "    return v.tag == XT_MAP && xs_inst_is(v, t);\n"
      "}\n");
    add_part("core", "xs_coll_items",
      "/* where a Set, a Stack or a Deque keeps its values */\n"
      "static xs_val *xs_coll_items(xs_val v) {\n"
      "    if (v.tag != XT_MAP) return NULL;\n"
      "    const char *t = xs_sget(v.m, \"_type\");\n"
      "    if (!t || (strcmp(t, \"Set\") && strcmp(t, \"Stack\") && strcmp(t, \"Deque\"))) return NULL;\n"
      "    xs_val *d = xs_get(v.m, \"_data\");\n"
      "    return d && (d->tag == XT_MAP || d->tag == XT_ARR) ? d : NULL;\n"
      "}\n");
    add_part("core", "xs_rng_has",
      "static int xs_rng_has(const xs_rng *r, int64_t v) {\n"
      "    if (r->step > 0) return v >= r->a && (r->incl ? v <= r->b : v < r->b) && (v - r->a) % r->step == 0;\n"
      "    return v <= r->a && (r->incl ? v >= r->b : v > r->b) && (r->a - v) % -r->step == 0;\n"
      "}\n");
    add_part("core", "xs_rng_len",
      "static int64_t xs_rng_len(const xs_rng *r) {\n"
      "    int64_t n = r->b - r->a;\n"
      "    if (r->incl) n += n >= 0 ? 1 : -1;\n"
      "    if (r->step > 0) return n > 0 ? (n + r->step - 1) / r->step : 0;\n"
      "    return n < 0 ? (-n - r->step - 1) / -r->step : 0;\n"
      "}\n");
    add_part("core", "xs_in",
      "static int xs_in(xs_val x, xs_val c) {\n"
      "    switch (c.tag) {\n"
      "    case XT_ARR: case XT_TUP:\n"
      "        for (int i = 0; i < c.a->n; i++) if (xs_eq(x, c.a->v[i])) return 1;\n"
      "        return 0;\n"
      "    case XT_MAP: case XT_MOD: {\n"
      "        xs_val *d = xs_coll_items(c);\n"
      "        if (d && d->tag == XT_ARR) return xs_in(x, *d);\n"
      "        return xs_get(d ? d->m : c.m, xs_show(x)) != NULL;\n"
      "    }\n"
      "    case XT_STR: case XT_CHAR: return (x.tag == XT_STR || x.tag == XT_CHAR) && strstr(c.s, x.s) != NULL;\n"
      "    case XT_RANGE: return x.tag == XT_INT && xs_rng_has(c.r, x.i);\n"
      "    default: return 0;\n"
      "    }\n"
      "}\n");
    add_part("core", "xs_in_op",
      "/* x in c: nothing is in a number, a bool or a duration */\n"
      "static xs_val xs_in_op(xs_val x, xs_val c) {\n"
      "    if (xs_is_num(c) || c.tag == XT_BOOL || c.tag == XT_DUR)\n"
      "        return xs_fail(\"type mismatch\", \"operator 'in' is not defined for these operands\");\n"
      "    return XS_BOOL(xs_in(x, c));\n"
      "}\n");
    add_part("core", "xs_kind_of",
      "static int xs_kind_of(xs_val v) { return xs_is_num(v) ? 1 : v.tag == XT_STR ? 2 : v.tag == XT_DUR ? 3 : 0; }\n");
    add_part("core", "xs_in_range",
      "static int xs_in_range(xs_val v, xs_val lo, xs_val hi, int incl) {\n"
      "    int k = xs_kind_of(v);\n"
      "    if (!k || (lo.tag != XT_NULL && xs_kind_of(lo) != k) || (hi.tag != XT_NULL && xs_kind_of(hi) != k)) return 0;\n"
      "    if (lo.tag != XT_NULL && xs_cmp(v, lo) < 0) return 0;\n"
      "    if (hi.tag != XT_NULL) { int c = xs_cmp(v, hi); if (incl ? c > 0 : c >= 0) return 0; }\n"
      "    return 1;\n"
      "}\n");
    add_part("core", "xs_range",
      "static xs_val xs_range(int64_t a, int64_t b, int incl, int64_t step) {\n"
      "    xs_rng *r = xs_alloc(sizeof *r);\n"
      "    r->a = a; r->b = b; r->incl = incl; r->step = step ? step : 1;\n"
      "    return (xs_val){.tag = XT_RANGE, .r = r};\n"
      "}\n");
    add_part("core", "xs_mkrange",
      "static xs_val xs_mkrange(xs_val a, xs_val b, int incl) {\n"
      "    return xs_range(a.tag == XT_FLOAT ? (int64_t)a.f : a.i, b.tag == XT_FLOAT ? (int64_t)b.f : b.i, incl, 1);\n"
      "}\n");
    add_part("core", "XS_MAXDEPTH",
      "/* ---- calls ---- */\n"
      "#define XS_MAXDEPTH 2048\n");
    add_part("core", "xs_lo",
      "static char *xs_lo;\n");
    add_part("core", "xs_tcn",
      "     /* how far down this stack may go */\n"
      "static int xs_tcn;\n");
    add_part("core", "xs_tca xs_tcf",
      "      /* a tail call waits in xs_tcf / xs_tca */\n"
      "static xs_val xs_tcf, xs_tca[64];\n");
    add_part("core", "XS_SP",
      "#if defined(__GNUC__) || defined(__clang__)\n"
      "#  define XS_SP() ((char *)__builtin_frame_address(0))\n"
      "#elif defined(_MSC_VER)\n"
      "#  define XS_SP() ((char *)_AddressOfReturnAddress())\n"
      "#else\n"
      "static char *xs_sp_here(void) { char c; char *volatile p = &c; return p; }\n"
      "#  define XS_SP() xs_sp_here()\n"
      "#endif\n");
    add_part("core", "xs_overflow",
      "static xs_val xs_overflow(const char *name) {\n"
      "    int d = xs_depth;\n"
      "    return xs_fail(\"StackOverflow\", \"stack overflow in '%s' (depth %d)\", name, d);\n"
      "}\n");
    add_part("core", "XS_ENTER",
      "#define XS_ENTER(name) do { if (XS_UNLIKELY(++xs_depth > XS_MAXDEPTH || XS_SP() < xs_lo)) { \\\n"
      "    xs_depth--; return xs_overflow(name); } } while (0)\n");
    add_part("core", "xs_tail",
      "static xs_val xs_tail(xs_val f, const xs_val *a, int n) {\n"
      "    memcpy(xs_tca, a, (size_t)n * sizeof(xs_val));\n"
      "    xs_tcf = f;\n"
      "    xs_tcn = n + 1;\n"
      "    return XS_NULL;\n"
      "}\n");
    add_part("core", "xs_invoke",
      "/* the arguments as p takes them: what's missing null, the rest in an array */\n"
      "static xs_val xs_invoke(xs_clo *c, xs_val *a, int n, uint64_t given) {\n"
      "    const xs_proto *p = c->p;\n"
      "    if (XS_LIKELY(n == p->arity && !p->rest)) return p->fn(c, a, given);\n"
      "    xs_val s[17], *t = p->arity < 16 ? s : xs_alloc((size_t)(p->arity + 1) * sizeof(xs_val));\n"
      "    int k = n < p->arity ? n : p->arity;\n"
      "    if (k) memcpy(t, a, (size_t)k * sizeof(xs_val));\n"
      "    for (; k < p->arity; k++) t[k] = XS_NULL;\n"
      "    if (p->rest) t[p->arity] = n > p->arity ? xs_arr_of(XT_ARR, a + p->arity, n - p->arity) : xs_arr_new(0);\n"
      "    return p->fn(c, t, given);\n"
      "}\n");
    add_part("core", "xs_tail_run",
      "static xs_val xs_tail_run(void) {\n"
      "    xs_val r, t[64];\n"
      "    do {\n"
      "        int n = xs_tcn - 1;\n"
      "        xs_val f = xs_tcf;\n"
      "        memcpy(t, xs_tca, (size_t)n * sizeof(xs_val));\n"
      "        xs_tcn = 0;\n"
      "        r = f.tag == XT_FN ? xs_invoke(f.c, t, n, (uint64_t)n) : xs_call(f, t, n);\n"
      "    } while (xs_tcn);\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_construct",
      "static xs_val xs_construct(xs_val cls, xs_val *a, int n, uint64_t given);\n");
    add_part("core", "xs_wrapped",
      "static xs_val xs_wrapped(xs_map *w, xs_val *a, int n);\n");
    add_part("core", "xs_not_callable",
      "static xs_val xs_not_callable(xs_val f) {\n"
      "    return xs_fail(\"not a function: cannot call this\", \"value of type '%s' is not callable (got %s)\",\n"
      "                   xs_tstr(f), xs_show(f));\n"
      "}\n");
    add_part("core", "xs_call_given",
      "static xs_val xs_call_given(xs_val f, xs_val *a, int n, uint64_t given) {\n"
      "    xs_val r;\n"
      "    switch (f.tag) {\n"
      "    case XT_FN:\n"
      "        r = xs_invoke(f.c, a, n, given);\n"
      "        return XS_UNLIKELY(xs_tcn) ? xs_tail_run() : r;\n"
      "    case XT_NAT: return f.n(a, n);\n"
      "    case XT_OVL: {\n"
      "        xs_val best = XS_NULL;\n"
      "        for (int i = 0; i < f.a->n; i++) {\n"
      "            xs_val c = f.a->v[i];\n"
      "            if (c.tag != XT_FN || c.c->p->arity + c.c->p->rest == n) { best = c; break; }\n"
      "        }\n"
      "        if (best.tag == XT_NULL) return xs_not_callable(f);\n"
      "        return xs_call_given(best, a, n, given);\n"
      "    }\n"
      "    case XT_MAP: case XT_MOD:\n"
      "        if (xs_get(f.m, \"_wrap_kind\")) return xs_wrapped(f.m, a, n);\n"
      "        if (xs_get(f.m, \"__fields\")) return xs_construct(f, a, n, 0);\n"
      "        return XS_NULL;\n"
      "    default: return xs_not_callable(f);\n"
      "    }\n"
      "}\n");
    add_part("core", "xs_call",
      "static xs_val xs_call(xs_val f, xs_val *a, int n) { return xs_call_given(f, a, n, (uint64_t)n); }\n");
    add_part("core", "xs_cb",
      "/* from a builtin that takes a function: nothing more runs after an error */\n"
      "static xs_val xs_cb(xs_val f, xs_val *a, int n) {\n"
      "    if (xs_err) return XS_NULL;\n"
      "    if (!xs_callable(f) && !((f.tag == XT_MAP || f.tag == XT_MOD) && xs_get(f.m, \"__fields\"))) return xs_not_callable(f);\n"
      "    return xs_call(f, a, n);\n"
      "}\n");
    add_part("core", "XS_GIVEN",
      "#define XS_GIVEN(i) (!(given >> 63) ? (uint64_t)(i) < given : (i) < 63 ? (int)((given >> (i)) & 1) : a[i].tag != XT_NULL)\n");
    add_part("core", "xs_mkfn",
      "static xs_val xs_mkfn(const xs_proto *p, xs_val **up) {\n"
      "    xs_clo *c = xs_alloc(sizeof *c);\n"
      "    c->p = p;\n"
      "    c->up = up;\n"
      "    return (xs_val){.tag = XT_FN, .c = c};\n"
      "}\n");
    add_part("core", "xs_box",
      "static xs_val *xs_box(xs_val v) { xs_val *b = xs_alloc(sizeof *b); *b = v; return b; }\n");
    add_part("core", "xs_bind",
      "/* f(a, b: 2): pos in order, then kw's name/value pairs, lined up with p's\n"
      "   parameters (skip of them, self, being someone else's business) */\n"
      "static xs_val *xs_bind(const xs_proto *p, int skip, xs_val *pos, int np, xs_val *kw, int nkw, int *n, uint64_t *given) {\n"
      "    int fixed = p->arity - skip;\n"
      "    if (fixed < 0) fixed = 0;\n"
      "    int extra = p->rest && np > fixed ? np - fixed : 0;\n"
      "    xs_val *o = xs_alloc((size_t)(fixed + extra + 1) * sizeof(xs_val));\n"
      "    uint64_t g = 0;\n"
      "    for (int i = 0; i < np && i < fixed + extra; i++) { o[i] = pos[i]; if (i < 62) g |= 1ULL << i; }\n"
      "    for (int k = 0; k < nkw; k++)\n"
      "        for (int i = 0; i < fixed; i++)\n"
      "            if (strcmp(p->pn[i + skip], kw[k * 2].s) == 0) {\n"
      "                o[i] = kw[k * 2 + 1];\n"
      "                if (i < 62) g |= 1ULL << i;\n"
      "                break;\n"
      "            }\n"
      "    *n = fixed + extra;\n"
      "    *given = g;\n"
      "    return o;\n"
      "}\n");
    add_part("core", "xs_instance",
      "/* ---- classes and structs ---- */\n"
      "static xs_val xs_instance(xs_val cls) {\n"
      "    xs_val o = xs_map_new(), *f = xs_get(cls.m, \"__fields\"), *m = xs_get(cls.m, \"__methods\");\n"
      "    if (f && f->tag == XT_MAP) XS_EACH(f->m, k, v) {\n"
      "        /* each instance gets its own copy of a default array or map */\n"
      "        if (v.tag == XT_ARR) v = xs_arr_of(XT_ARR, v.a->v, v.a->n);\n"
      "        else if (v.tag == XT_MAP) { xs_val c = xs_map_new(); XS_EACH(v.m, k2, v2) xs_set(c.m, k2, v2); c.m->proto = v.m->proto; v = c; }\n"
      "        xs_set(o.m, k, v);\n"
      "    }\n"
      "    o.m->proto = m && m->tag == XT_MAP ? m->m : NULL;\n"
      "    return o;\n"
      "}\n");
    add_part("core", "xs_construct",
      "static xs_val xs_construct(xs_val cls, xs_val *a, int n, uint64_t given) {\n"
      "    xs_val o = xs_instance(cls), *v;\n"
      "    if ((v = xs_get(cls.m, \"__name\"))) xs_set(o.m, \"__type\", *v);\n"
      "    if ((v = xs_get(cls.m, \"__bases\"))) xs_set(o.m, \"__bases\", *v);\n"
      "    xs_val *init = xs_get(o.m, \"init\");\n"
      "    if (!init || !xs_callable(*init)) {\n"
      "        xs_map *f = xs_get(cls.m, \"__fields\")->m;\n"
      "        for (int i = 0; i < n && i < f->len; i++) xs_set(o.m, f->k[f->ord[i]], a[i]);\n"
      "        return o;\n"
      "    }\n"
      "    xs_val fn = *init;\n"
      "    if (fn.tag == XT_FN && !fn.c->p->rest && fn.c->p->arity > 0 &&\n"
      "        (n >= fn.c->p->arity || (!given && n + 1 < fn.c->p->min))) {\n"
      "        const char *cn = xs_sget(cls.m, \"__name\");\n"
      "        int want = fn.c->p->arity - 1;\n"
      "        return xs_fail(\"type mismatch\", \"init for '%s' expected %d arg%s, got %d\", cn ? cn : \"<class>\", want,\n"
      "                       want == 1 ? \"\" : \"s\", n);\n"
      "    }\n"
      "    xs_val s[17], *t = n < 16 ? s : xs_alloc((size_t)(n + 1) * sizeof(xs_val));\n"
      "    t[0] = o;\n"
      "    if (n) memcpy(t + 1, a, (size_t)n * sizeof(xs_val));\n"
      "    xs_call_given(fn, t, n + 1, given ? (given << 1) | 1 | (1ULL << 63) : (uint64_t)n + 1);\n"
      "    return o;\n"
      "}\n");
    add_part("core", "xs_construct_kw",
      "static xs_val xs_construct_kw(xs_val cls, xs_val *pos, int np, xs_val *kw, int nkw) {\n"
      "    xs_val *ms = xs_get(cls.m, \"__methods\"), *init = ms && ms->tag == XT_MAP ? xs_get(ms->m, \"init\") : NULL;\n"
      "    if (init && init->tag == XT_FN) {\n"
      "        int n;\n"
      "        uint64_t given;\n"
      "        xs_val *a = xs_bind(init->c->p, 1, pos, np, kw, nkw, &n, &given);\n"
      "        return xs_construct(cls, a, n, given | (1ULL << 61));\n"
      "    }\n"
      "    xs_val o = xs_construct(cls, pos, np, 0);\n"
      "    for (int k = 0; !init && k < nkw && o.tag == XT_MAP; k++) xs_set(o.m, kw[k * 2].s, kw[k * 2 + 1]);\n"
      "    return o;\n"
      "}\n");
    add_part("core", "xs_call_kw",
      "static xs_val xs_call_kw(xs_val f, xs_val *pos, int np, xs_val *kw, int nkw) {\n"
      "    xs_val *w = f.tag == XT_MAP && xs_get(f.m, \"_wrap_kind\") ? xs_get(f.m, \"_wrap_fn\") : &f;\n"
      "    if (w && w->tag == XT_FN) {\n"
      "        int n;\n"
      "        uint64_t given;\n"
      "        xs_val *a = xs_bind(w->c->p, 0, pos, np, kw, nkw, &n, &given);\n"
      "        return xs_call_given(f, a, n, given | (1ULL << 63));\n"
      "    }\n"
      "    if (f.tag == XT_MAP && xs_get(f.m, \"__fields\")) return xs_construct_kw(f, pos, np, kw, nkw);\n"
      "    return xs_call(f, pos, np);\n"
      "}\n");
    add_part("core", "xs_mkclass",
      "static xs_val xs_mkclass(const char *name, const xs_val *kv, int n) {\n"
      "    xs_val c = xs_map_new(), f = xs_map_new();\n"
      "    xs_set(c.m, \"__name\", XS_STR(name));\n"
      "    xs_set(c.m, \"__type\", XS_STR(name));\n"
      "    for (int i = 0; i < n; i++) xs_set(f.m, kv[i * 2].s, kv[i * 2 + 1]);\n"
      "    xs_set(c.m, \"__fields\", f);\n"
      "    xs_set(c.m, \"__methods\", xs_map_new());\n"
      "    return c;\n"
      "}\n");
    add_part("core", "xs_mkinst",
      "static xs_val xs_mkinst(xs_val cls, const char *name) {\n"
      "    xs_val o, t = XS_STR(name);\n"
      "    if (xs_is_map(cls)) {\n"
      "        const char *own = xs_sget(cls.m, \"__type\");\n"
      "        if (!own) own = xs_sget(cls.m, \"__name\");\n"
      "        if (own && own[0]) t = XS_STR(own);\n"
      "        o = xs_instance(cls);\n"
      "    } else o = xs_map_new();\n"
      "    xs_set(o.m, \"__type\", t);\n"
      "    return o;\n"
      "}\n");
    add_part("core", "xs_impl",
      "static void xs_impl(xs_val t, xs_val name, xs_val f) {\n"
      "    if (!xs_is_map(t)) return;\n"
      "    xs_val *m = xs_get(t.m, \"__methods\");\n"
      "    if (!m || m->tag != XT_MAP) {\n"
      "        if (!xs_get(t.m, \"__impl__\")) xs_set(t.m, \"__impl__\", xs_map_new());\n"
      "        m = xs_get(t.m, \"__impl__\");\n"
      "    }\n"
      "    xs_set(m->m, name.s, f);\n"
      "}\n");
    add_part("core", "xs_trait_apply",
      "static void xs_trait_apply(xs_val cls, xs_val tr) {\n"
      "    if (!xs_is_map(cls) || !xs_is_map(tr)) return;\n"
      "    xs_val *m = xs_get(cls.m, \"__methods\"), *d = xs_get(tr.m, \"__defaults\");\n"
      "    const char *n = xs_sget(tr.m, \"__name\");\n"
      "    if (!m || m->tag != XT_MAP) return;\n"
      "    if (n) {\n"
      "        char mark[160];\n"
      "        snprintf(mark, sizeof mark, \"__is_%s\", n);\n"
      "        xs_set(m->m, xs_sdup(mark), XS_BOOL(1));\n"
      "    }\n"
      "    if (d && d->tag == XT_MAP) XS_EACH(d->m, k, v) if (!xs_get(m->m, k)) xs_set(m->m, k, v);\n"
      "}\n");
    add_part("core", "xs_inherit",
      "static xs_val xs_inherit(xs_val child, xs_val base) {\n"
      "    if (!xs_is_map(base) || !xs_is_map(child)) return child;\n"
      "    xs_val *bf = xs_get(base.m, \"__fields\"), *cf = xs_get(child.m, \"__fields\");\n"
      "    if (bf && bf->tag == XT_MAP && cf && cf->tag == XT_MAP) {\n"
      "        xs_val m = xs_map_new();\n"
      "        XS_EACH(bf->m, k, v) { xs_val *own = xs_get(cf->m, k); xs_set(m.m, k, own ? *own : v); }\n"
      "        XS_EACH(cf->m, k, v) if (!xs_get(m.m, k)) xs_set(m.m, k, v);\n"
      "        xs_set(child.m, \"__fields\", m);\n"
      "    }\n"
      "    xs_val *bm = xs_get(base.m, \"__methods\"), *cm = xs_get(child.m, \"__methods\");\n"
      "    if (bm && bm->tag == XT_MAP && cm && cm->tag == XT_MAP)\n"
      "        XS_EACH(bm->m, k, v) if (!xs_get(cm->m, k)) xs_set(cm->m, k, v);\n"
      "    return child;\n"
      "}\n");
    add_part("core", "xs_keytext",
      "/* ---- fields and indexes ---- */\n"
      "static const char *xs_keytext(xs_val k, char *b, size_t n) {\n"
      "    switch (k.tag) {\n"
      "    case XT_STR: return k.s;\n"
      "    case XT_INT: snprintf(b, n, \"%lld\", (long long)k.i); return b;\n"
      "    case XT_BOOL: return k.i ? \"true\" : \"false\";\n"
      "    case XT_NULL: return \"null\";\n"
      "    case XT_FLOAT: snprintf(b, n, \"%g\", k.f); return b;\n"
      "    default: return NULL;\n"
      "    }\n"
      "}\n");
    add_part("core", "xs_chan_key",
      "static int xs_chan_key(const xs_map *m, const char *k) {\n"
      "    return k[0] == '_' && (!strcmp(k, \"_buf\") || !strcmp(k, \"_cap\") || !strcmp(k, \"_chan_id\") ||\n"
      "                           !strcmp(k, \"_type\") || !strcmp(k, \"__type\")) && xs_get(m, \"_chan_id\");\n"
      "}\n");
    add_part("core", "xs_field",
      "static xs_val xs_field(xs_val o, xs_key *k) {\n"
      "    if (o.tag == XT_MAP || o.tag == XT_MOD) {\n"
      "        xs_map *m = o.m;\n"
      "        int at = k->at;\n"
      "        if (k->s[0] != '_') {\n"
      "            if (XS_LIKELY(at < m->cap && m->k[at] == k->s)) return m->v[at];\n"
      "            at = xs_find(m, k->s, k->h);\n"
      "            if (at >= 0) { k->at = at; return m->v[at]; }\n"
      "        } else if (xs_chan_key(m, k->s)) return XS_NULL;\n"
      "        xs_val *v = xs_geth(m, k->s, k->h), *t;\n"
      "        if (v) return *v;\n"
      "        if ((t = xs_get(m, \"__methods\")) && t->tag == XT_MAP && (v = xs_geth(t->m, k->s, k->h))) return *v;\n"
      "        if ((t = xs_get(m, \"__impl__\")) && t->tag == XT_MAP && (v = xs_geth(t->m, k->s, k->h))) return *v;\n"
      "        return XS_NULL;\n"
      "    }\n"
      "    if ((o.tag == XT_TUP || o.tag == XT_ARR) && k->s[0] >= '0' && k->s[0] <= '9') {\n"
      "        long long i = atoll(k->s);\n"
      "        return i < o.a->n ? o.a->v[i] : XS_NULL;\n"
      "    }\n"
      "    if (o.tag == XT_RES) {\n"
      "        if (!strcmp(k->s, \"variant\") || !strcmp(k->s, \"_tag\") || !strcmp(k->s, \"type\") || !strcmp(k->s, \"__type\"))\n"
      "            return XS_STR(o.e->var);\n"
      "        if (!strcmp(k->s, \"_val\")) return o.e->v;\n"
      "    }\n"
      "    if (o.tag == XT_DUR) {\n"
      "        static const struct { const char *n; double d; } u[] =\n"
      "            { { \"us\", 1e3 }, { \"ms\", 1e6 }, { \"s\", 1e9 }, { \"m\", 60e9 }, { \"h\", 3600e9 }, { \"d\", 86400e9 } };\n"
      "        if (!strcmp(k->s, \"ns\")) return XS_INT(o.i);\n"
      "        for (int i = 0; i < 6; i++) if (!strcmp(k->s, u[i].n)) return XS_FLOAT((double)o.i / u[i].d);\n"
      "    }\n"
      "    return XS_NULL;\n"
      "}\n");
    add_part("core", "xs_setfield",
      "static void xs_setfield(xs_val o, xs_key *k, xs_val v) {\n"
      "    if (o.tag == XT_MAP || o.tag == XT_MOD) {\n"
      "        if (XS_LIKELY(k->at < o.m->cap && o.m->k[k->at] == k->s)) o.m->v[k->at] = v;\n"
      "        else { xs_seth(o.m, k->s, k->h, v); k->at = xs_find(o.m, k->s, k->h); }\n"
      "    } else if (o.tag == XT_TUP) xs_fail(\"TypeError\", \"tuples are immutable; cannot assign field '%s'\", k->s);\n"
      "}\n");
    add_part("core", "xs_u8len",
      "static int64_t xs_u8len(const char *s);\n");
    add_part("core", "xs_cslice",
      "static xs_val xs_cslice(const char *s, int64_t a, int64_t b, int has_end);\n");
    add_part("core", "xs_index_slow",
      "static xs_val xs_index_slow(xs_val c, xs_val i) {\n"
      "    if ((c.tag == XT_ARR || c.tag == XT_TUP) && i.tag == XT_INT) {\n"
      "        int64_t k = i.i < 0 ? i.i + c.a->n : i.i;\n"
      "        if (k < 0 || k >= c.a->n)\n"
      "            return xs_fail(\"IndexError\", \"index %lld out of bounds (len %d)\", (long long)i.i, c.a->n);\n"
      "        return c.a->v[k];\n"
      "    }\n"
      "    if (i.tag == XT_RANGE && c.tag == XT_STR) {\n"
      "        /* the bounds wrap first, then ..= takes one more */\n"
      "        int64_t n = xs_u8len(c.s), a = i.r->a, b = i.r->b;\n"
      "        if (a < 0) a += n;\n"
      "        if (b < 0) b += n;\n"
      "        if (i.r->incl && b < INT64_MAX) b++;\n"
      "        return xs_cslice(c.s, a < 0 ? 0 : a, b < 0 ? 0 : b, 1);\n"
      "    }\n"
      "    if (i.tag == XT_RANGE && (c.tag == XT_ARR || c.tag == XT_TUP || c.tag == XT_STR)) {\n"
      "        int64_t n = c.tag == XT_STR ? (int64_t)strlen(c.s) : c.a->n, a = i.r->a, b = i.r->b;\n"
      "        if (i.r->incl) b++;\n"
      "        if (a < 0) a += n;\n"
      "        if (b < 0) b += n;\n"
      "        if (a < 0) a = 0;\n"
      "        if (b > n) b = n;\n"
      "        if (b < a) b = a;\n"
      "        if (c.tag == XT_STR) return xs_strn(c.s + a, (size_t)(b - a));\n"
      "        return xs_arr_of(XT_ARR, c.a->v + a, (int)(b - a));\n"
      "    }\n"
      "    if ((c.tag == XT_MAP || c.tag == XT_MOD)) {\n"
      "        char b[64];\n"
      "        const char *k = xs_keytext(i, b, sizeof b);\n"
      "        if (!k || xs_chan_key(c.m, k)) return XS_NULL;\n"
      "        xs_val *v = xs_get(c.m, k);\n"
      "        return v ? *v : XS_NULL;\n"
      "    }\n"
      "    if (c.tag == XT_RANGE && i.tag == XT_INT) return XS_INT(c.r->a + i.i);\n"
      "    if (c.tag == XT_STR && i.tag == XT_INT) {\n"
      "        int64_t n = (int64_t)strlen(c.s), k = i.i < 0 ? i.i + n : i.i;\n"
      "        return k >= 0 && k < n ? xs_strn(c.s + k, 1) : XS_NULL;\n"
      "    }\n"
      "    if (c.tag == XT_NULL) return xs_fail(\"null index\", \"cannot index a null value\");\n"
      "    if (xs_is_num(c) || c.tag == XT_BOOL)\n"
      "        return xs_fail(\"not indexable\", \"cannot index a value of tag %d (only arrays, tuples, maps, strings, ranges)\", c.tag);\n"
      "    return XS_NULL;\n"
      "}\n");
    add_part("core", "xs_index",
      "static inline xs_val xs_index(xs_val c, xs_val i) {\n"
      "    if (XS_LIKELY(c.tag == XT_ARR && i.tag == XT_INT && (uint64_t)i.i < (uint64_t)c.a->n)) return c.a->v[i.i];\n"
      "    return xs_index_slow(c, i);\n"
      "}\n");
    add_part("core", "xs_setindex",
      "static void xs_setindex(xs_val c, xs_val i, xs_val v) {\n"
      "    if (c.tag == XT_ARR && i.tag == XT_INT) {\n"
      "        int64_t k = i.i < 0 ? i.i + c.a->n : i.i;\n"
      "        if (k < 0 || k >= c.a->n) xs_fail(\"IndexError\", \"index %lld out of bounds (len %d)\", (long long)i.i, c.a->n);\n"
      "        else c.a->v[k] = v;\n"
      "    } else if (c.tag == XT_MAP) {\n"
      "        char b[64];\n"
      "        const char *k = xs_keytext(i, b, sizeof b);\n"
      "        if (k) xs_set(c.m, k == b ? xs_sdup(k) : k, v);\n"
      "    } else if (c.tag == XT_STR || c.tag == XT_TUP)\n"
      "        xs_fail(\"TypeError\", \"%s are immutable; cannot assign by index\", c.tag == XT_STR ? \"strings\" : \"tuples\");\n"
      "}\n");
    add_part("core", "xs_mkmap",
      "static xs_val xs_mkmap(const xs_val *kv, int n) {\n"
      "    xs_val m = xs_map_new();\n"
      "    for (int i = 0; i < n; i++) xs_set(m.m, xs_show(kv[i * 2]), kv[i * 2 + 1]);\n"
      "    return m;\n"
      "}\n");
    add_part("core", "xs_merge",
      "static void xs_merge(xs_val d, xs_val s) {\n"
      "    if (d.tag != XT_MAP || s.tag != XT_MAP) return;\n"
      "    XS_EACH(s.m, k, v) xs_set(d.m, k, v);\n"
      "    if (s.m->proto && !d.m->proto) d.m->proto = s.m->proto;\n"
      "}\n");
    add_part("core", "xs_setglobal",
      "/* a second fn of the same name joins the first; a builtin gives way */\n"
      "static void xs_setglobal(xs_val *g, xs_val v) {\n"
      "    if (v.tag == XT_FN && g->tag == XT_OVL) { xs_push(g->a, v); return; }\n"
      "    if (v.tag == XT_FN && g->tag == XT_FN) { *g = xs_arr_of(XT_OVL, (xs_val[]){*g, v}, 2); return; }\n"
      "    *g = v;\n"
      "}\n");
    add_part("core", "xs_unset",
      "static xs_val xs_unset(xs_val v) {\n"
      "    if (v.tag == XT_DEL) return xs_fail(\"NameError\", \"variable was deleted from this scope\");\n"
      "    return xs_fail(\"not found in this scope\", \"name is not defined: used before its declaration ran\");\n"
      "}\n");
    add_part("core", "xs_u8",
      "/* ---- text by codepoints ---- */\n"
      "static int xs_u8(const char *s, int *cp) {\n"
      "    const unsigned char *p = (const unsigned char *)s;\n"
      "    int n = p[0] < 0x80 ? 1 : (p[0] & 0xE0) == 0xC0 ? 2 : (p[0] & 0xF0) == 0xE0 ? 3 : (p[0] & 0xF8) == 0xF0 ? 4 : 0;\n"
      "    if (!n) { *cp = 0xFFFD; return 1; }\n"
      "    int c = n == 1 ? p[0] : p[0] & (0xFF >> (n + 1));\n"
      "    for (int i = 1; i < n; i++) {\n"
      "        if ((p[i] & 0xC0) != 0x80) { *cp = 0xFFFD; return 1; }\n"
      "        c = (c << 6) | (p[i] & 0x3F);\n"
      "    }\n"
      "    *cp = c;\n"
      "    return n;\n"
      "}\n");
    add_part("core", "xs_u8len",
      "static int64_t xs_u8len(const char *s) { int64_t n = 0; int cp; for (; *s; n++) s += xs_u8(s, &cp); return n; }\n");
    add_part("core", "xs_ascii",
      "static int xs_ascii(const char *s) { for (; *s; s++) if ((unsigned char)*s >= 0x80) return 0; return 1; }\n");
    add_part("core", "xs_cskip",
      "static const char *xs_cskip(const char *s, int64_t k) { int cp; for (; k > 0 && *s; k--) s += xs_u8(s, &cp); return s; }\n");
    add_part("core", "xs_cpos",
      "/* the character at byte at is the how many'th; -1 for none */\n"
      "static int64_t xs_cpos(const char *s, const char *at) {\n"
      "    int64_t n = 0;\n"
      "    int cp;\n"
      "    if (!at) return -1;\n"
      "    while (s < at && *s) { s += xs_u8(s, &cp); n++; }\n"
      "    return n;\n"
      "}\n");
    add_part("core", "xs_cslice",
      "/* characters a..b (b left out with has_end 0); negative ones count from the end */\n"
      "static xs_val xs_cslice(const char *s, int64_t a, int64_t b, int has_end) {\n"
      "    int64_t n = xs_u8len(s);\n"
      "    if (a < 0) a += n;\n"
      "    if (!has_end) b = n;\n"
      "    else if (b < 0) b += n;\n"
      "    if (a < 0) a = 0;\n"
      "    if (b > n) b = n;\n"
      "    if (a >= b) return XS_STR(\"\");\n"
      "    const char *p = xs_cskip(s, a);\n"
      "    return xs_strn(p, (size_t)(xs_cskip(p, b - a) - p));\n"
      "}\n");
    add_part("core", "xs_cpad",
      "/* s padded to width characters with the first character of fill: on the\n"
      "   left (where 0), right (1) or both (2) */\n"
      "static xs_val xs_cpad(const char *s, int64_t width, xs_val fill, int where) {\n"
      "    const char *f = (fill.tag == XT_STR || fill.tag == XT_CHAR) && fill.s[0] ? fill.s : \" \";\n"
      "    int cp;\n"
      "    size_t fl = (size_t)xs_u8(f, &cp), sl = strlen(s);\n"
      "    int64_t n = xs_u8len(s);\n"
      "    if (width <= n) return XS_STR((char *)s);\n"
      "    int64_t pad = width - n, left = where == 0 ? pad : where == 2 ? pad / 2 : 0;\n"
      "    xs_sb b = {0};\n"
      "    for (int64_t k = 0; k < pad; k++) {\n"
      "        if (k == left) xs_sbs(&b, s);\n"
      "        for (size_t i = 0; i < fl; i++) xs_sbc(&b, f[i]);\n"
      "    }\n"
      "    if (left == pad) xs_sbs(&b, s);\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("core", "xs_ctrunc",
      "/* at most m characters, the end of them suffix when s is longer */\n"
      "static xs_val xs_ctrunc(const char *s, int64_t m, const char *suffix) {\n"
      "    if (m < 0) m = 0;\n"
      "    int64_t n = xs_u8len(s), sn = xs_u8len(suffix), cut = m - sn;\n"
      "    if (n <= m) return XS_STR((char *)s);\n"
      "    if (cut < 0) cut = 0;\n"
      "    xs_val h = xs_cslice(s, 0, cut, 1), t = xs_cslice(suffix, 0, m - cut, 1);\n"
      "    return xs_cat(h, t);\n"
      "}\n");
    add_part("core", "xs_frame",
      "/* ---- loops ---- */\n"
      "typedef struct xs_frame xs_frame;\n");
    add_part("core", "xs_gen_next",
      "static int xs_gen_next(xs_val g, xs_val *out);\n");
    add_part("core", "xs_is_gen",
      "static int xs_is_gen(xs_val v) {\n"
      "    const char *t = v.tag == XT_MAP ? xs_sget(v.m, \"__type\") : NULL;\n"
      "    return t && strcmp(t, \"generator\") == 0;\n"
      "}\n");
    add_part("core", "xs_chan_recv",
      "static xs_val xs_chan_recv(xs_val c);\n");
    add_part("core", "xs_is_chan",
      "static int xs_is_chan(xs_val v) {\n"
      "    xs_val *c = xs_is_map(v) ? xs_get(v.m, \"_chan_id\") : NULL;\n"
      "    return c && c->tag == XT_INT;\n"
      "}\n");
    add_part("core", "xs_iter_len",
      "static xs_val xs_iter_len(xs_val v) {\n"
      "    if (v.tag == XT_ARR || v.tag == XT_TUP) return XS_INT(v.a->n);\n"
      "    if (v.tag == XT_RANGE) return XS_INT(xs_rng_len(v.r));\n"
      "    if (v.tag == XT_STR) return XS_INT(xs_u8len(v.s));\n"
      "    if (xs_is_map(v)) {\n"
      "        if (xs_is_gen(v) || xs_is_chan(v)) return XS_INT(INT64_MAX);\n"
      "        xs_val *d = xs_coll_items(v);\n"
      "        return XS_INT(d ? (d->tag == XT_ARR ? d->a->n : d->m->len) : v.m->len);\n"
      "    }\n"
      "    xs_fail(\"TypeError\", \"for-in expected an iterable, got %s\", xs_show(v));\n"
      "    return XS_INT(0);\n"
      "}\n");
    add_part("core", "xs_iter_get",
      "/* 0 when a generator or a channel has no more */\n"
      "static int xs_iter_get(xs_val v, xs_val idx, int pairs, xs_val *out) {\n"
      "    int64_t i = idx.i;\n"
      "    if (v.tag == XT_ARR || v.tag == XT_TUP) { *out = i < v.a->n ? v.a->v[i] : XS_NULL; return 1; }\n"
      "    if (v.tag == XT_RANGE) { *out = XS_INT(v.r->a + i * v.r->step); return 1; }\n"
      "    if (v.tag == XT_STR) {\n"
      "        const char *s = v.s;\n"
      "        int cp;\n"
      "        /* carry on from the last character when that's where we are */\n"
      "        static const char *ls, *lp;\n"
      "        static int64_t li;\n"
      "        if (ls == s && li < i) { s = lp; }\n"
      "        for (int64_t k = ls == v.s && li < i ? li : 0; k < i && *s; k++) s += xs_u8(s, &cp);\n"
      "        ls = v.s; lp = s; li = i;\n"
      "        *out = *s ? xs_strn(s, (size_t)xs_u8(s, &cp)) : XS_STR(\"\");\n"
      "        return 1;\n"
      "    }\n"
      "    if (!xs_is_map(v)) { *out = XS_NULL; return 1; }\n"
      "    if (xs_is_gen(v)) return xs_gen_next(v, out) == 1;\n"
      "    if (xs_is_chan(v)) { *out = xs_chan_recv(v); return out->tag != XT_NULL && !xs_err; }\n"
      "    xs_val *d = xs_coll_items(v);\n"
      "    if (d) v = *d;\n"
      "    if (v.tag == XT_ARR) { *out = i < v.a->n ? v.a->v[i] : XS_NULL; return 1; }\n"
      "    if (i >= v.m->len) { *out = XS_NULL; return 1; }\n"
      "    int b = v.m->ord[i];\n"
      "    *out = pairs ? xs_pair(XS_STR(v.m->k[b]), v.m->v[b]) : XS_STR(v.m->k[b]);\n"
      "    return 1;\n"
      "}\n");
    add_part("core", "xs_rng_arr",
      "static xs_val xs_rng_arr(const xs_rng *r) {\n"
      "    int64_t n = xs_rng_len(r);\n"
      "    xs_val a = xs_arr_new((int)n);\n"
      "    for (int64_t i = 0; i < n; i++) a.a->v[i] = XS_INT(r->a + i * r->step);\n"
      "    a.a->n = (int)n;\n"
      "    return a;\n"
      "}\n");
    add_part("core", "xs_copy",
      "static xs_val xs_copy(xs_val v) {\n"
      "    if (v.tag == XT_ARR || v.tag == XT_TUP) return xs_arr_of(v.tag, v.a->v, v.a->n);\n"
      "    if (v.tag == XT_MAP) {\n"
      "        xs_val r = xs_map_new();\n"
      "        XS_EACH(v.m, k, x) xs_set(r.m, k, x);\n"
      "        r.m->proto = v.m->proto;\n"
      "        return r;\n"
      "    }\n"
      "    return v;\n"
      "}\n");
    add_part("core", "xs_mkres",
      "/* ---- Ok / Err / Some ---- */\n"
      "static xs_val xs_mkres(const char *var, xs_val v) {\n"
      "    xs_res *e = xs_alloc(sizeof *e);\n"
      "    e->var = var; e->v = v;\n"
      "    return (xs_val){.tag = XT_RES, .e = e};\n"
      "}\n");
    add_part("core", "xs_res_is_err",
      "static int xs_res_is_err(xs_val v) {\n"
      "    if (v.tag == XT_RES) return strcmp(v.e->var, \"Err\") == 0;\n"
      "    const char *t = v.tag == XT_MAP ? xs_sget(v.m, \"_tag\") : NULL;\n"
      "    return t && strcmp(t, \"Err\") == 0;\n"
      "}\n");
    add_part("core", "xs_res_unwrap",
      "static xs_val xs_res_unwrap(xs_val v) {\n"
      "    if (v.tag == XT_RES) return strcmp(v.e->var, \"Ok\") == 0 ? v.e->v : v;\n"
      "    const char *t = v.tag == XT_MAP ? xs_sget(v.m, \"_tag\") : NULL;\n"
      "    if (t && strcmp(t, \"Ok\") == 0) { xs_val *p = xs_get(v.m, \"_val\"); return p ? *p : XS_NULL; }\n"
      "    return v;\n"
      "}\n");
    add_part("core", "xs_res_method",
      "static int xs_res_method(xs_val o, const char *m, xs_val *a, int n, xs_val *r) {\n"
      "    static const char *const names[] = { \"is_ok\", \"is_err\", \"is_some\", \"is_none\", \"unwrap\", \"expect\", \"unwrap_or\",\n"
      "        \"unwrap_or_else\", \"unwrap_err\", \"map\", \"map_err\", \"and_then\", \"or_else\", \"ok\", \"err\" };\n"
      "    int k = 0, is = o.tag == XT_RES;\n"
      "    while (k < 15 && strcmp(names[k], m)) k++;\n"
      "    if (k == 15) return 0;\n"
      "    const char *var = is ? o.e->var : \"None\";\n"
      "    xs_val in = is ? o.e->v : XS_NULL, f = n > 0 ? a[0] : XS_NULL;\n"
      "    int ok = !strcmp(var, \"Ok\"), err = !strcmp(var, \"Err\"), some = !strcmp(var, \"Some\"), good = ok || some;\n"
      "    switch (k) {\n"
      "    case 0: *r = XS_BOOL(ok); break;\n"
      "    case 1: *r = XS_BOOL(err); break;\n"
      "    case 2: *r = XS_BOOL(some); break;\n"
      "    case 3: *r = XS_BOOL(!is); break;\n"
      "    case 4: case 5:\n"
      "        if (good) *r = in;\n"
      "        else if (k == 5 && n > 0) *r = xs_fail(\"ValueError\", \"%s\", xs_show(a[0]));\n"
      "        else *r = xs_fail(\"ValueError\", \"unwrap called on %s\", is ? xs_show(o) : \"None\");\n"
      "        break;\n"
      "    case 6: *r = good ? in : f; break;\n"
      "    case 7: *r = good ? in : !n ? XS_NULL : xs_cb(f, &in, err); break;\n"
      "    case 8: *r = err ? in : xs_fail(\"ValueError\", \"unwrap_err called on %s\", is ? xs_show(o) : \"None\"); break;\n"
      "    case 9: *r = !good || !n ? o : xs_mkres(var, xs_cb(f, &in, 1)); break;\n"
      "    case 10: *r = !err || !n ? o : xs_mkres(\"Err\", xs_cb(f, &in, 1)); break;\n"
      "    case 11: *r = !good || !n ? o : xs_cb(f, &in, 1); break;\n"
      "    case 12: *r = good || !n ? o : xs_cb(f, &in, err); break;\n"
      "    case 13: *r = ok ? xs_mkres(\"Some\", in) : some ? o : XS_NULL; break;\n"
      "    default: *r = err ? xs_mkres(\"Some\", in) : XS_NULL; break;\n"
      "    }\n"
      "    return 1;\n"
      "}\n");
    add_part("core", "xs_frame",
      "/* ---- generators: a frame on the heap, picked up where it yielded ---- */\n"
      "struct xs_frame {\n"
      "    xs_val *l, *s, **b;     /* locals, operands, captured locals */\n"
      "    xs_clo *c;\n"
      "    xs_val *a;\n"
      "    uint64_t given;\n"
      "    int pc, kind, lev, jpc, jd; /* where to start, and how it stopped */\n"
      "    xs_arr *d;              /* defers */\n"
      "    struct xs_hnd *h;\n"
      "};\n");
    add_part("core", "XK_DONE XK_GONE XK_JUMP XK_RET XK_TAIL XK_THROW XK_YIELD",
      "enum { XK_RET, XK_YIELD, XK_THROW, XK_JUMP, XK_DONE, XK_TAIL, XK_GONE };\n");
    add_part("core", "xs_gen",
      "typedef struct { xs_frame *f; xs_val (*run)(xs_frame *); int busy; const char *name; } xs_gen;\n");
    add_part("core", "xs_gens",
      "static xs_gen *xs_gens;\n");
    add_part("core", "xs_cgens xs_ngens",
      "static int xs_ngens, xs_cgens;\n");
    add_part("core", "xs_gen_new",
      "static xs_val xs_gen_new(const xs_proto *p, xs_val (*run)(xs_frame *), int nl, int ns, int nb, xs_clo *c, xs_val *a, uint64_t given) {\n"
      "    xs_frame *f = xs_alloc(sizeof *f);\n"
      "    int np = p->arity + p->rest;\n"
      "    f->l = xs_alloc((size_t)(nl + ns + 1) * sizeof(xs_val));\n"
      "    f->s = f->l + nl;\n"
      "    f->b = xs_alloc((size_t)(nb + 1) * sizeof(xs_val *));\n"
      "    f->a = xs_alloc((size_t)(np + 1) * sizeof(xs_val));\n"
      "    if (np) memcpy(f->a, a, (size_t)np * sizeof(xs_val));\n"
      "    f->c = c; f->given = given;\n"
      "    f->d = xs_alloc(sizeof *f->d);\n"
      "    if (xs_ngens == xs_cgens) { xs_cgens = xs_cgens ? xs_cgens * 2 : 16; xs_gens = xs_realloc(xs_gens, (size_t)xs_cgens * sizeof *xs_gens); }\n"
      "    xs_gens[xs_ngens] = (xs_gen){ f, run, 0, p->name };\n"
      "    xs_val g = xs_map_new();\n"
      "    xs_set(g.m, \"__type\", XS_STR(\"generator\"));\n"
      "    xs_set(g.m, \"_gen\", XS_INT(xs_ngens++));\n"
      "    return g;\n"
      "}\n");
    add_part("core", "xs_gen_next",
      "/* 1: *out is the next value, 0: no more, or it threw */\n"
      "static int xs_gen_next(xs_val g, xs_val *out) {\n"
      "    xs_val *id = xs_get(g.m, \"_gen\");\n"
      "    if (!id || id->tag != XT_INT || id->i < 0 || id->i >= xs_ngens) return 0;\n"
      "    int k = (int)id->i;\n"
      "    xs_gen q = xs_gens[k];\n"
      "    if (!q.f) return 0;\n"
      "    if (q.busy) { xs_fail(\"ValueError\", \"generator is already running\"); return 0; }\n"
      "    if (xs_depth >= XS_MAXDEPTH || XS_SP() < xs_lo) { xs_overflow(q.name); return 0; }\n"
      "    xs_gens[k].busy = 1;\n"
      "    xs_depth++;\n"
      "    *out = q.run(q.f);\n"
      "    xs_depth--;\n"
      "    xs_gens[k].busy = 0;\n"
      "    if (q.f->kind == XK_YIELD && !xs_err) return 1;\n"
      "    xs_gens[k].f = NULL;\n"
      "    return 0;\n"
      "}\n");
    add_part("core", "xs_gen_drain",
      "static xs_val xs_gen_drain(xs_val g) {\n"
      "    xs_val r = xs_arr_new(0), v;\n"
      "    while (xs_gen_next(g, &v)) xs_push(r.a, v);\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_defers",
      "/* what's left to do when a function ends, however it does */\n"
      "static void xs_defers(xs_arr *d) {\n"
      "    while (d->n > 0) {\n"
      "        int e = xs_err;\n"
      "        xs_val x = xs_exc;\n"
      "        xs_err = 0;\n"
      "        xs_call(d->v[--d->n], NULL, 0);\n"
      "        if (!xs_err && e) { xs_err = e; xs_exc = x; }\n"
      "    }\n"
      "}\n");
    add_part("core", "XS_METHODS",
      "/* ---- methods of the built-in types ---- */\n"
      "#define XS_METHODS(X) \\\n"
      "    X(push) X(append) X(push_back) X(add) X(pop) X(pop_back) X(shift) X(pop_front) X(unshift) X(push_front) X(prepend) \\\n"
      "    X(len) X(size) X(length) X(byte_len) X(bytes_len) X(char_len) X(get) X(get_or) X(set) X(insert) X(has) X(has_key) \\\n"
      "    X(contains_key) X(contains) X(includes) X(delete) X(remove) X(clear) X(keys) X(values) X(entries) X(items) \\\n"
      "    X(to_pairs) X(to_array) X(collect) X(to_list) X(next) X(map) X(filter) X(reduce) X(fold) X(each) X(for_each) \\\n"
      "    X(any) X(all) X(count) X(find) X(index_of) X(find_index) X(sort) X(reverse) X(slice) X(concat) X(extend) X(join) \\\n"
      "    X(first) X(head) X(last) X(tail) X(init) X(clone) X(copy) X(is_empty) X(sum) X(product) X(total) X(min) X(max) X(enumerate) \\\n"
      "    X(flat) X(flatten) X(take) X(skip) X(unique) X(step) X(stride) X(chunks) X(windows) X(pairwise) X(to_map) X(avg) \\\n"
      "    X(mean) X(cycle) X(count_by) X(sample) X(shuffle) X(sum_by) X(from_chars) X(merge) X(union) X(intersection) \\\n"
      "    X(difference) X(most_common) X(start) X(end) X(split) X(chars) X(graphemes) X(to_chars) X(bytes) X(to_bytes) \\\n"
      "    X(starts_with) X(startswith) X(ends_with) X(endswith) X(upper) X(to_upper) X(lower) X(to_lower) X(trim) \\\n"
      "    X(trim_start) X(ltrim) X(trim_left) X(trim_end) X(rtrim) X(trim_right) X(replace) X(replace_all) X(replace_first) \\\n"
      "    X(replace_one) X(repeat) X(rfind) X(last_index_of) X(substr) X(substring) X(to_int) X(as_int) X(to_float) X(as_float) \\\n"
      "    X(to_str) X(to_string) X(as_str) X(abs) X(floor) X(ceil) X(round) X(trunc) X(is_a) X(is_some) X(is_none) X(unwrap_or) \\\n"
      "    X(send) X(recv) X(try_recv) X(recv_pair) X(close) X(is_closed) X(cap) X(is_full) X(test) X(is_match) X(match) \\\n"
      "    X(source) X(pattern) X(subscribe) X(update) X(value) X(elapsed) X(elapsed_ms) X(reset) X(peek) X(intersperse) \\\n"
      "    X(pad_left) X(pad_right) X(lpad) X(rpad) X(pad_start) X(pad_end) X(center) X(truncate) X(split_at) X(format)\n");
    add_part("core", "XM_END XM_NONE XM_abs XM_add XM_all XM_any XM_append XM_as_float XM_as_int XM_as_str XM_avg XM_byte_len XM_bytes XM_bytes_len XM_cap XM_ceil XM_char_len XM_chars XM_chunks XM_clear XM_clone XM_close XM_collect XM_concat XM_contains XM_contains_key XM_copy XM_count XM_count_by XM_cycle XM_delete XM_difference XM_each XM_elapsed XM_elapsed_ms XM_end XM_ends_with XM_endswith XM_entries XM_enumerate XM_extend XM_filter XM_find XM_find_index XM_first XM_flat XM_flatten XM_floor XM_fold XM_for_each XM_from_chars XM_get XM_get_or XM_graphemes XM_has XM_has_key XM_head XM_includes XM_index_of XM_init XM_insert XM_intersection XM_intersperse XM_is_a XM_is_closed XM_is_empty XM_is_full XM_is_match XM_is_none XM_is_some XM_items XM_join XM_keys XM_last XM_last_index_of XM_len XM_length XM_lower XM_ltrim XM_map XM_match XM_max XM_mean XM_merge XM_min XM_most_common XM_next XM_pairwise XM_pattern XM_peek XM_pop XM_pop_back XM_pop_front XM_prepend XM_product XM_push XM_push_back XM_push_front XM_recv XM_recv_pair XM_reduce XM_remove XM_repeat XM_replace XM_replace_all XM_replace_first XM_replace_one XM_reset XM_reverse XM_rfind XM_round XM_rtrim XM_sample XM_send XM_set XM_shift XM_shuffle XM_size XM_skip XM_slice XM_sort XM_source XM_split XM_start XM_starts_with XM_startswith XM_step XM_stride XM_subscribe XM_substr XM_substring XM_sum XM_sum_by XM_tail XM_take XM_test XM_to_array XM_to_bytes XM_to_chars XM_to_float XM_to_int XM_to_list XM_to_lower XM_to_map XM_to_pairs XM_to_str XM_to_string XM_to_upper XM_total XM_trim XM_trim_end XM_trim_left XM_trim_right XM_trim_start XM_trunc XM_try_recv XM_union XM_unique XM_unshift XM_unwrap_or XM_update XM_upper XM_value XM_values XM_windows XM_pad_left XM_pad_right XM_lpad XM_rpad XM_pad_start XM_pad_end XM_center XM_truncate XM_split_at XM_format XS_ENUM",
      "enum { XM_NONE,\n"
      "#define XS_ENUM(n) XM_##n,\n"
      "    XS_METHODS(XS_ENUM)\n"
      "    XM_END };\n");
    add_part("core", "xs_argi",
      "static int64_t xs_argi(xs_val *a, int n, int i, int64_t d) {\n"
      "    return i >= n ? d : a[i].tag == XT_INT ? a[i].i : a[i].tag == XT_FLOAT ? (int64_t)a[i].f : d;\n"
      "}\n");
    add_part("core", "xs_fold",
      "/* the sum or product of numbers, past 64 bits; a float in it makes a float */\n"
      "static xs_val xs_fold(const xs_val *v, int n, int mul, const char *who) {\n"
      "    xs_val acc = XS_INT(mul ? 1 : 0);\n"
      "    for (int i = 0; i < n && !xs_err; i++) {\n"
      "        if (!xs_is_num(v[i])) return xs_fail(\"TypeError\", \"%s expected numbers, got %s\", who, xs_tstr(v[i]));\n"
      "        acc = mul ? xs_mul(acc, v[i]) : xs_add(acc, v[i]);\n"
      "    }\n"
      "    return acc;\n"
      "}\n");
    add_part("core", "xs_mean",
      "static xs_val xs_mean(const xs_val *v, int n, const char *who) {\n"
      "    if (!n) return XS_FLOAT(0.0);\n"
      "    xs_val s = xs_fold(v, n, 0, who);\n"
      "    return xs_err ? XS_NULL : XS_FLOAT(xs_d(s) / (double)n);\n"
      "}\n");
    add_part("core", "xs_sort",
      "static void xs_sort(xs_arr *a, xs_val f) {\n"
      "    int n = a->n, own = f.tag == XT_FN || f.tag == XT_NAT;\n"
      "    xs_val *b = n > 1 ? xs_realloc(NULL, (size_t)n * sizeof *b) : NULL;\n"
      "    for (int w = 1; w < n && !xs_err; w *= 2)\n"
      "        for (int s = 0; s < n && !xs_err; s += 2 * w) {\n"
      "            int mid = s + w < n ? s + w : n, hi = s + 2 * w < n ? s + 2 * w : n, p = s, q = mid, k = s;\n"
      "            while (p < mid && q < hi) {\n"
      "                int c;\n"
      "                if (own) {\n"
      "                    xs_val r = xs_cb(f, (xs_val[]){a->v[p], a->v[q]}, 2);\n"
      "                    c = r.tag == XT_INT ? (r.i > 0) - (r.i < 0) : 0;\n"
      "                } else c = xs_cmp(a->v[p], a->v[q]);\n"
      "                b[k++] = c <= 0 ? a->v[p++] : a->v[q++];\n"
      "            }\n"
      "            while (p < mid) b[k++] = a->v[p++];\n"
      "            while (q < hi) b[k++] = a->v[q++];\n"
      "            memcpy(a->v + s, b + s, (size_t)(hi - s) * sizeof *b);\n"
      "        }\n"
      "    free(b);\n"
      "}\n");
    add_part("core", "xs_joined",
      "static char *xs_joined(xs_arr *a, const char *sep) {\n"
      "    xs_sb b = {0};\n"
      "    for (int i = 0; i < a->n; i++) { if (i) xs_sbs(&b, sep); xs_sbs(&b, xs_show(a->v[i])); }\n"
      "    return xs_sbz(&b);\n"
      "}\n");
    add_part("core", "xs_insert",
      "static void xs_insert(xs_arr *a, int64_t at, xs_val v) {\n"
      "    if (at < 0) at = 0;\n"
      "    if (at > a->n) at = a->n;\n"
      "    xs_push(a, v);\n"
      "    memmove(a->v + at + 1, a->v + at, (size_t)(a->n - 1 - at) * sizeof(xs_val));\n"
      "    a->v[at] = v;\n"
      "}\n");
    add_part("core", "xs_take_at",
      "static xs_val xs_take_at(xs_arr *a, int64_t at) {\n"
      "    if (at < 0 || at >= a->n) return XS_NULL;\n"
      "    xs_val v = a->v[at];\n"
      "    a->n--;\n"
      "    memmove(a->v + at, a->v + at + 1, (size_t)(a->n - at) * sizeof(xs_val));\n"
      "    return v;\n"
      "}\n");
    add_part("core", "xs_isfn",
      "static int xs_isfn(xs_val v) { return v.tag == XT_FN || v.tag == XT_NAT; }\n");
    add_part("core", "xs_one",
      "static const char *xs_one(const char *t, const char *a, const char *b) { return strcmp(t, a) == 0 || strcmp(t, b) == 0 ? t : NULL; }\n");
    add_part("core", "xs_arr_method",
      "/* 1: done, 0: no such method here */\n"
      "static int xs_arr_method(xs_val o, int id, xs_val *v, int n, xs_val *r) {\n"
      "    xs_arr *a = o.a;\n"
      "    xs_val x = n > 0 ? v[0] : XS_NULL, t;\n"
      "    *r = XS_NULL;\n"
      "    switch (id) {\n"
      "    case XM_push: case XM_append: case XM_push_back: case XM_add: for (int i = 0; i < n; i++) xs_push(a, v[i]); return 1;\n"
      "    case XM_pop: case XM_pop_back: if (a->n) *r = a->v[--a->n]; return 1;\n"
      "    case XM_shift: case XM_pop_front: *r = xs_take_at(a, 0); return 1;\n"
      "    case XM_unshift: case XM_push_front: for (int i = 0; i < n; i++) xs_insert(a, 0, v[i]);\n"
      "        if (id == XM_unshift) *r = XS_INT(a->n);\n"
      "        return 1;\n"
      "    case XM_prepend: if (n < 1) return 0; xs_insert(a, 0, x); return 1;\n"
      "    case XM_insert: if (n < 2 || x.tag != XT_INT) return 0; xs_insert(a, x.i, v[1]); return 1;\n"
      "    case XM_remove: if (x.tag != XT_INT) return 0; *r = xs_take_at(a, x.i < 0 ? x.i + a->n : x.i); return 1;\n"
      "    case XM_len: case XM_size: case XM_length: *r = XS_INT(a->n); return 1;\n"
      "    case XM_is_empty: *r = XS_BOOL(a->n == 0); return 1;\n"
      "    case XM_clear: a->n = 0; return 1;\n"
      "    case XM_first: case XM_head: if (a->n) *r = a->v[0]; return 1;\n"
      "    case XM_last: if (a->n) *r = a->v[a->n - 1]; return 1;\n"
      "    case XM_tail: *r = xs_arr_of(XT_ARR, a->v + (a->n > 0), a->n ? a->n - 1 : 0); return 1;\n"
      "    case XM_init: *r = xs_arr_of(XT_ARR, a->v, a->n ? a->n - 1 : 0); return 1;\n"
      "    case XM_clone: case XM_copy: *r = xs_arr_of(XT_ARR, a->v, a->n); return 1;\n"
      "    case XM_to_array: *r = o; return 1;\n"
      "    case XM_get: {\n"
      "        int64_t i = x.tag == XT_INT ? x.i < 0 ? x.i + a->n : x.i : -1;\n"
      "        *r = i >= 0 && i < a->n ? a->v[i] : n > 1 ? v[1] : XS_NULL;\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_contains: case XM_includes: case XM_index_of: case XM_find_index: {\n"
      "        int at = -1;\n"
      "        for (int i = 0; n && i < a->n && at < 0 && !xs_err; i++) {\n"
      "            t = a->v[i];\n"
      "            if (xs_isfn(x) ? xs_truthy(xs_cb(x, &t, 1)) : xs_eq(t, x)) at = i;\n"
      "        }\n"
      "        *r = id == XM_contains || id == XM_includes ? XS_BOOL(at >= 0) : XS_INT(at);\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_join: *r = XS_STR(xs_joined(a, x.tag == XT_STR ? x.s : \"\")); return 1;\n"
      "    case XM_reverse: for (int i = 0, j = a->n - 1; i < j; i++, j--) { t = a->v[i]; a->v[i] = a->v[j]; a->v[j] = t; } *r = o; return 1;\n"
      "    case XM_slice: {\n"
      "        int64_t s = x.tag == XT_INT ? x.i : 0, e = n > 1 && v[1].tag == XT_INT ? v[1].i : a->n;\n"
      "        if (s < 0) s += a->n;\n"
      "        if (e < 0) e += a->n;\n"
      "        if (s < 0) s = 0;\n"
      "        if (e > a->n) e = a->n;\n"
      "        *r = xs_arr_of(XT_ARR, a->v + (s < e ? s : 0), s < e ? (int)(e - s) : 0);\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_concat:\n"
      "        if (n < 1) return 0;\n"
      "        *r = xs_arr_of(XT_ARR, a->v, a->n);\n"
      "        for (int k = 0; k < n; k++) if (v[k].tag == XT_ARR) for (int i = 0; i < v[k].a->n; i++) xs_push(r->a, v[k].a->v[i]);\n"
      "        return 1;\n"
      "    case XM_extend:\n"
      "        if (x.tag != XT_ARR && x.tag != XT_TUP) return 0;\n"
      "        for (int i = 0, m = x.a->n; i < m; i++) xs_push(a, x.a->v[i]);\n"
      "        return 1;\n"
      "    case XM_sort: xs_sort(a, x); *r = o; return 1;\n"
      "    case XM_map:\n"
      "        if (n < 1) return 0;\n"
      "        *r = xs_arr_new(a->n);\n"
      "        for (int i = 0; i < a->n && !xs_err; i++) { t = a->v[i]; xs_push(r->a, xs_cb(x, &t, 1)); }\n"
      "        return 1;\n"
      "    case XM_filter:\n"
      "        if (n < 1) return 0;\n"
      "        *r = xs_arr_new(0);\n"
      "        for (int i = 0; i < a->n && !xs_err; i++) { t = a->v[i]; if (xs_truthy(xs_cb(x, &t, 1))) xs_push(r->a, a->v[i]); }\n"
      "        return 1;\n"
      "    case XM_each: case XM_for_each: for (int i = 0; n && i < a->n && !xs_err; i++) { t = a->v[i]; xs_cb(x, &t, 1); } return 1;\n"
      "    case XM_find: if (n < 1) return 0;\n"
      "        for (int i = 0; i < a->n && !xs_err; i++) { t = a->v[i]; if (xs_truthy(xs_cb(x, &t, 1))) { *r = a->v[i]; break; } }\n"
      "        return 1;\n"
      "    case XM_any: case XM_all:\n"
      "        if (n < 1) return 0;\n"
      "        *r = XS_BOOL(id == XM_all);\n"
      "        for (int i = 0; i < a->n && !xs_err; i++) {\n"
      "            t = a->v[i];\n"
      "            if (xs_truthy(xs_cb(x, &t, 1)) == (id == XM_any)) { *r = XS_BOOL(id == XM_any); break; }\n"
      "        }\n"
      "        return 1;\n"
      "    case XM_count: {\n"
      "        int64_t c = n ? 0 : a->n;\n"
      "        for (int i = 0; n && i < a->n && !xs_err; i++) { t = a->v[i]; if (xs_callable(x) ? xs_truthy(xs_call(x, &t, 1)) : xs_eq(t, x)) c++; }\n"
      "        *r = XS_INT(c);\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_reduce: case XM_fold: {\n"
      "        xs_val f = x, acc = n > 1 ? v[1] : XS_NULL;\n"
      "        int i = 0;\n"
      "        if (n > 1 && (id == XM_fold || (xs_isfn(v[1]) && !xs_isfn(x)))) { f = v[1]; acc = x; }\n"
      "        else if (n < 2 && a->n) { acc = a->v[0]; i = 1; }\n"
      "        for (; xs_isfn(f) && i < a->n && !xs_err; i++) acc = xs_cb(f, (xs_val[]){acc, a->v[i]}, 2);\n"
      "        *r = acc;\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_sum: case XM_total: *r = xs_fold(a->v, a->n, 0, \".sum()\"); return 1;\n"
      "    case XM_product: *r = xs_fold(a->v, a->n, 1, \".product()\"); return 1;\n"
      "    case XM_avg: case XM_mean: *r = xs_mean(a->v, a->n, \".avg()\"); return 1;\n"
      "    case XM_sum_by:\n"
      "        if (n < 1) return 0;\n"
      "        if (!xs_arr_method(o, XM_map, v, n, &t)) return 0;\n"
      "        if (!xs_err) *r = xs_fold(t.a->v, t.a->n, 0, \".sum_by()\");\n"
      "        return 1;\n"
      "    case XM_min: case XM_max:\n"
      "        if (a->n) *r = a->v[0];\n"
      "        for (int i = 1; i < a->n; i++) if (id == XM_min ? xs_cmp(a->v[i], *r) < 0 : xs_cmp(a->v[i], *r) > 0) *r = a->v[i];\n"
      "        return 1;\n"
      "    case XM_enumerate: *r = xs_arr_new(a->n); for (int i = 0; i < a->n; i++) xs_push(r->a, xs_pair(XS_INT(i), a->v[i])); return 1;\n"
      "    case XM_flat: case XM_flatten:\n"
      "        *r = xs_arr_new(0);\n"
      "        for (int i = 0; i < a->n; i++) {\n"
      "            if (a->v[i].tag != XT_ARR) xs_push(r->a, a->v[i]);\n"
      "            else for (int j = 0; j < a->v[i].a->n; j++) xs_push(r->a, a->v[i].a->v[j]);\n"
      "        }\n"
      "        return 1;\n"
      "    case XM_take: case XM_skip: case XM_sample: {\n"
      "        if (id != XM_sample && x.tag != XT_INT) return 0;\n"
      "        int64_t k = x.tag == XT_INT ? x.i : 1;\n"
      "        if (k < 0) k = 0;\n"
      "        if (k > a->n) k = a->n;\n"
      "        *r = id == XM_skip ? xs_arr_of(XT_ARR, a->v + k, a->n - (int)k) : xs_arr_of(XT_ARR, a->v, (int)k);\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_unique: {\n"
      "        *r = xs_arr_new(0);\n"
      "        for (int i = 0; i < a->n; i++) if (!xs_in(a->v[i], *r)) xs_push(r->a, a->v[i]);\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_step: case XM_stride: case XM_chunks: {\n"
      "        int64_t k = xs_argi(v, n, 0, id == XM_chunks ? 0 : 1);\n"
      "        if (k <= 0) { xs_fail(\"ValueError\", id == XM_chunks ? \"chunks() requires a positive integer size\" : \"step() requires a positive integer\"); return 1; }\n"
      "        *r = xs_arr_new(0);\n"
      "        for (int64_t i = 0; i < a->n; i += k)\n"
      "            xs_push(r->a, id == XM_chunks ? xs_arr_of(XT_ARR, a->v + i, (int)(i + k < a->n ? k : a->n - i)) : a->v[i]);\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_windows: {\n"
      "        int k = x.tag == XT_INT ? (int)x.i : 2;\n"
      "        if (k < 1) k = 1;\n"
      "        *r = xs_arr_new(0);\n"
      "        for (int i = 0; i + k <= a->n; i++) xs_push(r->a, xs_arr_of(XT_ARR, a->v + i, k));\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_pairwise: *r = xs_arr_new(0); for (int i = 0; i + 1 < a->n; i++) xs_push(r->a, xs_pair(a->v[i], a->v[i + 1])); return 1;\n"
      "    case XM_to_map:\n"
      "        *r = xs_map_new();\n"
      "        for (int i = 0; i < a->n; i++) {\n"
      "            t = a->v[i];\n"
      "            if ((t.tag == XT_TUP || t.tag == XT_ARR) && t.a->n > 1) xs_set(r->m, xs_show(t.a->v[0]), t.a->v[1]);\n"
      "        }\n"
      "        return 1;\n"
      "    case XM_cycle: *r = xs_arr_new(0); for (int64_t k = xs_argi(v, n, 0, 1); k > 0; k--) for (int i = 0; i < a->n; i++) xs_push(r->a, a->v[i]); return 1;\n"
      "    case XM_count_by:\n"
      "        if (n < 1) return 0;\n"
      "        *r = xs_map_new();\n"
      "        for (int i = 0; i < a->n && !xs_err; i++) {\n"
      "            t = a->v[i];\n"
      "            char *k = xs_show(xs_cb(x, &t, 1));\n"
      "            xs_val *c = xs_get(r->m, k);\n"
      "            xs_set(r->m, k, XS_INT(c ? c->i + 1 : 1));\n"
      "        }\n"
      "        return 1;\n"
      "    case XM_shuffle:\n"
      "        for (int i = a->n - 1; i > 0; i--) { int j = rand() % (i + 1); t = a->v[i]; a->v[i] = a->v[j]; a->v[j] = t; }\n"
      "        *r = o;\n"
      "        return 1;\n"
      "    case XM_from_chars: {\n"
      "        xs_sb b = {0};\n"
      "        for (int i = 0; i < a->n; i++) if (a->v[i].tag == XT_STR) xs_sbs(&b, a->v[i].s);\n"
      "        *r = XS_STR(xs_sbz(&b));\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_is_a: if (x.tag != XT_STR) return 0; *r = XS_BOOL(xs_one(x.s, \"array\", \"Array\") || !strcmp(x.s, \"List\")); return 1;\n"
      "    default: return 0;\n"
      "    }\n"
      "}\n");
    add_part("core", "xs_split",
      "static xs_val xs_split(const char *s, const char *sep) {\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    size_t l = strlen(sep);\n"
      "    if (!l) { for (; *s; s++) xs_push(r.a, xs_strn(s, 1)); return r; }\n"
      "    for (const char *f; (f = strstr(s, sep)); s = f + l) xs_push(r.a, xs_strn(s, (size_t)(f - s)));\n"
      "    xs_push(r.a, xs_str(s));\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_replace",
      "static xs_val xs_replace(const char *s, const char *from, const char *to, int64_t max) {\n"
      "    xs_sb b = {0};\n"
      "    size_t l = strlen(from);\n"
      "    if (!l) return XS_STR(s);\n"
      "    for (const char *f; max != 0 && (f = strstr(s, from)); s = f + l, max--) { xs_sbn(&b, s, (size_t)(f - s)); xs_sbs(&b, to); }\n"
      "    xs_sbs(&b, s);\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("core", "xs_parse_int",
      "/* 0: a number, 1: nothing there, 2: not one, 3: more after it */\n"
      "static int xs_parse_int(const char *s, xs_val *out) {\n"
      "    while (*s == ' ' || (*s >= 9 && *s <= 13)) s++;\n"
      "    if (!*s) return 1;\n"
      "    int neg = 0, base = 10;\n"
      "    if (*s == '-' || *s == '+') neg = *s++ == '-';\n"
      "    if (s[0] == '0' && s[1] && strchr(\"xXbBoO\", s[1])) { base = strchr(\"xX\", s[1]) ? 16 : strchr(\"bB\", s[1]) ? 2 : 8; s += 2; }\n"
      "    const char *d0 = s;\n"
      "    xs_val r = XS_INT(0);\n"
      "    for (;; s++) {\n"
      "        int d = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 : *s >= 'A' && *s <= 'F' ? *s - 'A' + 10 : 99;\n"
      "        if (d >= base) break;\n"
      "        r = xs_add(xs_mul(r, XS_INT(base)), XS_INT(d));\n"
      "    }\n"
      "    if (s == d0) return 2;\n"
      "    while (*s == ' ' || (*s >= 9 && *s <= 13)) s++;\n"
      "    if (*s) return 3;\n"
      "    *out = neg ? xs_neg(r) : r;\n"
      "    return 0;\n"
      "}\n");
    add_part("core", "xs_b_format",
      "static xs_val xs_b_format(xs_val *a, int n);\n");
    add_part("core", "xs_str_method",
      "static int xs_str_method(xs_val o, int id, xs_val *v, int n, xs_val *r) {\n"
      "    const char *s = o.s, *f;\n"
      "    size_t l = strlen(s);\n"
      "    xs_val x = n > 0 ? v[0] : XS_NULL;\n"
      "    const char *a = x.tag == XT_STR ? x.s : NULL;\n"
      "    *r = XS_NULL;\n"
      "    switch (id) {\n"
      "    case XM_len: case XM_size: case XM_length: case XM_char_len: *r = XS_INT(xs_u8len(s)); return 1;\n"
      "    case XM_byte_len: case XM_bytes_len: *r = XS_INT((int64_t)l); return 1;\n"
      "    case XM_is_empty: *r = XS_BOOL(!l); return 1;\n"
      "    case XM_contains: case XM_includes: *r = XS_BOOL(a && strstr(s, a)); return 1;\n"
      "    case XM_starts_with: case XM_startswith: *r = XS_BOOL(a && strncmp(s, a, strlen(a)) == 0); return 1;\n"
      "    case XM_ends_with: case XM_endswith: *r = XS_BOOL(a && strlen(a) <= l && strcmp(s + l - strlen(a), a) == 0); return 1;\n"
      "    case XM_index_of: case XM_find: *r = XS_INT(xs_cpos(s, a ? strstr(s, a) : NULL)); return 1;\n"
      "    case XM_rfind: case XM_last_index_of: {\n"
      "        const char *at = NULL;\n"
      "        if (a && *a) for (f = strstr(s, a); f; f = strstr(f + 1, a)) at = f;\n"
      "        *r = XS_INT(xs_cpos(s, at));\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_split_at: {\n"
      "        if (x.tag != XT_INT) return 0;\n"
      "        int64_t k = x.i, m = xs_u8len(s);\n"
      "        if (k < 0) k += m;\n"
      "        if (k < 0) k = 0;\n"
      "        *r = xs_pair(xs_cslice(s, 0, k, 1), xs_cslice(s, k, 0, 0));\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_pad_left: case XM_pad_right: case XM_center:\n"
      "        if (x.tag != XT_INT) return 0;\n"
      "        /* fall through */\n"
      "    case XM_lpad: case XM_pad_start: case XM_rpad: case XM_pad_end:\n"
      "        *r = xs_cpad(s, x.tag == XT_INT ? x.i : 0, n > 1 ? v[1] : XS_NULL,\n"
      "                     id == XM_center ? 2 : id == XM_pad_left || id == XM_lpad || id == XM_pad_start ? 0 : 1);\n"
      "        return 1;\n"
      "    case XM_format: {\n"
      "        xs_val *t = xs_alloc((size_t)(n + 1) * sizeof *t);\n"
      "        t[0] = o;\n"
      "        if (n) memcpy(t + 1, v, (size_t)n * sizeof *t);\n"
      "        *r = xs_b_format(t, n + 1);\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_truncate:\n"
      "        if (x.tag != XT_INT) return 0;\n"
      "        *r = xs_ctrunc(s, x.i, n > 1 && v[1].tag == XT_STR ? v[1].s : \"...\");\n"
      "        return 1;\n"
      "    case XM_split: if (!a || *a) { *r = xs_split(s, a ? a : \" \"); return 1; } /* fall through */\n"
      "    case XM_chars: case XM_graphemes: case XM_to_chars: {\n"
      "        int cp, k;\n"
      "        *r = xs_arr_new((int)l);\n"
      "        for (; *s; s += k) { k = xs_u8(s, &cp); xs_push(r->a, xs_strn(s, (size_t)k)); }\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_bytes: case XM_to_bytes:\n"
      "        *r = xs_arr_new((int)l);\n"
      "        for (; *s; s++) xs_push(r->a, XS_INT((unsigned char)*s));\n"
      "        return 1;\n"
      "    case XM_replace: case XM_replace_all:\n"
      "        if (!a || n < 2 || v[1].tag != XT_STR) { *r = o; return 1; }\n"
      "        *r = xs_replace(s, a, v[1].s, n > 2 && v[2].tag == XT_INT ? v[2].i : -1);\n"
      "        return 1;\n"
      "    case XM_replace_first: case XM_replace_one: *r = !a || n < 2 || v[1].tag != XT_STR ? o : xs_replace(s, a, v[1].s, 1); return 1;\n"
      "    case XM_repeat: if (x.tag != XT_INT) return 0; *r = xs_mul_slow(o, x); return 1;\n"
      "    case XM_slice: case XM_substr: case XM_substring: {\n"
      "        int end = n > 1 && v[1].tag == XT_INT;\n"
      "        *r = xs_cslice(s, x.tag == XT_INT ? x.i : 0, end ? v[1].i : 0, end);\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_join:\n"
      "        if (n < 1) return 0;\n"
      "        if (x.tag == XT_STR || x.tag == XT_CHAR) xs_str_method(x, XM_chars, v, 0, &x);\n"
      "        if (x.tag == XT_ARR || x.tag == XT_TUP) *r = XS_STR(xs_joined(x.a, s));\n"
      "        else *r = xs_fail(\"TypeError\", \"join() expected an array, got %s\", xs_tstr(x));\n"
      "        return 1;\n"
      "    case XM_upper: case XM_to_upper: case XM_lower: case XM_to_lower: {\n"
      "        if (!xs_ascii(s)) return 0;\n"
      "        char *t = xs_sdupn(s, l);\n"
      "        for (size_t i = 0; i < l; i++)\n"
      "            t[i] = (char)(id == XM_upper || id == XM_to_upper ? toupper((unsigned char)t[i]) : tolower((unsigned char)t[i]));\n"
      "        *r = XS_STR(t);\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_trim: case XM_trim_start: case XM_ltrim: case XM_trim_left: case XM_trim_end: case XM_rtrim: case XM_trim_right: {\n"
      "        if (n > 0) return 0;\n"
      "        const char *e = s + l;\n"
      "        if (id == XM_trim || id < XM_trim_end) while (*s && isspace((unsigned char)*s)) s++;\n"
      "        if (id == XM_trim || id >= XM_trim_end) while (e > s && isspace((unsigned char)e[-1])) e--;\n"
      "        *r = xs_strn(s, (size_t)(e - s));\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_to_str: case XM_as_str: case XM_clone: case XM_copy: if (id > XM_copy || id < XM_clone) { *r = o; return 1; } return 0;\n"
      "    default: return 0;\n"
      "    }\n"
      "}\n");
    add_part("core", "xs_num_method",
      "static int xs_num_method(xs_val o, int id, xs_val *v, int n, xs_val *r) {\n"
      "    double d = xs_d(o);\n"
      "    int whole = o.tag != XT_FLOAT;\n"
      "    switch (id) {\n"
      "    case XM_abs: *r = whole ? xs_lt(o, XS_INT(0)).i ? xs_neg(o) : o : XS_FLOAT(fabs(d)); return 1;\n"
      "    case XM_floor: *r = whole ? o : xs_from_double(floor(d)); return 1;\n"
      "    case XM_ceil: *r = whole ? o : xs_from_double(ceil(d)); return 1;\n"
      "    case XM_trunc: *r = whole ? o : xs_from_double(d); return 1;\n"
      "    case XM_round:\n"
      "        if (n > 0 && v[0].tag == XT_INT && v[0].i >= 0) {\n"
      "            double sc = 1.0;\n"
      "            for (int64_t k = 0; k < v[0].i; k++) sc *= 10.0;\n"
      "            *r = XS_FLOAT(xs_round_away(d * sc) / sc);\n"
      "        } else *r = whole ? o : xs_from_double(xs_round_away(d));\n"
      "        return 1;\n"
      "    case XM_to_float: case XM_as_float: *r = XS_FLOAT(d); return 1;\n"
      "    case XM_to_int: case XM_as_int: *r = whole ? o : isnan(d) || isinf(d) ? XS_INT(0) : XS_INT((int64_t)d); return 1;\n"
      "    case XM_min: case XM_max:\n"
      "        if (n < 1) return 0;\n"
      "        *r = (id == XM_max ? xs_cmp(o, v[0]) >= 0 : xs_cmp(o, v[0]) <= 0) ? o : v[0];\n"
      "        return 1;\n"
      "    case XM_is_a: if (n < 1 || v[0].tag != XT_STR) return 0;\n"
      "        *r = XS_BOOL(o.tag == XT_INT ? xs_one(v[0].s, \"int\", \"Int\") != NULL : o.tag == XT_FLOAT && xs_one(v[0].s, \"float\", \"Float\"));\n"
      "        return 1;\n"
      "    default: return 0;\n"
      "    }\n"
      "}\n");
    add_part("core", "xs_map_method",
      "static int xs_map_method(xs_val o, int id, xs_val *v, int n, xs_val *r) {\n"
      "    xs_map *m = o.m;\n"
      "    xs_val x = n > 0 ? v[0] : XS_NULL, *p;\n"
      "    *r = XS_NULL;\n"
      "    switch (id) {\n"
      "    case XM_keys: *r = xs_arr_new(m->len); XS_EACH(m, k, e) { (void)e; xs_push(r->a, XS_STR(k)); } return 1;\n"
      "    case XM_values: *r = xs_arr_new(m->len); XS_EACH(m, k, e) xs_push(r->a, e); return 1;\n"
      "    case XM_entries: case XM_items: case XM_to_array: case XM_to_pairs:\n"
      "        *r = xs_arr_new(m->len);\n"
      "        XS_EACH(m, k, e) xs_push(r->a, xs_pair(XS_STR(k), e));\n"
      "        return 1;\n"
      "    case XM_map:\n"
      "        if (n < 1) return 0;\n"
      "        *r = xs_map_new();\n"
      "        XS_EACH(m, k, e) if (!xs_err) { xs_val w = xs_cb(x, (xs_val[]){XS_STR(k), e}, 2); xs_set(r->m, k, w); }\n"
      "        return 1;\n"
      "    case XM_filter:\n"
      "        if (n < 1) return 0;\n"
      "        *r = xs_map_new();\n"
      "        XS_EACH(m, k, e) if (!xs_err && xs_truthy(xs_cb(x, (xs_val[]){XS_STR(k), e}, 2))) xs_set(r->m, k, e);\n"
      "        return 1;\n"
      "    case XM_merge: case XM_union: case XM_intersection: case XM_difference:\n"
      "        if (!xs_is_map(x)) return 0;\n"
      "        *r = xs_map_new();\n"
      "        if (id == XM_merge || id == XM_union) {\n"
      "            XS_EACH(m, k, e) xs_set(r->m, k, e);\n"
      "            XS_EACH(x.m, k, e) if (id == XM_merge || !xs_get(r->m, k)) xs_set(r->m, k, e);\n"
      "        } else XS_EACH(m, k, e) if ((xs_get(x.m, k) != NULL) == (id == XM_intersection)) xs_set(r->m, k, e);\n"
      "        return 1;\n"
      "    case XM_count: if (n) return 0; /* fall through */\n"
      "    case XM_len: case XM_size: case XM_length: *r = XS_INT(m->len); return 1;\n"
      "    case XM_is_empty: *r = XS_BOOL(m->len == 0); return 1;\n"
      "    case XM_has: case XM_has_key: case XM_contains_key: case XM_contains: case XM_includes:\n"
      "    case XM_get: case XM_get_or: {\n"
      "        /* a key that isn't a string means its text, as m[k] does */\n"
      "        char b[64];\n"
      "        int get = id == XM_get || id == XM_get_or;\n"
      "        if (get && x.tag != XT_STR && (!n || xs_get(m, \"__type\"))) return 0;\n"
      "        const char *k = n ? xs_keytext(x, b, sizeof b) : NULL;\n"
      "        p = k ? xs_get(m, k) : NULL;\n"
      "        if (!get) *r = XS_BOOL(p != NULL);\n"
      "        else *r = p ? *p : n > 1 ? v[1] : XS_NULL;\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_set: case XM_insert: if (n < 2 || x.tag != XT_STR) return 0; xs_set(m, x.s, v[1]); return 1;\n"
      "    case XM_delete: case XM_remove:\n"
      "        if (xs_get(m, \"__type\") || xs_get(m, \"__methods\")) return 0;\n"
      "        if (x.tag == XT_STR) xs_del(m, x.s);\n"
      "        return 1;\n"
      "    case XM_clone: case XM_copy: *r = xs_copy(o); if (o.tag == XT_MOD) { r->m = xs_mapm(); XS_EACH(m, k, e) xs_set(r->m, k, e); r->tag = XT_MAP; } return 1;\n"
      "    case XM_most_common: {\n"
      "        xs_val l = xs_arr_new(0);\n"
      "        XS_EACH(m, k, e) if (strcmp(k, \"_type\")) xs_push(l.a, xs_pair(XS_STR(k), e));\n"
      "        xs_arr *a = l.a;\n"
      "        for (int i = 1; i < a->n; i++) {\n"
      "            xs_val q = a->v[i];\n"
      "            int j = i;\n"
      "            for (; j > 0 && xs_cmp(a->v[j - 1].a->v[1], q.a->v[1]) < 0; j--) a->v[j] = a->v[j - 1];\n"
      "            a->v[j] = q;\n"
      "        }\n"
      "        if (x.tag == XT_INT && x.i < a->n) a->n = x.i < 0 ? 0 : (int)x.i;\n"
      "        *r = l;\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_clear: if (m->proto) return 0; memset(m->k, 0, (size_t)m->cap * sizeof(char *)); m->len = 0; return 1;\n"
      "    case XM_to_map: *r = o; return 1;\n"
      "    case XM_is_a: if (x.tag != XT_STR) return 0; *r = XS_BOOL(xs_inst_is(o, x.s)); return 1;\n"
      "    default: return 0;\n"
      "    }\n"
      "}\n");
    add_part("core", "xs_coll_method",
      "/* Method tables that only go in with the module that needs them. Each\n"
      "   gives 1 when it did the call. */\n"
      "static int xs_coll_method(xs_val o, const char *type, const char *m, xs_val *a, int n, xs_val *r);\n");
    add_part("core", "xs_chan_method",
      "static int xs_chan_method(xs_val o, int id, xs_val *a, int n, xs_val *r);\n");
    add_part("core", "xs_re_method",
      "static int xs_re_method(xs_val o, int id, xs_val *a, int n, xs_val *r);\n");
    add_part("core", "xs_sig_method",
      "static int xs_sig_method(xs_val o, int id, xs_val *a, int n, xs_val *r);\n");
    add_part("core", "xs_now",
      "static double xs_now(void);\n");
    add_part("core", "xs_call_self",
      "/* calls f for o.name(a...), with o (or what a `super` stands for) in\n"
      "   front when f takes self */\n"
      "static xs_val xs_call_self(xs_val o, xs_val f, xs_val *a, int n, int as_is) {\n"
      "    int self = !as_is;\n"
      "    if (f.tag == XT_FN) self = self && f.c->p->self;\n"
      "    if (!self) return xs_call(f, a, n);\n"
      "    xs_val *me = xs_get(o.m, \"__self\"), s[17], *t = n < 16 ? s : xs_alloc((size_t)(n + 1) * sizeof(xs_val));\n"
      "    t[0] = me && f.tag == XT_FN ? *me : o;\n"
      "    if (n) memcpy(t + 1, a, (size_t)n * sizeof(xs_val));\n"
      "    return xs_call(f, t, n + 1);\n"
      "}\n");
    add_part("core", "xs_no_method",
      "static xs_val xs_no_method(xs_val o, const char *name) {\n"
      "    char label[160];\n"
      "    snprintf(label, sizeof label, \"no method '%s' on type '%s'\", name, xs_tstr(o));\n"
      "    return xs_fail(label, \"value of type '%s' has no method '%s'\", xs_tstr(o), name);\n"
      "}\n");
    add_part("core", "xs_find_method",
      "static xs_val *xs_find_method(xs_val o, const char *s, uint32_t h) {\n"
      "    xs_val *f = xs_geth(o.m, s, h), *t;\n"
      "    if (!f && (t = xs_get(o.m, \"__methods\")) && t->tag == XT_MAP) f = xs_geth(t->m, s, h);\n"
      "    if (!f && (t = xs_get(o.m, \"__impl__\")) && t->tag == XT_MAP) f = xs_geth(t->m, s, h);\n"
      "    return f;\n"
      "}\n");
    add_part("core", "xs_is_module_call",
      "static int xs_is_module_call(xs_val o) {\n"
      "    if (o.tag == XT_MOD) return !xs_get(o.m, \"_chan_id\");\n"
      "    return !o.m->proto && !xs_get(o.m, \"__type\") && !xs_get(o.m, \"__methods\") && !xs_get(o.m, \"__fields\") && !xs_get(o.m, \"__self\");\n"
      "}\n");
    add_part("core", "xs_mcall",
      "static xs_val xs_mcall(xs_val o, xs_key *k, xs_val *a, int n) {\n"
      "    xs_val r;\n"
      "    if (o.tag == XT_ARR && xs_arr_method(o, k->id, a, n, &r)) return r;\n"
      "    if (k->id == XM_to_str || k->id == XM_to_string) return XS_STR(xs_text(o));\n"
      "    if ((o.tag == XT_NULL || o.tag == XT_RES) && xs_res_method(o, k->s, a, n, &r)) return r;\n"
      "    if (o.tag == XT_MAP || o.tag == XT_MOD) {\n"
      "        const char *t;\n"
      "        xs_val *f = NULL;\n"
      "        if (!o.m->proto) {\n"
      "            if ((k->id == XM_elapsed || k->id == XM_elapsed_ms || k->id == XM_reset) && (f = xs_get(o.m, \"_start\"))) {\n"
      "                if (k->id == XM_reset) { xs_set(o.m, \"_start\", XS_FLOAT(xs_now())); return XS_NULL; }\n"
      "                return XS_FLOAT((xs_now() - xs_d(*f)) * (k->id == XM_elapsed_ms ? 1000.0 : 1.0));\n"
      "            }\n"
      "            if ((t = xs_sget(o.m, \"_type\")) && xs_coll_method(o, t, k->s, a, n, &r)) return r;\n"
      "        }\n"
      "        f = xs_geth(o.m, k->s, k->h);\n"
      "        if (!f || !xs_isfn(*f)) {\n"
      "            t = xs_sget(o.m, \"__type\");\n"
      "            if (t && !strcmp(t, \"generator\")) {\n"
      "                if (k->id == XM_to_array || k->id == XM_collect || k->id == XM_to_list) return xs_gen_drain(o);\n"
      "                if (k->id == XM_next) {\n"
      "                    int ok = xs_gen_next(o, &r);\n"
      "                    xs_val m = xs_map_new();\n"
      "                    xs_set(m.m, \"value\", ok ? r : XS_NULL);\n"
      "                    xs_set(m.m, \"done\", XS_BOOL(!ok));\n"
      "                    return m;\n"
      "                }\n"
      "            }\n"
      "            if (t && !strcmp(t, \"channel\") && xs_chan_method(o, k->id, a, n, &r)) return r;\n"
      "            if (xs_map_method(o, k->id, a, n, &r)) return r;\n"
      "            f = xs_find_method(o, k->s, k->h);\n"
      "            xs_val *g, *u;\n"
      "            if (!f && t && (g = xs_type_slot(t)) && g->tag == XT_MAP) {\n"
      "                if ((u = xs_get(g->m, \"__methods\")) && u->tag == XT_MAP) f = xs_geth(u->m, k->s, k->h);\n"
      "                if (!f && (u = xs_get(g->m, \"__impl__\")) && u->tag == XT_MAP) f = xs_geth(u->m, k->s, k->h);\n"
      "            }\n"
      "        }\n"
      "        if (f && xs_isfn(*f)) {\n"
      "            int on_type = !o.m->proto && xs_get(o.m, \"__methods\") && xs_get(o.m, \"__fields\");\n"
      "            return xs_call_self(o, *f, a, n, xs_is_module_call(o) || (on_type && f->tag == XT_FN));\n"
      "        }\n"
      "        if (f && f->tag == XT_OVL) return xs_call(*f, a, n);\n"
      "        if (f && f->tag == XT_MAP && xs_get(f->m, \"_wrap_kind\")) {\n"
      "            xs_val *w = xs_get(f->m, \"_wrap_fn\");\n"
      "            return xs_call_self(o, *f, a, n, !(w && w->tag == XT_FN && w->c->p->self));\n"
      "        }\n"
      "        if (f && f->tag == XT_MAP && xs_get(f->m, \"__fields\")) return xs_construct(*f, a, n, 0);\n"
      "        if (k->id == XM_is_some || k->id == XM_is_none) return XS_BOOL(k->id == XM_is_some);\n"
      "        if (k->id == XM_unwrap_or) return o;\n"
      "        return xs_no_method(o, k->s);\n"
      "    }\n"
      "    if (k->id == XM_is_none) return XS_BOOL(o.tag == XT_NULL);\n"
      "    if (k->id == XM_is_some) return XS_BOOL(o.tag != XT_NULL);\n"
      "    if (k->id == XM_unwrap_or) return o.tag != XT_NULL ? o : n ? a[0] : XS_NULL;\n"
      "    switch (o.tag) {\n"
      "    case XT_STR: if (xs_str_method(o, k->id, a, n, &r)) return r; break;\n"
      "    case XT_TUP: if (xs_arr_method(o, k->id, a, n, &r)) return r; break;\n"
      "    case XT_INT: case XT_FLOAT: case XT_BIG: if (xs_num_method(o, k->id, a, n, &r)) return r; break;\n"
      "    case XT_RANGE:\n"
      "        if (k->id == XM_start) return XS_INT(o.r->a);\n"
      "        if (k->id == XM_end) return XS_INT(o.r->b);\n"
      "        if (k->id == XM_contains) return XS_BOOL(n && a[0].tag == XT_INT && xs_rng_has(o.r, a[0].i));\n"
      "        if (k->id == XM_step) return n && a[0].tag == XT_INT ? xs_range(o.r->a, o.r->b, o.r->incl, a[0].i) : XS_INT(o.r->step);\n"
      "        if (k->id == XM_len || k->id == XM_size) return XS_INT(xs_rng_len(o.r));\n"
      "        o = xs_rng_arr(o.r);\n"
      "        if (k->id == XM_collect) return o;\n"
      "        if (xs_arr_method(o, k->id, a, n, &r)) return r;\n"
      "        break;\n"
      "    case XT_RE: if (xs_re_method(o, k->id, a, n, &r)) return r; break;\n"
      "    case XT_SIGNAL: if (xs_sig_method(o, k->id, a, n, &r)) return r; break;\n"
      "    case XT_BOOL: case XT_NULL: case XT_FN: case XT_NAT: case XT_DUR:\n"
      "        if (k->id == XM_is_a && n && a[0].tag == XT_STR) return XS_BOOL(o.tag == XT_BOOL && xs_one(a[0].s, \"bool\", \"Bool\"));\n"
      "        break;\n"
      "    }\n"
      "    if (k->pre && xs_isfn(*k->pre)) {\n"
      "        /* the rest are written in xs; each says which types it's for */\n"
      "        const char *kinds = k->pre[1].s;\n"
      "        char c = o.tag == XT_STR ? 's' : o.tag == XT_ARR || o.tag == XT_TUP ? 'a' : xs_is_num(o) ? 'n' : 0;\n"
      "        if (c && strchr(kinds, c)) goto prelude;\n"
      "    }\n"
      "    return xs_no_method(o, k->s);\n"
      "prelude:;\n"
      "    xs_val s[17], *t = n < 16 ? s : xs_alloc((size_t)(n + 1) * sizeof(xs_val));\n"
      "    const xs_proto *p = k->pre->c->p;\n"
      "    t[0] = o;\n"
      "    if (n) memcpy(t + 1, a, (size_t)n * sizeof(xs_val));\n"
      "    n++;\n"
      "    if (!p->rest && n > p->arity) n = p->arity;\n"
      "    return xs_call(*k->pre, t, n);\n"
      "}\n");
    add_part("core", "XS_A",
      "/* ---- builtin functions ---- */\n"
      "#define XS_A(i) (n > (i) ? a[i] : XS_NULL)\n");
    add_part("core", "XS_FN",
      "#define XS_FN(name) static XS_UNUSED xs_val name(xs_val *a, int n)\n");
    add_part("core", "xs_now",
      "static double xs_now(void) {\n"
      "#if defined(_WIN32)\n"
      "    FILETIME f;\n"
      "    GetSystemTimeAsFileTime(&f);\n"
      "    return (double)(((uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime) - 116444736000000000ULL) / 1e7;\n"
      "#else\n"
      "    struct timespec t;\n"
      "    clock_gettime(CLOCK_REALTIME, &t);\n"
      "    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;\n"
      "#endif\n"
      "}\n");
    add_part("core", "xs_out",
      "static void xs_out(FILE *f, xs_val *a, int n, int own) {\n"
      "    for (int i = 0; i < n; i++) {\n"
      "        char *s = own ? xs_text(a[i]) : xs_show(a[i]);\n"
      "        if (xs_err) return;\n"
      "        if (i) fputc(' ', f);\n"
      "        fputs(s, f);\n"
      "    }\n"
      "}\n");
    add_part("core", "xs_b_println",
      "XS_FN(xs_b_println) { xs_out(stdout, a, n, 1); if (!xs_err) putchar('\\n'); return XS_NULL; }\n");
    add_part("core", "xs_b_print",
      "XS_FN(xs_b_print) { xs_out(stdout, a, n, 1); return XS_NULL; }\n");
    add_part("core", "xs_b_print_no_nl",
      "XS_FN(xs_b_print_no_nl) { xs_out(stdout, a, n, 0); fflush(stdout); return XS_NULL; }\n");
    add_part("core", "xs_b_eprint",
      "XS_FN(xs_b_eprint) { fflush(stdout); xs_out(stderr, a, n, 0); return XS_NULL; }\n");
    add_part("core", "xs_b_eprintln",
      "XS_FN(xs_b_eprintln) { fflush(stdout); xs_out(stderr, a, n, 0); fputc('\\n', stderr); return XS_NULL; }\n");
    add_part("core", "xs_b_pprint",
      "XS_FN(xs_b_pprint) { puts(n ? xs_show(a[0]) : \"null\"); return XS_NULL; }\n");
    add_part("core", "xs_b_clear",
      "XS_FN(xs_b_clear) { (void)a; (void)n; fputs(\"\\033[2J\\033[H\", stdout); fflush(stdout); return XS_NULL; }\n");
    add_part("core", "xs_b_len",
      "XS_FN(xs_b_len) {\n"
      "    xs_val v = XS_A(0);\n"
      "    return XS_INT(v.tag == XT_ARR || v.tag == XT_TUP ? v.a->n : v.tag == XT_MAP || v.tag == XT_MOD ? v.m->len : v.tag == XT_STR ? xs_u8len(v.s)\n"
      "                  : v.tag == XT_RANGE ? (v.r->b - v.r->a + v.r->incl > 0 ? v.r->b - v.r->a + v.r->incl : 0) : 0);\n"
      "}\n");
    add_part("core", "xs_b_str",
      "XS_FN(xs_b_str) { return n ? XS_STR(xs_text(a[0])) : XS_STR(\"\"); }\n");
    add_part("core", "xs_b_repr",
      "XS_FN(xs_b_repr) {\n"
      "    if (!n) return XS_STR(\"\");\n"
      "    if (a[0].tag == XT_MAP && xs_get(a[0].m, \"__type\")) {\n"
      "        xs_val *f = xs_get(a[0].m, \"__repr__\");\n"
      "        if (f && xs_isfn(*f)) { xs_val r = xs_call(*f, a, 1); if (r.tag == XT_STR) return r; }\n"
      "    }\n"
      "    return XS_STR(xs_show(a[0]));\n"
      "}\n");
    add_part("core", "xs_b_int",
      "XS_FN(xs_b_int) {\n"
      "    xs_val v = XS_A(0), r = XS_NULL;\n"
      "    if (!n) return XS_INT(0);\n"
      "    if (xs_bi_is_int(v)) return v;\n"
      "    if (v.tag == XT_BOOL) return XS_INT(v.i);\n"
      "    if (v.tag == XT_FLOAT) {\n"
      "        if (isnan(v.f) || isinf(v.f)) return xs_fail(\"TypeError\", \"int(): can't convert non-finite float\");\n"
      "        return xs_from_double(v.f);\n"
      "    }\n"
      "    if (v.tag != XT_STR) return xs_fail(\"TypeError\", \"int(): cannot convert from this type\");\n"
      "    switch (xs_parse_int(v.s, &r)) {\n"
      "    case 0: return r;\n"
      "    case 1: return xs_fail(\"ValueError\", \"int(): empty string\");\n"
      "    case 2: return xs_fail(\"ValueError\", \"int(): invalid literal: '%s'\", v.s);\n"
      "    default: return xs_fail(\"ValueError\", \"int(): trailing characters in '%s'\", v.s);\n"
      "    }\n"
      "}\n");
    add_part("core", "xs_b_float",
      "XS_FN(xs_b_float) {\n"
      "    xs_val v = XS_A(0);\n"
      "    if (!n) return XS_FLOAT(0.0);\n"
      "    if (xs_is_num(v) || v.tag == XT_BOOL) return XS_FLOAT(xs_d(v));\n"
      "    if (v.tag != XT_STR) return xs_fail(\"TypeError\", \"float(): cannot convert from this type\");\n"
      "    const char *s = v.s;\n"
      "    char *e;\n"
      "    while (*s == ' ' || *s == '\\t') s++;\n"
      "    if (!*s) return xs_fail(\"ValueError\", \"float(): empty string\");\n"
      "    double d = strtod(s, &e);\n"
      "    if (e == s) return xs_fail(\"ValueError\", \"float(): invalid literal: '%s'\", v.s);\n"
      "    while (*e == ' ' || *e == '\\t') e++;\n"
      "    if (*e) return xs_fail(\"ValueError\", \"float(): trailing characters in '%s'\", v.s);\n"
      "    return XS_FLOAT(d);\n"
      "}\n");
    add_part("core", "xs_b_bool",
      "XS_FN(xs_b_bool) { return XS_BOOL(n && xs_truthy(a[0])); }\n");
    add_part("core", "xs_b_type",
      "XS_FN(xs_b_type) { return xs_str(n ? xs_typename(a[0]) : \"null\"); }\n");
    add_part("core", "xs_b_type_of",
      "/* type()'s answer, a built-in one capitalised */\n"
      "XS_FN(xs_b_type_of) {\n"
      "    static const char *const names[][2] = {\n"
      "        {\"null\", \"Null\"}, {\"bool\", \"Bool\"}, {\"int\", \"Int\"}, {\"float\", \"Float\"}, {\"str\", \"Str\"},\n"
      "        {\"char\", \"Char\"}, {\"array\", \"Array\"}, {\"tuple\", \"Tuple\"}, {\"map\", \"Map\"}, {\"fn\", \"Fn\"},\n"
      "        {\"range\", \"Range\"}, {\"duration\", \"Duration\"}, {\"module\", \"Map\"}, {\"re\", \"Re\"}, {\"signal\", \"Signal\"},\n"
      "    };\n"
      "    const char *t = n ? xs_typename(a[0]) : \"null\";\n"
      "    for (size_t k = 0; k < sizeof names / sizeof names[0]; k++)\n"
      "        if (strcmp(t, names[k][0]) == 0) return XS_STR(names[k][1]);\n"
      "    return xs_str(t);\n"
      "}\n");
    add_part("core", "xs_b_range",
      "XS_FN(xs_b_range) {\n"
      "    int64_t v[3] = { 0, 0, 1 };\n"
      "    if (n < 1 || n > 3) return xs_fail(\"TypeError\", \"range() takes 1 to 3 ints, got %d arguments\", n);\n"
      "    for (int k = 0; k < n; k++) {\n"
      "        if (a[k].tag != XT_INT) return xs_fail(\"TypeError\", \"range() expected ints, got %s\", xs_tstr(a[k]));\n"
      "        v[n == 1 ? 1 : k] = a[k].i;\n"
      "    }\n"
      "    if (!v[2]) return xs_fail(\"ValueError\", \"range() step cannot be zero\");\n"
      "    return xs_range(v[0], v[1], 0, v[2]);\n"
      "}\n");
    add_part("core", "xs_b_abs",
      "XS_FN(xs_b_abs) {\n"
      "    xs_val r;\n"
      "    if (!n) return XS_INT(0);\n"
      "    if (a[0].tag == XT_DUR) return XS_DUR(a[0].i < 0 ? -a[0].i : a[0].i);\n"
      "    if (!xs_is_num(a[0])) return xs_fail(\"TypeError\", \"abs() expected a number, got %s\", xs_tstr(a[0]));\n"
      "    xs_num_method(a[0], XM_abs, a, 0, &r);\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_minmax",
      "static xs_val xs_minmax(xs_val *a, int n, int sign) {\n"
      "    if (n == 1 && a[0].tag == XT_ARR) { n = a[0].a->n; a = a[0].a->v; }\n"
      "    if (!n) return XS_NULL;\n"
      "    xs_val m = a[0];\n"
      "    for (int i = 1; i < n; i++) if (xs_cmp(a[i], m) * sign > 0) m = a[i];\n"
      "    return m;\n"
      "}\n");
    add_part("core", "xs_b_min",
      "XS_FN(xs_b_min) { return xs_minmax(a, n, -1); }\n");
    add_part("core", "xs_b_max",
      "XS_FN(xs_b_max) { return xs_minmax(a, n, 1); }\n");
    add_part("core", "xs_numarg",
      "/* a number for the math functions; anything else is an error */\n"
      "static int xs_numarg(xs_val *a, int n, int k, const char *fn, double *out) {\n"
      "    if (k < n && xs_is_num(a[k])) { *out = xs_d(a[k]); return 1; }\n"
      "    xs_fail(\"TypeError\", \"%s() expected a number, got %s\", fn, k < n ? xs_tstr(a[k]) : \"nothing\");\n"
      "    return 0;\n"
      "}\n");
    add_part("core", "XS_MATH1",
      "#define XS_MATH1(name, fn) XS_FN(xs_b_##name) { double x; return xs_numarg(a, n, 0, #name, &x) ? XS_FLOAT(fn(x)) : XS_NULL; }\n");
    add_part("core", "xs_b_sqrt",
      "XS_MATH1(sqrt, sqrt)\n");
    add_part("core", "xs_b_sin",
      "XS_MATH1(sin, sin)\n");
    add_part("core", "xs_b_cos",
      "XS_MATH1(cos, cos)\n");
    add_part("core", "xs_b_tan",
      "XS_MATH1(tan, tan)\n");
    add_part("core", "xs_b_pow",
      "XS_FN(xs_b_pow) {\n"
      "    double x, y;\n"
      "    return xs_numarg(a, n, 0, \"pow\", &x) && xs_numarg(a, n, 1, \"pow\", &y) ? XS_FLOAT(pow(x, y)) : XS_NULL;\n"
      "}\n");
    add_part("core", "xs_b_log",
      "XS_FN(xs_b_log) {\n"
      "    double x, b;\n"
      "    if (!xs_numarg(a, n, 0, \"log\", &x)) return XS_NULL;\n"
      "    if (n < 2) return XS_FLOAT(log(x));\n"
      "    return xs_numarg(a, n, 1, \"log\", &b) ? XS_FLOAT(log(x) / log(b)) : XS_NULL;\n"
      "}\n");
    add_part("core", "xs_whole",
      "static xs_val xs_whole(xs_val *a, int n, int id, const char *name) {\n"
      "    xs_val r;\n"
      "    if (!n) return XS_INT(0);\n"
      "    if (!xs_is_num(a[0])) return xs_fail(\"TypeError\", \"%s(): expected a number\", name);\n"
      "    xs_num_method(a[0], id, a + 1, n - 1, &r);\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_b_floor",
      "XS_FN(xs_b_floor) { return xs_whole(a, n, XM_floor, \"floor\"); }\n");
    add_part("core", "xs_b_ceil",
      "XS_FN(xs_b_ceil) { return xs_whole(a, n, XM_ceil, \"ceil\"); }\n");
    add_part("core", "xs_b_round",
      "XS_FN(xs_b_round) { return xs_whole(a, n, XM_round, \"round\"); }\n");
    add_part("core", "xs_b_assert",
      "XS_FN(xs_b_assert) {\n"
      "    if (n && xs_truthy(a[0])) return XS_NULL;\n"
      "    return xs_fail(\"AssertionError\", \"%s\", n > 1 && a[1].tag == XT_STR ? a[1].s : \"assertion failed\");\n"
      "}\n");
    add_part("core", "xs_b_assert_eq",
      "XS_FN(xs_b_assert_eq) {\n"
      "    if (n < 2) { fprintf(stderr, \"xs: assert_eq requires 2 arguments\\n\"); exit(1); }\n"
      "    if (xs_eq(a[0], a[1])) return XS_NULL;\n"
      "    if (n == 2 && (a[0].tag == XT_FLOAT || a[1].tag == XT_FLOAT) && (a[0].tag == XT_FLOAT || a[0].tag == XT_INT) &&\n"
      "        (a[1].tag == XT_FLOAT || a[1].tag == XT_INT)) {\n"
      "        double x = xs_d(a[0]), y = xs_d(a[1]);\n"
      "        if (x == x && y == y && fabs(x - y) <= 1e-9 + 1e-9 * (fabs(x) > fabs(y) ? fabs(x) : fabs(y))) return XS_NULL;\n"
      "    }\n"
      "    const char *m = n > 2 && a[2].tag == XT_STR ? a[2].s : \"\";\n"
      "    return xs_fail(\"AssertionError\", \"assertion failed: assert_eq(%s, %s)%s%s\", xs_show(a[0]), xs_show(a[1]), m[0] ? \": \" : \"\", m);\n"
      "}\n");
    add_part("core", "xs_quit",
      "static xs_val xs_quit(const char *what, const char *msg) {\n"
      "    fflush(stdout);\n"
      "    fprintf(stderr, \"xs: %s%s\\n\", what, msg);\n"
      "    exit(1);\n"
      "    return XS_NULL;\n"
      "}\n");
    add_part("core", "xs_b_panic",
      "XS_FN(xs_b_panic) { return xs_quit(\"panic: \", n && a[0].tag == XT_STR ? a[0].s : \"panic\"); }\n");
    add_part("core", "xs_b_todo",
      "XS_FN(xs_b_todo) { return xs_quit(\"TODO: \", n && a[0].tag == XT_STR ? a[0].s : \"not yet implemented\"); }\n");
    add_part("core", "xs_b_unreachable",
      "XS_FN(xs_b_unreachable) { (void)a; (void)n; return xs_quit(\"Reached unreachable code\", \"\"); }\n");
    add_part("core", "xs_b_exit",
      "XS_FN(xs_b_exit) { exit(n && a[0].tag == XT_INT ? (int)a[0].i : 0); return XS_NULL; }\n");
    add_part("core", "xs_readline",
      "static char *xs_readline(FILE *f) {\n"
      "    xs_sb b = {0};\n"
      "    int c, any = 0;\n"
      "    while ((c = fgetc(f)) != EOF) { any = 1; if (c == '\\n') break; xs_sbc(&b, (char)c); }\n"
      "    if (!any) return NULL;\n"
      "    if (b.n && b.s[b.n - 1] == '\\r') b.s[--b.n] = 0;\n"
      "    return xs_sbz(&b);\n"
      "}\n");
    add_part("core", "xs_b_input",
      "XS_FN(xs_b_input) {\n"
      "    if (n && a[0].tag == XT_STR) fputs(a[0].s, stdout);\n"
      "    fflush(stdout);\n"
      "    char *s = xs_readline(stdin);\n"
      "    return s ? XS_STR(s) : XS_NULL;\n"
      "}\n");
    add_part("core", "xs_b_contains",
      "XS_FN(xs_b_contains) {\n"
      "    xs_val c = XS_A(0), x = XS_A(1);\n"
      "    if (n < 2) return XS_BOOL(0);\n"
      "    if (c.tag == XT_MAP) return XS_BOOL(x.tag == XT_STR && xs_get(c.m, x.s));\n"
      "    return XS_BOOL((c.tag == XT_ARR || c.tag == XT_TUP || c.tag == XT_STR) && xs_in(x, c));\n"
      "}\n");
    add_part("core", "xs_seq",
      "static int xs_seq(xs_val *a, int n) { return n > 0 && (a[0].tag == XT_ARR || a[0].tag == XT_TUP); }\n");
    add_part("core", "xs_not_seq",
      "static xs_val xs_not_seq(xs_val *a, int n, const char *fn) {\n"
      "    return xs_fail(\"TypeError\", \"%s() expected an array, got %s\", fn, n ? xs_tstr(a[0]) : \"nothing\");\n"
      "}\n");
    add_part("core", "xs_msort",
      "/* stable; f(a, b) below 0 (or true) puts a first */\n"
      "static void xs_msort(xs_val *v, int n, xs_val f) {\n"
      "    if (n < 2) return;\n"
      "    int h = n / 2, x = 0, y = h, k = 0;\n"
      "    xs_msort(v, h, f);\n"
      "    xs_msort(v + h, n - h, f);\n"
      "    xs_val *t = xs_realloc(NULL, (size_t)n * sizeof *t);\n"
      "    while (x < h && y < n) {\n"
      "        xs_val c = xs_err ? XS_NULL : xs_cb(f, (xs_val[]){v[y], v[x]}, 2);\n"
      "        int less = c.tag == XT_INT ? c.i < 0 : c.tag == XT_FLOAT ? c.f < 0 : c.tag == XT_BOOL ? (int)c.i : 0;\n"
      "        t[k++] = less ? v[y++] : v[x++];\n"
      "    }\n"
      "    while (x < h) t[k++] = v[x++];\n"
      "    while (y < n) t[k++] = v[y++];\n"
      "    memcpy(v, t, (size_t)n * sizeof *t);\n"
      "    free(t);\n"
      "}\n");
    add_part("core", "xs_b_sorted",
      "XS_FN(xs_b_sorted) {\n"
      "    xs_val r;\n"
      "    if (n && (a[0].tag == XT_STR || a[0].tag == XT_CHAR)) xs_str_method(a[0], XM_chars, a, 0, &r);\n"
      "    else if (xs_seq(a, n)) r = xs_arr_of(XT_ARR, a[0].a->v, a[0].a->n);\n"
      "    else return xs_not_seq(a, n, \"sorted\");\n"
      "    if (n > 1 && xs_callable(a[1])) xs_msort(r.a->v, r.a->n, a[1]);\n"
      "    else xs_sort(r.a, XS_NULL);\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_b_reversed",
      "XS_FN(xs_b_reversed) { xs_val r = xs_arr_new(0); if (xs_seq(a, n)) for (int i = a[0].a->n - 1; i >= 0; i--) xs_push(r.a, a[0].a->v[i]); return r; }\n");
    add_part("core", "xs_b_enumerate",
      "XS_FN(xs_b_enumerate) {\n"
      "    if (!xs_seq(a, n)) return xs_not_seq(a, n, \"enumerate\");\n"
      "    int64_t s = xs_argi(a, n, 1, 0);\n"
      "    xs_val r = xs_arr_new(a[0].a->n);\n"
      "    for (int i = 0; i < a[0].a->n; i++) xs_push(r.a, xs_pair(XS_INT(s + i), a[0].a->v[i]));\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_b_zip",
      "XS_FN(xs_b_zip) {\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    if (n > 1 && xs_seq(a, n) && xs_seq(a + 1, 1))\n"
      "        for (int i = 0; i < a[0].a->n && i < a[1].a->n; i++) xs_push(r.a, xs_pair(a[0].a->v[i], a[1].a->v[i]));\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_b_sum",
      "XS_FN(xs_b_sum) { return xs_seq(a, n) ? xs_fold(a[0].a->v, a[0].a->n, 0, \"sum()\") : xs_not_seq(a, n, \"sum\"); }\n");
    add_part("core", "xs_fn_seq",
      "/* map(xs, f) and map(f, xs); 0 after an error */\n"
      "static int xs_fn_seq(xs_val *a, int n, const char *fn, xs_val *f, xs_val *c) {\n"
      "    if (n < 2) { xs_fail(\"TypeError\", \"%s() takes an array and a function\", fn); return 0; }\n"
      "    int k = xs_callable(a[0]) && !xs_callable(a[1]);\n"
      "    *c = a[k]; *f = a[1 - k];\n"
      "    if (c->tag != XT_ARR && c->tag != XT_TUP) { xs_fail(\"TypeError\", \"%s() expected an array, got %s\", fn, xs_tstr(*c)); return 0; }\n"
      "    if (!xs_callable(*f) && f->tag != XT_MAP) { xs_fail(\"TypeError\", \"%s() expected a function, got %s\", fn, xs_tstr(*f)); return 0; }\n"
      "    return 1;\n"
      "}\n");
    add_part("core", "xs_b_map",
      "XS_FN(xs_b_map) { xs_val f, c, r; if (!n) return xs_map_new(); return xs_fn_seq(a, n, \"map\", &f, &c) && xs_arr_method(c, XM_map, &f, 1, &r) ? r : XS_NULL; }\n");
    add_part("core", "xs_b_filter",
      "XS_FN(xs_b_filter) { xs_val f, c, r; return xs_fn_seq(a, n, \"filter\", &f, &c) && xs_arr_method(c, XM_filter, &f, 1, &r) ? r : XS_NULL; }\n");
    add_part("core", "xs_b_reduce",
      "XS_FN(xs_b_reduce) {\n"
      "    xs_val f, c;\n"
      "    if (!xs_fn_seq(a, n, \"reduce\", &f, &c)) return XS_NULL;\n"
      "    xs_arr *s = c.a;\n"
      "    xs_val acc = n > 2 ? a[2] : s->n ? s->v[0] : XS_NULL;\n"
      "    for (int i = n > 2 ? 0 : 1; i < s->n && !xs_err; i++) acc = xs_cb(f, (xs_val[]){acc, s->v[i]}, 2);\n"
      "    return acc;\n"
      "}\n");
    add_part("core", "xs_map_list",
      "/* these three go by where the keys landed, not when they were added */\n"
      "static xs_val xs_map_list(xs_val *a, int n, int what) {\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    if (n && xs_is_map(a[0]))\n"
      "        for (int i = 0; i < a[0].m->cap; i++)\n"
      "            if (a[0].m->k[i]) {\n"
      "                xs_val k = XS_STR(a[0].m->k[i]);\n"
      "                xs_push(r.a, what == 0 ? k : what == 1 ? a[0].m->v[i] : xs_pair(k, a[0].m->v[i]));\n"
      "            }\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_b_keys",
      "XS_FN(xs_b_keys) { return xs_map_list(a, n, 0); }\n");
    add_part("core", "xs_b_values",
      "XS_FN(xs_b_values) { return xs_map_list(a, n, 1); }\n");
    add_part("core", "xs_b_entries",
      "XS_FN(xs_b_entries) { return xs_map_list(a, n, 2); }\n");
    add_part("core", "xs_b_chars",
      "XS_FN(xs_b_chars) { return n && a[0].tag == XT_STR ? xs_split(a[0].s, \"\") : xs_arr_new(0); }\n");
    add_part("core", "xs_b_flatten",
      "XS_FN(xs_b_flatten) { xs_val r = xs_arr_new(0); if (n && a[0].tag == XT_ARR) xs_arr_method(a[0], XM_flat, a, 0, &r); return r; }\n");
    add_part("core", "xs_b_is_null",
      "XS_FN(xs_b_is_null) { return XS_BOOL(n && a[0].tag == XT_NULL); }\n");
    add_part("core", "xs_b_copy",
      "XS_FN(xs_b_copy) { return n ? xs_copy(a[0]) : XS_NULL; }\n");
    add_part("core", "xs_b_Ok",
      "XS_FN(xs_b_Ok) { return xs_mkres(\"Ok\", XS_A(0)); }\n");
    add_part("core", "xs_b_Err",
      "XS_FN(xs_b_Err) { return xs_mkres(\"Err\", XS_A(0)); }\n");
    add_part("core", "xs_b_Some",
      "XS_FN(xs_b_Some) { return xs_mkres(\"Some\", XS_A(0)); }\n");
    add_part("core", "xs_b_None",
      "XS_FN(xs_b_None) { (void)a; (void)n; return XS_NULL; }\n");
    add_part("core", "xs_b___xs_try_is_err",
      "XS_FN(xs_b___xs_try_is_err) { return XS_BOOL(n && xs_res_is_err(a[0])); }\n");
    add_part("core", "xs_b___xs_try_unwrap",
      "XS_FN(xs_b___xs_try_unwrap) { return n ? xs_res_unwrap(a[0]) : XS_NULL; }\n");
    add_part("core", "xs_b_vec",
      "XS_FN(xs_b_vec) { return xs_arr_of(XT_ARR, a, n); }\n");
    add_part("core", "xs_b_is_int",
      "XS_FN(xs_b_is_int) { return XS_BOOL(n && xs_bi_is_int(a[0])); }\n");
    add_part("core", "xs_b_is_float",
      "XS_FN(xs_b_is_float) { return XS_BOOL(n && a[0].tag == XT_FLOAT); }\n");
    add_part("core", "xs_b_is_str",
      "XS_FN(xs_b_is_str) { return XS_BOOL(n && a[0].tag == XT_STR); }\n");
    add_part("core", "xs_b_is_bool",
      "XS_FN(xs_b_is_bool) { return XS_BOOL(n && a[0].tag == XT_BOOL); }\n");
    add_part("core", "xs_b_is_array",
      "XS_FN(xs_b_is_array) { return XS_BOOL(n && a[0].tag == XT_ARR); }\n");
    add_part("core", "xs_b_is_fn",
      "XS_FN(xs_b_is_fn) { return XS_BOOL(n && xs_isfn(a[0])); }\n");
    add_part("core", "xs_b_is_pure",
      "XS_FN(xs_b_is_pure) { return XS_BOOL(n && a[0].tag == XT_FN && a[0].c->p->pure); }\n");
    add_part("core", "xs_b_chr",
      "XS_FN(xs_b_chr) {\n"
      "    static const unsigned char lead[] = { 0, 0, 0xC0, 0xE0, 0xF0 };\n"
      "    if (!n || a[0].tag != XT_INT || a[0].i < 0 || a[0].i > 0x10FFFF)\n"
      "        return xs_fail(n && a[0].tag == XT_INT ? \"ValueError\" : \"TypeError\",\n"
      "                       \"chr() expected a code point from 0 to 0x10FFFF, got %s\", n ? xs_tstr(a[0]) : \"nothing\");\n"
      "    unsigned c = (unsigned)a[0].i;\n"
      "    char b[4];\n"
      "    int k = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;\n"
      "    for (int i = k - 1; i > 0; i--, c >>= 6) b[i] = (char)(0x80 | (c & 0x3F));\n"
      "    b[0] = (char)(lead[k] | c);\n"
      "    return xs_strn(b, (size_t)k);\n"
      "}\n");
    add_part("core", "xs_b_char",
      "/* char(n) is chr(n); char(s) the first character of s */\n"
      "XS_FN(xs_b_char) {\n"
      "    int cp;\n"
      "    if (n && (a[0].tag == XT_STR || a[0].tag == XT_CHAR) && a[0].s[0]) return xs_strn(a[0].s, (size_t)xs_u8(a[0].s, &cp));\n"
      "    return xs_b_chr(a, n);\n"
      "}\n");
    add_part("core", "xs_b_ord",
      "XS_FN(xs_b_ord) {\n"
      "    int cp;\n"
      "    if (!n || (a[0].tag != XT_STR && a[0].tag != XT_CHAR) || !a[0].s[0])\n"
      "        return xs_fail(\"TypeError\", \"ord() expected a character, got %s\",\n"
      "                       !n ? \"nothing\" : a[0].tag == XT_STR ? \"an empty string\" : xs_tstr(a[0]));\n"
      "    xs_u8(a[0].s, &cp);\n"
      "    return XS_INT(cp);\n"
      "}\n");
    add_part("core", "xs_b_bytes",
      "XS_FN(xs_b_bytes) { xs_val r; return n && a[0].tag == XT_STR && xs_str_method(a[0], XM_bytes, a, 0, &r) ? r : xs_arr_new(0); }\n");
    add_part("core", "xs_b___xs_b2s",
      "/* bytes back to a string, for the methods written in xs */\n"
      "XS_FN(xs_b___xs_b2s) {\n"
      "    xs_sb b = {0};\n"
      "    if (xs_seq(a, n)) for (int i = 0; i < a[0].a->n; i++) xs_sbc(&b, (char)a[0].a->v[i].i);\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("core", "xs_b___xs_bits2f",
      "XS_FN(xs_b___xs_bits2f) { union { int64_t i; double f; } u = { .i = n ? a[0].i : 0 }; return XS_FLOAT(u.f); }\n");
    add_part("core", "xs_b___xs_f2bits",
      "XS_FN(xs_b___xs_f2bits) { union { double f; int64_t i; } u = { .f = n ? xs_d(a[0]) : 0.0 }; return XS_INT(u.i); }\n");
    add_part("core", "xs_b___array_repeat",
      "XS_FN(xs_b___array_repeat) {\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    if (n < 2) return r;\n"
      "    if (a[1].tag != XT_INT || a[1].i < 0) return xs_fail(\"TypeError\", \"array repeat count must be a non-negative int\");\n"
      "    for (int64_t i = 0; i < a[1].i; i++) xs_push(r.a, a[0]);\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_b___super_of",
      "/* super: the methods of the base the calling method's class names */\n"
      "XS_FN(xs_b___super_of) {\n"
      "    if (n < 2 || a[0].tag != XT_MAP) return XS_NULL;\n"
      "    xs_val *b = &a[1], *m;\n"
      "    if (b->tag != XT_ARR) b = xs_get(a[0].m, \"__bases\");\n"
      "    if (!b || b->tag != XT_ARR || !b->a->n || !xs_is_map(b->a->v[0])) return XS_NULL;\n"
      "    xs_val s = xs_map_new();\n"
      "    m = xs_get(b->a->v[0].m, \"__methods\");\n"
      "    s.m->proto = m && m->tag == XT_MAP ? m->m : NULL;\n"
      "    xs_set(s.m, \"__self\", a[0]);\n"
      "    return s;\n"
      "}\n");
    add_part("core", "xs_b___xs_call_with_array",
      "XS_FN(xs_b___xs_call_with_array) { return n < 2 ? XS_NULL : xs_seq(a + 1, 1) ? xs_call(a[0], a[1].a->v, a[1].a->n) : xs_call(a[0], NULL, 0); }\n");
    add_part("core", "xs_b___xs_eff_arg",
      "XS_FN(xs_b___xs_eff_arg) {\n"
      "    int64_t i = n > 1 ? a[1].i : 0;\n"
      "    xs_val *all = n && a[0].tag == XT_MAP ? xs_get(a[0].m, \"__eff_args\") : NULL;\n"
      "    if (!all) return i == 0 ? XS_A(0) : XS_NULL;\n"
      "    return i < all->a->n ? all->a->v[i] : XS_NULL;\n"
      "}\n");
    add_part("core", "xs_dynkey",
      "static xs_key *xs_dynkey(const char *s);\n");
    add_part("core", "xs_b___xs_method_kw",
      "/* obj.name(a, b: 2) as (obj, \"name\", [a], [\"b\", 2]) */\n"
      "XS_FN(xs_b___xs_method_kw) {\n"
      "    if (n < 4) return XS_NULL;\n"
      "    xs_val o = a[0], *pos = a[2].a->v, *kw = a[3].a->v;\n"
      "    int np = a[2].a->n, nkw = a[3].a->n / 2;\n"
      "    xs_val *f = xs_is_map(o) ? xs_find_method(o, a[1].s, xs_hash(a[1].s)) : NULL;\n"
      "    if (!f || (!xs_callable(*f) && !(f->tag == XT_MAP && xs_get(f->m, \"__fields\"))))\n"
      "        return xs_mcall(o, xs_dynkey(a[1].s), pos, np);\n"
      "    if (f->tag == XT_MAP && xs_get(f->m, \"__fields\")) return xs_construct_kw(*f, pos, np, kw, nkw);\n"
      "    int plain = o.tag == XT_MOD || (!o.m->proto && !xs_get(o.m, \"__type\") && !xs_get(o.m, \"__self\"));\n"
      "    xs_val *in = f->tag == XT_MAP ? xs_get(f->m, \"_wrap_fn\") : f, *me = xs_get(o.m, \"__self\");\n"
      "    const xs_proto *p = in && in->tag == XT_FN ? in->c->p : NULL;\n"
      "    int self = !plain && (!p || p->self), na = np;\n"
      "    uint64_t given = 0;\n"
      "    xs_val *v = pos;\n"
      "    if (p) { v = xs_bind(p, self, pos, np, kw, nkw, &na, &given); given |= 1ULL << 61; }\n"
      "    if (self) {\n"
      "        xs_val *t = xs_alloc((size_t)(na + 1) * sizeof *t);\n"
      "        if (na) memcpy(t + 1, v, (size_t)na * sizeof *t);\n"
      "        t[0] = me ? *me : o;\n"
      "        v = t; na++;\n"
      "        if (given) given = (given << 1) | 1;\n"
      "    }\n"
      "    return xs_call_given(*f, v, na, given ? given | (1ULL << 63) : (uint64_t)na);\n"
      "}\n");
    add_part("core", "xs_b___xs_close",
      "/* what ends a `with` */\n"
      "XS_FN(xs_b___xs_close) {\n"
      "    xs_val *f = n && xs_is_map(a[0]) ? xs_find_method(a[0], \"close\", xs_hash(\"close\")) : NULL;\n"
      "    if (!f) {\n"
      "        if (n && xs_is_chan(a[0])) return xs_mcall(a[0], xs_dynkey(\"close\"), NULL, 0);\n"
      "        return XS_NULL;\n"
      "    }\n"
      "    xs_val e = xs_arr_new(0);\n"
      "    return xs_b___xs_method_kw((xs_val[]){a[0], XS_STR(\"close\"), e, e}, 4);\n"
      "}\n");
    add_part("core", "xs_wrap",
      "/* ---- decorators that stand in front of a function ---- */\n"
      "static xs_val xs_wrap(const char *kind, xs_val f, const char *name) {\n"
      "    xs_val m = xs_map_new();\n"
      "    xs_set(m.m, \"_wrap_kind\", XS_STR(kind));\n"
      "    xs_set(m.m, \"_wrap_fn\", f);\n"
      "    if (name) xs_set(m.m, \"_wrap_name\", XS_STR(name));\n"
      "    return m;\n"
      "}\n");
    add_part("core", "xs_wrap_pure",
      "static xs_val xs_wrap_pure(const char *kind, xs_val *a, int n) {\n"
      "    const char *name = n > 1 && a[n - 1].tag == XT_STR ? a[n - 1].s : NULL;\n"
      "    if (!n) return XS_NULL;\n"
      "    if (a[0].tag != XT_FN || !a[0].c->p->pure)\n"
      "        return xs_fail(\"PurityError\", \"@%s requires a pure function; got impure '%s'\", kind, name ? name : \"<anonymous>\");\n"
      "    return xs_wrap(kind, a[0], name);\n"
      "}\n");
    add_part("core", "xs_b___wrap_memoize",
      "XS_FN(xs_b___wrap_memoize) { xs_val m = xs_wrap_pure(\"memoize\", a, n); if (m.tag == XT_MAP) xs_set(m.m, \"_wrap_cache\", xs_map_new()); return m; }\n");
    add_part("core", "xs_b___wrap_retry",
      "XS_FN(xs_b___wrap_retry) {\n"
      "    xs_val m = xs_wrap_pure(\"retry\", a, n);\n"
      "    int64_t k = n > 1 && a[1].tag == XT_INT ? a[1].i : 3;\n"
      "    if (m.tag == XT_MAP) xs_set(m.m, \"_wrap_n\", XS_INT(k < 1 ? 1 : k));\n"
      "    return m;\n"
      "}\n");
    add_part("core", "xs_b___wrap_trace",
      "XS_FN(xs_b___wrap_trace) { return n ? xs_wrap(\"trace\", a[0], n > 1 && a[1].tag == XT_STR ? a[1].s : NULL) : XS_NULL; }\n");
    add_part("core", "xs_b___wrap_timed",
      "XS_FN(xs_b___wrap_timed) { return n ? xs_wrap(\"timed\", a[0], n > 1 && a[1].tag == XT_STR ? a[1].s : NULL) : XS_NULL; }\n");
    add_part("core", "xs_promise_settle",
      "static void xs_promise_settle(int64_t id, int reject, xs_val v);\n");
    add_part("core", "xs_wrapped",
      "static xs_val xs_wrapped(xs_map *w, xs_val *a, int n) {\n"
      "    const char *kind = xs_sget(w, \"_wrap_kind\"), *name = xs_sget(w, \"_wrap_name\");\n"
      "    xs_val *f = xs_get(w, \"_wrap_fn\"), r;\n"
      "    if (!kind) return XS_NULL;\n"
      "    if (!strncmp(kind, \"promise_\", 8)) {\n"
      "        xs_val *id = xs_get(w, \"_promise\");\n"
      "        if (id) xs_promise_settle(id->i, !strcmp(kind, \"promise_reject\"), XS_A(0));\n"
      "        return XS_NULL;\n"
      "    }\n"
      "    if (!f) return XS_NULL;\n"
      "    if (!name) name = \"fn\";\n"
      "    if (!strcmp(kind, \"memoize\")) {\n"
      "        xs_map *cache = xs_get(w, \"_wrap_cache\")->m;\n"
      "        xs_sb b = {0};\n"
      "        for (int i = 0; i < n; i++) { if (i) xs_sbc(&b, '|'); xs_sbs(&b, xs_show(a[i])); }\n"
      "        char *k = xs_sbz(&b);\n"
      "        xs_val *hit = xs_get(cache, k);\n"
      "        if (hit) return *hit;\n"
      "        r = xs_call(*f, a, n);\n"
      "        if (!xs_err) xs_set(cache, k, r);\n"
      "        return r;\n"
      "    }\n"
      "    if (!strcmp(kind, \"retry\")) {\n"
      "        for (int64_t k = xs_get(w, \"_wrap_n\")->i;; k--) {\n"
      "            r = xs_call(*f, a, n);\n"
      "            if (xs_err != 1 || k <= 1) return r;\n"
      "            xs_catch();\n"
      "        }\n"
      "    }\n"
      "    fflush(stdout);\n"
      "    if (!strcmp(kind, \"trace\")) {\n"
      "        fprintf(stderr, \"[trace] -> %s(\", name);\n"
      "        for (int i = 0; i < n; i++) fprintf(stderr, \"%s%s\", i ? \", \" : \"\", xs_show(a[i]));\n"
      "        fprintf(stderr, \")\\n\");\n"
      "        r = xs_call(*f, a, n);\n"
      "        fprintf(stderr, \"[trace] <- %s = %s\\n\", name, xs_show(r));\n"
      "        return r;\n"
      "    }\n"
      "    double t0 = xs_now();\n"
      "    r = xs_call(*f, a, n);\n"
      "    fprintf(stderr, \"[timed] %s: %.3f ms\\n\", name, (xs_now() - t0) * 1000.0);\n"
      "    return r;\n"
      "}\n");
    add_part("core", "xs_radix",
      "/* ---- format specs ---- */\n"
      "static char *xs_radix(xs_val v, int base) {\n"
      "    /* digits of v's magnitude, '-' in front; v is an int of any size */\n"
      "    xs_sb b = {0};\n"
      "    int neg = xs_lt(v, XS_INT(0)).i != 0;\n"
      "    if (neg) v = xs_neg(v);\n"
      "    do {\n"
      "        xs_val d = xs_mod(v, XS_INT(base));\n"
      "        xs_sbc(&b, \"0123456789abcdef\"[d.i]);\n"
      "        v = xs_fdiv(v, XS_INT(base));\n"
      "    } while (xs_truthy_slow(v) && !(v.tag == XT_INT && v.i == 0));\n"
      "    if (neg) xs_sbc(&b, '-');\n"
      "    for (size_t i = 0, j = b.n - 1; i < j; i++, j--) { char t = b.s[i]; b.s[i] = b.s[j]; b.s[j] = t; }\n"
      "    return xs_sbz(&b);\n"
      "}\n");
    add_part("core", "xs_b___xs_fmt",
      "XS_FN(xs_b___xs_fmt) {\n"
      "    if (!n) return XS_STR(\"\");\n"
      "    xs_val v = a[0];\n"
      "    const char *p = n > 1 && a[1].tag == XT_STR ? a[1].s : \"\";\n"
      "    char align = 0, fill = ' ', sign = 0, type = 0;\n"
      "    int alt = 0, zero = 0, width = 0, prec = -1, pct = 0, comma = 0;\n"
      "    if (p[0] && p[1] && strchr(\"<>^\", p[1])) { fill = p[0]; align = p[1]; p += 2; }\n"
      "    else if (p[0] && strchr(\"<>^\", p[0])) align = *p++;\n"
      "    if (*p && strchr(\"+- \", *p)) sign = *p++;\n"
      "    if (*p == '#') { alt = 1; p++; }\n"
      "    if (*p == '0' && !align) { zero = 1; fill = '0'; align = '>'; p++; }\n"
      "    while (*p >= '0' && *p <= '9') width = width * 10 + (*p++ - '0');\n"
      "    if (*p == ',') { comma = 1; p++; }\n"
      "    if (*p == '.') for (p++, prec = 0; *p >= '0' && *p <= '9'; p++) prec = prec * 10 + (*p - '0');\n"
      "    if (*p == '%') { pct = 1; type = 'f'; if (prec < 0) prec = 2; } else if (*p) type = *p;\n"
      "    xs_sb b = {0};\n"
      "    int radix = type && strchr(\"xXbo\", type), isn = v.tag == XT_INT || v.tag == XT_FLOAT;\n"
      "    double d = isn ? xs_d(v) : 0.0;\n"
      "    if (radix) {\n"
      "        char *s;\n"
      "        int special = 0;\n"
      "        xs_val w = v.tag == XT_FLOAT && (isnan(v.f) || isinf(v.f)) ? XS_NULL : v.tag == XT_FLOAT ? xs_from_double(v.f) : xs_bi_is_int(v) ? v : XS_INT(0);\n"
      "        int base = type == 'b' ? 2 : type == 'o' ? 8 : 16;\n"
      "        if (w.tag == XT_NULL) { s = xs_sdup(isnan(v.f) ? \"nan\" : v.f < 0 ? \"-inf\" : \"inf\"); special = 1; }\n"
      "        else if (w.tag == XT_INT && w.i < 0 && type != 'b') {\n"
      "            char t[32];\n"
      "            snprintf(t, sizeof t, type == 'o' ? \"%llo\" : \"%llx\", (unsigned long long)w.i);\n"
      "            s = xs_sdup(t);\n"
      "        } else s = xs_radix(w, base);\n"
      "        if (type == 'X') for (char *q = s; *q; q++) *q = (char)toupper((unsigned char)*q);\n"
      "        if (alt && !special) {\n"
      "            if (*s == '-') { xs_sbc(&b, '-'); s++; }\n"
      "            xs_sbc(&b, '0'); xs_sbc(&b, type);\n"
      "        }\n"
      "        xs_sbs(&b, s);\n"
      "    } else if (type && strchr(\"eEgG\", type)) {\n"
      "        char f[8], t[512];\n"
      "        snprintf(f, sizeof f, alt ? \"%%#.*%c\" : \"%%.*%c\", type);\n"
      "        snprintf(t, sizeof t, f, prec >= 0 ? prec : 6, d);\n"
      "        xs_sbs(&b, t);\n"
      "    } else if (type == 'd' && isn) xs_sbs(&b, xs_show(v.tag == XT_INT ? v : xs_from_double(v.f)));\n"
      "    else if (type == 'f' || type == 'F' || (!type && prec >= 0 && isn)) {\n"
      "        if (pct) d *= 100.0;\n"
      "        int need = snprintf(NULL, 0, \"%.*f\", prec >= 0 ? prec : 6, d);\n"
      "        char *t = xs_alloc((size_t)need + 1);\n"
      "        snprintf(t, (size_t)need + 1, \"%.*f\", prec >= 0 ? prec : 6, d);\n"
      "        xs_sbs(&b, t);\n"
      "        if (pct) xs_sbc(&b, '%');\n"
      "    } else {\n"
      "        char *t = xs_text(v);\n"
      "        xs_sbn(&b, t, prec >= 0 && strlen(t) > (size_t)prec ? (size_t)prec : strlen(t));\n"
      "    }\n"
      "    char *s = xs_sbz(&b);\n"
      "    if (comma) {\n"
      "        int neg = *s == '-', il = (int)strcspn(s + neg, \".\");\n"
      "        for (int i = 0; s[i]; i++) {\n"
      "            int k = i - neg;\n"
      "            if (k > 0 && k < il && (il - k) % 3 == 0) xs_sbc(&b, ',');\n"
      "            xs_sbc(&b, s[i]);\n"
      "        }\n"
      "        s = xs_sbz(&b);\n"
      "    }\n"
      "    int num = !type || strchr(\"dfeEgGxXbo\", type) || isn;\n"
      "    if ((sign == '+' || sign == ' ') && num && *s && *s != '-') { xs_sbc(&b, sign); xs_sbs(&b, s); s = xs_sbz(&b); }\n"
      "    int l = (int)strlen(s), pad = width - l, left = align == '<' ? 0 : align == '^' ? pad / 2 : pad;\n"
      "    if (pad <= 0) return XS_STR(s);\n"
      "    if (zero && num) {\n"
      "        int pre = *s && strchr(\"-+ \", *s) ? 1 : 0;\n"
      "        if (alt && radix && s[pre] == '0' && s[pre + 1] && strchr(\"xXbo\", s[pre + 1])) pre += 2;\n"
      "        xs_sbn(&b, s, (size_t)pre);\n"
      "        s += pre;\n"
      "    }\n"
      "    for (int i = 0; i < left; i++) xs_sbc(&b, zero && num ? '0' : fill);\n"
      "    xs_sbs(&b, s);\n"
      "    for (int i = left; i < pad; i++) xs_sbc(&b, fill);\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("core", "xs_b_format",
      "XS_FN(xs_b_format) {\n"
      "    xs_sb b = {0};\n"
      "    int next = 1;\n"
      "    if (!n) return XS_STR(\"\");\n"
      "    if (a[0].tag != XT_STR) return XS_STR(xs_show(a[0]));\n"
      "    for (const char *p = a[0].s; *p;) {\n"
      "        if ((*p == '{' || *p == '}') && p[1] == *p) { xs_sbc(&b, *p); p += 2; continue; }\n"
      "        if (*p != '{') { xs_sbc(&b, *p++); continue; }\n"
      "        const char *q = p + 1, *s = NULL;\n"
      "        int at = -1;\n"
      "        while (*q >= '0' && *q <= '9') at = (at < 0 ? 0 : at) * 10 + (*q++ - '0');\n"
      "        if (*q == ':') { s = ++q; while (*q && *q != '}') q++; }\n"
      "        if (*q != '}') { xs_sbc(&b, *p++); continue; }\n"
      "        at = at >= 0 ? at + 1 : next++;\n"
      "        /* the same spec language as \"{x:spec}\" in a string */\n"
      "        if (at < n) xs_sbs(&b, xs_b___xs_fmt((xs_val[]){a[at], XS_STR(s ? xs_sdupn(s, (size_t)(q - s)) : \"\")}, 2).s);\n"
      "        p = q + 1;\n"
      "    }\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("core", "xs_b___xs_libm",
      "/* a function of the C library by name, for what's written in xs */\n"
      "XS_FN(xs_b___xs_libm) {\n"
      "    static const struct { const char *n; double (*f)(double); } one[] = {\n"
      "        {\"exp\", exp}, {\"expm1\", expm1}, {\"log\", log}, {\"log2\", log2}, {\"log10\", log10}, {\"log1p\", log1p},\n"
      "        {\"sin\", sin}, {\"cos\", cos}, {\"tan\", tan}, {\"asin\", asin}, {\"acos\", acos}, {\"atan\", atan},\n"
      "        {\"sinh\", sinh}, {\"cosh\", cosh}, {\"tanh\", tanh}, {\"asinh\", asinh}, {\"acosh\", acosh}, {\"atanh\", atanh},\n"
      "        {\"cbrt\", cbrt}, {\"erf\", erf}, {\"erfc\", erfc}, {\"lgamma\", lgamma}, {\"tgamma\", tgamma}, {\"sqrt\", sqrt} };\n"
      "    const char *f = n ? a[0].s : \"\";\n"
      "    double x = n > 1 ? xs_d(a[1]) : 0.0, y = n > 2 ? xs_d(a[2]) : 0.0;\n"
      "    for (size_t i = 0; i < sizeof one / sizeof *one; i++) if (!strcmp(one[i].n, f)) return XS_FLOAT(one[i].f(x));\n"
      "    return XS_FLOAT(!strcmp(f, \"atan2\") ? atan2(x, y) : !strcmp(f, \"hypot\") ? hypot(x, y) : !strcmp(f, \"fmod\") ? fmod(x, y) : pow(x, y));\n"
      "}\n");
    add_part("core", "xs_sleep",
      "static void xs_sleep(double s);\n");
    add_part("core", "xs_coll_method",
      "/* what the parts that aren't needed here would do */\n"
      "#ifndef XS_WITH_COLL\n"
      "static int xs_coll_method(xs_val o, const char *type, const char *m, xs_val *a, int n, xs_val *r) {\n"
      "    (void)o; (void)type; (void)m; (void)a; (void)n; (void)r;\n"
      "    return 0;\n"
      "}\n"
      "#endif\n");
    add_part("core", "xs_cancelled xs_chan_method xs_chan_recv xs_sleep",
      "#ifndef XS_WITH_TASK\n"
      "static int xs_cancelled(void) { return 0; }\n"
      "static xs_val xs_chan_recv(xs_val c) { (void)c; return XS_NULL; }\n"
      "static int xs_chan_method(xs_val o, int id, xs_val *a, int n, xs_val *r) { (void)o; (void)id; (void)a; (void)n; (void)r; return 0; }\n"
      "static void xs_sleep(double s) {\n"
      "    if (s <= 0) return;\n"
      "#if defined(_WIN32)\n"
      "    Sleep((DWORD)(s * 1000.0));\n"
      "#else\n"
      "    struct timespec t = { (time_t)s, (long)((s - (double)(time_t)s) * 1e9) };\n"
      "    nanosleep(&t, NULL);\n"
      "#endif\n"
      "}\n"
      "#endif\n");
    add_part("core", "xs_re_method",
      "#ifndef XS_WITH_RE\n"
      "static int xs_re_method(xs_val o, int id, xs_val *a, int n, xs_val *r) { (void)o; (void)id; (void)a; (void)n; (void)r; return 0; }\n"
      "#endif\n");
    add_part("core", "xs_sig_method",
      "#ifndef XS_WITH_REACTIVE\n"
      "static int xs_sig_method(xs_val o, int id, xs_val *a, int n, xs_val *r) { (void)o; (void)id; (void)a; (void)n; (void)r; return 0; }\n"
      "#endif\n");
    add_part("core", "xs_promise_settle",
      "static void xs_promise_settle(int64_t id, int reject, xs_val v) { (void)id; (void)reject; (void)v; }\n");
    add_part("core", "xs_secs",
      "static double xs_secs(xs_val v) { return v.tag == XT_DUR ? (double)v.i / 1e9 : xs_d(v); }\n");
    add_part("core", "xs_b___pause",
      "XS_FN(xs_b___pause) { fflush(stdout); if (n) xs_sleep(xs_secs(a[0])); return XS_NULL; }\n");
    add_part("core", "XS_NAME xs_mnames",
      "/* keys for names only known while running */\n"
      "static const char *const xs_mnames[] = { \"\",\n"
      "#define XS_NAME(n) #n,\n"
      "    XS_METHODS(XS_NAME)\n"
      "};\n");
    add_part("core", "xs_key_list",
      "static xs_key **xs_key_list(void);\n");
    add_part("core", "xs_dynkey",
      "static xs_key *xs_dynkey(const char *s) {\n"
      "    for (xs_key **q = xs_key_list(); *q; q++) if (!strcmp((*q)->s, s)) return *q;\n"
      "    xs_key *k = xs_alloc(sizeof *k);\n"
      "    k->s = s; k->h = xs_hash(s);\n"
      "    for (int i = 1; i < XM_END; i++) if (!strcmp(xs_mnames[i], s)) k->id = i;\n"
      "    return k;\n"
      "}\n");
    add_part("core", "xs_glob",
      "/* the program's globals by name, for what looks types up that way */\n"
      "typedef struct { const char *name; xs_val *v; } xs_glob;\n");
    add_part("core", "xs_glob_list",
      "static const xs_glob *xs_glob_list(void);\n");
    add_part("core", "xs_type_slot",
      "static xs_val *xs_type_slot(const char *name) {\n"
      "    for (const xs_glob *g = xs_glob_list(); g->name; g++) if (!strcmp(g->name, name)) return g->v;\n"
      "    return NULL;\n"
      "}\n");
    add_part("core", "xs_b___del_global",
      "XS_FN(xs_b___del_global) { xs_val *g = n && a[0].tag == XT_STR ? xs_type_slot(a[0].s) : NULL; if (g) *g = XS_NULL; return XS_NULL; }\n");
    add_part("core", "xs_trig",
      "/* functions a decorator like @on_exit names, kept for the end */\n"
      "typedef struct { const char *deco; xs_val fn; int once; xs_val *a; int n; } xs_trig;\n");
    add_part("core", "xs_trigs",
      "static xs_trig *xs_trigs;\n");
    add_part("core", "xs_ntrigs",
      "static int xs_ntrigs;\n");
    add_part("core", "xs_b___register_decorator",
      "XS_FN(xs_b___register_decorator) {\n"
      "    if (n < 3 || a[2].tag != XT_STR) return XS_NULL;\n"
      "    xs_trigs = xs_realloc(xs_trigs, (size_t)(xs_ntrigs + 1) * sizeof *xs_trigs);\n"
      "    xs_val k = xs_arr_of(XT_ARR, a + 3, n - 3);\n"
      "    xs_trigs[xs_ntrigs++] = (xs_trig){ a[2].s, a[0], (int)a[1].i, k.a->v, n - 3 };\n"
      "    return XS_NULL;\n"
      "}\n");
    add_part("core", "xs_b___trigger_registry_size",
      "XS_FN(xs_b___trigger_registry_size) { (void)a; (void)n; return XS_INT(xs_ntrigs); }\n");
    add_part("core", "xs_b___trigger_registry_name",
      "XS_FN(xs_b___trigger_registry_name) { return n && a[0].tag == XT_INT && a[0].i >= 0 && a[0].i < xs_ntrigs ? XS_STR(xs_trigs[a[0].i].deco) : XS_NULL; }\n");
    add_part("core", "xs_failed",
      "static int xs_failed;\n");
    add_part("core", "xs_report",
      "static void xs_report(const char *what) {\n"
      "    xs_val e = xs_catch();\n"
      "    const char *k = e.tag == XT_MAP ? xs_sget(e.m, \"kind\") : NULL, *m = e.tag == XT_MAP ? xs_sget(e.m, \"message\") : NULL;\n"
      "    fflush(stdout);\n"
      "    if (k && m) fprintf(stderr, \"%s%s: %s\\n\", what, k, m);\n"
      "    else fprintf(stderr, \"%suncaught: %s\\n\", what, xs_show(e));\n"
      "    xs_failed = 1;\n"
      "}\n");
    add_part("core", "xs_argc",
      "static int xs_argc;\n");
    add_part("core", "xs_argv",
      "static char **xs_argv;\n");
    add_part("core", "xs_setup",
      "/* ---- starting and ending ---- */\n"
      "static void xs_setup(void);\n");
    add_part("core", "xs_program",
      "static void xs_program(void);\n");
    add_part("core", "xs_finish",
      "static void xs_finish(void);\n");
    add_part("core", "xs_args",
      "static xs_val xs_args(void) {\n"
      "    xs_val a = xs_arr_new(0);\n"
      "    for (int i = 1; i < xs_argc; i++) xs_push(a.a, XS_STR(xs_argv[i]));\n"
      "    return a;\n"
      "}\n");
    add_part("core", "xs_case_map",
      "static xs_val xs_case_map(const int *p, int n) {\n"
      "    xs_val m = xs_map_new();\n"
      "    char b[16];\n"
      "    for (int i = 0; i < n; i++) { snprintf(b, sizeof b, \"%d\", p[2 * i]); xs_set(m.m, xs_sdup(b), XS_INT(p[2 * i + 1])); }\n"
      "    return m;\n"
      "}\n");
    add_part("core", "xs_import_item",
      "static xs_val xs_import_item(xs_val m, const char *name) {\n"
      "    xs_val *v = xs_is_map(m) ? xs_get(m.m, name) : NULL;\n"
      "    if (v || m.tag == XT_NULL) return v ? *v : XS_NULL;\n"
      "    return xs_fail(\"ImportError\", \"the module has nothing called '%s'\", name);\n"
      "}\n");
    add_part("core", "xs_import",
      "/* import of a name that isn't a standard module: one declared here, or none */\n"
      "static xs_val xs_import(xs_val m, const char *name, const char *close) {\n"
      "    if (xs_is_map(m)) return m;\n"
      "    return close ? xs_fail(\"ImportError\", \"no module named '%s'; did you mean '%s'?\", name, close)\n"
      "                 : xs_fail(\"ImportError\", \"no module named '%s'\", name);\n"
      "}\n");
    add_part("core", "xs_fire",
      "static int xs_fire(const char *deco) {\n"
      "    for (int i = 0; i < xs_ntrigs; i++)\n"
      "        if (!strcmp(xs_trigs[i].deco, deco)) {\n"
      "            xs_call(xs_trigs[i].fn, NULL, 0);\n"
      "            if (xs_err) { xs_report(\"\"); return 0; }\n"
      "        }\n"
      "    return 1;\n"
      "}\n");
    add_part("core", "",
      "/* what a trigger that isn't there at the start or the end waits for */\n"
      "#include <signal.h>\n");
    add_part("core", "xs_got",
      "static volatile sig_atomic_t xs_got[32];\n");
    add_part("core", "xs_on_sig",
      "static void xs_on_sig(int s) { if (s >= 0 && s < 32) xs_got[s] = 1; signal(s, xs_on_sig); }\n");
    add_part("core", "xs_signum",
      "static int xs_signum(const xs_trig *t) {\n"
      "    static const struct { const char *n; int s; } sig[] = { {\"INT\", SIGINT}, {\"TERM\", SIGTERM},\n"
      "#if !defined(_WIN32)\n"
      "        {\"HUP\", SIGHUP}, {\"USR1\", SIGUSR1}, {\"USR2\", SIGUSR2},\n"
      "#endif\n"
      "    };\n"
      "    if (t->n < 1 || t->a[0].tag != XT_STR) return -1;\n"
      "    for (size_t i = 0; i < sizeof sig / sizeof *sig; i++) if (!strcmp(sig[i].n, t->a[0].s)) return sig[i].s;\n"
      "    return -1;\n"
      "}\n");
    add_part("core", "xs_file_stamp",
      "/* when a file was last written and how long it is */\n"
      "static void xs_file_stamp(const xs_trig *t, double *when, int64_t *size) {\n"
      "    struct stat st;\n"
      "    *when = -1; *size = -1;\n"
      "    if (t->n < 1 || t->a[0].tag != XT_STR || stat(t->a[0].s, &st)) return;\n"
      "    *when = (double)st.st_mtime;\n"
      "#if defined(__linux__)\n"
      "    *when += (double)st.st_mtim.tv_nsec / 1e9;\n"
      "#endif\n"
      "    *size = (int64_t)st.st_size;\n"
      "}\n");
    add_part("core", "xs_cron_bits",
      "/* one field of a cron line, as the values it allows */\n"
      "static uint64_t xs_cron_bits(const char *s, size_t n, int lo, int hi) {\n"
      "    uint64_t b = 0;\n"
      "    char *f = xs_sdupn(s, n);\n"
      "    for (char *p = strtok(f, \",\"); p; p = strtok(NULL, \",\")) {\n"
      "        char *sl = strchr(p, '/'), *d;\n"
      "        int step = sl ? atoi(sl + 1) : 1, x = lo, y = hi;\n"
      "        if (sl) *sl = 0;\n"
      "        if (step < 1) step = 1;\n"
      "        if (strcmp(p, \"*\")) { x = y = atoi(p); if ((d = strchr(p, '-'))) y = atoi(d + 1); }\n"
      "        if (x < lo) x = lo;\n"
      "        if (y > hi) y = hi;\n"
      "        for (; x <= y; x += step) b |= 1ULL << x;\n"
      "    }\n"
      "    return b;\n"
      "}\n");
    add_part("core", "xs_cron_next",
      "/* the next minute a cron line takes, or 0 if it isn't one */\n"
      "static double xs_cron_next(const xs_trig *t, double now) {\n"
      "    static const int lim[5][2] = { {0, 59}, {0, 23}, {1, 31}, {1, 12}, {0, 6} };\n"
      "    uint64_t f[5];\n"
      "    const char *s = t->n > 0 && t->a[0].tag == XT_STR ? t->a[0].s : \"\";\n"
      "    for (int i = 0; i < 5; i++) {\n"
      "        s += strspn(s, \" \\t\");\n"
      "        size_t k = strcspn(s, \" \\t\");\n"
      "        if (!k) return 0;\n"
      "        f[i] = xs_cron_bits(s, k, lim[i][0], lim[i][1]);\n"
      "        s += k;\n"
      "    }\n"
      "    time_t at = (time_t)now;\n"
      "    at += 60 - at % 60;\n"
      "    for (int tries = 0; tries < 366 * 24 * 60; tries++, at += 60) {\n"
      "        struct tm *m = localtime(&at);\n"
      "        if (!m) return 0;\n"
      "        int dom = (int)(f[2] >> m->tm_mday & 1), dow = (int)(f[4] >> m->tm_wday & 1);\n"
      "        int both = f[2] != 0xFFFFFFFEu && f[4] != 0x7F;\n"
      "        if ((f[0] >> m->tm_min & 1) && (f[1] >> m->tm_hour & 1) && (f[3] >> (m->tm_mon + 1) & 1) && (both ? dom || dow : dom && dow)) return (double)at;\n"
      "    }\n"
      "    return 0;\n"
      "}\n");
    add_part("core", "XW_CRON XW_DELAYED XW_EVERY XW_NONE XW_SIGNAL XW_WATCH",
      "enum { XW_NONE, XW_EVERY, XW_DELAYED, XW_CRON, XW_WATCH, XW_SIGNAL };\n");
    add_part("core", "xs_trig_gap",
      "static double xs_trig_gap(const xs_trig *t) {\n"
      "    return t->n < 1 ? 0.0 : t->a[0].tag == XT_DUR ? (double)t->a[0].i / 1e9 : xs_d(t->a[0]) / 1e3;\n"
      "}\n");
    add_part("core", "xs_timers",
      "/* @every, @delayed, @cron, @watch and @on_signal, while there's one that\n"
      "   can still go off */\n"
      "static void xs_timers(void) {\n"
      "    static const char *const kinds[] = { \"\", \"every\", \"delayed\", \"cron\", \"watch\", \"on_signal\" };\n"
      "    typedef struct { int kind; double at, when; int64_t size; } wait;\n"
      "    wait *w = xs_alloc((size_t)(xs_ntrigs + 1) * sizeof *w);\n"
      "    double t0 = xs_now();\n"
      "    for (int i = 0; i < xs_ntrigs; i++) {\n"
      "        double g = xs_trig_gap(&xs_trigs[i]);\n"
      "        for (int k = 1; k < 6; k++) if (!strcmp(xs_trigs[i].deco, kinds[k])) w[i].kind = k;\n"
      "        if (w[i].kind == XW_EVERY || w[i].kind == XW_DELAYED) w[i].at = t0 + (g > 0 ? g : w[i].kind == XW_EVERY ? 1.0 : 0.0);\n"
      "        else if (w[i].kind == XW_CRON) { if (!(w[i].at = xs_cron_next(&xs_trigs[i], t0))) w[i].kind = XW_NONE; }\n"
      "        else if (w[i].kind == XW_WATCH) xs_file_stamp(&xs_trigs[i], &w[i].when, &w[i].size);\n"
      "    }\n"
      "    for (;;) {\n"
      "        double next = 0, now = xs_now();\n"
      "        int any = 0;\n"
      "        for (int i = 0; i < xs_ntrigs; i++) {\n"
      "            if (w[i].kind == XW_NONE) continue;\n"
      "            double at = w[i].kind >= XW_WATCH ? now + 0.05 : w[i].at;\n"
      "            if (!any || at < next) next = at;\n"
      "            any = 1;\n"
      "        }\n"
      "        if (!any) return;\n"
      "        if (next > now) { fflush(stdout); xs_sleep(next - now > 0.1 ? 0.1 : next - now); }\n"
      "        now = xs_now();\n"
      "        for (int i = 0; i < xs_ntrigs; i++) {\n"
      "            int k = w[i].kind, s;\n"
      "            double when;\n"
      "            int64_t size;\n"
      "            if (k == XW_NONE || (k < XW_WATCH && w[i].at > now)) continue;\n"
      "            if (k == XW_WATCH) {\n"
      "                xs_file_stamp(&xs_trigs[i], &when, &size);\n"
      "                if (when == w[i].when && size == w[i].size) continue;\n"
      "                w[i].when = when; w[i].size = size;\n"
      "            }\n"
      "            if (k == XW_SIGNAL) { s = xs_signum(&xs_trigs[i]); if (s < 0 || !xs_got[s]) continue; }\n"
      "            xs_call(xs_trigs[i].fn, NULL, 0);\n"
      "            if (xs_err) { xs_report(\"\"); return; }\n"
      "            if (k == XW_DELAYED || xs_trigs[i].once) w[i].kind = XW_NONE;\n"
      "            else if (k == XW_CRON) w[i].at = xs_cron_next(&xs_trigs[i], now);\n"
      "            else if (k == XW_EVERY) {\n"
      "                double g = xs_trig_gap(&xs_trigs[i]);\n"
      "                if (g <= 0) g = 1.0;\n"
      "                w[i].at += g;\n"
      "                if (w[i].at <= now) w[i].at = now + g;\n"
      "            }\n"
      "        }\n"
      "        for (int i = 0; i < 32; i++) xs_got[i] = 0;\n"
      "    }\n"
      "}\n");
    add_part("core", "xs_signals",
      "/* a signal can come before the waiting starts */\n"
      "static void xs_signals(void) {\n"
      "    for (int i = 0; i < xs_ntrigs; i++)\n"
      "        if (!strcmp(xs_trigs[i].deco, \"on_signal\") && xs_signum(&xs_trigs[i]) >= 0) signal(xs_signum(&xs_trigs[i]), xs_on_sig);\n"
      "}\n");
    add_part("core", "xs_run",
      "static void xs_run(void) {\n"
      "    char here;\n"
      "#if defined(_WIN32)\n"
      "    xs_lo = &here - (200u << 20);\n"
      "#else\n"
      "    struct rlimit r;\n"
      "    size_t room = 8u << 20;\n"
      "    if (getrlimit(RLIMIT_STACK, &r) == 0 && r.rlim_cur != RLIM_INFINITY) room = (size_t)r.rlim_cur;\n"
      "    else room = 64u << 20;\n"
      "    xs_lo = &here - (room - room / 4);\n"
      "#endif\n"
      "    xs_depth = 0;\n"
      "    xs_setup();\n"
      "    xs_program();\n"
      "    if (xs_err) xs_report(\"\");\n"
      "    xs_signals();\n"
      "    if (xs_fire(\"on_start\")) xs_timers();\n"
      "    xs_fire(\"on_exit\");\n"
      "    xs_finish();\n"
      "    fflush(stdout);\n"
      "}\n");
    add_part("core", "xs_run_main",
      "#if defined(_WIN32)\n"
      "static DWORD WINAPI xs_run_main(void *p) { (void)p; xs_run(); return 0; }\n"
      "#endif\n");
    add_part("core", "xs_start",
      "static int xs_start(int argc, char **argv) {\n"
      "    xs_argc = argc; xs_argv = argv;\n"
      "#if defined(_WIN32)\n"
      "    _setmode(_fileno(stdout), _O_BINARY);\n"
      "    _setmode(_fileno(stderr), _O_BINARY);\n"
      "    /* a deep recursion needs more stack than the first thread has */\n"
      "    HANDLE t = CreateThread(NULL, 256u << 20, xs_run_main, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);\n"
      "    if (t) WaitForSingleObject(t, INFINITE); else xs_run();\n"
      "#else\n"
      "    struct rlimit r;\n"
      "    if (getrlimit(RLIMIT_STACK, &r) == 0 && r.rlim_cur != RLIM_INFINITY && r.rlim_cur < (64u << 20)) {\n"
      "        r.rlim_cur = r.rlim_max == RLIM_INFINITY || r.rlim_max > (64u << 20) ? (64u << 20) : r.rlim_max;\n"
      "        setrlimit(RLIMIT_STACK, &r);\n"
      "    }\n"
      "    xs_run();\n"
      "#endif\n"
      "    return xs_failed;\n"
      "}\n");
    add_part("core", "xs_not_here",
      "/* a function of a module that this C doesn't have */\n"
      "XS_FN(xs_not_here) { (void)a; (void)n; return xs_fail(\"NotSupported\", \"this function needs the xs runtime\"); }\n");
    /* ---------------- re ---------------- */
    add_part("re", "XR_ANY XR_BOL XR_CHAR XR_END XR_EOL XR_JMP XR_LOOK XR_NLOOK XR_NWB XR_REF XR_SAVE XR_SET XR_SPLIT XR_WB",
      "/* ---- regular expressions: the leftmost, longest match, found by\n"
      "   walking every way through the pattern at once ---- */\n"
      "enum { XR_CHAR, XR_SET, XR_ANY, XR_SPLIT, XR_JMP, XR_SAVE, XR_BOL, XR_EOL, XR_WB, XR_NWB, XR_REF, XR_LOOK, XR_NLOOK, XR_END };\n");
    add_part("re", "XS_RE_GROUPS",
      "#define XS_RE_GROUPS 20\n");
    add_part("re", "xs_rin",
      "typedef struct { int op, x, y; unsigned char set[32]; } xs_rin;\n");
    add_part("re", "xs_re",
      "typedef struct { xs_rin *p; int n, cap, groups, lines, bad; const char *s; } xs_re;\n");
    add_part("re", "xs_rth",
      "typedef struct { int pc, sv[XS_RE_GROUPS * 2]; } xs_rth;\n");
    add_part("re", "xs_re_put",
      "static int xs_re_put(xs_re *r, int op, int x, int y) {\n"
      "    if (r->n == r->cap) { r->cap = r->cap ? r->cap * 2 : 32; r->p = xs_realloc(r->p, (size_t)r->cap * sizeof *r->p); }\n"
      "    memset(&r->p[r->n], 0, sizeof *r->p);\n"
      "    r->p[r->n].op = op; r->p[r->n].x = x; r->p[r->n].y = y;\n"
      "    return r->n++;\n"
      "}\n");
    add_part("re", "xs_re_bit",
      "static void xs_re_bit(unsigned char *s, int c) { s[(c & 255) >> 3] |= (unsigned char)(1 << (c & 7)); }\n");
    add_part("re", "xs_re_word",
      "static int xs_re_word(int c) { return isalnum(c) || c == '_'; }\n");
    add_part("re", "xs_re_class",
      "static int xs_re_class(unsigned char *s, int c) {\n"
      "    int up = c == 'D' || c == 'W' || c == 'S', l = tolower(c);\n"
      "    if (l != 'd' && l != 'w' && l != 's') return 0;\n"
      "    for (int i = 0; i < 256; i++)\n"
      "        if ((l == 'd' ? isdigit(i) != 0 : l == 'w' ? xs_re_word(i) != 0 : isspace(i) != 0) != up) xs_re_bit(s, i);\n"
      "    return 1;\n"
      "}\n");
    add_part("re", "xs_re_esc",
      "static int xs_re_esc(int c) { return c == 'n' ? '\\n' : c == 't' ? '\\t' : c == 'r' ? '\\r' : c == 'f' ? '\\f' : c == 'v' ? '\\v' : c; }\n");
    add_part("re", "xs_re_whole",
      "/* the matcher steps a byte at a time: a class that takes bytes past ASCII\n"
      "   takes a lead byte and then the continuation bytes after it, so it\n"
      "   matches whole UTF-8 characters */\n"
      "static void xs_re_whole(xs_re *r, int k) {\n"
      "    int multi = r->p[k].op == XR_ANY;\n"
      "    for (int c = 0x80; c < 0xC0 && !multi; c++) r->p[k].set[c >> 3] &= (unsigned char)~(1 << (c & 7));\n"
      "    for (int c = 0xC0; c < 0x100 && !multi; c++) multi = (r->p[k].set[c >> 3] >> (c & 7)) & 1;\n"
      "    if (!multi) return;\n"
      "    int s = xs_re_put(r, XR_SPLIT, 0, 0), m = xs_re_put(r, XR_SET, 0, 0);\n"
      "    for (int c = 0x80; c < 0xC0; c++) xs_re_bit(r->p[m].set, c);\n"
      "    xs_re_put(r, XR_JMP, s, 0);\n"
      "    r->p[s].x = m; r->p[s].y = r->n;\n"
      "}\n");
    add_part("re", "xs_re_set",
      "static void xs_re_set(xs_re *r) {\n"
      "    static const struct { const char *n; int (*f)(int); } cls[] = {\n"
      "        {\"alpha\", isalpha}, {\"digit\", isdigit}, {\"alnum\", isalnum}, {\"space\", isspace}, {\"upper\", isupper}, {\"lower\", islower},\n"
      "        {\"punct\", ispunct}, {\"print\", isprint}, {\"graph\", isgraph}, {\"cntrl\", iscntrl}, {\"xdigit\", isxdigit} };\n"
      "    unsigned char s[32] = {0};\n"
      "    int neg = 0, first = 1;\n"
      "    if (*r->s == '^') { neg = 1; r->s++; }\n"
      "    for (; *r->s && (*r->s != ']' || first); first = 0) {\n"
      "        int c = (unsigned char)*r->s++;\n"
      "        if (c == '[' && *r->s == ':') {\n"
      "            const char *e = strstr(r->s, \":]\");\n"
      "            for (size_t i = 0; e && i < sizeof cls / sizeof *cls; i++)\n"
      "                if (strlen(cls[i].n) == (size_t)(e - r->s - 1) && !strncmp(cls[i].n, r->s + 1, strlen(cls[i].n)))\n"
      "                    for (int k = 0; k < 256; k++) if (cls[i].f(k)) xs_re_bit(s, k);\n"
      "            if (e) { r->s = e + 2; continue; }\n"
      "        }\n"
      "        if (c == '\\\\' && *r->s) { c = (unsigned char)*r->s++; if (xs_re_class(s, c)) continue; c = xs_re_esc(c); }\n"
      "        int d = c;\n"
      "        if (*r->s == '-' && r->s[1] && r->s[1] != ']') {\n"
      "            d = (unsigned char)r->s[1];\n"
      "            r->s += 2;\n"
      "            if (d == '\\\\' && *r->s) d = xs_re_esc((unsigned char)*r->s++);\n"
      "        }\n"
      "        for (; c <= d; c++) xs_re_bit(s, c);\n"
      "    }\n"
      "    if (*r->s != ']') { r->bad = 1; return; }\n"
      "    r->s++;\n"
      "    if (neg) for (int i = 0; i < 32; i++) s[i] = (unsigned char)~s[i];\n"
      "    memcpy(r->p[xs_re_put(r, XR_SET, 0, 0)].set, s, 32);\n"
      "    xs_re_whole(r, r->n - 1);\n"
      "}\n");
    add_part("re", "xs_re_alt",
      "static void xs_re_alt(xs_re *r);\n");
    add_part("re", "xs_re_count",
      "static int xs_re_count(const char **s, int *lo, int *hi) {\n"
      "    const char *p = *s + 1;\n"
      "    if (*p < '0' || *p > '9') return 0;\n"
      "    for (*lo = 0; *p >= '0' && *p <= '9'; p++) *lo = *lo * 10 + *p - '0';\n"
      "    *hi = *lo;\n"
      "    if (*p == ',') { p++; *hi = -1; if (*p >= '0' && *p <= '9') for (*hi = 0; *p >= '0' && *p <= '9'; p++) *hi = *hi * 10 + *p - '0'; }\n"
      "    if (*p != '}') return 0;\n"
      "    *s = p + 1;\n"
      "    return 1;\n"
      "}\n");
    add_part("re", "XS_RE_COPY xs_re_atom",
      "static void xs_re_atom(xs_re *r) {\n"
      "    int at = r->n, c = (unsigned char)*r->s++;\n"
      "    switch (c) {\n"
      "    case '(': {\n"
      "        int g = 0, look = 0;\n"
      "        if (r->s[0] == '?' && r->s[1] && strchr(\":=!\", r->s[1])) { look = r->s[1]; r->s += 2; }\n"
      "        else g = r->groups < XS_RE_GROUPS ? r->groups++ : 0;\n"
      "        if (look == '=' || look == '!') xs_re_put(r, look == '=' ? XR_LOOK : XR_NLOOK, r->n + 1, 0);\n"
      "        if (g) xs_re_put(r, XR_SAVE, g * 2, 0);\n"
      "        xs_re_alt(r);\n"
      "        if (g) xs_re_put(r, XR_SAVE, g * 2 + 1, 0);\n"
      "        if (look == '=' || look == '!') { xs_re_put(r, XR_END, 0, 0); r->p[at].y = r->n; }\n"
      "        if (*r->s == ')') r->s++; else r->bad = 1;\n"
      "        break;\n"
      "    }\n"
      "    case '[': xs_re_set(r); break;\n"
      "    case '.': xs_re_whole(r, xs_re_put(r, XR_ANY, 0, 0)); break;\n"
      "    case '^': xs_re_put(r, XR_BOL, 0, 0); break;\n"
      "    case '$': xs_re_put(r, XR_EOL, 0, 0); break;\n"
      "    case '*': case '+': case '?': r->bad = 1; return;\n"
      "    case '\\\\': {\n"
      "        unsigned char s[32] = {0};\n"
      "        if (!*r->s) { r->bad = 1; return; }\n"
      "        c = (unsigned char)*r->s++;\n"
      "        if (xs_re_class(s, c)) { memcpy(r->p[xs_re_put(r, XR_SET, 0, 0)].set, s, 32); xs_re_whole(r, r->n - 1); }\n"
      "        else if (c == 'b' || c == 'B') xs_re_put(r, c == 'b' ? XR_WB : XR_NWB, 0, 0);\n"
      "        else if (c >= '1' && c <= '9') xs_re_put(r, XR_REF, c - '0', 0);\n"
      "        else xs_re_put(r, XR_CHAR, xs_re_esc(c), 0);\n"
      "        break;\n"
      "    }\n"
      "    default: xs_re_put(r, XR_CHAR, c, 0);\n"
      "    }\n"
      "    for (;;) {\n"
      "        int lo, hi, end = r->n, len = end - at;\n"
      "        const char *q = r->s;\n"
      "        if (*q == '*') { lo = 0; hi = -1; q++; }\n"
      "        else if (*q == '+') { lo = 1; hi = -1; q++; }\n"
      "        else if (*q == '?') { lo = 0; hi = 1; q++; }\n"
      "        else if (*q != '{' || !xs_re_count(&q, &lo, &hi)) return;\n"
      "        r->s = *q == '?' ? q + 1 : q;\n"
      "        if (lo > 1000 || hi > 1000 || (hi >= 0 && hi < lo)) { r->bad = 1; return; }\n"
      "        /* keep the atom aside, then write it out as often as it takes */\n"
      "        xs_rin *save = xs_alloc((size_t)(len + 1) * sizeof *save);\n"
      "        memcpy(save, r->p + at, (size_t)len * sizeof *save);\n"
      "        int base = at;\n"
      "        r->n = at;\n"
      "#define XS_RE_COPY() do { int d_ = r->n - base; for (int i = 0; i < len; i++) { xs_rin q_ = save[i]; \\\n"
      "        if (q_.op == XR_SPLIT || q_.op == XR_LOOK || q_.op == XR_NLOOK) { q_.x += d_; q_.y += d_; } else if (q_.op == XR_JMP) q_.x += d_; \\\n"
      "        int k_ = xs_re_put(r, 0, 0, 0); r->p[k_] = q_; } } while (0)\n"
      "        for (int i = 0; i < lo; i++) XS_RE_COPY();\n"
      "        if (hi < 0) {\n"
      "            int s = xs_re_put(r, XR_SPLIT, 0, 0);\n"
      "            XS_RE_COPY();\n"
      "            xs_re_put(r, XR_JMP, s, 0);\n"
      "            r->p[s].x = s + 1; r->p[s].y = r->n;\n"
      "        } else {\n"
      "            int first = r->n;\n"
      "            for (int i = lo; i < hi; i++) { int s = xs_re_put(r, XR_SPLIT, 0, -1); r->p[s].x = s + 1; XS_RE_COPY(); }\n"
      "            for (int i = first; i < r->n; i++) if (r->p[i].op == XR_SPLIT && r->p[i].y == -1) r->p[i].y = r->n;\n"
      "        }\n"
      "    }\n"
      "}\n");
    add_part("re", "xs_re_alt",
      "static void xs_re_alt(xs_re *r) {\n"
      "    int at = r->n;\n"
      "    while (*r->s && *r->s != '|' && *r->s != ')' && !r->bad) xs_re_atom(r);\n"
      "    while (*r->s == '|' && !r->bad) {\n"
      "        /* split in front of what's there, and a jump over the other side */\n"
      "        int len = r->n - at;\n"
      "        xs_rin *save = xs_alloc((size_t)(len + 1) * sizeof *save);\n"
      "        memcpy(save, r->p + at, (size_t)len * sizeof *save);\n"
      "        r->n = at;\n"
      "        int s = xs_re_put(r, XR_SPLIT, at + 1, 0), base = at;\n"
      "        XS_RE_COPY();\n"
      "        int j = xs_re_put(r, XR_JMP, 0, 0);\n"
      "        r->p[s].y = r->n;\n"
      "        r->s++;\n"
      "        while (*r->s && *r->s != '|' && *r->s != ')' && !r->bad) xs_re_atom(r);\n"
      "        r->p[j].x = r->n;\n"
      "    }\n"
      "}\n");
    add_part("re", "xs_re_compile",
      "static int xs_re_compile(xs_re *r, const char *pat, int lines) {\n"
      "    memset(r, 0, sizeof *r);\n"
      "    r->s = pat; r->groups = 1; r->lines = lines;\n"
      "    xs_re_put(r, XR_SAVE, 0, 0);\n"
      "    xs_re_alt(r);\n"
      "    if (*r->s) r->bad = 1;\n"
      "    xs_re_put(r, XR_SAVE, 1, 0);\n"
      "    xs_re_put(r, XR_END, 0, 0);\n"
      "    if (r->bad) free(r->p);\n"
      "    return !r->bad;\n"
      "}\n");
    add_part("re", "xs_re_run",
      "static int xs_re_run(const xs_re *r, int pc, const char *s, int n, int at, int *best);\n");
    add_part("re", "xs_re_add",
      "static void xs_re_add(const xs_re *r, xs_rth *l, int *ln, int *mark, int gen, int pc, const int *sv, const char *s, int n, int at) {\n"
      "    for (;;) {\n"
      "        const xs_rin *q = &r->p[pc];\n"
      "        if (mark[pc] == gen) return;\n"
      "        mark[pc] = gen;\n"
      "        int lw = at > 0 && xs_re_word((unsigned char)s[at - 1]), rw = at < n && xs_re_word((unsigned char)s[at]);\n"
      "        switch (q->op) {\n"
      "        case XR_JMP: pc = q->x; continue;\n"
      "        case XR_SPLIT: xs_re_add(r, l, ln, mark, gen, q->x, sv, s, n, at); pc = q->y; continue;\n"
      "        case XR_SAVE: {\n"
      "            int t[XS_RE_GROUPS * 2];\n"
      "            memcpy(t, sv, sizeof t);\n"
      "            t[q->x] = at;\n"
      "            xs_re_add(r, l, ln, mark, gen, pc + 1, t, s, n, at);\n"
      "            return;\n"
      "        }\n"
      "        case XR_BOL: if (at == 0 || (r->lines && s[at - 1] == '\\n')) { pc++; continue; } return;\n"
      "        case XR_EOL: if (at >= n || (r->lines && s[at] == '\\n')) { pc++; continue; } return;\n"
      "        case XR_WB: if (lw != rw) { pc++; continue; } return;\n"
      "        case XR_NWB: if (lw == rw) { pc++; continue; } return;\n"
      "        case XR_LOOK: case XR_NLOOK: {\n"
      "            int t[XS_RE_GROUPS * 2];\n"
      "            if (xs_re_run(r, q->x, s, n, at, t) == (q->op == XR_LOOK)) { pc = q->y; continue; }\n"
      "            return;\n"
      "        }\n"
      "        default:\n"
      "            l[*ln].pc = pc;\n"
      "            memcpy(l[(*ln)++].sv, sv, sizeof l->sv);\n"
      "            return;\n"
      "        }\n"
      "    }\n"
      "}\n");
    add_part("re", "xs_re_run",
      "static int xs_re_run(const xs_re *r, int pc, const char *s, int n, int at, int *best) {\n"
      "    xs_rth *cur = xs_realloc(NULL, (size_t)r->n * sizeof *cur), *nxt = xs_realloc(NULL, (size_t)r->n * sizeof *nxt);\n"
      "    int *mark = calloc((size_t)r->n, sizeof *mark), gen = 1, nc = 0, hit = 0, sv[XS_RE_GROUPS * 2];\n"
      "    for (int i = 0; i < XS_RE_GROUPS * 2; i++) sv[i] = -1;\n"
      "    xs_re_add(r, cur, &nc, mark, gen, pc, sv, s, n, at);\n"
      "    for (; nc; at++) {\n"
      "        int nn = 0, c = at < n ? (unsigned char)s[at] : -1;\n"
      "        gen++;\n"
      "        for (int i = 0; i < nc; i++) {\n"
      "            const xs_rin *q = &r->p[cur[i].pc];\n"
      "            int go = 0;\n"
      "            if (q->op == XR_END) { if (!hit || cur[i].sv[1] > best[1]) memcpy(best, cur[i].sv, sizeof sv); hit = 1; }\n"
      "            else if (q->op == XR_REF) {\n"
      "                /* the text of a group again, a character at a time */\n"
      "                int a = cur[i].sv[q->x * 2], b = cur[i].sv[q->x * 2 + 1], k = b - a;\n"
      "                if (a >= 0 && k >= 0 && at + k <= n && !memcmp(s + at, s + a, (size_t)k)) {\n"
      "                    int t[XS_RE_GROUPS * 2];\n"
      "                    if (xs_re_run(r, cur[i].pc + 1, s, n, at + k, t)) {\n"
      "                        for (int g = 0; g < XS_RE_GROUPS * 2; g++) if (t[g] < 0) t[g] = cur[i].sv[g];\n"
      "                        if (!hit || t[1] > best[1]) memcpy(best, t, sizeof t);\n"
      "                        hit = 1;\n"
      "                    }\n"
      "                }\n"
      "            } else if (c >= 0) go = q->op == XR_CHAR ? c == q->x : q->op == XR_SET ? (q->set[c >> 3] >> (c & 7)) & 1 : (!r->lines || c != '\\n') && (c < 0x80 || c > 0xBF);\n"
      "            if (go) xs_re_add(r, nxt, &nn, mark, gen, cur[i].pc + 1, cur[i].sv, s, n, at + 1);\n"
      "        }\n"
      "        xs_rth *t = cur; cur = nxt; nxt = t;\n"
      "        nc = nn;\n"
      "        if (c < 0) break;\n"
      "    }\n"
      "    free(cur); free(nxt); free(mark);\n"
      "    return hit;\n"
      "}\n");
    add_part("re", "xs_re_seek",
      "static int xs_re_seek(const xs_re *r, const char *s, int from, int *m) {\n"
      "    int n = (int)strlen(s);\n"
      "    for (int at = from; at <= n; at++) if (xs_re_run(r, 0, s, n, at, m)) return 1;\n"
      "    return 0;\n"
      "}\n");
    add_part("re", "xs_re_method",
      "static int xs_re_method(xs_val o, int id, xs_val *a, int n, xs_val *r) {\n"
      "    xs_re re;\n"
      "    int m[XS_RE_GROUPS * 2], ok;\n"
      "    const char *s = n > 0 && a[0].tag == XT_STR ? a[0].s : NULL;\n"
      "    if (id == XM_source || id == XM_pattern) { *r = XS_STR(o.s); return 1; }\n"
      "    if (!s || (id != XM_test && id != XM_is_match && id != XM_match && id != XM_find && id != XM_replace)) return 0;\n"
      "    if (id == XM_replace && (n < 2 || a[1].tag != XT_STR)) return 0;\n"
      "    ok = xs_re_compile(&re, o.s, 0);\n"
      "    if (ok) { ok = xs_re_seek(&re, s, 0, m); free(re.p); }\n"
      "    if (id == XM_test || id == XM_is_match) *r = XS_BOOL(ok);\n"
      "    else if (id != XM_replace) *r = ok ? xs_strn(s + m[0], (size_t)(m[1] - m[0])) : XS_NULL;\n"
      "    else if (!ok) *r = a[0];\n"
      "    else {\n"
      "        xs_sb b = {0};\n"
      "        xs_sbn(&b, s, (size_t)m[0]);\n"
      "        xs_sbs(&b, a[1].s);\n"
      "        xs_sbs(&b, s + m[1]);\n"
      "        *r = XS_STR(xs_sbz(&b));\n"
      "    }\n"
      "    return 1;\n"
      "}\n");
    /* ---------------- co ---------------- */
    add_part("co", "",
      "/* ---- stacks of their own, for handle bodies and tasks ---- */\n"
      "#if !defined(_WIN32)\n"
      "#  if defined(__GLIBC__)\n"
      "#    include <ucontext.h>\n"
      "#  else\n"
      "#    include <pthread.h>\n"
      "#  endif\n"
      "#endif\n");
    add_part("co", "XS_CO_STACK",
      "/* big ones for the first few; a program with hundreds gets small ones */\n"
      "#define XS_CO_STACK (xs_ncos > 64 ? (size_t)1 << 19 : (size_t)1 << 22)\n");
    add_part("co", "xs_ncos",
      "static int xs_ncos;\n");
    add_part("co", "xs_co",
      "typedef struct xs_co {\n"
      "#if defined(_WIN32)\n"
      "    void *fiber;\n"
      "#elif defined(__GLIBC__)\n"
      "    ucontext_t ctx;\n"
      "    char *stack;\n"
      "#else\n"
      "    pthread_t th;\n"
      "    pthread_cond_t cv;\n"
      "    int go, started;\n"
      "#endif\n"
      "    char *lo;\n"
      "    size_t size;\n"
      "    void (*fn)(void *);\n"
      "    void *arg;\n"
      "    struct xs_co *next;\n"
      "} xs_co;\n");
    add_part("co", "xs_cur xs_free_co xs_main_co",
      "static xs_co xs_main_co, *xs_cur = &xs_main_co, *xs_free_co;\n");
    add_part("co", "xs_hnds",
      "static struct xs_hnd *xs_hnds;\n");
    add_part("co", "xs_co_loop",
      "      /* the handles this stack is inside of */\n"
      "static void xs_co_loop(xs_co *c) {\n"
      "    xs_lo = c->lo = XS_SP() - (c->size - 49152);\n"
      "    for (;;) c->fn(c->arg);\n"
      "}\n");
    add_part("co", "xs_co_init xs_co_jump xs_co_main xs_co_mu",
      "#if defined(_WIN32)\n"
      "static void WINAPI xs_co_main(void *p) { xs_co_loop(p); }\n"
      "static void xs_co_init(xs_co *c) {\n"
      "    c->fiber = CreateFiberEx(65536, c->size = XS_CO_STACK, 0, xs_co_main, c);\n"
      "    if (!c->fiber) xs_oom();\n"
      "}\n"
      "static void xs_co_jump(xs_co *from, xs_co *to) {\n"
      "    if (!from->fiber) from->fiber = ConvertThreadToFiber(NULL);\n"
      "    SwitchToFiber(to->fiber);\n"
      "}\n"
      "#elif defined(__GLIBC__)\n"
      "static void xs_co_main(unsigned hi, unsigned lo) { xs_co_loop((xs_co *)(uintptr_t)((uint64_t)hi << 32 | lo)); }\n"
      "static void xs_co_init(xs_co *c) {\n"
      "    uint64_t p = (uint64_t)(uintptr_t)c;\n"
      "    size_t n = XS_CO_STACK;\n"
      "    while (!(c->stack = malloc(n))) if ((n /= 2) < 65536) xs_oom();\n"
      "    getcontext(&c->ctx);\n"
      "    c->ctx.uc_stack.ss_sp = c->stack;\n"
      "    c->ctx.uc_stack.ss_size = n;\n"
      "    c->ctx.uc_link = NULL;\n"
      "    c->size = n;\n"
      "    makecontext(&c->ctx, (void (*)(void))xs_co_main, 2, (unsigned)(p >> 32), (unsigned)p);\n"
      "}\n"
      "static void xs_co_jump(xs_co *from, xs_co *to) { swapcontext(&from->ctx, &to->ctx); }\n"
      "#else\n"
      "/* a thread each, of which only one runs at a time */\n"
      "static pthread_mutex_t xs_co_mu = PTHREAD_MUTEX_INITIALIZER;\n"
      "static void *xs_co_main(void *p) {\n"
      "    xs_co *c = p;\n"
      "    pthread_mutex_lock(&xs_co_mu);\n"
      "    while (!c->go) pthread_cond_wait(&c->cv, &xs_co_mu);\n"
      "    c->go = 0;\n"
      "    xs_co_loop(c);\n"
      "    return NULL;\n"
      "}\n"
      "static void xs_co_init(xs_co *c) {\n"
      "    pthread_attr_t at;\n"
      "    pthread_attr_init(&at);\n"
      "    pthread_attr_setstacksize(&at, c->size = XS_CO_STACK);\n"
      "    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);\n"
      "    pthread_cond_init(&c->cv, NULL);\n"
      "    if (pthread_create(&c->th, &at, xs_co_main, c)) xs_oom();\n"
      "}\n"
      "static void xs_co_jump(xs_co *from, xs_co *to) {\n"
      "    if (!xs_main_co.started) { xs_main_co.started = 1; pthread_cond_init(&xs_main_co.cv, NULL); pthread_mutex_lock(&xs_co_mu); }\n"
      "    to->go = 1;\n"
      "    pthread_cond_signal(&to->cv);\n"
      "    while (!from->go) pthread_cond_wait(&from->cv, &xs_co_mu);\n"
      "    from->go = 0;\n"
      "}\n"
      "#endif\n");
    add_part("co", "xs_co_new",
      "static xs_co *xs_co_new(void (*fn)(void *), void *arg) {\n"
      "    xs_co *c = xs_free_co;\n"
      "    if (c) xs_free_co = c->next;\n"
      "    else { c = calloc(1, sizeof *c); if (!c) xs_oom(); xs_ncos++; xs_co_init(c); }\n"
      "    c->fn = fn; c->arg = arg;\n"
      "    return c;\n"
      "}\n");
    add_part("co", "xs_co_free",
      "static void xs_co_free(xs_co *c) { c->next = xs_free_co; xs_free_co = c; }\n");
    add_part("co", "xs_switch",
      "static void xs_switch(xs_co *to) {\n"
      "    xs_co *from = xs_cur;\n"
      "    struct xs_hnd *h = xs_hnds;\n"
      "    int d = xs_depth;\n"
      "    char *lo = xs_lo;\n"
      "    if (to == from) return;\n"
      "    xs_cur = to;\n"
      "    xs_lo = to->lo;\n"
      "    xs_co_jump(from, to);\n"
      "    xs_cur = from;\n"
      "    xs_hnds = h; xs_depth = d; xs_lo = lo;\n"
      "}\n");
    /* ---------------- eff ---------------- */
    add_part("eff", "xs_hnd",
      "/* ---- effects: the body of a handle runs on a stack of its own, so an\n"
      "   arm can go back to where it performed ---- */\n"
      "typedef struct xs_hnd {\n"
      "    struct xs_hnd *up;\n"
      "    const char *const *ops;     /* the effects it has arms for */\n"
      "    xs_frame *f, b;             /* the function it's in; the body's view of it */\n"
      "    xs_val (*run)(xs_frame *);\n"
      "    int arm, top, ns, lo, hi, depth;\n"
      "    const int *bx;              /* captured locals of the arms */\n"
      "    xs_co *co, *wait, *perf;\n"
      "    int done, kind, jpc, lev, jd;\n"
      "    xs_val ret, eff, name, rv;\n"
      "} xs_hnd;\n");
    add_part("eff", "xs_body",
      "static void xs_body(void *p) {\n"
      "    xs_hnd *h = p;\n"
      "    xs_hnds = h;\n"
      "    xs_depth = h->depth;\n"
      "    h->ret = h->run(&h->b);\n"
      "    h->done = 1;\n"
      "    xs_switch(h->wait);\n"
      "}\n");
    add_part("eff", "xs_drive",
      "/* runs the body on from co to its end, and the arms for what it performs.\n"
      "   XK_DONE: that's the value. Anything else leaves the whole handle. */\n"
      "static int xs_drive(xs_hnd *h, xs_co *co, xs_val *out) {\n"
      "    for (;;) {\n"
      "        h->wait = xs_cur;\n"
      "        xs_switch(co);\n"
      "        if (h->done) {\n"
      "            *out = h->ret;\n"
      "            h->kind = xs_err ? XK_THROW : h->b.kind;\n"
      "            h->jpc = h->b.jpc; h->lev = h->b.lev; h->jd = h->b.jd;\n"
      "            return h->kind;\n"
      "        }\n"
      "        xs_co *perf = h->perf;\n"
      "        xs_frame f = *h->f;\n"
      "        f.s = xs_alloc((size_t)(h->ns + 1) * sizeof(xs_val));\n"
      "        f.s[h->top] = h->eff;\n"
      "        f.s[h->top + 1] = h->name;\n"
      "        f.pc = h->arm;\n"
      "        f.kind = XK_DONE;\n"
      "        f.h = h;\n"
      "        f.jpc = 0;\n"
      "        xs_hnds = h->up;\n"
      "        xs_val r = h->run(&f);\n"
      "        if (xs_err) f.kind = XK_THROW;\n"
      "        if (f.kind == XK_TAIL) { h->rv = r; co = perf; continue; }\n"
      "        *out = r;\n"
      "        if (f.kind == XK_GONE) { *out = h->ret; return h->kind; }\n"
      "        if (f.kind != XK_DONE) { h->kind = f.kind; h->jpc = f.jpc; h->lev = f.lev; h->jd = f.jd; h->ret = r; return h->kind; }\n"
      "        if (f.jpc) return XK_DONE;      /* it resumed, so the body is over */\n"
      "        /* never resumed: the body leaves from where it performed, through\n"
      "           its defers and finallys */\n"
      "        xs_val x = {.tag = XT_EXIT, .p = h};\n"
      "        int k;\n"
      "        xs_val junk;\n"
      "        xs_throw(x);\n"
      "        k = xs_drive(h, perf, &junk);\n"
      "        if (k == XK_THROW && xs_exc.tag == XT_EXIT && xs_exc.p == (void *)h) { xs_catch(); return XK_DONE; }\n"
      "        if (k != XK_THROW) return XK_DONE;\n"
      "        return k;\n"
      "    }\n"
      "}\n");
    add_part("eff", "xs_handle",
      "static xs_val xs_handle(xs_frame *f, xs_val (*run)(xs_frame *), const char *const *ops, int body, int arm,\n"
      "                        int top, int ns, int lo, int hi, const int *bx) {\n"
      "    xs_hnd *h = xs_alloc(sizeof *h);\n"
      "    xs_val r;\n"
      "    h->up = xs_hnds; h->ops = ops; h->f = f; h->b = *f; h->run = run;\n"
      "    h->arm = arm; h->top = top; h->ns = ns; h->lo = lo; h->hi = hi; h->bx = bx; h->depth = xs_depth;\n"
      "    h->b.pc = body;\n"
      "    h->b.h = h;\n"
      "    h->co = xs_co_new(xs_body, h);\n"
      "    f->kind = xs_drive(h, h->co, &r);\n"
      "    f->jpc = h->jpc; f->lev = h->lev; f->jd = h->jd;\n"
      "    xs_hnds = h->up;\n"
      "    if (h->done) xs_co_free(h->co);\n"
      "    return r;\n"
      "}\n");
    add_part("eff", "xs_perform",
      "static xs_val xs_perform(const char *name, xs_val *a, int n) {\n"
      "    xs_hnd *h = xs_hnds;\n"
      "    for (; h; h = h->up) {\n"
      "        const char *const *o = h->ops;\n"
      "        while (*o && strcmp(*o, name)) o++;\n"
      "        if (*o) break;\n"
      "    }\n"
      "    if (!h) return xs_fail(\"UnhandledEffect\", \"unhandled effect: %s\", name);\n"
      "    h->eff = XS_A(0);\n"
      "    if (n > 1) { h->eff = xs_map_new(); xs_set(h->eff.m, \"__eff_args\", xs_arr_of(XT_ARR, a, n)); }\n"
      "    h->name = XS_STR(name);\n"
      "    h->perf = xs_cur;\n"
      "    xs_switch(h->wait);\n"
      "    return xs_err ? XS_NULL : h->rv;\n"
      "}\n");
    add_part("eff", "xs_resume",
      "/* resume(v) whose value the arm goes on to use. The arm's own variables\n"
      "   are kept aside: the same arm may run again before the body is done. */\n"
      "static xs_val xs_resume(xs_frame *f, xs_val v) {\n"
      "    xs_hnd *h = f->h;\n"
      "    if (f->jpc) return xs_fail(\"EffectError\", \"an arm can only resume once here\");\n"
      "    f->jpc = 1;\n"
      "    int n = h->hi - h->lo;\n"
      "    xs_val *l = xs_alloc((size_t)(n + 1) * sizeof *l), r;\n"
      "    xs_val *b[64];\n"
      "    int nb = 0, k;\n"
      "    memcpy(l, f->l + h->lo, (size_t)n * sizeof *l);\n"
      "    for (; h->bx && h->bx[nb] >= 0 && nb < 64; nb++) { b[nb] = f->b[h->bx[nb]]; f->b[h->bx[nb]] = xs_box(*b[nb]); }\n"
      "    h->rv = v;\n"
      "    k = xs_drive(h, h->perf, &r);\n"
      "    memcpy(f->l + h->lo, l, (size_t)n * sizeof *l);\n"
      "    while (nb--) f->b[h->bx[nb]] = b[nb];\n"
      "    f->kind = k == XK_DONE ? XK_DONE : XK_GONE;\n"
      "    return r;\n"
      "}\n");
    /* ---------------- task ---------------- */
    add_part("task", "xs_task",
      "/* ---- tasks: each on a stack of its own, changing over where one waits ---- */\n"
      "typedef struct xs_task {\n"
      "    int id, done, cancelled, nursery;\n"
      "    xs_val fn, result, error;\n"
      "    int errored;\n"
      "    xs_co *co;                      /* where it left off; NULL before it starts */\n"
      "    int (*ready)(void *);           /* what it's waiting for */\n"
      "    void *arg;\n"
      "    double wake;\n"
      "} xs_task;\n");
    add_part("task", "xs_main_task xs_now_task xs_tasks",
      "static xs_task xs_main_task, **xs_tasks, *xs_now_task = &xs_main_task;\n");
    add_part("task", "xs_ctasks xs_nnursery xs_ntasks xs_nursery",
      "static int xs_ntasks, xs_ctasks, xs_nursery, xs_nnursery;\n");
    add_part("task", "xs_block",
      "static void xs_block(int (*ready)(void *), void *arg, double wake);\n");
    add_part("task", "xs_task_run",
      "static void xs_task_run(void *p) {\n"
      "    xs_task *t = p;\n"
      "    xs_now_task = t;\n"
      "    xs_hnds = NULL;\n"
      "    xs_depth = 1;\n"
      "    xs_nursery = t->nursery;\n"
      "    xs_val r = xs_call(t->fn, NULL, 0);\n"
      "    if (xs_err) { t->errored = 1; t->error = xs_catch(); r = XS_NULL; }\n"
      "    t->result = r;\n"
      "    t->done = 1;\n"
      "    if (t->errored && t->nursery)\n"
      "        for (int i = 0; i < xs_ntasks; i++)\n"
      "            if (xs_tasks[i] != t && !xs_tasks[i]->done && xs_tasks[i]->nursery == t->nursery) xs_tasks[i]->cancelled = 1;\n"
      "    xs_block(NULL, NULL, 0);\n"
      "}\n");
    add_part("task", "xs_can_run",
      "static int xs_can_run(xs_task *t, double now) {\n"
      "    if (t->done && t != &xs_main_task) return 0;\n"
      "    if (t->cancelled && t->ready) return 1;\n"
      "    if (t->wake > 0) return now >= t->wake;\n"
      "    return !t->ready || t->ready(t->arg);\n"
      "}\n");
    add_part("task", "xs_nap",
      "static void xs_nap(double s) {\n"
      "#if defined(_WIN32)\n"
      "    Sleep((DWORD)(s * 1000.0 + 0.999));\n"
      "#else\n"
      "    struct timespec t = { (time_t)s, (long)((s - (double)(time_t)s) * 1e9) };\n"
      "    nanosleep(&t, NULL);\n"
      "#endif\n"
      "}\n");
    add_part("task", "xs_block",
      "/* the current task waits until ready(arg), or until wake */\n"
      "static void xs_block(int (*ready)(void *), void *arg, double wake) {\n"
      "    xs_task *me = xs_now_task;\n"
      "    int nu = xs_nursery, at = 0;\n"
      "    xs_co *mine = xs_cur;\n"
      "    me->ready = ready; me->arg = arg; me->wake = wake;\n"
      "    me->co = mine;\n"
      "    if (me != &xs_main_task) while (xs_tasks[at] != me) at++; else at = -1;\n"
      "    for (;;) {\n"
      "        double now = xs_now(), next = 0;\n"
      "        for (int k = 1; k <= xs_ntasks + 1; k++) {\n"
      "            int i = (at + 1 + k) % (xs_ntasks + 1) - 1;\n"
      "            xs_task *t = i < 0 ? &xs_main_task : xs_tasks[i];\n"
      "            if (!xs_can_run(t, now)) { if (!t->done && t->wake > 0 && (!next || t->wake < next)) next = t->wake; continue; }\n"
      "            t->ready = NULL; t->wake = 0;\n"
      "            if (t == me) return;\n"
      "            xs_now_task = t;\n"
      "            if (!t->co) t->co = xs_co_new(xs_task_run, t);\n"
      "            if (me->done && me != &xs_main_task) xs_co_free(mine);\n"
      "            xs_switch(t->co);\n"
      "            xs_now_task = me;\n"
      "            xs_nursery = nu;\n"
      "            return;\n"
      "        }\n"
      "        if (!next) { fflush(stdout); fprintf(stderr, \"xs: every task is waiting for another\\n\"); exit(1); }\n"
      "        if (next > now) xs_nap(next - now);\n"
      "    }\n"
      "}\n");
    add_part("task", "xs_cancelled",
      "static int xs_cancelled(void) { return xs_now_task->cancelled; }\n");
    add_part("task", "xs_sleep",
      "static void xs_sleep(double s) { if (s > 0) xs_block(NULL, NULL, xs_now() + s); }\n");
    add_part("task", "xs_task_of",
      "static xs_task *xs_task_of(xs_val v) {\n"
      "    xs_val *id = v.tag == XT_MAP ? xs_get(v.m, \"_task_id\") : NULL;\n"
      "    return id && id->tag == XT_INT && id->i > 0 && id->i <= xs_ntasks ? xs_tasks[id->i - 1] : NULL;\n"
      "}\n");
    add_part("task", "xs_spawn",
      "static xs_val xs_spawn(xs_val f) {\n"
      "    xs_val r = xs_map_new();\n"
      "    if (f.tag == XT_MAP && xs_get(f.m, \"__actor_name\")) {\n"
      "        xs_val *st = xs_get(f.m, \"__state\"), *ms = xs_get(f.m, \"__methods\");\n"
      "        if (st && st->tag == XT_MAP)\n"
      "            for (int i = 0; i < st->m->cap; i++) if (st->m->k[i]) xs_set(r.m, st->m->k[i], st->m->v[i]);\n"
      "        if (ms) xs_set(r.m, \"__methods\", *ms);\n"
      "        xs_set(r.m, \"__type\", *xs_get(f.m, \"__actor_name\"));\n"
      "        return r;\n"
      "    }\n"
      "    if (f.tag != XT_FN || f.c->p->arity > 0) {\n"
      "        xs_set(r.m, \"_status\", XS_STR(\"done\"));\n"
      "        xs_set(r.m, \"_result\", f.tag == XT_FN ? XS_NULL : f.tag == XT_NAT ? xs_call(f, NULL, 0) : f);\n"
      "        return r;\n"
      "    }\n"
      "    xs_task *t = xs_alloc(sizeof *t);\n"
      "    if (xs_ntasks == xs_ctasks) { xs_ctasks = xs_ctasks ? xs_ctasks * 2 : 16; xs_tasks = xs_realloc(xs_tasks, (size_t)xs_ctasks * sizeof *xs_tasks); }\n"
      "    xs_tasks[xs_ntasks++] = t;\n"
      "    t->id = xs_ntasks; t->fn = f; t->nursery = xs_nursery;\n"
      "    xs_set(r.m, \"_task_id\", XS_INT(t->id));\n"
      "    xs_set(r.m, \"_kind\", XS_STR(\"task\"));\n"
      "    xs_set(r.m, \"__is_future\", XS_BOOL(1));\n"
      "    return r;\n"
      "}\n");
    add_part("task", "xs_is_done",
      "static int xs_is_done(void *t) { return ((xs_task *)t)->done; }\n");
    add_part("task", "xs_join",
      "static xs_val xs_join(xs_task *t, xs_val *err) {\n"
      "    if (!t->done) xs_block(xs_is_done, t, 0);\n"
      "    err->tag = XT_UNSET;\n"
      "    if (t->errored) { *err = t->error; t->errored = 0; }\n"
      "    return t->result;\n"
      "}\n");
    add_part("task", "xs_await",
      "static xs_val xs_await(xs_val v) {\n"
      "    xs_task *t = xs_task_of(v);\n"
      "    xs_val e, r;\n"
      "    if (v.tag == XT_NAT) return xs_call(v, NULL, 0);\n"
      "    const char *st = v.tag == XT_MAP ? xs_sget(v.m, \"_status\") : NULL;\n"
      "    if (t && !(st && (!strcmp(st, \"done\") || !strcmp(st, \"error\")))) {   /* else awaited before */\n"
      "        r = xs_join(t, &e);\n"
      "        xs_set(v.m, \"_status\", XS_STR(e.tag == XT_UNSET ? \"done\" : \"error\"));\n"
      "        if (e.tag != XT_UNSET) { xs_set(v.m, \"_error\", e); return xs_throw(e); }\n"
      "        xs_set(v.m, \"_result\", r);\n"
      "        return r;\n"
      "    }\n"
      "    if (st && (!strcmp(st, \"rejected\") || !strcmp(st, \"error\"))) { xs_val *x = xs_get(v.m, \"_error\"); return xs_throw(x ? *x : XS_NULL); }\n"
      "    xs_val *x = v.tag == XT_MAP ? xs_get(v.m, \"_result\") : NULL;\n"
      "    return x ? *x : st && (!strcmp(st, \"done\") || !strcmp(st, \"resolved\")) ? XS_NULL : v;\n"
      "}\n");
    add_part("task", "xs_nups",
      "static int *xs_nups;\n");
    add_part("task", "xs_nursery_begin",
      "static int xs_nursery_begin(void) {\n"
      "    xs_nups = xs_realloc(xs_nups, (size_t)(xs_nnursery + 2) * sizeof(int));\n"
      "    xs_nups[++xs_nnursery] = xs_nursery;\n"
      "    return xs_nursery = xs_nnursery;\n"
      "}\n");
    add_part("task", "xs_nursery_end",
      "/* waits for what the block started; its first real error is the block's */\n"
      "static void xs_nursery_end(int me) {\n"
      "    for (int i = 0; i < xs_ntasks; i++) {\n"
      "        xs_val e;\n"
      "        if (xs_tasks[i]->nursery != me) continue;\n"
      "        xs_join(xs_tasks[i], &e);\n"
      "        if (e.tag == XT_UNSET) continue;\n"
      "        const char *k = e.tag == XT_MAP ? xs_sget(e.m, \"kind\") : NULL, *k0 = xs_err && xs_exc.tag == XT_MAP ? xs_sget(xs_exc.m, \"kind\") : NULL;\n"
      "        if (k && !strcmp(k, \"Cancelled\")) continue;\n"
      "        if (!xs_err) xs_throw(e);\n"
      "        else if (k0 && !strcmp(k0, \"Cancelled\")) xs_exc = e;\n"
      "    }\n"
      "    xs_nursery = xs_nups[me];\n"
      "}\n");
    add_part("task", "xs_drain",
      "/* at the end of the program: let the rest finish */\n"
      "static void xs_drain(void) {\n"
      "    for (int i = 0; i < xs_ntasks; i++) {\n"
      "        xs_task *t = xs_tasks[i];\n"
      "        if (!t->done) xs_block(xs_is_done, t, 0);\n"
      "        if (!t->errored) continue;\n"
      "        const char *m = t->error.tag == XT_STR ? t->error.s : t->error.tag == XT_MAP ? xs_sget(t->error.m, \"message\") : NULL;\n"
      "        fflush(stdout);\n"
      "        fprintf(stderr, \"uncaught in spawn: %s\\n\", m ? m : \"<error>\");\n"
      "        xs_failed = 1;\n"
      "    }\n"
      "}\n");
    add_part("task", "xs_send",
      "static xs_val xs_send(xs_val o, xs_val m) {\n"
      "    xs_val *ms = o.tag == XT_MAP ? xs_get(o.m, \"__methods\") : NULL, *f = ms && ms->tag == XT_MAP ? xs_get(ms->m, \"handle\") : NULL;\n"
      "    return f && f->tag == XT_FN ? xs_call(*f, (xs_val[]){o, m}, 2) : XS_NULL;\n"
      "}\n");
    add_part("task", "xs_chan",
      "/* channels: a map whose _chan_id finds the rest */\n"
      "typedef struct { int cap, closed; xs_arr *q; } xs_chan;\n");
    add_part("task", "xs_chans",
      "static xs_chan **xs_chans;\n");
    add_part("task", "xs_nchans",
      "static int xs_nchans;\n");
    add_part("task", "xs_chan_make",
      "static xs_val xs_chan_make(int64_t cap, int tag) {\n"
      "    xs_val c = xs_map_new(), q = xs_arr_new(0);\n"
      "    xs_chans = xs_realloc(xs_chans, (size_t)(xs_nchans + 1) * sizeof *xs_chans);\n"
      "    xs_chan *h = xs_chans[xs_nchans] = xs_alloc(sizeof *h);\n"
      "    h->cap = cap > 0 ? (int)cap : 0;\n"
      "    h->q = q.a;\n"
      "    if (tag == XT_MAP) xs_set(c.m, \"__type\", XS_STR(\"channel\"));\n"
      "    xs_set(c.m, \"_buf\", q);\n"
      "    xs_set(c.m, \"_chan_id\", XS_INT(xs_nchans++));\n"
      "    xs_set(c.m, \"_cap\", XS_INT(cap));\n"
      "    c.tag = tag;\n"
      "    return c;\n"
      "}\n");
    add_part("task", "xs_b_channel",
      "XS_FN(xs_b_channel) { return xs_chan_make(xs_argi(a, n, 0, 0), XT_MAP); }\n");
    add_part("task", "xs_chan_of",
      "static xs_chan *xs_chan_of(xs_val v) {\n"
      "    xs_val *c = xs_is_map(v) ? xs_get(v.m, \"_chan_id\") : NULL;\n"
      "    return c && c->tag == XT_INT && c->i >= 0 && c->i < xs_nchans ? xs_chans[c->i] : NULL;\n"
      "}\n");
    add_part("task", "xs_has_room",
      "static int xs_has_room(void *p) { xs_chan *c = p; return c->closed || c->q->n < c->cap; }\n");
    add_part("task", "xs_has_item",
      "static int xs_has_item(void *p) { xs_chan *c = p; return c->closed || c->q->n > 0; }\n");
    add_part("task", "xs_chan_recv",
      "static xs_val xs_chan_recv(xs_val v) {\n"
      "    xs_chan *c = xs_chan_of(v);\n"
      "    if (!c) return XS_NULL;\n"
      "    if (!c->q->n && !c->closed) xs_block(xs_has_item, c, 0);\n"
      "    return xs_take_at(c->q, 0);\n"
      "}\n");
    add_part("task", "xs_chan_method",
      "static int xs_chan_method(xs_val o, int id, xs_val *a, int n, xs_val *r) {\n"
      "    xs_chan *c = xs_chan_of(o);\n"
      "    *r = XS_NULL;\n"
      "    if (!c) return 0;\n"
      "    switch (id) {\n"
      "    case XM_send:\n"
      "        if (n < 1) return 0;\n"
      "        if (!c->closed && c->cap > 0 && c->q->n >= c->cap) xs_block(xs_has_room, c, 0);\n"
      "        if (c->closed) xs_fail(\"ChannelClosed\", \"send on closed channel\");\n"
      "        else xs_push(c->q, a[0]);\n"
      "        return 1;\n"
      "    case XM_recv: *r = xs_chan_recv(o); return 1;\n"
      "    case XM_try_recv: *r = xs_take_at(c->q, 0); return 1;\n"
      "    case XM_recv_pair: {\n"
      "        xs_val v = xs_chan_recv(o);\n"
      "        *r = xs_pair(v, XS_BOOL(!(v.tag == XT_NULL && c->closed && !c->q->n)));\n"
      "        return 1;\n"
      "    }\n"
      "    case XM_close: c->closed = 1; return 1;\n"
      "    case XM_is_closed: *r = XS_BOOL(c->closed); return 1;\n"
      "    case XM_len: case XM_size: case XM_length: *r = XS_INT(c->q->n); return 1;\n"
      "    case XM_count: if (n) return 0; *r = XS_INT(c->q->n); return 1;\n"
      "    case XM_cap: *r = XS_INT(c->cap); return 1;\n"
      "    case XM_is_empty: *r = XS_BOOL(!c->q->n); return 1;\n"
      "    case XM_is_full: *r = XS_BOOL(c->cap > 0 && c->q->n >= c->cap); return 1;\n"
      "    default: return 0;\n"
      "    }\n"
      "}\n");
    add_part("task", "xs_b_select",
      "/* the first of some channels and tasks that has something, or null */\n"
      "XS_FN(xs_b_select) {\n"
      "    if (!n || a[0].tag != XT_ARR) return XS_NULL;\n"
      "    for (int i = 0; i < a[0].a->n; i++) {\n"
      "        xs_val v = a[0].a->v[i], got = XS_NULL, *p;\n"
      "        xs_chan *c = xs_chan_of(v);\n"
      "        if (c ? c->q->n > 0 : (p = xs_is_map(v) ? xs_get(v.m, \"_result\") : NULL) != NULL) {\n"
      "            got = c ? xs_take_at(c->q, 0) : *p;\n"
      "            xs_val m = xs_map_new();\n"
      "            xs_set(m.m, \"index\", XS_INT(i));\n"
      "            xs_set(m.m, \"value\", got);\n"
      "            return m;\n"
      "        }\n"
      "    }\n"
      "    return XS_NULL;\n"
      "}\n");
    /* ---------------- async ---------------- */
    add_part("async", "xs_a_task",
      "/* ---- async ---- */\n"
      "static xs_val xs_a_task(const char *st, const char *k, xs_val v) {\n"
      "    xs_val t = xs_map_new();\n"
      "    xs_set(t.m, \"_status\", XS_STR(st));\n"
      "    xs_set(t.m, k, v);\n"
      "    return t;\n"
      "}\n");
    add_part("async", "xs_async_spawn",
      "XS_FN(xs_async_spawn) {\n"
      "    if (!n || !xs_callable(a[0])) return xs_a_task(\"rejected\", \"_error\", XS_STR(\"spawn requires a callable\"));\n"
      "    xs_val r = xs_call(a[0], a + 1, n - 1);\n"
      "    if (xs_err == 2) return XS_NULL;\n"
      "    return xs_err ? xs_a_task(\"rejected\", \"_error\", xs_catch()) : xs_a_task(\"resolved\", \"_result\", r);\n"
      "}\n");
    add_part("async", "xs_async_sleep",
      "/* nothing else runs meanwhile, unlike time.sleep */\n"
      "XS_FN(xs_async_sleep) { if (n && xs_secs(a[0]) > 0) xs_nap(xs_secs(a[0])); return XS_NULL; }\n");
    add_part("async", "xs_async_resolve",
      "XS_FN(xs_async_resolve) { return xs_a_task(\"resolved\", \"_result\", XS_A(0)); }\n");
    add_part("async", "xs_async_reject",
      "XS_FN(xs_async_reject) { return xs_a_task(\"rejected\", \"_error\", n ? a[0] : XS_STR(\"rejected\")); }\n");
    add_part("async", "XS_CH",
      "#define XS_CH(name, id) XS_FN(name) { xs_val r; return n && xs_chan_method(a[0], id, a + 1, n - 1, &r) ? r : XS_NULL; }\n");
    add_part("async", "xs_ch_send",
      "XS_CH(xs_ch_send, XM_send)\n");
    add_part("async", "xs_ch_recv",
      "XS_CH(xs_ch_recv, XM_recv)\n");
    add_part("async", "xs_ch_recv_pair",
      "XS_CH(xs_ch_recv_pair, XM_recv_pair)\n");
    add_part("async", "xs_ch_try_recv",
      "XS_CH(xs_ch_try_recv, XM_try_recv)\n");
    add_part("async", "xs_ch_close",
      "XS_CH(xs_ch_close, XM_close)\n");
    add_part("async", "xs_ch_is_closed",
      "XS_CH(xs_ch_is_closed, XM_is_closed)\n");
    add_part("async", "xs_ch_len",
      "XS_CH(xs_ch_len, XM_len)\n");
    add_part("async", "xs_ch_cap",
      "XS_CH(xs_ch_cap, XM_cap)\n");
    add_part("async", "xs_ch_is_empty",
      "XS_CH(xs_ch_is_empty, XM_is_empty)\n");
    add_part("async", "xs_ch_is_full",
      "XS_CH(xs_ch_is_full, XM_is_full)\n");
    add_part("async", "xs_async_channel",
      "XS_FN(xs_async_channel) {\n"
      "    static const struct { const char *k; xs_nat f; } m[] = { {\"send\", xs_ch_send}, {\"recv\", xs_ch_recv}, {\"recv_pair\", xs_ch_recv_pair},\n"
      "        {\"try_recv\", xs_ch_try_recv}, {\"close\", xs_ch_close}, {\"is_closed\", xs_ch_is_closed}, {\"len\", xs_ch_len}, {\"cap\", xs_ch_cap},\n"
      "        {\"is_empty\", xs_ch_is_empty}, {\"is_full\", xs_ch_is_full} };\n"
      "    xs_val c = xs_chan_make(xs_argi(a, n, 0, 0), XT_MOD);\n"
      "    for (size_t i = 0; i < sizeof m / sizeof *m; i++) xs_set(c.m, m[i].k, XS_NAT(m[i].f));\n"
      "    return c;\n"
      "}\n");
    add_part("async", "xs_async_select",
      "#define xs_async_select xs_b_select\n");
    add_part("async", "xs_async_all",
      "XS_FN(xs_async_all) {\n"
      "    xs_val r = xs_arr_new(0), first = XS_NULL;\n"
      "    int bad = 0;\n"
      "    if (!n || a[0].tag != XT_ARR) return r;\n"
      "    for (int i = 0; i < a[0].a->n; i++) {\n"
      "        xs_push(r.a, xs_await(a[0].a->v[i]));\n"
      "        if (xs_err) { xs_val e = xs_catch(); if (!bad) first = e; bad = 1; }\n"
      "    }\n"
      "    return bad ? xs_throw(first) : r;\n"
      "}\n");
    add_part("async", "xs_a_first",
      "static int xs_a_first(xs_arr *t) {\n"
      "    for (int i = 0; i < t->n; i++) { xs_task *k = xs_task_of(t->v[i]); if (!k || k->done) return i; }\n"
      "    return -1;\n"
      "}\n");
    add_part("async", "xs_a_ready",
      "static int xs_a_ready(void *p) { return xs_a_first(p) >= 0; }\n");
    add_part("async", "xs_async_race",
      "XS_FN(xs_async_race) {\n"
      "    if (!n || a[0].tag != XT_ARR || !a[0].a->n) return XS_NULL;\n"
      "    if (!xs_a_ready(a[0].a)) xs_block(xs_a_ready, a[0].a, 0);\n"
      "    int i = xs_a_first(a[0].a);\n"
      "    return i < 0 ? XS_NULL : xs_await(a[0].a->v[i]);\n"
      "}\n");
    /* ---------------- collections ---------------- */
    add_part("collections", "xs_coll",
      "/* ---- collections: maps with their kind in _type ---- */\n"
      "static xs_val xs_coll(const char *type, xs_val data) {\n"
      "    xs_val m = xs_map_new();\n"
      "    xs_set(m.m, \"_type\", XS_STR(type));\n"
      "    if (!strcmp(type, \"OrderedMap\")) xs_set(m.m, \"_keys\", xs_arr_new(0));\n"
      "    if (data.tag != XT_NULL) xs_set(m.m, \"_data\", data);\n"
      "    return m;\n"
      "}\n");
    add_part("collections", "xs_c_arr",
      "static xs_val xs_c_arr(xs_val *a, int n) { return n && a[0].tag == XT_ARR ? xs_arr_of(XT_ARR, a[0].a->v, a[0].a->n) : xs_arr_new(0); }\n");
    add_part("collections", "xs_collections_Stack",
      "XS_FN(xs_collections_Stack) { return xs_coll(\"Stack\", xs_c_arr(a, n)); }\n");
    add_part("collections", "xs_collections_Deque",
      "XS_FN(xs_collections_Deque) { return xs_coll(\"Deque\", xs_c_arr(a, n)); }\n");
    add_part("collections", "xs_collections_PriorityQueue",
      "XS_FN(xs_collections_PriorityQueue) { (void)a; (void)n; return xs_coll(\"PriorityQueue\", xs_arr_new(0)); }\n");
    add_part("collections", "xs_collections_OrderedMap",
      "XS_FN(xs_collections_OrderedMap) { (void)a; (void)n; return xs_coll(\"OrderedMap\", xs_map_new()); }\n");
    add_part("collections", "xs_collections_Set",
      "XS_FN(xs_collections_Set) {\n"
      "    xs_val d = xs_map_new();\n"
      "    if (n && a[0].tag == XT_ARR) for (int i = 0; i < a[0].a->n; i++) xs_set(d.m, xs_show(a[0].a->v[i]), XS_BOOL(1));\n"
      "    return xs_coll(\"Set\", d);\n"
      "}\n");
    add_part("collections", "xs_c_count",
      "static void xs_c_count(xs_val *a, int n, xs_map *m) {\n"
      "    if (!n || a[0].tag != XT_ARR) return;\n"
      "    for (int i = 0; i < a[0].a->n; i++) {\n"
      "        char *k = xs_show(a[0].a->v[i]);\n"
      "        xs_val *c = xs_get(m, k);\n"
      "        xs_set(m, k, XS_INT(c && c->tag == XT_INT ? c->i + 1 : 1));\n"
      "    }\n"
      "}\n");
    add_part("collections", "xs_collections_Counter",
      "XS_FN(xs_collections_Counter) { xs_val m = xs_coll(\"Counter\", XS_NULL); xs_c_count(a, n, m.m); return m; }\n");
    add_part("collections", "xs_collections_counter",
      "XS_FN(xs_collections_counter) { xs_val m = xs_map_new(); xs_c_count(a, n, m.m); return m; }\n");
    add_part("collections", "xs_collections_deque",
      "XS_FN(xs_collections_deque) { (void)a; (void)n; return xs_arr_new(0); }\n");
    add_part("collections", "xs_collections_set",
      "XS_FN(xs_collections_set) {\n"
      "    xs_val r = xs_arr_new(0), seen = xs_map_new();\n"
      "    for (int i = 0; n && a[0].tag == XT_ARR && i < a[0].a->n; i++) {\n"
      "        char *k = xs_show(a[0].a->v[i]);\n"
      "        if (xs_get(seen.m, k)) continue;\n"
      "        xs_set(seen.m, k, XS_BOOL(1));\n"
      "        xs_push(r.a, a[0].a->v[i]);\n"
      "    }\n"
      "    return r;\n"
      "}\n");
    add_part("collections", "xs_c_is",
      "/* m is one of the names */\n"
      "static int xs_c_is(const char *m, const char *names) {\n"
      "    size_t l = strlen(m);\n"
      "    for (const char *p = names; (p = strstr(p, m)); p += l) if ((p == names || p[-1] == ' ') && (p[l] == ' ' || !p[l])) return 1;\n"
      "    return 0;\n"
      "}\n");
    add_part("collections", "xs_c_set",
      "static int xs_c_set(xs_map *s, const char *m, xs_val *a, int n, xs_val *r) {\n"
      "    xs_val x = XS_A(0);\n"
      "    if (xs_c_is(m, \"add\")) { if (n) xs_set(s, xs_show(x), XS_BOOL(1)); }\n"
      "    else if (xs_c_is(m, \"remove\")) { if (n) xs_del(s, xs_show(x)); }\n"
      "    else if (xs_c_is(m, \"has contains includes\")) *r = XS_BOOL(n && xs_get(s, xs_show(x)));\n"
      "    else if (xs_c_is(m, \"len size\")) *r = XS_INT(s->len);\n"
      "    else if (xs_c_is(m, \"is_empty\")) *r = XS_BOOL(!s->len);\n"
      "    else if (xs_c_is(m, \"to_array\")) { *r = xs_arr_new(0); XS_EACH(s, k, v) { (void)v; xs_push(r->a, XS_STR(k)); } }\n"
      "    else if (xs_c_is(m, \"clear\")) { memset(s->k, 0, (size_t)s->cap * sizeof(char *)); s->len = 0; }\n"
      "    else if (xs_c_is(m, \"union intersection difference\")) {\n"
      "        xs_val d = xs_map_new(), *od = x.tag == XT_MAP ? xs_get(x.m, \"_data\") : NULL;\n"
      "        xs_map *w = od && od->tag == XT_MAP ? od->m : NULL;\n"
      "        XS_EACH(s, k, v) { int in = w && xs_get(w, k); if (*m == 'u' || (*m == 'i' ? in : !in)) xs_set(d.m, k, v); }\n"
      "        if (*m == 'u' && w) XS_EACH(w, k, v) xs_set(d.m, k, v);\n"
      "        *r = xs_coll(\"Set\", d);\n"
      "    } else return 0;\n"
      "    return 1;\n"
      "}\n");
    add_part("collections", "xs_c_omap",
      "static int xs_c_omap(xs_arr *ks, xs_map *d, const char *m, xs_val *a, int n, xs_val *r) {\n"
      "    const char *k = n && a[0].tag == XT_STR ? a[0].s : NULL;\n"
      "    xs_val *v;\n"
      "    if (xs_c_is(m, \"set insert\")) {\n"
      "        if (n < 2 || !k) return 1;\n"
      "        if (!xs_get(d, k)) xs_push(ks, a[0]);\n"
      "        xs_set(d, k, a[1]);\n"
      "    } else if (xs_c_is(m, \"get\") && k) { v = xs_get(d, k); *r = v ? *v : XS_A(1); }\n"
      "    else if (xs_c_is(m, \"keys\")) *r = xs_arr_of(XT_ARR, ks->v, ks->n);\n"
      "    else if (xs_c_is(m, \"values entries items\")) {\n"
      "        *r = xs_arr_new(0);\n"
      "        for (int i = 0; i < ks->n; i++) {\n"
      "            v = xs_get(d, ks->v[i].s);\n"
      "            xs_push(r->a, *m == 'v' ? (v ? *v : XS_NULL) : xs_pair(ks->v[i], v ? *v : XS_NULL));\n"
      "        }\n"
      "    } else if (xs_c_is(m, \"len size\")) *r = XS_INT(ks->n);\n"
      "    else if (xs_c_is(m, \"contains has_key includes\")) *r = XS_BOOL(k && xs_get(d, k));\n"
      "    else return 0;\n"
      "    return 1;\n"
      "}\n");
    add_part("collections", "xs_c_counter",
      "static int xs_c_counter(xs_map *c, const char *m, xs_val *r) {\n"
      "    int64_t t = 0;\n"
      "    if (!xs_c_is(m, \"keys values len size total\")) return 0;\n"
      "    *r = xs_arr_new(0);\n"
      "    XS_EACH(c, k, v) if (strcmp(k, \"_type\")) {\n"
      "        xs_push(r->a, *m == 'k' ? XS_STR(k) : v);\n"
      "        if (v.tag == XT_INT) t += v.i;\n"
      "    }\n"
      "    if (!strcmp(m, \"total\")) *r = XS_INT(t);\n"
      "    else if (xs_c_is(m, \"len size\")) *r = XS_INT(r->a->n);\n"
      "    return 1;\n"
      "}\n");
    add_part("collections", "xs_c_queue",
      "static int xs_c_queue(xs_arr *d, const char *m, xs_val *a, int n, xs_val *r) {\n"
      "    if (xs_c_is(m, \"push\") && n) {\n"
      "        double p = n > 1 && (a[1].tag == XT_INT || a[1].tag == XT_FLOAT) ? xs_d(a[1]) : 0.0;\n"
      "        int at = 0;\n"
      "        while (at < d->n && p <= xs_d(d->v[at].a->v[1])) at++;\n"
      "        xs_insert(d, at, xs_arr_of(XT_ARR, (xs_val[]){a[0], XS_FLOAT(p)}, 2));\n"
      "    } else if (xs_c_is(m, \"pop\")) { if (d->n) *r = xs_take_at(d, 0).a->v[0]; }\n"
      "    else if (xs_c_is(m, \"peek\")) { if (d->n) *r = d->v[0].a->v[0]; }\n"
      "    else if (xs_c_is(m, \"len\")) *r = XS_INT(d->n);\n"
      "    else if (xs_c_is(m, \"is_empty\")) *r = XS_BOOL(!d->n);\n"
      "    else return 0;\n"
      "    return 1;\n"
      "}\n");
    add_part("collections", "xs_c_list",
      "static int xs_c_list(xs_arr *d, int deque, const char *m, xs_val *a, int n, xs_val *r) {\n"
      "    if (xs_c_is(m, deque ? \"push push_back append\" : \"push\")) { if (n) xs_push(d, a[0]); }\n"
      "    else if (xs_c_is(m, deque ? \"pop pop_back\" : \"pop\")) *r = xs_take_at(d, d->n - 1);\n"
      "    else if (xs_c_is(m, deque ? \"back last\" : \"peek\")) *r = d->n ? d->v[d->n - 1] : XS_NULL;\n"
      "    else if (deque && xs_c_is(m, \"push_front\")) { if (n) xs_insert(d, 0, a[0]); }\n"
      "    else if (deque && xs_c_is(m, \"pop_front\")) *r = xs_take_at(d, 0);\n"
      "    else if (deque && xs_c_is(m, \"front first\")) *r = d->n ? d->v[0] : XS_NULL;\n"
      "    else if (xs_c_is(m, \"len size\")) *r = XS_INT(d->n);\n"
      "    else if (xs_c_is(m, \"is_empty\")) *r = XS_BOOL(!d->n);\n"
      "    else if (xs_c_is(m, \"to_array\")) *r = xs_arr_of(XT_ARR, d->v, d->n);\n"
      "    else if (!deque && xs_c_is(m, \"clear\")) d->n = 0;\n"
      "    else return 0;\n"
      "    return 1;\n"
      "}\n");
    add_part("collections", "xs_coll_method",
      "static int xs_coll_method(xs_val o, const char *type, const char *m, xs_val *a, int n, xs_val *r) {\n"
      "    xs_val *d = xs_get(o.m, \"_data\"), *k = xs_get(o.m, \"_keys\");\n"
      "    *r = XS_NULL;\n"
      "    if (!strcmp(type, \"Counter\")) return xs_c_counter(o.m, m, r);\n"
      "    if (!d) return 0;\n"
      "    if (d->tag == XT_MAP) {\n"
      "        if (!strcmp(type, \"Set\")) return xs_c_set(d->m, m, a, n, r);\n"
      "        return !strcmp(type, \"OrderedMap\") && k && k->tag == XT_ARR && xs_c_omap(k->a, d->m, m, a, n, r);\n"
      "    }\n"
      "    if (d->tag != XT_ARR) return 0;\n"
      "    if (!strcmp(type, \"PriorityQueue\")) return xs_c_queue(d->a, m, a, n, r);\n"
      "    return (!strcmp(type, \"Deque\") || !strcmp(type, \"Stack\")) && xs_c_list(d->a, *type == 'D', m, a, n, r);\n"
      "}\n");
    /* ---------------- csv ---------------- */
    add_part("csv", "xs_csv_sep",
      "/* ---- csv ---- */\n"
      "static char xs_csv_sep(xs_val *a, int n) { return n > 1 && a[1].tag == XT_STR && a[1].s[0] ? a[1].s[0] : ','; }\n");
    add_part("csv", "xs_csv_row",
      "static xs_val xs_csv_row(const char **p, char sep) {\n"
      "    const char *s = *p;\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    while (*s && *s != '\\n' && *s != '\\r') {\n"
      "        if (*s == '\"') {\n"
      "            xs_sb b = {0};\n"
      "            for (s++; *s && !(*s == '\"' && s[1] != '\"'); s++) { if (*s == '\"') s++; xs_sbc(&b, *s); }\n"
      "            if (*s) s++;\n"
      "            xs_push(r.a, XS_STR(xs_sbz(&b)));\n"
      "        } else {\n"
      "            const char *b = s;\n"
      "            while (*s && *s != sep && *s != '\\n' && *s != '\\r') s++;\n"
      "            xs_push(r.a, xs_strn(b, (size_t)(s - b)));\n"
      "        }\n"
      "        if (*s != sep) break;\n"
      "        s++;\n"
      "    }\n"
      "    *p = s;\n"
      "    return r;\n"
      "}\n");
    add_part("csv", "xs_csv_nl",
      "static const char *xs_csv_nl(const char *s) { while (*s == '\\r' || *s == '\\n') s++; return s; }\n");
    add_part("csv", "xs_csv_parse",
      "XS_FN(xs_csv_parse) {\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    for (const char *s = n && a[0].tag == XT_STR ? a[0].s : \"\"; *s;) {\n"
      "        const char *was = s;\n"
      "        xs_push(r.a, xs_csv_row(&s, xs_csv_sep(a, n)));\n"
      "        s = xs_csv_nl(s);\n"
      "        if (s == was) break;\n"
      "    }\n"
      "    return r;\n"
      "}\n");
    add_part("csv", "xs_csv_parse_with_headers",
      "XS_FN(xs_csv_parse_with_headers) {\n"
      "    xs_val rows = xs_csv_parse(a, n), r = xs_arr_new(0);\n"
      "    for (int i = 1; i < rows.a->n; i++) {\n"
      "        xs_val m = xs_map_new();\n"
      "        xs_arr *h = rows.a->v[0].a, *v = rows.a->v[i].a;\n"
      "        for (int k = 0; k < h->n && k < v->n; k++) xs_set(m.m, h->v[k].s, v->v[k]);\n"
      "        xs_push(r.a, m);\n"
      "    }\n"
      "    return r;\n"
      "}\n");
    add_part("csv", "xs_csv_stringify",
      "XS_FN(xs_csv_stringify) {\n"
      "    xs_sb b = {0};\n"
      "    char sep = xs_csv_sep(a, n);\n"
      "    if (!n || a[0].tag != XT_ARR) return XS_STR(\"\");\n"
      "    for (int i = 0; i < a[0].a->n; i++) {\n"
      "        xs_val w = a[0].a->v[i];\n"
      "        if (i) xs_sbc(&b, '\\n');\n"
      "        for (int k = 0; w.tag == XT_ARR && k < w.a->n; k++) {\n"
      "            const char *s = xs_show(w.a->v[k]);\n"
      "            if (k) xs_sbc(&b, sep);\n"
      "            if (!strchr(s, sep) && !strchr(s, '\"') && !strchr(s, '\\n')) { xs_sbs(&b, s); continue; }\n"
      "            xs_sbc(&b, '\"');\n"
      "            for (; *s; s++) { if (*s == '\"') xs_sbc(&b, '\"'); xs_sbc(&b, *s); }\n"
      "            xs_sbc(&b, '\"');\n"
      "        }\n"
      "    }\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("csv", "xs_csv_stringify_with_headers",
      "XS_FN(xs_csv_stringify_with_headers) {\n"
      "    if (n < 2 || a[0].tag != XT_ARR || a[1].tag != XT_ARR) return XS_STR(\"\");\n"
      "    xs_val all = xs_arr_new(0);\n"
      "    xs_push(all.a, a[0]);\n"
      "    for (int i = 0; i < a[1].a->n; i++) xs_push(all.a, a[1].a->v[i]);\n"
      "    return xs_csv_stringify(&all, 1);\n"
      "}\n");
    /* ---------------- db ---------------- */
    add_part("db", "xs_ieq",
      "/* ---- db: tables in memory, and the little SQL it takes ---- */\n"
      "static int xs_ieq(const char *a, const char *b, size_t n) {\n"
      "    for (size_t i = 0; i < n; i++) if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i]) || !a[i]) return 0;\n"
      "    return 1;\n"
      "}\n");
    add_part("db", "xs_db_ws",
      "static const char *xs_db_ws(const char *s) { while (*s && isspace((unsigned char)*s)) s++; return s; }\n");
    add_part("db", "xs_db_kw",
      "static const char *xs_db_kw(const char *s, const char *kw) {\n"
      "    size_t k = strlen(kw);\n"
      "    s = xs_db_ws(s);\n"
      "    return xs_ieq(s, kw, k) && (!s[k] || isspace((unsigned char)s[k]) || s[k] == '(') ? s + k : NULL;\n"
      "}\n");
    add_part("db", "xs_db_id",
      "static char *xs_db_id(const char **p) {\n"
      "    const char *s = xs_db_ws(*p), *b = s;\n"
      "    while (*s && !isspace((unsigned char)*s) && !strchr(\"(),;\", *s)) s++;\n"
      "    *p = s;\n"
      "    return xs_sdupn(b, (size_t)(s - b));\n"
      "}\n");
    add_part("db", "xs_db_col",
      "static char *xs_db_col(int i) { char b[32]; snprintf(b, sizeof b, \"c%d\", i); return xs_sdup(b); }\n");
    add_part("db", "xs_db_key",
      "/* rows keep their columns as c0, c1 ...; a declared name finds its place */\n"
      "static const char *xs_db_key(xs_val *names, const char *name) {\n"
      "    for (int i = 0; names && i < names->a->n; i++)\n"
      "        if (strlen(names->a->v[i].s) == strlen(name) && xs_ieq(names->a->v[i].s, name, strlen(name))) return xs_db_col(i);\n"
      "    return name;\n"
      "}\n");
    add_part("db", "xs_db_pick",
      "static int xs_db_pick(xs_val *names, xs_map *row, const char *cols, xs_val *out) {\n"
      "    *out = xs_map_new();\n"
      "    if (!cols) {\n"
      "        XS_EACH(row, k, v) xs_set(out->m, k, v);\n"
      "        for (int i = 0; names && i < names->a->n; i++) { xs_val *v = xs_get(row, xs_db_col(i)); xs_set(out->m, names->a->v[i].s, v ? *v : XS_NULL); }\n"
      "        return 1;\n"
      "    }\n"
      "    for (;; cols++) {\n"
      "        char *name = xs_db_id(&cols);\n"
      "        const char *key = xs_db_key(names, name);\n"
      "        xs_val *v = xs_get(row, key);\n"
      "        if (!name[0] || (!v && !strcmp(name, key))) return 0;\n"
      "        xs_set(out->m, name, v ? *v : XS_NULL);\n"
      "        cols = xs_db_ws(cols);\n"
      "        if (*cols != ',') return 1;\n"
      "    }\n"
      "}\n");
    add_part("db", "xs_db_where",
      "/* WHERE col = value; 0 when there's none */\n"
      "static int xs_db_where(const char *s, xs_val *names, const char **key, char **val) {\n"
      "    s = xs_db_kw(s, \"WHERE\");\n"
      "    if (!s) return 0;\n"
      "    *key = xs_db_key(names, xs_db_id(&s));\n"
      "    s = xs_db_ws(s);\n"
      "    if (*s == '=') s++;\n"
      "    s = xs_db_ws(s);\n"
      "    const char *b = s;\n"
      "    if (*s == '\\'' || *s == '\"') { for (b = ++s; *s && *s != b[-1]; s++) { } }\n"
      "    else while (*s && !isspace((unsigned char)*s) && *s != ';') s++;\n"
      "    *val = xs_sdupn(b, (size_t)(s - b));\n"
      "    return 1;\n"
      "}\n");
    add_part("db", "xs_db_run",
      "static xs_val xs_db_run(xs_val db, const char *sql) {\n"
      "    xs_val *tp = xs_get(db.m, \"_tables\"), *sp = xs_get(db.m, \"_schemas\"), *t, *names;\n"
      "    const char *s, *cols = NULL, *key;\n"
      "    char *name, *val;\n"
      "    if (!tp || !xs_is_map(*tp)) return XS_STR(\"error: corrupt db (no _tables)\");\n"
      "    if ((s = xs_db_kw(sql, \"CREATE\"))) {\n"
      "        if (!(s = xs_db_kw(s, \"TABLE\"))) return XS_STR(\"error: expected TABLE after CREATE\");\n"
      "        name = xs_db_id(&s);\n"
      "        if (!*name) return XS_STR(\"error: missing table name\");\n"
      "        if (xs_get(tp->m, name)) return XS_STR(\"error: table already exists\");\n"
      "        xs_set(tp->m, name, xs_arr_new(0));\n"
      "        xs_val cs = xs_arr_new(0);\n"
      "        s = xs_db_ws(s);\n"
      "        if (*s == '(') for (s++; *s && *s != ')';) {\n"
      "            char *c = xs_db_id(&s);\n"
      "            if (*c) xs_push(cs.a, XS_STR(c));\n"
      "            while (*s && *s != ',' && *s != ')') s++;\n"
      "            if (*s == ',') s++;\n"
      "        }\n"
      "        if (sp && xs_is_map(*sp)) xs_set(sp->m, name, cs);\n"
      "        return XS_STR(\"ok\");\n"
      "    }\n"
      "    if ((s = xs_db_kw(sql, \"DROP\"))) {\n"
      "        if (!(s = xs_db_kw(s, \"TABLE\"))) return XS_STR(\"error: expected TABLE after DROP\");\n"
      "        name = xs_db_id(&s);\n"
      "        if (!*name) return XS_STR(\"error: missing table name\");\n"
      "        if (!xs_get(tp->m, name)) return XS_STR(\"error: no such table\");\n"
      "        xs_set(tp->m, name, XS_NULL);\n"
      "        return XS_STR(\"ok\");\n"
      "    }\n"
      "    int ins = 0, sel = 0;\n"
      "    if ((s = xs_db_kw(sql, \"INSERT\"))) { ins = 1; if (!(s = xs_db_kw(s, \"INTO\"))) return XS_STR(\"error: expected INTO after INSERT\"); }\n"
      "    else if ((s = xs_db_kw(sql, \"SELECT\"))) {\n"
      "        sel = 1;\n"
      "        s = xs_db_ws(s);\n"
      "        if (*s == '*') s++;\n"
      "        else { cols = s; while (*s && !xs_ieq(s, \" FROM\", 5)) s++; if (*s) s++; }\n"
      "        if (!(s = xs_db_kw(s, \"FROM\"))) return XS_STR(\"error: expected FROM\");\n"
      "    } else if ((s = xs_db_kw(sql, \"DELETE\"))) { if (!(s = xs_db_kw(s, \"FROM\"))) return XS_STR(\"error: expected FROM after DELETE\"); }\n"
      "    else return XS_STR(\"error: unrecognized SQL command\");\n"
      "    name = xs_db_id(&s);\n"
      "    if (!*name) return XS_STR(\"error: missing table name\");\n"
      "    t = xs_get(tp->m, name);\n"
      "    if (!t || t->tag != XT_ARR) return XS_STR(\"error: no such table\");\n"
      "    names = sp && xs_is_map(*sp) ? xs_get(sp->m, name) : NULL;\n"
      "    if (names && names->tag != XT_ARR) names = NULL;\n"
      "    if (ins) {\n"
      "        if (!(s = xs_db_kw(s, \"VALUES\"))) return XS_STR(\"error: expected VALUES\");\n"
      "        s = xs_db_ws(s);\n"
      "        if (*s != '(') return XS_STR(\"error: expected ( after VALUES\");\n"
      "        xs_val row = xs_map_new();\n"
      "        for (int c = 0; *++s;) {\n"
      "            s = xs_db_ws(s);\n"
      "            if (!*s || *s == ')') break;\n"
      "            const char *b = s;\n"
      "            char *e;\n"
      "            xs_val v;\n"
      "            if (*s == '\\'' || *s == '\"') { for (b = ++s; *s && *s != b[-1]; s++) { } v = xs_strn(b, (size_t)(s - b)); if (*s) s++; }\n"
      "            else {\n"
      "                while (*s && *s != ',' && *s != ')' && !isspace((unsigned char)*s)) s++;\n"
      "                v = xs_strn(b, (size_t)(s - b));\n"
      "                long long i = strtoll(v.s, &e, 10);\n"
      "                if (*v.s && !*e) v = XS_INT(i);\n"
      "            }\n"
      "            xs_set(row.m, xs_db_col(c++), v);\n"
      "            s = xs_db_ws(s);\n"
      "            if (*s != ',') { if (!*s || *s == ')') break; s--; }\n"
      "        }\n"
      "        xs_push(t->a, row);\n"
      "        return XS_STR(\"ok\");\n"
      "    }\n"
      "    int has = xs_db_where(s, names, &key, &val), keep = 0;\n"
      "    xs_val out = xs_arr_new(0), got;\n"
      "    for (int i = 0; i < t->a->n; i++) {\n"
      "        xs_val row = t->a->v[i], *f = has && key[0] ? xs_get(row.m, key) : NULL;\n"
      "        int hit = !has || (sel && !key[0]) || (f && !strcmp(xs_show(*f), val));\n"
      "        if (!sel) { if (!hit) t->a->v[keep++] = row; continue; }\n"
      "        if (!hit) continue;\n"
      "        if (!xs_db_pick(names, row.m, cols, &got)) return XS_STR(\"error: no such column\");\n"
      "        xs_push(out.a, got);\n"
      "    }\n"
      "    if (sel) return out;\n"
      "    t->a->n = keep;\n"
      "    return XS_STR(\"ok\");\n"
      "}\n");
    add_part("db", "xs_db_open",
      "XS_FN(xs_db_open) {\n"
      "    xs_val d = xs_map_new(), t = xs_map_new(), s = xs_map_new();\n"
      "    d.tag = t.tag = s.tag = XT_MOD;\n"
      "    xs_set(d.m, \"_name\", XS_STR(n && a[0].tag == XT_STR ? a[0].s : \"memdb\"));\n"
      "    xs_set(d.m, \"_tables\", t);\n"
      "    xs_set(d.m, \"_schemas\", s);\n"
      "    return d;\n"
      "}\n");
    add_part("db", "xs_db_exec",
      "XS_FN(xs_db_exec) {\n"
      "    if (n < 2) return XS_STR(\"error: db.exec requires (db, sql)\");\n"
      "    if (!xs_is_map(a[0]) || a[1].tag != XT_STR) return XS_STR(\"error: invalid arguments to db.exec\");\n"
      "    return xs_db_run(a[0], a[1].s);\n"
      "}\n");
    add_part("db", "xs_db_query",
      "XS_FN(xs_db_query) {\n"
      "    if (n < 2) return XS_STR(\"error: db.query requires (db, sql)\");\n"
      "    if (!xs_is_map(a[0]) || a[1].tag != XT_STR) return XS_STR(\"error: invalid arguments to db.query\");\n"
      "    return xs_db_run(a[0], a[1].s);\n"
      "}\n");
    add_part("db", "xs_db_close",
      "XS_FN(xs_db_close) {\n"
      "    if (!n || !xs_is_map(a[0])) return XS_STR(\"error: db.close requires a db handle\");\n"
      "    xs_set(a[0].m, \"_tables\", XS_NULL);\n"
      "    xs_set(a[0].m, \"_closed\", XS_BOOL(1));\n"
      "    return XS_STR(\"ok\");\n"
      "}\n");
    /* ---------------- fs ---------------- */
    add_part("fs", "",
      "/* ---- files: fs and os ---- */\n"
      "#if defined(_WIN32)\n"
      "#if defined(_MSC_VER)\n"
      "struct dirent { char d_name[MAX_PATH]; };\n"
      "typedef struct { HANDLE h; WIN32_FIND_DATAA f; int first; struct dirent e; } DIR;\n"
      "static DIR *opendir(const char *p) {\n"
      "    char b[1024];\n"
      "    DIR *d = xs_alloc(sizeof *d);\n"
      "    snprintf(b, sizeof b, \"%s/*\", *p ? p : \".\");\n"
      "    d->h = FindFirstFileA(b, &d->f);\n"
      "    d->first = 1;\n"
      "    return d->h == INVALID_HANDLE_VALUE ? NULL : d;\n"
      "}\n"
      "static struct dirent *readdir(DIR *d) {\n"
      "    if (!d->first && !FindNextFileA(d->h, &d->f)) return NULL;\n"
      "    d->first = 0;\n"
      "    strcpy(d->e.d_name, d->f.cFileName);\n"
      "    return &d->e;\n"
      "}\n"
      "static void closedir(DIR *d) { FindClose(d->h); }\n"
      "#else\n"
      "#  include <dirent.h>\n"
      "#  include <unistd.h>\n"
      "#endif\n"
      "#else\n"
      "#  include <glob.h>\n"
      "#endif\n");
    add_part("fs", "xs_s0",
      "static const char *xs_s0(xs_val *a, int n, int i) { return i < n && a[i].tag == XT_STR ? a[i].s : NULL; }\n");
    add_part("fs", "xs_slurp",
      "static xs_val xs_slurp(const char *p, int bytes) {\n"
      "    FILE *f = p ? fopen(p, \"rb\") : NULL;\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    if (!f) return bytes ? r : XS_NULL;\n"
      "    xs_sb b = {0};\n"
      "    char t[4096];\n"
      "    size_t k;\n"
      "    while ((k = fread(t, 1, sizeof t, f)) > 0) xs_sbn(&b, t, k);\n"
      "    fclose(f);\n"
      "    if (!bytes) return XS_STR(xs_sbz(&b));\n"
      "    for (size_t i = 0; i < b.n; i++) xs_push(r.a, XS_INT((unsigned char)b.s[i]));\n"
      "    free(b.s);\n"
      "    return r;\n"
      "}\n");
    add_part("fs", "xs_put_val",
      "static int xs_put_val(FILE *f, xs_val v) {\n"
      "    if (v.tag == XT_STR) return fwrite(v.s, 1, strlen(v.s), f) == strlen(v.s);\n"
      "    if (v.tag == XT_ARR)\n"
      "        for (int i = 0; i < v.a->n; i++)\n"
      "            if (fputc(v.a->v[i].tag == XT_INT ? (int)(v.a->v[i].i & 255) : 0, f) == EOF) return 0;\n"
      "    return 1;\n"
      "}\n");
    add_part("fs", "xs_spill",
      "static xs_val xs_spill(xs_val *a, int n, const char *mode, int tag) {\n"
      "    FILE *f;\n"
      "    if (n < 2 || a[0].tag != XT_STR || a[1].tag != tag || !(f = fopen(a[0].s, mode))) return XS_BOOL(0);\n"
      "    xs_put_val(f, a[1]);\n"
      "    fclose(f);\n"
      "    return XS_BOOL(1);\n"
      "}\n");
    add_part("fs", "xs_fs_read",
      "XS_FN(xs_fs_read) { return xs_slurp(xs_s0(a, n, 0), 0); }\n");
    add_part("fs", "xs_fs_read_bytes",
      "XS_FN(xs_fs_read_bytes) { return xs_slurp(xs_s0(a, n, 0), 1); }\n");
    add_part("fs", "xs_fs_write",
      "XS_FN(xs_fs_write) { return xs_spill(a, n, \"wb\", XT_STR); }\n");
    add_part("fs", "xs_fs_write_bytes",
      "XS_FN(xs_fs_write_bytes) { return xs_spill(a, n, \"wb\", XT_ARR); }\n");
    add_part("fs", "xs_fs_append",
      "XS_FN(xs_fs_append) { return xs_spill(a, n, \"ab\", XT_STR); }\n");
    add_part("fs", "xs_stat",
      "static int xs_stat(xs_val *a, int n, struct stat *st) { const char *p = xs_s0(a, n, 0); return p && stat(p, st) == 0; }\n");
    add_part("fs", "xs_fs_exists",
      "XS_FN(xs_fs_exists) { const char *p = xs_s0(a, n, 0); return XS_BOOL(p && access(p, 0) == 0); }\n");
    add_part("fs", "xs_fs_is_dir",
      "XS_FN(xs_fs_is_dir) { struct stat st; return XS_BOOL(xs_stat(a, n, &st) && S_ISDIR(st.st_mode)); }\n");
    add_part("fs", "xs_fs_is_file",
      "XS_FN(xs_fs_is_file) { struct stat st; return XS_BOOL(xs_stat(a, n, &st) && S_ISREG(st.st_mode)); }\n");
    add_part("fs", "xs_fs_size",
      "XS_FN(xs_fs_size) { struct stat st; return XS_INT(xs_stat(a, n, &st) ? (int64_t)st.st_size : -1); }\n");
    add_part("fs", "xs_fs_stat",
      "XS_FN(xs_fs_stat) {\n"
      "    struct stat st;\n"
      "    if (!xs_stat(a, n, &st)) return XS_NULL;\n"
      "    xs_val m = xs_map_new();\n"
      "    xs_set(m.m, \"size\", XS_INT((int64_t)st.st_size));\n"
      "    xs_set(m.m, \"is_file\", XS_BOOL(S_ISREG(st.st_mode)));\n"
      "    xs_set(m.m, \"is_dir\", XS_BOOL(S_ISDIR(st.st_mode)));\n"
      "    xs_set(m.m, \"mtime\", XS_INT((int64_t)st.st_mtime));\n"
      "    xs_set(m.m, \"mode\", XS_INT(st.st_mode & 07777));\n"
      "    return m;\n"
      "}\n");
    add_part("fs", "xs_fs_remove",
      "XS_FN(xs_fs_remove) { const char *p = xs_s0(a, n, 0); return XS_BOOL(p && unlink(p) == 0); }\n");
    add_part("fs", "xs_mkdir1",
      "static int xs_mkdir1(const char *p) {\n"
      "#if defined(_WIN32)\n"
      "    return _mkdir(p);\n"
      "#else\n"
      "    return mkdir(p, 0755);\n"
      "#endif\n"
      "}\n");
    add_part("fs", "xs_fs_mkdir",
      "XS_FN(xs_fs_mkdir) {\n"
      "    const char *p = xs_s0(a, n, 0);\n"
      "    if (!p) return XS_BOOL(0);\n"
      "    char *q = xs_sdup(p);\n"
      "    for (char *c = q; *c; c++)\n"
      "        if (c > q && (*c == '/' || *c == '\\\\')) { char k = *c; *c = 0; xs_mkdir1(q); *c = k; }\n"
      "    return XS_BOOL(xs_mkdir1(q) == 0 || errno == EEXIST);\n"
      "}\n");
    add_part("fs", "xs_fs_mkdir_p",
      "#define xs_fs_mkdir_p xs_fs_mkdir\n");
    add_part("fs", "xs_fs_rmdir",
      "XS_FN(xs_fs_rmdir) { const char *p = xs_s0(a, n, 0); return XS_BOOL(p && rmdir(p) == 0); }\n");
    add_part("fs", "xs_fs_rename",
      "XS_FN(xs_fs_rename) { const char *p = xs_s0(a, n, 0), *q = xs_s0(a, n, 1); return XS_BOOL(p && q && rename(p, q) == 0); }\n");
    add_part("fs", "xs_fs_copy",
      "XS_FN(xs_fs_copy) {\n"
      "    const char *p = xs_s0(a, n, 0), *q = xs_s0(a, n, 1);\n"
      "    FILE *f = p && q ? fopen(p, \"rb\") : NULL, *g = f ? fopen(q, \"wb\") : NULL;\n"
      "    char b[4096];\n"
      "    size_t k;\n"
      "    if (!g) { if (f) fclose(f); return XS_BOOL(0); }\n"
      "    while ((k = fread(b, 1, sizeof b, f)) > 0) fwrite(b, 1, k, g);\n"
      "    fclose(f);\n"
      "    fclose(g);\n"
      "    return XS_BOOL(1);\n"
      "}\n");
    add_part("fs", "xs_fs_ls",
      "XS_FN(xs_fs_ls) {\n"
      "    const char *p = xs_s0(a, n, 0);\n"
      "    DIR *d = p ? opendir(p) : NULL;\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    if (!d) return r;\n"
      "    for (struct dirent *e; (e = readdir(d));) if (strcmp(e->d_name, \".\") && strcmp(e->d_name, \"..\")) xs_push(r.a, xs_str(e->d_name));\n"
      "    closedir(d);\n"
      "    return r;\n"
      "}\n");
    add_part("fs", "xs_fs_list",
      "#define xs_fs_list xs_fs_ls\n");
    add_part("fs", "xs_walk",
      "static void xs_walk(const char *dir, xs_arr *out) {\n"
      "    DIR *d = opendir(dir);\n"
      "    if (!d) return;\n"
      "    for (struct dirent *e; (e = readdir(d));) {\n"
      "        struct stat st;\n"
      "        if (!strcmp(e->d_name, \".\") || !strcmp(e->d_name, \"..\")) continue;\n"
      "        char *p = xs_alloc(strlen(dir) + strlen(e->d_name) + 2);\n"
      "        sprintf(p, \"%s/%s\", dir, e->d_name);\n"
      "        if (stat(p, &st)) continue;\n"
      "        xs_val m = xs_map_new();\n"
      "        xs_set(m.m, \"path\", XS_STR(p));\n"
      "        xs_set(m.m, \"name\", xs_str(e->d_name));\n"
      "        xs_set(m.m, \"is_file\", XS_BOOL(S_ISREG(st.st_mode)));\n"
      "        xs_set(m.m, \"is_dir\", XS_BOOL(S_ISDIR(st.st_mode)));\n"
      "        xs_set(m.m, \"size\", XS_INT((int64_t)st.st_size));\n"
      "        xs_push(out, m);\n"
      "        if (S_ISDIR(st.st_mode)) xs_walk(p, out);\n"
      "    }\n"
      "    closedir(d);\n"
      "}\n");
    add_part("fs", "xs_fs_walk",
      "XS_FN(xs_fs_walk) { xs_val r = xs_arr_new(0); if (xs_s0(a, n, 0)) xs_walk(a[0].s, r.a); return r; }\n");
    add_part("fs", "xs_globbed",
      "static xs_val xs_globbed(xs_val *a, int n, int sorted) {\n"
      "#if defined(_WIN32)\n"
      "    (void)a; (void)n; (void)sorted;\n"
      "    return xs_fail(\"NotSupported\", \"glob isn't available on windows\");\n"
      "#else\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    glob_t g;\n"
      "    memset(&g, 0, sizeof g);\n"
      "    if (xs_s0(a, n, 0) && glob(a[0].s, sorted ? 0 : GLOB_NOSORT, NULL, &g) == 0)\n"
      "        for (size_t i = 0; i < g.gl_pathc; i++) xs_push(r.a, xs_str(g.gl_pathv[i]));\n"
      "    globfree(&g);\n"
      "    return r;\n"
      "#endif\n"
      "}\n");
    add_part("fs", "xs_fs_glob",
      "XS_FN(xs_fs_glob) { return xs_globbed(a, n, 0); }\n");
    add_part("fs", "xs_fs_join",
      "XS_FN(xs_fs_join) {\n"
      "    xs_sb b = {0};\n"
      "    for (int i = 0; i < n; i++) if (a[i].tag == XT_STR) { if (b.n && b.s[b.n - 1] != '/') xs_sbc(&b, '/'); xs_sbs(&b, a[i].s); }\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("fs", "xs_fs_basename",
      "XS_FN(xs_fs_basename) { const char *p = xs_s0(a, n, 0), *s = p ? strrchr(p, '/') : NULL; return XS_STR(s ? s + 1 : p ? p : \"\"); }\n");
    add_part("fs", "xs_fs_dirname",
      "XS_FN(xs_fs_dirname) { const char *p = xs_s0(a, n, 0), *s = p ? strrchr(p, '/') : NULL; return !s ? XS_STR(\".\") : s == p ? XS_STR(\"/\") : xs_strn(p, (size_t)(s - p)); }\n");
    add_part("fs", "xs_fs_ext",
      "XS_FN(xs_fs_ext) {\n"
      "    const char *p = xs_s0(a, n, 0), *s = p ? strrchr(p, '/') : NULL, *name = s ? s + 1 : p, *d = p ? strrchr(name, '.') : NULL;\n"
      "    /* .bashrc is a name with no extension */\n"
      "    return XS_STR(d && d > name ? d : \"\");\n"
      "}\n");
    add_part("fs", "xs_real",
      "static char *xs_real(const char *p) {\n"
      "#if defined(_WIN32)\n"
      "    return _fullpath(NULL, p, 0);\n"
      "#else\n"
      "    return realpath(p, NULL);\n"
      "#endif\n"
      "}\n");
    add_part("fs", "xs_fs_realpath",
      "XS_FN(xs_fs_realpath) { const char *p = xs_s0(a, n, 0); char *r = p ? xs_real(p) : NULL; return r ? XS_STR(r) : XS_NULL; }\n");
    add_part("fs", "xs_fs_abs",
      "XS_FN(xs_fs_abs) { xs_val r = xs_fs_realpath(a, n); return r.tag == XT_STR ? r : n && a[0].tag == XT_STR ? a[0] : XS_STR(\"\"); }\n");
    add_part("fs", "xs_fs_temp_dir",
      "XS_FN(xs_fs_temp_dir) {\n"
      "    (void)a; (void)n;\n"
      "    const char *t = getenv(\"TMPDIR\");\n"
      "#if defined(_WIN32)\n"
      "    if (!t) t = getenv(\"TEMP\");\n"
      "    if (!t) t = getenv(\"TMP\");\n"
      "#endif\n"
      "    if (!t) t = \"/tmp\";\n"
      "    char *r = xs_real(t);\n"
      "    return XS_STR(r ? r : t);\n"
      "}\n");
    add_part("fs", "xs_fs_temp_file",
      "XS_FN(xs_fs_temp_file) {\n"
      "    const char *d = xs_fs_temp_dir(a, n).s;\n"
      "    char *t = xs_alloc(strlen(d) + 24);\n"
      "    sprintf(t, \"%s/xs_tmp_XXXXXX\", d);\n"
      "#if defined(_WIN32)\n"
      "    FILE *f = _mktemp(t) ? fopen(t, \"w\") : NULL;\n"
      "    if (!f) return XS_STR(\"\");\n"
      "    fclose(f);\n"
      "#else\n"
      "    int fd = mkstemp(t);\n"
      "    if (fd < 0) return XS_STR(\"\");\n"
      "    close(fd);\n"
      "#endif\n"
      "    return XS_STR(t);\n"
      "}\n");
    add_part("fs", "xs_fs_read_lines",
      "XS_FN(xs_fs_read_lines) {\n"
      "    const char *p = xs_s0(a, n, 0);\n"
      "    FILE *f = p ? fopen(p, \"rb\") : NULL;\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    if (!f) return r;\n"
      "    for (char *s; (s = xs_readline(f));) xs_push(r.a, XS_STR(s));\n"
      "    fclose(f);\n"
      "    return r;\n"
      "}\n");
    add_part("fs", "xs_fs_chmod",
      "XS_FN(xs_fs_chmod) {\n"
      "#if defined(_WIN32)\n"
      "    (void)a; (void)n;\n"
      "    return XS_BOOL(0);\n"
      "#else\n"
      "    const char *p = xs_s0(a, n, 0);\n"
      "    return XS_BOOL(p && n > 1 && a[1].tag == XT_INT && chmod(p, (mode_t)a[1].i) == 0);\n"
      "#endif\n"
      "}\n");
    add_part("fs", "xs_fs_symlink",
      "XS_FN(xs_fs_symlink) {\n"
      "#if defined(_WIN32)\n"
      "    (void)a; (void)n;\n"
      "    return XS_BOOL(0);\n"
      "#else\n"
      "    const char *p = xs_s0(a, n, 0), *q = xs_s0(a, n, 1);\n"
      "    return XS_BOOL(p && q && symlink(p, q) == 0);\n"
      "#endif\n"
      "}\n");
    add_part("fs", "xs_fs_readlink",
      "XS_FN(xs_fs_readlink) {\n"
      "#if !defined(_WIN32)\n"
      "    char b[4096];\n"
      "    const char *p = xs_s0(a, n, 0);\n"
      "    ssize_t k = p ? readlink(p, b, sizeof b) : -1;\n"
      "    if (k >= 0) return xs_strn(b, (size_t)k);\n"
      "#endif\n"
      "    (void)a; (void)n;\n"
      "    return XS_NULL;\n"
      "}\n");
    add_part("fs", "xs_file",
      "/* streams: a module with its FILE in _fd and its functions beside it */\n"
      "static FILE *xs_file(xs_val *a, int n) {\n"
      "    xs_val *f = n && xs_is_map(a[0]) ? xs_get(a[0].m, \"_fd\") : NULL;\n"
      "    return f && f->tag == XT_INT ? (FILE *)(uintptr_t)f->i : NULL;\n"
      "}\n");
    add_part("fs", "xs_fs_stream_read_bytes",
      "XS_FN(xs_fs_stream_read_bytes) {\n"
      "    FILE *f = xs_file(a, n);\n"
      "    int64_t k = n > 1 && a[1].tag == XT_INT ? a[1].i : 4096;\n"
      "    if (!f) return XS_NULL;\n"
      "    if (k < 1) k = 1;\n"
      "    if (k > 16777216) k = 16777216;\n"
      "    unsigned char *b = xs_realloc(NULL, (size_t)k);\n"
      "    size_t got = fread(b, 1, (size_t)k, f);\n"
      "    xs_val r = xs_arr_new((int)got);\n"
      "    for (size_t i = 0; i < got; i++) xs_push(r.a, XS_INT(b[i]));\n"
      "    free(b);\n"
      "    return got ? r : XS_NULL;\n"
      "}\n");
    add_part("fs", "xs_fs_stream_read",
      "XS_FN(xs_fs_stream_read) {\n"
      "    xs_val b = xs_fs_stream_read_bytes(a, n);\n"
      "    return b.tag == XT_NULL ? b : xs_b___xs_b2s(&b, 1);\n"
      "}\n");
    add_part("fs", "xs_fs_stream_read_line",
      "XS_FN(xs_fs_stream_read_line) { FILE *f = xs_file(a, n); char *s = f ? xs_readline(f) : NULL; return s ? XS_STR(s) : XS_NULL; }\n");
    add_part("fs", "xs_fs_stream_read_all",
      "XS_FN(xs_fs_stream_read_all) {\n"
      "    FILE *f = xs_file(a, n);\n"
      "    xs_sb b = {0};\n"
      "    if (!f) return XS_NULL;\n"
      "    for (int c; (c = fgetc(f)) != EOF;) xs_sbc(&b, (char)c);\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("fs", "xs_fs_stream_write",
      "XS_FN(xs_fs_stream_write) { FILE *f = xs_file(a, n); return XS_BOOL(f && n > 1 && xs_put_val(f, a[1])); }\n");
    add_part("fs", "xs_fs_stream_flush",
      "XS_FN(xs_fs_stream_flush) { FILE *f = xs_file(a, n); if (f) fflush(f); return XS_NULL; }\n");
    add_part("fs", "xs_fs_stream_close",
      "XS_FN(xs_fs_stream_close) { FILE *f = xs_file(a, n); if (f) { fclose(f); xs_set(a[0].m, \"_fd\", XS_INT(0)); } return XS_NULL; }\n");
    add_part("fs", "xs_stream",
      "static xs_val xs_stream(xs_val *a, int n, const char *mode) {\n"
      "    const char *p = xs_s0(a, n, 0);\n"
      "    FILE *f = p ? fopen(p, mode) : NULL;\n"
      "    if (!f) return XS_NULL;\n"
      "    xs_val m = xs_map_new();\n"
      "    xs_set(m.m, \"_fd\", XS_INT((int64_t)(uintptr_t)f));\n"
      "    if (*mode == 'r') {\n"
      "        xs_set(m.m, \"read\", XS_NAT(xs_fs_stream_read)); xs_set(m.m, \"read_bytes\", XS_NAT(xs_fs_stream_read_bytes));\n"
      "        xs_set(m.m, \"read_line\", XS_NAT(xs_fs_stream_read_line)); xs_set(m.m, \"read_all\", XS_NAT(xs_fs_stream_read_all));\n"
      "    } else { xs_set(m.m, \"write\", XS_NAT(xs_fs_stream_write)); xs_set(m.m, \"flush\", XS_NAT(xs_fs_stream_flush)); }\n"
      "    xs_set(m.m, \"close\", XS_NAT(xs_fs_stream_close));\n"
      "    m.tag = XT_MOD;\n"
      "    return m;\n"
      "}\n");
    add_part("fs", "xs_fs_read_stream",
      "XS_FN(xs_fs_read_stream) { return xs_stream(a, n, \"rb\"); }\n");
    add_part("fs", "xs_fs_write_stream",
      "XS_FN(xs_fs_write_stream) { return xs_stream(a, n, \"wb\"); }\n");
    add_part("fs", "xs_os_args",
      "static xs_val xs_os_args(void) { return xs_args(); }\n");
    add_part("fs", "xs_os_cwd",
      "XS_FN(xs_os_cwd) { (void)a; (void)n; char b[4096]; return getcwd(b, sizeof b) ? xs_str(b) : XS_NULL; }\n");
    add_part("fs", "xs_os_chdir",
      "XS_FN(xs_os_chdir) { const char *p = xs_s0(a, n, 0); return XS_BOOL(p && chdir(p) == 0); }\n");
    add_part("fs", "xs_os_home",
      "XS_FN(xs_os_home) { (void)a; (void)n; const char *h = getenv(\"HOME\"); return XS_STR(h ? h : \"\"); }\n");
    add_part("fs", "xs_os_tempdir",
      "XS_FN(xs_os_tempdir) { (void)a; (void)n; const char *t = getenv(\"TMPDIR\"); return XS_STR(t ? t : \"/tmp\"); }\n");
    add_part("fs", "xs_os_mkdir",
      "#define xs_os_mkdir xs_fs_mkdir\n");
    add_part("fs", "xs_os_rmdir",
      "#define xs_os_rmdir xs_fs_rmdir\n");
    add_part("fs", "xs_os_remove",
      "#define xs_os_remove xs_fs_remove\n");
    add_part("fs", "xs_os_rename",
      "#define xs_os_rename xs_fs_rename\n");
    add_part("fs", "xs_os_exists",
      "#define xs_os_exists xs_fs_exists\n");
    add_part("fs", "xs_os_is_file",
      "#define xs_os_is_file xs_fs_is_file\n");
    add_part("fs", "xs_os_is_dir",
      "#define xs_os_is_dir xs_fs_is_dir\n");
    add_part("fs", "xs_os_list_dir",
      "#define xs_os_list_dir xs_fs_ls\n");
    add_part("fs", "xs_os_glob",
      "XS_FN(xs_os_glob) { return xs_globbed(a, n, 1); }\n");
    add_part("fs", "xs_os_cpu_count",
      "XS_FN(xs_os_cpu_count) {\n"
      "    (void)a; (void)n;\n"
      "#if defined(_WIN32)\n"
      "    SYSTEM_INFO s;\n"
      "    GetSystemInfo(&s);\n"
      "    return XS_INT(s.dwNumberOfProcessors);\n"
      "#else\n"
      "    long c = sysconf(_SC_NPROCESSORS_ONLN);\n"
      "    return XS_INT(c > 0 ? c : 1);\n"
      "#endif\n"
      "}\n");
    add_part("fs", "xs_os_pid",
      "XS_FN(xs_os_pid) { (void)a; (void)n; return XS_INT(getpid()); }\n");
    add_part("fs", "xs_os_ppid",
      "XS_FN(xs_os_ppid) {\n"
      "    (void)a; (void)n;\n"
      "#if defined(_WIN32)\n"
      "    return XS_INT(0);\n"
      "#else\n"
      "    return XS_INT(getppid());\n"
      "#endif\n"
      "}\n");
    add_part("fs", "xs_os_exit",
      "XS_FN(xs_os_exit) { xs_fire(\"on_exit\"); fflush(stdout); exit(n && a[0].tag == XT_INT ? (int)a[0].i : 0); return XS_NULL; }\n");
    add_part("fs", "xs_os_getenv",
      "XS_FN(xs_os_getenv) { const char *p = xs_s0(a, n, 0), *v = p ? getenv(p) : NULL; return v ? xs_str(v) : p && n > 1 ? a[1] : XS_NULL; }\n");
    add_part("fs", "xs_os_env",
      "#define xs_os_env xs_os_getenv\n");
    add_part("fs", "xs_os_hasenv",
      "XS_FN(xs_os_hasenv) { const char *p = xs_s0(a, n, 0); return XS_BOOL(p && getenv(p)); }\n");
    add_part("fs", "xs_os_setenv",
      "XS_FN(xs_os_setenv) {\n"
      "    const char *p = xs_s0(a, n, 0), *v = xs_s0(a, n, 1);\n"
      "#if defined(_WIN32)\n"
      "    return XS_BOOL(p && v && _putenv_s(p, v) == 0);\n"
      "#else\n"
      "    return XS_BOOL(p && v && setenv(p, v, 1) == 0);\n"
      "#endif\n"
      "}\n");
    add_part("fs", "",
      "#if !defined(_WIN32)\n"
      "extern char **environ;\n"
      "#endif\n");
    add_part("fs", "xs_os_environ",
      "XS_FN(xs_os_environ) {\n"
      "    (void)a; (void)n;\n"
      "    xs_val m = xs_map_new();\n"
      "    for (char **e = environ; e && *e; e++) {\n"
      "        char *q = strchr(*e, '=');\n"
      "        if (q) xs_set(m.m, xs_sdupn(*e, (size_t)(q - *e)), xs_str(q + 1));\n"
      "    }\n"
      "    return m;\n"
      "}\n");
    add_part("fs", "xs_os_platform",
      "static xs_val xs_os_platform(void) {\n"
      "#if defined(__APPLE__)\n"
      "    return XS_STR(\"darwin\");\n"
      "#elif defined(_WIN32)\n"
      "    return XS_STR(\"windows\");\n"
      "#else\n"
      "    return XS_STR(\"linux\");\n"
      "#endif\n"
      "}\n");
    add_part("fs", "xs_os_sep",
      "static xs_val xs_os_sep(void) {\n"
      "#if defined(_WIN32)\n"
      "    return XS_STR(\"\\\\\");\n"
      "#else\n"
      "    return XS_STR(\"/\");\n"
      "#endif\n"
      "}\n");
    /* ---------------- json ---------------- */
    add_part("json", "xs_jp",
      "/* ---- json ---- */\n"
      "typedef struct { const char *s; int at, bad, depth; } xs_jp;\n");
    add_part("json", "xs_j_ws",
      "static void xs_j_ws(xs_jp *p) { while (p->s[p->at] && strchr(\" \\t\\n\\r\", p->s[p->at])) p->at++; }\n");
    add_part("json", "xs_u8put",
      "static void xs_u8put(xs_sb *b, unsigned c) {\n"
      "    if (c < 0x80) xs_sbc(b, (char)c);\n"
      "    else if (c < 0x800) { xs_sbc(b, (char)(0xC0 | c >> 6)); xs_sbc(b, (char)(0x80 | (c & 0x3F))); }\n"
      "    else if (c < 0x10000) { xs_sbc(b, (char)(0xE0 | c >> 12)); xs_sbc(b, (char)(0x80 | (c >> 6 & 0x3F))); xs_sbc(b, (char)(0x80 | (c & 0x3F))); }\n"
      "    else { xs_sbc(b, (char)(0xF0 | c >> 18)); xs_sbc(b, (char)(0x80 | (c >> 12 & 0x3F))); xs_sbc(b, (char)(0x80 | (c >> 6 & 0x3F))); xs_sbc(b, (char)(0x80 | (c & 0x3F))); }\n"
      "}\n");
    add_part("json", "xs_j_hex",
      "static unsigned xs_j_hex(const char *s) {\n"
      "    char h[5] = {0};\n"
      "    for (int i = 0; i < 4 && s[i]; i++) h[i] = s[i];\n"
      "    return (unsigned)strtoul(h, NULL, 16);\n"
      "}\n");
    add_part("json", "xs_j_str",
      "static char *xs_j_str(xs_jp *p) {\n"
      "    xs_sb b = {0};\n"
      "    for (p->at++; p->s[p->at] && p->s[p->at] != '\"'; p->at++) {\n"
      "        char c = p->s[p->at];\n"
      "        if (c != '\\\\') { xs_sbc(&b, c); continue; }\n"
      "        c = p->s[++p->at];\n"
      "        if (!c) break;\n"
      "        if (c == 'u' && strlen(p->s + p->at) > 4) {\n"
      "            unsigned u = xs_j_hex(p->s + p->at + 1);\n"
      "            p->at += 4;\n"
      "            if (u >= 0xD800 && u <= 0xDBFF && p->s[p->at + 1] == '\\\\' && p->s[p->at + 2] == 'u') {\n"
      "                unsigned lo = xs_j_hex(p->s + p->at + 3);\n"
      "                if (lo >= 0xDC00 && lo <= 0xDFFF) { u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00); p->at += 6; }\n"
      "            }\n"
      "            xs_u8put(&b, u);\n"
      "        } else xs_sbc(&b, c == 'n' ? '\\n' : c == 't' ? '\\t' : c == 'r' ? '\\r' : c == 'b' ? '\\b' : c == 'f' ? '\\f' : c);\n"
      "    }\n"
      "    if (p->s[p->at] == '\"') p->at++;\n"
      "    return xs_sbz(&b);\n"
      "}\n");
    add_part("json", "xs_j_val",
      "static xs_val xs_j_val(xs_jp *p) {\n"
      "    static const struct { const char *t; int tag, i; } word[] = { {\"true\", XT_BOOL, 1}, {\"false\", XT_BOOL, 0}, {\"null\", XT_NULL, 0} };\n"
      "    xs_j_ws(p);\n"
      "    char c = p->s[p->at], end = c == '[' ? ']' : '}';\n"
      "    if (c == '\"') return XS_STR(xs_j_str(p));\n"
      "    if (c == '[' || c == '{') {\n"
      "        xs_val r = c == '[' ? xs_arr_new(0) : xs_map_new();\n"
      "        if (++p->depth > 1024) p->bad = 1;\n"
      "        p->at++;\n"
      "        xs_j_ws(p);\n"
      "        if (p->s[p->at] == end) { p->at++; p->depth--; return r; }\n"
      "        while (!p->bad) {\n"
      "            char *k = NULL;\n"
      "            xs_j_ws(p);\n"
      "            if (c == '{') {\n"
      "                if (p->s[p->at] != '\"') break;\n"
      "                k = xs_j_str(p);\n"
      "                xs_j_ws(p);\n"
      "                if (p->s[p->at] != ':') break;\n"
      "                p->at++;\n"
      "            }\n"
      "            xs_val v = xs_j_val(p);\n"
      "            if (p->bad) return XS_NULL;\n"
      "            if (k) xs_set(r.m, k, v); else xs_push(r.a, v);\n"
      "            xs_j_ws(p);\n"
      "            if (p->s[p->at] == end) { p->at++; p->depth--; return r; }\n"
      "            if (p->s[p->at] != ',') break;\n"
      "            p->at++;\n"
      "            xs_j_ws(p);\n"
      "            if (p->s[p->at] == end) break;\n"
      "        }\n"
      "        p->bad = 1;\n"
      "        return XS_NULL;\n"
      "    }\n"
      "    if (c == '-' || (c >= '0' && c <= '9')) {\n"
      "        const char *s = p->s + p->at, *e = s + 1;\n"
      "        int fl = 0;\n"
      "        while (isdigit((unsigned char)*e)) e++;\n"
      "        if (*e == '.') { fl = 1; for (e++; isdigit((unsigned char)*e); e++) { } }\n"
      "        if (*e == 'e' || *e == 'E') { fl = 1; e++; if (*e == '+' || *e == '-') e++; while (isdigit((unsigned char)*e)) e++; }\n"
      "        p->at += (int)(e - s);\n"
      "        if (!fl) {\n"
      "            /* an int past 64 bits stays exact */\n"
      "            char *d = memcpy(xs_realloc(NULL, (size_t)(e - s) + 1), s, (size_t)(e - s));\n"
      "            d[e - s] = 0;\n"
      "            return xs_bi_val(d);\n"
      "        }\n"
      "        return XS_FLOAT(strtod(s, NULL));\n"
      "    }\n"
      "    for (int i = 0; i < 3; i++)\n"
      "        if (!strncmp(p->s + p->at, word[i].t, strlen(word[i].t))) { p->at += (int)strlen(word[i].t); return (xs_val){.tag = word[i].tag, .i = word[i].i}; }\n"
      "    p->bad = 1;\n"
      "    return XS_NULL;\n"
      "}\n");
    add_part("json", "xs_j_quote",
      "static void xs_j_quote(xs_sb *b, const char *s) {\n"
      "    xs_sbc(b, '\"');\n"
      "    for (; *s; s++) {\n"
      "        const char *e = *s == '\"' ? \"\\\\\\\"\" : *s == '\\\\' ? \"\\\\\\\\\" : *s == '\\n' ? \"\\\\n\" : *s == '\\t' ? \"\\\\t\" : *s == '\\r' ? \"\\\\r\" : NULL;\n"
      "        if (e) xs_sbs(b, e); else xs_sbc(b, *s);\n"
      "    }\n"
      "    xs_sbc(b, '\"');\n"
      "}\n");
    add_part("json", "xs_j_line",
      "static void xs_j_line(xs_sb *b, int ind, int d) { if (ind > 0) { xs_sbc(b, '\\n'); for (int i = 0; i < d * ind; i++) xs_sbc(b, ' '); } }\n");
    add_part("json", "xs_j_put",
      "static void xs_j_put(xs_sb *b, xs_val v, int ind, int d) {\n"
      "    if (d > 1024) { xs_sbs(b, \"null\"); return; }\n"
      "    if (v.tag == XT_BOOL || v.tag == XT_INT || v.tag == XT_BIG) xs_sbs(b, xs_show(v));\n"
      "    else if (v.tag == XT_FLOAT && !isnan(v.f) && !isinf(v.f)) xs_float_text(b, v.f);\n"
      "    else if (v.tag == XT_STR || v.tag == XT_CHAR) xs_j_quote(b, v.s);\n"
      "    else if (v.tag == XT_ARR || v.tag == XT_TUP) {\n"
      "        xs_sbc(b, '[');\n"
      "        for (int i = 0; i < v.a->n; i++) { if (i) xs_sbc(b, ','); xs_j_line(b, ind, d + 1); xs_j_put(b, v.a->v[i], ind, d + 1); }\n"
      "        if (v.a->n) xs_j_line(b, ind, d);\n"
      "        xs_sbc(b, ']');\n"
      "    } else if (xs_is_map(v)) {\n"
      "        int i = 0;\n"
      "        xs_sbc(b, '{');\n"
      "        XS_EACH(v.m, k, x) {\n"
      "            if (i++) xs_sbc(b, ',');\n"
      "            xs_j_line(b, ind, d + 1);\n"
      "            xs_j_quote(b, k);\n"
      "            xs_sbs(b, ind > 0 ? \": \" : \":\");\n"
      "            xs_j_put(b, x, ind, d + 1);\n"
      "        }\n"
      "        if (i) xs_j_line(b, ind, d);\n"
      "        xs_sbc(b, '}');\n"
      "    } else xs_sbs(b, \"null\");\n"
      "}\n");
    add_part("json", "xs_json_parse",
      "XS_FN(xs_json_parse) {\n"
      "    if (!n || a[0].tag != XT_STR) return xs_fail(\"JsonError\", \"json.parse: expected string argument\");\n"
      "    xs_jp p = { a[0].s, 0, 0, 0 };\n"
      "    xs_val v = xs_j_val(&p);\n"
      "    if (p.bad) return xs_fail(\"JsonError\", \"json.parse: invalid JSON at offset %d\", p.at);\n"
      "    xs_j_ws(&p);\n"
      "    if (p.s[p.at]) return xs_fail(\"JsonError\", \"json.parse: trailing data after JSON value at offset %d\", p.at);\n"
      "    return v;\n"
      "}\n");
    add_part("json", "xs_json_stringify",
      "XS_FN(xs_json_stringify) {\n"
      "    xs_sb b = {0};\n"
      "    if (!n) return XS_STR(\"null\");\n"
      "    xs_j_put(&b, a[0], n > 1 && a[1].tag == XT_INT ? (int)a[1].i : 0, 0);\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("json", "xs_json_pretty",
      "XS_FN(xs_json_pretty) { return n ? xs_json_stringify((xs_val[]){a[0], XS_INT(2)}, 2) : XS_STR(\"null\"); }\n");
    add_part("json", "xs_j_try",
      "static int xs_j_try(xs_val *a, int n, xs_val *v) {\n"
      "    xs_jp p = { n && a[0].tag == XT_STR ? a[0].s : \"\", 0, 0, 0 };\n"
      "    *v = xs_j_val(&p);\n"
      "    return !p.bad;\n"
      "}\n");
    add_part("json", "xs_json_valid",
      "XS_FN(xs_json_valid) { xs_val v; return XS_BOOL(xs_j_try(a, n, &v)); }\n");
    add_part("json", "xs_json_parse_safe",
      "XS_FN(xs_json_parse_safe) { xs_val v; return xs_j_try(a, n, &v) ? v : XS_NULL; }\n");
    add_part("json", "xs_json_encode",
      "#define xs_json_encode xs_json_stringify\n");
    add_part("json", "xs_json_dumps",
      "#define xs_json_dumps xs_json_stringify\n");
    add_part("json", "xs_json_decode",
      "#define xs_json_decode xs_json_parse\n");
    add_part("json", "xs_json_loads",
      "#define xs_json_loads xs_json_parse\n");
    /* ---------------- process ---------------- */
    add_part("process", "",
      "/* ---- process ---- */\n"
      "#if !defined(_WIN32)\n"
      "#  include <signal.h>\n"
      "#  include <sys/wait.h>\n"
      "#endif\n");
    add_part("process", "xs_pr_s",
      "static const char *xs_pr_s(xs_val *a, int n, int i) { return i < n && a[i].tag == XT_STR ? a[i].s : NULL; }\n");
    add_part("process", "xs_process_pid",
      "XS_FN(xs_process_pid) { (void)a; (void)n; return XS_INT(getpid()); }\n");
    add_part("process", "xs_process_cwd",
      "XS_FN(xs_process_cwd) { (void)a; (void)n; char b[4096]; return getcwd(b, sizeof b) ? xs_str(b) : XS_STR(\".\"); }\n");
    add_part("process", "xs_process_exit",
      "XS_FN(xs_process_exit) { xs_fire(\"on_exit\"); fflush(stdout); exit(n && a[0].tag == XT_INT ? (int)a[0].i : 0); return XS_NULL; }\n");
    add_part("process", "xs_process_env",
      "XS_FN(xs_process_env) {\n"
      "    const char *k = xs_pr_s(a, n, 0), *v = xs_pr_s(a, n, 1);\n"
      "    if (!k) return XS_NULL;\n"
      "    if (v) {\n"
      "#if defined(_WIN32)\n"
      "        _putenv_s(k, v);\n"
      "#else\n"
      "        setenv(k, v, 1);\n"
      "#endif\n"
      "        return XS_BOOL(1);\n"
      "    }\n"
      "    v = getenv(k);\n"
      "    return v ? xs_str(v) : XS_NULL;\n"
      "}\n");
    add_part("process", "xs_process_exec",
      "XS_FN(xs_process_exec) { const char *c = xs_pr_s(a, n, 0); fflush(stdout); return XS_INT(c ? system(c) : -1); }\n");
    add_part("process", "xs_process_run",
      "XS_FN(xs_process_run) {\n"
      "    const char *c = xs_pr_s(a, n, 0);\n"
      "    if (!c) return XS_NULL;\n"
      "    xs_val r = xs_map_new();\n"
      "    xs_sb b = {0};\n"
      "    int code = -1;\n"
      "    fflush(stdout);\n"
      "#if defined(_WIN32)\n"
      "    FILE *f = _popen(c, \"r\");\n"
      "#else\n"
      "    FILE *f = popen(c, \"r\");\n"
      "#endif\n"
      "    if (f) {\n"
      "        for (int k; (k = fgetc(f)) != EOF;) xs_sbc(&b, (char)k);\n"
      "#if defined(_WIN32)\n"
      "        code = _pclose(f);\n"
      "#else\n"
      "        int st = pclose(f);\n"
      "        code = st == -1 ? -1 : st >> 8 & 0xff;\n"
      "#endif\n"
      "    }\n"
      "    xs_set(r.m, \"ok\", XS_BOOL(code == 0));\n"
      "    xs_set(r.m, \"stdout\", XS_STR(xs_sbz(&b)));\n"
      "    xs_set(r.m, \"code\", XS_INT(code));\n"
      "    return r;\n"
      "}\n");
    add_part("process", "xs_pr_err xs_pr_fd xs_pr_get xs_pr_kill xs_pr_out xs_pr_wait xs_pr_write xs_process_spawn",
      "#if defined(_WIN32)\n"
      "XS_FN(xs_process_spawn) { (void)a; (void)n; return xs_fail(\"NotSupported\", \"process.spawn isn't available on windows here\"); }\n"
      "#else\n"
      "static int xs_pr_fd(xs_val *a, int n, const char *k) {\n"
      "    xs_val *f = n && xs_is_map(a[0]) ? xs_get(a[0].m, k) : NULL;\n"
      "    return f && f->tag == XT_INT ? (int)f->i : 0;\n"
      "}\n"
      "XS_FN(xs_pr_write) {\n"
      "    int f = xs_pr_fd(a, n, \"_stdin_fd\");\n"
      "    const char *s = xs_pr_s(a, n, 1);\n"
      "    return XS_BOOL(f > 0 && s && write(f, s, strlen(s)) >= 0);\n"
      "}\n"
      "static xs_val xs_pr_get(xs_val *a, int n, const char *k) {\n"
      "    int f = xs_pr_fd(a, n, k);\n"
      "    int64_t m = n > 1 && a[1].tag == XT_INT ? a[1].i : 4096;\n"
      "    if (f <= 0 || m <= 0) return XS_NULL;\n"
      "    char *b = xs_alloc((size_t)m + 1);\n"
      "    ssize_t got = read(f, b, (size_t)m);\n"
      "    return got > 0 ? XS_STR(b) : XS_NULL;\n"
      "}\n"
      "XS_FN(xs_pr_out) { return xs_pr_get(a, n, \"_stdout_fd\"); }\n"
      "XS_FN(xs_pr_err) { return xs_pr_get(a, n, \"_stderr_fd\"); }\n"
      "XS_FN(xs_pr_wait) {\n"
      "    static const char *const fds[] = { \"_stdin_fd\", \"_stdout_fd\", \"_stderr_fd\" };\n"
      "    int pid = xs_pr_fd(a, n, \"pid\"), st = 0;\n"
      "    if (!pid) return XS_INT(-1);\n"
      "    waitpid(pid, &st, 0);\n"
      "    for (int i = 0; i < 3; i++) if (xs_pr_fd(a, n, fds[i]) > 0) { close(xs_pr_fd(a, n, fds[i])); xs_set(a[0].m, fds[i], XS_INT(0)); }\n"
      "    return XS_INT(WIFEXITED(st) ? WEXITSTATUS(st) : -1);\n"
      "}\n"
      "XS_FN(xs_pr_kill) {\n"
      "    int pid = xs_pr_fd(a, n, \"pid\");\n"
      "    return XS_BOOL(pid && kill(pid, n > 1 && a[1].tag == XT_INT ? (int)a[1].i : SIGTERM) == 0);\n"
      "}\n"
      "XS_FN(xs_process_spawn) {\n"
      "    const char *c = xs_pr_s(a, n, 0);\n"
      "    int in[2], out[2], err[2], k = n > 1 && a[1].tag == XT_ARR ? a[1].a->n : -1;\n"
      "    if (!c) return XS_NULL;\n"
      "    char **v = xs_alloc((size_t)(k + 5) * sizeof *v);\n"
      "    if (k >= 0) { v[0] = (char *)c; for (int i = 0; i < k; i++) v[i + 1] = a[1].a->v[i].tag == XT_STR ? a[1].a->v[i].s : (char *)\"\"; }\n"
      "    else { v[0] = (char *)\"/bin/sh\"; v[1] = (char *)\"-c\"; v[2] = (char *)c; }\n"
      "    if (pipe(in) || pipe(out) || pipe(err)) return XS_NULL;\n"
      "    fflush(stdout);\n"
      "    pid_t pid = fork();\n"
      "    if (pid < 0) return XS_NULL;\n"
      "    if (!pid) {\n"
      "        dup2(in[0], 0); dup2(out[1], 1); dup2(err[1], 2);\n"
      "        for (int i = 0; i < 2; i++) { close(in[i]); close(out[i]); close(err[i]); }\n"
      "        execvp(v[0], v);\n"
      "        _exit(127);\n"
      "    }\n"
      "    close(in[0]); close(out[1]); close(err[1]);\n"
      "    xs_val p = xs_map_new();\n"
      "    xs_set(p.m, \"pid\", XS_INT(pid));\n"
      "    xs_set(p.m, \"_stdin_fd\", XS_INT(in[1])); xs_set(p.m, \"_stdout_fd\", XS_INT(out[0])); xs_set(p.m, \"_stderr_fd\", XS_INT(err[0]));\n"
      "    xs_set(p.m, \"stdin_write\", XS_NAT(xs_pr_write)); xs_set(p.m, \"stdout_read\", XS_NAT(xs_pr_out)); xs_set(p.m, \"stderr_read\", XS_NAT(xs_pr_err));\n"
      "    xs_set(p.m, \"wait\", XS_NAT(xs_pr_wait)); xs_set(p.m, \"kill\", XS_NAT(xs_pr_kill));\n"
      "    p.tag = XT_MOD;\n"
      "    return p;\n"
      "}\n"
      "#endif\n");
    /* ---------------- remod ---------------- */
    add_part("remod", "xs_re_open",
      "/* ---- the re module ---- */\n"
      "static int xs_re_open(xs_val *a, int n, int want, xs_re *re) {\n"
      "    for (int i = 0; i < want; i++) if (i >= n || a[i].tag != XT_STR) return 0;\n"
      "    if (xs_re_compile(re, a[0].s, 1)) return 1;\n"
      "    xs_fail(\"RegexError\", \"invalid regular expression: %s\", a[0].s);\n"
      "    return 0;\n"
      "}\n");
    add_part("remod", "xs_re_test",
      "XS_FN(xs_re_test) {\n"
      "    xs_re re;\n"
      "    int m[XS_RE_GROUPS * 2], ok;\n"
      "    if (!xs_re_open(a, n, 2, &re)) return XS_BOOL(0);\n"
      "    ok = xs_re_seek(&re, a[1].s, 0, m);\n"
      "    free(re.p);\n"
      "    return XS_BOOL(ok);\n"
      "}\n");
    add_part("remod", "xs_re_is_match",
      "#define xs_re_is_match xs_re_test\n");
    add_part("remod", "xs_re_search",
      "#define xs_re_search xs_re_test\n");
    add_part("remod", "xs_re_match",
      "XS_FN(xs_re_match) {\n"
      "    xs_re re;\n"
      "    int m[XS_RE_GROUPS * 2], ok;\n"
      "    if (!xs_re_open(a, n, 2, &re)) return XS_NULL;\n"
      "    ok = xs_re_seek(&re, a[1].s, 0, m);\n"
      "    free(re.p);\n"
      "    return ok ? xs_strn(a[1].s + m[0], (size_t)(m[1] - m[0])) : XS_NULL;\n"
      "}\n");
    add_part("remod", "xs_re_groups",
      "XS_FN(xs_re_groups) {\n"
      "    xs_re re;\n"
      "    int m[XS_RE_GROUPS * 2];\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    if (!xs_re_open(a, n, 2, &re)) return r;\n"
      "    if (xs_re_seek(&re, a[1].s, 0, m))\n"
      "        for (int g = 1; g < re.groups; g++)\n"
      "            xs_push(r.a, m[2 * g] < 0 || m[2 * g + 1] < 0 ? XS_NULL : xs_strn(a[1].s + m[2 * g], (size_t)(m[2 * g + 1] - m[2 * g])));\n"
      "    free(re.p);\n"
      "    return r;\n"
      "}\n");
    add_part("remod", "xs_re_find_all",
      "XS_FN(xs_re_find_all) {\n"
      "    xs_re re;\n"
      "    int m[XS_RE_GROUPS * 2];\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    if (!xs_re_open(a, n, 2, &re)) return r;\n"
      "    for (int at = 0, l = (int)strlen(a[1].s); at <= l && xs_re_seek(&re, a[1].s, at, m); at = m[1] + (m[1] == m[0]))\n"
      "        xs_push(r.a, xs_strn(a[1].s + m[0], (size_t)(m[1] - m[0])));\n"
      "    free(re.p);\n"
      "    return r;\n"
      "}\n");
    add_part("remod", "xs_re_findall",
      "#define xs_re_findall xs_re_find_all\n");
    add_part("remod", "xs_re_fill",
      "/* $1, $& and \\1 in what replaces a match */\n"
      "static void xs_re_fill(xs_sb *b, const char *s, const int *m, const char *t) {\n"
      "    for (; *t; t++) {\n"
      "        int g = -1;\n"
      "        if (*t == '$' && t[1] == '$') { xs_sbc(b, '$'); t++; continue; }\n"
      "        if (*t == '$' && (t[1] == '&' || (t[1] >= '0' && t[1] <= '9'))) g = t[1] == '&' ? 0 : t[1] - '0';\n"
      "        else if (*t == '\\\\' && t[1] >= '1' && t[1] <= '9') g = t[1] - '0';\n"
      "        if (g < 0) { xs_sbc(b, *t); continue; }\n"
      "        if (m[2 * g] >= 0 && m[2 * g + 1] > m[2 * g]) xs_sbn(b, s + m[2 * g], (size_t)(m[2 * g + 1] - m[2 * g]));\n"
      "        t++;\n"
      "    }\n"
      "}\n");
    add_part("remod", "xs_re_sub",
      "static xs_val xs_re_sub(xs_val *a, int n, int all) {\n"
      "    xs_re re;\n"
      "    int m[XS_RE_GROUPS * 2], at = 0;\n"
      "    xs_sb b = {0};\n"
      "    if (n < 3 || a[0].tag != XT_STR || a[1].tag != XT_STR || a[2].tag != XT_STR) return n > 1 ? a[1] : XS_STR(\"\");\n"
      "    if (!xs_re_open(a, n, 3, &re)) return a[1];\n"
      "    const char *s = a[1].s;\n"
      "    int l = (int)strlen(s);\n"
      "    while (at <= l && xs_re_seek(&re, s, at, m)) {\n"
      "        xs_sbn(&b, s + at, (size_t)(m[0] - at));\n"
      "        xs_re_fill(&b, s, m, a[2].s);\n"
      "        if (!all) { at = m[1]; break; }\n"
      "        if (m[1] > at) at = m[1];\n"
      "        else { if (at < l) xs_sbc(&b, s[at]); at++; }\n"
      "    }\n"
      "    if (at < l) xs_sbs(&b, s + at);\n"
      "    free(re.p);\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("remod", "xs_re_replace",
      "XS_FN(xs_re_replace) { return xs_re_sub(a, n, 0); }\n");
    add_part("remod", "xs_re_replace_all",
      "XS_FN(xs_re_replace_all) { return xs_re_sub(a, n, 1); }\n");
    add_part("remod", "xs_re_split",
      "XS_FN(xs_re_split) {\n"
      "    xs_re re;\n"
      "    int m[XS_RE_GROUPS * 2], at = 0;\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    if (n > 1 && a[0].tag == XT_STR && a[1].tag == XT_STR && !a[0].s[0]) return xs_fail(\"RegexError\", \"re.split: empty pattern\");\n"
      "    if (!xs_re_open(a, n, 2, &re)) return r;\n"
      "    int l = (int)strlen(a[1].s);\n"
      "    while (at <= l && xs_re_seek(&re, a[1].s, at, m)) {\n"
      "        xs_push(r.a, xs_strn(a[1].s + at, (size_t)(m[0] - at)));\n"
      "        at = m[1] > at ? m[1] : at + 1;\n"
      "    }\n"
      "    xs_push(r.a, XS_STR(at < l ? a[1].s + at : \"\"));\n"
      "    free(re.p);\n"
      "    return r;\n"
      "}\n");
    /* ---------------- small ---------------- */
    add_part("small", "xs_rngs",
      "/* ---- random ---- */\n"
      "static uint64_t xs_rngs;\n");
    add_part("small", "xs_rng_seed",
      "static void xs_rng_seed(uint64_t n) {\n"
      "    n += 0x9E3779B97F4A7C15ULL;\n"
      "    n = (n ^ (n >> 30)) * 0xBF58476D1CE4E5B9ULL;\n"
      "    n = (n ^ (n >> 27)) * 0x94D049BB133111EBULL;\n"
      "    n ^= n >> 31;\n"
      "    xs_rngs = n ? n : 1;\n"
      "}\n");
    add_part("small", "xs_rng_next",
      "static uint64_t xs_rng_next(void) {\n"
      "    if (!xs_rngs) { double t = xs_now(); xs_rng_seed((uint64_t)(t * 1e6) ^ (uint64_t)(uintptr_t)&t); }\n"
      "    xs_rngs ^= xs_rngs >> 12;\n"
      "    xs_rngs ^= xs_rngs << 25;\n"
      "    xs_rngs ^= xs_rngs >> 27;\n"
      "    return xs_rngs * 0x2545F4914F6CDD1DULL;\n"
      "}\n");
    add_part("small", "xs_rng_below",
      "static int64_t xs_rng_below(int64_t n) { return n > 0 ? (int64_t)((xs_rng_next() >> 1) % (uint64_t)n) : 0; }\n");
    add_part("small", "xs_rng_unit",
      "static double xs_rng_unit(void) { return (double)(xs_rng_next() >> 11) / 9007199254740992.0; }\n");
    add_part("small", "xs_random_seed",
      "XS_FN(xs_random_seed) { if (n && a[0].tag == XT_INT) xs_rng_seed((uint64_t)a[0].i); return XS_NULL; }\n");
    add_part("small", "xs_random_int",
      "XS_FN(xs_random_int) {\n"
      "    int64_t lo = n > 0 && a[0].tag == XT_INT ? a[0].i : 0, hi = n > 1 && a[1].tag == XT_INT ? a[1].i : 100;\n"
      "    if (hi < lo) { int64_t t = lo; lo = hi; hi = t; }\n"
      "    return XS_INT(lo + xs_rng_below(hi - lo + 1));\n"
      "}\n");
    add_part("small", "xs_random_float",
      "XS_FN(xs_random_float) { (void)a; (void)n; return XS_FLOAT(xs_rng_unit()); }\n");
    add_part("small", "xs_random_bool",
      "XS_FN(xs_random_bool) { (void)a; (void)n; return XS_BOOL(xs_rng_next() >> 63); }\n");
    add_part("small", "xs_random_choice",
      "XS_FN(xs_random_choice) { return n && a[0].tag == XT_ARR && a[0].a->n ? a[0].a->v[xs_rng_below(a[0].a->n)] : XS_NULL; }\n");
    add_part("small", "xs_random_choices",
      "XS_FN(xs_random_choices) {\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    if (n > 1 && a[0].tag == XT_ARR && a[0].a->n)\n"
      "        for (int64_t k = a[1].tag == XT_INT ? a[1].i : 1; k > 0; k--) xs_push(r.a, a[0].a->v[xs_rng_below(a[0].a->n)]);\n"
      "    return r;\n"
      "}\n");
    add_part("small", "xs_random_shuffle",
      "XS_FN(xs_random_shuffle) {\n"
      "    if (!n || a[0].tag != XT_ARR) return XS_NULL;\n"
      "    xs_val r = xs_arr_of(XT_ARR, a[0].a->v, a[0].a->n);\n"
      "    for (int i = r.a->n - 1; i > 0; i--) { int k = (int)xs_rng_below(i + 1); xs_val t = r.a->v[i]; r.a->v[i] = r.a->v[k]; r.a->v[k] = t; }\n"
      "    return r;\n"
      "}\n");
    add_part("small", "xs_random_shuffled",
      "#define xs_random_shuffled xs_random_shuffle\n");
    add_part("small", "xs_random_sample",
      "XS_FN(xs_random_sample) {\n"
      "    if (n < 2 || a[0].tag != XT_ARR) return xs_arr_new(0);\n"
      "    xs_val r = xs_random_shuffle(a, 1);\n"
      "    int64_t k = a[1].tag == XT_INT && a[1].i > 0 ? a[1].i : 0;\n"
      "    if (r.a->n > k) r.a->n = (int)k;\n"
      "    return r;\n"
      "}\n");
    add_part("small", "xs_random_uniform",
      "XS_FN(xs_random_uniform) { double lo = n > 0 ? xs_d(a[0]) : 0.0, hi = n > 1 ? xs_d(a[1]) : 1.0; return XS_FLOAT(lo + xs_rng_unit() * (hi - lo)); }\n");
    add_part("small", "xs_random_gauss",
      "XS_FN(xs_random_gauss) {\n"
      "    double mu = n > 0 ? xs_d(a[0]) : 0.0, sg = n > 1 ? xs_d(a[1]) : 1.0, u = 1.0 - xs_rng_unit(), v = 1.0 - xs_rng_unit();\n"
      "    return XS_FLOAT(mu + sg * (sqrt(-2.0 * log(u)) * cos(2.0 * 3.14159265358979323846 * v)));\n"
      "}\n");
    add_part("small", "xs_random_bytes",
      "XS_FN(xs_random_bytes) { xs_val r = xs_arr_new(0); for (int64_t k = n && a[0].tag == XT_INT ? a[0].i : 0; k > 0; k--) xs_push(r.a, XS_INT((int64_t)(xs_rng_next() >> 56))); return r; }\n");
    add_part("small", "xs_random_hex_str",
      "XS_FN(xs_random_hex_str) {\n"
      "    xs_sb b = {0};\n"
      "    char t[4];\n"
      "    for (int64_t k = n && a[0].tag == XT_INT ? a[0].i : 0; k > 0; k--) { snprintf(t, sizeof t, \"%02x\", (unsigned)(xs_rng_next() >> 56)); xs_sbs(&b, t); }\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("small", "xs_reflect_type_of",
      "/* ---- reflect ---- */\n"
      "XS_FN(xs_reflect_type_of) {\n"
      "    xs_val v = XS_A(0);\n"
      "    switch (v.tag) {\n"
      "    case XT_BIG: return XS_STR(\"bigint\");\n"
      "    case XT_NAT: return XS_STR(\"native_fn\");\n"
      "    case XT_RES: return XS_STR(\"enum\");\n"
      "    case XT_FN: return XS_STR(\"closure\");\n"
      "    case XT_DUR: case XT_OVL: case XT_RE: case XT_SIGNAL: return XS_STR(\"unknown\");\n"
      "    case XT_MAP: { const char *t = xs_sget(v.m, \"__type\"); return XS_STR(t && t[0] ? t : \"map\"); }\n"
      "    default: return XS_STR(xs_typename(v));\n"
      "    }\n"
      "}\n");
    add_part("small", "xs_reflect_fields",
      "XS_FN(xs_reflect_fields) {\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    if (n && xs_is_map(a[0])) XS_EACH(a[0].m, k, v) if (strncmp(k, \"__\", 2)) {\n"
      "        xs_val p = xs_map_new();\n"
      "        xs_set(p.m, \"name\", XS_STR(k));\n"
      "        xs_set(p.m, \"value\", v);\n"
      "        xs_push(r.a, p);\n"
      "    }\n"
      "    return r;\n"
      "}\n");
    add_part("small", "xs_reflect_methods",
      "XS_FN(xs_reflect_methods) {\n"
      "    xs_val r = xs_arr_new(0), *own = n && a[0].tag == XT_MAP ? xs_get(a[0].m, \"__methods\") : NULL;\n"
      "    xs_map *m = own && own->tag == XT_MAP ? own->m : n && a[0].tag == XT_MAP && xs_get(a[0].m, \"__type\") ? a[0].m->proto : NULL;\n"
      "    if (m) XS_EACH(m, k, v) if (xs_callable(v)) xs_push(r.a, XS_STR(k));\n"
      "    xs_sort(r.a, XS_NULL);\n"
      "    return r;\n"
      "}\n");
    add_part("small", "xs_reflect_is_instance",
      "XS_FN(xs_reflect_is_instance) {\n"
      "    if (n < 2 || a[1].tag != XT_STR) return XS_BOOL(0);\n"
      "    if (a[0].tag == XT_MAP && xs_get(a[0].m, \"__type\")) return XS_BOOL(xs_inst_is(a[0], a[1].s));\n"
      "    int t = a[0].tag, plain = t == XT_NULL || t == XT_BOOL || t == XT_INT || t == XT_FLOAT || t == XT_STR || t == XT_ARR || t == XT_MAP || t == XT_RES;\n"
      "    return XS_BOOL(!strcmp(t == XT_NAT ? \"native_fn\" : plain ? xs_typename(a[0]) : \"unknown\", a[1].s));\n"
      "}\n");
    add_part("small", "xs_p_base",
      "/* ---- path ---- */\n"
      "static const char *xs_p_base(const char *s) {\n"
      "    const char *b = s;\n"
      "    for (; *s; s++) if (*s == '/' || *s == '\\\\') b = s + 1;\n"
      "    return b;\n"
      "}\n");
    add_part("small", "xs_p0",
      "static const char *xs_p0(xs_val *a, int n) { return n && a[0].tag == XT_STR ? a[0].s : NULL; }\n");
    add_part("small", "xs_path_basename",
      "XS_FN(xs_path_basename) { const char *p = xs_p0(a, n); return p ? XS_STR(xs_p_base(p)) : XS_NULL; }\n");
    add_part("small", "xs_path_dirname",
      "XS_FN(xs_path_dirname) {\n"
      "    const char *p = xs_p0(a, n), *b = p ? xs_p_base(p) : NULL;\n"
      "    return !p || b == p ? XS_STR(\".\") : b == p + 1 ? XS_STR(\"/\") : xs_strn(p, (size_t)(b - p - 1));\n"
      "}\n");
    add_part("small", "xs_path_ext",
      "XS_FN(xs_path_ext) {\n"
      "    const char *p = xs_p0(a, n), *b = p ? xs_p_base(p) : \"\", *d = strrchr(b, '.');\n"
      "    return XS_STR(d && d > b ? d : \"\");\n"
      "}\n");
    add_part("small", "xs_path_stem",
      "XS_FN(xs_path_stem) {\n"
      "    const char *p = xs_p0(a, n), *b = p ? xs_p_base(p) : \"\", *d = strrchr(b, '.');\n"
      "    return d && d > b ? xs_strn(b, (size_t)(d - b)) : XS_STR(b);\n"
      "}\n");
    add_part("small", "xs_path_join",
      "XS_FN(xs_path_join) {\n"
      "    xs_sb b = {0};\n"
      "    for (int i = 0; i < n; i++) {\n"
      "        if (a[i].tag != XT_STR) continue;\n"
      "        if (b.n && a[i].s[0] != '/' && a[i].s[0] != '\\\\') xs_sbc(&b, '/');\n"
      "        xs_sbs(&b, a[i].s);\n"
      "        while (b.n > 1 && (b.s[b.n - 1] == '/' || b.s[b.n - 1] == '\\\\')) b.s[--b.n] = 0;\n"
      "    }\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("small", "xs_path_sep",
      "static xs_val xs_path_sep(void) { return XS_STR(\"/\"); }\n");
    add_part("small", "xs_padded",
      "/* ---- string and fmt ---- */\n"
      "static xs_val xs_padded(xs_val *a, int n, int left, int right) {\n"
      "    const char *s = n && a[0].tag == XT_STR ? a[0].s : \"\";\n"
      "    int w = n > 1 && a[1].tag == XT_INT ? (int)a[1].i : 0, l = (int)strlen(s);\n"
      "    char c = n > 2 && (a[2].tag == XT_STR || a[2].tag == XT_CHAR) && a[2].s[0] ? a[2].s[0] : ' ';\n"
      "    if (n < 2) return n ? a[0] : XS_STR(\"\");\n"
      "    if (l >= w) return XS_STR(s);\n"
      "    int lp = left && right ? (w - l) / 2 : left ? w - l : 0;\n"
      "    char *r = xs_alloc((size_t)w + 1);\n"
      "    memset(r, c, (size_t)w);\n"
      "    memcpy(r + lp, s, (size_t)l);\n"
      "    return XS_STR(r);\n"
      "}\n");
    add_part("small", "xs_s_pad",
      "static xs_val xs_s_pad(xs_val *a, int n, int where) {\n"
      "    if (n < 2 || a[0].tag != XT_STR || a[1].tag != XT_INT) return XS_A(0);\n"
      "    return xs_cpad(a[0].s, a[1].i, XS_A(2), where);\n"
      "}\n");
    add_part("small", "xs_string_pad_left",
      "XS_FN(xs_string_pad_left) { return xs_s_pad(a, n, 0); }\n");
    add_part("small", "xs_string_pad_right",
      "XS_FN(xs_string_pad_right) { return xs_s_pad(a, n, 1); }\n");
    add_part("small", "xs_string_center",
      "XS_FN(xs_string_center) { return xs_s_pad(a, n, 2); }\n");
    add_part("small", "xs_string_truncate",
      "XS_FN(xs_string_truncate) {\n"
      "    if (n < 2 || a[0].tag != XT_STR || a[1].tag != XT_INT) return XS_A(0);\n"
      "    return xs_ctrunc(a[0].s, a[1].i, n > 2 && a[2].tag == XT_STR ? a[2].s : \"...\");\n"
      "}\n");
    add_part("small", "xs_string_camel_to_snake",
      "XS_FN(xs_string_camel_to_snake) {\n"
      "    xs_sb b = {0};\n"
      "    if (!n || a[0].tag != XT_STR) return XS_NULL;\n"
      "    for (const char *s = a[0].s; *s; s++) { if (isupper((unsigned char)*s) && s > a[0].s) xs_sbc(&b, '_'); xs_sbc(&b, (char)tolower((unsigned char)*s)); }\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("small", "xs_string_snake_to_camel",
      "XS_FN(xs_string_snake_to_camel) {\n"
      "    xs_sb b = {0};\n"
      "    int up = 0;\n"
      "    if (!n || a[0].tag != XT_STR) return XS_NULL;\n"
      "    for (const char *s = a[0].s; *s; s++) { if (*s == '_') { up = 1; continue; } xs_sbc(&b, up ? (char)toupper((unsigned char)*s) : *s); up = 0; }\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("small", "xs_string_escape_html",
      "XS_FN(xs_string_escape_html) {\n"
      "    xs_sb b = {0};\n"
      "    if (!n || a[0].tag != XT_STR) return XS_NULL;\n"
      "    for (const char *s = a[0].s; *s; s++)\n"
      "        if (*s == '&') xs_sbs(&b, \"&amp;\");\n"
      "        else if (*s == '<') xs_sbs(&b, \"&lt;\");\n"
      "        else if (*s == '>') xs_sbs(&b, \"&gt;\");\n"
      "        else if (*s == '\"') xs_sbs(&b, \"&quot;\");\n"
      "        else if (*s == '\\'') xs_sbs(&b, \"&#39;\");\n"
      "        else xs_sbc(&b, *s);\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("small", "xs_string_is_numeric",
      "XS_FN(xs_string_is_numeric) {\n"
      "    const char *s = n && a[0].tag == XT_STR ? a[0].s : \"\";\n"
      "    int digits = 0, dots = 0;\n"
      "    if (*s == '+' || *s == '-') s++;\n"
      "    for (; *s; s++) {\n"
      "        if (isdigit((unsigned char)*s)) digits++;\n"
      "        else if (*s != '.' || dots++) return XS_BOOL(0);\n"
      "    }\n"
      "    return XS_BOOL(digits > 0);\n"
      "}\n");
    add_part("small", "xs_string_words",
      "XS_FN(xs_string_words) {\n"
      "    xs_val r = xs_arr_new(0);\n"
      "    for (const char *s = n && a[0].tag == XT_STR ? a[0].s : \"\"; *s;) {\n"
      "        const char *b;\n"
      "        while (*s && isspace((unsigned char)*s)) s++;\n"
      "        for (b = s; *s && !isspace((unsigned char)*s); s++) { }\n"
      "        if (s > b) xs_push(r.a, xs_strn(b, (size_t)(s - b)));\n"
      "    }\n"
      "    return r;\n"
      "}\n");
    add_part("small", "xs_string_levenshtein",
      "XS_FN(xs_string_levenshtein) {\n"
      "    if (n < 2 || a[0].tag != XT_STR || a[1].tag != XT_STR) return XS_INT(0);\n"
      "    /* by characters, not bytes */\n"
      "    size_t l = (size_t)xs_u8len(a[0].s), m = (size_t)xs_u8len(a[1].s);\n"
      "    int *x = xs_alloc((l + 1) * sizeof *x), *y = xs_alloc((m + 1) * sizeof *y), *d = xs_alloc((m + 1) * sizeof *d);\n"
      "    for (const char *s = a[0].s; *s;) s += xs_u8(s, x++);\n"
      "    for (const char *s = a[1].s; *s;) s += xs_u8(s, y++);\n"
      "    x -= l; y -= m;\n"
      "    for (size_t j = 0; j <= m; j++) d[j] = (int)j;\n"
      "    for (size_t i = 1; i <= l; i++) {\n"
      "        int prev = d[0];\n"
      "        d[0] = (int)i;\n"
      "        for (size_t j = 1; j <= m; j++) {\n"
      "            int old = d[j], k = prev < d[j - 1] ? prev : d[j - 1];\n"
      "            d[j] = x[i - 1] == y[j - 1] ? prev : 1 + (k < old ? k : old);\n"
      "            prev = old;\n"
      "        }\n"
      "    }\n"
      "    return XS_INT(d[m]);\n"
      "}\n");
    add_part("small", "xs_string_similarity",
      "XS_FN(xs_string_similarity) {\n"
      "    if (n < 2 || a[0].tag != XT_STR || a[1].tag != XT_STR) return XS_FLOAT(0.0);\n"
      "    int64_t l = xs_u8len(a[0].s), m = xs_u8len(a[1].s);\n"
      "    if (m > l) l = m;\n"
      "    return XS_FLOAT(l ? 1.0 - (double)xs_string_levenshtein(a, n).i / (double)l : 1.0);\n"
      "}\n");
    add_part("small", "xs_string_repeat",
      "XS_FN(xs_string_repeat) { return n < 2 || a[0].tag != XT_STR || a[1].tag != XT_INT ? XS_NULL : xs_mul_slow(a[0], a[1]); }\n");
    add_part("small", "xs_string_chars",
      "XS_FN(xs_string_chars) { xs_val r = XS_NULL; if (n && a[0].tag == XT_STR) xs_str_method(a[0], XM_chars, a, 0, &r); return r; }\n");
    add_part("small", "xs_string_bytes",
      "XS_FN(xs_string_bytes) { return n && a[0].tag == XT_STR ? xs_b_bytes(a, 1) : XS_NULL; }\n");
    add_part("small", "xs_fmt_pad_left",
      "XS_FN(xs_fmt_pad_left) { return xs_padded(a, n, 1, 0); }\n");
    add_part("small", "xs_fmt_pad",
      "#define xs_fmt_pad xs_fmt_pad_left\n");
    add_part("small", "xs_fmt_pad_right",
      "XS_FN(xs_fmt_pad_right) { return xs_padded(a, n, 0, 1); }\n");
    add_part("small", "xs_fmt_center",
      "XS_FN(xs_fmt_center) { return xs_padded(a, n, 1, 1); }\n");
    add_part("small", "xs_fmtd",
      "static xs_val xs_fmtd(const char *f, ...) {\n"
      "    char b[512];\n"
      "    va_list ap;\n"
      "    va_start(ap, f);\n"
      "    vsnprintf(b, sizeof b, f, ap);\n"
      "    va_end(ap);\n"
      "    return xs_str(b);\n"
      "}\n");
    add_part("small", "xs_toi",
      "static int64_t xs_toi(xs_val v) { return v.tag == XT_FLOAT ? (int64_t)v.f : v.tag == XT_INT || v.tag == XT_BOOL ? v.i : 0; }\n");
    add_part("small", "xs_fmt_number",
      "XS_FN(xs_fmt_number) { return n ? xs_fmtd(\"%.*f\", n > 1 && a[1].tag == XT_INT ? (int)a[1].i : 2, xs_d(a[0])) : XS_STR(\"0\"); }\n");
    add_part("small", "xs_fmt_hex",
      "XS_FN(xs_fmt_hex) { return n ? xs_fmtd(\"0x%llx\", (long long)xs_toi(a[0])) : XS_STR(\"0x0\"); }\n");
    add_part("small", "xs_fmt_oct",
      "XS_FN(xs_fmt_oct) { return n ? xs_fmtd(\"0o%llo\", (long long)xs_toi(a[0])) : XS_STR(\"0o0\"); }\n");
    add_part("small", "xs_fmt_bin",
      "XS_FN(xs_fmt_bin) {\n"
      "    int64_t v = n ? xs_toi(a[0]) : 0;\n"
      "    char *s = xs_radix(XS_INT(v), 2);\n"
      "    return xs_fmtd(\"%s0b%s\", v < 0 ? \"-\" : \"\", s + (v < 0));\n"
      "}\n");
    add_part("small", "xs_fmt_comma",
      "XS_FN(xs_fmt_comma) {\n"
      "    if (!n) return XS_STR(\"0\");\n"
      "    if (!xs_is_num(a[0])) return xs_fail(\"TypeError\", \"fmt.comma() expected a number, got %s\", xs_tstr(a[0]));\n"
      "    /* the digits before the point in threes, the rest as str() shows it */\n"
      "    const char *s = xs_show(a[0]);\n"
      "    size_t st = *s == '-', e = st;\n"
      "    while (s[e] >= '0' && s[e] <= '9') e++;\n"
      "    xs_sb b = {0};\n"
      "    xs_sbn(&b, s, st);\n"
      "    for (size_t j = st; j < e; j++) { if (j > st && (e - j) % 3 == 0) xs_sbc(&b, ','); xs_sbc(&b, s[j]); }\n"
      "    xs_sbs(&b, s + e);\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("small", "xs_fmt_filesize",
      "XS_FN(xs_fmt_filesize) {\n"
      "    static const char *const u[] = { \"B\", \"KB\", \"MB\", \"GB\", \"TB\", \"PB\" };\n"
      "    double v = n ? xs_d(a[0]) : 0.0;\n"
      "    int k = 0;\n"
      "    while (v >= 1024.0 && k < 5) { v /= 1024.0; k++; }\n"
      "    if (!k) return xs_fmtd(\"%.0f B\", v);\n"
      "    char t[400];\n"
      "    snprintf(t, sizeof t, \"%.2f\", v);\n"
      "    if (t[strlen(t) - 1] == '0') t[strlen(t) - 1] = 0;\n"
      "    return xs_fmtd(\"%s %s\", t, u[k]);\n"
      "}\n");
    add_part("small", "xs_fmt_ordinal",
      "XS_FN(xs_fmt_ordinal) {\n"
      "    int64_t v = n ? xs_toi(a[0]) : 0, m = v < 0 ? -v : v;\n"
      "    return xs_fmtd(\"%lld%s\", (long long)v, m % 100 >= 11 && m % 100 <= 13 ? \"th\" : m % 10 == 1 ? \"st\" : m % 10 == 2 ? \"nd\" : m % 10 == 3 ? \"rd\" : \"th\");\n"
      "}\n");
    add_part("small", "xs_fmt_pluralize",
      "XS_FN(xs_fmt_pluralize) {\n"
      "    xs_val c = XS_INT(0);\n"
      "    const char *w = NULL, *p = NULL;\n"
      "    int got = 0;\n"
      "    if (n < 2) return XS_STR(\"\");\n"
      "    for (int i = 0; i < n; i++) {\n"
      "        if ((a[i].tag == XT_INT || a[i].tag == XT_FLOAT) && !got) { c = a[i]; got = 1; }\n"
      "        else if (a[i].tag == XT_STR) { if (!w) w = a[i].s; else if (!p) p = a[i].s; }\n"
      "    }\n"
      "    long long k = (long long)xs_toi(c);\n"
      "    if (!w) w = \"\";\n"
      "    return k == 1 ? xs_fmtd(\"%lld %s\", k, w) : p ? xs_fmtd(\"%lld %s\", k, p) : xs_fmtd(\"%lld %ss\", k, w);\n"
      "}\n");
    add_part("small", "xs_fmt_sprintf",
      "XS_FN(xs_fmt_sprintf) {\n"
      "    xs_sb b = {0};\n"
      "    int at = 1;\n"
      "    if (!n || a[0].tag != XT_STR) return XS_STR(\"\");\n"
      "    for (const char *s = a[0].s; *s; s++) {\n"
      "        if (*s != '{' || s[1] != '}') { xs_sbc(&b, *s); continue; }\n"
      "        if (at < n) xs_sbs(&b, xs_show(a[at++]));\n"
      "        s++;\n"
      "    }\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("small", "xs_base64_encode",
      "/* ---- base64 ---- */\n"
      "XS_FN(xs_base64_encode) {\n"
      "    static const char t[] = \"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/\";\n"
      "    xs_sb in = {0}, b = {0};\n"
      "    if (!n || (a[0].tag != XT_STR && a[0].tag != XT_ARR)) return XS_NULL;\n"
      "    if (a[0].tag == XT_STR) xs_sbs(&in, a[0].s);\n"
      "    else for (int i = 0; i < a[0].a->n; i++) xs_sbc(&in, (char)a[0].a->v[i].i);\n"
      "    for (size_t i = 0; i < in.n; i += 3) {\n"
      "        unsigned v = (unsigned)(unsigned char)in.s[i] << 16 | (i + 1 < in.n ? (unsigned)(unsigned char)in.s[i + 1] << 8 : 0) |\n"
      "                     (i + 2 < in.n ? (unsigned)(unsigned char)in.s[i + 2] : 0);\n"
      "        xs_sbc(&b, t[v >> 18 & 63]);\n"
      "        xs_sbc(&b, t[v >> 12 & 63]);\n"
      "        xs_sbc(&b, i + 1 < in.n ? t[v >> 6 & 63] : '=');\n"
      "        xs_sbc(&b, i + 2 < in.n ? t[v & 63] : '=');\n"
      "    }\n"
      "    free(in.s);\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("small", "xs_b64",
      "static int xs_b64(int c) {\n"
      "    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;\n"
      "}\n");
    add_part("small", "xs_base64_decode",
      "XS_FN(xs_base64_decode) {\n"
      "    xs_sb b = {0};\n"
      "    if (!n || a[0].tag != XT_STR) return XS_NULL;\n"
      "    /* blanks and line breaks are skipped, the = padding may be left out;\n"
      "       anything else that isn't base64 is an error */\n"
      "    const char *s = a[0].s;\n"
      "    int q[4], nq = 0, pad = 0;\n"
      "    for (int j = 0;; j++) {\n"
      "        int c = (unsigned char)s[j];\n"
      "        if (c == ' ' || c == '\\n' || c == '\\r' || c == '\\t') continue;\n"
      "        if (c == '=') { pad++; continue; }\n"
      "        if (c && (xs_b64(c) < 0 || pad)) return xs_fail(\"ValueError\", \"base64.decode: not base64 at offset %d\", j);\n"
      "        if (c) q[nq++] = xs_b64(c);\n"
      "        if (nq == 4 || (!c && nq > 0)) {\n"
      "            if (nq == 1) return xs_fail(\"ValueError\", \"base64.decode: the input ends in the middle of a byte\");\n"
      "            xs_sbc(&b, (char)(q[0] << 2 | q[1] >> 4));\n"
      "            if (nq > 2) xs_sbc(&b, (char)(q[1] << 4 | q[2] >> 2));\n"
      "            if (nq > 3) xs_sbc(&b, (char)(q[2] << 6 | q[3]));\n"
      "            nq = 0;\n"
      "        }\n"
      "        if (!c) break;\n"
      "    }\n"
      "    return XS_STR(xs_sbz(&b));\n"
      "}\n");
    add_part("small", "xs_cli_spec",
      "/* ---- cli ---- */\n"
      "static xs_arr xs_cli_spec;\n");
    add_part("small", "xs_cli_get",
      "static const char *xs_cli_get(xs_val s, const char *k) { const char *v = xs_sget(s.m, k); return v ? v : \"\"; }\n");
    add_part("small", "xs_cli_find",
      "static xs_val *xs_cli_find(const char *name, const char *type) {\n"
      "    for (int i = 0; i < xs_cli_spec.n; i++)\n"
      "        if (!strcmp(xs_cli_get(xs_cli_spec.v[i], \"type\"), type) && !strcmp(xs_cli_get(xs_cli_spec.v[i], \"name\"), name)) return &xs_cli_spec.v[i];\n"
      "    return NULL;\n"
      "}\n");
    add_part("small", "xs_cli_add",
      "static xs_val xs_cli_add(xs_val *a, int n, const char *type) {\n"
      "    if (!n || a[0].tag != XT_STR) return XS_NULL;\n"
      "    xs_val s = xs_map_new(), *old;\n"
      "    int at = 1;\n"
      "    xs_set(s.m, \"name\", a[0]);\n"
      "    xs_set(s.m, \"type\", XS_STR(type));\n"
      "    if (!strcmp(type, \"option\")) { xs_set(s.m, \"default\", XS_A(1)); at = 2; }\n"
      "    else if (n > 1 && a[1].tag == XT_MAP) XS_EACH(a[1].m, k, v) xs_set(s.m, k, v);\n"
      "    if (n > at && a[at].tag == XT_STR) xs_set(s.m, \"help\", a[at]);\n"
      "    if ((old = xs_cli_find(a[0].s, type))) *old = s; else xs_push(&xs_cli_spec, s);\n"
      "    return s;\n"
      "}\n");
    add_part("small", "xs_cli_flag",
      "XS_FN(xs_cli_flag) { return xs_cli_add(a, n, \"flag\"); }\n");
    add_part("small", "xs_cli_option",
      "XS_FN(xs_cli_option) { return xs_cli_add(a, n, \"option\"); }\n");
    add_part("small", "xs_cli_positional",
      "XS_FN(xs_cli_positional) { return xs_cli_add(a, n, \"positional\"); }\n");
    add_part("small", "xs_cli_value",
      "/* the text given, as the type the option's default has */\n"
      "static xs_val xs_cli_value(xs_val *spec, const char *s) {\n"
      "    xs_val *d = spec ? xs_get(spec->m, \"default\") : NULL;\n"
      "    char *e;\n"
      "    if (d && d->tag == XT_INT) { long long v = strtoll(s, &e, 10); if (*s && !*e) return XS_INT(v); }\n"
      "    else if (d && d->tag == XT_FLOAT) { double v = strtod(s, &e); if (*s && !*e) return XS_FLOAT(v); }\n"
      "    else if (d && d->tag == XT_BOOL) return XS_BOOL(strcmp(s, \"false\") && strcmp(s, \"0\"));\n"
      "    return XS_STR(s);\n"
      "}\n");
    add_part("small", "xs_cli_parse",
      "XS_FN(xs_cli_parse) {\n"
      "    xs_val out = xs_map_new(), rest = xs_arr_new(0);\n"
      "    xs_arr none = {0}, *v = n && a[0].tag == XT_ARR ? a[0].a : &none;\n"
      "    int only = 0, at = 0;\n"
      "    for (int i = 0; i < v->n; i++) {\n"
      "        const char *s = v->v[i].tag == XT_STR ? v->v[i].s : \"\", *next = i + 1 < v->n && v->v[i + 1].tag == XT_STR ? v->v[i + 1].s : NULL;\n"
      "        if (only || s[0] != '-' || !s[1]) xs_push(rest.a, v->v[i]);\n"
      "        else if (!strcmp(s, \"--\")) only = 1;\n"
      "        else if (s[1] == '-') {\n"
      "            const char *eq = strchr(s + 2, '=');\n"
      "            char *k = eq ? xs_sdupn(s + 2, (size_t)(eq - s - 2)) : xs_sdup(s + 2);\n"
      "            xs_val *o = xs_cli_find(k, \"option\");\n"
      "            if (eq) xs_set(out.m, k, xs_cli_value(o, eq + 1));\n"
      "            else if (o && next) { xs_set(out.m, k, xs_cli_value(o, next)); i++; }\n"
      "            else xs_set(out.m, k, XS_BOOL(1));\n"
      "        } else {\n"
      "            char *k = xs_sdupn(s + 1, 1);\n"
      "            if (!s[2] && next && next[0] != '-' && !xs_cli_find(k, \"flag\")) { xs_set(out.m, k, xs_cli_value(xs_cli_find(k, \"option\"), next)); i++; }\n"
      "            else xs_set(out.m, k, XS_BOOL(1));\n"
      "        }\n"
      "    }\n"
      "    for (int i = 0; i < xs_cli_spec.n; i++) {\n"
      "        xs_val s = xs_cli_spec.v[i], *d = xs_get(s.m, \"default\");\n"
      "        const char *name = xs_cli_get(s, \"name\"), *type = xs_cli_get(s, \"type\");\n"
      "        if (!strcmp(type, \"positional\")) { xs_set(out.m, name, at < rest.a->n ? rest.a->v[at] : XS_NULL); at++; }\n"
      "        else if (!xs_get(out.m, name)) xs_set(out.m, name, d ? *d : !strcmp(type, \"flag\") ? XS_BOOL(0) : XS_NULL);\n"
      "    }\n"
      "    xs_set(out.m, \"args\", rest);\n"
      "    return out;\n"
      "}\n");
    add_part("small", "xs_log_level",
      "/* ---- log and test ---- */\n"
      "static int xs_log_level = 1;\n");
    add_part("small", "xs_logged",
      "static xs_val xs_logged(int level, const char *what, xs_val *a, int n) {\n"
      "    if (xs_log_level <= level) { fflush(stdout); fprintf(stderr, \"[%s] %s\\n\", what, n ? xs_show(a[0]) : \"\"); }\n"
      "    return XS_NULL;\n"
      "}\n");
    add_part("small", "xs_log_debug",
      "XS_FN(xs_log_debug) { return xs_logged(0, \"debug\", a, n); }\n");
    add_part("small", "xs_log_info",
      "XS_FN(xs_log_info) { return xs_logged(1, \"info\", a, n); }\n");
    add_part("small", "xs_log_warn",
      "XS_FN(xs_log_warn) { return xs_logged(2, \"warn\", a, n); }\n");
    add_part("small", "xs_log_error",
      "XS_FN(xs_log_error) { return xs_logged(3, \"error\", a, n); }\n");
    add_part("small", "xs_log_fatal",
      "XS_FN(xs_log_fatal) { fflush(stdout); fprintf(stderr, \"[FATAL] %s\\n\", n ? xs_show(a[0]) : \"fatal\"); exit(1); return XS_NULL; }\n");
    add_part("small", "xs_log_set_level",
      "XS_FN(xs_log_set_level) { if (n && a[0].tag == XT_INT) xs_log_level = (int)a[0].i; return XS_NULL; }\n");
    add_part("small", "xs_t_fail xs_t_pass",
      "static int xs_t_pass, xs_t_fail;\n");
    add_part("small", "xs_t_check",
      "static xs_val xs_t_check(int ok, const char *why, xs_val *a, int n, int at) {\n"
      "    if (ok) xs_t_pass++;\n"
      "    else { xs_t_fail++; fflush(stdout); fprintf(stderr, \"[FAIL] %s\\n\", at < n && a[at].tag == XT_STR ? a[at].s : why); }\n"
      "    return XS_NULL;\n"
      "}\n");
    add_part("small", "xs_test_assert",
      "XS_FN(xs_test_assert) { return xs_t_check(n && xs_truthy(a[0]), \"assertion failed\", a, n, 1); }\n");
    add_part("small", "xs_test_assert_eq",
      "XS_FN(xs_test_assert_eq) { return xs_t_check(n > 1 && xs_eq(a[0], a[1]), \"assert_eq failed\", a, n, 2); }\n");
    add_part("small", "xs_test_assert_ne",
      "XS_FN(xs_test_assert_ne) { return xs_t_check(n > 1 && !xs_eq(a[0], a[1]), \"assert_ne failed\", a, n, 2); }\n");
    add_part("small", "xs_test_assert_gt",
      "XS_FN(xs_test_assert_gt) { return xs_t_check(n > 1 && xs_cmp(a[0], a[1]) > 0, \"assert_gt failed\", a, n, 2); }\n");
    add_part("small", "xs_test_assert_lt",
      "XS_FN(xs_test_assert_lt) { return xs_t_check(n > 1 && xs_cmp(a[0], a[1]) < 0, \"assert_lt failed\", a, n, 2); }\n");
    add_part("small", "xs_test_assert_close",
      "XS_FN(xs_test_assert_close) { return n < 3 ? XS_NULL : xs_t_check(fabs(xs_d(a[0]) - xs_d(a[1])) <= xs_d(a[2]), \"assert_close failed\", a, n, 3); }\n");
    add_part("small", "xs_test_assert_throws",
      "XS_FN(xs_test_assert_throws) {\n"
      "    int threw = 0;\n"
      "    if (!n) return XS_NULL;\n"
      "    if (xs_callable(a[0])) {\n"
      "        xs_call(a[0], NULL, 0);\n"
      "        if (xs_err == 2) return XS_NULL;\n"
      "        if (xs_err) { threw = 1; xs_catch(); }\n"
      "    }\n"
      "    return xs_t_check(threw, \"assert_throws failed\", a, n, 1);\n"
      "}\n");
    add_part("small", "xs_t_one",
      "static int xs_t_one(const char *name, xs_val f) {\n"
      "    int before = xs_t_fail;\n"
      "    fflush(stdout);\n"
      "    fprintf(stderr, \"[RUN] %s\\n\", name);\n"
      "    xs_call(f, NULL, 0);\n"
      "    if (xs_err == 2) return 0;\n"
      "    fflush(stdout);\n"
      "    if (xs_err) {\n"
      "        xs_val e = xs_catch(), *m = e.tag == XT_MAP ? xs_get(e.m, \"message\") : NULL;\n"
      "        fprintf(stderr, \"[FAIL] %s: %s\\n\", name, xs_show(m ? *m : e));\n"
      "        xs_t_fail++;\n"
      "    }\n"
      "    if (xs_t_fail == before) fprintf(stderr, \"[PASS] %s\\n\", name);\n"
      "    return xs_t_fail == before;\n"
      "}\n");
    add_part("small", "xs_test_run",
      "XS_FN(xs_test_run) {\n"
      "    if (n && xs_is_map(a[0])) {\n"
      "        int p = 0, f = 0;\n"
      "        XS_EACH(a[0].m, k, v) if (xs_callable(v) && !xs_err) { if (xs_t_one(k, v)) p++; else f++; }\n"
      "        fprintf(stderr, \"[SUMMARY] %d passed, %d failed\\n\", p, f);\n"
      "        return XS_INT(f);\n"
      "    }\n"
      "    return n > 1 && xs_callable(a[1]) ? XS_BOOL(xs_t_one(a[0].tag == XT_STR ? a[0].s : \"test\", a[1])) : XS_NULL;\n"
      "}\n");
    add_part("small", "xs_test_summary",
      "XS_FN(xs_test_summary) { (void)a; (void)n; fflush(stdout); fprintf(stderr, \"[SUMMARY] %d passed, %d failed\\n\", xs_t_pass, xs_t_fail); return XS_INT(xs_t_fail); }\n");
    /* ---------------- time ---------------- */
    add_part("time", "xs_time_now",
      "/* ---- time ---- */\n"
      "XS_FN(xs_time_now) { (void)a; (void)n; return XS_FLOAT(xs_now()); }\n");
    add_part("time", "xs_time_now_ns",
      "XS_FN(xs_time_now_ns) {\n"
      "    (void)a; (void)n;\n"
      "#if defined(_WIN32)\n"
      "    return XS_INT((int64_t)(xs_now() * 1e7) * 100);\n"
      "#else\n"
      "    struct timespec t;\n"
      "    clock_gettime(CLOCK_REALTIME, &t);\n"
      "    return XS_INT((int64_t)t.tv_sec * 1000000000LL + t.tv_nsec);\n"
      "#endif\n"
      "}\n");
    add_part("time", "xs_time_millis",
      "XS_FN(xs_time_millis) { return XS_INT(xs_time_now_ns(a, n).i / 1000000); }\n");
    add_part("time", "xs_time_now_ms",
      "#define xs_time_now_ms xs_time_millis\n");
    add_part("time", "xs_time_monotonic",
      "XS_FN(xs_time_monotonic) {\n"
      "    (void)a; (void)n;\n"
      "#if defined(_WIN32)\n"
      "    LARGE_INTEGER f, c;\n"
      "    QueryPerformanceFrequency(&f);\n"
      "    QueryPerformanceCounter(&c);\n"
      "    return XS_FLOAT((double)c.QuadPart / (double)f.QuadPart);\n"
      "#else\n"
      "    struct timespec t;\n"
      "    clock_gettime(CLOCK_MONOTONIC, &t);\n"
      "    return XS_FLOAT((double)t.tv_sec + (double)t.tv_nsec / 1e9);\n"
      "#endif\n"
      "}\n");
    add_part("time", "xs_time_clock",
      "#define xs_time_clock xs_time_monotonic\n");
    add_part("time", "xs_nap_for",
      "static xs_val xs_nap_for(double s) {\n"
      "    xs_sleep(s);\n"
      "    return xs_cancelled() ? xs_fail(\"Cancelled\", \"task cancelled by sibling failure\") : XS_NULL;\n"
      "}\n");
    add_part("time", "xs_time_sleep",
      "XS_FN(xs_time_sleep) { return n ? xs_nap_for(xs_secs(a[0])) : XS_NULL; }\n");
    add_part("time", "xs_time_sleep_ms",
      "XS_FN(xs_time_sleep_ms) { return n ? xs_nap_for(a[0].tag == XT_DUR ? xs_secs(a[0]) : xs_d(a[0]) / 1000.0) : XS_NULL; }\n");
    add_part("time", "xs_time_stopwatch",
      "XS_FN(xs_time_stopwatch) { (void)a; (void)n; xs_val m = xs_map_new(); xs_set(m.m, \"_start\", XS_FLOAT(xs_now())); return m; }\n");
    add_part("time", "xs_tm",
      "static struct tm xs_tm(xs_val *a, int n) {\n"
      "    time_t t = n && (a[0].tag == XT_INT || a[0].tag == XT_FLOAT) ? (time_t)xs_d(a[0]) : time(NULL);\n"
      "    struct tm *p = localtime(&t), z;\n"
      "    memset(&z, 0, sizeof z);\n"
      "    return p ? *p : z;\n"
      "}\n");
    add_part("time", "xs_time_year",
      "XS_FN(xs_time_year) { return XS_INT(xs_tm(a, n).tm_year + 1900); }\n");
    add_part("time", "xs_time_month",
      "XS_FN(xs_time_month) { return XS_INT(xs_tm(a, n).tm_mon + 1); }\n");
    add_part("time", "xs_time_day",
      "XS_FN(xs_time_day) { return XS_INT(xs_tm(a, n).tm_mday); }\n");
    add_part("time", "xs_time_hour",
      "XS_FN(xs_time_hour) { return XS_INT(xs_tm(a, n).tm_hour); }\n");
    add_part("time", "xs_time_minute",
      "XS_FN(xs_time_minute) { return XS_INT(xs_tm(a, n).tm_min); }\n");
    add_part("time", "xs_time_second",
      "XS_FN(xs_time_second) { return XS_INT(xs_tm(a, n).tm_sec); }\n");
    add_part("time", "xs_time_format",
      "XS_FN(xs_time_format) {\n"
      "    char b[256] = \"\";\n"
      "    struct tm t = xs_tm(a, n);\n"
      "    if (!n) return XS_STR(\"\");\n"
      "    strftime(b, sizeof b, n > 1 && a[1].tag == XT_STR ? a[1].s : \"%Y-%m-%d %H:%M:%S\", &t);\n"
      "    return xs_str(b);\n"
      "}\n");
    add_part("time", "xs_time_date",
      "XS_FN(xs_time_date) {\n"
      "    struct tm t = xs_tm(a, n);\n"
      "    xs_val m = xs_map_new();\n"
      "    xs_set(m.m, \"year\", XS_INT(t.tm_year + 1900)); xs_set(m.m, \"month\", XS_INT(t.tm_mon + 1)); xs_set(m.m, \"day\", XS_INT(t.tm_mday));\n"
      "    xs_set(m.m, \"hour\", XS_INT(t.tm_hour)); xs_set(m.m, \"minute\", XS_INT(t.tm_min)); xs_set(m.m, \"second\", XS_INT(t.tm_sec));\n"
      "    xs_set(m.m, \"weekday\", XS_INT(t.tm_wday));\n"
      "    return m;\n"
      "}\n");
    add_part("time", "xs_time_to_iso",
      "XS_FN(xs_time_to_iso) {\n"
      "    char b[64];\n"
      "    if (!n || (a[0].tag != XT_INT && a[0].tag != XT_FLOAT)) return XS_STR(\"\");\n"
      "    time_t t = (time_t)xs_d(a[0]);\n"
      "    struct tm *p = gmtime(&t);\n"
      "    if (!p) return XS_STR(\"\");\n"
      "    strftime(b, sizeof b, \"%Y-%m-%dT%H:%M:%SZ\", p);\n"
      "    return xs_str(b);\n"
      "}\n");
    add_part("time", "xs_strptime",
      "/* reads s by fmt, as strptime does where there is one */\n"
      "static const char *xs_strptime(const char *s, const char *fmt, struct tm *t) {\n"
      "    static const char *const mon[] = { \"january\", \"february\", \"march\", \"april\", \"may\", \"june\", \"july\", \"august\", \"september\", \"october\", \"november\", \"december\" };\n"
      "    int pm = -1;\n"
      "    for (; *fmt; fmt++) {\n"
      "        if (isspace((unsigned char)*fmt)) { while (isspace((unsigned char)*s)) s++; continue; }\n"
      "        if (*fmt != '%') { if (*s++ != *fmt) return NULL; continue; }\n"
      "        int lo = 0, hi = 0, w = 2, v = 0, c = *++fmt;\n"
      "        const char *sub = NULL;\n"
      "        switch (c) {\n"
      "        case 'Y': hi = 9999; w = 4; break;\n"
      "        case 'm': case 'I': lo = 1; hi = 12; break;\n"
      "        case 'd': case 'e': lo = 1; hi = 31; break;\n"
      "        case 'H': hi = 23; break;\n"
      "        case 'M': hi = 59; break;\n"
      "        case 'S': hi = 60; break;\n"
      "        case 'y': hi = 99; break;\n"
      "        case 'j': lo = 1; hi = 366; w = 3; break;\n"
      "        case 'T': sub = \"%H:%M:%S\"; break;\n"
      "        case 'F': sub = \"%Y-%m-%d\"; break;\n"
      "        case 'D': sub = \"%m/%d/%y\"; break;\n"
      "        case 'R': sub = \"%H:%M\"; break;\n"
      "        case 'p':\n"
      "            pm = tolower((unsigned char)*s) == 'p';\n"
      "            if ((!pm && tolower((unsigned char)*s) != 'a') || tolower((unsigned char)s[1]) != 'm') return NULL;\n"
      "            s += 2;\n"
      "            continue;\n"
      "        case 'b': case 'B': case 'h': {\n"
      "            int k = 0;\n"
      "            size_t i = 0;\n"
      "            for (; k < 12; k++) {\n"
      "                for (i = 0; mon[k][i] && tolower((unsigned char)s[i]) == mon[k][i]; i++) { }\n"
      "                if (i >= 3) break;\n"
      "            }\n"
      "            if (k == 12) return NULL;\n"
      "            s += mon[k][i] ? 3 : i;\n"
      "            t->tm_mon = k;\n"
      "            continue;\n"
      "        }\n"
      "        case '%': if (*s++ != '%') return NULL; continue;\n"
      "        default: return NULL;\n"
      "        }\n"
      "        if (sub) { if (!(s = xs_strptime(s, sub, t))) return NULL; continue; }\n"
      "        while (*s == ' ') s++;\n"
      "        if (!isdigit((unsigned char)*s)) return NULL;\n"
      "        while (w-- && isdigit((unsigned char)*s)) v = v * 10 + (*s++ - '0');\n"
      "        if (v < lo || v > hi) return NULL;\n"
      "        if (c == 'Y') t->tm_year = v - 1900;\n"
      "        else if (c == 'y') t->tm_year = v < 69 ? v + 100 : v;\n"
      "        else if (c == 'm') t->tm_mon = v - 1;\n"
      "        else if (c == 'd' || c == 'e') t->tm_mday = v;\n"
      "        else if (c == 'H' || c == 'I') t->tm_hour = v;\n"
      "        else if (c == 'M') t->tm_min = v;\n"
      "        else if (c == 'S') t->tm_sec = v;\n"
      "        else t->tm_yday = v - 1;\n"
      "    }\n"
      "    if (pm >= 0) t->tm_hour = t->tm_hour % 12 + (pm ? 12 : 0);\n"
      "    return s;\n"
      "}\n");
    add_part("time", "xs_time_parse",
      "XS_FN(xs_time_parse) {\n"
      "    struct tm t;\n"
      "    const char *f = n > 1 && a[1].tag == XT_STR ? a[1].s : NULL;\n"
      "    if (!n || a[0].tag != XT_STR) return XS_NULL;\n"
      "    memset(&t, 0, sizeof t);\n"
      "    if (!xs_strptime(a[0].s, f ? f : \"%Y-%m-%dT%H:%M:%S\", &t)) {\n"
      "        if (f) return XS_NULL;\n"
      "        memset(&t, 0, sizeof t);\n"
      "        if (!xs_strptime(a[0].s, \"%Y-%m-%d\", &t)) return XS_NULL;\n"
      "    }\n"
      "    t.tm_isdst = -1;\n"
      "    time_t r = mktime(&t);\n"
      "    return r == (time_t)-1 ? XS_NULL : XS_INT((int64_t)r);\n"
      "}\n");
    add_part("time", "xs_utc",
      "static int64_t xs_utc(const struct tm *t) {\n"
      "    int64_t y = t->tm_year + 1900, m = t->tm_mon + 1;\n"
      "    if (m <= 2) { y--; m += 12; }\n"
      "    int64_t era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;\n"
      "    int64_t days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + (153 * (m - 3) + 2) / 5 + t->tm_mday - 1 - 719468;\n"
      "    return days * 86400 + t->tm_hour * 3600 + t->tm_min * 60 + t->tm_sec;\n"
      "}\n");
    add_part("time", "xs_time_from_iso",
      "XS_FN(xs_time_from_iso) {\n"
      "    struct tm t;\n"
      "    int oh, om = 0;\n"
      "    if (!n || a[0].tag != XT_STR) return XS_NULL;\n"
      "    memset(&t, 0, sizeof t);\n"
      "    const char *r = xs_strptime(a[0].s, \"%Y-%m-%dT%H:%M:%S\", &t);\n"
      "    if (!r) { memset(&t, 0, sizeof t); r = xs_strptime(a[0].s, \"%Y-%m-%d\", &t); }\n"
      "    if (!r) return XS_NULL;\n"
      "    if (*r == '.') for (r++; isdigit((unsigned char)*r); r++) { }\n"
      "    if (*r == 'Z' || *r == 'z') return XS_INT(xs_utc(&t));\n"
      "    if ((*r == '+' || *r == '-') && (sscanf(r + 1, \"%2d:%2d\", &oh, &om) == 2 || sscanf(r + 1, \"%2d%2d\", &oh, &om) >= 1))\n"
      "        return XS_INT(xs_utc(&t) - (*r == '+' ? 1 : -1) * (oh * 60 + om) * 60);\n"
      "    t.tm_isdst = -1;\n"
      "    return XS_INT((int64_t)mktime(&t));\n"
      "}\n");
    add_part(NULL, NULL, NULL);
    return g_parts;
}

/* the methods the runtime does itself */
const char g_c_methods[] =
    "push append push_back add pop pop_back shift pop_front unshift push_front prepend len "
    "size length byte_len bytes_len char_len get get_or set insert has has_key contains_key "
    "contains includes delete remove clear keys values entries items to_pairs to_array collect "
    "to_list next map filter reduce fold each for_each any all count find index_of find_index "
    "sort reverse slice concat extend join first head last tail init clone copy is_empty sum "
    "product total min max enumerate flat flatten take skip unique step stride chunks windows pairwise "
    "to_map avg mean cycle count_by sample shuffle sum_by from_chars merge union intersection "
    "difference most_common start end split chars graphemes to_chars bytes to_bytes "
    "starts_with startswith ends_with endswith upper to_upper lower to_lower trim trim_start "
    "ltrim trim_left trim_end rtrim trim_right replace replace_all replace_first replace_one "
    "repeat rfind last_index_of substr substring to_int as_int to_float as_float to_str "
    "to_string as_str abs floor ceil round trunc is_a is_some is_none unwrap_or send recv "
    "try_recv recv_pair close is_closed cap is_full test is_match match source pattern "
    "subscribe update value elapsed elapsed_ms reset peek intersperse pad_left pad_right lpad rpad pad_start "
    "pad_end center truncate split_at format";

/* global names: a function, or (with none) a value */
static CBuiltin g_builtins[104];
static int g_n_builtins;
static void add_builtin(const char *name, const char *fn, const char *parts) {
    g_builtins[g_n_builtins++] = (CBuiltin){ name, fn, parts };
}

const CBuiltin *c_builtins(void) {
    if (g_n_builtins) return g_builtins;
    add_builtin("println", "xs_b_println", "");
    add_builtin("print", "xs_b_print", "");
    add_builtin("eprint", "xs_b_eprint", "");
    add_builtin("eprintln", "xs_b_eprintln", "");
    add_builtin("print_no_nl", "xs_b_print_no_nl", "");
    add_builtin("pprint", "xs_b_pprint", "");
    add_builtin("clear", "xs_b_clear", "");
    add_builtin("len", "xs_b_len", "");
    add_builtin("str", "xs_b_str", "");
    add_builtin("repr", "xs_b_repr", "");
    add_builtin("int", "xs_b_int", "");
    add_builtin("float", "xs_b_float", "");
    add_builtin("bool", "xs_b_bool", "");
    add_builtin("range", "xs_b_range", "");
    add_builtin("abs", "xs_b_abs", "");
    add_builtin("min", "xs_b_min", "");
    add_builtin("max", "xs_b_max", "");
    add_builtin("sqrt", "xs_b_sqrt", "");
    add_builtin("sin", "xs_b_sin", "");
    add_builtin("cos", "xs_b_cos", "");
    add_builtin("tan", "xs_b_tan", "");
    add_builtin("pow", "xs_b_pow", "");
    add_builtin("log", "xs_b_log", "");
    add_builtin("floor", "xs_b_floor", "");
    add_builtin("ceil", "xs_b_ceil", "");
    add_builtin("round", "xs_b_round", "");
    add_builtin("assert", "xs_b_assert", "");
    add_builtin("assert_eq", "xs_b_assert_eq", "");
    add_builtin("panic", "xs_b_panic", "");
    add_builtin("todo", "xs_b_todo", "");
    add_builtin("unreachable", "xs_b_unreachable", "");
    add_builtin("exit", "xs_b_exit", "");
    add_builtin("input", "xs_b_input", "");
    add_builtin("contains", "xs_b_contains", "");
    add_builtin("sorted", "xs_b_sorted", "");
    add_builtin("reversed", "xs_b_reversed", "");
    add_builtin("enumerate", "xs_b_enumerate", "");
    add_builtin("zip", "xs_b_zip", "");
    add_builtin("sum", "xs_b_sum", "");
    add_builtin("map", "xs_b_map", "");
    add_builtin("filter", "xs_b_filter", "");
    add_builtin("reduce", "xs_b_reduce", "");
    add_builtin("keys", "xs_b_keys", "");
    add_builtin("values", "xs_b_values", "");
    add_builtin("entries", "xs_b_entries", "");
    add_builtin("chars", "xs_b_chars", "");
    add_builtin("flatten", "xs_b_flatten", "");
    add_builtin("is_null", "xs_b_is_null", "");
    add_builtin("copy", "xs_b_copy", "");
    add_builtin("Ok", "xs_b_Ok", "");
    add_builtin("Err", "xs_b_Err", "");
    add_builtin("Some", "xs_b_Some", "");
    add_builtin("None", "xs_b_None", "");
    add_builtin("vec", "xs_b_vec", "");
    add_builtin("is_int", "xs_b_is_int", "");
    add_builtin("is_float", "xs_b_is_float", "");
    add_builtin("is_str", "xs_b_is_str", "");
    add_builtin("is_bool", "xs_b_is_bool", "");
    add_builtin("is_array", "xs_b_is_array", "");
    add_builtin("is_fn", "xs_b_is_fn", "");
    add_builtin("char", "xs_b_char", "");
    add_builtin("ord", "xs_b_ord", "");
    add_builtin("bytes", "xs_b_bytes", "");
    add_builtin("format", "xs_b_format", "");
    add_builtin("__xs_try_is_err", "xs_b___xs_try_is_err", "");
    add_builtin("__xs_try_unwrap", "xs_b___xs_try_unwrap", "");
    add_builtin("__array_repeat", "xs_b___array_repeat", "");
    add_builtin("__super_of", "xs_b___super_of", "");
    add_builtin("__xs_call_with_array", "xs_b___xs_call_with_array", "");
    add_builtin("__xs_eff_arg", "xs_b___xs_eff_arg", "");
    add_builtin("__xs_method_kw", "xs_b___xs_method_kw", "");
    add_builtin("__xs_close", "xs_b___xs_close", "");
    add_builtin("__wrap_memoize", "xs_b___wrap_memoize", "");
    add_builtin("__wrap_retry", "xs_b___wrap_retry", "");
    add_builtin("__wrap_trace", "xs_b___wrap_trace", "");
    add_builtin("__wrap_timed", "xs_b___wrap_timed", "");
    add_builtin("__xs_fmt", "xs_b___xs_fmt", "");
    add_builtin("__xs_libm", "xs_b___xs_libm", "");
    add_builtin("__xs_b2s", "xs_b___xs_b2s", "");
    add_builtin("__pause", "xs_b___pause", "");
    add_builtin("__del_global", "xs_b___del_global", "");
    add_builtin("__register_decorator", "xs_b___register_decorator", "");
    add_builtin("__trigger_registry_size", "xs_b___trigger_registry_size", "");
    add_builtin("__trigger_registry_name", "xs_b___trigger_registry_name", "");
    add_builtin("type", "xs_b_type", "");
    add_builtin("typeof", "xs_b_type", "");
    add_builtin("type_of", "xs_b_type_of", "");
    add_builtin("dbg", "xs_b_repr", "");
    add_builtin("clone", "xs_b_copy", "");
    add_builtin("sprintf", "xs_b_format", "");
    add_builtin("__pure?", "xs_b_is_pure", "");
    add_builtin("i64", "xs_b_int", "");
    add_builtin("f64", "xs_b_float", "");
    add_builtin("chr", "xs_b_chr", "");
    add_builtin("array", "xs_b_vec", "");
    add_builtin("channel", "xs_b_channel", "task");
    add_builtin("select", "xs_b_select", "task");
    add_builtin("PI", NULL, "XS_FLOAT(3.14159265358979323846)");
    add_builtin("__load_plugin", NULL, "XS_NULL");
    add_builtin("__use_file", NULL, "XS_NULL");
    add_builtin("E", NULL, "XS_FLOAT(2.71828182845904523536)");
    add_builtin("__xs_bits2f", "xs_b___xs_bits2f", "");
    add_builtin("__xs_f2bits", "xs_b___xs_f2bits", "");
    add_builtin(NULL, NULL, NULL);
    return g_builtins;
}

/* standard modules, what they have here, and the part that has it */
static const char g_mod_math[] =
    "sin cos tan asin acos atan atan2 sinh cosh tanh asinh acosh atanh sqrt cbrt exp expm1 log "
    "log2 log10 log1p pow hypot floor ceil round trunc fmod modf abs gcd lcm factorial is_nan "
    "isnan is_inf isinf clamp lerp sign degrees radians isclose copysign frexp ldexp comb perm "
    "prod sum mean min max erf erfc gamma lgamma =pi =PI =e =E =tau =TAU =inf =INF =nan =NAN";
static const char g_mod_json[] =
    "parse stringify pretty valid parse_safe encode decode dumps loads";
static const char g_mod_time[] =
    "now now_ms now_ns sleep sleep_ms stopwatch millis format monotonic clock parse date "
    "to_iso from_iso year month day hour minute second";
static const char g_mod_fs[] =
    "read read_bytes write write_bytes append exists remove mkdir mkdir_p rmdir list ls is_dir "
    "is_file size stat rename copy join basename dirname ext abs temp_dir temp_file "
    "read_stream write_stream stream_read stream_read_bytes stream_read_line stream_read_all "
    "stream_write stream_flush stream_close read_lines walk glob chmod symlink readlink "
    "realpath";
static const char g_mod_os[] =
    "=args cwd chdir home tempdir mkdir rmdir remove rename exists is_file is_dir cpu_count "
    "pid ppid exit list_dir glob =platform =sep env getenv setenv hasenv environ";
static const char g_mod_random[] =
    "int float bool choice choices shuffle shuffled sample gauss uniform bytes hex_str seed";
static const char g_mod_string[] =
    "pad_left pad_right center truncate camel_to_snake snake_to_camel escape_html is_numeric "
    "words levenshtein similarity repeat chars bytes";
static const char g_mod_path[] =
    "basename dirname ext stem join =sep";
static const char g_mod_base64[] =
    "encode decode";
static const char g_mod_fmt[] =
    "sprintf pad_left pad_right center number hex bin oct pad comma filesize ordinal pluralize";
static const char g_mod_reflect[] =
    "type_of fields methods is_instance";
static const char g_mod_cli[] =
    "parse flag option positional";
static const char g_mod_log[] =
    "debug info warn error fatal set_level";
static const char g_mod_test[] =
    "assert assert_eq assert_ne assert_gt assert_lt assert_close assert_throws run summary";
static const char g_mod_re[] =
    "test is_match search match find_all findall replace replace_all split groups";
static const char g_mod_collections[] =
    "Counter Stack PriorityQueue Deque Set OrderedMap set deque counter";
static const char g_mod_async[] =
    "spawn sleep channel select all race resolve reject";
static const char g_mod_db[] =
    "open exec query close";
static const char g_mod_process[] =
    "pid run exec spawn env cwd exit";
static const char g_mod_csv[] =
    "parse parse_with_headers stringify stringify_with_headers";
static CModuleDef g_c_modules[] = {
    { "math", "core", g_mod_math },
    { "json", "json", g_mod_json },
    { "time", "time", g_mod_time },
    { "fs", "fs", g_mod_fs },
    { "os", "fs", g_mod_os },
    { "random", "small", g_mod_random },
    { "string", "small", g_mod_string },
    { "path", "small", g_mod_path },
    { "base64", "small", g_mod_base64 },
    { "fmt", "small", g_mod_fmt },
    { "reflect", "small", g_mod_reflect },
    { "cli", "small", g_mod_cli },
    { "log", "small", g_mod_log },
    { "test", "small", g_mod_test },
    { "re", "remod", g_mod_re },
    { "collections", "collections", g_mod_collections },
    { "async", "async", g_mod_async },
    { "db", "db", g_mod_db },
    { "process", "process", g_mod_process },
    { "csv", "csv", g_mod_csv },
    { NULL, NULL, NULL }
};
/* "a b c" as { "a", "b", "c", NULL } */
const char *const *c_names(const char *list) {
    int n = 1;
    for (const char *p = list; *p; p++) n += *p == ' ';
    const char **out = xs_malloc((size_t)(n + 1) * sizeof *out);
    char *text = xs_strdup(list);
    n = 0;
    for (char *p = strtok(text, " "); p; p = strtok(NULL, " ")) out[n++] = p;
    out[n] = NULL;
    return out;
}

const CModuleDef *c_module_def(const char *name) {
    for (int i = 0; g_c_modules[i].name; i++)
        if (strcmp(g_c_modules[i].name, name) == 0) {
            if (!g_c_modules[i].names) g_c_modules[i].names = c_names(g_c_modules[i].list);
            return &g_c_modules[i];
        }
    return NULL;
}
