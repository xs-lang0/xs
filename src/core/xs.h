/* xs.h: shared types and forward decls */
#ifndef XS_H
#define XS_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <setjmp.h>
#include <math.h>
#include <time.h>

extern int g_no_color;

typedef struct Value    Value;
typedef struct Env      Env;
typedef struct Node     Node;
typedef struct XSArray  XSArray;
typedef struct XSMap    XSMap;
typedef struct XSFunc   XSFunc;
typedef struct XSStruct XSStruct;
typedef struct XSEnum   XSEnum;
typedef struct XSClass  XSClass;
typedef struct XSInst   XSInst;
typedef struct XSRange  XSRange;
typedef struct XSSignal XSSignal;
typedef struct XSActor  XSActor;
typedef struct XSBigInt XSBigInt;
typedef struct Interp   Interp;
#ifdef XSC_ENABLE_VM
typedef struct XSClosure XSClosure;
#endif

typedef enum {
    XS_NULL = 0,
    XS_BOOL,
    XS_INT,
    XS_BIGINT,
    XS_FLOAT,
    XS_STR,
    XS_CHAR,
    XS_ARRAY,
    XS_MAP,
    XS_TUPLE,
    XS_FUNC,
    XS_NATIVE,
    XS_STRUCT_VAL,
    XS_ENUM_VAL,
    XS_CLASS_VAL,
    XS_INST,
    XS_RANGE,
    XS_SIGNAL,
    XS_ACTOR,
    XS_REGEX,
    XS_MODULE,
    XS_OVERLOAD,
    XS_DURATION,
#ifdef XSC_ENABLE_VM
    XS_CLOSURE,
#endif
} ValueTag;

typedef Value* (*NativeFn)(Interp *interp, Value **args, int argc);

/* composite types */
struct XSArray {
    Value  **items;
    int      len;
    int      cap;
    int      refcount;
};

struct XSMap {
    char   **keys;
    Value  **vals;
    int      len;
    int      cap;
    int      refcount;
    /* Insertion-order index list. order[i] is the bucket-position of
       the i-th key that was inserted (and not yet deleted). Iteration
       walks `order[0..len)` instead of the bucket array so users see
       the keys in the order they were added rather than hash order. */
    int     *order;
    /* hash of the key in each occupied bucket, so a probe compares
       hashes before strings and growing doesn't rehash */
    uint32_t *hashes;
    /* keys, vals, hashes and order are one allocation, owned by keys:
       free it with map_free / map_free_storage, never piece by piece */
    /* an instance's methods: the type's method map, looked up when a key
       isn't in this map. Not part of the map otherwise (keys, len,
       iteration and equality don't see it). Owned reference or NULL. */
    Value   *proto;
    /* called as the map is freed, for a map that owns something outside
       the value graph (a generator's VM) */
    void   (*on_free)(XSMap *m);
};

struct XSFunc {
    char    *name;
    Node   **params;
    int      nparams;
    Node    *body;
    Env     *closure;
    Node   **default_vals;
    int     *variadic_flags;
    int      is_generator;
    int      is_async;
    int      is_pure;        /* set from the AST's inferred_pure bit */
    char    *deprecated_msg;
    char   **param_type_names;
    char    *ret_type_name;
    Node   **param_contracts; /* where clause per param, may be NULL */
    XSClass *owner;          /* class whose body this was written in (for super) */
    int      refcount;
};

struct XSStruct {
    char    *type_name;
    XSMap   *fields;
    int      refcount;
};

struct XSEnum {
    char    *type_name;
    char    *variant;
    XSArray *arr_data;
    XSMap   *map_data;
    int      refcount;
};

struct XSClass {
    char    *name;
    XSMap   *fields;
    XSMap   *methods;
    XSMap   *static_methods;
    XSClass **bases;
    int      nbases;
    char   **traits;
    int      ntraits;
    int      refcount;
    int      is_struct;   /* declared with `struct`, not `class` */
};

struct XSInst {
    XSClass *class_;
    XSMap   *fields;
    XSMap   *methods;
    int      refcount;
};

struct XSRange {
    int64_t  start;
    int64_t  end;
    int64_t  step;
    int      inclusive;
    int      refcount;
};

struct XSSignal {
    Value   *value;
    Value  **subscribers;
    int      nsubs;
    int      subcap;
    Value   *compute;      /* derived signal: recompute fn, or NULL */
    int      notifying;    /* re-entrancy guard */
    int      refcount;
};

struct XSActor {
    char    *name;
    XSMap   *state;
    XSFunc  *handle_fn;
    XSMap   *methods;
    Env     *closure;
    int      refcount;
};

/* value */
struct Value {
    ValueTag tag;
    int      refcount;
    union {
        int64_t    i;
        XSBigInt  *bigint;
        double     f;
        char      *s;
        XSArray   *arr;
        XSMap     *map;
        XSFunc    *fn;
        NativeFn   native;
        XSStruct  *st;
        XSEnum    *en;
        XSClass   *cls;
        XSInst    *inst;
        XSRange   *range;
        XSSignal  *signal;
        XSActor   *actor;
        XSArray   *overload;  /* array of XS_FUNC values for overloaded fns */
#ifdef XSC_ENABLE_VM
        XSClosure *cl;
#endif
    };
};

/* Small-int tagging (SMI). Real Value pointers are malloc-aligned so
   bit 0 is always 0. Bit 0 = 1 marks an immediate 63-bit signed int
   with payload in bits 1..63 (arithmetic shift right by 1 recovers
   the int). The helpers below accept any pointer type -- for non-SMI
   pointers (Value, Node, anything malloc'd) the low bit is always 0
   so xs_is_smi is false and the macros behave identically to direct
   field access. This lets VAL_TAG(v) stand in for VAL_TAG(v) even when v
   isn't a Value: for a Node*, xs_is_smi returns false and we fall
   through to (v)->tag, same as before.

   The encoding is only valid when uintptr_t is wide enough to round-trip
   a 63-bit payload losslessly; on 32-bit targets (wasm32, 32-bit Linux)
   the payload would be truncated during the cast and negative ints come
   back as near-INT32_MAX garbage. Disable SMI there and fall back to the
   heap-allocated Value path. */
#define XS_SMI_TAG       0x1
#if UINTPTR_MAX > 0xFFFFFFFFu
#define XS_SMI_MAX  ((int64_t)0x3FFFFFFFFFFFFFFFLL)
#define XS_SMI_MIN  ((int64_t)0xC000000000000000LL)
#else
/* 32-bit target: SMI disabled, keep a never-satisfied fits() range. */
#define XS_SMI_MAX  ((int64_t)-1)
#define XS_SMI_MIN  ((int64_t)0)
#endif

static inline int xs_is_smi(const void *v) {
#if UINTPTR_MAX > 0xFFFFFFFFu
    return ((uintptr_t)v) & XS_SMI_TAG;
#else
    (void)v;
    return 0;
#endif
}
static inline int64_t xs_smi_to_int(const void *v) {
#if UINTPTR_MAX > 0xFFFFFFFFu
    return ((int64_t)(uintptr_t)v) >> 1;
#else
    (void)v;
    return 0;
#endif
}
static inline Value *xs_int_to_smi(int64_t i) {
#if UINTPTR_MAX > 0xFFFFFFFFu
    return (Value *)(uintptr_t)(((uint64_t)i << 1) | XS_SMI_TAG);
#else
    (void)i;
    return NULL;
#endif
}
static inline int xs_fits_smi(int64_t i) {
#if UINTPTR_MAX > 0xFFFFFFFFu
    return i >= XS_SMI_MIN && i <= XS_SMI_MAX;
#else
    (void)i;
    return 0;
#endif
}
#define VAL_TAG(v)     (xs_is_smi(v) ? XS_INT : (v)->tag)
#define VAL_IS_INT(v)  (xs_is_smi(v) || (v)->tag == XS_INT)
#define VAL_INT(v)     (xs_is_smi(v) ? xs_smi_to_int(v) : (v)->i)

/* control-flow signals */
#define CF_RETURN   1
#define CF_BREAK    2
#define CF_CONTINUE 3
#define CF_THROW    4
#define CF_PANIC    5
#define CF_ERROR    6
#define CF_YIELD    7
#define CF_RESUME   8
#define CF_TAIL_CALL 9
/* Multi-shot resume bail-out: arm body finished after one or more
   resumes; the handle expression's value is in cf.value. Propagates
   through call boundaries (call_value does NOT clear it) so the
   delimited continuation unwinds all the way to the handle. */
#define CF_HANDLE_DONE 10

static inline void *xs_malloc(size_t n) {
    void *p = malloc(n);
    if (!p) { fprintf(stderr, "xs: oom\n"); exit(1); }
    return p;
}
static inline void *xs_calloc(size_t n, size_t sz) {
    void *p = calloc(n, sz);
    if (!p) { fprintf(stderr, "xs: oom\n"); exit(1); }
    return p;
}
static inline void *xs_realloc(void *p, size_t n) {
    void *q = realloc(p, n);
    if (!q) { fprintf(stderr, "xs: oom\n"); exit(1); }
    return q;
}
static inline char *xs_strdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s)+1;
    char *d = xs_malloc(n);
    memcpy(d, s, n);
    return d;
}
static inline char *xs_strndup(const char *s, size_t n) {
    char *d = xs_malloc(n+1);
    memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

#ifdef XSC_ENABLE_VM
typedef struct Upvalue Upvalue;
struct XSClosure {
    struct XSProto *proto;
    Upvalue       **upvalues;
    int             refcount;
    /* Global table of the module this closure was defined in. A file
       pulled in with `use` runs on its own globals; its functions,
       methods and struct types have to keep resolving against that file,
       not whoever imported them. NULL means the main program's globals.
       Kept last so the JIT's hardcoded proto/upvalues offsets stay put. */
    XSMap          *globals;
};
#endif /* XSC_ENABLE_VM */

#endif /* XS_H */
