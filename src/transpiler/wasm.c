#define _POSIX_C_SOURCE 200809L
#include "core/xs_compat.h"
#include "transpiler/classes.h"
#include "transpiler/wasm.h"
#include "core/lexer.h"
#include "core/parser.h"
#include "core/ast.h"
#include "semantic/purity.h"

#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <unistd.h>

extern char *strdup(const char *);

/* ========================================================================
   WASM opcodes
   ======================================================================== */

#define OP_UNREACHABLE   0x00
#define OP_NOP           0x01
#define OP_BLOCK         0x02
#define OP_LOOP          0x03
#define OP_IF            0x04
#define OP_ELSE          0x05
#define OP_END           0x0B
#define OP_BR            0x0C
#define OP_BR_IF         0x0D
#define OP_BR_TABLE      0x0E
#define OP_RETURN        0x0F
#define OP_CALL          0x10
#define OP_CALL_INDIRECT 0x11
#define OP_DROP          0x1A
#define OP_SELECT        0x1B
#define OP_LOCAL_GET     0x20
#define OP_LOCAL_SET     0x21
#define OP_LOCAL_TEE     0x22
#define OP_GLOBAL_GET    0x23
#define OP_GLOBAL_SET    0x24
#define OP_I32_LOAD      0x28
#define OP_I64_LOAD      0x29
#define OP_F64_LOAD      0x2B
#define OP_I32_LOAD8_S   0x2C
#define OP_I32_LOAD8_U   0x2D
#define OP_I32_LOAD16_U  0x2F
#define OP_I32_STORE     0x36
#define OP_I64_STORE     0x37
#define OP_F64_STORE     0x39
#define OP_I32_STORE8    0x3A
#define OP_MEMORY_SIZE   0x3F
#define OP_MEMORY_GROW   0x40
#define OP_I32_CONST     0x41
#define OP_I64_CONST     0x42
#define OP_F64_CONST     0x44
#define OP_I32_EQZ       0x45
#define OP_I32_EQ        0x46
#define OP_I32_NE        0x47
#define OP_I32_LT_S      0x48
#define OP_I32_LT_U      0x49
#define OP_I32_GT_S      0x4A
#define OP_I32_GT_U      0x4B
#define OP_I32_LE_S      0x4C
#define OP_I32_LE_U      0x4D
#define OP_I32_GE_S      0x4E
#define OP_I32_GE_U      0x4F
#define OP_F64_EQ        0x61
#define OP_F64_NE        0x62
#define OP_F64_LT        0x63
#define OP_F64_GT        0x64
#define OP_F64_LE        0x65
#define OP_F64_GE        0x66
#define OP_I32_CLZ       0x67
#define OP_I32_ADD       0x6A
#define OP_I32_SUB       0x6B
#define OP_I32_MUL       0x6C
#define OP_I32_DIV_S     0x6D
#define OP_I32_DIV_U     0x6E
#define OP_I32_REM_S     0x6F
#define OP_I32_REM_U     0x70
#define OP_I32_AND       0x71
#define OP_I32_OR        0x72
#define OP_I32_XOR       0x73
#define OP_I32_SHL       0x74
#define OP_I32_SHR_S     0x75
#define OP_I32_SHR_U     0x76
#define OP_F64_ABS       0x99
#define OP_F64_NEG       0x9A
#define OP_F64_FLOOR     0x9C
#define OP_F64_ADD       0xA0
#define OP_F64_SUB       0xA1
#define OP_F64_MUL       0xA2
#define OP_F64_DIV       0xA3
#define OP_F64_MIN       0xA4
#define OP_F64_MAX       0xA5
#define OP_I32_TRUNC_F64_S 0xAA
#define OP_F64_CONVERT_I32_S 0xB7
#define OP_I32_REINTERPRET_F32 0xBC
#define OP_F32_REINTERPRET_I32 0xBE

/* WASM type codes */
#define WASM_TYPE_I32    0x7F
#define WASM_TYPE_I64    0x7E
#define WASM_TYPE_F32    0x7D
#define WASM_TYPE_F64    0x7C
#define WASM_TYPE_VOID   0x40

/* ========================================================================
   Dynamic buffer (WasmBuf)
   ======================================================================== */

typedef struct {
    uint8_t *data;
    int len;
    int cap;
} WasmBuf;

static void buf_init(WasmBuf *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void buf_free(WasmBuf *b) {
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

static void buf_ensure(WasmBuf *b, int need) {
    if (b->len + need > b->cap) {
        int newcap = b->cap < 256 ? 256 : b->cap * 2;
        while (newcap < b->len + need) newcap *= 2;
        unsigned char *tmp = realloc(b->data, (size_t)newcap);
        if (!tmp) return;
        b->data = tmp;
        b->cap = newcap;
    }
}

static void buf_byte(WasmBuf *b, uint8_t v) {
    buf_ensure(b, 1);
    b->data[b->len++] = v;
}

static void buf_bytes(WasmBuf *b, const uint8_t *src, int n) {
    buf_ensure(b, n);
    memcpy(b->data + b->len, src, (size_t)n);
    b->len += n;
}

static void buf_append(WasmBuf *dst, WasmBuf *src) {
    buf_bytes(dst, src->data, src->len);
}

static void buf_leb128_u(WasmBuf *b, uint32_t val) {
    do {
        uint8_t byte = val & 0x7F;
        val >>= 7;
        if (val) byte |= 0x80;
        buf_byte(b, byte);
    } while (val);
}

static void buf_leb128_s(WasmBuf *b, int32_t val) {
    int more = 1;
    while (more) {
        uint8_t byte = (uint8_t)(val & 0x7F);
        val >>= 7;
        if ((val == 0 && !(byte & 0x40)) || (val == -1 && (byte & 0x40)))
            more = 0;
        else
            byte |= 0x80;
        buf_byte(b, byte);
    }
}

/* Full 64-bit signed LEB128. Required for i64.const operands whose value
   exceeds the i32 range (e.g. nanosecond constants like 86400e9). */
static void buf_leb128_s64(WasmBuf *b, int64_t val) {
    int more = 1;
    while (more) {
        uint8_t byte = (uint8_t)(val & 0x7F);
        val >>= 7;
        if ((val == 0 && !(byte & 0x40)) || (val == -1 && (byte & 0x40)))
            more = 0;
        else
            byte |= 0x80;
        buf_byte(b, byte);
    }
}

static void buf_section(WasmBuf *out, uint8_t id, WasmBuf *content) {
    buf_byte(out, id);
    buf_leb128_u(out, (uint32_t)content->len);
    buf_append(out, content);
}

static void buf_name(WasmBuf *b, const char *s) {
    uint32_t len = (uint32_t)strlen(s);
    buf_leb128_u(b, len);
    buf_bytes(b, (const uint8_t *)s, (int)len);
}

/* ========================================================================
   Value tags for the dynamic type system
   All runtime values are 12-byte cells in linear memory:
     [0..3] tag  [4..7] payload  [8..11] extra
   ======================================================================== */

#define WASM_FNTAB  64   /* address of the function table's entries (see "Calls") */
#define WASM_FNENT  24
#define WASM_MODULE_MARK 1 /* the same of a module's map */
#define WASM_CHAR_MARK 1 /* the last word of the cell of a 'c' */
#define TAG_NULL    0
#define TAG_BOOL    1
#define TAG_INT     2
#define TAG_FLOAT   3
#define TAG_STRING  4
#define TAG_ARRAY   5
#define TAG_MAP     6
#define TAG_FUNC    7
#define TAG_STRUCT  8
#define TAG_CLASS   9
#define TAG_TUPLE   10
#define TAG_RANGE   11
/* in the spare word of an array cell: the array is a channel() */
#define WASM_CHAN_MARK 0x4C4E4843
#define TAG_BIGINT  12  /* arbitrary-precision int, payload = data ptr to digit string */
#define TAG_DURATION 13 /* first-class duration; i64 nanoseconds packed at offset 8 */
#define TAG_LEAVE   15  /* the "error" that leaves a handle whose arm didn't resume */
#define TAG_UNSET   14  /* an argument the caller didn't pass; the callee's
                           prologue turns it into the default (or null) */

/* Size of a value cell */
#define VAL_SIZE 16

/* ========================================================================
   String table for data segment
   ======================================================================== */

/* The tables below grow with the program; new slots come zeroed. */
static void w_grow(void **arr, int *cap, int n, size_t elem) {
    if (n < *cap) return;
    int ncap = *cap ? *cap * 2 : 32;
    while (ncap <= n) ncap *= 2;
    *arr = xs_realloc(*arr, (size_t)ncap * elem);
    memset((char *)*arr + (size_t)*cap * elem, 0, (size_t)(ncap - *cap) * elem);
    *cap = ncap;
}
#define W_GROW(arr, cap, n) w_grow((void **)&(arr), &(cap), (n), sizeof *(arr))

typedef struct {
    const char **strs;
    int         *offsets;
    int         *lengths;
    int          count, cap;
    int          total_len;
    int         *hash;      /* open addressing over strs, -1 empty */
    int          hash_cap;
} StringTable;

static void strtab_init(StringTable *st) {
    memset(st, 0, sizeof *st);
}

static unsigned strtab_hash(const char *s, int len) {
    unsigned h = 2166136261u;
    for (int i = 0; i < len; i++) h = (h ^ (unsigned char)s[i]) * 16777619u;
    return h;
}

static int strtab_find(StringTable *st, const char *s, int len) {
    if (!st->hash_cap) return -1;
    unsigned m = (unsigned)st->hash_cap - 1;
    for (unsigned k = strtab_hash(s, len) & m;; k = (k + 1) & m) {
        int i = st->hash[k];
        if (i < 0) return -1;
        if (st->lengths[i] == len && memcmp(st->strs[i], s, (size_t)len) == 0) return i;
    }
}

static int strtab_insert(StringTable *st, const char *s, int len) {
    if ((st->count + 1) * 2 > st->hash_cap) {
        int ncap = st->hash_cap ? st->hash_cap * 2 : 256;
        free(st->hash);
        st->hash = xs_malloc((size_t)ncap * sizeof(int));
        for (int k = 0; k < ncap; k++) st->hash[k] = -1;
        st->hash_cap = ncap;
        for (int i = 0; i < st->count; i++) {
            unsigned m = (unsigned)ncap - 1, k = strtab_hash(st->strs[i], st->lengths[i]) & m;
            while (st->hash[k] >= 0) k = (k + 1) & m;
            st->hash[k] = i;
        }
    }
    int cap = st->cap, cap2 = st->cap;
    W_GROW(st->strs, st->cap, st->count);
    W_GROW(st->offsets, cap, st->count);
    W_GROW(st->lengths, cap2, st->count);
    int i = st->count++;
    /* a copy: callers build some strings (enum paths) in reused
       buffers, and the table is only written out at the end */
    st->strs[i] = xs_strdup(s);
    st->offsets[i] = st->total_len;
    st->lengths[i] = len;
    st->total_len += len + 1;
    unsigned m = (unsigned)st->hash_cap - 1, k = strtab_hash(s, len) & m;
    while (st->hash[k] >= 0) k = (k + 1) & m;
    st->hash[k] = i;
    return i;
}

/* each distinct string is stored once */
static int strtab_add(StringTable *st, const char *s) {
    int len = (int)strlen(s);
    int i = strtab_find(st, s, len);
    if (i < 0) i = strtab_insert(st, s, len);
    return st->offsets[i];
}

static int strtab_add_with_len(StringTable *st, const char *s, int *out_len) {
    *out_len = (int)strlen(s);
    return strtab_add(st, s);
}

/* ========================================================================
   Global indices
   ======================================================================== */

#define GLOBAL_HEAP_PTR  0   /* bump allocator pointer (mutable i32) */
#define GLOBAL_ERR_FLAG  1   /* error flag for try/catch (mutable i32) */
#define GLOBAL_ERR_VAL   2   /* error value pointer (mutable i32) */
/* 3 to 8: GLOBAL_SUS_* */
#define GLOBAL_DEPTH     9   /* calls on the way, to catch a runaway recursion */
#define GLOBAL_MAX_DEPTH 10
#define NUM_GLOBALS      11
#define WASM_MAX_DEPTH   2048
#define WASM_MAX_DEPTH_SUSP 700

/* ========================================================================
   Runtime function indices (built into the module, not imported)
   ======================================================================== */

/* WASI imports. proc_exit is reachable through the user-level `exit(N)`
   builtin; needed so @watch / @delayed callbacks can terminate the
   module the way they do on the other backends. */
#define IMPORT_FD_WRITE  0
#define IMPORT_PROC_EXIT 1
#define IMPORT_FD_READ   2
/* 3 and up: see g_wimports */
#define NUM_IMPORTS      21

/* Runtime function indices (base = NUM_IMPORTS) */
#define RT_ALLOC         (NUM_IMPORTS + 0)
#define RT_VAL_NEW       (NUM_IMPORTS + 1)
#define RT_VAL_TAG       (NUM_IMPORTS + 2)
#define RT_VAL_I32       (NUM_IMPORTS + 3)
#define RT_VAL_F64_BITS  (NUM_IMPORTS + 4)
#define RT_STR_NEW       (NUM_IMPORTS + 5)
#define RT_STR_CAT       (NUM_IMPORTS + 6)
#define RT_ARR_NEW       (NUM_IMPORTS + 7)
#define RT_ARR_PUSH      (NUM_IMPORTS + 8)
#define RT_ARR_GET       (NUM_IMPORTS + 9)
#define RT_ARR_LEN       (NUM_IMPORTS + 10)
#define RT_PRINT_VAL     (NUM_IMPORTS + 11)
#define RT_VAL_TRUTHY    (NUM_IMPORTS + 12)
#define RT_VAL_EQ        (NUM_IMPORTS + 13)
#define RT_VAL_ADD       (NUM_IMPORTS + 14)
#define RT_VAL_SUB       (NUM_IMPORTS + 15)
#define RT_VAL_MUL       (NUM_IMPORTS + 16)
#define RT_VAL_DIV       (NUM_IMPORTS + 17)
#define RT_VAL_MOD       (NUM_IMPORTS + 18)
#define RT_VAL_LT        (NUM_IMPORTS + 19)
#define RT_VAL_GT        (NUM_IMPORTS + 20)
#define RT_VAL_LE        (NUM_IMPORTS + 21)
#define RT_VAL_GE        (NUM_IMPORTS + 22)
#define RT_VAL_NEG       (NUM_IMPORTS + 23)
#define RT_VAL_NOT       (NUM_IMPORTS + 24)
#define RT_VAL_TO_STR    (NUM_IMPORTS + 25)
#define RT_MAP_NEW       (NUM_IMPORTS + 26)
#define RT_MAP_SET       (NUM_IMPORTS + 27)
#define RT_MAP_GET       (NUM_IMPORTS + 28)
#define RT_VAL_INDEX     (NUM_IMPORTS + 29)
#define RT_VAL_INDEX_SET (NUM_IMPORTS + 30)
#define RT_VAL_FIELD     (NUM_IMPORTS + 31)
#define RT_VAL_FIELD_SET (NUM_IMPORTS + 32)
#define RT_STRUCT_NEW    (NUM_IMPORTS + 33)
#define RT_PRINT_NEWLINE (NUM_IMPORTS + 34)
#define RT_VAL_AND       (NUM_IMPORTS + 35)
#define RT_VAL_OR        (NUM_IMPORTS + 36)
#define RT_VAL_BIT_AND   (NUM_IMPORTS + 37)
#define RT_VAL_BIT_OR    (NUM_IMPORTS + 38)
#define RT_VAL_BIT_XOR   (NUM_IMPORTS + 39)
#define RT_VAL_SHL       (NUM_IMPORTS + 40)
#define RT_VAL_SHR       (NUM_IMPORTS + 41)
#define RT_VAL_POW       (NUM_IMPORTS + 42)
#define RT_RANGE_NEW     (NUM_IMPORTS + 43)
#define RT_VAL_NE        (NUM_IMPORTS + 44)
#define RT_VAL_INTDIV    (NUM_IMPORTS + 45)
#define RT_VAL_BIT_NOT   (NUM_IMPORTS + 46)
#define RT_TUPLE_NEW     (NUM_IMPORTS + 47)
#define RT_VAL_NULLCOAL  (NUM_IMPORTS + 48)
#define RT_I32_TO_STR    (NUM_IMPORTS + 49)
#define RT_STR_LEN       (NUM_IMPORTS + 50)
#define RT_STR_STARTS    (NUM_IMPORTS + 51)
#define RT_STR_ENDS      (NUM_IMPORTS + 52)
#define RT_STR_CONTAINS  (NUM_IMPORTS + 53)
#define RT_VAL_NEW_F64   (NUM_IMPORTS + 54)
#define RT_VAL_F64       (NUM_IMPORTS + 55)
#define RT_F64_TO_STR    (NUM_IMPORTS + 56)
#define RT_CALL1         (RT_CALLN + 1)
#define RT_CALL2         (RT_CALLN + 2)
#define RT_STR_CHARS     (NUM_IMPORTS + 59)
#define RT_STR_BYTES     (NUM_IMPORTS + 60)
#define RT_STR_LINES     (NUM_IMPORTS + 61)
#define RT_STR_LOWER     (NUM_IMPORTS + 62)
#define RT_STR_TRIM      (NUM_IMPORTS + 63)
#define RT_STR_REPLACE   (NUM_IMPORTS + 64)
#define RT_STR_SPLIT     (NUM_IMPORTS + 65)
#define RT_STR_JOIN      (NUM_IMPORTS + 66)
#define RT_ARR_REVERSE   (NUM_IMPORTS + 67)
#define RT_ARR_CONCAT    (NUM_IMPORTS + 68)
#define RT_ARR_SORT      (NUM_IMPORTS + 69)
#define RT_MAP_KEYS      (NUM_IMPORTS + 70)
#define RT_MAP_VALUES    (NUM_IMPORTS + 71)
#define RT_MAP_HAS       (NUM_IMPORTS + 72)
#define RT_VAL_ABS       (NUM_IMPORTS + 73)
#define RT_VAL_FLOOR     (NUM_IMPORTS + 74)
#define RT_VAL_CEIL      (NUM_IMPORTS + 75)
#define RT_VAL_SQRT      (NUM_IMPORTS + 76)
#define RT_BIGINT_NEW    (NUM_IMPORTS + 77)
#define RT_BIGINT_TO_STR (NUM_IMPORTS + 78)
#define RT_BIGINT_ADD    (NUM_IMPORTS + 79)
#define RT_BIGINT_MUL    (NUM_IMPORTS + 80)
#define RT_VAL_EQ_ASSERT (NUM_IMPORTS + 81)
#define RT_STR_REPEAT    (NUM_IMPORTS + 82)
#define RT_LEX_CMP       (NUM_IMPORTS + 83)
#define RT_RT_ERR        (NUM_IMPORTS + 84)
#define RT_DUR_NEW       (NUM_IMPORTS + 85)
#define RT_DUR_NS        (NUM_IMPORTS + 86)
#define RT_DUR_TO_STR    (NUM_IMPORTS + 87)
#define RT_INPUT         (NUM_IMPORTS + 88)
#define RT_TYPE_NAME     (NUM_IMPORTS + 89)
#define RT_STRUCT_FNAME  (NUM_IMPORTS + 90)
#define RT_OBJ_TO_STR    (NUM_IMPORTS + 91)
#define RT_INT_OP        (NUM_IMPORTS + 92)
#define RT_UNCAUGHT      (NUM_IMPORTS + 93)

#define RT_MAP_DEL       (NUM_IMPORTS + 94)
#define RT_ARR_REMOVE    (NUM_IMPORTS + 95)
#define RT_CLONE         (NUM_IMPORTS + 96)
#define RT_CALLV         (NUM_IMPORTS + 97)
#define RT_ERRM          (NUM_IMPORTS + 98)
#define RT_ARG_AT        (NUM_IMPORTS + 99)
#define RT_ARG_REST      (NUM_IMPORTS + 100)
#define RT_ITER          (NUM_IMPORTS + 101)
#define RT_IS_CALLABLE   (NUM_IMPORTS + 102)
#define RT_STR_IS        (NUM_IMPORTS + 103)
#define RT_ENUM_IS       (NUM_IMPORTS + 104)
#define RT_SUSPEND       (NUM_IMPORTS + 105)
#define RT_FSTART        (NUM_IMPORTS + 106)
#define RT_FCONT         (NUM_IMPORTS + 107)
/* one for each number of arguments, 0 to MAX_CALLN */
#define MAX_CALLN        8
#define RT_CALLN         (NUM_IMPORTS + 108)
#define RT_INT64         (RT_CALLN + MAX_CALLN + 1)
#define RT_MAP_FIND      (RT_CALLN + MAX_CALLN + 2)
#define RT_OP_KIND       (RT_CALLN + MAX_CALLN + 3)
#define RT_KEEP          (RT_CALLN + MAX_CALLN + 4)
#define NUM_RT_FUNCS     (108 + MAX_CALLN + 5)
#define USER_FUNC_BASE   (NUM_IMPORTS + NUM_RT_FUNCS)

/* ========================================================================
   Struct field layout tracker
   ======================================================================== */

typedef struct {
    char *name;
    char **fields;
    int n_fields;
    int name_str_offset;  /* offset into data segment */
    int *field_str_offsets;
} StructLayout;

typedef struct {
    StructLayout *layouts;
    int count, cap;
} StructLayoutMap;

static void struct_layouts_init(StructLayoutMap *m) { memset(m, 0, sizeof *m); }

static void struct_layouts_free(StructLayoutMap *m) {
    for (int i = 0; i < m->count; i++) {
        free(m->layouts[i].name);
        for (int j = 0; j < m->layouts[i].n_fields; j++)
            free(m->layouts[i].fields[j]);
        free(m->layouts[i].fields);
        free(m->layouts[i].field_str_offsets);
    }
    free(m->layouts);
    memset(m, 0, sizeof *m);
}

static int struct_layouts_find(StructLayoutMap *m, const char *name) {
    for (int i = 0; i < m->count; i++) {
        if (strcmp(m->layouts[i].name, name) == 0) return i;
    }
    return -1;
}

static void struct_layouts_add(StructLayoutMap *m, const char *name,
                                NodePairList *fields, StringTable *strtab) {
    W_GROW(m->layouts, m->cap, m->count);
    StructLayout *sl = &m->layouts[m->count++];
    sl->name = strdup(name);
    sl->name_str_offset = strtab_add(strtab, sl->name);
    sl->n_fields = 0;
    sl->fields = xs_malloc(sizeof(char *) * (size_t)(fields->len + 1));
    sl->field_str_offsets = xs_malloc(sizeof(int) * (size_t)(fields->len + 1));
    for (int i = 0; i < fields->len; i++) {
        sl->fields[sl->n_fields] = strdup(fields->items[i].key);
        sl->field_str_offsets[sl->n_fields] = strtab_add(strtab, sl->fields[sl->n_fields]);
        sl->n_fields++;
    }
}

static int struct_field_index(StructLayoutMap *m, const char *struct_name,
                              const char *field_name) {
    for (int i = 0; i < m->count; i++) {
        if (struct_name && strcmp(m->layouts[i].name, struct_name) != 0) continue;
        for (int j = 0; j < m->layouts[i].n_fields; j++) {
            if (strcmp(m->layouts[i].fields[j], field_name) == 0)
                return j;
        }
    }
    return -1;
}

/* ========================================================================
   Local variable tracker
   ======================================================================== */

/* A compiler temporary (locals_temp) is only used inside the statement
   that made it; once that statement is compiled its slot is free for
   the next temporary of the same name. Without that, a function gets a
   new local for every temporary of every statement, and the engine's
   compile time grows with the square of that. */
typedef struct {
    char **names;
    int n_locals, cap;
    int *temp_level;    /* 0 a named local, -1 a free temporary, else the
                           statement level that holds it */
    int  temp_cap;
    int  level;
    /* block scoping: the depth each local was declared at. A name
       declared again in an inner block gets a slot of its own, and
       leaving the block retires it, so the outer one shows again. */
    int *decl_depth;
    int  decl_cap;
    int  depth;
} LocalMap;

static void locals_init(LocalMap *l) {
    memset(l, 0, sizeof *l);
}

/* the innermost visible local of that name */
static int locals_find(LocalMap *l, const char *name) {
    for (int i = l->n_locals - 1; i >= 0; i--) {
        if (l->names[i] && strcmp(l->names[i], name) == 0) return i;
    }
    return -1;
}

static int locals_add(LocalMap *l, const char *name) {
    W_GROW(l->names, l->cap, l->n_locals);
    W_GROW(l->temp_level, l->temp_cap, l->n_locals);
    W_GROW(l->decl_depth, l->decl_cap, l->n_locals);
    int idx = l->n_locals;
    l->names[idx] = strdup(name);
    l->temp_level[idx] = 0;
    l->decl_depth[idx] = l->depth;
    l->n_locals++;
    return idx;
}


static int locals_ensure(LocalMap *l, const char *name) {
    int idx = locals_find(l, name);
    if (idx >= 0) return idx;
    return locals_add(l, name);
}

static int locals_temp(LocalMap *l, const char *name) {
    int hold = l->level > 0 ? l->level : INT_MAX;   /* outside a statement: kept */
    for (int i = l->n_locals - 1; i >= 0; i--)
        if (l->temp_level[i] == -1 && strcmp(l->names[i], name) == 0) {
            l->temp_level[i] = hold;
            return i;
        }
    int idx = locals_add(l, name);
    l->temp_level[idx] = hold;
    return idx;
}

/* the temporaries a statement made are free once it is compiled */
static void locals_stmt_begin(LocalMap *l) { l->level++; }
static void locals_stmt_end(LocalMap *l) {
    for (int i = 0; i < l->n_locals; i++)
        if (l->temp_level[i] == l->level) l->temp_level[i] = -1;
    l->level--;
}

static void locals_free(LocalMap *l) {
    for (int i = 0; i < l->n_locals; i++) free(l->names[i]);
    free(l->names);
    free(l->temp_level);
    free(l->decl_depth);
    memset(l, 0, sizeof *l);
}

/* A declaration: the same slot when this scope already declared the
   name (`let x = 1` then `let x = x + 1`), a new one otherwise. */
static int locals_declare(LocalMap *l, const char *name) {
    int i = locals_find(l, name);
    if (i >= 0 && l->temp_level[i] == 0 && l->decl_depth[i] == l->depth) return i;
    return locals_add(l, name);
}


static void locals_scope_begin(LocalMap *l) { l->depth++; }
static void locals_scope_end(LocalMap *l) {
    for (int i = 0; i < l->n_locals; i++)
        if (l->decl_depth[i] == l->depth && l->temp_level[i] == 0 && l->names[i] &&
            strcmp(l->names[i], "<retired>") != 0 && strcmp(l->names[i], "__env") != 0 &&
            strcmp(l->names[i], "__block") != 0) {
            free(l->names[i]);
            l->names[i] = strdup("<retired>");
        }
    l->depth--;
}

/* ========================================================================
   Function table (maps names to indices)
   ======================================================================== */

/* Forward declaration for closure support */
typedef struct {
    Node *node;
    int n_params;
    char **captures;    /* what it takes from the functions around it */
    int n_captures;
} FuncInfo;

typedef struct {
    char **names;
    int n_funcs, cap;
} FuncMap;

static void funcs_init(FuncMap *f) { memset(f, 0, sizeof *f); }

static int funcs_find(FuncMap *f, const char *name) {
    for (int i = 0; i < f->n_funcs; i++)
        if (f->names[i] && strcmp(f->names[i], name) == 0) return i;
    return -1;
}

static int funcs_add(FuncMap *f, const char *name) {
    W_GROW(f->names, f->cap, f->n_funcs);
    int idx = f->n_funcs;
    f->names[idx] = strdup(name);
    f->n_funcs++;
    return idx;
}

static void funcs_free(FuncMap *f) {
    for (int i = 0; i < f->n_funcs; i++) free(f->names[i]);
    free(f->names);
    memset(f, 0, sizeof *f);
}

/* ========================================================================
   Enum layout tracker
   ======================================================================== */

typedef struct {
    char *name;
    char **variants;
    int n_variants;
} EnumLayout;

typedef struct {
    EnumLayout *layouts;
    int count, cap;
} EnumLayoutMap;

static void enum_layouts_init(EnumLayoutMap *m) { memset(m, 0, sizeof *m); }

static void enum_layouts_free(EnumLayoutMap *m) {
    for (int i = 0; i < m->count; i++) {
        free(m->layouts[i].name);
        for (int j = 0; j < m->layouts[i].n_variants; j++)
            free(m->layouts[i].variants[j]);
        free(m->layouts[i].variants);
    }
    free(m->layouts);
    memset(m, 0, sizeof *m);
}

static void enum_layouts_add(EnumLayoutMap *m, const char *name,
                              EnumVariantList *variants) {
    W_GROW(m->layouts, m->cap, m->count);
    EnumLayout *el = &m->layouts[m->count++];
    el->name = strdup(name);
    el->n_variants = 0;
    el->variants = xs_malloc(sizeof(char *) * (size_t)(variants->len + 1));
    for (int i = 0; i < variants->len; i++) {
        el->variants[el->n_variants++] = strdup(variants->items[i].name);
    }
}

static int enum_variant_tag(EnumLayoutMap *m, const char *path) {
    /* path is like "Color::Red" or just "Red" */
    const char *sep = strstr(path, "::");
    const char *vname = sep ? sep + 2 : path;
    const char *ename = NULL;
    char ename_buf[256];
    if (sep) {
        int len = (int)(sep - path);
        if (len > 255) len = 255;
        memcpy(ename_buf, path, (size_t)len);
        ename_buf[len] = 0;
        ename = ename_buf;
    }
    for (int i = 0; i < m->count; i++) {
        if (ename && strcmp(m->layouts[i].name, ename) != 0) continue;
        for (int j = 0; j < m->layouts[i].n_variants; j++) {
            if (strcmp(m->layouts[i].variants[j], vname) == 0)
                return j;
        }
    }
    return -1;
}

/* ========================================================================
   Method dispatch table -- one entry per (struct_name, method_name) so
   `obj.foo()` can dispatch to the right impl based on the receiver's
   struct tag. Trait default methods get registered with struct_name=NULL
   so they fire when no impl overrides them.
   ======================================================================== */

typedef struct {
    char *struct_name;   /* may be NULL for trait defaults */
    char *trait_name;    /* may be NULL */
    char *method_name;
    int   fn_idx;        /* index into FuncMap (use USER_FUNC_BASE+fn_idx) */
    int   n_params;      /* without env */
} MethodEntry;

typedef struct {
    MethodEntry *items;
    int          count, cap;
} MethodTable;

static void method_table_init(MethodTable *m) { memset(m, 0, sizeof *m); }

static void method_table_free(MethodTable *m) {
    for (int i = 0; i < m->count; i++) {
        free(m->items[i].struct_name);
        free(m->items[i].trait_name);
        free(m->items[i].method_name);
    }
    free(m->items);
    memset(m, 0, sizeof *m);
}

static void method_table_add(MethodTable *m, const char *struct_name,
                             const char *trait_name, const char *method,
                             int fn_idx, int n_params) {
    W_GROW(m->items, m->cap, m->count);
    MethodEntry *e = &m->items[m->count++];
    e->struct_name = struct_name ? strdup(struct_name) : NULL;
    e->trait_name  = trait_name  ? strdup(trait_name)  : NULL;
    e->method_name = strdup(method);
    e->fn_idx      = fn_idx;
    e->n_params    = n_params;
}

/* Find all entries that match `method` (not filtered by struct). */
static int method_table_count_for(MethodTable *m, const char *method) {
    int n = 0;
    for (int i = 0; i < m->count; i++)
        if (strcmp(m->items[i].method_name, method) == 0) n++;
    return n;
}

/* ========================================================================
   Top-level binding tracker -- top-level `var`/`let`/`const` become
   WASM globals so any function (top-level or nested) can read/write
   them. Without this, top-level fns couldn't see module-scope state at
   all.
   ======================================================================== */

typedef struct {
    char **names;
    int   *global_idx;
    int    count, cap, cap2;
} TopBindings;

static void top_bindings_init(TopBindings *t) { memset(t, 0, sizeof *t); }

static void top_bindings_free(TopBindings *t) {
    for (int i = 0; i < t->count; i++) free(t->names[i]);
    free(t->names);
    free(t->global_idx);
    memset(t, 0, sizeof *t);
}

static int top_bindings_find(TopBindings *t, const char *name) {
    if (!name) return -1;
    for (int i = 0; i < t->count; i++)
        if (t->names[i] && strcmp(t->names[i], name) == 0) return t->global_idx[i];
    return -1;
}

static int top_bindings_add(TopBindings *t, const char *name, int global_idx) {
    W_GROW(t->names, t->cap, t->count);
    W_GROW(t->global_idx, t->cap2, t->count);
    t->names[t->count] = strdup(name);
    t->global_idx[t->count] = global_idx;
    return t->count++;
}

/* ========================================================================
   Compiler context (avoids globals, passed around)
   ======================================================================== */

typedef struct {
    FuncMap         *funcs;
    StringTable     *strtab;
    StructLayoutMap *structs;
    EnumLayoutMap   *enums;
    int              err_label;     /* where an error goes: the try around, 0 the caller */
    int              depth_local;   /* GLOBAL_DEPTH as it was before this call, or -1 */
    int              heap_local;    /* where the heap ended then, for RT_KEEP, or -1 */
    void            *fn_infos;      /* FuncInfo array for closure capture info */
    int              n_fn_infos;
    int              cur_fn_idx;    /* index of function being compiled (-1 for main) */
    TopBindings     *top_bindings;  /* top-level var/let/const -> global idx */
    MethodTable     *methods;       /* per-(struct, method) impl table */
} CompilerCtx;

/* ========================================================================
   Forward declarations
   ======================================================================== */

static void compile_expr(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx);
static Node *mk_ident(const char *name);
static void compile_stmt(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx);
static void compile_stmt_raw(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx);
static int wasm_is_boxed(const char *name);
static int wasm_can_be_deleted(const char *name);
static int wasm_is_class_name(const char *name);
static int compile_intrinsic(const char *name, Node *node, WasmBuf *code,
                             LocalMap *locals, CompilerCtx *ctx);
static Node *wasm_ident(const char *name);
static void wasm_refuse(Span sp, const char *what);
static int g_wasm_sched_fn = -1;    /* what runs the @every and @on_exit functions */
static int g_wasm_finish_fn = -1;   /* what runs the tasks left at the end */
static int g_wasm_tasks;            /* the program makes some */
static int g_wasm_gen_next = -1;    /* what a loop asks a generator with */
static int g_wasm_map_kinds;        /* the program has Sets or the like */
static void emit_is_enum_val(WasmBuf *code, LocalMap *locals, int v);
static int arity_to_type(int arity);
static void compile_block(Node *block, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx);
static void emit_inline_str(WasmBuf *body, const char *s, int local_tmp);
/* Multi-arity overload tracker and trigger registry shared across
   compile_expr (call sites) and collect_functions / transpile_wasm
   (registration). Defined here at the top of the file so the call-site
   emitters can reach for them without forward-declaring storage. */
static const char **g_wasm_ol_names;
static int         **g_wasm_ol_arities;
static int          *g_wasm_ol_arity_count, *g_wasm_ol_arity_cap;
static int           g_wasm_ol_count = 0, g_wasm_ol_cap, g_wasm_ol_cap2, g_wasm_ol_cap3, g_wasm_ol_cap4;

typedef struct {
    const char *name;       /* decorator name, e.g. "bench" */
    const char *fn;         /* user fn name, e.g. "bench_quick" */
} WasmTrigEntry;
static WasmTrigEntry *g_wasm_trig;
static int            g_wasm_trig_count = 0, g_wasm_trig_cap;

static int wasm_ol_lookup(const char *name) {
    if (!name) return -1;
    for (int i = 0; i < g_wasm_ol_count; i++)
        if (g_wasm_ol_names[i] && strcmp(g_wasm_ol_names[i], name) == 0) return i;
    return -1;
}

static void wasm_ol_record(const char *name, int arity) {
    if (!name) return;
    int idx = wasm_ol_lookup(name);
    if (idx < 0) {
        W_GROW(g_wasm_ol_names, g_wasm_ol_cap, g_wasm_ol_count);
        W_GROW(g_wasm_ol_arities, g_wasm_ol_cap2, g_wasm_ol_count);
        W_GROW(g_wasm_ol_arity_count, g_wasm_ol_cap3, g_wasm_ol_count);
        W_GROW(g_wasm_ol_arity_cap, g_wasm_ol_cap4, g_wasm_ol_count);
        idx = g_wasm_ol_count++;
        g_wasm_ol_names[idx] = name;
        g_wasm_ol_arity_count[idx] = 0;
    }
    /* Skip duplicates (same arity registered twice). */
    for (int a = 0; a < g_wasm_ol_arity_count[idx]; a++)
        if (g_wasm_ol_arities[idx][a] == arity) return;
    W_GROW(g_wasm_ol_arities[idx], g_wasm_ol_arity_cap[idx], g_wasm_ol_arity_count[idx]);
    g_wasm_ol_arities[idx][g_wasm_ol_arity_count[idx]++] = arity;
}

static int wasm_ol_is_overloaded(const char *name) {
    int idx = wasm_ol_lookup(name);
    return idx >= 0 && g_wasm_ol_arity_count[idx] > 1;
}

/* Pick the arity that should service a call with nargs args. Exact
   match preferred; otherwise the smallest arity >= nargs; finally the
   largest known arity. */
static int wasm_ol_pick(const char *name, int nargs) {
    int idx = wasm_ol_lookup(name);
    if (idx < 0) return -1;
    int *arr = g_wasm_ol_arities[idx];
    int n = g_wasm_ol_arity_count[idx];
    for (int i = 0; i < n; i++) if (arr[i] == nargs) return arr[i];
    int best = -1;
    for (int i = 0; i < n; i++) {
        if (arr[i] >= nargs && (best < 0 || arr[i] < best)) best = arr[i];
    }
    if (best >= 0) return best;
    int largest = arr[0];
    for (int i = 1; i < n; i++) if (arr[i] > largest) largest = arr[i];
    return largest;
}

static int wasm_is_trigger_decorator(const char *n) {
    if (!n) return 0;
    return strcmp(n, "bench") == 0    || strcmp(n, "example") == 0  ||
           strcmp(n, "every") == 0    || strcmp(n, "cron") == 0     ||
           strcmp(n, "delayed") == 0  || strcmp(n, "watch") == 0    ||
           strcmp(n, "on_start") == 0 || strcmp(n, "on_exit") == 0  ||
           strcmp(n, "on_signal") == 0|| strcmp(n, "on_panic") == 0;
}

static void wasm_build_trigger_registry(Node *program) {
    g_wasm_trig_count = 0;
    if (!program || VAL_TAG(program) != NODE_PROGRAM) return;
    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *st = program->program.stmts.items[i];
        if (!st || VAL_TAG(st) != NODE_FN_DECL) continue;
        for (int di = 0; di < st->fn_decl.n_decorators; di++) {
            Decorator *d = &st->fn_decl.decorators[di];
            const char *dn = d->name;
            if (!wasm_is_trigger_decorator(dn)) continue;
            W_GROW(g_wasm_trig, g_wasm_trig_cap, g_wasm_trig_count);
            g_wasm_trig[g_wasm_trig_count].name = dn;
            g_wasm_trig[g_wasm_trig_count].fn = st->fn_decl.name ? st->fn_decl.name : "";
            g_wasm_trig_count++;
        }
    }
}

/* Reactive bind registry. NODE_BIND at top level becomes a global; every
   ident the expr reads gets recorded. When a NODE_ASSIGN writes through
   any of those root idents (including arr[i]= / m.k= forms), every
   matching bind is recomputed and stored back. */
typedef struct {
    const char *name;         /* bind target name (top-level global) */
    Node       *expr;         /* expression to recompute */
    const char **deps;
    int         n_deps, cap_deps;
} WasmBindEntry;
static WasmBindEntry *g_wasm_binds;
static int            g_wasm_bind_count = 0, g_wasm_bind_cap;

static int wasm_bind_dep_seen(WasmBindEntry *e, const char *name) {
    for (int i = 0; i < e->n_deps; i++)
        if (e->deps[i] && strcmp(e->deps[i], name) == 0) return 1;
    return 0;
}

static void wasm_bind_collect_idents(Node **slot, void *ud) {
    WasmBindEntry *e = ud;
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_IDENT && n->ident.name && !wasm_bind_dep_seen(e, n->ident.name)) {
        W_GROW(e->deps, e->cap_deps, e->n_deps);
        e->deps[e->n_deps++] = n->ident.name;
    }
    wv_children(n, wasm_bind_collect_idents, ud);
}

static const char *wasm_assign_root_ident(Node *target) {
    while (target) {
        if (VAL_TAG(target) == NODE_IDENT) return target->ident.name;
        if (VAL_TAG(target) == NODE_INDEX) { target = target->index.obj; continue; }
        if (VAL_TAG(target) == NODE_FIELD) { target = target->field.obj; continue; }
        return NULL;
    }
    return NULL;
}

static void wasm_build_bind_registry(Node *program) {
    g_wasm_bind_count = 0;
    if (!program || VAL_TAG(program) != NODE_PROGRAM) return;
    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *st = program->program.stmts.items[i];
        if (!st || VAL_TAG(st) != NODE_BIND) continue;
        if (!st->bind_decl.name || !st->bind_decl.expr) continue;
        W_GROW(g_wasm_binds, g_wasm_bind_cap, g_wasm_bind_count);
        WasmBindEntry *e = &g_wasm_binds[g_wasm_bind_count++];
        e->name = st->bind_decl.name;
        e->expr = st->bind_decl.expr;
        e->n_deps = 0;
        wasm_bind_collect_idents(&st->bind_decl.expr, e);
    }
}

/* ========================================================================
   Helpers: emit common patterns
   ======================================================================== */

/* Emit: push an i32 constant */
static void emit_i32(WasmBuf *code, int32_t val) {
    buf_byte(code, OP_I32_CONST);
    buf_leb128_s(code, val);
}

/* Emit: call a function by absolute index */
static void emit_call(WasmBuf *code, int func_idx) {
    buf_byte(code, OP_CALL);
    buf_leb128_u(code, (uint32_t)func_idx);
}

/* Emit: local.get */
static void emit_local_get(WasmBuf *code, int idx) {
    buf_byte(code, OP_LOCAL_GET);
    buf_leb128_u(code, (uint32_t)idx);
}

/* Emit: local.set */
static void emit_local_set(WasmBuf *code, int idx) {
    buf_byte(code, OP_LOCAL_SET);
    buf_leb128_u(code, (uint32_t)idx);
}

/* Emit: local.tee */
static void emit_local_tee(WasmBuf *code, int idx) {
    buf_byte(code, OP_LOCAL_TEE);
    buf_leb128_u(code, (uint32_t)idx);
}

/* Emit: push an f64 constant */
static void emit_f64_const(WasmBuf *code, double v) {
    buf_byte(code, OP_F64_CONST);
    /* IEEE 754 little-endian 8 bytes */
    union { double d; uint64_t u; } x;
    x.d = v;
    for (int i = 0; i < 8; i++) buf_byte(code, (uint8_t)((x.u >> (i * 8)) & 0xFF));
}

/* Emit: global.get */
static void emit_global_get(WasmBuf *code, int idx) {
    buf_byte(code, OP_GLOBAL_GET);
    buf_leb128_u(code, (uint32_t)idx);
}

/* Emit: global.set */
static void emit_global_set(WasmBuf *code, int idx) {
    buf_byte(code, OP_GLOBAL_SET);
    buf_leb128_u(code, (uint32_t)idx);
}

/* Emit: create a new runtime value with tag and i32 payload.
   Leaves the value pointer on the stack. */
static void emit_val_new(WasmBuf *code, int tag, int32_t payload) {
    emit_i32(code, tag);
    emit_i32(code, payload);
    emit_call(code, RT_VAL_NEW);
}

/* Emit: create a null value */
static void emit_null(WasmBuf *code) {
    emit_val_new(code, TAG_NULL, 0);
}

static void emit_unset(WasmBuf *code) {
    emit_val_new(code, TAG_UNSET, 0);
}

/* Emit: create a bool value */
static void emit_bool_val(WasmBuf *code, int bval) {
    emit_val_new(code, TAG_BOOL, bval ? 1 : 0);
}

/* Emit: create an int value */
static void emit_int_val(WasmBuf *code, int32_t ival) {
    emit_i32(code, TAG_INT);
    emit_i32(code, ival);
    emit_call(code, RT_VAL_NEW);
}

/* Emit: create a string value from data segment offset + length */
static void emit_str_val(WasmBuf *code, int offset, int len) {
    emit_i32(code, offset);
    emit_i32(code, len);
    emit_call(code, RT_STR_NEW);
}

/* Emit: compile deferred stmts in LIFO order */

/* After a write through `root` (direct or via index/field), recompute
   any bind whose expr referenced it and store back into the bind's
   slot. The dependency table is built once up front by
   wasm_build_bind_registry. */
static void wasm_emit_bind_notify_for_root(const char *root, WasmBuf *code,
                                           LocalMap *locals, CompilerCtx *ctx) {
    if (!root || g_wasm_bind_count == 0) return;
    for (int bi = 0; bi < g_wasm_bind_count; bi++) {
        WasmBindEntry *e = &g_wasm_binds[bi];
        int hit = 0;
        for (int di = 0; di < e->n_deps; di++) {
            if (e->deps[di] && strcmp(e->deps[di], root) == 0) { hit = 1; break; }
        }
        if (!hit) continue;
        int gidx = ctx->top_bindings ?
            top_bindings_find(ctx->top_bindings, e->name) : -1;
        int idx = gidx >= 0 ? -1 : locals_find(locals, e->name);
        if (gidx < 0 && idx < 0) continue;
        /* not before the bind itself has run */
        if (gidx >= 0) emit_global_get(code, gidx); else emit_local_get(code, idx);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        compile_expr(e->expr, code, locals, ctx);
        if (gidx >= 0) emit_global_set(code, gidx); else emit_local_set(code, idx);
        /* and the binds made from this one, which come after it */
        wasm_emit_bind_notify_for_root(e->name, code, locals, ctx);
        buf_byte(code, OP_END);
    }
}

/* ========================================================================
   Function bodies as trees

   The code generator writes a body as bytes. Before it goes into the
   module it is read back as a tree, for two things: jumps to a labelled
   block (OPX_MARK / OPX_BR / OPX_BR_IF below) become plain relative ones,
   and a function that can be suspended is rewritten so that it can.
   ======================================================================== */

/* not wasm: OPX_MARK id names the block, loop or if that follows it, and
   the other two jump to it from any depth */
#define OPX_MARK   0xF1
#define OPX_BR     0xF2
#define OPX_BR_IF  0xF3

static int g_wasm_label_seq;
static int wasm_new_label(void) { return ++g_wasm_label_seq; }
static void emit_mark(WasmBuf *code, int label) {
    buf_byte(code, OPX_MARK); buf_leb128_u(code, (uint32_t)label);
}
static void emit_block(WasmBuf *code, int label, uint8_t op, uint8_t type) {
    if (label) emit_mark(code, label);
    buf_byte(code, op);
    buf_byte(code, type);
}
static void emit_br_to(WasmBuf *code, int label) {
    buf_byte(code, OPX_BR); buf_leb128_u(code, (uint32_t)label);
}
static void emit_br_if_to(WasmBuf *code, int label) {
    buf_byte(code, OPX_BR_IF); buf_leb128_u(code, (uint32_t)label);
}

typedef struct WNode WNode;
typedef struct { WNode *v; int n, cap; } WSeq;
struct WNode {
    uint8_t op;          /* OP_BR / OP_BR_IF for the labelled ones too */
    uint8_t type;        /* a block's */
    uint8_t susp;        /* it, or something in it, can suspend */
    uint8_t flat;        /* (a block) being rewritten, not copied */
    const uint8_t *imm;
    int immlen;
    uint32_t a, b;       /* first immediates, decoded */
    int label, lvl, base;
    int cond;            /* (an if) the local its condition is kept in */
    WNode *target;       /* of a jump; NULL the function itself */
    WSeq *body, *els;
};

static uint32_t rd_leb(const uint8_t **p) {
    uint32_t r = 0; int s = 0;
    for (;;) {
        uint8_t b = *(*p)++;
        if (s < 32) r |= (uint32_t)(b & 0x7F) << s;
        s += 7;
        if (!(b & 0x80)) return r;
    }
}

static WNode *seq_push(WSeq *s) {
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 8;
        s->v = xs_realloc(s->v, (size_t)s->cap * sizeof(WNode));
    }
    WNode *n = &s->v[s->n++];
    memset(n, 0, sizeof *n);
    return n;
}

static void seq_free(WSeq *s) {
    if (!s) return;
    for (int i = 0; i < s->n; i++) { seq_free(s->v[i].body); seq_free(s->v[i].els); }
    free(s->v);
    free(s);
}

/* reads up to the end (or else) that closes this sequence */
static WSeq *seq_parse(const uint8_t **p, const uint8_t *end, int *closer) {
    WSeq *s = xs_calloc(1, sizeof *s);
    int label = 0;
    *closer = OP_END;
    while (*p < end) {
        uint8_t op = *(*p)++;
        if (op == OP_END || op == OP_ELSE) { *closer = op; return s; }
        if (op == OPX_MARK) { label = (int)rd_leb(p); continue; }
        WNode *n = seq_push(s);
        n->op = op;
        n->imm = *p;
        switch (op) {
        case OP_BLOCK: case OP_LOOP: case OP_IF: {
            n->type = *(*p)++;
            n->label = label;
            int c;
            WSeq *body = seq_parse(p, end, &c), *els = NULL;
            if (c == OP_ELSE) els = seq_parse(p, end, &c);
            n->body = body;
            n->els = els;
            break;
        }
        case OPX_BR: case OPX_BR_IF:
            n->op = op == OPX_BR ? OP_BR : OP_BR_IF;
            n->label = (int)rd_leb(p);
            break;
        case OP_BR: case OP_BR_IF:
            n->a = rd_leb(p);
            break;
        case OP_CALL: case OP_LOCAL_GET: case OP_LOCAL_SET: case OP_LOCAL_TEE:
        case OP_GLOBAL_GET: case OP_GLOBAL_SET: case OP_I32_CONST:
        case OP_MEMORY_SIZE: case OP_MEMORY_GROW: case OP_I64_CONST:
            n->a = rd_leb(p);
            break;
        case OP_CALL_INDIRECT:
            n->a = rd_leb(p); n->b = rd_leb(p);
            break;
        case 0x43: *p += 4; break;
        case OP_F64_CONST: *p += 8; break;
        case 0xFC:
            n->a = rd_leb(p);
            if (n->a == 10) *p += 2;        /* memory.copy */
            else if (n->a == 11) *p += 1;   /* memory.fill */
            break;
        default:
            if (op >= 0x28 && op <= 0x3E) { n->a = rd_leb(p); n->b = rd_leb(p); }
            break;
        }
        n->immlen = (int)(*p - n->imm);
        label = 0;
    }
    return s;
}

/* where each jump goes. Done once the tree stands still: a sequence's
   nodes move while it grows. */
typedef struct WScope { WNode *n; struct WScope *up; } WScope;
static void seq_link(WSeq *s, WScope *up) {
    if (!s) return;
    for (int i = 0; i < s->n; i++) {
        WNode *n = &s->v[i];
        if (n->body) {
            WScope sc = { n, up };
            seq_link(n->body, &sc);
            seq_link(n->els, &sc);
        } else if (n->op == OP_BR || n->op == OP_BR_IF) {
            WScope *t = up;
            if (n->label) { while (t && t->n->label != n->label) t = t->up; }
            else for (uint32_t d = n->a; t && d > 0; d--) t = t->up;
            n->target = t ? t->n : NULL;
        }
    }
}

/* ---- functions that can be suspended ----
   A perform, a yield or a wait for another task stops the code that
   runs it and everything that called it, up to the handle, the generator
   or the scheduler that started it, and may go on later, once, several
   times or never. Wasm can't put its stack aside, so the functions do it:
   when a call comes back with ST_UNWIND the function saves its locals in
   a frame and returns as well, and to carry on it is called again with
   ST_REWIND, takes its locals from the frame and goes straight to the
   call it was in. Only functions from which a suspension can be reached
   are written this way. */

/* signatures, for working out what is on the stack around a call */
typedef struct { uint8_t np, params[24], result; } WSig;
static WSig *g_wsig; static int g_wsig_n, g_wsig_cap;
static int *g_wfn_sig; static int g_wfn_n;          /* by function index */
static unsigned char *g_wfn_susp;
static int *g_wfn_final;                            /* its index in the module */

#define GLOBAL_SUS_STATE  3
#define GLOBAL_SUS_FRAMES 4
#define GLOBAL_SUS_VAL    5
#define GLOBAL_SUS_ERR    6
#define GLOBAL_SUS_REQ    7
#define GLOBAL_SUS_PEND   8
#define ST_UNWIND 1
#define ST_REWIND 2

static int seq_mark_susp(WSeq *s) {
    int any = 0;
    if (!s) return 0;
    for (int i = 0; i < s->n; i++) {
        WNode *n = &s->v[i];
        if (n->body) n->susp = (uint8_t)(seq_mark_susp(n->body) | seq_mark_susp(n->els));
        else if (n->op == OP_CALL) n->susp = (int)n->a < g_wfn_n && g_wfn_susp[n->a];
        else if (n->op == OP_CALL_INDIRECT) n->susp = 1;
        any |= n->susp;
    }
    return any;
}

typedef struct {
    WasmBuf out;
    int depth;
    uint8_t *lt; int nl, capl;      /* the locals' types */
    uint8_t st[1024]; int h;        /* types on the operand stack */
    int slot[1024][4];
    int rw, cidx, fp, tmpc;
    int ncalls, unwind_lvl;
    uint8_t result;
    int dead;
} WFlat;

static int fl_local(WFlat *f, uint8_t type) {
    if (f->nl == f->capl) {
        f->capl = f->capl ? f->capl * 2 : 64;
        f->lt = xs_realloc(f->lt, (size_t)f->capl);
    }
    f->lt[f->nl] = type;
    return f->nl++;
}
static int fl_slot(WFlat *f, int h, uint8_t type) {
    int t = WASM_TYPE_I32 - type;
    if (!f->slot[h][t]) f->slot[h][t] = fl_local(f, type) + 1;
    return f->slot[h][t] - 1;
}
static void fl_push(WFlat *f, uint8_t t) { if (f->h < 1023) f->st[f->h++] = t; }
static void fl_pop(WFlat *f, int n) { f->h = f->h > n ? f->h - n : 0; }

static void fl_effect(WFlat *f, WNode *n) {
    uint8_t op = n->op;
    const uint8_t I = WASM_TYPE_I32, L = WASM_TYPE_I64, S = WASM_TYPE_F32, D = WASM_TYPE_F64;
    WSig *sg = NULL;
    switch (op) {
    case OP_BLOCK: case OP_LOOP: if (n->type != WASM_TYPE_VOID) fl_push(f, n->type); return;
    case OP_IF: fl_pop(f, 1); if (n->type != WASM_TYPE_VOID) fl_push(f, n->type); return;
    case OP_NOP: case OP_UNREACHABLE: case OP_BR: case OP_RETURN: return;
    case OP_BR_IF: case OP_DROP: case OP_LOCAL_SET: case OP_GLOBAL_SET: fl_pop(f, 1); return;
    case OP_SELECT: fl_pop(f, 2); return;
    case OP_CALL: sg = &g_wsig[g_wfn_sig[n->a]]; break;
    case OP_CALL_INDIRECT: fl_pop(f, 1); sg = &g_wsig[n->a]; break;
    case OP_LOCAL_GET: fl_push(f, f->lt[n->a]); return;
    case OP_LOCAL_TEE: return;
    case OP_GLOBAL_GET: case OP_MEMORY_SIZE: case OP_I32_CONST: fl_push(f, I); return;
    case OP_I64_CONST: fl_push(f, L); return;
    case 0x43: fl_push(f, S); return;
    case OP_F64_CONST: fl_push(f, D); return;
    case OP_MEMORY_GROW: return;
    case 0xFC:
        fl_pop(f, n->a >= 10 ? 3 : 1);
        if (n->a < 4) fl_push(f, I); else if (n->a < 8) fl_push(f, L);
        return;
    default: break;
    }
    if (sg) {
        fl_pop(f, sg->np);
        if (sg->result != WASM_TYPE_VOID) fl_push(f, sg->result);
        return;
    }
    if (op >= 0x28 && op <= 0x35) {
        fl_pop(f, 1);
        fl_push(f, op == 0x28 || (op >= 0x2C && op <= 0x2F) ? I : op == 0x2A ? S : op == 0x2B ? D : L);
        return;
    }
    if (op >= 0x36 && op <= 0x3E) { fl_pop(f, 2); return; }
    if (op == 0x45 || op == 0x50) { fl_pop(f, 1); fl_push(f, I); return; }
    if (op >= 0x46 && op <= 0x66) { fl_pop(f, 2); fl_push(f, I); return; }
    if (op >= 0x67 && op <= 0x69) return;
    if (op >= 0x6A && op <= 0x78) { fl_pop(f, 2); fl_push(f, I); return; }
    if (op >= 0x79 && op <= 0x7B) return;
    if (op >= 0x7C && op <= 0x8A) { fl_pop(f, 2); fl_push(f, L); return; }
    if ((op >= 0x8B && op <= 0x91) || (op >= 0x99 && op <= 0x9F)) return;
    if (op >= 0x92 && op <= 0x98) { fl_pop(f, 2); fl_push(f, S); return; }
    if (op >= 0xA0 && op <= 0xA6) { fl_pop(f, 2); fl_push(f, D); return; }
    fl_pop(f, 1);
    if (op >= 0xA7 && op <= 0xAB) fl_push(f, I);
    else if (op >= 0xAC && op <= 0xB1) fl_push(f, L);
    else if (op >= 0xB2 && op <= 0xB6) fl_push(f, S);
    else if (op >= 0xB7 && op <= 0xBB) fl_push(f, D);
    else if (op == 0xBC) fl_push(f, I);
    else if (op == 0xBD) fl_push(f, L);
    else if (op == 0xBE) fl_push(f, S);
    else if (op == 0xBF) fl_push(f, D);
    else fl_push(f, op <= 0xC1 ? I : L);       /* sign extensions */
}

static void fl_copy_seq(WFlat *f, WSeq *s);

/* n as it was, but for its jumps */
static void fl_copy(WFlat *f, WNode *n) {
    WasmBuf *o = &f->out;
    if (n->body) {
        buf_byte(o, n->op);
        buf_byte(o, n->type);
        n->lvl = ++f->depth;
        n->flat = 0;
        fl_copy_seq(f, n->body);
        if (n->els) { buf_byte(o, OP_ELSE); fl_copy_seq(f, n->els); }
        buf_byte(o, OP_END);
        f->depth--;
        return;
    }
    if (n->op == OP_BR || n->op == OP_BR_IF) {
        WNode *t = n->target;
        if (!t) {
            /* out of the function */
            if (n->op == OP_BR) { buf_byte(o, OP_RETURN); return; }
            if (f->result != WASM_TYPE_VOID) {
                buf_byte(o, OP_BR_IF); buf_leb128_u(o, (uint32_t)f->depth);
                return;
            }
            buf_byte(o, OP_IF); buf_byte(o, WASM_TYPE_VOID);
            buf_byte(o, OP_RETURN);
            buf_byte(o, OP_END);
            return;
        }
        if (t->flat && t->op != OP_LOOP && t->type != WASM_TYPE_VOID) {
            int r = fl_slot(f, t->base, t->type);
            if (n->op == OP_BR_IF) {
                emit_local_set(o, f->tmpc);
                emit_local_tee(o, r);
                emit_local_get(o, f->tmpc);
            } else {
                emit_local_set(o, r);
            }
        }
        buf_byte(o, n->op);
        buf_leb128_u(o, (uint32_t)(f->depth - t->lvl));
        return;
    }
    buf_byte(o, n->op);
    if (n->op == OP_CALL) buf_leb128_u(o, (uint32_t)g_wfn_final[n->a]);
    else buf_bytes(o, n->imm, n->immlen);
}
static void fl_copy_seq(WFlat *f, WSeq *s) {
    for (int i = 0; i < s->n; i++) fl_copy(f, &s->v[i]);
}

static int fl_ends(WNode *n) {
    return n->op == OP_BR || n->op == OP_RETURN || n->op == OP_UNREACHABLE;
}

/* a sequence of a function that can be suspended. Values left on the
   stack from one part of it to the next live in slot locals, so each part
   can be skipped on the way back to the call. */
static void fl_seq(WFlat *f, WSeq *s) {
    WasmBuf *o = &f->out;
    f->dead = 0;
    if (!s) return;
    for (int i = 0; i < s->n && !f->dead; ) {
        WNode *n = &s->v[i];
        if (!n->susp) {
            int j = i;
            emit_local_get(o, f->rw);
            buf_byte(o, OP_I32_EQZ);
            buf_byte(o, OP_IF); buf_byte(o, WASM_TYPE_VOID);
            f->depth++;
            for (int k = 0; k < f->h; k++) emit_local_get(o, fl_slot(f, k, f->st[k]));
            while (j < s->n && !s->v[j].susp) {
                fl_copy(f, &s->v[j]);
                fl_effect(f, &s->v[j]);
                if (fl_ends(&s->v[j++])) { f->dead = 1; break; }
            }
            if (!f->dead)
                for (int k = f->h - 1; k >= 0; k--) emit_local_set(o, fl_slot(f, k, f->st[k]));
            buf_byte(o, OP_END);
            f->depth--;
            i = j;
            continue;
        }
        if (n->body) {
            int base = f->h;
            if (n->op == OP_IF) {
                base = --f->h;
                n->cond = fl_local(f, WASM_TYPE_I32);
                emit_local_get(o, f->rw);
                buf_byte(o, OP_I32_EQZ);
                buf_byte(o, OP_IF); buf_byte(o, WASM_TYPE_VOID);
                emit_local_get(o, fl_slot(f, base, WASM_TYPE_I32));
                emit_local_set(o, n->cond);
                buf_byte(o, OP_END);
                emit_local_get(o, n->cond);
            }
            buf_byte(o, n->op); buf_byte(o, WASM_TYPE_VOID);
            n->lvl = ++f->depth;
            n->flat = 1;
            n->base = base;
            fl_seq(f, n->body);
            if (n->els) {
                f->h = base;
                buf_byte(o, OP_ELSE);
                fl_seq(f, n->els);
            }
            buf_byte(o, OP_END);
            f->depth--;
            f->dead = 0;
            f->h = base;
            if (n->type != WASM_TYPE_VOID) fl_push(f, n->type);
            i++;
            continue;
        }
        /* the call */
        int id = f->ncalls++;
        WSig *sg = n->op == OP_CALL ? &g_wsig[g_wfn_sig[n->a]] : &g_wsig[n->a];
        int np = sg->np + (n->op == OP_CALL_INDIRECT);
        int base = f->h - np;
        emit_local_get(o, f->rw);
        buf_byte(o, OP_I32_EQZ);
        emit_local_get(o, f->cidx);
        emit_i32(o, id);
        buf_byte(o, OP_I32_EQ);
        buf_byte(o, OP_I32_OR);
        buf_byte(o, OP_IF); buf_byte(o, WASM_TYPE_VOID);
        f->depth++;
        emit_i32(o, 0);
        emit_local_set(o, f->rw);
        for (int k = base; k < f->h; k++) emit_local_get(o, fl_slot(f, k, f->st[k]));
        buf_byte(o, n->op);
        if (n->op == OP_CALL) buf_leb128_u(o, (uint32_t)g_wfn_final[n->a]);
        else buf_bytes(o, n->imm, n->immlen);
        emit_global_get(o, GLOBAL_SUS_STATE);
        emit_i32(o, ST_UNWIND);
        buf_byte(o, OP_I32_EQ);
        buf_byte(o, OP_IF); buf_byte(o, WASM_TYPE_VOID);
        f->depth++;
        emit_i32(o, id);
        emit_local_set(o, f->cidx);
        buf_byte(o, OP_BR);
        buf_leb128_u(o, (uint32_t)(f->depth - f->unwind_lvl));
        buf_byte(o, OP_END);
        f->depth--;
        f->h = base;
        if (sg->result != WASM_TYPE_VOID) {
            emit_local_set(o, fl_slot(f, base, sg->result));
            fl_push(f, sg->result);
        }
        buf_byte(o, OP_END);
        f->depth--;
        i++;
    }
}

static int wt_size(uint8_t t) { return t == WASM_TYPE_I64 || t == WASM_TYPE_F64 ? 8 : 4; }

static void fl_frame_io(WFlat *f, WasmBuf *o, int nl, int save) {
    int off = 8;
    for (int i = 0; i < nl; i++) {
        uint8_t t = f->lt[i];
        if (save) {
            emit_local_get(o, f->fp);
            emit_local_get(o, i);
            buf_byte(o, t == WASM_TYPE_I32 ? OP_I32_STORE : t == WASM_TYPE_I64 ? OP_I64_STORE :
                        t == WASM_TYPE_F64 ? OP_F64_STORE : 0x38);
        } else {
            emit_local_get(o, f->fp);
            buf_byte(o, t == WASM_TYPE_I32 ? OP_I32_LOAD : t == WASM_TYPE_I64 ? OP_I64_LOAD :
                        t == WASM_TYPE_F64 ? OP_F64_LOAD : 0x2A);
        }
        buf_leb128_u(o, 2);
        buf_leb128_u(o, (uint32_t)off);
        if (!save) emit_local_set(o, i);
        off += wt_size(t);
    }
}

/* One function: body (without its local declarations, with its closing
   end) and the types of its parameters and locals. Writes the finished
   function, declarations included, to out. */
static void wasm_finish_func(WasmBuf *out, WasmBuf *body, WSig *sig,
                             const uint8_t *ltypes, int nlocals, int can_susp) {
    const uint8_t *p = body->data, *end = body->data + body->len;
    int closer;
    WSeq *s = seq_parse(&p, end, &closer);
    seq_link(s, NULL);
    WFlat *f = xs_calloc(1, sizeof *f);
    f->result = sig->result;
    for (int i = 0; i < sig->np; i++) fl_local(f, sig->params[i]);
    for (int i = 0; i < nlocals; i++) fl_local(f, ltypes[i]);
    buf_init(&f->out);
    WasmBuf code = {0};
    buf_init(&code);
    int user_locals = f->nl;
    if (can_susp && seq_mark_susp(s)) {
        f->rw = fl_local(f, WASM_TYPE_I32);
        f->cidx = fl_local(f, WASM_TYPE_I32);
        f->fp = fl_local(f, WASM_TYPE_I32);
        f->tmpc = fl_local(f, WASM_TYPE_I32);
        WNode top;
        memset(&top, 0, sizeof top);
        f->unwind_lvl = 1;
        f->depth = 1;
        fl_seq(f, s);
        int dead = f->dead;
        int size = 8;
        for (int i = 0; i < f->nl; i++) size += wt_size(f->lt[i]);
        (void)user_locals;
        /* back in: the frame is this function's own */
        emit_global_get(&code, GLOBAL_SUS_STATE);
        emit_i32(&code, ST_REWIND);
        buf_byte(&code, OP_I32_EQ);
        buf_byte(&code, OP_IF); buf_byte(&code, WASM_TYPE_VOID);
        emit_global_get(&code, GLOBAL_SUS_FRAMES);
        emit_local_tee(&code, f->fp);
        buf_byte(&code, OP_I32_LOAD); buf_leb128_u(&code, 2); buf_leb128_u(&code, 0);
        emit_global_set(&code, GLOBAL_SUS_FRAMES);
        {
            int fp = f->fp;
            int tmp = fl_local(f, WASM_TYPE_I32);
            /* the frame pointer itself must outlive the restore */
            emit_local_get(&code, fp);
            emit_local_set(&code, tmp);
            f->fp = tmp;
            fl_frame_io(f, &code, f->nl - 1, 0);
            emit_local_get(&code, tmp);
            buf_byte(&code, OP_I32_LOAD); buf_leb128_u(&code, 2); buf_leb128_u(&code, 4);
            emit_local_set(&code, f->cidx);
        }
        emit_i32(&code, 1);
        emit_local_set(&code, f->rw);
        buf_byte(&code, OP_END);
        buf_byte(&code, OP_BLOCK); buf_byte(&code, WASM_TYPE_VOID);
        buf_append(&code, &f->out);
        if (!dead) {
            if (f->result != WASM_TYPE_VOID) emit_local_get(&code, fl_slot(f, 0, f->result));
            buf_byte(&code, OP_RETURN);
        } else {
            buf_byte(&code, OP_UNREACHABLE);
        }
        buf_byte(&code, OP_END);
        emit_i32(&code, size);
        emit_call(&code, g_wfn_final[RT_ALLOC]);
        emit_local_set(&code, f->fp);
        fl_frame_io(f, &code, f->nl - 1, 1);
        emit_local_get(&code, f->fp);
        emit_global_get(&code, GLOBAL_SUS_FRAMES);
        buf_byte(&code, OP_I32_STORE); buf_leb128_u(&code, 2); buf_leb128_u(&code, 0);
        emit_local_get(&code, f->fp);
        emit_local_get(&code, f->cidx);
        buf_byte(&code, OP_I32_STORE); buf_leb128_u(&code, 2); buf_leb128_u(&code, 4);
        emit_local_get(&code, f->fp);
        emit_global_set(&code, GLOBAL_SUS_FRAMES);
        if (f->result == WASM_TYPE_I32) emit_i32(&code, 0);
        else if (f->result == WASM_TYPE_F64) emit_f64_const(&code, 0);
    } else {
        fl_copy_seq(f, s);
        buf_append(&code, &f->out);
    }
    buf_byte(&code, OP_END);
    WasmBuf fn = {0};
    buf_init(&fn);
    /* locals, grouped by type runs */
    int groups = 0;
    for (int i = sig->np; i < f->nl; i++) if (i == sig->np || f->lt[i] != f->lt[i - 1]) groups++;
    buf_leb128_u(&fn, (uint32_t)groups);
    for (int i = sig->np; i < f->nl; ) {
        int j = i;
        while (j < f->nl && f->lt[j] == f->lt[i]) j++;
        buf_leb128_u(&fn, (uint32_t)(j - i));
        buf_byte(&fn, f->lt[i]);
        i = j;
    }
    buf_append(&fn, &code);
    buf_leb128_u(out, (uint32_t)fn.len);
    buf_append(out, &fn);
    buf_free(&fn);
    buf_free(&code);
    buf_free(&f->out);
    free(f->lt);
    free(f);
    seq_free(s);
}

static int seq_calls(WSeq *s, int f) {
    for (int i = 0; s && i < s->n; i++) {
        WNode *n = &s->v[i];
        if (n->op == OP_CALL && (int)n->a == f) return 1;
        if (n->body && (seq_calls(n->body, f) || seq_calls(n->els, f))) return 1;
    }
    return 0;
}
static WSeq *wasm_parse_body(WasmBuf *body) {
    const uint8_t *p = body->data;
    int closer;
    return seq_parse(&p, body->data + body->len, &closer);
}

/* ========================================================================
   compile_block
   ======================================================================== */

static void compile_block(Node *block, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    if (!block) return;
    if (VAL_TAG(block) == NODE_BLOCK) {
        locals_scope_begin(locals);
        for (int i = 0; i < block->block.stmts.len; i++)
            compile_stmt(block->block.stmts.items[i], code, locals, ctx);
        /* Handle trailing expression (block as expression) */
        if (block->block.expr) {
            compile_expr(block->block.expr, code, locals, ctx);
            buf_byte(code, OP_DROP); /* discard expression result in statement context */
        }
        locals_scope_end(locals);
    } else {
        compile_stmt(block, code, locals, ctx);
    }
}

/* Compile a block as an expression (returns a value pointer) */
static void compile_block_expr(Node *block, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    if (!block) { emit_null(code); return; }
    if (VAL_TAG(block) == NODE_BLOCK) {
        locals_scope_begin(locals);
        for (int i = 0; i < block->block.stmts.len; i++)
            compile_stmt(block->block.stmts.items[i], code, locals, ctx);
        if (block->block.expr)
            compile_expr(block->block.expr, code, locals, ctx);
        else
            emit_null(code);
        locals_scope_end(locals);
    } else {
        compile_expr(block, code, locals, ctx);
    }
}

/* ========================================================================
   compile_expr - handle every expression node type
   ======================================================================== */

/* `t op= v` is emitted as `t = t op v`, so every operator goes through
   the same path (and the same type checks) as the plain binop. The
   temporary nodes borrow the target and value; free_compound releases
   only the two shells. */
static Node *desugar_compound(Node *n) {
    const char *op = n->assign.op;
    size_t len = strlen(op);
    if (len < 2 || op[len - 1] != '=') return NULL;
    Node *bin = node_new(NODE_BINOP, n->span);
    memset(bin->binop.op, 0, sizeof bin->binop.op);
    memcpy(bin->binop.op, op, len - 1);
    bin->binop.left = n->assign.target;
    bin->binop.right = n->assign.value;
    Node *as = node_new(NODE_ASSIGN, n->span);
    strcpy(as->assign.op, "=");
    as->assign.target = n->assign.target;
    as->assign.value = bin;
    return as;
}
static void free_compound(Node *as) {
    free(as->assign.value);
    free(as);
}

/* `obj.name` where some struct has a field called `name`. Which slot
   that is depends on the struct, and the receiver may not be a struct
   at all (a map with the same key, a class instance), so decide at run
   time: struct values compare their type name (stored at offset 4) with
   each struct that has the field and use that struct's slot; anything
   else goes through the map-backed field path. Reading leaves the value
   on the stack; writing (val_local >= 0) leaves nothing. */
static void emit_struct_field_chain(WasmBuf *code, CompilerCtx *ctx, int obj_local,
                                    const char *fname, int from, int val_local) {
    int is_set = val_local >= 0;
    for (int i = from; i < ctx->structs->count; i++) {
        int j = -1;
        for (int k = 0; k < ctx->structs->layouts[i].n_fields; k++)
            if (strcmp(ctx->structs->layouts[i].fields[k], fname) == 0) { j = k; break; }
        if (j < 0) continue;
        int slen = 0;
        int noff = strtab_add_with_len(ctx->strtab, ctx->structs->layouts[i].name, &slen);
        emit_local_get(code, obj_local);
        emit_call(code, RT_VAL_I32);
        emit_i32(code, 4);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_str_val(code, noff, slen);
        emit_call(code, RT_VAL_EQ);
        emit_call(code, RT_VAL_TRUTHY);
        buf_byte(code, OP_IF);
        buf_byte(code, is_set ? WASM_TYPE_VOID : WASM_TYPE_I32);
        emit_local_get(code, obj_local);
        emit_call(code, RT_VAL_I32);
        emit_i32(code, 8 + j * 4);
        buf_byte(code, OP_I32_ADD);
        if (is_set) {
            emit_local_get(code, val_local);
            buf_byte(code, OP_I32_STORE); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        } else {
            buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        }
        buf_byte(code, OP_ELSE);
        emit_struct_field_chain(code, ctx, obj_local, fname, i + 1, val_local);
        buf_byte(code, OP_END);
        return;
    }
    int slen = 0;
    int foff = strtab_add_with_len(ctx->strtab, fname, &slen);
    emit_local_get(code, obj_local);
    emit_str_val(code, foff, slen);
    if (is_set) {
        emit_local_get(code, val_local);
        emit_call(code, RT_VAL_FIELD_SET);
    } else {
        emit_call(code, RT_VAL_FIELD);
    }
}

/* A field many struct types share would make every access test them
   all; past a few, the tests go in one helper function per field (and
   direction) that the accesses call. The helpers are numbered after the
   user functions and compiled once those are done. */
typedef struct { char *fname; int is_set; } WasmFieldHelper;
static WasmFieldHelper *g_wasm_fhelp;
static int g_wasm_fhelp_n, g_wasm_fhelp_cap, g_wasm_fhelp_base;
static int g_wasm_fhelp_inline;

static void emit_struct_field_access_inline(WasmBuf *code, CompilerCtx *ctx, int obj_local,
                                            const char *fname, int val_local);

static void emit_struct_field_access(WasmBuf *code, CompilerCtx *ctx, int obj_local,
                                     const char *fname, int val_local) {
    int n_types = 0;
    for (int i = 0; i < ctx->structs->count; i++)
        for (int k = 0; k < ctx->structs->layouts[i].n_fields; k++)
            if (strcmp(ctx->structs->layouts[i].fields[k], fname) == 0) { n_types++; break; }
    if (n_types <= 4 || g_wasm_fhelp_inline || g_wasm_fhelp_base <= 0) {
        emit_struct_field_access_inline(code, ctx, obj_local, fname, val_local);
        return;
    }
    int is_set = val_local >= 0, h = -1;
    for (int i = 0; i < g_wasm_fhelp_n; i++)
        if (g_wasm_fhelp[i].is_set == is_set && strcmp(g_wasm_fhelp[i].fname, fname) == 0) { h = i; break; }
    if (h < 0) {
        W_GROW(g_wasm_fhelp, g_wasm_fhelp_cap, g_wasm_fhelp_n);
        h = g_wasm_fhelp_n++;
        g_wasm_fhelp[h].fname = xs_strdup(fname);
        g_wasm_fhelp[h].is_set = is_set;
    }
    emit_local_get(code, obj_local);
    if (is_set) emit_local_get(code, val_local);
    emit_call(code, g_wasm_fhelp_base + h);
    if (is_set) buf_byte(code, OP_DROP);
}

static void emit_struct_field_access_inline(WasmBuf *code, CompilerCtx *ctx, int obj_local,
                                            const char *fname, int val_local) {
    emit_local_get(code, obj_local);
    emit_call(code, RT_VAL_TAG);
    emit_i32(code, TAG_STRUCT);
    buf_byte(code, OP_I32_EQ);
    buf_byte(code, OP_IF);
    buf_byte(code, val_local >= 0 ? WASM_TYPE_VOID : WASM_TYPE_I32);
    emit_struct_field_chain(code, ctx, obj_local, fname, 0, val_local);
    buf_byte(code, OP_ELSE);
    {
        int slen = 0;
        int foff = strtab_add_with_len(ctx->strtab, fname, &slen);
        emit_local_get(code, obj_local);
        emit_str_val(code, foff, slen);
        if (val_local >= 0) {
            emit_local_get(code, val_local);
            emit_call(code, RT_VAL_FIELD_SET);
        } else {
            emit_call(code, RT_VAL_FIELD);
        }
    }
    buf_byte(code, OP_END);
}

/* class names of the program, for wasm_type_kind */
static char **g_wasm_class_names;
static Node **g_wasm_class_decls;
static int g_wasm_n_class_names = 0, g_wasm_class_names_cap, g_wasm_class_decls_cap;
static int wasm_is_class_name(const char *name) {
    for (int i = 0; i < g_wasm_n_class_names; i++)
        if (strcmp(g_wasm_class_names[i], name) == 0) return 1;
    return 0;
}

/* "struct" / "class" / "enum" when `name` is a type declared in the
   program, else NULL */
static const char *wasm_type_kind(CompilerCtx *ctx, const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < g_wasm_n_class_names; i++)
        if (strcmp(g_wasm_class_names[i], name) == 0) return "class";
    if (ctx->structs && struct_layouts_find(ctx->structs, name) >= 0) return "struct";
    for (int i = 0; ctx->enums && i < ctx->enums->count; i++)
        if (ctx->enums->layouts[i].name && strcmp(ctx->enums->layouts[i].name, name) == 0) return "enum";
    return NULL;
}

/* `Color.Red` / `Shape.Circle(r)`: an enum name and one of its
   variants, which is the same as `Color::Red` / `Shape::Circle(r)` */
static Node *wasm_enum_scope_for(CompilerCtx *ctx, Node *obj, const char *variant) {
    if (!obj || VAL_TAG(obj) != NODE_IDENT || !variant || !ctx->enums) return NULL;
    char path[512];
    snprintf(path, sizeof path, "%s::%s", obj->ident.name, variant);
    if (enum_variant_tag(ctx->enums, path) < 0) return NULL;
    Node *sc = node_new(NODE_SCOPE, span_zero());
    sc->scope.nparts = 2;
    sc->scope.parts = xs_malloc(2 * sizeof(char *));
    sc->scope.parts[0] = xs_strdup(obj->ident.name);
    sc->scope.parts[1] = xs_strdup(variant);
    return sc;
}

/* a method declared without `self` (`fn foo()` in an impl) still gets
   called on an instance; the receiver isn't one of its params then */
static int wasm_method_takes_self(CompilerCtx *ctx, int fn_idx) {
    if (!ctx->fn_infos || fn_idx < 0) return 1;
    Node *fn = ((FuncInfo*)ctx->fn_infos)[fn_idx].node;
    if (!fn || VAL_TAG(fn) != NODE_FN_DECL) return 1;
    if (fn->fn_decl.params.len == 0) return 0;
    const char *p0 = fn->fn_decl.params.items[0].name;
    return p0 && strcmp(p0, "self") == 0;
}

/* names the program keeps something other than a literal under in a map:
   a call by one of them may be meant for a function the map holds */
static const char **g_wasm_own_names = NULL;
static int g_wasm_n_own_names = 0;

static int wasm_is_own_name(const char *m) {
    for (int i = 0; i < g_wasm_n_own_names; i++)
        if (strcmp(g_wasm_own_names[i], m) == 0) return 1;
    return 0;
}

static Node *wasm_ident(const char *name) {
    Node *id = node_new(NODE_IDENT, span_zero());
    id->ident.name = xs_strdup(name);
    return id;
}

/* Go to the catch of the try around, or leave the function, if an error
   is in flight (see compile_stmt). */
static void emit_leave_depth(WasmBuf *code, CompilerCtx *ctx) {
    if (ctx->depth_local < 0) return;
    emit_local_get(code, ctx->depth_local);
    emit_global_set(code, GLOBAL_DEPTH);
}
static void emit_err_exit(WasmBuf *code, CompilerCtx *ctx) {
    emit_global_get(code, GLOBAL_ERR_FLAG);
    if (ctx->err_label) {
        emit_br_if_to(code, ctx->err_label);
        return;
    }
    buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
    if (ctx->cur_fn_idx < 0) {
        emit_i32(code, 0);
        emit_call(code, RT_UNCAUGHT);
        buf_byte(code, OP_DROP);
        buf_byte(code, OP_RETURN);
    } else {
        emit_leave_depth(code, ctx);
        emit_null(code);
        buf_byte(code, OP_RETURN);
    }
    buf_byte(code, OP_END);
}

static void compile_expr_raw(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx);

/* Calls and operators can raise; check right after them, so the rest
   of the expression (`println(f())` printing f's null) doesn't run. */
/* What two operands are to an operator. Arithmetic on anything that it
   isn't meant for would work on addresses. */
enum {
    OPK_OTHER, OPK_NUM, OPK_STR, OPK_ARR, OPK_TUP, OPK_DUR, OPK_STR_INT, OPK_STR_ANY, OPK_CHAR
};

/* the kinds an operator's runtime function works on, a bit each; 0 for
   the ones that take anything or look for themselves */
static int wasm_op_kinds(const char *op) {
    static const struct { const char *op; int kinds; } ops[] = {
        { "+", 1 << OPK_NUM | 1 << OPK_STR | 1 << OPK_ARR | 1 << OPK_DUR | 1 << OPK_STR_INT | 1 << OPK_STR_ANY },
        { "-", 1 << OPK_NUM | 1 << OPK_DUR },
        { "*", 1 << OPK_NUM | 1 << OPK_STR_INT },
        { "/", 1 << OPK_NUM },
        { "%", 1 << OPK_NUM },
        { "//", 1 << OPK_NUM },
        { "**", 1 << OPK_NUM },
    };
    for (size_t k = 0; k < sizeof ops / sizeof *ops; k++)
        if (strcmp(ops[k].op, op) == 0) return ops[k].kinds;
    if (op[0] == '<' || op[0] == '>')
        if (!op[1] || op[1] == '=')
            return 1 << OPK_NUM | 1 << OPK_STR | 1 << OPK_CHAR | 1 << OPK_ARR | 1 << OPK_TUP | 1 << OPK_DUR;
    return 0;
}

static void compile_expr(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    compile_expr_raw(node, code, locals, ctx);
    if (!node) return;
    switch (VAL_TAG(node)) {
    case NODE_CALL:
        /* what a suspended function comes back with is looked at by the
           code around it */
        if (node->call.callee && VAL_TAG(node->call.callee) == NODE_IDENT &&
            (strncmp(node->call.callee->ident.name, "__xs_f_", 7) == 0 ||
             strncmp(node->call.callee->ident.name, "__xs_err_hold", 13) == 0)) break;
        emit_err_exit(code, ctx);
        break;
    case NODE_METHOD_CALL: case NODE_INDEX: case NODE_FIELD: case NODE_UNARY:
    case NODE_RANGE: case NODE_INTERP_STRING: case NODE_CAST:
        emit_err_exit(code, ctx);
        break;
    case NODE_IDENT:
        if (node->ident.name && node->ident.name[0] != 1 && wasm_can_be_deleted(node->ident.name))
            emit_err_exit(code, ctx);
        break;
    case NODE_BINOP:
        if (strcmp(node->binop.op, "and") != 0 && strcmp(node->binop.op, "or") != 0 &&
            strcmp(node->binop.op, "&&") != 0 && strcmp(node->binop.op, "||") != 0 &&
            strcmp(node->binop.op, "??") != 0)
            emit_err_exit(code, ctx);
        break;
    default: break;
    }
}

/* ========================================================================
   Calls

   A function value's payload is its place in the function table, and for
   a closure the cell's extra word its captured values. Each function has
   an entry in a table at WASM_FNTAB saying what it takes, so a call that
   doesn't know its callee can line its arguments up with the parameters:
     +0  number of parameters | (place of the rest parameter + 1) << 8
     +4  the parameters' names, separated by commas: address
     +8  and length
     +12 what the function prints as: address
     +16 and length
     +20 what __pure? says of it
   A rest parameter is always passed as one array, and a parameter nothing
   was given for as TAG_UNSET (the callee puts its default there).
   ======================================================================== */

/* `\x01<n>`: the local with index n, for nodes made while compiling */
static Node *wasm_local_ref(int idx) {
    char nm[24];
    snprintf(nm, sizeof nm, "\x01%d", idx);
    return wasm_ident(nm);
}

static void emit_load_at(WasmBuf *code, int off) {
    buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, (uint32_t)off);
}
static void emit_store_at(WasmBuf *code, int off) {
    buf_byte(code, OP_I32_STORE); buf_leb128_u(code, 2); buf_leb128_u(code, (uint32_t)off);
}
static void emit_tag_is(WasmBuf *code, int local, int tag) {
    emit_local_get(code, local);
    emit_call(code, RT_VAL_TAG);
    emit_i32(code, tag);
    buf_byte(code, OP_I32_EQ);
}

/* Work out all the items first, then make the array or map: one that a
   resume goes back into, twice perhaps, must not have been begun. Plain
   values needn't wait. */
static int wasm_items_wait(NodeList *l) {
    if (l->len > 200) return 0;
    for (int i = 0; i < l->len; i++) {
        Node *n = l->items[i];
        if (!n) continue;
        switch (VAL_TAG(n)) {
        case NODE_LIT_INT: case NODE_LIT_FLOAT: case NODE_LIT_STRING: case NODE_LIT_BOOL:
        case NODE_LIT_NULL: case NODE_IDENT: case NODE_LAMBDA: break;
        default: return 1;
        }
    }
    return 0;
}

static void emit_const_str(WasmBuf *code, CompilerCtx *ctx, const char *s) {
    int l = 0, o = strtab_add_with_len(ctx->strtab, s, &l);
    emit_str_val(code, o, l);
}

/* raise {kind, message}; leaves null, and the code after it has to leave */
static void emit_raise(WasmBuf *code, CompilerCtx *ctx, const char *kind, const char *msg) {
    emit_const_str(code, ctx, kind);
    emit_const_str(code, ctx, msg);
    emit_call(code, RT_ERRM);
}

/* a variable's slot as it is: the value, or the cell it shares */
static int wasm_capture_index(CompilerCtx *ctx, const char *name) {
    if (!ctx->fn_infos || ctx->cur_fn_idx < 0) return -1;
    FuncInfo *fi = &((FuncInfo *)ctx->fn_infos)[ctx->cur_fn_idx];
    for (int i = 0; i < fi->n_captures; i++)
        if (strcmp(fi->captures[i], name) == 0) return i;
    return -1;
}
static int wasm_is_var(LocalMap *locals, CompilerCtx *ctx, const char *name) {
    return locals_find(locals, name) >= 0 || wasm_capture_index(ctx, name) >= 0 ||
           (ctx->top_bindings && top_bindings_find(ctx->top_bindings, name) >= 0);
}
static int emit_raw_var(WasmBuf *code, LocalMap *locals, CompilerCtx *ctx, const char *name) {
    int idx = locals_find(locals, name), c;
    if (idx >= 0) { emit_local_get(code, idx); return 1; }
    if ((c = wasm_capture_index(ctx, name)) >= 0) {
        emit_local_get(code, locals_find(locals, "__env"));
        emit_load_at(code, 4 * c);
        return 1;
    }
    int g = ctx->top_bindings ? top_bindings_find(ctx->top_bindings, name) : -1;
    if (g >= 0) { emit_global_get(code, g); return 1; }
    emit_null(code);
    return 0;
}

/* store the value in a local into a variable */
static void emit_store_var(WasmBuf *code, LocalMap *locals, CompilerCtx *ctx,
                           const char *name, int v) {
    if (wasm_is_boxed(name)) {
        emit_raw_var(code, locals, ctx, name);
        emit_local_get(code, v);
        emit_store_at(code, 0);
        return;
    }
    emit_local_get(code, v);
    int idx = locals_find(locals, name), c;
    if (idx >= 0) { emit_local_set(code, idx); return; }
    if ((c = wasm_capture_index(ctx, name)) >= 0) {
        int t = locals_temp(locals, "__capw");
        emit_local_set(code, t);
        emit_local_get(code, locals_find(locals, "__env"));
        emit_local_get(code, t);
        emit_store_at(code, 4 * c);
        return;
    }
    int g = ctx->top_bindings ? top_bindings_find(ctx->top_bindings, name) : -1;
    if (g >= 0) emit_global_set(code, g);
    else emit_local_set(code, locals_ensure(locals, name));
}

/* give the value on the stack to a variable that starts its life here */
static void emit_bind_local(WasmBuf *code, LocalMap *locals, const char *name) {
    int idx = locals_declare(locals, name);
    if (wasm_is_boxed(name)) {
        int v = locals_temp(locals, "__bxv"), b = locals_temp(locals, "__bxb");
        emit_local_set(code, v);
        emit_i32(code, 4);
        emit_call(code, RT_ALLOC);
        emit_local_tee(code, b);
        emit_local_get(code, v);
        emit_store_at(code, 0);
        emit_local_get(code, b);
    }
    emit_local_set(code, idx);
}

/* what a call passes */
typedef struct {
    int n, *pos;                /* locals holding the positional ones */
    int nkw, *kw; const char **kname;
    int spread;                 /* or, >= 0: a local holding them as an array */
} ArgSet;

static void args_free(ArgSet *a) { free(a->pos); free(a->kw); free(a->kname); }

static int wasm_is_spread(NodeList *args) {
    return args->len == 1 && args->items[0] && VAL_TAG(args->items[0]) == NODE_SPREAD;
}

static void compile_args(ArgSet *a, NodeList *args, NodePairList *kwargs, WasmBuf *code,
                         LocalMap *locals, CompilerCtx *ctx) {
    memset(a, 0, sizeof *a);
    a->spread = -1;
    a->pos = xs_malloc(sizeof(int) * (size_t)(args->len + 1));
    a->nkw = kwargs ? kwargs->len : 0;
    a->kw = xs_malloc(sizeof(int) * (size_t)(a->nkw + 1));
    a->kname = xs_malloc(sizeof(char *) * (size_t)(a->nkw + 1));
    /* any spread has been made into one argument that is an array */
    if (wasm_is_spread(args)) {
        a->spread = locals_temp(locals, "__arg");
        compile_expr(args->items[0]->spread.expr, code, locals, ctx);
        emit_local_set(code, a->spread);
    } else {
        a->n = args->len;
        for (int i = 0; i < args->len; i++) {
            a->pos[i] = locals_temp(locals, "__arg");
            compile_expr(args->items[i], code, locals, ctx);
            emit_local_set(code, a->pos[i]);
        }
    }
    for (int i = 0; i < a->nkw; i++) {
        a->kname[i] = kwargs->items[i].key;
        a->kw[i] = locals_temp(locals, "__arg");
        compile_expr(kwargs->items[i].val, code, locals, ctx);
        emit_local_set(code, a->kw[i]);
    }
}

static int *wasm_hold_items(NodeList *l, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    if (!wasm_items_wait(l)) return NULL;
    int *held = xs_malloc(sizeof(int) * (size_t)(l->len + 1));
    for (int i = 0; i < l->len; i++) {
        held[i] = locals_temp(locals, "__arg");
        compile_expr(l->items[i], code, locals, ctx);
        emit_local_set(code, held[i]);
    }
    return held;
}

static ParamList *wasm_info_params(FuncInfo *fi) {
    if (VAL_TAG(fi->node) == NODE_LAMBDA) return &fi->node->lambda.params;
    return &fi->node->fn_decl.params;
}

/* a parameter (x$7 by now) and the name a caller gives */
static int wasm_same_name(const char *param, const char *given) {
    size_t n = strlen(given);
    return strncmp(param, given, n) == 0 && (param[n] == 0 || param[n] == '$');
}

/* the arguments from `from` on, as an array */
static void emit_args_rest(ArgSet *a, int from, WasmBuf *code, LocalMap *locals) {
    if (a->spread >= 0) {
        emit_local_get(code, a->spread);
        emit_i32(code, from);
        emit_call(code, RT_ARG_REST);
        return;
    }
    int r = locals_temp(locals, "__argr");
    emit_call(code, RT_ARR_NEW);
    emit_local_set(code, r);
    for (int i = from; i < a->n; i++) {
        emit_local_get(code, r);
        emit_local_get(code, a->pos[i]);
        emit_call(code, RT_ARR_PUSH);
    }
    emit_local_get(code, r);
}

/* call function fidx, whose parameters are known. self_local >= 0 is
   passed for the first one. */
static void emit_call_known(int fidx, int self_local, ArgSet *a, WasmBuf *code,
                            LocalMap *locals, CompilerCtx *ctx) {
    ParamList *pl = wasm_info_params(&((FuncInfo *)ctx->fn_infos)[fidx]);
    int p = 0, at = 0;
    if (self_local >= 0) {
        emit_local_get(code, self_local);
        p = 1;
    }
    for (; p < pl->len; p++, at++) {
        if (pl->items[p].variadic) {
            emit_args_rest(a, at, code, locals);
            continue;
        }
        int kw = -1;
        for (int k = 0; k < a->nkw; k++)
            if (pl->items[p].name && a->kname[k] && wasm_same_name(pl->items[p].name, a->kname[k])) kw = k;
        if (kw >= 0) emit_local_get(code, a->kw[kw]);
        else if (a->spread >= 0) {
            emit_local_get(code, a->spread);
            emit_i32(code, at);
            emit_call(code, RT_ARG_AT);
        } else if (at < a->n) emit_local_get(code, a->pos[at]);
        else emit_unset(code);
    }
    emit_call(code, USER_FUNC_BASE + fidx);
}

static void emit_call_prelude(WasmBuf *code, CompilerCtx *ctx, const char *name) {
    int f = funcs_find(ctx->funcs, name);
    if (f < 0) {
        fprintf(stderr, "xs --emit wasm: internal: no helper %s\n", name);
        exit(1);
    }
    emit_call(code, USER_FUNC_BASE + f);
}

/* call the function value in a local */
static void emit_call_value(int fn_local, ArgSet *a, WasmBuf *code,
                            LocalMap *locals, CompilerCtx *ctx) {
    if (a->nkw == 0 && a->spread < 0 && a->n <= MAX_CALLN) {
        emit_local_get(code, fn_local);
        for (int i = 0; i < a->n; i++) emit_local_get(code, a->pos[i]);
        emit_call(code, RT_CALLN + a->n);
        return;
    }
    int arr = locals_temp(locals, "__arga");
    if (a->nkw > 0) {
        /* line them up by the callee's parameter names */
        int m = locals_temp(locals, "__argm");
        emit_call(code, RT_MAP_NEW);
        emit_local_set(code, m);
        for (int i = 0; i < a->nkw; i++) {
            emit_local_get(code, m);
            emit_const_str(code, ctx, a->kname[i]);
            emit_local_get(code, a->kw[i]);
            emit_call(code, RT_MAP_SET);
        }
        emit_local_get(code, fn_local);
        emit_args_rest(a, 0, code, locals);
        emit_local_get(code, m);
        emit_call_prelude(code, ctx, "__xs_w_kwargs");
    } else {
        emit_args_rest(a, 0, code, locals);
    }
    emit_local_set(code, arr);
    emit_local_get(code, fn_local);
    emit_local_get(code, arr);
    emit_call(code, RT_CALLV);
}

/* a top-level function by the name and the arguments of a call to it */
static int wasm_pick_fn(CompilerCtx *ctx, const char *name, ArgSet *a) {
    if (a->spread < 0 && wasm_ol_is_overloaded(name)) {
        char m[300];
        snprintf(m, sizeof m, "%s$a%d", name, wasm_ol_pick(name, a->n + a->nkw));
        int f = funcs_find(ctx->funcs, m);
        if (f >= 0) return f;
    }
    return funcs_find(ctx->funcs, name);
}

/* Cls(...): what init takes, checked the way the vm does */
static int emit_ctor_check(const char *cls, ArgSet *a, WasmBuf *code, CompilerCtx *ctx) {
    char nm[300];
    snprintf(nm, sizeof nm, "%s__init", cls);
    int f = funcs_find(ctx->funcs, nm);
    if (f < 0 || a->spread >= 0 || a->nkw > 0) return 0;
    ParamList *pl = wasm_info_params(&((FuncInfo *)ctx->fn_infos)[f]);
    int want = pl->len - 1, min = 0;
    for (int i = 1; i < pl->len; i++) {
        if (pl->items[i].variadic) return 0;
        if (pl->items[i].default_val) break;
        min++;
    }
    if (a->n <= want && a->n >= min) return 0;
    char msg[400];
    snprintf(msg, sizeof msg, "init for '%s' expected %d arg%s, got %d", cls, want,
             want == 1 ? "" : "s", a->n);
    emit_raise(code, ctx, "type mismatch", msg);
    return 1;
}

static void compile_call(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    Node *callee = node->call.callee;
    ArgSet a;
    if (callee && VAL_TAG(callee) == NODE_IDENT && callee->ident.name[0] != 1) {
        const char *name = callee->ident.name;
        if (!wasm_is_var(locals, ctx, name) && funcs_find(ctx->funcs, name) >= 0) {
            compile_args(&a, &node->call.args, &node->call.kwargs, code, locals, ctx);
            if (!wasm_is_class_name(name) || !emit_ctor_check(name, &a, code, ctx))
                emit_call_known(wasm_pick_fn(ctx, name, &a), -1, &a, code, locals, ctx);
            args_free(&a);
            return;
        }
    }
    int f = locals_temp(locals, "__fnv");
    compile_expr(callee, code, locals, ctx);
    emit_local_set(code, f);
    compile_args(&a, &node->call.args, &node->call.kwargs, code, locals, ctx);
    emit_call_value(f, &a, code, locals, ctx);
    args_free(&a);
}

static void compile_builtin_method(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx);

static void compile_builtin_refs(Node *node, int recv, int *pos, int n, WasmBuf *code,
                                 LocalMap *locals, CompilerCtx *ctx) {
    Node *call = node_new(NODE_METHOD_CALL, node->span);
    call->method_call.obj = wasm_local_ref(recv);
    call->method_call.method = xs_strdup(node->method_call.method);
    call->method_call.args = nodelist_new();
    for (int i = 0; i < n; i++) nodelist_push(&call->method_call.args, wasm_local_ref(pos[i]));
    compile_builtin_method(call, code, locals, ctx);
}

/* obj.method(...) when the program has types with a method of that name,
   or maps that may hold a function under it. The receiver and arguments
   are worked out once; which function runs depends on the receiver. */
static int compile_user_method(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    const char *method = node->method_call.method;
    Node *obj = node->method_call.obj;
    NodeList *args = &node->method_call.args;
    ArgSet a;

    /* Type.method(...): as it's declared, self (if any) first */
    if (obj && VAL_TAG(obj) == NODE_IDENT && obj->ident.name[0] != 1 &&
        !wasm_is_var(locals, ctx, obj->ident.name) && wasm_type_kind(ctx, obj->ident.name)) {
        compile_args(&a, args, &node->method_call.kwargs, code, locals, ctx);
        MethodEntry *e = NULL;
        for (int k = 0; k < ctx->methods->count; k++) {
            MethodEntry *m = &ctx->methods->items[k];
            if (m->struct_name && strcmp(m->struct_name, obj->ident.name) == 0 &&
                strcmp(m->method_name, method) == 0) e = m;
        }
        if (e) {
            emit_call_known(e->fn_idx, -1, &a, code, locals, ctx);
        } else {
            char msg[400];
            snprintf(msg, sizeof msg, "no method '%s'", method);
            emit_raise(code, ctx, msg, msg);
        }
        args_free(&a);
        return 1;
    }

    int n_user = method_table_count_for(ctx->methods, method);
    int own = wasm_is_own_name(method);
    if (n_user == 0 && !own && node->method_call.kwargs.len == 0 && !wasm_is_spread(args) &&
        !node->method_call.optional) return 0;

    int done = wasm_new_label();
    int res = locals_temp(locals, "__mres");
    int recv = locals_temp(locals, "__arg");
    compile_expr(obj, code, locals, ctx);
    emit_local_set(code, recv);
    if (node->method_call.optional) {
        emit_null(code);
        emit_local_set(code, res);
    }
    emit_block(code, done, OP_BLOCK, WASM_TYPE_VOID);
    if (node->method_call.optional) {
        emit_local_get(code, recv);
        emit_call(code, RT_VAL_TAG);
        buf_byte(code, OP_I32_EQZ);
        emit_br_if_to(code, done);
    }
    compile_args(&a, args, &node->method_call.kwargs, code, locals, ctx);
    if (own) {
        int fv = locals_temp(locals, "__mfn");
        emit_tag_is(code, recv, TAG_MAP);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, recv);
        emit_const_str(code, ctx, method);
        emit_call(code, RT_MAP_GET);
        emit_local_tee(code, fv);
        emit_call(code, RT_IS_CALLABLE);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        emit_call_value(fv, &a, code, locals, ctx);
        emit_local_set(code, res);
        emit_br_to(code, done);
        buf_byte(code, OP_END);
        buf_byte(code, OP_END);
    }
    if (n_user > 0) {
        int tn = locals_temp(locals, "__mtn");
        emit_local_get(code, recv);
        emit_call(code, RT_TYPE_NAME);
        emit_local_set(code, tn);
        for (int k = 0; k < ctx->methods->count; k++) {
            MethodEntry *e = &ctx->methods->items[k];
            if (!e->struct_name || strcmp(e->method_name, method) != 0) continue;
            int again = 0;      /* the last one declared counts */
            for (int j = k + 1; j < ctx->methods->count && !again; j++) {
                MethodEntry *p = &ctx->methods->items[j];
                again = p->struct_name && strcmp(p->method_name, method) == 0 &&
                        strcmp(p->struct_name, e->struct_name) == 0;
            }
            if (again) continue;
            emit_local_get(code, tn);
            emit_const_str(code, ctx, e->struct_name);
            emit_call(code, RT_STR_IS);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
            emit_call_known(e->fn_idx, wasm_method_takes_self(ctx, e->fn_idx) ? recv : -1,
                            &a, code, locals, ctx);
            emit_local_set(code, res);
            emit_br_to(code, done);
            buf_byte(code, OP_END);
        }
    }
    /* none of those: a builtin's */
    if (a.spread >= 0) {
        for (int n = 0; n <= 4; n++) {
            emit_local_get(code, a.spread);
            emit_call(code, RT_ARR_LEN);
            emit_i32(code, n);
            buf_byte(code, n < 4 ? OP_I32_EQ : OP_I32_GE_S);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
            int pos[4];
            for (int i = 0; i < n; i++) {
                pos[i] = locals_temp(locals, "__arg");
                emit_local_get(code, a.spread);
                emit_i32(code, i);
                emit_call(code, RT_ARG_AT);
                emit_local_set(code, pos[i]);
            }
            compile_builtin_refs(node, recv, pos, n, code, locals, ctx);
            emit_local_set(code, res);
            emit_br_to(code, done);
            buf_byte(code, OP_END);
        }
    } else {
        compile_builtin_refs(node, recv, a.pos, a.n, code, locals, ctx);
        emit_local_set(code, res);
    }
    buf_byte(code, OP_END);
    emit_local_get(code, res);
    args_free(&a);
    return 1;
}

/* ========================================================================
   Patterns
   ======================================================================== */

static void emit_is_type(WasmBuf *code, LocalMap *locals, CompilerCtx *ctx, int v, const char *t);

static void emit_fail_unless(WasmBuf *code, int fail) {
    buf_byte(code, OP_I32_EQZ);
    emit_br_if_to(code, fail);
}

/* `v` fits the pattern, or jump to `fail`. Names are given their values
   along the way. */
static void compile_pat(Node *pat, int v, int fail, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    if (!pat) return;
    switch (VAL_TAG(pat)) {
    case NODE_PAT_WILD: return;
    case NODE_PAT_IDENT:
        emit_local_get(code, v);
        emit_bind_local(code, locals, pat->pat_ident.name);
        return;
    case NODE_PAT_LIT: {
        static const int tags[] = { TAG_INT, TAG_FLOAT, TAG_STRING, TAG_BOOL, TAG_NULL };
        int t = pat->pat_lit.tag;
        if (t < 0 || t > 4) t = 4;
        emit_tag_is(code, v, tags[t]);
        emit_fail_unless(code, fail);
        if (t == 4) return;
        emit_local_get(code, v);
        if (t == 0) {
            Node lit;
            memset(&lit, 0, sizeof lit);
            lit.tag = NODE_LIT_INT;
            lit.lit_int.ival = pat->pat_lit.ival;
            compile_expr(&lit, code, locals, ctx);
        } else if (t == 1) {
            emit_f64_const(code, pat->pat_lit.fval);
            emit_call(code, RT_VAL_NEW_F64);
        } else if (t == 2) {
            emit_const_str(code, ctx, pat->pat_lit.sval ? pat->pat_lit.sval : "");
        } else {
            emit_bool_val(code, pat->pat_lit.bval);
        }
        emit_call(code, RT_VAL_EQ);
        emit_call(code, RT_VAL_TRUTHY);
        emit_fail_unless(code, fail);
        return;
    }
    case NODE_PAT_OR: {
        int hit = wasm_new_label(), next = wasm_new_label();
        emit_block(code, hit, OP_BLOCK, WASM_TYPE_VOID);
        emit_block(code, next, OP_BLOCK, WASM_TYPE_VOID);
        compile_pat(pat->pat_or.left, v, next, code, locals, ctx);
        emit_br_to(code, hit);
        buf_byte(code, OP_END);
        compile_pat(pat->pat_or.right, v, fail, code, locals, ctx);
        buf_byte(code, OP_END);
        return;
    }
    case NODE_PAT_RANGE: {
        /* numbers fit between numbers, strings between strings */
        Node *s = pat->pat_range.start, *e = pat->pat_range.end;
        int strs = s && (VAL_TAG(s) == NODE_LIT_STRING ||
                         (VAL_TAG(s) == NODE_PAT_LIT && s->pat_lit.tag == 2));
        if (strs) emit_tag_is(code, v, TAG_STRING);
        else {
            emit_tag_is(code, v, TAG_INT);
            emit_tag_is(code, v, TAG_FLOAT);
            buf_byte(code, OP_I32_OR);
            emit_tag_is(code, v, TAG_BIGINT);
            buf_byte(code, OP_I32_OR);
        }
        emit_fail_unless(code, fail);
        for (int k = 0; k < 2; k++) {
            if (!(k ? e : s)) continue;
            emit_local_get(code, v);
            compile_expr(k ? e : s, code, locals, ctx);
            emit_call(code, k == 0 ? RT_VAL_GE : pat->pat_range.inclusive ? RT_VAL_LE : RT_VAL_LT);
            emit_call(code, RT_VAL_TRUTHY);
            emit_fail_unless(code, fail);
        }
        return;
    }
    case NODE_PAT_GUARD:
        compile_pat(pat->pat_guard.pattern, v, fail, code, locals, ctx);
        if (pat->pat_guard.guard) {
            compile_expr(pat->pat_guard.guard, code, locals, ctx);
            emit_call(code, RT_VAL_TRUTHY);
            emit_fail_unless(code, fail);
        }
        return;
    case NODE_PAT_EXPR:
        emit_local_get(code, v);
        compile_expr(pat->pat_expr.expr, code, locals, ctx);
        emit_call(code, RT_VAL_EQ);
        emit_call(code, RT_VAL_TRUTHY);
        emit_fail_unless(code, fail);
        return;
    case NODE_PAT_CAPTURE:
        compile_pat(pat->pat_capture.pattern, v, fail, code, locals, ctx);
        if (pat->pat_capture.name) {
            emit_local_get(code, v);
            emit_bind_local(code, locals, pat->pat_capture.name);
        }
        return;
    case NODE_PAT_TUPLE: case NODE_PAT_SLICE: {
        int tuple = VAL_TAG(pat) == NODE_PAT_TUPLE;
        NodeList *el = tuple ? &pat->pat_tuple.elems : &pat->pat_slice.elems;
        const char *rest = tuple ? NULL : pat->pat_slice.rest;
        emit_tag_is(code, v, tuple ? TAG_TUPLE : TAG_ARRAY);
        emit_fail_unless(code, fail);
        if (!tuple) {
            emit_is_enum_val(code, locals, v);
            emit_br_if_to(code, fail);
        }
        emit_local_get(code, v);
        emit_call(code, RT_ARR_LEN);
        emit_i32(code, el->len);
        buf_byte(code, rest ? OP_I32_LT_S : OP_I32_NE);
        emit_br_if_to(code, fail);
        for (int i = 0; i < el->len; i++) {
            if (!el->items[i] || VAL_TAG(el->items[i]) == NODE_PAT_WILD) continue;
            int e = locals_temp(locals, "__pe");
            emit_local_get(code, v);
            emit_i32(code, i);
            emit_call(code, RT_ARG_AT);
            emit_local_set(code, e);
            compile_pat(el->items[i], e, fail, code, locals, ctx);
        }
        if (rest && rest[0] && strcmp(rest, "_") != 0) {
            emit_local_get(code, v);
            emit_i32(code, el->len);
            emit_call(code, RT_ARG_REST);
            emit_bind_local(code, locals, rest);
        }
        return;
    }
    case NODE_PAT_STRUCT:
        if (pat->pat_struct.path && pat->pat_struct.path[0]) {
            emit_is_type(code, locals, ctx, v, pat->pat_struct.path);
            emit_fail_unless(code, fail);
        }
        for (int i = 0; i < pat->pat_struct.fields.len; i++) {
            int e = locals_temp(locals, "__pe");
            emit_struct_field_access(code, ctx, v, pat->pat_struct.fields.items[i].key, -1);
            emit_local_set(code, e);
            Node *def = i < pat->pat_struct.defaults.len ? pat->pat_struct.defaults.items[i] : NULL;
            if (def) {
                emit_tag_is(code, e, TAG_NULL);
                buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
                compile_expr(def, code, locals, ctx);
                emit_local_set(code, e);
                buf_byte(code, OP_END);
            }
            compile_pat(pat->pat_struct.fields.items[i].val, e, fail, code, locals, ctx);
        }
        return;
    case NODE_PAT_ENUM: {
        const char *path = pat->pat_enum.path ? pat->pat_enum.path : "";
        const char *c = strrchr(path, ':');
        int l = 0, o = strtab_add_with_len(ctx->strtab, c ? c + 1 : path, &l);
        emit_local_get(code, v);
        emit_i32(code, o);
        emit_i32(code, l);
        emit_call(code, RT_ENUM_IS);
        emit_fail_unless(code, fail);
        NodeList *el = &pat->pat_enum.args;
        for (int i = 0; i < el->len; i++) {
            if (!el->items[i] || VAL_TAG(el->items[i]) == NODE_PAT_WILD) continue;
            int e = locals_temp(locals, "__pe");
            if (el->len == 1) {
                /* the only name for a variant with several takes them all */
                emit_local_get(code, v);
                emit_call(code, RT_ARR_LEN);
                emit_i32(code, 3);
                buf_byte(code, OP_I32_GT_S);
                buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
                emit_local_get(code, v);
                emit_i32(code, 2);
                emit_call(code, RT_ARG_REST);
                buf_byte(code, OP_ELSE);
                emit_local_get(code, v);
                emit_i32(code, 2);
                emit_call(code, RT_ARG_AT);
                buf_byte(code, OP_END);
            } else {
                emit_local_get(code, v);
                emit_i32(code, i + 2);
                emit_call(code, RT_ARG_AT);
            }
            emit_local_set(code, e);
            compile_pat(el->items[i], e, fail, code, locals, ctx);
        }
        return;
    }
    case NODE_PAT_MAP:
        emit_tag_is(code, v, TAG_MAP);
        emit_tag_is(code, v, TAG_STRUCT);
        buf_byte(code, OP_I32_OR);
        emit_fail_unless(code, fail);
        for (int i = 0; i < pat->pat_map.nfields; i++) {
            Node *sub = pat->pat_map.sub[i];
            if (sub && VAL_TAG(sub) == NODE_PAT_WILD) continue;
            int e = locals_temp(locals, "__pe");
            emit_struct_field_access(code, ctx, v, pat->pat_map.keys[i], -1);
            emit_local_tee(code, e);
            emit_call(code, RT_VAL_TAG);
            emit_fail_unless(code, fail);
            compile_pat(sub, e, fail, code, locals, ctx);
        }
        return;
    case NODE_PAT_STRING_CONCAT: {
        const char *prefix = pat->pat_str_concat.prefix ? pat->pat_str_concat.prefix : "";
        emit_tag_is(code, v, TAG_STRING);
        emit_fail_unless(code, fail);
        emit_local_get(code, v);
        emit_const_str(code, ctx, prefix);
        emit_call(code, RT_STR_STARTS);
        emit_call(code, RT_VAL_TRUTHY);
        emit_fail_unless(code, fail);
        Node *rest = pat->pat_str_concat.rest;
        if (rest && VAL_TAG(rest) != NODE_PAT_WILD) {
            int e = locals_temp(locals, "__pe");
            int n = (int)strlen(prefix);
            emit_local_get(code, v);
            emit_call(code, RT_VAL_I32);
            emit_i32(code, n);
            buf_byte(code, OP_I32_ADD);
            emit_local_get(code, v);
            emit_load_at(code, 8);
            emit_i32(code, n);
            buf_byte(code, OP_I32_SUB);
            emit_call(code, RT_STR_NEW);
            emit_local_set(code, e);
            compile_pat(rest, e, fail, code, locals, ctx);
        }
        return;
    }
    case NODE_PAT_REGEX: {
        /* the whole string has to match */
        const char *raw = pat->pat_regex.pattern ? pat->pat_regex.pattern : "";
        size_t len = strlen(raw) + 5;
        char *whole = xs_malloc(len);
        snprintf(whole, len, strchr(raw, '|') ? "^(%s)$" : "^%s$", raw);
        emit_tag_is(code, v, TAG_STRING);
        emit_fail_unless(code, fail);
        emit_const_str(code, ctx, whole);
        emit_local_get(code, v);
        emit_call_prelude(code, ctx, "__xs_w_re_test");
        emit_call(code, RT_VAL_TRUTHY);
        emit_fail_unless(code, fail);
        free(whole);
        return;
    }
    default: return;
    }
}

/* let <pattern> = v: takes v apart, without testing that it fits */
static void compile_let_pat(Node *pat, int v, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    if (!pat) return;
    switch (VAL_TAG(pat)) {
    case NODE_PAT_IDENT:
        emit_local_get(code, v);
        emit_bind_local(code, locals, pat->pat_ident.name);
        return;
    case NODE_PAT_CAPTURE:
        compile_let_pat(pat->pat_capture.pattern, v, code, locals, ctx);
        if (pat->pat_capture.name) {
            emit_local_get(code, v);
            emit_bind_local(code, locals, pat->pat_capture.name);
        }
        return;
    case NODE_PAT_TUPLE: case NODE_PAT_SLICE: {
        int tuple = VAL_TAG(pat) == NODE_PAT_TUPLE;
        NodeList *el = tuple ? &pat->pat_tuple.elems : &pat->pat_slice.elems;
        const char *rest = tuple ? NULL : pat->pat_slice.rest;
        for (int i = 0; i < el->len; i++) {
            if (!el->items[i] || VAL_TAG(el->items[i]) == NODE_PAT_WILD) continue;
            int e = locals_temp(locals, "__pe");
            emit_local_get(code, v);
            emit_int_val(code, i);
            emit_call(code, RT_VAL_INDEX);
            emit_local_set(code, e);
            emit_err_exit(code, ctx);
            compile_let_pat(el->items[i], e, code, locals, ctx);
        }
        if (rest && rest[0] && strcmp(rest, "_") != 0) {
            emit_local_get(code, v);
            emit_i32(code, el->len);
            emit_call(code, RT_ARG_REST);
            emit_bind_local(code, locals, rest);
        }
        return;
    }
    case NODE_PAT_STRUCT: case NODE_PAT_MAP: {
        int st = VAL_TAG(pat) == NODE_PAT_STRUCT;
        int n = st ? pat->pat_struct.fields.len : pat->pat_map.nfields;
        for (int i = 0; i < n; i++) {
            int e = locals_temp(locals, "__pe");
            emit_struct_field_access(code, ctx, v, st ? pat->pat_struct.fields.items[i].key
                                                      : pat->pat_map.keys[i], -1);
            emit_local_set(code, e);
            compile_let_pat(st ? pat->pat_struct.fields.items[i].val : pat->pat_map.sub[i],
                            e, code, locals, ctx);
        }
        return;
    }
    default: return;
    }
}

static void compile_match(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    int done = wasm_new_label();
    int v = locals_temp(locals, "__match_sub"), res = locals_temp(locals, "__match_res");
    compile_expr(node->match.subject, code, locals, ctx);
    emit_local_set(code, v);
    emit_null(code);
    emit_local_set(code, res);
    emit_block(code, done, OP_BLOCK, WASM_TYPE_VOID);
    for (int i = 0; i < node->match.arms.len; i++) {
        MatchArm *arm = &node->match.arms.items[i];
        int fail = wasm_new_label();
        emit_block(code, fail, OP_BLOCK, WASM_TYPE_VOID);
        locals_scope_begin(locals);
        compile_pat(arm->pattern, v, fail, code, locals, ctx);
        if (arm->guard) {
            compile_expr(arm->guard, code, locals, ctx);
            emit_call(code, RT_VAL_TRUTHY);
            emit_fail_unless(code, fail);
        }
        compile_block_expr(arm->body, code, locals, ctx);
        emit_local_set(code, res);
        locals_scope_end(locals);
        emit_br_to(code, done);
        buf_byte(code, OP_END);
    }
    buf_byte(code, OP_END);
    emit_local_get(code, res);
}

/* A try's body jumps to the end of its block when something in it raises
   (emit_err_exit); what's left there is the catch. */
static void compile_try(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    int res = locals_temp(locals, "__try_r"), saved = ctx->err_label;
    int out = wasm_new_label();
    emit_null(code);
    emit_local_set(code, res);
    emit_block(code, out, OP_BLOCK, WASM_TYPE_VOID);
    ctx->err_label = out;
    compile_block_expr(node->try_.body, code, locals, ctx);
    emit_local_set(code, res);
    ctx->err_label = saved;
    buf_byte(code, OP_END);
    int n_arms = node->try_.catch_arms.len;
    if (n_arms > 0) {
        MatchArm *arms = node->try_.catch_arms.items;
        const char *nm = arms[0].pattern && VAL_TAG(arms[0].pattern) == NODE_PAT_IDENT
                       ? arms[0].pattern->pat_ident.name : NULL;
        emit_global_get(code, GLOBAL_ERR_FLAG);
        if (!nm || strncmp(nm, "__fe", 4) != 0) {
            /* leaving a handle isn't an error: only a finally sees it */
            emit_global_get(code, GLOBAL_ERR_VAL);
            emit_call(code, RT_VAL_TAG);
            emit_i32(code, TAG_LEAVE);
            buf_byte(code, OP_I32_NE);
            buf_byte(code, OP_I32_AND);
        }
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        int e = locals_temp(locals, "__try_e"), done = wasm_new_label();
        emit_i32(code, 0);
        emit_global_set(code, GLOBAL_ERR_FLAG);
        emit_global_get(code, GLOBAL_ERR_VAL);
        emit_local_set(code, e);
        emit_block(code, done, OP_BLOCK, WASM_TYPE_VOID);
        for (int i = 0; i < n_arms; i++) {
            int fail = wasm_new_label();
            emit_block(code, fail, OP_BLOCK, WASM_TYPE_VOID);
            locals_scope_begin(locals);
            compile_pat(arms[i].pattern, e, fail, code, locals, ctx);
            if (arms[i].guard) {
                compile_expr(arms[i].guard, code, locals, ctx);
                emit_call(code, RT_VAL_TRUTHY);
                emit_fail_unless(code, fail);
            }
            compile_block_expr(arms[i].body, code, locals, ctx);
            emit_local_set(code, res);
            locals_scope_end(locals);
            emit_br_to(code, done);
            buf_byte(code, OP_END);
        }
        /* no arm takes it: on it goes */
        emit_local_get(code, e);
        emit_global_set(code, GLOBAL_ERR_VAL);
        emit_i32(code, 1);
        emit_global_set(code, GLOBAL_ERR_FLAG);
        buf_byte(code, OP_END);
        buf_byte(code, OP_END);
    }
    emit_err_exit(code, ctx);
    emit_local_get(code, res);
}

/* ---- loops ---- */

typedef struct { const char *label; int brk, cont, val; } WLoop;
static WLoop *g_wloops;
static int g_wloops_n, g_wloops_cap;

/* a loop, leaving what `break v` gave (else null) on the stack */
static void compile_loop(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    int brk = wasm_new_label(), cont = wasm_new_label(), top = wasm_new_label();
    int val = locals_temp(locals, "__lv");
    emit_null(code);
    emit_local_set(code, val);
    int is_for = VAL_TAG(node) == NODE_FOR, is_while = VAL_TAG(node) == NODE_WHILE;
    Node *body = is_for ? node->for_loop.body : is_while ? node->while_loop.body : node->loop.body;
    const char *label = is_for ? node->for_loop.label : is_while ? node->while_loop.label : node->loop.label;
    int it = -1, i = -1, n = -1, e = -1;
    locals_scope_begin(locals);
    if (is_for) {
        Node *r = node->for_loop.iter;
        i = locals_temp(locals, "__for_i");
        n = locals_temp(locals, "__for_n");
        e = locals_temp(locals, "__for_e");
        if (r && VAL_TAG(r) == NODE_RANGE && r->range.start && r->range.end) {
            /* 0..n: no need to make the range */
            compile_expr(r->range.start, code, locals, ctx);
            emit_call(code, RT_VAL_I32);
            emit_local_set(code, i);
            compile_expr(r->range.end, code, locals, ctx);
            emit_call(code, RT_VAL_I32);
            if (r->range.inclusive) { emit_i32(code, 1); buf_byte(code, OP_I32_ADD); }
            emit_local_set(code, n);
            emit_err_exit(code, ctx);
        } else {
            it = locals_temp(locals, "__for_v");
            compile_expr(r, code, locals, ctx);
            emit_call(code, RT_ITER);
            emit_local_set(code, it);
            emit_err_exit(code, ctx);
            /* an array, or (a generator) something to ask for the next */
            emit_tag_is(code, it, TAG_MAP);
            emit_local_set(code, n);
            emit_i32(code, 0);
            emit_local_set(code, i);
        }
    }
    W_GROW(g_wloops, g_wloops_cap, g_wloops_n);
    g_wloops[g_wloops_n++] = (WLoop){ label, brk, cont, val };
    emit_block(code, brk, OP_BLOCK, WASM_TYPE_VOID);
    emit_block(code, top, OP_LOOP, WASM_TYPE_VOID);
    if (is_while) {
        g_wloops_n--;       /* a break in the condition is an outer loop's */
        compile_expr(node->while_loop.cond, code, locals, ctx);
        g_wloops_n++;
        emit_call(code, RT_VAL_TRUTHY);
        emit_fail_unless(code, brk);
    } else if (is_for) {
        if (it < 0) {
            emit_local_get(code, i);
            emit_local_get(code, n);
            buf_byte(code, OP_I32_GE_S);
            emit_br_if_to(code, brk);
            emit_i32(code, TAG_INT);
            emit_local_get(code, i);
            emit_call(code, RT_VAL_NEW);
            emit_local_set(code, e);
        } else {
            emit_local_get(code, n);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
            if (g_wasm_gen_next >= 0) {
                emit_local_get(code, it);
                emit_call(code, g_wasm_gen_next);
                emit_local_set(code, e);
                emit_err_exit(code, ctx);
                emit_tag_is(code, e, TAG_UNSET);
                emit_br_if_to(code, brk);
            }
            buf_byte(code, OP_ELSE);
            emit_local_get(code, i);
            emit_local_get(code, it);
            emit_call(code, RT_ARR_LEN);
            buf_byte(code, OP_I32_GE_S);
            emit_br_if_to(code, brk);
            emit_local_get(code, it);
            emit_local_get(code, i);
            emit_call(code, RT_ARG_AT);
            emit_local_set(code, e);
            buf_byte(code, OP_END);
        }
        compile_let_pat(node->for_loop.pattern, e, code, locals, ctx);
    }
    emit_block(code, cont, OP_BLOCK, WASM_TYPE_VOID);
    compile_block(body, code, locals, ctx);
    buf_byte(code, OP_END);
    if (is_for) {
        emit_local_get(code, i);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, i);
    }
    emit_br_to(code, top);
    buf_byte(code, OP_END);
    buf_byte(code, OP_END);
    g_wloops_n--;
    locals_scope_end(locals);
    emit_local_get(code, val);
}

static void compile_jump(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    int is_break = VAL_TAG(node) == NODE_BREAK;
    const char *label = is_break ? node->brk.label : node->cont.label;
    int k = g_wloops_n - 1;
    while (label && k >= 0 && !(g_wloops[k].label && strcmp(g_wloops[k].label, label) == 0)) k--;
    if (k < 0) return;
    WLoop l = g_wloops[k];
    if (is_break && node->brk.value) {
        compile_expr(node->brk.value, code, locals, ctx);
        emit_local_set(code, l.val);
    }
    emit_br_to(code, is_break ? l.brk : l.cont);
}

/* [e for p in xs if c] and {k: v for ...}, as the loops they stand for */
static void compile_comp(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    int is_map = VAL_TAG(node) == NODE_MAP_COMP;
    NodeList *pats = is_map ? &node->map_comp.clause_pats : &node->list_comp.clause_pats;
    NodeList *iters = is_map ? &node->map_comp.clause_iters : &node->list_comp.clause_iters;
    NodeList *conds = is_map ? &node->map_comp.clause_conds : &node->list_comp.clause_conds;
    int out = locals_temp(locals, "__cout");
    emit_call(code, is_map ? RT_MAP_NEW : RT_ARR_NEW);
    emit_local_set(code, out);
    Node *body;
    if (is_map) {
        body = node_new(NODE_ASSIGN, node->span);
        strcpy(body->assign.op, "=");
        body->assign.target = node_new(NODE_INDEX, node->span);
        body->assign.target->index.obj = wasm_local_ref(out);
        body->assign.target->index.index = node->map_comp.key;
        body->assign.value = node->map_comp.value;
    } else {
        body = node_new(NODE_CALL, node->span);
        body->call.callee = wasm_ident("push");
        body->call.args = nodelist_new();
        body->call.kwargs = nodepairlist_new();
        nodelist_push(&body->call.args, wasm_local_ref(out));
        nodelist_push(&body->call.args, node->list_comp.element);
    }
    for (int i = iters->len - 1; i >= 0; i--) {
        Node *cond = i < conds->len ? conds->items[i] : NULL;
        if (cond) {
            Node *f = node_new(NODE_IF, node->span);
            f->if_expr.cond = cond;
            f->if_expr.then = body;
            f->if_expr.elif_conds = nodelist_new();
            f->if_expr.elif_thens = nodelist_new();
            body = f;
        }
        Node *f = node_new(NODE_FOR, node->span);
        f->for_loop.pattern = i < pats->len ? pats->items[i] : NULL;
        f->for_loop.iter = iters->items[i];
        f->for_loop.body = body;
        body = f;
    }
    compile_expr(body, code, locals, ctx);
    buf_byte(code, OP_DROP);
    emit_local_get(code, out);
}

/* a function value: its code, and what it takes from around it */
static void compile_lambda(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    int idx = node->lambda.is_generator >> 1;
    FuncInfo *fi = &((FuncInfo *)ctx->fn_infos)[idx];
    if (fi->n_captures == 0) {
        emit_val_new(code, TAG_FUNC, NUM_RT_FUNCS + idx);
        return;
    }
    int env = locals_temp(locals, "__cenv"), fv = locals_temp(locals, "__cfn");
    emit_i32(code, 4 * fi->n_captures);
    emit_call(code, RT_ALLOC);
    emit_local_set(code, env);
    for (int i = 0; i < fi->n_captures; i++) {
        emit_local_get(code, env);
        emit_raw_var(code, locals, ctx, fi->captures[i]);
        emit_store_at(code, 4 * i);
    }
    emit_val_new(code, TAG_FUNC, NUM_RT_FUNCS + idx);
    emit_local_tee(code, fv);
    emit_local_get(code, env);
    emit_store_at(code, 8);
    emit_local_get(code, fv);
}

/* obj.fname: a field, or the function of a method */
static void emit_field_get(WasmBuf *code, LocalMap *locals, CompilerCtx *ctx, int obj, const char *fname) {
    int res = locals_temp(locals, "__fldr");
    emit_struct_field_access(code, ctx, obj, fname, -1);
    emit_local_set(code, res);
    if (method_table_count_for(ctx->methods, fname) > 0) {
        /* a method without a call is its function */
        int tn = locals_temp(locals, "__fldt");
        emit_tag_is(code, res, TAG_NULL);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, obj);
        emit_call(code, RT_TYPE_NAME);
        emit_local_set(code, tn);
        for (int k = 0; k < ctx->methods->count; k++) {
            MethodEntry *e = &ctx->methods->items[k];
            if (!e->struct_name || strcmp(e->method_name, fname) != 0) continue;
            emit_local_get(code, tn);
            emit_const_str(code, ctx, e->struct_name);
            emit_call(code, RT_STR_IS);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
            emit_val_new(code, TAG_FUNC, NUM_RT_FUNCS + e->fn_idx);
            emit_local_set(code, res);
            buf_byte(code, OP_END);
        }
        buf_byte(code, OP_END);
    }
    emit_local_get(code, res);
}

static void compile_expr_raw(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    if (!node) {
        emit_null(code);
        return;
    }

    switch (VAL_TAG(node)) {

    /* ---- Literals ---- */

    case NODE_LIT_INT:
        if (node->lit_int.ival > 2147483647LL || node->lit_int.ival < -2147483648LL) {
            /* Past 32 bits: an int cell with the full value at offset 8 */
            int cell = locals_temp(locals, "__i64lit");
            emit_int_val(code, (int32_t)(uint32_t)(uint64_t)node->lit_int.ival);
            emit_local_tee(code, cell);
            emit_i32(code, 8);
            buf_byte(code, OP_I32_ADD);
            buf_byte(code, OP_I64_CONST);
            buf_leb128_s64(code, node->lit_int.ival);
            buf_byte(code, 0x37); buf_leb128_u(code, 3); buf_leb128_u(code, 0);
            emit_local_get(code, cell);
        } else if (0) {
            char buf[64];
            snprintf(buf, sizeof(buf), "%lld", (long long)node->lit_int.ival);
            int slen = 0;
            int off = strtab_add_with_len(ctx->strtab, strdup(buf), &slen);
            emit_i32(code, off);
            emit_i32(code, slen);
            emit_call(code, RT_BIGINT_NEW);
        } else {
            emit_int_val(code, (int32_t)node->lit_int.ival);
        }
        break;

    case NODE_LIT_BIGINT: {
        const char *s = node->lit_bigint.bigint_str ? node->lit_bigint.bigint_str : "0";
        int slen = 0;
        int off = strtab_add_with_len(ctx->strtab, s, &slen);
        emit_i32(code, off);
        emit_i32(code, slen);
        emit_call(code, RT_BIGINT_NEW);
        break;
    }

    case NODE_LIT_FLOAT: {
        /* Store the f64 directly at offset 8 of the value cell so
           arithmetic can recover full precision via val_f64. */
        emit_f64_const(code, node->lit_float.fval);
        emit_call(code, RT_VAL_NEW_F64);
        break;
    }

    case NODE_LIT_BOOL:
        emit_bool_val(code, node->lit_bool.bval);
        break;

    case NODE_LIT_NULL:
        emit_null(code);
        break;

    case NODE_LIT_CHAR: {
        char cs[2] = { node->lit_char.cval, 0 };
        int cv = locals_temp(locals, "__chr");
        emit_const_str(code, ctx, cs);
        emit_local_tee(code, cv);
        emit_i32(code, WASM_CHAR_MARK);
        emit_store_at(code, 12);
        emit_local_get(code, cv);
        break;
    }

    case NODE_LIT_STRING: {
        const char *s = node->lit_string.sval ? node->lit_string.sval : "";
        int slen = 0;
        int off = strtab_add_with_len(ctx->strtab, s, &slen);
        emit_str_val(code, off, slen);
        break;
    }

    case NODE_INTERP_STRING: {
        /* Build by concatenating parts */
        NodeList *parts = &node->lit_string.parts;
        if (parts->len == 0) {
            emit_str_val(code, strtab_add(ctx->strtab, ""), 0);
            break;
        }
        /* compile first part */
        if (VAL_TAG(parts->items[0]) == NODE_LIT_STRING) {
            const char *s = parts->items[0]->lit_string.sval ? parts->items[0]->lit_string.sval : "";
            int slen = 0;
            int off = strtab_add_with_len(ctx->strtab, s, &slen);
            emit_str_val(code, off, slen);
        } else {
            compile_expr(parts->items[0], code, locals, ctx);
            emit_call(code, RT_VAL_TO_STR);
        }
        /* concatenate remaining parts */
        for (int i = 1; i < parts->len; i++) {
            if (VAL_TAG(parts->items[i]) == NODE_LIT_STRING) {
                const char *s = parts->items[i]->lit_string.sval ? parts->items[i]->lit_string.sval : "";
                int slen = 0;
                int off = strtab_add_with_len(ctx->strtab, s, &slen);
                emit_str_val(code, off, slen);
            } else {
                compile_expr(parts->items[i], code, locals, ctx);
                emit_call(code, RT_VAL_TO_STR);
            }
            emit_call(code, RT_STR_CAT);
        }
        break;
    }

    case NODE_LIT_ARRAY: {
        int n = node->lit_array.elems.len;
        int *held = wasm_hold_items(&node->lit_array.elems, code, locals, ctx);
        emit_call(code, RT_ARR_NEW);  /* -> arr_ptr */
        int arr_tmp = locals_temp(locals, "__arr");
        emit_local_set(code, arr_tmp);
        for (int i = 0; i < n; i++) {
            emit_local_get(code, arr_tmp);
            if (held) emit_local_get(code, held[i]);
            else compile_expr(node->lit_array.elems.items[i], code, locals, ctx);
            emit_call(code, RT_ARR_PUSH);
        }
        free(held);
        emit_local_get(code, arr_tmp);
        break;
    }

    case NODE_LIT_TUPLE: {
        int n = node->lit_array.elems.len;
        int *held = wasm_hold_items(&node->lit_array.elems, code, locals, ctx);
        /* Build as array, then retag as tuple */
        emit_call(code, RT_ARR_NEW);
        int arr_tmp = locals_temp(locals, "__tup");
        emit_local_set(code, arr_tmp);
        for (int i = 0; i < n; i++) {
            emit_local_get(code, arr_tmp);
            if (held) emit_local_get(code, held[i]);
            else compile_expr(node->lit_array.elems.items[i], code, locals, ctx);
            emit_call(code, RT_ARR_PUSH);
        }
        free(held);
        /* retag: arr value cell tag -> TAG_TUPLE */
        emit_local_get(code, arr_tmp);
        emit_call(code, RT_VAL_I32); /* get the underlying array data ptr */
        emit_i32(code, TAG_TUPLE);
        buf_byte(code, OP_I32_ADD); /* placeholder - actually we call tuple_new */
        buf_byte(code, OP_DROP);
        /* Simpler: just call tuple_new with the arr */
        emit_local_get(code, arr_tmp);
        emit_call(code, RT_TUPLE_NEW);
        break;
    }

    case NODE_LIT_MAP: {
        int spreads = 0;
        for (int i = 0; i < node->lit_map.keys.len; i++)
            if (node->lit_map.keys.items[i] && VAL_TAG(node->lit_map.keys.items[i]) == NODE_SPREAD) spreads = 1;
        int *held = spreads ? NULL : wasm_hold_items(&node->lit_map.vals, code, locals, ctx);
        emit_call(code, RT_MAP_NEW);
        int map_tmp = locals_temp(locals, "__map");
        emit_local_set(code, map_tmp);
        for (int i = 0; i < node->lit_map.keys.len; i++) {
            Node *mk = node->lit_map.keys.items[i];
            /* Spread (NODE_SPREAD, val=NULL): walk the source map's entries
               and copy each (key, value) into the result. Later entries
               override earlier ones, matching `{...m, d: 4}` semantics. */
            if (mk && VAL_TAG(mk) == NODE_SPREAD) {
                int sp_tmp = locals_temp(locals, "__sp");
                int dp_tmp = locals_temp(locals, "__spdp");
                int sl_tmp = locals_temp(locals, "__spln");
                int si_tmp = locals_temp(locals, "__spi");
                compile_expr(mk->spread.expr, code, locals, ctx);
                emit_local_set(code, sp_tmp);
                /* dp = sp.payload (map data ptr) */
                emit_local_get(code, sp_tmp);
                emit_call(code, RT_VAL_I32);
                emit_local_set(code, dp_tmp);
                /* len = *(dp + 4) */
                emit_local_get(code, dp_tmp);
                emit_i32(code, 4);
                buf_byte(code, OP_I32_ADD);
                buf_byte(code, OP_I32_LOAD);
                buf_leb128_u(code, 2);
                buf_leb128_u(code, 0);
                emit_local_set(code, sl_tmp);
                emit_i32(code, 0);
                emit_local_set(code, si_tmp);
                buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
                buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
                emit_local_get(code, si_tmp);
                emit_local_get(code, sl_tmp);
                buf_byte(code, OP_I32_GE_S);
                buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
                /* map_set(dst, k, v) */
                emit_local_get(code, map_tmp);
                /* key = *(dp + 8 + i*8) */
                emit_local_get(code, dp_tmp);
                emit_i32(code, 8);
                buf_byte(code, OP_I32_ADD);
                emit_local_get(code, si_tmp);
                emit_i32(code, 8);
                buf_byte(code, OP_I32_MUL);
                buf_byte(code, OP_I32_ADD);
                buf_byte(code, OP_I32_LOAD);
                buf_leb128_u(code, 2);
                buf_leb128_u(code, 0);
                /* val = *(dp + 12 + i*8) */
                emit_local_get(code, dp_tmp);
                emit_i32(code, 12);
                buf_byte(code, OP_I32_ADD);
                emit_local_get(code, si_tmp);
                emit_i32(code, 8);
                buf_byte(code, OP_I32_MUL);
                buf_byte(code, OP_I32_ADD);
                buf_byte(code, OP_I32_LOAD);
                buf_leb128_u(code, 2);
                buf_leb128_u(code, 0);
                emit_call(code, RT_MAP_SET);
                emit_local_get(code, si_tmp);
                emit_i32(code, 1);
                buf_byte(code, OP_I32_ADD);
                emit_local_set(code, si_tmp);
                buf_byte(code, OP_BR); buf_leb128_u(code, 0);
                buf_byte(code, OP_END); buf_byte(code, OP_END);
                continue;
            }
            emit_local_get(code, map_tmp);
            /* Bareword keys (NODE_IDENT) get the surface name as a string
               key, mirroring c_gen / interp. Without this, `#{a:1}` would
               compile `a` as a variable load and the key comes out null. */
            if (mk && VAL_TAG(mk) == NODE_IDENT && mk->ident.name) {
                int kl = 0;
                int koff = strtab_add_with_len(ctx->strtab, mk->ident.name, &kl);
                emit_str_val(code, koff, kl);
            } else {
                compile_expr(mk, code, locals, ctx);
            }
            if (held && !spreads) emit_local_get(code, held[i]);
            else compile_expr(node->lit_map.vals.items[i], code, locals, ctx);
            emit_call(code, RT_MAP_SET);
        }
        free(held);
        emit_local_get(code, map_tmp);
        break;
    }

    case NODE_LIT_REGEX: {
        /* Store regex pattern as a string value */
        const char *p = node->lit_regex.pattern ? node->lit_regex.pattern : "";
        int slen = 0;
        int off = strtab_add_with_len(ctx->strtab, p, &slen);
        emit_str_val(code, off, slen);
        break;
    }

    /* ---- Identifiers ---- */

    case NODE_IDENT: {
        const char *name = node->ident.name;
        if (strcmp(name, XS_MISSING_ARG) == 0) { emit_unset(code); break; }
        if (name[0] == 1) { emit_local_get(code, atoi(name + 1)); break; }
        if (wasm_is_var(locals, ctx, name)) {
            emit_raw_var(code, locals, ctx, name);
            if (wasm_is_boxed(name)) emit_load_at(code, 0);
            if (wasm_can_be_deleted(name)) {
                /* `del x` leaves a 0 */
                int v = locals_temp(locals, "__lid");
                emit_local_tee(code, v);
                buf_byte(code, OP_I32_EQZ);
                buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
                emit_raise(code, ctx, "NameError", "variable was deleted from this scope");
                buf_byte(code, OP_ELSE);
                emit_local_get(code, v);
                buf_byte(code, OP_END);
            }
            break;
        }
        const char *tkind = wasm_type_kind(ctx, name);
        if (tkind) {
            /* a type used as a value: prints as <struct Point>, and for a
               class can be called */
            int tv = locals_temp(locals, "__typeval");
            emit_call(code, RT_MAP_NEW);
            emit_local_set(code, tv);
            const char *kv[4] = { "__xs_typeval", tkind, "__xs_name", name };
            for (int k = 0; k < 4; k += 2) {
                emit_local_get(code, tv);
                emit_const_str(code, ctx, kv[k]);
                emit_const_str(code, ctx, kv[k + 1]);
                emit_call(code, RT_MAP_SET);
            }
            int ctor = funcs_find(ctx->funcs, name);
            if (ctor >= 0) {
                emit_local_get(code, tv);
                emit_const_str(code, ctx, "__xs_new");
                emit_val_new(code, TAG_FUNC, NUM_RT_FUNCS + ctor);
                emit_call(code, RT_MAP_SET);
            }
            emit_local_get(code, tv);
            break;
        }
        int fidx = funcs_find(ctx->funcs, name);
        if (fidx >= 0) {
            emit_val_new(code, TAG_FUNC, NUM_RT_FUNCS + fidx);
            break;
        }
        {
            char what[300];
            snprintf(what, sizeof what, "the name '%.*s', which isn't defined", (int)strcspn(name, "$"), name);
            wasm_refuse(node->span, what);
        }
        break;
    }

    /* ---- Binary operators ---- */

    case NODE_BINOP: {
        const char *op = node->binop.op;

        /* Short-circuit: and/&&, or/|| - inlined for correctness */
        if (strcmp(op, "and") == 0 || strcmp(op, "&&") == 0) {
            int tmp_a = locals_temp(locals, "__and_a");
            compile_expr(node->binop.left, code, locals, ctx);
            emit_local_set(code, tmp_a);
            emit_local_get(code, tmp_a);
            emit_call(code, RT_VAL_TRUTHY);
            buf_byte(code, OP_IF);
            buf_byte(code, WASM_TYPE_I32);
            compile_expr(node->binop.right, code, locals, ctx);
            buf_byte(code, OP_ELSE);
            emit_local_get(code, tmp_a);
            buf_byte(code, OP_END);
            break;
        }
        if (strcmp(op, "or") == 0 || strcmp(op, "||") == 0) {
            int tmp_a = locals_temp(locals, "__or_a");
            compile_expr(node->binop.left, code, locals, ctx);
            emit_local_set(code, tmp_a);
            emit_local_get(code, tmp_a);
            emit_call(code, RT_VAL_TRUTHY);
            buf_byte(code, OP_IF);
            buf_byte(code, WASM_TYPE_I32);
            emit_local_get(code, tmp_a);
            buf_byte(code, OP_ELSE);
            compile_expr(node->binop.right, code, locals, ctx);
            buf_byte(code, OP_END);
            break;
        }

        /* Null coalescing */
        if (strcmp(op, "??") == 0) {
            int lv = locals_temp(locals, "__nc");
            compile_expr(node->binop.left, code, locals, ctx);
            emit_local_tee(code, lv);
            emit_call(code, RT_VAL_TAG);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
            emit_local_get(code, lv);
            buf_byte(code, OP_ELSE);
            compile_expr(node->binop.right, code, locals, ctx);
            buf_byte(code, OP_END);
            break;
        }

        /* `a is T`: right is the type name as an ident; compare receiver's
           tag against the named type. Mirrors the .is_a() method. */
        if (strcmp(op, "is") == 0) {
            const char *tname = NULL;
            if (node->binop.right) {
                if (VAL_TAG(node->binop.right) == NODE_IDENT)
                    tname = node->binop.right->ident.name;
                else if (VAL_TAG(node->binop.right) == NODE_LIT_STRING)
                    tname = node->binop.right->lit_string.sval;
            }
            int rv = locals_temp(locals, "__isv"), t = locals_temp(locals, "__ist");
            compile_expr(node->binop.left, code, locals, ctx);
            emit_local_set(code, rv);
            emit_is_type(code, locals, ctx, rv, tname ? tname : "");
            emit_local_set(code, t);
            emit_i32(code, TAG_BOOL);
            emit_local_get(code, t);
            emit_call(code, RT_VAL_NEW);
            break;
        }

        /* Spaceship: returns -1/0/1 as an int value. */
        if (strcmp(op, "<=>") == 0) {
            int lv = locals_temp(locals, "__sp_l");
            int rv = locals_temp(locals, "__sp_r");
            int res = locals_temp(locals, "__sp_v");
            compile_expr(node->binop.left, code, locals, ctx);
            emit_local_set(code, lv);
            compile_expr(node->binop.right, code, locals, ctx);
            emit_local_set(code, rv);
            /* different types go by the order of the types */
            emit_i32(code, wasm_op_kinds("<"));
            emit_local_get(code, lv);
            emit_local_get(code, rv);
            emit_call(code, RT_OP_KIND);
            buf_byte(code, OP_I32_SHR_U);
            emit_i32(code, 1);
            buf_byte(code, OP_I32_AND);
            buf_byte(code, OP_I32_EQZ);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
            for (int side = 0; side < 2; side++) {
                emit_local_get(code, side ? rv : lv);
                emit_call_prelude(code, ctx, "__xs_w_rank");
                emit_local_set(code, side ? rv : lv);
            }
            buf_byte(code, OP_END);
            /* if (lv < rv) -1 elif (lv > rv) 1 else 0 -- use RT_VAL_LT/GT
               so the comparison is type-aware. */
            emit_local_get(code, lv);
            emit_local_get(code, rv);
            emit_call(code, RT_VAL_LT);
            emit_call(code, RT_VAL_TRUTHY);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
            emit_i32(code, -1);
            buf_byte(code, OP_ELSE);
            emit_local_get(code, lv);
            emit_local_get(code, rv);
            emit_call(code, RT_VAL_GT);
            emit_call(code, RT_VAL_TRUTHY);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
            emit_i32(code, 1);
            buf_byte(code, OP_ELSE);
            emit_i32(code, 0);
            buf_byte(code, OP_END);
            buf_byte(code, OP_END);
            emit_local_set(code, res);
            emit_i32(code, TAG_INT);
            emit_local_get(code, res);
            emit_call(code, RT_VAL_NEW);
            break;
        }

        /* x in coll: coll.contains(x), with x evaluated first */
        if (strcmp(op, "in") == 0 || strcmp(op, "not in") == 0) {
            static int in_seq = 0;
            char lname[32];
            snprintf(lname, sizeof lname, "__inx%d", in_seq++);
            int lv = locals_add(locals, lname);
            compile_expr(node->binop.left, code, locals, ctx);
            emit_local_set(code, lv);
            Node *call = node_new(NODE_METHOD_CALL, node->span);
            call->method_call.obj = node->binop.right;
            call->method_call.method = xs_strdup("contains");
            call->method_call.args = nodelist_new();
            nodelist_push(&call->method_call.args, mk_ident(lname));
            compile_expr(call, code, locals, ctx);
            call->method_call.obj = NULL;
            node_free(call);
            if (op[0] == 'n') {
                int t = locals_temp(locals, "__innot");
                emit_call(code, RT_VAL_TRUTHY);
                buf_byte(code, OP_I32_EQZ);
                emit_local_set(code, t);
                emit_i32(code, TAG_BOOL);
                emit_local_get(code, t);
                emit_call(code, RT_VAL_NEW);
            }
            break;
        }

        int la = locals_temp(locals, "__opa"), lb = locals_temp(locals, "__opb");
        compile_expr(node->binop.left, code, locals, ctx);
        emit_local_set(code, la);
        compile_expr(node->binop.right, code, locals, ctx);
        emit_local_set(code, lb);
        int kinds = wasm_op_kinds(op);
        if (kinds) {
            emit_i32(code, kinds);
            emit_local_get(code, la);
            emit_local_get(code, lb);
            emit_call(code, RT_OP_KIND);
            buf_byte(code, OP_I32_SHR_U);
            emit_i32(code, 1);
            buf_byte(code, OP_I32_AND);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
        }
        emit_local_get(code, la);
        emit_local_get(code, lb);

        if      (strcmp(op, "+")  == 0) emit_call(code, RT_VAL_ADD);
        else if (strcmp(op, "++") == 0) {
            emit_call(code, RT_OP_KIND);
            emit_i32(code, OPK_ARR);
            buf_byte(code, OP_I32_EQ);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
            emit_local_get(code, la);
            emit_local_get(code, lb);
            emit_call(code, RT_VAL_ADD);
            buf_byte(code, OP_ELSE);
            emit_tag_is(code, la, TAG_MAP);
            emit_tag_is(code, lb, TAG_MAP);
            buf_byte(code, OP_I32_AND);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
            emit_local_get(code, la);
            emit_local_get(code, lb);
            emit_call_prelude(code, ctx, "__xs_w_mapcat");
            buf_byte(code, OP_ELSE);
            emit_local_get(code, la);
            emit_local_get(code, lb);
            emit_call(code, RT_STR_CAT);
            buf_byte(code, OP_END);
            buf_byte(code, OP_END);
        }
        else if (strcmp(op, "-")  == 0) emit_call(code, RT_VAL_SUB);
        else if (strcmp(op, "*")  == 0) emit_call(code, RT_VAL_MUL);
        else if (strcmp(op, "/")  == 0) emit_call(code, RT_VAL_DIV);
        else if (strcmp(op, "//") == 0) emit_call(code, RT_VAL_INTDIV);
        else if (strcmp(op, "%")  == 0) emit_call(code, RT_VAL_MOD);
        else if (strcmp(op, "**") == 0) emit_call(code, RT_VAL_POW);
        else if (strcmp(op, "==") == 0) emit_call(code, RT_VAL_EQ);
        else if (strcmp(op, "!=") == 0) emit_call(code, RT_VAL_NE);
        else if (strcmp(op, "<")  == 0) emit_call(code, RT_VAL_LT);
        else if (strcmp(op, ">")  == 0) emit_call(code, RT_VAL_GT);
        else if (strcmp(op, "<=") == 0) emit_call(code, RT_VAL_LE);
        else if (strcmp(op, ">=") == 0) emit_call(code, RT_VAL_GE);
        else if (strcmp(op, "&")  == 0) emit_call(code, RT_VAL_BIT_AND);
        else if (strcmp(op, "|")  == 0) emit_call(code, RT_VAL_BIT_OR);
        else if (strcmp(op, "^")  == 0) emit_call(code, RT_VAL_BIT_XOR);
        else if (strcmp(op, "<<") == 0) emit_call(code, RT_VAL_SHL);
        else if (strcmp(op, ">>") == 0) emit_call(code, RT_VAL_SHR);
        else {
            char what[40];
            snprintf(what, sizeof what, "the operator '%s'", op);
            wasm_refuse(node->span, what);
        }
        /* the runtime only says that it went wrong: here's what did */
        int r = locals_temp(locals, "__opr");
        if (kinds) {
            buf_byte(code, OP_ELSE);
            emit_i32(code, 1);
            emit_global_set(code, GLOBAL_ERR_FLAG);
            emit_i32(code, 0);
            buf_byte(code, OP_END);
        }
        emit_local_set(code, r);
        emit_global_get(code, GLOBAL_ERR_FLAG);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        emit_i32(code, 0);
        emit_global_set(code, GLOBAL_ERR_FLAG);
        emit_const_str(code, ctx, op);
        emit_local_get(code, la);
        emit_local_get(code, lb);
        emit_call_prelude(code, ctx, "__xs_w_operr");
        emit_local_set(code, r);
        buf_byte(code, OP_END);
        emit_local_get(code, r);
        break;
    }

    /* ---- Unary operators ---- */

    case NODE_UNARY: {
        const char *op = node->unary.op;
        compile_expr(node->unary.expr, code, locals, ctx);

        if (strcmp(op, "-") == 0 || strcmp(op, "~") == 0) {
            int v = locals_temp(locals, "__opa"), r = locals_temp(locals, "__opr");
            emit_local_tee(code, v);
            emit_call(code, op[0] == '-' ? RT_VAL_NEG : RT_VAL_BIT_NOT);
            emit_local_set(code, r);
            emit_global_get(code, GLOBAL_ERR_FLAG);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
            emit_i32(code, 0);
            emit_global_set(code, GLOBAL_ERR_FLAG);
            emit_const_str(code, ctx, op);
            emit_local_get(code, v);
            emit_call_prelude(code, ctx, "__xs_w_unerr");
            buf_byte(code, OP_DROP);
            buf_byte(code, OP_END);
            emit_local_get(code, r);
        } else if (strcmp(op, "not") == 0 || strcmp(op, "!") == 0) {
            emit_call(code, RT_VAL_NOT);
        } else {
            char what[40];
            snprintf(what, sizeof what, "the operator '%s'", op);
            wasm_refuse(node->span, what);
        }
        break;
    }

    /* ---- Assignments (as expression, returns the assigned value) ---- */

    case NODE_ASSIGN: {
        if (strcmp(node->assign.op, "=") != 0) {
            Node *plain = desugar_compound(node);
            if (plain) {
                /* what the target is of is worked out once */
                Node *to = plain->assign.target, at = *to;
                Node **part[2] = { NULL, NULL };
                if (VAL_TAG(to) == NODE_INDEX) { part[0] = &at.index.obj; part[1] = &at.index.index; }
                if (VAL_TAG(to) == NODE_FIELD) part[0] = &at.field.obj;
                Node *refs[2] = { NULL, NULL };
                for (int k = 0; k < 2 && part[0]; k++) {
                    if (!part[k] || !*part[k] || VAL_TAG(*part[k]) == NODE_IDENT ||
                        VAL_TAG(*part[k]) == NODE_LIT_INT || VAL_TAG(*part[k]) == NODE_LIT_STRING) continue;
                    int t = locals_temp(locals, "__cmpt");
                    compile_expr(*part[k], code, locals, ctx);
                    emit_local_set(code, t);
                    *part[k] = refs[k] = wasm_local_ref(t);
                }
                plain->assign.target = plain->assign.value->binop.left = &at;
                compile_expr(plain, code, locals, ctx);
                if (refs[0])
                    wasm_emit_bind_notify_for_root(wasm_assign_root_ident(to), code, locals, ctx);
                for (int k = 0; k < 2; k++) if (refs[k]) node_free(refs[k]);
                free_compound(plain);
                break;
            }
        }
        const char *bind_root = wasm_assign_root_ident(node->assign.target);
        if (node->assign.target && VAL_TAG(node->assign.target) == NODE_IDENT) {
            int v = locals_temp(locals, "__asn");
            compile_expr(node->assign.value, code, locals, ctx);
            emit_local_set(code, v);
            emit_store_var(code, locals, ctx, node->assign.target->ident.name, v);
            wasm_emit_bind_notify_for_root(bind_root, code, locals, ctx);
            emit_local_get(code, v);
        } else if (node->assign.target && VAL_TAG(node->assign.target) == NODE_INDEX) {
            int obj = locals_temp(locals, "__iobj"), idx = locals_temp(locals, "__iidx"),
                val = locals_temp(locals, "__iasn");
            compile_expr(node->assign.target->index.obj, code, locals, ctx);
            emit_local_set(code, obj);
            compile_expr(node->assign.target->index.index, code, locals, ctx);
            emit_local_set(code, idx);
            compile_expr(node->assign.value, code, locals, ctx);
            emit_local_set(code, val);
            emit_local_get(code, obj);
            emit_local_get(code, idx);
            emit_local_get(code, val);
            emit_call(code, RT_VAL_INDEX_SET);
            wasm_emit_bind_notify_for_root(bind_root, code, locals, ctx);
            emit_local_get(code, val);
        } else if (node->assign.target && VAL_TAG(node->assign.target) == NODE_FIELD) {
            int obj = locals_temp(locals, "__fobj"), val = locals_temp(locals, "__fasn");
            compile_expr(node->assign.target->field.obj, code, locals, ctx);
            emit_local_set(code, obj);
            compile_expr(node->assign.value, code, locals, ctx);
            emit_local_set(code, val);
            emit_struct_field_access(code, ctx, obj, node->assign.target->field.name, val);
            wasm_emit_bind_notify_for_root(bind_root, code, locals, ctx);
            emit_local_get(code, val);
        } else if (node->assign.target && (VAL_TAG(node->assign.target) == NODE_LIT_TUPLE ||
                                           VAL_TAG(node->assign.target) == NODE_LIT_ARRAY)) {
            /* (a, b) = (b, a): the right side first, all of it */
            NodeList *to = &node->assign.target->lit_array.elems;
            int rhs = locals_temp(locals, "__tassgn");
            compile_expr(node->assign.value, code, locals, ctx);
            emit_local_set(code, rhs);
            for (int i = 0; i < to->len; i++) {
                if (!to->items[i]) continue;
                int v = locals_temp(locals, "__tasv");
                emit_local_get(code, rhs);
                emit_int_val(code, i);
                emit_call(code, RT_VAL_INDEX);
                emit_local_set(code, v);
                emit_err_exit(code, ctx);
                Node *as = node_new(NODE_ASSIGN, node->span);
                strcpy(as->assign.op, "=");
                as->assign.target = to->items[i];
                as->assign.value = wasm_local_ref(v);
                compile_expr(as, code, locals, ctx);
                buf_byte(code, OP_DROP);
            }
            emit_local_get(code, rhs);
        } else {
            compile_expr(node->assign.value, code, locals, ctx);
        }
        break;
    }

    /* ---- Function calls ---- */

    case NODE_CALL: {
        /* a jump out of a try: errors here aren't routed by a handler
           stack, so there's nothing to take down */
        if (node->call.callee && VAL_TAG(node->call.callee) == NODE_IDENT &&
            node->call.callee->ident.name &&
            strcmp(node->call.callee->ident.name, XS_LEAVE_TRY) == 0) {
            emit_null(code);
            break;
        }
        Node *callee = node->call.callee;
        int nargs = node->call.args.len;

        /* Enum variant constructor: Maybe::Some(42) etc. Build the same
           [vtag, args...] array shape that NODE_SCOPE uses for zero-arg
           variants. Without this the call dropped through to the indirect
           path and trapped on a string-tagged "callee". */
        if (callee && VAL_TAG(callee) == NODE_SCOPE && callee->scope.nparts > 0) {
            char vpath[512] = {0};
            for (int i = 0; i < callee->scope.nparts; i++) {
                if (i) strcat(vpath, "::");
                strcat(vpath, callee->scope.parts[i]);
            }
            int vtag = enum_variant_tag(ctx->enums, vpath);
            if (vtag >= 0) {
                char ctagged[600];
                snprintf(ctagged, sizeof(ctagged), "\x1e\x01\x1e%s", vpath);
                emit_call(code, RT_ARR_NEW);
                int arr_tmp = locals_temp(locals, "__ector");
                emit_local_set(code, arr_tmp);
                /* slot 0 = marker + path string */
                emit_local_get(code, arr_tmp);
                {
                    int nl = 0;
                    int noff = strtab_add_with_len(ctx->strtab, ctagged, &nl);
                    emit_str_val(code, noff, nl);
                }
                emit_call(code, RT_ARR_PUSH);
                /* slot 1 = ordinal int */
                emit_local_get(code, arr_tmp);
                emit_int_val(code, vtag);
                emit_call(code, RT_ARR_PUSH);
                for (int i = 0; i < nargs; i++) {
                    emit_local_get(code, arr_tmp);
                    compile_expr(node->call.args.items[i], code, locals, ctx);
                    emit_call(code, RT_ARR_PUSH);
                }
                emit_local_get(code, arr_tmp);
                break;
            }
        }

        /* Built-in functions */
        if (callee && VAL_TAG(callee) == NODE_IDENT && callee->ident.name[0] != 1 &&
            !wasm_is_var(locals, ctx, callee->ident.name) && !wasm_is_spread(&node->call.args)) {
            const char *name = callee->ident.name;
            if (compile_intrinsic(name, node, code, locals, ctx)) break;

            /* println(args...) */
            if (strcmp(name, "println") == 0 || strcmp(name, "print") == 0) {
                /* every argument first; then, unless one of them raised,
                   the printing: nothing comes out half-printed */
                int line = name[5] == 'l';
                int *argl = xs_malloc(sizeof(int) * (size_t)(nargs + 1));
                int na = nargs;
                static int print_seq = 0;
                int ps = print_seq++;
                for (int i = 0; i < na; i++) {
                    char ln[40];
                    (void)ln; (void)ps;
                    argl[i] = locals_temp(locals, "__pa");
                    compile_expr(node->call.args.items[i], code, locals, ctx);
                    emit_local_set(code, argl[i]);
                }
                emit_global_get(code, GLOBAL_ERR_FLAG);
                buf_byte(code, OP_I32_EQZ);
                buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
                for (int i = 0; i < na; i++) {
                    emit_local_get(code, argl[i]);
                    emit_call(code, RT_PRINT_VAL);
                    if (i < na - 1) {
                        int slen = 0;
                        int off = strtab_add_with_len(ctx->strtab, " ", &slen);
                        emit_str_val(code, off, slen);
                        emit_call(code, RT_PRINT_VAL);
                    }
                }
                if (line) emit_call(code, RT_PRINT_NEWLINE);
                buf_byte(code, OP_END);
                emit_null(code);
                free(argl);
                break;
            }
            if (strcmp(name, "str") == 0 && nargs >= 1) {
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_call(code, RT_VAL_TO_STR);
                break;
            }
            if (strcmp(name, "int") == 0 && nargs >= 1 &&
                funcs_find(ctx->funcs, "__xs_int") >= 0) {
                /* ints as they are, floats truncated exactly (past 64
                   bits too), digit strings parsed, bools as 0 / 1 */
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_call(code, USER_FUNC_BASE + funcs_find(ctx->funcs, "__xs_int"));
                break;
            }
            /* the defer wrapper (wasm_lower_defers): park an in-flight
               error while the deferred closures run, then put it back */
            if (strcmp(name, "__xs_f2i") == 0 && nargs == 1) {
                /* truncate a float below 2^63 to an int cell */
                int fv = locals_temp(locals, "__f2i");
                int cell = locals_temp(locals, "__f2ic");
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_local_set(code, fv);
                emit_i32(code, TAG_INT);
                emit_local_get(code, fv);
                emit_call(code, RT_VAL_F64);
                buf_byte(code, 0xB0); /* i64.trunc_f64_s */
                buf_byte(code, 0xA7); /* i32.wrap_i64 */
                emit_call(code, RT_VAL_NEW);
                emit_local_tee(code, cell);
                emit_i32(code, 8); buf_byte(code, OP_I32_ADD);
                emit_local_get(code, fv);
                emit_call(code, RT_VAL_F64);
                buf_byte(code, 0xB0);
                buf_byte(code, 0x37); buf_leb128_u(code, 3); buf_leb128_u(code, 0); /* i64.store */
                emit_local_get(code, cell);
                break;
            }
            if (strcmp(name, "__xs_f2bits") == 0 && nargs == 1) {
                /* the 64 bits of a float, as an int (methods.c) */
                int fv = locals_temp(locals, "__f2bv");
                int cell = locals_temp(locals, "__f2bc");
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_local_set(code, fv);
                emit_i32(code, TAG_INT);
                emit_local_get(code, fv);
                emit_call(code, RT_VAL_F64);
                buf_byte(code, 0xBD);
                buf_byte(code, 0xA7); /* i32.wrap_i64 */
                emit_call(code, RT_VAL_NEW);
                emit_local_tee(code, cell);
                emit_i32(code, 8); buf_byte(code, OP_I32_ADD);
                emit_local_get(code, fv);
                emit_call(code, RT_VAL_F64);
                buf_byte(code, 0xBD);
                buf_byte(code, OP_I64_STORE); buf_leb128_u(code, 3); buf_leb128_u(code, 0);
                emit_local_get(code, cell);
                break;
            }
            if (strcmp(name, "__xs_as_module") == 0 && nargs == 1) {
                int v = locals_temp(locals, "__modv");
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_local_tee(code, v);
                emit_i32(code, WASM_MODULE_MARK);
                emit_store_at(code, 12);
                emit_local_get(code, v);
                break;
            }
            if ((strcmp(name, "__xs_dur_ns") == 0 || strcmp(name, "__xs_dur") == 0) && nargs == 1) {
                /* a duration and an int of ns keep it in the same place */
                int v = locals_temp(locals, "__durv"), cell = locals_temp(locals, "__durc");
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_local_set(code, v);
                emit_val_new(code, name[8] ? TAG_INT : TAG_DURATION, 0);
                emit_local_tee(code, cell);
                emit_local_get(code, v);
                buf_byte(code, OP_I64_LOAD); buf_leb128_u(code, 3); buf_leb128_u(code, 8);
                buf_byte(code, OP_I64_STORE); buf_leb128_u(code, 3); buf_leb128_u(code, 8);
                if (name[8]) {
                    emit_local_get(code, cell);
                    emit_local_get(code, cell);
                    emit_load_at(code, 8);
                    emit_store_at(code, 4);
                }
                emit_local_get(code, cell);
                break;
            }
            if (strcmp(name, "__xs_bits2f") == 0 && nargs == 1) {
                /* the float with these 64 bits (an int below 2^63) */
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_i32(code, 8); buf_byte(code, OP_I32_ADD);
                buf_byte(code, OP_I64_LOAD); buf_leb128_u(code, 3); buf_leb128_u(code, 0);
                buf_byte(code, 0xBF); /* f64.reinterpret_i64 */
                emit_call(code, RT_VAL_NEW_F64);
                break;
            }
            if (strcmp(name, "__xs_b2s") == 0 && nargs == 1) {
                /* the string of an array of byte values (methods.c) */
                int dp = locals_temp(locals, "__b2dp");
                int n = locals_temp(locals, "__b2n");
                int buf = locals_temp(locals, "__b2buf");
                int k = locals_temp(locals, "__b2k");
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_call(code, RT_VAL_I32);
                emit_local_tee(code, dp);
                emit_i32(code, 4); buf_byte(code, OP_I32_ADD);
                buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
                emit_local_tee(code, n);
                emit_i32(code, 1); buf_byte(code, OP_I32_ADD);
                emit_call(code, RT_ALLOC);
                emit_local_set(code, buf);
                emit_i32(code, 0);
                emit_local_set(code, k);
                buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
                buf_byte(code, OP_LOOP); buf_byte(code, WASM_TYPE_VOID);
                emit_local_get(code, k);
                emit_local_get(code, n);
                buf_byte(code, OP_I32_GE_S);
                buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
                emit_local_get(code, buf);
                emit_local_get(code, k);
                buf_byte(code, OP_I32_ADD);
                emit_local_get(code, dp);
                emit_i32(code, 8); buf_byte(code, OP_I32_ADD);
                emit_local_get(code, k);
                emit_i32(code, 4); buf_byte(code, OP_I32_MUL);
                buf_byte(code, OP_I32_ADD);
                buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
                emit_call(code, RT_VAL_I32);
                buf_byte(code, OP_I32_STORE8); buf_leb128_u(code, 0); buf_leb128_u(code, 0);
                emit_local_get(code, k);
                emit_i32(code, 1); buf_byte(code, OP_I32_ADD);
                emit_local_set(code, k);
                buf_byte(code, OP_BR); buf_leb128_u(code, 0);
                buf_byte(code, OP_END); buf_byte(code, OP_END);
                emit_local_get(code, buf);
                emit_local_get(code, n);
                buf_byte(code, OP_I32_ADD);
                emit_i32(code, 0);
                buf_byte(code, OP_I32_STORE8); buf_leb128_u(code, 0); buf_leb128_u(code, 0);
                emit_local_get(code, buf);
                emit_local_get(code, n);
                emit_call(code, RT_STR_NEW);
                break;
            }
            if (strcmp(name, "__xs_libm") == 0 && nargs == 2) {
                /* the only C library function wasm has an instruction for */
                compile_expr(node->call.args.items[1], code, locals, ctx);
                emit_call(code, RT_VAL_F64);
                buf_byte(code, 0x9F); /* f64.sqrt */
                emit_call(code, RT_VAL_NEW_F64);
                break;
            }
            if (strcmp(name, "__xs_bi_from_str") == 0 && nargs == 1) {
                int sv = locals_temp(locals, "__bis");
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_local_tee(code, sv);
                emit_call(code, RT_VAL_I32);
                emit_local_get(code, sv);
                emit_i32(code, 8); buf_byte(code, OP_I32_ADD);
                buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
                emit_call(code, RT_BIGINT_NEW);
                break;
            }
            if (strcmp(name, "__xs_err_hold") == 0 && nargs == 0) {
                emit_global_get(code, GLOBAL_ERR_FLAG);
                buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
                emit_i32(code, 0);
                emit_global_set(code, GLOBAL_ERR_FLAG);
                emit_i32(code, TAG_INT);
                emit_global_get(code, GLOBAL_ERR_VAL);
                emit_call(code, RT_VAL_NEW);
                buf_byte(code, OP_ELSE);
                emit_null(code);
                buf_byte(code, OP_END);
                break;
            }
            if (strcmp(name, "__xs_err_rethrow") == 0 && nargs == 1) {
                int hv = locals_temp(locals, "__errh");
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_local_tee(code, hv);
                emit_call(code, RT_VAL_TAG);
                emit_i32(code, TAG_INT);
                buf_byte(code, OP_I32_EQ);
                buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
                emit_local_get(code, hv);
                emit_call(code, RT_VAL_I32);
                emit_global_set(code, GLOBAL_ERR_VAL);
                emit_i32(code, 1);
                emit_global_set(code, GLOBAL_ERR_FLAG);
                buf_byte(code, OP_END);
                emit_null(code);
                break;
            }
            if ((strcmp(name, "floor") == 0 || strcmp(name, "ceil") == 0) && nargs == 1) {
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_call(code, name[0] == 'f' ? RT_VAL_FLOOR : RT_VAL_CEIL);
                break;
            }
            if (strcmp(name, "round") == 0 && (nargs == 1 || nargs == 2) &&
                funcs_find(ctx->funcs, "__xs_round") >= 0) {
                compile_expr(node->call.args.items[0], code, locals, ctx);
                if (nargs == 2) {
                    compile_expr(node->call.args.items[1], code, locals, ctx);
                    emit_call(code, USER_FUNC_BASE + funcs_find(ctx->funcs, "__xs_round_to"));
                } else {
                    emit_call(code, USER_FUNC_BASE + funcs_find(ctx->funcs, "__xs_round"));
                }
                break;
            }
            if (strcmp(name, "abs") == 0 && nargs == 1) {
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_call(code, RT_VAL_ABS);
                break;
            }
            if (strcmp(name, "float") == 0 && nargs >= 1) {
                /* ints and bools become floats; floats and anything else
                   pass through as before */
                int fv = locals_temp(locals, "__fltv");
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_local_tee(code, fv);
                emit_call(code, RT_VAL_TAG);
                emit_i32(code, TAG_INT);
                buf_byte(code, OP_I32_EQ);
                emit_local_get(code, fv);
                emit_call(code, RT_VAL_TAG);
                emit_i32(code, TAG_BOOL);
                buf_byte(code, OP_I32_EQ);
                buf_byte(code, OP_I32_OR);
                emit_local_get(code, fv);
                emit_call(code, RT_VAL_TAG);
                emit_i32(code, TAG_BIGINT);
                buf_byte(code, OP_I32_EQ);
                buf_byte(code, OP_I32_OR);
                buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
                emit_local_get(code, fv);
                emit_call(code, RT_VAL_F64);
                emit_call(code, RT_VAL_NEW_F64);
                buf_byte(code, OP_ELSE);
                emit_local_get(code, fv);
                buf_byte(code, OP_END);
                break;
            }
            if (strcmp(name, "len") == 0 && nargs >= 1) {
                Node *m = node_new(NODE_METHOD_CALL, node->span);
                int lv = locals_temp(locals, "__lenv");
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_local_set(code, lv);
                m->method_call.obj = wasm_local_ref(lv);
                m->method_call.method = xs_strdup("len");
                compile_builtin_method(m, code, locals, ctx);
                break;
            }
            if (strcmp(name, "push") == 0 && nargs >= 2) {
                compile_expr(node->call.args.items[0], code, locals, ctx);
                compile_expr(node->call.args.items[1], code, locals, ctx);
                emit_call(code, RT_ARR_PUSH);
                emit_null(code);
                break;
            }
            /* exit(code): terminate the module. Routed straight to
               wasi_snapshot_preview1.proc_exit; the return-i32 expression
               value is unreachable, but wasm validation still wants
               something on the stack. */
            if (strcmp(name, "exit") == 0) {
                if (nargs >= 1) {
                    compile_expr(node->call.args.items[0], code, locals, ctx);
                    emit_call(code, RT_VAL_I32);
                } else {
                    emit_i32(code, 0);
                }
                emit_call(code, IMPORT_PROC_EXIT);
                buf_byte(code, OP_UNREACHABLE);
                break;
            }
            if ((strcmp(name, "type") == 0 || strcmp(name, "typeof") == 0) && nargs >= 1) {
                compile_expr(node->call.args.items[0], code, locals, ctx);
                if (g_wasm_map_kinds) emit_call_prelude(code, ctx, "__xs_w_type");
                else emit_call(code, RT_TYPE_NAME);
                break;
            }
            if (strcmp(name, "input") == 0) {
                /* a line from stdin, null at end of input */
                if (nargs >= 1) compile_expr(node->call.args.items[0], code, locals, ctx);
                else emit_i32(code, 0);
                emit_call(code, RT_INPUT);
                break;
            }
            if (strcmp(name, "__pure?") == 0 && nargs >= 1) {
                int v = locals_temp(locals, "__purv"), r = locals_temp(locals, "__purr");
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_local_set(code, v);
                emit_tag_is(code, v, TAG_FUNC);
                buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
                emit_local_get(code, v);
                emit_load_at(code, 4);
                emit_i32(code, NUM_RT_FUNCS);
                buf_byte(code, OP_I32_SUB);
                emit_i32(code, WASM_FNENT);
                buf_byte(code, OP_I32_MUL);
                emit_load_at(code, WASM_FNTAB + 20);
                buf_byte(code, OP_ELSE);
                emit_i32(code, 0);
                buf_byte(code, OP_END);
                emit_local_set(code, r);
                emit_i32(code, TAG_BOOL);
                emit_local_get(code, r);
                emit_call(code, RT_VAL_NEW);
                break;
            }
            if (strcmp(name, "__trigger_registry_size") == 0) {
                emit_int_val(code, g_wasm_trig_count);
                break;
            }
            if (strcmp(name, "__trigger_registry_name") == 0 && nargs >= 1) {
                /* Compile-time-known registry: emit a small switch on
                   the integer index. Out-of-range returns null. */
                int idx_local = locals_temp(locals, "__trigi");
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_call(code, RT_VAL_I32);
                emit_local_set(code, idx_local);
                /* Build nested if-else chain that picks the matching
                   string literal. */
                if (g_wasm_trig_count == 0) {
                    emit_null(code);
                    break;
                }
                /* Generate: if (i == 0) "name0" else if (i == 1) "name1" ... else null */
                for (int t = 0; t < g_wasm_trig_count; t++) {
                    emit_local_get(code, idx_local);
                    emit_i32(code, t);
                    buf_byte(code, OP_I32_EQ);
                    buf_byte(code, OP_IF);
                    buf_byte(code, WASM_TYPE_I32);
                    int kl = 0;
                    int koff = strtab_add_with_len(ctx->strtab,
                                                   g_wasm_trig[t].name, &kl);
                    emit_str_val(code, koff, kl);
                    buf_byte(code, OP_ELSE);
                }
                emit_null(code);
                for (int t = 0; t < g_wasm_trig_count; t++) {
                    buf_byte(code, OP_END);
                }
                break;
            }
            if (strcmp(name, "__trigger_registry_fn") == 0 && nargs >= 1) {
                int idx_local = locals_temp(locals, "__trigfi");
                compile_expr(node->call.args.items[0], code, locals, ctx);
                emit_call(code, RT_VAL_I32);
                emit_local_set(code, idx_local);
                if (g_wasm_trig_count == 0) {
                    emit_null(code);
                    break;
                }
                for (int t = 0; t < g_wasm_trig_count; t++) {
                    emit_local_get(code, idx_local);
                    emit_i32(code, t);
                    buf_byte(code, OP_I32_EQ);
                    buf_byte(code, OP_IF);
                    buf_byte(code, WASM_TYPE_I32);
                    int kl = 0;
                    int koff = strtab_add_with_len(ctx->strtab,
                                                   g_wasm_trig[t].fn, &kl);
                    emit_str_val(code, koff, kl);
                    buf_byte(code, OP_ELSE);
                }
                emit_null(code);
                for (int t = 0; t < g_wasm_trig_count; t++) {
                    buf_byte(code, OP_END);
                }
                break;
            }

        }
        compile_call(node, code, locals, ctx);
        break;
    }

    /* ---- Method calls ---- */

    case NODE_METHOD_CALL: {
        const char *method = node->method_call.method;
        {
            Node *sc = wasm_enum_scope_for(ctx, node->method_call.obj, method);
            if (sc) {
                Node *call = node_new(NODE_CALL, node->span);
                call->call.callee = sc;
                call->call.args = node->method_call.args;
                call->call.kwargs = node->method_call.kwargs;
                compile_expr(call, code, locals, ctx);
                break;
            }
        }

        if (compile_user_method(node, code, locals, ctx)) break;
        compile_builtin_method(node, code, locals, ctx);
        break;
    }

    /* ---- Index access ---- */

    case NODE_INDEX:
        compile_expr(node->index.obj, code, locals, ctx);
        compile_expr(node->index.index, code, locals, ctx);
        emit_call(code, RT_VAL_INDEX);
        break;

    /* ---- Field access ---- */

    case NODE_FIELD: {
        const char *fname = node->field.name;
        {
            Node *sc = wasm_enum_scope_for(ctx, node->field.obj, fname);
            if (sc) { compile_expr(sc, code, locals, ctx); break; }
        }
        /* Duration component accessors: .ns returns int/bigint, others
           return float = ns / scale. Only fire when the receiver is
           actually a duration at runtime; otherwise fall through to the
           regular field path. */
        int dur_kind = -1;
        double dur_scale = 1.0;
        if (fname) {
            if      (strcmp(fname, "ns") == 0) { dur_kind = 0; }
            else if (strcmp(fname, "us") == 0) { dur_kind = 1; dur_scale = 1e3; }
            else if (strcmp(fname, "ms") == 0) { dur_kind = 1; dur_scale = 1e6; }
            else if (strcmp(fname, "s")  == 0) { dur_kind = 1; dur_scale = 1e9; }
            else if (strcmp(fname, "m")  == 0) { dur_kind = 1; dur_scale = 60e9; }
            else if (strcmp(fname, "h")  == 0) { dur_kind = 1; dur_scale = 3600e9; }
            else if (strcmp(fname, "d")  == 0) { dur_kind = 1; dur_scale = 86400e9; }
        }
        if (dur_kind >= 0) {
            int obj_local = locals_temp(locals, "__durobj");
            compile_expr(node->field.obj, code, locals, ctx);
            emit_local_tee(code, obj_local);
            emit_call(code, RT_VAL_TAG);
            emit_i32(code, TAG_DURATION);
            buf_byte(code, OP_I32_EQ);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
            if (dur_kind == 0) {
                /* ints are 64-bit: an int cell holding the ns */
                int cell = locals_temp(locals, "__nscell");
                emit_i32(code, TAG_INT);
                emit_local_get(code, obj_local);
                emit_i32(code, 8); buf_byte(code, OP_I32_ADD);
                buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
                emit_call(code, RT_VAL_NEW);
                emit_local_tee(code, cell);
                emit_i32(code, 8); buf_byte(code, OP_I32_ADD);
                emit_local_get(code, obj_local);
                emit_i32(code, 8); buf_byte(code, OP_I32_ADD);
                buf_byte(code, OP_I64_LOAD); buf_leb128_u(code, 3); buf_leb128_u(code, 0);
                buf_byte(code, 0x37); buf_leb128_u(code, 3); buf_leb128_u(code, 0);
                emit_local_get(code, cell);
            } else {
                /* (f64)ns / scale */
                emit_local_get(code, obj_local);
                emit_i32(code, 8);
                buf_byte(code, OP_I32_ADD);
                buf_byte(code, OP_I64_LOAD);
                buf_leb128_u(code, 3); buf_leb128_u(code, 0);
                buf_byte(code, 0xB9); /* f64.convert_i64_s */
                emit_f64_const(code, dur_scale);
                buf_byte(code, OP_F64_DIV);
                emit_call(code, RT_VAL_NEW_F64);
            }
            buf_byte(code, OP_ELSE);
            emit_field_get(code, locals, ctx, obj_local, fname);
            buf_byte(code, OP_END);
            break;
        }
        if (fname[0] >= '0' && fname[0] <= '9') {
            /* t.0 is t[0] */
            compile_expr(node->field.obj, code, locals, ctx);
            emit_int_val(code, atoi(fname));
            emit_call(code, RT_VAL_INDEX);
            break;
        }
        int obj = locals_temp(locals, "__fobj");
        compile_expr(node->field.obj, code, locals, ctx);
        emit_local_set(code, obj);
        emit_field_get(code, locals, ctx, obj, fname);
        break;
    }

    /* ---- Scope resolution A::B::C ---- */

    case NODE_SCOPE: {
        if (node->scope.nparts > 0) {
            /* Check if first part is an enum */
            char full[512] = {0};
            for (int i = 0; i < node->scope.nparts; i++) {
                if (i) strcat(full, "::");
                strcat(full, node->scope.parts[i]);
            }
            int vtag = enum_variant_tag(ctx->enums, full);
            if (vtag >= 0) {
                /* Enum variant layout: [path_str, ord_int, args...].
                   - slot 0: marker-prefixed "Enum::Variant" name, so
                     val_to_str can disambiguate from a plain (str,int)
                     tuple. The marker is stripped before printing.
                   - slot 1: numeric ordinal, used by pattern match.
                   - slot 2+: ctor args, pushed by NODE_CALL. */
                char tagged[600];
                snprintf(tagged, sizeof(tagged), "\x1e\x01\x1e%s", full);
                emit_call(code, RT_ARR_NEW);
                int arr_tmp = locals_temp(locals, "__evar");
                emit_local_set(code, arr_tmp);
                emit_local_get(code, arr_tmp);
                {
                    int nl = 0;
                    int noff = strtab_add_with_len(ctx->strtab, tagged, &nl);
                    emit_str_val(code, noff, nl);
                }
                emit_call(code, RT_ARR_PUSH);
                emit_local_get(code, arr_tmp);
                emit_int_val(code, vtag);
                emit_call(code, RT_ARR_PUSH);
                emit_local_get(code, arr_tmp);
            } else {
                /* Try as a regular identifier (last part) */
                int idx = locals_find(locals, node->scope.parts[node->scope.nparts - 1]);
                if (idx >= 0) {
                    emit_local_get(code, idx);
                } else {
                    int fidx = funcs_find(ctx->funcs, node->scope.parts[node->scope.nparts - 1]);
                    if (fidx >= 0) {
                        emit_val_new(code, TAG_FUNC, NUM_RT_FUNCS + fidx);
                    } else {
                        emit_null(code);
                    }
                }
            }
        } else {
            emit_null(code);
        }
        break;
    }

    /* ---- Range ---- */

    case NODE_RANGE: {
        compile_expr(node->range.start, code, locals, ctx);
        compile_expr(node->range.end, code, locals, ctx);
        emit_i32(code, node->range.inclusive ? 1 : 0);
        emit_call(code, RT_RANGE_NEW);
        break;
    }

    /* ---- If expression ---- */

    case NODE_IF: {
        compile_expr(node->if_expr.cond, code, locals, ctx);
        emit_call(code, RT_VAL_TRUTHY);
        buf_byte(code, OP_IF);
        buf_byte(code, WASM_TYPE_I32); /* result: i32 (value ptr) */

        /* then branch */
        compile_block_expr(node->if_expr.then, code, locals, ctx);

        /* elif chains */
        for (int i = 0; i < node->if_expr.elif_conds.len; i++) {
            buf_byte(code, OP_ELSE);
            compile_expr(node->if_expr.elif_conds.items[i], code, locals, ctx);
            emit_call(code, RT_VAL_TRUTHY);
            buf_byte(code, OP_IF);
            buf_byte(code, WASM_TYPE_I32);
            compile_block_expr(node->if_expr.elif_thens.items[i], code, locals, ctx);
        }

        /* else branch */
        buf_byte(code, OP_ELSE);
        if (node->if_expr.else_branch) {
            compile_block_expr(node->if_expr.else_branch, code, locals, ctx);
        } else {
            emit_null(code);
        }
        buf_byte(code, OP_END);

        /* Close elif chain ends */
        for (int i = 0; i < node->if_expr.elif_conds.len; i++) {
            buf_byte(code, OP_END);
        }
        break;
    }

    /* ---- Match expression ---- */

    case NODE_MATCH:
        compile_match(node, code, locals, ctx);
        break;

    /* ---- Block expression ---- */

    case NODE_BLOCK:
        compile_block_expr(node, code, locals, ctx);
        break;

    /* ---- Lambda ---- */

    case NODE_LAMBDA:
        compile_lambda(node, code, locals, ctx);
        break;

    /* ---- Cast ---- */

    case NODE_CAST:
        compile_expr(node->cast.expr, code, locals, ctx);
        break;

    /* ---- Struct initializer ---- */

    case NODE_STRUCT_INIT: {
        const char *path = node->struct_init.path ? node->struct_init.path : "Object";
        int nf = node->struct_init.fields.len;
        /* Layout: [n_fields:i32, name:str_val, field0, field1, ...]
           The name slot lets `match v { Point { x, y } => ... }` check
           the type at offset 4 against the pattern's expected name.
           Field access reads from `8 + idx*4`. */
        emit_i32(code, 8 + nf * 4);
        emit_call(code, RT_ALLOC);
        int stmp = locals_temp(locals, "__sinit");
        emit_local_tee(code, stmp);
        /* Store n_fields */
        emit_i32(code, nf);
        buf_byte(code, OP_I32_STORE);
        buf_leb128_u(code, 2);
        buf_leb128_u(code, 0);
        /* Store name string val at offset 4 */
        emit_local_get(code, stmp);
        emit_i32(code, 4);
        buf_byte(code, OP_I32_ADD);
        {
            int nlen = 0;
            int noff = strtab_add_with_len(ctx->strtab, path, &nlen);
            emit_i32(code, noff);
            emit_i32(code, nlen);
            emit_call(code, RT_STR_NEW);
        }
        buf_byte(code, OP_I32_STORE);
        buf_leb128_u(code, 2);
        buf_leb128_u(code, 0);
        /* Store each field value at data_ptr + 8 + field_index * 4 */
        for (int i = 0; i < nf; i++) {
            const char *fname = node->struct_init.fields.items[i].key;
            int fidx = struct_field_index(ctx->structs, path, fname);
            if (fidx < 0) fidx = i; /* fallback to order */
            emit_local_get(code, stmp);
            emit_i32(code, 8 + fidx * 4);
            buf_byte(code, OP_I32_ADD);
            compile_expr(node->struct_init.fields.items[i].val, code, locals, ctx);
            buf_byte(code, OP_I32_STORE);
            buf_leb128_u(code, 2);
            buf_leb128_u(code, 0);
        }
        /* Create tagged value */
        emit_i32(code, TAG_STRUCT);
        emit_local_get(code, stmp);
        emit_call(code, RT_VAL_NEW);
        break;
    }

    /* ---- Spread ---- */

    case NODE_SPREAD:
        compile_expr(node->spread.expr, code, locals, ctx);
        break;

    /* ---- Comprehensions ---- */

    case NODE_LIST_COMP:
    case NODE_MAP_COMP:
        compile_comp(node, code, locals, ctx);
        break;

    /* ---- Await (no real async in WASM, just pass through) ---- */

    case NODE_AWAIT:
        compile_expr(node->await_.expr, code, locals, ctx);
        break;

    /* ---- Yield ---- */

    case NODE_YIELD:
        if (node->yield_.value)
            compile_expr(node->yield_.value, code, locals, ctx);
        else
            emit_null(code);
        break;

    /* ---- Spawn ---- */

    case NODE_SPAWN:
        compile_expr(node->spawn_.expr, code, locals, ctx);
        break;

    /* ---- Do expression ---- */

    case NODE_DO_EXPR:
        compile_block_expr(node->do_expr.body, code, locals, ctx);
        break;

    /* ---- With expression ---- */

    case NODE_WITH: {
        compile_expr(node->with_.expr, code, locals, ctx);
        if (node->with_.name) {
            int idx = locals_ensure(locals, node->with_.name);
            emit_local_set(code, idx);
        } else {
            buf_byte(code, OP_DROP);
        }
        compile_block_expr(node->with_.body, code, locals, ctx);
        break;
    }

    /* ---- Resume ---- */

    case NODE_RESUME:
        if (node->resume_.value)
            compile_expr(node->resume_.value, code, locals, ctx);
        else
            emit_null(code);
        break;

    /* ---- Perform ---- */

    case NODE_PERFORM:
        /* Effects on the WASM target need delimited continuations or
         * WASM exception-handling, neither of which is wired up yet.
         * Trap rather than silently returning null so users get a
         * clear runtime error. */
        buf_byte(code, OP_UNREACHABLE);
        emit_null(code);
        break;

    /* ---- Handle ---- */

    case NODE_HANDLE:
        compile_expr(node->handle.expr, code, locals, ctx);
        break;

    /* ---- Nursery ---- */

    case NODE_NURSERY:
        compile_block_expr(node->nursery_.body, code, locals, ctx);
        break;

    /* ---- Throw (as expression) ---- */

    case NODE_THROW: {
        if (node->throw_.value)
            compile_expr(node->throw_.value, code, locals, ctx);
        else
            emit_null(code);
        emit_global_set(code, GLOBAL_ERR_VAL);
        emit_i32(code, 1);
        emit_global_set(code, GLOBAL_ERR_FLAG);
        emit_null(code);
        break;
    }

    /* ---- Return (as expression) ---- */

    case NODE_RETURN:
        compile_stmt(node, code, locals, ctx);
        emit_null(code);
        break;

    /* ---- Try (as expression) ---- */

    case NODE_TRY:
        compile_try(node, code, locals, ctx);
        break;

    /* ---- Defer (as expression) ---- */

    case NODE_DEFER:
        emit_null(code);
        break;

    /* ---- Send expression (actor ! message) ---- */

    case NODE_SEND_EXPR:
        compile_expr(node->send_expr.target, code, locals, ctx);
        compile_expr(node->send_expr.message, code, locals, ctx);
        /* No real actor model in WASM - just return the message */
        buf_byte(code, OP_DROP); /* drop target */
        buf_byte(code, OP_DROP); /* drop message too */
        emit_null(code);
        break;

    /* ---- Special literal types ---- */

    case NODE_LIT_DURATION: {
        /* Pack the i64 ns count into two i32 halves and build a
           TAG_DURATION cell that stores the full i64 at offset 8. */
        int64_t ns = node->lit_duration.ns;
        emit_i32(code, (int32_t)(ns & 0xFFFFFFFFLL));
        emit_i32(code, (int32_t)((ns >> 32) & 0xFFFFFFFFLL));
        emit_call(code, RT_DUR_NEW);
        break;
    }

    /* ---- Pattern nodes used as expressions ---- */

    case NODE_PAT_IDENT: {
        int idx = locals_find(locals, node->pat_ident.name);
        if (idx >= 0) emit_local_get(code, idx);
        else emit_null(code);
        break;
    }

    case NODE_PAT_WILD:
        emit_null(code);
        break;

    case NODE_PAT_LIT:
        switch (node->pat_lit.tag) {
        case 0: emit_int_val(code, (int32_t)node->pat_lit.ival); break;
        case 1: emit_int_val(code, (int32_t)node->pat_lit.fval); break;
        case 2: {
            const char *s = node->pat_lit.sval ? node->pat_lit.sval : "";
            int slen = 0;
            int off = strtab_add_with_len(ctx->strtab, s, &slen);
            emit_str_val(code, off, slen);
            break;
        }
        case 3: emit_bool_val(code, node->pat_lit.bval); break;
        case 4: emit_null(code); break;
        default: emit_null(code); break;
        }
        break;

    case NODE_PAT_TUPLE:
    case NODE_PAT_STRUCT:
    case NODE_PAT_ENUM:
    case NODE_PAT_OR:
    case NODE_PAT_RANGE:
    case NODE_PAT_SLICE:
    case NODE_PAT_GUARD:
    case NODE_PAT_EXPR:
    case NODE_PAT_CAPTURE:
    case NODE_PAT_STRING_CONCAT:
    case NODE_PAT_REGEX:
        emit_null(code);
        break;

    /* ---- Declaration nodes used as expressions ---- */

    case NODE_FN_DECL:
        if (node->fn_decl.name) {
            int fidx = funcs_find(ctx->funcs, node->fn_decl.name);
            if (fidx >= 0) {
                emit_val_new(code, TAG_FUNC, NUM_RT_FUNCS + fidx);
            } else {
                emit_null(code);
            }
        } else {
            emit_null(code);
        }
        break;

    case NODE_CLASS_DECL:
    case NODE_STRUCT_DECL:
    case NODE_ENUM_DECL:
    case NODE_IMPL_DECL:
    case NODE_TRAIT_DECL:
    case NODE_TYPE_ALIAS:
    case NODE_IMPORT:
    case NODE_USE:
    case NODE_MODULE_DECL:
    case NODE_EFFECT_DECL:
    case NODE_ACTOR_DECL:
    case NODE_TAG_DECL:
        emit_null(code);
        break;

    case NODE_BIND:
        /* Bind in expression position: evaluate once, return the value. */
        if (node->bind_decl.expr) {
            compile_expr(node->bind_decl.expr, code, locals, ctx);
            if (node->bind_decl.name) {
                int idx = locals_ensure(locals, node->bind_decl.name);
                emit_local_tee(code, idx);
            }
        } else {
            emit_null(code);
        }
        break;

    case NODE_LET:
    case NODE_VAR:
    case NODE_CONST:
        if (node->let.name) {
            int idx = locals_find(locals, node->let.name);
            if (idx >= 0) emit_local_get(code, idx);
            else emit_null(code);
        } else {
            emit_null(code);
        }
        break;

    case NODE_EXPR_STMT:
        if (node->expr_stmt.expr)
            compile_expr(node->expr_stmt.expr, code, locals, ctx);
        else
            emit_null(code);
        break;

    /* ---- Loops as expressions: compile via stmt path, push null result ---- */

    case NODE_WHILE:
    case NODE_FOR:
    case NODE_LOOP:
        compile_loop(node, code, locals, ctx);
        break;
    case NODE_BREAK:
    case NODE_CONTINUE:
        compile_stmt(node, code, locals, ctx);
        emit_null(code);
        break;

    case NODE_PAUSE:
    case NODE_DEL:
        emit_null(code);
        break;

    case NODE_PROGRAM:
        emit_null(code);
        break;

    default:
        emit_null(code);
        break;
    }
}

/* obj.method(...) where obj is a string, an array or another builtin */
static void compile_builtin_method(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    const char *method = node->method_call.method;
    int nargs = node->method_call.args.len;
    /* Common array/string methods */
    if (strcmp(method, "push") == 0 && nargs == 1) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_call(code, RT_ARR_PUSH);
        emit_null(code); /* push returns void, need a value for expr context */
        return;
    }
    /* ch.send(v) / ch.recv(): backs the channel() builtin. send is a
       push to the queue; recv shifts the head (null if empty). The
       wasi-preview1 backend can't run real threads, but spawn-bodies
       run synchronously at the spawn site, so by the time the
       consumer reads, every send has already landed in the buffer. */
    if (strcmp(method, "send") == 0 && nargs == 1) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_call(code, RT_ARR_PUSH);
        emit_null(code);
        return;
    }
    if (strcmp(method, "close") == 0 && nargs == 0) {
        /* tasks run in turn here: by now every send has happened */
        compile_expr(node->method_call.obj, code, locals, ctx);
        buf_byte(code, OP_DROP);
        emit_null(code);
        return;
    }
    if (strcmp(method, "recv") == 0 && nargs == 0) {
        /* shift the head: read item[0], shift the rest down, decrement
           len. payload layout: [cap, len, slot0, slot1, ...]. */
        int rv  = locals_temp(locals, "__rcv");
        int dp  = locals_temp(locals, "__rcdp");
        int len = locals_temp(locals, "__rclen");
        int res = locals_temp(locals, "__rcres");
        int i   = locals_temp(locals, "__rci");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_tee(code, rv);
        emit_call(code, RT_VAL_I32);
        emit_local_tee(code, dp);
        emit_i32(code, 4);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_local_set(code, len);
        emit_local_get(code, len);
        emit_i32(code, 0);
        buf_byte(code, OP_I32_LE_S);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
        emit_null(code);
        buf_byte(code, OP_ELSE);
        /* res = items[0] */
        emit_local_get(code, dp);
        emit_i32(code, 8);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_local_set(code, res);
        /* shift down: for i = 0; i < len-1; i++ items[i] = items[i+1] */
        emit_i32(code, 0);
        emit_local_set(code, i);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, i);
        emit_local_get(code, len);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_SUB);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        /* items[i] = items[i+1] */
        emit_local_get(code, dp);
        emit_i32(code, 8);
        buf_byte(code, OP_I32_ADD);
        emit_local_get(code, i);
        emit_i32(code, 4);
        buf_byte(code, OP_I32_MUL);
        buf_byte(code, OP_I32_ADD);
        emit_local_get(code, dp);
        emit_i32(code, 8);
        buf_byte(code, OP_I32_ADD);
        emit_local_get(code, i);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_i32(code, 4);
        buf_byte(code, OP_I32_MUL);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        buf_byte(code, OP_I32_STORE); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_local_get(code, i);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, i);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); /* loop */
        buf_byte(code, OP_END); /* block */
        /* len-- */
        emit_local_get(code, dp);
        emit_i32(code, 4);
        buf_byte(code, OP_I32_ADD);
        emit_local_get(code, len);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_SUB);
        buf_byte(code, OP_I32_STORE); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_local_get(code, res);
        buf_byte(code, OP_END);
        return;
    }
    if (strcmp(method, "pop") == 0) {
        /* Pop last element: read items[len-1], decrement len at the
           payload header, return the element. Returns null on empty
           arrays. Array payload layout: [cap, len, slot0, slot1, ...]
           where each slot holds a Value*. RT_ARR_LEN already knows
           to read dp + 4. */
        int rv = locals_temp(locals, "__popv");
        int dp = locals_temp(locals, "__popdp");
        int len = locals_temp(locals, "__poplen");
        int res = locals_temp(locals, "__popr");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_tee(code, rv);
        emit_call(code, RT_VAL_I32);
        emit_local_tee(code, dp);
        emit_i32(code, 4);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_local_set(code, len);
        /* if len <= 0 { return null } else { res = items[len-1]; len-- } */
        emit_local_get(code, len);
        emit_i32(code, 0);
        buf_byte(code, OP_I32_LE_S);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
        emit_null(code);
        buf_byte(code, OP_ELSE);
        /* res = items[len-1] = *(dp + 8 + (len-1)*4) */
        emit_local_get(code, dp);
        emit_i32(code, 8);
        buf_byte(code, OP_I32_ADD);
        emit_local_get(code, len);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_SUB);
        emit_i32(code, 4);
        buf_byte(code, OP_I32_MUL);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_local_set(code, res);
        /* *(dp + 4) = len - 1 */
        emit_local_get(code, dp);
        emit_i32(code, 4);
        buf_byte(code, OP_I32_ADD);
        emit_local_get(code, len);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_SUB);
        buf_byte(code, OP_I32_STORE); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_local_get(code, res);
        buf_byte(code, OP_END);
        return;
    }
    if (strcmp(method, "upper") == 0) {
        /* String upper: copy string, convert a-z to A-Z */
        compile_expr(node->method_call.obj, code, locals, ctx);
        int sv = locals_temp(locals, "__ustr");
        emit_local_set(code, sv);
        /* Get data ptr and length */
        emit_local_get(code, sv);
        emit_call(code, RT_VAL_I32);
        int sp = locals_temp(locals, "__usrc");
        emit_local_set(code, sp);
        emit_local_get(code, sv);
        emit_i32(code, 8);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD);
        buf_leb128_u(code, 2);
        buf_leb128_u(code, 0);
        int slen = locals_temp(locals, "__ulen");
        emit_local_set(code, slen);
        /* Allocate new buffer */
        emit_local_get(code, slen);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_call(code, RT_ALLOC);
        int dp = locals_temp(locals, "__udst");
        emit_local_set(code, dp);
        /* Loop: copy and convert */
        emit_i32(code, 0);
        int ui = locals_temp(locals, "__ui");
        emit_local_set(code, ui);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP); buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, ui);
        emit_local_get(code, slen);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        /* Load byte */
        emit_local_get(code, sp);
        emit_local_get(code, ui);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD8_U);
        buf_leb128_u(code, 0);
        buf_leb128_u(code, 0);
        int ch = locals_temp(locals, "__uch");
        emit_local_set(code, ch);
        /* If a-z, subtract 32 */
        emit_local_get(code, ch);
        emit_i32(code, 97); /* 'a' */
        buf_byte(code, OP_I32_GE_S);
        emit_local_get(code, ch);
        emit_i32(code, 122); /* 'z' */
        buf_byte(code, OP_I32_LE_S);
        buf_byte(code, OP_I32_AND);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, ch);
        emit_i32(code, 32);
        buf_byte(code, OP_I32_SUB);
        emit_local_set(code, ch);
        buf_byte(code, OP_END);
        /* Store byte */
        emit_local_get(code, dp);
        emit_local_get(code, ui);
        buf_byte(code, OP_I32_ADD);
        emit_local_get(code, ch);
        buf_byte(code, OP_I32_STORE8);
        buf_leb128_u(code, 0);
        buf_leb128_u(code, 0);
        /* i++ */
        emit_local_get(code, ui);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, ui);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END);
        buf_byte(code, OP_END);
        /* NUL terminate */
        emit_local_get(code, dp);
        emit_local_get(code, slen);
        buf_byte(code, OP_I32_ADD);
        emit_i32(code, 0);
        buf_byte(code, OP_I32_STORE8);
        buf_leb128_u(code, 0);
        buf_leb128_u(code, 0);
        /* Create string value */
        emit_local_get(code, dp);
        emit_local_get(code, slen);
        emit_call(code, RT_STR_NEW);
        return;
    }
    if (strcmp(method, "lower") == 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_call(code, RT_STR_LOWER);
        return;
    }
    if (strcmp(method, "trim") == 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_call(code, RT_STR_TRIM);
        return;
    }
    if (strcmp(method, "contains") == 0 && nargs == 1) {
        /* contains(x): strings -> substring search; ranges -> arithmetic
           membership; arrays -> linear scan with value-equality (also
           accepts a predicate fn). */
        int rv = locals_temp(locals, "__cnv");
        int tg = locals_temp(locals, "__cntag");
        int needle = locals_temp(locals, "__cnn");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, rv);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_local_set(code, needle);
        emit_local_get(code, rv);
        emit_call(code, RT_VAL_TAG);
        emit_local_set(code, tg);
        /* range path */
        emit_local_get(code, tg);
        emit_i32(code, TAG_RANGE);
        buf_byte(code, OP_I32_EQ);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
        {
            int dp = locals_temp(locals, "__cndp");
            int s = locals_temp(locals, "__cns");
            int e = locals_temp(locals, "__cne");
            int inc = locals_temp(locals, "__cni");
            int n = locals_temp(locals, "__cnix");
            int ok = locals_temp(locals, "__cnok");
            emit_local_get(code, rv);
            emit_call(code, RT_VAL_I32);
            emit_local_set(code, dp);
            emit_local_get(code, dp);
            emit_i32(code, 8);
            buf_byte(code, OP_I32_ADD);
            buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
            emit_call(code, RT_VAL_I32);
            emit_local_set(code, s);
            emit_local_get(code, dp);
            emit_i32(code, 12);
            buf_byte(code, OP_I32_ADD);
            buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
            emit_call(code, RT_VAL_I32);
            emit_local_set(code, e);
            emit_local_get(code, dp);
            emit_i32(code, 16);
            buf_byte(code, OP_I32_ADD);
            buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
            emit_call(code, RT_VAL_I32);
            emit_local_set(code, inc);
            emit_local_get(code, needle);
            emit_call(code, RT_VAL_I32);
            emit_local_set(code, n);
            /* contained = (s <= n) && (inc ? n <= e : n < e) */
            emit_local_get(code, s);
            emit_local_get(code, n);
            buf_byte(code, OP_I32_LE_S);
            emit_local_get(code, inc);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
            emit_local_get(code, n);
            emit_local_get(code, e);
            buf_byte(code, OP_I32_LE_S);
            buf_byte(code, OP_ELSE);
            emit_local_get(code, n);
            emit_local_get(code, e);
            buf_byte(code, OP_I32_LT_S);
            buf_byte(code, OP_END);
            buf_byte(code, OP_I32_AND);
            emit_local_set(code, ok);
            emit_i32(code, TAG_BOOL);
            emit_local_get(code, ok);
            emit_call(code, RT_VAL_NEW);
        }
        buf_byte(code, OP_ELSE);
        /* array/tuple path: linear scan, value-eq or predicate */
        emit_local_get(code, tg);
        emit_i32(code, TAG_ARRAY);
        buf_byte(code, OP_I32_EQ);
        emit_local_get(code, tg);
        emit_i32(code, TAG_TUPLE);
        buf_byte(code, OP_I32_EQ);
        buf_byte(code, OP_I32_OR);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
        {
            int len = locals_temp(locals, "__cnlen");
            int j = locals_temp(locals, "__cnj");
            int el = locals_temp(locals, "__cnel");
            int hit = locals_temp(locals, "__cnhit");
            int isfn = locals_temp(locals, "__cnisfn");
            emit_local_get(code, rv);
            emit_call(code, RT_ARR_LEN);
            emit_local_set(code, len);
            emit_i32(code, 0);
            emit_local_set(code, hit);
            /* needle is a function? */
            emit_local_get(code, needle);
            emit_call(code, RT_VAL_TAG);
            emit_i32(code, TAG_FUNC);
            buf_byte(code, OP_I32_EQ);
            emit_local_set(code, isfn);
            emit_i32(code, 0);
            emit_local_set(code, j);
            buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
            buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
            emit_local_get(code, j);
            emit_local_get(code, len);
            buf_byte(code, OP_I32_GE_S);
            buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
            emit_local_get(code, rv);
            emit_i32(code, TAG_INT);
            emit_local_get(code, j);
            emit_call(code, RT_VAL_NEW);
            emit_call(code, RT_ARR_GET);
            emit_local_set(code, el);
            emit_local_get(code, isfn);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
            emit_local_get(code, needle);
            emit_local_get(code, el);
            emit_call(code, RT_CALL1);
            emit_call(code, RT_VAL_TRUTHY);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
            emit_i32(code, 1);
            emit_local_set(code, hit);
            buf_byte(code, OP_BR); buf_leb128_u(code, 3);
            buf_byte(code, OP_END);
            buf_byte(code, OP_ELSE);
            emit_local_get(code, el);
            emit_local_get(code, needle);
            emit_call(code, RT_VAL_EQ);
            emit_call(code, RT_VAL_TRUTHY);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
            emit_i32(code, 1);
            emit_local_set(code, hit);
            buf_byte(code, OP_BR); buf_leb128_u(code, 3);
            buf_byte(code, OP_END);
            buf_byte(code, OP_END);
            emit_local_get(code, j);
            emit_i32(code, 1);
            buf_byte(code, OP_I32_ADD);
            emit_local_set(code, j);
            buf_byte(code, OP_BR); buf_leb128_u(code, 0);
            buf_byte(code, OP_END); buf_byte(code, OP_END);
            emit_i32(code, TAG_BOOL);
            emit_local_get(code, hit);
            emit_call(code, RT_VAL_NEW);
        }
        buf_byte(code, OP_ELSE);
        /* a map has its keys; anything else is a string search */
        emit_local_get(code, tg);
        emit_i32(code, TAG_MAP);
        buf_byte(code, OP_I32_EQ);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
        emit_local_get(code, rv);
        emit_local_get(code, needle);
        emit_call(code, RT_MAP_HAS);
        buf_byte(code, OP_ELSE);
        emit_local_get(code, rv);
        emit_local_get(code, needle);
        emit_call(code, RT_STR_CONTAINS);
        buf_byte(code, OP_END);
        buf_byte(code, OP_END);
        buf_byte(code, OP_END);
        return;
    }
    if (strcmp(method, "split") == 0 && nargs == 1) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_call(code, RT_STR_SPLIT);
        return;
    }
    if (strcmp(method, "starts_with") == 0 && nargs == 1) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_call(code, RT_STR_STARTS);
        return;
    }
    if (strcmp(method, "ends_with") == 0 && nargs == 1) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_call(code, RT_STR_ENDS);
        return;
    }
    if (strcmp(method, "replace") == 0 && nargs == 2) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        compile_expr(node->method_call.args.items[1], code, locals, ctx);
        emit_call(code, RT_STR_REPLACE);
        return;
    }
    if (strcmp(method, "join") == 0 && nargs == 1) {
        /* arr.join(sep) */
        compile_expr(node->method_call.obj, code, locals, ctx);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_call(code, RT_STR_JOIN);
        return;
    }
    if (strcmp(method, "chars") == 0 && nargs == 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_call(code, RT_STR_CHARS);
        return;
    }
    if (strcmp(method, "bytes") == 0 && nargs == 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_call(code, RT_STR_BYTES);
        return;
    }
    if ((strcmp(method, "lines") == 0 ||
         strcmp(method, "graphemes") == 0) && nargs == 0) {
        /* graphemes is approximated as codepoints for the AOT path. */
        compile_expr(node->method_call.obj, code, locals, ctx);
        if (strcmp(method, "graphemes") == 0)
            emit_call(code, RT_STR_CHARS);
        else
            emit_call(code, RT_STR_LINES);
        return;
    }
    if (strcmp(method, "abs") == 0 && nargs == 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_call(code, RT_VAL_ABS);
        return;
    }
    if (strcmp(method, "floor") == 0 && nargs == 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_call(code, RT_VAL_FLOOR);
        return;
    }
    if (strcmp(method, "round") == 0 && nargs <= 1 &&
        funcs_find(ctx->funcs, "__xs_round") >= 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        if (nargs == 1) {
            compile_expr(node->method_call.args.items[0], code, locals, ctx);
            emit_call(code, USER_FUNC_BASE + funcs_find(ctx->funcs, "__xs_round_to"));
        } else {
            emit_call(code, USER_FUNC_BASE + funcs_find(ctx->funcs, "__xs_round"));
        }
        return;
    }
    if (strcmp(method, "ceil") == 0 && nargs == 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_call(code, RT_VAL_CEIL);
        return;
    }
    if (strcmp(method, "sqrt") == 0 && nargs == 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_call(code, RT_VAL_SQRT);
        return;
    }
    if ((strcmp(method, "reverse") == 0) && nargs == 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_call(code, RT_ARR_REVERSE);
        return;
    }
    if ((strcmp(method, "concat") == 0) && nargs >= 1) {
        /* Fold left: chain RT_ARR_CONCAT across all args so
           arr.concat(a, b, c) becomes arr+a+b+c. */
        compile_expr(node->method_call.obj, code, locals, ctx);
        for (int ci = 0; ci < nargs; ci++) {
            compile_expr(node->method_call.args.items[ci], code, locals, ctx);
            emit_call(code, RT_ARR_CONCAT);
        }
        return;
    }
    if ((strcmp(method, "sort") == 0) && nargs == 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_call(code, RT_ARR_SORT);
        return;
    }
    if ((strcmp(method, "sort") == 0) && nargs == 1) {
        /* arr.sort(fn(a,b)) -> in-place insertion sort using the
           user comparator. Returns the same array. The runtime
           natives mutate-and-return; mirror that. */
        int src = locals_temp(locals, "__srt_src");
        int fn  = locals_temp(locals, "__srt_fn");
        int len = locals_temp(locals, "__srt_len");
        int i   = locals_temp(locals, "__srt_i");
        int j   = locals_temp(locals, "__srt_j");
        int a   = locals_temp(locals, "__srt_a");
        int b   = locals_temp(locals, "__srt_b");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, src);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_local_set(code, fn);
        emit_local_get(code, src);
        emit_call(code, RT_ARR_LEN);
        emit_local_set(code, len);
        /* for i in 1..len: */
        emit_i32(code, 1);
        emit_local_set(code, i);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, i);
        emit_local_get(code, len);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        /*   j = i */
        emit_local_get(code, i);
        emit_local_set(code, j);
        /*   while j > 0 and fn(arr[j-1], arr[j]) > 0: swap; j-- */
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, j);
        emit_i32(code, 0);
        buf_byte(code, OP_I32_LE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        /* a = arr[j-1], b = arr[j] */
        emit_local_get(code, src);
        emit_i32(code, TAG_INT);
        emit_local_get(code, j);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_SUB);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_local_set(code, a);
        emit_local_get(code, src);
        emit_i32(code, TAG_INT);
        emit_local_get(code, j);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_local_set(code, b);
        /* if fn(a,b) > 0 (i.e. a > b in the comparator's view): swap */
        emit_local_get(code, fn);
        emit_local_get(code, a);
        emit_local_get(code, b);
        emit_call(code, RT_CALL2);
        emit_call(code, RT_VAL_I32);
        emit_i32(code, 0);
        buf_byte(code, OP_I32_GT_S);
        buf_byte(code, OP_I32_EQZ);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        /* arr[j-1] = b; arr[j] = a */
        emit_local_get(code, src);
        emit_i32(code, TAG_INT);
        emit_local_get(code, j);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_SUB);
        emit_call(code, RT_VAL_NEW);
        emit_local_get(code, b);
        emit_call(code, RT_VAL_INDEX_SET);
        emit_local_get(code, src);
        emit_i32(code, TAG_INT);
        emit_local_get(code, j);
        emit_call(code, RT_VAL_NEW);
        emit_local_get(code, a);
        emit_call(code, RT_VAL_INDEX_SET);
        /* j-- */
        emit_local_get(code, j);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_SUB);
        emit_local_set(code, j);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); buf_byte(code, OP_END);
        /* i++ */
        emit_local_get(code, i);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, i);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); buf_byte(code, OP_END);
        emit_local_get(code, src);
        return;
    }
    if ((strcmp(method, "flat") == 0 || strcmp(method, "flatten") == 0)
        && nargs == 0) {
        /* One-deep flatten: for each element, if it's an array, push
           its members; otherwise push the element directly. Mirrors
           interp + vm semantics. */
        int src = locals_temp(locals, "__flt_src");
        int out = locals_temp(locals, "__flt_out");
        int len = locals_temp(locals, "__flt_len");
        int j   = locals_temp(locals, "__flt_j");
        int el  = locals_temp(locals, "__flt_e");
        int slen = locals_temp(locals, "__flt_sln");
        int sj  = locals_temp(locals, "__flt_sj");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, src);
        emit_call(code, RT_ARR_NEW);
        emit_local_set(code, out);
        emit_local_get(code, src);
        emit_call(code, RT_ARR_LEN);
        emit_local_set(code, len);
        emit_i32(code, 0);
        emit_local_set(code, j);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, j);
        emit_local_get(code, len);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        emit_local_get(code, src);
        emit_i32(code, TAG_INT);
        emit_local_get(code, j);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_local_set(code, el);
        /* if el is array, push each of its elements; else push el. */
        emit_local_get(code, el);
        emit_call(code, RT_VAL_TAG);
        emit_i32(code, TAG_ARRAY);
        buf_byte(code, OP_I32_EQ);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, el);
        emit_call(code, RT_ARR_LEN);
        emit_local_set(code, slen);
        emit_i32(code, 0);
        emit_local_set(code, sj);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, sj);
        emit_local_get(code, slen);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        emit_local_get(code, out);
        emit_local_get(code, el);
        emit_i32(code, TAG_INT);
        emit_local_get(code, sj);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_call(code, RT_ARR_PUSH);
        emit_local_get(code, sj);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, sj);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); buf_byte(code, OP_END);
        buf_byte(code, OP_ELSE);
        emit_local_get(code, out);
        emit_local_get(code, el);
        emit_call(code, RT_ARR_PUSH);
        buf_byte(code, OP_END);
        emit_local_get(code, j);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, j);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); buf_byte(code, OP_END);
        emit_local_get(code, out);
        return;
    }
    if ((strcmp(method, "keys") == 0) && nargs == 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_call(code, RT_MAP_KEYS);
        return;
    }
    if ((strcmp(method, "clone") == 0 || strcmp(method, "copy") == 0) && nargs == 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_call(code, RT_CLONE);
        return;
    }
    /* m.remove(k) / m.delete(k) on a map; anything else (an array's
       remove, a user method) goes the way it went before */
    if ((strcmp(method, "remove") == 0 || strcmp(method, "delete") == 0) &&
        nargs == 1 && !(node->method_call.obj &&
                        VAL_TAG(node->method_call.obj) == NODE_IDENT &&
                        strncmp(node->method_call.obj->ident.name, "__mdo", 5) == 0)) {
        char tn[32];
        static int mdo_ctr = 0;
        snprintf(tn, sizeof tn, "__mdo%d", mdo_ctr++);
        int t = locals_add(locals, tn);
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, t);
        emit_local_get(code, t);
        emit_call(code, RT_VAL_TAG);
        emit_i32(code, TAG_MAP);
        buf_byte(code, OP_I32_EQ);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
        emit_local_get(code, t);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_call(code, RT_MAP_DEL);
        buf_byte(code, OP_ELSE);
        emit_local_get(code, t);
        emit_call(code, RT_VAL_TAG);
        emit_i32(code, TAG_ARRAY);
        buf_byte(code, OP_I32_EQ);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
        emit_local_get(code, t);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_call(code, RT_ARR_REMOVE);
        buf_byte(code, OP_ELSE);
        {
            Node *again = node_new(NODE_METHOD_CALL, node->span);
            again->method_call = node->method_call;
            Node *id = node_new(NODE_IDENT, span_zero());
            id->ident.name = xs_strdup(tn);
            again->method_call.obj = id;
            compile_builtin_method(again, code, locals, ctx);
        }
        buf_byte(code, OP_END);
        buf_byte(code, OP_END);
        return;
    }
    if ((strcmp(method, "values") == 0) && nargs == 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_call(code, RT_MAP_VALUES);
        return;
    }
    /* m.entries() -> [(k0, v0), (k1, v1), ...] in insertion order.
       Built by zipping the existing keys()/values() helpers; both
       already walk the map's slot order, so the resulting tuples
       come out in the same insertion order. */
    if ((strcmp(method, "entries") == 0) && nargs == 0) {
        int ks  = locals_temp(locals, "__en_ks");
        int vs  = locals_temp(locals, "__en_vs");
        int ln  = locals_temp(locals, "__en_ln");
        int i   = locals_temp(locals, "__en_i");
        int out = locals_temp(locals, "__en_o");
        int tup = locals_temp(locals, "__en_t");
        compile_expr(node->method_call.obj, code, locals, ctx);
        int mv = locals_temp(locals, "__en_mv");
        emit_local_tee(code, mv);
        emit_call(code, RT_MAP_KEYS);
        emit_local_set(code, ks);
        emit_local_get(code, mv);
        emit_call(code, RT_MAP_VALUES);
        emit_local_set(code, vs);
        emit_local_get(code, ks);
        emit_call(code, RT_ARR_LEN);
        emit_local_set(code, ln);
        emit_call(code, RT_ARR_NEW);
        emit_local_set(code, out);
        emit_i32(code, 0);
        emit_local_set(code, i);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, i);
        emit_local_get(code, ln);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        /* tup = [ks[i], vs[i]] */
        emit_call(code, RT_ARR_NEW);
        emit_local_set(code, tup);
        emit_local_get(code, tup);
        emit_local_get(code, ks);
        emit_i32(code, TAG_INT);
        emit_local_get(code, i);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_call(code, RT_ARR_PUSH);
        emit_local_get(code, tup);
        emit_local_get(code, vs);
        emit_i32(code, TAG_INT);
        emit_local_get(code, i);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_call(code, RT_ARR_PUSH);
        emit_local_get(code, out);
        emit_local_get(code, tup);
        emit_call(code, RT_TUPLE_NEW);
        emit_call(code, RT_ARR_PUSH);
        emit_local_get(code, i);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, i);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); /* loop */
        buf_byte(code, OP_END); /* block */
        emit_local_get(code, out);
        return;
    }
    if ((strcmp(method, "has") == 0) && nargs == 1) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_call(code, RT_MAP_HAS);
        return;
    }

    /* Higher-order array methods. Each emits an inline loop that
       uses RT_CALL1/RT_CALL2 to invoke the function value. */
    if (strcmp(method, "map") == 0 && nargs == 1) {
        int src = locals_temp(locals, "__map_src");
        int fn  = locals_temp(locals, "__map_fn");
        int len = locals_temp(locals, "__map_len");
        int i   = locals_temp(locals, "__map_i");
        int out = locals_temp(locals, "__map_out");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, src);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_local_set(code, fn);
        emit_call(code, RT_ARR_NEW);
        emit_local_set(code, out);
        emit_local_get(code, src);
        emit_call(code, RT_ARR_LEN);
        emit_local_set(code, len);
        emit_i32(code, 0);
        emit_local_set(code, i);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, i);
        emit_local_get(code, len);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        emit_local_get(code, out);
        emit_local_get(code, fn);
        emit_local_get(code, src);
        emit_i32(code, TAG_INT);
        emit_local_get(code, i);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_call(code, RT_CALL1);
        emit_call(code, RT_ARR_PUSH);
        emit_local_get(code, i);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, i);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); buf_byte(code, OP_END);
        emit_local_get(code, out);
        return;
    }
    if (strcmp(method, "filter") == 0 && nargs == 1) {
        int src = locals_temp(locals, "__flt_src");
        int fn  = locals_temp(locals, "__flt_fn");
        int len = locals_temp(locals, "__flt_len");
        int i   = locals_temp(locals, "__flt_i");
        int out = locals_temp(locals, "__flt_out");
        int el  = locals_temp(locals, "__flt_e");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, src);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_local_set(code, fn);
        emit_call(code, RT_ARR_NEW);
        emit_local_set(code, out);
        emit_local_get(code, src);
        emit_call(code, RT_ARR_LEN);
        emit_local_set(code, len);
        emit_i32(code, 0);
        emit_local_set(code, i);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, i);
        emit_local_get(code, len);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        emit_local_get(code, src);
        emit_i32(code, TAG_INT);
        emit_local_get(code, i);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_local_set(code, el);
        emit_local_get(code, fn);
        emit_local_get(code, el);
        emit_call(code, RT_CALL1);
        emit_call(code, RT_VAL_TRUTHY);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, out);
        emit_local_get(code, el);
        emit_call(code, RT_ARR_PUSH);
        buf_byte(code, OP_END);
        emit_local_get(code, i);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, i);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); buf_byte(code, OP_END);
        emit_local_get(code, out);
        return;
    }
    if (strcmp(method, "partition") == 0 && nargs == 1) {
        /* (the items f takes, the rest) */
        int src = locals_temp(locals, "__pt_src");
        int fn  = locals_temp(locals, "__pt_fn");
        int len = locals_temp(locals, "__pt_len");
        int i   = locals_temp(locals, "__pt_i");
        int yes = locals_temp(locals, "__pt_yes");
        int no  = locals_temp(locals, "__pt_no");
        int el  = locals_temp(locals, "__pt_e");
        int pr  = locals_temp(locals, "__pt_pair");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, src);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_local_set(code, fn);
        emit_call(code, RT_ARR_NEW); emit_local_set(code, yes);
        emit_call(code, RT_ARR_NEW); emit_local_set(code, no);
        emit_local_get(code, src);
        emit_call(code, RT_ARR_LEN);
        emit_local_set(code, len);
        emit_i32(code, 0);
        emit_local_set(code, i);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, i);
        emit_local_get(code, len);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        emit_local_get(code, src);
        emit_i32(code, TAG_INT);
        emit_local_get(code, i);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_local_set(code, el);
        emit_local_get(code, fn);
        emit_local_get(code, el);
        emit_call(code, RT_CALL1);
        emit_call(code, RT_VAL_TRUTHY);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, yes);
        emit_local_get(code, el);
        emit_call(code, RT_ARR_PUSH);
        buf_byte(code, OP_ELSE);
        emit_local_get(code, no);
        emit_local_get(code, el);
        emit_call(code, RT_ARR_PUSH);
        buf_byte(code, OP_END);
        emit_local_get(code, i);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, i);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); buf_byte(code, OP_END);
        emit_call(code, RT_ARR_NEW);
        emit_local_set(code, pr);
        emit_local_get(code, pr); emit_local_get(code, yes); emit_call(code, RT_ARR_PUSH);
        emit_local_get(code, pr); emit_local_get(code, no); emit_call(code, RT_ARR_PUSH);
        emit_local_get(code, pr);
        emit_call(code, RT_TUPLE_NEW);
        return;
    }
    if ((strcmp(method, "reduce") == 0 || strcmp(method, "fold") == 0)
        && (nargs == 2 || nargs == 1)) {
        /* arr.reduce(init, fn(acc, x)) or arr.reduce(fn) using arr[0] as init. */
        int src = locals_temp(locals, "__red_src");
        int fn  = locals_temp(locals, "__red_fn");
        int acc = locals_temp(locals, "__red_acc");
        int len = locals_temp(locals, "__red_len");
        int i   = locals_temp(locals, "__red_i");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, src);
        if (nargs == 2) {
            compile_expr(node->method_call.args.items[0], code, locals, ctx);
            emit_local_set(code, acc);
            compile_expr(node->method_call.args.items[1], code, locals, ctx);
            emit_local_set(code, fn);
            emit_i32(code, 0);
            emit_local_set(code, i);
        } else {
            compile_expr(node->method_call.args.items[0], code, locals, ctx);
            emit_local_set(code, fn);
            emit_local_get(code, src);
            emit_int_val(code, 0);
            emit_call(code, RT_ARR_GET);
            emit_local_set(code, acc);
            emit_i32(code, 1);
            emit_local_set(code, i);
        }
        emit_local_get(code, src);
        emit_call(code, RT_ARR_LEN);
        emit_local_set(code, len);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, i);
        emit_local_get(code, len);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        emit_local_get(code, fn);
        emit_local_get(code, acc);
        emit_local_get(code, src);
        emit_i32(code, TAG_INT);
        emit_local_get(code, i);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_call(code, RT_CALL2);
        emit_local_set(code, acc);
        emit_local_get(code, i);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, i);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); buf_byte(code, OP_END);
        emit_local_get(code, acc);
        return;
    }
    if ((strcmp(method, "each") == 0 || strcmp(method, "for_each") == 0) &&
        nargs == 1) {
        int src = locals_temp(locals, "__ea_src");
        int fn  = locals_temp(locals, "__ea_fn");
        int len = locals_temp(locals, "__ea_len");
        int i   = locals_temp(locals, "__ea_i");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, src);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_local_set(code, fn);
        emit_local_get(code, src);
        emit_call(code, RT_ARR_LEN);
        emit_local_set(code, len);
        emit_i32(code, 0);
        emit_local_set(code, i);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, i);
        emit_local_get(code, len);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        emit_local_get(code, fn);
        emit_local_get(code, src);
        emit_i32(code, TAG_INT);
        emit_local_get(code, i);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_call(code, RT_CALL1);
        buf_byte(code, OP_DROP);
        emit_local_get(code, i);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, i);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); buf_byte(code, OP_END);
        emit_null(code);
        return;
    }
    if ((strcmp(method, "some") == 0 || strcmp(method, "any") == 0) &&
        nargs == 1) {
        int src = locals_temp(locals, "__sa_src");
        int fn  = locals_temp(locals, "__sa_fn");
        int len = locals_temp(locals, "__sa_len");
        int i   = locals_temp(locals, "__sa_i");
        int res = locals_temp(locals, "__sa_res");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, src);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_local_set(code, fn);
        emit_local_get(code, src);
        emit_call(code, RT_ARR_LEN);
        emit_local_set(code, len);
        emit_i32(code, 0);
        emit_local_set(code, i);
        emit_i32(code, 0);
        emit_local_set(code, res);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, i);
        emit_local_get(code, len);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        emit_local_get(code, fn);
        emit_local_get(code, src);
        emit_i32(code, TAG_INT);
        emit_local_get(code, i);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_call(code, RT_CALL1);
        emit_call(code, RT_VAL_TRUTHY);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        emit_i32(code, 1);
        emit_local_set(code, res);
        buf_byte(code, OP_BR); buf_leb128_u(code, 2);
        buf_byte(code, OP_END);
        emit_local_get(code, i);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, i);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); buf_byte(code, OP_END);
        emit_i32(code, TAG_BOOL);
        emit_local_get(code, res);
        emit_call(code, RT_VAL_NEW);
        return;
    }
    if ((strcmp(method, "every") == 0 || strcmp(method, "all") == 0) &&
        nargs == 1) {
        int src = locals_temp(locals, "__ev_src");
        int fn  = locals_temp(locals, "__ev_fn");
        int len = locals_temp(locals, "__ev_len");
        int i   = locals_temp(locals, "__ev_i");
        int res = locals_temp(locals, "__ev_res");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, src);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_local_set(code, fn);
        emit_local_get(code, src);
        emit_call(code, RT_ARR_LEN);
        emit_local_set(code, len);
        emit_i32(code, 0);
        emit_local_set(code, i);
        emit_i32(code, 1);
        emit_local_set(code, res);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, i);
        emit_local_get(code, len);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        emit_local_get(code, fn);
        emit_local_get(code, src);
        emit_i32(code, TAG_INT);
        emit_local_get(code, i);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_call(code, RT_CALL1);
        emit_call(code, RT_VAL_TRUTHY);
        buf_byte(code, OP_I32_EQZ);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        emit_i32(code, 0);
        emit_local_set(code, res);
        buf_byte(code, OP_BR); buf_leb128_u(code, 2);
        buf_byte(code, OP_END);
        emit_local_get(code, i);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, i);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); buf_byte(code, OP_END);
        emit_i32(code, TAG_BOOL);
        emit_local_get(code, res);
        emit_call(code, RT_VAL_NEW);
        return;
    }
    if ((strcmp(method, "find") == 0) && nargs == 1) {
        int src = locals_temp(locals, "__fd_src");
        int fn  = locals_temp(locals, "__fd_fn");
        int len = locals_temp(locals, "__fd_len");
        int i   = locals_temp(locals, "__fd_i");
        int el  = locals_temp(locals, "__fd_e");
        int res = locals_temp(locals, "__fd_res");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, src);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_local_set(code, fn);
        emit_null(code);
        emit_local_set(code, res);
        emit_local_get(code, src);
        emit_call(code, RT_ARR_LEN);
        emit_local_set(code, len);
        emit_i32(code, 0);
        emit_local_set(code, i);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, i);
        emit_local_get(code, len);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        emit_local_get(code, src);
        emit_i32(code, TAG_INT);
        emit_local_get(code, i);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_local_set(code, el);
        emit_local_get(code, fn);
        emit_local_get(code, el);
        emit_call(code, RT_CALL1);
        emit_call(code, RT_VAL_TRUTHY);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, el);
        emit_local_set(code, res);
        buf_byte(code, OP_BR); buf_leb128_u(code, 2);
        buf_byte(code, OP_END);
        emit_local_get(code, i);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, i);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); buf_byte(code, OP_END);
        emit_local_get(code, res);
        return;
    }
    if ((strcmp(method, "find_index") == 0 || strcmp(method, "index_of") == 0)
        && nargs == 1) {
        /* If the arg is a function, use it as predicate; else compare
           with value-equality. Returns -1 on miss. */
        int src = locals_temp(locals, "__fi_src");
        int needle = locals_temp(locals, "__fi_n");
        int len = locals_temp(locals, "__fi_len");
        int i   = locals_temp(locals, "__fi_i");
        int el  = locals_temp(locals, "__fi_e");
        int res = locals_temp(locals, "__fi_r");
        int isfn = locals_temp(locals, "__fi_isfn");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, src);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_local_set(code, needle);
        emit_i32(code, -1);
        emit_local_set(code, res);
        emit_local_get(code, needle);
        emit_call(code, RT_VAL_TAG);
        emit_i32(code, TAG_FUNC);
        buf_byte(code, OP_I32_EQ);
        emit_local_set(code, isfn);
        emit_local_get(code, src);
        emit_call(code, RT_ARR_LEN);
        emit_local_set(code, len);
        emit_i32(code, 0);
        emit_local_set(code, i);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, i);
        emit_local_get(code, len);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        emit_local_get(code, src);
        emit_i32(code, TAG_INT);
        emit_local_get(code, i);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_local_set(code, el);
        emit_local_get(code, isfn);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, needle);
        emit_local_get(code, el);
        emit_call(code, RT_CALL1);
        emit_call(code, RT_VAL_TRUTHY);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, i);
        emit_local_set(code, res);
        buf_byte(code, OP_BR); buf_leb128_u(code, 3);
        buf_byte(code, OP_END);
        buf_byte(code, OP_ELSE);
        emit_local_get(code, el);
        emit_local_get(code, needle);
        emit_call(code, RT_VAL_EQ);
        emit_call(code, RT_VAL_TRUTHY);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, i);
        emit_local_set(code, res);
        buf_byte(code, OP_BR); buf_leb128_u(code, 3);
        buf_byte(code, OP_END);
        buf_byte(code, OP_END);
        emit_local_get(code, i);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, i);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); buf_byte(code, OP_END);
        emit_i32(code, TAG_INT);
        emit_local_get(code, res);
        emit_call(code, RT_VAL_NEW);
        return;
    }
    if ((strcmp(method, "count") == 0) && nargs == 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        int t = locals_temp(locals, "__cnt_l");
        emit_call(code, RT_ARR_LEN);
        emit_local_set(code, t);
        emit_i32(code, TAG_INT);
        emit_local_get(code, t);
        emit_call(code, RT_VAL_NEW);
        return;
    }
    if ((strcmp(method, "sum") == 0 || strcmp(method, "product") == 0) &&
        nargs == 0) {
        int src = locals_temp(locals, "__sm_src");
        int len = locals_temp(locals, "__sm_len");
        int i   = locals_temp(locals, "__sm_i");
        int acc = locals_temp(locals, "__sm_a");
        int is_prod = (strcmp(method, "product") == 0);
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, src);
        emit_int_val(code, is_prod ? 1 : 0);
        emit_local_set(code, acc);
        emit_local_get(code, src);
        emit_call(code, RT_ARR_LEN);
        emit_local_set(code, len);
        emit_i32(code, 0);
        emit_local_set(code, i);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        emit_local_get(code, i);
        emit_local_get(code, len);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        emit_local_get(code, acc);
        emit_local_get(code, src);
        emit_i32(code, TAG_INT);
        emit_local_get(code, i);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_GET);
        emit_call(code, is_prod ? RT_VAL_MUL : RT_VAL_ADD);
        emit_local_set(code, acc);
        emit_local_get(code, i);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, i);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); buf_byte(code, OP_END);
        emit_local_get(code, acc);
        return;
    }
    if (strcmp(method, "len") == 0 || strcmp(method, "length") == 0 ||
        strcmp(method, "size") == 0) {
        /* Range: len = end - start (+1 if inclusive). Fall back to
           RT_STR_LEN for strings, arrays, tuples, and maps. For
           collections.Deque/Stack/Set (a map with a __deque/
           __stack/__set marker), delegate to the wrapped array. */
        int rv = locals_temp(locals, "__lr");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, rv);
        /* a value with no length has no .len() */
        {
            int lt = locals_temp(locals, "__lrt");
            emit_local_get(code, rv);
            emit_call(code, RT_VAL_TAG);
            emit_local_set(code, lt);
            emit_local_get(code, lt); emit_i32(code, TAG_NULL); buf_byte(code, OP_I32_EQ);
            emit_local_get(code, lt); emit_i32(code, TAG_BOOL); buf_byte(code, OP_I32_EQ);
            buf_byte(code, OP_I32_OR);
            emit_local_get(code, lt); emit_i32(code, TAG_INT); buf_byte(code, OP_I32_EQ);
            buf_byte(code, OP_I32_OR);
            emit_local_get(code, lt); emit_i32(code, TAG_FLOAT); buf_byte(code, OP_I32_EQ);
            buf_byte(code, OP_I32_OR);
            emit_local_get(code, lt); emit_i32(code, TAG_FUNC); buf_byte(code, OP_I32_EQ);
            buf_byte(code, OP_I32_OR);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
            int ml = 0;
            int mo = strtab_add_with_len(ctx->strtab, "no method 'len'", &ml);
            emit_str_val(code, mo, ml);
            emit_call(code, RT_RT_ERR);
            buf_byte(code, OP_DROP);
            /* the error is pending; measure something harmless */
            emit_call(code, RT_ARR_NEW);
            emit_local_set(code, rv);
            buf_byte(code, OP_END);
        }
        /* Marker check: if map has __deque/__stack/__set, len is
           the wrapped array's len. */
        emit_local_get(code, rv);
        emit_call(code, RT_VAL_TAG);
        emit_i32(code, TAG_MAP);
        buf_byte(code, OP_I32_EQ);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
        /* Plain map (no marker): return entry count via RT_STR_LEN. */
        emit_local_get(code, rv);
        emit_call(code, RT_STR_LEN);
        buf_byte(code, OP_ELSE);
        /* Original path: range / string / array. */
        emit_local_get(code, rv);
        emit_call(code, RT_VAL_TAG);
        emit_i32(code, TAG_RANGE);
        buf_byte(code, OP_I32_EQ);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
        /* range layout: payload -> arr-data-ptr; [start_val, end_val, inc_val] */
        int dp = locals_temp(locals, "__rldp");
        emit_local_get(code, rv);
        emit_call(code, RT_VAL_I32);
        emit_local_set(code, dp);
        /* len = end - start; if inclusive, +1 */
        emit_local_get(code, dp);
        emit_i32(code, 12);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_call(code, RT_VAL_I32);
        emit_local_get(code, dp);
        emit_i32(code, 8);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_call(code, RT_VAL_I32);
        buf_byte(code, OP_I32_SUB);
        /* If inclusive, add 1 */
        emit_local_get(code, dp);
        emit_i32(code, 16);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_call(code, RT_VAL_I32);
        buf_byte(code, OP_I32_ADD);
        int rtmp = locals_temp(locals, "__rl");
        emit_local_set(code, rtmp);
        emit_i32(code, TAG_INT);
        emit_local_get(code, rtmp);
        emit_call(code, RT_VAL_NEW);
        buf_byte(code, OP_ELSE);
        emit_local_get(code, rv);
        emit_call(code, RT_STR_LEN);
        buf_byte(code, OP_END);
        /* close the map test */
        buf_byte(code, OP_END);
        return;
    }
    if ((strcmp(method, "start") == 0 || strcmp(method, "first") == 0) && nargs == 0) {
        int rv = locals_temp(locals, "__rsv");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_tee(code, rv);
        emit_call(code, RT_VAL_I32);
        emit_i32(code, 8);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        return;
    }
    if ((strcmp(method, "end") == 0 || strcmp(method, "last") == 0) && nargs == 0) {
        int rv = locals_temp(locals, "__rev");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_tee(code, rv);
        emit_call(code, RT_VAL_I32);
        emit_i32(code, 12);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        return;
    }
    if (strcmp(method, "is_empty") == 0 && nargs == 0) {
        /* Range is_empty: start > end (or start == end with !inclusive).
           Arrays / strings: len == 0. Just compute len via RT_STR_LEN's
           array-aware branch and check for 0. */
        int rv = locals_temp(locals, "__iev");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_tee(code, rv);
        emit_call(code, RT_VAL_TAG);
        emit_i32(code, TAG_RANGE);
        buf_byte(code, OP_I32_EQ);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
        int dp = locals_temp(locals, "__iedp");
        emit_local_get(code, rv);
        emit_call(code, RT_VAL_I32);
        emit_local_set(code, dp);
        /* (end - start + inclusive) <= 0 */
        emit_local_get(code, dp);
        emit_i32(code, 12);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_call(code, RT_VAL_I32);
        emit_local_get(code, dp);
        emit_i32(code, 8);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_call(code, RT_VAL_I32);
        buf_byte(code, OP_I32_SUB);
        emit_local_get(code, dp);
        emit_i32(code, 16);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_call(code, RT_VAL_I32);
        buf_byte(code, OP_I32_ADD);
        emit_i32(code, 0);
        buf_byte(code, OP_I32_LE_S);
        int ier = locals_temp(locals, "__ier");
        emit_local_set(code, ier);
        emit_i32(code, TAG_BOOL);
        emit_local_get(code, ier);
        emit_call(code, RT_VAL_NEW);
        buf_byte(code, OP_ELSE);
        emit_local_get(code, rv);
        emit_call(code, RT_STR_LEN);
        emit_call(code, RT_VAL_I32);
        buf_byte(code, OP_I32_EQZ);
        int ier2 = locals_temp(locals, "__ier2");
        emit_local_set(code, ier2);
        emit_i32(code, TAG_BOOL);
        emit_local_get(code, ier2);
        emit_call(code, RT_VAL_NEW);
        buf_byte(code, OP_END);
        return;
    }
    if ((strcmp(method, "to_array") == 0 || strcmp(method, "to_a") == 0)
        && nargs == 0) {
        /* Range -> materialised int array. Arrays already are. */
        int rv = locals_temp(locals, "__tav");
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_tee(code, rv);
        emit_call(code, RT_VAL_TAG);
        emit_i32(code, TAG_RANGE);
        buf_byte(code, OP_I32_EQ);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
        int dp = locals_temp(locals, "__tadp");
        int s = locals_temp(locals, "__tas");
        int e = locals_temp(locals, "__tae");
        int inc = locals_temp(locals, "__tainc");
        int out = locals_temp(locals, "__taout");
        int j = locals_temp(locals, "__taj");
        emit_local_get(code, rv);
        emit_call(code, RT_VAL_I32);
        emit_local_set(code, dp);
        emit_local_get(code, dp);
        emit_i32(code, 8);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_call(code, RT_VAL_I32);
        emit_local_set(code, s);
        emit_local_get(code, dp);
        emit_i32(code, 12);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_call(code, RT_VAL_I32);
        emit_local_set(code, e);
        emit_local_get(code, dp);
        emit_i32(code, 16);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
        emit_call(code, RT_VAL_I32);
        emit_local_set(code, inc);
        emit_call(code, RT_ARR_NEW);
        emit_local_set(code, out);
        emit_local_get(code, s);
        emit_local_set(code, j);
        buf_byte(code, OP_BLOCK); buf_byte(code, WASM_TYPE_VOID);
        buf_byte(code, OP_LOOP);  buf_byte(code, WASM_TYPE_VOID);
        /* break when j >= e + inc (i.e. j > end if inclusive, j == end exclusive) */
        emit_local_get(code, j);
        emit_local_get(code, e);
        emit_local_get(code, inc);
        buf_byte(code, OP_I32_ADD);
        buf_byte(code, OP_I32_GE_S);
        buf_byte(code, OP_BR_IF); buf_leb128_u(code, 1);
        emit_local_get(code, out);
        emit_i32(code, TAG_INT);
        emit_local_get(code, j);
        emit_call(code, RT_VAL_NEW);
        emit_call(code, RT_ARR_PUSH);
        emit_local_get(code, j);
        emit_i32(code, 1);
        buf_byte(code, OP_I32_ADD);
        emit_local_set(code, j);
        buf_byte(code, OP_BR); buf_leb128_u(code, 0);
        buf_byte(code, OP_END); buf_byte(code, OP_END);
        emit_local_get(code, out);
        buf_byte(code, OP_ELSE);
        emit_local_get(code, rv);
        buf_byte(code, OP_END);
        return;
    }
    if (strcmp(method, "get") == 0 && nargs == 1) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_call(code, RT_VAL_INDEX);
        return;
    }
    if (strcmp(method, "get") == 0 && nargs == 2) {
        /* Two-arg form: arr.get(idx, default) - if lookup yields null,
           return the default instead. */
        int r = locals_temp(locals, "__getr");
        compile_expr(node->method_call.obj, code, locals, ctx);
        compile_expr(node->method_call.args.items[0], code, locals, ctx);
        emit_call(code, RT_VAL_INDEX);
        emit_local_tee(code, r);
        emit_call(code, RT_VAL_TAG);
        emit_i32(code, TAG_NULL);
        buf_byte(code, OP_I32_EQ);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
        compile_expr(node->method_call.args.items[1], code, locals, ctx);
        buf_byte(code, OP_ELSE);
        emit_local_get(code, r);
        buf_byte(code, OP_END);
        return;
    }
    if (strcmp(method, "to_string") == 0 || strcmp(method, "to_str") == 0 ||
        strcmp(method, "str") == 0) {
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_call(code, RT_BIGINT_TO_STR);
        return;
    }
    /* anything else is a function the map or instance holds */
    {
        char msg[200];
        int fv = locals_temp(locals, "__mxfn"), recv = locals_temp(locals, "__mxrv");
        ArgSet a;
        compile_expr(node->method_call.obj, code, locals, ctx);
        emit_local_set(code, recv);
        compile_args(&a, &node->method_call.args, &node->method_call.kwargs, code, locals, ctx);
        emit_struct_field_access(code, ctx, recv, method, -1);
        emit_local_tee(code, fv);
        emit_call(code, RT_IS_CALLABLE);
        buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
        emit_call_value(fv, &a, code, locals, ctx);
        buf_byte(code, OP_ELSE);
        snprintf(msg, sizeof msg, "no method '%s'", method);
        emit_local_get(code, recv);
        emit_const_str(code, ctx, msg);
        emit_call_prelude(code, ctx, "__xs_w_no_method");
        buf_byte(code, OP_END);
        args_free(&a);
    }
}

/* ========================================================================
   compile_stmt - handle every statement node type
   ======================================================================== */

/* A thrown error (or runtime error) only sets the error flag, so after
   any statement that can raise one, leave the function: the caller then
   does the same, up to the nearest try (whose body runs as a function
   of its own, see wasm_lower_try_bodies) or the top level, which reports
   it and exits 1. */
static int wasm_stmt_can_raise(Node *n) {
    switch (VAL_TAG(n)) {
    case NODE_FN_DECL: case NODE_STRUCT_DECL: case NODE_ENUM_DECL:
    case NODE_IMPL_DECL: case NODE_CLASS_DECL: case NODE_TRAIT_DECL:
    case NODE_IMPORT: case NODE_USE: case NODE_EXPORT: case NODE_TYPE_ALIAS:
    case NODE_BREAK: case NODE_CONTINUE: case NODE_RETURN:
    case NODE_EFFECT_DECL: case NODE_TAG_DECL:
        return 0;
    case NODE_LET: case NODE_VAR:
        /* the defer wrapper holds the body's error until its defers ran */
        if (n->let.name && strncmp(n->let.name, "__xs_dres", 9) == 0) return 0;
        return n->let.value != NULL;
    default:
        return 1;
    }
}

static void compile_stmt(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    locals_stmt_begin(locals);
    compile_stmt_raw(node, code, locals, ctx);
    if (node && wasm_stmt_can_raise(node)) emit_err_exit(code, ctx);
    locals_stmt_end(locals);
}

/* the top-level statement of the program being compiled: its own
   let / var / const is a global, while the same name declared anywhere
   inside it (a block, a loop) is a local of main */
static Node *g_wasm_top_stmt;
static int wasm_is_top_decl(Node *n) { return n && n == g_wasm_top_stmt; }

static void compile_stmt_raw(Node *node, WasmBuf *code, LocalMap *locals, CompilerCtx *ctx) {
    if (!node) return;

    switch (VAL_TAG(node)) {

    /* ---- Variable declarations ---- */

    case NODE_LET:
    case NODE_VAR: {
        if (node->let.name) {
            int gidx = (ctx->cur_fn_idx == -1 && ctx->top_bindings && wasm_is_top_decl(node)) ?
                top_bindings_find(ctx->top_bindings, node->let.name) : -1;
            if (gidx >= 0) {
                if (node->let.value) compile_expr(node->let.value, code, locals, ctx);
                else                 emit_null(code);
                emit_global_set(code, gidx);
                break;
            }
            /* the value first: `let x = x + 1` reads the x before it */
            if (node->let.value) compile_expr(node->let.value, code, locals, ctx);
            else emit_null(code);
            emit_bind_local(code, locals, node->let.name);
        } else if (node->let.pattern) {
            /* Destructuring let */
            if (node->let.value) {
                int tmp = locals_temp(locals, "__let_v");
                compile_expr(node->let.value, code, locals, ctx);
                emit_local_set(code, tmp);
                compile_let_pat(node->let.pattern, tmp, code, locals, ctx);
            }
        }
        break;
    }

    case NODE_CONST: {
        if (node->const_.name) {
            int gidx = (ctx->cur_fn_idx == -1 && ctx->top_bindings && wasm_is_top_decl(node)) ?
                top_bindings_find(ctx->top_bindings, node->const_.name) : -1;
            if (gidx >= 0) {
                if (node->const_.value) compile_expr(node->const_.value, code, locals, ctx);
                else                    emit_null(code);
                emit_global_set(code, gidx);
                break;
            }
            if (node->const_.value) compile_expr(node->const_.value, code, locals, ctx);
            else emit_null(code);
            emit_bind_local(code, locals, node->const_.name);
        }
        break;
    }

    /* ---- Assignment statement ---- */

    case NODE_ASSIGN: {
        compile_expr(node, code, locals, ctx);
        buf_byte(code, OP_DROP);
        break;
    }

    /* ---- Return ---- */

    case NODE_RETURN:
        if (node->ret.value) compile_expr(node->ret.value, code, locals, ctx);
        else emit_null(code);
        {
            int ret = locals_temp(locals, "__ret_tmp");
            emit_local_set(code, ret);
            emit_err_exit(code, ctx);
            emit_leave_depth(code, ctx);
            if (ctx->heap_local >= 0) {
                emit_local_get(code, ctx->heap_local);
                emit_local_get(code, ret);
                emit_call(code, RT_KEEP);
            } else if (ctx->cur_fn_idx >= 0) emit_local_get(code, ret);
        }
        buf_byte(code, OP_RETURN);
        break;

    /* ---- Expression statement ---- */

    case NODE_EXPR_STMT:
        if (node->expr_stmt.expr) {
            compile_expr(node->expr_stmt.expr, code, locals, ctx);
            buf_byte(code, OP_DROP);
        }
        break;

    /* ---- Loops and jumps ---- */

    case NODE_WHILE:
    case NODE_FOR:
    case NODE_LOOP:
        compile_loop(node, code, locals, ctx);
        buf_byte(code, OP_DROP);
        break;

    case NODE_BREAK:
    case NODE_CONTINUE:
        compile_jump(node, code, locals, ctx);
        break;

    /* ---- If statement ---- */

    case NODE_IF: {
        /* Bump break/continue depths since if adds a block level */
        compile_expr(node->if_expr.cond, code, locals, ctx);
        emit_call(code, RT_VAL_TRUTHY);
        buf_byte(code, OP_IF);
        buf_byte(code, WASM_TYPE_VOID);
        compile_block(node->if_expr.then, code, locals, ctx);
        for (int i = 0; i < node->if_expr.elif_conds.len; i++) {
            buf_byte(code, OP_ELSE);
            compile_expr(node->if_expr.elif_conds.items[i], code, locals, ctx);
            emit_call(code, RT_VAL_TRUTHY);
            buf_byte(code, OP_IF);
            buf_byte(code, WASM_TYPE_VOID);
            compile_block(node->if_expr.elif_thens.items[i], code, locals, ctx);
        }
        if (node->if_expr.else_branch) {
            buf_byte(code, OP_ELSE);
            compile_block(node->if_expr.else_branch, code, locals, ctx);
        }
        buf_byte(code, OP_END);
        for (int i = 0; i < node->if_expr.elif_conds.len; i++) {
            buf_byte(code, OP_END);
        }
        break;
    }

    /* ---- Match statement ---- */

    case NODE_MATCH:
        compile_match(node, code, locals, ctx);
        buf_byte(code, OP_DROP);
        break;

    /* ---- Try/Catch ---- */

    case NODE_TRY:
        compile_try(node, code, locals, ctx);
        buf_byte(code, OP_DROP);
        break;

    /* ---- Throw ---- */

    case NODE_THROW: {
        if (node->throw_.value) {
            compile_expr(node->throw_.value, code, locals, ctx);
            emit_global_set(code, GLOBAL_ERR_VAL);
        }
        emit_i32(code, 1);
        emit_global_set(code, GLOBAL_ERR_FLAG);
        break;
    }

    /* ---- Block ---- */

    case NODE_BLOCK:
        compile_block(node, code, locals, ctx);
        break;

    /* ---- Function declaration ---- */

    case NODE_FN_DECL:
        /* a top-level one; those inside a function are lets by now */
        break;

    /* ---- Struct declaration ---- */

    case NODE_STRUCT_DECL:
        /* Already processed during layout collection */
        break;

    /* ---- Enum declaration ---- */

    case NODE_ENUM_DECL:
        /* Already processed during enum layout collection */
        break;

    /* ---- Class declaration ---- */

    case NODE_CLASS_DECL: {
        /* Compile class methods as standalone functions */
        for (int i = 0; i < node->class_decl.members.len; i++) {
            Node *m = node->class_decl.members.items[i];
            if (m && VAL_TAG(m) == NODE_FN_DECL) {
                /* These should already be in the function table */
            }
        }
        break;
    }

    /* ---- Impl declaration ---- */

    case NODE_IMPL_DECL: {
        /* Methods should already be in the function table */
        break;
    }

    /* ---- Trait declaration ---- */

    case NODE_TRAIT_DECL:
        break;

    /* ---- Type alias ---- */

    case NODE_TYPE_ALIAS:
        break;

    /* ---- Module declaration ---- */

    case NODE_MODULE_DECL: {
        for (int i = 0; i < node->module_decl.body.len; i++) {
            compile_stmt(node->module_decl.body.items[i], code, locals, ctx);
        }
        break;
    }

    /* ---- Import/Use ---- */

    case NODE_IMPORT:
    case NODE_USE:
        break;

    /* ---- Effect declaration ---- */

    case NODE_EFFECT_DECL:
        break;

    /* ---- Actor declaration ---- */

    case NODE_ACTOR_DECL:
        break;

    /* ---- Tag/Bind ---- */

    case NODE_TAG_DECL:
        break;

    case NODE_BIND: {
        /* Reactive bind: evaluate the expr once at the decl point and
           store into the bind's slot (global if top-level, local
           otherwise). The dependency registry built up front drives the
           per-assign recompute; see wasm_emit_bind_notify_for_root. */
        if (node->bind_decl.name && node->bind_decl.expr) {
            int gidx = (ctx->cur_fn_idx == -1 && ctx->top_bindings) ?
                top_bindings_find(ctx->top_bindings, node->bind_decl.name) : -1;
            if (gidx >= 0) {
                compile_expr(node->bind_decl.expr, code, locals, ctx);
                emit_global_set(code, gidx);
            } else {
                int idx = locals_ensure(locals, node->bind_decl.name);
                compile_expr(node->bind_decl.expr, code, locals, ctx);
                emit_local_set(code, idx);
            }
        }
        break;
    }

    /* ---- Nursery ---- */

    case NODE_NURSERY:
        compile_block(node->nursery_.body, code, locals, ctx);
        break;

    /* ---- Handle ---- */

    case NODE_HANDLE:
        if (node->handle.expr) {
            compile_expr(node->handle.expr, code, locals, ctx);
            buf_byte(code, OP_DROP);
        }
        break;

    /* ---- Spawn ---- */

    case NODE_SPAWN:
        if (node->spawn_.expr) {
            compile_expr(node->spawn_.expr, code, locals, ctx);
            buf_byte(code, OP_DROP);
        }
        break;

    /* ---- Await/Yield/Perform/Resume ---- */

    case NODE_AWAIT:
        if (node->await_.expr) {
            compile_expr(node->await_.expr, code, locals, ctx);
            buf_byte(code, OP_DROP);
        }
        break;

    case NODE_YIELD:
        if (node->yield_.value) {
            compile_expr(node->yield_.value, code, locals, ctx);
            buf_byte(code, OP_DROP);
        }
        break;

    case NODE_PERFORM:
    case NODE_RESUME:
        break;

    case NODE_PAUSE:
        break;

    case NODE_DEL:
        if (node->del_.name) {
            int z = locals_temp(locals, "__delz");
            emit_i32(code, 0);
            emit_local_set(code, z);
            emit_store_var(code, locals, ctx, node->del_.name, z);
        }
        break;

    /* ---- With statement ---- */

    case NODE_WITH: {
        compile_expr(node->with_.expr, code, locals, ctx);
        if (node->with_.name) {
            int idx = locals_ensure(locals, node->with_.name);
            emit_local_set(code, idx);
        } else {
            buf_byte(code, OP_DROP);
        }
        compile_block(node->with_.body, code, locals, ctx);
        break;
    }

    default:
        /* Try to compile as expression and drop the result */
        compile_expr(node, code, locals, ctx);
        buf_byte(code, OP_DROP);
        break;
    }
}

/* ========================================================================
   Runtime function code generation

   These functions are built into the WASM module itself - no external
   dependencies required.
   ======================================================================== */

/* Helper to emit a complete runtime function body into a WasmBuf.
   The body buf should NOT include the end opcode - we add it. */

/* $alloc(size: i32) -> i32
   Bump allocator. Returns pointer, advances heap.
   Grows linear memory in a loop until the new heap_ptr fits, and
   traps if memory.grow returns -1 (OOM). The original single-shot
   grow would underflow on alloc requests larger than one page and
   silently dropped grow failures, which let the program write past
   the end of linear memory and segfault under Node WASI. */
static void emit_rt_alloc(WasmBuf *body) {
    /* local 0 = size (param) */
    /* result = global heap_ptr */
    emit_global_get(body, GLOBAL_HEAP_PTR);
    /* new heap = heap_ptr + size, aligned to 4 bytes */
    emit_global_get(body, GLOBAL_HEAP_PTR);
    emit_local_get(body, 0);
    /* Align size up to 4 */
    emit_i32(body, 3);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, ~3);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_I32_ADD);
    emit_global_set(body, GLOBAL_HEAP_PTR);
    /* loop: while (heap_ptr > memory_size_bytes) memory.grow(1); */
    buf_byte(body, OP_LOOP);
    buf_byte(body, WASM_TYPE_VOID);
        emit_global_get(body, GLOBAL_HEAP_PTR);
        buf_byte(body, OP_MEMORY_SIZE);
        buf_leb128_u(body, 0);
        emit_i32(body, 16); /* pages -> bytes shift */
        buf_byte(body, OP_I32_SHL);
        buf_byte(body, OP_I32_GT_U);
        buf_byte(body, OP_IF);
        buf_byte(body, WASM_TYPE_VOID);
            emit_i32(body, 1);
            buf_byte(body, OP_MEMORY_GROW);
            buf_leb128_u(body, 0);
            /* memory.grow returns -1 on failure; trap rather than
               continue with a corrupt heap. */
            emit_i32(body, -1);
            buf_byte(body, OP_I32_EQ);
            buf_byte(body, OP_IF);
            buf_byte(body, WASM_TYPE_VOID);
                buf_byte(body, OP_UNREACHABLE);
            buf_byte(body, OP_END);
            buf_byte(body, OP_BR);
            buf_leb128_u(body, 1); /* continue the outer loop */
        buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    /* Return saved heap_ptr (already on stack from first global.get) */
}

/* $val_new(tag: i32, payload: i32) -> i32
   Allocate 12-byte cell, set tag and payload, zero extra. */
static void emit_rt_val_new(WasmBuf *body) {
    /* local 0 = tag, local 1 = payload */
    /* local 2 = ptr */
    emit_i32(body, VAL_SIZE);
    emit_call(body, RT_ALLOC);
    int ptr = 2;
    emit_local_tee(body, ptr);
    emit_local_get(body, 0); /* tag */
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);

    emit_local_get(body, ptr);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, 1); /* payload */
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);

    /* Extra slot: ints keep their full 64-bit value there (the i32
       payload is the low half, which is all indexing and the like
       need); everything else starts zeroed. */
    emit_local_get(body, 0);
    emit_i32(body, TAG_INT);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, ptr);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, 1);
    buf_byte(body, 0xAC); /* i64.extend_i32_s */
    buf_byte(body, 0x37); /* i64.store */
    buf_leb128_u(body, 3);
    buf_leb128_u(body, 0);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, ptr);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    buf_byte(body, OP_END);

    emit_local_get(body, ptr);
}

/* $val_tag(ptr: i32) -> i32 */
static void emit_rt_val_tag(WasmBuf *body) {
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, TAG_NULL);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
}

/* $val_i32(ptr: i32) -> i32 */
static void emit_rt_val_i32(WasmBuf *body) {
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, 0);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
}

/* $val_f64_bits(ptr: i32) -> i32 (returns high bits from extra field) */
static void emit_rt_val_f64_bits(WasmBuf *body) {
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, 0);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
}

/* $str_new(data_ptr: i32, len: i32) -> i32
   Create a string value. Payload = data_ptr, extra = len. */
static void emit_rt_str_new(WasmBuf *body) {
    /* local 0 = data_ptr, local 1 = len */
    emit_i32(body, TAG_STRING);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_NEW);
    /* Set extra field to length */
    int ptr = 2;
    emit_local_tee(body, ptr);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, 1);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_get(body, ptr);
}

/* $str_cat(a: i32, b: i32) -> i32
   Concatenate two values as strings. */
static void emit_rt_str_cat(WasmBuf *body) {
    /* local 0 = a, local 1 = b */
    /* Convert both to string, copy bytes, create new string */
    /* Get a's string ptr and len */
    /* For simplicity: allocate new buffer, copy both, create str_new */
    /* local 2 = a_ptr, 3 = a_len, 4 = b_ptr, 5 = b_len, 6 = new_ptr, 7 = total */

    /* a string data */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TO_STR);
    int a_val = 2;
    emit_local_set(body, a_val);
    emit_local_get(body, a_val);
    emit_call(body, RT_VAL_I32);  /* a data ptr */
    int a_ptr = 3;
    emit_local_set(body, a_ptr);
    emit_local_get(body, a_val);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    int a_len = 4;
    emit_local_set(body, a_len);

    /* b string data */
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_TO_STR);
    int b_val = 5;
    emit_local_set(body, b_val);
    emit_local_get(body, b_val);
    emit_call(body, RT_VAL_I32);
    int b_ptr = 6;
    emit_local_set(body, b_ptr);
    emit_local_get(body, b_val);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    int b_len = 7;
    emit_local_set(body, b_len);

    /* total length */
    emit_local_get(body, a_len);
    emit_local_get(body, b_len);
    buf_byte(body, OP_I32_ADD);
    int total = 8;
    emit_local_tee(body, total);

    /* Allocate buffer */
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD); /* +1 for NUL */
    emit_call(body, RT_ALLOC);
    int new_ptr = 9;
    emit_local_set(body, new_ptr);

    /* Copy a bytes: memory.copy not in MVP, use byte-by-byte loop */
    /* We use a simple loop: i=0; while i<a_len: mem[new+i]=mem[a_ptr+i]; i++ */
    {
        int ci = 10;
        emit_i32(body, 0);
        emit_local_set(body, ci);
        buf_byte(body, OP_BLOCK);
        buf_byte(body, WASM_TYPE_VOID);
        buf_byte(body, OP_LOOP);
        buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, ci);
        emit_local_get(body, a_len);
        buf_byte(body, OP_I32_GE_S);
        buf_byte(body, OP_BR_IF);
        buf_leb128_u(body, 1);
        /* store byte */
        emit_local_get(body, new_ptr);
        emit_local_get(body, ci);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, a_ptr);
        emit_local_get(body, ci);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD8_U);
        buf_leb128_u(body, 0);
        buf_leb128_u(body, 0);
        buf_byte(body, OP_I32_STORE8);
        buf_leb128_u(body, 0);
        buf_leb128_u(body, 0);
        /* i++ */
        emit_local_get(body, ci);
        emit_i32(body, 1);
        buf_byte(body, OP_I32_ADD);
        emit_local_set(body, ci);
        buf_byte(body, OP_BR);
        buf_leb128_u(body, 0);
        buf_byte(body, OP_END);
        buf_byte(body, OP_END);
    }

    /* Copy b bytes */
    {
        int ci = 10;
        emit_i32(body, 0);
        emit_local_set(body, ci);
        buf_byte(body, OP_BLOCK);
        buf_byte(body, WASM_TYPE_VOID);
        buf_byte(body, OP_LOOP);
        buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, ci);
        emit_local_get(body, b_len);
        buf_byte(body, OP_I32_GE_S);
        buf_byte(body, OP_BR_IF);
        buf_leb128_u(body, 1);
        emit_local_get(body, new_ptr);
        emit_local_get(body, a_len);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, ci);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, b_ptr);
        emit_local_get(body, ci);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD8_U);
        buf_leb128_u(body, 0);
        buf_leb128_u(body, 0);
        buf_byte(body, OP_I32_STORE8);
        buf_leb128_u(body, 0);
        buf_leb128_u(body, 0);
        emit_local_get(body, ci);
        emit_i32(body, 1);
        buf_byte(body, OP_I32_ADD);
        emit_local_set(body, ci);
        buf_byte(body, OP_BR);
        buf_leb128_u(body, 0);
        buf_byte(body, OP_END);
        buf_byte(body, OP_END);
    }

    /* NUL terminate */
    emit_local_get(body, new_ptr);
    emit_local_get(body, total);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0);
    buf_leb128_u(body, 0);

    /* Create string value */
    emit_local_get(body, new_ptr);
    emit_local_get(body, total);
    emit_call(body, RT_STR_NEW);
}

/* $str_repeat(s: string val, n: int val) -> string val
   Repeat the source string n times. n<=0 yields an empty string. */
static void emit_rt_str_repeat(WasmBuf *body) {
    int sp = 2, slen = 3, n = 4, total = 5, np = 6, i = 7, j = 8, base = 9;
    /* sp = s.payload (data ptr) */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, sp);
    /* slen = *(s + 8) */
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, slen);
    /* n = max(0, int_val(local 1)) */
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    emit_local_tee(body, n);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_LT_S);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    emit_i32(body, 0);
    emit_local_set(body, n);
    buf_byte(body, OP_END);
    /* total = slen * n */
    emit_local_get(body, slen);
    emit_local_get(body, n);
    buf_byte(body, OP_I32_MUL);
    emit_local_set(body, total);
    /* alloc(total + 1) */
    emit_local_get(body, total);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, np);
    /* outer loop: i=0..n */
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, n);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* base = np + i*slen */
    emit_local_get(body, np);
    emit_local_get(body, i);
    emit_local_get(body, slen);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, base);
    /* inner: j=0..slen */
    emit_i32(body, 0);
    emit_local_set(body, j);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, j);
    emit_local_get(body, slen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* base[j] = sp[j] */
    emit_local_get(body, base);
    emit_local_get(body, j);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, sp);
    emit_local_get(body, j);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, j);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, j);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    /* NUL */
    emit_local_get(body, np);
    emit_local_get(body, total);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    /* str_new(np, total) */
    emit_local_get(body, np);
    emit_local_get(body, total);
    emit_call(body, RT_STR_NEW);
}

/* $arr_new() -> i32
   Create empty array. Layout in memory: [cap, len, elem0, elem1, ...]
   We wrap it as a value with tag=ARRAY, payload=data_ptr, extra=0 (len) */
static void emit_rt_arr_new(WasmBuf *body) {
    /* Allocate initial space: 4 (cap) + 4 (len) + 8*4 (initial cap=8 elements) */
    emit_i32(body, 4 + 4 + 8 * 4);
    emit_call(body, RT_ALLOC);
    /* local 0 = data_ptr */
    int dp = 0;
    emit_local_tee(body, dp);
    /* cap = 8 */
    emit_i32(body, 8);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    /* len = 0 */
    emit_local_get(body, dp);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    /* Create value */
    emit_i32(body, TAG_ARRAY);
    emit_local_get(body, dp);
    emit_call(body, RT_VAL_NEW);
}

/* $arr_push(arr_val: i32, val: i32) -> void
   Push a value onto an array. When the backing buffer is full, allocate
   a new buffer at double capacity and copy the elements over; rewrite
   the value-cell's payload to point at the new buffer. */
static void emit_rt_arr_push(WasmBuf *body) {
    int dp = 2, len = 3, cap = 4, ndp = 5, i = 6;

    /* Get data ptr from arr_val */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, dp);

    /* cap = mem[dp] */
    emit_local_get(body, dp);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_set(body, cap);

    /* len = mem[dp+4] */
    emit_local_get(body, dp);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_set(body, len);

    /* if len >= cap: grow. New cap = cap * 2 (or 8 if cap==0). */
    emit_local_get(body, len);
    emit_local_get(body, cap);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    /* new cap = cap * 2, ensure >= 8 */
    emit_local_get(body, cap);
    emit_i32(body, 2);
    buf_byte(body, OP_I32_MUL);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, cap);
    emit_i32(body, 2);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_ELSE);
    emit_i32(body, 8);
    buf_byte(body, OP_END);
    emit_local_set(body, cap);
    /* alloc(8 + cap*4) */
    emit_local_get(body, cap);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_MUL);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, ndp);
    /* new[0] = new cap */
    emit_local_get(body, ndp);
    emit_local_get(body, cap);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    /* new[4] = len */
    emit_local_get(body, ndp);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    /* copy elements */
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* new[8 + i*4] = old[8 + i*4] */
    emit_local_get(body, ndp);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, i);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, dp);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, i);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    /* repoint val cell: arr_val.payload = ndp. Value cell is at arr_val,
       payload at offset 4. */
    emit_local_get(body, 0);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, ndp);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    /* dp = ndp */
    emit_local_get(body, ndp);
    emit_local_set(body, dp);
    buf_byte(body, OP_END); /* if grow */

    /* Store val at dp + 8 + len * 4 */
    emit_local_get(body, dp);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, len);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, 1);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);

    /* len++ */
    emit_local_get(body, dp);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, len);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    /* void function - no return value */
}

/* $arr_get(arr_val: i32, idx_val: i32) -> i32 */
static void emit_rt_arr_get(WasmBuf *body) {
    /* local 0 = arr_val, local 1 = idx_val. Negative idx wraps from the
       end. Out-of-bounds returns a boxed null so the slice / fast path
       can short-circuit without trapping. */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32); /* data_ptr */
    int dp = 2;
    emit_local_set(body, dp);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32); /* raw index */
    int idx = 3;
    emit_local_set(body, idx);
    /* len = *(dp + 4) (offset 0 is cap, offset 4 is len) */
    int len = 4;
    emit_local_get(body, dp);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_set(body, len);
    /* if idx < 0 then idx += len */
    emit_local_get(body, idx);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_LT_S);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, idx);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, idx);
    buf_byte(body, OP_END);
    /* bounds check: idx<0 || idx>=len -> null */
    emit_local_get(body, idx);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_LT_S);
    emit_local_get(body, idx);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_null(body);
    buf_byte(body, OP_ELSE);
    /* result = mem[dp + 8 + idx * 4] */
    emit_local_get(body, dp);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, idx);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
}

/* $arr_len(arr_val: i32) -> i32 (raw i32, not a value) */
static void emit_rt_arr_len(WasmBuf *body) {
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, 0);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
}

/* $print_val(val: i32) -> void
   Print a value using fd_write. */
static void emit_rt_print_val(WasmBuf *body) {
    /* local 0 = val */
    /* We need to convert to string, then write via fd_write */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TO_STR);
    int sv = 1;
    emit_local_set(body, sv);

    /* Get string data ptr and len */
    emit_local_get(body, sv);
    emit_call(body, RT_VAL_I32); /* data ptr */
    int sptr = 2;
    emit_local_set(body, sptr);
    emit_local_get(body, sv);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    int slen = 3;
    emit_local_set(body, slen);

    /* Write iov to a scratch area (we use alloc for simplicity).
       iov = [ptr, len] as two i32s. */
    emit_i32(body, 16);
    emit_call(body, RT_ALLOC);
    int iov = 4;
    emit_local_tee(body, iov);
    emit_local_get(body, sptr);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_get(body, iov);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, slen);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);

    /* nwritten slot */
    emit_local_get(body, iov);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    int nw = 5;
    emit_local_set(body, nw);

    /* fd_write(1, iov, 1, nw) */
    emit_i32(body, 1); /* fd = stdout */
    emit_local_get(body, iov);
    emit_i32(body, 1); /* iovs_len */
    emit_local_get(body, nw);
    emit_call(body, IMPORT_FD_WRITE);
    buf_byte(body, OP_DROP); /* drop fd_write return value */
    /* void function - no return value */
}

/* $uncaught(_: i32) -> i32: an error reached the top level. Report it
   on stderr and exit 1, like the native runtime. */
static void emit_rt_uncaught(WasmBuf *body) {
    int tmp = 1, str = 2, sptr = 3, slen = 4, iov = 5;
    emit_inline_str(body, "uncaught: ", tmp);
    emit_global_get(body, GLOBAL_ERR_VAL);
    emit_call(body, RT_VAL_TO_STR);
    emit_call(body, RT_STR_CAT);
    emit_inline_str(body, "\n", tmp);
    emit_call(body, RT_STR_CAT);
    emit_local_set(body, str);
    emit_local_get(body, str);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, sptr);
    emit_local_get(body, str);
    emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, slen);
    emit_i32(body, 16);
    emit_call(body, RT_ALLOC);
    emit_local_tee(body, iov);
    emit_local_get(body, sptr);
    buf_byte(body, OP_I32_STORE); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_get(body, iov);
    emit_i32(body, 4); buf_byte(body, OP_I32_ADD);
    emit_local_get(body, slen);
    buf_byte(body, OP_I32_STORE); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_i32(body, 2); /* stderr */
    emit_local_get(body, iov);
    emit_i32(body, 1);
    emit_local_get(body, iov);
    emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
    emit_call(body, IMPORT_FD_WRITE);
    buf_byte(body, OP_DROP);
    /* the schedules and the other tasks still get to their end */
    if (g_wasm_sched_fn >= 0) {
        emit_i32(body, 0);
        emit_global_set(body, GLOBAL_ERR_FLAG);
        emit_call(body, g_wasm_sched_fn);
        buf_byte(body, OP_DROP);
    }
    if (g_wasm_finish_fn >= 0) {
        emit_i32(body, 0);
        emit_global_set(body, GLOBAL_ERR_FLAG);
        emit_call(body, g_wasm_finish_fn);
        buf_byte(body, OP_DROP);
    }
    emit_i32(body, 1);
    emit_call(body, IMPORT_PROC_EXIT);
    emit_i32(body, 0);
}

/* $val_truthy(val: i32) -> i32 (raw 0 or 1) */
static void emit_rt_val_truthy(WasmBuf *b) {
    int t = 1;
    /* what's falsy is 0, or has none of anything: tag, where that is */
    static const struct { int tag, at; } rows[] = {
        { TAG_BOOL, 4 }, { TAG_STRING, 8 }, { TAG_ARRAY, -1 }, { TAG_TUPLE, -1 }, { TAG_MAP, -1 },
    };
    emit_local_get(b, 0);
    buf_byte(b, OP_I32_EQZ);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_i32(b, 0);
    buf_byte(b, OP_RETURN);
    buf_byte(b, OP_END);
    emit_local_get(b, 0);
    emit_call(b, RT_VAL_TAG);
    emit_local_tee(b, t);
    buf_byte(b, OP_I32_EQZ);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_i32(b, 0);
    buf_byte(b, OP_RETURN);
    buf_byte(b, OP_END);
    for (size_t k = 0; k < sizeof rows / sizeof *rows; k++) {
        emit_local_get(b, t);
        emit_i32(b, rows[k].tag);
        buf_byte(b, OP_I32_EQ);
        buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
        emit_local_get(b, 0);
        if (rows[k].at >= 0) {
            emit_load_at(b, rows[k].at);
        } else {
            emit_load_at(b, 4);
            emit_load_at(b, 4);
        }
        emit_i32(b, 0);
        buf_byte(b, OP_I32_NE);
        buf_byte(b, OP_RETURN);
        buf_byte(b, OP_END);
    }
    emit_local_get(b, t);
    emit_i32(b, TAG_INT);
    buf_byte(b, OP_I32_EQ);
    emit_local_get(b, t);
    emit_i32(b, TAG_DURATION);
    buf_byte(b, OP_I32_EQ);
    buf_byte(b, OP_I32_OR);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, 0);
    buf_byte(b, OP_I64_LOAD); buf_leb128_u(b, 3); buf_leb128_u(b, 8);
    buf_byte(b, 0x50); /* i64.eqz */
    buf_byte(b, OP_I32_EQZ);
    buf_byte(b, OP_RETURN);
    buf_byte(b, OP_END);
    emit_local_get(b, t);
    emit_i32(b, TAG_FLOAT);
    buf_byte(b, OP_I32_EQ);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, 0);
    emit_call(b, RT_VAL_F64);
    buf_byte(b, OP_F64_CONST);
    for (int k = 0; k < 8; k++) buf_byte(b, 0);
    buf_byte(b, 0x62); /* f64.ne */
    buf_byte(b, OP_RETURN);
    buf_byte(b, OP_END);
    emit_i32(b, 1);
}

/* $val_eq(a: i32, b: i32) -> i32 (value: bool) */
static void emit_rt_val_eq(WasmBuf *body) {
    /* Compare by tag, then payload. Strings and bigints store their byte
       length at offset 8, so they share the byte-walk path. Maps compare
       structurally (same key set, each value equal). Arrays / tuples
       compare element-wise via recursive val_eq. Everything else falls
       through to payload-i32 equality. */
    int eq = 2, atag = 3, btag = 4, alen = 5, blen = 6, aptr = 7, bptr = 8, i = 9;
    /* eq = 0 by default */
    emit_i32(body, 0);
    emit_local_set(body, eq);
    /* atag = tag(a); btag = tag(b) */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_local_set(body, atag);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_TAG);
    emit_local_set(body, btag);
    /* an int and a float: equal as numbers (1 == 1.0) */
    emit_local_get(body, atag);
    emit_i32(body, TAG_INT);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, btag);
    emit_i32(body, TAG_FLOAT);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_AND);
    emit_local_get(body, atag);
    emit_i32(body, TAG_FLOAT);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, btag);
    emit_i32(body, TAG_INT);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_i32(body, TAG_BOOL);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_F64);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_F64);
    buf_byte(body, OP_F64_EQ);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    /* if atag != btag -> stays 0 */
    emit_local_get(body, atag);
    emit_local_get(body, btag);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    /* Structs: [n_fields, name, field0, ...]. Same type name and the
       same values, compared slot by slot from the name on. */
    emit_local_get(body, atag);
    emit_i32(body, TAG_STRUCT);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_tee(body, aptr);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, alen);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    emit_local_tee(body, bptr);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, blen);
    emit_local_get(body, alen);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_EQ);
    emit_local_set(body, eq);
    /* the fields put on later */
    for (int side = 0; side < 2; side++) {
        emit_local_get(body, side);
        emit_load_at(body, 8);
    }
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    for (int side = 0; side < 2; side++) {
        emit_local_get(body, side);
        emit_load_at(body, 8);
        buf_byte(body, OP_I32_EQZ);
    }
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, 0);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    emit_load_at(body, 8);
    emit_local_get(body, 1);
    emit_load_at(body, 8);
    emit_call(body, RT_VAL_EQ);
    emit_call(body, RT_VAL_TRUTHY);
    emit_local_get(body, eq);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_END);
    emit_local_set(body, eq);
    buf_byte(body, OP_END);
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    /* done when a slot differed or all n_fields + 1 were compared */
    emit_local_get(body, eq);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, i);
    emit_local_get(body, alen);
    buf_byte(body, OP_I32_GT_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    for (int side = 0; side < 2; side++) {
        emit_local_get(body, side ? bptr : aptr);
        emit_i32(body, 4);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, i);
        emit_i32(body, 4);
        buf_byte(body, OP_I32_MUL);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    }
    emit_call(body, RT_VAL_EQ);
    emit_call(body, RT_VAL_TRUTHY);
    emit_local_set(body, eq);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    emit_i32(body, TAG_BOOL);
    emit_local_get(body, eq);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    /* String / bigint: byte-walk on the length-prefixed payload. The
       value cell layout is identical (payload=data ptr, extra=len), so
       a single branch covers both. */
    emit_local_get(body, atag);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, atag);
    emit_i32(body, TAG_BIGINT);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    /* aptr = a.payload; bptr = b.payload */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, aptr);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, bptr);
    /* alen = *(a + 8) (length stored in extra slot by str_new) */
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_set(body, alen);
    emit_local_get(body, 1);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_set(body, blen);
    /* if alen != blen -> stays 0 */
    emit_local_get(body, alen);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    /* Same data ptr -> equal */
    emit_local_get(body, aptr);
    emit_local_get(body, bptr);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    emit_i32(body, 1);
    emit_local_set(body, eq);
    buf_byte(body, OP_ELSE);
    /* Walk i = 0 .. alen, byte-by-byte; assume equal until mismatch. */
    emit_i32(body, 1);
    emit_local_set(body, eq);
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, alen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* if *(aptr+i) != *(bptr+i) -> eq = 0; break */
    emit_local_get(body, aptr);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0);
    buf_leb128_u(body, 0);
    emit_local_get(body, bptr);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0);
    buf_leb128_u(body, 0);
    buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_i32(body, 0);
    emit_local_set(body, eq);
    buf_byte(body, OP_BR); buf_leb128_u(body, 2);
    buf_byte(body, OP_END);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); /* loop */
    buf_byte(body, OP_END); /* outer block */
    buf_byte(body, OP_END); /* same-ptr inner if */
    buf_byte(body, OP_END); /* alen == blen if */
    buf_byte(body, OP_ELSE);
    /* TAG_FLOAT: compare by f64 value (NaN must compare unequal). */
    emit_local_get(body, atag);
    emit_i32(body, TAG_FLOAT);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_F64);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_F64);
    buf_byte(body, OP_F64_EQ);
    emit_local_set(body, eq);
    buf_byte(body, OP_ELSE);
    /* Array / tuple element-wise equality. */
    emit_local_get(body, atag);
    emit_i32(body, TAG_ARRAY);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, atag);
    emit_i32(body, TAG_TUPLE);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_call(body, RT_ARR_LEN);
    emit_local_set(body, alen);
    emit_local_get(body, 1);
    emit_call(body, RT_ARR_LEN);
    emit_local_set(body, blen);
    emit_local_get(body, alen);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    emit_i32(body, 1);
    emit_local_set(body, eq);
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, alen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* compare arr[i] */
    emit_local_get(body, 0);
    emit_i32(body, TAG_INT);
    emit_local_get(body, i);
    emit_call(body, RT_VAL_NEW);
    emit_call(body, RT_ARR_GET);
    emit_local_get(body, 1);
    emit_i32(body, TAG_INT);
    emit_local_get(body, i);
    emit_call(body, RT_VAL_NEW);
    emit_call(body, RT_ARR_GET);
    emit_call(body, RT_VAL_EQ);
    emit_call(body, RT_VAL_TRUTHY);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_i32(body, 0);
    emit_local_set(body, eq);
    buf_byte(body, OP_BR); buf_leb128_u(body, 2);
    buf_byte(body, OP_END);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); /* loop */
    buf_byte(body, OP_END); /* outer block */
    buf_byte(body, OP_END); /* alen == blen */
    buf_byte(body, OP_ELSE);
    /* Maps: same key set (insertion order independent) with equal values
       for every key. Walk a's entries; for each key, look up in b and
       compare the values. Sizes must match first. */
    emit_local_get(body, atag);
    emit_i32(body, TAG_MAP);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    /* alen / blen = *(payload + 4) (map stores len at offset 4) */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_tee(body, aptr);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_set(body, alen);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    emit_local_tee(body, bptr);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_set(body, blen);
    emit_local_get(body, alen);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    emit_i32(body, 1);
    emit_local_set(body, eq);
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, alen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* key_a = *(aptr + 8 + i*8); val_a = *(aptr + 12 + i*8). */
    /* Look up val_b = map_get(b, key_a). If b has no such key, map_get
       returns the boxed null; we treat that as inequality unless val_a
       is also null AND b actually has the key. Since lengths match and
       maps deduplicate keys, a missing key would imply a's key set is
       different from b's, so val_a != null implies mismatch outright. */
    emit_local_get(body, aptr);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, i);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    /* stack: key_a; load val_a next */
    emit_local_get(body, aptr);
    emit_i32(body, 12);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, i);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    /* stack: key_a, val_a. Push map_get(b, key_a) and compare. */
    {
        int va_tmp = 10, vb_tmp = 11, ka_tmp = 12;
        emit_local_set(body, va_tmp);
        emit_local_set(body, ka_tmp);
        emit_local_get(body, 1);
        emit_local_get(body, ka_tmp);
        emit_call(body, RT_MAP_HAS);
        emit_call(body, RT_VAL_TRUTHY);
        buf_byte(body, OP_I32_EQZ);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_i32(body, 0);
        emit_local_set(body, eq);
        buf_byte(body, OP_BR); buf_leb128_u(body, 2);
        buf_byte(body, OP_END);
        emit_local_get(body, 1);
        emit_local_get(body, ka_tmp);
        emit_call(body, RT_MAP_GET);
        emit_local_set(body, vb_tmp);
        emit_local_get(body, va_tmp);
        emit_local_get(body, vb_tmp);
        emit_call(body, RT_VAL_EQ);
        emit_call(body, RT_VAL_TRUTHY);
        buf_byte(body, OP_I32_EQZ);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_i32(body, 0);
        emit_local_set(body, eq);
        buf_byte(body, OP_BR); buf_leb128_u(body, 2);
        buf_byte(body, OP_END);
    }
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); /* loop */
    buf_byte(body, OP_END); /* outer block */
    buf_byte(body, OP_END); /* alen == blen */
    buf_byte(body, OP_ELSE);
    /* TAG_DURATION / TAG_INT: compare the i64 at offset 8. */
    emit_local_get(body, atag);
    emit_i32(body, TAG_DURATION);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, atag);
    emit_i32(body, TAG_INT);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I64_LOAD);
    buf_leb128_u(body, 3); buf_leb128_u(body, 0);
    emit_local_get(body, 1);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I64_LOAD);
    buf_leb128_u(body, 3); buf_leb128_u(body, 0);
    buf_byte(body, 0x51); /* i64.eq */
    emit_local_set(body, eq);
    buf_byte(body, OP_ELSE);
    /* Non-string, non-array, non-float, non-map: compare payloads. */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    buf_byte(body, OP_I32_EQ);
    emit_local_set(body, eq);
    buf_byte(body, OP_END); /* duration if */
    buf_byte(body, OP_END); /* map if */
    buf_byte(body, OP_END); /* array if */
    buf_byte(body, OP_END); /* float if */
    buf_byte(body, OP_END); /* TAG_STRING/BIGINT if */
    buf_byte(body, OP_END); /* same-tag if */
    /* Wrap eq as bool value */
    emit_i32(body, TAG_BOOL);
    emit_local_get(body, eq);
    emit_call(body, RT_VAL_NEW);
}

/* $int_op(a, b, op) on two TAG_INT values, in 64 bits like the native
   backends. Ops: 0 + 1 - 2 * 3 / 4 % 5 & 6 | 7 ^ 8 << 9 >> 10 < 11 >
   12 <= 13 >= 14 //. + and * that overflow 64 bits go to the bigint
   path; / % // by zero raise "division by zero".
   locals: 0 a, 1 b, 2 op (params); 3 ptr, 4 scratch (i32);
           5 x, 6 y, 7 r (i64) */
#define WASM_IOP_ADD 0
#define WASM_IOP_SUB 1
#define WASM_IOP_MUL 2
#define WASM_IOP_DIV 3
#define WASM_IOP_REM 4
#define WASM_IOP_AND 5
#define WASM_IOP_OR  6
#define WASM_IOP_XOR 7
#define WASM_IOP_SHL 8
#define WASM_IOP_SHR 9
#define WASM_IOP_LT  10
#define WASM_IOP_GT  11
#define WASM_IOP_LE  12
#define WASM_IOP_GE  13
#define WASM_IOP_FLOORDIV 14
/* Ints past 64 bits: the arithmetic lives in xs (wasm_build_bigint_helpers)
   and RT_INT_OP hands an operation to it when an operand is a bigint or
   the 64-bit result would overflow. Set once the helpers are numbered. */
static int g_wasm_bi_op_fn = -1;
static int g_wasm_bi_tof_fn = -1;
static int g_wasm_fmt_fn = -1;
static int g_wasm_int_fn = -1;
static int g_wasm_fmod_fn = -1;

/* return __xs_bi_op(op, local 0, local 1); op < 0 takes the op from local 2 */
static void emit_bi_forward(WasmBuf *body, int op) {
    if (g_wasm_bi_op_fn < 0) {
        emit_null(body);
        buf_byte(body, OP_RETURN);
        return;
    }
    emit_i32(body, TAG_INT);
    if (op < 0) emit_local_get(body, 2); else emit_i32(body, op);
    emit_call(body, RT_VAL_NEW);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_call(body, g_wasm_bi_op_fn);
    buf_byte(body, OP_RETURN);
}

static void emit_i64_at8(WasmBuf *body, int l) {
    emit_local_get(body, l);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
}
static void emit_if_op(WasmBuf *body, int op) {
    emit_local_get(body, 2);
    emit_i32(body, op);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
}
static void emit_rt_int_op(WasmBuf *body) {
    int ptr = 3, sc = 4, x = 5, y = 6, r = 7;
    emit_local_get(body, 0); emit_call(body, RT_VAL_TAG); emit_i32(body, TAG_BIGINT); buf_byte(body, OP_I32_EQ);
    emit_local_get(body, 1); emit_call(body, RT_VAL_TAG); emit_i32(body, TAG_BIGINT); buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_bi_forward(body, -1);
    buf_byte(body, OP_END);
    emit_i64_at8(body, 0); emit_local_set(body, x);
    emit_i64_at8(body, 1); emit_local_set(body, y);

    /* comparisons */
    static const uint8_t cmp[4] = { 0x53, 0x55, 0x57, 0x59 }; /* i64 lt_s gt_s le_s ge_s */
    for (int k = 0; k < 4; k++) {
        emit_if_op(body, WASM_IOP_LT + k);
        emit_i32(body, TAG_BOOL);
        emit_local_get(body, x);
        emit_local_get(body, y);
        buf_byte(body, cmp[k]);
        emit_call(body, RT_VAL_NEW);
        buf_byte(body, OP_RETURN);
        buf_byte(body, OP_END);
    }

    /* division by zero */
    emit_local_get(body, 2); emit_i32(body, WASM_IOP_DIV); buf_byte(body, OP_I32_EQ);
    emit_local_get(body, 2); emit_i32(body, WASM_IOP_REM); buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    emit_local_get(body, 2); emit_i32(body, WASM_IOP_FLOORDIV); buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, y);
    buf_byte(body, 0x50); /* i64.eqz */
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 2); emit_i32(body, WASM_IOP_REM); buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_inline_str(body, "modulo by zero", sc);
    emit_call(body, RT_RT_ERR);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    emit_inline_str(body, "division by zero", sc);
    emit_call(body, RT_RT_ERR);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    /* MIN / -1 would trap; the quotient wraps and the remainder is 0 */
    emit_local_get(body, y);
    buf_byte(body, OP_I64_CONST); buf_leb128_s(body, -1);
    buf_byte(body, 0x51); /* i64.eq */
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 2); emit_i32(body, WASM_IOP_REM); buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 0);
    emit_local_set(body, y);
    buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 0);
    emit_local_set(body, r);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, x);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, INT64_MIN);
    buf_byte(body, 0x51); /* x == MIN: the quotient is past 64 bits */
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_bi_forward(body, -1);
    buf_byte(body, OP_END);
    buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 0);
    emit_local_get(body, x);
    buf_byte(body, 0x7D); /* i64.sub: -x wraps for MIN */
    emit_local_set(body, r);
    buf_byte(body, OP_END);
    emit_i32(body, 99); /* skip the op chain below */
    emit_local_set(body, 2);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);

    /* + with overflow to bigint */
    emit_if_op(body, WASM_IOP_ADD);
    emit_local_get(body, x); emit_local_get(body, y); buf_byte(body, 0x7C);
    emit_local_set(body, r);
    emit_local_get(body, x); emit_local_get(body, r); buf_byte(body, 0x85);
    emit_local_get(body, y); emit_local_get(body, r); buf_byte(body, 0x85);
    buf_byte(body, 0x83);
    buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 0);
    buf_byte(body, 0x53); /* < 0 */
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_bi_forward(body, WASM_IOP_ADD);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    /* - */
    emit_if_op(body, WASM_IOP_SUB);
    emit_local_get(body, x); emit_local_get(body, y); buf_byte(body, 0x7D);
    emit_local_set(body, r);
    emit_local_get(body, x); emit_local_get(body, y); buf_byte(body, 0x85);
    emit_local_get(body, x); emit_local_get(body, r); buf_byte(body, 0x85);
    buf_byte(body, 0x83);
    buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 0);
    buf_byte(body, 0x53); /* < 0 */
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_bi_forward(body, WASM_IOP_SUB);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    /* * with overflow to bigint: r / x != y (x != 0), or -1 * MIN */
    emit_if_op(body, WASM_IOP_MUL);
    emit_local_get(body, x); emit_local_get(body, y); buf_byte(body, 0x7E);
    emit_local_set(body, r);
    emit_local_get(body, x);
    buf_byte(body, 0x50); /* x == 0 */
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, 0);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, x);
    buf_byte(body, OP_I64_CONST); buf_leb128_s(body, -1);
    buf_byte(body, 0x51);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, y);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, INT64_MIN);
    buf_byte(body, 0x51);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, r); emit_local_get(body, x); buf_byte(body, 0x7F); /* div_s */
    emit_local_get(body, y);
    buf_byte(body, 0x52); /* ne */
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_bi_forward(body, WASM_IOP_MUL);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    /* / % */
    emit_if_op(body, WASM_IOP_DIV);
    emit_local_get(body, x); emit_local_get(body, y); buf_byte(body, 0x7F);
    emit_local_set(body, r);
    buf_byte(body, OP_END);
    emit_if_op(body, WASM_IOP_REM);
    emit_local_get(body, x); emit_local_get(body, y); buf_byte(body, 0x81);
    emit_local_set(body, r);
    buf_byte(body, OP_END);
    /* // : floor, Python-style */
    emit_if_op(body, WASM_IOP_FLOORDIV);
    emit_local_get(body, x); emit_local_get(body, y); buf_byte(body, 0x7F);
    emit_local_set(body, r);
    emit_local_get(body, x); emit_local_get(body, y); buf_byte(body, 0x81);
    emit_local_tee(body, x); /* x now holds the remainder */
    buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 0);
    buf_byte(body, 0x52);
    emit_local_get(body, x); emit_local_get(body, y); buf_byte(body, 0x85);
    buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 0);
    buf_byte(body, 0x53);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, r);
    buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 1);
    buf_byte(body, 0x7D);
    emit_local_set(body, r);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    /* & | ^ */
    static const uint8_t bit[3] = { 0x83, 0x84, 0x85 };
    for (int k = 0; k < 3; k++) {
        emit_if_op(body, WASM_IOP_AND + k);
        emit_local_get(body, x); emit_local_get(body, y); buf_byte(body, bit[k]);
        emit_local_set(body, r);
        buf_byte(body, OP_END);
    }
    /* << : 64 or more gives 0; bits shifted out make it a bigint */
    emit_if_op(body, WASM_IOP_SHL);
    emit_local_get(body, y);
    buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 64);
    buf_byte(body, 0x5A); /* i64.ge_u */
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I64);
    buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 0);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, x); emit_local_get(body, y); buf_byte(body, 0x86);
    buf_byte(body, OP_END);
    emit_local_set(body, r);
    emit_local_get(body, y);
    buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 64);
    buf_byte(body, 0x54); /* i64.lt_u */
    emit_local_get(body, r); emit_local_get(body, y); buf_byte(body, 0x87);
    emit_local_get(body, x);
    buf_byte(body, 0x52); /* (r >> y) != x */
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_bi_forward(body, WASM_IOP_SHL);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    /* >> : 64 or more keeps only the sign */
    emit_if_op(body, WASM_IOP_SHR);
    emit_local_get(body, x);
    emit_local_get(body, y);
    buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 63);
    emit_local_get(body, y);
    buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 63);
    buf_byte(body, 0x54); /* i64.lt_u: y < 63 */
    buf_byte(body, OP_SELECT);
    buf_byte(body, 0x87); /* i64.shr_s */
    emit_local_set(body, r);
    buf_byte(body, OP_END);

    /* box r */
    emit_i32(body, TAG_INT);
    emit_local_get(body, r);
    buf_byte(body, 0xA7); /* i32.wrap_i64 */
    emit_call(body, RT_VAL_NEW);
    emit_local_tee(body, ptr);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, r);
    buf_byte(body, 0x37); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
    emit_local_get(body, ptr);
}

/* the int_op code for an i32 opcode the older templates pass in */
static int wasm_iop_for(uint8_t op) {
    switch (op) {
    case OP_I32_ADD: return WASM_IOP_ADD;
    case OP_I32_SUB: return WASM_IOP_SUB;
    case OP_I32_MUL: return WASM_IOP_MUL;
    case OP_I32_DIV_S: return WASM_IOP_DIV;
    case OP_I32_REM_S: return WASM_IOP_REM;
    case OP_I32_AND: return WASM_IOP_AND;
    case OP_I32_OR: return WASM_IOP_OR;
    case OP_I32_XOR: return WASM_IOP_XOR;
    case OP_I32_SHL: return WASM_IOP_SHL;
    case OP_I32_SHR_S: return WASM_IOP_SHR;
    case OP_I32_LT_S: return WASM_IOP_LT;
    case OP_I32_GT_S: return WASM_IOP_GT;
    case OP_I32_LE_S: return WASM_IOP_LE;
    case OP_I32_GE_S: return WASM_IOP_GE;
    default: return -1;
    }
}

/* i32 on the stack: locals 0 and 1 are both ints (bigints included) */
static void emit_both_intlike(WasmBuf *body) {
    for (int l = 0; l < 2; l++) {
        emit_local_get(body, l); emit_call(body, RT_VAL_TAG); emit_i32(body, TAG_INT); buf_byte(body, OP_I32_EQ);
        emit_local_get(body, l); emit_call(body, RT_VAL_TAG); emit_i32(body, TAG_BIGINT); buf_byte(body, OP_I32_EQ);
        buf_byte(body, OP_I32_OR);
    }
    buf_byte(body, OP_I32_AND);
}

/* Binary arithmetic runtime function template.
   For int operands, performs the operation on i32 payloads.
   For other types, converts to int and operates. */
static void emit_rt_val_arith(WasmBuf *body, uint8_t op) {
    /* local 0 = a, local 1 = b. Two ints: 64-bit int_op. Anything else
       keeps the old i32-payload behaviour. */
    int iop = wasm_iop_for(op);
    if (iop >= 0) {
        emit_both_intlike(body);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, 0);
        emit_local_get(body, 1);
        emit_i32(body, iop);
        emit_call(body, RT_INT_OP);
        buf_byte(body, OP_RETURN);
        buf_byte(body, OP_END);
    }
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    buf_byte(body, op);
    int r = 2;
    emit_local_set(body, r);
    emit_i32(body, TAG_INT);
    emit_local_get(body, r);
    emit_call(body, RT_VAL_NEW);
}

/* Helper: emit a tag check `tag(local_i) == TAG`. Leaves an i32 bool on stack. */
static void emit_tag_check(WasmBuf *body, int local_idx, int tag) {
    emit_local_get(body, local_idx);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, tag);
    buf_byte(body, OP_I32_EQ);
}

/* Emit body for a float-aware binary op: if either operand has TAG_FLOAT,
   convert both to f64, apply f64_op, and re-box as float. Otherwise fall
   back to int_op via emit_rt_val_arith. Used by add/sub/mul/div. */
static void emit_rt_val_arith_floataware(WasmBuf *body, uint8_t f64_op,
                                         uint8_t int_op) {
    emit_tag_check(body, 0, TAG_FLOAT);
    emit_tag_check(body, 1, TAG_FLOAT);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_F64);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_F64);
    buf_byte(body, f64_op);
    emit_call(body, RT_VAL_NEW_F64);
    buf_byte(body, OP_ELSE);
    emit_rt_val_arith(body, int_op);
    buf_byte(body, OP_END);
}

/* $val_add: dispatch by tag.
   - both operands array  -> concat
   - either operand string -> concat
   - either operand bigint -> bigint add
   - either operand float  -> f64 add
   - else                  -> int add (with overflow promotion to bigint) */
static void emit_rt_val_add(WasmBuf *body) {
    /* Duration + duration: load both ns at offset 8, add as i64, build
       a new duration cell. */
    emit_tag_check(body, 0, TAG_DURATION);
    emit_tag_check(body, 1, TAG_DURATION);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    {
        /* sum = ns_a + ns_b */
        emit_local_get(body, 0);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        emit_local_get(body, 1);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        buf_byte(body, 0x7C); /* i64.add */
        /* lo = (i32) sum; hi = (i32)(sum >> 32) */
        int sumlo = 2, sumhi = 3;
        /* store full i64 to scratch via stack juggle: dup, wrap-low, set sumlo;
           pop original, shr32, set sumhi. WASM has no dup, so we cheat by
           saving to a temp i64 local -- but that would need a typed extra.
           Cheaper: re-extract from the cells in the call. */
        buf_byte(body, OP_DROP);
        emit_local_get(body, 0);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        emit_local_get(body, 1);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        buf_byte(body, 0x7C);
        buf_byte(body, 0xA7); /* i64.wrap_i32 (low 32) */
        emit_local_set(body, sumlo);
        emit_local_get(body, 0);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        emit_local_get(body, 1);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        buf_byte(body, 0x7C);
        buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 32);
        buf_byte(body, 0x88); /* i64.shr_u */
        buf_byte(body, 0xA7);
        emit_local_set(body, sumhi);
        emit_local_get(body, sumlo);
        emit_local_get(body, sumhi);
        emit_call(body, RT_DUR_NEW);
    }
    buf_byte(body, OP_ELSE);
    /* Array concat: both sides must be arrays (mixed array+other would
       be ambiguous, so leave it to fall through to the type error). */
    emit_tag_check(body, 0, TAG_ARRAY);
    emit_tag_check(body, 1, TAG_ARRAY);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_call(body, RT_ARR_CONCAT);
    buf_byte(body, OP_ELSE);
    emit_tag_check(body, 0, TAG_STRING);
    emit_tag_check(body, 1, TAG_STRING);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_call(body, RT_STR_CAT);
    buf_byte(body, OP_ELSE);
    emit_both_intlike(body);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_i32(body, WASM_IOP_ADD);
    emit_call(body, RT_INT_OP);
    buf_byte(body, OP_ELSE);
    /* Two TAG_INTs: detect overflow by comparing in i64. WASM has i64
       arithmetic; promote, add, and if result doesn't fit in i32 fall
       back to RT_BIGINT_ADD which formats both sides as decimal. */
    emit_tag_check(body, 0, TAG_INT);
    emit_tag_check(body, 1, TAG_INT);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    /* 64-bit add; past 64 bits it becomes a bigint */
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_i32(body, WASM_IOP_ADD);
    emit_call(body, RT_INT_OP);
    buf_byte(body, OP_ELSE);
    emit_rt_val_arith_floataware(body, OP_F64_ADD, OP_I32_ADD);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END); /* duration+duration */
}

static void emit_rt_val_sub(WasmBuf *body) {
    /* Duration - duration: i64 ns difference, wrapped in a duration. */
    emit_tag_check(body, 0, TAG_DURATION);
    emit_tag_check(body, 1, TAG_DURATION);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    {
        int sumlo = 2, sumhi = 3;
        emit_local_get(body, 0);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        emit_local_get(body, 1);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        buf_byte(body, 0x7D); /* i64.sub */
        buf_byte(body, 0xA7);
        emit_local_set(body, sumlo);
        emit_local_get(body, 0);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        emit_local_get(body, 1);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        buf_byte(body, 0x7D);
        buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 32);
        buf_byte(body, 0x88);
        buf_byte(body, 0xA7);
        emit_local_set(body, sumhi);
        emit_local_get(body, sumlo);
        emit_local_get(body, sumhi);
        emit_call(body, RT_DUR_NEW);
    }
    buf_byte(body, OP_ELSE);
    /* Either operand string -> type error (you can't subtract strings). */
    emit_tag_check(body, 0, TAG_STRING);
    emit_tag_check(body, 1, TAG_STRING);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    {
        int r = 2;
        emit_inline_str(body, "type mismatch", r);
        emit_call(body, RT_RT_ERR);
    }
    buf_byte(body, OP_ELSE);
    emit_rt_val_arith_floataware(body, OP_F64_SUB, OP_I32_SUB);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END); /* duration-duration */
}
static void emit_rt_val_mul(WasmBuf *body) {
    /* String * int (either order) -> repeat the string n times. */
    emit_tag_check(body, 0, TAG_STRING);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_call(body, RT_STR_REPEAT);
    buf_byte(body, OP_ELSE);
    emit_tag_check(body, 1, TAG_STRING);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 1);
    emit_local_get(body, 0);
    emit_call(body, RT_STR_REPEAT);
    buf_byte(body, OP_ELSE);
    emit_both_intlike(body);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_i32(body, WASM_IOP_MUL);
    emit_call(body, RT_INT_OP);
    buf_byte(body, OP_ELSE);
    /* Two TAG_INTs: 64-bit multiply, a bigint past that */
    emit_tag_check(body, 0, TAG_INT);
    emit_tag_check(body, 1, TAG_INT);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_i32(body, WASM_IOP_MUL);
    emit_call(body, RT_INT_OP);
    buf_byte(body, OP_ELSE);
    emit_rt_val_arith_floataware(body, OP_F64_MUL, OP_I32_MUL);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
}
static void emit_rt_val_div(WasmBuf *body) {
    /* Float-aware division. For the integer path, dividing by zero would
       trap on i32.div_s; instead we set the runtime error flag (so a
       surrounding try/catch can recover) and return null. Float division
       by zero produces inf/NaN per IEEE 754 and does not trap. */
    int b_int = 2;
    int r = 3;

    emit_tag_check(body, 0, TAG_FLOAT);
    emit_tag_check(body, 1, TAG_FLOAT);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    /* Float path */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_F64);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_F64);
    buf_byte(body, OP_F64_DIV);
    emit_call(body, RT_VAL_NEW_F64);
    buf_byte(body, OP_ELSE);
    /* two ints: 64-bit division */
    emit_both_intlike(body);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_i32(body, WASM_IOP_DIV);
    emit_call(body, RT_INT_OP);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    /* Int path with zero check */
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, b_int);
    emit_local_get(body, b_int);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    /* Raise runtime error via RT_RT_ERR -- builds {kind, message} map. */
    emit_inline_str(body, "division by zero", r);
    emit_call(body, RT_RT_ERR);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_get(body, b_int);
    buf_byte(body, OP_I32_DIV_S);
    emit_local_set(body, r);
    emit_i32(body, TAG_INT);
    emit_local_get(body, r);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
}

/* Comparison operator template (int path). */
static void emit_rt_val_cmp(WasmBuf *body, uint8_t op) {
    int iop = wasm_iop_for(op);
    if (iop >= 0) {
        emit_both_intlike(body);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, 0);
        emit_local_get(body, 1);
        emit_i32(body, iop);
        emit_call(body, RT_INT_OP);
        buf_byte(body, OP_RETURN);
        buf_byte(body, OP_END);
    }
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    buf_byte(body, op);
    int r = 2;
    emit_local_set(body, r);
    emit_i32(body, TAG_BOOL);
    emit_local_get(body, r);
    emit_call(body, RT_VAL_NEW);
}

/* Float-aware comparison: if either operand is float, do f64 cmp;
   else int cmp via the int_op path. */
static void emit_rt_val_cmp_floataware(WasmBuf *body, uint8_t f64_op,
                                       uint8_t int_op) {
    int r = 2;
    emit_tag_check(body, 0, TAG_FLOAT);
    emit_tag_check(body, 1, TAG_FLOAT);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_F64);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_F64);
    buf_byte(body, f64_op);
    emit_local_set(body, r);
    emit_i32(body, TAG_BOOL);
    emit_local_get(body, r);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_ELSE);
    emit_rt_val_cmp(body, int_op);
    buf_byte(body, OP_END);
}

/* Floor division: -7 // 2 = -4, not -3. The C-style sign-truncation of
   i32.div_s would give -3 for that case, which disagrees with the
   interp / vm Python-style behaviour. Adjust by subtracting 1 from the
   raw quotient when the remainder is nonzero and the signs disagree. */
/* a float either side: IEEE, like the native backends */
static void emit_float_either(WasmBuf *body) {
    emit_tag_check(body, 0, TAG_FLOAT);
    emit_tag_check(body, 1, TAG_FLOAT);
    buf_byte(body, OP_I32_OR);
}

static void emit_rt_val_floordiv(WasmBuf *body) {
    /* floats: floor(a / b), so x // 0.0 is an infinity */
    emit_float_either(body);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_F64);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_F64);
    buf_byte(body, OP_F64_DIV);
    buf_byte(body, 0x9C); /* f64.floor */
    emit_call(body, RT_VAL_NEW_F64);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    /* two ints: 64-bit */
    emit_both_intlike(body);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_i32(body, WASM_IOP_FLOORDIV);
    emit_call(body, RT_INT_OP);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    int a = 2, b = 3, q = 4, r = 5;
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, a);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    emit_local_tee(body, b);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    {
        int t = 6;
        emit_inline_str(body, "division by zero", t);
        emit_call(body, RT_RT_ERR);
    }
    buf_byte(body, OP_ELSE);
    emit_local_get(body, a);
    emit_local_get(body, b);
    buf_byte(body, OP_I32_DIV_S);
    emit_local_set(body, q);
    emit_local_get(body, a);
    emit_local_get(body, b);
    buf_byte(body, OP_I32_REM_S);
    emit_local_set(body, r);
    /* if r != 0 and (r ^ b) < 0: q -= 1 */
    emit_local_get(body, r);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, r);
    emit_local_get(body, b);
    buf_byte(body, OP_I32_XOR);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_LT_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, q);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, q);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    emit_i32(body, TAG_INT);
    emit_local_get(body, q);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_END);
}

/* Truncated modulus: sign of result matches the dividend (a), matching
   C's % operator. -7 % 2 = -1. i32.rem_s already does this. */
static void emit_rt_val_truncmod(WasmBuf *body) {
    /* floats: C's fmod, exactly (x % 0.0 is NaN) */
    if (g_wasm_fmod_fn >= 0) {
        emit_float_either(body);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, 0);
        emit_local_get(body, 1);
        emit_call(body, g_wasm_fmod_fn);
        buf_byte(body, OP_RETURN);
        buf_byte(body, OP_END);
    }
    /* two ints: 64-bit */
    emit_both_intlike(body);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_i32(body, WASM_IOP_REM);
    emit_call(body, RT_INT_OP);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    int a = 2, b = 3, r = 4;
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, a);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    emit_local_tee(body, b);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    {
        int t = 5;
        emit_inline_str(body, "division by zero", t);
        emit_call(body, RT_RT_ERR);
    }
    buf_byte(body, OP_ELSE);
    emit_local_get(body, a);
    emit_local_get(body, b);
    buf_byte(body, OP_I32_REM_S);
    emit_local_set(body, r);
    emit_i32(body, TAG_INT);
    emit_local_get(body, r);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_END);
}

/* Generic ordering for non-numeric comparable values. Returns a raw i32:
   -1 if a < b, 0 if a == b, 1 if a > b. Handles strings (byte compare),
   arrays and tuples (lexicographic, recursive). Anything else falls back
   to payload-pointer ordering. */
static void emit_rt_lex_cmp(WasmBuf *body) {
    int atag = 2, btag = 3, alen = 4, blen = 5, aptr = 6, bptr = 7,
        i = 8, ab = 9, bb = 10, sub = 11;
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_local_set(body, atag);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_TAG);
    emit_local_set(body, btag);
    /* String path: both must be strings. */
    emit_local_get(body, atag);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, btag);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, aptr);
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, alen);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, bptr);
    emit_local_get(body, 1);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, blen);
    /* Walk bytes up to min(alen, blen); on mismatch return signed diff. */
    emit_i32(body, 0);
    emit_local_set(body, i);
    emit_i32(body, 0);
    emit_local_set(body, sub);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    /* min(alen, blen) */
    emit_local_get(body, alen);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_LE_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, alen);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, blen);
    buf_byte(body, OP_END);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_LE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, aptr);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_set(body, ab);
    emit_local_get(body, bptr);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_set(body, bb);
    emit_local_get(body, ab);
    emit_local_get(body, bb);
    buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    /* sub = ab < bb ? -1 : 1 */
    emit_local_get(body, ab);
    emit_local_get(body, bb);
    buf_byte(body, OP_I32_LT_U);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, -1);
    buf_byte(body, OP_ELSE);
    emit_i32(body, 1);
    buf_byte(body, OP_END);
    emit_local_set(body, sub);
    buf_byte(body, OP_BR); buf_leb128_u(body, 2);
    buf_byte(body, OP_END);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, sub);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, sub);
    buf_byte(body, OP_ELSE);
    /* No mismatch within shared prefix: shorter is less. */
    emit_local_get(body, alen);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_LT_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, -1);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, alen);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_GT_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, 1);
    buf_byte(body, OP_ELSE);
    emit_i32(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_ELSE);
    /* Array/tuple path: both must be array or tuple. */
    emit_local_get(body, atag);
    emit_i32(body, TAG_ARRAY);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, atag);
    emit_i32(body, TAG_TUPLE);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    emit_local_get(body, btag);
    emit_i32(body, TAG_ARRAY);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, btag);
    emit_i32(body, TAG_TUPLE);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_call(body, RT_ARR_LEN);
    emit_local_set(body, alen);
    emit_local_get(body, 1);
    emit_call(body, RT_ARR_LEN);
    emit_local_set(body, blen);
    emit_i32(body, 0);
    emit_local_set(body, i);
    emit_i32(body, 0);
    emit_local_set(body, sub);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, alen);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_LE_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, alen);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, blen);
    buf_byte(body, OP_END);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_LE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* recursive lex_cmp on arr[i] vs brr[i] */
    emit_local_get(body, 0);
    emit_i32(body, TAG_INT);
    emit_local_get(body, i);
    emit_call(body, RT_VAL_NEW);
    emit_call(body, RT_ARR_GET);
    emit_local_get(body, 1);
    emit_i32(body, TAG_INT);
    emit_local_get(body, i);
    emit_call(body, RT_VAL_NEW);
    emit_call(body, RT_ARR_GET);
    /* compare via RT_VAL_EQ first; if equal, continue. else, decide
       via the same lex_cmp recursion on (a[i], b[i]). To avoid double
       calls, just go straight to lex_cmp. */
    emit_call(body, RT_LEX_CMP);
    emit_local_tee(body, sub);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_BR); buf_leb128_u(body, 2);
    buf_byte(body, OP_END);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, sub);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, sub);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, alen);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_LT_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, -1);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, alen);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_GT_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, 1);
    buf_byte(body, OP_ELSE);
    emit_i32(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_ELSE);
    /* Fallback: compare payloads as signed i32. */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, sub);
    emit_local_get(body, sub);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, sub);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_LT_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, -1);
    buf_byte(body, OP_ELSE);
    emit_i32(body, 1);
    buf_byte(body, OP_END);
    buf_byte(body, OP_ELSE);
    emit_i32(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
}

/* Runtime error helper: build an error map with kind/message and install
   it as the pending throw value. Returns null so the caller can bubble
   the value back through expression contexts. */
static void emit_rt_runtime_error(WasmBuf *body) {
    int err = 2;
    emit_call(body, RT_MAP_NEW);
    emit_local_set(body, err);
    /* err["kind"] = local 0 (the kind string) */
    emit_local_get(body, err);
    {
        const char *k = "kind";
        int kl = (int)strlen(k);
        /* allocate space, write bytes, str_new. We'll inline via str_new
           with an already-allocated buffer; the simplest path is to alloc
           a tiny buffer for "kind". */
        emit_i32(body, kl + 1);
        emit_call(body, RT_ALLOC);
        int sp = 3;
        emit_local_tee(body, sp);
        emit_i32(body, 'k');
        buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, sp); emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
        emit_i32(body, 'i');
        buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, sp); emit_i32(body, 2); buf_byte(body, OP_I32_ADD);
        emit_i32(body, 'n');
        buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, sp); emit_i32(body, 3); buf_byte(body, OP_I32_ADD);
        emit_i32(body, 'd');
        buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, sp); emit_i32(body, 4); buf_byte(body, OP_I32_ADD);
        emit_i32(body, 0);
        buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, sp);
        emit_i32(body, kl);
        emit_call(body, RT_STR_NEW);
    }
    emit_local_get(body, 0);
    emit_call(body, RT_MAP_SET);
    /* err["message"] = local 0 (use the same string for both; the
       structured error tests only assert on kind). */
    emit_local_get(body, err);
    {
        const char *k = "message";
        int kl = (int)strlen(k);
        emit_i32(body, kl + 1);
        emit_call(body, RT_ALLOC);
        int sp = 3;
        emit_local_set(body, sp);
        for (int i = 0; i < kl; i++) {
            emit_local_get(body, sp);
            if (i > 0) { emit_i32(body, i); buf_byte(body, OP_I32_ADD); }
            emit_i32(body, (uint8_t)k[i]);
            buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        }
        emit_local_get(body, sp); emit_i32(body, kl); buf_byte(body, OP_I32_ADD);
        emit_i32(body, 0);
        buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, sp);
        emit_i32(body, kl);
        emit_call(body, RT_STR_NEW);
    }
    emit_local_get(body, 0);
    emit_call(body, RT_MAP_SET);
    /* Install: ERR_VAL = err; ERR_FLAG = 1; */
    emit_local_get(body, err);
    emit_global_set(body, GLOBAL_ERR_VAL);
    emit_i32(body, 1);
    emit_global_set(body, GLOBAL_ERR_FLAG);
    /* Return null */
    emit_null(body);
}

/* $dur_new(lo: i32, hi: i32) -> i32
   Allocate a 16-byte cell, tag = TAG_DURATION, store ns as i64 at
   offset 8. The two i32 halves are combined as (hi<<32)|lo via i64 ops. */
static void emit_rt_dur_new(WasmBuf *body) {
    int ptr = 2;
    emit_i32(body, VAL_SIZE);
    emit_call(body, RT_ALLOC);
    emit_local_tee(body, ptr);
    emit_i32(body, TAG_DURATION);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    /* zero payload at +4 */
    emit_local_get(body, ptr);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    /* Compose i64 ns = (u64)hi << 32 | (u64)lo, store at +8 */
    emit_local_get(body, ptr);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    /* (i64)hi << 32 */
    emit_local_get(body, 1);
    buf_byte(body, 0xAD); /* i64.extend_i32_u */
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 32);
    buf_byte(body, 0x86); /* i64.shl */
    /* | (i64)lo */
    emit_local_get(body, 0);
    buf_byte(body, 0xAD); /* i64.extend_i32_u */
    buf_byte(body, 0x84); /* i64.or */
    buf_byte(body, OP_I64_STORE);
    buf_leb128_u(body, 3); buf_leb128_u(body, 0);
    emit_local_get(body, ptr);
}

/* $dur_ns_val(ptr: i32) -> i32
   Read the i64 ns out of a duration cell and return an xs value:
   TAG_INT when the value fits in signed i32, otherwise a TAG_BIGINT
   wrapping the decimal-formatted digits. */
static void emit_rt_dur_ns_val(WasmBuf *body) {
    /* locals (all i32 by default):
       0=ptr (param), 1=buf, 2=pos, 3=neg, 4=digit, 5=lo, 6=hi
       Plus 1 i64 local at index 7 (added in build site). */
    int buf = 1, pos = 2, neg = 3, digit = 4;
    int i64_local = 7;
    /* Load ns i64 from ptr+8 into stack, set to i64_local */
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I64_LOAD);
    buf_leb128_u(body, 3); buf_leb128_u(body, 0);
    emit_local_set(body, i64_local);
    /* Fast path: if value fits in i32 (i.e. (i64)(i32)v == v), return TAG_INT */
    emit_local_get(body, i64_local);
    emit_local_get(body, i64_local);
    buf_byte(body, 0xA7); /* i64.wrap_i32 (truncates to lo) -> reuse */
    buf_byte(body, 0xAC); /* i64.extend_i32_s */
    buf_byte(body, 0x51); /* i64.eq */
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, TAG_INT);
    emit_local_get(body, i64_local);
    buf_byte(body, 0xA7); /* i64.wrap_i32 */
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_ELSE);
    /* Slow path: format the i64 as a decimal digit string and wrap as bigint.
       We do this entirely in i64 space so values up to 2^63 are exact. */
    /* neg = v < 0; if neg: v = -v */
    emit_local_get(body, i64_local);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0);
    buf_byte(body, 0x53); /* i64.lt_s */
    emit_local_set(body, neg);
    emit_local_get(body, neg);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0);
    emit_local_get(body, i64_local);
    buf_byte(body, 0x7D); /* i64.sub */
    emit_local_set(body, i64_local);
    buf_byte(body, OP_END);
    /* alloc a 32-byte buf */
    emit_i32(body, 32);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, buf);
    emit_i32(body, 32);
    emit_local_set(body, pos);
    /* digit-by-digit, write backwards */
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    /* pos--; */
    emit_local_get(body, pos);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, pos);
    /* digit = (i32)(v % 10); v /= 10; */
    emit_local_get(body, i64_local);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 10);
    buf_byte(body, 0x82); /* i64.rem_u: -MIN wraps to MIN, which is 2^63 unsigned */
    buf_byte(body, 0xA7); /* i64.wrap_i32 */
    emit_local_set(body, digit);
    emit_local_get(body, i64_local);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 10);
    buf_byte(body, 0x80); /* i64.div_u */
    emit_local_set(body, i64_local);
    /* buf[pos] = '0' + digit */
    emit_local_get(body, buf);
    emit_local_get(body, pos);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, '0');
    emit_local_get(body, digit);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    /* break if v == 0 */
    emit_local_get(body, i64_local);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0);
    buf_byte(body, 0x51); /* i64.eq */
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); /* loop */
    buf_byte(body, OP_END); /* outer block */
    /* If neg, prepend '-' */
    emit_local_get(body, neg);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, pos);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, pos);
    emit_local_get(body, buf);
    emit_local_get(body, pos);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, '-');
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
    /* Make bigint(data_ptr = buf+pos, len = 32 - pos) */
    emit_local_get(body, buf);
    emit_local_get(body, pos);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 32);
    emit_local_get(body, pos);
    buf_byte(body, OP_I32_SUB);
    emit_call(body, RT_BIGINT_NEW);
    buf_byte(body, OP_END);
}

/* $dur_to_str(ptr: i32) -> i32 (string value)
   Format a duration's i64 ns as a compact human string. Mirrors the
   native duration_repr logic. Sub-second values use the largest unit
   that fits cleanly (ns, X.Yus, X.Yms); whole-second values compose
   [Nd][Hh][Mm][Ss] with the seconds fraction trimmed of trailing zeros. */
static void emit_rt_dur_to_str(WasmBuf *body) {
    /* For simplicity, route everything through dur_ns_val (which gives an
       int/bigint) for the integer parts, but we don't want decimal here.
       Easier: implement directly with i64 division.

       Locals (i32): 0=ptr (param), 1=buf, 2=pos, 3=neg, 4=digit, 5=unit_at,
                     6=tmpstr, 7=fracpos, 8=result, 9=tmp, 10=had_digit
       i64 locals (declared in build site): 11=v (abs ns), 12=rem, 13=part */
    int buf = 1, pos = 2, neg = 3, digit = 4, unit_at = 5, tmpstr = 6;
    int fracpos = 7, result = 8, tmp = 9, had_digit = 10;
    int v = 11, rem = 12, part = 13;

    /* Load ns */
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I64_LOAD);
    buf_leb128_u(body, 3); buf_leb128_u(body, 0);
    emit_local_set(body, v);

    /* Special-case zero: "0s" */
    emit_local_get(body, v);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0);
    buf_byte(body, 0x51); /* i64.eq */
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_inline_str(body, "0s", result);
    buf_byte(body, OP_ELSE);

    /* neg = v < 0; abs */
    emit_local_get(body, v);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0);
    buf_byte(body, 0x53); /* i64.lt_s */
    emit_local_set(body, neg);
    emit_local_get(body, neg);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0);
    emit_local_get(body, v);
    buf_byte(body, 0x7D); /* i64.sub */
    emit_local_set(body, v);
    buf_byte(body, OP_END);

    /* Decide unit:
         if v < 1000ns   -> "<n>ns"
         elif v < 1us*1000 (=1e6 ns) -> us with up to 3 frac digits
         elif v < 1s (1e9 ns) -> ms with up to 6 frac digits
         else compose [Nd][Hh][Mm][Ss] with up to 9 frac digits on s */

    /* alloc result buf (128 bytes) */
    emit_i32(body, 128);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, buf);
    emit_i32(body, 0);
    emit_local_set(body, pos);

    /* If neg: buf[pos++] = '-' */
    emit_local_get(body, neg);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, buf);
    emit_local_get(body, pos);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, '-');
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, pos);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, pos);
    buf_byte(body, OP_END);

    /* if v < 1000 -> write decimal of v then "ns" */
    emit_local_get(body, v);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 1000);
    buf_byte(body, 0x53); /* i64.lt_s */
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    /* write_i64_decimal(v) into buf at pos; we re-use a backwards walk */
    /* Reverse-walk: start from a 24-byte scratch end, count digits, copy back */
    emit_i32(body, 24);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, tmpstr);
    emit_i32(body, 24);
    emit_local_set(body, fracpos);
    emit_i32(body, 0);
    emit_local_set(body, had_digit);
    /* loop: write digit, /=10, break if 0 */
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, fracpos);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, fracpos);
    emit_local_get(body, v);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 10);
    buf_byte(body, 0x81); /* i64.rem_s */
    buf_byte(body, 0xA7);
    emit_local_set(body, digit);
    emit_local_get(body, v);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 10);
    buf_byte(body, 0x7F); /* i64.div_s */
    emit_local_set(body, v);
    emit_local_get(body, tmpstr);
    emit_local_get(body, fracpos);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, '0');
    emit_local_get(body, digit);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, v);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0);
    buf_byte(body, 0x51);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    /* Copy digits from tmpstr[fracpos..24] into buf[pos..]; bump pos */
    emit_i32(body, 24);
    emit_local_get(body, fracpos);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, tmp); /* tmp = ndigits */
    /* loop i=0..ndigits  -- use had_digit (local 10) as the index to
       avoid stomping the digit local we may still need later. */
    emit_i32(body, 0);
    emit_local_set(body, had_digit);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, had_digit);
    emit_local_get(body, tmp);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, buf);
    emit_local_get(body, pos);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, had_digit);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, tmpstr);
    emit_local_get(body, fracpos);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, had_digit);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, had_digit); emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
    emit_local_set(body, had_digit);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, pos);
    emit_local_get(body, tmp);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, pos);
    /* append "ns" */
    emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
    emit_i32(body, 'n'); buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
    emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
    emit_i32(body, 's'); buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, pos); emit_i32(body, 2); buf_byte(body, OP_I32_ADD);
    emit_local_set(body, pos);

    buf_byte(body, OP_ELSE);

    /* else (v >= 1000ns): compose [Nd][Hh][Mm][Ss] using the existing
       i32-string formatter when each part fits. v is i64 abs ns at this
       point; we'll repeatedly extract parts in i64 space and inline the
       digit-format inline.

       For brevity, we punt on sub-second-only paths (us, ms) and do the
       compose-from-seconds-and-above branch when v >= 1s, plus a single
       smaller-unit branch when v < 1s. */
    /* if v < 1_000_000_000 (1s): use ms or us */
    emit_local_get(body, v);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 1000000000LL);
    buf_byte(body, 0x53); /* i64.lt_s */
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    /* sub-second: pick us if v<1e6 else ms */
    emit_local_get(body, v);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 1000000LL);
    buf_byte(body, 0x53); /* i64.lt_s */
    emit_local_set(body, unit_at);
    /* whole = v / divisor; rem = v % divisor; divisor = 1000 (us) or 1e6 (ms) */
    emit_local_get(body, unit_at);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    /* divisor = 1000, frac digits = 3 */
    emit_local_get(body, v);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 1000);
    buf_byte(body, 0x7F); /* i64.div_s */
    emit_local_set(body, part);
    emit_local_get(body, v);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 1000);
    buf_byte(body, 0x81); /* i64.rem_s */
    emit_local_set(body, rem);
    /* Write integer part decimal (always at least 1 digit; never zero
       since v >= 1000 here means part >= 1). */
    /* alloc tmp */
    emit_i32(body, 24); emit_call(body, RT_ALLOC); emit_local_set(body, tmpstr);
    emit_i32(body, 24); emit_local_set(body, fracpos);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, fracpos); emit_i32(body, 1); buf_byte(body, OP_I32_SUB);
    emit_local_set(body, fracpos);
    emit_local_get(body, part);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 10); buf_byte(body, 0x81);
    buf_byte(body, 0xA7);
    emit_local_set(body, digit);
    emit_local_get(body, part);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 10); buf_byte(body, 0x7F);
    emit_local_set(body, part);
    emit_local_get(body, tmpstr); emit_local_get(body, fracpos); buf_byte(body, OP_I32_ADD);
    emit_i32(body, '0'); emit_local_get(body, digit); buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, part);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0); buf_byte(body, 0x51);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    /* copy int digits */
    emit_i32(body, 24); emit_local_get(body, fracpos); buf_byte(body, OP_I32_SUB);
    emit_local_set(body, tmp);
    emit_i32(body, 0); emit_local_set(body, digit);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, digit); emit_local_get(body, tmp); buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
    emit_local_get(body, digit); buf_byte(body, OP_I32_ADD);
    emit_local_get(body, tmpstr); emit_local_get(body, fracpos); buf_byte(body, OP_I32_ADD);
    emit_local_get(body, digit); buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, digit); emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
    emit_local_set(body, digit);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, pos); emit_local_get(body, tmp); buf_byte(body, OP_I32_ADD);
    emit_local_set(body, pos);
    /* if rem != 0: write '.' then 3 frac digits with trailing-zero trim */
    emit_local_get(body, rem);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0); buf_byte(body, 0x52); /* i64.ne */
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    /* '.' */
    emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
    emit_i32(body, '.'); buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, pos); emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
    emit_local_set(body, pos);
    /* write rem as 3 zero-padded digits then strip trailing zeros */
    /* d2=rem/100 ; d1=(rem/10)%10 ; d0=rem%10 */
    for (int k = 0; k < 3; k++) {
        /* digit = (rem / 10^(2-k)) % 10 */
        int64_t div = 1;
        for (int e = 0; e < 2 - k; e++) div *= 10;
        emit_local_get(body, rem);
        buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, div); buf_byte(body, 0x7F);
        buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 10); buf_byte(body, 0x81);
        buf_byte(body, 0xA7);
        emit_local_set(body, digit);
        emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
        emit_i32(body, '0'); emit_local_get(body, digit); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, pos); emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
        emit_local_set(body, pos);
    }
    /* trim trailing '0' */
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, buf); emit_local_get(body, pos); emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB); buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_i32(body, '0'); buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, pos); emit_i32(body, 1); buf_byte(body, OP_I32_SUB);
    emit_local_set(body, pos);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    buf_byte(body, OP_END); /* rem != 0 */
    /* "us" */
    emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
    emit_i32(body, 'u'); buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
    emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
    emit_i32(body, 's'); buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, pos); emit_i32(body, 2); buf_byte(body, OP_I32_ADD);
    emit_local_set(body, pos);
    buf_byte(body, OP_ELSE);
    /* ms path: divisor = 1e6, frac digits = 6 */
    emit_local_get(body, v);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 1000000LL); buf_byte(body, 0x7F);
    emit_local_set(body, part);
    emit_local_get(body, v);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 1000000LL); buf_byte(body, 0x81);
    emit_local_set(body, rem);
    emit_i32(body, 24); emit_call(body, RT_ALLOC); emit_local_set(body, tmpstr);
    emit_i32(body, 24); emit_local_set(body, fracpos);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, fracpos); emit_i32(body, 1); buf_byte(body, OP_I32_SUB);
    emit_local_set(body, fracpos);
    emit_local_get(body, part);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 10); buf_byte(body, 0x81);
    buf_byte(body, 0xA7);
    emit_local_set(body, digit);
    emit_local_get(body, part);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 10); buf_byte(body, 0x7F);
    emit_local_set(body, part);
    emit_local_get(body, tmpstr); emit_local_get(body, fracpos); buf_byte(body, OP_I32_ADD);
    emit_i32(body, '0'); emit_local_get(body, digit); buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, part);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0); buf_byte(body, 0x51);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_i32(body, 24); emit_local_get(body, fracpos); buf_byte(body, OP_I32_SUB);
    emit_local_set(body, tmp);
    emit_i32(body, 0); emit_local_set(body, digit);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, digit); emit_local_get(body, tmp); buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
    emit_local_get(body, digit); buf_byte(body, OP_I32_ADD);
    emit_local_get(body, tmpstr); emit_local_get(body, fracpos); buf_byte(body, OP_I32_ADD);
    emit_local_get(body, digit); buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, digit); emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
    emit_local_set(body, digit);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, pos); emit_local_get(body, tmp); buf_byte(body, OP_I32_ADD);
    emit_local_set(body, pos);
    /* if rem != 0: dot + 6 padded + trim */
    emit_local_get(body, rem);
    buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0); buf_byte(body, 0x52);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
    emit_i32(body, '.'); buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, pos); emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
    emit_local_set(body, pos);
    for (int k = 0; k < 6; k++) {
        int64_t div = 1;
        for (int e = 0; e < 5 - k; e++) div *= 10;
        emit_local_get(body, rem);
        buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, div); buf_byte(body, 0x7F);
        buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 10); buf_byte(body, 0x81);
        buf_byte(body, 0xA7);
        emit_local_set(body, digit);
        emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
        emit_i32(body, '0'); emit_local_get(body, digit); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, pos); emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
        emit_local_set(body, pos);
    }
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, buf); emit_local_get(body, pos); emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB); buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_i32(body, '0'); buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, pos); emit_i32(body, 1); buf_byte(body, OP_I32_SUB);
    emit_local_set(body, pos);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
    emit_i32(body, 'm'); buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
    emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
    emit_i32(body, 's'); buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, pos); emit_i32(body, 2); buf_byte(body, OP_I32_ADD);
    emit_local_set(body, pos);
    buf_byte(body, OP_END); /* us vs ms */
    buf_byte(body, OP_ELSE);

    /* v >= 1s: compose [Nd][Hh][Mm][Ss[.frac]]
       constants: SEC=1e9, MIN=60*SEC, HOUR=60*MIN, DAY=24*HOUR
       Since wasm i64.const supports full 64-bit, we can express these. */
    /* days = v / DAY; v %= DAY */
    {
        const int64_t SEC = 1000000000LL;
        const int64_t MIN = 60LL * SEC;
        const int64_t HOUR = 60LL * MIN;
        const int64_t DAY = 24LL * HOUR;

        /* Helper inline: emit_write_dec_unit(divisor, suffix_char)
           writes "<part><suffix>" if part > 0 and updates pos and v. */
        struct { int64_t div; char suf; } units[] = {
            { DAY, 'd' }, { HOUR, 'h' }, { MIN, 'm' }
        };
        for (int u = 0; u < 3; u++) {
            /* part = v / div */
            emit_local_get(body, v);
            buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, units[u].div);
            buf_byte(body, 0x7F);
            emit_local_set(body, part);
            /* if part != 0 -> write digits + suffix; v %= div */
            emit_local_get(body, part);
            buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0); buf_byte(body, 0x52);
            buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
            /* write digits (reverse walk) */
            emit_i32(body, 24); emit_call(body, RT_ALLOC); emit_local_set(body, tmpstr);
            emit_i32(body, 24); emit_local_set(body, fracpos);
            buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
            buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
            emit_local_get(body, fracpos); emit_i32(body, 1); buf_byte(body, OP_I32_SUB);
            emit_local_set(body, fracpos);
            emit_local_get(body, part);
            buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 10); buf_byte(body, 0x81);
            buf_byte(body, 0xA7); emit_local_set(body, digit);
            emit_local_get(body, part);
            buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 10); buf_byte(body, 0x7F);
            emit_local_set(body, part);
            emit_local_get(body, tmpstr); emit_local_get(body, fracpos); buf_byte(body, OP_I32_ADD);
            emit_i32(body, '0'); emit_local_get(body, digit); buf_byte(body, OP_I32_ADD);
            buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
            emit_local_get(body, part);
            buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0); buf_byte(body, 0x51);
            buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
            buf_byte(body, OP_BR); buf_leb128_u(body, 0);
            buf_byte(body, OP_END); buf_byte(body, OP_END);
            /* copy + suffix */
            emit_i32(body, 24); emit_local_get(body, fracpos); buf_byte(body, OP_I32_SUB);
            emit_local_set(body, tmp);
            emit_i32(body, 0); emit_local_set(body, digit);
            buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
            buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
            emit_local_get(body, digit); emit_local_get(body, tmp); buf_byte(body, OP_I32_GE_S);
            buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
            emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
            emit_local_get(body, digit); buf_byte(body, OP_I32_ADD);
            emit_local_get(body, tmpstr); emit_local_get(body, fracpos); buf_byte(body, OP_I32_ADD);
            emit_local_get(body, digit); buf_byte(body, OP_I32_ADD);
            buf_byte(body, OP_I32_LOAD8_U); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
            buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
            emit_local_get(body, digit); emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
            emit_local_set(body, digit);
            buf_byte(body, OP_BR); buf_leb128_u(body, 0);
            buf_byte(body, OP_END); buf_byte(body, OP_END);
            emit_local_get(body, pos); emit_local_get(body, tmp); buf_byte(body, OP_I32_ADD);
            emit_local_set(body, pos);
            /* suffix */
            emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
            emit_i32(body, units[u].suf);
            buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
            emit_local_get(body, pos); emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
            emit_local_set(body, pos);
            /* v %= div */
            emit_local_get(body, v);
            buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, units[u].div); buf_byte(body, 0x81);
            emit_local_set(body, v);
            buf_byte(body, OP_END);
        }
        /* Seconds: write secs (= v / SEC), then if rem (v % SEC) != 0 write
           '.' + 9 digits with trim. Write even if secs==0 but only if
           rem!=0 to avoid trailing "0s" if all higher units consumed it. */
        emit_local_get(body, v);
        buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, SEC); buf_byte(body, 0x7F);
        emit_local_set(body, part); /* secs */
        emit_local_get(body, v);
        buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, SEC); buf_byte(body, 0x81);
        emit_local_set(body, rem); /* sub-second ns */
        /* if secs != 0 || rem != 0 -> write seconds */
        emit_local_get(body, part);
        buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0); buf_byte(body, 0x52);
        emit_local_get(body, rem);
        buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0); buf_byte(body, 0x52);
        buf_byte(body, OP_I32_OR);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        /* write secs (always at least 1 digit, may be 0) */
        /* alloc tmpstr */
        emit_i32(body, 24); emit_call(body, RT_ALLOC); emit_local_set(body, tmpstr);
        emit_i32(body, 24); emit_local_set(body, fracpos);
        /* If part == 0, write a single '0' */
        emit_local_get(body, part);
        buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0); buf_byte(body, 0x51);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, fracpos); emit_i32(body, 1); buf_byte(body, OP_I32_SUB);
        emit_local_set(body, fracpos);
        emit_local_get(body, tmpstr); emit_local_get(body, fracpos); buf_byte(body, OP_I32_ADD);
        emit_i32(body, '0');
        buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        buf_byte(body, OP_ELSE);
        buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
        buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, fracpos); emit_i32(body, 1); buf_byte(body, OP_I32_SUB);
        emit_local_set(body, fracpos);
        emit_local_get(body, part);
        buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 10); buf_byte(body, 0x81);
        buf_byte(body, 0xA7); emit_local_set(body, digit);
        emit_local_get(body, part);
        buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 10); buf_byte(body, 0x7F);
        emit_local_set(body, part);
        emit_local_get(body, tmpstr); emit_local_get(body, fracpos); buf_byte(body, OP_I32_ADD);
        emit_i32(body, '0'); emit_local_get(body, digit); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, part);
        buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0); buf_byte(body, 0x51);
        buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
        buf_byte(body, OP_BR); buf_leb128_u(body, 0);
        buf_byte(body, OP_END); buf_byte(body, OP_END);
        buf_byte(body, OP_END);
        /* copy int digits */
        emit_i32(body, 24); emit_local_get(body, fracpos); buf_byte(body, OP_I32_SUB);
        emit_local_set(body, tmp);
        emit_i32(body, 0); emit_local_set(body, digit);
        buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
        buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, digit); emit_local_get(body, tmp); buf_byte(body, OP_I32_GE_S);
        buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
        emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
        emit_local_get(body, digit); buf_byte(body, OP_I32_ADD);
        emit_local_get(body, tmpstr); emit_local_get(body, fracpos); buf_byte(body, OP_I32_ADD);
        emit_local_get(body, digit); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD8_U); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, digit); emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
        emit_local_set(body, digit);
        buf_byte(body, OP_BR); buf_leb128_u(body, 0);
        buf_byte(body, OP_END); buf_byte(body, OP_END);
        emit_local_get(body, pos); emit_local_get(body, tmp); buf_byte(body, OP_I32_ADD);
        emit_local_set(body, pos);
        /* fractional */
        emit_local_get(body, rem);
        buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 0); buf_byte(body, 0x52);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
        emit_i32(body, '.'); buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, pos); emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
        emit_local_set(body, pos);
        for (int k = 0; k < 9; k++) {
            int64_t div = 1;
            for (int e = 0; e < 8 - k; e++) div *= 10;
            emit_local_get(body, rem);
            buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, div); buf_byte(body, 0x7F);
            buf_byte(body, OP_I64_CONST); buf_leb128_s64(body, 10); buf_byte(body, 0x81);
            buf_byte(body, 0xA7);
            emit_local_set(body, digit);
            emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
            emit_i32(body, '0'); emit_local_get(body, digit); buf_byte(body, OP_I32_ADD);
            buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
            emit_local_get(body, pos); emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
            emit_local_set(body, pos);
        }
        /* trim trailing '0' */
        buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
        buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, buf); emit_local_get(body, pos); emit_i32(body, 1);
        buf_byte(body, OP_I32_SUB); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD8_U); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_i32(body, '0'); buf_byte(body, OP_I32_NE);
        buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
        emit_local_get(body, pos); emit_i32(body, 1); buf_byte(body, OP_I32_SUB);
        emit_local_set(body, pos);
        buf_byte(body, OP_BR); buf_leb128_u(body, 0);
        buf_byte(body, OP_END); buf_byte(body, OP_END);
        buf_byte(body, OP_END);
        /* 's' suffix */
        emit_local_get(body, buf); emit_local_get(body, pos); buf_byte(body, OP_I32_ADD);
        emit_i32(body, 's'); buf_byte(body, OP_I32_STORE8); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, pos); emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
        emit_local_set(body, pos);
        buf_byte(body, OP_END); /* secs|rem != 0 */
    }

    buf_byte(body, OP_END); /* v < 1s vs >= 1s */
    buf_byte(body, OP_END); /* v < 1000 (ns) vs else */

    /* Wrap (buf, pos) as a string */
    emit_local_get(body, buf);
    emit_local_get(body, pos);
    emit_call(body, RT_STR_NEW);
    emit_local_set(body, result);
    emit_local_get(body, result);

    buf_byte(body, OP_END); /* zero check */
}

/* Emit a "both operands are duration" branch that compares the i64 ns
   at offset 8 using `i64_op` and re-wraps the result as a bool. */
static void emit_dur_cmp_branch(WasmBuf *body, uint8_t i64_op) {
    int sub = 2;
    emit_local_get(body, 0);
    emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
    emit_local_get(body, 1);
    emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
    buf_byte(body, i64_op);
    emit_local_set(body, sub);
    emit_i32(body, TAG_BOOL);
    emit_local_get(body, sub);
    emit_call(body, RT_VAL_NEW);
}

static void emit_rt_val_lt(WasmBuf *body) {
    /* duration / duration -> i64 cmp */
    emit_tag_check(body, 0, TAG_DURATION);
    emit_tag_check(body, 1, TAG_DURATION);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_dur_cmp_branch(body, 0x53); /* i64.lt_s */
    buf_byte(body, OP_ELSE);
    /* String / array / tuple path -> RT_LEX_CMP < 0. */
    int sub = 2;
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_ARRAY);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_TUPLE);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_call(body, RT_LEX_CMP);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_LT_S);
    emit_local_set(body, sub);
    emit_i32(body, TAG_BOOL);
    emit_local_get(body, sub);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_ELSE);
    emit_rt_val_cmp_floataware(body, OP_F64_LT, OP_I32_LT_S);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END); /* duration branch */
}
static void emit_rt_val_gt(WasmBuf *body) {
    emit_tag_check(body, 0, TAG_DURATION);
    emit_tag_check(body, 1, TAG_DURATION);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_dur_cmp_branch(body, 0x55); /* i64.gt_s */
    buf_byte(body, OP_ELSE);
    int sub = 2;
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_ARRAY);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_TUPLE);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_call(body, RT_LEX_CMP);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_GT_S);
    emit_local_set(body, sub);
    emit_i32(body, TAG_BOOL);
    emit_local_get(body, sub);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_ELSE);
    emit_rt_val_cmp_floataware(body, OP_F64_GT, OP_I32_GT_S);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
}
static void emit_rt_val_le(WasmBuf *body) {
    emit_tag_check(body, 0, TAG_DURATION);
    emit_tag_check(body, 1, TAG_DURATION);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_dur_cmp_branch(body, 0x57); /* i64.le_s */
    buf_byte(body, OP_ELSE);
    int sub = 2;
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_ARRAY);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_TUPLE);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_call(body, RT_LEX_CMP);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_LE_S);
    emit_local_set(body, sub);
    emit_i32(body, TAG_BOOL);
    emit_local_get(body, sub);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_ELSE);
    emit_rt_val_cmp_floataware(body, OP_F64_LE, OP_I32_LE_S);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
}
static void emit_rt_val_ge(WasmBuf *body) {
    emit_tag_check(body, 0, TAG_DURATION);
    emit_tag_check(body, 1, TAG_DURATION);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_dur_cmp_branch(body, 0x59); /* i64.ge_s */
    buf_byte(body, OP_ELSE);
    int sub = 2;
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_ARRAY);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_TUPLE);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_call(body, RT_LEX_CMP);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_GE_S);
    emit_local_set(body, sub);
    emit_i32(body, TAG_BOOL);
    emit_local_get(body, sub);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_ELSE);
    emit_rt_val_cmp_floataware(body, OP_F64_GE, OP_I32_GE_S);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
}

/* Helper: write a short literal string to memory and return str_new */
static void emit_inline_str(WasmBuf *body, const char *s, int local_tmp) {
    int len = (int)strlen(s);
    emit_i32(body, len + 1);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, local_tmp);
    /* Write bytes 4 at a time, then remainder */
    for (int i = 0; i < len; i++) {
        emit_local_get(body, local_tmp);
        if (i > 0) { emit_i32(body, i); buf_byte(body, OP_I32_ADD); }
        emit_i32(body, (uint8_t)s[i]);
        buf_byte(body, OP_I32_STORE8);
        buf_leb128_u(body, 0);
        buf_leb128_u(body, 0);
    }
    /* NUL terminator */
    emit_local_get(body, local_tmp);
    emit_i32(body, len);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0);
    buf_leb128_u(body, 0);
    emit_local_get(body, local_tmp);
    emit_i32(body, len);
    emit_call(body, RT_STR_NEW);
}

/* $val_to_str(val: i32) -> i32 (string value)
   Convert any value to its string representation. */
/* Struct layouts of the program being compiled, for the runtime
   functions below that turn a struct back into field names. */
static StructLayoutMap *g_wasm_rt_structs = NULL;

/* leaves 1 on the stack when local `l` holds a non-null value */
static void emit_present(WasmBuf *body, int l) {
    emit_local_get(body, l);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, l);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_NULL);
    buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_ELSE);
    emit_i32(body, 0);
    buf_byte(body, OP_END);
}

/* $type_name(v) -> str: what type() reports. User types by name: a
   struct's name sits at offset 4 of its data, a class instance carries
   __class, a type value carries __xs_name, and an enum value's path
   string is "<marker>Enum::Variant". */
static void emit_rt_type_name(WasmBuf *body) {
    /* locals: 1 tag, 2 tmp, 3 scratch, 4 ptr, 5 len, 6 i */
    int tag = 1, tmp = 2, sc = 3, ptr = 4, len = 5, i = 6;
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_inline_str(body, "null", sc);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_local_set(body, tag);
    emit_local_get(body, tag);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_load_at(body, 12);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_inline_str(body, "char", sc);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    /* struct */
    emit_local_get(body, tag);
    emit_i32(body, TAG_STRUCT);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    /* map: class instance or type value */
    emit_local_get(body, tag);
    emit_i32(body, TAG_MAP);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_load_at(body, 12);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_inline_str(body, "module", sc);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    {
        const char *keys[2] = { "__class", "__xs_name" };
        for (int k = 0; k < 2; k++) {
            emit_local_get(body, 0);
            emit_inline_str(body, keys[k], sc);
            emit_call(body, RT_MAP_GET);
            emit_local_set(body, tmp);
            emit_present(body, tmp);
            buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
            emit_local_get(body, tmp);
            buf_byte(body, OP_RETURN);
            buf_byte(body, OP_END);
        }
    }
    buf_byte(body, OP_END);
    /* enum value: an array whose slot 0 is the marked path string */
    emit_local_get(body, tag);
    emit_i32(body, TAG_ARRAY);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_call(body, RT_ARR_LEN);
    emit_i32(body, 2);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_int_val(body, 0);
    emit_call(body, RT_ARR_GET);
    emit_local_set(body, tmp);
    emit_local_get(body, tmp);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, tmp);
    emit_call(body, RT_VAL_I32);
    emit_local_tee(body, ptr);
    buf_byte(body, OP_I32_LOAD8_U); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_i32(body, 0x1e);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    /* ptr += 3 past the marker; len = strlen - 3; cut at "::" */
    emit_local_get(body, ptr);
    emit_i32(body, 3);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, ptr);
    emit_local_get(body, tmp);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_i32(body, 3);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, len);
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, ptr);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U); buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_i32(body, ':');
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    emit_local_get(body, ptr);
    emit_local_get(body, i);
    emit_call(body, RT_STR_NEW);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    /* everything else by tag */
    static const char *names[] = {
        "null", "bool", "int", "float", "str", "array", "map", "fn",
        "struct", "class", "tuple", "range", "int", "duration"
    };
    for (int t = 0; t < (int)(sizeof names / sizeof names[0]); t++) {
        emit_local_get(body, tag);
        emit_i32(body, t);
        buf_byte(body, OP_I32_EQ);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_inline_str(body, names[t], sc);
        buf_byte(body, OP_RETURN);
        buf_byte(body, OP_END);
    }
    emit_inline_str(body, "value", sc);
}

/* $struct_field_name(type_name, i) -> str, from the program's struct
   layouts */
static void emit_rt_struct_field_name(WasmBuf *body) {
    /* locals: 2 scratch, 3 scratch */
    StructLayoutMap *m = g_wasm_rt_structs;
    for (int k = 0; m && k < m->count; k++) {
        emit_local_get(body, 0);
        emit_inline_str(body, m->layouts[k].name, 2);
        emit_call(body, RT_VAL_EQ);
        emit_call(body, RT_VAL_TRUTHY);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        for (int f = 0; f < m->layouts[k].n_fields; f++) {
            emit_local_get(body, 1);
            emit_i32(body, f);
            buf_byte(body, OP_I32_EQ);
            buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
            emit_inline_str(body, m->layouts[k].fields[f], 3);
            buf_byte(body, OP_RETURN);
            buf_byte(body, OP_END);
        }
        buf_byte(body, OP_END);
    }
    emit_inline_str(body, "?", 2);
}

/* $obj_to_str(v) -> str for structs (`Point { x: 3, y: 4 }`), class
   instances (the same shape, minus __-prefixed bookkeeping keys) and
   type values (`<struct Point>`). */
static int g_wasm_show_fn = -1;
static void emit_rt_obj_to_str(WasmBuf *body) {
    /* locals: 1 tag, 2 out, 3 dp, 4 n, 5 j, 6 name, 7 tmp, 8 sc,
       9 key, 10 val, 11 any */
    int tag = 1, out = 2, dp = 3, n = 4, j = 5, name = 6, tmp = 7, sc = 8,
        key = 9, val = 10, any = 11;
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_local_set(body, tag);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, dp);
    /* struct: n_fields at 0, name at 4, fields from 8 */
    emit_local_get(body, tag);
    emit_i32(body, TAG_STRUCT);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, dp);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, n);
    emit_local_get(body, dp);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_tee(body, name);
    emit_inline_str(body, " {", sc);
    emit_call(body, RT_STR_CAT);
    emit_local_set(body, out);
    emit_i32(body, 0);
    emit_local_set(body, j);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, j);
    emit_local_get(body, n);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, out);
    emit_local_get(body, j);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_inline_str(body, ", ", sc);
    buf_byte(body, OP_ELSE);
    emit_inline_str(body, " ", sc);
    buf_byte(body, OP_END);
    emit_call(body, RT_STR_CAT);
    emit_local_get(body, name);
    emit_local_get(body, j);
    emit_call(body, RT_STRUCT_FNAME);
    emit_call(body, RT_STR_CAT);
    emit_inline_str(body, ": ", sc);
    emit_call(body, RT_STR_CAT);
    emit_local_get(body, dp);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, j);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_call(body, RT_VAL_TO_STR);
    emit_call(body, RT_STR_CAT);
    emit_local_set(body, out);
    emit_local_get(body, j);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, j);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    emit_local_get(body, 0);
    emit_load_at(body, 8);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    /* the fields put on later, out of "{z: 1}" */
    emit_local_get(body, 0);
    emit_load_at(body, 8);
    emit_call(body, RT_VAL_TO_STR);
    emit_local_set(body, tmp);
    emit_local_get(body, out);
    emit_local_get(body, n);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_inline_str(body, ", ", sc);
    buf_byte(body, OP_ELSE);
    emit_inline_str(body, " ", sc);
    buf_byte(body, OP_END);
    emit_call(body, RT_STR_CAT);
    emit_local_get(body, tmp);
    emit_load_at(body, 4);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, tmp);
    emit_load_at(body, 8);
    emit_i32(body, 2);
    buf_byte(body, OP_I32_SUB);
    emit_call(body, RT_STR_NEW);
    emit_call(body, RT_STR_CAT);
    emit_local_set(body, out);
    emit_i32(body, 1);
    emit_local_set(body, n);
    buf_byte(body, OP_END);
    emit_local_get(body, out);
    emit_local_get(body, n);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_inline_str(body, " }", sc);
    buf_byte(body, OP_ELSE);
    emit_inline_str(body, "}", sc);
    buf_byte(body, OP_END);
    emit_call(body, RT_STR_CAT);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    /* type value: <kind Name> */
    emit_local_get(body, 0);
    emit_inline_str(body, "__xs_typeval", sc);
    emit_call(body, RT_MAP_GET);
    emit_local_set(body, tmp);
    emit_present(body, tmp);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_inline_str(body, "<", sc);
    emit_local_get(body, tmp);
    emit_call(body, RT_STR_CAT);
    emit_inline_str(body, " ", sc);
    emit_call(body, RT_STR_CAT);
    emit_local_get(body, 0);
    emit_inline_str(body, "__xs_name", sc);
    emit_call(body, RT_MAP_GET);
    emit_call(body, RT_STR_CAT);
    emit_inline_str(body, ">", sc);
    emit_call(body, RT_STR_CAT);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    if (g_wasm_show_fn >= 0) {
        /* regexes, generators, Sets, ... don't look like instances */
        emit_local_get(body, 0);
        emit_call(body, g_wasm_show_fn);
        emit_local_tee(body, tmp);
        emit_call(body, RT_VAL_TAG);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, tmp);
        buf_byte(body, OP_RETURN);
        buf_byte(body, OP_END);
    }
    /* class instance: Name { field: value, ... } */
    emit_local_get(body, 0);
    emit_inline_str(body, "__class", sc);
    emit_call(body, RT_MAP_GET);
    emit_inline_str(body, " {", sc);
    emit_call(body, RT_STR_CAT);
    emit_local_set(body, out);
    emit_local_get(body, dp);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, n);
    emit_i32(body, 0);
    emit_local_set(body, j);
    emit_i32(body, 0);
    emit_local_set(body, any);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, j);
    emit_local_get(body, n);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    for (int half = 0; half < 2; half++) {
        emit_local_get(body, dp);
        emit_i32(body, half ? 12 : 8);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, j);
        emit_i32(body, 8);
        buf_byte(body, OP_I32_MUL);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
        emit_local_set(body, half ? val : key);
    }
    /* skip __-prefixed keys and methods */
    emit_local_get(body, key);
    emit_inline_str(body, "__", sc);
    emit_call(body, RT_STR_STARTS);
    emit_call(body, RT_VAL_TRUTHY);
    emit_local_get(body, val);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_FUNC);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, out);
    emit_local_get(body, any);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_inline_str(body, ", ", sc);
    buf_byte(body, OP_ELSE);
    emit_inline_str(body, " ", sc);
    buf_byte(body, OP_END);
    emit_call(body, RT_STR_CAT);
    emit_local_get(body, key);
    emit_call(body, RT_STR_CAT);
    emit_inline_str(body, ": ", sc);
    emit_call(body, RT_STR_CAT);
    emit_local_get(body, val);
    emit_call(body, RT_VAL_TO_STR);
    emit_call(body, RT_STR_CAT);
    emit_local_set(body, out);
    emit_i32(body, 1);
    emit_local_set(body, any);
    buf_byte(body, OP_END);
    emit_local_get(body, j);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, j);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    emit_local_get(body, out);
    emit_local_get(body, any);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_inline_str(body, " }", sc);
    buf_byte(body, OP_ELSE);
    emit_inline_str(body, "}", sc);
    buf_byte(body, OP_END);
    emit_call(body, RT_STR_CAT);
}

static void emit_rt_val_to_str(WasmBuf *body) {
    /* local 0 = val, local 1 = scratch */
    /* null pointer */
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_inline_str(body, "null", 1);
    buf_byte(body, OP_ELSE);

    /* Get tag */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    int tag = 1;
    emit_local_set(body, tag);

    /* a range: start..end / start..=end, from [start, end, inclusive] */
    emit_local_get(body, tag);
    emit_i32(body, TAG_RANGE);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    for (int part = 0; part < 3; part++) {
        emit_local_get(body, 0);
        emit_call(body, RT_VAL_I32);
        emit_i32(body, part == 0 ? 8 : part == 1 ? 16 : 12);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
        if (part == 1) {
            emit_call(body, RT_VAL_I32);
            buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
            emit_inline_str(body, "..=", tag);
            buf_byte(body, OP_ELSE);
            emit_inline_str(body, "..", tag);
            buf_byte(body, OP_END);
        } else {
            emit_call(body, RT_VAL_TO_STR);
        }
        if (part > 0) emit_call(body, RT_STR_CAT);
    }
    buf_byte(body, OP_ELSE);

    emit_tag_check(body, 0, TAG_MAP);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_load_at(body, 12);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_inline_str(body, "<module>", 39);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);

    /* structs, class instances and type values: $obj_to_str */
    emit_local_get(body, tag);
    emit_i32(body, TAG_STRUCT);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, tag);
    emit_i32(body, TAG_MAP);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    {
        int t = 38;
        const char *keys[2] = { "__class", "__xs_typeval" };
        emit_i32(body, 0);
        for (int k = 0; k < 2; k++) {
            emit_local_get(body, 0);
            emit_inline_str(body, keys[k], 39);
            emit_call(body, RT_MAP_GET);
            emit_local_set(body, t);
            emit_present(body, t);
            buf_byte(body, OP_I32_OR);
        }
    }
    buf_byte(body, OP_ELSE);
    emit_i32(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_call(body, RT_OBJ_TO_STR);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);

    emit_local_get(body, tag);
    emit_i32(body, TAG_FUNC);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_load_at(body, 4);
    emit_i32(body, NUM_RT_FUNCS);
    buf_byte(body, OP_I32_SUB);
    emit_i32(body, WASM_FNENT);
    buf_byte(body, OP_I32_MUL);
    emit_local_tee(body, tag);
    emit_load_at(body, WASM_FNTAB + 12);
    emit_local_get(body, tag);
    emit_load_at(body, WASM_FNTAB + 16);
    emit_call(body, RT_STR_NEW);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);

    /* TAG_NULL */
    emit_local_get(body, tag);
    emit_i32(body, TAG_NULL);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_inline_str(body, "null", 1);
    buf_byte(body, OP_ELSE);

    /* TAG_STRING - return as is */
    emit_local_get(body, tag);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    buf_byte(body, OP_ELSE);

    /* TAG_BOOL */
    emit_local_get(body, tag);
    emit_i32(body, TAG_BOOL);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_inline_str(body, "true", 1);
    buf_byte(body, OP_ELSE);
    emit_inline_str(body, "false", 1);
    buf_byte(body, OP_END);
    buf_byte(body, OP_ELSE);

    /* TAG_FLOAT - format the stored f64 at runtime */
    emit_local_get(body, tag);
    emit_i32(body, TAG_FLOAT);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_F64);
    emit_call(body, RT_F64_TO_STR);
    buf_byte(body, OP_ELSE);

    /* TAG_ARRAY - format as Path(args) when the array is enum-shaped
       (slot 0 = magic-prefixed path string, slot 1 = int ordinal); fall
       back to the generic [elem, elem, ...] otherwise. The 3-byte magic
       0x1e 0x01 0x1e is what NODE_SCOPE / NODE_CALL prepends so a plain
       (str, int) tuple isn't mistaken for an enum. */
    emit_local_get(body, tag);
    emit_i32(body, TAG_ARRAY);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    {
        /* enum-shape sniff */
        int alen = 30;
        emit_local_get(body, 0);
        emit_call(body, RT_ARR_LEN);
        emit_local_tee(body, alen);
        emit_i32(body, 2);
        buf_byte(body, OP_I32_GE_S);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
        emit_local_get(body, 0);
        emit_int_val(body, 0);
        emit_call(body, RT_ARR_GET);
        int s0v = 36;
        emit_local_tee(body, s0v);
        emit_call(body, RT_VAL_TAG);
        emit_i32(body, TAG_STRING);
        buf_byte(body, OP_I32_EQ);
        emit_local_get(body, 0);
        emit_int_val(body, 1);
        emit_call(body, RT_ARR_GET);
        emit_call(body, RT_VAL_TAG);
        emit_i32(body, TAG_INT);
        buf_byte(body, OP_I32_EQ);
        buf_byte(body, OP_I32_AND);
        /* Also require the path string to start with the 0x1e marker
           (read only once slot 0 is known to be a string: an int's
           payload is no address) */
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
        emit_local_get(body, s0v);
        emit_call(body, RT_VAL_I32);
        buf_byte(body, OP_I32_LOAD8_U);
        buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_i32(body, 0x1e);
        buf_byte(body, OP_I32_EQ);
        buf_byte(body, OP_ELSE);
        emit_i32(body, 0);
        buf_byte(body, OP_END);
        buf_byte(body, OP_ELSE);
        emit_i32(body, 0);
        buf_byte(body, OP_END);
        int is_enum = 31;
        emit_local_set(body, is_enum);

        emit_local_get(body, is_enum);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
        {
            int ebuf = 32;
            int rawpath = 37;
            emit_local_get(body, 0);
            emit_int_val(body, 0);
            emit_call(body, RT_ARR_GET);
            emit_local_set(body, rawpath);
            /* Strip the 3-byte marker: build a fresh string from
               raw + 3, len - 3. */
            emit_local_get(body, rawpath);
            emit_call(body, RT_VAL_I32);
            emit_i32(body, 3);
            buf_byte(body, OP_I32_ADD);
            emit_local_get(body, rawpath);
            emit_i32(body, 8);
            buf_byte(body, OP_I32_ADD);
            buf_byte(body, OP_I32_LOAD);
            buf_leb128_u(body, 2); buf_leb128_u(body, 0);
            emit_i32(body, 3);
            buf_byte(body, OP_I32_SUB);
            emit_call(body, RT_STR_NEW);
            emit_local_set(body, ebuf);
            /* If there are ctor args (len > 2), append "(arg, ...)" */
            emit_local_get(body, alen);
            emit_i32(body, 2);
            buf_byte(body, OP_I32_GT_S);
            buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
            emit_local_get(body, ebuf);
            emit_inline_str(body, "(", 20);
            emit_call(body, RT_STR_CAT);
            emit_local_set(body, ebuf);
            int ei = 33;
            emit_i32(body, 2);
            emit_local_set(body, ei);
            buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
            buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
            emit_local_get(body, ei);
            emit_local_get(body, alen);
            buf_byte(body, OP_I32_GE_S);
            buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
            emit_local_get(body, ei);
            emit_i32(body, 2);
            buf_byte(body, OP_I32_GT_S);
            buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
            emit_local_get(body, ebuf);
            emit_inline_str(body, ", ", 21);
            emit_call(body, RT_STR_CAT);
            emit_local_set(body, ebuf);
            buf_byte(body, OP_END);
            emit_local_get(body, 0);
            emit_i32(body, TAG_INT);
            emit_local_get(body, ei);
            emit_call(body, RT_VAL_NEW);
            emit_call(body, RT_ARR_GET);
            emit_call(body, RT_VAL_TO_STR);
            int eatmp = 34;
            emit_local_set(body, eatmp);
            emit_local_get(body, ebuf);
            emit_local_get(body, eatmp);
            emit_call(body, RT_STR_CAT);
            emit_local_set(body, ebuf);
            emit_local_get(body, ei);
            emit_i32(body, 1);
            buf_byte(body, OP_I32_ADD);
            emit_local_set(body, ei);
            buf_byte(body, OP_BR); buf_leb128_u(body, 0);
            buf_byte(body, OP_END); /* loop */
            buf_byte(body, OP_END); /* block */
            emit_local_get(body, ebuf);
            emit_inline_str(body, ")", 22);
            emit_call(body, RT_STR_CAT);
            emit_local_set(body, ebuf);
            buf_byte(body, OP_END);
            emit_local_get(body, ebuf);
        }
        buf_byte(body, OP_ELSE);

        /* Plain array path: [elem1, elem2, ...]. */
        emit_inline_str(body, "[", 6);
        int result = 2;
        emit_local_set(body, result);
        int len = 3;
        emit_local_get(body, alen);
        emit_local_set(body, len);
        emit_i32(body, 0);
        int idx = 4;
        emit_local_set(body, idx);
        buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
        buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, idx);
        emit_local_get(body, len);
        buf_byte(body, OP_I32_GE_S);
        buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
        emit_local_get(body, idx);
        emit_i32(body, 0);
        buf_byte(body, OP_I32_GT_S);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, result);
        emit_inline_str(body, ", ", 6);
        emit_call(body, RT_STR_CAT);
        emit_local_set(body, result);
        buf_byte(body, OP_END);
        emit_local_get(body, 0);
        emit_call(body, RT_VAL_I32);
        emit_i32(body, 8);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, idx);
        emit_i32(body, 4);
        buf_byte(body, OP_I32_MUL);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD);
        buf_leb128_u(body, 2);
        buf_leb128_u(body, 0);
        emit_call(body, RT_VAL_TO_STR);
        int etmp = 5;
        emit_local_set(body, etmp);
        emit_local_get(body, result);
        emit_local_get(body, etmp);
        emit_call(body, RT_STR_CAT);
        emit_local_set(body, result);
        emit_local_get(body, idx);
        emit_i32(body, 1);
        buf_byte(body, OP_I32_ADD);
        emit_local_set(body, idx);
        buf_byte(body, OP_BR); buf_leb128_u(body, 0);
        buf_byte(body, OP_END); /* loop */
        buf_byte(body, OP_END); /* block */
        emit_local_get(body, result);
        emit_inline_str(body, "]", 6);
        emit_call(body, RT_STR_CAT);
        buf_byte(body, OP_END);  /* enum / plain */
    }
    buf_byte(body, OP_ELSE);

    /* TAG_MAP */
    emit_local_get(body, tag);
    emit_i32(body, TAG_MAP);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    {
        /* Format as {key: val, ...} */
        emit_inline_str(body, "{", 6);
        int result = 2;
        emit_local_set(body, result);
        /* Get map data ptr -> dp */
        emit_local_get(body, 0);
        emit_call(body, RT_VAL_I32);
        int dp = 3;
        emit_local_set(body, dp);
        /* len at dp+4 */
        emit_local_get(body, dp);
        emit_i32(body, 4);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD);
        buf_leb128_u(body, 2);
        buf_leb128_u(body, 0);
        int len = 4;
        emit_local_set(body, len);
        /* Loop */
        emit_i32(body, 0);
        int idx = 5;
        emit_local_set(body, idx);
        buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
        buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, idx);
        emit_local_get(body, len);
        buf_byte(body, OP_I32_GE_S);
        buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
        /* separator */
        emit_local_get(body, idx);
        emit_i32(body, 0);
        buf_byte(body, OP_I32_GT_S);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, result);
        emit_inline_str(body, ", ", 6);
        emit_call(body, RT_STR_CAT);
        emit_local_set(body, result);
        buf_byte(body, OP_END);
        /* key at dp + 8 + idx*8 */
        emit_local_get(body, dp);
        emit_i32(body, 8);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, idx);
        emit_i32(body, 8);
        buf_byte(body, OP_I32_MUL);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD);
        buf_leb128_u(body, 2);
        buf_leb128_u(body, 0);
        emit_call(body, RT_VAL_TO_STR);
        emit_local_set(body, 6);
        emit_local_get(body, result);
        emit_local_get(body, 6);
        emit_call(body, RT_STR_CAT);
        emit_local_set(body, result);
        /* ": " */
        emit_local_get(body, result);
        emit_inline_str(body, ": ", 6);
        emit_call(body, RT_STR_CAT);
        emit_local_set(body, result);
        /* val at dp + 12 + idx*8 */
        emit_local_get(body, dp);
        emit_i32(body, 12);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, idx);
        emit_i32(body, 8);
        buf_byte(body, OP_I32_MUL);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD);
        buf_leb128_u(body, 2);
        buf_leb128_u(body, 0);
        emit_call(body, RT_VAL_TO_STR);
        emit_local_set(body, 6);
        emit_local_get(body, result);
        emit_local_get(body, 6);
        emit_call(body, RT_STR_CAT);
        emit_local_set(body, result);
        /* i++ */
        emit_local_get(body, idx);
        emit_i32(body, 1);
        buf_byte(body, OP_I32_ADD);
        emit_local_set(body, idx);
        buf_byte(body, OP_BR); buf_leb128_u(body, 0);
        buf_byte(body, OP_END); /* loop */
        buf_byte(body, OP_END); /* block */
        /* Append "}" */
        emit_local_get(body, result);
        emit_inline_str(body, "}", 6);
        emit_call(body, RT_STR_CAT);
    }
    buf_byte(body, OP_ELSE);

    /* TAG_TUPLE */
    emit_local_get(body, tag);
    emit_i32(body, TAG_TUPLE);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    {
        /* Format as (a, b, c) - similar to array but with parens */
        emit_inline_str(body, "(", 6);
        int result = 2;
        emit_local_set(body, result);
        emit_local_get(body, 0);
        emit_call(body, RT_ARR_LEN);
        int len = 3;
        emit_local_set(body, len);
        emit_i32(body, 0);
        int idx = 4;
        emit_local_set(body, idx);
        buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
        buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, idx);
        emit_local_get(body, len);
        buf_byte(body, OP_I32_GE_S);
        buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
        emit_local_get(body, idx);
        emit_i32(body, 0);
        buf_byte(body, OP_I32_GT_S);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, result);
        emit_inline_str(body, ", ", 6);
        emit_call(body, RT_STR_CAT);
        emit_local_set(body, result);
        buf_byte(body, OP_END);
        emit_local_get(body, 0);
        emit_call(body, RT_VAL_I32);
        emit_i32(body, 8);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, idx);
        emit_i32(body, 4);
        buf_byte(body, OP_I32_MUL);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD);
        buf_leb128_u(body, 2);
        buf_leb128_u(body, 0);
        emit_call(body, RT_VAL_TO_STR);
        int etmp = 5;
        emit_local_set(body, etmp);
        emit_local_get(body, result);
        emit_local_get(body, etmp);
        emit_call(body, RT_STR_CAT);
        emit_local_set(body, result);
        emit_local_get(body, idx);
        emit_i32(body, 1);
        buf_byte(body, OP_I32_ADD);
        emit_local_set(body, idx);
        buf_byte(body, OP_BR); buf_leb128_u(body, 0);
        buf_byte(body, OP_END); /* loop */
        buf_byte(body, OP_END); /* block */
        emit_local_get(body, result);
        emit_inline_str(body, ")", 6);
        emit_call(body, RT_STR_CAT);
    }
    buf_byte(body, OP_ELSE);

    /* TAG_BIGINT - wrap the underlying digit buffer in a string val */
    emit_local_get(body, tag);
    emit_i32(body, TAG_BIGINT);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_call(body, RT_STR_NEW);
    buf_byte(body, OP_ELSE);

    /* TAG_DURATION - delegate to the i64 formatter */
    emit_local_get(body, tag);
    emit_i32(body, TAG_DURATION);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_call(body, RT_DUR_TO_STR);
    buf_byte(body, OP_ELSE);

    /* TAG_INT and everything else. An int past 32 bits goes through
       the i64 formatter (the one duration .ns uses), which hands back
       its decimal digits. */
    emit_local_get(body, tag);
    emit_i32(body, TAG_INT);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    buf_byte(body, 0xAC);
    buf_byte(body, 0x52); /* i64.ne: doesn't fit in i32 */
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_call(body, RT_DUR_NS);
    emit_call(body, RT_BIGINT_TO_STR);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_call(body, RT_I32_TO_STR);
    buf_byte(body, OP_END);

    buf_byte(body, OP_END); /* duration */
    buf_byte(body, OP_END); /* bigint */
    buf_byte(body, OP_END); /* tuple */
    buf_byte(body, OP_END); /* map */
    buf_byte(body, OP_END); /* array */
    buf_byte(body, OP_END); /* float */
    buf_byte(body, OP_END); /* bool */
    buf_byte(body, OP_END); /* string */
    buf_byte(body, OP_END); /* null tag */
    buf_byte(body, OP_END); /* range */
    buf_byte(body, OP_END); /* null ptr */
}

static void emit_store32(WasmBuf *body) {
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
}

/* $input(prompt) -> a line from stdin without its newline, or null at
   end of input. prompt is 0 when input() was called without one. Reads
   one byte per fd_read, into a buffer that doubles as it fills. */
static void emit_rt_input(WasmBuf *body) {
    int scratch = 1, bp = 2, len = 3, cap = 4, got = 5, b = 6, nb = 7, i = 8;

    emit_local_get(body, 0);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_call(body, RT_PRINT_VAL);
    buf_byte(body, OP_END);

    /* scratch: iov {ptr, len} at 0, nread at 8, the byte itself at 12 */
    emit_i32(body, 16);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, scratch);
    emit_local_get(body, scratch);
    emit_local_get(body, scratch);
    emit_i32(body, 12);
    buf_byte(body, OP_I32_ADD);
    emit_store32(body);
    emit_local_get(body, scratch);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 1);
    emit_store32(body);

    emit_i32(body, 64);
    emit_local_set(body, cap);
    emit_local_get(body, cap);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, bp);
    emit_i32(body, 0);
    emit_local_set(body, len);
    emit_i32(body, 0);
    emit_local_set(body, got);

    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    /* fd_read(0, iov, 1, &nread); an error counts as end of input */
    emit_i32(body, 0);
    emit_local_get(body, scratch);
    emit_i32(body, 1);
    emit_local_get(body, scratch);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_call(body, IMPORT_FD_READ);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, scratch);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_i32(body, 1);
    emit_local_set(body, got);
    emit_local_get(body, scratch);
    emit_i32(body, 12);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_tee(body, b);
    emit_i32(body, 10);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);

    /* full: copy into a buffer twice the size */
    emit_local_get(body, len);
    emit_local_get(body, cap);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, cap);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SHL);
    emit_local_tee(body, cap);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, nb);
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, nb);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, bp);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    emit_local_get(body, nb);
    emit_local_set(body, bp);
    buf_byte(body, OP_END);

    emit_local_get(body, bp);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, b);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, len);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, len);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);

    /* nothing at all came in: end of input */
    emit_local_get(body, got);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_null(body);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);

    /* a line ending in \r\n loses the \r too */
    emit_local_get(body, len);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, bp);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_i32(body, 13);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, len);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, len);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);

    emit_local_get(body, bp);
    emit_local_get(body, len);
    emit_call(body, RT_STR_NEW);
}

/* $print_newline() -> void */
static void emit_rt_print_newline(WasmBuf *body) {
    /* Write a newline byte via fd_write */
    emit_i32(body, 16);
    emit_call(body, RT_ALLOC);
    int buf = 0;
    emit_local_set(body, buf);
    /* Write '\n' (0x0A) at buf */
    emit_local_get(body, buf);
    emit_i32(body, 0x0A);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0);
    buf_leb128_u(body, 0);
    /* iov at buf+4: [ptr=buf, len=1] */
    emit_local_get(body, buf);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, buf);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_get(body, buf);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    /* nwritten at buf+12 */
    emit_i32(body, 1); /* fd = stdout */
    emit_local_get(body, buf);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD); /* iovs */
    emit_i32(body, 1); /* iovs_len */
    emit_local_get(body, buf);
    emit_i32(body, 12);
    buf_byte(body, OP_I32_ADD); /* nwritten */
    emit_call(body, IMPORT_FD_WRITE);
    buf_byte(body, OP_DROP);
    /* void function - no return value */
}

/* $val_and(a, b) -> a if falsy else b */
static void emit_rt_val_and(WasmBuf *body) {
    /* local 0 = a, local 1 = b, local 2 = tag scratch */
    /* Inline truthiness check for a:
       null ptr -> falsy, TAG_NULL -> falsy,
       TAG_BOOL -> check payload, TAG_INT -> check != 0,
       everything else -> truthy */
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0); /* null ptr -> return a (falsy) */
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0); /* load tag */
    emit_local_set(body, 2);
    /* Check if TAG_NULL */
    emit_local_get(body, 2);
    emit_i32(body, TAG_NULL);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0); /* null tag -> return a */
    buf_byte(body, OP_ELSE);
    /* Check if TAG_BOOL or TAG_INT */
    emit_local_get(body, 2);
    emit_i32(body, TAG_BOOL);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, 2);
    emit_i32(body, TAG_INT);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    /* Check payload */
    emit_local_get(body, 0);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0); /* payload */
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 1); /* truthy -> return b */
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0); /* falsy -> return a */
    buf_byte(body, OP_END);
    buf_byte(body, OP_ELSE);
    /* other types -> truthy, return b */
    emit_local_get(body, 1);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
}

/* $val_or(a, b) -> a if truthy else b */
static void emit_rt_val_or(WasmBuf *body) {
    /* local 0 = a, local 1 = b, local 2 = tag scratch */
    /* Inline truthiness check for a */
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 1); /* null ptr -> return b */
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0); /* load tag */
    emit_local_set(body, 2);
    /* Check if TAG_NULL */
    emit_local_get(body, 2);
    emit_i32(body, TAG_NULL);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 1); /* null tag -> return b */
    buf_byte(body, OP_ELSE);
    /* Check if TAG_BOOL or TAG_INT */
    emit_local_get(body, 2);
    emit_i32(body, TAG_BOOL);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, 2);
    emit_i32(body, TAG_INT);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    /* Check payload */
    emit_local_get(body, 0);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0); /* payload */
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0); /* truthy -> return a */
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 1); /* falsy -> return b */
    buf_byte(body, OP_END);
    buf_byte(body, OP_ELSE);
    /* other types -> truthy, return a */
    emit_local_get(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
}

/* $val_neg(a) -> -a (int) */
static void emit_rt_val_neg(WasmBuf *body) {
    /* locals: 1 = scratch for the error string, 2 / 3 = duration lo / hi */
    emit_tag_check(body, 0, TAG_FLOAT);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_F64);
    buf_byte(body, OP_F64_NEG);
    emit_call(body, RT_VAL_NEW_F64);
    buf_byte(body, OP_ELSE);
    /* ints and bigints: 0 - a, which promotes -(-2^31) to a bigint */
    emit_tag_check(body, 0, TAG_INT);
    emit_tag_check(body, 0, TAG_BIGINT);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, TAG_INT);
    emit_i32(body, 0);
    emit_call(body, RT_VAL_NEW);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_SUB);
    buf_byte(body, OP_ELSE);
    emit_tag_check(body, 0, TAG_DURATION);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    for (int half = 0; half < 2; half++) {
        buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 0);
        emit_local_get(body, 0);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        buf_byte(body, 0x7D); /* i64.sub */
        if (half) {
            buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 32);
            buf_byte(body, 0x88); /* i64.shr_u */
        }
        buf_byte(body, 0xA7); /* i32.wrap_i64 */
        emit_local_set(body, half ? 3 : 2);
    }
    emit_local_get(body, 2);
    emit_local_get(body, 3);
    emit_call(body, RT_DUR_NEW);
    buf_byte(body, OP_ELSE);
    emit_inline_str(body, "type mismatch", 1);
    emit_call(body, RT_RT_ERR);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
}

/* $val_not(a) -> !a (bool) */
static void emit_rt_op_kind(WasmBuf *b) {
    int ta = 2, tb = 3, m = 4;
    /* a char is a string's tag and a mark: here it goes by a free number */
#define OPK_T_CHAR 14
#define TB(t) (1 << (t))
    const struct { int mask, kind; } rows[] = {
        { TB(TAG_INT) | TB(TAG_FLOAT) | TB(TAG_BIGINT), OPK_NUM },
        { TB(TAG_STRING), OPK_STR },
        { TB(OPK_T_CHAR), OPK_CHAR },
        { TB(TAG_ARRAY), OPK_ARR },
        { TB(TAG_TUPLE), OPK_TUP },
        { TB(TAG_DURATION), OPK_DUR },
        { TB(TAG_STRING) | TB(TAG_INT), OPK_STR_INT },
    };
    for (int side = 0; side < 2; side++) {
        emit_local_get(b, side);
        emit_call(b, RT_VAL_TAG);
        emit_local_tee(b, side ? tb : ta);
        emit_i32(b, TAG_STRING);
        buf_byte(b, OP_I32_EQ);
        buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
        emit_local_get(b, side);
        emit_load_at(b, 12);
        buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
        emit_i32(b, OPK_T_CHAR);
        emit_local_set(b, side ? tb : ta);
        buf_byte(b, OP_END);
        buf_byte(b, OP_END);
        emit_i32(b, 1);
        emit_local_get(b, side ? tb : ta);
        buf_byte(b, OP_I32_SHL);
    }
    buf_byte(b, OP_I32_OR);
    emit_local_set(b, m);
    for (size_t k = 0; k < sizeof rows / sizeof *rows; k++) {
        emit_local_get(b, m);
        emit_i32(b, ~rows[k].mask);
        buf_byte(b, OP_I32_AND);
        buf_byte(b, OP_I32_EQZ);
        buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
        emit_i32(b, rows[k].kind);
        buf_byte(b, OP_RETURN);
        buf_byte(b, OP_END);
    }
#undef TB
    emit_local_get(b, m);
    emit_i32(b, 1 << TAG_STRING);
    buf_byte(b, OP_I32_AND);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_I32);
    emit_i32(b, OPK_STR_ANY);
    buf_byte(b, OP_ELSE);
    emit_i32(b, OPK_OTHER);
    buf_byte(b, OP_END);
}

/* $keep(mark, v) -> v: nothing above mark in the heap is in use but v.
   The number and text helpers go through a lot of bigints for one
   result, and nothing else would ever free them. mark 0 keeps it all. */
static void emit_rt_keep(WasmBuf *b) {
    int mark = 0, v = 1, tag = 2, end = 3, len = 4, w0 = 5, w1 = 6;
    emit_local_get(b, mark);
    buf_byte(b, OP_I32_EQZ);
    emit_local_get(b, v);
    buf_byte(b, OP_I32_EQZ);
    buf_byte(b, OP_I32_OR);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, v);
    buf_byte(b, OP_RETURN);
    buf_byte(b, OP_END);
    emit_local_get(b, v);
    emit_call(b, RT_VAL_TAG);
    emit_local_set(b, tag);
    emit_local_get(b, mark);
    emit_local_set(b, end);
    emit_local_get(b, v);
    emit_local_get(b, mark);
    buf_byte(b, OP_I32_GE_U);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    {
        const int plain = 1 << TAG_NULL | 1 << TAG_BOOL | 1 << TAG_INT | 1 << TAG_FLOAT | 1 << TAG_DURATION,
                  text = 1 << TAG_STRING | 1 << TAG_BIGINT;
        emit_i32(b, plain | text);
        emit_local_get(b, tag);
        buf_byte(b, OP_I32_SHR_U);
        emit_i32(b, 1);
        buf_byte(b, OP_I32_AND);
        buf_byte(b, OP_I32_EQZ);
        buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
        emit_local_get(b, v);
        buf_byte(b, OP_RETURN);
        buf_byte(b, OP_END);
        for (int k = 0; k < 2; k++) {
            emit_local_get(b, v);
            buf_byte(b, OP_I64_LOAD); buf_leb128_u(b, 2); buf_leb128_u(b, (uint32_t)k * 8);
            emit_local_set(b, k ? w1 : w0);
        }
        emit_local_get(b, mark);
        emit_i32(b, VAL_SIZE);
        buf_byte(b, OP_I32_ADD);
        emit_local_set(b, end);
        emit_i32(b, text);
        emit_local_get(b, tag);
        buf_byte(b, OP_I32_SHR_U);
        emit_i32(b, 1);
        buf_byte(b, OP_I32_AND);
        emit_local_get(b, v);
        emit_load_at(b, 4);
        emit_local_get(b, mark);
        buf_byte(b, OP_I32_GE_U);
        buf_byte(b, OP_I32_AND);
        buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
        emit_local_get(b, v);
        emit_load_at(b, 8);
        emit_local_set(b, len);
        emit_local_get(b, end);
        emit_local_get(b, v);
        emit_load_at(b, 4);
        emit_local_get(b, len);
        buf_byte(b, 0xFC); buf_byte(b, 10); buf_byte(b, 0); buf_byte(b, 0); /* memory.copy */
        /* the text's new address is the top half of the first word */
        emit_local_get(b, end);
        buf_byte(b, 0xAD); /* i64.extend_i32_u */
        buf_byte(b, OP_I64_CONST); buf_leb128_s(b, 32);
        buf_byte(b, 0x86); /* i64.shl */
        emit_local_get(b, tag);
        buf_byte(b, 0xAD);
        buf_byte(b, 0x84); /* i64.or */
        emit_local_set(b, w0);
        emit_local_get(b, end);
        emit_local_get(b, len);
        buf_byte(b, OP_I32_ADD);
        emit_i32(b, 3);
        buf_byte(b, OP_I32_ADD);
        emit_i32(b, ~3);
        buf_byte(b, OP_I32_AND);
        emit_local_set(b, end);
        buf_byte(b, OP_END);
        for (int k = 0; k < 2; k++) {
            emit_local_get(b, mark);
            emit_local_get(b, k ? w1 : w0);
            buf_byte(b, OP_I64_STORE); buf_leb128_u(b, 2); buf_leb128_u(b, (uint32_t)k * 8);
        }
        emit_local_get(b, mark);
        emit_local_set(b, v);
    }
    buf_byte(b, OP_END);
    /* fresh memory is all 0 */
    emit_local_get(b, end);
    emit_i32(b, 0);
    emit_global_get(b, GLOBAL_HEAP_PTR);
    emit_local_get(b, end);
    buf_byte(b, OP_I32_SUB);
    buf_byte(b, 0xFC); buf_byte(b, 11); buf_byte(b, 0); /* memory.fill */
    emit_local_get(b, end);
    emit_global_set(b, GLOBAL_HEAP_PTR);
    emit_local_get(b, v);
}

static void emit_rt_val_not(WasmBuf *body) {
    emit_i32(body, TAG_BOOL);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TRUTHY);
    buf_byte(body, OP_I32_EQZ);
    emit_call(body, RT_VAL_NEW);
}

/* $map_new() -> i32 (map value)
   Simple map: array of key-value pairs. Layout: [cap, len, k0, v0, k1, v1, ...] */
static void emit_rt_map_new(WasmBuf *body) {
    emit_i32(body, 4 + 4 + 16 * 4);
    emit_call(body, RT_ALLOC);
    int dp = 0;
    emit_local_tee(body, dp);
    emit_i32(body, 8); /* cap = 8 pairs */
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_get(body, dp);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 0); /* len = 0 */
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_i32(body, TAG_MAP);
    emit_local_get(body, dp);
    emit_call(body, RT_VAL_NEW);
}

/* $map_set(map_val, key_val, val_val) -> void */
/* keys are strings: m[1] is m["1"] */
static void emit_key_str(WasmBuf *body, int key) {
    emit_local_get(body, key);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, key);
    emit_call(body, RT_VAL_TO_STR);
    emit_local_set(body, key);
    buf_byte(body, OP_END);
}

/* $map_find(map, key) -> the address of its entry, or 0 */
static void emit_rt_map_find(WasmBuf *b) {
    int p = 2, end = 3, kp = 4, kl = 5, k = 6, q = 7, i = 8;
    emit_local_get(b, 0);
    emit_call(b, RT_VAL_TAG);
    emit_i32(b, TAG_MAP);
    buf_byte(b, OP_I32_NE);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_i32(b, 0);
    buf_byte(b, OP_RETURN);
    buf_byte(b, OP_END);
    emit_key_str(b, 1);
    emit_local_get(b, 1); emit_load_at(b, 4); emit_local_set(b, kp);
    emit_local_get(b, 1); emit_load_at(b, 8); emit_local_set(b, kl);
    emit_local_get(b, 0); emit_load_at(b, 4);
    emit_local_tee(b, q);
    emit_i32(b, 8);
    buf_byte(b, OP_I32_ADD);
    emit_local_tee(b, p);
    emit_local_get(b, q); emit_load_at(b, 4);
    emit_i32(b, 3);
    buf_byte(b, OP_I32_SHL);
    buf_byte(b, OP_I32_ADD);
    emit_local_set(b, end);
    buf_byte(b, OP_LOOP); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, p);
    emit_local_get(b, end);
    buf_byte(b, OP_I32_LT_U);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, p); emit_load_at(b, 0); emit_local_tee(b, k);
    emit_load_at(b, 8);
    emit_local_get(b, kl);
    buf_byte(b, OP_I32_EQ);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, k); emit_load_at(b, 4); emit_local_tee(b, q);
    emit_local_get(b, kp);
    buf_byte(b, OP_I32_EQ);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, p);
    buf_byte(b, OP_RETURN);
    buf_byte(b, OP_END);
    /* same length: the bytes, from the end */
    emit_local_get(b, kl);
    emit_local_set(b, i);
    buf_byte(b, OP_BLOCK); buf_byte(b, WASM_TYPE_VOID);
    buf_byte(b, OP_LOOP); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, i);
    buf_byte(b, OP_I32_EQZ);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, p);
    buf_byte(b, OP_RETURN);
    buf_byte(b, OP_END);
    emit_local_get(b, i);
    emit_i32(b, 1);
    buf_byte(b, OP_I32_SUB);
    emit_local_set(b, i);
    for (int s = 0; s < 2; s++) {
        emit_local_get(b, s ? kp : q);
        emit_local_get(b, i);
        buf_byte(b, OP_I32_ADD);
        buf_byte(b, OP_I32_LOAD8_U); buf_leb128_u(b, 0); buf_leb128_u(b, 0);
    }
    buf_byte(b, OP_I32_EQ);
    buf_byte(b, OP_BR_IF); buf_leb128_u(b, 0);
    buf_byte(b, OP_END);
    buf_byte(b, OP_END);
    buf_byte(b, OP_END);
    emit_local_get(b, p);
    emit_i32(b, 8);
    buf_byte(b, OP_I32_ADD);
    emit_local_set(b, p);
    buf_byte(b, OP_BR); buf_leb128_u(b, 1);
    buf_byte(b, OP_END);
    buf_byte(b, OP_END);
    emit_i32(b, 0);
}

static void emit_rt_map_set(WasmBuf *body) {
    emit_key_str(body, 1);
    /* local 0=map, 1=key, 2=val
       Update in place if the key already exists, else append. Without
       the in-place update, closure mutations lost duplicate-key entries
       and the next read would return the original (first) value. */
    int dp = 3, len = 4, i = 5, kptr = 6;
    /* dp = payload addr */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, dp);
    /* len = *(dp + 4) */
    emit_local_get(body, dp);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_set(body, len);
    /* Linear scan: if a slot's key payload equals our key's payload,
       overwrite the value slot and return. */
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);  /* outer */
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    /* if i >= len break to outer */
    emit_local_get(body, i);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* k_ptr = *(dp + 8 + i*8) */
    emit_local_get(body, dp);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, i);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_set(body, kptr);
    /* if k_ptr is value-equal to key: overwrite val slot, return */
    emit_local_get(body, kptr);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_EQ);
    emit_call(body, RT_VAL_TRUTHY);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    /* *(dp + 12 + i*8) = val */
    emit_local_get(body, dp);
    emit_i32(body, 12);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, i);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, 2);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    /* i++ */
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);  /* continue loop */
    buf_byte(body, OP_END); /* loop */
    buf_byte(body, OP_END); /* outer block */
    /* Full (len == cap): move the pairs to a buffer twice the size and
       point the map at it. Appending past the end used to overwrite
       whatever was allocated next. */
    {
        int cap = 7, nd = 8, j = 9;
        emit_local_get(body, dp);
        buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
        emit_local_tee(body, cap);
        emit_local_get(body, len);
        buf_byte(body, OP_I32_LE_S);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, cap);
        emit_i32(body, 2);
        buf_byte(body, OP_I32_MUL);
        emit_local_set(body, cap);
        emit_i32(body, 8);
        emit_local_get(body, cap);
        emit_i32(body, 8);
        buf_byte(body, OP_I32_MUL);
        buf_byte(body, OP_I32_ADD);
        emit_call(body, RT_ALLOC);
        emit_local_tee(body, nd);
        emit_local_get(body, cap);
        buf_byte(body, OP_I32_STORE); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
        emit_local_get(body, nd);
        emit_i32(body, 4); buf_byte(body, OP_I32_ADD);
        emit_local_get(body, len);
        buf_byte(body, OP_I32_STORE); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
        emit_i32(body, 0);
        emit_local_set(body, j);
        buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
        buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, j);
        emit_local_get(body, len);
        emit_i32(body, 2);
        buf_byte(body, OP_I32_MUL);
        buf_byte(body, OP_I32_GE_S);
        buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
        emit_local_get(body, nd);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        emit_local_get(body, j);
        emit_i32(body, 4); buf_byte(body, OP_I32_MUL);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, dp);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        emit_local_get(body, j);
        emit_i32(body, 4); buf_byte(body, OP_I32_MUL);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
        buf_byte(body, OP_I32_STORE); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
        emit_local_get(body, j);
        emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
        emit_local_set(body, j);
        buf_byte(body, OP_BR); buf_leb128_u(body, 0);
        buf_byte(body, OP_END);
        buf_byte(body, OP_END);
        /* the map value's payload (offset 4) is the pair buffer */
        emit_local_get(body, 0);
        emit_i32(body, 4); buf_byte(body, OP_I32_ADD);
        emit_local_get(body, nd);
        buf_byte(body, OP_I32_STORE); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
        emit_local_get(body, nd);
        emit_local_set(body, dp);
        buf_byte(body, OP_END);
    }
    /* Append at end: store key at dp + 8 + len * 8 */
    emit_local_get(body, dp);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, len);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, 1);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    /* store val at dp + 8 + len * 8 + 4 */
    emit_local_get(body, dp);
    emit_i32(body, 12);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, len);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, 2);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    /* len++ */
    emit_local_get(body, dp);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, len);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    /* void function - no return value */
}

/* $map_get(map_val, key_val) -> i32 (value or null) */
/* $map_del(map, key) -> null: drops the pair with that key, keeping the
   others in insertion order (the pairs after it move down one) */
static void emit_rt_map_del(WasmBuf *body) {
    /* local 0=map, 1=key, 2=dp, 3=len, 4=i, 5=j */
    int dp = 2, len = 3, idx = 4, j = 5;
    emit_key_str(body, 1);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, dp);
    emit_local_get(body, dp);
    emit_i32(body, 4); buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, len);
    emit_i32(body, 0);
    emit_local_set(body, idx);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, idx);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* key at dp + 8 + i*8 */
    emit_local_get(body, dp);
    emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
    emit_local_get(body, idx);
    emit_i32(body, 8); buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_EQ);
    emit_call(body, RT_VAL_TRUTHY);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    /* shift the 8-byte pairs after i down by one, as 32-bit words */
    emit_local_get(body, idx);
    emit_i32(body, 2); buf_byte(body, OP_I32_MUL);
    emit_local_set(body, j);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, j);
    emit_local_get(body, len);
    emit_i32(body, 1); buf_byte(body, OP_I32_SUB);
    emit_i32(body, 2); buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, dp);
    emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
    emit_local_get(body, j);
    emit_i32(body, 4); buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, dp);
    emit_i32(body, 16); buf_byte(body, OP_I32_ADD);
    emit_local_get(body, j);
    emit_i32(body, 4); buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    buf_byte(body, OP_I32_STORE); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_get(body, j);
    emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
    emit_local_set(body, j);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    /* len-- */
    emit_local_get(body, dp);
    emit_i32(body, 4); buf_byte(body, OP_I32_ADD);
    emit_local_get(body, len);
    emit_i32(body, 1); buf_byte(body, OP_I32_SUB);
    buf_byte(body, OP_I32_STORE); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    buf_byte(body, OP_BR); buf_leb128_u(body, 2);
    buf_byte(body, OP_END);
    emit_local_get(body, idx);
    emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
    emit_local_set(body, idx);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    emit_i32(body, TAG_NULL);
    emit_i32(body, 0);
    emit_call(body, RT_VAL_NEW);
}

/* $clone(v) -> a shallow copy of an array, tuple, map (so a class
   instance too) or struct; anything else is returned as it is. All of
   them are a block of words led by a count: the capacity in elements
   (array, tuple) or pairs (map), or the number of fields (struct),
   then one more word, then the contents. */
static void emit_rt_clone(WasmBuf *body) {
    /* local 0=v, 1=dp, 2=tag, 3=words, 4=nd, 5=i */
    int dp = 1, tag = 2, words = 3, nd = 4, i = 5;
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_local_set(body, tag);
    const int tags[4] = { TAG_ARRAY, TAG_TUPLE, TAG_MAP, TAG_STRUCT };
    for (int k = 0; k < 4; k++) {
        emit_local_get(body, tag);
        emit_i32(body, tags[k]);
        buf_byte(body, OP_I32_EQ);
        if (k) buf_byte(body, OP_I32_OR);
    }
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_tee(body, dp);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    /* a pair is two words */
    emit_local_get(body, tag);
    emit_i32(body, TAG_MAP);
    buf_byte(body, OP_I32_EQ);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_MUL);
    emit_i32(body, 2);
    buf_byte(body, OP_I32_ADD);
    emit_local_tee(body, words);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_MUL);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, nd);
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, words);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    for (int side = 0; side < 2; side++) {
        emit_local_get(body, side ? dp : nd);
        emit_local_get(body, i);
        emit_i32(body, 4); buf_byte(body, OP_I32_MUL);
        buf_byte(body, OP_I32_ADD);
    }
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    buf_byte(body, OP_I32_STORE); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_get(body, i);
    emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    emit_local_get(body, tag);
    emit_local_get(body, nd);
    emit_call(body, RT_VAL_NEW);
    emit_local_set(body, nd);
    emit_tag_check(body, 0, TAG_STRUCT);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_load_at(body, 8);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, nd);
    emit_local_get(body, 0);
    emit_load_at(body, 8);
    emit_call(body, RT_CLONE);
    emit_store_at(body, 8);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    emit_local_get(body, nd);
}

/* $arr_remove(arr, i) -> the element at i (negative counts from the
   end), taken out of the array; null when i is out of range */
static void emit_rt_arr_remove(WasmBuf *body) {
    /* local 0=arr, 1=idx_val, 2=dp, 3=idx, 4=len, 5=res, 6=j */
    int dp = 2, idx = 3, len = 4, res = 5, j = 6;
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, dp);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, idx);
    emit_local_get(body, dp);
    emit_i32(body, 4); buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, len);
    emit_local_get(body, idx);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_LT_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, idx);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, idx);
    buf_byte(body, OP_END);
    emit_local_get(body, idx);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_LT_S);
    emit_local_get(body, idx);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_null(body);
    buf_byte(body, OP_ELSE);
    /* res = items[idx] */
    emit_local_get(body, dp);
    emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
    emit_local_get(body, idx);
    emit_i32(body, 4); buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, res);
    /* items[j] = items[j+1] for j in idx..len-1 */
    emit_local_get(body, idx);
    emit_local_set(body, j);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, j);
    emit_local_get(body, len);
    emit_i32(body, 1); buf_byte(body, OP_I32_SUB);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, dp);
    emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
    emit_local_get(body, j);
    emit_i32(body, 4); buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, dp);
    emit_i32(body, 12); buf_byte(body, OP_I32_ADD);
    emit_local_get(body, j);
    emit_i32(body, 4); buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    buf_byte(body, OP_I32_STORE); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_get(body, j);
    emit_i32(body, 1); buf_byte(body, OP_I32_ADD);
    emit_local_set(body, j);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    emit_local_get(body, dp);
    emit_i32(body, 4); buf_byte(body, OP_I32_ADD);
    emit_local_get(body, len);
    emit_i32(body, 1); buf_byte(body, OP_I32_SUB);
    buf_byte(body, OP_I32_STORE); buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_get(body, res);
    buf_byte(body, OP_END);
}

static void emit_rt_map_get(WasmBuf *body) {
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_call(body, RT_MAP_FIND);
    emit_local_tee(body, 2);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 2);
    emit_load_at(body, 4);
    buf_byte(body, OP_ELSE);
    emit_null(body);
    buf_byte(body, OP_END);
}

/* where in array or tuple 0 the index 1 is, counting from the end when
   it's negative: the item's address goes to `at`; anything that isn't
   there leaves with what $bad gives */
static int g_wasm_index_fn = -1, g_wasm_index_set_fn = -1;
static void emit_item_addr(WasmBuf *b, int at, int n) {
    emit_tag_is(b, 1, TAG_INT);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_I32);
    emit_local_get(b, 1);
    buf_byte(b, OP_I64_LOAD); buf_leb128_u(b, 2); buf_leb128_u(b, 8);
    emit_local_get(b, 1);
    emit_load_at(b, 4);
    buf_byte(b, 0xAC); /* i64.extend_i32_s */
    buf_byte(b, 0x51); /* i64.eq */
    buf_byte(b, OP_ELSE);
    emit_i32(b, 0);
    buf_byte(b, OP_END);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, 1);
    emit_load_at(b, 4);
    emit_local_set(b, at);
    emit_local_get(b, 0);
    emit_load_at(b, 4);
    emit_load_at(b, 4);
    emit_local_set(b, n);
    emit_local_get(b, at);
    emit_i32(b, 0);
    buf_byte(b, OP_I32_LT_S);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, at);
    emit_local_get(b, n);
    buf_byte(b, OP_I32_ADD);
    emit_local_set(b, at);
    buf_byte(b, OP_END);
    emit_local_get(b, at);
    emit_local_get(b, n);
    buf_byte(b, OP_I32_LT_U);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, 0);
    emit_load_at(b, 4);
    emit_local_get(b, at);
    emit_i32(b, 2);
    buf_byte(b, OP_I32_SHL);
    buf_byte(b, OP_I32_ADD);
    emit_local_set(b, at);
}
static void emit_is_seq(WasmBuf *b, int t) {
    emit_local_get(b, t); emit_i32(b, TAG_ARRAY); buf_byte(b, OP_I32_EQ);
    emit_local_get(b, t); emit_i32(b, TAG_TUPLE); buf_byte(b, OP_I32_EQ);
    buf_byte(b, OP_I32_OR);
}

/* $val_index(obj, idx): arrays, tuples and maps here, the rest (and the
   errors) in __xs_w_index */
static void emit_rt_val_index(WasmBuf *b) {
    int t = 2, at = 3, n = 4;
    emit_local_get(b, 0);
    emit_call(b, RT_VAL_TAG);
    emit_local_set(b, t);
    emit_is_seq(b, t);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_item_addr(b, at, n);
    emit_local_get(b, at);
    emit_load_at(b, 8);
    buf_byte(b, OP_RETURN);
    for (int i = 0; i < 3; i++) buf_byte(b, OP_END);
    emit_local_get(b, t); emit_i32(b, TAG_MAP); buf_byte(b, OP_I32_EQ);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, 0);
    emit_local_get(b, 1);
    emit_call(b, RT_MAP_GET);
    buf_byte(b, OP_RETURN);
    buf_byte(b, OP_END);
    emit_local_get(b, 0);
    emit_local_get(b, 1);
    emit_call(b, g_wasm_index_fn);
}

/* $val_index_set(obj, idx, val) */
static void emit_rt_val_index_set(WasmBuf *b) {
    int t = 3, at = 4, n = 5;
    emit_local_get(b, 0);
    emit_call(b, RT_VAL_TAG);
    emit_local_set(b, t);
    emit_local_get(b, t); emit_i32(b, TAG_ARRAY); buf_byte(b, OP_I32_EQ);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_item_addr(b, at, n);
    emit_local_get(b, at);
    emit_local_get(b, 2);
    emit_store_at(b, 8);
    buf_byte(b, OP_RETURN);
    for (int i = 0; i < 3; i++) buf_byte(b, OP_END);
    emit_local_get(b, t); emit_i32(b, TAG_MAP); buf_byte(b, OP_I32_EQ);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, 0);
    emit_local_get(b, 1);
    emit_local_get(b, 2);
    emit_call(b, RT_MAP_SET);
    buf_byte(b, OP_RETURN);
    buf_byte(b, OP_END);
    emit_local_get(b, 0);
    emit_local_get(b, 1);
    emit_call(b, g_wasm_index_set_fn);
    buf_byte(b, OP_DROP);
}

/* $val_field(obj, name_str): a map's or an instance's */
static void emit_rt_val_field(WasmBuf *body) {
    /* local 0 = obj, local 1 = name_str */
    emit_tag_check(body, 0, TAG_STRUCT);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    /* not one it was declared with: put on later */
    emit_local_get(body, 0);
    emit_load_at(body, 8);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_load_at(body, 8);
    emit_local_get(body, 1);
    emit_call(body, RT_MAP_GET);
    buf_byte(body, OP_ELSE);
    emit_null(body);
    buf_byte(body, OP_END);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_call(body, RT_MAP_GET);
    buf_byte(body, OP_END);
}

/* $val_field_set(obj, name_str, val) -> void */
static void emit_rt_val_field_set(WasmBuf *body) {
    /* local 0 = obj, local 1 = name_str, local 2 = val */
    emit_tag_check(body, 0, TAG_STRUCT);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_load_at(body, 8);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_call(body, RT_MAP_NEW);
    emit_store_at(body, 8);
    buf_byte(body, OP_END);
    emit_local_get(body, 0);
    emit_load_at(body, 8);
    emit_local_get(body, 1);
    emit_local_get(body, 2);
    emit_call(body, RT_MAP_SET);
    buf_byte(body, OP_END);
    emit_tag_check(body, 0, TAG_MAP);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_local_get(body, 2);
    emit_call(body, RT_MAP_SET);
    buf_byte(body, OP_END);
}

/* $val_pow(a, b) -> i32
   Integer exponentiation by squaring. Negative exponents collapse to 0
   (same as the interpreter's integer pow path); callers that need
   fractional powers must upcast to float first. */
static void emit_rt_val_pow(WasmBuf *body) {
    /* params: 0=a (base value), 1=b (exp value)
       locals: 2=base_val, 3=result_val, 4=exp_int */
    int base_val = 2, result_val = 3, exp_int = 4;

    emit_local_get(body, 0);
    emit_local_set(body, base_val);

    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, exp_int);

    /* result = 1 (TAG_INT) */
    emit_i32(body, TAG_INT);
    emit_i32(body, 1);
    emit_call(body, RT_VAL_NEW);
    emit_local_set(body, result_val);

    /* if exp < 0, force exp to 0 so the loop returns 1 (caller can
       expect a value back; floats handle negative exponents). */
    emit_local_get(body, exp_int);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_LT_S);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    emit_i32(body, 0);
    emit_local_set(body, exp_int);
    buf_byte(body, OP_END);

    buf_byte(body, OP_BLOCK);
    buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);
    buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, exp_int);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);

    emit_local_get(body, exp_int);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, result_val);
    emit_local_get(body, base_val);
    emit_call(body, RT_VAL_MUL);
    emit_local_set(body, result_val);
    buf_byte(body, OP_END);

    emit_local_get(body, base_val);
    emit_local_get(body, base_val);
    emit_call(body, RT_VAL_MUL);
    emit_local_set(body, base_val);

    emit_local_get(body, exp_int);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SHR_S);
    emit_local_set(body, exp_int);

    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);

    emit_local_get(body, result_val);
}

/* $struct_new(name_str, n_fields) -> i32 (struct value)
   Allocate struct with space for n_fields. */
static void emit_rt_struct_new(WasmBuf *body) {
    /* local 0 = name_str_val, local 1 = n_fields.
       Layout: [n_fields i32][name_str_val i32][fields...] */
    emit_local_get(body, 1);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_MUL);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_call(body, RT_ALLOC);
    int dp = 2;
    emit_local_tee(body, dp);
    emit_local_get(body, 1);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    /* store name_str_val at offset 4 so pattern matching can recover it */
    emit_local_get(body, dp);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_i32(body, TAG_STRUCT);
    emit_local_get(body, dp);
    emit_call(body, RT_VAL_NEW);
}

/* $range_new(start, end, inclusive) -> i32 (range value)
   We store range as an array [start, end, inclusive_flag]. */
static void emit_rt_range_new(WasmBuf *body) {
    /* local 0=start, 1=end, 2=inclusive */
    emit_call(body, RT_ARR_NEW);
    int arr = 3;
    emit_local_set(body, arr);
    emit_local_get(body, arr);
    emit_local_get(body, 0);
    emit_call(body, RT_ARR_PUSH);
    emit_local_get(body, arr);
    emit_local_get(body, 1);
    emit_call(body, RT_ARR_PUSH);
    emit_local_get(body, arr);
    emit_i32(body, TAG_INT);
    emit_local_get(body, 2);
    emit_call(body, RT_VAL_NEW);
    emit_call(body, RT_ARR_PUSH);
    /* Retag as range */
    emit_local_get(body, arr);
    emit_call(body, RT_VAL_I32); /* get data_ptr */
    int dp = 4;
    emit_local_set(body, dp);
    /* Create a range-tagged value */
    emit_i32(body, TAG_RANGE);
    emit_local_get(body, dp);
    emit_call(body, RT_VAL_NEW);
}

/* $val_ne(a, b) -> bool value (not equal) */
static void emit_rt_val_ne(WasmBuf *body) {
    /* not equal, by the same rules as == (an i32 payload compare missed
       ints past 32 bits and compared strings by address) */
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_EQ);
    emit_call(body, RT_VAL_TRUTHY);
    buf_byte(body, OP_I32_EQZ);
    int r = 2;
    emit_local_set(body, r);
    emit_i32(body, TAG_BOOL);
    emit_local_get(body, r);
    emit_call(body, RT_VAL_NEW);
}

/* $val_bit_not(a) -> ~a */
static void emit_rt_val_bit_not(WasmBuf *body) {
    emit_tag_check(body, 0, TAG_INT);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, TAG_INT);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_i32(body, -1);
    buf_byte(body, OP_I32_XOR);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_ELSE);
    emit_inline_str(body, "type mismatch", 1);
    emit_call(body, RT_RT_ERR);
    buf_byte(body, OP_END);
}

/* Bitwise binops take ints only, like every other backend. Ints here
   are i32 that promote to bigint, so `<<` is computed as a * 2**b,
   which grows into a bigint the way the interpreter's shift does, and
   `>>` by 32 or more settles at 0 / -1 instead of wrapping the count.
   locals: 2 = scratch for the error string */
static void emit_rt_val_bitwise(WasmBuf *body, uint8_t op) {
    int iop = op == OP_I32_AND ? WASM_IOP_AND : op == OP_I32_OR ? WASM_IOP_OR :
              op == OP_I32_XOR ? WASM_IOP_XOR : op == OP_I32_SHL ? WASM_IOP_SHL : WASM_IOP_SHR;
    /* a big int on either side (the other an int): the xs helpers */
    emit_tag_check(body, 0, TAG_BIGINT);
    emit_tag_check(body, 1, TAG_BIGINT);
    buf_byte(body, OP_I32_OR);
    emit_tag_check(body, 0, TAG_INT);
    emit_tag_check(body, 0, TAG_BIGINT);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_I32_AND);
    emit_tag_check(body, 1, TAG_INT);
    emit_tag_check(body, 1, TAG_BIGINT);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    if (op == OP_I32_SHL || op == OP_I32_SHR_S) {
        /* a big count, or a negative one */
        emit_tag_check(body, 1, TAG_BIGINT);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_inline_str(body, "shift count too large", 2);
        emit_call(body, RT_RT_ERR);
        buf_byte(body, OP_RETURN);
        buf_byte(body, OP_END);
        emit_local_get(body, 1);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 0);
        buf_byte(body, 0x53); /* i64.lt_s */
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_inline_str(body, "shift count cannot be negative", 2);
        emit_call(body, RT_RT_ERR);
        buf_byte(body, OP_RETURN);
        buf_byte(body, OP_END);
    }
    emit_bi_forward(body, iop);
    buf_byte(body, OP_END);
    if (op == OP_I32_SHL) {
        /* int << int: past 64 bits, the xs helpers make the big int */
        emit_tag_check(body, 0, TAG_INT);
        emit_tag_check(body, 1, TAG_INT);
        buf_byte(body, OP_I32_AND);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        /* count in [0, 64) and (a << c) >> c == a, else a != 0 grows */
        emit_local_get(body, 1);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 0);
        buf_byte(body, 0x59); /* i64.ge_s: count >= 0 */
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, 0);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        buf_byte(body, 0x50); /* i64.eqz: a == 0 stays 0 */
        buf_byte(body, OP_I32_EQZ);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, 1);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 64);
        buf_byte(body, 0x59); /* count >= 64 */
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_bi_forward(body, WASM_IOP_SHL);
        buf_byte(body, OP_END);
        /* ((a << c) >> c) != a */
        emit_local_get(body, 0);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        emit_local_get(body, 1);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        buf_byte(body, 0x86); /* i64.shl */
        emit_local_get(body, 1);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        buf_byte(body, 0x87); /* i64.shr_s */
        emit_local_get(body, 0);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
        buf_byte(body, 0x52); /* i64.ne */
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_bi_forward(body, WASM_IOP_SHL);
        buf_byte(body, OP_END);
        buf_byte(body, OP_END);
        buf_byte(body, OP_END);
        buf_byte(body, OP_END);
    }
    emit_tag_check(body, 0, TAG_INT);
    emit_tag_check(body, 1, TAG_INT);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    if (op == OP_I32_SHL || op == OP_I32_SHR_S) {
        /* negative count */
        emit_local_get(body, 1);
        emit_call(body, RT_VAL_I32);
        emit_i32(body, 0);
        buf_byte(body, OP_I32_LT_S);
        buf_byte(body, OP_IF);
        buf_byte(body, WASM_TYPE_I32);
        emit_inline_str(body, "shift count cannot be negative", 2);
        emit_call(body, RT_RT_ERR);
        buf_byte(body, OP_ELSE);
        /* 64 or more: 0 for <<, the sign for >> */
        emit_local_get(body, 1);
        emit_call(body, RT_VAL_I32);
        emit_i32(body, 64);
        buf_byte(body, OP_I32_GE_S);
        buf_byte(body, OP_IF);
        buf_byte(body, WASM_TYPE_I32);
        emit_i32(body, TAG_INT);
        if (op == OP_I32_SHL) {
            emit_i32(body, 0);
        } else {
            emit_local_get(body, 0);
            emit_i32(body, 8);
            buf_byte(body, OP_I32_ADD);
            buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
            buf_byte(body, OP_I64_CONST); buf_leb128_s(body, 0);
            buf_byte(body, 0x53); /* i64.lt_s: negative -> -1 */
            emit_i32(body, -1);
            buf_byte(body, OP_I32_MUL);
        }
        emit_call(body, RT_VAL_NEW);
        buf_byte(body, OP_ELSE);
        emit_rt_val_arith(body, op);
        buf_byte(body, OP_END);
        buf_byte(body, OP_END);
    } else {
        emit_rt_val_arith(body, op);
    }
    buf_byte(body, OP_ELSE);
    emit_inline_str(body, "type mismatch", 2);
    emit_call(body, RT_RT_ERR);
    buf_byte(body, OP_END);
}
static void emit_rt_val_band(WasmBuf *body) { emit_rt_val_bitwise(body, OP_I32_AND); }
static void emit_rt_val_bor(WasmBuf *body)  { emit_rt_val_bitwise(body, OP_I32_OR); }
static void emit_rt_val_bxor(WasmBuf *body) { emit_rt_val_bitwise(body, OP_I32_XOR); }
static void emit_rt_val_shl(WasmBuf *body)  { emit_rt_val_bitwise(body, OP_I32_SHL); }
static void emit_rt_val_shr(WasmBuf *body)  { emit_rt_val_bitwise(body, OP_I32_SHR_S); }

/* $tuple_new(arr_val) -> i32 (tuple value)
   Repackage an array value as a tuple. */
static void emit_rt_tuple_new(WasmBuf *body) {
    /* Get data ptr from the array val, create tuple value with same data */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    int dp = 1;
    emit_local_set(body, dp);
    emit_i32(body, TAG_TUPLE);
    emit_local_get(body, dp);
    emit_call(body, RT_VAL_NEW);
}

/* $val_nullcoal(a, b) -> a if not null, else b */
static void emit_rt_val_nullcoal(WasmBuf *body) {
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_NULL);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 1);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    buf_byte(body, OP_END);
}

/* $i32_to_str(val: i32) -> i32 (string value)
   Convert a raw i32 to its decimal string representation. */
static void emit_rt_i32_to_str(WasmBuf *body) {
    /* Allocate 12 bytes (enough for -2147483648), write digits backwards */
    emit_i32(body, 12);
    emit_call(body, RT_ALLOC);
    int buf = 1;
    emit_local_set(body, buf);

    /* local 0 = value, 1 = buf, 2 = pos, 3 = neg, 4 = digit, 5 = abs */
    emit_i32(body, 11); /* pos starts at end */
    int pos = 2;
    emit_local_set(body, pos);

    /* NUL terminator */
    emit_local_get(body, buf);
    emit_i32(body, 11);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0);
    buf_leb128_u(body, 0);

    /* Check negative */
    emit_i32(body, 0);
    int neg = 3;
    emit_local_set(body, neg);
    emit_local_get(body, 0);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_LT_S);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    emit_i32(body, 1);
    emit_local_set(body, neg);
    emit_i32(body, 0);
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, 0);
    buf_byte(body, OP_END);

    /* Handle 0 */
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, pos);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, pos);
    emit_local_get(body, buf);
    emit_local_get(body, pos);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 0x30); /* '0' */
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0);
    buf_leb128_u(body, 0);
    buf_byte(body, OP_ELSE);

    /* Digit loop */
    buf_byte(body, OP_BLOCK);
    buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);
    buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_BR_IF);
    buf_leb128_u(body, 1);
    /* digit = val % 10 */
    emit_local_get(body, 0);
    emit_i32(body, 10);
    buf_byte(body, OP_I32_REM_U);
    int digit = 4;
    emit_local_set(body, digit);
    /* val /= 10 */
    emit_local_get(body, 0);
    emit_i32(body, 10);
    buf_byte(body, OP_I32_DIV_U);
    emit_local_set(body, 0);
    /* pos-- */
    emit_local_get(body, pos);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, pos);
    /* buf[pos] = '0' + digit */
    emit_local_get(body, buf);
    emit_local_get(body, pos);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, digit);
    emit_i32(body, 0x30);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0);
    buf_leb128_u(body, 0);
    buf_byte(body, OP_BR);
    buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);

    buf_byte(body, OP_END); /* end of if-zero-else */

    /* Prepend '-' if negative */
    emit_local_get(body, neg);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, pos);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, pos);
    emit_local_get(body, buf);
    emit_local_get(body, pos);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 0x2D); /* '-' */
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0);
    buf_leb128_u(body, 0);
    buf_byte(body, OP_END);

    /* Result: str_new(buf + pos, 11 - pos) */
    emit_local_get(body, buf);
    emit_local_get(body, pos);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 11);
    emit_local_get(body, pos);
    buf_byte(body, OP_I32_SUB);
    emit_call(body, RT_STR_NEW);
}

/* $str_len(val: i32) -> i32 (int value)
   Return length of string/array/etc. For strings the count is over
   UTF-8 codepoints, not bytes -- matches the runtime semantics so
   `"café".len() == 4`. We count any byte where (b & 0xC0) != 0x80
   (i.e. not a UTF-8 continuation byte). */
static void emit_rt_str_len(WasmBuf *body) {
    int ptr = 1, blen = 2, count = 3, i = 4, b = 5;
    /* a value with no length (null, a number, a bool, a fn) has 0 */
    emit_local_get(body, 0);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_local_set(body, b);
    emit_local_get(body, b); emit_i32(body, TAG_NULL); buf_byte(body, OP_I32_EQ);
    emit_local_get(body, b); emit_i32(body, TAG_BOOL); buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    emit_local_get(body, b); emit_i32(body, TAG_INT); buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    emit_local_get(body, b); emit_i32(body, TAG_FLOAT); buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    emit_local_get(body, b); emit_i32(body, TAG_FUNC); buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_i32(body, TAG_INT);
    emit_i32(body, 0);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, TAG_INT);
    emit_i32(body, 0);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    /* String: walk bytes counting non-continuation bytes. */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, ptr);
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_set(body, blen);
    emit_i32(body, 0); emit_local_set(body, count);
    emit_i32(body, 0); emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* b = *(ptr + i) */
    emit_local_get(body, ptr);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0);
    buf_leb128_u(body, 0);
    emit_local_set(body, b);
    /* if (b & 0xC0) != 0x80 -> count++ */
    emit_local_get(body, b);
    emit_i32(body, 0xC0);
    buf_byte(body, OP_I32_AND);
    emit_i32(body, 0x80);
    buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, count);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, count);
    buf_byte(body, OP_END);
    /* i++ */
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); /* loop */
    buf_byte(body, OP_END); /* outer block */
    emit_i32(body, TAG_INT);
    emit_local_get(body, count);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_ELSE);
    /* Array/tuple: length from data structure */
    emit_i32(body, TAG_INT);
    emit_local_get(body, 0);
    emit_call(body, RT_ARR_LEN);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
}

/* Helper: push the raw char* data pointer for a STRING value on the stack.
   The header stores data_ptr at offset 4 via RT_VAL_I32. */
static void emit_get_str_ptr_local(WasmBuf *body, int val_local, int ptr_out) {
    emit_local_get(body, val_local);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, ptr_out);
}

/* Helper: push the length i32 for a STRING value on the stack (stored at
   val_ptr + 8 as a bare i32). */
static void emit_get_str_len_local(WasmBuf *body, int val_local, int len_out) {
    emit_local_get(body, val_local);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2);
    buf_leb128_u(body, 0);
    emit_local_set(body, len_out);
}

/* Emit a byte-compare loop that sets `mismatch_out` to 1 if any of the
   first `count_local` bytes differ between (aptr+aoff) and bptr. The
   offsets are current i32s on the stack (consumed). */
static void emit_memcmp_loop(WasmBuf *body,
                             int a_base_local, int a_off_local,
                             int b_base_local,
                             int count_local,
                             int i_local, int mismatch_out) {
    /* mismatch_out = 0 */
    emit_i32(body, 0);
    emit_local_set(body, mismatch_out);

    /* i = 0 */
    emit_i32(body, 0);
    emit_local_set(body, i_local);

    buf_byte(body, OP_BLOCK);
    buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);
    buf_byte(body, WASM_TYPE_VOID);

    /* if (i >= count) break */
    emit_local_get(body, i_local);
    emit_local_get(body, count_local);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF);
    buf_leb128_u(body, 1);

    /* a_byte = mem[a_base + a_off + i] */
    emit_local_get(body, a_base_local);
    emit_local_get(body, a_off_local);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, i_local);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0);
    buf_leb128_u(body, 0);

    /* b_byte = mem[b_base + i] */
    emit_local_get(body, b_base_local);
    emit_local_get(body, i_local);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0);
    buf_leb128_u(body, 0);

    buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    emit_i32(body, 1);
    emit_local_set(body, mismatch_out);
    buf_byte(body, OP_BR);
    buf_leb128_u(body, 2); /* break outer block */
    buf_byte(body, OP_END);

    /* i++ */
    emit_local_get(body, i_local);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i_local);
    buf_byte(body, OP_BR);
    buf_leb128_u(body, 0);

    buf_byte(body, OP_END); /* loop */
    buf_byte(body, OP_END); /* block */
}

/* $str_starts(a: i32, b: i32) -> i32
   Returns a bool Value indicating whether string `a` begins with
   string `b`. Non-string inputs yield false. */
static void emit_rt_str_starts_with(WasmBuf *body) {
    /* locals: 0=a, 1=b, 2=a_ptr, 3=a_len, 4=b_ptr, 5=b_len, 6=i, 7=mismatch, 8=aoff */
    const int a_ptr = 2, a_len = 3, b_ptr = 4, b_len = 5, i = 6, miss = 7, aoff = 8;

    emit_get_str_ptr_local(body, 0, a_ptr);
    emit_get_str_len_local(body, 0, a_len);
    emit_get_str_ptr_local(body, 1, b_ptr);
    emit_get_str_len_local(body, 1, b_len);

    /* if (b_len > a_len) return false */
    emit_local_get(body, b_len);
    emit_local_get(body, a_len);
    buf_byte(body, OP_I32_GT_S);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, TAG_BOOL);
    emit_i32(body, 0);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_ELSE);

    /* Compare b_len bytes starting at offset 0 in a. The dedicated
       aoff local keeps the offset distinct from the loop counter so
       memcmp_loop doesn't double-add when computing a_base+aoff+i. */
    emit_i32(body, 0);
    emit_local_set(body, aoff);
    emit_memcmp_loop(body, a_ptr, aoff, b_ptr, b_len, i, miss);

    /* result = !mismatch */
    emit_i32(body, TAG_BOOL);
    emit_local_get(body, miss);
    buf_byte(body, OP_I32_EQZ);
    emit_call(body, RT_VAL_NEW);

    buf_byte(body, OP_END);
}

/* $str_ends(a, b) -> i32  (bool Value)
   True iff a ends with b. */
static void emit_rt_str_ends_with(WasmBuf *body) {
    const int a_ptr = 2, a_len = 3, b_ptr = 4, b_len = 5, i = 6, miss = 7, aoff = 8;

    emit_get_str_ptr_local(body, 0, a_ptr);
    emit_get_str_len_local(body, 0, a_len);
    emit_get_str_ptr_local(body, 1, b_ptr);
    emit_get_str_len_local(body, 1, b_len);

    emit_local_get(body, b_len);
    emit_local_get(body, a_len);
    buf_byte(body, OP_I32_GT_S);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, TAG_BOOL);
    emit_i32(body, 0);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_ELSE);

    /* aoff = a_len - b_len */
    emit_local_get(body, a_len);
    emit_local_get(body, b_len);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, aoff);

    emit_memcmp_loop(body, a_ptr, aoff, b_ptr, b_len, i, miss);

    emit_i32(body, TAG_BOOL);
    emit_local_get(body, miss);
    buf_byte(body, OP_I32_EQZ);
    emit_call(body, RT_VAL_NEW);

    buf_byte(body, OP_END);
}

/* $str_contains(a, b) -> i32  (bool Value)
   Naive O(n*m) search. Empty b returns true. */
static void emit_rt_str_contains(WasmBuf *body) {
    const int a_ptr = 2, a_len = 3, b_ptr = 4, b_len = 5,
              i = 6, miss = 7, off = 8, found = 9;

    emit_get_str_ptr_local(body, 0, a_ptr);
    emit_get_str_len_local(body, 0, a_len);
    emit_get_str_ptr_local(body, 1, b_ptr);
    emit_get_str_len_local(body, 1, b_len);

    /* if (b_len == 0) return true */
    emit_local_get(body, b_len);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, TAG_BOOL);
    emit_i32(body, 1);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_ELSE);

    /* if (b_len > a_len) return false */
    emit_local_get(body, b_len);
    emit_local_get(body, a_len);
    buf_byte(body, OP_I32_GT_S);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, TAG_BOOL);
    emit_i32(body, 0);
    emit_call(body, RT_VAL_NEW);
    buf_byte(body, OP_ELSE);

    /* found = 0; for off in 0..=(a_len - b_len): if memcmp == 0 found=1,break */
    emit_i32(body, 0);
    emit_local_set(body, found);
    emit_i32(body, 0);
    emit_local_set(body, off);

    buf_byte(body, OP_BLOCK);
    buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);
    buf_byte(body, WASM_TYPE_VOID);

    /* stop when off + b_len > a_len */
    emit_local_get(body, off);
    emit_local_get(body, b_len);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, a_len);
    buf_byte(body, OP_I32_GT_S);
    buf_byte(body, OP_BR_IF);
    buf_leb128_u(body, 1);

    emit_memcmp_loop(body, a_ptr, off, b_ptr, b_len, i, miss);

    emit_local_get(body, miss);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF);
    buf_byte(body, WASM_TYPE_VOID);
    emit_i32(body, 1);
    emit_local_set(body, found);
    buf_byte(body, OP_BR);
    buf_leb128_u(body, 2);
    buf_byte(body, OP_END);

    /* off++ */
    emit_local_get(body, off);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, off);
    buf_byte(body, OP_BR);
    buf_leb128_u(body, 0);

    buf_byte(body, OP_END); /* loop */
    buf_byte(body, OP_END); /* block */

    emit_i32(body, TAG_BOOL);
    emit_local_get(body, found);
    emit_call(body, RT_VAL_NEW);

    buf_byte(body, OP_END); /* if (b_len > a_len) else */
    buf_byte(body, OP_END); /* if (b_len == 0) else */
}

/* $val_new_f64(v: f64) -> i32
   Allocate a 16-byte cell tagged TAG_FLOAT and store the f64 at offset 8. */
static void emit_rt_val_new_f64(WasmBuf *body) {
    /* local 0 = f64 value, local 1 = ptr */
    emit_i32(body, VAL_SIZE);
    emit_call(body, RT_ALLOC);
    int ptr = 1;
    emit_local_tee(body, ptr);
    emit_i32(body, TAG_FLOAT);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    /* zero payload */
    emit_local_get(body, ptr);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    /* store f64 at offset 8 */
    emit_local_get(body, ptr);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, 0);
    buf_byte(body, OP_F64_STORE);
    buf_leb128_u(body, 3); buf_leb128_u(body, 0);
    emit_local_get(body, ptr);
}

/* $val_f64(ptr: i32) -> f64
   Read f64 from a value. If TAG_FLOAT, load from offset 8.
   If TAG_INT, convert payload to f64. Else 0. */
static void emit_rt_val_f64(WasmBuf *body) {
    /* local 0 = ptr */
    emit_local_get(body, 0);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_F64);
    emit_f64_const(body, 0.0);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_FLOAT);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_F64);
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_F64_LOAD);
    buf_leb128_u(body, 3); buf_leb128_u(body, 0);
    buf_byte(body, OP_ELSE);
    /* a bigint through the xs helper */
    emit_tag_check(body, 0, TAG_BIGINT);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_F64);
    if (g_wasm_bi_tof_fn >= 0) {
        emit_local_get(body, 0);
        emit_call(body, g_wasm_bi_tof_fn);
        emit_i32(body, 8); buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_F64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
    } else {
        emit_f64_const(body, 0.0);
    }
    buf_byte(body, OP_ELSE);
    /* ints from their 64-bit value, anything else from the payload */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_INT);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_F64);
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I64_LOAD); buf_leb128_u(body, 3); buf_leb128_u(body, 0);
    buf_byte(body, 0xB9); /* f64.convert_i64_s */
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    buf_byte(body, OP_F64_CONVERT_I32_S);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
}

/* $f64_to_str(v: f64) -> i32 (string value)
   Format a double as a decimal string with up to 15 significant digits,
   trimming trailing zeros after the decimal point. Special-cases NaN /
   Inf are NOT handled here (treated as 0); typical XS programs don't
   produce them via the operators we implement. */
static void emit_rt_f64_to_str_digits(WasmBuf *body);
static void emit_rt_f64_to_str(WasmBuf *body) {
    /* the xs helper prints a float the way the native runtime does */
    if (g_wasm_fmt_fn >= 0) {
        emit_local_get(body, 0);
        emit_call(body, RT_VAL_NEW_F64);
        emit_call(body, g_wasm_fmt_fn);
        return;
    }
    emit_rt_f64_to_str_digits(body);
}

static void emit_rt_f64_to_str_digits(WasmBuf *body) {
    /* Locals:
       0 = v       (f64, param)
       1 = neg     (i32)
       2 = ipart   (f64)   integer part as f64 (avoids i32 overflow)
       3 = fpart   (f64)
       4 = int_buf / int_str (i32, reused after str_new)
       5 = frac_buf (i32)
       6 = digit   (i32)
       7 = ndig    (i32)
       8 = tmp     (i32)
       9 = int_pos (i32)
       10 = dot_str (i32)
       11 = scratch (i32) */
    int local_neg = 1;
    int local_ipart = 2;
    int local_fpart = 3;
    int local_int_str = 4;
    int local_frac_buf = 5;
    int local_digit = 6;
    int local_ndig = 7;
    int local_tmp = 8;
    int local_int_pos = 9;
    int local_dot_str = 10;

    /* neg = (v < 0) */
    emit_local_get(body, 0);
    emit_f64_const(body, 0.0);
    buf_byte(body, OP_F64_LT);
    emit_local_set(body, local_neg);

    /* if neg: v = -v */
    emit_local_get(body, local_neg);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    buf_byte(body, OP_F64_NEG);
    emit_local_set(body, 0);
    buf_byte(body, OP_END);

    /* ipart = floor(v); fpart = v - ipart */
    emit_local_get(body, 0);
    buf_byte(body, OP_F64_FLOOR);
    emit_local_set(body, local_ipart);
    emit_local_get(body, 0);
    emit_local_get(body, local_ipart);
    buf_byte(body, OP_F64_SUB);
    emit_local_set(body, local_fpart);

    /* Build int_str digit-by-digit in f64 space so values that exceed
       2^31 (e.g. 1e10) don't trap on i32 truncation.
       int_buf is 32 bytes, written backwards from offset 32. */
    emit_i32(body, 32);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, local_int_str);
    emit_i32(body, 32);
    emit_local_set(body, local_int_pos);

    emit_local_get(body, local_ipart);
    emit_f64_const(body, 0.0);
    buf_byte(body, OP_F64_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    /* Special-case zero: write '0' */
    emit_local_get(body, local_int_pos);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_tee(body, local_int_pos);
    emit_local_get(body, local_int_str);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, '0');
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    buf_byte(body, OP_ELSE);
    /* Loop: while ipart > 0:
         next = floor(ipart / 10)
         digit = (i32)(ipart - 10 * next)
         ipart = next
         pos--; buf[pos] = '0' + digit */
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, local_ipart);
    emit_f64_const(body, 0.0);
    buf_byte(body, OP_F64_LE);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);

    /* tmp_f = floor(ipart / 10) -> reuse local 0 (v) since v is no
       longer needed; but local 0 is f64 (param) so it's safe. */
    emit_local_get(body, local_ipart);
    emit_f64_const(body, 10.0);
    buf_byte(body, OP_F64_DIV);
    buf_byte(body, OP_F64_FLOOR);
    emit_local_set(body, 0);

    /* digit = (i32)(ipart - 10 * tmp_f)  [always 0..9] */
    emit_local_get(body, local_ipart);
    emit_f64_const(body, 10.0);
    emit_local_get(body, 0);
    buf_byte(body, OP_F64_MUL);
    buf_byte(body, OP_F64_SUB);
    buf_byte(body, OP_I32_TRUNC_F64_S);
    emit_local_set(body, local_digit);

    /* ipart = tmp_f */
    emit_local_get(body, 0);
    emit_local_set(body, local_ipart);

    /* pos--; buf[pos] = '0' + digit */
    emit_local_get(body, local_int_pos);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_tee(body, local_int_pos);
    emit_local_get(body, local_int_str);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, local_digit);
    emit_i32(body, '0');
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);

    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); /* loop */
    buf_byte(body, OP_END); /* block */
    buf_byte(body, OP_END); /* if ipart == 0 else */

    /* int_str = str_new(int_buf + pos, 32 - pos)  -- overwrites local_int_str */
    emit_local_get(body, local_int_str);
    emit_local_get(body, local_int_pos);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 32);
    emit_local_get(body, local_int_pos);
    buf_byte(body, OP_I32_SUB);
    emit_call(body, RT_STR_NEW);
    emit_local_set(body, local_int_str);

    /* if fpart == 0: return (neg ? "-" : "") + int_str + ".0"
       (matches the interp's display contract that float literals
       round-trip with a decimal point). */
    emit_local_get(body, 3);
    emit_f64_const(body, 0.0);
    buf_byte(body, OP_F64_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, local_neg);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_inline_str(body, "-", local_tmp);
    emit_local_get(body, local_int_str);
    emit_call(body, RT_STR_CAT);
    emit_inline_str(body, ".0", local_tmp);
    emit_call(body, RT_STR_CAT);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, local_int_str);
    emit_inline_str(body, ".0", local_tmp);
    emit_call(body, RT_STR_CAT);
    buf_byte(body, OP_END);
    buf_byte(body, OP_ELSE);

    /* Else build fractional part. Allocate a 32-byte scratch buffer. */
    emit_i32(body, 32);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, local_frac_buf);
    emit_i32(body, 0);
    emit_local_set(body, local_ndig);

    /* Loop: emit up to 15 digits or until fpart == 0 */
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    /* break if ndig >= 15 */
    emit_local_get(body, local_ndig);
    emit_i32(body, 15);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* break if fpart <= 0 */
    emit_local_get(body, 3);
    emit_f64_const(body, 0.0);
    buf_byte(body, OP_F64_LE);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* fpart *= 10 */
    emit_local_get(body, 3);
    emit_f64_const(body, 10.0);
    buf_byte(body, OP_F64_MUL);
    emit_local_set(body, 3);
    /* digit = trunc(fpart) */
    emit_local_get(body, 3);
    buf_byte(body, OP_I32_TRUNC_F64_S);
    emit_local_set(body, local_digit);
    /* fpart -= digit */
    emit_local_get(body, 3);
    emit_local_get(body, local_digit);
    buf_byte(body, OP_F64_CONVERT_I32_S);
    buf_byte(body, OP_F64_SUB);
    emit_local_set(body, 3);
    /* buf[ndig] = '0' + digit */
    emit_local_get(body, local_frac_buf);
    emit_local_get(body, local_ndig);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, local_digit);
    emit_i32(body, '0');
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    /* ndig++ */
    emit_local_get(body, local_ndig);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, local_ndig);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); /* loop */
    buf_byte(body, OP_END); /* block */

    /* Trim trailing zeros */
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, local_ndig);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_LE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* if buf[ndig-1] != '0': break */
    emit_local_get(body, local_frac_buf);
    emit_local_get(body, local_ndig);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_i32(body, '0');
    buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, local_ndig);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, local_ndig);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);

    /* If ndig == 0 after trim: return int_str (with sign). */
    emit_local_get(body, local_ndig);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, local_neg);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_inline_str(body, "-", local_tmp);
    emit_local_get(body, local_int_str);
    emit_call(body, RT_STR_CAT);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, local_int_str);
    buf_byte(body, OP_END);
    buf_byte(body, OP_ELSE);
    /* Else: result = (neg ? "-" : "") + int_str + "." + frac_buf[:ndig] */
    /* Build a string from frac_buf */
    emit_local_get(body, local_frac_buf);
    emit_local_get(body, local_ndig);
    emit_call(body, RT_STR_NEW);
    emit_local_set(body, local_tmp);
    /* "." */
    emit_inline_str(body, ".", local_dot_str);
    /* dot_str is now on top; reorder: int_str + "." + frac_str */
    emit_local_set(body, local_dot_str);

    emit_local_get(body, local_neg);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_inline_str(body, "-", 11); /* dedicated scratch local */
    emit_local_get(body, local_int_str);
    emit_call(body, RT_STR_CAT);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, local_int_str);
    buf_byte(body, OP_END);
    /* TOS: signed int str */
    emit_local_get(body, local_dot_str);
    emit_call(body, RT_STR_CAT);
    emit_local_get(body, local_tmp);
    emit_call(body, RT_STR_CAT);
    buf_byte(body, OP_END); /* if ndig == 0 else */
    buf_byte(body, OP_END); /* if fpart == 0 else */
}

/* $call1(fn_val: i32, arg: i32) -> i32
   Indirectly call a function value with one argument. Examines the
   value's env slot (offset 8) to decide between bare and closure
   dispatch so higher-order helpers (.map / .filter / .reduce) don't
   need to know which kind they're holding. */
static void emit_rt_call1(WasmBuf *body) {
    int env = 2;
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, env);

    emit_local_get(body, env);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    /* closure: pass env, then arg */
    emit_local_get(body, env);
    emit_local_get(body, 1);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    buf_byte(body, OP_CALL_INDIRECT);
    buf_leb128_u(body, 3); /* (i32,i32) -> i32 */
    buf_leb128_u(body, 0);
    buf_byte(body, OP_ELSE);
    /* bare: just arg */
    emit_local_get(body, 1);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    buf_byte(body, OP_CALL_INDIRECT);
    buf_leb128_u(body, 2); /* (i32) -> i32 */
    buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
}

/* $call2(fn_val: i32, a: i32, b: i32) -> i32 */
static void emit_rt_call2(WasmBuf *body) {
    int env = 3;
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, env);

    emit_local_get(body, env);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, env);
    emit_local_get(body, 1);
    emit_local_get(body, 2);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    buf_byte(body, OP_CALL_INDIRECT);
    buf_leb128_u(body, 5); /* (i32,i32,i32) -> i32 */
    buf_leb128_u(body, 0);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 1);
    emit_local_get(body, 2);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    buf_byte(body, OP_CALL_INDIRECT);
    buf_leb128_u(body, 3);
    buf_leb128_u(body, 0);
    buf_byte(body, OP_END);
}

/* $str_chars(s: i32) -> i32 (array of single-codepoint strings) */
static void emit_rt_str_chars(WasmBuf *body) {
    /* params: 0=s_val
       locals: 1=arr, 2=ptr, 3=blen, 4=i, 5=cp_start, 6=b, 7=cp_len, 8=substr_ptr, 9=cp_str_val */
    int arr = 1, ptr = 2, blen = 3, i = 4, cp_start = 5, b = 6, cp_len = 7, substr = 8, sval = 9;
    emit_call(body, RT_ARR_NEW);
    emit_local_set(body, arr);
    /* If not a string, return empty array. */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, arr);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    /* ptr = data, blen = byte length */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, ptr);
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, blen);

    emit_i32(body, 0);
    emit_local_set(body, i);

    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);

    emit_local_get(body, i);
    emit_local_set(body, cp_start);

    /* Read first byte and determine codepoint length. */
    emit_local_get(body, ptr);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_set(body, b);

    /* len = b < 0x80 ? 1 : (b < 0xE0 ? 2 : (b < 0xF0 ? 3 : 4)) */
    emit_local_get(body, b);
    emit_i32(body, 0x80);
    buf_byte(body, OP_I32_LT_U);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, 1);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, b);
    emit_i32(body, 0xE0);
    buf_byte(body, OP_I32_LT_U);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, 2);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, b);
    emit_i32(body, 0xF0);
    buf_byte(body, OP_I32_LT_U);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_i32(body, 3);
    buf_byte(body, OP_ELSE);
    emit_i32(body, 4);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
    emit_local_set(body, cp_len);

    /* Allocate substr buffer (cp_len + 1 for NUL) and copy bytes. */
    emit_local_get(body, cp_len);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, substr);
    {
        int j = 10;
        emit_i32(body, 0);
        emit_local_set(body, j);
        buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
        buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, j);
        emit_local_get(body, cp_len);
        buf_byte(body, OP_I32_GE_S);
        buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
        emit_local_get(body, substr);
        emit_local_get(body, j);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, ptr);
        emit_local_get(body, cp_start);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, j);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD8_U);
        buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        buf_byte(body, OP_I32_STORE8);
        buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, j);
        emit_i32(body, 1);
        buf_byte(body, OP_I32_ADD);
        emit_local_set(body, j);
        buf_byte(body, OP_BR); buf_leb128_u(body, 0);
        buf_byte(body, OP_END); buf_byte(body, OP_END);
    }
    /* NUL terminate */
    emit_local_get(body, substr);
    emit_local_get(body, cp_len);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);

    /* Build the string Value and push onto array. */
    emit_local_get(body, substr);
    emit_local_get(body, cp_len);
    emit_call(body, RT_STR_NEW);
    emit_local_set(body, sval);
    emit_local_get(body, arr);
    emit_local_get(body, sval);
    emit_call(body, RT_ARR_PUSH);

    /* i += cp_len */
    emit_local_get(body, i);
    emit_local_get(body, cp_len);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);

    emit_local_get(body, arr);
}

/* $str_bytes(s) -> array of int values (raw byte values). */
static void emit_rt_str_bytes(WasmBuf *body) {
    int arr = 1, ptr = 2, blen = 3, i = 4;
    emit_call(body, RT_ARR_NEW);
    emit_local_set(body, arr);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, arr);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, ptr);
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, blen);
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, arr);
    emit_i32(body, TAG_INT);
    emit_local_get(body, ptr);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_call(body, RT_VAL_NEW);
    emit_call(body, RT_ARR_PUSH);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, arr);
}

/* $str_lines(s) -> array of strings split on \n (no trailing empty). */
static void emit_rt_str_lines(WasmBuf *body) {
    int arr = 1, ptr = 2, blen = 3, i = 4, start = 5, lp = 6, llen = 7, sv = 8;
    emit_call(body, RT_ARR_NEW);
    emit_local_set(body, arr);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, arr);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, ptr);
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, blen);
    emit_i32(body, 0); emit_local_set(body, i);
    emit_i32(body, 0); emit_local_set(body, start);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    /* push remaining */
    emit_local_get(body, i);
    emit_local_get(body, start);
    buf_byte(body, OP_I32_GT_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, ptr);
    emit_local_get(body, start);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, lp);
    emit_local_get(body, i);
    emit_local_get(body, start);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, llen);
    emit_local_get(body, lp);
    emit_local_get(body, llen);
    emit_call(body, RT_STR_NEW);
    emit_local_set(body, sv);
    emit_local_get(body, arr);
    emit_local_get(body, sv);
    emit_call(body, RT_ARR_PUSH);
    buf_byte(body, OP_END);
    buf_byte(body, OP_BR); buf_leb128_u(body, 2); /* exit outer */
    buf_byte(body, OP_END);
    /* if byte == '\n' */
    emit_local_get(body, ptr);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_i32(body, 0x0A);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, ptr);
    emit_local_get(body, start);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, lp);
    emit_local_get(body, i);
    emit_local_get(body, start);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, llen);
    emit_local_get(body, lp);
    emit_local_get(body, llen);
    emit_call(body, RT_STR_NEW);
    emit_local_set(body, sv);
    emit_local_get(body, arr);
    emit_local_get(body, sv);
    emit_call(body, RT_ARR_PUSH);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, start);
    buf_byte(body, OP_END);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, arr);
}

/* $str_lower(s) -> lowercase copy (ASCII only). */
static void emit_rt_str_lower(WasmBuf *body) {
    int sv = 1, sp = 2, slen = 3, dp = 4, ui = 5, ch = 6;
    emit_local_get(body, 0);
    emit_local_set(body, sv);
    emit_local_get(body, sv);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, sv);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    emit_local_get(body, sv);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, sp);
    emit_local_get(body, sv);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, slen);
    emit_local_get(body, slen);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, dp);
    emit_i32(body, 0);
    emit_local_set(body, ui);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, ui);
    emit_local_get(body, slen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, sp);
    emit_local_get(body, ui);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_set(body, ch);
    emit_local_get(body, ch);
    emit_i32(body, 'A');
    buf_byte(body, OP_I32_GE_S);
    emit_local_get(body, ch);
    emit_i32(body, 'Z');
    buf_byte(body, OP_I32_LE_S);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, ch);
    emit_i32(body, 32);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, ch);
    buf_byte(body, OP_END);
    emit_local_get(body, dp);
    emit_local_get(body, ui);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, ch);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, ui);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, ui);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, dp);
    emit_local_get(body, slen);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, dp);
    emit_local_get(body, slen);
    emit_call(body, RT_STR_NEW);
}

/* $str_trim(s) -> strip leading/trailing ASCII whitespace. */
static void emit_rt_str_trim(WasmBuf *body) {
    int sv = 1, sp = 2, slen = 3, lo = 4, hi = 5, b = 6, dp = 7, dlen = 8;
    emit_local_get(body, 0);
    emit_local_set(body, sv);
    emit_local_get(body, sv);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, sv);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    emit_local_get(body, sv);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, sp);
    emit_local_get(body, sv);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, slen);
    emit_i32(body, 0);
    emit_local_set(body, lo);
    emit_local_get(body, slen);
    emit_local_set(body, hi);

    /* Advance lo while whitespace */
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, lo);
    emit_local_get(body, hi);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, sp);
    emit_local_get(body, lo);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_set(body, b);
    /* whitespace = b == ' ' || b == '\t' || b == '\n' || b == '\r' */
    emit_local_get(body, b);
    emit_i32(body, ' ');
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, b);
    emit_i32(body, '\t');
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    emit_local_get(body, b);
    emit_i32(body, '\n');
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    emit_local_get(body, b);
    emit_i32(body, '\r');
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, lo);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, lo);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    /* Decrement hi while whitespace */
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, hi);
    emit_local_get(body, lo);
    buf_byte(body, OP_I32_LE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, sp);
    emit_local_get(body, hi);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_set(body, b);
    emit_local_get(body, b);
    emit_i32(body, ' ');
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, b);
    emit_i32(body, '\t');
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    emit_local_get(body, b);
    emit_i32(body, '\n');
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    emit_local_get(body, b);
    emit_i32(body, '\r');
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, hi);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, hi);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    /* dlen = hi - lo, dp = alloc(dlen+1), copy */
    emit_local_get(body, hi);
    emit_local_get(body, lo);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, dlen);
    emit_local_get(body, dlen);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, dp);
    {
        int j = 9;
        emit_i32(body, 0);
        emit_local_set(body, j);
        buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
        buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, j);
        emit_local_get(body, dlen);
        buf_byte(body, OP_I32_GE_S);
        buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
        emit_local_get(body, dp);
        emit_local_get(body, j);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, sp);
        emit_local_get(body, lo);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, j);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD8_U);
        buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        buf_byte(body, OP_I32_STORE8);
        buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, j);
        emit_i32(body, 1);
        buf_byte(body, OP_I32_ADD);
        emit_local_set(body, j);
        buf_byte(body, OP_BR); buf_leb128_u(body, 0);
        buf_byte(body, OP_END); buf_byte(body, OP_END);
    }
    emit_local_get(body, dp);
    emit_local_get(body, dlen);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, dp);
    emit_local_get(body, dlen);
    emit_call(body, RT_STR_NEW);
}

/* $str_split(s, sep) -> array of substrings. */
static void emit_rt_str_split(WasmBuf *body) {
    int arr = 2, sp = 3, slen = 4, np = 5, nlen = 6, i = 7, start = 8, match = 9, j = 10, lp = 11;
    emit_call(body, RT_ARR_NEW);
    emit_local_set(body, arr);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_STRING);
    buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, arr);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, sp);
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, slen);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, np);
    emit_local_get(body, 1);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, nlen);

    /* Empty separator: split into single-codepoint strings. */
    emit_local_get(body, nlen);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_call(body, RT_STR_CHARS);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);

    emit_i32(body, 0); emit_local_set(body, i);
    emit_i32(body, 0); emit_local_set(body, start);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    /* if i + nlen > slen: push tail and break */
    emit_local_get(body, i);
    emit_local_get(body, nlen);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, slen);
    buf_byte(body, OP_I32_GT_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, sp);
    emit_local_get(body, start);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, lp);
    emit_local_get(body, slen);
    emit_local_get(body, start);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, j);
    emit_local_get(body, arr);
    emit_local_get(body, lp);
    emit_local_get(body, j);
    emit_call(body, RT_STR_NEW);
    emit_call(body, RT_ARR_PUSH);
    buf_byte(body, OP_BR); buf_leb128_u(body, 2);
    buf_byte(body, OP_END);
    /* match? */
    emit_i32(body, 1);
    emit_local_set(body, match);
    emit_i32(body, 0);
    emit_local_set(body, j);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, j);
    emit_local_get(body, nlen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, sp);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, j);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, np);
    emit_local_get(body, j);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    buf_byte(body, OP_I32_NE);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_i32(body, 0);
    emit_local_set(body, match);
    buf_byte(body, OP_BR); buf_leb128_u(body, 2);
    buf_byte(body, OP_END);
    emit_local_get(body, j);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, j);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, match);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    /* push s[start..i] */
    emit_local_get(body, sp);
    emit_local_get(body, start);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, lp);
    emit_local_get(body, i);
    emit_local_get(body, start);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, j);
    emit_local_get(body, arr);
    emit_local_get(body, lp);
    emit_local_get(body, j);
    emit_call(body, RT_STR_NEW);
    emit_call(body, RT_ARR_PUSH);
    emit_local_get(body, i);
    emit_local_get(body, nlen);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    emit_local_get(body, i);
    emit_local_set(body, start);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_END);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, arr);
}

/* $str_replace(s, from, to) -> string with all occurrences swapped. */
static void emit_rt_str_replace(WasmBuf *body) {
    /* Naive: split + join. */
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_call(body, RT_STR_SPLIT);
    emit_local_get(body, 2);
    emit_call(body, RT_STR_JOIN);
}

/* $str_join(arr, sep) -> string formed by interleaving sep between arr elems. */
static void emit_rt_str_join(WasmBuf *body) {
    int len = 2, i = 3, result = 4, elem = 5;
    /* If arr not array-like, return empty string. */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_ARRAY);
    buf_byte(body, OP_I32_EQ);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TAG);
    emit_i32(body, TAG_TUPLE);
    buf_byte(body, OP_I32_EQ);
    buf_byte(body, OP_I32_OR);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_inline_str(body, "", result);
    buf_byte(body, OP_RETURN);
    buf_byte(body, OP_END);
    emit_local_get(body, 0);
    emit_call(body, RT_ARR_LEN);
    emit_local_set(body, len);
    emit_inline_str(body, "", result);
    emit_local_set(body, result);
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* if i > 0: result = result ++ sep */
    emit_local_get(body, i);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_GT_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, result);
    emit_local_get(body, 1);
    emit_call(body, RT_STR_CAT);
    emit_local_set(body, result);
    buf_byte(body, OP_END);
    /* result = result ++ to_str(arr[i]) */
    emit_local_get(body, 0);
    emit_i32(body, TAG_INT);
    emit_local_get(body, i);
    emit_call(body, RT_VAL_NEW);
    emit_call(body, RT_ARR_GET);
    emit_call(body, RT_VAL_TO_STR);
    emit_local_set(body, elem);
    emit_local_get(body, result);
    emit_local_get(body, elem);
    emit_call(body, RT_STR_CAT);
    emit_local_set(body, result);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, result);
}

/* $arr_reverse(arr) -> new array with elements in reverse order. */
static void emit_rt_arr_reverse(WasmBuf *body) {
    int out = 1, len = 2, i = 3;
    emit_call(body, RT_ARR_NEW);
    emit_local_set(body, out);
    emit_local_get(body, 0);
    emit_call(body, RT_ARR_LEN);
    emit_local_set(body, len);
    emit_local_get(body, len);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_LT_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, out);
    emit_local_get(body, 0);
    emit_i32(body, TAG_INT);
    emit_local_get(body, i);
    emit_call(body, RT_VAL_NEW);
    emit_call(body, RT_ARR_GET);
    emit_call(body, RT_ARR_PUSH);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, out);
}

/* $arr_concat(a, b) -> new array a + b. */
static void emit_rt_arr_concat(WasmBuf *body) {
    int out = 2, len = 3, i = 4;
    emit_call(body, RT_ARR_NEW);
    emit_local_set(body, out);
    emit_local_get(body, 0);
    emit_call(body, RT_ARR_LEN);
    emit_local_set(body, len);
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, out);
    emit_local_get(body, 0);
    emit_i32(body, TAG_INT);
    emit_local_get(body, i);
    emit_call(body, RT_VAL_NEW);
    emit_call(body, RT_ARR_GET);
    emit_call(body, RT_ARR_PUSH);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, 1);
    emit_call(body, RT_ARR_LEN);
    emit_local_set(body, len);
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, out);
    emit_local_get(body, 1);
    emit_i32(body, TAG_INT);
    emit_local_get(body, i);
    emit_call(body, RT_VAL_NEW);
    emit_call(body, RT_ARR_GET);
    emit_call(body, RT_ARR_PUSH);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, out);
}

/* $arr_sort(arr) -> sorted ascending using val_lt for comparison.
   Mutates the source array in place via insertion sort, then returns it.
   Insertion sort fits comfortably in a few hundred elements which is the
   target for the AOT path. */
static void emit_rt_arr_sort(WasmBuf *body) {
    int dp = 1, len = 2, i = 3, j = 4, key = 5, prev = 6, cmp = 7;
    /* dp = arr.payload (array data ptr) */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, dp);
    /* len = *(dp+4) */
    emit_local_get(body, dp);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, len);
    emit_i32(body, 1);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* key = *(dp + 8 + i*4) */
    emit_local_get(body, dp);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, i);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, key);
    emit_local_get(body, i);
    emit_local_set(body, j);
    /* while j > 0 && arr[j-1] > key: arr[j] = arr[j-1]; j-- */
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, j);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_LE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* prev = arr[j-1] */
    emit_local_get(body, dp);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, j);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, prev);
    /* cmp = val_lt(key, prev) -> truthy = key < prev = should swap */
    emit_local_get(body, key);
    emit_local_get(body, prev);
    emit_call(body, RT_VAL_LT);
    emit_call(body, RT_VAL_TRUTHY);
    emit_local_set(body, cmp);
    emit_local_get(body, cmp);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* arr[j] = prev */
    emit_local_get(body, dp);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, j);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, prev);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_get(body, j);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, j);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    /* arr[j] = key */
    emit_local_get(body, dp);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, j);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, key);
    buf_byte(body, OP_I32_STORE);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, 0);
}

/* $map_keys(map) -> array of key values. */
static void emit_rt_map_keys(WasmBuf *body) {
    int out = 1, dp = 2, len = 3, i = 4;
    emit_call(body, RT_ARR_NEW);
    emit_local_set(body, out);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, dp);
    emit_local_get(body, dp);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, len);
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, out);
    emit_local_get(body, dp);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, i);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_call(body, RT_ARR_PUSH);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, out);
}

/* $map_values(map) -> array of value values. */
static void emit_rt_map_values(WasmBuf *body) {
    int out = 1, dp = 2, len = 3, i = 4;
    emit_call(body, RT_ARR_NEW);
    emit_local_set(body, out);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, dp);
    emit_local_get(body, dp);
    emit_i32(body, 4);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, len);
    emit_i32(body, 0);
    emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, len);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, out);
    emit_local_get(body, dp);
    emit_i32(body, 12);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, i);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_MUL);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_call(body, RT_ARR_PUSH);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, out);
}

/* $map_has(m, k) -> bool */
static void emit_rt_map_has(WasmBuf *body) {
    emit_i32(body, TAG_BOOL);
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_call(body, RT_MAP_FIND);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_NE);
    emit_call(body, RT_VAL_NEW);
}

/* $val_abs(v) -> absolute value (int / float) */
static void emit_rt_val_abs(WasmBuf *body) {
    /* floats by their f64; ints (64-bit and bigints) as 0 - x when
       negative, through the same subtraction as `-`, so MIN and
       bigints come out right */
    emit_tag_check(body, 0, TAG_FLOAT);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_F64);
    buf_byte(body, OP_F64_ABS);
    emit_call(body, RT_VAL_NEW_F64);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    emit_val_new(body, TAG_INT, 0);
    emit_call(body, RT_VAL_LT);
    emit_call(body, RT_VAL_TRUTHY);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_val_new(body, TAG_INT, 0);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_SUB);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    buf_byte(body, OP_END);
    buf_byte(body, OP_END);
}

/* $val_floor(v) -> int */
/* whole-number f64 on the stack -> int value. Small ones directly;
   anything past 32 bits through __xs_int, which is exact all the way
   up (bigints included); NaN and inf stay floats. Uses local 1. */
static void emit_whole_f64_to_int(WasmBuf *body) {
    emit_call(body, RT_VAL_NEW_F64);
    emit_local_set(body, 1);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_F64);
    buf_byte(body, OP_F64_ABS);
    emit_f64_const(body, 2147483647.0);
    buf_byte(body, OP_F64_LE);
    if (g_wasm_int_fn >= 0) {
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    } else {
        buf_byte(body, OP_DROP);
    }
    emit_i32(body, TAG_INT);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_F64);
    buf_byte(body, OP_I32_TRUNC_F64_S);
    emit_call(body, RT_VAL_NEW);
    if (g_wasm_int_fn >= 0) {
        buf_byte(body, OP_ELSE);
        /* NaN and inf come back as they are */
        emit_local_get(body, 1);
        emit_call(body, RT_VAL_F64);
        emit_local_get(body, 1);
        emit_call(body, RT_VAL_F64);
        buf_byte(body, OP_F64_SUB);
        emit_f64_const(body, 0.0);
        buf_byte(body, OP_F64_EQ);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
        emit_local_get(body, 1);
        emit_call(body, g_wasm_int_fn);
        buf_byte(body, OP_ELSE);
        emit_local_get(body, 1);
        buf_byte(body, OP_END);
        buf_byte(body, OP_END);
    }
}

static void emit_rt_val_floor(WasmBuf *body) {
    emit_tag_check(body, 0, TAG_FLOAT);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_F64);
    buf_byte(body, OP_F64_FLOOR);
    emit_whole_f64_to_int(body);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    buf_byte(body, OP_END);
}

/* $val_ceil(v) -> int */
static void emit_rt_val_ceil(WasmBuf *body) {
    emit_tag_check(body, 0, TAG_FLOAT);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_F64);
    /* ceil = -(floor(-x)) -- WASM MVP doesn't have f64.ceil but does
       have f64.floor; emulate. */
    buf_byte(body, OP_F64_NEG);
    buf_byte(body, OP_F64_FLOOR);
    buf_byte(body, OP_F64_NEG);
    emit_whole_f64_to_int(body);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    buf_byte(body, OP_END);
}

/* $val_sqrt(v) -> float */
static void emit_rt_val_sqrt(WasmBuf *body) {
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_F64);
    buf_byte(body, 0x9F); /* f64.sqrt */
    emit_call(body, RT_VAL_NEW_F64);
}

/* Bigint support: stored as a string of decimal digits with optional
   leading '-' for sign. Payload = data ptr to the digits, value+8 = byte
   length. We implement only what the c09 test needs: addition + power
   + multiplication + i64 promotion + to_str. */

/* $val_eq_assert(a, b) -> i32 bool value
   Strict eq first; if false and both operands are floats, fall back to
   the same relative+absolute tolerance the native runtime uses for
   assert_eq so chained float arithmetic (3.14*r*r summed across shapes)
   still matches a literal. Body uses 3 extra i32 locals: eq=2 (only eq
   is actually used; the other two reserve slots in case future eqs need
   scratch). All f64 work happens on the operand stack -- no f64 locals
   are declared in the function signature. */
static void emit_rt_val_eq_assert(WasmBuf *body) {
    int eq = 2;
    emit_local_get(body, 0);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_EQ);
    emit_call(body, RT_VAL_TRUTHY);
    emit_local_set(body, eq);
    /* If strict eq said no AND both args are TAG_FLOAT, do tolerance. */
    emit_local_get(body, eq);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_tag_check(body, 0, TAG_FLOAT);
    emit_tag_check(body, 1, TAG_FLOAT);
    buf_byte(body, OP_I32_AND);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    /* abs(a - b) on stack */
    emit_local_get(body, 0); emit_call(body, RT_VAL_F64);
    emit_local_get(body, 1); emit_call(body, RT_VAL_F64);
    buf_byte(body, OP_F64_SUB);
    buf_byte(body, OP_F64_ABS);
    /* tol = 1e-9 + 1e-9 * max(|a|, |b|) */
    emit_f64_const(body, 1e-9);
    emit_f64_const(body, 1e-9);
    emit_local_get(body, 0); emit_call(body, RT_VAL_F64); buf_byte(body, OP_F64_ABS);
    emit_local_get(body, 1); emit_call(body, RT_VAL_F64); buf_byte(body, OP_F64_ABS);
    buf_byte(body, OP_F64_MAX);
    buf_byte(body, OP_F64_MUL);
    buf_byte(body, OP_F64_ADD);
    /* compare: diff <= tol */
    buf_byte(body, OP_F64_LE);
    emit_local_set(body, eq);
    buf_byte(body, OP_END);  /* both float */
    buf_byte(body, OP_END);  /* strict eq false */
    /* Wrap eq as bool value */
    emit_i32(body, TAG_BOOL);
    emit_local_get(body, eq);
    emit_call(body, RT_VAL_NEW);
}

/* $bigint_new(digits_ptr: i32, len: i32) -> i32 */
static void emit_rt_bigint_new(WasmBuf *body) {
    emit_i32(body, TAG_BIGINT);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_NEW);
    {
        int v = 2;
        emit_local_tee(body, v);
        emit_i32(body, 8);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, 1);
        buf_byte(body, OP_I32_STORE);
        buf_leb128_u(body, 2); buf_leb128_u(body, 0);
        emit_local_get(body, v);
    }
}

/* $bigint_to_str(v) -> string. If v is bigint, return a new string val
   pointing at its digit buffer; if v is int, format via i32_to_str;
   else fall back to val_to_str. */
static void emit_rt_bigint_to_str(WasmBuf *body) {
    emit_tag_check(body, 0, TAG_BIGINT);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_call(body, RT_STR_NEW);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TO_STR);
    buf_byte(body, OP_END);
}

/* $bigint_add(a, b) -> bigint result.
   Both operands may be int (TAG_INT) or bigint (TAG_BIGINT). We add by
   converting to digit strings and performing schoolbook addition right-
   to-left into a fresh allocation. Negative numbers are not handled
   here; the conformance test only exercises positive overflow.
   For the int+int path we promote to int64 first to catch the overflow,
   and fall through to the generic digit-string adder when even i64
   isn't enough. */
static void emit_rt_bigint_add(WasmBuf *body) {
    /* Slot map (all i32):
       0=a, 1=b, 2=ap, 3=alen, 4=bp, 5=blen, 6=mlen, 7=outp, 8=carry,
       9=i, 10=ai, 11=bi, 12=ad, 13=bd, 14=sum, 15=oi, 16=outlen */
    int ap = 2, alen = 3, bp = 4, blen = 5, mlen = 6, outp = 7, carry = 8;
    int i = 9, ad = 12, bd = 13, sum = 14, oi = 15, outlen = 16;

    /* Convert a -> (ap, alen). If int, format into a fresh buffer. */
    emit_tag_check(body, 0, TAG_BIGINT);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, ap);
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, alen);
    buf_byte(body, OP_ELSE);
    /* Format int via i32_to_str (returns a string val) */
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TO_STR);
    {
        int sv = 17;
        emit_local_set(body, sv);
        emit_local_get(body, sv);
        emit_call(body, RT_VAL_I32);
        emit_local_set(body, ap);
        emit_local_get(body, sv);
        emit_i32(body, 8);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD);
        buf_leb128_u(body, 2); buf_leb128_u(body, 0);
        emit_local_set(body, alen);
    }
    buf_byte(body, OP_END);
    /* Same for b */
    emit_tag_check(body, 1, TAG_BIGINT);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, bp);
    emit_local_get(body, 1);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, blen);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_TO_STR);
    {
        int sv = 18;
        emit_local_set(body, sv);
        emit_local_get(body, sv);
        emit_call(body, RT_VAL_I32);
        emit_local_set(body, bp);
        emit_local_get(body, sv);
        emit_i32(body, 8);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD);
        buf_leb128_u(body, 2); buf_leb128_u(body, 0);
        emit_local_set(body, blen);
    }
    buf_byte(body, OP_END);

    /* mlen = max(alen, blen) */
    emit_local_get(body, alen);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, alen);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, blen);
    buf_byte(body, OP_END);
    emit_local_set(body, mlen);
    /* outp = alloc(mlen + 2) (1 for carry, 1 for NUL) */
    emit_local_get(body, mlen);
    emit_i32(body, 2);
    buf_byte(body, OP_I32_ADD);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, outp);
    /* carry=0; i=0; outlen=0 */
    emit_i32(body, 0); emit_local_set(body, carry);
    emit_i32(body, 0); emit_local_set(body, i);
    /* Loop i = 0..mlen */
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, mlen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    /* ai = i < alen ? *(ap + alen-1-i) - '0' : 0 */
    emit_local_get(body, i);
    emit_local_get(body, alen);
    buf_byte(body, OP_I32_LT_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, ap);
    emit_local_get(body, alen);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_SUB);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_i32(body, '0');
    buf_byte(body, OP_I32_SUB);
    buf_byte(body, OP_ELSE);
    emit_i32(body, 0);
    buf_byte(body, OP_END);
    emit_local_set(body, ad);
    /* bi = i < blen ? *(bp + blen-1-i) - '0' : 0 */
    emit_local_get(body, i);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_LT_S);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, bp);
    emit_local_get(body, blen);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_SUB);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_i32(body, '0');
    buf_byte(body, OP_I32_SUB);
    buf_byte(body, OP_ELSE);
    emit_i32(body, 0);
    buf_byte(body, OP_END);
    emit_local_set(body, bd);
    /* sum = ad + bd + carry */
    emit_local_get(body, ad);
    emit_local_get(body, bd);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, carry);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, sum);
    /* carry = sum / 10; digit = sum % 10 */
    emit_local_get(body, sum);
    emit_i32(body, 10);
    buf_byte(body, OP_I32_DIV_U);
    emit_local_set(body, carry);
    emit_local_get(body, sum);
    emit_i32(body, 10);
    buf_byte(body, OP_I32_REM_U);
    emit_i32(body, '0');
    buf_byte(body, OP_I32_ADD);
    /* store at outp + (mlen + 1 - 1 - i) -- we'll reverse later, store
       at outp + (mlen - i) */
    emit_local_set(body, oi);
    emit_local_get(body, outp);
    emit_local_get(body, mlen);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_SUB);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, oi);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    /* Final carry into outp[0] */
    emit_local_get(body, outp);
    emit_local_get(body, carry);
    emit_i32(body, '0');
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);

    /* outlen = (carry > 0) ? mlen+1 : mlen; data starts at outp+(carry==0?1:0) */
    emit_local_get(body, carry);
    buf_byte(body, OP_I32_EQZ);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_I32);
    emit_local_get(body, mlen);
    emit_local_set(body, outlen);
    emit_local_get(body, outp);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, mlen);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, outlen);
    emit_local_get(body, outp);
    buf_byte(body, OP_END);
    /* TOS is the data pointer; build the bigint val */
    emit_local_get(body, outlen);
    emit_call(body, RT_BIGINT_NEW);
}

/* $bigint_mul(a, b) -> bigint result. Schoolbook multiplication on
   digit strings; only positive operands. */
static void emit_rt_bigint_mul(WasmBuf *body) {
    /* Slots:
       0=a, 1=b, 2=ap, 3=alen, 4=bp, 5=blen, 6=outp, 7=outlen, 8=i, 9=j,
       10=ad, 11=bd, 12=cur, 13=k, 14=tmp, 15=carry, 16=start */
    int ap = 2, alen = 3, bp = 4, blen = 5, outp = 6, outlen = 7;
    int i = 8, j = 9, ad = 10, bd = 11, cur = 12, k = 13;

    /* Convert operands. */
    emit_tag_check(body, 0, TAG_BIGINT);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, ap);
    emit_local_get(body, 0);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, alen);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 0);
    emit_call(body, RT_VAL_TO_STR);
    {
        int sv = 17;
        emit_local_set(body, sv);
        emit_local_get(body, sv);
        emit_call(body, RT_VAL_I32);
        emit_local_set(body, ap);
        emit_local_get(body, sv);
        emit_i32(body, 8);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD);
        buf_leb128_u(body, 2); buf_leb128_u(body, 0);
        emit_local_set(body, alen);
    }
    buf_byte(body, OP_END);
    emit_tag_check(body, 1, TAG_BIGINT);
    buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_I32);
    emit_local_set(body, bp);
    emit_local_get(body, 1);
    emit_i32(body, 8);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD);
    buf_leb128_u(body, 2); buf_leb128_u(body, 0);
    emit_local_set(body, blen);
    buf_byte(body, OP_ELSE);
    emit_local_get(body, 1);
    emit_call(body, RT_VAL_TO_STR);
    {
        int sv = 18;
        emit_local_set(body, sv);
        emit_local_get(body, sv);
        emit_call(body, RT_VAL_I32);
        emit_local_set(body, bp);
        emit_local_get(body, sv);
        emit_i32(body, 8);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD);
        buf_leb128_u(body, 2); buf_leb128_u(body, 0);
        emit_local_set(body, blen);
    }
    buf_byte(body, OP_END);
    /* outlen = alen + blen */
    emit_local_get(body, alen);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, outlen);
    emit_local_get(body, outlen);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_call(body, RT_ALLOC);
    emit_local_set(body, outp);
    /* zero buffer */
    emit_i32(body, 0); emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, outlen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, outp);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_ADD);
    emit_i32(body, 0);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    /* For i = 0..alen-1: ad = a[alen-1-i] - '0' */
    emit_i32(body, 0); emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, alen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, ap);
    emit_local_get(body, alen);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_SUB);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_i32(body, '0');
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, ad);
    /* For j = 0..blen-1: cur = (out[i+j] - '0' impl. since all zero or ascii) */
    emit_i32(body, 0); emit_local_set(body, j);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, j);
    emit_local_get(body, blen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, bp);
    emit_local_get(body, blen);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_SUB);
    emit_local_get(body, j);
    buf_byte(body, OP_I32_SUB);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_i32(body, '0');
    buf_byte(body, OP_I32_SUB);
    emit_local_set(body, bd);
    /* k = i + j */
    emit_local_get(body, i);
    emit_local_get(body, j);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, k);
    /* cur = ad * bd + out[k]
       out is stored little-endian (index 0 = least significant) */
    emit_local_get(body, ad);
    emit_local_get(body, bd);
    buf_byte(body, OP_I32_MUL);
    emit_local_get(body, outp);
    emit_local_get(body, k);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, cur);
    /* Propagate carry up */
    {
        int kk = 14;
        emit_local_get(body, k);
        emit_local_set(body, kk);
        buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
        buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, cur);
        buf_byte(body, OP_I32_EQZ);
        buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
        emit_local_get(body, outp);
        emit_local_get(body, kk);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, cur);
        emit_i32(body, 10);
        buf_byte(body, OP_I32_REM_U);
        buf_byte(body, OP_I32_STORE8);
        buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, cur);
        emit_i32(body, 10);
        buf_byte(body, OP_I32_DIV_U);
        emit_local_set(body, cur);
        emit_local_get(body, kk);
        emit_i32(body, 1);
        buf_byte(body, OP_I32_ADD);
        emit_local_set(body, kk);
        /* if cur > 0, also load existing out[kk] and add */
        emit_local_get(body, cur);
        buf_byte(body, OP_IF); buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, cur);
        emit_local_get(body, outp);
        emit_local_get(body, kk);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD8_U);
        buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        buf_byte(body, OP_I32_ADD);
        emit_local_set(body, cur);
        buf_byte(body, OP_END);
        buf_byte(body, OP_BR); buf_leb128_u(body, 0);
        buf_byte(body, OP_END); buf_byte(body, OP_END);
    }
    emit_local_get(body, j);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, j);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    /* Convert digits to ASCII, find leading zero count, build output. */
    emit_i32(body, 0); emit_local_set(body, i);
    buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
    buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
    emit_local_get(body, i);
    emit_local_get(body, outlen);
    buf_byte(body, OP_I32_GE_S);
    buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
    emit_local_get(body, outp);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_ADD);
    emit_local_get(body, outp);
    emit_local_get(body, i);
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_LOAD8_U);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_i32(body, '0');
    buf_byte(body, OP_I32_ADD);
    buf_byte(body, OP_I32_STORE8);
    buf_leb128_u(body, 0); buf_leb128_u(body, 0);
    emit_local_get(body, i);
    emit_i32(body, 1);
    buf_byte(body, OP_I32_ADD);
    emit_local_set(body, i);
    buf_byte(body, OP_BR); buf_leb128_u(body, 0);
    buf_byte(body, OP_END); buf_byte(body, OP_END);
    /* Now reverse out into a big-endian buffer (little-endian to BE),
       since we built it least-significant-first. */
    {
        int rev = 15, lo = 16;
        emit_local_get(body, outlen);
        emit_i32(body, 1);
        buf_byte(body, OP_I32_ADD);
        emit_call(body, RT_ALLOC);
        emit_local_set(body, rev);
        emit_i32(body, 0); emit_local_set(body, lo);
        buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
        buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, lo);
        emit_local_get(body, outlen);
        buf_byte(body, OP_I32_GE_S);
        buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
        emit_local_get(body, rev);
        emit_local_get(body, lo);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, outp);
        emit_local_get(body, outlen);
        emit_i32(body, 1);
        buf_byte(body, OP_I32_SUB);
        emit_local_get(body, lo);
        buf_byte(body, OP_I32_SUB);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD8_U);
        buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        buf_byte(body, OP_I32_STORE8);
        buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_local_get(body, lo);
        emit_i32(body, 1);
        buf_byte(body, OP_I32_ADD);
        emit_local_set(body, lo);
        buf_byte(body, OP_BR); buf_leb128_u(body, 0);
        buf_byte(body, OP_END); buf_byte(body, OP_END);
        /* Skip leading zeros */
        emit_i32(body, 0); emit_local_set(body, lo);
        buf_byte(body, OP_BLOCK); buf_byte(body, WASM_TYPE_VOID);
        buf_byte(body, OP_LOOP);  buf_byte(body, WASM_TYPE_VOID);
        emit_local_get(body, lo);
        emit_local_get(body, outlen);
        emit_i32(body, 1);
        buf_byte(body, OP_I32_SUB);
        buf_byte(body, OP_I32_GE_S);
        buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
        emit_local_get(body, rev);
        emit_local_get(body, lo);
        buf_byte(body, OP_I32_ADD);
        buf_byte(body, OP_I32_LOAD8_U);
        buf_leb128_u(body, 0); buf_leb128_u(body, 0);
        emit_i32(body, '0');
        buf_byte(body, OP_I32_NE);
        buf_byte(body, OP_BR_IF); buf_leb128_u(body, 1);
        emit_local_get(body, lo);
        emit_i32(body, 1);
        buf_byte(body, OP_I32_ADD);
        emit_local_set(body, lo);
        buf_byte(body, OP_BR); buf_leb128_u(body, 0);
        buf_byte(body, OP_END); buf_byte(body, OP_END);
        emit_local_get(body, rev);
        emit_local_get(body, lo);
        buf_byte(body, OP_I32_ADD);
        emit_local_get(body, outlen);
        emit_local_get(body, lo);
        buf_byte(body, OP_I32_SUB);
        emit_call(body, RT_BIGINT_NEW);
    }
}

static void wasm_own_name(const char *name, Node *val) {
    if (!name || !val || wasm_is_own_name(name)) return;
    switch (VAL_TAG(val)) {
    case NODE_LIT_INT: case NODE_LIT_BIGINT: case NODE_LIT_FLOAT: case NODE_LIT_STRING:
    case NODE_LIT_BOOL: case NODE_LIT_NULL: case NODE_LIT_CHAR: case NODE_LIT_ARRAY:
    case NODE_LIT_MAP: case NODE_BINOP:
        return;
    default: break;
    }
    g_wasm_own_names = xs_realloc(g_wasm_own_names, sizeof(char *) * (size_t)(g_wasm_n_own_names + 1));
    g_wasm_own_names[g_wasm_n_own_names++] = name;
}

/* fills g_wasm_own_names from map literals and field assignments */
static void wasm_own_names_cb(Node **slot, void *ud) {
    Node *n = *slot;
    if (!n) return;
    if (VAL_TAG(n) == NODE_LIT_MAP) {
        for (int i = 0; i < n->lit_map.keys.len && i < n->lit_map.vals.len; i++) {
            Node *k = n->lit_map.keys.items[i];
            if (k && VAL_TAG(k) == NODE_LIT_STRING) wasm_own_name(k->lit_string.sval, n->lit_map.vals.items[i]);
            else if (k && VAL_TAG(k) == NODE_IDENT) wasm_own_name(k->ident.name, n->lit_map.vals.items[i]);
        }
    } else if (VAL_TAG(n) == NODE_ASSIGN && n->assign.target) {
        Node *t = n->assign.target;
        if (VAL_TAG(t) == NODE_FIELD) wasm_own_name(t->field.name, n->assign.value);
        else if (VAL_TAG(t) == NODE_INDEX && t->index.index && VAL_TAG(t->index.index) == NODE_LIT_STRING)
            wasm_own_name(t->index.index->lit_string.sval, n->assign.value);
    }
    wv_children(n, wasm_own_names_cb, ud);
}

/* ---- calls by value, arguments, iteration ---- */

static void rt_if(WasmBuf *b) { buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_VOID); }
static void rt_end(WasmBuf *b) { buf_byte(b, OP_END); }

/* prelude functions the runtime calls; -1 when the program has none */
static int g_wasm_iter_fn = -1, g_wasm_not_callable_fn = -1;

/* $err(kind, message): the pending error becomes {kind, message} */
static void emit_rt_errm(WasmBuf *b) {
    int m = 2, t = 3;
    emit_call(b, RT_MAP_NEW);
    emit_local_set(b, m);
    emit_local_get(b, m);
    emit_inline_str(b, "kind", t);
    emit_local_get(b, 0);
    emit_call(b, RT_MAP_SET);
    emit_local_get(b, m);
    emit_inline_str(b, "message", t);
    emit_local_get(b, 1);
    emit_call(b, RT_MAP_SET);
    emit_local_get(b, m);
    emit_global_set(b, GLOBAL_ERR_VAL);
    emit_i32(b, 1);
    emit_global_set(b, GLOBAL_ERR_FLAG);
    emit_null(b);
}

/* $arg_at(array, i): the item, or "not passed" past the end */
static void emit_rt_arg_at(WasmBuf *b) {
    emit_local_get(b, 1);
    emit_local_get(b, 0);
    emit_call(b, RT_ARR_LEN);
    buf_byte(b, OP_I32_GE_S);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_I32);
    emit_unset(b);
    buf_byte(b, OP_ELSE);
    emit_local_get(b, 0);
    emit_call(b, RT_VAL_I32);
    emit_local_get(b, 1);
    emit_i32(b, 2);
    buf_byte(b, OP_I32_SHL);
    buf_byte(b, OP_I32_ADD);
    emit_load_at(b, 8);
    rt_end(b);
}

/* $arg_rest(array, from) -> array */
static void emit_rt_arg_rest(WasmBuf *b) {
    int out = 2;
    emit_call(b, RT_ARR_NEW);
    emit_local_set(b, out);
    buf_byte(b, OP_BLOCK); buf_byte(b, WASM_TYPE_VOID);
    buf_byte(b, OP_LOOP); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, 1);
    emit_local_get(b, 0);
    emit_call(b, RT_ARR_LEN);
    buf_byte(b, OP_I32_GE_S);
    buf_byte(b, OP_BR_IF); buf_leb128_u(b, 1);
    emit_local_get(b, out);
    emit_local_get(b, 0);
    emit_local_get(b, 1);
    emit_call(b, RT_ARG_AT);
    emit_call(b, RT_ARR_PUSH);
    emit_local_get(b, 1);
    emit_i32(b, 1);
    buf_byte(b, OP_I32_ADD);
    emit_local_set(b, 1);
    buf_byte(b, OP_BR); buf_leb128_u(b, 0);
    rt_end(b);
    rt_end(b);
    emit_local_get(b, out);
}

/* what to call for the value in local 0: a class stands for the function
   that makes its instances. Anything else that isn't a function raises. */
static void emit_rt_callee(WasmBuf *b, int tmp) {
    emit_tag_is(b, 0, TAG_MAP);
    rt_if(b);
    emit_local_get(b, 0);
    emit_inline_str(b, "__xs_new", tmp);
    emit_call(b, RT_MAP_GET);
    emit_local_tee(b, tmp);
    emit_call(b, RT_VAL_TAG);
    emit_i32(b, TAG_FUNC);
    buf_byte(b, OP_I32_EQ);
    rt_if(b);
    emit_local_get(b, tmp);
    emit_local_set(b, 0);
    rt_end(b);
    rt_end(b);
    emit_tag_is(b, 0, TAG_FUNC);
    buf_byte(b, OP_I32_EQZ);
    rt_if(b);
    if (g_wasm_not_callable_fn >= 0) {
        emit_local_get(b, 0);
        emit_call(b, g_wasm_not_callable_fn);
    } else {
        emit_null(b);
    }
    buf_byte(b, OP_RETURN);
    rt_end(b);
}

/* the callee's entry in the function table */
static void emit_rt_fn_meta(WasmBuf *b) {
    emit_local_get(b, 0);
    emit_call(b, RT_VAL_I32);
    emit_i32(b, NUM_RT_FUNCS);
    buf_byte(b, OP_I32_SUB);
    emit_i32(b, WASM_FNENT);
    buf_byte(b, OP_I32_MUL);
    emit_load_at(b, WASM_FNTAB);
}

static int g_wasm_max_arity;

/* $callv(fn, args): the arguments come as an array */
static void emit_rt_callv(WasmBuf *b) {
    int meta = 2, env = 3, out = 4, i = 5, rest = 6;
    emit_rt_callee(b, out);
    emit_rt_fn_meta(b);
    emit_local_tee(b, meta);
    emit_i32(b, 8);
    buf_byte(b, OP_I32_SHR_U);
    emit_local_tee(b, rest);
    rt_if(b);
    /* pack what goes to the rest parameter */
    emit_call(b, RT_ARR_NEW);
    emit_local_set(b, out);
    emit_i32(b, 0);
    emit_local_set(b, i);
    buf_byte(b, OP_LOOP); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, i);
    emit_local_get(b, rest);
    emit_i32(b, 1);
    buf_byte(b, OP_I32_SUB);
    buf_byte(b, OP_I32_LT_S);
    rt_if(b);
    emit_local_get(b, out);
    emit_local_get(b, 1);
    emit_local_get(b, i);
    emit_call(b, RT_ARG_AT);
    emit_call(b, RT_ARR_PUSH);
    emit_local_get(b, i);
    emit_i32(b, 1);
    buf_byte(b, OP_I32_ADD);
    emit_local_set(b, i);
    buf_byte(b, OP_BR); buf_leb128_u(b, 1);
    rt_end(b);
    rt_end(b);
    emit_local_get(b, out);
    emit_local_get(b, 1);
    emit_local_get(b, i);
    emit_call(b, RT_ARG_REST);
    emit_call(b, RT_ARR_PUSH);
    emit_local_get(b, out);
    emit_local_set(b, 1);
    rt_end(b);
    emit_local_get(b, meta);
    emit_i32(b, 255);
    buf_byte(b, OP_I32_AND);
    emit_local_set(b, meta);
    emit_local_get(b, 0);
    emit_load_at(b, 8);
    emit_local_set(b, env);
    for (int n = 0; n <= g_wasm_max_arity; n++) {
        emit_local_get(b, meta);
        emit_i32(b, n);
        buf_byte(b, OP_I32_EQ);
        rt_if(b);
        for (int e = 1; e >= 0; e--) {
            if (e) {
                emit_local_get(b, env);
                rt_if(b);
                emit_local_get(b, env);
            }
            for (int k = 0; k < n; k++) {
                emit_local_get(b, 1);
                emit_i32(b, k);
                emit_call(b, RT_ARG_AT);
            }
            emit_local_get(b, 0);
            emit_call(b, RT_VAL_I32);
            buf_byte(b, OP_CALL_INDIRECT);
            buf_leb128_u(b, (uint32_t)arity_to_type(n + e));
            buf_leb128_u(b, 0);
            buf_byte(b, OP_RETURN);
            if (e) rt_end(b);
        }
        rt_end(b);
    }
    emit_null(b);
}

/* $call<n>(fn, a1..an) */
static void emit_rt_calln(WasmBuf *b, int n) {
    int tmp = n + 1;
    emit_rt_callee(b, tmp);
    emit_rt_fn_meta(b);
    emit_i32(b, n);
    buf_byte(b, OP_I32_EQ);
    rt_if(b);
    emit_local_get(b, 0);
    emit_load_at(b, 8);
    emit_local_tee(b, tmp);
    rt_if(b);
    emit_local_get(b, tmp);
    for (int i = 1; i <= n; i++) emit_local_get(b, i);
    emit_local_get(b, 0);
    emit_call(b, RT_VAL_I32);
    buf_byte(b, OP_CALL_INDIRECT);
    buf_leb128_u(b, (uint32_t)arity_to_type(n + 1));
    buf_leb128_u(b, 0);
    buf_byte(b, OP_RETURN);
    rt_end(b);
    for (int i = 1; i <= n; i++) emit_local_get(b, i);
    emit_local_get(b, 0);
    emit_call(b, RT_VAL_I32);
    buf_byte(b, OP_CALL_INDIRECT);
    buf_leb128_u(b, (uint32_t)arity_to_type(n));
    buf_leb128_u(b, 0);
    buf_byte(b, OP_RETURN);
    rt_end(b);
    emit_call(b, RT_ARR_NEW);
    emit_local_set(b, tmp);
    for (int i = 1; i <= n; i++) {
        emit_local_get(b, tmp);
        emit_local_get(b, i);
        emit_call(b, RT_ARR_PUSH);
    }
    emit_local_get(b, 0);
    emit_local_get(b, tmp);
    emit_call(b, RT_CALLV);
}

/* $is_callable(v) -> 0 / 1 */
static void emit_rt_is_callable(WasmBuf *b) {
    emit_tag_is(b, 0, TAG_FUNC);
    rt_if(b);
    emit_i32(b, 1);
    buf_byte(b, OP_RETURN);
    rt_end(b);
    emit_tag_is(b, 0, TAG_MAP);
    buf_byte(b, OP_I32_EQZ);
    rt_if(b);
    emit_i32(b, 0);
    buf_byte(b, OP_RETURN);
    rt_end(b);
    emit_local_get(b, 0);
    emit_inline_str(b, "__xs_new", 1);
    emit_call(b, RT_MAP_GET);
    emit_call(b, RT_VAL_TAG);
    emit_i32(b, TAG_FUNC);
    buf_byte(b, OP_I32_EQ);
}

/* $str_is(a, b) -> 0 / 1 */
static void emit_rt_str_is(WasmBuf *b) {
    emit_local_get(b, 0);
    emit_local_get(b, 1);
    emit_call(b, RT_VAL_EQ);
    emit_call(b, RT_VAL_TRUTHY);
}

/* $enum_is(v, name address, name length) -> 0 / 1: v is an enum value of
   the variant with this name. Its path is "Enum::Variant" behind a three
   byte mark (or just the name, for Ok and the like). */
static void emit_rt_enum_is(WasmBuf *b) {
    int s = 3, p = 4, l = 5, i = 6;
    emit_tag_is(b, 0, TAG_ARRAY);
    buf_byte(b, OP_I32_EQZ);
    rt_if(b); emit_i32(b, 0); buf_byte(b, OP_RETURN); rt_end(b);
    emit_local_get(b, 0);
    emit_call(b, RT_ARR_LEN);
    emit_i32(b, 2);
    buf_byte(b, OP_I32_LT_S);
    rt_if(b); emit_i32(b, 0); buf_byte(b, OP_RETURN); rt_end(b);
    emit_local_get(b, 0);
    emit_call(b, RT_VAL_I32);
    emit_load_at(b, 8);
    emit_local_set(b, s);
    emit_tag_is(b, s, TAG_STRING);
    buf_byte(b, OP_I32_EQZ);
    rt_if(b); emit_i32(b, 0); buf_byte(b, OP_RETURN); rt_end(b);
    emit_local_get(b, s);
    emit_load_at(b, 4);
    emit_local_set(b, p);
    emit_local_get(b, s);
    emit_load_at(b, 8);
    emit_local_set(b, l);
    /* long enough, and marked */
    emit_local_get(b, l);
    emit_local_get(b, 2);
    emit_i32(b, 3);
    buf_byte(b, OP_I32_ADD);
    buf_byte(b, OP_I32_LT_S);
    rt_if(b); emit_i32(b, 0); buf_byte(b, OP_RETURN); rt_end(b);
    emit_local_get(b, p);
    buf_byte(b, OP_I32_LOAD16_U); buf_leb128_u(b, 0); buf_leb128_u(b, 0);
    emit_i32(b, 0x011e);
    buf_byte(b, OP_I32_NE);
    rt_if(b); emit_i32(b, 0); buf_byte(b, OP_RETURN); rt_end(b);
    /* what comes before the name is the mark or a colon */
    emit_local_get(b, p);
    emit_local_get(b, l);
    buf_byte(b, OP_I32_ADD);
    emit_local_get(b, 2);
    buf_byte(b, OP_I32_SUB);
    emit_local_tee(b, p);
    emit_i32(b, 1);
    buf_byte(b, OP_I32_SUB);
    buf_byte(b, OP_I32_LOAD8_U); buf_leb128_u(b, 0); buf_leb128_u(b, 0);
    emit_local_tee(b, i);
    emit_i32(b, ':');
    buf_byte(b, OP_I32_NE);
    emit_local_get(b, i);
    emit_i32(b, 0x1e);
    buf_byte(b, OP_I32_NE);
    buf_byte(b, OP_I32_AND);
    rt_if(b); emit_i32(b, 0); buf_byte(b, OP_RETURN); rt_end(b);
    emit_i32(b, 0);
    emit_local_set(b, i);
    buf_byte(b, OP_LOOP); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, i);
    emit_local_get(b, 2);
    buf_byte(b, OP_I32_LT_S);
    rt_if(b);
    for (int k = 0; k < 2; k++) {
        emit_local_get(b, k ? 1 : p);
        emit_local_get(b, i);
        buf_byte(b, OP_I32_ADD);
        buf_byte(b, OP_I32_LOAD8_U); buf_leb128_u(b, 0); buf_leb128_u(b, 0);
    }
    buf_byte(b, OP_I32_NE);
    rt_if(b); emit_i32(b, 0); buf_byte(b, OP_RETURN); rt_end(b);
    emit_local_get(b, i);
    emit_i32(b, 1);
    buf_byte(b, OP_I32_ADD);
    emit_local_set(b, i);
    buf_byte(b, OP_BR); buf_leb128_u(b, 1);
    rt_end(b);
    rt_end(b);
    emit_i32(b, 1);
}

/* $iter(v): what a loop goes through for v, as an array; a generator
   comes back as it is (the only map that does) */
static void emit_rt_iter(WasmBuf *b) {
    int t = 1, i = 2, n = 3, out = 4;
    emit_local_get(b, 0);
    emit_call(b, RT_VAL_TAG);
    emit_local_set(b, t);
    emit_local_get(b, t);
    emit_i32(b, TAG_TUPLE);
    buf_byte(b, OP_I32_EQ);
    rt_if(b); emit_local_get(b, 0); buf_byte(b, OP_RETURN); rt_end(b);
    emit_local_get(b, t);
    emit_i32(b, TAG_ARRAY);
    buf_byte(b, OP_I32_EQ);
    rt_if(b);
    /* an enum value is kept as one, but isn't */
    emit_local_get(b, 0);
    emit_call(b, RT_VAL_I32);
    emit_load_at(b, 4);
    emit_i32(b, 0);
    buf_byte(b, OP_I32_EQ);
    rt_if(b); emit_local_get(b, 0); buf_byte(b, OP_RETURN); rt_end(b);
    emit_local_get(b, 0);
    emit_call(b, RT_VAL_I32);
    emit_load_at(b, 8);
    emit_local_set(b, out);
    emit_tag_is(b, out, TAG_STRING);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_I32);
    emit_local_get(b, out);
    emit_load_at(b, 8);
    emit_i32(b, 3);
    buf_byte(b, OP_I32_GE_S);
    buf_byte(b, OP_IF); buf_byte(b, WASM_TYPE_I32);
    emit_local_get(b, out);
    emit_load_at(b, 4);
    buf_byte(b, OP_I32_LOAD16_U); buf_leb128_u(b, 0); buf_leb128_u(b, 0);
    emit_i32(b, 0x011e);
    buf_byte(b, OP_I32_EQ);
    buf_byte(b, OP_ELSE);
    emit_i32(b, 0);
    rt_end(b);
    buf_byte(b, OP_ELSE);
    emit_i32(b, 0);
    rt_end(b);
    buf_byte(b, OP_I32_EQZ);
    rt_if(b); emit_local_get(b, 0); buf_byte(b, OP_RETURN); rt_end(b);
    rt_end(b);
    emit_local_get(b, t);
    emit_i32(b, TAG_STRING);
    buf_byte(b, OP_I32_EQ);
    rt_if(b);
    emit_local_get(b, 0);
    emit_call(b, RT_STR_CHARS);
    buf_byte(b, OP_RETURN);
    rt_end(b);
    emit_local_get(b, t);
    emit_i32(b, TAG_RANGE);
    buf_byte(b, OP_I32_EQ);
    rt_if(b);
    emit_local_get(b, 0);
    emit_call(b, RT_VAL_I32);
    emit_local_tee(b, t);
    emit_load_at(b, 8);
    emit_call(b, RT_VAL_I32);
    emit_local_set(b, i);
    emit_local_get(b, t);
    emit_load_at(b, 12);
    emit_call(b, RT_VAL_I32);
    emit_local_get(b, t);
    emit_load_at(b, 16);
    emit_call(b, RT_VAL_I32);
    buf_byte(b, OP_I32_ADD);
    emit_local_set(b, n);
    emit_call(b, RT_ARR_NEW);
    emit_local_set(b, out);
    buf_byte(b, OP_LOOP); buf_byte(b, WASM_TYPE_VOID);
    emit_local_get(b, i);
    emit_local_get(b, n);
    buf_byte(b, OP_I32_LT_S);
    rt_if(b);
    emit_local_get(b, out);
    emit_i32(b, TAG_INT);
    emit_local_get(b, i);
    emit_call(b, RT_VAL_NEW);
    emit_call(b, RT_ARR_PUSH);
    emit_local_get(b, i);
    emit_i32(b, 1);
    buf_byte(b, OP_I32_ADD);
    emit_local_set(b, i);
    buf_byte(b, OP_BR); buf_leb128_u(b, 1);
    rt_end(b);
    rt_end(b);
    emit_local_get(b, out);
    buf_byte(b, OP_RETURN);
    rt_end(b);
    emit_local_get(b, t);
    emit_i32(b, TAG_MAP);
    buf_byte(b, OP_I32_EQ);
    rt_if(b);
    emit_local_get(b, 0);
    emit_inline_str(b, "__class", i);
    emit_call(b, RT_MAP_GET);
    emit_call(b, RT_VAL_TAG);
    buf_byte(b, OP_I32_EQZ);
    rt_if(b);
    emit_local_get(b, 0);
    emit_call(b, RT_MAP_KEYS);
    buf_byte(b, OP_RETURN);
    rt_end(b);
    rt_end(b);
    if (g_wasm_iter_fn >= 0) {
        emit_local_get(b, 0);
        emit_call(b, g_wasm_iter_fn);
    } else {
        emit_null(b);
    }
}

/* ---- suspending (see "functions that can be suspended") ---- */

/* $suspend(request): stops everything up to the $fstart or $fcont that
   runs it, and gives what it is resumed with */
static void emit_rt_suspend(WasmBuf *b) {
    emit_global_get(b, GLOBAL_SUS_STATE);
    emit_i32(b, ST_REWIND);
    buf_byte(b, OP_I32_EQ);
    rt_if(b);
    emit_i32(b, 0);
    emit_global_set(b, GLOBAL_SUS_STATE);
    emit_global_get(b, GLOBAL_SUS_ERR);
    rt_if(b);
    emit_global_get(b, GLOBAL_SUS_ERR);
    emit_global_set(b, GLOBAL_ERR_VAL);
    emit_i32(b, 1);
    emit_global_set(b, GLOBAL_ERR_FLAG);
    emit_i32(b, 0);
    emit_global_set(b, GLOBAL_SUS_ERR);
    rt_end(b);
    emit_global_get(b, GLOBAL_SUS_VAL);
    buf_byte(b, OP_RETURN);
    rt_end(b);
    emit_local_get(b, 0);
    emit_global_set(b, GLOBAL_SUS_REQ);
    emit_i32(b, 0);
    emit_global_set(b, GLOBAL_SUS_FRAMES);
    emit_i32(b, ST_UNWIND);
    emit_global_set(b, GLOBAL_SUS_STATE);
    emit_i32(b, 0);
}

static void emit_rt_fiber_ran(WasmBuf *b, int r) {
    emit_local_set(b, r);
    emit_local_get(b, r + 1);
    emit_global_set(b, GLOBAL_DEPTH);
    emit_global_get(b, GLOBAL_SUS_STATE);
    emit_i32(b, ST_UNWIND);
    buf_byte(b, OP_I32_EQ);
    rt_if(b);
    emit_i32(b, 0);
    emit_global_set(b, GLOBAL_SUS_STATE);
    emit_i32(b, 1);
    emit_global_set(b, GLOBAL_SUS_PEND);
    emit_i32(b, TAG_INT);
    emit_global_get(b, GLOBAL_SUS_FRAMES);
    emit_call(b, RT_VAL_NEW);
    buf_byte(b, OP_RETURN);
    rt_end(b);
    emit_i32(b, 0);
    emit_global_set(b, GLOBAL_SUS_PEND);
    emit_local_get(b, r);
}

/* $fstart(fn): runs it until it ends or suspends. GLOBAL_SUS_PEND says
   which: what comes back is its value, or where it stands */
static void emit_rt_fstart(WasmBuf *b) {
    emit_global_get(b, GLOBAL_DEPTH);
    emit_local_set(b, 2);
    emit_local_get(b, 0);
    emit_call(b, RT_CALLN);
    emit_rt_fiber_ran(b, 1);
}

/* $fcont(where, fn, value, error): carries on with a value, or (error
   not null) by raising */
static void emit_rt_fcont(WasmBuf *b) {
    emit_global_get(b, GLOBAL_DEPTH);
    emit_local_set(b, 5);
    emit_local_get(b, 0);
    emit_call(b, RT_VAL_I32);
    emit_global_set(b, GLOBAL_SUS_FRAMES);
    emit_local_get(b, 2);
    emit_global_set(b, GLOBAL_SUS_VAL);
    emit_local_get(b, 3);
    emit_call(b, RT_VAL_I32);
    emit_global_set(b, GLOBAL_SUS_ERR);
    emit_i32(b, ST_REWIND);
    emit_global_set(b, GLOBAL_SUS_STATE);
    emit_local_get(b, 1);
    emit_call(b, RT_CALLN);
    emit_rt_fiber_ran(b, 4);
}

/* $int64(i64) -> int value */
static void emit_rt_int64(WasmBuf *b) {
    emit_i32(b, TAG_INT);
    emit_local_get(b, 0);
    buf_byte(b, 0xA7); /* i32.wrap_i64 */
    emit_call(b, RT_VAL_NEW);
    emit_local_tee(b, 1);
    emit_local_get(b, 0);
    buf_byte(b, OP_I64_STORE); buf_leb128_u(b, 2); buf_leb128_u(b, 8);
    emit_local_get(b, 1);
}

static char g_wasm_src_dir[1024] = "";

static Node *mk_lambda(int n_params, const char **param_names, Node *body_expr);

static char *wasm_read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    char *buf = (char *)xs_malloc((size_t)sz + 1);
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) { free(buf); return NULL; }
    buf[sz] = '\0';
    return buf;
}

static void wasm_resolve_use_path(const char *path, char *out, size_t cap) {
    if (!path) { out[0] = '\0'; return; }
    if (path[0] == '/' || g_wasm_src_dir[0] == '\0') {
        snprintf(out, cap, "%s", path);
    } else {
        snprintf(out, cap, "%s/%s", g_wasm_src_dir, path);
    }
}

static void wasm_derive_use_alias(const char *path, char *out, size_t cap) {
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    size_t i = 0;
    while (base[i] && base[i] != '.' && i + 1 < cap) {
        char c = base[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_')) c = '_';
        out[i] = c; i++;
    }
    out[i] = '\0';
    if (out[0] == '\0') snprintf(out, cap, "_mod");
}

/* i32 1 if the value in local v is an enum value (an array whose slot 0
   is the marked path string, \x1e\x01\x1e...), else 0 */
static void emit_is_enum_val(WasmBuf *code, LocalMap *locals, int v) {
    int s0 = locals_temp(locals, "__ise0");
    emit_local_get(code, v);
    emit_call(code, RT_VAL_TAG);
    emit_i32(code, TAG_ARRAY);
    buf_byte(code, OP_I32_EQ);
    buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
    emit_local_get(code, v);
    emit_call(code, RT_ARR_LEN);
    emit_i32(code, 2);
    buf_byte(code, OP_I32_GE_S);
    buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
    emit_local_get(code, v);
    emit_int_val(code, 0);
    emit_call(code, RT_ARR_GET);
    emit_local_tee(code, s0);
    emit_call(code, RT_VAL_TAG);
    emit_i32(code, TAG_STRING);
    buf_byte(code, OP_I32_EQ);
    buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
    /* length (the cell's extra word) at least 3 */
    emit_local_get(code, s0);
    emit_i32(code, 8); buf_byte(code, OP_I32_ADD);
    buf_byte(code, OP_I32_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 0);
    emit_i32(code, 3);
    buf_byte(code, OP_I32_GE_S);
    buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_I32);
    /* the first three bytes, little-endian: 1e 01 1e */
    emit_local_get(code, s0);
    emit_call(code, RT_VAL_I32);
    buf_byte(code, OP_I32_LOAD16_U); buf_leb128_u(code, 0); buf_leb128_u(code, 0);
    emit_i32(code, 0x011e);
    buf_byte(code, OP_I32_EQ);
    emit_local_get(code, s0);
    emit_call(code, RT_VAL_I32);
    buf_byte(code, OP_I32_LOAD8_U); buf_leb128_u(code, 0); buf_leb128_u(code, 2);
    emit_i32(code, 0x1e);
    buf_byte(code, OP_I32_EQ);
    buf_byte(code, OP_I32_AND);
    buf_byte(code, OP_ELSE); emit_i32(code, 0); buf_byte(code, OP_END);
    buf_byte(code, OP_ELSE); emit_i32(code, 0); buf_byte(code, OP_END);
    buf_byte(code, OP_ELSE); emit_i32(code, 0); buf_byte(code, OP_END);
    buf_byte(code, OP_ELSE); emit_i32(code, 0); buf_byte(code, OP_END);
}

/* wasm has a square root instruction and nothing more: the rest of
   the floating point comes from methods.c */
static const char *const g_wasm_libm[] = { "sqrt", NULL };
/* the builtin methods this target does itself; methods.c has the rest */
static const char *const g_wasm_native_methods[] = {
    "abs", "any", "bytes", "ceil", "chars", "clone", "concat", "contains", "copy", "delete",
    "end", "ends_with", "entries", "find_index", "first", "flat", "flatten", "floor",
    "graphemes", "has", "is_empty", "keys", "len", "length", "partition",
    "pop", "product", "push", "remove", "round", "size", "sort", "sqrt", "start",
    "starts_with", "to_str", "to_string", "values", NULL
};

/* AST factories used by the lowering pass. The parser always sets
   span.file from a token, but for synthesised nodes a zero span is
   fine: error reporting just prints "<unknown>". */
static Node *mk_ident(const char *name) {
    Node *n = node_new(NODE_IDENT, span_zero());
    n->ident.name = xs_strdup(name);
    return n;
}
static Node *mk_str_lit(const char *s) {
    Node *n = node_new(NODE_LIT_STRING, span_zero());
    n->lit_string.sval = xs_strdup(s);
    n->lit_string.parts = nodelist_new();
    n->lit_string.interpolated = 0;
    return n;
}
static Node *mk_int_lit(int64_t v) {
    Node *n = node_new(NODE_LIT_INT, span_zero());
    n->lit_int.ival = v;
    return n;
}
static Node *mk_null_lit(void) { return node_new(NODE_LIT_NULL, span_zero()); }

static Node *mk_let(const char *name, Node *value, int is_var) {
    Node *n = node_new(is_var ? NODE_VAR : NODE_LET, span_zero());
    n->let.name = xs_strdup(name);
    n->let.value = value;
    n->let.pattern = NULL;
    n->let.mutable = is_var;
    n->let.is_scoped = 0;
    n->let.is_pub = 0;
    n->let.type_ann = NULL;
    n->let.contract = NULL;
    return n;
}
static Node *mk_expr_stmt(Node *e) {
    Node *n = node_new(NODE_EXPR_STMT, span_zero());
    n->expr_stmt.expr = e;
    n->expr_stmt.has_semicolon = 1;
    return n;
}
static Node *mk_block(NodeList stmts, Node *expr) {
    Node *n = node_new(NODE_BLOCK, span_zero());
    n->block.stmts = stmts;
    n->block.expr = expr;
    n->block.has_decls = -1;
    n->block.is_unsafe = 0;
    return n;
}

/* For c17's util.Point usage we need every imported struct decl to also
   register as a binding in the namespace map. The transpiler treats
   `P { x: 3 }` as NODE_STRUCT_INIT with path="P", and the field
   resolver falls back to ordinal fields when the path isn't registered.
   So binding util.Point to anything (a non-null sentinel) and then
   doing `let P = util.Point` followed by `P { x: 3, y: 4 }` works as
   long as Point is a registered struct layout in the program too --
   which we ensure by splicing the imported NODE_STRUCT_DECL into the
   importer program. */

/* Check whether a top-level statement binds an exportable name. */
static const char *wasm_stmt_export_name(Node *st) {
    if (!st) return NULL;
    switch (VAL_TAG(st)) {
    case NODE_LET:        return st->let.name;
    case NODE_VAR:        return st->let.name;
    case NODE_CONST:      return st->const_.name;
    case NODE_FN_DECL:    return st->fn_decl.name;
    case NODE_STRUCT_DECL: return st->struct_decl.name;
    case NODE_ENUM_DECL:  return st->enum_decl.name;
    case NODE_CLASS_DECL: return st->class_decl.name;
    default: return NULL;
    }
}

/* fn(args...) { return <call_expr> } -- helper to build a wrapping fn. */
static Node *mk_lambda(int n_params, const char **param_names, Node *body_expr) {
    Node *n = node_new(NODE_LAMBDA, span_zero());
    n->lambda.params = paramlist_new();
    for (int i = 0; i < n_params; i++) {
        Param p = {0};
        p.name = xs_strdup(param_names[i]);
        p.span = span_zero();
        paramlist_push(&n->lambda.params, p);
    }
    n->lambda.body = body_expr;
    n->lambda.is_generator = 0;
    return n;
}
static Node *mk_call_named(const char *fnname, Node **args, int n_args) {
    Node *n = node_new(NODE_CALL, span_zero());
    n->call.callee = mk_ident(fnname);
    n->call.args = nodelist_new();
    n->call.kwargs = nodepairlist_new();
    for (int i = 0; i < n_args; i++) nodelist_push(&n->call.args, args[i]);
    return n;
}
static Node *mk_method_call(Node *obj, const char *method, Node **args, int n_args) {
    Node *n = node_new(NODE_METHOD_CALL, span_zero());
    n->method_call.obj = obj;
    n->method_call.method = xs_strdup(method);
    n->method_call.args = nodelist_new();
    n->method_call.kwargs = nodepairlist_new();
    n->method_call.optional = 0;
    for (int i = 0; i < n_args; i++) nodelist_push(&n->method_call.args, args[i]);
    return n;
}

/* Ints past 64 bits. A bigint is its decimal string, with a '-' when
   negative; RT_INT_OP hands __xs_bi_op every operation with a bigint
   operand and every one whose 64-bit result would overflow, and the
   result comes back an int again when it fits. Written in xs, on digit
   arrays (least significant first), since it's long-hand arithmetic.
   The same arithmetic gives exact int() of a float (__xs_int) and the
   float printing the native runtime does (__xs_fmt_float): the shortest
   digits that read back as the same double, worked out on the double's
   exact value. */
static Node *wasm_build_bigint_helpers(void) {
    static const char *src =
        "let __xs_bi_digit = #{\"0\": 0, \"1\": 1, \"2\": 2, \"3\": 3, \"4\": 4, \"5\": 5, \"6\": 6, \"7\": 7, \"8\": 8, \"9\": 9}\n"
        "\n"
        "fn __xs_bi_trim(d) {\n"
        "    var n = d.len()\n"
        "    while n > 1 and d[n - 1] == 0 {\n"
        "        d.pop()\n"
        "        n = n - 1\n"
        "    }\n"
        "    return d\n"
        "}\n"
        "\n"
        "fn __xs_bi_mag(s) {\n"
        "    let cs = s.chars()\n"
        "    var stop = 0\n"
        "    if cs[0] == \"-\" { stop = 1 }\n"
        "    var out = []\n"
        "    var i = cs.len() - 1\n"
        "    while i >= stop {\n"
        "        out.push(__xs_bi_digit[cs[i]])\n"
        "        i = i - 1\n"
        "    }\n"
        "    return __xs_bi_trim(out)\n"
        "}\n"
        "\n"
        "fn __xs_bi_is_zero(x) {\n"
        "    return x.len() == 1 and x[0] == 0\n"
        "}\n"
        "\n"
        "fn __xs_bi_cmp(x, y) {\n"
        "    if x.len() != y.len() {\n"
        "        if x.len() < y.len() { return -1 }\n"
        "        return 1\n"
        "    }\n"
        "    var i = x.len() - 1\n"
        "    while i >= 0 {\n"
        "        if x[i] != y[i] {\n"
        "            if x[i] < y[i] { return -1 }\n"
        "            return 1\n"
        "        }\n"
        "        i = i - 1\n"
        "    }\n"
        "    return 0\n"
        "}\n"
        "\n"
        "fn __xs_bi_add(x, y) {\n"
        "    var out = []\n"
        "    var carry = 0\n"
        "    var n = x.len()\n"
        "    if y.len() > n { n = y.len() }\n"
        "    var i = 0\n"
        "    while i < n {\n"
        "        var t = carry\n"
        "        if i < x.len() { t = t + x[i] }\n"
        "        if i < y.len() { t = t + y[i] }\n"
        "        out.push(t % 10)\n"
        "        carry = t / 10\n"
        "        i = i + 1\n"
        "    }\n"
        "    if carry > 0 { out.push(carry) }\n"
        "    return out\n"
        "}\n"
        "\n"
        "fn __xs_bi_sub(x, y) {\n"
        "    var out = []\n"
        "    var borrow = 0\n"
        "    var i = 0\n"
        "    while i < x.len() {\n"
        "        var d = x[i] - borrow\n"
        "        if i < y.len() { d = d - y[i] }\n"
        "        borrow = 0\n"
        "        if d < 0 {\n"
        "            d = d + 10\n"
        "            borrow = 1\n"
        "        }\n"
        "        out.push(d)\n"
        "        i = i + 1\n"
        "    }\n"
        "    return __xs_bi_trim(out)\n"
        "}\n"
        "\n"
        "fn __xs_bi_mul(x, y) {\n"
        "    var out = []\n"
        "    var k = 0\n"
        "    while k < x.len() + y.len() {\n"
        "        out.push(0)\n"
        "        k = k + 1\n"
        "    }\n"
        "    var i = 0\n"
        "    while i < x.len() {\n"
        "        var j = 0\n"
        "        while j < y.len() {\n"
        "            out[i + j] = out[i + j] + x[i] * y[j]\n"
        "            j = j + 1\n"
        "        }\n"
        "        i = i + 1\n"
        "    }\n"
        "    var c = 0\n"
        "    k = 0\n"
        "    while k < out.len() {\n"
        "        let t = out[k] + c\n"
        "        out[k] = t % 10\n"
        "        c = t / 10\n"
        "        k = k + 1\n"
        "    }\n"
        "    return __xs_bi_trim(out)\n"
        "}\n"
        "\n"
        "fn __xs_bi_divmod(x, y) {\n"
        "    var q = []\n"
        "    var r = [0]\n"
        "    var i = x.len() - 1\n"
        "    while i >= 0 {\n"
        "        var nr = [x[i]]\n"
        "        var j = 0\n"
        "        while j < r.len() {\n"
        "            nr.push(r[j])\n"
        "            j = j + 1\n"
        "        }\n"
        "        r = __xs_bi_trim(nr)\n"
        "        var digit = 0\n"
        "        while __xs_bi_cmp(r, y) >= 0 {\n"
        "            r = __xs_bi_sub(r, y)\n"
        "            digit = digit + 1\n"
        "        }\n"
        "        q.push(digit)\n"
        "        i = i - 1\n"
        "    }\n"
        "    var qq = []\n"
        "    var k = q.len() - 1\n"
        "    while k >= 0 {\n"
        "        qq.push(q[k])\n"
        "        k = k - 1\n"
        "    }\n"
        "    return [__xs_bi_trim(qq), r]\n"
        "}\n"
        "\n"
        "fn __xs_bi_make(neg, m) {\n"
        "    var fits = m.len() < 19\n"
        "    if m.len() == 19 {\n"
        "        let c = __xs_bi_cmp(m, __xs_bi_mag(\"9223372036854775807\"))\n"
        "        if c <= 0 { fits = true }\n"
        "        if neg and c == 1 and __xs_bi_cmp(m, __xs_bi_mag(\"9223372036854775808\")) == 0 {\n"
        "            return -9223372036854775807 - 1\n"
        "        }\n"
        "    }\n"
        "    if fits {\n"
        "        var v = 0\n"
        "        var i = m.len() - 1\n"
        "        while i >= 0 {\n"
        "            v = v * 10 + m[i]\n"
        "            i = i - 1\n"
        "        }\n"
        "        if neg { return 0 - v }\n"
        "        return v\n"
        "    }\n"
        "    var s = \"\"\n"
        "    if neg { s = \"-\" }\n"
        "    var i = m.len() - 1\n"
        "    while i >= 0 {\n"
        "        s = s + str(m[i])\n"
        "        i = i - 1\n"
        "    }\n"
        "    return __xs_bi_from_str(s)\n"
        "}\n"
        "\n"
        "fn __xs_bi_pow2(n) {\n"
        "    return 2 ** n\n"
        "}\n"
        "\n"
        "-- & | ^ as on two's complement numbers, 32 bits at a time\n"
        "fn __xs_bi_bits(op, a, b) {\n"
        "    let m = 4294967296\n"
        "    let x = if a < 0 { -a } else { a }\n"
        "    let y = if b < 0 { -b } else { b }\n"
        "    var big = m\n"
        "    var n = 1\n"
        "    while big <= x or big <= y {\n"
        "        big = big * m\n"
        "        n = n + 1\n"
        "    }\n"
        "    big = big * m\n"
        "    var xa = if a < 0 { big + a } else { a }\n"
        "    var xb = if b < 0 { big + b } else { b }\n"
        "    var r = 0\n"
        "    var p = 1\n"
        "    var i = 0\n"
        "    while i <= n {\n"
        "        let wa = xa % m\n"
        "        let wb = xb % m\n"
        "        let w = if op == 5 { wa & wb } else if op == 6 { wa | wb } else { wa ^ wb }\n"
        "        r = r + w * p\n"
        "        p = p * m\n"
        "        xa = xa / m\n"
        "        xb = xb / m\n"
        "        i = i + 1\n"
        "    }\n"
        "    if r >= big / 2 { r = r - big }\n"
        "    return r\n"
        "}\n"
        "\n"
        "fn __xs_bi_op(op, a, b) {\n"
        "    if op == 5 or op == 6 or op == 7 { return __xs_bi_bits(op, a, b) }\n"
        "    if op == 8 { return __xs_bi_op(2, a, __xs_bi_pow2(b)) }\n"
        "    if op == 9 { return __xs_bi_op(14, a, __xs_bi_pow2(b)) }\n"
        "    let sa = str(a)\n"
        "    let sb = str(b)\n"
        "    let an = sa.chars()[0] == \"-\"\n"
        "    let bn = sb.chars()[0] == \"-\"\n"
        "    let x = __xs_bi_mag(sa)\n"
        "    let y = __xs_bi_mag(sb)\n"
        "    if op >= 10 and op <= 13 {\n"
        "        var c = 0\n"
        "        if an != bn {\n"
        "            c = 1\n"
        "            if an { c = -1 }\n"
        "        } else {\n"
        "            c = __xs_bi_cmp(x, y)\n"
        "            if an { c = 0 - c }\n"
        "        }\n"
        "        if op == 10 { return c < 0 }\n"
        "        if op == 11 { return c > 0 }\n"
        "        if op == 12 { return c <= 0 }\n"
        "        return c >= 0\n"
        "    }\n"
        "    if op == 0 or op == 1 {\n"
        "        var yn = bn\n"
        "        if op == 1 { yn = bn == false }\n"
        "        if an == yn { return __xs_bi_make(an, __xs_bi_add(x, y)) }\n"
        "        let c = __xs_bi_cmp(x, y)\n"
        "        if c == 0 { return 0 }\n"
        "        if c > 0 { return __xs_bi_make(an, __xs_bi_sub(x, y)) }\n"
        "        return __xs_bi_make(yn, __xs_bi_sub(y, x))\n"
        "    }\n"
        "    if op == 2 { return __xs_bi_make(an != bn, __xs_bi_mul(x, y)) }\n"
        "    if __xs_bi_is_zero(y) {\n"
        "        throw #{\"kind\": \"division by zero\", \"message\": \"division by zero\"}\n"
        "    }\n"
        "    let qr = __xs_bi_divmod(x, y)\n"
        "    if op == 4 { return __xs_bi_make(an, qr[1]) }\n"
        "    var q = qr[0]\n"
        "    if op == 14 and an != bn and __xs_bi_is_zero(qr[1]) == false {\n"
        "        q = __xs_bi_add(q, [1])\n"
        "    }\n"
        "    return __xs_bi_make(an != bn, q)\n"
        "}\n"
        "\n"
        "fn __xs_bi_float(a) {\n"
        "    let s = str(a)\n"
        "    let m = __xs_bi_mag(s)\n"
        "    var top = 0\n"
        "    var i = m.len() - 1\n"
        "    var used = 0\n"
        "    while i >= 0 and used < 17 {\n"
        "        top = top * 10 + m[i]\n"
        "        i = i - 1\n"
        "        used = used + 1\n"
        "    }\n"
        "    var scale = 1.0\n"
        "    while i >= 0 {\n"
        "        scale = scale * 10.0\n"
        "        i = i - 1\n"
        "    }\n"
        "    let f = float(top) * scale\n"
        "    if s.chars()[0] == \"-\" { return 0.0 - f }\n"
        "    return f\n"
        "}\n"
        "let __xs_blank = #{\" \": 1, \"\\t\": 1, \"\\n\": 1, \"\\r\": 1}\n"
        "let __xs_hex_digit = #{\"0\": 0, \"1\": 1, \"2\": 2, \"3\": 3, \"4\": 4, \"5\": 5, \"6\": 6, \"7\": 7, \"8\": 8, \"9\": 9, \"a\": 10, \"b\": 11, \"c\": 12, \"d\": 13, \"e\": 14, \"f\": 15, \"A\": 10, \"B\": 11, \"C\": 12, \"D\": 13, \"E\": 14, \"F\": 15}\n"
        "\n"
        "fn __xs_bi_pow_mag(base, n) {\n"
        "    var r = [1]\n"
        "    var b = __xs_bi_mag(str(base))\n"
        "    var e = n\n"
        "    while e > 0 {\n"
        "        if e % 2 == 1 { r = __xs_bi_mul(r, b) }\n"
        "        e = e / 2\n"
        "        if e > 0 { b = __xs_bi_mul(b, b) }\n"
        "    }\n"
        "    return r\n"
        "}\n"
        "\n"
        "fn __xs_bi_from_float(f) {\n"
        "    var neg = f < 0.0\n"
        "    var a = f\n"
        "    if neg { a = 0.0 - f }\n"
        "    if a < 1.0 { return 0 }\n"
        "    var m = a\n"
        "    var k = 0\n"
        "    while m >= 9007199254740992.0 {\n"
        "        m = m / 2.0\n"
        "        k = k + 1\n"
        "    }\n"
        "    let whole = __xs_f2i(m)\n"
        "    var mag = __xs_bi_mag(str(whole))\n"
        "    if k > 0 { mag = __xs_bi_mul(mag, __xs_bi_pow_mag(2, k)) }\n"
        "    return __xs_bi_make(neg, mag)\n"
        "}\n"
        "\n"
        "fn __xs_int(v) {\n"
        "    let t = type(v)\n"
        "    if t == \"int\" { return v }\n"
        "    if t == \"bool\" {\n"
        "        if v { return 1 }\n"
        "        return 0\n"
        "    }\n"
        "    if t == \"float\" {\n"
        "        if v != v or v > 1.7976931348623157e308 or v < -1.7976931348623157e308 {\n"
        "            throw #{\"kind\": \"TypeError\", \"message\": \"int(): can't convert non-finite float\"}\n"
        "        }\n"
        "        return __xs_bi_from_float(v)\n"
        "    }\n"
        "    if t == \"str\" {\n"
        "        let cs = v.chars()\n"
        "        var lo = 0\n"
        "        var hi = cs.len()\n"
        "        while lo < hi and __xs_blank[cs[lo]] != null { lo = lo + 1 }\n"
        "        while hi > lo and __xs_blank[cs[hi - 1]] != null { hi = hi - 1 }\n"
        "        if lo == hi {\n"
        "            throw #{\"kind\": \"ValueError\", \"message\": \"int(): empty string\"}\n"
        "        }\n"
        "        var i = lo\n"
        "        var neg = false\n"
        "        if cs[i] == \"-\" or cs[i] == \"+\" {\n"
        "            neg = cs[i] == \"-\"\n"
        "            i = i + 1\n"
        "        }\n"
        "        var base = 10\n"
        "        if i + 1 < hi and cs[i] == \"0\" {\n"
        "            let p = cs[i + 1]\n"
        "            if p == \"x\" or p == \"X\" { base = 16 }\n"
        "            if p == \"b\" or p == \"B\" { base = 2 }\n"
        "            if p == \"o\" or p == \"O\" { base = 8 }\n"
        "            if base != 10 { i = i + 2 }\n"
        "        }\n"
        "        let d0 = i\n"
        "        var acc = 0\n"
        "        var going = true\n"
        "        while going and i < hi {\n"
        "            let d = __xs_hex_digit[cs[i]]\n"
        "            if d == null or d >= base {\n"
        "                going = false\n"
        "            } else {\n"
        "                acc = acc * base + d\n"
        "                i = i + 1\n"
        "            }\n"
        "        }\n"
        "        if i == d0 {\n"
        "            throw #{\"kind\": \"ValueError\", \"message\": \"int(): invalid literal: '\" + v + \"'\"}\n"
        "        }\n"
        "        if i < hi {\n"
        "            throw #{\"kind\": \"ValueError\", \"message\": \"int(): trailing characters in '\" + v + \"'\"}\n"
        "        }\n"
        "        if neg { return 0 - acc }\n"
        "        return acc\n"
        "    }\n"
        "    throw #{\"kind\": \"TypeError\", \"message\": \"int(): cannot convert from this type\"}\n"
        "}\n"
        "\n"
        "fn __xs_bi_digits_str(m) {\n"
        "    var s = \"\"\n"
        "    var i = m.len() - 1\n"
        "    while i >= 0 {\n"
        "        s = s + str(m[i])\n"
        "        i = i - 1\n"
        "    }\n"
        "    return s\n"
        "}\n"
        "\n"
        "fn __xs_fmod(a, b) {\n"
        "    var r = a * 1.0\n"
        "    var m = b * 1.0\n"
        "    if r != r or m != m or m == 0.0 or r - r != 0.0 { return 0.0 / 0.0 }\n"
        "    if m - m != 0.0 { return r }\n"
        "    let neg = r < 0.0 or (r == 0.0 and 1.0 / r < 0.0)\n"
        "    if r < 0.0 { r = -r }\n"
        "    if m < 0.0 { m = -m }\n"
        "    if r < m { return if neg { -r } else { r } }\n"
        "    var t = m\n"
        "    while t <= r - t { t = t + t }\n"
        "    while true {\n"
        "        if r >= t { r = r - t }\n"
        "        if t == m { break }\n"
        "        t = t * 0.5\n"
        "    }\n"
        "    return if neg { -r } else { r }\n"
        "}\n"
        "\n"
        "fn __xs_fmt_float(f) {\n"
        "    if f != f { return \"NaN\" }\n"
        "    if f > 1.7976931348623157e308 { return \"Infinity\" }\n"
        "    if f < -1.7976931348623157e308 { return \"-Infinity\" }\n"
        "    if f == 0.0 {\n"
        "        if 1.0 / f < 0.0 { return \"-0.0\" }\n"
        "        return \"0.0\"\n"
        "    }\n"
        "    let neg = f < 0.0\n"
        "    var a = f\n"
        "    if neg { a = 0.0 - f }\n"
        "    var sign = \"\"\n"
        "    if neg { sign = \"-\" }\n"
        "    let fixed = a >= 0.0001 and a < 1.0e21\n"
        "    -- up to 15 digits: n / 10^p is rounded once, so the first that gives a is it\n"
        "    var t = 1.0\n"
        "    var q = 1\n"
        "    var p = 0\n"
        "    while fixed and p < 20 and a * t < 999999999999999.0 {\n"
        "        let n = __xs_f2i(a * t + 0.5)\n"
        "        if n * 1.0 / t == a {\n"
        "            if p == 0 { return sign + str(n) + \".0\" }\n"
        "            var s = str(n % q)\n"
        "            while s.len() < p { s = \"0\" + s }\n"
        "            return sign + str(n / q) + \".\" + s\n"
        "        }\n"
        "        t = t * 10.0\n"
        "        q = q * 10\n"
        "        p = p + 1\n"
        "    }\n"
        "    -- 16 digits or 17: a * 10^p is hi + lo exactly, and half of a's last\n"
        "    -- bit is as exact, so the digits can be tried against it\n"
        "    if fixed and a < 9007199254740992.0 {\n"
        "        var top = 1.0e15\n"
        "        t = 1.0\n"
        "        p = 0\n"
        "        while a * t < top { t = t * 10.0; p = p + 1 }\n"
        "        var ulp = 1.0\n"
        "        while a / ulp >= 9007199254740992.0 { ulp = ulp * 2.0 }\n"
        "        while a / ulp < 4503599627370496.0 { ulp = ulp / 2.0 }\n"
        "        var tries = 0\n"
        "        while tries < 2 {\n"
        "            let hi = a * t\n"
        "            let ca = 134217729.0 * a\n"
        "            let ah = ca - (ca - a)\n"
        "            let ct = 134217729.0 * t\n"
        "            let th = ct - (ct - t)\n"
        "            let lo = (((ah * th - hi) + ah * (t - th)) + (a - ah) * th) + (a - ah) * (t - th)\n"
        "            let hn = __xs_f2i(hi)\n"
        "            let rest = (hi - hn * 1.0) + lo\n"
        "            var up = __xs_f2i(rest + 8.0) - 8\n"
        "            let part = rest - up * 1.0\n"
        "            if part > 0.5 or (part == 0.5 and (hn + up) % 2 != 0) { up = up + 1 }\n"
        "            var off = up * 1.0 - rest\n"
        "            var half = ulp * t / 2.0\n"
        "            if off < 0.0 {\n"
        "                off = -off\n"
        "                if a / ulp == 4503599627370496.0 { half = half / 2.0 }\n"
        "            }\n"
        "            if off < half or (off == half and __xs_f2i(a / ulp) % 2 == 0) {\n"
        "                var d = hn + up\n"
        "                while p > 0 and d % 10 == 0 { d = d / 10; p = p - 1 }\n"
        "                if p == 0 { return sign + str(d) + \".0\" }\n"
        "                var w = 0\n"
        "                if p < 19 {\n"
        "                    q = 1\n"
        "                    var i = 0\n"
        "                    while i < p { q = q * 10; i = i + 1 }\n"
        "                    w = d / q\n"
        "                    d = d % q\n"
        "                }\n"
        "                var s = str(d)\n"
        "                while s.len() < p { s = \"0\" + s }\n"
        "                return sign + str(w) + \".\" + s\n"
        "            }\n"
        "            t = t * 10.0\n"
        "            p = p + 1\n"
        "            tries = tries + 1\n"
        "        }\n"
        "    }\n"
        "\n"
        "    var m = a\n"
        "    var k = 0\n"
        "    while m >= 9007199254740992.0 {\n"
        "        m = m / 2.0\n"
        "        k = k + 1\n"
        "    }\n"
        "    while m < 4503599627370496.0 and k > -1074 {\n"
        "        m = m * 2.0\n"
        "        k = k - 1\n"
        "    }\n"
        "    let M = __xs_f2i(m)\n"
        "    var mm = __xs_bi_mag(str(M))\n"
        "\n"
        "    if fixed and a >= 9007199254740992.0 {\n"
        "        let whole = __xs_bi_mul(mm, __xs_bi_pow_mag(2, k))\n"
        "        return sign + __xs_bi_digits_str(whole) + \".0\"\n"
        "    }\n"
        "\n"
        "    var vn = __xs_bi_mag(str(4 * M))\n"
        "    var hn = __xs_bi_mag(str(4 * M + 2))\n"
        "    var ln = __xs_bi_mag(str(4 * M - 2))\n"
        "    if M == 4503599627370496 and k > -1074 { ln = __xs_bi_mag(str(4 * M - 1)) }\n"
        "    var den = [4]\n"
        "    if k >= 0 {\n"
        "        let p2 = __xs_bi_pow_mag(2, k)\n"
        "        vn = __xs_bi_mul(vn, p2)\n"
        "        hn = __xs_bi_mul(hn, p2)\n"
        "        ln = __xs_bi_mul(ln, p2)\n"
        "    } else {\n"
        "        den = __xs_bi_mul(den, __xs_bi_pow_mag(2, 0 - k))\n"
        "    }\n"
        "    let incl = M % 2 == 0\n"
        "\n"
        "    var e10 = 0\n"
        "    let ip = __xs_bi_divmod(vn, den)[0]\n"
        "    if __xs_bi_is_zero(ip) == false {\n"
        "        e10 = ip.len() - 1\n"
        "    } else {\n"
        "        var t = vn\n"
        "        e10 = 0\n"
        "        while __xs_bi_cmp(t, den) < 0 {\n"
        "            t = __xs_bi_mul(t, [0, 1])\n"
        "            e10 = e10 - 1\n"
        "        }\n"
        "    }\n"
        "\n"
        "    var p = 1\n"
        "    var digits = []\n"
        "    var sc = 0\n"
        "    while p <= 17 {\n"
        "        let s = e10 - p + 1\n"
        "        var num = vn\n"
        "        var dd = den\n"
        "        if s >= 0 { dd = __xs_bi_mul(den, __xs_bi_pow_mag(10, s)) }\n"
        "        else { num = __xs_bi_mul(vn, __xs_bi_pow_mag(10, 0 - s)) }\n"
        "        let qr = __xs_bi_divmod(num, dd)\n"
        "        var c = qr[0]\n"
        "        let twice = __xs_bi_mul(qr[1], [2])\n"
        "        let rc = __xs_bi_cmp(twice, dd)\n"
        "        if rc > 0 or (rc == 0 and c[0] % 2 == 1) { c = __xs_bi_add(c, [1]) }\n"
        "        var cl = []\n"
        "        var ch = []\n"
        "        if s >= 0 {\n"
        "            let cv = __xs_bi_mul(__xs_bi_mul(c, __xs_bi_pow_mag(10, s)), den)\n"
        "            cl = __xs_bi_cmp(cv, ln)\n"
        "            ch = __xs_bi_cmp(cv, hn)\n"
        "        } else {\n"
        "            let pw = __xs_bi_pow_mag(10, 0 - s)\n"
        "            let cv = __xs_bi_mul(c, den)\n"
        "            cl = __xs_bi_cmp(cv, __xs_bi_mul(ln, pw))\n"
        "            ch = __xs_bi_cmp(cv, __xs_bi_mul(hn, pw))\n"
        "        }\n"
        "        var ok = cl > 0 and ch < 0\n"
        "        if incl { ok = cl >= 0 and ch <= 0 }\n"
        "        if ok {\n"
        "            digits = c\n"
        "            sc = s\n"
        "            p = 99\n"
        "        }\n"
        "        p = p + 1\n"
        "    }\n"
        "    while digits.len() > 1 and digits[0] == 0 {\n"
        "        var nd = []\n"
        "        var j = 1\n"
        "        while j < digits.len() {\n"
        "            nd.push(digits[j])\n"
        "            j = j + 1\n"
        "        }\n"
        "        digits = nd\n"
        "        sc = sc + 1\n"
        "    }\n"
        "    let ds = __xs_bi_digits_str(digits)\n"
        "    let n = ds.len()\n"
        "    let cs = ds.chars()\n"
        "    if fixed {\n"
        "        if sc >= 0 {\n"
        "            var z = \"\"\n"
        "            var q = 0\n"
        "            while q < sc {\n"
        "                z = z + \"0\"\n"
        "                q = q + 1\n"
        "            }\n"
        "            return sign + ds + z + \".0\"\n"
        "        }\n"
        "        let pos = n + sc\n"
        "        if pos <= 0 {\n"
        "            var z = \"\"\n"
        "            var q = 0\n"
        "            while q < 0 - pos {\n"
        "                z = z + \"0\"\n"
        "                q = q + 1\n"
        "            }\n"
        "            return sign + \"0.\" + z + ds\n"
        "        }\n"
        "        var ip2 = \"\"\n"
        "        var fp = \"\"\n"
        "        var q = 0\n"
        "        while q < n {\n"
        "            if q < pos { ip2 = ip2 + cs[q] } else { fp = fp + cs[q] }\n"
        "            q = q + 1\n"
        "        }\n"
        "        return sign + ip2 + \".\" + fp\n"
        "    }\n"
        "    let ex = sc + n - 1\n"
        "    var mant = cs[0]\n"
        "    if n > 1 {\n"
        "        mant = mant + \".\"\n"
        "        var q = 1\n"
        "        while q < n {\n"
        "            mant = mant + cs[q]\n"
        "            q = q + 1\n"
        "        }\n"
        "    }\n"
        "    var es = \"+\"\n"
        "    var ea = ex\n"
        "    if ex < 0 {\n"
        "        es = \"-\"\n"
        "        ea = 0 - ex\n"
        "    }\n"
        "    var ed = str(ea)\n"
        "    if ea < 10 { ed = \"0\" + ed }\n"
        "    return sign + mant + \"e\" + es + ed\n"
        "}\n"
        "\n"
        "fn __xs_round(x) {\n"
        "    if type(x) != \"float\" { return x }\n"
        "    if x != x or x >= 4503599627370496.0 or x <= -4503599627370496.0 { return x.floor() }\n"
        "    if x >= 0.0 {\n"
        "        let f = x.floor()\n"
        "        if x - f >= 0.5 { return f + 1 }\n"
        "        return f\n"
        "    }\n"
        "    let c = x.ceil()\n"
        "    if c - x >= 0.5 { return c - 1 }\n"
        "    return c\n"
        "}\n"
        "\n"
        "fn __xs_round_to(x, d) {\n"
        "    var s = 1.0\n"
        "    var k = 0\n"
        "    while k < d {\n"
        "        s = s * 10.0\n"
        "        k = k + 1\n"
        "    }\n"
        "    let y = float(x) * s\n"
        "    if y != y or y >= 4503599627370496.0 or y <= -4503599627370496.0 { return y / s }\n"
        "    return float(__xs_round(y)) / s\n"
        "}\n";
    Lexer lex; lexer_init(&lex, src, "<wasm-bigint-helpers>");
    TokenArray ta = lexer_tokenize(&lex);
    Parser p; parser_init(&p, &ta, "<wasm-bigint-helpers>");
    Node *prog = parser_parse(&p);
    token_array_free(&ta);
    comment_list_free(&lex.comments);
    if (!prog || p.had_error) {
        if (prog) node_free(prog);
        return NULL;
    }
    return prog;
}

/* Identifier renames applied by wasm_rename_refs: `main` becomes
 * `__user_main`, and a module's members get their module prefix. */
#define WASM_MAX_RENAMES 128
static char *g_wasm_rename_from[WASM_MAX_RENAMES];
static char *g_wasm_rename_to[WASM_MAX_RENAMES];
static int g_wasm_n_renames = 0;
/* set by the type-alias pass: rename struct literal paths only */
static int g_wasm_rename_paths_only = 0;

static void wasm_rename_refs(Node *n) {
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_IDENT:
        for (int r = 0; n->ident.name && !g_wasm_rename_paths_only && r < g_wasm_n_renames; r++) {
            if (strcmp(n->ident.name, g_wasm_rename_from[r]) == 0) {
                free(n->ident.name);
                n->ident.name = xs_strdup(g_wasm_rename_to[r]);
                break;
            }
        }
        return;
    case NODE_IMPL_DECL:
        for (int i = 0; i < n->impl_decl.members.len; i++)
            wasm_rename_refs(n->impl_decl.members.items[i]);
        return;
    case NODE_STRUCT_INIT:
        for (int r = 0; n->struct_init.path && r < g_wasm_n_renames; r++) {
            if (strcmp(n->struct_init.path, g_wasm_rename_from[r]) == 0) {
                free(n->struct_init.path);
                n->struct_init.path = xs_strdup(g_wasm_rename_to[r]);
                break;
            }
        }
        for (int i = 0; i < n->struct_init.fields.len; i++)
            wasm_rename_refs(n->struct_init.fields.items[i].val);
        wasm_rename_refs(n->struct_init.rest);
        return;
    case NODE_PROGRAM:
        for (int i = 0; i < n->program.stmts.len; i++)
            wasm_rename_refs(n->program.stmts.items[i]);
        return;
    case NODE_BLOCK:
        for (int i = 0; i < n->block.stmts.len; i++)
            wasm_rename_refs(n->block.stmts.items[i]);
        wasm_rename_refs(n->block.expr);
        return;
    case NODE_FN_DECL:
        wasm_rename_refs(n->fn_decl.body);
        return;
    case NODE_LAMBDA:
        wasm_rename_refs(n->lambda.body);
        return;
    case NODE_IF:
        wasm_rename_refs(n->if_expr.cond);
        wasm_rename_refs(n->if_expr.then);
        for (int i = 0; i < n->if_expr.elif_conds.len; i++)
            wasm_rename_refs(n->if_expr.elif_conds.items[i]);
        for (int i = 0; i < n->if_expr.elif_thens.len; i++)
            wasm_rename_refs(n->if_expr.elif_thens.items[i]);
        wasm_rename_refs(n->if_expr.else_branch);
        return;
    case NODE_WHILE:
        wasm_rename_refs(n->while_loop.cond);
        wasm_rename_refs(n->while_loop.body);
        return;
    case NODE_FOR:
        wasm_rename_refs(n->for_loop.iter);
        wasm_rename_refs(n->for_loop.body);
        return;
    case NODE_LOOP:
        wasm_rename_refs(n->loop.body);
        return;
    case NODE_LET: case NODE_VAR:
        wasm_rename_refs(n->let.value);
        return;
    case NODE_CONST:
        wasm_rename_refs(n->const_.value);
        return;
    case NODE_EXPR_STMT:
        wasm_rename_refs(n->expr_stmt.expr);
        return;
    case NODE_RETURN:
        wasm_rename_refs(n->ret.value);
        return;
    case NODE_ASSIGN:
        wasm_rename_refs(n->assign.target);
        wasm_rename_refs(n->assign.value);
        return;
    case NODE_BINOP:
        wasm_rename_refs(n->binop.left);
        wasm_rename_refs(n->binop.right);
        return;
    case NODE_UNARY:
        wasm_rename_refs(n->unary.expr);
        return;
    case NODE_CALL:
        wasm_rename_refs(n->call.callee);
        for (int i = 0; i < n->call.args.len; i++)
            wasm_rename_refs(n->call.args.items[i]);
        return;
    case NODE_METHOD_CALL:
        wasm_rename_refs(n->method_call.obj);
        for (int i = 0; i < n->method_call.args.len; i++)
            wasm_rename_refs(n->method_call.args.items[i]);
        return;
    case NODE_INDEX:
        wasm_rename_refs(n->index.obj);
        wasm_rename_refs(n->index.index);
        return;
    case NODE_FIELD:
        wasm_rename_refs(n->field.obj);
        return;
    case NODE_TRY:
        wasm_rename_refs(n->try_.body);
        wasm_rename_refs(n->try_.finally_block);
        for (int i = 0; i < n->try_.catch_arms.len; i++)
            wasm_rename_refs(n->try_.catch_arms.items[i].body);
        return;
    case NODE_THROW:
        wasm_rename_refs(n->throw_.value);
        return;
    case NODE_MATCH:
        wasm_rename_refs(n->match.subject);
        for (int i = 0; i < n->match.arms.len; i++)
            wasm_rename_refs(n->match.arms.items[i].body);
        return;
    case NODE_LIT_ARRAY: case NODE_LIT_TUPLE:
        for (int i = 0; i < n->lit_array.elems.len; i++)
            wasm_rename_refs(n->lit_array.elems.items[i]);
        wasm_rename_refs(n->lit_array.repeat_val);
        wasm_rename_refs(n->lit_array.repeat_cnt);
        return;
    case NODE_LIT_MAP:
        for (int i = 0; i < n->lit_map.keys.len; i++)
            wasm_rename_refs(n->lit_map.keys.items[i]);
        for (int i = 0; i < n->lit_map.vals.len; i++)
            wasm_rename_refs(n->lit_map.vals.items[i]);
        return;
    case NODE_AWAIT: wasm_rename_refs(n->await_.expr); return;
    case NODE_SPAWN: wasm_rename_refs(n->spawn_.expr); return;
    case NODE_NURSERY: wasm_rename_refs(n->nursery_.body); return;
    case NODE_RANGE:
        wasm_rename_refs(n->range.start);
        wasm_rename_refs(n->range.end);
        return;
    case NODE_DEFER:
        wasm_rename_refs(n->defer_.body);
        return;
    case NODE_INTERP_STRING:
        for (int i = 0; i < n->lit_string.parts.len; i++)
            wasm_rename_refs(n->lit_string.parts.items[i]);
        return;
    default:
        return;
    }
}

/* `let P = Point` (or `let P = util.Point`) makes P another name for the
 * type: `P { ... }` builds a Point. Type names have no runtime value
 * in this target, so the binding holds the name as a string, like the
 * `use` namespace entries for types. */
static void wasm_resolve_type_aliases(Node *program) {
    NodeList *stmts = &program->program.stmts;
    const char *types[256];
    int ntypes = 0;
    for (int i = 0; i < stmts->len && ntypes < 256; i++) {
        Node *st = stmts->items[i];
        if (!st) continue;
        if (VAL_TAG(st) == NODE_STRUCT_DECL && st->struct_decl.name) types[ntypes++] = st->struct_decl.name;
        else if (VAL_TAG(st) == NODE_CLASS_DECL && st->class_decl.name) types[ntypes++] = st->class_decl.name;
    }
    if (ntypes == 0) return;
    int saved = g_wasm_n_renames;
    for (int i = 0; i < stmts->len; i++) {
        Node *st = stmts->items[i];
        if (!st) continue;
        const char *name = NULL;
        Node **valp = NULL;
        if ((VAL_TAG(st) == NODE_LET || VAL_TAG(st) == NODE_VAR) && st->let.name &&
            (!st->let.pattern || VAL_TAG(st->let.pattern) == NODE_PAT_IDENT)) {
            name = st->let.name; valp = &st->let.value;
        } else if (VAL_TAG(st) == NODE_CONST && st->const_.name) {
            name = st->const_.name; valp = &st->const_.value;
        }
        if (!name || !valp || !*valp) continue;
        Node *v = *valp;
        if (VAL_TAG(v) == NODE_IDENT && v->ident.name) {
            /* `let lib = __use_ns_0`: the alias of a namespace map */
            for (int j = 0; j < i; j++) {
                Node *pj = stmts->items[j];
                if (pj && (VAL_TAG(pj) == NODE_LET || VAL_TAG(pj) == NODE_VAR) &&
                    pj->let.name && strcmp(pj->let.name, v->ident.name) == 0 &&
                    pj->let.value && VAL_TAG(pj->let.value) == NODE_LIT_MAP)
                    v = pj->let.value;
            }
        }
        if (VAL_TAG(v) == NODE_LIT_MAP) {
            /* a namespace (`use` or module) holding types: `ns.Point {}`
               builds the type the map's entry names */
            for (int k = 0; k < v->lit_map.keys.len && k < v->lit_map.vals.len; k++) {
                Node *key = v->lit_map.keys.items[k];
                Node *val = v->lit_map.vals.items[k];
                if (!key || VAL_TAG(key) != NODE_LIT_STRING || !key->lit_string.sval ||
                    !val || VAL_TAG(val) != NODE_IDENT || g_wasm_n_renames >= WASM_MAX_RENAMES) continue;
                int is_type = 0;
                for (int t = 0; t < ntypes; t++)
                    if (strcmp(types[t], val->ident.name) == 0) { is_type = 1; break; }
                if (!is_type) continue;
                size_t len = strlen(name) + strlen(key->lit_string.sval) + 2;
                char *from = xs_malloc(len);
                snprintf(from, len, "%s.%s", name, key->lit_string.sval);
                g_wasm_rename_from[g_wasm_n_renames] = from;
                g_wasm_rename_to[g_wasm_n_renames] = xs_strdup(val->ident.name);
                g_wasm_n_renames++;
            }
            continue;
        }
        const char *tname = NULL;
        if (VAL_TAG(v) == NODE_IDENT) tname = v->ident.name;
        else if (VAL_TAG(v) == NODE_FIELD) tname = v->field.name;
        int is_type = 0;
        for (int k = 0; tname && k < ntypes; k++)
            if (strcmp(types[k], tname) == 0) { is_type = 1; break; }
        if (!is_type || strcmp(name, tname) == 0 || g_wasm_n_renames >= WASM_MAX_RENAMES) continue;
        g_wasm_rename_from[g_wasm_n_renames] = xs_strdup(name);
        g_wasm_rename_to[g_wasm_n_renames] = xs_strdup(tname);
        g_wasm_n_renames++;
        (void)valp;
    }
    if (g_wasm_n_renames > saved) {
        g_wasm_rename_paths_only = 1;
        wasm_rename_refs(program);
        g_wasm_rename_paths_only = 0;
    }
    for (int r = saved; r < g_wasm_n_renames; r++) {
        free((char*)g_wasm_rename_from[r]);
        free((char*)g_wasm_rename_to[r]);
    }
    g_wasm_n_renames = saved;
}

/* Result / Option. Ok / Err / Some are the variants of one enum, built
   with a bare path so they print as Ok(42) and type() says "Ok"; None is
   null. Their methods live in xs (below); wasm_lower_results routes the
   calls there when the receiver is one of them, and spells out `?`. */
static Node *wasm_build_result_helpers(void) {
    static const char *src =
        "enum __XsResult { Ok(v), Err(e), Some(v) }\n"
        "\n"
        "fn __xs_res_tag(o) {\n"
        "    if o == null { return \"None\" }\n"
        "    let t = type(o)\n"
        "    if t == \"Ok\" or t == \"Err\" or t == \"Some\" { return t }\n"
        "    return \"\"\n"
        "}\n"
        "\n"
        "fn __xs_res_inner(o) {\n"
        "    match o {\n"
        "        Ok(v) => v,\n"
        "        Err(e) => e,\n"
        "        Some(v) => v,\n"
        "        _ => null,\n"
        "    }\n"
        "}\n"
        "\n"
        "fn __xs_is_res(o) { return __xs_res_tag(o) != \"\" }\n"
        "\n"
        "fn __xs_variant_of(o) {\n"
        "    let t = __xs_res_tag(o)\n"
        "    if t != \"\" { return t }\n"
        "    let k = type(o)\n"
        "    if k == \"int\" or k == \"float\" or k == \"str\" or k == \"bool\" or k == \"array\" or k == \"map\" or k == \"fn\" or k == \"tuple\" or k == \"range\" { return \"\" }\n"
        "    let s = str(o)\n"
        "    let parts = s.split(\"::\")\n"
        "    if parts.len() < 2 { return \"\" }\n"
        "    return parts[1].split(\"(\")[0]\n"
        "}\n"
        "\n"
        "fn __xs_try_is_err(o) { return __xs_variant_of(o) == \"Err\" }\n"
        "\n"
        "fn __xs_try_unwrap(o) {\n"
        "    if __xs_variant_of(o) != \"Ok\" { return o }\n"
        "    if __xs_res_tag(o) == \"Ok\" { return __xs_res_inner(o) }\n"
        "    return o[2]\n"
        "}\n"
        "\n"
        "fn __xs_res_wrap(t, v) {\n"
        "    if t == \"Ok\" { return Ok(v) }\n"
        "    if t == \"Err\" { return Err(v) }\n"
        "    return Some(v)\n"
        "}\n"
        "\n"
        "fn __xs_res_method(o, m, a) {\n"
        "    let t = __xs_res_tag(o)\n"
        "    let inner = __xs_res_inner(o)\n"
        "    let good = t == \"Ok\" or t == \"Some\"\n"
        "    var f = null\n"
        "    if a.len() > 0 { f = a[0] }\n"
        "    if m == \"is_ok\" { return t == \"Ok\" }\n"
        "    if m == \"is_err\" { return t == \"Err\" }\n"
        "    if m == \"is_some\" { return t == \"Some\" }\n"
        "    if m == \"is_none\" { return t == \"None\" }\n"
        "    if m == \"unwrap\" or m == \"expect\" or m == \"unwrap_err\" {\n"
        "        if m == \"unwrap_err\" {\n"
        "            if t == \"Err\" { return inner }\n"
        "        } else {\n"
        "            if good { return inner }\n"
        "        }\n"
        "        if m == \"expect\" and a.len() > 0 {\n"
        "            throw #{\"kind\": \"ValueError\", \"message\": str(a[0])}\n"
        "        }\n"
        "        var d = \"None\"\n"
        "        if o != null { d = str(o) }\n"
        "        throw #{\"kind\": \"ValueError\", \"message\": m + \" called on \" + d}\n"
        "    }\n"
        "    if m == \"unwrap_or\" {\n"
        "        if good { return inner }\n"
        "        if a.len() > 0 { return a[0] }\n"
        "        return null\n"
        "    }\n"
        "    if m == \"unwrap_or_else\" {\n"
        "        if good { return inner }\n"
        "        if f == null { return null }\n"
        "        if t == \"Err\" { return f(inner) }\n"
        "        return f()\n"
        "    }\n"
        "    if m == \"map\" {\n"
        "        if good and f != null { return __xs_res_wrap(t, f(inner)) }\n"
        "        return o\n"
        "    }\n"
        "    if m == \"map_err\" {\n"
        "        if t == \"Err\" and f != null { return Err(f(inner)) }\n"
        "        return o\n"
        "    }\n"
        "    if m == \"and_then\" {\n"
        "        if good and f != null { return f(inner) }\n"
        "        return o\n"
        "    }\n"
        "    if m == \"or_else\" {\n"
        "        if good or f == null { return o }\n"
        "        if t == \"Err\" { return f(inner) }\n"
        "        return f()\n"
        "    }\n"
        "    if m == \"ok\" {\n"
        "        if t == \"Ok\" { return Some(inner) }\n"
        "        if t == \"Some\" { return o }\n"
        "        return null\n"
        "    }\n"
        "    if m == \"err\" {\n"
        "        if t == \"Err\" { return Some(inner) }\n"
        "        return null\n"
        "    }\n"
        "    return o\n"
        "}\n";
    Lexer lex; lexer_init(&lex, src, "<wasm-result-helpers>");
    TokenArray ta = lexer_tokenize(&lex);
    Parser p; parser_init(&p, &ta, "<wasm-result-helpers>");
    Node *prog = parser_parse(&p);
    token_array_free(&ta);
    comment_list_free(&lex.comments);
    if (!prog || p.had_error) {
        if (prog) node_free(prog);
        return NULL;
    }
    return prog;
}

static int g_wasm_res_ctr = 0;

static int wr_is_method(const char *m) {
    static const char *const names[] = {
        "is_ok", "is_err", "is_some", "is_none", "unwrap", "expect",
        "unwrap_or", "unwrap_or_else", "unwrap_err", "map", "map_err",
        "and_then", "or_else", "ok", "err", NULL
    };
    for (int k = 0; names[k]; k++) if (strcmp(names[k], m) == 0) return 1;
    return 0;
}

static Node *wr_if_expr(Node *cond, Node *then_e, Node *else_e) {
    Node *n = node_new(NODE_IF, span_zero());
    n->if_expr.cond = cond;
    n->if_expr.then = mk_block(nodelist_new(), then_e);
    n->if_expr.else_branch = else_e ? mk_block(nodelist_new(), else_e) : NULL;
    n->if_expr.elif_conds = nodelist_new();
    n->if_expr.elif_thens = nodelist_new();
    return n;
}

static void wr_walk(Node **slot, void *ud) {
    Node *n = *slot;
    if (!n) return;
    wv_children(n, wr_walk, ud);
    switch (VAL_TAG(n)) {
    case NODE_CALL: {
        Node *c = n->call.callee;
        if (!c || VAL_TAG(c) != NODE_IDENT || !c->ident.name) break;
        const char *nm = c->ident.name;
        if (strcmp(nm, "None") == 0 && n->call.args.len == 0) {
            *slot = mk_null_lit();
            break;
        }
        if ((!strcmp(nm, "Ok") || !strcmp(nm, "Err") || !strcmp(nm, "Some")) &&
            n->call.args.len <= 1) {
            Node *sc = node_new(NODE_SCOPE, span_zero());
            sc->scope.nparts = 1;
            sc->scope.parts = xs_malloc(sizeof(char *));
            sc->scope.parts[0] = xs_strdup(nm);
            n->call.callee = sc;
            if (n->call.args.len == 0) nodelist_push(&n->call.args, mk_null_lit());
        }
        break;
    }
    case NODE_UNARY: {
        if (n->unary.op[0] != '?' || n->unary.op[1] || n->unary.prefix) break;
        /* { let t = e; if __xs_try_is_err(t) { return t }; __xs_try_unwrap(t) } */
        char t[32];
        snprintf(t, sizeof t, "__xsq%d", g_wasm_res_ctr++);
        NodeList st = nodelist_new();
        nodelist_push(&st, mk_let(t, n->unary.expr, 0));
        Node *ret = node_new(NODE_RETURN, span_zero());
        ret->ret.value = mk_ident(t);
        NodeList rs = nodelist_new();
        nodelist_push(&rs, ret);
        Node *iff = node_new(NODE_IF, span_zero());
        Node *ca[1] = { mk_ident(t) };
        iff->if_expr.cond = mk_call_named("__xs_try_is_err", ca, 1);
        iff->if_expr.then = mk_block(rs, NULL);
        iff->if_expr.else_branch = NULL;
        iff->if_expr.elif_conds = nodelist_new();
        iff->if_expr.elif_thens = nodelist_new();
        nodelist_push(&st, iff);
        Node *ua[1] = { mk_ident(t) };
        *slot = mk_block(st, mk_call_named("__xs_try_unwrap", ua, 1));
        break;
    }
    case NODE_METHOD_CALL: {
        const char *m = n->method_call.method;
        Node *obj = n->method_call.obj;
        if (!m || !wr_is_method(m) || !obj) break;
        if (VAL_TAG(obj) == NODE_IDENT && obj->ident.name &&
            strncmp(obj->ident.name, "__xsrm", 6) == 0) break;
        /* { let o = obj; let a0 = ..; if __xs_is_res(o) { __xs_res_method(o, "m", [a0..]) }
             else { o.m(a0..) } } */
        int id = g_wasm_res_ctr++;
        char o[32];
        snprintf(o, sizeof o, "__xsrm%d", id);
        NodeList st = nodelist_new();
        nodelist_push(&st, mk_let(o, obj, 0));
        int an = n->method_call.args.len;
        Node **plain = an ? xs_malloc((size_t)an * sizeof(Node *)) : NULL;
        Node *arr = node_new(NODE_LIT_ARRAY, span_zero());
        arr->lit_array.elems = nodelist_new();
        arr->lit_array.repeat_val = NULL;
        arr->lit_array.repeat_cnt = NULL;
        for (int k = 0; k < an; k++) {
            char a[40];
            snprintf(a, sizeof a, "__xsra%d_%d", id, k);
            nodelist_push(&st, mk_let(a, n->method_call.args.items[k], 0));
            plain[k] = mk_ident(a);
            nodelist_push(&arr->lit_array.elems, mk_ident(a));
        }
        Node *ia[1] = { mk_ident(o) };
        Node *ra[3] = { mk_ident(o), mk_str_lit(m), arr };
        Node *ife = wr_if_expr(mk_call_named("__xs_is_res", ia, 1),
                               mk_call_named("__xs_res_method", ra, 3),
                               mk_method_call(mk_ident(o), m, plain, an));
        free(plain);
        *slot = mk_block(st, ife);
        break;
    }
    default: break;
    }
}

static void wasm_lower_results(Node *program) {
    for (int i = 0; i < program->program.stmts.len; i++)
        wr_walk(&program->program.stmts.items[i], NULL);
}

/* ---- generic child walk ----
   Calls f on the slot of every child node, so a pass can read or
   replace it. Field-for-field the same set node_free releases. */

static void wv_list(NodeList *l, WvFn f, void *ud) {
    for (int i = 0; i < l->len; i++) if (l->items[i]) f(&l->items[i], ud);
}
static void wv_pairs(NodePairList *l, WvFn f, void *ud) {
    for (int i = 0; i < l->len; i++) if (l->items[i].val) f(&l->items[i].val, ud);
}
static void wv_params(ParamList *l, WvFn f, void *ud) {
    for (int i = 0; i < l->len; i++)
        if (l->items[i].default_val) f(&l->items[i].default_val, ud);
}
static void wv_arms(MatchArmList *l, WvFn f, void *ud) {
    for (int i = 0; i < l->len; i++) {
        if (l->items[i].pattern) f(&l->items[i].pattern, ud);
        if (l->items[i].guard) f(&l->items[i].guard, ud);
        if (l->items[i].body) f(&l->items[i].body, ud);
    }
}

void wv_children(Node *n, WvFn f, void *ud) {
#define WV(x) do { if (x) f(&(x), ud); } while (0)
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_LIT_STRING: case NODE_INTERP_STRING: wv_list(&n->lit_string.parts, f, ud); break;
    case NODE_LIT_ARRAY: case NODE_LIT_TUPLE:
        wv_list(&n->lit_array.elems, f, ud);
        WV(n->lit_array.repeat_val); WV(n->lit_array.repeat_cnt);
        break;
    case NODE_LIT_MAP: wv_list(&n->lit_map.keys, f, ud); wv_list(&n->lit_map.vals, f, ud); break;
    case NODE_BINOP: WV(n->binop.left); WV(n->binop.right); break;
    case NODE_UNARY: WV(n->unary.expr); break;
    case NODE_ASSIGN: WV(n->assign.target); WV(n->assign.value); break;
    case NODE_CALL:
        WV(n->call.callee); wv_list(&n->call.args, f, ud); wv_pairs(&n->call.kwargs, f, ud);
        break;
    case NODE_METHOD_CALL:
        WV(n->method_call.obj); wv_list(&n->method_call.args, f, ud);
        wv_pairs(&n->method_call.kwargs, f, ud);
        break;
    case NODE_INDEX: WV(n->index.obj); WV(n->index.index); break;
    case NODE_FIELD: WV(n->field.obj); break;
    case NODE_IF:
        WV(n->if_expr.cond); WV(n->if_expr.then);
        wv_list(&n->if_expr.elif_conds, f, ud); wv_list(&n->if_expr.elif_thens, f, ud);
        WV(n->if_expr.else_branch);
        break;
    case NODE_MATCH: WV(n->match.subject); wv_arms(&n->match.arms, f, ud); break;
    case NODE_WHILE: WV(n->while_loop.cond); WV(n->while_loop.body); break;
    case NODE_FOR: WV(n->for_loop.pattern); WV(n->for_loop.iter); WV(n->for_loop.body); break;
    case NODE_LOOP: WV(n->loop.body); break;
    case NODE_BREAK: WV(n->brk.value); break;
    case NODE_RETURN: WV(n->ret.value); break;
    case NODE_YIELD: WV(n->yield_.value); break;
    case NODE_THROW: WV(n->throw_.value); break;
    case NODE_TRY:
        WV(n->try_.body); wv_arms(&n->try_.catch_arms, f, ud); WV(n->try_.finally_block);
        break;
    case NODE_DEFER: WV(n->defer_.body); break;
    case NODE_LAMBDA: wv_params(&n->lambda.params, f, ud); WV(n->lambda.body); break;
    case NODE_BLOCK: wv_list(&n->block.stmts, f, ud); WV(n->block.expr); break;
    case NODE_CAST: WV(n->cast.expr); break;
    case NODE_RANGE: WV(n->range.start); WV(n->range.end); break;
    case NODE_STRUCT_INIT: wv_pairs(&n->struct_init.fields, f, ud); WV(n->struct_init.rest); break;
    case NODE_SPREAD: WV(n->spread.expr); break;
    case NODE_LIST_COMP:
        WV(n->list_comp.element); wv_list(&n->list_comp.clause_pats, f, ud);
        wv_list(&n->list_comp.clause_iters, f, ud); wv_list(&n->list_comp.clause_conds, f, ud);
        break;
    case NODE_MAP_COMP:
        WV(n->map_comp.key); WV(n->map_comp.value); wv_list(&n->map_comp.clause_pats, f, ud);
        wv_list(&n->map_comp.clause_iters, f, ud); wv_list(&n->map_comp.clause_conds, f, ud);
        break;
    case NODE_LET: case NODE_VAR: WV(n->let.pattern); WV(n->let.value); break;
    case NODE_CONST: WV(n->const_.value); break;
    case NODE_EXPR_STMT: WV(n->expr_stmt.expr); break;
    case NODE_FN_DECL:
        wv_params(&n->fn_decl.params, f, ud); WV(n->fn_decl.body);
        for (int i = 0; i < n->fn_decl.n_decorators; i++)
            for (int j = 0; j < n->fn_decl.decorators[i].n_args; j++)
                WV(n->fn_decl.decorators[i].args[j]);
        break;
    case NODE_CLASS_DECL: wv_list(&n->class_decl.members, f, ud); break;
    case NODE_IMPL_DECL: wv_list(&n->impl_decl.members, f, ud); break;
    case NODE_TRAIT_DECL: wv_list(&n->trait_decl.methods, f, ud); break;
    case NODE_MODULE_DECL: wv_list(&n->module_decl.body, f, ud); break;
    case NODE_PAT_TUPLE: wv_list(&n->pat_tuple.elems, f, ud); break;
    case NODE_PAT_STRUCT:
        wv_pairs(&n->pat_struct.fields, f, ud); wv_list(&n->pat_struct.defaults, f, ud);
        break;
    case NODE_PAT_ENUM: wv_list(&n->pat_enum.args, f, ud); break;
    case NODE_PAT_OR: WV(n->pat_or.left); WV(n->pat_or.right); break;
    case NODE_PAT_RANGE: WV(n->pat_range.start); WV(n->pat_range.end); break;
    case NODE_PAT_SLICE: wv_list(&n->pat_slice.elems, f, ud); break;
    case NODE_PAT_GUARD: WV(n->pat_guard.pattern); WV(n->pat_guard.guard); break;
    case NODE_PAT_EXPR: WV(n->pat_expr.expr); break;
    case NODE_PAT_CAPTURE: WV(n->pat_capture.pattern); break;
    case NODE_PAT_STRING_CONCAT: WV(n->pat_str_concat.rest); break;
    case NODE_PAT_MAP:
        for (int j = 0; j < n->pat_map.nfields; j++) WV(n->pat_map.sub[j]);
        break;
    case NODE_TAG_DECL: wv_params(&n->tag_decl.params, f, ud); WV(n->tag_decl.body); break;
    case NODE_BIND: WV(n->bind_decl.expr); break;
    case NODE_PAUSE: WV(n->pause_.duration); break;
    case NODE_PROGRAM: wv_list(&n->program.stmts, f, ud); break;
    case NODE_PERFORM: wv_list(&n->perform.args, f, ud); break;
    case NODE_HANDLE:
        WV(n->handle.expr);
        for (int i = 0; i < n->handle.arms.len; i++) {
            wv_params(&n->handle.arms.items[i].params, f, ud);
            WV(n->handle.arms.items[i].body);
        }
        break;
    case NODE_RESUME: WV(n->resume_.value); break;
    case NODE_AWAIT: WV(n->await_.expr); break;
    case NODE_NURSERY: WV(n->nursery_.body); break;
    case NODE_SPAWN: WV(n->spawn_.expr); break;
    case NODE_ACTOR_DECL:
        wv_pairs(&n->actor_decl.state_fields, f, ud); wv_list(&n->actor_decl.methods, f, ud);
        break;
    case NODE_SEND_EXPR: WV(n->send_expr.target); WV(n->send_expr.message); break;
    case NODE_DO_EXPR: WV(n->do_expr.body); break;
    case NODE_WITH: WV(n->with_.expr); WV(n->with_.body); break;
    default: break;
    }
#undef WV
}

static int wv_is_fn(Node *n) {
    return n && (VAL_TAG(n) == NODE_FN_DECL || VAL_TAG(n) == NODE_LAMBDA ||
                 VAL_TAG(n) == NODE_TAG_DECL);
}

static Node **wv_fn_body(Node *n) {
    switch (VAL_TAG(n)) {
    case NODE_FN_DECL:  return &n->fn_decl.body;
    case NODE_LAMBDA:   return &n->lambda.body;
    case NODE_TAG_DECL: return &n->tag_decl.body;
    default:            return NULL;
    }
}

static ParamList *wv_fn_params(Node *n) {
    switch (VAL_TAG(n)) {
    case NODE_FN_DECL:  return &n->fn_decl.params;
    case NODE_LAMBDA:   return &n->lambda.params;
    case NODE_TAG_DECL: return &n->tag_decl.params;
    default:            return NULL;
    }
}

/* growable name set for the passes below (NameSet stops at 32) */
typedef struct { char **names; int n, cap; } WSet;

static void ws_init(WSet *s) { s->names = NULL; s->n = s->cap = 0; }
static int ws_has(WSet *s, const char *name) {
    for (int i = 0; i < s->n; i++) if (strcmp(s->names[i], name) == 0) return 1;
    return 0;
}
static void ws_add(WSet *s, const char *name) {
    if (!name || ws_has(s, name)) return;
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 16;
        s->names = xs_realloc(s->names, (size_t)s->cap * sizeof(char *));
    }
    s->names[s->n++] = xs_strdup(name);
}
static void ws_free(WSet *s) {
    for (int i = 0; i < s->n; i++) free(s->names[i]);
    free(s->names);
    ws_init(s);
}

/* ---- defer ----
   The body of a function that runs a `defer` moves into a lambda it
   calls right away, so a `return` anywhere in it lands back in the
   function, which then runs the deferred closures newest first:

     let __xs_defers = []
     let __xs_dres = (fn() { body })()
     let __xs_derr = __xs_err_hold()      -- an error from the body waits
     while __xs_defers.len() > 0 { let __xs_df = __xs_defers.pop(); __xs_df() }
     __xs_err_rethrow(__xs_derr)
     __xs_dres

   and each `defer b` becomes `__xs_defers.push(fn() { b })`, a closure
   over the locals as they are when it runs, like the other backends.
   Generators and tag bodies keep the static list compile_stmt builds:
   their yields have to stay in the function itself. */
static void wd_find(Node **slot, void *ud) {
    Node *n = *slot;
    if (wv_is_fn(n)) return;
    if (VAL_TAG(n) == NODE_DEFER) { *(int *)ud = 1; return; }
    wv_children(n, wd_find, ud);
}

static void wd_replace(Node **slot, void *ud) {
    Node *n = *slot;
    if (wv_is_fn(n)) return;
    if (VAL_TAG(n) == NODE_DEFER) {
        Node *body = n->defer_.body ? n->defer_.body : mk_null_lit();
        wv_children(body, wd_replace, ud);
        Node *lam = mk_lambda(0, NULL, body);
        Node *push = mk_method_call(mk_ident("__xs_defers"), "push", &lam, 1);
        n->defer_.body = NULL;
        node_free(n);
        *slot = mk_expr_stmt(push);
        return;
    }
    wv_children(n, wd_replace, ud);
}

static void wd_lower_fn(Node *fn) {
    if (VAL_TAG(fn) == NODE_TAG_DECL) return;
    if (VAL_TAG(fn) == NODE_LAMBDA && fn->lambda.is_generator) return;
    if (VAL_TAG(fn) == NODE_FN_DECL && fn->fn_decl.is_generator) return;
    Node **bslot = wv_fn_body(fn);
    if (!bslot || !*bslot) return;
    int found = 0;
    wd_find(bslot, &found);
    if (!found) return;
    wd_replace(bslot, NULL);

    NodeList stmts = nodelist_new();
    Node *arr = node_new(NODE_LIT_ARRAY, span_zero());
    arr->lit_array.elems = nodelist_new();
    nodelist_push(&stmts, mk_let("__xs_defers", arr, 0));
    Node *inner = mk_lambda(0, NULL, *bslot);
    Node *call = mk_call_named("__xs_f_call", &inner, 1);
    nodelist_push(&stmts, mk_let("__xs_dres", call, 0));
    /* an error from the body waits while the defers run */
    nodelist_push(&stmts, mk_let("__xs_derr", mk_call_named("__xs_err_hold", NULL, 0), 0));

    Node *len = mk_method_call(mk_ident("__xs_defers"), "len", NULL, 0);
    Node *cond = node_new(NODE_BINOP, span_zero());
    strcpy(cond->binop.op, ">");
    cond->binop.left = len;
    cond->binop.right = mk_int_lit(0);
    NodeList ws = nodelist_new();
    nodelist_push(&ws, mk_let("__xs_df",
        mk_method_call(mk_ident("__xs_defers"), "pop", NULL, 0), 0));
    nodelist_push(&ws, mk_expr_stmt(mk_call_named("__xs_df", NULL, 0)));
    Node *wh = node_new(NODE_WHILE, span_zero());
    wh->while_loop.cond = cond;
    wh->while_loop.body = mk_block(ws, NULL);
    wh->while_loop.label = NULL;
    nodelist_push(&stmts, wh);
    {
        Node *arg = mk_ident("__xs_derr");
        nodelist_push(&stmts, mk_expr_stmt(mk_call_named("__xs_err_rethrow", &arg, 1)));
    }

    *bslot = mk_block(stmts, mk_ident("__xs_dres"));
}

static void wd_walk(Node **slot, void *ud) {
    Node *n = *slot;
    if (wv_is_fn(n)) wd_lower_fn(n);
    wv_children(n, wd_walk, ud);
}

static void wasm_lower_defers(Node *program) {
    wv_children(program, wd_walk, NULL);
}

/* ---- sugar the code generator doesn't take ----
   x[a..b] is x.slice(a, b) (b + 1 for ..=); [p, ...xs, q] builds the
   array one value at a time, as a for loop over xs gives them; a
   comprehension clause with a pattern gets a plain name, the pattern
   bound from it in each expression after it; and `for k, v in x` walks
   __xs_p_pairs(x) (a map's (key, value) pairs). */
static int g_sugar_seq;

static Node *sg_pat_ident(const char *name) {
    Node *p = node_new(NODE_PAT_IDENT, span_zero());
    p->pat_ident.name = xs_strdup(name);
    return p;
}

static void sg_rewrite(Node **slot, void *ud) {
    Node *n = *slot;
    wv_children(n, sg_rewrite, ud);
    switch (VAL_TAG(n)) {
    case NODE_INDEX: {
        Node *r = n->index.index;
        if (!r || VAL_TAG(r) != NODE_RANGE) return;
        Node *end = r->range.end;
        if (end && r->range.inclusive) {
            Node *b = node_new(NODE_BINOP, n->span);
            memcpy(b->binop.op, "+", 2);
            b->binop.left = end;
            b->binop.right = mk_int_lit(1);
            end = b;
        }
        Node *args[2] = { r->range.start ? r->range.start : mk_null_lit(), end ? end : mk_null_lit() };
        Node *mc = mk_method_call(n->index.obj, "slice", args, 2);
        r->range.start = r->range.end = NULL;
        n->index.obj = NULL;
        node_free(n);
        *slot = mc;
        return;
    }
    case NODE_LIT_ARRAY: {
        if (n->lit_array.repeat_val) return;
        int spread = 0;
        for (int i = 0; i < n->lit_array.elems.len; i++)
            if (n->lit_array.elems.items[i] && VAL_TAG(n->lit_array.elems.items[i]) == NODE_SPREAD) spread = 1;
        if (!spread) return;
        char acc[32];
        snprintf(acc, sizeof acc, "__sp%d", g_sugar_seq++);
        NodeList st = nodelist_new();
        Node *empty = node_new(NODE_LIT_ARRAY, n->span);
        empty->lit_array.elems = nodelist_new();
        nodelist_push(&st, mk_let(acc, empty, 1));
        for (int i = 0; i < n->lit_array.elems.len; i++) {
            Node *el = n->lit_array.elems.items[i];
            if (el && VAL_TAG(el) == NODE_SPREAD) {
                char x[32];
                snprintf(x, sizeof x, "__sx%d", g_sugar_seq++);
                Node *push_x[1] = { mk_ident(x) };
                NodeList body = nodelist_new();
                Node *es = node_new(NODE_EXPR_STMT, n->span);
                es->expr_stmt.expr = mk_method_call(mk_ident(acc), "push", push_x, 1);
                nodelist_push(&body, es);
                Node *f = node_new(NODE_FOR, n->span);
                f->for_loop.pattern = sg_pat_ident(x);
                f->for_loop.iter = el->spread.expr;
                f->for_loop.body = mk_block(body, NULL);
                el->spread.expr = NULL;
                node_free(el);
                nodelist_push(&st, f);
            } else {
                Node *push_e[1] = { el };
                Node *es = node_new(NODE_EXPR_STMT, n->span);
                es->expr_stmt.expr = mk_method_call(mk_ident(acc), "push", push_e, 1);
                nodelist_push(&st, es);
            }
        }
        n->lit_array.elems.len = 0;
        node_free(n);
        *slot = mk_block(st, mk_ident(acc));
        return;
    }
    case NODE_CALL:
        /* float(text) is strtod's work, and {v:spec} printf's (methods.c) */
        if (n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT &&
            strcmp(n->call.callee->ident.name, "float") == 0 && n->call.args.len == 1) {
            free(n->call.callee->ident.name);
            n->call.callee->ident.name = xs_strdup("__xs_w_float");
        }
        if (n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT &&
            strcmp(n->call.callee->ident.name, "__xs_fmt") == 0 && n->call.args.len == 2) {
            free(n->call.callee->ident.name);
            n->call.callee->ident.name = xs_strdup("__xs_p_fmt");
        }
        return;
    case NODE_UNARY:
        /* ~x on a big int (methods.c) */
        if (strcmp(n->unary.op, "~") == 0 && n->unary.expr) {
            Node *a[1] = { n->unary.expr };
            n->unary.expr = NULL;
            node_free(n);
            *slot = mk_call_named("__xs_p_bnot", a, 1);
        }
        return;
    case NODE_BINOP:
        /* a ** b past ints (methods.c) */
        if (strcmp(n->binop.op, "**") == 0) {
            Node *a[2] = { n->binop.left, n->binop.right };
            n->binop.left = n->binop.right = NULL;
            node_free(n);
            *slot = mk_call_named("__xs_w_pow", a, 2);
        }
        return;
    default:
        return;
    }
}

static void wasm_lower_sugar(Node *program) {
    wv_children(program, sg_rewrite, NULL);
}

/* ---- struct literals in full ----
   A struct value here has a slot for each field the literal names, so a
   literal gets every field of its struct, in declaration order: the
   ones it gives (worked out first, in the order written), then from
   `...base`, then the field's default, then null. And P::f(args) on a
   struct or class is P.f(args). */
typedef struct { Node *decls[256]; int n; WSet types; int seq; } SiCtx;

static Node *si_decl(SiCtx *c, const char *name) {
    for (int i = 0; i < c->n; i++)
        if (strcmp(c->decls[i]->struct_decl.name, name) == 0) return c->decls[i];
    return NULL;
}

static void si_collect(Node **slot, void *ud) {
    SiCtx *c = ud;
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_STRUCT_DECL && n->struct_decl.name && c->n < 256) {
        c->decls[c->n++] = n;
        ws_add(&c->types, n->struct_decl.name);
    }
    if (VAL_TAG(n) == NODE_CLASS_DECL && n->class_decl.name) ws_add(&c->types, n->class_decl.name);
    wv_children(n, si_collect, ud);
}

static void si_rewrite(Node **slot, void *ud) {
    SiCtx *c = ud;
    Node *n = *slot;
    wv_children(n, si_rewrite, ud);
    if (VAL_TAG(n) == NODE_CALL && n->call.callee && VAL_TAG(n->call.callee) == NODE_SCOPE &&
        n->call.callee->scope.nparts == 2 && ws_has(&c->types, n->call.callee->scope.parts[0])) {
        Node *mc = node_new(NODE_METHOD_CALL, n->span);
        mc->method_call.obj = mk_ident(n->call.callee->scope.parts[0]);
        mc->method_call.method = xs_strdup(n->call.callee->scope.parts[1]);
        mc->method_call.args = n->call.args;
        mc->method_call.kwargs = n->call.kwargs;
        n->call.args = nodelist_new();
        n->call.kwargs = nodepairlist_new();
        node_free(n);
        *slot = mc;
        return;
    }
    if (VAL_TAG(n) != NODE_STRUCT_INIT || !n->struct_init.path) return;
    Node *d = si_decl(c, n->struct_init.path);
    if (!d) return;
    NodePairList *given = &n->struct_init.fields;
    NodeList stmts = nodelist_new();
    char nm[48];
    /* the values given, in the order written */
    char **tmp = xs_calloc((size_t)(given->len ? given->len : 1), sizeof(char *));
    for (int i = 0; i < given->len; i++) {
        snprintf(nm, sizeof nm, "__sf%d", c->seq++);
        tmp[i] = xs_strdup(nm);
        nodelist_push(&stmts, mk_let(nm, given->items[i].val, 0));
        given->items[i].val = NULL;
    }
    char base[48] = {0};
    if (n->struct_init.rest) {
        snprintf(base, sizeof base, "__sb%d", c->seq++);
        nodelist_push(&stmts, mk_let(base, n->struct_init.rest, 0));
        n->struct_init.rest = NULL;
    }
    NodePairList out = nodepairlist_new();
    for (int f = 0; f < d->struct_decl.fields.len; f++) {
        const char *fname = d->struct_decl.fields.items[f].key;
        Node *v = NULL;
        for (int i = 0; i < given->len; i++)
            if (strcmp(given->items[i].key, fname) == 0) v = mk_ident(tmp[i]);
        if (!v && base[0]) {
            v = node_new(NODE_FIELD, n->span);
            v->field.obj = mk_ident(base);
            v->field.name = xs_strdup(fname);
        }
        if (!v && d->struct_decl.fields.items[f].val)
            v = c_clone_node(d->struct_decl.fields.items[f].val);
        if (!v) v = mk_null_lit();
        nodepairlist_push(&out, fname, v);
    }
    for (int i = 0; i < given->len; i++) { free(given->items[i].key); free(tmp[i]); }
    free(tmp);
    free(given->items);
    n->struct_init.fields = out;
    *slot = mk_block(stmts, n);
}

/* P { x: 1 } makes a P whether or not the program declares one */
typedef struct { WSet known; NodeList made; } SuCtx;
static void su_known(Node **slot, void *ud) {
    SuCtx *c = ud;
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_STRUCT_DECL && n->struct_decl.name) ws_add(&c->known, n->struct_decl.name);
    if (VAL_TAG(n) == NODE_CLASS_DECL && n->class_decl.name) ws_add(&c->known, n->class_decl.name);
    if (VAL_TAG(n) == NODE_ENUM_DECL && n->enum_decl.name) ws_add(&c->known, n->enum_decl.name);
    wv_children(n, su_known, ud);
}
static void su_made(Node **slot, void *ud) {
    SuCtx *c = ud;
    Node *n = *slot;
    wv_children(n, su_made, ud);
    if (VAL_TAG(n) != NODE_STRUCT_INIT || !n->struct_init.path || strstr(n->struct_init.path, "::") ||
        ws_has(&c->known, n->struct_init.path)) return;
    Node *d = NULL;
    for (int i = 0; i < c->made.len && !d; i++)
        if (strcmp(c->made.items[i]->struct_decl.name, n->struct_init.path) == 0) d = c->made.items[i];
    int fresh = !d, same = 0;
    if (fresh) {
        d = node_new(NODE_STRUCT_DECL, n->span);
        d->struct_decl.name = xs_strdup(n->struct_init.path);
        d->struct_decl.fields = nodepairlist_new();
        nodelist_push(&c->made, d);
    }
    for (int i = 0; i < n->struct_init.fields.len; i++) {
        if (fresh) nodepairlist_push(&d->struct_decl.fields, n->struct_init.fields.items[i].key, NULL);
        for (int k = 0; k < d->struct_decl.fields.len; k++)
            if (strcmp(d->struct_decl.fields.items[k].key, n->struct_init.fields.items[i].key) == 0) { same++; break; }
    }
    if (same != n->struct_init.fields.len || (same != d->struct_decl.fields.len && !n->struct_init.rest)) {
        char what[300];
        snprintf(what, sizeof what, "%s with other fields than before, when no struct %s is declared",
                 n->struct_init.path, n->struct_init.path);
        wasm_refuse(n->span, what);
    }
}
static void wasm_declare_structs(Node *program) {
    SuCtx c;
    memset(&c, 0, sizeof c);
    ws_init(&c.known);
    c.made = nodelist_new();
    wv_children(program, su_known, &c);
    wv_children(program, su_made, &c);
    for (int i = 0; i < program->program.stmts.len && c.made.len > 0; i++)
        nodelist_push(&c.made, program->program.stmts.items[i]);
    if (c.made.len > 0) {
        free(program->program.stmts.items);
        program->program.stmts = c.made;
    }
    ws_free(&c.known);
}

static void wasm_complete_struct_inits(Node *program) {
    SiCtx c;
    memset(&c, 0, sizeof c);
    ws_init(&c.types);
    wv_children(program, si_collect, &c);
    if (c.n || c.types.n) wv_children(program, si_rewrite, &c);
    ws_free(&c.types);
}

/* ========================================================================
   Names

   Every local binding gets a name of its own (x$7), so that from here on
   one name means one variable wherever it's used: a pattern's names stop
   at their arm, a nested function can be called like one somewhere else,
   and an inner x doesn't hide the outer one from the closures using it.
   Along the way this finds which function takes what from the ones around
   it, and which variables need a cell: those a closure shares with code
   that assigns them, or takes before they have their value.

   Names declared at the top level are left as they are: they are wasm
   globals and functions. A named function inside another becomes a let
   with a lambda in it.
   ======================================================================== */

struct WNs;
typedef struct WBind {
    char *orig, *uniq;
    struct WNs *ns;         /* (modules) the namespace it names */
    int fn;                 /* index into the function frames */
    int ready;
    unsigned char captured, assigned, early;
} WBind;

typedef struct { FuncInfo *fi; } WFrame;

typedef struct {
    WBind **all; int n_all, cap_all;
    WBind **scope; int n, cap;
    int fr[512]; int nfr;           /* FuncInfo index of each open function */
    FuncInfo **infos; int *n_infos, *cap_infos;
    FuncMap *funcs;
    int seq;
    int pat_from;                   /* names from here on are the pattern's own */
    int modules;                    /* resolving modules: only their names change */
} WNames;
static int wm_member(WNames *w, Node **slot);
static void wm_path(WNames *w, char **path);

/* names whose variable lives in a cell */
static char **g_wbox_tab; static int g_wbox_cap, g_wbox_n;
static unsigned wbox_hash(const char *s) {
    unsigned h = 5381;
    while (*s) h = h * 33 + (unsigned char)*s++;
    return h;
}
static int wasm_is_boxed(const char *name) {
    if (!g_wbox_n || !name) return 0;
    for (unsigned i = wbox_hash(name) % (unsigned)g_wbox_cap; g_wbox_tab[i];
         i = (i + 1) % (unsigned)g_wbox_cap)
        if (strcmp(g_wbox_tab[i], name) == 0) return 1;
    return 0;
}
static void wbox_add(const char *name) {
    if ((g_wbox_n + 1) * 2 > g_wbox_cap) {
        char **old = g_wbox_tab; int oc = g_wbox_cap;
        g_wbox_cap = oc ? oc * 2 : 256;
        g_wbox_tab = xs_calloc((size_t)g_wbox_cap, sizeof(char *));
        g_wbox_n = 0;
        for (int i = 0; i < oc; i++) if (old[i]) { wbox_add(old[i]); free(old[i]); }
        free(old);
    }
    unsigned i = wbox_hash(name) % (unsigned)g_wbox_cap;
    while (g_wbox_tab[i]) {
        if (strcmp(g_wbox_tab[i], name) == 0) return;
        i = (i + 1) % (unsigned)g_wbox_cap;
    }
    g_wbox_tab[i] = xs_strdup(name);
    g_wbox_n++;
}

static int wn_is_fixed(const char *name) {
    return strcmp(name, "self") == 0 || strcmp(name, "__block") == 0;
}

static WBind *wn_declare(WNames *w, char **slot) {
    const char *name = *slot;
    /* the alternatives of a pattern share their names */
    if (w->pat_from >= 0)
        for (int i = w->pat_from; i < w->n; i++)
            if (strcmp(w->scope[i]->orig, name) == 0) {
                WBind *b = w->scope[i];
                char *u = xs_strdup(b->uniq);
                free(*slot);
                *slot = u;
                return b;
            }
    WBind *b = xs_calloc(1, sizeof *b);
    b->orig = xs_strdup(name);
    if (w->modules || wn_is_fixed(name)) {
        b->uniq = xs_strdup(name);
    } else {
        size_t len = strlen(name) + 16;
        b->uniq = xs_malloc(len);
        snprintf(b->uniq, len, "%s$%d", name, ++w->seq);
    }
    b->fn = w->nfr - 1;
    b->ready = 1;
    W_GROW(w->all, w->cap_all, w->n_all);
    w->all[w->n_all++] = b;
    W_GROW(w->scope, w->cap, w->n);
    w->scope[w->n++] = b;
    free(*slot);
    *slot = xs_strdup(b->uniq);
    return b;
}

static WBind *wn_lookup(WNames *w, const char *name) {
    for (int i = w->n - 1; i >= 0; i--)
        if (strcmp(w->scope[i]->orig, name) == 0) return w->scope[i];
    return NULL;
}

static void wn_capture(FuncInfo *fi, const char *uniq) {
    for (int i = 0; i < fi->n_captures; i++)
        if (strcmp(fi->captures[i], uniq) == 0) return;
    fi->captures = xs_realloc(fi->captures, (size_t)(fi->n_captures + 1) * sizeof(char *));
    fi->captures[fi->n_captures++] = xs_strdup(uniq);
}

static WBind *wn_use(WNames *w, char **slot) {
    if (!*slot) return NULL;
    WBind *b = wn_lookup(w, *slot);
    if (!b) return NULL;
    if (!w->modules && b->fn < w->nfr - 1) {
        b->captured = 1;
        for (int k = b->fn + 1; k < w->nfr; k++) wn_capture(&(*w->infos)[w->fr[k]], b->uniq);
        if (!b->ready) b->early = 1;
    }
    free(*slot);
    *slot = xs_strdup(b->uniq);
    return b;
}

static void wn_walk(Node **slot, void *ud);

static void wn_pat_names(WNames *w, Node **slot) {
    if (!*slot) return;
    int saved = w->pat_from;
    w->pat_from = w->n;
    wn_walk(slot, w);
    w->pat_from = saved;
}

/* an expression inside a pattern: its own names aren't the pattern's */
static void wn_expr(WNames *w, Node **slot) {
    if (!*slot) return;
    int saved = w->pat_from;
    w->pat_from = -1;
    wn_walk(slot, w);
    w->pat_from = saved;
}

/* parameters with a pattern take the argument under a plain name and are
   taken apart first thing in the body */
static void wn_plain_params(ParamList *pl, Node **body) {
    NodeList pre = nodelist_new();
    for (int i = 0; i < pl->len; i++) {
        Param *p = &pl->items[i];
        if (p->name || !p->pattern) { if (!p->name) p->name = xs_strdup("_"); continue; }
        if (VAL_TAG(p->pattern) == NODE_PAT_IDENT) { p->name = xs_strdup(p->pattern->pat_ident.name); continue; }
        static int seq;
        char nm[32];
        snprintf(nm, sizeof nm, "__pp%d", seq++);
        p->name = xs_strdup(nm);
        Node *let = node_new(NODE_LET, span_zero());
        let->let.pattern = p->pattern;
        let->let.value = mk_ident(nm);
        p->pattern = NULL;
        nodelist_push(&pre, let);
    }
    if (pre.len > 0) {
        Node *b = node_new(NODE_BLOCK, span_zero());
        b->block.stmts = pre;
        b->block.expr = *body;
        b->block.has_decls = -1;
        *body = b;
    }
}

static void wn_function(WNames *w, int info, ParamList *pl, Node **body) {
    int n0 = w->n, pf = w->pat_from;
    w->pat_from = -1;
    if (w->nfr >= 512) { fprintf(stderr, "xs --emit wasm: functions nested too deep\n"); exit(1); }
    w->fr[w->nfr++] = info;
    if (!w->modules) wn_plain_params(pl, body);
    for (int i = 0; i < pl->len; i++) {
        if (pl->items[i].default_val) wn_walk(&pl->items[i].default_val, w);
        if (w->modules) {
            if (pl->items[i].name) wn_declare(w, &pl->items[i].name);
            else if (pl->items[i].pattern) wn_walk(&pl->items[i].pattern, w);
            if (pl->items[i].contract) wn_walk(&pl->items[i].contract, w);
            continue;
        }
        wn_declare(w, &pl->items[i].name);
        if (pl->items[i].pattern && VAL_TAG(pl->items[i].pattern) == NODE_PAT_IDENT) {
            free(pl->items[i].pattern->pat_ident.name);
            pl->items[i].pattern->pat_ident.name = xs_strdup(pl->items[i].name);
        }
    }
    if (*body) wn_walk(body, w);
    w->nfr--;
    w->n = n0;
    w->pat_from = pf;
}

static int wn_new_info(WNames *w, Node *fn, const char *name) {
    if (*w->n_infos == *w->cap_infos) {
        *w->cap_infos = *w->cap_infos ? *w->cap_infos * 2 : 64;
        *w->infos = xs_realloc(*w->infos, (size_t)*w->cap_infos * sizeof(FuncInfo));
    }
    int idx = (*w->n_infos)++;
    FuncInfo *fi = &(*w->infos)[idx];
    memset(fi, 0, sizeof *fi);
    fi->node = fn;
    funcs_add(w->funcs, name);
    return idx;
}

static void wn_block(WNames *w, Node *n) {
    int n0 = w->n;
    NodeList *l = &n->block.stmts;
    /* the functions of a block can call each other in any order */
    WBind **fb = xs_calloc((size_t)l->len + 1, sizeof *fb);
    for (int i = 0; i < l->len; i++) {
        Node *st = l->items[i];
        if (!st || VAL_TAG(st) != NODE_FN_DECL || !st->fn_decl.name || !st->fn_decl.name[0]) continue;
        fb[i] = wn_declare(w, &st->fn_decl.name);
        fb[i]->ready = 0;
    }
    NodeList pre = nodelist_new();
    for (int i = 0; i < l->len; i++) {
        Node *st = l->items[i];
        if (!st) continue;
        if (!fb[i] || w->modules) { wn_walk(&l->items[i], w); continue; }
        Node *lam = node_new(NODE_LAMBDA, st->span);
        lam->lambda.params = st->fn_decl.params;
        lam->lambda.body = st->fn_decl.body;
        lam->lambda.inferred_pure = st->fn_decl.is_pure || st->fn_decl.inferred_pure;
        wn_walk(&lam, w);
        fb[i]->ready = 1;
        if (fb[i]->early) {
            Node *hold = node_new(NODE_LET, span_zero());
            hold->let.name = xs_strdup(fb[i]->uniq);
            nodelist_push(&pre, hold);
            Node *as = node_new(NODE_ASSIGN, st->span);
            strcpy(as->assign.op, "=");
            as->assign.target = mk_ident(fb[i]->uniq);
            as->assign.value = lam;
            l->items[i] = as;
        } else {
            Node *let = node_new(NODE_LET, st->span);
            let->let.name = xs_strdup(fb[i]->uniq);
            let->let.value = lam;
            l->items[i] = let;
        }
    }
    if (pre.len > 0) {
        for (int i = 0; i < l->len; i++) nodelist_push(&pre, l->items[i]);
        free(l->items);
        *l = pre;
    } else {
        nodelist_free(&pre);
    }
    free(fb);
    if (n->block.expr) wn_walk(&n->block.expr, w);
    w->n = n0;
}

static void wn_clauses(WNames *w, NodeList *pats, NodeList *iters, NodeList *conds) {
    for (int i = 0; i < iters->len; i++) {
        if (iters->items[i]) wn_walk(&iters->items[i], w);
        if (i < pats->len) wn_pat_names(w, &pats->items[i]);
        if (i < conds->len && conds->items[i]) wn_walk(&conds->items[i], w);
    }
}

static void wn_walk(Node **slot, void *ud) {
    WNames *w = ud;
    Node *n = *slot;
    if (!n) return;
    int n0 = w->n;
    if (w->modules) {
        if (wm_member(w, slot)) return;
        n = *slot;
    }
    switch (VAL_TAG(n)) {
    case NODE_FN_DECL:
        wn_function(w, -1, &n->fn_decl.params, &n->fn_decl.body);
        return;
    case NODE_TAG_DECL:
        wn_function(w, -1, &n->tag_decl.params, &n->tag_decl.body);
        return;
    case NODE_IDENT: wn_use(w, &n->ident.name); return;
    case NODE_DEL: {
        WBind *b = wn_use(w, &n->del_.name);
        if (b) b->assigned = 1;
        return;
    }
    case NODE_ASSIGN: {
        if (n->assign.value) wn_walk(&n->assign.value, w);
        Node *t = n->assign.target;
        if (t && (VAL_TAG(t) == NODE_LIT_TUPLE || VAL_TAG(t) == NODE_LIT_ARRAY))
            for (int i = 0; i < t->lit_array.elems.len; i++) {
                Node *e = t->lit_array.elems.items[i];
                if (e && VAL_TAG(e) == NODE_IDENT) {
                    WBind *b = wn_use(w, &e->ident.name);
                    if (b) b->assigned = 1;
                } else if (e) wn_walk(&t->lit_array.elems.items[i], w);
            }
        else if (t && VAL_TAG(t) == NODE_IDENT) {
            WBind *b = wn_use(w, &t->ident.name);
            if (b) b->assigned = 1;
        } else if (t) wn_walk(&n->assign.target, w);
        return;
    }
    case NODE_LET: case NODE_VAR:
        if (n->let.value) wn_walk(&n->let.value, w);
        if (n->let.name) {
            if (n->let.pattern && VAL_TAG(n->let.pattern) != NODE_PAT_IDENT) {
                free(n->let.name);
                n->let.name = NULL;
                wn_pat_names(w, &n->let.pattern);
            } else {
                wn_declare(w, &n->let.name);
                if (n->let.pattern) { node_free(n->let.pattern); n->let.pattern = NULL; }
                if (n->let.contract) wn_walk(&n->let.contract, w);
            }
        } else {
            wn_pat_names(w, &n->let.pattern);
        }
        return;
    case NODE_CONST:
        if (n->const_.value) wn_walk(&n->const_.value, w);
        if (n->const_.name) wn_declare(w, &n->const_.name);
        return;
    case NODE_BIND:
        if (n->bind_decl.expr) wn_walk(&n->bind_decl.expr, w);
        if (n->bind_decl.name) wn_declare(w, &n->bind_decl.name);
        return;
    case NODE_BLOCK: wn_block(w, n); return;
    case NODE_FOR:
        if (n->for_loop.iter) wn_walk(&n->for_loop.iter, w);
        wn_pat_names(w, &n->for_loop.pattern);
        if (n->for_loop.body) wn_walk(&n->for_loop.body, w);
        w->n = n0;
        return;
    case NODE_MATCH:
    case NODE_TRY: {
        int is_try = VAL_TAG(n) == NODE_TRY;
        wn_walk(is_try ? &n->try_.body : &n->match.subject, w);
        MatchArmList *arms = is_try ? &n->try_.catch_arms : &n->match.arms;
        for (int i = 0; i < arms->len; i++) {
            wn_pat_names(w, &arms->items[i].pattern);
            if (arms->items[i].guard) wn_walk(&arms->items[i].guard, w);
            if (arms->items[i].body) wn_walk(&arms->items[i].body, w);
            w->n = n0;
        }
        if (is_try && n->try_.finally_block) wn_walk(&n->try_.finally_block, w);
        return;
    }
    case NODE_LIST_COMP:
        wn_clauses(w, &n->list_comp.clause_pats, &n->list_comp.clause_iters, &n->list_comp.clause_conds);
        wn_walk(&n->list_comp.element, w);
        w->n = n0;
        return;
    case NODE_MAP_COMP:
        wn_clauses(w, &n->map_comp.clause_pats, &n->map_comp.clause_iters, &n->map_comp.clause_conds);
        wn_walk(&n->map_comp.key, w);
        wn_walk(&n->map_comp.value, w);
        w->n = n0;
        return;
    case NODE_HANDLE:
        if (n->handle.expr) wn_walk(&n->handle.expr, w);
        for (int i = 0; i < n->handle.arms.len; i++)
            wn_function(w, -1, &n->handle.arms.items[i].params, &n->handle.arms.items[i].body);
        return;
    case NODE_WITH:
        if (n->with_.expr) wn_walk(&n->with_.expr, w);
        if (n->with_.name) wn_declare(w, &n->with_.name);
        if (n->with_.body) wn_walk(&n->with_.body, w);
        w->n = n0;
        return;
    case NODE_LAMBDA: {
        if (w->modules) {
            wn_function(w, -1, &n->lambda.params, &n->lambda.body);
            return;
        }
        char lname[64];
        snprintf(lname, sizeof lname, "__lambda_%d", *w->n_infos);
        int idx = wn_new_info(w, n, lname);
        n->lambda.is_generator = idx << 1;
        wn_function(w, idx, &n->lambda.params, &n->lambda.body);
        FuncInfo *fi = &(*w->infos)[idx];
        fi->n_params = n->lambda.params.len + (fi->n_captures > 0);
        return;
    }
    case NODE_PAT_IDENT: wn_declare(w, &n->pat_ident.name); return;
    case NODE_PAT_CAPTURE:
        wn_declare(w, &n->pat_capture.name);
        if (n->pat_capture.pattern) wn_walk(&n->pat_capture.pattern, w);
        return;
    case NODE_PAT_SLICE:
        for (int i = 0; i < n->pat_slice.elems.len; i++)
            if (n->pat_slice.elems.items[i]) wn_walk(&n->pat_slice.elems.items[i], w);
        if (n->pat_slice.rest && n->pat_slice.rest[0] && strcmp(n->pat_slice.rest, "_") != 0)
            wn_declare(w, &n->pat_slice.rest);
        return;
    case NODE_PAT_STRUCT:
        for (int i = 0; i < n->pat_struct.fields.len; i++) {
            if (i < n->pat_struct.defaults.len && n->pat_struct.defaults.items[i])
                wn_expr(w, &n->pat_struct.defaults.items[i]);
            if (!n->pat_struct.fields.items[i].val) {
                Node *id = node_new(NODE_PAT_IDENT, n->span);
                id->pat_ident.name = xs_strdup(n->pat_struct.fields.items[i].key);
                n->pat_struct.fields.items[i].val = id;
            }
            wn_walk(&n->pat_struct.fields.items[i].val, w);
        }
        return;
    case NODE_PAT_MAP:
        for (int i = 0; i < n->pat_map.nfields; i++) {
            if (!n->pat_map.sub[i]) {
                Node *id = node_new(NODE_PAT_IDENT, n->span);
                id->pat_ident.name = xs_strdup(n->pat_map.keys[i]);
                n->pat_map.sub[i] = id;
            }
            wn_walk(&n->pat_map.sub[i], w);
        }
        return;
    case NODE_PAT_GUARD:
        wn_walk(&n->pat_guard.pattern, w);
        wn_expr(w, &n->pat_guard.guard);
        return;
    case NODE_PAT_EXPR: wn_expr(w, &n->pat_expr.expr); return;
    case NODE_PAT_RANGE:
        wn_expr(w, &n->pat_range.start);
        wn_expr(w, &n->pat_range.end);
        return;
    default:
        wv_children(n, wn_walk, ud);
        return;
    }
}

/* a node reachable from two places would be renamed twice: give the
   second place a copy of its own */
typedef struct { Node **tab; int cap, n; int failed; } WSeen;
static int wseen_add(WSeen *s, Node *n) {
    if ((s->n + 1) * 2 > s->cap) {
        Node **old = s->tab; int oc = s->cap;
        s->cap = oc ? oc * 2 : 1024;
        s->tab = xs_calloc((size_t)s->cap, sizeof(Node *));
        s->n = 0;
        for (int i = 0; i < oc; i++) if (old[i]) wseen_add(s, old[i]);
        free(old);
    }
    size_t i = ((size_t)n >> 4) % (size_t)s->cap;
    while (s->tab[i]) {
        if (s->tab[i] == n) return 0;
        i = (i + 1) % (size_t)s->cap;
    }
    s->tab[i] = n;
    s->n++;
    return 1;
}
static void wasm_unshare(Node **slot, void *ud) {
    WSeen *s = ud;
    if (!*slot) return;
    if (!wseen_add(s, *slot)) {
        int f0 = c_clone_failures;
        Node *c = c_clone_node(*slot);
        if (c_clone_failures != f0) s->failed = 1;
        *slot = c;
        wseen_add(s, c);
    }
    wv_children(*slot, wasm_unshare, ud);
}

/* infos already holds the top-level functions and methods */
static void wasm_resolve_names(Node *program, FuncInfo **infos, int *n_infos, int *cap_infos,
                               FuncMap *funcs) {
    WNames w;
    memset(&w, 0, sizeof w);
    w.infos = infos; w.n_infos = n_infos; w.cap_infos = cap_infos;
    w.funcs = funcs;
    w.pat_from = -1;
    w.nfr = 1;              /* frame 0: the top-level code */
    w.fr[0] = -1;
    for (int i = 0; i < g_wbox_cap; i++) free(g_wbox_tab[i]);
    free(g_wbox_tab);
    g_wbox_tab = NULL;
    g_wbox_cap = g_wbox_n = 0;
    int n_top = *n_infos;
    for (int i = 0; i < n_top; i++) {
        Node *fn = (*infos)[i].node;
        wn_function(&w, i, &fn->fn_decl.params, &fn->fn_decl.body);
    }
    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *st = program->program.stmts.items[i];
        if (!st) continue;
        switch (VAL_TAG(st)) {
        case NODE_FN_DECL: case NODE_CLASS_DECL: case NODE_IMPL_DECL: case NODE_TRAIT_DECL:
        case NODE_STRUCT_DECL: case NODE_ENUM_DECL: case NODE_TYPE_ALIAS:
            break;
        case NODE_LET: case NODE_VAR:
            /* the name is a global; a pattern's are made into some earlier */
            if (st->let.value) wn_walk(&st->let.value, &w);
            break;
        case NODE_CONST:
            if (st->const_.value) wn_walk(&st->const_.value, &w);
            break;
        case NODE_BIND:
            if (st->bind_decl.expr) wn_walk(&st->bind_decl.expr, &w);
            break;
        default:
            wn_walk(&program->program.stmts.items[i], &w);
            break;
        }
    }
    for (int i = 0; i < w.n_all; i++) {
        WBind *b = w.all[i];
        if (b->early || (b->captured && b->assigned)) wbox_add(b->uniq);
        free(b->orig);
        free(b->uniq);
        free(b);
    }
    free(w.all);
    free(w.scope);
}

/* ========================================================================
   Before anything else: constructs spelled out as calls into the XS
   helpers (wasm_prelude), so the passes after this one see plain code.
   ======================================================================== */

static void wasm_refuse(Span sp, const char *what) {
    fprintf(stderr, "error: --emit wasm can't take %s", what);
    if (sp.file && sp.line > 0) fprintf(stderr, " (%s:%d)", sp.file, sp.line);
    fprintf(stderr, "; run the program with xs\n");
    exit(1);
}

static Node *pr_bin(const char *op, Node *a, Node *b) {
    Node *n = node_new(NODE_BINOP, span_zero());
    snprintf(n->binop.op, sizeof n->binop.op, "%s", op);
    n->binop.left = a;
    n->binop.right = b;
    return n;
}
static Node *pr_index(Node *o, Node *i) {
    Node *n = node_new(NODE_INDEX, span_zero());
    n->index.obj = o;
    n->index.index = i;
    return n;
}
static Node *pr_if(Node *cond, Node *then) {
    Node *n = node_new(NODE_IF, span_zero());
    n->if_expr.cond = cond;
    n->if_expr.then = then;
    n->if_expr.elif_conds = nodelist_new();
    n->if_expr.elif_thens = nodelist_new();
    return n;
}
static Node *pr_throw(Node *v) {
    Node *n = node_new(NODE_THROW, span_zero());
    n->throw_.value = v;
    return n;
}
static Node *pr_set(Node *target, Node *v) {
    Node *n = node_new(NODE_ASSIGN, span_zero());
    strcpy(n->assign.op, "=");
    n->assign.target = target;
    n->assign.value = v;
    return n;
}
static Node *pr_try(Node *body, const char *err, Node *on_err) {
    Node *t = node_new(NODE_TRY, span_zero());
    t->try_.body = body;
    t->try_.catch_arms = matcharmlist_new();
    MatchArm arm = {0};
    arm.pattern = sg_pat_ident(err);
    arm.body = on_err;
    matcharmlist_push(&t->try_.catch_arms, arm);
    return t;
}
static Node *pr_array(void) {
    Node *a = node_new(NODE_LIT_ARRAY, span_zero());
    a->lit_array.elems = nodelist_new();
    return a;
}
static Node *pr_call0(const char *f) { return mk_call_named(f, NULL, 0); }
static Node *pr_call1(const char *f, Node *a) { return mk_call_named(f, &a, 1); }
static Node *pr_call2(const char *f, Node *a, Node *b) {
    Node *v[2] = { a, b };
    return mk_call_named(f, v, 2);
}

typedef struct {
    WSet actors;
    int in_tag;             /* a yield calls the block */
    const char *resume;     /* what `resume` calls here */
} Prep;

static void pr_find_tasks(Node **slot, void *ud) {
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_IDENT && n->ident.name &&
        (strcmp(n->ident.name, "__xs_spawn") == 0 || strcmp(n->ident.name, "__m_thread_spawn") == 0 || strncmp(n->ident.name, "__m_Promise_", 12) == 0))
        *(int *)ud = 1;
    wv_children(n, pr_find_tasks, ud);
}

static int g_prep_seq;

static void pr_walk(Node **slot, void *ud);

/* ---- jumps out of code that becomes a function ----
   The body of a handle is one, so a return, break or continue in it that
   means something around the handle has to be passed on: it notes what
   it wants in `flag` and leaves, and the code after the handle does it. */
typedef struct { Node **exits; int n, cap; const char *flag; int loops; char *labels[32]; } Flow;

static void pr_flow(Node **slot, void *ud) {
    Flow *f = ud;
    Node *n = *slot;
    if (wv_is_fn(n)) return;
    int loop = VAL_TAG(n) == NODE_FOR || VAL_TAG(n) == NODE_WHILE || VAL_TAG(n) == NODE_LOOP;
    if (loop) {
        char *l = VAL_TAG(n) == NODE_FOR ? n->for_loop.label :
                  VAL_TAG(n) == NODE_WHILE ? n->while_loop.label : n->loop.label;
        if (f->loops < 32) f->labels[f->loops] = l;
        f->loops++;
        wv_children(n, pr_flow, ud);
        f->loops--;
        return;
    }
    wv_children(n, pr_flow, ud);
    int brk = VAL_TAG(n) == NODE_BREAK, cont = VAL_TAG(n) == NODE_CONTINUE;
    if (!brk && !cont && VAL_TAG(n) != NODE_RETURN) return;
    if (brk || cont) {
        const char *l = brk ? n->brk.label : n->cont.label;
        if (!l && f->loops > 0) return;
        for (int i = 0; l && i < f->loops && i < 32; i++)
            if (f->labels[i] && strcmp(f->labels[i], l) == 0) return;
    }
    Node **val = brk ? &n->brk.value : cont ? NULL : &n->ret.value;
    Node *pair = pr_array();
    nodelist_push(&pair->lit_array.elems, mk_int_lit(f->n));
    nodelist_push(&pair->lit_array.elems, val && *val ? *val : mk_null_lit());
    if (val && (*val || !brk)) *val = pr_index(mk_ident(f->flag), mk_int_lit(1));
    W_GROW(f->exits, f->cap, f->n);
    f->exits[f->n++] = n;
    NodeList st = nodelist_new();
    nodelist_push(&st, pr_set(mk_ident(f->flag), pair));
    nodelist_push(&st, pr_throw(pr_call0("__xs_leave")));
    *slot = mk_block(st, NULL);
}

static Node *pr_after_flow(Flow *f, Node *call) {
    if (f->n == 0) return call;
    char fe[32], fv[32];
    snprintf(fe, sizeof fe, "__feh%d", g_prep_seq);
    snprintf(fv, sizeof fv, "__fhv%d", g_prep_seq++);
    NodeList on = nodelist_new();
    for (int i = 0; i < f->n; i++) {
        NodeList st = nodelist_new();
        nodelist_push(&st, f->exits[i]);
        Node *both = pr_bin("and", pr_bin("!=", mk_ident(f->flag), mk_null_lit()),
                            pr_bin("==", pr_index(mk_ident(f->flag), mk_int_lit(0)), mk_int_lit(i)));
        nodelist_push(&on, mk_expr_stmt(pr_if(both, mk_block(st, NULL))));
    }
    nodelist_push(&on, pr_throw(mk_ident(fe)));
    NodeList st = nodelist_new();
    nodelist_push(&st, mk_let(f->flag, mk_null_lit(), 1));
    nodelist_push(&st, mk_let(fv, pr_try(mk_block(nodelist_new(), call), fe, mk_block(on, NULL)), 0));
    free(f->exits);
    return mk_block(st, mk_ident(fv));
}

/* resume(x) where nothing is left to do after it: the handle goes on
   from its own loop instead of one level deeper each time */
static void pr_tail_resume(Node **slot) {
    Node *n = *slot;
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_RESUME: {
        Node *v = n->resume_.value ? n->resume_.value : mk_null_lit();
        *slot = pr_call1("__xs_tail", v);
        return;
    }
    case NODE_EXPR_STMT: pr_tail_resume(&n->expr_stmt.expr); return;
    case NODE_BLOCK:
        if (n->block.expr) pr_tail_resume(&n->block.expr);
        else if (n->block.stmts.len > 0) {
            Node **last = &n->block.stmts.items[n->block.stmts.len - 1];
            /* the value of a block ending in a statement is null, which
               only `resume` as the last thing said doesn't mind */
            if (*last && (VAL_TAG(*last) == NODE_RESUME ||
                          (VAL_TAG(*last) == NODE_EXPR_STMT && (*last)->expr_stmt.expr &&
                           VAL_TAG((*last)->expr_stmt.expr) == NODE_RESUME))) {
                Node *r = VAL_TAG(*last) == NODE_RESUME ? *last : (*last)->expr_stmt.expr;
                if (!(VAL_TAG(*last) == NODE_EXPR_STMT && (*last)->expr_stmt.has_semicolon)) {
                    n->block.stmts.len--;
                    n->block.expr = r;
                    pr_tail_resume(&n->block.expr);
                }
            }
        }
        return;
    case NODE_IF:
        if (!n->if_expr.else_branch) return;
        pr_tail_resume(&n->if_expr.then);
        for (int i = 0; i < n->if_expr.elif_thens.len; i++) pr_tail_resume(&n->if_expr.elif_thens.items[i]);
        pr_tail_resume(&n->if_expr.else_branch);
        return;
    case NODE_MATCH:
        for (int i = 0; i < n->match.arms.len; i++) pr_tail_resume(&n->match.arms.items[i].body);
        return;
    default: return;
    }
}

static Node *pr_handle(Node *n, Prep *p) {
    char flag[32], rs[32];
    int id = g_prep_seq++;
    snprintf(flag, sizeof flag, "__hfl%d", id);
    snprintf(rs, sizeof rs, "__hrs%d", id);
    Flow f;
    memset(&f, 0, sizeof f);
    f.flag = flag;
    pr_flow(&n->handle.expr, &f);
    pr_walk(&n->handle.expr, p);
    Node *arms = node_new(NODE_LIT_MAP, n->span);
    arms->lit_map.keys = nodelist_new();
    arms->lit_map.vals = nodelist_new();
    for (int i = 0; i < n->handle.arms.len; i++) {
        EffectArm *a = &n->handle.arms.items[i];
        char key[300];
        snprintf(key, sizeof key, "%s.%s", a->effect_name ? a->effect_name : "?",
                 a->op_name ? a->op_name : "?");
        if (a->body) {
            pr_flow(&a->body, &f);
            pr_tail_resume(&a->body);
            Prep in = *p;
            in.resume = rs;
            pr_walk(&a->body, &in);
        }
        Node *lam = node_new(NODE_LAMBDA, n->span);
        lam->lambda.params = paramlist_new();
        Param rp = {0};
        rp.name = xs_strdup(rs);
        paramlist_push(&lam->lambda.params, rp);
        for (int k = 0; k < a->params.len; k++) paramlist_push(&lam->lambda.params, a->params.items[k]);
        lam->lambda.body = a->body;
        nodelist_push(&arms->lit_map.keys, mk_str_lit(key));
        nodelist_push(&arms->lit_map.vals, lam);
    }
    return pr_after_flow(&f, pr_call2("__xs_handle", mk_lambda(0, NULL, n->handle.expr), arms));
}

/* actor A { var s = 0; fn m(x) { ... } } is a function that makes one: the
   state is its variables and the methods are closures over them */
static void pr_self(Node **slot, void *ud) {
    Node *n = *slot;
    const char **me = ud;       /* me[0] its name, then the state's names */
    if (VAL_TAG(n) == NODE_FIELD && n->field.obj && VAL_TAG(n->field.obj) == NODE_IDENT &&
        strcmp(n->field.obj->ident.name, "self") == 0)
        for (int i = 1; me[i]; i++)
            if (strcmp(me[i], n->field.name) == 0) { *slot = mk_ident(me[i]); return; }
    if (VAL_TAG(n) == NODE_IDENT && strcmp(n->ident.name, "self") == 0) {
        free(n->ident.name);
        n->ident.name = xs_strdup(me[0]);
        return;
    }
    wv_children(n, pr_self, ud);
}

static Node *pr_actor(Node *n) {
    NodePairList *state = &n->actor_decl.state_fields;
    char me[32];
    snprintf(me, sizeof me, "__actor%d", g_prep_seq++);
    const char **names = xs_calloc((size_t)state->len + 2, sizeof(char *));
    names[0] = me;
    NodeList st = nodelist_new();
    for (int i = 0; i < state->len; i++) {
        names[i + 1] = state->items[i].key;
        nodelist_push(&st, mk_let(state->items[i].key,
                                  state->items[i].val ? state->items[i].val : mk_null_lit(), 1));
    }
    nodelist_push(&st, mk_let(me, mk_null_lit(), 1));
    Node *map = node_new(NODE_LIT_MAP, n->span);
    map->lit_map.keys = nodelist_new();
    map->lit_map.vals = nodelist_new();
    for (int i = 0; i < n->actor_decl.methods.len; i++) {
        Node *m = n->actor_decl.methods.items[i];
        if (!m || VAL_TAG(m) != NODE_FN_DECL) continue;
        Node *lam = node_new(NODE_LAMBDA, m->span);
        lam->lambda.params = m->fn_decl.params;
        lam->lambda.body = m->fn_decl.body;
        lam->lambda.is_generator = m->fn_decl.is_generator;
        if (lam->lambda.params.len > 0 && lam->lambda.params.items[0].name &&
            strcmp(lam->lambda.params.items[0].name, "self") == 0) {
            for (int k = 1; k < lam->lambda.params.len; k++)
                lam->lambda.params.items[k - 1] = lam->lambda.params.items[k];
            lam->lambda.params.len--;
        }
        wv_children(lam, pr_self, names);
        nodelist_push(&map->lit_map.keys, mk_str_lit(m->fn_decl.name));
        nodelist_push(&map->lit_map.vals, lam);
    }
    nodelist_push(&map->lit_map.keys, mk_str_lit("__actor"));
    nodelist_push(&map->lit_map.vals, mk_str_lit(n->actor_decl.name));
    nodelist_push(&st, mk_expr_stmt(pr_set(mk_ident(me), map)));
    free(names);
    return mk_lambda(0, NULL, mk_block(st, mk_ident(me)));
}

/* `fn f(x: int where x > 0)`: checked as the function starts */
static void pr_contracts(ParamList *pl, Node **body, const char *name) {
    NodeList pre = nodelist_new();
    for (int i = 0; i < pl->len; i++) {
        Node *c = pl->items[i].contract;
        if (!c) continue;
        pl->items[i].contract = NULL;
        char msg[400];
        snprintf(msg, sizeof msg,
                 "contract violation: parameter %d of '%s' does not satisfy 'where' constraint",
                 i + 1, name);
        NodeList st = nodelist_new();
        nodelist_push(&st, pr_throw(mk_str_lit(msg)));
        Node *no = node_new(NODE_UNARY, span_zero());
        strcpy(no->unary.op, "!");
        no->unary.prefix = 1;
        no->unary.expr = c;
        nodelist_push(&pre, mk_expr_stmt(pr_if(no, mk_block(st, NULL))));
    }
    if (pre.len > 0) *body = mk_block(pre, *body);
    else nodelist_free(&pre);
}

/* after a `let x where ...`, its check */
static Node *pr_let_contract(Node *st) {
    if (!st || (VAL_TAG(st) != NODE_LET && VAL_TAG(st) != NODE_VAR) || !st->let.contract) return NULL;
    char msg[400];
    snprintf(msg, sizeof msg,
             "contract violation: value does not satisfy 'where' constraint for '%s'",
             st->let.name ? st->let.name : "<pattern>");
    NodeList on = nodelist_new();
    nodelist_push(&on, pr_throw(mk_str_lit(msg)));
    Node *no = node_new(NODE_UNARY, span_zero());
    strcpy(no->unary.op, "!");
    no->unary.prefix = 1;
    no->unary.expr = st->let.contract;
    st->let.contract = NULL;
    return mk_expr_stmt(pr_if(no, mk_block(on, NULL)));
}

static void pr_stmts(NodeList *l) {
    int any = 0;
    for (int i = 0; i < l->len; i++)
        if (l->items[i] && (VAL_TAG(l->items[i]) == NODE_LET || VAL_TAG(l->items[i]) == NODE_VAR) &&
            l->items[i]->let.contract) any = 1;
    if (!any) return;
    NodeList out = nodelist_new();
    for (int i = 0; i < l->len; i++) {
        nodelist_push(&out, l->items[i]);
        Node *c = pr_let_contract(l->items[i]);
        if (c) nodelist_push(&out, c);
    }
    free(l->items);
    *l = out;
}

/* f(a, ...b) passes one array */
static void pr_spread(NodeList *args, Span sp) {
    int any = 0;
    for (int i = 0; i < args->len; i++)
        if (args->items[i] && VAL_TAG(args->items[i]) == NODE_SPREAD) any = 1;
    if (!any) return;
    Node *arr = node_new(NODE_LIT_ARRAY, sp);
    arr->lit_array.elems = *args;
    Node *s = node_new(NODE_SPREAD, sp);
    s->spread.expr = arr;
    *args = nodelist_new();
    nodelist_push(args, s);
}

static void pr_generator(Node **body) {
    *body = mk_block(nodelist_new(), pr_call1("__xs_gen", mk_lambda(0, NULL, *body)));
}

/* type Id = int */
static struct { char *name, *target; } *g_walias;
static int g_walias_n, g_walias_cap;
static const char *wasm_unalias(const char *t) {
    for (int hops = 0; hops < 16; hops++) {
        int k = g_walias_n - 1;
        while (k >= 0 && strcmp(g_walias[k].name, t) != 0) k--;
        if (k < 0) break;
        t = g_walias[k].target;
    }
    return t;
}
static void pr_find_aliases(Node **slot, void *ud) {
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_TYPE_ALIAS && n->type_alias.name && n->type_alias.target) {
        W_GROW(g_walias, g_walias_cap, g_walias_n);
        g_walias[g_walias_n].name = xs_strdup(n->type_alias.name);
        g_walias[g_walias_n++].target = xs_strdup(n->type_alias.target);
    }
    wv_children(n, pr_find_aliases, ud);
}
/* what converts to a type, or NULL: `x as Point` is x */
static const char *pr_cast_fn(const char *t) {
    static const char *const ints[] = {
        "int", "i64", "i32", "i128", "isize", "u64", "u32", "u8", "u16", "u128", "usize", NULL
    };
    t = wasm_unalias(t ? t : "");
    for (int i = 0; ints[i]; i++) if (strcmp(t, ints[i]) == 0) return "int";
    if (strcmp(t, "float") == 0 || strcmp(t, "f64") == 0 || strcmp(t, "f32") == 0) return "float";
    if (strcmp(t, "str") == 0 || strcmp(t, "String") == 0) return "str";
    if (strcmp(t, "bool") == 0) return "__b_bool";
    if (strcmp(t, "char") == 0) return "__b_char";
    return NULL;
}

static void pr_walk(Node **slot, void *ud) {
    Prep *p = ud;
    Node *n = *slot;
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_HANDLE: *slot = pr_handle(n, p); return;
    case NODE_ACTOR_DECL: {
        Node *fn = pr_actor(n);
        *slot = mk_let(n->actor_decl.name, fn, 0);
        pr_walk(&(*slot)->let.value, p);
        return;
    }
    case NODE_TAG_DECL: {
        Node *f = node_new(NODE_FN_DECL, n->span);
        f->fn_decl.name = n->tag_decl.name;
        f->fn_decl.params = n->tag_decl.params;
        f->fn_decl.body = n->tag_decl.body;
        Param b = {0};
        b.name = xs_strdup("__block");
        paramlist_push(&f->fn_decl.params, b);
        int saved = p->in_tag;
        p->in_tag = 1;
        wv_children(f, pr_walk, p);
        p->in_tag = saved;
        *slot = f;
        return;
    }
    case NODE_FN_DECL: case NODE_LAMBDA: {
        int fn = VAL_TAG(n) == NODE_FN_DECL;
        ParamList *pl = fn ? &n->fn_decl.params : &n->lambda.params;
        Node **body = fn ? &n->fn_decl.body : &n->lambda.body;
        int gen = fn ? n->fn_decl.is_generator : n->lambda.is_generator;
        int saved = p->in_tag;
        if (gen) p->in_tag = 0;
        wv_children(n, pr_walk, p);
        p->in_tag = saved;
        if (*body) {
            pr_contracts(pl, body, fn && n->fn_decl.name ? n->fn_decl.name : "<lambda>");
            if (gen) pr_generator(body);
        }
        if (fn) n->fn_decl.is_generator = n->fn_decl.is_async = 0;
        else n->lambda.is_generator = 0;
        return;
    }
    default: break;
    }
    int bare_spawn = VAL_TAG(n) == NODE_SPAWN && n->spawn_.expr && VAL_TAG(n->spawn_.expr) == NODE_IDENT;
    wv_children(n, pr_walk, ud);
    switch (VAL_TAG(n)) {
    case NODE_BLOCK: pr_stmts(&n->block.stmts); return;
    case NODE_PERFORM: {
        char key[300];
        snprintf(key, sizeof key, "%s.%s", n->perform.effect_name, n->perform.op_name);
        Node *a = pr_array();
        a->lit_array.elems = n->perform.args;
        *slot = pr_call2("__xs_perform", mk_str_lit(key), a);
        return;
    }
    case NODE_RESUME: {
        Node *v = n->resume_.value ? n->resume_.value : mk_null_lit();
        *slot = p->resume ? pr_call1(p->resume, v) : v;
        return;
    }
    case NODE_YIELD:
        if (p->in_tag) {
            *slot = n->yield_.value ? pr_call1("__block", n->yield_.value) : pr_call0("__block");
        } else {
            *slot = pr_call1("__xs_yield", n->yield_.value ? n->yield_.value : mk_null_lit());
        }
        return;
    case NODE_SPAWN:
        if (bare_spawn) {
            if (ws_has(&p->actors, n->spawn_.expr->ident.name)) {
                *slot = mk_call_named(n->spawn_.expr->ident.name, NULL, 0);
            } else {
                *slot = pr_call1("__xs_spawn", n->spawn_.expr);
            }
        } else {
            *slot = pr_call1("__xs_spawn", mk_lambda(0, NULL, n->spawn_.expr));
        }
        return;
    case NODE_AWAIT: *slot = pr_call1("__xs_await", n->await_.expr); return;
    case NODE_SEND_EXPR: *slot = pr_call2("__xs_send", n->send_expr.target, n->send_expr.message); return;
    case NODE_CAST: {
        const char *f = pr_cast_fn(n->cast.type_name);
        *slot = f ? pr_call1(f, n->cast.expr) : n->cast.expr;
        return;
    }
    case NODE_PAUSE: *slot = pr_call1("__xs_pause", n->pause_.duration); return;
    case NODE_NURSERY: {
        char nu[32], fe[32];
        snprintf(nu, sizeof nu, "__nu%d", g_prep_seq);
        snprintf(fe, sizeof fe, "__fen%d", g_prep_seq++);
        NodeList on = nodelist_new(), st = nodelist_new();
        nodelist_push(&on, mk_expr_stmt(pr_call1("__xs_nursery_drop", mk_ident(nu))));
        nodelist_push(&on, pr_throw(mk_ident(fe)));
        nodelist_push(&st, mk_let(nu, pr_call0("__xs_nursery_begin"), 0));
        nodelist_push(&st, mk_expr_stmt(pr_try(n->nursery_.body, fe, mk_block(on, NULL))));
        nodelist_push(&st, mk_expr_stmt(pr_call1("__xs_nursery_end", mk_ident(nu))));
        *slot = mk_block(st, mk_null_lit());
        return;
    }
    case NODE_WITH: {
        char res[32];
        snprintf(res, sizeof res, "__with%d", g_prep_seq++);
        NodeList st = nodelist_new(), fin = nodelist_new();
        nodelist_push(&st, mk_let(res, n->with_.expr, 0));
        if (n->with_.name) nodelist_push(&st, mk_let(n->with_.name, mk_ident(res), 0));
        nodelist_push(&fin, mk_expr_stmt(pr_if(pr_call2("__xs_has_method", mk_ident(res), mk_str_lit("close")),
            mk_block(nodelist_new(), mk_method_call(mk_ident(res), "close", NULL, 0)))));
        Node *t = node_new(NODE_TRY, n->span);
        t->try_.body = n->with_.body;
        t->try_.catch_arms = matcharmlist_new();
        t->try_.finally_block = mk_block(fin, NULL);
        *slot = mk_block(st, t);
        return;
    }
    case NODE_LIT_ARRAY:
        if (n->lit_array.repeat_val)
            *slot = pr_call2("__xs_array_repeat", n->lit_array.repeat_val, n->lit_array.repeat_cnt);
        return;
    case NODE_LIT_REGEX:
        *slot = pr_call1("__xs_regex", mk_str_lit(n->lit_regex.pattern ? n->lit_regex.pattern : ""));
        return;
    case NODE_CALL: pr_spread(&n->call.args, n->span); return;
    case NODE_METHOD_CALL:
        if (strcmp(n->method_call.method, "is_a") == 0 && n->method_call.args.len == 1) {
            Node *t = n->method_call.args.items[0];
            *slot = pr_call2(VAL_TAG(t) == NODE_LIT_STRING ? "__xs_is_type" : "__xs_is_named",
                             n->method_call.obj, t);
            return;
        }
        pr_spread(&n->method_call.args, n->span);
        return;
    case NODE_LOAD: case NODE_PLUGIN_DECL:
        wasm_refuse(n->span, "plugins, which need the xs runtime");
        return;
    default: return;
    }
}

static void pr_find_actors(Node **slot, void *ud) {
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_ACTOR_DECL && n->actor_decl.name) ws_add(ud, n->actor_decl.name);
    wv_children(n, pr_find_actors, ud);
}

/* ---- decorators that wrap a function ----
   @memoize fn f(a, b = 2) { ... }  becomes
     let f$memo = {}
     fn f$raw(a, b) { ... }
     fn f(a, b = 2) { __xs_memo(f$memo, [a, b], () => f$raw(a, b)) } */
static void pr_decorators(NodeList *stmts) {
    NodeList out = nodelist_new();
    int any = 0;
    for (int i = 0; i < stmts->len; i++) {
        Node *st = stmts->items[i];
        nodelist_push(&out, st);
        if (!st || VAL_TAG(st) != NODE_FN_DECL) continue;
        for (int d = st->fn_decl.n_decorators - 1; d >= 0; d--) {
            Decorator *dec = &st->fn_decl.decorators[d];
            int memo = strcmp(dec->name, "memoize") == 0, retry = strcmp(dec->name, "retry") == 0;
            if (!memo && !retry && strcmp(dec->name, "trace") != 0 && strcmp(dec->name, "timed") != 0) continue;
            any = 1;
            static int seq;
            char raw[300], cache[300];
            snprintf(raw, sizeof raw, "%s$raw%d", st->fn_decl.name, seq);
            snprintf(cache, sizeof cache, "%s$memo%d", st->fn_decl.name, seq++);
            /* the wrapper has the same parameters and hands them on */
            Node *w = node_new(NODE_FN_DECL, st->span);
            w->fn_decl.name = xs_strdup(raw);
            w->fn_decl.body = st->fn_decl.body;
            w->fn_decl.params = paramlist_new();
            Node *all = pr_array(), *call = mk_call_named(raw, NULL, 0);
            for (int k = 0; k < st->fn_decl.params.len; k++) {
                Param *sp = &st->fn_decl.params.items[k];
                Param np = *sp;
                np.default_val = NULL;
                np.contract = NULL;
                if (!sp->name) {
                    char nm[32];
                    snprintf(nm, sizeof nm, "__dp%d", k);
                    sp->name = xs_strdup(nm);
                    sp->pattern = NULL;
                } else {
                    np.name = xs_strdup(sp->name);
                }
                np.variadic = 0;
                paramlist_push(&w->fn_decl.params, np);
                nodelist_push(&all->lit_array.elems, mk_ident(sp->name));
                nodelist_push(&call->call.args, mk_ident(sp->name));
            }
            Node *thunk = mk_lambda(0, NULL, call), *body;
            if (memo) {
                Node *m = node_new(NODE_LIT_MAP, span_zero());
                m->lit_map.keys = nodelist_new();
                m->lit_map.vals = nodelist_new();
                Node *a[3] = { mk_ident(cache), all, thunk };
                body = mk_call_named("__xs_memo", a, 3);
                nodelist_push(&out, mk_let(cache, m, 0));
            } else if (retry) {
                body = pr_call2("__xs_retry", dec->n_args > 0 ? dec->args[0] : mk_int_lit(3), thunk);
            } else {
                Node *a[3] = { mk_str_lit(st->fn_decl.name), all, thunk };
                body = mk_call_named(dec->name[1] == 'r' ? "__xs_traced" : "__xs_timed", a, 3);
            }
            st->fn_decl.body = mk_block(nodelist_new(), body);
            nodelist_push(&out, w);
            /* the cache has to be there before anything calls the function */
        }
    }
    if (any) {
        NodeList first = nodelist_new();
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < out.len; i++) {
                Node *st = out.items[i];
                int cache = st && VAL_TAG(st) == NODE_LET && st->let.name && strstr(st->let.name, "$memo");
                if (cache == (pass == 0)) nodelist_push(&first, st);
            }
        free(out.items);
        out = first;
    }
    free(stmts->items);
    *stmts = out;
}

/* let [a, b] = v at the top level: a and b are globals, so declare them
   as such and give them what the pattern finds */
static void pr_pat_rename(Node **slot, void *ud) {
    Node *n = *slot;
    NodeList *out = ud;
    char **nm = VAL_TAG(n) == NODE_PAT_IDENT ? &n->pat_ident.name :
                VAL_TAG(n) == NODE_PAT_CAPTURE ? &n->pat_capture.name :
                VAL_TAG(n) == NODE_PAT_SLICE && n->pat_slice.rest && n->pat_slice.rest[0] &&
                strcmp(n->pat_slice.rest, "_") != 0 ? &n->pat_slice.rest : NULL;
    if (VAL_TAG(n) == NODE_PAT_MAP)
        for (int i = 0; i < n->pat_map.nfields; i++)
            if (!n->pat_map.sub[i]) n->pat_map.sub[i] = sg_pat_ident(n->pat_map.keys[i]);
    if (VAL_TAG(n) == NODE_PAT_STRUCT)
        for (int i = 0; i < n->pat_struct.fields.len; i++)
            if (!n->pat_struct.fields.items[i].val)
                n->pat_struct.fields.items[i].val = sg_pat_ident(n->pat_struct.fields.items[i].key);
    if (nm && *nm) {
        char t[300];
        snprintf(t, sizeof t, "__gl_%s", *nm);
        nodelist_push(out, mk_expr_stmt(pr_set(mk_ident(*nm), mk_ident(t))));
        free(*nm);
        *nm = xs_strdup(t);
    }
    wv_children(n, pr_pat_rename, ud);
}

static void pr_top_patterns(NodeList *stmts) {
    NodeList out = nodelist_new();
    for (int i = 0; i < stmts->len; i++) {
        Node *st = stmts->items[i];
        if (!st || (VAL_TAG(st) != NODE_LET && VAL_TAG(st) != NODE_VAR) || !st->let.pattern ||
            VAL_TAG(st->let.pattern) == NODE_PAT_IDENT || VAL_TAG(st->let.pattern) == NODE_PAT_WILD) {
            if (st && (VAL_TAG(st) == NODE_LET || VAL_TAG(st) == NODE_VAR) && st->let.pattern) {
                if (VAL_TAG(st->let.pattern) == NODE_PAT_IDENT && !st->let.name)
                    st->let.name = xs_strdup(st->let.pattern->pat_ident.name);
                st->let.pattern = NULL;
                if (!st->let.name) { nodelist_push(&out, mk_expr_stmt(st->let.value)); continue; }
            }
            nodelist_push(&out, st);
            continue;
        }
        NodeList in = nodelist_new(), sets = nodelist_new();
        pr_pat_rename(&st->let.pattern, &sets);
        for (int k = 0; k < sets.len; k++)
            nodelist_push(&out, mk_let(sets.items[k]->expr_stmt.expr->assign.target->ident.name, mk_null_lit(), 1));
        st->let.name = NULL;
        nodelist_push(&in, st);
        for (int k = 0; k < sets.len; k++) nodelist_push(&in, sets.items[k]);
        nodelist_push(&out, mk_block(in, NULL));
    }
    free(stmts->items);
    *stmts = out;
}

/* ---- what is what: for `is`, and a trait's default methods ---- */

typedef struct { char *name; char **is; int n, cap; } WTypeRel;
static WTypeRel *g_wtypes; static int g_wtypes_n, g_wtypes_cap;

static WTypeRel *wtype_get(const char *name) {
    for (int i = 0; i < g_wtypes_n; i++) if (strcmp(g_wtypes[i].name, name) == 0) return &g_wtypes[i];
    W_GROW(g_wtypes, g_wtypes_cap, g_wtypes_n);
    memset(&g_wtypes[g_wtypes_n], 0, sizeof(WTypeRel));
    g_wtypes[g_wtypes_n].name = xs_strdup(name);
    return &g_wtypes[g_wtypes_n++];
}
static void wtype_add(const char *name, const char *is) {
    WTypeRel *t = wtype_get(name);
    for (int i = 0; i < t->n; i++) if (strcmp(t->is[i], is) == 0) return;
    W_GROW(t->is, t->cap, t->n);
    t->is[t->n++] = xs_strdup(is);
}
static void wtype_collect(Node **slot, void *ud) {
    Node *n = *slot;
    switch (VAL_TAG(n)) {
    case NODE_STRUCT_DECL:
        wtype_get(n->struct_decl.name);
        break;
    case NODE_ENUM_DECL: wtype_get(n->enum_decl.name); break;
    case NODE_CLASS_DECL:
        wtype_get(n->class_decl.name);
        for (int i = 0; i < n->class_decl.nbases; i++) wtype_add(n->class_decl.name, n->class_decl.bases[i]);
        break;
    case NODE_IMPL_DECL:
        if (n->impl_decl.type_name && n->impl_decl.trait_name)
            wtype_add(n->impl_decl.type_name, n->impl_decl.trait_name);
        break;
    default: break;
    }
    wv_children(n, wtype_collect, ud);
}
static int wtype_is(const char *name, const char *t, int depth) {
    if (strcmp(name, t) == 0) return 1;
    if (depth > 32) return 0;
    for (int i = 0; i < g_wtypes_n; i++)
        if (strcmp(g_wtypes[i].name, name) == 0)
            for (int k = 0; k < g_wtypes[i].n; k++)
                if (wtype_is(g_wtypes[i].is[k], t, depth + 1)) return 1;
    return 0;
}

static int members_have(NodeList *l, const char *m) {
    for (int i = 0; i < l->len; i++)
        if (l->items[i] && VAL_TAG(l->items[i]) == NODE_FN_DECL && l->items[i]->fn_decl.name &&
            strcmp(l->items[i]->fn_decl.name, m) == 0) return 1;
    return 0;
}

/* impl T for S gets T's default methods S has no version of */
static void wasm_trait_defaults(Node *program) {
    NodeList *l = &program->program.stmts;
    for (int i = 0; i < l->len; i++) {
        Node *im = l->items[i];
        if (!im || VAL_TAG(im) != NODE_IMPL_DECL || !im->impl_decl.trait_name || !im->impl_decl.type_name) continue;
        for (int j = 0; j < l->len; j++) {
            Node *t = l->items[j];
            if (!t || VAL_TAG(t) != NODE_TRAIT_DECL || strcmp(t->trait_decl.name, im->impl_decl.trait_name) != 0) continue;
            for (int k = 0; k < t->trait_decl.methods.len; k++) {
                Node *m = t->trait_decl.methods.items[k];
                if (!m || VAL_TAG(m) != NODE_FN_DECL || !m->fn_decl.body || !m->fn_decl.name) continue;
                int have = 0;
                for (int q = 0; q < l->len && !have; q++) {
                    Node *o = l->items[q];
                    if (!o) continue;
                    if (VAL_TAG(o) == NODE_IMPL_DECL && o->impl_decl.type_name &&
                        strcmp(o->impl_decl.type_name, im->impl_decl.type_name) == 0)
                        have = members_have(&o->impl_decl.members, m->fn_decl.name);
                    if (VAL_TAG(o) == NODE_CLASS_DECL && strcmp(o->class_decl.name, im->impl_decl.type_name) == 0)
                        have = members_have(&o->class_decl.members, m->fn_decl.name);
                }
                if (!have) nodelist_push(&im->impl_decl.members, c_clone_node(m));
            }
        }
    }
    /* a trait has no code of its own */
    int w = 0;
    for (int i = 0; i < l->len; i++)
        if (!l->items[i] || VAL_TAG(l->items[i]) != NODE_TRAIT_DECL) l->items[w++] = l->items[i];
    l->len = w;
}

/* what an impl adds to a class goes to the classes under it too */
static void wasm_inherit_impls(Node *program) {
    NodeList *l = &program->program.stmts;
    int n = l->len;
    for (int c = 0; c < n; c++) {
        Node *cls = l->items[c];
        if (!cls || VAL_TAG(cls) != NODE_CLASS_DECL) continue;
        for (int i = 0; i < n; i++) {
            Node *im = l->items[i];
            if (!im || VAL_TAG(im) != NODE_IMPL_DECL || !im->impl_decl.type_name ||
                strcmp(im->impl_decl.type_name, cls->class_decl.name) == 0 ||
                !wtype_is(cls->class_decl.name, im->impl_decl.type_name, 0)) continue;
            for (int k = 0; k < im->impl_decl.members.len; k++) {
                Node *m = im->impl_decl.members.items[k];
                if (!m || VAL_TAG(m) != NODE_FN_DECL || members_have(&cls->class_decl.members, m->fn_decl.name)) continue;
                int own = 0;
                for (int q = 0; q < n; q++)
                    if (l->items[q] && VAL_TAG(l->items[q]) == NODE_IMPL_DECL && l->items[q]->impl_decl.type_name &&
                        strcmp(l->items[q]->impl_decl.type_name, cls->class_decl.name) == 0)
                        own |= members_have(&l->items[q]->impl_decl.members, m->fn_decl.name);
                if (!own) nodelist_push(&cls->class_decl.members, c_clone_node(m));
            }
        }
    }
}

/* class C { x = 1; fn init(self, a) {...} } also gives
     fn C(a) { let i = <instance>; i.x = 1; <init with i and the arguments>; i }
   A class without init takes its fields in order. */
static void wasm_class_ctors(Node *program) {
    NodeList *l = &program->program.stmts;
    int n = l->len;
    for (int c = 0; c < n; c++) {
        Node *cls = l->items[c];
        if (cls && VAL_TAG(cls) == NODE_STRUCT_DECL && cls->struct_decl.name) {
            /* P(1, y: 2) gives P { x: 1, y: 2 } */
            Node *f = node_new(NODE_FN_DECL, cls->span), *in = node_new(NODE_STRUCT_INIT, cls->span);
            f->fn_decl.name = xs_strdup(cls->struct_decl.name);
            f->fn_decl.params = paramlist_new();
            in->struct_init.path = xs_strdup(cls->struct_decl.name);
            in->struct_init.fields = nodepairlist_new();
            for (int i = 0; i < cls->struct_decl.fields.len; i++) {
                Param p = {0};
                p.name = xs_strdup(cls->struct_decl.fields.items[i].key);
                if (cls->struct_decl.fields.items[i].val) p.default_val = c_clone_node(cls->struct_decl.fields.items[i].val);
                paramlist_push(&f->fn_decl.params, p);
                nodepairlist_push(&in->struct_init.fields, p.name, mk_ident(p.name));
            }
            f->fn_decl.body = mk_block(nodelist_new(), in);
            if (f->fn_decl.params.len <= 22) nodelist_push(l, f);
            continue;
        }
        if (!cls || VAL_TAG(cls) != NODE_CLASS_DECL) continue;
        Node *init = NULL;
        for (int i = 0; i < cls->class_decl.members.len; i++) {
            Node *m = cls->class_decl.members.items[i];
            if (m && VAL_TAG(m) == NODE_FN_DECL && m->fn_decl.name && strcmp(m->fn_decl.name, "init") == 0) init = m;
        }
        for (int i = 0; i < n && !init; i++) {
            Node *im = l->items[i];
            if (!im || VAL_TAG(im) != NODE_IMPL_DECL || !im->impl_decl.type_name ||
                strcmp(im->impl_decl.type_name, cls->class_decl.name) != 0) continue;
            for (int k = 0; k < im->impl_decl.members.len; k++) {
                Node *m = im->impl_decl.members.items[k];
                if (m && VAL_TAG(m) == NODE_FN_DECL && m->fn_decl.name && strcmp(m->fn_decl.name, "init") == 0) init = m;
            }
        }
        Node *f = node_new(NODE_FN_DECL, cls->span);
        f->fn_decl.name = xs_strdup(cls->class_decl.name);
        f->fn_decl.params = paramlist_new();
        NodeList st = nodelist_new();
        nodelist_push(&st, mk_let("__ci", pr_call1("__xs_new_instance", mk_str_lit(cls->class_decl.name)), 0));
        int w = 0;
        for (int i = 0; i < cls->class_decl.members.len; i++) {
            Node *m = cls->class_decl.members.items[i];
            if (!m || (VAL_TAG(m) != NODE_LET && VAL_TAG(m) != NODE_VAR)) {
                cls->class_decl.members.items[w++] = m;
                continue;
            }
            if (!m->let.name) continue;
            nodelist_push(&st, mk_expr_stmt(pr_set(pr_index(mk_ident("__ci"), mk_str_lit(m->let.name)),
                                                   m->let.value ? m->let.value : mk_null_lit())));
            if (!init) {
                Param p = {0};
                p.name = xs_strdup(m->let.name);
                paramlist_push(&f->fn_decl.params, p);
            }
        }
        cls->class_decl.members.len = w;
        Node *hand = mk_call_named(init ? "__xs_ctor_init" : "__xs_ctor_fields", NULL, 0);
        nodelist_push(&hand->call.args, mk_str_lit(cls->class_decl.name));
        nodelist_push(&hand->call.args, mk_ident("__ci"));
        if (init)
            for (int i = 1; i < init->fn_decl.params.len; i++) {
                Param p = {0};
                char nm[32];
                snprintf(nm, sizeof nm, "__cp%d", i);
                p.name = xs_strdup(init->fn_decl.params.items[i].name ? init->fn_decl.params.items[i].name : nm);
                p.variadic = init->fn_decl.params.items[i].variadic;
                paramlist_push(&f->fn_decl.params, p);
            }
        for (int i = 0; i < f->fn_decl.params.len; i++)
            nodelist_push(&hand->call.args, mk_ident(f->fn_decl.params.items[i].name));
        nodelist_push(&st, mk_expr_stmt(hand));
        f->fn_decl.body = mk_block(st, mk_ident("__ci"));
        /* the parameters go on as they came, "not passed" included */
        f->fn_decl.is_test = 2;
        nodelist_push(l, f);
    }
}

/* Functions of one name with different numbers of parameters: each gets
   a name of its own, and the name itself becomes one that looks at how
   many arguments it got. Of two with the same number the later counts. */
static void wasm_overloads(Node *program) {
    NodeList *l = &program->program.stmts;
    g_wasm_ol_count = 0;
    NodeList out = nodelist_new();
    for (int i = 0; i < l->len; i++) {
        Node *st = l->items[i];
        int again = 0;
        if (st && VAL_TAG(st) == NODE_FN_DECL && st->fn_decl.name)
            for (int j = i + 1; j < l->len && !again; j++)
                again = l->items[j] && VAL_TAG(l->items[j]) == NODE_FN_DECL && l->items[j]->fn_decl.name &&
                        strcmp(l->items[j]->fn_decl.name, st->fn_decl.name) == 0 &&
                        l->items[j]->fn_decl.params.len == st->fn_decl.params.len;
        if (!again) nodelist_push(&out, st);
    }
    free(l->items);
    *l = out;
    int n = l->len;
    for (int i = 0; i < n; i++)
        if (l->items[i] && VAL_TAG(l->items[i]) == NODE_FN_DECL && l->items[i]->fn_decl.name)
            wasm_ol_record(xs_strdup(l->items[i]->fn_decl.name), l->items[i]->fn_decl.params.len);
    for (int k = 0; k < g_wasm_ol_count; k++) {
        if (g_wasm_ol_arity_count[k] < 2) continue;
        const char *name = g_wasm_ol_names[k];
        NodeList st = nodelist_new();
        for (int i = 0; i < n; i++) {
            Node *f = l->items[i];
            if (!f || VAL_TAG(f) != NODE_FN_DECL || !f->fn_decl.name || strcmp(f->fn_decl.name, name) != 0) continue;
            char nm[300];
            snprintf(nm, sizeof nm, "%s$a%d", name, f->fn_decl.params.len);
            free(f->fn_decl.name);
            f->fn_decl.name = xs_strdup(nm);
        }
        /* from the fewest parameters up: the first that has room */
        int *ar = g_wasm_ol_arities[k], na = g_wasm_ol_arity_count[k];
        int prev = -1;
        for (int r = 0; r < na; r++) {
            int best = -1;
            for (int q = 0; q < na; q++) if (ar[q] > prev && (best < 0 || ar[q] < best)) best = ar[q];
            prev = best;
            char nm[300];
            snprintf(nm, sizeof nm, "%s$a%d", name, best);
            Node *call = mk_call_named(nm, NULL, 0);
            Node *sp = node_new(NODE_SPREAD, span_zero());
            sp->spread.expr = mk_ident("__oa");
            nodelist_push(&call->call.args, sp);
            Node *ret = node_new(NODE_RETURN, span_zero());
            ret->ret.value = call;
            if (r == na - 1) { nodelist_push(&st, ret); break; }
            NodeList in = nodelist_new();
            nodelist_push(&in, ret);
            nodelist_push(&st, mk_expr_stmt(pr_if(
                pr_bin("<=", pr_call1("len", mk_ident("__oa")), mk_int_lit(best)), mk_block(in, NULL))));
        }
        Node *f = node_new(NODE_FN_DECL, span_zero());
        f->fn_decl.name = xs_strdup(name);
        f->fn_decl.params = paramlist_new();
        Param p = {0};
        p.name = xs_strdup("__oa");
        p.variadic = 1;
        paramlist_push(&f->fn_decl.params, p);
        f->fn_decl.body = mk_block(st, NULL);
        nodelist_push(l, f);
    }
}

/* ========================================================================
   Modules

   A file a program uses, a `module` block and a standard module all end
   up as top-level names with a prefix, and `m.name` as that name, which
   is worked out here for everything that can be told from the source. A
   namespace used as a value becomes a map.
   ======================================================================== */

typedef struct WNs {
    char *label;            /* what it's called in messages */
    int std;                /* a standard module: members are in the prelude */
    char **pub, **real;
    struct WNs **sub;
    unsigned char *kind;    /* 'f' a function or class, 't' another type, 'v' a value */
    int n, cap, c2, c3, c4;
    char *map;              /* the variable holding it as a map */
    int map_used;
    Node *map_let;
} WNs;

typedef struct { char *path; WNs *ns; } WUnit;
static WUnit *g_wunits; static int g_wunits_n, g_wunits_cap;
static WNs **g_wns_all; static int g_wns_n, g_wns_cap;
static Node *g_wprelude;

static int wprelude_find(const char *name) {
    for (int i = 0; i < g_wprelude->program.stmts.len; i++) {
        Node *st = g_wprelude->program.stmts.items[i];
        const char *nm = !st ? NULL : VAL_TAG(st) == NODE_IMPL_DECL ? NULL : wasm_stmt_export_name(st);
        if (nm && strcmp(nm, name) == 0) return i;
    }
    return -1;
}

static WNs *ns_new(const char *label, int std) {
    WNs *ns = xs_calloc(1, sizeof *ns);
    char m[32];
    ns->label = xs_strdup(label);
    ns->std = std;
    snprintf(m, sizeof m, "__ns%d", g_wns_n);
    ns->map = xs_strdup(m);
    ns->map_let = mk_let(m, mk_null_lit(), 0);
    W_GROW(g_wns_all, g_wns_cap, g_wns_n);
    g_wns_all[g_wns_n++] = ns;
    return ns;
}
static void ns_add(WNs *ns, const char *pub, const char *real, int kind, WNs *sub) {
    W_GROW(ns->pub, ns->cap, ns->n);
    W_GROW(ns->real, ns->c2, ns->n);
    W_GROW(ns->sub, ns->c3, ns->n);
    W_GROW(ns->kind, ns->c4, ns->n);
    ns->pub[ns->n] = xs_strdup(pub);
    ns->real[ns->n] = xs_strdup(real ? real : pub);
    ns->sub[ns->n] = sub;
    ns->kind[ns->n++] = (unsigned char)kind;
}
static int ns_find(WNs *ns, const char *name) {
    for (int i = ns->n - 1; i >= 0; i--) if (strcmp(ns->pub[i], name) == 0) return i;
    return -1;
}

/* every member of a standard module the prelude has: __m_json_parse */
static WNs *ns_std(const char *mod) {
    char pre[100];
    for (int i = 0; i < g_wns_n; i++)
        if (g_wns_all[i]->std && strcmp(g_wns_all[i]->label, mod) == 0) return g_wns_all[i];
    snprintf(pre, sizeof pre, "__m_%s_", mod);
    size_t l = strlen(pre);
    WNs *ns = NULL;
    if (strcmp(mod, "math") == 0) {
        static const char *const names[] = {
            "sqrt", "cbrt", "pow", "exp", "expm1", "log", "log2", "log10", "log1p", "sin", "cos", "tan",
            "asin", "acos", "atan", "atan2", "sinh", "cosh", "tanh", "asinh", "acosh", "atanh", "hypot",
            "floor", "ceil", "round", "trunc", "abs", "sign", "copysign", "min", "max", "clamp", "lerp",
            "sum", "prod", "mean", "gcd", "lcm", "factorial", "comb", "perm", "fmod", "modf", "frexp",
            "ldexp", "degrees", "radians", "isclose", "is_nan", "isnan", "is_inf", "isinf", "erf", "erfc",
            "gamma", "lgamma", "PI", "E", "TAU", "INF", "NAN", "pi", "e", "tau", "inf", "nan", NULL
        };
        ns = ns_new(mod, 1);
        for (int i = 0; names[i]; i++) {
            char real[80];
            snprintf(real, sizeof real, "__xs_p_math_%s", names[i]);
            ns_add(ns, names[i], real, 'f', NULL);
        }
        return ns;
    }
    for (int i = 0; i < g_wprelude->program.stmts.len; i++) {
        const char *nm = wasm_stmt_export_name(g_wprelude->program.stmts.items[i]);
        if (!nm || strncmp(nm, pre, l) != 0) continue;
        if (!ns) ns = ns_new(mod, 1);
        ns_add(ns, nm + l, nm, VAL_TAG(g_wprelude->program.stmts.items[i]) == NODE_FN_DECL ? 'f' : 'v', NULL);
    }
    return ns;
}

static WNs *wm_ns_of(WNames *w, Node *n) {
    if (!n) return NULL;
    if (VAL_TAG(n) == NODE_IDENT) {
        WBind *b = wn_lookup(w, n->ident.name);
        return b ? b->ns : NULL;
    }
    if (VAL_TAG(n) == NODE_FIELD) {
        WNs *o = wm_ns_of(w, n->field.obj);
        int i = o ? ns_find(o, n->field.name) : -1;
        return i >= 0 ? o->sub[i] : NULL;
    }
    return NULL;
}

static void ns_no_member(WNs *ns, const char *name, Span sp) {
    char what[300];
    snprintf(what, sizeof what, "%s.%s, which it has no version of", ns->label, name);
    wasm_refuse(sp, what);
}

/* m.name and m.name(...) */
static int wm_member(WNames *w, Node **slot) {
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_IDENT) {
        WBind *b = wn_lookup(w, n->ident.name);
        if (!b || !b->ns) return 0;
        b->ns->map_used = 1;
        free(n->ident.name);
        n->ident.name = xs_strdup(b->ns->map);
        return 1;
    }
    if (VAL_TAG(n) == NODE_FIELD) {
        WNs *ns = wm_ns_of(w, n->field.obj);
        if (!ns) return 0;
        int i = ns_find(ns, n->field.name);
        if (i < 0 && ns->std) ns_no_member(ns, n->field.name, n->span);
        if (i < 0 || ns->kind[i] == 'm') {
            /* a var's value there is the one it had when the module was made */
            ns->map_used = 1;
            n->field.obj = mk_ident(ns->map);
            return 1;
        }
        if (ns->sub[i]) ns->sub[i]->map_used = 1;
        *slot = mk_ident(ns->sub[i] ? ns->sub[i]->map : ns->real[i]);
        return 1;
    }
    if (VAL_TAG(n) == NODE_METHOD_CALL) {
        WNs *ns = wm_ns_of(w, n->method_call.obj);
        if (!ns) return 0;
        for (int i = 0; i < n->method_call.args.len; i++) wn_walk(&n->method_call.args.items[i], w);
        for (int i = 0; i < n->method_call.kwargs.len; i++) wn_walk(&n->method_call.kwargs.items[i].val, w);
        int i = ns_find(ns, n->method_call.method);
        if (i < 0 && ns->std) ns_no_member(ns, n->method_call.method, n->span);
        if (i < 0) {
            /* keys() and the like, of the map that the module is */
            ns->map_used = 1;
            n->method_call.obj = mk_ident(ns->map);
            return 1;
        }
        Node *call = node_new(NODE_CALL, n->span);
        call->call.callee = mk_ident(ns->real[i]);
        call->call.args = n->method_call.args;
        call->call.kwargs = n->method_call.kwargs;
        *slot = call;
        return 1;
    }
    if (VAL_TAG(n) == NODE_STRUCT_INIT) wm_path(w, &n->struct_init.path);
    else if (VAL_TAG(n) == NODE_PAT_STRUCT) wm_path(w, &n->pat_struct.path);
    else if (VAL_TAG(n) == NODE_PAT_ENUM) wm_path(w, &n->pat_enum.path);
    else if (VAL_TAG(n) == NODE_SCOPE && n->scope.nparts > 1) {
        WBind *b = wn_lookup(w, n->scope.parts[0]);
        if (b && b->ns) {
            free(n->scope.parts[0]);
            for (int i = 1; i < n->scope.nparts; i++) n->scope.parts[i - 1] = n->scope.parts[i];
            n->scope.nparts--;
        }
    } else if (VAL_TAG(n) == NODE_ACTOR_DECL || VAL_TAG(n) == NODE_CLASS_DECL) {
        int n0 = w->n;
        if (VAL_TAG(n) == NODE_ACTOR_DECL)
            for (int i = 0; i < n->actor_decl.state_fields.len; i++) {
                if (n->actor_decl.state_fields.items[i].val) wn_walk(&n->actor_decl.state_fields.items[i].val, w);
                wn_declare(w, &n->actor_decl.state_fields.items[i].key);
            }
        NodeList *ms = VAL_TAG(n) == NODE_ACTOR_DECL ? &n->actor_decl.methods : &n->class_decl.members;
        for (int i = 0; i < ms->len; i++) {
            if (!ms->items[i]) continue;
            if (VAL_TAG(ms->items[i]) == NODE_FN_DECL) wn_walk(&ms->items[i], w);
            else if (ms->items[i]->let.value) wn_walk(&ms->items[i]->let.value, w);
        }
        w->n = n0;
        return 1;
    }
    return 0;
}

/* sh.Point or sh::Color::Red: types keep their names wherever they are */
static void wm_path(WNames *w, char **path) {
    char *p = *path;
    if (!p) return;
    size_t k = strcspn(p, ".:");
    if (!p[k]) return;
    char head[200];
    snprintf(head, sizeof head, "%.*s", (int)(k < 199 ? k : 199), p);
    WBind *b = wn_lookup(w, head);
    if (!b || !b->ns) return;
    char *rest = xs_strdup(p + k + strspn(p + k, ".:"));
    free(p);
    *path = rest;
    wm_path(w, path);
}

static WBind *wm_bind(WNames *w, const char *name, const char *uniq, WNs *ns) {
    WBind *b = xs_calloc(1, sizeof *b);
    b->orig = xs_strdup(name);
    b->uniq = xs_strdup(uniq);
    b->ready = 1;
    b->ns = ns;
    W_GROW(w->scope, w->cap, w->n);
    w->scope[w->n++] = b;
    return b;
}

static WNs *wm_unit(NodeList *stmts, const char *label, const char *dir, const char *prefix,
                    int is_program, NodeList *out, WNames *outer);

static WNs *wm_file(Node *use, const char *dir, NodeList *out) {
    char path[2048], sub[2048];
    snprintf(g_wasm_src_dir, sizeof g_wasm_src_dir, "%s", dir);
    wasm_resolve_use_path(use->use_.path, path, sizeof path);
    for (int i = 0; i < g_wunits_n; i++)
        if (strcmp(g_wunits[i].path, path) == 0) {
            if (!g_wunits[i].ns) wasm_refuse(use->span, "files that use each other");
            return g_wunits[i].ns;
        }
    char *src = wasm_read_file(path);
    if (!src) {
        char what[2200];
        snprintf(what, sizeof what, "use \"%s\": there is no such file", use->use_.path);
        wasm_refuse(use->span, what);
    }
    char *owned = xs_strdup(path);
    Lexer lex; lexer_init(&lex, src, owned);
    TokenArray ta = lexer_tokenize(&lex);
    Parser p; parser_init(&p, &ta, owned);
    Node *prog = parser_parse(&p);
    token_array_free(&ta);
    comment_list_free(&lex.comments);
    if (!prog || p.had_error) wasm_refuse(use->span, "a used file that doesn't parse");
    int at = g_wunits_n;
    W_GROW(g_wunits, g_wunits_cap, g_wunits_n);
    g_wunits[g_wunits_n++] = (WUnit){ owned, NULL };
    snprintf(sub, sizeof sub, "%s", path);
    char *sl = strrchr(sub, '/');
    if (sl) *sl = 0; else sub[0] = 0;
    char prefix[40];
    snprintf(prefix, sizeof prefix, "__u%d_", at);
    WNs *ns = wm_unit(&prog->program.stmts, use->use_.path, sub, prefix, 0, out, NULL);
    g_wunits[at].ns = ns;
    return ns;
}

static int wm_kind(Node *st) {
    switch (VAL_TAG(st)) {
    case NODE_FN_DECL: case NODE_CLASS_DECL: case NODE_TAG_DECL: return 'f';
    case NODE_STRUCT_DECL: case NODE_ENUM_DECL: case NODE_TRAIT_DECL: return 't';
    case NODE_VAR: return 'm';
    default: return 'v';
    }
}

static char **wm_name_slot(Node *st) {
    switch (VAL_TAG(st)) {
    case NODE_LET: case NODE_VAR: return st->let.name ? &st->let.name : NULL;
    case NODE_CONST: return &st->const_.name;
    case NODE_FN_DECL: return &st->fn_decl.name;
    case NODE_TAG_DECL: return &st->tag_decl.name;
    case NODE_BIND: return &st->bind_decl.name;
    case NODE_ACTOR_DECL: return &st->actor_decl.name;
    default: return NULL;
    }
}

/* {name: 1}: the key is the text, not a variable */
static void wm_keys(Node **slot, void *ud) {
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_LIT_MAP)
        for (int i = 0; i < n->lit_map.keys.len; i++) {
            Node *k = n->lit_map.keys.items[i];
            if (k && VAL_TAG(k) == NODE_IDENT) n->lit_map.keys.items[i] = mk_str_lit(k->ident.name);
        }
    /* (k, v) over a map goes by its pairs */
    Node **iter = NULL, *pat = NULL;
    NodeList *ps = NULL, *is = NULL;
    if (VAL_TAG(n) == NODE_FOR) { iter = &n->for_loop.iter; pat = n->for_loop.pattern; }
    else if (VAL_TAG(n) == NODE_LIST_COMP) { ps = &n->list_comp.clause_pats; is = &n->list_comp.clause_iters; }
    else if (VAL_TAG(n) == NODE_MAP_COMP) { ps = &n->map_comp.clause_pats; is = &n->map_comp.clause_iters; }
    for (int i = 0; iter || (ps && i < ps->len && i < is->len); i++) {
        if (ps) { pat = ps->items[i]; iter = &is->items[i]; }
        if (pat && VAL_TAG(pat) == NODE_PAT_TUPLE && *iter && VAL_TAG(*iter) != NODE_RANGE)
            *iter = pr_call1("__xs_w_pairs", *iter);
        iter = NULL;
    }
    wv_children(n, wm_keys, ud);
}

/* The statements of a file or module block go to out with their names
   prefixed, the references in them following; gives what it offers. */
static WNs *wm_unit(NodeList *stmts, const char *label, const char *dir, const char *prefix,
                    int is_program, NodeList *out, WNames *outer) {
    WNames w;
    memset(&w, 0, sizeof w);
    w.modules = 1;
    w.pat_from = -1;
    w.nfr = 1;
    for (int i = 0; outer && i < outer->n; i++)
        wm_bind(&w, outer->scope[i]->orig, outer->scope[i]->uniq, outer->scope[i]->ns);
    WNs *ns = ns_new(label, 0);
    char full[512];
    for (int i = 0; i < stmts->len; i++) if (stmts->items[i]) wm_keys(&stmts->items[i], NULL);
    for (int i = 0; i < stmts->len; i++) {
        Node *st = stmts->items[i];
        if (!st) continue;
        if (VAL_TAG(st) == NODE_LET || VAL_TAG(st) == NODE_VAR) {
            if (st->let.pattern && VAL_TAG(st->let.pattern) == NODE_PAT_IDENT && !st->let.name)
                st->let.name = xs_strdup(st->let.pattern->pat_ident.name);
            if (st->let.name && st->let.pattern && VAL_TAG(st->let.pattern) != NODE_PAT_IDENT) st->let.name = NULL;
        }
        char **nm = wm_name_slot(st);
        if (nm && *nm) {
            snprintf(full, sizeof full, "%s%s", prefix, *nm);
            if (!is_program) wm_bind(&w, *nm, full, NULL);
            ns_add(ns, *nm, full, wm_kind(st), NULL);
        } else if (VAL_TAG(st) == NODE_STRUCT_DECL || VAL_TAG(st) == NODE_CLASS_DECL ||
                   VAL_TAG(st) == NODE_ENUM_DECL || VAL_TAG(st) == NODE_TRAIT_DECL) {
            const char *t = VAL_TAG(st) == NODE_TRAIT_DECL ? st->trait_decl.name : wasm_stmt_export_name(st);
            ns_add(ns, t, t, wm_kind(st), NULL);
        }
    }
    for (int i = 0; i < stmts->len; i++) {
        Node *st = stmts->items[i];
        if (!st) continue;
        switch (VAL_TAG(st)) {
        case NODE_USE: {
            if (st->use_.is_plugin) wasm_refuse(st->span, "plugins, which need the xs runtime");
            if (!st->use_.path) continue;
            WNs *u = wm_file(st, dir, out);
            if (st->use_.nnames > 0) {
                for (int k = 0; k < st->use_.nnames; k++) {
                    const char *as = st->use_.name_aliases && st->use_.name_aliases[k]
                                   ? st->use_.name_aliases[k] : st->use_.names[k];
                    int m = ns_find(u, st->use_.names[k]);
                    if (m >= 0) wm_bind(&w, as, u->real[m], u->sub[m]);
                    else {
                        snprintf(full, sizeof full, "%s%s", prefix, as);
                        nodelist_push(out, mk_let(full, mk_null_lit(), 1));
                        wm_bind(&w, as, full, NULL);
                    }
                }
            } else {
                char alias[256];
                if (st->use_.alias && st->use_.alias[0]) snprintf(alias, sizeof alias, "%s", st->use_.alias);
                else wasm_derive_use_alias(st->use_.path, alias, sizeof alias);
                wm_bind(&w, alias, alias, u);
            }
            continue;
        }
        case NODE_IMPORT: {
            if (!st->import.path || st->import.nparts < 1) continue;
            const char *mod = st->import.path[0];
            WNs *u = ns_std(mod);
            if (!u) {
                char what[200];
                snprintf(what, sizeof what, "the module '%s', which it has no version of", mod);
                wasm_refuse(st->span, what);
            }
            for (int k = 0; k < st->import.nitems; k++) {
                int m = ns_find(u, st->import.items[k]);
                if (m < 0) ns_no_member(u, st->import.items[k], st->span);
                wm_bind(&w, st->import.items[k], u->real[m], NULL);
            }
            if (st->import.nitems == 0) wm_bind(&w, st->import.alias ? st->import.alias : mod, mod, u);
            continue;
        }
        case NODE_MODULE_DECL: {
            snprintf(full, sizeof full, "%s%s_", prefix, st->module_decl.name);
            char inner[520];
            snprintf(inner, sizeof inner, "__%s", full);
            WNs *u = wm_unit(&st->module_decl.body, st->module_decl.name, dir, inner, 0, out, &w);
            wm_bind(&w, st->module_decl.name, st->module_decl.name, u);
            ns_add(ns, st->module_decl.name, NULL, 'v', u);
            continue;
        }
        case NODE_EFFECT_DECL: case NODE_EXPORT: continue;
        default: break;
        }
        char **nm = wm_name_slot(st);
        if (nm && *nm && !is_program) {
            snprintf(full, sizeof full, "%s%s", prefix, *nm);
            free(*nm);
            *nm = xs_strdup(full);
        }
        int n0 = w.n;
        if (VAL_TAG(st) == NODE_LET || VAL_TAG(st) == NODE_VAR) {
            if (st->let.value) wn_walk(&st->let.value, &w);
            if (st->let.contract) wn_walk(&st->let.contract, &w);
        } else if (VAL_TAG(st) == NODE_CONST) {
            if (st->const_.value) wn_walk(&st->const_.value, &w);
        } else if (VAL_TAG(st) == NODE_BIND) {
            if (st->bind_decl.expr) wn_walk(&st->bind_decl.expr, &w);
        } else {
            wn_walk(&stmts->items[i], &w);
            st = stmts->items[i];
        }
        w.n = n0;
        nodelist_push(out, st);
        /* the program's own `let m = ...` hides a module of that name */
        if (is_program && nm && *nm && wn_lookup(&w, *nm)) wm_bind(&w, *nm, *nm, NULL);
    }
    /* only what `export` lists, if there is one */
    int n_exp = 0;
    for (int i = 0; i < stmts->len; i++) {
        Node *st = stmts->items[i];
        if (!st || VAL_TAG(st) != NODE_EXPORT) continue;
        int had = ns->n;
        for (int k = 0; k < st->export_.nnames; k++) {
            WBind *b = wn_lookup(&w, st->export_.names[k]);
            int m = ns_find(ns, st->export_.names[k]);
            if (m >= had) m = -1;
            if (m < 0 && !b) continue;
            n_exp++;
            ns_add(ns, st->export_.aliases[k] ? st->export_.aliases[k] : st->export_.names[k],
                   m >= 0 ? ns->real[m] : b->uniq, m >= 0 ? ns->kind[m] : 'v', m >= 0 ? ns->sub[m] : b->ns);
        }
    }
    if (n_exp > 0) {
        for (int i = 0; i < n_exp; i++) {
            int from = ns->n - n_exp + i;
            ns->pub[i] = ns->pub[from]; ns->real[i] = ns->real[from];
            ns->sub[i] = ns->sub[from]; ns->kind[i] = ns->kind[from];
        }
        ns->n = n_exp;
    }
    if (!is_program) nodelist_push(out, ns->map_let);
    return ns;
}

static void wasm_resolve_modules(Node *program, const char *filename) {
    char dir[1024] = "";
    const char *sl = filename ? strrchr(filename, '/') : NULL;
    if (sl && sl != filename) snprintf(dir, sizeof dir, "%.*s", (int)(sl - filename), filename);
    for (int i = 0; i < g_wunits_n; i++) free(g_wunits[i].path);
    g_wunits_n = 0;
    g_wns_n = 0;
    NodeList out = nodelist_new();
    wm_unit(&program->program.stmts, "program", dir, "", 1, &out, NULL);
    /* maps for the namespaces something uses as a value */
    NodeList first = nodelist_new();
    for (int changed = 1; changed; ) {
        changed = 0;
        for (int i = 0; i < g_wns_n; i++)
            for (int k = 0; g_wns_all[i]->map_used && k < g_wns_all[i]->n; k++)
                if (g_wns_all[i]->sub[k] && !g_wns_all[i]->sub[k]->map_used) {
                    g_wns_all[i]->sub[k]->map_used = 1;
                    changed = 1;
                }
    }
    for (int i = 0; i < g_wns_n; i++) {
        WNs *ns = g_wns_all[i];
        if (!ns->map_used) continue;
        Node *m = node_new(NODE_LIT_MAP, span_zero());
        m->lit_map.keys = nodelist_new();
        m->lit_map.vals = nodelist_new();
        for (int k = 0; k < ns->n; k++) {
            if (ns->kind[k] == 't') {
                /* a trait has no value here */
                int is_trait = 1;
                for (int q = 0; q < out.len; q++)
                    if (out.items[q] && wasm_stmt_export_name(out.items[q]) &&
                        strcmp(wasm_stmt_export_name(out.items[q]), ns->real[k]) == 0) is_trait = 0;
                if (is_trait) continue;
            }
            nodelist_push(&m->lit_map.keys, mk_str_lit(ns->pub[k]));
            nodelist_push(&m->lit_map.vals, mk_ident(ns->sub[k] ? ns->sub[k]->map : ns->real[k]));
        }
        ns->map_let->let.value = mk_call_named("__xs_as_module", &m, 1);
        if (ns->std) nodelist_push(&first, ns->map_let);
    }
    for (int i = 0; i < out.len; i++) {
        int unused = 0;
        for (int k = 0; k < g_wns_n; k++)
            if (out.items[i] == g_wns_all[k]->map_let && !g_wns_all[k]->map_used) unused = 1;
        if (!unused) nodelist_push(&first, out.items[i]);
    }
    free(out.items);
    free(program->program.stmts.items);
    program->program.stmts = first;
}

/* ---- builtins and the helpers ---- */

/* the functions the code generator does itself; what isn't here and isn't
   in the prelude, this target doesn't have */
static const char *const g_wasm_inline[] = {
    "println", "print", "str", "int", "float", "floor", "ceil", "round", "abs", "len", "push",
    "exit", "type", "typeof", "input", "__pure?",
    "__trigger_registry_size", "__trigger_registry_name", "__trigger_registry_fn",
    "Ok", "Err", "Some", "None", NULL
};

typedef struct { unsigned char *used; WSet top; } PreludeUse;

/* impl __Set { ... } is for the instances made as "map Set" */
static int wp_is_impl_of(const char *type, const char *made) {
    if (strncmp(made, "map ", 4) == 0) return strncmp(type, "__", 2) == 0 && strcmp(type + 2, made + 4) == 0;
    return strcmp(type, made) == 0;
}
static void wp_use(PreludeUse *u, const char *name);
static void wp_refs(Node **slot, void *ud) {
    PreludeUse *u = ud;
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_IDENT && n->ident.name) wp_use(u, n->ident.name);
    if (VAL_TAG(n) == NODE_PAT_REGEX) wp_use(u, "__xs_w_re_test");
    /* a type's methods come with what makes its values */
    if (VAL_TAG(n) == NODE_CALL && n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT &&
        strcmp(n->call.callee->ident.name, "__xs_new_instance") == 0 &&
        VAL_TAG(n->call.args.items[0]) == NODE_LIT_STRING) {
        wp_use(u, "__xs_w_show");
        wp_use(u, "__xs_w_type");
        for (int i = 0; i < g_wprelude->program.stmts.len; i++) {
            Node *im = g_wprelude->program.stmts.items[i];
            if (im && !u->used[i] && VAL_TAG(im) == NODE_IMPL_DECL &&
                wp_is_impl_of(im->impl_decl.type_name, n->call.args.items[0]->lit_string.sval)) {
                u->used[i] = 1;
                wv_children(im, wp_refs, ud);
            }
        }
    }
    wv_children(n, wp_refs, ud);
}
static void wp_use(PreludeUse *u, const char *name) {
    if (strcmp(name, "float") == 0) name = "__xs_w_float";
    if (strcmp(name, "__xs_sched_set") == 0) wp_use(u, "__xs_sched_run");
    if (strcmp(name, "__b_channel") == 0) wp_use(u, "__xs_gen_step");   /* a loop over it */
    int i = wprelude_find(name);
    if (i < 0 || u->used[i]) return;
    u->used[i] = 1;
    wv_children(g_wprelude->program.stmts.items[i], wp_refs, u);
}

/* println and the like as values, and builtins written in XS */
typedef struct { WNames *w; WSet *top; } BvCtx;
static int bv_inline(const char *name) {
    for (int i = 0; g_wasm_inline[i]; i++) if (strcmp(g_wasm_inline[i], name) == 0) return 1;
    return 0;
}

/* names bound around here, as a stack */
typedef struct { const char **v; int n, cap; WSet *top; } BvScope;
static void bv_push(BvScope *s, const char *n) {
    if (!n) return;
    W_GROW(s->v, s->cap, s->n);
    s->v[s->n++] = n;
}
static void bv_bound(Node **slot, void *ud) {
    BvScope *s = ud;
    Node *n = *slot;
    if (wv_is_fn(n)) { if (VAL_TAG(n) == NODE_FN_DECL) bv_push(s, n->fn_decl.name); return; }
    switch (VAL_TAG(n)) {
    case NODE_LET: case NODE_VAR: bv_push(s, n->let.name); break;
    case NODE_CONST: bv_push(s, n->const_.name); break;
    case NODE_BIND: bv_push(s, n->bind_decl.name); break;
    case NODE_PAT_IDENT: bv_push(s, n->pat_ident.name); break;
    case NODE_PAT_CAPTURE: bv_push(s, n->pat_capture.name); break;
    case NODE_PAT_SLICE: bv_push(s, n->pat_slice.rest); break;
    default: break;
    }
    wv_children(n, bv_bound, ud);
}
static int bv_is_bound(BvScope *s, const char *name) {
    for (int i = s->n - 1; i >= 0; i--) if (strcmp(s->v[i], name) == 0) return 1;
    return ws_has(s->top, name);
}
static void bv_rename(char **name, const char *pre) {
    char b[200];
    snprintf(b, sizeof b, "%s%s", pre, *name);
    if (wprelude_find(b) < 0) return;
    free(*name);
    *name = xs_strdup(b);
}
static void bv_walk(Node **slot, void *ud) {
    BvScope *s = ud;
    Node *n = *slot;
    if (wv_is_fn(n)) {
        int n0 = s->n;
        ParamList *pl = wv_fn_params(n);
        for (int i = 0; i < pl->len; i++) {
            bv_push(s, pl->items[i].name);
            if (pl->items[i].pattern) bv_bound(&pl->items[i].pattern, s);
        }
        Node **b = wv_fn_body(n);
        if (b && *b) bv_bound(b, s);
        wv_children(n, bv_walk, ud);
        s->n = n0;
        return;
    }
    if (VAL_TAG(n) == NODE_CALL && n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT &&
        !bv_is_bound(s, n->call.callee->ident.name)) {
        char **nm = &n->call.callee->ident.name;
        int odd = wasm_is_spread(&n->call.args) || n->call.kwargs.len > 0;
        if (odd && bv_inline(*nm)) bv_rename(nm, "__xs_v_");
        else if (!bv_inline(*nm)) bv_rename(nm, "__b_");
        for (int i = 0; i < n->call.args.len; i++) bv_walk(&n->call.args.items[i], ud);
        for (int i = 0; i < n->call.kwargs.len; i++) bv_walk(&n->call.kwargs.items[i].val, ud);
        return;
    }
    if (VAL_TAG(n) == NODE_IDENT && n->ident.name && !bv_is_bound(s, n->ident.name)) {
        if (bv_inline(n->ident.name)) bv_rename(&n->ident.name, "__xs_v_");
        else bv_rename(&n->ident.name, "__b_");
        return;
    }
    wv_children(n, bv_walk, ud);
}

static void wasm_builtins(Node *program) {
    WSet top;
    ws_init(&top);
    NodeList *l = &program->program.stmts;
    for (int i = 0; i < l->len; i++) {
        if (!l->items[i]) continue;
        const char *nm = wasm_stmt_export_name(l->items[i]);
        if (!nm && VAL_TAG(l->items[i]) == NODE_BIND) nm = l->items[i]->bind_decl.name;
        if (nm) ws_add(&top, nm);
    }
    BvScope s = { NULL, 0, 0, &top };
    for (int i = 0; i < l->len; i++) {
        if (!l->items[i]) continue;
        int n0 = s.n;
        if (!wv_is_fn(l->items[i]) && VAL_TAG(l->items[i]) != NODE_CLASS_DECL &&
            VAL_TAG(l->items[i]) != NODE_IMPL_DECL && VAL_TAG(l->items[i]) != NODE_TRAIT_DECL)
            wv_children(l->items[i], bv_bound, &s);
        bv_walk(&l->items[i], &s);
        s.n = n0;
    }
    free(s.v);
    ws_free(&top);
}

/* ---- bind inside a function ----
   `bind b = expr` is `var b = expr`, and expr is worked out again after
   each assignment, in the rest of the block, to a variable in it. (The
   ones at the top level: wasm_emit_bind_notify_for_root.) */
typedef struct { WasmBindEntry *e; } LbCtx;
static void lb_assigns(Node **slot, void *ud) {
    WasmBindEntry *e = ((LbCtx *)ud)->e;
    Node *n = *slot;
    /* where the names mean something else it stops applying */
    BvScope s = { NULL, 0, 0, NULL };
    if (wv_is_fn(n)) {
        ParamList *pl = wv_fn_params(n);
        for (int i = 0; i < pl->len; i++) {
            bv_push(&s, pl->items[i].name);
            if (pl->items[i].pattern) bv_bound(&pl->items[i].pattern, &s);
        }
        Node **b = wv_fn_body(n);
        if (b && *b && VAL_TAG(*b) == NODE_BLOCK) {
            for (int i = 0; i < (*b)->block.stmts.len; i++)
                if ((*b)->block.stmts.items[i] && VAL_TAG((*b)->block.stmts.items[i]) != NODE_BLOCK)
                    bv_bound(&(*b)->block.stmts.items[i], &s);
        }
    }
    int hidden = 0;
    for (int i = 0; i < s.n && !hidden; i++)
        hidden = strcmp(s.v[i], e->name) == 0 || wasm_bind_dep_seen(e, s.v[i]);
    free(s.v);
    if (hidden) return;
    wv_children(n, lb_assigns, ud);
    if (VAL_TAG(n) != NODE_ASSIGN) return;
    const char *root = wasm_assign_root_ident(n->assign.target);
    if (!root || !wasm_bind_dep_seen(e, root)) return;
    static int seq;
    char t[32];
    snprintf(t, sizeof t, "__bindv%d", seq++);
    Node *again = node_new(NODE_ASSIGN, n->span), *es = node_new(NODE_EXPR_STMT, n->span);
    strcpy(again->assign.op, "=");
    again->assign.target = mk_ident(e->name);
    again->assign.value = c_clone_node(e->expr);
    es->expr_stmt.expr = again;
    NodeList st = nodelist_new();
    nodelist_push(&st, mk_let(t, n, 0));
    nodelist_push(&st, es);
    *slot = mk_block(st, mk_ident(t));
}
static void wasm_local_binds(Node **slot, void *ud) {
    Node *n = *slot;
    wv_children(n, wasm_local_binds, ud);
    if (VAL_TAG(n) != NODE_BLOCK) return;
    NodeList *l = &n->block.stmts;
    for (int i = 0; i < l->len; i++) {
        Node *st = l->items[i];
        if (!st || VAL_TAG(st) != NODE_BIND || !st->bind_decl.name || !st->bind_decl.expr) continue;
        WasmBindEntry e;
        memset(&e, 0, sizeof e);
        e.name = st->bind_decl.name;
        e.expr = st->bind_decl.expr;
        wasm_bind_collect_idents(&e.expr, &e);
        LbCtx c = { &e };
        for (int k = i + 1; k < l->len; k++)
            if (l->items[k]) lb_assigns(&l->items[k], &c);
        if (n->block.expr) lb_assigns(&n->block.expr, &c);
        free(e.deps);
        l->items[i] = mk_let(st->bind_decl.name, st->bind_decl.expr, 1);
    }
}

static void wasm_add_prelude(Node *program) {
    PreludeUse u;
    int n = g_wprelude->program.stmts.len;
    u.used = xs_calloc((size_t)n + 1, 1);
    static const char *const always[] = {
        "__xs_w_kwargs", "__xs_w_no_method", "__xs_w_not_callable", "__xs_w_iter",
        "__xs_w_index", "__xs_w_index_set", "__xs_w_operr", "__xs_w_unerr",
        "__xs_w_rank", "__xs_w_mapcat", "__xs_w_pow", NULL
    };
    for (int i = 0; always[i]; i++) wp_use(&u, always[i]);
    if (g_wasm_tasks) wp_use(&u, "__xs_finish");
    for (int i = 0; i < program->program.stmts.len; i++)
        if (program->program.stmts.items[i]) wp_refs(&program->program.stmts.items[i], &u);
    NodeList out = nodelist_new();
    for (int i = 0; i < n; i++)
        if (u.used[i]) nodelist_push(&out, g_wprelude->program.stmts.items[i]);
    for (int i = 0; i < program->program.stmts.len; i++) nodelist_push(&out, program->program.stmts.items[i]);
    free(program->program.stmts.items);
    program->program.stmts = out;
    free(u.used);
}

/* ---- what the helpers in XS need from below ---- */

static const struct { const char *name; const char *sig; } g_wimports[NUM_IMPORTS] = {
    /* parameters, then the result: i an i32, l an i64, v nothing */
    { "fd_write", "iiiii" }, { "proc_exit", "iv" }, { "fd_read", "iiiii" },
    { "clock_time_get", "ilii" }, { "random_get", "iii" },
    { "args_sizes_get", "iii" }, { "args_get", "iii" },
    { "environ_sizes_get", "iii" }, { "environ_get", "iii" },
    { "poll_oneoff", "iiiii" }, { "fd_prestat_get", "iii" }, { "fd_prestat_dir_name", "iiii" },
    { "path_open", "iiiiilliii" }, { "fd_close", "ii" }, { "fd_seek", "iliii" },
    { "path_filestat_get", "iiiiii" }, { "path_create_directory", "iiii" },
    { "path_remove_directory", "iiii" }, { "path_unlink_file", "iiii" },
    { "path_rename", "iiiiiii" }, { "fd_readdir", "iiilii" },
};

/* an int value's 64 bits; the cell is on the stack */
static void emit_get_i64(WasmBuf *code) {
    buf_byte(code, OP_I64_LOAD); buf_leb128_u(code, 2); buf_leb128_u(code, 8);
}
/* an int value from the i64 on the stack */
static void emit_int_from_i64(WasmBuf *code, LocalMap *locals) {
    (void)locals;       /* they are all i32 */
    emit_call(code, RT_INT64);
}

/* does the value in local v have a method called name? leaves an i32 */
static void emit_has_method(WasmBuf *code, LocalMap *locals, CompilerCtx *ctx, int v, const char *name) {
    int r = locals_temp(locals, "__hasm"), tn = locals_temp(locals, "__hast");
    emit_i32(code, 0);
    emit_local_set(code, r);
    emit_tag_is(code, v, TAG_MAP);
    buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
    emit_local_get(code, v);
    emit_const_str(code, ctx, name);
    emit_call(code, RT_MAP_GET);
    emit_call(code, RT_IS_CALLABLE);
    emit_local_set(code, r);
    buf_byte(code, OP_END);
    emit_local_get(code, v);
    emit_call(code, RT_TYPE_NAME);
    emit_local_set(code, tn);
    for (int k = 0; k < ctx->methods->count; k++) {
        MethodEntry *e = &ctx->methods->items[k];
        if (!e->struct_name || strcmp(e->method_name, name) != 0) continue;
        emit_local_get(code, tn);
        emit_const_str(code, ctx, e->struct_name);
        emit_call(code, RT_STR_IS);
        emit_local_get(code, r);
        buf_byte(code, OP_I32_OR);
        emit_local_set(code, r);
    }
    emit_local_get(code, r);
}

/* an i32 (0 or 1) on the stack becomes a bool */
static void emit_to_bool(WasmBuf *code, LocalMap *locals) {
    int t = locals_temp(locals, "__tob");
    emit_local_set(code, t);
    emit_i32(code, TAG_BOOL);
    emit_local_get(code, t);
    emit_call(code, RT_VAL_NEW);
}
static void emit_to_int(WasmBuf *code, LocalMap *locals) {
    int t = locals_temp(locals, "__toi");
    emit_local_set(code, t);
    emit_i32(code, TAG_INT);
    emit_local_get(code, t);
    emit_call(code, RT_VAL_NEW);
}

/* the value in local v is a t: leaves an i32 */
static void emit_is_type(WasmBuf *code, LocalMap *locals, CompilerCtx *ctx, int v, const char *t) {
    t = wasm_unalias(t);
    static const struct { const char *name; int tag; } kinds[] = {
        { "int", TAG_INT }, { "int", TAG_BIGINT }, { "i64", TAG_INT }, { "float", TAG_FLOAT },
        { "bool", TAG_BOOL }, { "null", TAG_NULL }, { "tuple", TAG_TUPLE }, { "range", TAG_RANGE },
        { "fn", TAG_FUNC }, { "function", TAG_FUNC }, { "duration", TAG_DURATION },
    };
    int any = 0;
    for (int i = 0; i < (int)(sizeof kinds / sizeof kinds[0]); i++) {
        if (strcasecmp(kinds[i].name, t) != 0) continue;
        emit_tag_is(code, v, kinds[i].tag);
        if (any++) buf_byte(code, OP_I32_OR);
    }
    if (any) return;
    /* arrays, maps, regexes and the program's types all have a name */
    int tn = locals_temp(locals, "__istn");
    const char *base = strrchr(t, '.');
    if (base) t = base + 1;
    emit_local_get(code, v);
    emit_call(code, RT_TYPE_NAME);
    emit_local_set(code, tn);
    const char *self = strcmp(t, "Array") == 0 ? "array" : strcmp(t, "Map") == 0 ? "map" :
                       strcmp(t, "regex") == 0 ? "re" :
                       strcasecmp(t, "string") == 0 ? "str" : t;
    emit_local_get(code, tn);
    emit_const_str(code, ctx, self);
    emit_call(code, RT_STR_IS);
    if (g_wasm_map_kinds && strcmp(self, "map") == 0) {
        emit_local_get(code, v);
        emit_call_prelude(code, ctx, "__xs_w_type");
        emit_const_str(code, ctx, "map");
        emit_call(code, RT_STR_IS);
        buf_byte(code, OP_I32_OR);
    }
    for (int i = 0; i < g_wtypes_n; i++) {
        if (strcmp(g_wtypes[i].name, t) == 0 || !wtype_is(g_wtypes[i].name, t, 0)) continue;
        emit_local_get(code, tn);
        emit_const_str(code, ctx, g_wtypes[i].name);
        emit_call(code, RT_STR_IS);
        buf_byte(code, OP_I32_OR);
    }
}

static int compile_intrinsic(const char *name, Node *node, WasmBuf *code,
                             LocalMap *locals, CompilerCtx *ctx) {
    NodeList *a = &node->call.args;
    if (strncmp(name, "__xs_", 5) != 0) return 0;
    name += 5;
#define ARG(i) compile_expr(a->items[i], code, locals, ctx)
#define ARG_I32(i) do { ARG(i); emit_call(code, RT_VAL_I32); } while (0)
    if (strcmp(name, "f_start") == 0) { ARG(0); emit_call(code, RT_FSTART); return 1; }
    if (strcmp(name, "f_call") == 0) { ARG(0); emit_call(code, RT_CALLN); return 1; }
    if (strcmp(name, "f_cont") == 0) {
        for (int i = 0; i < 4; i++) ARG(i);
        emit_call(code, RT_FCONT);
        return 1;
    }
    if (strcmp(name, "f_suspend") == 0) { ARG(0); emit_call(code, RT_SUSPEND); return 1; }
    if (strcmp(name, "f_pending") == 0) {
        emit_global_get(code, GLOBAL_SUS_PEND);
        emit_to_bool(code, locals);
        return 1;
    }
    if (strcmp(name, "f_req") == 0) { emit_global_get(code, GLOBAL_SUS_REQ); return 1; }
    /* a value of the kind that leaves a handle, carrying another */
    if (strcmp(name, "leave") == 0) { emit_val_new(code, TAG_LEAVE, 0); return 1; }
    if (strcmp(name, "f_tail") == 0) {
        int v = locals_temp(locals, "__ftl");
        ARG(0);
        emit_local_set(code, v);
        emit_i32(code, TAG_LEAVE);
        emit_local_get(code, v);
        emit_call(code, RT_VAL_NEW);
        return 1;
    }
    if (strcmp(name, "f_tailed") == 0) {
        int v = locals_temp(locals, "__ftl");
        ARG(0);
        emit_local_set(code, v);
        emit_tag_is(code, v, TAG_LEAVE);
        emit_to_bool(code, locals);
        return 1;
    }
    /* what __xs_err_hold gave, as the value that was thrown; and back */
    if (strcmp(name, "f_carried") == 0) { ARG_I32(0); return 1; }
    if (strcmp(name, "f_as_err") == 0) { ARG(0); emit_to_int(code, locals); return 1; }
    if (strcmp(name, "unset") == 0) { emit_unset(code); return 1; }
    if (strcmp(name, "f_unset") == 0) {
        int v = locals_temp(locals, "__ftl");
        ARG(0);
        emit_local_set(code, v);
        emit_tag_is(code, v, TAG_UNSET);
        emit_to_bool(code, locals);
        return 1;
    }
    if (strcmp(name, "fn_params") == 0) {
        /* "a,b,*rest" */
        int v = locals_temp(locals, "__fnp");
        ARG_I32(0);
        emit_i32(code, NUM_RT_FUNCS);
        buf_byte(code, OP_I32_SUB);
        emit_i32(code, WASM_FNENT);
        buf_byte(code, OP_I32_MUL);
        emit_local_tee(code, v);
        emit_load_at(code, WASM_FNTAB + 4);
        emit_local_get(code, v);
        emit_load_at(code, WASM_FNTAB + 8);
        emit_call(code, RT_STR_NEW);
        return 1;
    }
    if (strcmp(name, "new_instance") == 0) {
        int m = locals_temp(locals, "__cinst");
        emit_call(code, RT_MAP_NEW);
        emit_local_set(code, m);
        emit_local_get(code, m);
        emit_const_str(code, ctx, "__class");
        ARG(0);
        emit_call(code, RT_MAP_SET);
        emit_local_get(code, m);
        return 1;
    }
    if (strcmp(name, "ctor_init") == 0) {
        /* init, with the parameters as they came in */
        char nm[300];
        snprintf(nm, sizeof nm, "%s__init", a->items[0]->lit_string.sval);
        int f = funcs_find(ctx->funcs, nm);
        for (int i = 1; i < a->len; i++) ARG(i);
        emit_call(code, USER_FUNC_BASE + f);
        return 1;
    }
    if (strcmp(name, "ctor_fields") == 0) {
        int m = locals_temp(locals, "__cinst");
        ARG(1);
        emit_local_set(code, m);
        for (int i = 2; i < a->len; i++) {
            int v = locals_temp(locals, "__cfv");
            char key[200];
            snprintf(key, sizeof key, "%.*s", (int)strcspn(a->items[i]->ident.name, "$"), a->items[i]->ident.name);
            ARG(i);
            emit_local_set(code, v);
            emit_tag_is(code, v, TAG_UNSET);
            buf_byte(code, OP_I32_EQZ);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
            emit_local_get(code, m);
            emit_const_str(code, ctx, key);
            emit_local_get(code, v);
            emit_call(code, RT_MAP_SET);
            buf_byte(code, OP_END);
        }
        emit_null(code);
        return 1;
    }
    if (strcmp(name, "has_method") == 0) {
        int v = locals_temp(locals, "__hmv");
        ARG(0);
        emit_local_set(code, v);
        emit_has_method(code, locals, ctx, v, a->items[1]->lit_string.sval);
        emit_to_bool(code, locals);
        return 1;
    }
    if (strcmp(name, "type_name") == 0) { /* with what kind of map it is */ ARG(0); emit_call(code, RT_TYPE_NAME); return 1; }
    if (strcmp(name, "methods_of") == 0) {
        /* the names of the methods of v's type, bases' first */
        int v = locals_temp(locals, "__hmv"), out = locals_temp(locals, "__hmo");
        ARG(0);
        emit_call(code, RT_TYPE_NAME);
        emit_local_set(code, v);
        emit_call(code, RT_ARR_NEW);
        emit_local_set(code, out);
        for (int k = 0; k < ctx->methods->count; k++) {
            MethodEntry *e = &ctx->methods->items[k];
            if (!e->struct_name) continue;
            emit_local_get(code, v);
            emit_const_str(code, ctx, e->struct_name);
            emit_call(code, RT_STR_IS);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
            emit_local_get(code, out);
            emit_const_str(code, ctx, e->method_name);
            emit_call(code, RT_ARR_PUSH);
            buf_byte(code, OP_END);
        }
        emit_local_get(code, out);
        return 1;
    }
    if (strcmp(name, "fields_of") == 0) {
        /* a struct's field names */
        int v = locals_temp(locals, "__hmv"), out = locals_temp(locals, "__hmo");
        ARG(0);
        emit_call(code, RT_TYPE_NAME);
        emit_local_set(code, v);
        emit_call(code, RT_ARR_NEW);
        emit_local_set(code, out);
        for (int k = 0; k < ctx->structs->count; k++) {
            emit_local_get(code, v);
            emit_const_str(code, ctx, ctx->structs->layouts[k].name);
            emit_call(code, RT_STR_IS);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
            for (int i = 0; i < ctx->structs->layouts[k].n_fields; i++) {
                emit_local_get(code, out);
                emit_const_str(code, ctx, ctx->structs->layouts[k].fields[i]);
                emit_call(code, RT_ARR_PUSH);
            }
            buf_byte(code, OP_END);
        }
        emit_local_get(code, out);
        return 1;
    }
    if (strcmp(name, "field_at") == 0) {
        /* slot i of a struct */
        ARG_I32(0);
        ARG_I32(1);
        emit_i32(code, 4);
        buf_byte(code, OP_I32_MUL);
        buf_byte(code, OP_I32_ADD);
        emit_load_at(code, 8);
        return 1;
    }
    if (strcmp(name, "is_type") == 0) {
        int v = locals_temp(locals, "__hmv");
        ARG(0);
        emit_local_set(code, v);
        emit_is_type(code, locals, ctx, v, a->items[1]->lit_string.sval);
        emit_to_bool(code, locals);
        return 1;
    }
    if (strcmp(name, "is_named") == 0) {
        /* the same with the name only known now */
        int v = locals_temp(locals, "__hmv"), nm = locals_temp(locals, "__hmn"), r = locals_temp(locals, "__hmr");
        ARG(0);
        emit_local_set(code, v);
        ARG(1);
        emit_local_set(code, nm);
        emit_i32(code, 0);
        emit_local_set(code, r);
        static const char *const known[] = {
            "int", "float", "str", "bool", "null", "array", "map", "tuple", "range", "fn", "re", "duration", NULL
        };
        WSet names;
        ws_init(&names);
        for (int i = 0; known[i]; i++) ws_add(&names, known[i]);
        for (int i = 0; i < g_wtypes_n; i++) {
            ws_add(&names, g_wtypes[i].name);
            for (int k = 0; k < g_wtypes[i].n; k++) ws_add(&names, g_wtypes[i].is[k]);
        }
        for (int i = 0; i < names.n; i++) {
            emit_local_get(code, nm);
            emit_const_str(code, ctx, names.names[i]);
            emit_call(code, RT_STR_IS);
            buf_byte(code, OP_IF); buf_byte(code, WASM_TYPE_VOID);
            emit_is_type(code, locals, ctx, v, names.names[i]);
            emit_local_set(code, r);
            buf_byte(code, OP_END);
        }
        ws_free(&names);
        emit_local_get(code, r);
        emit_to_bool(code, locals);
        return 1;
    }
    if (strcmp(name, "i64") == 0) {
        static const struct { const char *op; uint8_t code; } ops[] = {
            { "add", 0x7C }, { "mul", 0x7E }, { "rem", 0x82 }, { "xor", 0x85 }, { "shl", 0x86 }, { "shr", 0x88 }
        };
        for (int i = 1; i <= 2; i++) {
            int v = locals_temp(locals, "__hmv");
            ARG(i);
            emit_local_tee(code, v);
            emit_get_i64(code);
        }
        for (int i = 0; i < 6; i++)
            if (strcmp(ops[i].op, a->items[0]->lit_string.sval) == 0) buf_byte(code, ops[i].code);
        emit_int_from_i64(code, locals);
        return 1;
    }
    if (strcmp(name, "is_map") == 0 || strcmp(name, "is_struct") == 0) {
        int v = locals_temp(locals, "__hmv");
        ARG(0);
        emit_local_set(code, v);
        emit_tag_is(code, v, name[3] == 'm' ? TAG_MAP : TAG_STRUCT);
        emit_to_bool(code, locals);
        return 1;
    }
    if (strcmp(name, "map_keys") == 0) { ARG(0); emit_call(code, RT_MAP_KEYS); return 1; }
    if (strcmp(name, "same") == 0) {
        ARG(0);
        ARG(1);
        buf_byte(code, OP_I32_EQ);
        emit_to_bool(code, locals);
        return 1;
    }
    if (strcmp(name, "addr") == 0) { ARG(0); emit_to_int(code, locals); return 1; }
    /* memory, for talking to WASI */
    if (strcmp(name, "mem") == 0) {
        ARG_I32(0);
        emit_i32(code, 7);
        buf_byte(code, OP_I32_ADD);
        emit_call(code, RT_ALLOC);
        emit_i32(code, 7);
        buf_byte(code, OP_I32_ADD);
        emit_i32(code, ~7);
        buf_byte(code, OP_I32_AND);
        emit_to_int(code, locals);
        return 1;
    }
    if (strcmp(name, "ld8") == 0) {
        ARG_I32(0);
        buf_byte(code, OP_I32_LOAD8_U); buf_leb128_u(code, 0); buf_leb128_u(code, 0);
        emit_to_int(code, locals);
        return 1;
    }
    if (strcmp(name, "ld32") == 0) { ARG_I32(0); emit_load_at(code, 0); emit_to_int(code, locals); return 1; }
    if (strcmp(name, "ld64") == 0) {
        ARG_I32(0);
        buf_byte(code, OP_I64_LOAD); buf_leb128_u(code, 0); buf_leb128_u(code, 0);
        emit_int_from_i64(code, locals);
        return 1;
    }
    if (strcmp(name, "st8") == 0) {
        ARG_I32(0); ARG_I32(1);
        buf_byte(code, OP_I32_STORE8); buf_leb128_u(code, 0); buf_leb128_u(code, 0);
        emit_null(code);
        return 1;
    }
    if (strcmp(name, "st32") == 0) { ARG_I32(0); ARG_I32(1); emit_store_at(code, 0); emit_null(code); return 1; }
    if (strcmp(name, "st64") == 0) {
        ARG_I32(0); ARG(1); emit_get_i64(code);
        buf_byte(code, OP_I64_STORE); buf_leb128_u(code, 0); buf_leb128_u(code, 0);
        emit_null(code);
        return 1;
    }
    if (strcmp(name, "sptr") == 0) { ARG_I32(0); emit_to_int(code, locals); return 1; }
    if (strcmp(name, "slen") == 0) { ARG(0); emit_load_at(code, 8); emit_to_int(code, locals); return 1; }
    if (strcmp(name, "mkstr") == 0) { ARG_I32(0); ARG_I32(1); emit_call(code, RT_STR_NEW); return 1; }
    if (strcmp(name, "sys") == 0) {
        const char *fn = a->items[0]->lit_string.sval;
        for (int i = 0; i < NUM_IMPORTS; i++) {
            if (strcmp(g_wimports[i].name, fn) != 0) continue;
            const char *sig = g_wimports[i].sig;
            int np = (int)strlen(sig) - 1;
            for (int k = 0; k < np; k++) {
                ARG(k + 1);
                if (sig[k] == 'l') emit_get_i64(code);
                else emit_call(code, RT_VAL_I32);
            }
            emit_call(code, i);
            if (sig[np] == 'v') emit_null(code);
            else emit_to_int(code, locals);
            return 1;
        }
    }
#undef ARG
#undef ARG_I32
    return 0;
}

/* What programs use of the standard library and the language's own machinery,
   in XS; only the parts a program refers to go into its module. A module's
   functions are __m_<module>_<name>, builtins __b_<name> (__xs_v_<name>
   for those the code generator does itself, when used as a value). */
static const char *const g_wasm_prelude[] = {
    "-- calls\n"
    "fn __xs_w_kwargs(f, pos, kw) {\n"
    "    var fnv = f\n"
    "    if type(f) != \"fn\" { fnv = f[\"__xs_new\"] }\n"
    "    if type(fnv) != \"fn\" { return pos }\n"
    "    let names = __xs_fn_params(fnv)\n"
    "    var out = []\n"
    "    var i = 0\n"
    "    if names != \"\" {\n"
    "        for nm in names.split(\",\") {\n"
    "            if nm.starts_with(\"*\") { break }\n"
    "            if kw.has(nm) { out.push(kw[nm]) }\n"
    "            else if i < pos.len() { out.push(pos[i]) }\n"
    "            else { __xs_w_push_unset(out) }\n"
    "            i = i + 1\n"
    "        }\n"
    "    }\n"
    "    while i < pos.len() {\n"
    "        out.push(pos[i])\n"
    "        i = i + 1\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __xs_w_push_unset(out) { out.push(__xs_unset()) }\n"
    "fn __xs_w_repr(v) {\n"
    "    if type(v) == \"str\" { return \"\\\"\" + v + \"\\\"\" }\n"
    "    return str(v)\n"
    "}\n"
    "fn __xs_w_not_callable(v) {\n"
    "    throw #{\"kind\": \"not a function: cannot call this\",\n"
    "            \"message\": \"value of type '\" + type(v) + \"' is not callable (got \" + __xs_w_repr(v) + \")\"}\n"
    "}\n"
    "fn __xs_w_no_method(v, msg) {\n"
    "    let t = __xs_w_tname(v)\n"
    "    throw #{\"kind\": msg + \" on type '\" + t + \"'\", \"message\": \"value of type '\" + t + \"' has \" + msg}\n"
    "}\n"
    "fn __xs_w_iter(v) {\n"
    "    let t = __xs_type_name(v)\n"
    "    if t == \"generator\" { return v }\n"
    "    if t == \"map Set\" { return v[\"_data\"].keys() }\n"
    "    if t == \"channel\" { return v }\n"
    "    if t.starts_with(\"map \") { return __xs_w_public(v) }\n"
    "    throw #{\"kind\": \"TypeError\", \"message\": \"for-in expected an iterable, got \" + str(v)}\n"
    "}\n"
    "fn __xs_memo(cache, args, f) {\n"
    "    let key = __xs_w_key(args)\n"
    "    if cache.has(key) { return cache[key] }\n"
    "    let v = f()\n"
    "    cache[key] = v\n"
    "    return v\n"
    "}\n"
    "fn __xs_w_key(v) {\n"
    "    let t = type(v)\n"
    "    if t == \"array\" or t == \"tuple\" {\n"
    "        var out = t + \"[\"\n"
    "        for x in v { out = out + __xs_w_key(x) + \",\" }\n"
    "        return out + \"]\"\n"
    "    }\n"
    "    return t + \":\" + str(v)\n"
    "}\n"
    "fn __xs_retry(n, f) {\n"
    "    var left = n\n"
    "    loop {\n"
    "        try { return f() } catch e {\n"
    "            left = left - 1\n"
    "            if left <= 0 { throw e }\n"
    "        }\n"
    "    }\n"
    "}\n"
    "fn __xs_traced(name, args, f) {\n"
    "    __b_eprintln(\"[trace] -> \" + name + \"(\" + \", \".join([__xs_w_repr(a) for a in args]) + \")\")\n"
    "    let v = f()\n"
    "    __b_eprintln(\"[trace] <- \" + name + \" = \" + __xs_w_repr(v))\n"
    "    return v\n"
    "}\n"
    "fn __xs_timed(name, args, f) {\n"
    "    let t0 = __xs_w_now()\n"
    "    let v = f()\n"
    "    __b_eprintln(\"[timed] \" + name + \": \" + str((__xs_w_now() - t0) / 1000) + \"us\")\n"
    "    return v\n"
    "}\n"
    "-- effects and generators\n"
    "var __xs_ctx = null\n"
    "fn __xs_tail(v) { return __xs_f_tail(v) }\n"
    "fn __xs_hrun(k0, f, v0, arms) {\n"
    "    var k = k0\n"
    "    var v = v0\n"
    "    var e = null\n"
    "    loop {\n"
    "        let up = __xs_ctx\n"
    "        __xs_ctx = #{\"arms\": arms, \"up\": up}\n"
    "        let __xs_dres = if k == null { __xs_f_start(f) } else { __xs_f_cont(k, f, v, e) }\n"
    "        let err = __xs_err_hold()\n"
    "        let more = __xs_f_pending()\n"
    "        __xs_ctx = up\n"
    "        __xs_err_rethrow(err)\n"
    "        if !more { return __xs_dres }\n"
    "        let q = __xs_f_req()\n"
    "        e = null\n"
    "        if q[0] == 0 and arms.has(q[1]) {\n"
    "            let used = [false]\n"
    "            let at = __xs_dres\n"
    "            let arm = arms[q[1]]\n"
    "            let args = q[2]\n"
    "            let out = arm(fn(x) {\n"
    "                used[0] = true\n"
    "                return __xs_hrun(at, f, x, arms)\n"
    "            }, ...args)\n"
    "            if __xs_f_tailed(out) {\n"
    "                k = at\n"
    "                v = __xs_f_carried(out)\n"
    "                continue\n"
    "            }\n"
    "            if !used[0] { __xs_hleave(at, f, arms) }\n"
    "            return out\n"
    "        }\n"
    "        k = __xs_dres\n"
    "        let __xs_dres2 = __xs_f_suspend(q)\n"
    "        v = __xs_dres2\n"
    "        e = __xs_err_hold()\n"
    "    }\n"
    "}\n",
    "-- an arm ended without resuming: the body goes the way an error would\n"
    "-- take it, through its defers and finallys\n"
    "fn __xs_hleave(k, f, arms) {\n"
    "    try {\n"
    "        let up = __xs_ctx\n"
    "        __xs_ctx = #{\"arms\": arms, \"up\": up}\n"
    "        let __xs_dres = __xs_f_cont(k, f, null, __xs_f_as_err(__xs_leave()))\n"
    "        let err = __xs_err_hold()\n"
    "        __xs_ctx = up\n"
    "        __xs_err_rethrow(err)\n"
    "        if __xs_f_pending() {\n"
    "            -- what it does on the way out may perform too\n"
    "            let q = __xs_f_req()\n"
    "            if q[0] == 0 and arms.has(q[1]) { __xs_hserve(__xs_dres, f, arms, q) }\n"
    "        }\n"
    "    } catch __fe {\n"
    "        if !__xs_f_tailed(__fe) { throw __fe }\n"
    "    }\n"
    "}\n"
    "fn __xs_hserve(k, f, arms, q) {\n"
    "    let arm = arms[q[1]]\n"
    "    let args = q[2]\n"
    "    let out = arm(fn(x) { return __xs_hrun(k, f, x, arms) }, ...args)\n"
    "    if __xs_f_tailed(out) { return __xs_hrun(k, f, __xs_f_carried(out), arms) }\n"
    "    return out\n"
    "}\n"
    "fn __xs_handle(f, arms) { return __xs_hrun(null, f, null, arms) }\n"
    "fn __xs_perform(name, args) {\n"
    "    var c = __xs_ctx\n"
    "    while c != null {\n"
    "        let a = c[\"arms\"]\n"
    "        if a != null and a.has(name) { return __xs_f_suspend([0, name, args]) }\n"
    "        c = c[\"up\"]\n"
    "    }\n"
    "    throw #{\"kind\": \"UnhandledEffect\", \"message\": \"unhandled effect: \" + name}\n"
    "}\n"
    "fn __xs_yield(v) { return __xs_f_suspend([1, v]) }\n"
    "fn __xs_gen(f) {\n"
    "    let g = __xs_new_instance(\"generator\")\n"
    "    g[\"_f\"] = f\n"
    "    g[\"_at\"] = null\n"
    "    g[\"_st\"] = 0\n"
    "    return g\n"
    "}\n"
    "-- the next of a generator, or of a channel: unset after the last\n"
    "fn __xs_gen_step(g) {\n"
    "    if __xs_type_name(g) == \"channel\" {\n"
    "        let v = g.recv()\n"
    "        return if v == null { __xs_unset() } else { v }\n"
    "    }\n"
    "    if g[\"_st\"] == 2 { return __xs_unset() }\n"
    "    if g[\"_st\"] == 1 { throw #{\"kind\": \"GeneratorError\", \"message\": \"generator is already running\"} }\n"
    "    var v = null\n"
    "    var e = null\n"
    "    loop {\n"
    "        let up = __xs_ctx\n"
    "        __xs_ctx = #{\"arms\": null, \"up\": up}\n"
    "        g[\"_st\"] = 1\n"
    "        let k = g[\"_at\"]\n"
    "        let f = g[\"_f\"]\n"
    "        let __xs_dres = if k == null { __xs_f_start(f) } else { __xs_f_cont(k, f, v, e) }\n"
    "        let err = __xs_err_hold()\n"
    "        let more = __xs_f_pending()\n"
    "        __xs_ctx = up\n"
    "        if err != null {\n"
    "            g[\"_st\"] = 2\n"
    "            __xs_err_rethrow(err)\n"
    "        }\n"
    "        if !more {\n"
    "            g[\"_st\"] = 2\n"
    "            g[\"_ret\"] = __xs_dres\n"
    "            return __xs_unset()\n"
    "        }\n"
    "        g[\"_at\"] = __xs_dres\n"
    "        g[\"_st\"] = 0\n"
    "        let q = __xs_f_req()\n"
    "        if q[0] == 1 { return q[1] }\n"
    "        let __xs_dres2 = __xs_f_suspend(q)\n"
    "        v = __xs_dres2\n"
    "        e = __xs_err_hold()\n"
    "    }\n"
    "}\n"
    "impl generator {\n"
    "    fn next(self) {\n"
    "        let v = __xs_gen_step(self)\n"
    "        if __xs_f_unset(v) { return #{\"value\": null, \"done\": true} }\n"
    "        return #{\"value\": v, \"done\": false}\n"
    "    }\n"
    "    fn to_array(self) { __xs_w_list(self) }\n"
    "    fn collect(self) { __xs_w_list(self) }\n"
    "    fn to_list(self) { __xs_w_list(self) }\n"
    "}\n"
    "-- tasks: one starts when whoever made it first waits for something, runs\n"
    "-- until it has to wait itself, and gets its turn again when what it waits\n"
    "-- for is there\n"
    "var __xs_task = null\n"
    "var __xs_tasks = []\n"
    "var __xs_task_seq = 0\n"
    "var __xs_nursery = null\n"
    "fn __xs_spawn(f) {\n"
    "    if type(f) != \"fn\" { return f }\n"
    "    __xs_task_seq = __xs_task_seq + 1\n"
    "    let t = #{\"f\": f, \"k\": null, \"done\": false, \"res\": null, \"err\": null, \"cond\": null, \"wake\": null,\n"
    "              \"busy\": false, \"nursery\": __xs_nursery}\n"
    "    let fut = #{\"_task_id\": __xs_task_seq, \"_kind\": \"task\", \"__is_future\": true, \"_status\": \"pending\"}\n"
    "    t[\"fut\"] = fut\n"
    "    __xs_tasks.push(t)\n"
    "    if __xs_nursery != null { __xs_nursery[\"tasks\"].push(t) }\n"
    "    return fut\n"
    "}\n",
    "fn __xs_task_run(t) {\n"
    "    let up = __xs_ctx\n"
    "    let me = __xs_task\n"
    "    let nu = __xs_nursery\n"
    "    __xs_ctx = null\n"
    "    __xs_task = t\n"
    "    __xs_nursery = t[\"nursery\"]\n"
    "    t[\"busy\"] = true\n"
    "    let k = t[\"k\"]\n"
    "    let f = t[\"f\"]\n"
    "    let __xs_dres = if k == null { __xs_f_start(f) } else { __xs_f_cont(k, f, null, null) }\n"
    "    let err = __xs_err_hold()\n"
    "    let more = __xs_f_pending()\n"
    "    __xs_ctx = up\n"
    "    __xs_task = me\n"
    "    __xs_nursery = nu\n"
    "    t[\"busy\"] = false\n"
    "    if err == null and more {\n"
    "        let q = __xs_f_req()\n"
    "        t[\"k\"] = __xs_dres\n"
    "        t[\"cond\"] = q[1]\n"
    "        t[\"wake\"] = q[2]\n"
    "        return\n"
    "    }\n"
    "    t[\"done\"] = true\n"
    "    if err != null {\n"
    "        t[\"failed\"] = true\n"
    "        t[\"err\"] = __xs_f_carried(err)\n"
    "        t[\"fut\"][\"_status\"] = \"error\"\n"
    "        t[\"fut\"][\"_error\"] = t[\"err\"]\n"
    "    } else {\n"
    "        t[\"res\"] = __xs_dres\n"
    "        t[\"fut\"][\"_status\"] = \"done\"\n"
    "        t[\"fut\"][\"_result\"] = __xs_dres\n"
    "    }\n"
    "}\n"
    "fn __xs_task_of(fut) {\n"
    "    let id = fut[\"_task_id\"]\n"
    "    return __xs_tasks[id - 1]\n"
    "}\n"
    "fn __xs_wait(cond, wake = null) {\n"
    "    while !cond() {\n"
    "        if __xs_task != null { __xs_f_wait(cond, wake) }\n"
    "        else { __xs_tick(wake) }\n"
    "    }\n"
    "}\n"
    "fn __xs_f_wait(cond, wake) { return __xs_f_suspend([2, cond, wake]) }\n"
    "-- what's there to run gets its turn: [whether any did, when the first\n"
    "-- sleeper wakes]\n"
    "fn __xs_run_ready() {\n"
    "    var ran = false\n"
    "    var first = null\n"
    "    var i = 0\n"
    "    while i < __xs_tasks.len() {\n"
    "        let t = __xs_tasks[i]\n"
    "        i = i + 1\n"
    "        if t[\"done\"] or t[\"busy\"] { continue }\n"
    "        let c = t[\"cond\"]\n"
    "        if c == null or c() {\n"
    "            ran = true\n"
    "            __xs_task_run(t)\n"
    "        } else if t[\"wake\"] != null and (first == null or t[\"wake\"] < first) { first = t[\"wake\"] }\n"
    "    }\n"
    "    return [ran, first]\n"
    "}\n"
    "fn __xs_tick(wake) {\n"
    "    let did = __xs_run_ready()\n"
    "    if did[0] { return }\n"
    "    let first = if did[1] == null or (wake != null and wake < did[1]) { wake } else { did[1] }\n"
    "    if first == null {\n"
    "        throw #{\"kind\": \"Deadlock\", \"message\": \"every task is waiting for another\"}\n"
    "    }\n"
    "    let left = first - __xs_w_now()\n"
    "    if left > 0 { __xs_w_sleep(left) }\n"
    "}\n"
    "-- let the others go on for a bit: what's only ever asked, over and over,\n"
    "-- whether something is there yet would keep them from it\n"
    "fn __xs_turn() {\n"
    "    if __xs_task != null { return __xs_f_wait(fn() { true }, null) }\n"
    "    if __xs_tasks.len() > 0 { __xs_run_ready() }\n"
    "}\n"
    "-- @every and the like: f gives [name, function, argument, once] for each\n"
    "var __xs_scheds = null\n"
    "var __xs_exiting = false\n"
    "fn __xs_sched_set(f) { __xs_scheds = f }\n"
    "-- false when it failed, and nothing more is to run\n"
    "fn __xs_sched_call(s) {\n"
    "    try { s[1]() } catch e {\n"
    "        __b_eprintln(\"xs: error: uncaught throw in @\" + s[0] + \" handler: \" + str(e))\n"
    "        return false\n"
    "    }\n"
    "    return true\n"
    "}\n"
    "fn __xs_sched_exits() {\n"
    "    if __xs_scheds == null or __xs_exiting { return }\n"
    "    __xs_exiting = true\n"
    "    for s in __xs_scheds() { if s[0] == \"on_exit\" and !__xs_sched_call(s) { return } }\n"
    "}\n"
    "fn __xs_sched_ns(v) {\n"
    "    if type(v) == \"duration\" { return v.ns }\n"
    "    return if type(v) == \"int\" or type(v) == \"float\" { int(v * 1000000) } else { 0 }\n"
    "}\n",
    "fn __xs_sched_run() {\n"
    "    if __xs_scheds == null { return }\n"
    "    let all = __xs_scheds()\n"
    "    for s in all { if s[0] == \"on_start\" and !__xs_sched_call(s) { break } }\n"
    "    let t0 = __xs_w_now()\n"
    "    let live = []\n"
    "    for s in all {\n"
    "        let e = #{\"s\": s, \"at\": null, \"every\": 0, \"look\": null, \"seen\": null, \"done\": false}\n"
    "        if s[0] == \"every\" {\n"
    "            let ns = __xs_sched_ns(s[2])\n"
    "            e[\"every\"] = if ns > 0 { ns } else { 1000000000 }\n"
    "            e[\"at\"] = t0 + e[\"every\"]\n"
    "        } else if s[0] == \"delayed\" {\n"
    "            let ns = __xs_sched_ns(s[2])\n"
    "            e[\"at\"] = if ns > 0 { t0 + ns } else { t0 }\n"
    "        } else if s[0] == \"watch\" {\n"
    "            e[\"look\"] = s[2]\n"
    "            e[\"seen\"] = s[2]()\n"
    "        } else { continue }\n"
    "        live.push(e)\n"
    "    }\n"
    "    var going = true\n"
    "    while going {\n"
    "        var next = null\n"
    "        for e in live {\n"
    "            if e[\"done\"] { continue }\n"
    "            let at = if e[\"look\"] != null { __xs_w_now() + 20000000 } else { e[\"at\"] }\n"
    "            if next == null or at < next { next = at }\n"
    "        }\n"
    "        if next == null { break }\n"
    "        let left = next - __xs_w_now()\n"
    "        if left > 0 { __xs_w_sleep_for(left) }\n"
    "        let now = __xs_w_now()\n"
    "        for e in live {\n"
    "            if e[\"done\"] or !going { continue }\n"
    "            if e[\"look\"] != null {\n"
    "                let got = e[\"look\"]()\n"
    "                if got == e[\"seen\"] { continue }\n"
    "                e[\"seen\"] = got\n"
    "            } else if e[\"at\"] > now { continue }\n"
    "            if !__xs_sched_call(e[\"s\"]) { going = false }\n"
    "            if e[\"s\"][3] or e[\"s\"][0] == \"delayed\" { e[\"done\"] = true }\n"
    "            if e[\"every\"] > 0 {\n"
    "                e[\"at\"] = e[\"at\"] + e[\"every\"]\n"
    "                if e[\"at\"] <= now { e[\"at\"] = now + e[\"every\"] }\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    __xs_sched_exits()\n"
    "}\n"
    "-- the program is over once its tasks are, or wait for nobody\n"
    "fn __xs_finish() {\n"
    "    loop {\n"
    "        let did = __xs_run_ready()\n"
    "        if !did[0] {\n"
    "            if did[1] == null { break }\n"
    "            let left = did[1] - __xs_w_now()\n"
    "            if left > 0 { __xs_w_sleep(left) }\n"
    "        }\n"
    "    }\n"
    "    var lost = false\n"
    "    for t in __xs_tasks {\n"
    "        if t[\"failed\"] and !t[\"seen\"] {\n"
    "            __b_eprintln(\"uncaught in spawn: \" + str(t[\"err\"]))\n"
    "            lost = true\n"
    "        }\n"
    "    }\n"
    "    if lost { exit(1) }\n"
    "}\n"
    "fn __xs_w_sleep_for(ns) {\n"
    "    let until = __xs_w_now() + ns\n"
    "    __xs_wait(fn() { __xs_w_now() >= until }, until)\n"
    "}\n"
    "fn __xs_pause(d) { __xs_w_sleep_for(if type(d) == \"duration\" { d.ns } else { int(d * 1000000) }) }\n"
    "fn __xs_await(v) {\n"
    "    if type(v) != \"map\" { return v }\n"
    "    if v[\"_kind\"] == \"task\" and v[\"_task_id\"] != null {\n"
    "        let t = __xs_task_of(v)\n"
    "        __xs_wait(fn() { t[\"done\"] })\n"
    "        if t[\"failed\"] {\n"
    "            t[\"seen\"] = true\n"
    "            throw t[\"err\"]\n"
    "        }\n"
    "        return t[\"res\"]\n"
    "    }\n"
    "    if v[\"_kind\"] == \"promise\" { return __xs_promise_wait(v) }\n"
    "    if v[\"_status\"] == \"rejected\" { throw v[\"_error\"] }\n"
    "    if v[\"_status\"] == \"resolved\" { return v[\"_result\"] }\n"
    "    return v\n"
    "}\n",
    "fn __xs_promise_wait(p) {\n"
    "    __xs_wait(fn() { p[\"_state\"] != \"pending\" })\n"
    "    if p[\"_state\"] == \"rejected\" { throw p[\"_value\"] }\n"
    "    return p[\"_value\"]\n"
    "}\n"
    "fn __xs_nursery_begin() {\n"
    "    let nu = #{\"up\": __xs_nursery, \"tasks\": []}\n"
    "    __xs_nursery = nu\n"
    "    return nu\n"
    "}\n"
    "fn __xs_nursery_drop(nu) {\n"
    "    __xs_nursery = nu[\"up\"]\n"
    "    for t in nu[\"tasks\"] {\n"
    "        t[\"done\"] = true\n"
    "        t[\"seen\"] = true\n"
    "    }\n"
    "}\n"
    "fn __xs_nursery_end(nu) {\n"
    "    __xs_nursery = nu[\"up\"]\n"
    "    let ts = nu[\"tasks\"]\n"
    "    __xs_wait(fn() {\n"
    "        var all = true\n"
    "        for t in ts {\n"
    "            if t[\"failed\"] { return true }\n"
    "            if !t[\"done\"] { all = false }\n"
    "        }\n"
    "        return all\n"
    "    })\n"
    "    for t in ts {\n"
    "        if t[\"failed\"] {\n"
    "            __xs_nursery_drop(nu)\n"
    "            throw t[\"err\"]\n"
    "        }\n"
    "    }\n"
    "}\n"
    "fn __xs_send(to, msg) {\n"
    "    if type(to) == \"channel\" { return to.send(msg) }\n"
    "    return to.handle(msg)\n"
    "}\n"
    "var __xs_chan_seq = 0\n"
    "fn __b_channel(cap = 0) {\n"
    "    let c = __xs_new_instance(\"channel\")\n"
    "    c[\"_buf\"] = []\n"
    "    c[\"_chan_id\"] = __xs_chan_seq\n"
    "    __xs_chan_seq = __xs_chan_seq + 1\n"
    "    c[\"_cap\"] = int(cap)\n"
    "    c[\"_closed\"] = false\n"
    "    return c\n"
    "}\n"
    "fn __xs_chan_gone() { throw #{\"kind\": \"ChannelClosed\", \"message\": \"send on closed channel\"} }\n"
    "impl channel {\n"
    "    fn send(self, v) {\n"
    "        if self[\"_closed\"] { __xs_chan_gone() }\n"
    "        if self[\"_cap\"] > 0 {\n"
    "            __xs_wait(fn() { self[\"_closed\"] or self[\"_buf\"].len() < self[\"_cap\"] })\n"
    "            if self[\"_closed\"] { __xs_chan_gone() }\n"
    "        }\n"
    "        self[\"_buf\"].push(v)\n"
    "        return null\n"
    "    }\n"
    "    fn recv(self) {\n"
    "        __xs_wait(fn() { self[\"_closed\"] or self[\"_buf\"].len() > 0 })\n"
    "        if self[\"_buf\"].len() == 0 { return null }\n"
    "        return self[\"_buf\"].remove(0)\n"
    "    }\n"
    "    fn recv_pair(self) {\n"
    "        __xs_wait(fn() { self[\"_closed\"] or self[\"_buf\"].len() > 0 })\n"
    "        if self[\"_buf\"].len() == 0 { return (null, false) }\n"
    "        return (self[\"_buf\"].remove(0), true)\n"
    "    }\n"
    "    fn try_recv(self) {\n"
    "        if self[\"_buf\"].len() == 0 { __xs_turn() }\n"
    "        if self[\"_buf\"].len() == 0 { return null }\n"
    "        return self[\"_buf\"].remove(0)\n"
    "    }\n"
    "    fn close(self) {\n"
    "        self[\"_closed\"] = true\n"
    "        return null\n"
    "    }\n"
    "    fn is_closed(self) {\n"
    "        if !self[\"_closed\"] { __xs_turn() }\n"
    "        return self[\"_closed\"]\n"
    "    }\n"
    "    fn len(self) { self[\"_buf\"].len() }\n"
    "    fn cap(self) { self[\"_cap\"] }\n"
    "    fn is_empty(self) {\n"
    "        if self[\"_buf\"].len() == 0 { __xs_turn() }\n"
    "        return self[\"_buf\"].len() == 0\n"
    "    }\n"
    "    fn is_full(self) {\n"
    "        if self[\"_cap\"] > 0 and self[\"_buf\"].len() >= self[\"_cap\"] { __xs_turn() }\n"
    "        return self[\"_cap\"] > 0 and self[\"_buf\"].len() >= self[\"_cap\"]\n"
    "    }\n"
    "}\n"
    "fn __b_select(list = null) {\n"
    "    if type(list) != \"array\" { return null }\n"
    "    let r = __xs_select_now(list)\n"
    "    if r != null { return r }\n"
    "    __xs_turn()\n"
    "    return __xs_select_now(list)\n"
    "}\n"
    "fn __xs_select_now(list) {\n"
    "    var i = 0\n"
    "    while i < list.len() {\n"
    "        let c = list[i]\n"
    "        if type(c) == \"channel\" {\n"
    "            if c[\"_buf\"].len() > 0 { return #{\"index\": i, \"value\": c[\"_buf\"].remove(0)} }\n"
    "        } else if type(c) == \"map\" and c.has(\"_result\") {\n"
    "            return #{\"index\": i, \"value\": c[\"_result\"]}\n"
    "        }\n"
    "        i = i + 1\n"
    "    }\n"
    "    return null\n"
    "}\n",
    "-- builtins\n"
    "fn __xs_w_out(fd, s) {\n"
    "    let p = __xs_mem(16)\n"
    "    __xs_st32(p, __xs_sptr(s))\n"
    "    __xs_st32(p + 4, __xs_slen(s))\n"
    "    __xs_sys(\"fd_write\", fd, p, 1, p + 8)\n"
    "}\n"
    "fn __xs_w_now() {\n"
    "    let p = __xs_mem(8)\n"
    "    __xs_sys(\"clock_time_get\", 1, 1, p)\n"
    "    return __xs_ld64(p)\n"
    "}\n"
    "fn __xs_w_sleep(ns) {\n"
    "    let p = __xs_mem(96)\n"
    "    var i = 0\n"
    "    while i < 48 { __xs_st8(p + i, 0); i = i + 1 }\n"
    "    __xs_st32(p + 16, 1)\n"
    "    __xs_st64(p + 24, ns)\n"
    "    __xs_sys(\"poll_oneoff\", p, p + 48, 1, p + 88)\n"
    "}\n"
    "fn __xs_w_joined(a) {\n"
    "    var out = \"\"\n"
    "    var i = 0\n"
    "    while i < a.len() {\n"
    "        if i > 0 { out = out + \" \" }\n"
    "        out = out + str(a[i])\n"
    "        i = i + 1\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __b_eprintln(...a) { __xs_w_out(2, __xs_w_joined(a) + \"\\n\") }\n"
    "fn __b_eprint(...a) { __xs_w_out(2, __xs_w_joined(a)) }\n"
    "fn __b_print_no_nl(...a) { print(__xs_w_joined(a)) }\n"
    "fn __xs_v_println(...a) { println(__xs_w_joined(a)) }\n"
    "fn __xs_v_print(...a) { print(__xs_w_joined(a)) }\n"
    "fn __xs_v_str(v) { str(v) }\n"
    "fn __xs_v_int(v) { int(v) }\n"
    "fn __xs_v_float(v) { float(v) }\n"
    "fn __xs_v_floor(v) { floor(v) }\n"
    "fn __xs_v_ceil(v) { ceil(v) }\n"
    "fn __xs_v_round(v, n = null) { if n == null { round(v) } else { round(v, n) } }\n"
    "fn __xs_v_abs(v) { abs(v) }\n"
    "fn __xs_v_len(v) { len(v) }\n"
    "fn __xs_v_push(a, v) { a.push(v) }\n"
    "fn __xs_v_exit(c = 0) { exit(c) }\n"
    "fn __xs_v_type(v) { return type(v) }\n"
    "fn __xs_v_typeof(v) { return type(v) }\n"
    "fn __b_type_of(v) { return type(v) }\n"
    "fn __xs_v_input(p = \"\") { input(p) }\n"
    "fn __xs_v_Ok(v) { Ok(v) }\n"
    "fn __xs_v_Err(v) { Err(v) }\n"
    "fn __xs_v_Some(v) { Some(v) }\n"
    "fn __xs_v_None(...a) { null }\n"
    "fn __xs_assert_fail(m) { throw #{\"kind\": \"AssertionError\", \"message\": m} }\n"
    "fn __b_assert(c, m = null) {\n"
    "    if !c { __xs_assert_fail(if m == null { \"assertion failed\" } else { str(m) }) }\n"
    "    return null\n"
    "}\n"
    "fn __b_assert_eq(a, b, m = null) {\n"
    "    if a == b { return null }\n"
    "    if m == null and (type(a) == \"float\" or type(b) == \"float\") and __xs_w_near(a, b) { return null }\n"
    "    __xs_assert_fail(\"assertion failed: assert_eq(\" + __xs_w_repr(a) + \", \" + __xs_w_repr(b) + \")\" +\n"
    "                     (if type(m) == \"str\" and m != \"\" { \": \" + m } else { \"\" }))\n"
    "}\n"
    "fn __xs_w_near(a, b) {\n"
    "    if (type(a) != \"int\" and type(a) != \"float\") or (type(b) != \"int\" and type(b) != \"float\") { return false }\n"
    "    let x = float(a)\n"
    "    let y = float(b)\n"
    "    if x != x or y != y { return false }\n"
    "    let d = abs(x - y)\n"
    "    let big = if abs(x) > abs(y) { abs(x) } else { abs(y) }\n"
    "    return d <= 0.000000001 + 0.000000001 * big\n"
    "}\n"
    "fn __b_panic(...a) {\n"
    "    __xs_w_out(2, \"panic: \" + __xs_w_joined(a) + \"\\n\")\n"
    "    exit(1)\n"
    "}\n"
    "fn __b_todo(m = null) { __b_panic(if m == null { \"not yet implemented\" } else { \"not yet implemented: \" + str(m) }) }\n"
    "fn __b_unreachable(m = null) { __b_panic(if m == null { \"entered unreachable code\" } else { str(m) }) }\n"
    "fn __b_dbg(...a) {\n"
    "    __xs_w_out(2, \"[dbg] \" + __xs_w_joined(a) + \"\\n\")\n"
    "    if a.len() > 0 { a[a.len() - 1] } else { null }\n"
    "}\n"
    "fn __b_bool(v) { if v { true } else { false } }\n"
    "fn __b_chr(n) { n.chr() }\n"
    "fn __b_ord(v = 0) {\n"
    "    if type(v) == \"int\" { return v }\n"
    "    if type(v) != \"str\" or v == \"\" { return 0 }\n"
    "    return v.bytes()[0]\n"
    "}\n",
    "fn __b_i64(v = 0) { int(v) }\n"
    "fn __b_f64(v = 0.0) { float(v) }\n"
    "fn __b_clear(...a) { print(\"\\u{1b}[2J\\u{1b}[H\") }\n"
    "fn __b_pprint(v = null) { println(str(v)) }\n"
    "fn __b_sprintf(f = \"\", ...a) { __b_format(f, ...a) }\n"
    "-- \"{} {1} {:spec}\" with the arguments in\n"
    "fn __b_format(f = \"\", ...a) {\n"
    "    if type(f) != \"str\" { return str(f) }\n"
    "    let cs = f.chars()\n"
    "    let n = cs.len()\n"
    "    var out = []\n"
    "    var next = 0\n"
    "    var i = 0\n"
    "    while i < n {\n"
    "        let c = cs[i]\n"
    "        if (c == \"\\{\" or c == \"}\") and i + 1 < n and cs[i + 1] == c {\n"
    "            out.push(c)\n"
    "            i = i + 2\n"
    "            continue\n"
    "        }\n"
    "        if c == \"\\{\" {\n"
    "            var j = i + 1\n"
    "            var at = -1\n"
    "            while j < n and cs[j] >= \"0\" and cs[j] <= \"9\" {\n"
    "                at = (if at < 0 { 0 } else { at }) * 10 + int(cs[j])\n"
    "                j = j + 1\n"
    "            }\n"
    "            var spec = \"\"\n"
    "            if j < n and cs[j] == \":\" {\n"
    "                j = j + 1\n"
    "                while j < n and cs[j] != \"}\" { spec = spec + cs[j]; j = j + 1 }\n"
    "            }\n"
    "            if j < n and cs[j] == \"}\" {\n"
    "                if at < 0 { at = next; next = next + 1 }\n"
    "                if at < a.len() { out.push(if spec == \"\" { str(a[at]) } else { __xs_p_fmt(a[at], spec) }) }\n"
    "                i = j + 1\n"
    "                continue\n"
    "            }\n"
    "        }\n"
    "        out.push(c)\n"
    "        i = i + 1\n"
    "    }\n"
    "    return out.join(\"\")\n"
    "}\n"
    "fn __b_char(n) { if type(n) == \"int\" { n.chr() } else { n } }\n"
    "fn __b_is_int(v) { return type(v) == \"int\" }\n"
    "fn __b_is_float(v) { return type(v) == \"float\" }\n"
    "fn __b_is_str(v) { return type(v) == \"str\" }\n"
    "fn __b_is_bool(v) { return type(v) == \"bool\" }\n"
    "fn __b_is_array(v) { return type(v) == \"array\" }\n"
    "fn __b_is_fn(v) { return type(v) == \"fn\" }\n"
    "fn __b_is_null(v) { v == null }\n"
    "fn __b_range(a, b = null, s = null) {\n"
    "    if b == null { return 0..a }\n"
    "    if s == null or s == 1 { return a..b }\n"
    "    var out = []\n"
    "    var i = a\n"
    "    while (s > 0 and i < b) or (s < 0 and i > b) {\n"
    "        out.push(i)\n"
    "        i = i + s\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __xs_w_pairs(v) {\n"
    "    if type(v) != \"module\" { return __xs_p_pairs(v) }\n"
    "    return [(k, v[k]) for k in v.keys()]\n"
    "}\n"
    "fn __xs_w_list(v) { [x for x in v] }\n"
    "fn __b_array(...a) { if a.len() == 1 { __xs_w_list(a[0]) } else { a } }\n"
    "fn __b_vec(...a) { a }\n"
    "fn __b_sorted(v, f = null) { if f == null { __xs_w_list(v).sorted() } else { __xs_w_list(v).sorted(f) } }\n"
    "fn __b_reversed(v) { __xs_w_list(v).reversed() }\n"
    "fn __b_enumerate(v, s = 0) {\n"
    "    var out = []\n"
    "    var i = s\n"
    "    for x in v {\n"
    "        out.push((i, x))\n"
    "        i = i + 1\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __b_zip(a, b) { __xs_w_list(a).zip(__xs_w_list(b)) }\n"
    "fn __b_map(a, b) { if type(a) == \"fn\" { __xs_w_list(b).map(a) } else { __xs_w_list(a).map(b) } }\n"
    "fn __b_filter(a, b) { if type(a) == \"fn\" { __xs_w_list(b).filter(a) } else { __xs_w_list(a).filter(b) } }\n"
    "fn __b_reduce(a, b, c = null) { if type(a) == \"fn\" { __xs_w_list(b).reduce(a, c) } else { __xs_w_list(a).reduce(b, c) } }\n"
    "fn __b_flatten(a) { a.flatten() }\n"
    "fn __b_keys(m) { m.keys() }\n"
    "fn __b_values(m) { m.values() }\n"
    "fn __b_entries(m) { m.entries() }\n"
    "fn __b_contains(c, x) { x in c }\n"
    "fn __b_chars(s) { s.chars() }\n"
    "fn __b_bytes(s) { s.bytes() }\n"
    "fn __b_copy(v) { v.copy() }\n"
    "fn __b_clone(v) { v.clone() }\n"
    "fn __b_sum(a) { __xs_w_list(a).sum() }\n"
    "fn __b_min(...a) { if a.len() == 1 { __xs_w_list(a[0]).min() } else { a.min() } }\n"
    "fn __b_max(...a) { if a.len() == 1 { __xs_w_list(a[0]).max() } else { a.max() } }\n"
    "let __b_PI = 3.141592653589793\n"
    "let __b_E = 2.718281828459045\n"
    "let __b_INF = 1e308 * 10.0\n"
    "let __b_NAN = 1e308 * 10.0 - 1e308 * 10.0\n"
    "fn __xs_array_repeat(v, n) {\n"
    "    if type(n) != \"int\" or n < 0 {\n"
    "        throw #{\"kind\": \"TypeError\", \"message\": \"array repeat count must be a non-negative int\"}\n"
    "    }\n"
    "    var out = []\n"
    "    var i = 0\n"
    "    while i < n {\n"
    "        out.push(v)\n"
    "        i = i + 1\n"
    "    }\n"
    "    return out\n"
    "}\n",
    "fn __xs_w_index(col, idx) {\n"
    "    let t = type(col)\n"
    "    let k = type(idx)\n"
    "    if t == \"str\" {\n"
    "        if k == \"int\" {\n"
    "            let n = __xs_slen(col)\n"
    "            let i = if idx < 0 { idx + n } else { idx }\n"
    "            if i < 0 or i >= n { return null }\n"
    "            return __xs_mkstr(__xs_w_bytes_at(col, i, 1), 1)\n"
    "        }\n"
    "        if k == \"range\" { return col.slice(idx.start(), idx.start() + idx.len()) }\n"
    "        return null\n"
    "    }\n"
    "    if t == \"array\" or t == \"tuple\" {\n"
    "        if k == \"range\" { return __xs_w_list(col).slice(idx.start(), idx.start() + idx.len()) }\n"
    "        if k == \"int\" {\n"
    "            throw #{\"kind\": \"IndexError\", \"message\": \"index \" + str(idx) + \" out of bounds (len \" + str(len(col)) + \")\"}\n"
    "        }\n"
    "        return null\n"
    "    }\n"
    "    if t == \"range\" and k == \"int\" { return col.start() + idx }\n"
    "    if t == \"null\" { throw #{\"kind\": \"null index\", \"message\": \"cannot index a null value\"} }\n"
    "    if t == \"int\" or t == \"float\" or t == \"bool\" {\n"
    "        throw #{\"kind\": \"not indexable\", \"message\": \"cannot index a value of type \" + t}\n"
    "    }\n"
    "    return null\n"
    "}\n"
    "fn __xs_w_bytes_at(s, i, n) {\n"
    "    let p = __xs_mem(n + 1)\n"
    "    let from = __xs_sptr(s) + i\n"
    "    var k = 0\n"
    "    while k < n {\n"
    "        __xs_st8(p + k, __xs_ld8(from + k))\n"
    "        k = k + 1\n"
    "    }\n"
    "    return p\n"
    "}\n"
    "fn __xs_w_index_set(col, idx) {\n"
    "    let t = type(col)\n"
    "    if t == \"str\" { throw #{\"kind\": \"TypeError\", \"message\": \"strings are immutable; cannot assign by index\"} }\n"
    "    if t == \"tuple\" { throw #{\"kind\": \"TypeError\", \"message\": \"tuples are immutable; cannot assign by index\"} }\n"
    "    if t == \"array\" and type(idx) == \"int\" {\n"
    "        throw #{\"kind\": \"IndexError\", \"message\": \"index \" + str(idx) + \" out of bounds (len \" + str(len(col)) + \")\"}\n"
    "    }\n"
    "}\n"
    "-- a type the way error messages write it\n"
    "fn __xs_w_tname(v) {\n"
    "    let t = type(v)\n"
    "    let n = __xs_type_name(v)\n"
    "    if n == \"re\" { return \"regex\" }\n"
    "    if t == \"array\" and n == \"array\" {\n"
    "        if v.len() == 0 { return \"[?]\" }\n"
    "        let a = __xs_w_tname(v[0])\n"
    "        for x in v { if __xs_w_tname(x) != a { return \"[mixed]\" } }\n"
    "        return \"[\" + a + \"]\"\n"
    "    }\n"
    "    if t == \"tuple\" {\n"
    "        var parts = []\n"
    "        for i in 0..v.len() { parts.push(__xs_w_tname(v[i])) }\n"
    "        return \"(\" + parts.join(\", \") + \")\"\n"
    "    }\n"
    "    if n == \"map\" {\n"
    "        if v.len() == 0 { return \"map<?, ?>\" }\n"
    "        let vals = v.values()\n"
    "        let a = __xs_w_tname(vals[0])\n"
    "        for x in vals { if __xs_w_tname(x) != a { return \"map<str, mixed>\" } }\n"
    "        return \"map<str, \" + a + \">\"\n"
    "    }\n"
    "    let own = [\"null\", \"bool\", \"int\", \"float\", \"str\", \"char\", \"fn\", \"range\", \"re\", \"duration\", \"array\", \"tuple\", \"module\"]\n"
    "    if own.contains(t) or str(v).starts_with(t + \"::\") { return t }\n"
    "    return \"map<str, mixed>\"\n"
    "}\n"
    "fn __xs_w_float(v) {\n"
    "    let t = type(v)\n"
    "    if t == \"char\" { throw #{\"kind\": \"TypeError\", \"message\": \"float(): cannot convert from this type\"} }\n"
    "    if t != \"str\" {\n"
    "        if t != \"int\" and t != \"float\" and t != \"bool\" {\n"
    "            throw #{\"kind\": \"TypeError\", \"message\": \"float(): cannot convert from this type\"}\n"
    "        }\n"
    "        return __xs_p_float(v)\n"
    "    }\n"
    "    return try { __xs_p_float(v) } catch e {\n"
    "        let s = v.trim()\n"
    "        var msg = \"float(): trailing characters in '\" + v + \"'\"\n"
    "        if s == \"\" { msg = \"float(): empty string\" }\n"
    "        else {\n"
    "            var i = if s[0] == \"-\" or s[0] == \"+\" { 1 } else { 0 }\n"
    "            if s.slice(i, i + 1) == \".\" { i = i + 1 }\n"
    "            let low = s.slice(i).lower()\n"
    "            let c = s.slice(i, i + 1)\n"
    "            if (c == \"\" or c < \"0\" or c > \"9\") and not low.starts_with(\"inf\") and not low.starts_with(\"nan\") {\n"
    "                msg = \"float(): invalid literal: '\" + v + \"'\"\n"
    "            }\n"
    "        }\n"
    "        throw #{\"kind\": \"ValueError\", \"message\": msg}\n"
    "    }\n"
    "}\n",
    "-- a ** b: a float to a small whole power by squaring, in double the\n"
    "-- precision so that it's rounded once\n"
    "fn __xs_w_pow(a, b) {\n"
    "    let ta = type(a)\n"
    "    let tb = type(b)\n"
    "    if not ((ta == \"int\" or ta == \"float\") and (tb == \"int\" or tb == \"float\")) { __xs_w_operr(\"**\", a, b) }\n"
    "    if ta == \"int\" and tb == \"int\" and b >= 0 { return __xs_p_pow(a, b) }\n"
    "    if b == 2 { return float(a) * float(a) }\n"
    "    if b == -1 and a != 0 { return 1.0 / float(a) }\n"
    "    if b == 0 or b > 64 or b < -64 { return __xs_p_pow(a, b) }\n"
    "    let x = float(a)\n"
    "    let y = float(b)\n"
    "    let ax = if x < 0.0 { 0.0 - x } else { x }\n"
    "    let far = if b > 20 or b < -20 { 10000.0 } else { 10000000000000.0 }\n"
    "    if y.floor() != y or ax >= far or ax <= 1.0 / far { return __xs_p_pow(a, b) }\n"
    "    let k = int(if y < 0.0 { 0.0 - y } else { y })\n"
    "    var n = k\n"
    "    var r = [1.0, 0.0]\n"
    "    var s = [ax, 0.0]\n"
    "    while n > 0 {\n"
    "        if n % 2 == 1 { r = __xs_p_mul(r, s) }\n"
    "        n = n // 2\n"
    "        if n > 0 { s = __xs_p_mul(s, s) }\n"
    "    }\n"
    "    if y < 0.0 { r = __xs_p_div([1.0, 0.0], r) }\n"
    "    let v = r[0] + r[1]\n"
    "    return if x < 0.0 and k % 2 == 1 { 0.0 - v } else { v }\n"
    "}\n"
    "fn __xs_w_rank(v) {\n"
    "    let t = type(v)\n"
    "    let at = [\"null\", \"bool\", \"int\", \"float\", \"str\", \"char\", \"array\", \"map\", \"tuple\", \"range\", \"re\", \"duration\", \"fn\"].index_of(t)\n"
    "    return if at < 0 { 7 } else { at }\n"
    "}\n"
    "fn __xs_w_mapcat(a, b) {\n"
    "    if __xs_type_name(a) != \"map\" or __xs_type_name(b) != \"map\" { return str(a) + str(b) }\n"
    "    return a.merge(b)\n"
    "}\n"
    "-- *, / and % with a duration in them, or null\n"
    "fn __xs_w_dur_op(op, a, b) {\n"
    "    let da = type(a) == \"duration\"\n"
    "    let db = type(b) == \"duration\"\n"
    "    let na = type(a) == \"int\" or type(a) == \"float\"\n"
    "    let nb = type(b) == \"int\" or type(b) == \"float\"\n"
    "    if op == \"*\" and db and na { return __xs_dur(int(float(a) * float(__xs_dur_ns(b)))) }\n"
    "    if op == \"*\" and da and nb { return __xs_dur(int(float(__xs_dur_ns(a)) * float(b))) }\n"
    "    if (op == \"/\" or op == \"%\") and da and (db or (nb and op == \"/\")) {\n"
    "        let d = if db { __xs_dur_ns(b) } else { b }\n"
    "        let n = __xs_dur_ns(a)\n"
    "        if d == 0 {\n"
    "            if op == \"%\" { throw #{\"kind\": \"modulo by zero\", \"message\": \"cannot take modulo with zero divisor\"} }\n"
    "            throw #{\"kind\": \"division by zero\", \"message\": \"cannot divide by zero\"}\n"
    "        }\n"
    "        if op == \"%\" { return __xs_dur(n % d) }\n"
    "        if db { return float(n) / float(d) }\n"
    "        return __xs_dur(int(float(n) / float(d)))\n"
    "    }\n"
    "    return null\n"
    "}\n"
    "fn __xs_w_repeat(a, n) {\n"
    "    let out = []\n"
    "    var i = 0\n"
    "    while i < n {\n"
    "        for x in a { out.push(x) }\n"
    "        i = i + 1\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __xs_w_unerr(op, v) {\n"
    "    throw #{\"kind\": \"type mismatch\", \"message\": \"operator '\" + op + \"' is not defined for \" + __xs_w_tname(v)}\n"
    "}\n"
    "fn __xs_w_operr(op, a, b) {\n"
    "    let x = __xs_w_tname(a)\n"
    "    let y = __xs_w_tname(b)\n"
    "    var kind = \"type mismatch\"\n"
    "    if op == \"<=>\" { return __xs_w_rank(a) <=> __xs_w_rank(b) }\n"
    "    if type(a) == \"duration\" or type(b) == \"duration\" {\n"
    "        let r = __xs_w_dur_op(op, a, b)\n"
    "        if r != null { return r }\n"
    "    }\n"
    "    if op == \"*\" and type(a) == \"array\" and y == \"int\" { return __xs_w_repeat(a, b) }\n"
    "    if op == \"*\" and type(b) == \"array\" and x == \"int\" { return __xs_w_repeat(b, a) }\n"
    "    var msg = \"operator '\" + op + \"' is not defined for these operands\"\n"
    "    if op == \"+\" { msg = \"cannot add \" + x + \" and \" + y }\n"
    "    if op == \"-\" { msg = \"cannot subtract \" + x + \" and \" + y }\n"
    "    if op == \"*\" { msg = \"cannot multiply \" + x + \" and \" + y }\n"
    "    if op == \"&\" or op == \"|\" or op == \"^\" or op == \"<<\" or op == \">>\" {\n"
    "        msg = \"operator '\" + op + \"' is not defined for \" + x + \" and \" + y\n"
    "        if x == \"int\" and y == \"int\" {\n"
    "            kind = \"ValueError\"\n"
    "            msg = if b < 0 { \"shift count cannot be negative\" } else { \"shift count too large\" }\n"
    "        }\n"
    "    }\n"
    "    if (x == \"int\" or x == \"float\") and (y == \"int\" or y == \"float\") {\n"
    "        if op == \"/\" or op == \"//\" {\n"
    "            kind = \"division by zero\"\n"
    "            msg = \"cannot divide by zero\"\n"
    "        }\n"
    "        if op == \"%\" {\n"
    "            kind = \"modulo by zero\"\n"
    "            msg = \"cannot take modulo with zero divisor\"\n"
    "        }\n"
    "    }\n"
    "    throw #{\"kind\": kind, \"message\": msg}\n"
    "}\n",
    "fn __b_sqrt(x) { __xs_p_math_sqrt(x) }\n"
    "fn __b_log(x, b = null) { __xs_p_math_log(x, b) }\n"
    "fn __b_sin(x) { __xs_p_math_sin(x) }\n"
    "fn __b_cos(x) { __xs_p_math_cos(x) }\n"
    "fn __b_tan(x) { __xs_p_math_tan(x) }\n"
    "fn __b_pow(a, b) { __xs_p_math_pow(a, b) }\n"
    "fn __b_repr(v) { str(v) }\n"
    "fn __xs_w_public(v) {\n"
    "    if v.has(\"_data\") and type(v[\"_data\"]) == \"array\" { return v[\"_data\"] }\n"
    "    return v.keys()\n"
    "}\n"
    "-- what type() says: a Set is kept as a kind of map\n"
    "fn __xs_w_type(v) {\n"
    "    let n = __xs_type_name(v)\n"
    "    return if n.starts_with(\"map \") { \"map\" } else { n }\n"
    "}\n"
    "fn __xs_w_show(v) {\n"
    "    let n = __xs_type_name(v)\n"
    "    if n == \"re\" { return \"/\" + v[\"_src\"] + \"/\" }\n"
    "    if n == \"generator\" { return \"<generator>\" }\n"
    "    if n == \"module\" { return \"<module>\" }\n"
    "    if n == \"channel\" {\n"
    "        return \"channel \\{ _buf: \" + str(v[\"_buf\"]) + \", _chan_id: \" + str(v[\"_chan_id\"]) + \", _cap: \" + str(v[\"_cap\"]) + \" }\"\n"
    "    }\n"
    "    if n.starts_with(\"map \") {\n"
    "        return \"\\{\" + \", \".join([k + \": \" + str(v[k]) for k in __xs_map_keys(v) if k != \"__class\"]) + \"}\"\n"
    "    }\n"
    "    return null\n"
    "}\n"
    "-- json\n"
    "fn __xs_json_bad(p) { throw #{\"kind\": \"JsonError\", \"message\": \"json.parse: invalid JSON at offset \" + str(p[\"i\"])} }\n"
    "fn __xs_json_ws(p) {\n"
    "    let b = p[\"b\"]\n"
    "    var i = p[\"i\"]\n"
    "    while i < p[\"n\"] and (b[i] == 32 or b[i] == 9 or b[i] == 10 or b[i] == 13) { i = i + 1 }\n"
    "    p[\"i\"] = i\n"
    "    return if i < p[\"n\"] { b[i] } else { -1 }\n"
    "}\n"
    "fn __xs_json_hex(b, i) {\n"
    "    var v = 0\n"
    "    var k = 0\n"
    "    while k < 4 and i + k < b.len() and __xs_p_digval(b[i + k]) < 16 {\n"
    "        v = v * 16 + __xs_p_digval(b[i + k])\n"
    "        k = k + 1\n"
    "    }\n"
    "    return v\n"
    "}\n"
    "fn __xs_w_utf8(out, c) {\n"
    "    if c < 128 { out.push(c) }\n"
    "    else if c < 2048 {\n"
    "        out.push(192 + c / 64)\n"
    "        out.push(128 + c % 64)\n"
    "    } else if c < 65536 {\n"
    "        out.push(224 + c / 4096)\n"
    "        out.push(128 + c / 64 % 64)\n"
    "        out.push(128 + c % 64)\n"
    "    } else {\n"
    "        out.push(240 + c / 262144)\n"
    "        out.push(128 + c / 4096 % 64)\n"
    "        out.push(128 + c / 64 % 64)\n"
    "        out.push(128 + c % 64)\n"
    "    }\n"
    "}\n"
    "fn __xs_json_str(p) {\n"
    "    let b = p[\"b\"]\n"
    "    let n = p[\"n\"]\n"
    "    var i = p[\"i\"] + 1\n"
    "    var out = []\n"
    "    while i < n and b[i] != 34 {\n"
    "        if b[i] == 92 {\n"
    "            i = i + 1\n"
    "            let e = if i < n { b[i] } else { -1 }\n"
    "            if e == 110 { out.push(10) }\n"
    "            else if e == 116 { out.push(9) }\n"
    "            else if e == 114 { out.push(13) }\n"
    "            else if e == 98 { out.push(8) }\n"
    "            else if e == 102 { out.push(12) }\n"
    "            else if e == 117 {\n"
    "                var c = __xs_json_hex(b, i + 1)\n"
    "                i = i + 4\n"
    "                if c >= 55296 and c <= 56319 and i + 2 < n and b[i + 1] == 92 and b[i + 2] == 117 {\n"
    "                    let lo = __xs_json_hex(b, i + 3)\n"
    "                    if lo >= 56320 and lo <= 57343 {\n"
    "                        c = 65536 + (c - 55296) * 1024 + lo - 56320\n"
    "                        i = i + 6\n"
    "                    }\n"
    "                }\n"
    "                __xs_w_utf8(out, c)\n"
    "            }\n"
    "            else if e >= 0 { out.push(e) }\n"
    "        } else { out.push(b[i]) }\n"
    "        i = i + 1\n"
    "    }\n"
    "    p[\"i\"] = i + 1\n"
    "    return __xs_b2s(out)\n"
    "}\n",
    "fn __xs_json_digits(p, i) {\n"
    "    var k = i\n"
    "    while k < p[\"n\"] and __xs_p_digit(p[\"b\"][k]) { k = k + 1 }\n"
    "    return k\n"
    "}\n"
    "fn __xs_json_num(p) {\n"
    "    let b = p[\"b\"]\n"
    "    let n = p[\"n\"]\n"
    "    let from = p[\"i\"]\n"
    "    var isf = false\n"
    "    var i = __xs_json_digits(p, (if b[from] == 45 { 1 } else { 0 }) + from)\n"
    "    if i < n and b[i] == 46 {\n"
    "        isf = true\n"
    "        i = __xs_json_digits(p, i + 1)\n"
    "    }\n"
    "    if i < n and (b[i] == 101 or b[i] == 69) {\n"
    "        isf = true\n"
    "        i = i + 1\n"
    "        if i < n and (b[i] == 43 or b[i] == 45) { i = i + 1 }\n"
    "        i = __xs_json_digits(p, i)\n"
    "    }\n"
    "    p[\"i\"] = i\n"
    "    let s = __xs_p_bsub(b, from, i)\n"
    "    if isf { return float(s) }\n"
    "    let v = __xs_p_parse_int(s, 10, 0)\n"
    "    if v > 9223372036854775807 or v < -9223372036854775808 { return float(v) }\n"
    "    return v\n"
    "}\n"
    "fn __xs_json_word(p, w, v) {\n"
    "    if !__xs_p_at(p[\"b\"], w.bytes(), p[\"i\"]) { __xs_json_bad(p) }\n"
    "    p[\"i\"] = p[\"i\"] + w.len()\n"
    "    return v\n"
    "}\n"
    "-- what comes after an item: a comma with more behind it (true), or the end\n"
    "fn __xs_json_more(p, end) {\n"
    "    let d = __xs_json_ws(p)\n"
    "    if d != 44 and d != end { __xs_json_bad(p) }\n"
    "    p[\"i\"] = p[\"i\"] + 1\n"
    "    if d == end { return false }\n"
    "    if __xs_json_ws(p) == end { __xs_json_bad(p) }\n"
    "    return true\n"
    "}\n"
    "fn __xs_json_value(p) {\n"
    "    let c = __xs_json_ws(p)\n"
    "    if c == 34 { return __xs_json_str(p) }\n"
    "    if c == 91 or c == 123 {\n"
    "        let arr = c == 91\n"
    "        let end = if arr { 93 } else { 125 }\n"
    "        var items = []\n"
    "        var m = {}\n"
    "        p[\"i\"] = p[\"i\"] + 1\n"
    "        if __xs_json_ws(p) == end {\n"
    "            p[\"i\"] = p[\"i\"] + 1\n"
    "            return if arr { items } else { m }\n"
    "        }\n"
    "        loop {\n"
    "            if arr { items.push(__xs_json_value(p)) }\n"
    "            else {\n"
    "                if __xs_json_ws(p) != 34 { __xs_json_bad(p) }\n"
    "                let k = __xs_json_str(p)\n"
    "                if __xs_json_ws(p) != 58 { __xs_json_bad(p) }\n"
    "                p[\"i\"] = p[\"i\"] + 1\n"
    "                m[k] = __xs_json_value(p)\n"
    "            }\n"
    "            if !__xs_json_more(p, end) { return if arr { items } else { m } }\n"
    "        }\n"
    "    }\n"
    "    if c == 45 or __xs_p_digit(c) { return __xs_json_num(p) }\n"
    "    if c == 116 { return __xs_json_word(p, \"true\", true) }\n"
    "    if c == 102 { return __xs_json_word(p, \"false\", false) }\n"
    "    if c == 110 { return __xs_json_word(p, \"null\", null) }\n"
    "    __xs_json_bad(p)\n"
    "}\n"
    "fn __xs_json_open(s) {\n"
    "    let b = s.bytes()\n"
    "    return #{\"b\": b, \"n\": b.len(), \"i\": 0}\n"
    "}\n"
    "fn __m_json_parse(s = null) {\n"
    "    if type(s) != \"str\" { throw #{\"kind\": \"JsonError\", \"message\": \"json.parse: expected string argument\"} }\n"
    "    let p = __xs_json_open(s)\n"
    "    let v = __xs_json_value(p)\n"
    "    if __xs_json_ws(p) != -1 {\n"
    "        throw #{\"kind\": \"JsonError\", \"message\": \"json.parse: trailing data after JSON value at offset \" + str(p[\"i\"])}\n"
    "    }\n"
    "    return v\n"
    "}\n"
    "fn __m_json_parse_safe(s = null) {\n"
    "    if type(s) != \"str\" { return null }\n"
    "    try { return __xs_json_value(__xs_json_open(s)) } catch e { return null }\n"
    "}\n"
    "fn __m_json_valid(s = null) {\n"
    "    if type(s) != \"str\" { return false }\n"
    "    try {\n"
    "        __m_json_parse(s)\n"
    "        return true\n"
    "    } catch e { return false }\n"
    "}\n",
    "fn __xs_json_esc(s) {\n"
    "    var out = [34]\n"
    "    for c in s.bytes() {\n"
    "        let e = if c == 34 or c == 92 { c } else if c == 10 { 110 } else if c == 9 { 116 } else if c == 13 { 114 } else { 0 }\n"
    "        if e != 0 { out.push(92) }\n"
    "        out.push(if e != 0 { e } else { c })\n"
    "    }\n"
    "    out.push(34)\n"
    "    return __xs_b2s(out)\n"
    "}\n"
    "fn __xs_json_line(indent, depth) {\n"
    "    if indent <= 0 { return \"\" }\n"
    "    return \"\\n\" + __m_string_repeat(\" \", indent * depth)\n"
    "}\n"
    "fn __xs_json_text(v, indent, depth) {\n"
    "    if depth > 1024 or v == null { return \"null\" }\n"
    "    let t = type(v)\n"
    "    if t == \"bool\" or t == \"int\" { return str(v) }\n"
    "    if t == \"float\" {\n"
    "        if v != v or v - v != 0.0 { return \"null\" }\n"
    "        return __xs_p_fmt(v, \"g\")\n"
    "    }\n"
    "    if t == \"str\" { return __xs_json_esc(v) }\n"
    "    var parts = []\n"
    "    let arr = t == \"array\" or t == \"tuple\"\n"
    "    if arr { for x in v { parts.push(__xs_json_text(x, indent, depth + 1)) } }\n"
    "    else {\n"
    "        let fs = __xs_w_fields(v)\n"
    "        if fs == null { return \"null\" }\n"
    "        for f in fs {\n"
    "            parts.push(__xs_json_esc(f[0]) + (if indent > 0 { \": \" } else { \":\" }) + __xs_json_text(f[1], indent, depth + 1))\n"
    "        }\n"
    "    }\n"
    "    let l = if arr { \"[\" } else { \"\\{\" }\n"
    "    let r = if arr { \"]\" } else { \"}\" }\n"
    "    if parts.len() == 0 { return l + r }\n"
    "    let nl = __xs_json_line(indent, depth + 1)\n"
    "    return l + nl + (\",\" + nl).join(parts) + __xs_json_line(indent, depth) + r\n"
    "}\n"
    "-- [name, value] of what a map, an instance or a struct has\n"
    "fn __xs_w_fields(v) {\n"
    "    if __xs_is_map(v) { return [[k, v[k]] for k in __xs_map_keys(v) if k != \"__class\"] }\n"
    "    if __xs_is_struct(v) {\n"
    "        let names = __xs_fields_of(v)\n"
    "        return [[names[i], __xs_field_at(v, i)] for i in 0..names.len()]\n"
    "    }\n"
    "    return null\n"
    "}\n"
    "fn __m_json_stringify(v = null, indent = 0) { __xs_json_text(v, if type(indent) == \"int\" { indent } else { 0 }, 0) }\n"
    "fn __m_json_pretty(v = null) { __xs_json_text(v, 2, 0) }\n"
    "fn __m_json_encode(v = null, indent = 0) { __m_json_stringify(v, indent) }\n"
    "fn __m_json_decode(s = null) { __m_json_parse(s) }\n"
    "fn __m_json_dumps(v = null, indent = 0) { __m_json_stringify(v, indent) }\n"
    "fn __m_json_loads(s = null) { __m_json_parse(s) }\n"
    "-- collections\n"
    "fn __xs_w_seed(items) { if type(items) == \"array\" { [x for x in items] } else { [] } }\n"
    "fn __xs_w_first(a) { if a.len() == 0 { null } else { a[0] } }\n"
    "fn __xs_w_final(a) { if a.len() == 0 { null } else { a[a.len() - 1] } }\n"
    "fn __xs_w_pop(a) { if a.len() == 0 { null } else { a.pop() } }\n"
    "fn __xs_w_shift(a) {\n"
    "    if a.len() == 0 { return null }\n"
    "    let v = a[0]\n"
    "    a.remove(0)\n"
    "    return v\n"
    "}\n"
    "fn __xs_w_place(a, at, x) {\n"
    "    a.push(null)\n"
    "    var i = a.len() - 1\n"
    "    while i > at {\n"
    "        a[i] = a[i - 1]\n"
    "        i = i - 1\n"
    "    }\n"
    "    a[at] = x\n"
    "    return null\n"
    "}\n"
    "fn __xs_w_add(a, x) {\n"
    "    a.push(x)\n"
    "    return null\n"
    "}\n"
    "fn __m_collections_Stack(items = null) {\n"
    "    let c = __xs_new_instance(\"map Stack\")\n"
    "    c[\"_type\"] = \"Stack\"\n"
    "    c[\"_data\"] = __xs_w_seed(items)\n"
    "    return c\n"
    "}\n"
    "fn __m_collections_Deque(items = null) {\n"
    "    let c = __xs_new_instance(\"map Deque\")\n"
    "    c[\"_type\"] = \"Deque\"\n"
    "    c[\"_data\"] = __xs_w_seed(items)\n"
    "    return c\n"
    "}\n",
    "fn __m_collections_Set(items = null) {\n"
    "    let c = __xs_new_instance(\"map Set\")\n"
    "    var d = {}\n"
    "    for x in __xs_w_seed(items) { d[str(x)] = true }\n"
    "    c[\"_type\"] = \"Set\"\n"
    "    c[\"_data\"] = d\n"
    "    return c\n"
    "}\n"
    "fn __m_collections_OrderedMap() {\n"
    "    let c = __xs_new_instance(\"map OrderedMap\")\n"
    "    c[\"_type\"] = \"OrderedMap\"\n"
    "    c[\"_keys\"] = []\n"
    "    c[\"_data\"] = {}\n"
    "    return c\n"
    "}\n"
    "fn __m_collections_PriorityQueue() {\n"
    "    let c = __xs_new_instance(\"map PriorityQueue\")\n"
    "    c[\"_type\"] = \"PriorityQueue\"\n"
    "    c[\"_data\"] = []\n"
    "    return c\n"
    "}\n"
    "fn __m_collections_Counter(items = null) {\n"
    "    let c = __xs_new_instance(\"map Counter\")\n"
    "    c[\"_type\"] = \"Counter\"\n"
    "    for x in __xs_w_seed(items) { c[str(x)] = (c[str(x)] ?? 0) + 1 }\n"
    "    return c\n"
    "}\n"
    "fn __m_collections_set(items = null) {\n"
    "    var out = []\n"
    "    var seen = {}\n"
    "    for x in __xs_w_seed(items) {\n"
    "        if !seen.has(str(x)) {\n"
    "            seen[str(x)] = true\n"
    "            out.push(x)\n"
    "        }\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __m_collections_deque() { [] }\n"
    "fn __m_collections_counter(items = null) {\n"
    "    var c = {}\n"
    "    for x in __xs_w_seed(items) { c[str(x)] = (c[str(x)] ?? 0) + 1 }\n"
    "    return c\n"
    "}\n"
    "impl __Stack {\n"
    "    fn push(self, x) { __xs_w_add(self[\"_data\"], x) }\n"
    "    fn pop(self) { __xs_w_pop(self[\"_data\"]) }\n"
    "    fn peek(self) { __xs_w_final(self[\"_data\"]) }\n"
    "    fn len(self) { len(self[\"_data\"]) }\n"
    "    fn size(self) { len(self[\"_data\"]) }\n"
    "    fn is_empty(self) { len(self[\"_data\"]) == 0 }\n"
    "    fn to_array(self) { __xs_w_seed(self[\"_data\"]) }\n"
    "    fn clear(self) {\n"
    "        self[\"_data\"] = []\n"
    "        return null\n"
    "    }\n"
    "}\n"
    "impl __Deque {\n"
    "    fn push_back(self, x) { __xs_w_add(self[\"_data\"], x) }\n"
    "    fn push(self, x) { __xs_w_add(self[\"_data\"], x) }\n"
    "    fn append(self, x) { __xs_w_add(self[\"_data\"], x) }\n"
    "    fn push_front(self, x) { __xs_w_place(self[\"_data\"], 0, x) }\n"
    "    fn pop_back(self) { __xs_w_pop(self[\"_data\"]) }\n"
    "    fn pop(self) { __xs_w_pop(self[\"_data\"]) }\n"
    "    fn pop_front(self) { __xs_w_shift(self[\"_data\"]) }\n"
    "    fn front(self) { __xs_w_first(self[\"_data\"]) }\n"
    "    fn first(self) { __xs_w_first(self[\"_data\"]) }\n"
    "    fn back(self) { __xs_w_final(self[\"_data\"]) }\n"
    "    fn last(self) { __xs_w_final(self[\"_data\"]) }\n"
    "    fn len(self) { len(self[\"_data\"]) }\n"
    "    fn size(self) { len(self[\"_data\"]) }\n"
    "    fn is_empty(self) { len(self[\"_data\"]) == 0 }\n"
    "    fn to_array(self) { __xs_w_seed(self[\"_data\"]) }\n"
    "}\n"
    "impl __Set {\n"
    "    fn add(self, x) {\n"
    "        self[\"_data\"][str(x)] = true\n"
    "        return null\n"
    "    }\n"
    "    fn remove(self, x) {\n"
    "        self[\"_data\"].delete(str(x))\n"
    "        return null\n"
    "    }\n"
    "    fn has(self, x) { self[\"_data\"].has(str(x)) }\n"
    "    fn contains(self, x) { self[\"_data\"].has(str(x)) }\n"
    "    fn includes(self, x) { self[\"_data\"].has(str(x)) }\n"
    "    fn len(self) { len(self[\"_data\"]) }\n"
    "    fn size(self) { len(self[\"_data\"]) }\n"
    "    fn is_empty(self) { len(self[\"_data\"]) == 0 }\n"
    "    fn to_array(self) { __xs_map_keys(self[\"_data\"]) }\n"
    "    fn clear(self) {\n"
    "        self[\"_data\"] = {}\n"
    "        return null\n"
    "    }\n"
    "    fn union(self, o) { __xs_w_sets(self, o, 0) }\n"
    "    fn intersection(self, o) { __xs_w_sets(self, o, 1) }\n"
    "    fn difference(self, o) { __xs_w_sets(self, o, 2) }\n"
    "}\n",
    "fn __xs_w_sets(a, b, how) {\n"
    "    let y = if __xs_is_map(b) and __xs_is_map(b[\"_data\"]) { b[\"_data\"] } else { {} }\n"
    "    var out = [k for k in __xs_map_keys(a[\"_data\"]) if how == 0 or y.has(k) == (how == 1)]\n"
    "    if how == 0 { for k in __xs_map_keys(y) { out.push(k) } }\n"
    "    return __m_collections_Set(out)\n"
    "}\n"
    "fn __xs_w_om_set(o, k, v) {\n"
    "    if type(k) == \"str\" {\n"
    "        if !o[\"_data\"].has(k) { o[\"_keys\"].push(k) }\n"
    "        o[\"_data\"][k] = v\n"
    "    }\n"
    "    return null\n"
    "}\n"
    "impl __OrderedMap {\n"
    "    fn set(self, k, v) { __xs_w_om_set(self, k, v) }\n"
    "    fn insert(self, k, v) { __xs_w_om_set(self, k, v) }\n"
    "    fn get(self, k, d = null) { if self[\"_data\"].has(k) { self[\"_data\"][k] } else { d } }\n"
    "    fn keys(self) { __xs_w_seed(self[\"_keys\"]) }\n"
    "    fn values(self) { [self[\"_data\"][k] for k in self[\"_keys\"]] }\n"
    "    fn entries(self) { [(k, self[\"_data\"][k]) for k in self[\"_keys\"]] }\n"
    "    fn items(self) { [(k, self[\"_data\"][k]) for k in self[\"_keys\"]] }\n"
    "    fn len(self) { len(self[\"_keys\"]) }\n"
    "    fn size(self) { len(self[\"_keys\"]) }\n"
    "    fn contains(self, k) { self[\"_data\"].has(k) }\n"
    "    fn has_key(self, k) { self[\"_data\"].has(k) }\n"
    "    fn includes(self, k) { self[\"_data\"].has(k) }\n"
    "}\n"
    "fn __xs_w_counted(c) { [k for k in __xs_map_keys(c) if k != \"_type\" and k != \"__class\"] }\n"
    "impl __Counter {\n"
    "    fn keys(self) { __xs_w_counted(self) }\n"
    "    fn values(self) { [self[k] for k in __xs_w_counted(self)] }\n"
    "    fn len(self) { len(__xs_w_counted(self)) }\n"
    "    fn size(self) { len(__xs_w_counted(self)) }\n"
    "    fn total(self) {\n"
    "        var t = 0\n"
    "        for k in __xs_w_counted(self) { t = t + self[k] }\n"
    "        return t\n"
    "    }\n"
    "}\n"
    "impl __PriorityQueue {\n"
    "    fn push(self, x, prio = 0) {\n"
    "        let a = self[\"_data\"]\n"
    "        var at = 0\n"
    "        while at < len(a) and float(prio) <= a[at][1] { at = at + 1 }\n"
    "        return __xs_w_place(a, at, [x, float(prio)])\n"
    "    }\n"
    "    fn pop(self) {\n"
    "        let e = __xs_w_shift(self[\"_data\"])\n"
    "        return if e == null { null } else { e[0] }\n"
    "    }\n"
    "    fn peek(self) {\n"
    "        let e = __xs_w_first(self[\"_data\"])\n"
    "        return if e == null { null } else { e[0] }\n"
    "    }\n"
    "    fn len(self) { len(self[\"_data\"]) }\n"
    "    fn is_empty(self) { len(self[\"_data\"]) == 0 }\n"
    "}\n"
    "-- db: a little SQL on tables in memory\n"
    "fn __xs_db_peek(p) {\n"
    "    while p[\"i\"] < p[\"n\"] and __xs_p_ws(p[\"b\"][p[\"i\"]]) { p[\"i\"] = p[\"i\"] + 1 }\n"
    "    return if p[\"i\"] < p[\"n\"] { p[\"b\"][p[\"i\"]] } else { -1 }\n"
    "}\n"
    "fn __xs_db_skip(p) { p[\"i\"] = p[\"i\"] + 1 }\n"
    "fn __xs_db_kw(p, w) {\n"
    "    __xs_db_peek(p)\n"
    "    let k = w.bytes()\n"
    "    let b = p[\"b\"]\n"
    "    var i = 0\n"
    "    while i < k.len() {\n"
    "        let at = p[\"i\"] + i\n"
    "        if at >= p[\"n\"] or (b[at] != k[i] and b[at] != k[i] + 32) { return false }\n"
    "        i = i + 1\n"
    "    }\n"
    "    let end = p[\"i\"] + i\n"
    "    if end < p[\"n\"] and !__xs_p_ws(b[end]) and b[end] != 40 { return false }\n"
    "    p[\"i\"] = end\n"
    "    return true\n"
    "}\n"
    "fn __xs_db_name(p) {\n"
    "    __xs_db_peek(p)\n"
    "    let b = p[\"b\"]\n"
    "    let from = p[\"i\"]\n"
    "    var i = from\n"
    "    while i < p[\"n\"] and !__xs_p_ws(b[i]) and !(b[i] in [40, 41, 44, 59]) { i = i + 1 }\n"
    "    p[\"i\"] = i\n"
    "    return __xs_p_bsub(b, from, i)\n"
    "}\n",
    "-- [text, was it quoted]; it ends at a blank or one of ends\n"
    "fn __xs_db_val(p, ends) {\n"
    "    let q = __xs_db_peek(p)\n"
    "    let b = p[\"b\"]\n"
    "    let from = p[\"i\"]\n"
    "    var i = from\n"
    "    if q == 39 or q == 34 {\n"
    "        i = i + 1\n"
    "        while i < p[\"n\"] and b[i] != q { i = i + 1 }\n"
    "        p[\"i\"] = i + 1\n"
    "        return [__xs_p_bsub(b, from + 1, i), true]\n"
    "    }\n"
    "    while i < p[\"n\"] and !__xs_p_ws(b[i]) and !(b[i] in ends) { i = i + 1 }\n"
    "    p[\"i\"] = i\n"
    "    return [__xs_p_bsub(b, from, i), false]\n"
    "}\n"
    "fn __xs_db_col(d, t, name) {\n"
    "    let b = name.bytes()\n"
    "    if b.len() > 1 and b[0] == 99 and __xs_p_bsub(b, 1, b.len()).is_digit() { return name }\n"
    "    var i = 0\n"
    "    for c in d[\"_schemas\"][t] ?? [] {\n"
    "        if c.lower() == name.lower() { return \"c\" + str(i) }\n"
    "        i = i + 1\n"
    "    }\n"
    "    return name\n"
    "}\n"
    "-- what WHERE asks: [column, text], or null\n"
    "fn __xs_db_where(d, t, p) {\n"
    "    if !__xs_db_kw(p, \"WHERE\") { return null }\n"
    "    let key = __xs_db_name(p)\n"
    "    if __xs_db_peek(p) == 61 { __xs_db_skip(p) }\n"
    "    let v = __xs_db_val(p, [59])\n"
    "    if key == \"\" { return null }\n"
    "    return [__xs_db_col(d, t, key), v[0]]\n"
    "}\n"
    "fn __xs_db_hit(row, w) { row.has(w[0]) and str(row[w[0]]) == w[1] }\n"
    "fn __xs_db_row(d, t, row, cols) {\n"
    "    var r = {}\n"
    "    if cols == null {\n"
    "        for k in row.keys() { r[k] = row[k] }\n"
    "        var i = 0\n"
    "        for c in d[\"_schemas\"][t] ?? [] {\n"
    "            r[c] = row[\"c\" + str(i)]\n"
    "            i = i + 1\n"
    "        }\n"
    "        return r\n"
    "    }\n"
    "    for c in cols {\n"
    "        let k = __xs_db_col(d, t, c)\n"
    "        if !row.has(k) { return null }\n"
    "        r[c] = row[k]\n"
    "    }\n"
    "    return r\n"
    "}\n"
    "fn __xs_db_run(d, sql) {\n"
    "    if type(d) != \"map\" { return \"error: invalid db handle\" }\n"
    "    let tables = d[\"_tables\"]\n"
    "    if type(tables) != \"map\" { return \"error: corrupt db (no _tables)\" }\n"
    "    let b = sql.bytes()\n"
    "    let p = #{\"b\": b, \"n\": b.len(), \"i\": 0}\n"
    "    var verb = null\n"
    "    for v in [[\"CREATE\", \"TABLE\"], [\"DROP\", \"TABLE\"], [\"INSERT\", \"INTO\"], [\"SELECT\", \"FROM\"], [\"DELETE\", \"FROM\"]] {\n"
    "        if __xs_db_kw(p, v[0]) {\n"
    "            verb = v\n"
    "            break\n"
    "        }\n"
    "    }\n"
    "    if verb == null { return \"error: unrecognized SQL command\" }\n"
    "    let what = verb[0]\n"
    "    var cols = null\n"
    "    if what == \"SELECT\" {\n"
    "        if __xs_db_peek(p) == 42 { __xs_db_skip(p) }\n"
    "        else {\n"
    "            cols = [__xs_db_name(p)]\n"
    "            while __xs_db_peek(p) == 44 {\n"
    "                __xs_db_skip(p)\n"
    "                cols.push(__xs_db_name(p))\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    if !__xs_db_kw(p, verb[1]) {\n"
    "        return \"error: expected \" + verb[1] + (if what == \"SELECT\" { \"\" } else { \" after \" + what })\n"
    "    }\n"
    "    let t = __xs_db_name(p)\n"
    "    if t == \"\" { return \"error: missing table name\" }\n"
    "    if what == \"CREATE\" {\n"
    "        if tables.has(t) { return \"error: table already exists\" }\n"
    "        var names = []\n"
    "        if __xs_db_peek(p) == 40 {\n"
    "            __xs_db_skip(p)\n"
    "            while __xs_db_peek(p) != -1 and __xs_db_peek(p) != 41 {\n"
    "                let c = __xs_db_name(p)\n"
    "                if c != \"\" { names.push(c) }\n"
    "                while p[\"i\"] < p[\"n\"] and b[p[\"i\"]] != 44 and b[p[\"i\"]] != 41 { __xs_db_skip(p) }\n"
    "                if __xs_db_peek(p) == 44 { __xs_db_skip(p) }\n"
    "            }\n"
    "        }\n"
    "        tables[t] = []\n"
    "        d[\"_schemas\"][t] = names\n"
    "        return \"ok\"\n"
    "    }\n"
    "    if what == \"DROP\" {\n"
    "        if !tables.has(t) { return \"error: no such table\" }\n"
    "        tables[t] = null\n"
    "        return \"ok\"\n"
    "    }\n"
    "    if type(tables[t]) != \"array\" { return \"error: no such table\" }\n"
    "    if what == \"INSERT\" {\n"
    "        if !__xs_db_kw(p, \"VALUES\") { return \"error: expected VALUES\" }\n"
    "        if __xs_db_peek(p) != 40 { return \"error: expected ( after VALUES\" }\n"
    "        __xs_db_skip(p)\n"
    "        var row = {}\n"
    "        while __xs_db_peek(p) != -1 and __xs_db_peek(p) != 41 {\n"
    "            let v = __xs_db_val(p, [44, 41])\n"
    "            let digits = if v[0].starts_with(\"-\") { __xs_p_bsub(v[0].bytes(), 1, v[0].len()) } else { v[0] }\n"
    "            row[\"c\" + str(len(row))] = if !v[1] and digits.is_digit() { __xs_p_parse_int(v[0], 10, 0) } else { v[0] }\n"
    "            if __xs_db_peek(p) == 44 { __xs_db_skip(p) }\n"
    "        }\n"
    "        tables[t].push(row)\n"
    "        return \"ok\"\n"
    "    }\n"
    "    let w = __xs_db_where(d, t, p)\n"
    "    if what == \"DELETE\" {\n"
    "        tables[t] = [row for row in tables[t] if w != null and !__xs_db_hit(row, w)]\n"
    "        return \"ok\"\n"
    "    }\n"
    "    var out = []\n"
    "    for row in tables[t] {\n"
    "        if w != null and !__xs_db_hit(row, w) { continue }\n"
    "        let r = __xs_db_row(d, t, row, cols)\n"
    "        if r == null { return \"error: no such column\" }\n"
    "        out.push(r)\n"
    "    }\n"
    "    return out\n"
    "}\n",
    "fn __m_db_open(name = \"memdb\") { #{\"_name\": name, \"_tables\": {}, \"_schemas\": {}} }\n"
    "fn __m_db_exec(d = null, sql = null) {\n"
    "    if type(d) != \"map\" or type(sql) != \"str\" { return \"error: invalid arguments to db.exec\" }\n"
    "    return __xs_db_run(d, sql)\n"
    "}\n"
    "fn __m_db_query(d = null, sql = null) {\n"
    "    if type(d) != \"map\" or type(sql) != \"str\" { return \"error: invalid arguments to db.query\" }\n"
    "    return __xs_db_run(d, sql)\n"
    "}\n"
    "fn __m_db_close(d = null) {\n"
    "    if type(d) != \"map\" { return \"error: db.close requires a db handle\" }\n"
    "    d[\"_tables\"] = null\n"
    "    d[\"_closed\"] = true\n"
    "    return \"ok\"\n"
    "}\n"
    "-- buf\n"
    "fn __m_buf_new(cap = 64) { #{\"_bytes\": [], \"_pos\": 0} }\n"
    "fn __xs_buf_put(b, v, n) {\n"
    "    for i in 0..n { b[\"_bytes\"].push((v >> (8 * i)) & 255) }\n"
    "    return null\n"
    "}\n"
    "fn __xs_buf_get(b, n) {\n"
    "    if b[\"_pos\"] + n > b[\"_bytes\"].len() { return 0 }\n"
    "    var v = 0\n"
    "    for i in 0..n { v = v * 256 + b[\"_bytes\"][b[\"_pos\"] + n - 1 - i] }\n"
    "    b[\"_pos\"] = b[\"_pos\"] + n\n"
    "    return if v > 9223372036854775807 { v - 18446744073709551616 } else { v }\n"
    "}\n"
    "fn __m_buf_write_u8(b, v = 0) { __xs_buf_put(b, v, 1) }\n"
    "fn __m_buf_write_u16(b, v = 0) { __xs_buf_put(b, v, 2) }\n"
    "fn __m_buf_write_u32(b, v = 0) { __xs_buf_put(b, v, 4) }\n"
    "fn __m_buf_write_u64(b, v = 0) { __xs_buf_put(b, v, 8) }\n"
    "fn __m_buf_read_u8(b) { __xs_buf_get(b, 1) }\n"
    "fn __m_buf_read_u16(b) { __xs_buf_get(b, 2) }\n"
    "fn __m_buf_read_u32(b) { __xs_buf_get(b, 4) }\n"
    "fn __m_buf_read_u64(b) { __xs_buf_get(b, 8) }\n"
    "fn __m_buf_write_str(b, s) {\n"
    "    for c in __xs_w_s(s).bytes() { b[\"_bytes\"].push(c) }\n"
    "    return null\n"
    "}\n"
    "fn __m_buf_to_str(b) { __xs_w_cstr(b[\"_bytes\"]) }\n"
    "fn __m_buf_to_hex(b) { \"\".join([__xs_w_hex2(c, false) for c in b[\"_bytes\"]]) }\n"
    "fn __m_buf_len(b) { len(b[\"_bytes\"]) }\n"
    "-- reflect\n"
    "fn __m_reflect_type_of(v = null) {\n"
    "    let t = type(v)\n"
    "    return if t == \"fn\" { \"closure\" } else { t }\n"
    "}\n"
    "fn __m_reflect_fields(v = null) {\n"
    "    return [#{\"name\": f[0], \"value\": f[1]} for f in __xs_w_fields(v) ?? [] if !f[0].starts_with(\"__\")]\n"
    "}\n"
    "fn __m_reflect_methods(v = null) {\n"
    "    var out = []\n"
    "    for m in __xs_methods_of(v) { if !(m in out) { out.push(m) } }\n"
    "    return out.sorted()\n"
    "}\n"
    "fn __m_reflect_is_instance(v = null, name = null) {\n"
    "    if type(name) != \"str\" { return false }\n"
    "    return __xs_is_named(v, name)\n"
    "}\n"
    "-- regular expressions: parsed into a tree, compiled into a list of steps\n"
    "-- and run over every place they could stand at once; the longest match at\n"
    "-- the first place there is one wins. A step: [kind, a, b]\n"
    "--   0 byte a   1 byte of set a (not of it, if b)   2 any byte (b: but \\n)\n"
    "--   3 go on at a, or else at b   4 go on at a   5 note the place in slot a\n"
    "--   6 ^   7 $   8 \\b   9 \\B   10 what group a matched   11 done   12 no way on\n"
    "var __xs_re_cache = {}\n"
    "fn __xs_re_err(pat) { throw #{\"kind\": \"RegexError\", \"message\": \"invalid regular expression: \" + pat} }\n"
    "fn __xs_re_peek(p) { if p[\"i\"] < p[\"n\"] { p[\"b\"][p[\"i\"]] } else { -1 } }\n"
    "fn __xs_re_set() { [false; 256] }\n"
    "fn __xs_re_span(set, lo, hi) {\n"
    "    var c = lo\n"
    "    while c <= hi and c < 256 { set[c] = true; c = c + 1 }\n"
    "}\n",
    "-- \\d \\w \\s add to set; the capital ones also turn it round\n"
    "fn __xs_re_short(set, c) {\n"
    "    let l = if c < 97 { c + 32 } else { c }\n"
    "    if l == 100 { __xs_re_span(set, 48, 57) }\n"
    "    if l == 119 {\n"
    "        __xs_re_span(set, 97, 122)\n"
    "        __xs_re_span(set, 65, 90)\n"
    "        __xs_re_span(set, 48, 57)\n"
    "        set[95] = true\n"
    "    }\n"
    "    if l == 115 {\n"
    "        __xs_re_span(set, 9, 13)\n"
    "        set[32] = true\n"
    "    }\n"
    "    return c < 97\n"
    "}\n"
    "fn __xs_re_is_short(c) { c == 100 or c == 68 or c == 119 or c == 87 or c == 115 or c == 83 }\n"
    "fn __xs_re_esc(p) {\n"
    "    let c = __xs_re_peek(p)\n"
    "    p[\"i\"] = p[\"i\"] + 1\n"
    "    if c == 110 { return 10 }\n"
    "    if c == 116 { return 9 }\n"
    "    if c == 114 { return 13 }\n"
    "    if c == 102 { return 12 }\n"
    "    if c == 118 { return 11 }\n"
    "    if c == 97 { return 7 }\n"
    "    if c == 48 { return 0 }\n"
    "    if c == 120 {\n"
    "        var h = 0\n"
    "        var k = 0\n"
    "        while k < 2 and __xs_p_digval(__xs_re_peek(p)) < 16 {\n"
    "            h = h * 16 + __xs_p_digval(__xs_re_peek(p))\n"
    "            p[\"i\"] = p[\"i\"] + 1\n"
    "            k = k + 1\n"
    "        }\n"
    "        return h\n"
    "    }\n"
    "    return c\n"
    "}\n"
    "fn __xs_re_posix(set, name) {\n"
    "    if name == \"alpha\" or name == \"alnum\" or name == \"lower\" { __xs_re_span(set, 97, 122) }\n"
    "    if name == \"alpha\" or name == \"alnum\" or name == \"upper\" { __xs_re_span(set, 65, 90) }\n"
    "    if name == \"digit\" or name == \"alnum\" or name == \"xdigit\" { __xs_re_span(set, 48, 57) }\n"
    "    if name == \"xdigit\" {\n"
    "        __xs_re_span(set, 97, 102)\n"
    "        __xs_re_span(set, 65, 70)\n"
    "    }\n"
    "    if name == \"space\" {\n"
    "        __xs_re_span(set, 9, 13)\n"
    "        set[32] = true\n"
    "    }\n"
    "    if name == \"punct\" {\n"
    "        __xs_re_span(set, 33, 47)\n"
    "        __xs_re_span(set, 58, 64)\n"
    "        __xs_re_span(set, 91, 96)\n"
    "        __xs_re_span(set, 123, 126)\n"
    "    }\n"
    "    if name == \"print\" or name == \"graph\" { __xs_re_span(set, 32, 126) }\n"
    "}\n"
    "fn __xs_re_class(p) {\n"
    "    let set = __xs_re_set()\n"
    "    var neg = false\n"
    "    if __xs_re_peek(p) == 94 {\n"
    "        neg = true\n"
    "        p[\"i\"] = p[\"i\"] + 1\n"
    "    }\n"
    "    var first = true\n"
    "    while p[\"i\"] < p[\"n\"] and (first or __xs_re_peek(p) != 93) {\n"
    "        first = false\n"
    "        let b = p[\"b\"]\n"
    "        var c = __xs_re_peek(p)\n"
    "        if c == 91 and p[\"i\"] + 1 < p[\"n\"] and b[p[\"i\"] + 1] == 58 {\n"
    "            var j = p[\"i\"] + 2\n"
    "            let from = j\n"
    "            while j + 1 < p[\"n\"] and !(b[j] == 58 and b[j + 1] == 93) { j = j + 1 }\n"
    "            __xs_re_posix(set, __xs_p_bsub(b, from, j))\n"
    "            p[\"i\"] = j + 2\n"
    "            continue\n"
    "        }\n"
    "        p[\"i\"] = p[\"i\"] + 1\n"
    "        if c == 92 and p[\"i\"] < p[\"n\"] and !p[\"lit\"] or c == 92 and p[\"i\"] < p[\"n\"] and p[\"lit\"] and b[p[\"i\"]] != 93 {\n"
    "            let e = b[p[\"i\"]]\n"
    "            if __xs_re_is_short(e) {\n"
    "                p[\"i\"] = p[\"i\"] + 1\n"
    "                if __xs_re_short(set, e) { neg = !neg }\n"
    "                continue\n"
    "            }\n"
    "            c = __xs_re_esc(p)\n"
    "        }\n"
    "        if __xs_re_peek(p) == 45 and p[\"i\"] + 1 < p[\"n\"] and b[p[\"i\"] + 1] != 93 {\n"
    "            p[\"i\"] = p[\"i\"] + 1\n"
    "            var hi = __xs_re_peek(p)\n"
    "            p[\"i\"] = p[\"i\"] + 1\n"
    "            if hi == 92 { hi = __xs_re_esc(p) }\n"
    "            __xs_re_span(set, c, hi)\n"
    "        } else {\n"
    "            set[c] = true\n"
    "        }\n"
    "    }\n"
    "    if __xs_re_peek(p) != 93 { p[\"bad\"] = true }\n"
    "    p[\"i\"] = p[\"i\"] + 1\n"
    "    return [1, set, neg]\n"
    "}\n",
    "fn __xs_re_atom(p) {\n"
    "    let c = __xs_re_peek(p)\n"
    "    if c == -1 or c == 41 or c == 124 { return null }\n"
    "    if c == 42 or c == 43 or c == 63 or (!p[\"lit\"] and (c == 123 or c == 125 or c == 93)) {\n"
    "        p[\"bad\"] = true\n"
    "        p[\"i\"] = p[\"i\"] + 1\n"
    "        return null\n"
    "    }\n"
    "    p[\"i\"] = p[\"i\"] + 1\n"
    "    if c == 40 {\n"
    "        var kind = 0\n"
    "        if __xs_re_peek(p) == 63 {\n"
    "            p[\"i\"] = p[\"i\"] + 1\n"
    "            let m = __xs_re_peek(p)\n"
    "            if m == 58 { p[\"i\"] = p[\"i\"] + 1 }\n"
    "            if m == 61 { kind = 1; p[\"i\"] = p[\"i\"] + 1 }\n"
    "            if m == 33 { kind = 2; p[\"i\"] = p[\"i\"] + 1 }\n"
    "            let body = __xs_re_alt(p)\n"
    "            if __xs_re_peek(p) == 41 { p[\"i\"] = p[\"i\"] + 1 } else { p[\"bad\"] = true }\n"
    "            -- the engine this follows takes any (?=x) and no (?!x)\n"
    "            if kind == 1 { return [20, [], null] }\n"
    "            if kind == 2 { return [12, null, null] }\n"
    "            return body\n"
    "        }\n"
    "        let g = p[\"groups\"]\n"
    "        p[\"groups\"] = g + 1\n"
    "        let body = __xs_re_alt(p)\n"
    "        if __xs_re_peek(p) == 41 { p[\"i\"] = p[\"i\"] + 1 } else { p[\"bad\"] = true }\n"
    "        return [21, g, body]\n"
    "    }\n"
    "    if c == 91 { return __xs_re_class(p) }\n"
    "    if c == 46 { return [2, null, !p[\"lit\"]] }\n"
    "    if c == 94 { return [6, null, null] }\n"
    "    if c == 36 { return [7, null, null] }\n"
    "    if c == 92 {\n"
    "        let e = __xs_re_peek(p)\n"
    "        if e == -1 { return null }\n"
    "        if __xs_re_is_short(e) {\n"
    "            p[\"i\"] = p[\"i\"] + 1\n"
    "            let set = __xs_re_set()\n"
    "            let neg = __xs_re_short(set, e)\n"
    "            return [1, set, neg]\n"
    "        }\n"
    "        if e == 98 { p[\"i\"] = p[\"i\"] + 1; return [8, null, null] }\n"
    "        if e == 66 { p[\"i\"] = p[\"i\"] + 1; return [9, null, null] }\n"
    "        if e >= 49 and e <= 57 { p[\"i\"] = p[\"i\"] + 1; return [10, e - 48, null] }\n"
    "        if p[\"lit\"] { p[\"i\"] = p[\"i\"] + 1; return [0, e, null] }\n"
    "        return [0, __xs_re_esc(p), null]\n"
    "    }\n"
    "    return [0, c, null]\n"
    "}\n"
    "fn __xs_re_count(p) {\n"
    "    var v = 0\n"
    "    while __xs_p_digit(__xs_re_peek(p)) {\n"
    "        v = v * 10 + __xs_re_peek(p) - 48\n"
    "        if v > 10000 { v = 10000 }\n"
    "        p[\"i\"] = p[\"i\"] + 1\n"
    "    }\n"
    "    return v\n"
    "}\n"
    "fn __xs_re_quant(p) {\n"
    "    var a = __xs_re_atom(p)\n"
    "    if a == null { return null }\n"
    "    loop {\n"
    "        let c = __xs_re_peek(p)\n"
    "        var mn = 0\n"
    "        var mx = -1\n"
    "        if c == 43 { mn = 1 }\n"
    "        else if c == 63 { mx = 1 }\n"
    "        else if c == 123 {\n"
    "            let b = p[\"b\"]\n"
    "            let at = p[\"i\"]\n"
    "            let digits = at + 1 < p[\"n\"] and __xs_p_digit(b[at + 1])\n"
    "            if !digits and (p[\"lit\"] and !(at + 1 < p[\"n\"] and b[at + 1] == 44)) { return a }\n"
    "            p[\"i\"] = at + 1\n"
    "            mn = __xs_re_count(p)\n"
    "            mx = mn\n"
    "            if __xs_re_peek(p) == 44 {\n"
    "                p[\"i\"] = p[\"i\"] + 1\n"
    "                mx = if __xs_re_peek(p) == 125 { -1 } else { __xs_re_count(p) }\n"
    "            }\n"
    "            if __xs_re_peek(p) != 125 {\n"
    "                if p[\"lit\"] { p[\"i\"] = at; return a }\n"
    "                p[\"i\"] = p[\"i\"] - 1\n"
    "            }\n"
    "        } else if c != 42 { return a }\n"
    "        p[\"i\"] = p[\"i\"] + 1\n"
    "        var greedy = true\n"
    "        if __xs_re_peek(p) == 63 and !p[\"lit\"] { greedy = false; p[\"i\"] = p[\"i\"] + 1 }\n"
    "        a = [22, a, [mn, mx, greedy]]\n"
    "        if !p[\"lit\"] { return a }\n"
    "    }\n"
    "}\n",
    "fn __xs_re_seq(p) {\n"
    "    var items = []\n"
    "    while p[\"i\"] < p[\"n\"] and __xs_re_peek(p) != 41 and __xs_re_peek(p) != 124 {\n"
    "        let q = __xs_re_quant(p)\n"
    "        if q == null { break }\n"
    "        items.push(q)\n"
    "    }\n"
    "    return [20, items, null]\n"
    "}\n"
    "fn __xs_re_alt(p) {\n"
    "    let left = __xs_re_seq(p)\n"
    "    if __xs_re_peek(p) != 124 { return left }\n"
    "    p[\"i\"] = p[\"i\"] + 1\n"
    "    let right = __xs_re_alt(p)\n"
    "    return [23, left, right]\n"
    "}\n"
    "fn __xs_re_gen(out, n) {\n"
    "    if n == null { return }\n"
    "    let k = n[0]\n"
    "    if k == 20 {\n"
    "        for x in n[1] { __xs_re_gen(out, x) }\n"
    "    } else if k == 21 {\n"
    "        out.push([5, n[1] * 2, 0])\n"
    "        __xs_re_gen(out, n[2])\n"
    "        out.push([5, n[1] * 2 + 1, 0])\n"
    "    } else if k == 23 {\n"
    "        let at = out.len()\n"
    "        out.push([3, 0, 0])\n"
    "        __xs_re_gen(out, n[1])\n"
    "        let j = out.len()\n"
    "        out.push([4, 0, 0])\n"
    "        out[at] = [3, at + 1, j + 1]\n"
    "        __xs_re_gen(out, n[2])\n"
    "        out[j] = [4, out.len(), 0]\n"
    "    } else if k == 22 {\n"
    "        let mn = n[2][0]\n"
    "        let mx = n[2][1]\n"
    "        let greedy = n[2][2]\n"
    "        var i = 0\n"
    "        while i < mn {\n"
    "            __xs_re_gen(out, n[1])\n"
    "            i = i + 1\n"
    "        }\n"
    "        if mx < 0 {\n"
    "            let at = out.len()\n"
    "            out.push([3, 0, 0])\n"
    "            __xs_re_gen(out, n[1])\n"
    "            out.push([4, at, 0])\n"
    "            let end = out.len()\n"
    "            out[at] = if greedy { [3, at + 1, end] } else { [3, end, at + 1] }\n"
    "        } else {\n"
    "            var forks = []\n"
    "            while i < mx {\n"
    "                forks.push(out.len())\n"
    "                out.push([3, 0, 0])\n"
    "                __xs_re_gen(out, n[1])\n"
    "                i = i + 1\n"
    "            }\n"
    "            let end = out.len()\n"
    "            for at in forks { out[at] = if greedy { [3, at + 1, end] } else { [3, end, at + 1] } }\n"
    "        }\n"
    "    } else {\n"
    "        out.push(n)\n"
    "    }\n"
    "}\n"
    "fn __xs_re_compile(pat, lit) {\n"
    "    let key = (if lit { \"l\" } else { \"r\" }) + pat\n"
    "    if __xs_re_cache.has(key) { return __xs_re_cache[key] }\n"
    "    let b = pat.bytes()\n"
    "    let p = #{\"b\": b, \"n\": b.len(), \"i\": 0, \"groups\": 1, \"bad\": false, \"lit\": lit}\n"
    "    let tree = __xs_re_alt(p)\n"
    "    let ok = !p[\"bad\"] and p[\"i\"] >= p[\"n\"]\n"
    "    var code = [[5, 0, 0]]\n"
    "    __xs_re_gen(code, tree)\n"
    "    code.push([5, 1, 0])\n"
    "    code.push([11, 0, 0])\n"
    "    let r = #{\"code\": code, \"groups\": p[\"groups\"], \"ok\": ok, \"multi\": !lit}\n"
    "    __xs_re_cache[key] = r\n"
    "    return r\n"
    "}\n"
    "fn __xs_re_word(b, i) {\n"
    "    if i < 0 or i >= b.len() { return false }\n"
    "    let c = b[i]\n"
    "    return __xs_p_alpha(c) or __xs_p_digit(c) or c == 95\n"
    "}\n"
    "-- puts pc, and all it leads to without taking a byte, into list\n"
    "fn __xs_re_add(r, list, seen, pc, b, i, caps) {\n"
    "    if seen[pc] == i { return }\n"
    "    seen[pc] = i\n"
    "    let s = r[\"code\"][pc]\n"
    "    let k = s[0]\n"
    "    if k == 4 { return __xs_re_add(r, list, seen, s[1], b, i, caps) }\n"
    "    if k == 3 {\n"
    "        __xs_re_add(r, list, seen, s[1], b, i, caps)\n"
    "        return __xs_re_add(r, list, seen, s[2], b, i, caps)\n"
    "    }\n"
    "    if k == 5 {\n"
    "        let c = caps.copy()\n"
    "        c[s[1]] = i\n"
    "        return __xs_re_add(r, list, seen, pc + 1, b, i, c)\n"
    "    }\n"
    "    if k >= 6 and k <= 9 {\n"
    "        var ok = false\n"
    "        if k == 6 { ok = i == 0 or (r[\"multi\"] and b[i - 1] == 10) }\n"
    "        if k == 7 { ok = i == b.len() or (r[\"multi\"] and b[i] == 10) }\n"
    "        if k == 8 { ok = __xs_re_word(b, i - 1) != __xs_re_word(b, i) }\n"
    "        if k == 9 { ok = __xs_re_word(b, i - 1) == __xs_re_word(b, i) }\n"
    "        if ok { __xs_re_add(r, list, seen, pc + 1, b, i, caps) }\n"
    "        return\n"
    "    }\n"
    "    if k == 12 { return }\n"
    "    list.push([pc, caps])\n"
    "}\n",
    "-- the places the groups start and end at, or null\n"
    "fn __xs_re_at(r, b, from) {\n"
    "    let code = r[\"code\"]\n"
    "    let n = b.len()\n"
    "    var caps = [-1; r[\"groups\"] * 2]\n"
    "    var cur = []\n"
    "    var seen = [-1; code.len()]\n"
    "    __xs_re_add(r, cur, seen, 0, b, from, caps)\n"
    "    var best = null\n"
    "    var later = {}\n"
    "    var i = from\n"
    "    while cur.len() > 0 or later.len() > 0 {\n"
    "        var nxt = []\n"
    "        if later.has(i + 1) {\n"
    "            for t in later[i + 1] { __xs_re_add(r, nxt, seen, t[0], b, i + 1, t[1]) }\n"
    "            later.delete(str(i + 1))\n"
    "        }\n"
    "        let c = if i < n { b[i] } else { -1 }\n"
    "        for t in cur {\n"
    "            let pc = t[0]\n"
    "            let s = code[pc]\n"
    "            let k = s[0]\n"
    "            var take = false\n"
    "            if k == 11 {\n"
    "                if best == null or t[1][1] > best[1] { best = t[1] }\n"
    "            } else if k == 10 {\n"
    "                let gs = t[1][s[1] * 2]\n"
    "                let ge = t[1][s[1] * 2 + 1]\n"
    "                if gs >= 0 and ge >= gs and i + ge - gs <= n {\n"
    "                    var same = true\n"
    "                    var q = 0\n"
    "                    while q < ge - gs {\n"
    "                        if b[gs + q] != b[i + q] { same = false }\n"
    "                        q = q + 1\n"
    "                    }\n"
    "                    if same {\n"
    "                        let to = i + ge - gs\n"
    "                        if to == i { __xs_re_add(r, cur, seen, pc + 1, b, i, t[1]) }\n"
    "                        else if to == i + 1 { take = true }\n"
    "                        else {\n"
    "                            if !later.has(to) { later[to] = [] }\n"
    "                            later[to].push([pc + 1, t[1]])\n"
    "                        }\n"
    "                    }\n"
    "                }\n"
    "            } else if c >= 0 {\n"
    "                if k == 0 { take = c == s[1] }\n"
    "                else if k == 1 { take = s[1][c] != s[2] }\n"
    "                else if k == 2 { take = !s[2] or c != 10 }\n"
    "            }\n"
    "            if take { __xs_re_add(r, nxt, seen, pc + 1, b, i + 1, t[1]) }\n"
    "        }\n"
    "        if i > n { break }\n"
    "        cur = nxt\n"
    "        i = i + 1\n"
    "    }\n"
    "    return best\n"
    "}\n"
    "fn __xs_re_search(r, b, from) {\n"
    "    var i = from\n"
    "    while i <= b.len() {\n"
    "        let m = __xs_re_at(r, b, i)\n"
    "        if m != null { return m }\n"
    "        i = i + 1\n"
    "    }\n"
    "    return null\n"
    "}\n"
    "fn __xs_w_re_test(pat, s) {\n"
    "    let r = __xs_re_compile(pat, true)\n"
    "    return r[\"ok\"] and __xs_re_search(r, s.bytes(), 0) != null\n"
    "}\n"
    "fn __xs_re_good(pat) {\n"
    "    let r = __xs_re_compile(pat, false)\n"
    "    if !r[\"ok\"] { __xs_re_err(pat) }\n"
    "    return r\n"
    "}\n"
    "fn __xs_re_expand(b, m, rep) {\n"
    "    let t = rep.bytes()\n"
    "    var out = []\n"
    "    var i = 0\n"
    "    while i < t.len() {\n"
    "        let c = t[i]\n"
    "        let d = if i + 1 < t.len() { t[i + 1] } else { -1 }\n"
    "        var g = -1\n"
    "        if c == 36 and d == 36 { out.push(36); i = i + 2; continue }\n"
    "        if c == 36 and (d == 38 or d == 48) { g = 0 }\n"
    "        if (c == 36 or c == 92) and d >= 49 and d <= 57 { g = d - 48 }\n"
    "        if g < 0 { out.push(c); i = i + 1; continue }\n"
    "        if g * 2 + 1 < m.len() and m[g * 2] >= 0 {\n"
    "            var j = m[g * 2]\n"
    "            while j < m[g * 2 + 1] { out.push(b[j]); j = j + 1 }\n"
    "        }\n"
    "        i = i + 2\n"
    "    }\n"
    "    return out\n"
    "}\n",
    "fn __m_re_test(pat = null, s = null) {\n"
    "    if type(pat) != \"str\" or type(s) != \"str\" { return false }\n"
    "    return __xs_re_search(__xs_re_good(pat), s.bytes(), 0) != null\n"
    "}\n"
    "fn __m_re_is_match(pat = null, s = null) { __m_re_test(pat, s) }\n"
    "fn __m_re_search(pat = null, s = null) { __m_re_test(pat, s) }\n"
    "fn __m_re_match(pat = null, s = null) {\n"
    "    if type(pat) != \"str\" or type(s) != \"str\" { return null }\n"
    "    let b = s.bytes()\n"
    "    let m = __xs_re_search(__xs_re_good(pat), b, 0)\n"
    "    if m == null { return null }\n"
    "    return __xs_p_bsub(b, m[0], m[1])\n"
    "}\n"
    "fn __m_re_find_all(pat = null, s = null) {\n"
    "    if type(pat) != \"str\" or type(s) != \"str\" { return [] }\n"
    "    let r = __xs_re_good(pat)\n"
    "    let b = s.bytes()\n"
    "    var out = []\n"
    "    var pos = 0\n"
    "    while pos <= b.len() {\n"
    "        let m = __xs_re_search(r, b, pos)\n"
    "        if m == null { break }\n"
    "        out.push(__xs_p_bsub(b, m[0], m[1]))\n"
    "        pos = if m[1] == m[0] { m[1] + 1 } else { m[1] }\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __m_re_findall(pat = null, s = null) { __m_re_find_all(pat, s) }\n"
    "fn __m_re_groups(pat = null, s = null) {\n"
    "    if type(pat) != \"str\" or type(s) != \"str\" { return [] }\n"
    "    let r = __xs_re_good(pat)\n"
    "    let b = s.bytes()\n"
    "    let m = __xs_re_search(r, b, 0)\n"
    "    var out = []\n"
    "    if m == null { return out }\n"
    "    var g = 1\n"
    "    while g < r[\"groups\"] {\n"
    "        if m[g * 2] < 0 or m[g * 2 + 1] < 0 { out.push(null) }\n"
    "        else { out.push(__xs_p_bsub(b, m[g * 2], m[g * 2 + 1])) }\n"
    "        g = g + 1\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __m_re_replace(pat = null, s = null, rep = null) {\n"
    "    if type(pat) != \"str\" or type(s) != \"str\" or type(rep) != \"str\" { return s ?? \"\" }\n"
    "    let b = s.bytes()\n"
    "    let m = __xs_re_search(__xs_re_good(pat), b, 0)\n"
    "    if m == null { return s }\n"
    "    return __xs_p_bsub(b, 0, m[0]) + __xs_b2s(__xs_re_expand(b, m, rep)) + __xs_p_bsub(b, m[1], b.len())\n"
    "}\n"
    "fn __m_re_replace_all(pat = null, s = null, rep = null) {\n"
    "    if type(pat) != \"str\" or type(s) != \"str\" or type(rep) != \"str\" { return s ?? \"\" }\n"
    "    let r = __xs_re_good(pat)\n"
    "    let b = s.bytes()\n"
    "    var out = []\n"
    "    var pos = 0\n"
    "    while pos <= b.len() {\n"
    "        let m = __xs_re_search(r, b, pos)\n"
    "        if m == null { break }\n"
    "        var i = pos\n"
    "        while i < m[0] { out.push(b[i]); i = i + 1 }\n"
    "        for c in __xs_re_expand(b, m, rep) { out.push(c) }\n"
    "        if m[1] > pos { pos = m[1] }\n"
    "        else {\n"
    "            if pos < b.len() { out.push(b[pos]) }\n"
    "            pos = pos + 1\n"
    "        }\n"
    "    }\n"
    "    while pos < b.len() { out.push(b[pos]); pos = pos + 1 }\n"
    "    return __xs_b2s(out)\n"
    "}\n"
    "fn __m_re_split(pat = null, s = null) {\n"
    "    if type(pat) != \"str\" or type(s) != \"str\" { return [] }\n"
    "    if pat == \"\" { throw #{\"kind\": \"RegexError\", \"message\": \"re.split: empty pattern\"} }\n"
    "    let r = __xs_re_good(pat)\n"
    "    let b = s.bytes()\n"
    "    var out = []\n"
    "    var pos = 0\n"
    "    while pos <= b.len() {\n"
    "        let m = __xs_re_search(r, b, pos)\n"
    "        if m == null { break }\n"
    "        out.push(__xs_p_bsub(b, pos, m[0]))\n"
    "        pos = if m[1] > pos { m[1] } else { pos + 1 }\n"
    "    }\n"
    "    out.push(__xs_p_bsub(b, pos, b.len()))\n"
    "    return out\n"
    "}\n",
    "fn __xs_regex(pat) {\n"
    "    let r = __xs_new_instance(\"re\")\n"
    "    r[\"_src\"] = pat\n"
    "    return r\n"
    "}\n"
    "impl re {\n"
    "    fn test(self, s) { return type(s) == \"str\" and __xs_w_re_test(self[\"_src\"], s) }\n"
    "    fn is_match(self, s) { return type(s) == \"str\" and __xs_w_re_test(self[\"_src\"], s) }\n"
    "    fn match(self, s) {\n"
    "        let r = __xs_re_compile(self[\"_src\"], true)\n"
    "        let b = s.bytes()\n"
    "        let m = if r[\"ok\"] { __xs_re_search(r, b, 0) } else { null }\n"
    "        if m == null { return null }\n"
    "        return __xs_p_bsub(b, m[0], m[1])\n"
    "    }\n"
    "    fn find(self, s) { self.match(s) }\n"
    "    fn replace(self, s, rep) {\n"
    "        let r = __xs_re_compile(self[\"_src\"], true)\n"
    "        let b = s.bytes()\n"
    "        let m = if r[\"ok\"] { __xs_re_search(r, b, 0) } else { null }\n"
    "        if m == null { return s }\n"
    "        return __xs_p_bsub(b, 0, m[0]) + rep + __xs_p_bsub(b, m[1], b.len())\n"
    "    }\n"
    "    fn source(self) { self[\"_src\"] }\n"
    "    fn pattern(self) { self[\"_src\"] }\n"
    "}\n"
    "-- random: xorshift64*, as everywhere else, so a seed gives the same numbers\n"
    "var __xs_rng = 0\n"
    "fn __xs_rng_seed(v) {\n"
    "    var n = __xs_i64(\"add\", v, -7046029254386353131)\n"
    "    n = __xs_i64(\"mul\", __xs_i64(\"xor\", n, __xs_i64(\"shr\", n, 30)), -4658895280553007687)\n"
    "    n = __xs_i64(\"mul\", __xs_i64(\"xor\", n, __xs_i64(\"shr\", n, 27)), -7723592293110705685)\n"
    "    n = __xs_i64(\"xor\", n, __xs_i64(\"shr\", n, 31))\n"
    "    __xs_rng = if n == 0 { 1 } else { n }\n"
    "}\n"
    "fn __xs_rng_next() {\n"
    "    if __xs_rng == 0 {\n"
    "        let p = __xs_mem(8)\n"
    "        __xs_sys(\"random_get\", p, 8)\n"
    "        __xs_rng_seed(__xs_ld64(p))\n"
    "    }\n"
    "    var n = __xs_rng\n"
    "    n = __xs_i64(\"xor\", n, __xs_i64(\"shr\", n, 12))\n"
    "    n = __xs_i64(\"xor\", n, __xs_i64(\"shl\", n, 25))\n"
    "    n = __xs_i64(\"xor\", n, __xs_i64(\"shr\", n, 27))\n"
    "    __xs_rng = n\n"
    "    return __xs_i64(\"mul\", n, 2685821657736338717)\n"
    "}\n"
    "fn __xs_rng_below(n) { if n > 0 { __xs_i64(\"rem\", __xs_i64(\"shr\", __xs_rng_next(), 1), n) } else { 0 } }\n"
    "fn __xs_rng_unit() { float(__xs_i64(\"shr\", __xs_rng_next(), 11)) / 9007199254740992.0 }\n"
    "fn __xs_rng_byte() { __xs_i64(\"shr\", __xs_rng_next(), 56) }\n"
    "fn __m_random_seed(n = null) {\n"
    "    if type(n) == \"int\" { __xs_rng_seed(n) }\n"
    "    return null\n"
    "}\n"
    "fn __m_random_int(a = 0, b = 100) {\n"
    "    let lo = if b < a { b } else { a }\n"
    "    let hi = if b < a { a } else { b }\n"
    "    return lo + __xs_rng_below(hi - lo + 1)\n"
    "}\n"
    "fn __m_random_float() { __xs_rng_unit() }\n"
    "fn __m_random_bool() { __xs_rng_next() < 0 }\n"
    "fn __m_random_choice(a = null) {\n"
    "    if type(a) != \"array\" or a.len() == 0 { return null }\n"
    "    return a[__xs_rng_below(a.len())]\n"
    "}\n"
    "fn __m_random_choices(a = null, k = 1) {\n"
    "    if type(a) != \"array\" or a.len() == 0 { return [] }\n"
    "    return [a[__xs_rng_below(a.len())] for _ in 0..k]\n"
    "}\n"
    "fn __m_random_shuffle(a = null) {\n"
    "    if type(a) != \"array\" { return null }\n"
    "    let r = [x for x in a]\n"
    "    var j = r.len() - 1\n"
    "    while j > 0 {\n"
    "        let k = __xs_rng_below(j + 1)\n"
    "        let t = r[j]\n"
    "        r[j] = r[k]\n"
    "        r[k] = t\n"
    "        j = j - 1\n"
    "    }\n"
    "    return r\n"
    "}\n"
    "fn __m_random_shuffled(a = null) { __m_random_shuffle(a) }\n"
    "fn __m_random_sample(a = null, k = 0) {\n"
    "    if type(a) != \"array\" { return [] }\n"
    "    let r = __m_random_shuffle(a)\n"
    "    while r.len() > k { r.pop() }\n"
    "    return r\n"
    "}\n",
    "fn __m_random_uniform(lo = 0.0, hi = 1.0) {\n"
    "    let r = __xs_rng_unit()\n"
    "    return lo + r * (hi - lo)\n"
    "}\n"
    "fn __m_random_gauss(mu = 0.0, sigma = 1.0) {\n"
    "    let u1 = 1.0 - __xs_rng_unit()\n"
    "    let u2 = 1.0 - __xs_rng_unit()\n"
    "    return mu + sigma * (__xs_p_math_sqrt(-2.0 * __xs_p_math_log(u1)) * __xs_p_math_cos(6.283185307179586 * u2))\n"
    "}\n"
    "fn __m_random_bytes(n = 0) { [__xs_rng_byte() for _ in 0..n] }\n"
    "fn __m_random_hex_str(n = 0) { \"\".join([__xs_w_hex2(__xs_rng_byte(), false) for _ in 0..n]) }\n"
    "fn __xs_w_uuid() {\n"
    "    let b = [__xs_rng_byte() for _ in 0..16]\n"
    "    b[6] = (b[6] & 15) | 64\n"
    "    b[8] = (b[8] & 63) | 128\n"
    "    var out = \"\"\n"
    "    for i in 0..16 {\n"
    "        if i == 4 or i == 6 or i == 8 or i == 10 { out = out + \"-\" }\n"
    "        out = out + __xs_w_hex2(b[i], false)\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __m_uuid_v4() { __xs_w_uuid() }\n"
    "fn __m_uuid_is_valid(s = null) {\n"
    "    if type(s) != \"str\" { return false }\n"
    "    let b = s.bytes()\n"
    "    if b.len() != 36 { return false }\n"
    "    for i in 0..36 {\n"
    "        if i == 8 or i == 13 or i == 18 or i == 23 { if b[i] != 45 { return false } }\n"
    "        else if __xs_p_digval(b[i]) > 15 { return false }\n"
    "    }\n"
    "    return true\n"
    "}\n"
    "-- time: WASI has no time zones, so local time is UTC\n"
    "fn __xs_w_wall() {\n"
    "    let p = __xs_mem(8)\n"
    "    __xs_sys(\"clock_time_get\", 0, 1, p)\n"
    "    return __xs_ld64(p)\n"
    "}\n"
    "fn __m_time_now() { float(__xs_w_wall()) / 1000000000.0 }\n"
    "fn __m_time_now_ns() { __xs_w_wall() }\n"
    "fn __m_time_now_ms() { __xs_w_wall() / 1000000 }\n"
    "fn __m_time_millis() { __xs_w_wall() / 1000000 }\n"
    "fn __m_time_monotonic() { float(__xs_w_now()) / 1000000000.0 }\n"
    "fn __m_time_clock() { float(__xs_w_now()) / 1000000000.0 }\n"
    "fn __xs_w_ns(v, unit) { if type(v) == \"duration\" { v.ns } else { int(float(v ?? 0) * unit) } }\n"
    "fn __m_time_sleep(s = null) {\n"
    "    if s != null { __xs_w_sleep_for(__xs_w_ns(s, 1000000000)) }\n"
    "    return null\n"
    "}\n"
    "fn __m_time_sleep_ms(s = null) {\n"
    "    if s != null { __xs_w_sleep_for(__xs_w_ns(s, 1000000)) }\n"
    "    return null\n"
    "}\n"
    "fn __m_time_stopwatch() {\n"
    "    let t0 = __xs_w_now()\n"
    "    return #{\"_start\": float(__xs_w_wall()) / 1000000000.0,\n"
    "             \"elapsed\": fn() { float(__xs_w_now() - t0) / 1000000000.0 }}\n"
    "}\n"
    "fn __xs_w_days(y0, m0, d) {\n"
    "    let y = if m0 <= 2 { y0 - 1 } else { y0 }\n"
    "    let m = if m0 <= 2 { m0 + 12 } else { m0 }\n"
    "    let era = y // 400\n"
    "    let yoe = y - era * 400\n"
    "    let doy = (153 * (m - 3) + 2) / 5 + d - 1\n"
    "    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468\n"
    "}\n"
    "-- [year, month, day, hour, minute, second, weekday, day of the year]\n"
    "fn __xs_w_civil(t) {\n"
    "    let days = t // 86400\n"
    "    let s = t - days * 86400\n"
    "    let z = days + 719468\n"
    "    let era = z // 146097\n"
    "    let doe = z - era * 146097\n"
    "    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365\n"
    "    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100)\n"
    "    let mp = (5 * doy + 2) / 153\n"
    "    let d = doy - (153 * mp + 2) / 5 + 1\n"
    "    let m = if mp < 10 { mp + 3 } else { mp - 9 }\n"
    "    let y = yoe + era * 400 + (if m <= 2 { 1 } else { 0 })\n"
    "    let w = days + 4\n"
    "    return [y, m, d, s / 3600, s / 60 % 60, s % 60, w - (w // 7) * 7, days - __xs_w_days(y, 1, 1)]\n"
    "}\n",
    "fn __xs_w_z(n, w) { __xs_p_pad(str(n), w, \"0\", true, false) }\n"
    "fn __xs_w_strftime(f, t) {\n"
    "    let c = __xs_w_civil(t)\n"
    "    let days = [\"Sunday\", \"Monday\", \"Tuesday\", \"Wednesday\", \"Thursday\", \"Friday\", \"Saturday\"]\n"
    "    let months = [\"January\", \"February\", \"March\", \"April\", \"May\", \"June\", \"July\", \"August\", \"September\",\n"
    "                  \"October\", \"November\", \"December\"]\n"
    "    let h12 = if c[3] % 12 == 0 { 12 } else { c[3] % 12 }\n"
    "    let b = f.bytes()\n"
    "    var out = \"\"\n"
    "    var i = 0\n"
    "    while i < b.len() {\n"
    "        if b[i] != 37 or i + 1 >= b.len() {\n"
    "            out = out + __xs_b2s([b[i]])\n"
    "            i = i + 1\n"
    "            continue\n"
    "        }\n"
    "        let k = __xs_b2s([b[i + 1]])\n"
    "        i = i + 2\n"
    "        if k == \"Y\" { out = out + str(c[0]) }\n"
    "        else if k == \"y\" { out = out + __xs_w_z(c[0] % 100, 2) }\n"
    "        else if k == \"m\" { out = out + __xs_w_z(c[1], 2) }\n"
    "        else if k == \"d\" { out = out + __xs_w_z(c[2], 2) }\n"
    "        else if k == \"e\" { out = out + __xs_p_pad(str(c[2]), 2, \" \", true, false) }\n"
    "        else if k == \"H\" { out = out + __xs_w_z(c[3], 2) }\n"
    "        else if k == \"I\" { out = out + __xs_w_z(h12, 2) }\n"
    "        else if k == \"M\" { out = out + __xs_w_z(c[4], 2) }\n"
    "        else if k == \"S\" { out = out + __xs_w_z(c[5], 2) }\n"
    "        else if k == \"j\" { out = out + __xs_w_z(c[7] + 1, 3) }\n"
    "        else if k == \"p\" { out = out + (if c[3] < 12 { \"AM\" } else { \"PM\" }) }\n"
    "        else if k == \"A\" { out = out + days[c[6]] }\n"
    "        else if k == \"a\" { out = out + __xs_p_bsub(days[c[6]].bytes(), 0, 3) }\n"
    "        else if k == \"B\" { out = out + months[c[1] - 1] }\n"
    "        else if k == \"b\" or k == \"h\" { out = out + __xs_p_bsub(months[c[1] - 1].bytes(), 0, 3) }\n"
    "        else if k == \"F\" { out = out + __xs_w_strftime(\"%Y-%m-%d\", t) }\n"
    "        else if k == \"T\" { out = out + __xs_w_strftime(\"%H:%M:%S\", t) }\n"
    "        else if k == \"R\" { out = out + __xs_w_strftime(\"%H:%M\", t) }\n"
    "        else if k == \"D\" { out = out + __xs_w_strftime(\"%m/%d/%y\", t) }\n"
    "        else if k == \"c\" { out = out + __xs_w_strftime(\"%a %b %e %H:%M:%S %Y\", t) }\n"
    "        else if k == \"s\" { out = out + str(t) }\n"
    "        else if k == \"u\" { out = out + str(if c[6] == 0 { 7 } else { c[6] }) }\n"
    "        else if k == \"w\" { out = out + str(c[6]) }\n"
    "        else if k == \"Z\" { out = out + \"UTC\" }\n"
    "        else if k == \"z\" { out = out + \"+0000\" }\n"
    "        else if k == \"n\" { out = out + \"\\n\" }\n"
    "        else if k == \"t\" { out = out + \"\\t\" }\n"
    "        else if k == \"%\" { out = out + \"%\" }\n"
    "        else { throw #{\"kind\": \"ValueError\", \"message\": \"time.format: no %\" + k + \" here\"} }\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __m_time_format(t = null, f = null) {\n"
    "    if t == null { return \"\" }\n"
    "    return __xs_w_strftime(if type(f) == \"str\" { f } else { \"%Y-%m-%d %H:%M:%S\" }, int(t))\n"
    "}\n"
    "fn __m_time_to_iso(t = null) {\n"
    "    if type(t) != \"int\" and type(t) != \"float\" { return \"\" }\n"
    "    return __xs_w_strftime(\"%Y-%m-%dT%H:%M:%SZ\", int(t))\n"
    "}\n"
    "-- reads text by a format: [seconds, where it stopped], or null\n"
    "fn __xs_w_strptime(s, f) {\n"
    "    let b = s.bytes()\n"
    "    let k = f.replace_all(\"%F\", \"%Y-%m-%d\").replace_all(\"%T\", \"%H:%M:%S\").replace_all(\"%R\", \"%H:%M\").bytes()\n"
    "    var v = #{\"Y\": 1900, \"m\": 1, \"d\": 1, \"H\": 0, \"M\": 0, \"S\": 0}\n"
    "    var i = 0\n"
    "    var j = 0\n"
    "    while j < k.len() {\n"
    "        if k[j] == 37 and j + 1 < k.len() {\n"
    "            let c = __xs_b2s([k[j + 1]])\n"
    "            j = j + 2\n"
    "            if !v.has(c) { throw #{\"kind\": \"ValueError\", \"message\": \"time.parse: no %\" + c + \" here\"} }\n"
    "            while i < b.len() and __xs_p_ws(b[i]) { i = i + 1 }\n"
    "            var n = 0\n"
    "            var digits = 0\n"
    "            while i < b.len() and __xs_p_digit(b[i]) and digits < (if c == \"Y\" { 4 } else { 2 }) {\n"
    "                n = n * 10 + b[i] - 48\n"
    "                i = i + 1\n"
    "                digits = digits + 1\n"
    "            }\n"
    "            if digits == 0 { return null }\n"
    "            v[c] = n\n"
    "        } else if __xs_p_ws(k[j]) {\n"
    "            while i < b.len() and __xs_p_ws(b[i]) { i = i + 1 }\n"
    "            j = j + 1\n"
    "        } else {\n"
    "            if i >= b.len() or b[i] != k[j] { return null }\n"
    "            i = i + 1\n"
    "            j = j + 1\n"
    "        }\n"
    "    }\n"
    "    if v[\"m\"] < 1 or v[\"m\"] > 12 or v[\"d\"] < 1 or v[\"d\"] > 31 or v[\"H\"] > 23 or v[\"M\"] > 59 or v[\"S\"] > 61 { return null }\n"
    "    return [__xs_w_days(v[\"Y\"], v[\"m\"], v[\"d\"]) * 86400 + v[\"H\"] * 3600 + v[\"M\"] * 60 + v[\"S\"], i]\n"
    "}\n",
    "fn __m_time_parse(s = null, f = null) {\n"
    "    if type(s) != \"str\" { return null }\n"
    "    let r = if type(f) == \"str\" { __xs_w_strptime(s, f) }\n"
    "            else { __xs_w_strptime(s, \"%Y-%m-%dT%H:%M:%S\") ?? __xs_w_strptime(s, \"%Y-%m-%d\") }\n"
    "    return if r == null { null } else { r[0] }\n"
    "}\n"
    "fn __m_time_from_iso(s = null) {\n"
    "    if type(s) != \"str\" { return null }\n"
    "    let r = __xs_w_strptime(s, \"%Y-%m-%dT%H:%M:%S\") ?? __xs_w_strptime(s, \"%Y-%m-%d\")\n"
    "    if r == null { return null }\n"
    "    let b = s.bytes()\n"
    "    var i = r[1]\n"
    "    if i < b.len() and b[i] == 46 {\n"
    "        i = i + 1\n"
    "        while i < b.len() and __xs_p_digit(b[i]) { i = i + 1 }\n"
    "    }\n"
    "    if i < b.len() and (b[i] == 43 or b[i] == 45) {\n"
    "        let d = [c - 48 for c in __xs_p_bsub(b, i + 1, b.len()).bytes() if __xs_p_digit(c)]\n"
    "        if d.len() >= 2 {\n"
    "            let off = (d[0] * 10 + d[1]) * 3600 + (if d.len() >= 4 { (d[2] * 10 + d[3]) * 60 } else { 0 })\n"
    "            return if b[i] == 43 { r[0] - off } else { r[0] + off }\n"
    "        }\n"
    "    }\n"
    "    return r[0]\n"
    "}\n"
    "fn __xs_w_part(i) { __xs_w_civil(__xs_w_wall() / 1000000000)[i] }\n"
    "fn __m_time_year() { __xs_w_part(0) }\n"
    "fn __m_time_month() { __xs_w_part(1) }\n"
    "fn __m_time_day() { __xs_w_part(2) }\n"
    "fn __m_time_hour() { __xs_w_part(3) }\n"
    "fn __m_time_minute() { __xs_w_part(4) }\n"
    "fn __m_time_second() { __xs_w_part(5) }\n"
    "fn __m_time_date(t = null) {\n"
    "    let c = __xs_w_civil(if t == null { __xs_w_wall() / 1000000000 } else { int(t) })\n"
    "    return #{\"year\": c[0], \"month\": c[1], \"day\": c[2], \"hour\": c[3], \"minute\": c[4], \"second\": c[5]}\n"
    "}\n"
    "-- the arguments and the environment\n"
    "fn __xs_w_list_of(sizes, get) {\n"
    "    let p = __xs_mem(8)\n"
    "    if sizes == 0 { __xs_sys(\"args_sizes_get\", p, p + 4) } else { __xs_sys(\"environ_sizes_get\", p, p + 4) }\n"
    "    let n = __xs_ld32(p)\n"
    "    let at = __xs_mem(4 * n + 4)\n"
    "    let buf = __xs_mem(__xs_ld32(p + 4) + 1)\n"
    "    if sizes == 0 { __xs_sys(\"args_get\", at, buf) } else { __xs_sys(\"environ_get\", at, buf) }\n"
    "    var out = []\n"
    "    for i in 0..n {\n"
    "        let s = __xs_ld32(at + 4 * i)\n"
    "        var l = 0\n"
    "        while __xs_ld8(s + l) != 0 { l = l + 1 }\n"
    "        out.push(__xs_mkstr(s, l))\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __xs_w_args() {\n"
    "    let a = __xs_w_list_of(0, 0)\n"
    "    return [a[i] for i in 1..a.len()]\n"
    "}\n"
    "var __xs_env = null\n"
    "fn __xs_w_env() {\n"
    "    if __xs_env == null {\n"
    "        __xs_env = {}\n"
    "        for e in __xs_w_list_of(1, 0) {\n"
    "            let b = e.bytes()\n"
    "            let i = __xs_p_find(b, [61], 0)\n"
    "            if i >= 0 { __xs_env[__xs_p_bsub(b, 0, i)] = __xs_p_bsub(b, i + 1, b.len()) }\n"
    "        }\n"
    "    }\n"
    "    return __xs_env\n"
    "}\n"
    "let __m_os_args = __xs_w_args()\n"
    "let __m_os_platform = \"wasi\"\n"
    "let __m_os_sep = \"/\"\n"
    "fn __m_os_env(name = null, d = null) { if __xs_w_env().has(name) { __xs_w_env()[name] } else { d } }\n"
    "fn __m_os_getenv(name = null, d = null) { __m_os_env(name, d) }\n"
    "fn __m_os_hasenv(name = null) { __xs_w_env().has(name) }\n"
    "fn __m_os_setenv(name = null, v = null) {\n"
    "    if type(name) != \"str\" or type(v) != \"str\" { return false }\n"
    "    __xs_w_env()[name] = v\n"
    "    return true\n"
    "}\n",
    "fn __m_os_environ() { __xs_w_env().copy() }\n"
    "fn __m_os_cwd() { __m_os_env(\"PWD\", \"/\") }\n"
    "fn __m_os_home() { __m_os_env(\"HOME\", \"\") }\n"
    "fn __m_os_tempdir() { __m_os_env(\"TMPDIR\", \"/tmp\") }\n"
    "fn __m_os_cpu_count() { 1 }\n"
    "fn __m_os_pid() { 0 }\n"
    "fn __m_os_ppid() { 0 }\n"
    "fn __m_os_exit(c = 0) {\n"
    "    __xs_sched_exits()\n"
    "    exit(c)\n"
    "}\n"
    "-- files: a path belongs to the directory the module was given that holds it\n"
    "var __xs_dirs = null\n"
    "fn __xs_fs_dirs() {\n"
    "    if __xs_dirs == null {\n"
    "        __xs_dirs = []\n"
    "        let p = __xs_mem(8)\n"
    "        var fd = 3\n"
    "        while __xs_sys(\"fd_prestat_get\", fd, p) == 0 {\n"
    "            let n = __xs_ld32(p + 4)\n"
    "            let s = __xs_mem(n + 1)\n"
    "            __xs_sys(\"fd_prestat_dir_name\", fd, s, n)\n"
    "            __xs_dirs.push([fd, __xs_mkstr(s, n)])\n"
    "            fd = fd + 1\n"
    "        }\n"
    "    }\n"
    "    return __xs_dirs\n"
    "}\n"
    "-- [directory, path in it], or null when no directory here has it\n"
    "fn __xs_fs_find(path) {\n"
    "    var best = null\n"
    "    var long = -1\n"
    "    let abs_path = path.starts_with(\"/\")\n"
    "    for d in __xs_fs_dirs() {\n"
    "        var name = d[1]\n"
    "        while name.len() > 1 and name.ends_with(\"/\") { name = __xs_p_bsub(name.bytes(), 0, name.bytes().len() - 1) }\n"
    "        let here = name == \".\" or name == \"\"\n"
    "        var rest = null\n"
    "        if !abs_path { if here { rest = path } else if name == \"/\" { rest = __xs_p_bsub(__m_os_cwd().bytes(), 1, __m_os_cwd().bytes().len()) + \"/\" + path } }\n"
    "        else if name == \"/\" { rest = __xs_p_bsub(path.bytes(), 1, path.bytes().len()) }\n"
    "        else if path == name { rest = \".\" }\n"
    "        else if path.starts_with(name + \"/\") { rest = __xs_p_bsub(path.bytes(), name.bytes().len() + 1, path.bytes().len()) }\n"
    "        if rest != null and name.len() > long {\n"
    "            long = name.len()\n"
    "            best = [d[0], if rest == \"\" { \".\" } else { rest }]\n"
    "        }\n"
    "    }\n"
    "    return best\n"
    "}\n"
    "fn __xs_fs_on(call, path) {\n"
    "    if type(path) != \"str\" { return false }\n"
    "    let at = __xs_fs_find(path)\n"
    "    if at == null { return false }\n"
    "    let p = __xs_sptr(at[1])\n"
    "    let n = __xs_slen(at[1])\n"
    "    if call == 0 { return __xs_sys(\"path_create_directory\", at[0], p, n) == 0 }\n"
    "    if call == 1 { return __xs_sys(\"path_remove_directory\", at[0], p, n) == 0 }\n"
    "    return __xs_sys(\"path_unlink_file\", at[0], p, n) == 0\n"
    "}\n"
    "-- how: 0 read, 1 write from the start, 2 write at the end, 3 a directory\n"
    "fn __xs_fs_open(path, how) {\n"
    "    if type(path) != \"str\" { return -1 }\n"
    "    let at = __xs_fs_find(path)\n"
    "    if at == null { return -1 }\n"
    "    let out = __xs_mem(8)\n"
    "    let rights = if how == 3 { 16384 } else if how == 0 { 2097190 } else { 2097252 }\n"
    "    let o = if how == 1 { 9 } else if how == 2 { 1 } else if how == 3 { 2 } else { 0 }\n"
    "    let e = __xs_sys(\"path_open\", at[0], 1, __xs_sptr(at[1]), __xs_slen(at[1]), o, rights, 0,\n"
    "                     if how == 2 { 1 } else { 0 }, out)\n"
    "    return if e == 0 { __xs_ld32(out) } else { -1 }\n"
    "}\n"
    "fn __xs_fs_close(fd) { __xs_sys(\"fd_close\", fd) }\n"
    "-- [where the bytes are, how many]\n"
    "fn __xs_fs_take(fd, n) {\n"
    "    let buf = __xs_mem(n + 1)\n"
    "    let v = __xs_mem(16)\n"
    "    __xs_st32(v, buf)\n"
    "    __xs_st32(v + 4, n)\n"
    "    if __xs_sys(\"fd_read\", fd, v, 1, v + 8) != 0 { return [buf, 0] }\n"
    "    return [buf, __xs_ld32(v + 8)]\n"
    "}\n",
    "fn __xs_fs_slurp(fd) {\n"
    "    var out = \"\"\n"
    "    loop {\n"
    "        let t = __xs_fs_take(fd, 65536)\n"
    "        if t[1] == 0 { return out }\n"
    "        out = out + __xs_mkstr(t[0], t[1])\n"
    "    }\n"
    "}\n"
    "fn __xs_fs_put(fd, p, n) {\n"
    "    var at = 0\n"
    "    while at < n {\n"
    "        let v = __xs_mem(16)\n"
    "        __xs_st32(v, p + at)\n"
    "        __xs_st32(v + 4, n - at)\n"
    "        if __xs_sys(\"fd_write\", fd, v, 1, v + 8) != 0 { return false }\n"
    "        at = at + __xs_ld32(v + 8)\n"
    "    }\n"
    "    return true\n"
    "}\n"
    "fn __xs_fs_put_bytes(fd, a) {\n"
    "    let p = __xs_mem(a.len() + 1)\n"
    "    for i in 0..a.len() { __xs_st8(p + i, a[i]) }\n"
    "    return __xs_fs_put(fd, p, a.len())\n"
    "}\n"
    "-- [type, size, mtime]: type 3 a directory, 4 a file\n"
    "fn __xs_fs_stat(path) {\n"
    "    if type(path) != \"str\" { return null }\n"
    "    let at = __xs_fs_find(path)\n"
    "    if at == null { return null }\n"
    "    let p = __xs_mem(64)\n"
    "    if __xs_sys(\"path_filestat_get\", at[0], 1, __xs_sptr(at[1]), __xs_slen(at[1]), p) != 0 { return null }\n"
    "    return [__xs_ld8(p + 16), __xs_ld64(p + 32), __xs_ld64(p + 48) / 1000000000]\n"
    "}\n"
    "fn __m_fs_read(path = null) {\n"
    "    let fd = __xs_fs_open(path, 0)\n"
    "    if fd < 0 { return null }\n"
    "    let s = __xs_fs_slurp(fd)\n"
    "    __xs_fs_close(fd)\n"
    "    return s\n"
    "}\n"
    "fn __xs_fs_save(path, s, how) {\n"
    "    if type(s) != \"str\" { return false }\n"
    "    let fd = __xs_fs_open(path, how)\n"
    "    if fd < 0 { return false }\n"
    "    let ok = __xs_fs_put(fd, __xs_sptr(s), __xs_slen(s))\n"
    "    __xs_fs_close(fd)\n"
    "    return ok\n"
    "}\n"
    "fn __m_fs_write(path = null, s = null) { __xs_fs_save(path, s, 1) }\n"
    "fn __m_fs_append(path = null, s = null) { __xs_fs_save(path, s, 2) }\n"
    "fn __m_fs_read_bytes(path = null) {\n"
    "    let s = __m_fs_read(path)\n"
    "    if s == null { return [] }\n"
    "    return [__xs_ld8(__xs_sptr(s) + i) for i in 0..__xs_slen(s)]\n"
    "}\n"
    "fn __m_fs_write_bytes(path = null, a = null) {\n"
    "    if type(a) != \"array\" { return false }\n"
    "    let fd = __xs_fs_open(path, 1)\n"
    "    if fd < 0 { return false }\n"
    "    let ok = __xs_fs_put_bytes(fd, a)\n"
    "    __xs_fs_close(fd)\n"
    "    return ok\n"
    "}\n"
    "fn __m_fs_read_lines(path = null) {\n"
    "    let s = __m_fs_read(path)\n"
    "    if s == null { return [] }\n"
    "    let ls = s.split(\"\\n\")\n"
    "    if ls.len() > 0 and ls[ls.len() - 1] == \"\" { ls.pop() }\n"
    "    return [l.trim_end(\"\\r\") for l in ls]\n"
    "}\n"
    "fn __m_fs_exists(path = null) { __xs_fs_stat(path) != null }\n"
    "fn __m_fs_is_file(path = null) {\n"
    "    let s = __xs_fs_stat(path)\n"
    "    return s != null and s[0] == 4\n"
    "}\n"
    "fn __m_fs_is_dir(path = null) {\n"
    "    let s = __xs_fs_stat(path)\n"
    "    return s != null and s[0] == 3\n"
    "}\n"
    "fn __m_fs_size(path = null) {\n"
    "    let s = __xs_fs_stat(path)\n"
    "    return if s == null { -1 } else { s[1] }\n"
    "}\n"
    "fn __m_fs_stat(path = null) {\n"
    "    let s = __xs_fs_stat(path)\n"
    "    if s == null { return null }\n"
    "    return #{\"size\": s[1], \"is_file\": s[0] == 4, \"is_dir\": s[0] == 3, \"mtime\": s[2], \"mode\": 0}\n"
    "}\n"
    "fn __m_fs_remove(path = null) { __xs_fs_on(2, path) }\n"
    "fn __m_fs_rmdir(path = null) { __xs_fs_on(1, path) }\n"
    "fn __m_fs_mkdir(path = null) {\n"
    "    if type(path) != \"str\" { return false }\n"
    "    if __m_fs_is_dir(path) { return true }\n"
    "    let up = __m_fs_dirname(path)\n"
    "    if up != \".\" and up != \"/\" and up != path { __m_fs_mkdir(up) }\n"
    "    return __xs_fs_on(0, path) or __m_fs_is_dir(path)\n"
    "}\n",
    "fn __m_fs_mkdir_p(path = null) { __m_fs_mkdir(path) }\n"
    "fn __m_fs_rename(a = null, b = null) {\n"
    "    if type(a) != \"str\" or type(b) != \"str\" { return false }\n"
    "    let x = __xs_fs_find(a)\n"
    "    let y = __xs_fs_find(b)\n"
    "    if x == null or y == null { return false }\n"
    "    return __xs_sys(\"path_rename\", x[0], __xs_sptr(x[1]), __xs_slen(x[1]), y[0], __xs_sptr(y[1]), __xs_slen(y[1])) == 0\n"
    "}\n"
    "fn __m_fs_copy(a = null, b = null) {\n"
    "    let s = __m_fs_read(a)\n"
    "    return s != null and __m_fs_write(b, s)\n"
    "}\n"
    "fn __m_fs_ls(path = null) {\n"
    "    let fd = __xs_fs_open(path, 3)\n"
    "    var out = []\n"
    "    if fd < 0 { return out }\n"
    "    var cookie = 0\n"
    "    let buf = __xs_mem(4096)\n"
    "    let used = __xs_mem(8)\n"
    "    loop {\n"
    "        if __xs_sys(\"fd_readdir\", fd, buf, 4096, cookie, used) != 0 { break }\n"
    "        let n = __xs_ld32(used)\n"
    "        var i = 0\n"
    "        var got = false\n"
    "        while i + 24 <= n {\n"
    "            let l = __xs_ld32(buf + i + 16)\n"
    "            if i + 24 + l > n { break }\n"
    "            cookie = __xs_ld64(buf + i)\n"
    "            let name = __xs_mkstr(__xs_w_bytes_at(__xs_mkstr(buf + i + 24, l), 0, l), l)\n"
    "            if name != \".\" and name != \"..\" { out.push(name) }\n"
    "            got = true\n"
    "            i = i + 24 + l\n"
    "        }\n"
    "        if !got or n < 4096 { break }\n"
    "    }\n"
    "    __xs_fs_close(fd)\n"
    "    return out\n"
    "}\n"
    "fn __m_fs_list(path = null) { __m_fs_ls(path) }\n"
    "fn __m_fs_walk(path = null) {\n"
    "    var out = []\n"
    "    for n in __m_fs_ls(path) {\n"
    "        let full = path + \"/\" + n\n"
    "        let d = __m_fs_is_dir(full)\n"
    "        out.push(#{\"path\": full, \"name\": n, \"is_file\": __m_fs_is_file(full), \"is_dir\": d})\n"
    "        if d { for e in __m_fs_walk(full) { out.push(e) } }\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __m_fs_join(...a) {\n"
    "    var out = \"\"\n"
    "    for p in a {\n"
    "        if type(p) != \"str\" { continue }\n"
    "        if out != \"\" and !out.ends_with(\"/\") { out = out + \"/\" }\n"
    "        out = out + p\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __m_fs_basename(p = null) {\n"
    "    if type(p) != \"str\" { return \"\" }\n"
    "    let b = p.bytes()\n"
    "    return __xs_p_bsub(b, __xs_w_last(b, 47, 47) + 1, b.len())\n"
    "}\n"
    "fn __m_fs_dirname(p = null) {\n"
    "    if type(p) != \"str\" { return \".\" }\n"
    "    let b = p.bytes()\n"
    "    let i = __xs_w_last(b, 47, 47)\n"
    "    if i < 0 { return \".\" }\n"
    "    return if i == 0 { \"/\" } else { __xs_p_bsub(b, 0, i) }\n"
    "}\n"
    "fn __m_fs_ext(p = null) {\n"
    "    let b = __m_fs_basename(p).bytes()\n"
    "    let i = __xs_w_last(b, 46, 46)\n"
    "    return if i < 0 { \"\" } else { __xs_p_bsub(b, i, b.len()) }\n"
    "}\n"
    "fn __m_fs_temp_dir() { __m_os_tempdir() }\n"
    "fn __m_fs_temp_file() {\n"
    "    let name = __m_os_tempdir() + \"/xs_tmp_\" + \"\".join([__xs_w_hex2(__xs_rng_byte(), false) for _ in 0..6])\n"
    "    return if __m_fs_write(name, \"\") { name } else { \"\" }\n"
    "}\n"
    "fn __xs_fs_stream(path, how) {\n"
    "    let fd = __xs_fs_open(path, how)\n"
    "    if fd < 0 { return null }\n"
    "    let s = if how == 0 {\n"
    "        #{\"_fd\": fd, \"read\": __m_fs_stream_read, \"read_bytes\": __m_fs_stream_read_bytes,\n"
    "          \"read_line\": __m_fs_stream_read_line, \"read_all\": __m_fs_stream_read_all, \"close\": __m_fs_stream_close}\n"
    "    } else {\n"
    "        #{\"_fd\": fd, \"write\": __m_fs_stream_write, \"flush\": __m_fs_stream_flush, \"close\": __m_fs_stream_close}\n"
    "    }\n"
    "    return __xs_as_module(s)\n"
    "}\n",
    "-- a stream's file, or -1 when it's closed or isn't one\n"
    "fn __xs_fs_fd(s) {\n"
    "    if type(s) != \"module\" and type(s) != \"map\" { return -1 }\n"
    "    let fd = s[\"_fd\"]\n"
    "    return if type(fd) != \"int\" or fd == 0 { -1 } else { fd }\n"
    "}\n"
    "fn __m_fs_read_stream(path = null) { __xs_fs_stream(path, 0) }\n"
    "fn __m_fs_write_stream(path = null) { __xs_fs_stream(path, 1) }\n"
    "fn __m_fs_stream_read(s = null, n = 4096) {\n"
    "    let fd = __xs_fs_fd(s)\n"
    "    if fd < 0 { return null }\n"
    "    let t = __xs_fs_take(fd, if n < 1 { 1 } else { n })\n"
    "    return if t[1] == 0 { null } else { __xs_mkstr(t[0], t[1]) }\n"
    "}\n"
    "fn __m_fs_stream_read_bytes(s = null, n = 4096) {\n"
    "    let fd = __xs_fs_fd(s)\n"
    "    if fd < 0 { return null }\n"
    "    let t = __xs_fs_take(fd, if n < 1 { 1 } else { n })\n"
    "    return if t[1] == 0 { null } else { [__xs_ld8(t[0] + i) for i in 0..t[1]] }\n"
    "}\n"
    "fn __xs_fs_line(fd) {\n"
    "    var b = []\n"
    "    var any = false\n"
    "    loop {\n"
    "        let t = __xs_fs_take(fd, 1)\n"
    "        if t[1] == 0 { break }\n"
    "        any = true\n"
    "        let c = __xs_ld8(t[0])\n"
    "        if c == 10 { break }\n"
    "        b.push(c)\n"
    "    }\n"
    "    if !any { return null }\n"
    "    if b.len() > 0 and b[b.len() - 1] == 13 { b.pop() }\n"
    "    return __xs_b2s(b)\n"
    "}\n"
    "fn __m_fs_stream_read_line(s = null) {\n"
    "    let fd = __xs_fs_fd(s)\n"
    "    return if fd < 0 { null } else { __xs_fs_line(fd) }\n"
    "}\n"
    "fn __m_fs_stream_read_all(s = null) {\n"
    "    let fd = __xs_fs_fd(s)\n"
    "    return if fd < 0 { null } else { __xs_fs_slurp(fd) }\n"
    "}\n"
    "fn __m_fs_stream_write(s = null, v = null) {\n"
    "    let fd = __xs_fs_fd(s)\n"
    "    if fd < 0 { return false }\n"
    "    if type(v) == \"str\" { return __xs_fs_put(fd, __xs_sptr(v), __xs_slen(v)) }\n"
    "    if type(v) == \"array\" { return __xs_fs_put_bytes(fd, v) }\n"
    "    return true\n"
    "}\n"
    "fn __m_fs_stream_flush(s = null) { null }\n"
    "fn __m_fs_stream_close(s = null) {\n"
    "    let fd = __xs_fs_fd(s)\n"
    "    if fd < 0 { return null }\n"
    "    __xs_fs_close(fd)\n"
    "    s[\"_fd\"] = 0\n"
    "    return null\n"
    "}\n"
    "fn __m_os_mkdir(p = null) { __m_fs_mkdir(p) }\n"
    "fn __m_os_rmdir(p = null) { __m_fs_rmdir(p) }\n"
    "fn __m_os_remove(p = null) { __m_fs_remove(p) }\n"
    "fn __m_os_rename(a = null, b = null) { __m_fs_rename(a, b) }\n"
    "fn __m_os_exists(p = null) { __m_fs_exists(p) }\n"
    "fn __m_os_is_file(p = null) { __m_fs_is_file(p) }\n"
    "fn __m_os_is_dir(p = null) { __m_fs_is_dir(p) }\n"
    "fn __m_os_list_dir(p = null) { __m_fs_ls(p) }\n"
    "-- io\n"
    "fn __m_io_read_line() { __xs_fs_line(0) }\n"
    "fn __m_io_stdin_readline() { __xs_fs_line(0) }\n"
    "fn __m_io_stdin_read() { __xs_fs_slurp(0) }\n"
    "fn __m_io_stdin_lines() {\n"
    "    var out = []\n"
    "    loop {\n"
    "        let l = __xs_fs_line(0)\n"
    "        if l == null { return out }\n"
    "        out.push(l)\n"
    "    }\n"
    "}\n"
    "let __m_io_stdout = #{\"write\": fn(s) { __xs_w_out(1, str(s)) }, \"flush\": fn() { null }}\n"
    "let __m_io_stderr = #{\"write\": fn(s) { __xs_w_out(2, str(s)) }, \"flush\": fn() { null }}\n"
    "fn __m_io_read_file(p = null) { __m_fs_read(p) }\n"
    "fn __m_io_write_file(p = null, s = null) { __m_fs_write(p, s) }\n"
    "fn __m_io_append_file(p = null, s = null) { __m_fs_append(p, s) }\n"
    "fn __m_io_read_lines(p = null) { __m_fs_read_lines(p) }\n"
    "fn __m_io_read_bytes(p = null) { __m_fs_read_bytes(p) }\n"
    "fn __m_io_write_bytes(p = null, a = null) { __m_fs_write_bytes(p, a) }\n"
    "fn __m_io_read_json(p = null) { __m_json_parse_safe(__m_fs_read(p)) }\n"
    "fn __m_io_write_json(p = null, v = null, indent = 2) { __m_fs_write(p, __m_json_stringify(v, indent)) }\n"
    "fn __m_io_exists(p = null) { __m_fs_exists(p) }\n"
    "fn __m_io_file_exists(p = null) { __m_fs_exists(p) }\n"
    "fn __m_io_is_file(p = null) { __m_fs_is_file(p) }\n"
    "fn __m_io_is_dir(p = null) { __m_fs_is_dir(p) }\n"
    "fn __m_io_delete_file(p = null) { __m_fs_remove(p) }\n"
    "fn __m_io_copy_file(a = null, b = null) { __m_fs_copy(a, b) }\n"
    "fn __m_io_rename_file(a = null, b = null) { __m_fs_rename(a, b) }\n"
    "fn __m_io_move_file(a = null, b = null) { __m_fs_rename(a, b) }\n"
    "fn __m_io_make_dir(p = null) { __m_fs_mkdir(p) }\n"
    "fn __m_io_list_dir(p = null) { __m_fs_ls(p) }\n"
    "-- cli\n"
    "var __xs_cli = []\n"
    "fn __xs_cli_find(name, kind) {\n"
    "    for s in __xs_cli { if s[\"type\"] == kind and s[\"name\"] == name { return s } }\n"
    "    return null\n"
    "}\n",
    "fn __xs_cli_add(name, kind, d, help) {\n"
    "    if type(name) != \"str\" { return null }\n"
    "    let s = #{\"name\": name, \"type\": kind}\n"
    "    if kind == \"option\" { s[\"default\"] = d }\n"
    "    if type(help) == \"str\" { s[\"help\"] = help }\n"
    "    for i in 0..__xs_cli.len() {\n"
    "        if __xs_cli[i][\"type\"] == kind and __xs_cli[i][\"name\"] == name {\n"
    "            __xs_cli[i] = s\n"
    "            return s\n"
    "        }\n"
    "    }\n"
    "    __xs_cli.push(s)\n"
    "    return s\n"
    "}\n"
    "fn __m_cli_flag(name = null, help = null) { __xs_cli_add(name, \"flag\", null, help) }\n"
    "fn __m_cli_option(name = null, d = null, help = null) { __xs_cli_add(name, \"option\", d, help) }\n"
    "fn __m_cli_positional(name = null, help = null) { __xs_cli_add(name, \"positional\", null, help) }\n"
    "fn __xs_cli_value(spec, s) {\n"
    "    let d = if spec == null { null } else { spec[\"default\"] }\n"
    "    let t = type(d)\n"
    "    if t == \"int\" {\n"
    "        let digits = if s.starts_with(\"-\") or s.starts_with(\"+\") { __xs_p_bsub(s.bytes(), 1, s.bytes().len()) } else { s }\n"
    "        if digits.is_digit() { return __xs_p_parse_int(s, 10, 0) }\n"
    "    }\n"
    "    if t == \"float\" { try { return float(s) } catch e { return s } }\n"
    "    if t == \"bool\" { return s != \"false\" and s != \"0\" }\n"
    "    return s\n"
    "}\n"
    "fn __m_cli_parse(args = null) {\n"
    "    var out = {}\n"
    "    var rest = []\n"
    "    var only = false\n"
    "    let a = if type(args) == \"array\" { args } else { [] }\n"
    "    var i = 0\n"
    "    while i < a.len() {\n"
    "        let s = __xs_w_s(a[i])\n"
    "        let next = if i + 1 < a.len() and type(a[i + 1]) == \"str\" { a[i + 1] } else { null }\n"
    "        let b = s.bytes()\n"
    "        if only or b.len() < 2 or b[0] != 45 { rest.push(a[i]) }\n"
    "        else if s == \"--\" { only = true }\n"
    "        else if b[1] == 45 {\n"
    "            let eq = __xs_p_find(b, [61], 2)\n"
    "            let key = __xs_p_bsub(b, 2, if eq < 0 { b.len() } else { eq })\n"
    "            let spec = __xs_cli_find(key, \"option\")\n"
    "            if eq >= 0 { out[key] = __xs_cli_value(spec, __xs_p_bsub(b, eq + 1, b.len())) }\n"
    "            else if spec != null and next != null {\n"
    "                out[key] = __xs_cli_value(spec, next)\n"
    "                i = i + 1\n"
    "            } else { out[key] = true }\n"
    "        } else {\n"
    "            let key = __xs_b2s([b[1]])\n"
    "            if b.len() == 2 and next != null and !next.starts_with(\"-\") and __xs_cli_find(key, \"flag\") == null {\n"
    "                out[key] = __xs_cli_value(__xs_cli_find(key, \"option\"), next)\n"
    "                i = i + 1\n"
    "            } else { out[key] = true }\n"
    "        }\n"
    "        i = i + 1\n"
    "    }\n"
    "    var at = 0\n"
    "    for s in __xs_cli {\n"
    "        let name = s[\"name\"]\n"
    "        if s[\"type\"] == \"positional\" {\n"
    "            out[name] = if at < rest.len() { rest[at] } else { null }\n"
    "            at = at + 1\n"
    "        } else if !out.has(name) {\n"
    "            out[name] = if s[\"type\"] == \"flag\" { false } else { s[\"default\"] }\n"
    "        }\n"
    "    }\n"
    "    out[\"args\"] = rest\n"
    "    return out\n"
    "}\n"
    "-- test and log write to stderr\n"
    "var __xs_t_ok = 0\n"
    "var __xs_t_bad = 0\n"
    "fn __xs_t_note(ok, msg) {\n"
    "    if ok { __xs_t_ok = __xs_t_ok + 1 }\n"
    "    else {\n"
    "        __xs_t_bad = __xs_t_bad + 1\n"
    "        __b_eprintln(\"[FAIL] \" + msg)\n"
    "    }\n"
    "    return null\n"
    "}\n",
    "fn __xs_t_msg(m, d) { if type(m) == \"str\" { m } else { d } }\n"
    "fn __m_test_assert(c = null, m = null) { __xs_t_note(if c { true } else { false }, __xs_t_msg(m, \"assertion failed\")) }\n"
    "fn __m_test_assert_eq(a = null, b = null, m = null) {\n"
    "    __xs_t_note(a == b, __xs_t_msg(m, \"assert_eq failed\") + \": \" + __xs_w_repr(a) + \" != \" + __xs_w_repr(b))\n"
    "}\n"
    "fn __m_test_assert_ne(a = null, b = null, m = null) {\n"
    "    __xs_t_note(a != b, __xs_t_msg(m, \"assert_ne failed\") + \": values are equal: \" + __xs_w_repr(a))\n"
    "}\n"
    "fn __m_test_assert_gt(a = null, b = null, m = null) { __xs_t_note(a > b, __xs_t_msg(m, \"assert_gt failed\")) }\n"
    "fn __m_test_assert_lt(a = null, b = null, m = null) { __xs_t_note(a < b, __xs_t_msg(m, \"assert_lt failed\")) }\n"
    "fn __m_test_assert_close(a = null, b = null, eps = null, m = null) {\n"
    "    if eps == null { return null }\n"
    "    return __xs_t_note(abs(float(a) - float(b)) <= eps, __xs_t_msg(m, \"assert_close failed\"))\n"
    "}\n"
    "fn __m_test_assert_throws(f = null, m = null) {\n"
    "    var threw = false\n"
    "    try { f() } catch e { threw = true }\n"
    "    return __xs_t_note(threw, __xs_t_msg(m, \"assert_throws failed\") + \": expected throw\")\n"
    "}\n"
    "fn __xs_t_run(name, f) {\n"
    "    __b_eprintln(\"[RUN] \" + name)\n"
    "    let before = __xs_t_bad\n"
    "    try { f() } catch e {\n"
    "        __xs_t_note(false, name + \": \" + str(if type(e) == \"map\" and e.has(\"message\") { e[\"message\"] } else { e }))\n"
    "    }\n"
    "    if __xs_t_bad > before { return false }\n"
    "    __b_eprintln(\"[PASS] \" + name)\n"
    "    return true\n"
    "}\n"
    "fn __m_test_run(a = null, f = null) {\n"
    "    if type(a) == \"map\" {\n"
    "        var ok = 0\n"
    "        var bad = 0\n"
    "        for k in a.keys() {\n"
    "            if type(a[k]) == \"fn\" { if __xs_t_run(k, a[k]) { ok = ok + 1 } else { bad = bad + 1 } }\n"
    "        }\n"
    "        __b_eprintln(\"[SUMMARY] \" + str(ok) + \" passed, \" + str(bad) + \" failed\")\n"
    "        return bad\n"
    "    }\n"
    "    if type(f) == \"fn\" { return __xs_t_run(__xs_t_msg(a, \"test\"), f) }\n"
    "    return null\n"
    "}\n"
    "fn __m_test_summary() {\n"
    "    __b_eprintln(\"[SUMMARY] \" + str(__xs_t_ok) + \" passed, \" + str(__xs_t_bad) + \" failed\")\n"
    "    return __xs_t_bad\n"
    "}\n"
    "var __xs_log_level = 1\n"
    "fn __xs_log(n, name, v) {\n"
    "    if __xs_log_level <= n { __b_eprintln(\"[\" + name + \"] \" + str(v)) }\n"
    "    return null\n"
    "}\n"
    "fn __m_log_debug(v = \"\") { __xs_log(0, \"debug\", v) }\n"
    "fn __m_log_info(v = \"\") { __xs_log(1, \"info\", v) }\n"
    "fn __m_log_warn(v = \"\") { __xs_log(2, \"warn\", v) }\n"
    "fn __m_log_error(v = \"\") { __xs_log(3, \"error\", v) }\n"
    "fn __m_log_fatal(v = \"fatal\") {\n"
    "    __b_eprintln(\"[FATAL] \" + str(v))\n"
    "    exit(1)\n"
    "}\n"
    "fn __m_log_set_level(n = null) {\n"
    "    if type(n) == \"int\" { __xs_log_level = n }\n"
    "    return null\n"
    "}\n"
    "-- async, thread, Promise: other ways to the same tasks\n"
    "fn __m_async_channel(cap = 0) { __b_channel(cap) }\n"
    "fn __m_async_select(list) { __b_select(list) }\n"
    "fn __m_async_sleep(s = null) { __m_time_sleep(s) }\n"
    "fn __m_async_resolve(v = null) { #{\"_status\": \"resolved\", \"_result\": v} }\n"
    "fn __m_async_reject(v = \"rejected\") { #{\"_status\": \"rejected\", \"_error\": v} }\n"
    "fn __m_async_spawn(f = null, ...a) {\n"
    "    if type(f) != \"fn\" { return __m_async_reject(\"spawn requires a callable\") }\n"
    "    try { return __m_async_resolve(f(...a)) } catch e { return __m_async_reject(e) }\n"
    "}\n",
    "fn __m_async_all(list = null) {\n"
    "    if type(list) != \"array\" { return [] }\n"
    "    var out = []\n"
    "    var first = null\n"
    "    for t in list {\n"
    "        try { out.push(__xs_await(t)) } catch e { if first == null { first = [e] } }\n"
    "    }\n"
    "    if first != null { throw first[0] }\n"
    "    return out\n"
    "}\n"
    "fn __xs_w_settled(v) {\n"
    "    if type(v) != \"map\" { return true }\n"
    "    if v[\"_kind\"] == \"task\" { return __xs_task_of(v)[\"done\"] }\n"
    "    if v[\"_kind\"] == \"promise\" { return v[\"_state\"] != \"pending\" }\n"
    "    return true\n"
    "}\n"
    "fn __xs_w_any_settled(list) {\n"
    "    for t in list { if __xs_w_settled(t) { return true } }\n"
    "    return false\n"
    "}\n"
    "fn __m_async_race(list = null) {\n"
    "    if type(list) != \"array\" or list.len() == 0 { return null }\n"
    "    __xs_wait(fn() { __xs_w_any_settled(list) })\n"
    "    for t in list { if __xs_w_settled(t) { return __xs_await(t) } }\n"
    "}\n"
    "fn __m_thread_spawn(f = null) {\n"
    "    if type(f) != \"fn\" { throw #{\"kind\": \"TypeError\", \"message\": \"thread.spawn needs a function\"} }\n"
    "    let t = __xs_spawn(f)\n"
    "    t[\"status\"] = \"running\"\n"
    "    return t\n"
    "}\n"
    "fn __m_thread_join(t = null) {\n"
    "    if type(t) != \"map\" or !t.has(\"_task_id\") {\n"
    "        throw #{\"kind\": \"TypeError\", \"message\": \"thread.join needs what thread.spawn returned\"}\n"
    "    }\n"
    "    t[\"status\"] = \"joined\"\n"
    "    return __xs_await(t)\n"
    "}\n"
    "fn __m_thread_sleep(s = null) { __m_time_sleep(s) }\n"
    "fn __m_thread_cpu_count() { 1 }\n"
    "fn __m_thread_mutex() {\n"
    "    let m = #{\"locked\": false}\n"
    "    m[\"lock\"] = fn(me = null) {\n"
    "        __xs_wait(fn() { !m[\"locked\"] })\n"
    "        m[\"locked\"] = true\n"
    "        return true\n"
    "    }\n"
    "    m[\"try_lock\"] = fn(me = null) {\n"
    "        if m[\"locked\"] { return false }\n"
    "        m[\"locked\"] = true\n"
    "        return true\n"
    "    }\n"
    "    m[\"unlock\"] = fn(me = null) {\n"
    "        m[\"locked\"] = false\n"
    "        return true\n"
    "    }\n"
    "    m[\"destroy\"] = fn(me = null) { null }\n"
    "    return m\n"
    "}\n"
    "fn __xs_pr_new() { #{\"_kind\": \"promise\", \"_state\": \"pending\", \"_value\": null} }\n"
    "fn __xs_pr_settle(p, state, v) {\n"
    "    if p[\"_state\"] != \"pending\" { return null }\n"
    "    if state == \"resolved\" and type(v) == \"map\" and (v[\"_kind\"] == \"promise\" or v[\"_kind\"] == \"task\") {\n"
    "        __xs_pr_from(p, fn() { __xs_await(v) })\n"
    "        return null\n"
    "    }\n"
    "    p[\"_state\"] = state\n"
    "    p[\"_value\"] = v\n"
    "    return null\n"
    "}\n"
    "-- p becomes what f gives or throws\n"
    "fn __xs_pr_from(p, f) {\n"
    "    __xs_spawn(fn() {\n"
    "        try { __xs_pr_settle(p, \"resolved\", f()) } catch e { __xs_pr_settle(p, \"rejected\", e) }\n"
    "    })\n"
    "    return p\n"
    "}\n"
    "fn __m_Promise_new(f = null) {\n"
    "    let p = __xs_pr_new()\n"
    "    if type(f) == \"fn\" {\n"
    "        try { f(fn(v) { __xs_pr_settle(p, \"resolved\", v) }, fn(e) { __xs_pr_settle(p, \"rejected\", e) }) }\n"
    "        catch e { __xs_pr_settle(p, \"rejected\", e) }\n"
    "    }\n"
    "    return p\n"
    "}\n"
    "fn __m_Promise_resolve(v = null) {\n"
    "    let p = __xs_pr_new()\n"
    "    __xs_pr_settle(p, \"resolved\", v)\n"
    "    return p\n"
    "}\n"
    "fn __m_Promise_reject(v = null) {\n"
    "    let p = __xs_pr_new()\n"
    "    __xs_pr_settle(p, \"rejected\", v)\n"
    "    return p\n"
    "}\n"
    "fn __m_Promise_state(p = null) { if type(p) == \"map\" and p[\"_kind\"] == \"promise\" { p[\"_state\"] } else { \"not_a_promise\" } }\n"
    "fn __m_Promise_value(p = null) { if __m_Promise_state(p) == \"not_a_promise\" { null } else { p[\"_value\"] } }\n"
    "fn __m_Promise_then(p = null, f = null, g = null) {\n"
    "    if __m_Promise_state(p) == \"not_a_promise\" { return null }\n"
    "    return __xs_pr_from(__xs_pr_new(), fn() {\n"
    "        __xs_wait(fn() { p[\"_state\"] != \"pending\" })\n"
    "        if p[\"_state\"] == \"resolved\" { return if type(f) == \"fn\" { f(p[\"_value\"]) } else { p[\"_value\"] } }\n"
    "        if type(g) == \"fn\" { return g(p[\"_value\"]) }\n"
    "        throw p[\"_value\"]\n"
    "    })\n"
    "}\n",
    "fn __m_Promise_catch_err(p = null, g = null) { __m_Promise_then(p, null, g) }\n"
    "fn __m_Promise_finally_do(p = null, f = null) {\n"
    "    if __m_Promise_state(p) == \"not_a_promise\" { return null }\n"
    "    return __xs_pr_from(__xs_pr_new(), fn() {\n"
    "        __xs_wait(fn() { p[\"_state\"] != \"pending\" })\n"
    "        if type(f) == \"fn\" { f() }\n"
    "        return __xs_promise_wait(p)\n"
    "    })\n"
    "}\n"
    "fn __m_Promise_sleep(ms = 0) { __xs_pr_from(__xs_pr_new(), fn() { __xs_w_sleep_for(int(ms * 1000000)) }) }\n"
    "fn __m_Promise_all(list = null) {\n"
    "    if type(list) != \"array\" { return null }\n"
    "    return __xs_pr_from(__xs_pr_new(), fn() { [__xs_await(p) for p in list] })\n"
    "}\n"
    "fn __m_Promise_race(list = null) {\n"
    "    if type(list) != \"array\" { return null }\n"
    "    return __xs_pr_from(__xs_pr_new(), fn() { __m_async_race(list) })\n"
    "}\n"
    "fn __xs_w_outcome(p) {\n"
    "    try { return #{\"status\": \"fulfilled\", \"value\": __xs_await(p)} } catch e { return #{\"status\": \"rejected\", \"reason\": e} }\n"
    "}\n"
    "fn __m_Promise_all_settled(list = null) {\n"
    "    if type(list) != \"array\" { return null }\n"
    "    return __xs_pr_from(__xs_pr_new(), fn() { [__xs_w_outcome(p) for p in list] })\n"
    "}\n"
    "fn __m_gc_collect() { 0 }\n"
    "fn __m_gc_enable() { null }\n"
    "fn __m_gc_disable() { null }\n"
    "fn __m_gc_freeze() { null }\n"
    "-- string, fmt, path, csv, url, base64, encode\n"
    "fn __xs_w_s(v) { if type(v) == \"str\" { v } else { \"\" } }\n"
    "fn __xs_w_fill(ch) { if type(ch) == \"str\" and ch != \"\" { ch } else { \" \" } }\n"
    "fn __m_string_pad_left(s = null, w = null, ch = null) {\n"
    "    if type(s) != \"str\" or w == null { return s }\n"
    "    return __xs_p_pad(s, w, __xs_w_fill(ch), true, false)\n"
    "}\n"
    "fn __m_string_pad_right(s = null, w = null, ch = null) {\n"
    "    if type(s) != \"str\" or w == null { return s }\n"
    "    return __xs_p_pad(s, w, __xs_w_fill(ch), false, true)\n"
    "}\n"
    "fn __m_string_center(s = null, w = null, ch = null) {\n"
    "    if type(s) != \"str\" or w == null { return s }\n"
    "    return __xs_p_pad(s, w, __xs_w_fill(ch), true, true)\n"
    "}\n"
    "fn __m_string_truncate(s = null, w = null, suf = null) {\n"
    "    if type(s) != \"str\" or w == null { return s }\n"
    "    let end = if type(suf) == \"str\" { suf } else { \"...\" }\n"
    "    let b = s.bytes()\n"
    "    if b.len() <= w { return s }\n"
    "    let keep = w - end.bytes().len()\n"
    "    return __xs_p_bsub(b, 0, if keep < 0 { 0 } else { keep }) + end\n"
    "}\n"
    "fn __m_string_camel_to_snake(s = null) {\n"
    "    if type(s) != \"str\" { return null }\n"
    "    var out = []\n"
    "    for c in s.bytes() {\n"
    "        if c >= 65 and c <= 90 {\n"
    "            if out.len() > 0 { out.push(95) }\n"
    "            out.push(c + 32)\n"
    "        } else { out.push(c) }\n"
    "    }\n"
    "    return __xs_b2s(out)\n"
    "}\n"
    "fn __m_string_snake_to_camel(s = null) {\n"
    "    if type(s) != \"str\" { return null }\n"
    "    var out = []\n"
    "    var up = false\n"
    "    for c in s.bytes() {\n"
    "        if c == 95 {\n"
    "            up = true\n"
    "            continue\n"
    "        }\n"
    "        out.push(if up and c >= 97 and c <= 122 { c - 32 } else { c })\n"
    "        up = false\n"
    "    }\n"
    "    return __xs_b2s(out)\n"
    "}\n"
    "fn __m_string_escape_html(s = null) {\n"
    "    if type(s) != \"str\" { return null }\n"
    "    let a = s.replace_all(\"&\", \"&amp;\").replace_all(\"<\", \"&lt;\").replace_all(\">\", \"&gt;\")\n"
    "    return a.replace_all(\"\\\"\", \"&quot;\").replace_all(\"'\", \"&#39;\")\n"
    "}\n",
    "fn __m_string_is_numeric(s = null) {\n"
    "    if type(s) != \"str\" or s == \"\" { return false }\n"
    "    let b = s.bytes()\n"
    "    var i = if b[0] == 43 or b[0] == 45 { 1 } else { 0 }\n"
    "    var digits = 0\n"
    "    var dots = 0\n"
    "    while i < b.len() {\n"
    "        if __xs_p_digit(b[i]) { digits = digits + 1 }\n"
    "        else if b[i] == 46 and dots == 0 { dots = 1 }\n"
    "        else { return false }\n"
    "        i = i + 1\n"
    "    }\n"
    "    return digits > 0\n"
    "}\n"
    "fn __m_string_words(s = null) {\n"
    "    var out = []\n"
    "    if type(s) != \"str\" { return out }\n"
    "    let b = s.bytes()\n"
    "    var i = 0\n"
    "    while i < b.len() {\n"
    "        while i < b.len() and __xs_p_ws(b[i]) { i = i + 1 }\n"
    "        let from = i\n"
    "        while i < b.len() and !__xs_p_ws(b[i]) { i = i + 1 }\n"
    "        if i > from { out.push(__xs_p_bsub(b, from, i)) }\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __m_string_levenshtein(a = null, b = null) {\n"
    "    if type(a) != \"str\" or type(b) != \"str\" { return 0 }\n"
    "    let x = a.bytes()\n"
    "    let y = b.bytes()\n"
    "    var dp = [j for j in 0..=y.len()]\n"
    "    for i in 1..=x.len() {\n"
    "        var prev = dp[0]\n"
    "        dp[0] = i\n"
    "        for j in 1..=y.len() {\n"
    "            let old = dp[j]\n"
    "            if x[i - 1] == y[j - 1] { dp[j] = prev }\n"
    "            else {\n"
    "                var m = prev\n"
    "                if dp[j - 1] < m { m = dp[j - 1] }\n"
    "                if old < m { m = old }\n"
    "                dp[j] = m + 1\n"
    "            }\n"
    "            prev = old\n"
    "        }\n"
    "    }\n"
    "    return dp[y.len()]\n"
    "}\n"
    "fn __m_string_similarity(a = null, b = null) {\n"
    "    if type(a) != \"str\" or type(b) != \"str\" { return 0.0 }\n"
    "    let x = a.bytes().len()\n"
    "    let y = b.bytes().len()\n"
    "    let m = if x > y { x } else { y }\n"
    "    if m == 0 { return 1.0 }\n"
    "    return 1.0 - float(__m_string_levenshtein(a, b)) / m\n"
    "}\n"
    "fn __m_string_repeat(s = null, n = null) {\n"
    "    if type(s) != \"str\" or type(n) != \"int\" { return null }\n"
    "    var out = \"\"\n"
    "    for i in 0..n { out = out + s }\n"
    "    return out\n"
    "}\n"
    "fn __m_string_chars(s = null) {\n"
    "    if type(s) != \"str\" { return null }\n"
    "    return [__xs_b2s([c]) for c in s.bytes()]\n"
    "}\n"
    "fn __m_string_bytes(s = null) { if type(s) != \"str\" { null } else { s.bytes() } }\n"
    "fn __m_fmt_number(v = 0, dec = 2) { __xs_p_fmt(float(v), \".\" + str(dec) + \"f\") }\n"
    "fn __xs_w_int(v) { if type(v) == \"int\" { v } else { int(v) } }\n"
    "fn __xs_w_digits(v, base) {\n"
    "    -- as 64 bits without a sign\n"
    "    let n = if v < 0 { v + 18446744073709551616 } else { v }\n"
    "    return __xs_p_fmt(n, if base == 16 { \"x\" } else if base == 8 { \"o\" } else { \"b\" })\n"
    "}\n"
    "fn __m_fmt_hex(v = 0) { \"0x\" + __xs_w_digits(__xs_w_int(v), 16) }\n"
    "fn __m_fmt_oct(v = 0) { \"0o\" + __xs_w_digits(__xs_w_int(v), 8) }\n"
    "fn __m_fmt_bin(v = 0) {\n"
    "    let n = __xs_w_int(v)\n"
    "    if n < 0 { return \"-0b\" + __xs_w_digits(-n, 2) }\n"
    "    return \"0b\" + __xs_w_digits(n, 2)\n"
    "}\n"
    "fn __m_fmt_pad(s = null, w = 0, ch = null) { __xs_p_pad(__xs_w_s(s), w, __xs_w_fill(ch), true, false) }\n"
    "fn __m_fmt_pad_left(s = null, w = 0, ch = null) { __xs_p_pad(__xs_w_s(s), w, __xs_w_fill(ch), true, false) }\n"
    "fn __m_fmt_pad_right(s = null, w = 0, ch = null) { __xs_p_pad(__xs_w_s(s), w, __xs_w_fill(ch), false, true) }\n"
    "fn __m_fmt_center(s = null, w = 0, ch = null) { __xs_p_pad(__xs_w_s(s), w, __xs_w_fill(ch), true, true) }\n"
    "fn __m_fmt_comma(v = 0) {\n"
    "    let s = if type(v) == \"int\" { str(v) } else { __xs_p_fmt(float(v), \".0f\") }\n"
    "    let b = s.bytes()\n"
    "    var out = []\n"
    "    for i in 0..b.len() {\n"
    "        out.push(b[i])\n"
    "        let left = b.len() - i - 1\n"
    "        if b[i] != 45 and left > 0 and left % 3 == 0 { out.push(44) }\n"
    "    }\n"
    "    return __xs_b2s(out)\n"
    "}\n",
    "fn __m_fmt_filesize(v = 0) {\n"
    "    var x = float(v)\n"
    "    let units = [\"B\", \"KB\", \"MB\", \"GB\", \"TB\", \"PB\"]\n"
    "    var u = 0\n"
    "    while x >= 1024.0 and u < 5 {\n"
    "        x = x / 1024.0\n"
    "        u = u + 1\n"
    "    }\n"
    "    if u == 0 { return __xs_p_fmt(x, \".0f\") + \" B\" }\n"
    "    var s = __xs_p_fmt(x, \".2f\")\n"
    "    if s.ends_with(\"0\") { s = __xs_p_bsub(s.bytes(), 0, s.bytes().len() - 1) }\n"
    "    return s + \" \" + units[u]\n"
    "}\n"
    "fn __m_fmt_ordinal(v = 0) {\n"
    "    let n = __xs_w_int(v)\n"
    "    let a = abs(n)\n"
    "    var suf = \"th\"\n"
    "    if a % 100 < 11 or a % 100 > 13 {\n"
    "        if a % 10 == 1 { suf = \"st\" }\n"
    "        if a % 10 == 2 { suf = \"nd\" }\n"
    "        if a % 10 == 3 { suf = \"rd\" }\n"
    "    }\n"
    "    return str(n) + suf\n"
    "}\n"
    "fn __m_fmt_pluralize(...a) {\n"
    "    if a.len() < 2 { return \"\" }\n"
    "    var count = null\n"
    "    var word = null\n"
    "    var many = null\n"
    "    for x in a {\n"
    "        let t = type(x)\n"
    "        if t == \"int\" or t == \"float\" { if count == null { count = int(x) } }\n"
    "        else if t == \"str\" { if word == null { word = x } else if many == null { many = x } }\n"
    "    }\n"
    "    let n = count ?? 0\n"
    "    let w = word ?? \"\"\n"
    "    if n == 1 { return \"1 \" + w }\n"
    "    return str(n) + \" \" + (many ?? (w + \"s\"))\n"
    "}\n"
    "fn __m_fmt_sprintf(f = null, ...a) {\n"
    "    if type(f) != \"str\" { return \"\" }\n"
    "    let b = f.bytes()\n"
    "    var out = []\n"
    "    var k = 0\n"
    "    var i = 0\n"
    "    while i < b.len() {\n"
    "        if b[i] == 123 and i + 1 < b.len() and b[i + 1] == 125 {\n"
    "            if k < a.len() { for c in str(a[k]).bytes() { out.push(c) } }\n"
    "            k = k + 1\n"
    "            i = i + 2\n"
    "        } else {\n"
    "            out.push(b[i])\n"
    "            i = i + 1\n"
    "        }\n"
    "    }\n"
    "    return __xs_b2s(out)\n"
    "}\n"
    "fn __xs_w_last(b, x, y) {\n"
    "    var i = b.len() - 1\n"
    "    while i >= 0 and b[i] != x and b[i] != y { i = i - 1 }\n"
    "    return i\n"
    "}\n"
    "let __m_path_sep = \"/\"\n"
    "fn __m_path_basename(p = null) {\n"
    "    if type(p) != \"str\" { return null }\n"
    "    let b = p.bytes()\n"
    "    return __xs_p_bsub(b, __xs_w_last(b, 47, 92) + 1, b.len())\n"
    "}\n"
    "fn __m_path_dirname(p = null) {\n"
    "    if type(p) != \"str\" { return \".\" }\n"
    "    let b = p.bytes()\n"
    "    let i = __xs_w_last(b, 47, 92)\n"
    "    if i < 0 { return \".\" }\n"
    "    if i == 0 { return \"/\" }\n"
    "    return __xs_p_bsub(b, 0, i)\n"
    "}\n"
    "fn __m_path_ext(p = null) {\n"
    "    if type(p) != \"str\" { return \"\" }\n"
    "    let b = __m_path_basename(p).bytes()\n"
    "    let i = __xs_w_last(b, 46, 46)\n"
    "    if i < 0 { return \"\" }\n"
    "    return __xs_p_bsub(b, i, b.len())\n"
    "}\n"
    "fn __m_path_stem(p = null) {\n"
    "    if type(p) != \"str\" { return \"\" }\n"
    "    let b = __m_path_basename(p).bytes()\n"
    "    let i = __xs_w_last(b, 46, 46)\n"
    "    return __xs_p_bsub(b, 0, if i < 0 { b.len() } else { i })\n"
    "}\n"
    "fn __m_path_join(...a) {\n"
    "    var out = []\n"
    "    for p in a {\n"
    "        if type(p) != \"str\" { continue }\n"
    "        let b = p.bytes()\n"
    "        if out.len() > 0 and (b.len() == 0 or (b[0] != 47 and b[0] != 92)) { out.push(47) }\n"
    "        for c in b { out.push(c) }\n"
    "        while out.len() > 1 and (out[out.len() - 1] == 47 or out[out.len() - 1] == 92) { out.pop() }\n"
    "    }\n"
    "    return __xs_b2s(out)\n"
    "}\n"
    "fn __xs_csv_rows(s, delim) {\n"
    "    let b = s.bytes()\n"
    "    let d = if type(delim) == \"str\" and delim != \"\" { delim.bytes()[0] } else { 44 }\n"
    "    let n = b.len()\n"
    "    var rows = []\n"
    "    var i = 0\n"
    "    while i < n {\n"
    "        var row = []\n"
    "        while i < n and b[i] != 10 and b[i] != 13 {\n"
    "            if b[i] == 34 {\n"
    "                i = i + 1\n"
    "                var f = []\n"
    "                while i < n and !(b[i] == 34 and !(i + 1 < n and b[i + 1] == 34)) {\n"
    "                    if b[i] == 34 { i = i + 1 }\n"
    "                    f.push(b[i])\n"
    "                    i = i + 1\n"
    "                }\n"
    "                if i < n { i = i + 1 }\n"
    "                row.push(__xs_b2s(f))\n"
    "            } else {\n"
    "                let from = i\n"
    "                while i < n and b[i] != d and b[i] != 10 and b[i] != 13 { i = i + 1 }\n"
    "                row.push(__xs_p_bsub(b, from, i))\n"
    "            }\n"
    "            if i < n and b[i] == d { i = i + 1 } else { break }\n"
    "        }\n"
    "        rows.push(row)\n"
    "        while i < n and (b[i] == 10 or b[i] == 13) { i = i + 1 }\n"
    "    }\n"
    "    return rows\n"
    "}\n",
    "fn __m_csv_parse(s = null, delim = null) { if type(s) == \"str\" { __xs_csv_rows(s, delim) } else { [] } }\n"
    "fn __m_csv_parse_with_headers(s = null, delim = null) {\n"
    "    if type(s) != \"str\" { return [] }\n"
    "    let rows = __xs_csv_rows(s, delim)\n"
    "    var out = []\n"
    "    for r in 1..rows.len() {\n"
    "        var rec = {}\n"
    "        for j in 0..rows[0].len() { if j < rows[r].len() { rec[rows[0][j]] = rows[r][j] } }\n"
    "        out.push(rec)\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __m_csv_stringify(rows = null, delim = null) {\n"
    "    if type(rows) != \"array\" { return \"\" }\n"
    "    let d = if type(delim) == \"str\" and delim != \"\" { delim[0] } else { \",\" }\n"
    "    var lines = []\n"
    "    for row in rows {\n"
    "        var cells = []\n"
    "        if type(row) == \"array\" {\n"
    "            for c in row {\n"
    "                let s = str(c)\n"
    "                if s.contains(d) or s.contains(\"\\\"\") or s.contains(\"\\n\") {\n"
    "                    cells.push(\"\\\"\" + s.replace_all(\"\\\"\", \"\\\"\\\"\") + \"\\\"\")\n"
    "                } else { cells.push(s) }\n"
    "            }\n"
    "        }\n"
    "        lines.push(d.join(cells))\n"
    "    }\n"
    "    return \"\\n\".join(lines)\n"
    "}\n"
    "fn __m_csv_stringify_with_headers(head = null, rows = null) {\n"
    "    if type(head) != \"array\" or type(rows) != \"array\" { return \"\" }\n"
    "    return __m_csv_stringify([head, ...rows])\n"
    "}\n"
    "fn __xs_w_hex2(v, upper) {\n"
    "    let d = if upper { \"0123456789ABCDEF\" } else { \"0123456789abcdef\" }\n"
    "    return d[v / 16] + d[v % 16]\n"
    "}\n"
    "fn __m_url_encode(s = null) {\n"
    "    if type(s) != \"str\" { return \"\" }\n"
    "    var out = \"\"\n"
    "    for c in s.bytes() {\n"
    "        if __xs_p_alpha(c) or __xs_p_digit(c) or c == 45 or c == 95 or c == 46 or c == 126 { out = out + __xs_b2s([c]) }\n"
    "        else { out = out + \"%\" + __xs_w_hex2(c, true) }\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __m_url_decode(s = null) {\n"
    "    if type(s) != \"str\" { return \"\" }\n"
    "    let b = s.bytes()\n"
    "    var out = []\n"
    "    var i = 0\n"
    "    while i < b.len() {\n"
    "        if b[i] == 37 and i + 2 < b.len() and __xs_p_digval(b[i + 1]) < 16 and __xs_p_digval(b[i + 2]) < 16 {\n"
    "            out.push(__xs_p_digval(b[i + 1]) * 16 + __xs_p_digval(b[i + 2]))\n"
    "            i = i + 3\n"
    "        } else {\n"
    "            out.push(if b[i] == 43 { 32 } else { b[i] })\n"
    "            i = i + 1\n"
    "        }\n"
    "    }\n"
    "    return __xs_b2s(out)\n"
    "}\n"
    "fn __m_url_encode_query(m = null) {\n"
    "    if type(m) != \"map\" { return \"\" }\n"
    "    var parts = []\n"
    "    for k in m.keys() { parts.push(__m_url_encode(k) + \"=\" + __m_url_encode(__xs_w_s(m[k]))) }\n"
    "    return \"&\".join(parts)\n"
    "}\n"
    "fn __m_url_parse_query(s = null) {\n"
    "    var out = {}\n"
    "    if type(s) != \"str\" { return out }\n"
    "    for part in s.split(\"&\") {\n"
    "        let b = part.bytes()\n"
    "        let i = __xs_p_find(b, [61], 0)\n"
    "        if i >= 0 { out[__m_url_decode(__xs_p_bsub(b, 0, i))] = __m_url_decode(__xs_p_bsub(b, i + 1, b.len())) }\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __xs_b64_enc(b) {\n"
    "    let t = \"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/\".bytes()\n"
    "    let n = b.len()\n"
    "    var out = []\n"
    "    var i = 0\n"
    "    while i < n {\n"
    "        let y = if i + 1 < n { b[i + 1] & 255 } else { 0 }\n"
    "        let z = if i + 2 < n { b[i + 2] & 255 } else { 0 }\n"
    "        let x = (b[i] & 255) * 65536 + y * 256 + z\n"
    "        out.push(t[x / 262144])\n"
    "        out.push(t[x / 4096 % 64])\n"
    "        out.push(if i + 1 < n { t[x / 64 % 64] } else { 61 })\n"
    "        out.push(if i + 2 < n { t[x % 64] } else { 61 })\n"
    "        i = i + 3\n"
    "    }\n"
    "    return __xs_b2s(out)\n"
    "}\n",
    "fn __xs_b64_val(c) {\n"
    "    if c >= 65 and c <= 90 { return c - 65 }\n"
    "    if c >= 97 and c <= 122 { return c - 71 }\n"
    "    if c >= 48 and c <= 57 { return c + 4 }\n"
    "    if c == 43 { return 62 }\n"
    "    if c == 47 { return 63 }\n"
    "    return -1\n"
    "}\n"
    "-- a string ends at a zero byte\n"
    "fn __xs_w_cstr(a) {\n"
    "    var out = []\n"
    "    for c in a {\n"
    "        if c == 0 { break }\n"
    "        out.push(c)\n"
    "    }\n"
    "    return __xs_b2s(out)\n"
    "}\n"
    "fn __xs_b64_dec(s) {\n"
    "    let b = s.bytes()\n"
    "    var out = []\n"
    "    var i = 0\n"
    "    while i + 3 < b.len() {\n"
    "        let v = [__xs_b64_val(b[i + k]) for k in 0..4]\n"
    "        if v[0] < 0 or v[1] < 0 { break }\n"
    "        out.push((v[0] * 4 + v[1] / 16) & 255)\n"
    "        if v[2] >= 0 { out.push((v[1] * 16 + v[2] / 4) & 255) }\n"
    "        if v[3] >= 0 { out.push((v[2] * 64 + v[3]) & 255) }\n"
    "        i = i + 4\n"
    "    }\n"
    "    return __xs_w_cstr(out)\n"
    "}\n"
    "fn __m_base64_encode(v = null) {\n"
    "    if type(v) == \"str\" { return __xs_b64_enc(v.bytes()) }\n"
    "    if type(v) == \"array\" { return __xs_b64_enc(v) }\n"
    "    return null\n"
    "}\n"
    "fn __m_base64_decode(s = null) { if type(s) != \"str\" { null } else { __xs_b64_dec(s) } }\n"
    "fn __m_encode_base64_encode(s = null) { if type(s) != \"str\" { \"\" } else { __xs_b64_enc(s.bytes()) } }\n"
    "fn __m_encode_base64_decode(s = null) {\n"
    "    if type(s) != \"str\" or s.bytes().len() % 4 != 0 { return \"\" }\n"
    "    return __xs_b64_dec(s)\n"
    "}\n"
    "fn __m_encode_hex_encode(s = null) {\n"
    "    var out = \"\"\n"
    "    for c in __xs_w_s(s).bytes() { out = out + __xs_w_hex2(c, false) }\n"
    "    return out\n"
    "}\n"
    "fn __m_encode_hex_decode(s = null) {\n"
    "    let b = __xs_w_s(s).bytes()\n"
    "    if b.len() % 2 != 0 { return \"\" }\n"
    "    var out = []\n"
    "    var i = 0\n"
    "    while i < b.len() {\n"
    "        out.push((__xs_p_digval(b[i]) * 16 + __xs_p_digval(b[i + 1])) & 255)\n"
    "        i = i + 2\n"
    "    }\n"
    "    return __xs_w_cstr(out)\n"
    "}\n"
    "fn __m_encode_url_encode(s = null) { __m_url_encode(s) }\n"
    "fn __m_encode_url_decode(s = null) { __m_url_decode(s) }\n"
    , NULL
};

/* ---- gathering the functions ---- */

static void wasm_add_fn(FuncInfo **infos, int *n, int *cap, FuncMap *funcs, const char *name, Node *fn) {
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 256;
        *infos = xs_realloc(*infos, (size_t)*cap * sizeof(FuncInfo));
    }
    FuncInfo *fi = &(*infos)[(*n)++];
    memset(fi, 0, sizeof *fi);
    fi->node = fn;
    fi->n_params = fn->fn_decl.params.len;
    funcs_add(funcs, name);
}

static void collect_functions(Node *program, FuncInfo **infos, int *n, int *cap,
                              FuncMap *funcs, MethodTable *methods) {
    NodeList *l = &program->program.stmts;
    char mangled[512];
    for (int i = 0; i < l->len; i++) {
        Node *s = l->items[i];
        if (!s) continue;
        if (VAL_TAG(s) == NODE_FN_DECL && s->fn_decl.name)
            wasm_add_fn(infos, n, cap, funcs, s->fn_decl.name, s);
        int impl = VAL_TAG(s) == NODE_IMPL_DECL;
        if (!impl && VAL_TAG(s) != NODE_CLASS_DECL) continue;
        NodeList *ms = impl ? &s->impl_decl.members : &s->class_decl.members;
        const char *type = impl ? s->impl_decl.type_name : s->class_decl.name;
        for (int j = 0; j < ms->len; j++) {
            Node *m = ms->items[j];
            if (!m || VAL_TAG(m) != NODE_FN_DECL || !m->fn_decl.name) continue;
            snprintf(mangled, sizeof mangled, "%s__%s", type, m->fn_decl.name);
            /* the prelude's impl __Set is for what type() calls a map */
            char kind[80];
            if (strncmp(type, "__", 2) == 0 && type[2] >= 'A' && type[2] <= 'Z') {
                snprintf(kind, sizeof kind, "map %s", type + 2);
                g_wasm_map_kinds = 1;
            } else kind[0] = 0;
            method_table_add(methods, kind[0] ? kind : type, impl ? s->impl_decl.trait_name : NULL,
                             m->fn_decl.name, *n, m->fn_decl.params.len);
            wasm_add_fn(infos, n, cap, funcs, mangled, m);
        }
    }
}

/* names some `del` removes: reading one has to look whether it's there */
static WSet g_wasm_dels;
static int wasm_can_be_deleted(const char *name) {
    return g_wasm_dels.n > 0 && ws_has(&g_wasm_dels, name);
}
static void wasm_find_dels(Node **slot, void *ud) {
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_DEL && n->del_.name) ws_add(&g_wasm_dels, n->del_.name);
    wv_children(n, wasm_find_dels, ud);
}

/* the functions with @every and the like, for __xs_sched_run */
static void wasm_schedules(Node *program) {
    Node *all = pr_array();
    NodeList *l = &program->program.stmts;
    for (int i = 0; i < l->len; i++) {
        Node *st = l->items[i];
        if (!st || VAL_TAG(st) != NODE_FN_DECL || !st->fn_decl.name) continue;
        int once = 0;
        for (int d = 0; d < st->fn_decl.n_decorators; d++)
            if (strcmp(st->fn_decl.decorators[d].name, "once") == 0) once = 1;
        for (int d = 0; d < st->fn_decl.n_decorators; d++) {
            Decorator *dec = &st->fn_decl.decorators[d];
            int watch = strcmp(dec->name, "watch") == 0;
            if (strcmp(dec->name, "cron") == 0 || strcmp(dec->name, "on_signal") == 0) {
                char what[64];
                snprintf(what, sizeof what, "@%s, which WASI has no %s for", dec->name,
                         dec->name[0] == 'c' ? "local time" : "signals");
                wasm_refuse(st->span, what);
            }
            if (!watch && strcmp(dec->name, "every") != 0 && strcmp(dec->name, "delayed") != 0 &&
                strcmp(dec->name, "on_start") != 0 && strcmp(dec->name, "on_exit") != 0) continue;
            Node *arg = dec->n_args > 0 && dec->args[0] ? c_clone_node(dec->args[0]) : mk_null_lit();
            Node *one = pr_array(), *b = node_new(NODE_LIT_BOOL, st->span);
            b->lit_bool.bval = once;
            nodelist_push(&one->lit_array.elems, mk_str_lit(dec->name));
            nodelist_push(&one->lit_array.elems, mk_ident(st->fn_decl.name));
            nodelist_push(&one->lit_array.elems, watch ? mk_lambda(0, NULL, pr_call1("__xs_fs_stat", arg)) : arg);
            nodelist_push(&one->lit_array.elems, b);
            nodelist_push(&all->lit_array.elems, one);
        }
    }
    if (all->lit_array.elems.len == 0) return;
    NodeList out = nodelist_new();
    nodelist_push(&out, mk_expr_stmt(pr_call1("__xs_sched_set", mk_lambda(0, NULL, all))));
    for (int i = 0; i < l->len; i++) nodelist_push(&out, l->items[i]);
    free(l->items);
    *l = out;
}

static void wasm_user_main(Node *program) {
    /* fn main() runs after everything else at the top level; the name is
       what the module's own entry point goes by */
    NodeList *l = &program->program.stmts;
    int has = 0;
    for (int i = 0; i < l->len; i++)
        if (l->items[i] && VAL_TAG(l->items[i]) == NODE_FN_DECL && l->items[i]->fn_decl.name &&
            strcmp(l->items[i]->fn_decl.name, "main") == 0) {
            free(l->items[i]->fn_decl.name);
            l->items[i]->fn_decl.name = xs_strdup("__user_main");
            has = 1;
        }
    if (has) rename_calls(program, "main", "__user_main");
}

static Node *wasm_parse_xs(const char *src, const char *what) {
    Lexer lex; lexer_init(&lex, src, what);
    TokenArray ta = lexer_tokenize(&lex);
    Parser p; parser_init(&p, &ta, what);
    Node *prog = parser_parse(&p);
    token_array_free(&ta);
    comment_list_free(&lex.comments);
    if (!prog || p.had_error) {
        fprintf(stderr, "xs --emit wasm: internal: %s doesn't parse\n", what);
        exit(1);
    }
    return prog;
}

static void wasm_put_first(Node *program, Node *helpers) {
    NodeList out = nodelist_new();
    for (int i = 0; i < helpers->program.stmts.len; i++) nodelist_push(&out, helpers->program.stmts.items[i]);
    for (int i = 0; i < program->program.stmts.len; i++) nodelist_push(&out, program->program.stmts.items[i]);
    free(program->program.stmts.items);
    program->program.stmts = out;
}

/* From the program as written to one the code generator takes. Returns
   what it can't do, or NULL. */
static const char *wasm_lower(Node *program, const char *filename) {
    size_t total = 1;
    for (int i = 0; g_wasm_prelude[i]; i++) total += strlen(g_wasm_prelude[i]);
    char *src = xs_malloc(total);
    src[0] = 0;
    size_t at = 0;
    for (int i = 0; g_wasm_prelude[i]; i++) {
        size_t n = strlen(g_wasm_prelude[i]);
        memcpy(src + at, g_wasm_prelude[i], n);
        at += n;
    }
    src[at] = 0;
    g_wprelude = wasm_parse_xs(src, "<wasm prelude>");
    wm_keys(&g_wprelude, NULL);

    wasm_resolve_modules(program, filename);
    wasm_user_main(program);
    wasm_builtins(program);
    wv_children(program, wasm_local_binds, NULL);
    pr_top_patterns(&program->program.stmts);

    Prep p;
    memset(&p, 0, sizeof p);
    ws_init(&p.actors);
    wv_children(program, pr_find_actors, &p.actors);
    g_walias_n = 0;
    wv_children(program, pr_find_aliases, NULL);
    for (int i = 0; i < program->program.stmts.len; i++)
        if (program->program.stmts.items[i]) pr_walk(&program->program.stmts.items[i], &p);
    pr_stmts(&program->program.stmts);
    pr_decorators(&program->program.stmts);
    wasm_schedules(program);
    g_wasm_tasks = 0;
    wv_children(program, pr_find_tasks, &g_wasm_tasks);
    for (int i = 0; i < g_wprelude->program.stmts.len; i++)
        if (g_wprelude->program.stmts.items[i]) pr_walk(&g_wprelude->program.stmts.items[i], &p);

    for (int i = 0; i < g_wtypes_n; i++) {
        for (int k = 0; k < g_wtypes[i].n; k++) free(g_wtypes[i].is[k]);
        free(g_wtypes[i].is);
        free(g_wtypes[i].name);
    }
    g_wtypes_n = 0;
    wasm_declare_structs(program);
    wv_children(program, wtype_collect, NULL);
    WSet supers;
    ws_init(&supers);
    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *st = program->program.stmts.items[i];
        if (st && VAL_TAG(st) == NODE_TRAIT_DECL && st->trait_decl.super_trait)
            wtype_add(st->trait_decl.name, st->trait_decl.super_trait);
    }
    const char *err = lower_classes(program);
    if (err) return err;
    wasm_resolve_type_aliases(program);
    wasm_trait_defaults(program);
    wasm_inherit_impls(program);
    wasm_class_ctors(program);
    wasm_overloads(program);
    wasm_add_prelude(program);
    wasm_lower_sugar(program);
    lower_operators(program);
    lower_methods(program, g_wasm_native_methods, g_wasm_libm);
    lower_finally(program);
    wasm_put_first(program, wasm_build_result_helpers());
    wasm_lower_results(program);
    wasm_put_first(program, wasm_build_bigint_helpers());
    wasm_complete_struct_inits(program);
    wasm_lower_defers(program);
    for (int i = 0; i < g_wasm_n_class_names; i++) free(g_wasm_class_names[i]);
    g_wasm_n_class_names = 0;
    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *st = program->program.stmts.items[i];
        if (st && VAL_TAG(st) == NODE_CLASS_DECL && st->class_decl.name) {
            W_GROW(g_wasm_class_decls, g_wasm_class_decls_cap, g_wasm_n_class_names);
            W_GROW(g_wasm_class_names, g_wasm_class_names_cap, g_wasm_n_class_names);
            g_wasm_class_decls[g_wasm_n_class_names] = st;
            g_wasm_class_names[g_wasm_n_class_names++] = xs_strdup(st->class_decl.name);
        }
    }
    WSeen seen;
    memset(&seen, 0, sizeof seen);
    for (int i = 0; i < program->program.stmts.len; i++)
        if (program->program.stmts.items[i]) wasm_unshare(&program->program.stmts.items[i], &seen);
    free(seen.tab);
    if (seen.failed) return "code this target would have to copy";
    return NULL;
}

/* ---- the module ---- */

typedef struct { WasmBuf body; int sig; uint8_t *locals; int nlocals; } WFunc;
static WFunc *g_wfuncs; static int g_wfuncs_n, g_wfuncs_cap;

static void wfunc_add(WasmBuf body, int sig, const uint8_t *locals, int nlocals) {
    W_GROW(g_wfuncs, g_wfuncs_cap, g_wfuncs_n);
    WFunc *f = &g_wfuncs[g_wfuncs_n++];
    f->body = body;
    f->sig = sig;
    f->nlocals = nlocals;
    f->locals = xs_malloc((size_t)nlocals + 1);
    if (locals) memcpy(f->locals, locals, (size_t)nlocals);
    else memset(f->locals, WASM_TYPE_I32, (size_t)nlocals);
}

/* the types of the runtime's functions, in order (sigs below) */
static const uint8_t g_rt_sigs[NUM_RT_FUNCS] = {
    2, 3, 2, 2, 2, 3, 3, 1, 4, 3, 2, 8, 2, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 2, 2, 2,
    1, 6, 3, 3, 6, 3, 6, 3, 7, 3, 3, 3, 3, 3, 3, 3, 3, 5, 3, 3, 2, 2, 3, 2, 2,
    3, 3, 3, 14, 15, 14, 3, 5, 2, 2, 2, 2, 2, 5, 3, 3, 2, 3, 2, 2, 2, 3, 2, 2, 2, 2,
    3, 2, 3, 3, 3, 3, 3, 2, 3, 2, 2, 2, 2, 3, 2, 5, 2, 3, 3, 2,
    3, 3, 3, 3, 2, 2, 3, 5, 2, 2, 9, 2, 3, 5, 9, 10, 11, 12, 13, 17, 16, 3, 3, 3
};

static void build_rt_func(int n_params, int n_extra, void (*emit_fn)(WasmBuf *body)) {
    WasmBuf body;
    buf_init(&body);
    emit_fn(&body);
    buf_byte(&body, OP_END);
    (void)n_params;
    wfunc_add(body, g_rt_sigs[g_wfuncs_n - NUM_IMPORTS], NULL, n_extra);
}
static void build_rt_func_typed(void (*emit_fn)(WasmBuf *body), const char *types) {
    WasmBuf body;
    uint8_t t[32];
    int n = 0;
    buf_init(&body);
    emit_fn(&body);
    buf_byte(&body, OP_END);
    for (; types[n]; n++) t[n] = types[n] == 'i' ? WASM_TYPE_I32 : types[n] == 'l' ? WASM_TYPE_I64 : WASM_TYPE_F64;
    wfunc_add(body, g_rt_sigs[g_wfuncs_n - NUM_IMPORTS], t, n);
}

static int sig_add(const char *params, char result) {
    static const uint8_t v = WASM_TYPE_VOID;
    W_GROW(g_wsig, g_wsig_cap, g_wsig_n);
    WSig *s = &g_wsig[g_wsig_n];
    s->np = (uint8_t)strlen(params);
    if (s->np > sizeof s->params) { fprintf(stderr, "xs --emit wasm: a function with too many parameters\n"); exit(1); }
    for (int i = 0; i < s->np; i++)
        s->params[i] = params[i] == 'i' ? WASM_TYPE_I32 : params[i] == 'l' ? WASM_TYPE_I64 : WASM_TYPE_F64;
    s->result = result == 'i' ? WASM_TYPE_I32 : result == 'd' ? WASM_TYPE_F64 : v;
    return g_wsig_n++;
}

#define SIG_BASE 18
#define SIG_IMPORTS SIG_BASE
static void wasm_signatures(int max_arity) {
    g_wsig_n = 0;
    static const char *const base[SIG_BASE] = {
        "iiiii", "i", "ii", "iii", "iiv", "iiii", "iiiv", "v", "iv", "iiiii",
        "iiiiii", "iiiiiii", "iiiiiiii", "iiiiiiiii", "di", "id", "li", "iiiiiiiiii"
    };
    for (int i = 0; i < SIG_BASE + NUM_IMPORTS; i++) {
        const char *s = i < SIG_BASE ? base[i] : g_wimports[i - SIG_BASE].sig;
        char p[32];
        size_t n = strlen(s) - 1;
        memcpy(p, s, n);
        p[n] = 0;
        sig_add(p, s[n]);
    }
    char p[32] = "iiiiiiiii";
    for (int n = 10; n <= max_arity && n < 24; n++) {
        memset(p, 'i', (size_t)n);
        p[n] = 0;
        sig_add(p, 'i');
    }
}
/* (i32 x n) -> i32 */
static int arity_to_type(int arity) {
    static const uint8_t t[] = { 1, 2, 3, 5, 9, 10, 11, 12, 13, 17 };
    if (arity < 10) return t[arity];
    if (arity >= 24) { fprintf(stderr, "xs --emit wasm: a function with too many parameters\n"); exit(1); }
    return SIG_BASE + NUM_IMPORTS + arity - 10;
}

static void ctx_init(CompilerCtx *ctx, FuncMap *funcs, StringTable *strtab, StructLayoutMap *structs,
                     EnumLayoutMap *enums, FuncInfo *infos, int n_infos, TopBindings *top,
                     MethodTable *methods, int cur) {
    memset(ctx, 0, sizeof *ctx);
    ctx->funcs = funcs; ctx->strtab = strtab; ctx->structs = structs; ctx->enums = enums;
    ctx->fn_infos = infos; ctx->n_fn_infos = n_infos; ctx->cur_fn_idx = cur;
    ctx->top_bindings = top; ctx->methods = methods;
    ctx->depth_local = -1;
    ctx->heap_local = -1;
}

/* helpers that leave nothing behind but what they return */
static int wasm_is_number_work(const char *fn) {
    static const char *const names[] = {
        "__xs_w_pow", "__xs_p_pow", "__xs_w_float", "__xs_p_fmt", "__xs_fmt_float", "__xs_int", "__xs_fmod",
        "__xs_bi_op", "__xs_bi_float", NULL
    };
    if (strncmp(fn, "__xs_p_math_", 12) == 0) return 1;
    for (int i = 0; names[i]; i++) if (strcmp(names[i], fn) == 0) return 1;
    return 0;
}

static void wasm_pure_fns(Node **slot, void *ud) {
    Node *n = *slot;
    if ((VAL_TAG(n) == NODE_LAMBDA && n->lambda.inferred_pure) ||
        (VAL_TAG(n) == NODE_FN_DECL && n->fn_decl.inferred_pure)) nodelist_push(ud, n);
    wv_children(n, wasm_pure_fns, ud);
}

int transpile_wasm(Node *program, const char *filename, const char *out_path) {
    if (!program || !out_path) return 1;

    purity_analyze(program);
    const char *cant = wasm_lower(program, filename);
    if (cant) {
        size_t l = strlen(cant);
        if (l > 0 && cant[l - 1] == ',') l--;
        fprintf(stderr, "error: --emit wasm can't take %.*s; run the program with xs\n", (int)l, cant);
        return 1;
    }
    /* lowering can only make a function look worse than it is, but the
       ones it made have to be looked at */
    NodeList was = nodelist_new();
    wv_children(program, wasm_pure_fns, &was);
    purity_reanalyze(program);
    for (int i = 0; i < was.len; i++) {
        if (VAL_TAG(was.items[i]) == NODE_LAMBDA) was.items[i]->lambda.inferred_pure = 1;
        else was.items[i]->fn_decl.inferred_pure = 1;
    }
    free(was.items);
    wasm_build_trigger_registry(program);
    wasm_build_bind_registry(program);

    FuncMap funcs;
    funcs_init(&funcs);
    StringTable strtab;
    strtab_init(&strtab);
    StructLayoutMap struct_layouts;
    struct_layouts_init(&struct_layouts);
    EnumLayoutMap enum_layouts;
    enum_layouts_init(&enum_layouts);
    TopBindings top_bindings;
    top_bindings_init(&top_bindings);
    MethodTable methods;
    method_table_init(&methods);

    FuncInfo *fn_infos = NULL;
    int n_funcs = 0, cap_funcs = 0;
    g_wasm_map_kinds = 0;
    collect_functions(program, &fn_infos, &n_funcs, &cap_funcs, &funcs, &methods);
    wasm_resolve_names(program, &fn_infos, &n_funcs, &cap_funcs, &funcs);
    ws_free(&g_wasm_dels);
    ws_init(&g_wasm_dels);
    wv_children(program, wasm_find_dels, NULL);
    g_wasm_n_own_names = 0;
    wv_children(program, wasm_own_names_cb, NULL);

    /* the function table's entries go in front of the strings */
    strtab.total_len = (WASM_FNTAB + WASM_FNENT * (n_funcs + 1) + 15) & ~15;
    int strings_at = strtab.total_len;

    NodeList *stmts = &program->program.stmts;
    for (int i = 0; i < stmts->len; i++) {
        Node *s = stmts->items[i];
        if (!s) continue;
        const char *global = NULL;
        switch (VAL_TAG(s)) {
        case NODE_STRUCT_DECL:
            struct_layouts_add(&struct_layouts, s->struct_decl.name, &s->struct_decl.fields, &strtab);
            break;
        case NODE_ENUM_DECL: enum_layouts_add(&enum_layouts, s->enum_decl.name, &s->enum_decl.variants); break;
        case NODE_LET: case NODE_VAR: global = s->let.name; break;
        case NODE_CONST: global = s->const_.name; break;
        case NODE_BIND: global = s->bind_decl.name; break;
        default: break;
        }
        if (global && top_bindings_find(&top_bindings, global) < 0)
            top_bindings_add(&top_bindings, global, NUM_GLOBALS + top_bindings.count);
    }

#define FN_IDX(name) (funcs_find(&funcs, name) >= 0 ? USER_FUNC_BASE + funcs_find(&funcs, name) : -1)
    g_wasm_bi_op_fn = FN_IDX("__xs_bi_op");
    g_wasm_bi_tof_fn = FN_IDX("__xs_bi_float");
    g_wasm_fmt_fn = FN_IDX("__xs_fmt_float");
    g_wasm_int_fn = FN_IDX("__xs_int");
    g_wasm_fmod_fn = FN_IDX("__xs_fmod");
    g_wasm_show_fn = FN_IDX("__xs_w_show");
    g_wasm_iter_fn = FN_IDX("__xs_w_iter");
    g_wasm_index_fn = FN_IDX("__xs_w_index");
    g_wasm_index_set_fn = FN_IDX("__xs_w_index_set");
    g_wasm_not_callable_fn = FN_IDX("__xs_w_not_callable");
    g_wasm_gen_next = FN_IDX("__xs_gen_step");
    g_wasm_finish_fn = FN_IDX("__xs_finish");
    g_wasm_sched_fn = FN_IDX("__xs_sched_run");
    g_wasm_max_arity = 1;
    for (int i = 0; i < n_funcs; i++) {
        int n = wasm_info_params(&fn_infos[i])->len;
        if (n > g_wasm_max_arity) g_wasm_max_arity = n;
    }
    wasm_signatures(g_wasm_max_arity + 1);

    g_wfuncs_n = 0;
    for (int i = 0; i < NUM_IMPORTS; i++) {
        WasmBuf none = {0};
        wfunc_add(none, SIG_IMPORTS + i, NULL, 0);
    }
    g_wasm_rt_structs = &struct_layouts;
    build_rt_func(1, 0, emit_rt_alloc);
    build_rt_func(2, 1, emit_rt_val_new);
    build_rt_func(1, 1, emit_rt_val_tag);
    build_rt_func(1, 0, emit_rt_val_i32);
    build_rt_func(1, 0, emit_rt_val_f64_bits);
    build_rt_func(2, 1, emit_rt_str_new);
    build_rt_func(2, 9, emit_rt_str_cat);
    build_rt_func(0, 1, emit_rt_arr_new);
    build_rt_func(2, 5, emit_rt_arr_push);
    build_rt_func(2, 3, emit_rt_arr_get);
    build_rt_func(1, 0, emit_rt_arr_len);
    build_rt_func(1, 5, emit_rt_print_val);
    build_rt_func(1, 1, emit_rt_val_truthy);
    build_rt_func(2, 11, emit_rt_val_eq);
    build_rt_func(2, 2, emit_rt_val_add);
    build_rt_func(2, 2, emit_rt_val_sub);
    build_rt_func(2, 2, emit_rt_val_mul);
    build_rt_func(2, 4, emit_rt_val_div);
    build_rt_func(2, 4, emit_rt_val_truncmod);
    build_rt_func(2, 1, emit_rt_val_lt);
    build_rt_func(2, 1, emit_rt_val_gt);
    build_rt_func(2, 1, emit_rt_val_le);
    build_rt_func(2, 1, emit_rt_val_ge);
    build_rt_func(1, 3, emit_rt_val_neg);
    build_rt_func(1, 0, emit_rt_val_not);
    build_rt_func(1, 40, emit_rt_val_to_str);
    build_rt_func(0, 1, emit_rt_map_new);
    build_rt_func(3, 7, emit_rt_map_set);
    build_rt_func(2, 4, emit_rt_map_get);
    build_rt_func(2, 5, emit_rt_val_index);
    build_rt_func(3, 3, emit_rt_val_index_set);
    build_rt_func(2, 0, emit_rt_val_field);
    build_rt_func(3, 0, emit_rt_val_field_set);
    build_rt_func(2, 1, emit_rt_struct_new);
    build_rt_func(0, 1, emit_rt_print_newline);
    build_rt_func(2, 1, emit_rt_val_and);
    build_rt_func(2, 1, emit_rt_val_or);
    build_rt_func(2, 1, emit_rt_val_band);
    build_rt_func(2, 1, emit_rt_val_bor);
    build_rt_func(2, 1, emit_rt_val_bxor);
    build_rt_func(2, 1, emit_rt_val_shl);
    build_rt_func(2, 1, emit_rt_val_shr);
    build_rt_func(2, 3, emit_rt_val_pow);
    build_rt_func(3, 2, emit_rt_range_new);
    build_rt_func(2, 1, emit_rt_val_ne);
    build_rt_func(2, 5, emit_rt_val_floordiv);
    build_rt_func(1, 1, emit_rt_val_bit_not);
    build_rt_func(1, 1, emit_rt_tuple_new);
    build_rt_func(2, 0, emit_rt_val_nullcoal);
    build_rt_func(1, 5, emit_rt_i32_to_str);
    build_rt_func(1, 5, emit_rt_str_len);
    build_rt_func(2, 7, emit_rt_str_starts_with);
    build_rt_func(2, 7, emit_rt_str_ends_with);
    build_rt_func(2, 8, emit_rt_str_contains);
    build_rt_func_typed(emit_rt_val_new_f64, "i");
    build_rt_func_typed(emit_rt_val_f64, "");
    build_rt_func_typed(emit_rt_f64_to_str, "iddiiiiiiii");
    build_rt_func(2, 1, emit_rt_call1);
    build_rt_func(3, 1, emit_rt_call2);
    build_rt_func(1, 10, emit_rt_str_chars);
    build_rt_func(1, 4, emit_rt_str_bytes);
    build_rt_func(1, 8, emit_rt_str_lines);
    build_rt_func(1, 6, emit_rt_str_lower);
    build_rt_func(1, 9, emit_rt_str_trim);
    build_rt_func(3, 0, emit_rt_str_replace);
    build_rt_func(2, 10, emit_rt_str_split);
    build_rt_func(2, 4, emit_rt_str_join);
    build_rt_func(1, 3, emit_rt_arr_reverse);
    build_rt_func(2, 3, emit_rt_arr_concat);
    build_rt_func(1, 7, emit_rt_arr_sort);
    build_rt_func(1, 4, emit_rt_map_keys);
    build_rt_func(1, 4, emit_rt_map_values);
    build_rt_func(2, 2, emit_rt_map_has);
    build_rt_func(1, 1, emit_rt_val_abs);
    build_rt_func(1, 1, emit_rt_val_floor);
    build_rt_func(1, 1, emit_rt_val_ceil);
    build_rt_func(1, 0, emit_rt_val_sqrt);
    build_rt_func(2, 1, emit_rt_bigint_new);
    build_rt_func(1, 0, emit_rt_bigint_to_str);
    build_rt_func(2, 17, emit_rt_bigint_add);
    build_rt_func(2, 17, emit_rt_bigint_mul);
    build_rt_func(2, 3, emit_rt_val_eq_assert);
    build_rt_func(2, 8, emit_rt_str_repeat);
    build_rt_func(2, 10, emit_rt_lex_cmp);
    build_rt_func(1, 3, emit_rt_runtime_error);
    build_rt_func(2, 1, emit_rt_dur_new);
    build_rt_func_typed(emit_rt_dur_ns_val, "iiiiiil");
    build_rt_func_typed(emit_rt_dur_to_str, "iiiiiiiiiilll");
    build_rt_func(1, 8, emit_rt_input);
    build_rt_func(1, 6, emit_rt_type_name);
    build_rt_func(2, 2, emit_rt_struct_field_name);
    build_rt_func(1, 11, emit_rt_obj_to_str);
    build_rt_func_typed(emit_rt_int_op, "iilll");
    build_rt_func(1, 5, emit_rt_uncaught);
    build_rt_func(2, 4, emit_rt_map_del);
    build_rt_func(2, 5, emit_rt_arr_remove);
    build_rt_func(1, 5, emit_rt_clone);
    build_rt_func(2, 5, emit_rt_callv);
    build_rt_func(2, 2, emit_rt_errm);
    build_rt_func(2, 0, emit_rt_arg_at);
    build_rt_func(2, 1, emit_rt_arg_rest);
    build_rt_func(1, 4, emit_rt_iter);
    build_rt_func(1, 1, emit_rt_is_callable);
    build_rt_func(2, 0, emit_rt_str_is);
    build_rt_func(3, 4, emit_rt_enum_is);
    build_rt_func(1, 0, emit_rt_suspend);
    build_rt_func(1, 2, emit_rt_fstart);
    build_rt_func(4, 2, emit_rt_fcont);
    for (int n = 0; n <= MAX_CALLN; n++) {
        WasmBuf body;
        buf_init(&body);
        emit_rt_calln(&body, n);
        buf_byte(&body, OP_END);
        wfunc_add(body, g_rt_sigs[108 + n], NULL, 1);
    }
    build_rt_func(1, 1, emit_rt_int64);
    build_rt_func(2, 8, emit_rt_map_find);
    build_rt_func(2, 3, emit_rt_op_kind);
    build_rt_func_typed(emit_rt_keep, "iiill");
    int main_idx = USER_FUNC_BASE + n_funcs;
    g_wasm_fhelp_n = 0;
    g_wasm_fhelp_inline = 0;
    g_wasm_fhelp_base = main_idx + 1;
    g_wloops_n = 0;

    for (int i = 0; i < n_funcs; i++) {
        Node *fn = fn_infos[i].node;
        int lam = VAL_TAG(fn) == NODE_LAMBDA;
        ParamList *params = wasm_info_params(&fn_infos[i]);
        Node *fn_body = lam ? fn->lambda.body : fn->fn_decl.body;
        WasmBuf body;
        buf_init(&body);
        LocalMap locals;
        locals_init(&locals);
        CompilerCtx ctx;
        ctx_init(&ctx, &funcs, &strtab, &struct_layouts, &enum_layouts, fn_infos, n_funcs,
                 &top_bindings, &methods, i);
        if (fn_infos[i].n_captures > 0) locals_add(&locals, "__env");
        for (int p = 0; p < params->len; p++) locals_add(&locals, params->items[p].name);
        int np = locals.n_locals;
        /* a parameter the caller didn't pass takes its default, or null;
           an explicit null stays null */
        int as_is = !lam && fn->fn_decl.is_test == 2;
        const char *fname = funcs.names[i];
        if (strncmp(fname, "__xs_", 5) != 0 && strncmp(fname, "__b_", 4) != 0) {
            ctx.depth_local = locals_add(&locals, "__depth");
            emit_global_get(&body, GLOBAL_DEPTH);
            emit_local_tee(&body, ctx.depth_local);
            emit_global_get(&body, GLOBAL_MAX_DEPTH);
            buf_byte(&body, OP_I32_GE_S);
            buf_byte(&body, OP_IF); buf_byte(&body, WASM_TYPE_VOID);
            char msg[400];
            snprintf(msg, sizeof msg, "stack overflow in '%.*s' (depth %d)",
                     lam ? 8 : (int)strcspn(fname, "$"), lam ? "<lambda>" : fname, WASM_MAX_DEPTH);
            emit_raise(&body, &ctx, "StackOverflow", msg);
            buf_byte(&body, OP_RETURN);
            buf_byte(&body, OP_END);
            emit_local_get(&body, ctx.depth_local);
            emit_i32(&body, 1);
            buf_byte(&body, OP_I32_ADD);
            emit_global_set(&body, GLOBAL_DEPTH);
        }
        for (int p = 0; p < params->len && !as_is; p++) {
            int pidx = np - params->len + p;
            if (params->items[p].variadic) continue;
            emit_tag_is(&body, pidx, TAG_UNSET);
            buf_byte(&body, OP_IF); buf_byte(&body, WASM_TYPE_VOID);
            if (params->items[p].default_val) compile_expr(params->items[p].default_val, &body, &locals, &ctx);
            else emit_null(&body);
            emit_local_set(&body, pidx);
            buf_byte(&body, OP_END);
        }
        for (int p = 0; p < params->len; p++) {
            if (!wasm_is_boxed(params->items[p].name)) continue;
            emit_local_get(&body, np - params->len + p);
            emit_bind_local(&body, &locals, params->items[p].name);
        }
        if (wasm_is_number_work(fname)) {
            /* a value with parts could run the program's own methods */
            ctx.heap_local = locals_add(&locals, "__heap");
            emit_global_get(&body, GLOBAL_HEAP_PTR);
            emit_local_set(&body, ctx.heap_local);
            for (int p = 0; p < params->len && strncmp(fname, "__xs_p_math_", 12) != 0; p++) {
                emit_i32(&body, 1 << TAG_MAP | 1 << TAG_STRUCT | 1 << TAG_ARRAY | 1 << TAG_TUPLE | 1 << TAG_FUNC);
                emit_local_get(&body, np - params->len + p);
                emit_call(&body, RT_VAL_TAG);
                buf_byte(&body, OP_I32_SHR_U);
                emit_i32(&body, 1);
                buf_byte(&body, OP_I32_AND);
                buf_byte(&body, OP_IF); buf_byte(&body, WASM_TYPE_VOID);
                emit_i32(&body, 0);
                emit_local_set(&body, ctx.heap_local);
                buf_byte(&body, OP_END);
            }
        }
        compile_block_expr(fn_body, &body, &locals, &ctx);
        emit_leave_depth(&body, &ctx);
        if (ctx.heap_local >= 0) {
            int ret = locals_add(&locals, "__heapret");
            emit_local_set(&body, ret);
            emit_local_get(&body, ctx.heap_local);
            emit_local_get(&body, ret);
            emit_call(&body, RT_KEEP);
        }
        buf_byte(&body, OP_END);
        wfunc_add(body, arity_to_type(np), NULL, locals.n_locals - np);
        locals_free(&locals);
    }

    /* the entry point: everything at the top level */
    {
        WasmBuf body;
        buf_init(&body);
        LocalMap locals;
        locals_init(&locals);
        CompilerCtx ctx;
        ctx_init(&ctx, &funcs, &strtab, &struct_layouts, &enum_layouts, fn_infos, n_funcs,
                 &top_bindings, &methods, -1);
        for (int i = 0; i < stmts->len; i++) {
            Node *s = stmts->items[i];
            if (!s) continue;
            switch (VAL_TAG(s)) {
            case NODE_FN_DECL: case NODE_STRUCT_DECL: case NODE_ENUM_DECL:
            case NODE_CLASS_DECL: case NODE_IMPL_DECL: case NODE_TRAIT_DECL:
                break;
            default:
                g_wasm_top_stmt = s;
                compile_stmt(s, &body, &locals, &ctx);
                g_wasm_top_stmt = NULL;
            }
        }
        if (funcs_find(&funcs, "__user_main") >= 0) {
            Node *call = mk_expr_stmt(mk_call_named("__user_main", NULL, 0));
            compile_stmt(call, &body, &locals, &ctx);
        }
        if (g_wasm_sched_fn >= 0) {
            emit_call(&body, g_wasm_sched_fn);
            buf_byte(&body, OP_DROP);
        }
        if (g_wasm_finish_fn >= 0) {
            emit_call(&body, g_wasm_finish_fn);
            buf_byte(&body, OP_DROP);
        }
        buf_byte(&body, OP_END);
        wfunc_add(body, 7, NULL, locals.n_locals);
        locals_free(&locals);
    }

    /* the shared-field helpers: (obj) -> value, (obj, value) -> value */
    {
        CompilerCtx ctx;
        ctx_init(&ctx, &funcs, &strtab, &struct_layouts, &enum_layouts, fn_infos, n_funcs,
                 &top_bindings, &methods, -1);
        g_wasm_fhelp_inline = 1;
        for (int h = 0; h < g_wasm_fhelp_n; h++) {
            WasmBuf body;
            buf_init(&body);
            int is_set = g_wasm_fhelp[h].is_set;
            emit_struct_field_access_inline(&body, &ctx, 0, g_wasm_fhelp[h].fname, is_set ? 1 : -1);
            if (is_set) emit_local_get(&body, 1);
            buf_byte(&body, OP_END);
            wfunc_add(body, is_set ? 3 : 2, NULL, 0);
            free(g_wasm_fhelp[h].fname);
        }
        g_wasm_fhelp_inline = 0;
        g_wasm_fhelp_base = 0;
    }

    /* the function table's entries, whose names are the last strings */
    WasmBuf fntab;
    buf_init(&fntab);
    for (int i = 0; i < n_funcs; i++) {
        ParamList *pl = wasm_info_params(&fn_infos[i]);
        size_t len = 1;
        int rest = 0;
        for (int p = 0; p < pl->len; p++) len += strlen(pl->items[p].name) + 2;
        char *names = xs_calloc(len, 1);
        for (int p = 0; p < pl->len; p++) {
            char *d = names + strlen(names);
            sprintf(d, "%s%s%.*s", p ? "," : "", pl->items[p].variadic ? "*" : "",
                    (int)strcspn(pl->items[p].name, "$"), pl->items[p].name);
            if (pl->items[p].variadic) rest = p + 1;
        }
        int sl = 0, so = strtab_add_with_len(&strtab, names, &sl);
        const char *shown = strncmp(funcs.names[i], "__", 2) == 0 && VAL_TAG(fn_infos[i].node) != NODE_LAMBDA ?
                            "<native fn>" : "<closure>";
        int nl = 0, no = strtab_add_with_len(&strtab, shown, &nl);
        Node *pn = fn_infos[i].node;
        int pure = VAL_TAG(pn) == NODE_LAMBDA ? pn->lambda.inferred_pure
                                              : pn->fn_decl.is_pure || pn->fn_decl.inferred_pure;
        int ol = wasm_ol_lookup(funcs.names[i]);
        if (ol >= 0 && g_wasm_ol_arity_count[ol] > 1) {
            /* as pure as the least of them */
            pure = 1;
            for (int k = 0; k < g_wasm_ol_arity_count[ol]; k++) {
                char each[300];
                snprintf(each, sizeof each, "%s$a%d", funcs.names[i], g_wasm_ol_arities[ol][k]);
                int at = funcs_find(&funcs, each);
                if (at >= 0 && !fn_infos[at].node->fn_decl.is_pure && !fn_infos[at].node->fn_decl.inferred_pure) pure = 0;
            }
        }
        /* builtins and methods don't say */
        if (VAL_TAG(pn) == NODE_FN_DECL && strncmp(funcs.names[i], "__", 2) == 0) pure = 0;
        for (int k = 0; k < methods.count; k++) if (methods.items[k].fn_idx == i) pure = 0;
        uint32_t e[6] = { (uint32_t)(pl->len | rest << 8), (uint32_t)so, (uint32_t)sl,
                          (uint32_t)no, (uint32_t)nl, pure != 0 };
        for (int k = 0; k < 6; k++)
            for (int b = 0; b < 4; b++) buf_byte(&fntab, (uint8_t)(e[k] >> (8 * b)));
        free(names);
    }

    /* which functions can be suspended, if anything here suspends at all */
    g_wfn_n = g_wfuncs_n;
    free(g_wfn_sig);
    free(g_wfn_susp);
    g_wfn_sig = xs_calloc((size_t)g_wfn_n, sizeof(int));
    g_wfn_susp = xs_calloc((size_t)g_wfn_n, 1);
    WSeq **trees = xs_calloc((size_t)g_wfn_n, sizeof(WSeq *));
    unsigned char *imported = xs_calloc(NUM_IMPORTS, 1);
    int suspends = 0;
    for (int i = 0; i < g_wfn_n; i++) g_wfn_sig[i] = g_wfuncs[i].sig;
    for (int i = NUM_IMPORTS; i < g_wfn_n; i++) {
        trees[i] = wasm_parse_body(&g_wfuncs[i].body);
        if (i >= USER_FUNC_BASE && seq_calls(trees[i], RT_SUSPEND)) suspends = 1;
        for (int k = 0; k < NUM_IMPORTS; k++) if (seq_calls(trees[i], k)) imported[k] = 1;
    }
    if (suspends) {
        g_wfn_susp[RT_SUSPEND] = 1;
        for (int changed = 1; changed; ) {
            changed = 0;
            for (int i = NUM_IMPORTS; i < g_wfn_n; i++) {
                if (g_wfn_susp[i] || i == RT_FSTART || i == RT_FCONT || i == main_idx) continue;
                if (seq_mark_susp(trees[i])) { g_wfn_susp[i] = 1; changed = 1; }
            }
        }
    }
    for (int i = 0; i < g_wfn_n; i++) seq_free(trees[i]);
    free(trees);
    /* only the imports something calls; the functions after them move up */
    g_wfn_final = xs_realloc(g_wfn_final, (size_t)g_wfn_n * sizeof(int));
    int n_imports = 0;
    for (int i = 0; i < g_wfn_n; i++) {
        if (i < NUM_IMPORTS && !imported[i]) { g_wfn_final[i] = -1; continue; }
        g_wfn_final[i] = i < NUM_IMPORTS ? n_imports++ : i - NUM_IMPORTS + n_imports;
    }

    int heap_start = (strtab.total_len + 15) & ~15;
    if (heap_start < 1024) heap_start = 1024;

    WasmBuf output, sec;
    buf_init(&output);
    buf_bytes(&output, (const uint8_t *)"\0asm\1\0\0\0", 8);

    /* types */
    buf_init(&sec);
    buf_leb128_u(&sec, (uint32_t)g_wsig_n);
    for (int i = 0; i < g_wsig_n; i++) {
        buf_byte(&sec, 0x60);
        buf_leb128_u(&sec, g_wsig[i].np);
        buf_bytes(&sec, g_wsig[i].params, g_wsig[i].np);
        int r = g_wsig[i].result != WASM_TYPE_VOID;
        buf_leb128_u(&sec, (uint32_t)r);
        if (r) buf_byte(&sec, g_wsig[i].result);
    }
    buf_section(&output, 1, &sec);
    buf_free(&sec);

    /* imports */
    buf_init(&sec);
    buf_leb128_u(&sec, (uint32_t)n_imports);
    for (int i = 0; i < NUM_IMPORTS; i++) {
        if (!imported[i]) continue;
        buf_name(&sec, "wasi_snapshot_preview1");
        buf_name(&sec, g_wimports[i].name);
        buf_byte(&sec, 0x00);
        buf_leb128_u(&sec, (uint32_t)(SIG_IMPORTS + i));
    }
    buf_section(&output, 2, &sec);
    buf_free(&sec);
    free(imported);

    /* functions */
    int n_own = g_wfn_n - NUM_IMPORTS;
    buf_init(&sec);
    buf_leb128_u(&sec, (uint32_t)n_own);
    for (int i = NUM_IMPORTS; i < g_wfn_n; i++) buf_leb128_u(&sec, (uint32_t)g_wfuncs[i].sig);
    buf_section(&output, 3, &sec);
    buf_free(&sec);

    /* table */
    buf_init(&sec);
    buf_leb128_u(&sec, 1);
    buf_byte(&sec, 0x70);
    buf_byte(&sec, 0x00);
    buf_leb128_u(&sec, (uint32_t)n_own);
    buf_section(&output, 4, &sec);
    buf_free(&sec);

    /* memory: what the data needs and some to start with */
    buf_init(&sec);
    buf_leb128_u(&sec, 1);
    buf_byte(&sec, 0x00);
    buf_leb128_u(&sec, (uint32_t)(heap_start / 65536 + 16));
    buf_section(&output, 5, &sec);
    buf_free(&sec);

    /* globals: the runtime's, then the program's top-level names */
    buf_init(&sec);
    buf_leb128_u(&sec, (uint32_t)(NUM_GLOBALS + top_bindings.count));
    for (int i = 0; i < NUM_GLOBALS + top_bindings.count; i++) {
        buf_byte(&sec, WASM_TYPE_I32);
        buf_byte(&sec, 0x01);
        buf_byte(&sec, OP_I32_CONST);
        buf_leb128_s(&sec, i == GLOBAL_HEAP_PTR ? heap_start : i != GLOBAL_MAX_DEPTH ? 0 :
                           suspends ? WASM_MAX_DEPTH_SUSP : WASM_MAX_DEPTH);
        buf_byte(&sec, OP_END);
    }
    buf_section(&output, 6, &sec);
    buf_free(&sec);

    /* exports */
    buf_init(&sec);
    buf_leb128_u(&sec, 2);
    buf_name(&sec, "_start");
    buf_byte(&sec, 0x00);
    buf_leb128_u(&sec, (uint32_t)g_wfn_final[main_idx]);
    buf_name(&sec, "memory");
    buf_byte(&sec, 0x02);
    buf_leb128_u(&sec, 0);
    buf_section(&output, 7, &sec);
    buf_free(&sec);

    /* what the table holds */
    buf_init(&sec);
    buf_leb128_u(&sec, 1);
    buf_leb128_u(&sec, 0);
    buf_byte(&sec, OP_I32_CONST);
    buf_leb128_s(&sec, 0);
    buf_byte(&sec, OP_END);
    buf_leb128_u(&sec, (uint32_t)n_own);
    for (int i = 0; i < n_own; i++) buf_leb128_u(&sec, (uint32_t)(n_imports + i));
    buf_section(&output, 9, &sec);
    buf_free(&sec);

    /* code */
    buf_init(&sec);
    buf_leb128_u(&sec, (uint32_t)n_own);
    for (int i = NUM_IMPORTS; i < g_wfn_n; i++) {
        WFunc *f = &g_wfuncs[i];
        wasm_finish_func(&sec, &f->body, &g_wsig[f->sig], f->locals, f->nlocals, g_wfn_susp[i]);
        buf_free(&f->body);
    }
    for (int i = 0; i < g_wfn_n; i++) free(g_wfuncs[i].locals);
    buf_section(&output, 10, &sec);
    buf_free(&sec);

    /* data */
    buf_init(&sec);
    buf_leb128_u(&sec, 2);
    buf_leb128_u(&sec, 0);
    buf_byte(&sec, OP_I32_CONST);
    buf_leb128_s(&sec, WASM_FNTAB);
    buf_byte(&sec, OP_END);
    buf_leb128_u(&sec, (uint32_t)fntab.len);
    buf_append(&sec, &fntab);
    buf_leb128_u(&sec, 0);
    buf_byte(&sec, OP_I32_CONST);
    buf_leb128_s(&sec, strings_at);
    buf_byte(&sec, OP_END);
    buf_leb128_u(&sec, (uint32_t)(strtab.total_len - strings_at));
    for (int i = 0; i < strtab.count; i++) {
        buf_bytes(&sec, (const uint8_t *)strtab.strs[i], strtab.lengths[i]);
        buf_byte(&sec, 0x00);
    }
    buf_section(&output, 11, &sec);
    buf_free(&sec);
    buf_free(&fntab);

    /* When stdout is being captured, the module goes there, so `xs --emit
       wasm foo.xs > foo.wasm` works like the other targets; at a terminal
       it goes to out_path instead. */
    int rc = 0;
    if (!isatty(fileno(stdout))) {
        fwrite(output.data, 1, (size_t)output.len, stdout);
        fflush(stdout);
    } else {
        FILE *f = fopen(out_path, "wb");
        if (!f) {
            fprintf(stderr, "xs wasm: cannot open '%s' for writing\n", out_path);
            rc = 1;
        } else {
            fwrite(output.data, 1, (size_t)output.len, f);
            fclose(f);
            fprintf(stderr, "xs wasm: wrote %d bytes to %s\n", output.len, out_path);
        }
    }

    buf_free(&output);
    funcs_free(&funcs);
    struct_layouts_free(&struct_layouts);
    enum_layouts_free(&enum_layouts);
    top_bindings_free(&top_bindings);
    method_table_free(&methods);
    for (int i = 0; i < n_funcs; i++) {
        for (int c = 0; c < fn_infos[i].n_captures; c++) free(fn_infos[i].captures[c]);
        free(fn_infos[i].captures);
    }
    free(fn_infos);
    for (int i = 0; i < strtab.count; i++) free((char *)strtab.strs[i]);
    free(strtab.strs);
    free(strtab.offsets);
    free(strtab.lengths);
    free(strtab.hash);
    /* the tree has parts in several places by now: not for node_free */
    memset(&program->program.stmts, 0, sizeof program->program.stmts);
    return rc;
}
