#include "core/xs_compat.h"
#include "core/value.h"
#include "core/utf8.h"
#include "core/xs_bigint.h"
#include "core/ast.h"
#include "core/env.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#ifdef XSC_ENABLE_VM
#include "vm/bytecode.h"
#include "vm/vm.h"
extern void proto_free(struct XSProto *);
#endif

Value *XS_NULL_VAL   = NULL;
Value *XS_TRUE_VAL   = NULL;
Value *XS_FALSE_VAL  = NULL;
Value *XS_DELETED_VAL = NULL;
Value *XS_UNSET_VAL   = NULL;
Value *g_xs_handle_exit = NULL;

/* Thread-local freelist for Value structs. Arithmetic-heavy code
   (fib, loop_sum) allocates millions of short-lived ints; going
   through malloc each time costs 20-40 ns. Keeping a per-thread
   freelist of ~256 recycled Values cuts that to ~3 ns. The list is
   capped so long-running programs don't accumulate memory. */
#define VAL_FREELIST_MAX 256
static __thread Value *g_val_freelist = NULL;
static __thread int    g_val_freelist_len = 0;

static Value *val_alloc(ValueTag tag) {
    Value *v;
    if (g_val_freelist) {
        v = g_val_freelist;
        /* The freed Value's union member slot stashes the next pointer.
           Read it via v->fn (any 8-byte union member works). */
        g_val_freelist = (Value *)v->fn;
        g_val_freelist_len--;
        memset(v, 0, sizeof(Value));
    } else {
        v = xs_malloc(sizeof(Value));
        memset(v, 0, sizeof(Value));
    }
    v->tag = tag;
    v->refcount = 1;
    return v;
}

static void val_free(Value *v) {
    /* Recycle Values whose union member is a plain scalar. XS_INT is
       the obvious case; XS_FLOAT has the same shape (`double f` in the
       union, no heap pointers, no refcounts to other objects), so
       it's safe by the same reasoning. Float-heavy code (mandelbrot,
       n-body) allocates and frees a fresh boxed float per arithmetic
       op; routing those through the freelist removes the malloc/free
       round trip on the hot path. Everything else (strings, arrays,
       maps, closures, ...) frees normally because their union members
       own heap state that needs explicit teardown. */
    ValueTag t = VAL_TAG(v);
    if ((t == XS_INT || t == XS_FLOAT) && g_val_freelist_len < VAL_FREELIST_MAX) {
        v->fn = (XSFunc *)g_val_freelist;
        g_val_freelist = v;
        g_val_freelist_len++;
    } else {
        free(v);
    }
}

void value_init_singletons(void) {
    /* every VM and interpreter calls this; a second set would leak the
       first and break the pointer identity values already hold */
    if (XS_NULL_VAL) return;
    XS_NULL_VAL  = val_alloc(XS_NULL);
    XS_NULL_VAL->refcount = 1000000; /* pinned */
    XS_TRUE_VAL  = val_alloc(XS_BOOL);
    XS_TRUE_VAL->i = 1;
    XS_TRUE_VAL->refcount = 1000000;
    XS_FALSE_VAL = val_alloc(XS_BOOL);
    XS_FALSE_VAL->i = 0;
    XS_FALSE_VAL->refcount = 1000000;
    XS_DELETED_VAL = val_alloc(XS_NULL);
    XS_DELETED_VAL->refcount = 1000000; /* pinned tombstone; identified by pointer only */
    XS_UNSET_VAL = val_alloc(XS_NULL);
    XS_UNSET_VAL->refcount = 1000000;
    g_xs_handle_exit = val_alloc(XS_NULL);
    g_xs_handle_exit->refcount = 1000000;
}

/* Release the pinned singletons and drain the int-value freelist.
   Called at process shutdown so leak checkers don't flag intentionally
   long-lived values. */
void value_free_singletons(void) {
    if (XS_NULL_VAL)     { free(XS_NULL_VAL);     XS_NULL_VAL     = NULL; }
    if (XS_TRUE_VAL)     { free(XS_TRUE_VAL);     XS_TRUE_VAL     = NULL; }
    if (XS_FALSE_VAL)    { free(XS_FALSE_VAL);    XS_FALSE_VAL    = NULL; }
    if (XS_DELETED_VAL)  { free(XS_DELETED_VAL);  XS_DELETED_VAL  = NULL; }
    if (XS_UNSET_VAL)    { free(XS_UNSET_VAL);    XS_UNSET_VAL    = NULL; }
    if (g_xs_handle_exit) { free(g_xs_handle_exit); g_xs_handle_exit = NULL; }
    while (g_val_freelist) {
        Value *next = (Value *)g_val_freelist->fn;
        free(g_val_freelist);
        g_val_freelist = next;
    }
    g_val_freelist_len = 0;
}

Value *xs_null(void) { return value_incref(XS_NULL_VAL); }
Value *xs_bool(int b) { return value_incref(b ? XS_TRUE_VAL : XS_FALSE_VAL); }

Value *(xs_int)(int64_t i) {
    return xs_int_inl(i);
}

Value *xs_int_boxed(int64_t i) {
    Value *v = val_alloc(XS_INT);
    v->i = i;
    return v;
}

Value *xs_float(double f) {
    Value *v = val_alloc(XS_FLOAT);
    v->f = f;
    return v;
}

Value *xs_duration(int64_t ns) {
    Value *v = val_alloc(XS_DURATION);
    v->i = ns;
    return v;
}

Value *xs_str(const char *s) {
    Value *v = val_alloc(XS_STR);
    v->s = xs_strdup(s ? s : "");
    return v;
}

Value *xs_str_take(char *buf) {
    Value *v = val_alloc(XS_STR);
    v->s = buf;
    return v;
}

/* a + b as a new string, one allocation and one copy. Non-strings are
   formatted the way str() would. */
Value *xs_str_cat(Value *a, Value *b) {
    char *af = NULL, *bf = NULL;
    const char *as = VAL_TAG(a) == XS_STR && a->s ? a->s : (af = value_str(a));
    const char *bs = VAL_TAG(b) == XS_STR && b->s ? b->s : (bf = value_str(b));
    size_t la = strlen(as), lb = strlen(bs);
    char *buf = xs_malloc(la + lb + 1);
    memcpy(buf, as, la);
    memcpy(buf + la, bs, lb + 1);
    free(af); free(bf);
    Value *v = val_alloc(XS_STR);
    v->s = buf;
    return v;
}

Value *xs_str_n(const char *s, size_t n) {
    Value *v = val_alloc(XS_STR);
    v->s = xs_strndup(s, n);
    return v;
}

Value *xs_char(char c) {
    Value *v = val_alloc(XS_CHAR);
    char buf[2] = {c, 0};
    v->s = xs_strdup(buf);
    return v;
}

Value *xs_array_new(void) {
    Value *v = val_alloc(XS_ARRAY);
    v->arr = array_new();
    return v;
}

Value *xs_tuple_new(void) {
    Value *v = val_alloc(XS_TUPLE);
    v->arr = array_new();
    return v;
}

Value *xs_map_new(void) {
    Value *v = val_alloc(XS_MAP);
    v->map = map_new();
    return v;
}

/* a new value for a function something else also holds */
Value *xs_func_new(XSFunc *fn) {
    Value *v = val_alloc(XS_FUNC);
    v->fn = fn;
    fn->refcount++;
    return v;
}

/* a value for a function just made: it takes the maker's reference */
Value *xs_func_take(XSFunc *fn) {
    Value *v = val_alloc(XS_FUNC);
    v->fn = fn;
    return v;
}

Value *xs_native(NativeFn fn) {
    Value *v = val_alloc(XS_NATIVE);
    v->native = fn;
    return v;
}

Value *xs_range(int64_t start, int64_t end, int inclusive) {
    return xs_range_step(start, end, inclusive, 1);
}

Value *xs_range_step(int64_t start, int64_t end, int inclusive, int64_t step) {
    Value *v = val_alloc(XS_RANGE);
    XSRange *r = xs_malloc(sizeof *r);
    r->start = start;
    r->end = end;
    r->step = step ? step : 1;
    r->inclusive = inclusive;
    r->refcount = 1;
    v->range = r;
    return v;
}

Value *xs_module(XSMap *m) {
    Value *v = val_alloc(XS_MODULE);
    v->map = m;
    m->refcount++;
    return v;
}

Value *xs_overload_new(void) {
    Value *v = val_alloc(XS_OVERLOAD);
    v->overload = array_new();
    return v;
}

Value *xs_regex(const char *pattern) {
    Value *v = val_alloc(XS_REGEX);
    v->s = xs_strdup(pattern ? pattern : "");
    return v;
}

// refcount
Value *(value_incref)(Value *v) {
    return value_incref_inl(v);
}

static void class_release(XSClass *c) {
    if (!c || --c->refcount > 0) return;
    free(c->name);
    if (c->fields)         map_free(c->fields);
    if (c->methods)        map_free(c->methods);
    if (c->static_methods) map_free(c->static_methods);
    free(c->bases); /* base pointers only, not the classes themselves */
    for (int ti = 0; ti < c->ntraits; ti++) free(c->traits[ti]);
    free(c->traits);
    free(c);
}

static void free_value(Value *v) {
    if (!v) return;
    switch (VAL_TAG(v)) {
        case XS_STR:
        case XS_CHAR:
        case XS_REGEX:
            free(v->s);
            break;
        case XS_ARRAY:
        case XS_TUPLE:
            if (v->arr) array_free(v->arr);
            break;
        case XS_MAP:
        case XS_MODULE:
            if (v->map) map_free(v->map);
            break;
        case XS_FUNC:
            if (v->fn) {
                v->fn->refcount--;
                if (v->fn->refcount <= 0) func_free(v->fn);
            }
            break;
        case XS_RANGE:
            if (v->range) {
                v->range->refcount--;
                if (v->range->refcount <= 0) free(v->range);
            }
            break;
        case XS_BIGINT:
            if (v->bigint) {
                v->bigint->refcount--;
                if (v->bigint->refcount <= 0) bigint_free(v->bigint);
            }
            break;
        case XS_SIGNAL:
            if (v->signal) {
                v->signal->refcount--;
                if (v->signal->refcount <= 0) {
                    value_decref(v->signal->value);
                    for (int si = 0; si < v->signal->nsubs; si++)
                        value_decref(v->signal->subscribers[si]);
                    free(v->signal->subscribers);
                    if (v->signal->compute) value_decref(v->signal->compute);
                    free(v->signal);
                }
            }
            break;
        case XS_STRUCT_VAL:
            if (v->st) {
                v->st->refcount--;
                if (v->st->refcount <= 0) {
                    free(v->st->type_name);
                    if (v->st->fields) map_free(v->st->fields);
                    free(v->st);
                }
            }
            break;
        case XS_ENUM_VAL:
            if (v->en) {
                v->en->refcount--;
                if (v->en->refcount <= 0) {
                    free(v->en->type_name);
                    free(v->en->variant);
                    if (v->en->arr_data) array_free(v->en->arr_data);
                    if (v->en->map_data) map_free(v->en->map_data);
                    free(v->en);
                }
            }
            break;
        case XS_CLASS_VAL:
            class_release(v->cls);
            break;
        case XS_INST:
            if (v->inst) {
                v->inst->refcount--;
                if (v->inst->refcount <= 0) {
                    if (v->inst->fields)  map_free(v->inst->fields);
                    if (v->inst->methods) map_free(v->inst->methods);
                    /* every instance holds its class */
                    class_release(v->inst->class_);
                    free(v->inst);
                }
            }
            break;
        case XS_OVERLOAD:
            if (v->overload) array_free(v->overload);
            break;
        case XS_ACTOR:
            if (v->actor) {
                v->actor->refcount--;
                if (v->actor->refcount <= 0) {
                    free(v->actor->name);
                    if (v->actor->state)     map_free(v->actor->state);
                    if (v->actor->handle_fn) {
                        v->actor->handle_fn->refcount--;
                        if (v->actor->handle_fn->refcount <= 0)
                            func_free(v->actor->handle_fn);
                    }
                    if (v->actor->methods) map_free(v->actor->methods);
                    if (v->actor->closure) env_decref(v->actor->closure);
                    free(v->actor);
                }
            }
            break;
#ifdef XSC_ENABLE_VM
        case XS_CLOSURE:
            if (v->cl) {
                v->cl->refcount--;
                if (v->cl->refcount <= 0) {
                    /* the upvalue count lives on the proto, so drop the
                       proto after them: this may be its last reference */
                    for (int i = 0; i < v->cl->proto->n_upvalues; i++) {
                        Upvalue *uv = v->cl->upvalues[i];
                        uv->refcount--;
                        if (uv->refcount <= 0) {
                            if (!uv->is_open && uv->closed_val)
                                value_decref(uv->closed_val);
                            free(uv);
                        }
                    }
                    free(v->cl->upvalues);
                    proto_free((struct XSProto *)v->cl->proto);
                    free(v->cl);
                }
            }
            break;
#endif
        default: break;
    }
    val_free(v);
}

void (value_decref)(Value *v) {
    value_decref_inl(v);
}

void value_free_slow(Value *v) {
    free_value(v);
}

/* Tag-level "is this thing callable" predicate. Centralises the set of
   tags that natives accept as a callback so backend differences don't
   leak: --interp produces XS_OVERLOAD for `fn h(){}`, --vm produces
   XS_CLOSURE, and both backends still hand around XS_FUNC anonymous
   lambdas plus stdlib XS_NATIVE entries. A function under @memoize and
   the like is a map the call paths know how to run. */
int value_is_callable(Value *v) {
    if (!v) return 0;
    ValueTag t = VAL_TAG(v);
    if (t == XS_MAP) return v->map && map_get_lit(v->map, "_wrap_kind") != NULL;
    return t == XS_FUNC || t == XS_NATIVE || t == XS_OVERLOAD
#ifdef XSC_ENABLE_VM
        || t == XS_CLOSURE
#endif
        ;
}

int value_truthy(Value *v) {
    if (!v) return 0;
    switch (VAL_TAG(v)) {
        case XS_NULL:   return 0;
        case XS_BOOL:   return (int)VAL_INT(v);
        case XS_INT:    return VAL_INT(v) != 0;
        case XS_BIGINT: return !bigint_is_zero(v->bigint);
        case XS_FLOAT:  return v->f != 0.0;
        case XS_DURATION: return v->i != 0;
        case XS_STR:    return v->s && v->s[0] != '\0';
        case XS_CHAR:   return v->s && v->s[0] != '\0';
        case XS_ARRAY:
        case XS_TUPLE:  return v->arr && v->arr->len > 0;
        case XS_MAP:    return v->map && v->map->len > 0;
        default:        return 1;
    }
}

/* Format an int64 nanosecond duration in a compact, readable form.
   Sub-second values render in the largest unit that fits cleanly
   (Nns, X.Yus, X.Yms). One second and over compose `[Nd][Hh][Mm][Ss]`,
   omitting zero segments and trimming trailing zeros from the seconds
   fraction so e.g. 1500ms prints as "1.5s" rather than "1.500s". */
static char *duration_repr(int64_t ns) {
    if (ns == 0) return xs_strdup("0s");
    int neg = ns < 0;
    int64_t a = neg ? -ns : ns;
    char buf[128];
    int pos = 0;
    if (neg) buf[pos++] = '-';

    if (a < 1000LL) {
        snprintf(buf + pos, sizeof(buf) - pos, "%lldns", (long long)a);
        return xs_strdup(buf);
    }
    if (a < 1000000LL) {
        int64_t us = a / 1000, rem = a % 1000;
        if (rem == 0) snprintf(buf + pos, sizeof(buf) - pos, "%lldus", (long long)us);
        else {
            char tmp[32];
            snprintf(tmp, sizeof(tmp), "%lld.%03lld", (long long)us, (long long)rem);
            int len = (int)strlen(tmp);
            while (len > 0 && tmp[len-1] == '0') tmp[--len] = '\0';
            if (len > 0 && tmp[len-1] == '.') tmp[--len] = '\0';
            snprintf(buf + pos, sizeof(buf) - pos, "%sus", tmp);
        }
        return xs_strdup(buf);
    }
    if (a < 1000000000LL) {
        int64_t ms = a / 1000000, rem = a % 1000000;
        if (rem == 0) snprintf(buf + pos, sizeof(buf) - pos, "%lldms", (long long)ms);
        else {
            char tmp[64];
            snprintf(tmp, sizeof(tmp), "%lld.%06lld", (long long)ms, (long long)rem);
            int len = (int)strlen(tmp);
            while (len > 0 && tmp[len-1] == '0') tmp[--len] = '\0';
            if (len > 0 && tmp[len-1] == '.') tmp[--len] = '\0';
            snprintf(buf + pos, sizeof(buf) - pos, "%sms", tmp);
        }
        return xs_strdup(buf);
    }

    const int64_t SEC = 1000000000LL;
    const int64_t MIN = 60LL * SEC;
    const int64_t HOUR = 60LL * MIN;
    const int64_t DAY = 24LL * HOUR;

    int64_t days = a / DAY;             a %= DAY;
    int64_t hours = a / HOUR;           a %= HOUR;
    int64_t mins = a / MIN;             a %= MIN;
    int64_t secs = a / SEC;             int64_t sub = a % SEC;

    if (days) pos += snprintf(buf + pos, sizeof(buf) - pos, "%lldd", (long long)days);
    if (hours) pos += snprintf(buf + pos, sizeof(buf) - pos, "%lldh", (long long)hours);
    if (mins) pos += snprintf(buf + pos, sizeof(buf) - pos, "%lldm", (long long)mins);
    if (secs || sub) {
        if (sub == 0) {
            snprintf(buf + pos, sizeof(buf) - pos, "%llds", (long long)secs);
        } else {
            char tmp[64];
            snprintf(tmp, sizeof(tmp), "%lld.%09lld", (long long)secs, (long long)sub);
            int len = (int)strlen(tmp);
            while (len > 0 && tmp[len-1] == '0') tmp[--len] = '\0';
            if (len > 0 && tmp[len-1] == '.') tmp[--len] = '\0';
            snprintf(buf + pos, sizeof(buf) - pos, "%ss", tmp);
        }
    }
    return xs_strdup(buf);
}

/* repr */
/* Recursion guard for value_repr -- a class hierarchy where the
   instance map's __bases / methods refer back into the type hierarchy
   used to drive value_repr into unbounded recursion and segfault.
   Bound the depth and emit "..." past the cap. 64 is far below any
   realistic nesting and well under typical stack budgets. */
static __thread int g_repr_depth = 0;
static char *value_repr_inner(Value *v);

char *value_repr(Value *v) {
    if (g_repr_depth > 64) return xs_strdup("...");
    g_repr_depth++;
    char *r = value_repr_inner(v);
    g_repr_depth--;
    return r;
}

static char *value_repr_inner(Value *v) {
    if (!v) return xs_strdup("null");
    char buf[64];
    switch (VAL_TAG(v)) {
        case XS_NULL:  return xs_strdup("null");
        case XS_BOOL:  return xs_strdup(VAL_INT(v) ? "true" : "false");
        case XS_INT:
            snprintf(buf, sizeof(buf), "%lld", (long long)VAL_INT(v));
            return xs_strdup(buf);
        case XS_BIGINT: {
            char *s = bigint_to_str(v->bigint, 10);
            return s;  /* already heap-allocated */
        }
        case XS_DURATION: return duration_repr(v->i);
        case XS_FLOAT: {
            double f = v->f;
            if (f != f) return xs_strdup("NaN");
            if (f > 0 && f / f != f / f) return xs_strdup("Infinity");
            if (f < 0 && f / f != f / f) return xs_strdup("-Infinity");
            /* Find the shortest round-tripping representation. Prefer
               fixed-point when magnitude is in a friendly range so
               1000000.0 stays "1000000.0" instead of "1e+06"; only
               fall back to scientific for very large or very small. */
            double absf = f < 0 ? -f : f;
            int use_fixed = (absf == 0.0) || (absf >= 1e-4 && absf < 1e21);
            char short_buf[64];
            int found = 0;
            if (use_fixed) {
                for (int prec = 0; prec <= 17; prec++) {
                    snprintf(short_buf, sizeof(short_buf), "%.*f", prec, f);
                    double parsed = strtod(short_buf, NULL);
                    if (parsed == f) { found = 1; break; }
                }
            }
            if (!found) {
                for (int prec = 1; prec <= 17; prec++) {
                    snprintf(short_buf, sizeof(short_buf), "%.*g", prec, f);
                    double parsed = strtod(short_buf, NULL);
                    if (parsed == f) { found = 1; break; }
                }
            }
            if (!found) snprintf(short_buf, sizeof(short_buf), "%.17g", f);
            int has_dot = 0;
            for (size_t i = 0; short_buf[i]; i++) {
                if (short_buf[i] == '.' || short_buf[i] == 'e' || short_buf[i] == 'E') {
                    has_dot = 1; break;
                }
            }
            if (!has_dot) {
                size_t len = strlen(short_buf);
                if (len + 2 < sizeof(short_buf)) {
                    short_buf[len] = '.'; short_buf[len+1] = '0'; short_buf[len+2] = '\0';
                }
            }
            strncpy(buf, short_buf, sizeof(buf) - 1);
            buf[sizeof(buf) - 1] = '\0';
            return xs_strdup(buf);
        }
        case XS_STR:   return xs_strdup(v->s ? v->s : "");
        case XS_CHAR:  return xs_strdup(v->s ? v->s : "");
        case XS_REGEX: {
            size_t plen = v->s ? strlen(v->s) : 0;
            char *buf = xs_malloc(plen + 3);
            buf[0] = '/';
            if (v->s) memcpy(buf + 1, v->s, plen);
            buf[plen + 1] = '/';
            buf[plen + 2] = '\0';
            return buf;
        }
        case XS_ARRAY:
        case XS_TUPLE: {
            size_t sz = 64;
            char *out = xs_malloc(sz);
            size_t pos = 0;
            out[pos++] = (VAL_TAG(v) == XS_TUPLE) ? '(' : '[';
            if (v->arr) {
                for (int i = 0; i < v->arr->len; i++) {
                    char *item = value_repr(v->arr->items[i]);
                    size_t ilen = strlen(item);
                    while (pos + ilen + 4 >= sz) { sz *= 2; out = xs_realloc(out, sz); }
                    if (i > 0) { out[pos++] = ','; out[pos++] = ' '; }
                    memcpy(out+pos, item, ilen); pos += ilen;
                    free(item);
                }
            }
            while (pos + 2 >= sz) { sz *= 2; out = xs_realloc(out, sz); }
            out[pos++] = (VAL_TAG(v) == XS_TUPLE) ? ')' : ']';
            out[pos] = '\0';
            return out;
        }
        case XS_MAP: {
            /* enum-like map: has _tag and __type */
            if (v->map) {
                Value *tag_v = map_get(v->map, "_tag");
                Value *type_v = map_get(v->map, "__type");
                if (tag_v && VAL_TAG(tag_v) == XS_STR && type_v && VAL_TAG(type_v) == XS_STR) {
                    Value *val_v = map_get(v->map, "_val");
                    if (val_v && VAL_TAG(val_v) != XS_NULL) {
                        /* multi-arg variants are stored as a tuple in _val
                         * by the VM compiler. Unwrap the tuple so the
                         * stringified form matches the interp's output
                         * (`Shape::Rect(3, 4)` instead of the wrapped
                         * `Shape::Rect((3, 4))`). single-arg variants
                         * keep their value as-is. */
                        if (VAL_TAG(val_v) == XS_TUPLE && val_v->arr) {
                            size_t n = strlen(type_v->s) + 2 + strlen(tag_v->s) + 4;
                            char **parts = xs_calloc(val_v->arr->len, sizeof(char*));
                            for (int ti = 0; ti < val_v->arr->len; ti++) {
                                parts[ti] = value_repr(val_v->arr->items[ti]);
                                n += strlen(parts[ti]) + 2;
                            }
                            char *out = xs_malloc(n);
                            int pos = snprintf(out, n, "%s::%s(", type_v->s, tag_v->s);
                            for (int ti = 0; ti < val_v->arr->len; ti++) {
                                if (ti > 0) { out[pos++] = ','; out[pos++] = ' '; }
                                pos += snprintf(out + pos, n - pos, "%s", parts[ti]);
                                free(parts[ti]);
                            }
                            free(parts);
                            out[pos++] = ')'; out[pos] = '\0';
                            return out;
                        }
                        char *vs = value_repr(val_v);
                        size_t n = strlen(type_v->s) + 2 + strlen(tag_v->s) + 1 + strlen(vs) + 2;
                        char *out = xs_malloc(n);
                        snprintf(out, n, "%s::%s(%s)", type_v->s, tag_v->s, vs);
                        free(vs);
                        return out;
                    }
                    size_t n = strlen(type_v->s) + 2 + strlen(tag_v->s) + 1;
                    char *out = xs_malloc(n);
                    snprintf(out, n, "%s::%s", type_v->s, tag_v->s);
                    return out;
                }
            }
            /* Type values (the VM keeps them as maps): an enum's variant
               map carries __enum; struct and class types carry __fields
               and __methods, and only classes have __bases. */
            if (v->map) {
                Value *en = map_get(v->map, "__enum");
                if (en && VAL_TAG(en) == XS_STR) {
                    snprintf(buf, sizeof(buf), "<enum %s>", en->s);
                    return xs_strdup(buf);
                }
                if (map_get(v->map, "__fields") && map_get(v->map, "__methods")) {
                    Value *cn = map_get(v->map, "__name");
                    Value *sn = map_get(v->map, "__type");
                    if (cn && VAL_TAG(cn) == XS_STR && map_get(v->map, "__bases")) {
                        snprintf(buf, sizeof(buf), "<class %s>", cn->s);
                        return xs_strdup(buf);
                    }
                    if (!sn || VAL_TAG(sn) != XS_STR) sn = cn;
                    if (sn && VAL_TAG(sn) == XS_STR) {
                        snprintf(buf, sizeof(buf), "<struct %s>", sn->s);
                        return xs_strdup(buf);
                    }
                }
            }
            /* Class/struct instances are XS_MAP tagged with __type. Print
               them as `Foo { x: 1 }` and skip the implementation-detail
               keys (__type, __bases, super). Without this the repr
               leaked the inheritance graph and triggered cycles. */
            int is_inst = 0;
            const char *inst_name = NULL;
            if (v->map) {
                Value *type_v = map_get(v->map, "__type");
                if (type_v && VAL_TAG(type_v) == XS_STR && type_v->s && type_v->s[0]) {
                    is_inst = 1;
                    inst_name = type_v->s;
                }
            }
            size_t sz = 64;
            char *out = xs_malloc(sz);
            size_t pos = 0;
            if (is_inst) {
                size_t nl = strlen(inst_name);
                while (pos + nl + 4 >= sz) { sz *= 2; out = xs_realloc(out, sz); }
                memcpy(out + pos, inst_name, nl); pos += nl;
                out[pos++] = ' '; out[pos++] = '{';
            } else {
                out[pos++] = '{';
            }
            if (v->map) {
                int first = 1;
                /* Walk in insertion order so str/repr matches what
                   keys()/values()/iteration produce. */
                for (int oi = 0; oi < v->map->len; oi++) {
                    int i = v->map->order[oi];
                    if (i < 0 || i >= v->map->cap || !v->map->keys[i]) continue;
                    if (is_inst) {
                        const char *k = v->map->keys[i];
                        if (strcmp(k, "__type") == 0 || strcmp(k, "__bases") == 0 ||
                            strcmp(k, "__name") == 0 || strcmp(k, "super") == 0) continue;
                        /* Skip method values: they're stored on the
                           instance map alongside fields but are
                           implementation detail in repr. */
                        Value *mv = v->map->vals[i];
                        if (mv && (VAL_TAG(mv) == XS_CLOSURE ||
                                   VAL_TAG(mv) == XS_FUNC ||
                                   VAL_TAG(mv) == XS_NATIVE)) continue;
                    }
                    char *val_s = value_repr(v->map->vals[i]);
                    size_t needed = strlen(v->map->keys[i]) + strlen(val_s) + 8;
                    while (pos + needed >= sz) { sz *= 2; out = xs_realloc(out, sz); }
                    if (!first) { out[pos++] = ','; out[pos++] = ' '; }
                    else if (is_inst) { out[pos++] = ' '; }
                    first = 0;
                    size_t kl = strlen(v->map->keys[i]);
                    memcpy(out+pos, v->map->keys[i], kl); pos += kl;
                    out[pos++] = ':'; out[pos++] = ' ';
                    size_t vl = strlen(val_s);
                    memcpy(out+pos, val_s, vl); pos += vl;
                    free(val_s);
                }
                if (is_inst && !first) {
                    while (pos + 2 >= sz) { sz *= 2; out = xs_realloc(out, sz); }
                    out[pos++] = ' ';
                }
            }
            while (pos + 2 >= sz) { sz *= 2; out = xs_realloc(out, sz); }
            out[pos++] = '}';
            out[pos] = '\0';
            return out;
        }
        case XS_FUNC:
            snprintf(buf, sizeof(buf), "<fn %s>", v->fn && v->fn->name ? v->fn->name : "<anonymous>");
            return xs_strdup(buf);
        case XS_NATIVE:
            return xs_strdup("<native fn>");
        case XS_RANGE: {
            if (v->range)
                snprintf(buf, sizeof(buf), "%lld%s%lld",
                    (long long)v->range->start,
                    v->range->inclusive ? "..=" : "..",
                    (long long)v->range->end);
            else snprintf(buf, sizeof(buf), "0..0");
            return xs_strdup(buf);
        }
        case XS_SIGNAL: {
            char *inner = v->signal ? value_repr(v->signal->value) : xs_strdup("null");
            size_t slen = strlen(inner) + 16;
            char *out = xs_malloc(slen);
            snprintf(out, slen, "Signal(%s)", inner);
            free(inner);
            return out;
        }
        case XS_STRUCT_VAL:
            if (v->st) {
                char *fields_s = value_repr(&(Value){.tag=XS_MAP, .map=v->st->fields});
                size_t len = strlen(v->st->type_name) + strlen(fields_s) + 4;
                char *out = xs_malloc(len);
                snprintf(out, len, "%s %s", v->st->type_name, fields_s);
                free(fields_s);
                return out;
            }
            return xs_strdup("<struct>");
        case XS_ENUM_VAL:
            if (v->en) {
                /* If type_name == variant (e.g. Ok/Err/Some), omit the type prefix */
                int bare = (strcmp(v->en->type_name, v->en->variant) == 0);
                if (v->en->arr_data && v->en->arr_data->len > 0) {
                    size_t prefix_len = bare ? strlen(v->en->variant)
                                             : strlen(v->en->type_name) + 2 + strlen(v->en->variant);
                    size_t needed = prefix_len + 8;
                    for (int ei = 0; ei < v->en->arr_data->len; ei++) {
                        char *ds = value_repr(v->en->arr_data->items[ei]);
                        needed += strlen(ds) + 2;
                        free(ds);
                    }
                    char *out = xs_malloc(needed);
                    int pos;
                    if (bare) pos = sprintf(out, "%s(", v->en->variant);
                    else      pos = sprintf(out, "%s::%s(", v->en->type_name, v->en->variant);
                    for (int ei = 0; ei < v->en->arr_data->len; ei++) {
                        if (ei > 0) { out[pos++] = ','; out[pos++] = ' '; }
                        char *ds = value_repr(v->en->arr_data->items[ei]);
                        pos += sprintf(out + pos, "%s", ds);
                        free(ds);
                    }
                    out[pos++] = ')'; out[pos] = '\0';
                    return out;
                } else {
                    if (bare) snprintf(buf, sizeof(buf), "%s", v->en->variant);
                    else      snprintf(buf, sizeof(buf), "%s::%s", v->en->type_name, v->en->variant);
                }
                return xs_strdup(buf);
            }
            return xs_strdup("<enum>");
        case XS_CLASS_VAL:
            snprintf(buf, sizeof(buf), "<%s %s>", v->cls && v->cls->is_struct ? "struct" : "class",
                     v->cls ? v->cls->name : "?");
            return xs_strdup(buf);
        case XS_INST:
            if (v->inst && v->inst->class_ && v->inst->fields) {
                const char *cname = v->inst->class_->name;
                int nk = 0;
                char **ks = map_keys(v->inst->fields, &nk);
                size_t needed = strlen(cname) + 8;
                char **reprs = xs_malloc(sizeof(char*) * (nk > 0 ? nk : 1));
                for (int fi = 0; fi < nk; fi++) {
                    reprs[fi] = value_repr(map_get(v->inst->fields, ks[fi]));
                    needed += strlen(ks[fi]) + strlen(reprs[fi]) + 6;
                }
                char *out = xs_malloc(needed);
                int pos = sprintf(out, "%s { ", cname);
                for (int fi = 0; fi < nk; fi++) {
                    if (fi > 0) { pos += sprintf(out + pos, ", "); }
                    pos += sprintf(out + pos, "%s: %s", ks[fi], reprs[fi]);
                    free(reprs[fi]);
                    free(ks[fi]);
                }
                free(reprs);
                free(ks);
                pos += sprintf(out + pos, " }");
                return out;
            }
            snprintf(buf, sizeof(buf), "<instance of %s>",
                v->inst && v->inst->class_ ? v->inst->class_->name : "?");
            return xs_strdup(buf);
        case XS_ACTOR:
            snprintf(buf, sizeof(buf), "<actor %s>", v->actor ? v->actor->name : "?");
            return xs_strdup(buf);
        case XS_MODULE: {
            /* an enum type is a module of its variants */
            Value *en = v->map ? map_get(v->map, "__enum") : NULL;
            if (en && VAL_TAG(en) == XS_STR) {
                snprintf(buf, sizeof(buf), "<enum %s>", en->s);
                return xs_strdup(buf);
            }
            return xs_strdup("<module>");
        }
        case XS_OVERLOAD: {
            if (v->overload && v->overload->len > 0 &&
                VAL_TAG(v->overload->items[0]) == XS_FUNC &&
                v->overload->items[0]->fn->name) {
                snprintf(buf, sizeof(buf), "<overloaded fn %s (%d variants)>",
                    v->overload->items[0]->fn->name, v->overload->len);
            } else {
                snprintf(buf, sizeof(buf), "<overloaded fn (%d variants)>",
                    v->overload ? v->overload->len : 0);
            }
            return xs_strdup(buf);
        }
#ifdef XSC_ENABLE_VM
        case XS_CLOSURE: return xs_strdup("<closure>");
#endif
        default:
            return xs_strdup("<value>");
    }
}

char *value_str(Value *v) { return value_repr(v); }

/* equality */
int value_equal(Value *a, Value *b) {
    if (!a || !b) return a == b;
    /* Identity shortcut must come *after* the NaN check: IEEE 754 says
       NaN compares unequal to itself, including to the very same
       Value. */
    if (VAL_TAG(a) == XS_FLOAT && VAL_TAG(b) == XS_FLOAT) return a->f == b->f;
    if (a == b) return 1;
    if (VAL_TAG(a) == XS_NULL && VAL_TAG(b) == XS_NULL) return 1;
    if (VAL_TAG(a) == XS_BOOL && VAL_TAG(b) == XS_BOOL) return VAL_INT(a) == VAL_INT(b);
    if (VAL_TAG(a) == XS_INT  && VAL_TAG(b) == XS_INT)  return VAL_INT(a) == VAL_INT(b);
    if (VAL_TAG(a) == XS_DURATION && VAL_TAG(b) == XS_DURATION) return a->i == b->i;
    if (VAL_TAG(a) == XS_FLOAT && VAL_TAG(b) == XS_FLOAT) return a->f == b->f;
    if (VAL_TAG(a) == XS_INT  && VAL_TAG(b) == XS_FLOAT) return (double)VAL_INT(a) == b->f;
    if (VAL_TAG(a) == XS_FLOAT && VAL_TAG(b) == XS_INT)  return a->f == (double)VAL_INT(b);
    if (VAL_TAG(a) == XS_BIGINT && VAL_TAG(b) == XS_BIGINT) return bigint_cmp(a->bigint, b->bigint) == 0;
    if (VAL_TAG(a) == XS_BIGINT && VAL_TAG(b) == XS_INT)    return bigint_cmp_i64(a->bigint, VAL_INT(b)) == 0;
    if (VAL_TAG(a) == XS_INT    && VAL_TAG(b) == XS_BIGINT)  return bigint_cmp_i64(b->bigint, VAL_INT(a)) == 0;
    if (VAL_TAG(a) == XS_BIGINT && VAL_TAG(b) == XS_FLOAT)  return bigint_to_double(a->bigint) == b->f;
    if (VAL_TAG(a) == XS_FLOAT  && VAL_TAG(b) == XS_BIGINT) return a->f == bigint_to_double(b->bigint);
    if ((VAL_TAG(a) == XS_STR || VAL_TAG(a) == XS_CHAR) &&
        (VAL_TAG(b) == XS_STR || VAL_TAG(b) == XS_CHAR))
        return strcmp(a->s, b->s) == 0;
    /* structural equality for collections */
    if ((VAL_TAG(a) == XS_ARRAY || VAL_TAG(a) == XS_TUPLE) &&
        (VAL_TAG(b) == XS_ARRAY || VAL_TAG(b) == XS_TUPLE) &&
        VAL_TAG(a) == VAL_TAG(b)) {
        if (a->arr->len != b->arr->len) return 0;
        for (int i = 0; i < a->arr->len; i++) {
            if (!value_equal(a->arr->items[i], b->arr->items[i])) return 0;
        }
        return 1;
    }
    if (VAL_TAG(a) == XS_ENUM_VAL && VAL_TAG(b) == XS_ENUM_VAL) {
        if (strcmp(a->en->type_name, b->en->type_name) != 0) return 0;
        if (strcmp(a->en->variant,   b->en->variant)   != 0) return 0;
        if (a->en->arr_data && b->en->arr_data) {
            if (a->en->arr_data->len != b->en->arr_data->len) return 0;
            for (int i = 0; i < a->en->arr_data->len; i++) {
                if (!value_equal(a->en->arr_data->items[i],
                                 b->en->arr_data->items[i])) return 0;
            }
            return 1;
        }
        if (!a->en->arr_data && !b->en->arr_data &&
            !a->en->map_data && !b->en->map_data) return 1;
        return 0;
    }
    if (VAL_TAG(a) == XS_INST && VAL_TAG(b) == XS_INST) {
        if (a->inst->class_ != b->inst->class_) return 0;
        if (!a->inst->fields || !b->inst->fields) return a->inst->fields == b->inst->fields;
        int nk = 0; char **ks = map_keys(a->inst->fields, &nk);
        int eq = 1;
        for (int j = 0; j < nk; j++) {
            Value *av = map_get(a->inst->fields, ks[j]);
            Value *bv = map_get(b->inst->fields, ks[j]);
            if (!bv || !value_equal(av, bv)) eq = 0;
            free(ks[j]);
        }
        free(ks);
        return eq;
    }
    if (VAL_TAG(a) == XS_STRUCT_VAL && VAL_TAG(b) == XS_STRUCT_VAL) {
        if (strcmp(a->st->type_name, b->st->type_name) != 0) return 0;
        if (!a->st->fields || !b->st->fields) return a->st->fields == b->st->fields;
        if (a->st->fields->len != b->st->fields->len) return 0;
        for (int i = 0; i < a->st->fields->cap; i++) {
            if (!a->st->fields->keys[i]) continue;
            Value *bv = map_get(b->st->fields, a->st->fields->keys[i]);
            if (!value_equal(a->st->fields->vals[i], bv)) return 0;
        }
        return 1;
    }
    /* Structural map equality: same key set, same value at every key. */
    if (VAL_TAG(a) == XS_MAP && VAL_TAG(b) == XS_MAP) {
        if (!a->map || !b->map) return a->map == b->map;
        if (a->map->len != b->map->len) return 0;
        for (int i = 0; i < a->map->cap; i++) {
            if (!a->map->keys[i]) continue;
            Value *bv = map_get(b->map, a->map->keys[i]);
            if (!bv || !value_equal(a->map->vals[i], bv)) return 0;
        }
        return 1;
    }
    return 0;
}

int value_cmp(Value *a, Value *b) {
    if (!a || !b) return 0;
    if (VAL_TAG(a) == XS_INT && VAL_TAG(b) == XS_INT) {
        if (VAL_INT(a) < VAL_INT(b)) return -1;
        if (VAL_INT(a) > VAL_INT(b)) return  1;
        return 0;
    }
    if (VAL_TAG(a) == XS_DURATION && VAL_TAG(b) == XS_DURATION) {
        if (a->i < b->i) return -1;
        if (a->i > b->i) return  1;
        return 0;
    }
    if (VAL_TAG(a) == XS_BIGINT && VAL_TAG(b) == XS_BIGINT) return bigint_cmp(a->bigint, b->bigint);
    if (VAL_TAG(a) == XS_BIGINT && VAL_TAG(b) == XS_INT)    return bigint_cmp_i64(a->bigint, VAL_INT(b));
    if (VAL_TAG(a) == XS_INT    && VAL_TAG(b) == XS_BIGINT)  return -bigint_cmp_i64(b->bigint, VAL_INT(a));
    if (VAL_TAG(a) == XS_BIGINT && VAL_TAG(b) == XS_FLOAT) {
        double da = bigint_to_double(a->bigint);
        if (da < b->f) return -1;
        if (da > b->f) return  1;
        return 0;
    }
    if (VAL_TAG(a) == XS_FLOAT && VAL_TAG(b) == XS_BIGINT) {
        double db = bigint_to_double(b->bigint);
        if (a->f < db) return -1;
        if (a->f > db) return  1;
        return 0;
    }
    if ((VAL_TAG(a) == XS_STR && VAL_TAG(b) == XS_STR) ||
        (VAL_TAG(a) == XS_CHAR && VAL_TAG(b) == XS_CHAR)) {
        return strcmp(a->s, b->s);
    }
    if ((VAL_TAG(a) == XS_INT || VAL_TAG(a) == XS_FLOAT) &&
        (VAL_TAG(b) == XS_INT || VAL_TAG(b) == XS_FLOAT)) {
        double fa = (VAL_TAG(a) == XS_FLOAT) ? a->f : (double)VAL_INT(a);
        double fb = (VAL_TAG(b) == XS_FLOAT) ? b->f : (double)VAL_INT(b);
        if (fa < fb) return -1;
        if (fa > fb) return  1;
        return 0;
    }
    /* Lexicographic compare for arrays and tuples (same shape on both
       sides). Element-wise: first non-zero comparison wins; otherwise
       shorter side is less. */
    if ((VAL_TAG(a) == XS_ARRAY || VAL_TAG(a) == XS_TUPLE) &&
        VAL_TAG(a) == VAL_TAG(b) && a->arr && b->arr) {
        int n = a->arr->len < b->arr->len ? a->arr->len : b->arr->len;
        for (int i = 0; i < n; i++) {
            int c = value_cmp(a->arr->items[i], b->arr->items[i]);
            if (c != 0) return c;
        }
        if (a->arr->len < b->arr->len) return -1;
        if (a->arr->len > b->arr->len) return  1;
        return 0;
    }
    /* fallback: compare by type tag */
    return (VAL_TAG(a) > VAL_TAG(b)) - (VAL_TAG(a) < VAL_TAG(b));
}

/* x in coll: an element of an array or tuple, a key of a map, a
   substring of a string, a member of a range (its step included) */
/* `v is name` for the built-in types: 1, 0, or -1 when name isn't one */
int value_is_type(Value *v, const char *name) {
    static const struct { const char *name; int tag, or_tag; } types[] = {
        { "int", XS_INT, XS_BIGINT },   { "i64", XS_INT, XS_BIGINT },
        { "float", XS_FLOAT, -1 },      { "f64", XS_FLOAT, -1 },
        { "str", XS_STR, -1 },          { "string", XS_STR, -1 },
        { "bool", XS_BOOL, -1 },        { "char", XS_CHAR, -1 },
        { "array", XS_ARRAY, -1 },      { "map", XS_MAP, -1 },
        { "tuple", XS_TUPLE, -1 },      { "range", XS_RANGE, -1 },
        { "null", XS_NULL, -1 },        { "duration", XS_DURATION, -1 },
        { "re", XS_REGEX, -1 },         { "regex", XS_REGEX, -1 },
    };
    for (size_t k = 0; k < sizeof types / sizeof *types; k++)
        if (strcmp(types[k].name, name) == 0)
            return (int)VAL_TAG(v) == types[k].tag || (int)VAL_TAG(v) == types[k].or_tag;
    if (strcmp(name, "fn") == 0 || strcmp(name, "function") == 0) return value_is_callable(v);
    if (strcmp(name, "any") == 0) return 1;
    return -1;
}

/* What a loop over a Set, Stack or Deque goes through: the map (by key) or
   array it keeps its values in. NULL for anything else. */
Value *collection_items(Value *v) {
    if (VAL_TAG(v) != XS_MAP || !v->map) return NULL;
    Value *t = map_get_lit(v->map, "_type");
    if (!t || VAL_TAG(t) != XS_STR) return NULL;
    if (strcmp(t->s, "Set") != 0 && strcmp(t->s, "Stack") != 0 && strcmp(t->s, "Deque") != 0)
        return NULL;
    Value *d = map_get_lit(v->map, "_data");
    return d && (VAL_TAG(d) == XS_MAP || VAL_TAG(d) == XS_ARRAY) ? d : NULL;
}

/* what `x in v` can't look into: a number, a bool, a duration */
int value_in_nothing(Value *v) {
    ValueTag t = VAL_TAG(v);
    return t == XS_INT || t == XS_BIGINT || t == XS_FLOAT || t == XS_BOOL || t == XS_DURATION;
}

int value_in(Value *coll, Value *x) {
    switch (VAL_TAG(coll)) {
    case XS_ARRAY: case XS_TUPLE:
        for (int j = 0; j < coll->arr->len; j++)
            if (value_equal(x, coll->arr->items[j])) return 1;
        return 0;
    case XS_MAP: case XS_MODULE: {
        Value *items = collection_items(coll);
        if (items && VAL_TAG(items) == XS_ARRAY) return value_in(items, x);
        XSMap *m = items ? items->map : coll->map;
        if (VAL_TAG(x) == XS_STR) return map_has(m, x->s);
        /* keys are strings; m[1] finds "1", so `1 in m` does too */
        char *k = value_str(x);
        int found = map_has(m, k);
        free(k);
        return found;
    }
    case XS_STR: case XS_CHAR:
        return (VAL_TAG(x) == XS_STR || VAL_TAG(x) == XS_CHAR) && strstr(coll->s, x->s) != NULL;
    case XS_RANGE: {
        if (VAL_TAG(x) != XS_INT || !coll->range) return 0;
        int64_t v = VAL_INT(x), s = coll->range->start, e = coll->range->end;
        int64_t step = coll->range->step ? coll->range->step : 1;
        if (step > 0)
            return v >= s && (coll->range->inclusive ? v <= e : v < e) && (v - s) % step == 0;
        return v <= s && (coll->range->inclusive ? v >= e : v > e) && (s - v) % (-step) == 0;
    }
    default:
        return 0;
    }
}

/* Whether a range pattern lo..hi (or lo..=hi) takes v. Only values of
   the bounds' kind can be in it: numbers for a numeric range, strings
   for a string one; anything else just doesn't match. A NULL bound is
   open. */
int value_in_range(Value *v, Value *lo, Value *hi, int inclusive) {
    #define RANGE_KIND(x) (VAL_TAG(x) == XS_INT || VAL_TAG(x) == XS_FLOAT || \
                           VAL_TAG(x) == XS_BIGINT ? 1 : VAL_TAG(x) == XS_STR ? 2 : \
                           VAL_TAG(x) == XS_DURATION ? 3 : 0)
    int k = RANGE_KIND(v);
    if (!k) return 0;
    if (lo && RANGE_KIND(lo) != k) return 0;
    if (hi && RANGE_KIND(hi) != k) return 0;
    #undef RANGE_KIND
    if (lo && value_cmp(v, lo) < 0) return 0;
    if (hi) {
        int c = value_cmp(v, hi);
        if (inclusive ? c > 0 : c >= 0) return 0;
    }
    return 1;
}

/* the idx-th codepoint (from the end when negative), or null */
Value *xs_str_char_at(const char *s, int slen, int64_t idx) {
    int n = utf8_strlen(s, slen);
    if (idx < 0) idx += n;
    if (idx < 0 || idx >= n) return xs_null();
    int j = 0;
    for (int64_t k = 0; k < idx; k++) {
        int cp, w = utf8_decode(s + j, slen - j, &cp);
        j += w > 0 ? w : 1;
    }
    int cp, w = utf8_decode(s + j, slen - j, &cp);
    return xs_str_n(s + j, (size_t)(w > 0 ? w : 1));
}

/* at most maxlen bytes, the suffix counted in them */
/* at most maxlen characters, the end given up for the suffix */
Value *xs_str_truncate(const char *s, int slen, int64_t maxlen, const char *suffix) {
    if (maxlen < 0) maxlen = 0;
    int64_t n = utf8_strlen(s, slen), sn = utf8_strlen(suffix, (int)strlen(suffix));
    if (n <= maxlen) return xs_str(s);
    int64_t cut = maxlen - sn;
    if (cut < 0) cut = 0;
    Value *head = xs_str_slice_chars(s, 0, cut, 1);
    Value *tail = xs_str_slice_chars(suffix, 0, maxlen - cut, 1);
    Value *v = xs_str_cat(head, tail);
    value_decref(head);
    value_decref(tail);
    return v;
}

/* s padded to width characters with the first character of fill (a
   blank when there's none): on the left (where 0), right (1) or both (2) */
Value *xs_str_pad(const char *s, int64_t width, Value *fill, int where) {
    const char *f = fill && (VAL_TAG(fill) == XS_STR || VAL_TAG(fill) == XS_CHAR) && fill->s[0] ? fill->s : " ";
    const char *fe = f;
    utf8_next(&fe, f + strlen(f));
    size_t fl = (size_t)(fe - f), sl = strlen(s);
    int64_t n = utf8_strlen(s, (int)sl);
    if (width <= n) return xs_str(s);
    int64_t pad = width - n;
    int64_t left = where == 0 ? pad : where == 2 ? pad / 2 : 0, right = pad - left;
    char *r = xs_malloc((size_t)pad * fl + sl + 1), *w = r;
    for (int64_t k = 0; k < left; k++) { memcpy(w, f, fl); w += fl; }
    memcpy(w, s, sl); w += sl;
    for (int64_t k = 0; k < right; k++) { memcpy(w, f, fl); w += fl; }
    *w = '\0';
    Value *v = xs_str(r);
    free(r);
    return v;
}

/* strings joined, ints as bytes */
Value *xs_str_from_chars(XSArray *a) {
    size_t total = 1;
    for (int j = 0; j < a->len; j++)
        total += VAL_TAG(a->items[j]) == XS_STR ? strlen(a->items[j]->s) : 1;
    char *res = xs_malloc(total);
    size_t ri = 0;
    for (int j = 0; j < a->len; j++) {
        Value *it = a->items[j];
        if (VAL_TAG(it) == XS_STR) {
            size_t l = strlen(it->s);
            memcpy(res + ri, it->s, l);
            ri += l;
        } else if (VAL_TAG(it) == XS_INT) {
            res[ri++] = (char)VAL_INT(it);
        }
    }
    res[ri] = '\0';
    Value *v = xs_str(res);
    free(res);
    return v;
}

/* 0x / 0o / 0b form, the sign in front */
/* m.get(1) means m["1"], as m[1] does: a key that isn't a string is
   replaced by its text for the methods that take a key */
Value *xs_map_key_arg(Value *m, const char *method, Value *k) {
    /* only a plain map: an instance, a typed collection or a map holding
       a function of that name has a method of its own */
    if (VAL_TAG(m) != XS_MAP || !m->map || m->map->proto || map_get_lit(m->map, "__type") ||
        map_get_lit(m->map, "_type") || map_get(m->map, method)) return NULL;
    static const char *const takes_key[] = { "get", "get_or", "has", "has_key", "contains_key",
        "contains", "includes", "delete", "remove", "set", "insert", NULL };
    ValueTag t = VAL_TAG(k);
    if (t != XS_INT && t != XS_BIGINT && t != XS_FLOAT && t != XS_BOOL && t != XS_NULL && t != XS_CHAR) return NULL;
    for (int i = 0; takes_key[i]; i++)
        if (strcmp(method, takes_key[i]) == 0) {
            char *s = value_str(k);
            Value *r = xs_str(s);
            free(s);
            return r;
        }
    return NULL;
}

/* Strings count by character everywhere but s[i] and .bytes(): these
   turn character positions into bytes and back. */
static size_t char_byte(const char *s, size_t blen, int64_t i) {
    size_t at = 0;
    while (i-- > 0 && at < blen) {
        at++;
        while (at < blen && ((unsigned char)s[at] & 0xC0) == 0x80) at++;
    }
    return at;
}

int64_t xs_str_char_pos(const char *s, const char *at) {
    return at ? utf8_strlen(s, (int)(at - s)) : -1;
}

/* characters start..end (end left out with has_end 0); negative ones count
   from the end */
Value *xs_str_slice_chars(const char *s, int64_t start, int64_t end, int has_end) {
    size_t blen = strlen(s);
    int64_t n = utf8_strlen(s, (int)blen);
    if (start < 0) start += n;
    if (!has_end) end = n;
    else if (end < 0) end += n;
    if (start < 0) start = 0;
    if (end > n) end = n;
    if (start >= end) return xs_str("");
    size_t a = char_byte(s, blen, start);
    size_t b = a + char_byte(s + a, blen - a, end - start);
    return xs_str_n(s + a, b - a);
}

/* s[a..b] and s[a..=b]: the bounds wrap first, then ..= takes one more */
Value *xs_str_range_chars(const char *s, XSRange *r) {
    int64_t n = utf8_strlen(s, (int)strlen(s));
    int64_t start = r->start, end = r->end;
    if (start < 0) start += n;
    if (end < 0) end += n;
    if (r->inclusive && end < INT64_MAX) end++;
    return xs_str_slice_chars(s, start < 0 ? 0 : start, end < 0 ? 0 : end, 1);
}

/* a string's characters, each a string */
Value *xs_str_chars(Value *v) {
    Value *arr = xs_array_new();
    const char *s = v->s, *end = s + strlen(s);
    while (s < end) {
        const char *at = s;
        utf8_next(&s, end);
        array_take(arr->arr, xs_str_n(at, (size_t)(s - at)));
    }
    return arr;
}

/* 0x / 0o / 0b form of an int, a big one too */
Value *xs_num_radix_str(Value *v, int radix) {
    if (VAL_TAG(v) != XS_BIGINT) return xs_int_radix_str(VAL_TAG(v) == XS_INT ? VAL_INT(v) : 0, radix);
    XSBigInt *m = bigint_abs(v->bigint);
    char *digits = bigint_to_str(m, radix);
    bigint_free(m);
    size_t n = strlen(digits);
    char *s = xs_malloc(n + 4);
    snprintf(s, n + 4, "%s0%c%s", v->bigint->sign ? "-" : "", radix == 16 ? 'x' : radix == 8 ? 'o' : 'b', digits);
    free(digits);
    Value *r = xs_str(s);
    free(s);
    return r;
}

Value *xs_int_radix_str(int64_t v, int radix) {
    char tmp[72];
    int n = 0;
    uint64_t u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    do {
        tmp[n++] = "0123456789abcdef"[u % (uint64_t)radix];
        u /= (uint64_t)radix;
    } while (u);
    char buf[80];
    int p = 0;
    if (v < 0) buf[p++] = '-';
    buf[p++] = '0';
    buf[p++] = radix == 16 ? 'x' : radix == 8 ? 'o' : 'b';
    while (n) buf[p++] = tmp[--n];
    buf[p] = '\0';
    return xs_str(buf);
}

/* how many values the range gives, its step counted */
int64_t range_count(XSRange *r) {
    int64_t span = r->end - r->start;
    if (r->inclusive) span += span >= 0 ? 1 : -1;
    int64_t step = r->step ? r->step : 1;
    if (step > 0) return span > 0 ? (span + step - 1) / step : 0;
    return span < 0 ? (-span - step - 1) / -step : 0;
}

/* whether v is one of the values the range gives */
int range_has(XSRange *r, int64_t v) {
    int64_t step = r->step ? r->step : 1, s = r->start, e = r->end;
    if (step > 0)
        return v >= s && (r->inclusive ? v <= e : v < e) && (v - s) % step == 0;
    return v <= s && (r->inclusive ? v >= e : v > e) && (s - v) % -step == 0;
}

Value *range_to_array(XSRange *r) {
    Value *arr = xs_array_new();
    int64_t step = r->step ? r->step : 1;
    if (step > 0) {
        for (int64_t v = r->start; r->inclusive ? v <= r->end : v < r->end; v += step)
            array_take(arr->arr, xs_int(v));
    } else {
        for (int64_t v = r->start; r->inclusive ? v >= r->end : v > r->end; v += step)
            array_take(arr->arr, xs_int(v));
    }
    return arr;
}

Value *value_copy(Value *v) {
    if (!v) return xs_null();
    /* Shallow copy of mutable containers; immutable types share. The
       intent of `copy(x)` is "give me a separate handle so I can mutate
       it without affecting the original" -- a refcount bump fails that
       contract. */
    if (VAL_TAG(v) == XS_ARRAY || VAL_TAG(v) == XS_TUPLE) {
        Value *r = (VAL_TAG(v) == XS_ARRAY) ? xs_array_new() : xs_tuple_new();
        if (v->arr) {
            for (int i = 0; i < v->arr->len; i++)
                array_push(r->arr, v->arr->items[i]);
        }
        return r;
    }
    if (VAL_TAG(v) == XS_MAP) {
        Value *r = xs_map_new();
        if (v->map) {
            for (int i = 0; i < v->map->len; i++) {
                int j = v->map->order ? v->map->order[i] : i;
                map_set(r->map, v->map->keys[j], v->map->vals[j]);
            }
            map_set_proto(r->map, v->map->proto);
        }
        return r;
    }
    return value_incref(v);
}

XSArray *array_new(void) {
    XSArray *a = xs_calloc(1, sizeof(XSArray));
    a->refcount = 1;
    a->cap = 4;
    a->items = xs_malloc(sizeof(Value*) * a->cap);
    return a;
}

void array_push(XSArray *a, Value *v) {
    if (a->len >= a->cap) {
        a->cap *= 2;
        a->items = xs_realloc(a->items, sizeof(Value*) * a->cap);
    }
    a->items[a->len++] = value_incref(v);
}

void array_take(XSArray *a, Value *v) {
    array_push(a, v);
    value_decref(v);
}

Value *array_get(XSArray *a, int i) {
    if (!a) return xs_null();
    if (i < 0) i = a->len + i;
    if (i < 0 || i >= a->len) return xs_null();
    return a->items[i];
}

void array_free(XSArray *a) {
    if (!a) return;
    for (int i = 0; i < a->len; i++) value_decref(a->items[i]);
    free(a->items);
    free(a);
}

/* map: open addressing with linear probing over a power-of-two table,
   string keys. Each bucket keeps its key's hash, so probing compares
   hashes first and only then strings (and not even those when the
   caller passes the same key pointer the map holds). */

/* one zeroed block: keys[cap] vals[cap] hashes[cap] order[cap] (order
   never needs more than cap entries since len stays under cap) */
static void map_alloc_tables(XSMap *m, int cap) {
    size_t ptrs = (size_t)cap * (sizeof(char*) + sizeof(Value*));
    char *block = xs_calloc(1, ptrs + (size_t)cap * (sizeof(uint32_t) + sizeof(int)));
    m->cap    = cap;
    m->keys   = (char**)block;
    m->vals   = (Value**)(m->keys + cap);
    m->hashes = (uint32_t*)(block + ptrs);
    m->order  = (int*)(m->hashes + cap);
}

XSMap *map_new(void) {
    XSMap *m = xs_calloc(1, sizeof(XSMap));
    m->refcount = 1;
    map_alloc_tables(m, 8);
    return m;
}

void map_free_storage(XSMap *m) {
    if (!m) return;
    free(m->keys);
    free(m);
}

static inline uint32_t hash_str(const char *s) {
    uint32_t h = 5381;
    unsigned char c;
    while ((c = (unsigned char)*s++)) h = ((h << 5) + h) + c;
    return h;
}

static inline int key_eq(const char *a, const char *b) {
    return a == b || strcmp(a, b) == 0;
}

/* bucket holding k, or -1 */
static inline int map_find(XSMap *m, const char *k, uint32_t h) {
    uint32_t mask = (uint32_t)m->cap - 1;
    uint32_t idx = h & mask;
    for (int tries = 0; tries < m->cap; tries++) {
        const char *bk = m->keys[idx];
        if (!bk) return -1;
        if (m->hashes[idx] == h && key_eq(bk, k)) return (int)idx;
        idx = (idx + 1) & mask;
    }
    return -1;
}

/* first empty bucket on k's probe path; the table always has room */
static inline uint32_t map_free_slot(XSMap *m, uint32_t h) {
    uint32_t mask = (uint32_t)m->cap - 1;
    uint32_t idx = h & mask;
    while (m->keys[idx]) idx = (idx + 1) & mask;
    return idx;
}

static void map_grow(XSMap *m) {
    int   old_cap  = m->cap;
    char  **old_k  = m->keys;
    Value **old_v  = m->vals;
    uint32_t *old_h = m->hashes;
    int   *old_o   = m->order;
    map_alloc_tables(m, old_cap * 2);
    /* move every entry over as it is (no copies, no rehashing), keeping
       the insertion order: order[] just gets the new bucket numbers */
    int n = 0;
    for (int oi = 0; oi < m->len; oi++) {
        int bi = old_o[oi];
        if (bi < 0 || bi >= old_cap || !old_k[bi]) continue;
        uint32_t ni = map_free_slot(m, old_h[bi]);
        m->keys[ni] = old_k[bi];
        m->vals[ni] = old_v[bi];
        m->hashes[ni] = old_h[bi];
        m->order[n++] = (int)ni;
    }
    m->len = n;
    free(old_k);
}

void map_set(XSMap *m, const char *k, Value *v) {
    if ((m->len + 1) * 10 > m->cap * 7) map_grow(m);
    uint32_t h = hash_str(k);
    int at = map_find(m, k, h);
    if (at >= 0) {
        Value *old = m->vals[at];
        m->vals[at] = value_incref(v);
        value_decref(old);
        return;
    }
    uint32_t idx = map_free_slot(m, h);
    m->keys[idx] = xs_strdup(k);
    m->vals[idx] = value_incref(v);
    m->hashes[idx] = h;
    m->order[m->len] = (int)idx;
    m->len++;
}

void map_take(XSMap *m, const char *k, Value *v) {
    map_set(m, k, v);
    value_decref(v);
}

Value *map_get(XSMap *m, const char *k) {
    if (!m) return NULL;
    /* nothing in it: no need to hash the key (an interpreter instance's
       own method map is nearly always empty) */
    if (m->len == 0 && !m->proto) return NULL;
    return map_get_hashed(m, k, hash_str(k));
}

uint32_t map_hash_key(const char *k) { return hash_str(k); }

Value *map_get_hashed(XSMap *m, const char *k, uint32_t h) {
    if (!m) return NULL;
    int at = map_find(m, k, h);
    if (at >= 0) return m->vals[at];
    if (m->proto) {
        at = map_find(m->proto->map, k, h);
        if (at >= 0) return m->proto->map->vals[at];
    }
    return NULL;
}

Value *inst_method(XSInst *inst, const char *name) {
    Value *m = map_get(inst->methods, name);
    if (!m && inst->class_) m = map_get(inst->class_->methods, name);
    return m;
}

void map_set_proto(XSMap *m, Value *proto) {
    if (proto && VAL_TAG(proto) != XS_MAP) proto = NULL;
    if (proto) value_incref(proto);
    if (m->proto) value_decref(m->proto);
    m->proto = proto;
}

/* Same lookup as map_get, but also records the bucket index that held
 * the match. Used by inline caches that want to remember "this name
 * lives at bucket N in maps with this shape" so subsequent lookups
 * can skip the hash + probing. Sets *bucket_out to -1 on miss. */
Value *map_get_at(XSMap *m, const char *k, int *bucket_out) {
    if (bucket_out) *bucket_out = -1;
    if (!m) return NULL;
    int at = map_find(m, k, hash_str(k));
    if (at < 0) return NULL;
    if (bucket_out) *bucket_out = at;
    return m->vals[at];
}

int map_has(XSMap *m, const char *k) { return map_get(m, k) != NULL; }

void map_del(XSMap *m, const char *k) {
    if (!m) return;
    int at = map_find(m, k, hash_str(k));
    if (at < 0) return;
    free(m->keys[at]);
    value_decref(m->vals[at]);
    m->keys[at] = NULL;
    m->vals[at] = NULL;
    /* Drop this slot from order[]. Linear scan is fine for typical map
       sizes; preserves the relative order of the remaining keys. */
    for (int oi = 0; oi < m->len; oi++) {
        if (m->order[oi] == at) {
            for (int j = oi; j + 1 < m->len; j++) m->order[j] = m->order[j + 1];
            break;
        }
    }
    m->len--;
    /* The entries after the hole in the same run were placed past it;
       move each one back to the first free bucket on its probe path,
       or a lookup would stop at the hole and miss them. */
    uint32_t mask = (uint32_t)m->cap - 1;
    uint32_t j = ((uint32_t)at + 1) & mask;
    while (m->keys[j]) {
        uint32_t ni = m->hashes[j] & mask;
        while (ni != j && m->keys[ni]) ni = (ni + 1) & mask;
        if (ni != j) {
            m->keys[ni] = m->keys[j];
            m->vals[ni] = m->vals[j];
            m->hashes[ni] = m->hashes[j];
            m->keys[j] = NULL;
            m->vals[j] = NULL;
            for (int oi = 0; oi < m->len; oi++)
                if (m->order[oi] == (int)j) { m->order[oi] = (int)ni; break; }
        }
        j = (j + 1) & mask;
    }
}

char **map_keys(XSMap *m, int *len_out) {
    if (!m) { *len_out = 0; return NULL; }
    char **ks = xs_malloc(sizeof(char*) * (m->len + 1));
    int n = 0;
    /* Walk insertion order so callers see keys in the same sequence
       they were assigned, not hash-bucket order. */
    for (int oi = 0; oi < m->len; oi++) {
        int bi = m->order[oi];
        if (bi >= 0 && bi < m->cap && m->keys[bi]) ks[n++] = xs_strdup(m->keys[bi]);
    }
    ks[n] = NULL;
    *len_out = n;
    return ks;
}

void map_free(XSMap *m) {
    if (!m) return;
    if (m->on_free) {
        void (*fin)(XSMap *) = m->on_free;
        m->on_free = NULL;
        fin(m);
    }
    if (m->proto) { value_decref(m->proto); m->proto = NULL; }
    for (int i = 0; i < m->cap; i++) {
        if (!m->keys[i]) continue;
        free(m->keys[i]);
        value_decref(m->vals[i]);
    }
    map_free_storage(m);
}

/* func */
XSFunc *func_new(const char *name, Node **params, int nparams, Node *body, Env *closure) {
    XSFunc *fn = xs_calloc(1, sizeof(XSFunc));
    fn->name     = name ? xs_strdup(name) : NULL;
    fn->params   = params;
    fn->nparams  = nparams;
    fn->body     = body;
    fn->closure  = closure ? env_incref(closure) : NULL;
    fn->refcount = 1;
    return fn;
}

XSFunc *func_new_ex(const char *name, Node **params, int nparams, Node *body, Env *closure,
                     Node **default_vals, int *variadic_flags) {
    XSFunc *fn = func_new(name, params, nparams, body, closure);
    fn->default_vals   = default_vals;
    fn->variadic_flags = variadic_flags;
    return fn;
}

void func_free(XSFunc *fn) {
    if (!fn) return;
    free(fn->name);
    free(fn->deprecated_msg);
    if (fn->closure) env_decref(fn->closure);
    free(fn->params);       /* body + default_vals owned by AST */
    free(fn->default_vals);
    free(fn->variadic_flags);
    if (fn->param_type_names) {
        for (int j = 0; j < fn->nparams; j++)
            free(fn->param_type_names[j]);
        free(fn->param_type_names);
    }
    free(fn->ret_type_name);
    free(fn->param_contracts); /* contracts are owned by AST, just free the array */
    free(fn);
}
