#define _POSIX_C_SOURCE 200112L
#include "vm/vm.h"
#include "core/value.h"
#include "core/xs_bigint.h"
#include "core/utf8.h"
#include "core/limits.h"
#include "runtime/builtins.h"
#include "runtime/error.h"
#include "runtime/interp.h"
#include "runtime/triggers.h"
#include "runtime/concurrent.h"
#include "optimizer/inline_cache.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>
#include <errno.h>
#include <time.h>
#include "core/xs_regex.h"

#define PUSH(v)  do { \
    if (vm->sp - vm->stack >= vm->stack_cap) vm_grow_stack(vm); \
    *vm->sp++ = (v); \
} while(0)
#define POP()    (*--vm->sp)
#define PEEK(n)  (vm->sp[-(n)-1])

/* End of an op that can't raise, call or switch frames (vm_dispatch only):
   fetch the next one right here instead of going round the loop, whose
   checks (limits, a pending throw, single-stepping) can't have anything
   to say. `fast` is off when the loop has to see every op. */
#define NEXT_FAST() do {                    \
        if (fast) {                         \
            instr = *frame->ip++;           \
            op = INSTR_OPCODE(instr);       \
            goto dispatch;                  \
        }                                   \
        goto next_op;                       \
    } while (0)

/* Both operands small ints: the common case for arithmetic and compares.
   Tagged ints carry no refcount, so the fast paths just overwrite the
   stack slots; anything that overflows the tag range, or isn't two small
   ints, falls through to the full handler. */
#define SMI_PAIR()  (xs_is_smi(vm->sp[-1]) && xs_is_smi(vm->sp[-2]))
#define SMI_ARITH(builtin) do {                                         \
        if (SMI_PAIR()) {                                                \
            int64_t _x = xs_smi_to_int(vm->sp[-2]), _y = xs_smi_to_int(vm->sp[-1]), _z; \
            if (!builtin(_x, _y, &_z) && xs_fits_smi(_z)) {             \
                vm->sp--; vm->sp[-1] = xs_int_to_smi(_z); NEXT_FAST(); \
            }                                                            \
        }                                                                \
    } while (0)
#define SMI_CMP(cmp) do {                                               \
        if (SMI_PAIR()) {                                                \
            int64_t _x = xs_smi_to_int(vm->sp[-2]), _y = xs_smi_to_int(vm->sp[-1]); \
            vm->sp--; vm->sp[-1] = value_incref((_x cmp _y) ? XS_TRUE_VAL : XS_FALSE_VAL); \
            NEXT_FAST();                                                 \
        }                                                                \
    } while (0)
#define FRAME    (&vm->frames[vm->frame_count - 1])
#define CL       (FRAME->closure_val->cl)
#define PROTO    (CL->proto)

/* The i-th character of a string being iterated (null past the end).
   A loop asks for them in order, so where the last one ended is kept
   and each step is O(1). */
static Value *iter_str_char(const char *s, int64_t i) {
    static __thread const char *it_s;
    static __thread int64_t it_i, it_off;
    static __thread int it_len;
    int same = s == it_s;
    int slen = same ? it_len : (int)strlen(s);
    int64_t off = 0, k = 0;
    if (same && i >= it_i) { off = it_off; k = it_i; }
    while (k < i && off < slen) {
        int cp, n = utf8_decode(s + off, slen - (int)off, &cp);
        off += n > 0 ? n : 1;
        k++;
    }
    if (i < 0 || k != i || off >= slen) return value_incref(XS_NULL_VAL);
    int cp, n = utf8_decode(s + off, slen - (int)off, &cp);
    if (n <= 0) n = 1;
    it_s = s; it_i = i; it_off = off; it_len = slen;
    return xs_str_n(s + off, n);
}

/* Pop the frame's newest defer and point it at its code. A defer whose
   body was compiled as a closure gets that closure pushed for the stub
   (CALL 0; POP; PUSH_NULL; RETURN) to call. */
static DeferEntry *defer_at(CallFrame *cf, int d) {
    return d < VM_DEFER_MAX ? &cf->defer_stack[d] : &cf->defer_extra[d - VM_DEFER_MAX];
}

static inline void frame_drop_extra(CallFrame *cf) {
    if (!cf->defer_extra) return;
    free(cf->defer_extra);
    cf->defer_extra = NULL;
    cf->defer_extra_cap = 0;
}

/* frame arrays are copied wholesale (effect continuations); a copy gets
   its own defer_extra, and whatever the overwritten slots owned is freed */
static void frames_copy(CallFrame *dst, const CallFrame *src, int n) {
    for (int i = 0; i < n; i++) frame_drop_extra(&dst[i]);
    memcpy(dst, src, sizeof(CallFrame) * (size_t)n);
    for (int i = 0; i < n; i++) {
        if (!src[i].defer_extra) continue;
        size_t sz = (size_t)src[i].defer_extra_cap * sizeof(DeferEntry);
        dst[i].defer_extra = xs_malloc(sz);
        memcpy(dst[i].defer_extra, src[i].defer_extra, sz);
    }
}

static void frames_free_extras(CallFrame *frames, int cap) {
    if (!frames) return;
    for (int i = 0; i < cap; i++) frame_drop_extra(&frames[i]);
}

static void vm_enter_defer(VM *vm, CallFrame *cf) {
    int d = --cf->defer_depth;
    DeferEntry *e = defer_at(cf, d);
    Value *fn = e->fn;
    cf->ip = e->defer_ip;
    e->fn = NULL;
    if (d == VM_DEFER_MAX) frame_drop_extra(cf);
    if (fn) PUSH(fn);
}

/* Globals the executing frame resolves names against. A closure brought
   in from a `use`d file carries that file's global table, so its body
   sees the file it was written in; the main program (and any frame whose
   closure didn't capture a module) falls back to vm->globals. Mirrors the
   tree-walker, where a function closes over its defining Env. */
static inline XSMap *frame_globals(VM *vm, CallFrame *frame) {
    if (frame) {
        Value *cv = frame->closure_val;
        if (cv && VAL_TAG(cv) == XS_CLOSURE && cv->cl->globals)
            return cv->cl->globals;
    }
    return vm->globals;
}

static int vm_dispatch(VM *vm, int stop_frame);
static int vm_unwind_to_handle(VM *vm);
/* TryEntry.handle_local_base of the one that runs a finally */
#define TRY_FINALLY (-2)
static void vm_drop_frame(VM *vm);
static Value *vm_invoke_given(VM *vm, Value *fn, Value **args, int argc, uint64_t given);
static Value *vm_invoke_public_given(VM *vm, Value *fn, Value **args, int argc, uint64_t given);
static int vm_call_kw(VM *vm, int nargs, int nkw);
static Value *vm_call_wrapped(VM *vm, Value *wrap, Value *self, Value **args, int argc);
static void vm_not_callable(VM *vm, int argc);
static Value *vm_construct(VM *vm, Value *cls, Value **args, int argc, uint64_t given);
static Value *vm_call_wrapped(VM *vm, Value *wrap, Value *self, Value **args, int argc);
static int proto_min_args(XSProto *p);
static __attribute__((noinline)) Value *vm_float_op(VM *vm, Value *a, Value *b, const char *op);
static Value *vm_invoke_other(VM *vm, Value *fn, Value **args, int argc, uint64_t given);
static Value *vm_method_kw(Interp *ig, Value **a, int n);
static Value *vm_close_native(Interp *ig, Value **a, int n);
static Value *vm_eff_arg(Interp *ig, Value **a, int n);
static Value *iter_bad_len(VM *vm, Value *v);
int vm_inst_is(Value *inst, const char *type);
static void map_set_by_value(XSMap *m, Value *k, Value *v);
static Value *iter_map_len(Value *m);
static Value *iter_map_item(Value *m, int64_t i, int want_pairs);
static void vm_trait_apply(Value *cls, Value *trait);
static __attribute__((noinline)) int vm_await_settled(VM *vm, Value **task);
static Value *vm_invoke(VM *vm, Value *fn, Value **args, int argc);

/* --jit: a call the VM makes to a fn that has compiled code runs that
   code (tier2_run_until drives it, and any frame it hands back, until
   the call returns). Set by main.c; off for the plain VM. */
int g_vm_enter_jit = 0;
#ifdef XSC_ENABLE_JIT
int tier2_run_until(VM *vm, int target_fc);
#endif

/* Build the source span for the instruction the current frame just
   executed. Used to land runtime errors on the offending source line
   instead of "<unknown>:0:0". The compiler stamps lines/cols onto
   each instruction; ip points one past the executing op (the dispatch
   advances it before the op runs), so step back by one to look it
   up. */
/* Public lookup for the runtime-error reporter: returns the active
   VM's source span if a thread-local VM is set, else span_zero. Used
   as a fallback in xs_runtime_error so natives that pass span_zero
   still surface a useful location when invoked through the VM. */
Span vm_active_span_global(void);
Span vm_active_span_global(void) {
    if (!g_vm_for_invoke) {
        Span z = {0}; z.file = "<unknown>"; return z;
    }
    /* Inline-equivalent of vm_current_span(g_vm_for_invoke) below. */
    Span s = {0};
    s.file = "<unknown>";
    VM *vm = g_vm_for_invoke;
    if (vm->frame_count <= 0) return s;
    CallFrame *cf = &vm->frames[vm->frame_count - 1];
    if (!cf->closure_val || !cf->closure_val->cl ||
        !cf->closure_val->cl->proto) return s;
    XSProto *p = cf->closure_val->cl->proto;
    if (p->source_file) s.file = p->source_file;
    int ip = (int)(cf->ip - p->chunk.code) - 1;
    if (ip >= 0 && ip < p->chunk.len && p->chunk.lines) {
        s.line = p->chunk.lines[ip];
        s.col  = p->chunk.cols[ip];
    }
    return s;
}

static Span vm_current_span(VM *vm) {
    Span s = {0};
    s.file = "<unknown>";
    if (!vm || vm->frame_count <= 0) return s;
    CallFrame *cf = &vm->frames[vm->frame_count - 1];
    if (!cf->closure_val || !cf->closure_val->cl ||
        !cf->closure_val->cl->proto) return s;
    XSProto *p = cf->closure_val->cl->proto;
    if (p->source_file) s.file = p->source_file;
    int ip = (int)(cf->ip - p->chunk.code) - 1;
    if (ip >= 0 && ip < p->chunk.len && p->chunk.lines) {
        s.line = p->chunk.lines[ip];
        s.col  = p->chunk.cols[ip];
    }
    return s;
}
/* Thread-local so per-thread VMs can resolve callback fn-targets without
   trampling the parent's pointer; native callbacks (array.map, etc.)
   thread their work through whichever VM the current thread is running. */
_Thread_local VM *g_vm_for_invoke;

static Upvalue *upvalue_new_open(Value **slot) {
    Upvalue *u = xs_malloc(sizeof *u);
    u->ptr = slot; u->closed_val = NULL; u->is_open = 1; u->refcount = 0; u->next = NULL;
    return u;
}

void upvalue_close_all(Upvalue **list, Value **cutoff) {
    while (*list && (*list)->ptr >= cutoff) {
        Upvalue *u = *list;
        u->closed_val = value_incref(*u->ptr);
        u->ptr        = &u->closed_val;
        u->is_open    = 0;
        *list = u->next;
        /* The open list held one reference; decrement now that we're
           dropping it. If the last closure has already been freed (e.g.
           a struct methods map getting torn down before the frame
           returns), this is what actually frees the upvalue. */
        u->refcount--;
        if (u->refcount <= 0) {
            if (u->closed_val) value_decref(u->closed_val);
            free(u);
        }
    }
}

static Upvalue *capture_upvalue(VM *vm, Value **slot) {
    Upvalue **p = &vm->open_upvalues;
    while (*p && (*p)->ptr > slot) p = &(*p)->next;
    if (*p && (*p)->ptr == slot) return *p;
    Upvalue *u = upvalue_new_open(slot);
    /* Being in the open list counts as a reference. Closures bump this
       further in OP_MAKE_CLOSURE. Paired with the decrement in
       upvalue_close_all, so fresh upvalues never get freed while open. */
    u->refcount = 1;
    u->next = *p; *p = u;
    return u;
}

/* stdlib functions */

extern char *inst_to_str_export(Interp *interp, Value *v, int repr_mode);

static Value *vm_println(Interp *interp, Value **args, int argc) {
    for (int i = 0; i < argc; i++) {
        char *s = inst_to_str_export(interp, args[i], 0);
        if (i) printf(" ");
        printf("%s", s);
        free(s);
    }
    printf("\n");
    return xs_null();
}

static Value *vm_print(Interp *interp, Value **args, int argc) {
    for (int i = 0; i < argc; i++) {
        char *s = inst_to_str_export(interp, args[i], 0);
        if (i) printf(" ");
        printf("%s", s);
        free(s);
    }
    return xs_null();
}

static Value *vm_len(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) return xs_int(0);
    Value *v = args[0];
    if (VAL_TAG(v) == XS_ARRAY || VAL_TAG(v) == XS_TUPLE) return xs_int(v->arr->len);
    if (VAL_TAG(v) == XS_MAP || VAL_TAG(v) == XS_MODULE) return xs_int(v->map->len);
    if (VAL_TAG(v) == XS_STR)   return xs_int(utf8_strlen(v->s, (int)strlen(v->s)));
    if (VAL_TAG(v) == XS_RANGE && v->range) {
        int64_t n = v->range->end - v->range->start + (v->range->inclusive ? 1 : 0);
        return xs_int(n < 0 ? 0 : n);
    }
    return xs_int(0);
}

static Value *vm_str(Interp *interp, Value **args, int argc) {
    if (argc < 1) return xs_str("");
    /* Honour user-defined __str__ on class/struct instances; falls
       through to value_str for everything else. Used by interpolation
       (`"v = {v}"`), str(), and println. */
    char *s = inst_to_str_export(interp, args[0], 0);
    Value *r = xs_str(s);
    free(s);
    return r;
}

static Value *vm_int_fn(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) return xs_int(0);
    Value *v = args[0];
    if (VAL_TAG(v) == XS_INT)   return xs_int(VAL_INT(v));
    if (VAL_TAG(v) == XS_BIGINT) return value_incref(v);
    if (VAL_TAG(v) == XS_BOOL)  return xs_int(VAL_INT(v) ? 1 : 0);
    if (VAL_TAG(v)==XS_FLOAT) {
        if (isnan(v->f) || isinf(v->f)) {
            xs_runtime_error(vm_current_span(g_vm_for_invoke), "TypeError", NULL,
                             "int(): can't convert non-finite float");
            return value_incref(XS_NULL_VAL);
        }
        return xs_int_from_double(v->f);
    }
    if (VAL_TAG(v)==XS_STR) {
        Value *r = NULL;
        switch (xs_parse_int(v->s, &r)) {
        case 0: return r;
        case 1:
            xs_runtime_error(vm_current_span(g_vm_for_invoke), "ValueError", NULL, "int(): empty string");
            break;
        case 2:
            xs_runtime_error(vm_current_span(g_vm_for_invoke), "ValueError", NULL,
                             "int(): invalid literal: '%s'", v->s);
            break;
        default:
            xs_runtime_error(vm_current_span(g_vm_for_invoke), "ValueError", NULL,
                             "int(): trailing characters in '%s'", v->s);
        }
        return value_incref(XS_NULL_VAL);
    }
    xs_runtime_error(vm_current_span(g_vm_for_invoke), "TypeError", NULL,
                     "int(): cannot convert from this type");
    return value_incref(XS_NULL_VAL);
}

static Value *vm_float_fn(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) return xs_float(0.0);
    Value *v = args[0];
    if (VAL_TAG(v) == XS_INT)   return xs_float((double)VAL_INT(v));
    if (VAL_TAG(v) == XS_BOOL)  return xs_float(VAL_INT(v) ? 1.0 : 0.0);
    if (VAL_TAG(v) == XS_FLOAT) return xs_float(v->f);
    if (VAL_TAG(v) == XS_STR) {
        const char *s = v->s;
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) {
            xs_runtime_error(vm_current_span(g_vm_for_invoke), "ValueError", NULL,
                             "float(): empty string");
            return value_incref(XS_NULL_VAL);
        }
        char *end = NULL;
        double d = strtod(s, &end);
        if (end == s) {
            xs_runtime_error(vm_current_span(g_vm_for_invoke), "ValueError", NULL,
                             "float(): invalid literal: '%s'", v->s);
            return value_incref(XS_NULL_VAL);
        }
        while (end && (*end == ' ' || *end == '\t')) end++;
        if (end && *end) {
            xs_runtime_error(vm_current_span(g_vm_for_invoke), "ValueError", NULL,
                             "float(): trailing characters in '%s'", v->s);
            return value_incref(XS_NULL_VAL);
        }
        return xs_float(d);
    }
    if (VAL_TAG(v) == XS_BIGINT) return xs_float(bigint_to_double(v->bigint));
    xs_runtime_error(vm_current_span(g_vm_for_invoke), "TypeError", NULL,
                     "float(): cannot convert from this type");
    return value_incref(XS_NULL_VAL);
}

static Value *vm_type(Interp *interp, Value **args, int argc) {
    return builtin_type(interp, args, argc);
}

static Value *vm_range(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) return xs_array_new();
    int64_t start = 0, end = 0, step = 1;
    if (argc == 1) { end = VAL_TAG(args[0])==XS_INT ? VAL_INT(args[0]) : 0; }
    else { start = VAL_TAG(args[0])==XS_INT ? VAL_INT(args[0]) : 0;
           end = VAL_TAG(args[1])==XS_INT ? VAL_INT(args[1]) : 0; }
    if (argc >= 3 && VAL_TAG(args[2])==XS_INT) step = VAL_INT(args[2]);
    if (step == 0) {
        fprintf(stderr, "range: step cannot be zero\n");
        return xs_range(0, 0, 0);
    }
    return xs_range_step(start, end, 0, step);
}






Value *builtin_floor(Interp *, Value **, int);
Value *builtin_ceil(Interp *, Value **, int);
Value *builtin_round(Interp *, Value **, int);




static Value *vm_assert(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1 || !value_truthy(args[0])) {
        const char *msg = (argc >= 2 && VAL_TAG(args[1]) == XS_STR) ? args[1]->s : "assertion failed";
        xs_runtime_error(vm_current_span(g_vm_for_invoke), "AssertionError", NULL, "%s", msg);
    }
    return xs_null();
}

static Value *vm_assert_eq(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 2) {
        fprintf(stderr, "xs: assert_eq requires 2 arguments\n");
        exit(1);
    }
    int eq = value_equal(args[0], args[1]);
    if (!eq && argc == 2) {
        double a_d, b_d; int have_a = 1, have_b = 1;
        if (VAL_TAG(args[0]) == XS_FLOAT) a_d = args[0]->f;
        else if (VAL_TAG(args[0]) == XS_INT) a_d = (double)VAL_INT(args[0]);
        else have_a = 0;
        if (VAL_TAG(args[1]) == XS_FLOAT) b_d = args[1]->f;
        else if (VAL_TAG(args[1]) == XS_INT) b_d = (double)VAL_INT(args[1]);
        else have_b = 0;
        if (have_a && have_b &&
            (VAL_TAG(args[0]) == XS_FLOAT || VAL_TAG(args[1]) == XS_FLOAT) &&
            a_d == a_d && b_d == b_d) {
            double diff = a_d - b_d; if (diff < 0) diff = -diff;
            double scale = (a_d < 0 ? -a_d : a_d);
            double b_abs = (b_d < 0 ? -b_d : b_d);
            if (b_abs > scale) scale = b_abs;
            if (diff <= 1e-9 + 1e-9 * scale) eq = 1;
        }
    }
    if (!eq) {
        char *a = value_repr(args[0]);
        char *b = value_repr(args[1]);
        const char *msg = (argc >= 3 && VAL_TAG(args[2]) == XS_STR) ? args[2]->s : "";
        xs_runtime_error(vm_current_span(g_vm_for_invoke), "AssertionError", NULL,
                         "assertion failed: assert_eq(%s, %s)%s%s",
                         a, b, msg[0] ? ": " : "", msg);
        free(a); free(b);
    }
    return xs_null();
}

static Value *vm_panic(Interp *interp, Value **args, int argc) {
    (void)interp;
    const char *msg = (argc >= 1 && VAL_TAG(args[0]) == XS_STR) ? args[0]->s : "panic";
    fprintf(stderr, "xs: panic: %s\n", msg);
    exit(1);
}

static Value *vm_exit_fn(Interp *interp, Value **args, int argc) {
    (void)interp;
    int code = (argc >= 1 && VAL_TAG(args[0]) == XS_INT) ? (int)VAL_INT(args[0]) : 0;
    exit(code);
}

/* Backs `del <name>` under the VM for the global case. The compiler
   nulls out a local slot when the name resolves locally, and falls
   back to a call to this native for globals so the binding actually
   disappears from the globals map (matching --interp's "subsequent
   reads throw" semantics). */
static Value *vm_del_global(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1 || VAL_TAG(args[0]) != XS_STR) return xs_null();
    extern _Thread_local VM *g_vm_for_invoke;
    if (g_vm_for_invoke && g_vm_for_invoke->globals)
        map_del(g_vm_for_invoke->globals, args[0]->s);
    return xs_null();
}

/* Backs `pause <duration>` under the VM. The interp handles it
   inline; the VM compiler emits a call here. Accepts a Duration,
   an int (treated as ms), or a float (treated as ms) so the source
   `pause 1000` and `pause 500ms` both work the same way they do
   under --interp. */
static Value *vm_pause(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) return xs_null();
    double secs = 0;
    Value *v = args[0];
    if (VAL_TAG(v) == XS_DURATION)   secs = (double)v->i / 1e9;
    else if (VAL_TAG(v) == XS_FLOAT) secs = v->f / 1000.0;
    else if (VAL_IS_INT(v))          secs = (double)VAL_INT(v) / 1000.0;
    if (secs > 0) xs_sleep_seconds(secs);
    return xs_null();
}

static Value *vm_input(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc >= 1) { char *s = value_str(args[0]); printf("%s", s); free(s); fflush(stdout); }
    char *line = xs_read_line(xs_stdin());
    if (!line) return value_incref(XS_NULL_VAL);
    Value *v = xs_str(line);
    free(line);
    return v;
}

static Value *vm_bool_fn(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) return xs_bool(0);
    return xs_bool(value_truthy(args[0]));
}

static Value *vm_repr(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) return xs_str("null");
    char *s = value_repr(args[0]);
    Value *r = xs_str(s); free(s); return r;
}

static Value *vm_typeof(Interp *interp, Value **args, int argc) {
    return vm_type(interp, args, argc);
}

static Value *vm_contains(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 2) return xs_bool(0);
    Value *col = args[0], *item = args[1];
    if (VAL_TAG(col) == XS_ARRAY || VAL_TAG(col) == XS_TUPLE) {
        for (int j = 0; j < col->arr->len; j++)
            if (value_equal(col->arr->items[j], item)) return xs_bool(1);
    } else if (VAL_TAG(col) == XS_STR && VAL_TAG(item) == XS_STR) {
        return xs_bool(strstr(col->s, item->s) != NULL);
    } else if (VAL_TAG(col) == XS_MAP && VAL_TAG(item) == XS_STR) {
        return xs_bool(map_get(col->map, item->s) != NULL);
    }
    return xs_bool(0);
}

static Value *vm_sorted(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1 || (VAL_TAG(args[0]) != XS_ARRAY && VAL_TAG(args[0]) != XS_TUPLE))
        return xs_array_new();
    Value *arr = xs_array_new();
    for (int j = 0; j < args[0]->arr->len; j++)
        array_push(arr->arr, args[0]->arr->items[j]);
    for (int j = 0; j < arr->arr->len-1; j++)
        for (int k = 0; k < arr->arr->len-1-j; k++)
            if (value_cmp(arr->arr->items[k], arr->arr->items[k+1]) > 0) {
                Value *tmp2 = arr->arr->items[k];
                arr->arr->items[k] = arr->arr->items[k+1];
                arr->arr->items[k+1] = tmp2;
            }
    return arr;
}

static Value *vm_reversed(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1 || (VAL_TAG(args[0]) != XS_ARRAY && VAL_TAG(args[0]) != XS_TUPLE))
        return xs_array_new();
    Value *arr = xs_array_new();
    for (int j = args[0]->arr->len - 1; j >= 0; j--)
        array_push(arr->arr, args[0]->arr->items[j]);
    return arr;
}

static Value *vm_enumerate(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1 || (VAL_TAG(args[0]) != XS_ARRAY && VAL_TAG(args[0]) != XS_TUPLE))
        return xs_array_new();
    Value *arr = xs_array_new();
    for (int j = 0; j < args[0]->arr->len; j++) {
        Value *pair = xs_tuple_new();
        array_take(pair->arr, xs_int(j));
        array_push(pair->arr, args[0]->arr->items[j]);
        array_push(arr->arr, pair);
    }
    return arr;
}

static Value *vm_zip(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 2) return xs_array_new();
    Value *a = args[0], *b = args[1];
    if ((VAL_TAG(a) != XS_ARRAY && VAL_TAG(a) != XS_TUPLE) ||
        (VAL_TAG(b) != XS_ARRAY && VAL_TAG(b) != XS_TUPLE)) return xs_array_new();
    Value *arr = xs_array_new();
    int n = a->arr->len < b->arr->len ? a->arr->len : b->arr->len;
    for (int j = 0; j < n; j++) {
        Value *pair = xs_tuple_new();
        array_push(pair->arr, a->arr->items[j]);
        array_push(pair->arr, b->arr->items[j]);
        array_push(arr->arr, pair);
    }
    return arr;
}

static Value *vm_sum(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1 || (VAL_TAG(args[0]) != XS_ARRAY && VAL_TAG(args[0]) != XS_TUPLE))
        return xs_int(0);
    int64_t si = 0; double sf = 0; int is_float = 0;
    for (int j = 0; j < args[0]->arr->len; j++) {
        Value *v = args[0]->arr->items[j];
        if (VAL_TAG(v) == XS_INT) si += VAL_INT(v);
        else if (VAL_TAG(v) == XS_FLOAT) { sf += v->f; is_float = 1; }
    }
    return is_float ? xs_float(sf + (double)si) : xs_int(si);
}

static int is_callable_tag(int t) {
    return t == XS_FUNC || t == XS_NATIVE || t == XS_CLOSURE || t == XS_OVERLOAD;
}

static Value *vm_map_fn(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 2) return xs_array_new();
    /* Accept either (col, fn) or (fn, col); the interp's free-fn map
       takes the array first, the VM's old form took the fn first.
       Pipe `xs |> map(fn)` always lands as (col, fn). Be tolerant. */
    Value *fn = NULL, *col = NULL;
    if ((VAL_TAG(args[0]) == XS_ARRAY || VAL_TAG(args[0]) == XS_TUPLE) &&
        is_callable_tag(VAL_TAG(args[1]))) {
        col = args[0]; fn = args[1];
    } else if (is_callable_tag(VAL_TAG(args[0])) &&
               (VAL_TAG(args[1]) == XS_ARRAY || VAL_TAG(args[1]) == XS_TUPLE)) {
        fn = args[0]; col = args[1];
    } else {
        return xs_array_new();
    }
    Value *arr = xs_array_new();
    for (int j = 0; j < col->arr->len; j++) {
        Value *elem = col->arr->items[j];
        Value *r = (VAL_TAG(fn) == XS_NATIVE)
            ? fn->native(NULL, &elem, 1)
            : (VAL_TAG(fn) == XS_CLOSURE ? vm_invoke(g_vm_for_invoke, fn, &elem, 1) : value_incref(elem));
        array_take(arr->arr, r ? r : value_incref(XS_NULL_VAL));
    }
    return arr;
}

static Value *vm_filter_fn(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 2) return xs_array_new();
    Value *fn = NULL, *col = NULL;
    if ((VAL_TAG(args[0]) == XS_ARRAY || VAL_TAG(args[0]) == XS_TUPLE) &&
        is_callable_tag(VAL_TAG(args[1]))) {
        col = args[0]; fn = args[1];
    } else if (is_callable_tag(VAL_TAG(args[0])) &&
               (VAL_TAG(args[1]) == XS_ARRAY || VAL_TAG(args[1]) == XS_TUPLE)) {
        fn = args[0]; col = args[1];
    } else {
        return xs_array_new();
    }
    Value *arr = xs_array_new();
    for (int j = 0; j < col->arr->len; j++) {
        Value *elem = col->arr->items[j];
        Value *r = (VAL_TAG(fn) == XS_NATIVE)
            ? fn->native(NULL, &elem, 1)
            : (VAL_TAG(fn) == XS_CLOSURE ? vm_invoke(g_vm_for_invoke, fn, &elem, 1) : value_incref(XS_FALSE_VAL));
        if (value_truthy(r)) array_push(arr->arr, elem);
        value_decref(r);
    }
    return arr;
}

static Value *vm_reduce_fn(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 2) return xs_null();
    Value *fn = NULL, *col = NULL;
    Value *seed = NULL;
    if ((VAL_TAG(args[0]) == XS_ARRAY || VAL_TAG(args[0]) == XS_TUPLE) &&
        is_callable_tag(VAL_TAG(args[1]))) {
        col = args[0]; fn = args[1];
        if (argc >= 3) seed = args[2];
    } else if (is_callable_tag(VAL_TAG(args[0])) &&
               (VAL_TAG(args[1]) == XS_ARRAY || VAL_TAG(args[1]) == XS_TUPLE)) {
        fn = args[0]; col = args[1];
        if (argc >= 3) seed = args[2];
    } else {
        return xs_null();
    }
    if (col->arr->len == 0) return seed ? value_incref(seed) : xs_null();
    Value *acc = seed ? value_incref(seed) : value_incref(col->arr->items[0]);
    int start = seed ? 0 : 1;
    if (VAL_TAG(fn) == XS_NATIVE || VAL_TAG(fn) == XS_CLOSURE) {
        for (int j = start; j < col->arr->len; j++) {
            Value *pair[2] = {acc, col->arr->items[j]};
            Value *r = (VAL_TAG(fn) == XS_NATIVE)
                ? fn->native(NULL, pair, 2)
                : vm_invoke(g_vm_for_invoke, fn, pair, 2);
            value_decref(acc); acc = r ? r : xs_null();
        }
    }
    return acc;
}

static Value *vm_keys(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1 || (VAL_TAG(args[0]) != XS_MAP && VAL_TAG(args[0]) != XS_MODULE))
        return xs_array_new();
    Value *arr = xs_array_new();
    for (int j = 0; j < args[0]->map->cap; j++)
        if (args[0]->map->keys[j])
            array_take(arr->arr, xs_str(args[0]->map->keys[j]));
    return arr;
}

static Value *vm_values(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1 || (VAL_TAG(args[0]) != XS_MAP && VAL_TAG(args[0]) != XS_MODULE))
        return xs_array_new();
    Value *arr = xs_array_new();
    for (int j = 0; j < args[0]->map->cap; j++)
        if (args[0]->map->keys[j])
            array_push(arr->arr, args[0]->map->vals[j]);
    return arr;
}

static Value *vm_entries(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1 || (VAL_TAG(args[0]) != XS_MAP && VAL_TAG(args[0]) != XS_MODULE))
        return xs_array_new();
    Value *arr = xs_array_new();
    for (int j = 0; j < args[0]->map->cap; j++)
        if (args[0]->map->keys[j]) {
            Value *pair = xs_tuple_new();
            array_take(pair->arr, xs_str(args[0]->map->keys[j]));
            array_push(pair->arr, args[0]->map->vals[j]);
            array_push(arr->arr, pair);
        }
    return arr;
}

static Value *vm_chars(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1 || VAL_TAG(args[0]) != XS_STR) return xs_array_new();
    Value *arr = xs_array_new();
    const char *s = args[0]->s;
    for (int j = 0; s[j]; j++) {
        char buf[2] = {s[j], 0};
        array_take(arr->arr, xs_str(buf));
    }
    return arr;
}

static Value *vm_flatten(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1 || VAL_TAG(args[0]) != XS_ARRAY) return xs_array_new();
    Value *arr = xs_array_new();
    for (int j = 0; j < args[0]->arr->len; j++) {
        Value *el = args[0]->arr->items[j];
        if (VAL_TAG(el) == XS_ARRAY)
            for (int k = 0; k < el->arr->len; k++)
                array_push(arr->arr, el->arr->items[k]);
        else
            array_push(arr->arr, el);
    }
    return arr;
}

static Value *vm_is_null(Interp *interp, Value **args, int argc) {
    (void)interp;
    return xs_bool(argc >= 1 && VAL_TAG(args[0]) == XS_NULL);
}

static Value *vm_copy(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) return xs_null();
    return value_copy(args[0]);
}

static Value *vm_Ok(Interp *interp, Value **args, int argc) {
    (void)interp;
    return xs_make_result("Ok", argc >= 1 ? args[0] : XS_NULL_VAL);
}

static Value *vm_Err(Interp *interp, Value **args, int argc) {
    (void)interp;
    return xs_make_result("Err", argc >= 1 ? args[0] : XS_NULL_VAL);
}

static Value *vm_Some(Interp *interp, Value **args, int argc) {
    (void)interp;
    return xs_make_result("Some", argc >= 1 ? args[0] : XS_NULL_VAL);
}

static Value *vm_None_fn(Interp *interp, Value **args, int argc) {
    (void)interp; (void)args; (void)argc;
    return value_incref(XS_NULL_VAL);
}

/* the two halves of `expr?` (see NODE_UNARY in the compiler) */
static Value *vm_try_is_err(Interp *interp, Value **args, int argc) {
    (void)interp;
    return xs_bool(argc >= 1 && xs_result_is_err(args[0]));
}

static Value *vm_try_unwrap(Interp *interp, Value **args, int argc) {
    (void)interp;
    return argc >= 1 ? xs_result_unwrap_ok(args[0]) : value_incref(XS_NULL_VAL);
}

static Value *vm_result_call(void *ctx, Value *fn, Value **args, int argc) {
    Value *r = vm_invoke((VM *)ctx, fn, args, argc);
    return r ? r : value_incref(XS_NULL_VAL);
}

/* Defined in builtins.c; reused so format() works the same in both
   backends without duplicating the spec parser. */
extern Value *builtin_format(Interp *i, Value **args, int argc);
extern const char *value_type_str(Value *v);

static Value *vm_format(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) return xs_str("");
    if (VAL_TAG(args[0]) != XS_STR) { char *s = value_str(args[0]); Value *r = xs_str(s); free(s); return r; }
    return builtin_format(NULL, args, argc);
}

static Value *vm_todo(Interp *interp, Value **args, int argc) {
    (void)interp;
    const char *msg = (argc >= 1 && VAL_TAG(args[0]) == XS_STR) ? args[0]->s : "not yet implemented";
    fprintf(stderr, "xs: TODO: %s\n", msg);
    exit(1);
}

static Value *vm_unreachable(Interp *interp, Value **args, int argc) {
    (void)interp; (void)args; (void)argc;
    fprintf(stderr, "xs: Reached unreachable code\n");
    exit(1);
}

static Value *vm_vec(Interp *interp, Value **args, int argc) {
    (void)interp;
    Value *arr = xs_array_new();
    for (int j = 0; j < argc; j++) {
        array_push(arr->arr, args[j]);
    }
    return arr;
}

static Value *vm_eprint(Interp *interp, Value **args, int argc) {
    (void)interp;
    for (int j = 0; j < argc; j++) {
        if (j) fprintf(stderr, " ");
        char *s = value_str(args[j]);
        fprintf(stderr, "%s", s); free(s);
    }
    return xs_null();
}

static Value *vm_eprintln(Interp *interp, Value **args, int argc) {
    (void)interp;
    for (int j = 0; j < argc; j++) {
        if (j) fprintf(stderr, " ");
        char *s = value_str(args[j]);
        fprintf(stderr, "%s", s); free(s);
    }
    fprintf(stderr, "\n");
    return xs_null();
}


/* plugin loading */
static _Thread_local VM *g_plugin_vm;

static Value *vm_plugin_global_set(Interp *interp, Value **args, int argc) {
    (void)interp;
    /* called as method: global.set(name, fn) → args = [self, name, fn] */
    if (argc >= 3 && VAL_TAG(args[1]) == XS_STR && g_plugin_vm) {
        map_set(g_plugin_vm->globals, args[1]->s, args[2]);
    } else if (argc >= 2 && VAL_TAG(args[0]) == XS_STR && g_plugin_vm) {
        map_set(g_plugin_vm->globals, args[0]->s, args[1]);
    }
    return xs_null();
}

static Value *vm_plugin_add_method(Interp *interp, Value **args, int argc) {
    (void)interp;
    /* called as method: runtime.add_method(type, name, fn) → args = [self, type, name, fn] */
    int off = (argc >= 4 && VAL_TAG(args[0]) == XS_MAP) ? 1 : 0;
    if (argc >= 3 + off && VAL_TAG(args[off]) == XS_STR && VAL_TAG(args[off+1]) == XS_STR && g_plugin_vm) {
        Value *pmethods = map_get_lit(g_plugin_vm->globals, "__plugin_methods");
        if (!pmethods) {
            pmethods = xs_map_new();
            map_set(g_plugin_vm->globals, "__plugin_methods", pmethods);
            value_decref(pmethods);
            pmethods = map_get_lit(g_plugin_vm->globals, "__plugin_methods");
        }
        Value *type_methods = map_get(pmethods->map, args[off]->s);
        if (!type_methods) {
            type_methods = xs_map_new();
            map_set(pmethods->map, args[off]->s, type_methods);
            value_decref(type_methods);
            type_methods = map_get(pmethods->map, args[off]->s);
        }
        map_set(type_methods->map, args[off+1]->s, args[off+2]);
    }
    return xs_null();
}

extern XSProto *compile_program(Node *program);

#include "core/lexer.h"
#include "core/parser.h"
#include <sys/stat.h>
#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

/* Walk a program node's top-level statements and return the names that
   should be exposed publicly. Mirrors the same rule the interp loader
   uses: pub fn / pub let / pub var / pub const / pub struct / pub enum
   / pub type / pub module / pub tag are exported, plus @export("alias")
   on functions exposes both the local name and the alias. If the file
   has zero pub/@export anywhere, fall back to exposing every top-level
   binding so that older code keeps working unchanged. */
typedef struct PubList { char **names; int len; int cap; int any_pub; } PubList;

static void publist_push(PubList *pl, const char *name) {
    if (!name) return;
    for (int i = 0; i < pl->len; i++) if (strcmp(pl->names[i], name) == 0) return;
    if (pl->len >= pl->cap) {
        pl->cap = pl->cap ? pl->cap * 2 : 8;
        pl->names = xs_realloc(pl->names, sizeof(char*) * pl->cap);
    }
    pl->names[pl->len++] = xs_strdup(name);
}

static void publist_free(PubList *pl) {
    for (int i = 0; i < pl->len; i++) free(pl->names[i]);
    free(pl->names);
}

/* Public surface of a loaded module = whatever its `export { ... }`
   lists name. No export list = expose everything top-level. */
static void publist_collect(Node *prog, PubList *out) {
    if (!prog || VAL_TAG(prog) != NODE_PROGRAM) return;
    for (int j = 0; j < prog->program.stmts.len; j++) {
        Node *s = prog->program.stmts.items[j];
        if (s && VAL_TAG(s) == NODE_EXPORT) {
            out->any_pub = 1;
            for (int k = 0; k < s->export_.nnames; k++)
                publist_push(out, s->export_.names[k]);
        }
    }
}

/* Compile a .xs file with the bytecode compiler and run it on a child VM
   so the resulting top-level functions are XS_CLOSURE values the parent
   VM can actually invoke. Returns a module value containing the file's
   public bindings, or NULL on failure. The compiled program and any
   captured closures live for the rest of the process -- modules are
   loaded once and never unloaded. */
static Value *vm_load_user_module_file(const char *filepath) {
    if (!filepath) return NULL;
    FILE *f = fopen(filepath, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *src = xs_malloc((size_t)sz + 1);
    if (fread(src, 1, (size_t)sz, f) != (size_t)sz) {
        free(src); fclose(f); return NULL;
    }
    src[sz] = '\0';
    fclose(f);

    char *path_owned = xs_strdup(filepath);
    /* a module that doesn't parse says why, not just that it failed */
    DiagContext *dctx = diag_context_new();
    diag_context_add_source(dctx, path_owned, src);
    Lexer lex;  lexer_init(&lex, src, path_owned);
    TokenArray ta = lexer_tokenize(&lex);
    Parser psr; parser_init(&psr, &ta, path_owned);
    psr.source = src;
    psr.diag = dctx;
    Node *prog = parser_parse(&psr);
    token_array_free(&ta);
    comment_list_free(&lex.comments);
    if (!prog || psr.had_error || diag_context_error_count(dctx) > 0 || lex.n_errors > 0) {
        diag_render_all(dctx);
        diag_context_free(dctx);
        if (prog) node_free(prog);
        free(src); free(path_owned);
        return NULL;
    }
    diag_context_free(dctx);

    PubList pubs = {0};
    publist_collect(prog, &pubs);

    extern int g_compile_for_module;
    int saved_module_flag = g_compile_for_module;
    g_compile_for_module = 1;
    XSProto *proto = compile_program(prog);
    g_compile_for_module = saved_module_flag;
    /* prog and src are referenced by the compiled chunk via spans; keep
       them alive intentionally. node_free() would tear out the AST nodes
       function bodies still point to. */

    /* Run the file in a fresh VM with its own globals. We seed the
       child's globals with copies of the parent's stdlib bindings so
       things like `import math` and built-in calls work; new bindings
       added by the file stay isolated to this child. */
    VM *child = vm_new();
    if (g_plugin_vm && g_plugin_vm->globals) {
        XSMap *parent = g_plugin_vm->globals;
        for (int i = 0; i < parent->cap; i++) {
            if (parent->keys[i] && parent->vals[i]) {
                if (!map_get(child->globals, parent->keys[i]))
                    map_set(child->globals, parent->keys[i], parent->vals[i]);
            }
        }
    }

    VM *saved_main = g_plugin_vm;
    VM *saved_invoke = g_vm_for_invoke;
    g_plugin_vm = child;
    g_vm_for_invoke = child;
    int rc = vm_run(child, proto);
    g_plugin_vm = saved_main;
    g_vm_for_invoke = saved_invoke;

    Value *mod = NULL;
    if (rc == 0) {
        XSMap *m = map_new();
        if (pubs.any_pub) {
            for (int i = 0; i < pubs.len; i++) {
                const char *local = pubs.names[i];
                /* Look up an alias from any `export { local as pub }` lists. */
                const char *publish_as = local;
                for (int j = 0; j < prog->program.stmts.len; j++) {
                    Node *s = prog->program.stmts.items[j];
                    if (!s || VAL_TAG(s) != NODE_EXPORT) continue;
                    for (int k = 0; k < s->export_.nnames; k++) {
                        if (s->export_.names[k] &&
                            strcmp(s->export_.names[k], local) == 0 &&
                            s->export_.aliases[k]) {
                            publish_as = s->export_.aliases[k];
                            break;
                        }
                    }
                }
                Value *v = map_get(child->globals, local);
                if (v) map_set(m, publish_as, v);
            }
        } else {
            /* No pub anywhere: expose everything the file added. We
               diff against the seeded parent globals to skip keys that
               came from the stdlib seed. */
            XSMap *parent = (g_plugin_vm && g_plugin_vm->globals) ? g_plugin_vm->globals : NULL;
            for (int i = 0; i < child->globals->cap; i++) {
                const char *k = child->globals->keys[i];
                Value *v = child->globals->vals[i];
                if (!k || !v) continue;
                if (parent && map_get(parent, k)) continue;
                map_set(m, k, v);
            }
        }
        mod = xs_module(m);
    }
    publist_free(&pubs);

    /* Detach the child's globals: closures captured by the module map
       still reference protos from this child, and they need to outlive
       this loader. We zero the pointer so vm_free skips it. */
    child->globals = NULL;
    vm_free(child);
    /* proto, prog, src and path_owned all leak by design. */
    (void)proto;

    return mod;
}

/* `[value; count]`: the compiler hands both, evaluated once, to here */
/* `super` in a method: the base class's methods with the instance as
   their self. args: self, and the bases of the class the method was
   written in (null when the compiler can't tell: an impl block). */
static Value *vm_super_of(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 2 || VAL_TAG(args[0]) != XS_MAP) return value_incref(XS_NULL_VAL);
    Value *bases = args[1];
    if (VAL_TAG(bases) != XS_ARRAY) bases = map_get_lit(args[0]->map, "__bases");
    if (!bases || VAL_TAG(bases) != XS_ARRAY || bases->arr->len == 0)
        return value_incref(XS_NULL_VAL);
    Value *base = bases->arr->items[0];
    if (VAL_TAG(base) != XS_MAP && VAL_TAG(base) != XS_MODULE)
        return value_incref(XS_NULL_VAL);
    Value *sup = xs_map_new();
    map_set_proto(sup->map, map_get_lit(base->map, "__methods"));
    map_set(sup->map, "__self", args[0]);
    return sup;
}

static Value *vm_array_repeat(Interp *interp, Value **args, int argc) {
    (void)interp;
    Value *arr = xs_array_new();
    if (argc < 2) return arr;
    if (VAL_TAG(args[1]) != XS_INT || VAL_INT(args[1]) < 0) {
        xs_runtime_error(vm_current_span(g_vm_for_invoke), "TypeError", NULL,
                         "array repeat count must be a non-negative int");
        return arr;
    }
    for (int64_t j = 0; j < VAL_INT(args[1]); j++)
        array_push(arr->arr, args[0]);
    return arr;
}

/* `use "file.xs"` lowering. The compiler emits:
       __use_file(use_path, source_file_or_null)
   We do the same path resolution the AST interp does (relative to the
   importing file's dir, then a few package-search fallbacks), then
   compile and execute the file on a child VM so its functions land as
   XS_CLOSURE values the parent VM can invoke. */
static Value *vm_use_file(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1 || VAL_TAG(args[0]) != XS_STR) return xs_null();
    const char *use_path = args[0]->s;
    const char *src_file = (argc >= 2 && args[1] && VAL_TAG(args[1]) == XS_STR)
                            ? args[1]->s : NULL;

    /* Bare name (no slash, no .xs): try the global registry first.
       Stdlib modules and plugin-injected names live there. */
    if (!strchr(use_path, '/') && !strstr(use_path, ".xs") && g_plugin_vm) {
        Value *registered = map_get(g_plugin_vm->globals, use_path);
        if (registered && (VAL_TAG(registered) == XS_MODULE ||
                           VAL_TAG(registered) == XS_MAP)) {
            return value_incref(registered);
        }
        /* try lazy stdlib materialisation */
        Value *built = stdlib_load_module(NULL, use_path);
        if (built) {
            map_set(g_plugin_vm->globals, use_path, built);
            return built;  /* map_set incref'd, so this is the caller's ref */
        }
    }

    char resolved[PATH_MAX];
    if (use_path[0] != '/' && src_file) {
        const char *last_slash = strrchr(src_file, '/');
        if (!last_slash) last_slash = strrchr(src_file, '\\');
        if (last_slash) {
            int dirlen = (int)(last_slash - src_file);
            snprintf(resolved, sizeof(resolved), "%.*s/%s", dirlen, src_file, use_path);
        } else {
            snprintf(resolved, sizeof(resolved), "%s", use_path);
        }
    } else {
        snprintf(resolved, sizeof(resolved), "%s", use_path);
    }

    /* If the path resolves to a directory, look for mod.xs / index.xs. */
    struct stat st;
    if (stat(resolved, &st) == 0 && S_ISDIR(st.st_mode)) {
        char dir_try[PATH_MAX];
        snprintf(dir_try, sizeof(dir_try), "%.*s/mod.xs",
                 (int)(sizeof(dir_try) - 9), resolved);
        if (stat(dir_try, &st) == 0) {
            snprintf(resolved, sizeof(resolved), "%s", dir_try);
        } else {
            snprintf(dir_try, sizeof(dir_try), "%.*s/index.xs",
                     (int)(sizeof(dir_try) - 11), resolved);
            if (stat(dir_try, &st) == 0)
                snprintf(resolved, sizeof(resolved), "%s", dir_try);
        }
    }

    Value *mod = vm_load_user_module_file(resolved);
    if (mod) return mod;

    /* Last resort: try the package search path with the bare name. */
    if (!strchr(use_path, '/')) {
        char bare[256], pkg[PATH_MAX];
        size_t blen = strlen(use_path);
        if (blen > 3 && strcmp(use_path + blen - 3, ".xs") == 0) blen -= 3;
        if (blen < sizeof bare) {
            snprintf(bare, sizeof bare, "%.*s", (int)blen, use_path);
            if (xs_package_path(bare, pkg, sizeof pkg)) {
                mod = vm_load_user_module_file(pkg);
                if (mod) return mod;
            }
        }
    }

    xs_runtime_error(span_zero(), "ImportError", NULL, "could not load '%s'", use_path);
    return xs_null();
}

static Value *vm_load_plugin(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1 || VAL_TAG(args[0]) != XS_STR || !g_plugin_vm) return xs_null();

    const char *path = args[0]->s;
    FILE *f = fopen(path, "r");
    /* try relative to source file directory */
    char resolved[1024];
    if (!f) {
        Value *src_file = map_get_lit(g_plugin_vm->globals, "__source_file");
        if (src_file && VAL_TAG(src_file) == XS_STR) {
            const char *dir_end = strrchr(src_file->s, '/');
            if (!dir_end) dir_end = strrchr(src_file->s, '\\');
            if (dir_end) {
                int dir_len = (int)(dir_end - src_file->s + 1);
                snprintf(resolved, sizeof resolved, "%.*s%s", dir_len, src_file->s, path);
                f = fopen(resolved, "r");
                if (f) path = resolved;
            }
        }
    }
    /* try tests/ prefix */
    if (!f) {
        snprintf(resolved, sizeof resolved, "tests/%.*s",
                 (int)(sizeof resolved - 8), path);
        f = fopen(resolved, "r");
        if (f) path = resolved;
    }
    if (!f) { fprintf(stderr, "plugin not found: %s\n", args[0]->s); return xs_null(); }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *src = xs_malloc((size_t)len + 1);
    size_t got = fread(src, 1, (size_t)len, f);
    src[got] = '\0';
    fclose(f);

    Lexer lex; lexer_init(&lex, src, path);
    TokenArray ta = lexer_tokenize(&lex);
    Parser psr; parser_init(&psr, &ta, path);
    Node *prog = parser_parse(&psr);
    token_array_free(&ta);
    comment_list_free(&lex.comments);
    free(src);
    if (!prog) return xs_null();

    /* set up plugin object in globals - lexer/parser/runtime/ast/hooks
       come from the same builder the interp uses; the two slots that the
       VM-side plugin needs to handle differently (global.set + add_method,
       which receive an extra self-arg under method-call lowering) get
       overwritten with VM-aware versions afterwards */
    Value *plugin = xs_map_new();
    build_plugin_map(plugin);
    Value *runtime = map_get_lit(plugin->map, "runtime");
    Value *global_obj = runtime ? map_get_lit(runtime->map, "global") : NULL;
    if (global_obj) {
        { Value *v = xs_native(vm_plugin_global_set); map_set(global_obj->map, "set", v); value_decref(v); }
        { Value *v = xs_str("plugin_global"); map_set(global_obj->map, "__type", v); value_decref(v); }
    }
    if (runtime) {
        Value *v = xs_native(vm_plugin_add_method);
        map_set(runtime->map, "add_method", v);
        value_decref(v);
    }
    Value *meta = xs_map_new();
    map_set(plugin->map, "meta", meta); value_decref(meta);
    map_set(g_plugin_vm->globals, "plugin", plugin); value_decref(plugin);

    XSProto *proto = compile_program(prog);
    node_free(prog);

    /* create a temporary VM for plugin execution, sharing globals */
    VM *plugin_vm = xs_malloc(sizeof(VM));
    memset(plugin_vm, 0, sizeof(VM));
    plugin_vm->sp = plugin_vm->stack;
    plugin_vm->globals = g_plugin_vm->globals;  /* shared globals */
    VM *saved_main_vm = g_plugin_vm;
    VM *saved_invoke = g_vm_for_invoke;
    /* g_plugin_vm stays pointing to main VM for global.set */
    g_vm_for_invoke = plugin_vm;
    vm_run(plugin_vm, proto);
    g_vm_for_invoke = saved_invoke;
    g_plugin_vm = saved_main_vm;
    /* don't free globals: they're shared */
    plugin_vm->globals = NULL;
    /* cleanup plugin_vm manually */
    while (plugin_vm->sp > plugin_vm->stack) value_decref(*--plugin_vm->sp);
    free(plugin_vm);
    proto_free(proto);

    return xs_null();
}

static Value *vm_channel(Interp *interp, Value **args, int argc) {
    (void)interp;
    extern int xs_chan_alloc(int cap);
    Value *ch = xs_map_new();
    Value *type = xs_str("channel");
    map_set(ch->map, "__type", type); value_decref(type);
    Value *buf = xs_array_new();
    map_set(ch->map, "_buf", buf); value_decref(buf);
    int cap = 0;
    if (argc >= 1 && args[0]) {
        if (VAL_TAG(args[0]) == XS_INT) cap = (int)VAL_INT(args[0]);
        else if (VAL_TAG(args[0]) == XS_FLOAT) cap = (int)args[0]->f;
    }
    int id = xs_chan_alloc(cap);
    Value *id_v = xs_int(id);
    map_set(ch->map, "_chan_id", id_v); value_decref(id_v);
    Value *cap_v = xs_int(cap);
    map_set(ch->map, "_cap", cap_v); value_decref(cap_v);
    return ch;
}

static Value *vm_is_int(Interp *interp, Value **args, int argc) {
    (void)interp;
    return xs_bool(argc >= 1 && (VAL_TAG(args[0]) == XS_INT || VAL_TAG(args[0]) == XS_BIGINT));
}
static Value *vm_is_float(Interp *interp, Value **args, int argc) {
    (void)interp;
    return xs_bool(argc >= 1 && VAL_TAG(args[0]) == XS_FLOAT);
}
static Value *vm_is_str(Interp *interp, Value **args, int argc) {
    (void)interp;
    return xs_bool(argc >= 1 && VAL_TAG(args[0]) == XS_STR);
}
static Value *vm_is_bool(Interp *interp, Value **args, int argc) {
    (void)interp;
    return xs_bool(argc >= 1 && VAL_TAG(args[0]) == XS_BOOL);
}
static Value *vm_is_array(Interp *interp, Value **args, int argc) {
    (void)interp;
    return xs_bool(argc >= 1 && VAL_TAG(args[0]) == XS_ARRAY);
}
static Value *vm_is_fn(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) return xs_bool(0);
    ValueTag t = VAL_TAG(args[0]);
    return xs_bool(t == XS_FUNC || t == XS_NATIVE || t == XS_CLOSURE);
}
static Value *vm_is_pure_q(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) return xs_bool(0);
    return xs_bool(rt_is_pure(args[0]));
}
static Value *vm_char_fn(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) return xs_str("");
    Value *v = args[0];
    if (VAL_TAG(v) == XS_INT) {
        char buf[2] = { (char)VAL_INT(v), '\0' };
        return xs_str(buf);
    }
    if (VAL_TAG(v) == XS_STR && v->s[0]) {
        char buf[2] = { v->s[0], '\0' };
        return xs_str(buf);
    }
    return xs_str("");
}
static Value *vm_ord(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) return xs_int(0);
    Value *v = args[0];
    if (VAL_TAG(v) == XS_STR) return xs_int((int64_t)(unsigned char)v->s[0]);
    if (VAL_TAG(v) == XS_INT) return xs_int(VAL_INT(v));
    return xs_int(0);
}
static Value *vm_bytes(Interp *interp, Value **args, int argc) {
    (void)interp;
    Value *arr = xs_array_new();
    if (argc < 1) return arr;
    Value *v = args[0];
    if (VAL_TAG(v) == XS_STR) {
        for (const unsigned char *p = (const unsigned char *)v->s; *p; p++) {
            Value *b = xs_int((int64_t)*p);
            array_push(arr->arr, b);
        }
    }
    return arr;
}
static Value *vm_array_fn(Interp *interp, Value **args, int argc) {
    (void)interp;
    Value *arr = xs_array_new();
    for (int j = 0; j < argc; j++)
        array_push(arr->arr, args[j]);
    return arr;
}
static Value *vm_print_no_nl(Interp *interp, Value **args, int argc) {
    (void)interp;
    for (int j = 0; j < argc; j++) {
        if (j) printf(" ");
        char *s = value_str(args[j]);
        printf("%s", s); free(s);
    }
    fflush(stdout);
    return xs_null();
}
static Value *vm_pprint(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) { printf("null\n"); return xs_null(); }
    char *s = value_repr(args[0]);
    printf("%s\n", s); free(s);
    return xs_null();
}
static Value *vm_clear(Interp *interp, Value **args, int argc) {
    (void)interp; (void)args; (void)argc;
    printf("\033[2J\033[H");
    fflush(stdout);
    return xs_null();
}
static void vm_register_stdlib(VM *vm) {
    Value *v;
#define REG(name, fn) v = xs_native(fn); map_set(vm->globals, name, v); value_decref(v)
    REG("println", vm_println);
    REG("print",   vm_print);
    REG("len",     vm_len);
    REG("str",     vm_str);
    REG("int",     vm_int_fn);
    REG("float",   vm_float_fn);
    REG("type",    vm_type);
    REG("type_of", vm_typeof);
    REG("typeof",  vm_typeof);
    REG("bool",    vm_bool_fn);
    REG("repr",    vm_repr);
    REG("dbg",     vm_repr);
    {
        extern Value *builtin_xs_fmt_export(Interp *, Value **, int);
        REG("__xs_fmt", builtin_xs_fmt_export);
    }
    {
        extern Value *builtin_xs_call_with_array_export(Interp *, Value **, int);
        REG("__xs_call_with_array", builtin_xs_call_with_array_export);
        REG("__xs_method_kw", vm_method_kw);
        REG("__xs_close", vm_close_native);
        REG("__xs_eff_arg", vm_eff_arg);
    }
    {
        extern Value *builtin_wrap_memoize_export(Interp *, Value **, int);
        extern Value *builtin_wrap_retry_export(Interp *, Value **, int);
        extern Value *builtin_wrap_trace_export(Interp *, Value **, int);
        extern Value *builtin_wrap_timed_export(Interp *, Value **, int);
        REG("__wrap_memoize", builtin_wrap_memoize_export);
        REG("__wrap_retry",   builtin_wrap_retry_export);
        REG("__wrap_trace",   builtin_wrap_trace_export);
        REG("__wrap_timed",   builtin_wrap_timed_export);
    }
    REG("range",   vm_range);
    REG("abs", builtin_abs);
    REG("min", builtin_min);
    REG("max", builtin_max);
    REG("sqrt", builtin_sqrt);
    REG("pow", builtin_pow);
    REG("floor", builtin_floor);
    REG("ceil", builtin_ceil);
    REG("round", builtin_round);
    REG("sin", builtin_sin);
    REG("cos", builtin_cos);
    REG("tan", builtin_tan);
    REG("log", builtin_log);
    REG("assert",     vm_assert);
    REG("assert_eq",  vm_assert_eq);
    REG("panic",      vm_panic);
    REG("__trigger_registry_size", trigger_native_size);
    REG("__trigger_registry_name", trigger_native_name);
    REG("__register_decorator",    trigger_native_register);
    REG("exit",    vm_exit_fn);
    REG("__pause", vm_pause);
    REG("__del_global", vm_del_global);
    REG("input",   vm_input);
    REG("contains", vm_contains);
    REG("sorted",  vm_sorted);
    REG("reversed", vm_reversed);
    REG("enumerate", vm_enumerate);
    REG("zip",     vm_zip);
    REG("sum",     vm_sum);
    REG("map",     vm_map_fn);
    REG("filter",  vm_filter_fn);
    REG("reduce",  vm_reduce_fn);
    REG("keys",    vm_keys);
    REG("values",  vm_values);
    REG("entries", vm_entries);
    REG("chars",   vm_chars);
    REG("flatten", vm_flatten);
    REG("is_null", vm_is_null);
    REG("copy",    vm_copy);
    REG("clone",   vm_copy);
    REG("Ok",      vm_Ok);
    REG("Err",     vm_Err);
    REG("Some",    vm_Some);
    REG("None",    vm_None_fn);
    REG("__xs_try_is_err", vm_try_is_err);
    REG("__xs_try_unwrap", vm_try_unwrap);
    REG("format",  vm_format);
    REG("sprintf", vm_format);
    REG("todo",    vm_todo);
    REG("unreachable", vm_unreachable);
    REG("vec",     vm_vec);
    REG("eprint",  vm_eprint);
    REG("eprintln", vm_eprintln);
    REG("channel", vm_channel);
    {
        extern Value *native_async_select(Interp *, Value **, int);
        REG("select",  native_async_select);
    }
    REG("__load_plugin", vm_load_plugin);
    REG("__use_file",    vm_use_file);
    REG("__array_repeat", vm_array_repeat);
    REG("__super_of", vm_super_of);
    REG("is_int",      vm_is_int);
    REG("is_float",    vm_is_float);
    REG("is_str",      vm_is_str);
    REG("is_bool",     vm_is_bool);
    REG("is_array",    vm_is_array);
    REG("is_fn",       vm_is_fn);
    REG("__pure?",     vm_is_pure_q);
    REG("i64",         vm_int_fn);
    REG("f64",         vm_float_fn);
    REG("char",        vm_char_fn);
    REG("chr",         vm_char_fn);
    REG("ord",         vm_ord);
    REG("bytes",       vm_bytes);
    REG("array",       vm_array_fn);
    REG("print_no_nl", vm_print_no_nl);
    REG("pprint",      vm_pprint);
    REG("clear",       vm_clear);
#undef REG
    /* Math constants stay auto-bound -- they're constants, not the
       module they live in. The modules themselves (math, os, fs, etc.)
       come in lazily via OP_IMPORT now. */
    { Value *cv = xs_float(3.14159265358979323846); map_set(vm->globals, "PI", cv); value_decref(cv); }
    { Value *cv = xs_float(2.71828182845904523536); map_set(vm->globals, "E",  cv); value_decref(cv); }
}

VM *vm_new(void) {
    value_init_singletons();
    VM *vm = xs_malloc(sizeof *vm);
    memset(vm, 0, sizeof *vm);
    vm->stack_cap  = VM_STACK_INIT;
    vm->stack      = xs_malloc(vm->stack_cap * sizeof(Value *));
    memset(vm->stack, 0, vm->stack_cap * sizeof(Value *));
    vm->sp         = vm->stack;
    vm->stack_soft_limit = vm->stack + (vm->stack_cap - 16);
    vm->frames_cap = VM_FRAMES_INIT;
    vm->frames     = xs_malloc(vm->frames_cap * sizeof(CallFrame));
    memset(vm->frames, 0, vm->frames_cap * sizeof(CallFrame));
    vm->globals    = map_new();
    vm->n_tasks    = 0;
    vm->pending_throw_frame = -1;
    vm_register_stdlib(vm);
    return vm;
}

/* Put a saved slice back at vm->stack[lo..lo+n) and leave sp at
   new_sp_off. Only slots below the current sp hold live references:
   the ones above were popped (and released) already, so they're
   overwritten without a decref. Live values past the slice are
   dropped with the stack they belonged to. */
static void eff_stack_restore(VM *vm, int lo, Value **snap, int n, int new_sp_off) {
    Value **old_sp = vm->sp;
    for (int si = 0; si < n; si++) {
        Value **slot = &vm->stack[lo + si];
        Value *next = snap && snap[si] ? value_incref(snap[si]) : NULL;
        if (slot < old_sp && *slot) value_decref(*slot);
        *slot = next;
    }
    for (Value **p = vm->stack + lo + n; p < old_sp; p++) {
        if (*p) value_decref(*p);
        *p = NULL;
    }
    vm->sp = vm->stack + new_sp_off;
}

static void eff_frames_ref(CallFrame *frames, int from, int to, int delta) {
    for (int k = from; k < to; k++) {
        CallFrame *cf = &frames[k];
        if (cf->closure_val) {
            if (delta > 0) value_incref(cf->closure_val);
            else value_decref(cf->closure_val);
        }
        for (int d = 0; d < cf->defer_depth; d++) {
            Value *fn = defer_at(cf, d)->fn;
            if (!fn) continue;
            if (delta > 0) value_incref(fn); else value_decref(fn);
        }
    }
}

static void eff_cont_release_snapshot(EffectCont *ec) {
    if (!ec) return;
    if (ec->owns_frames && ec->frames)
        eff_frames_ref(ec->frames, ec->handler_frame + 1, ec->frame_count, -1);
    ec->owns_frames = 0;
    if (ec->stack_snapshot) {
        for (int i = 0; i < ec->snapshot_len; i++) {
            if (ec->stack_snapshot[i]) value_decref(ec->stack_snapshot[i]);
        }
        free(ec->stack_snapshot);
        ec->stack_snapshot = NULL;
        ec->snapshot_len = 0;
        ec->snapshot_cap = 0;
    }
    if (ec->arm_stack_snapshot) {
        for (int i = 0; i < ec->arm_snapshot_len; i++) {
            if (ec->arm_stack_snapshot[i]) value_decref(ec->arm_stack_snapshot[i]);
        }
        free(ec->arm_stack_snapshot);
        ec->arm_stack_snapshot = NULL;
        ec->arm_snapshot_len = 0;
        ec->arm_snapshot_cap = 0;
    }
    if (ec->arm_frames) {
        frames_free_extras(ec->arm_frames, ec->arm_frames_cap);
        free(ec->arm_frames);
        ec->arm_frames = NULL;
        ec->arm_frames_cap = 0;
        ec->arm_frame_count = 0;
    }
    ec->in_resume = 0;
}

void vm_free(VM *vm) {
    if (!vm) return;
    vm->eff_cont.valid = 0;
    eff_cont_release_snapshot(&vm->eff_cont);
    frames_free_extras(vm->eff_cont.frames, vm->eff_cont.frames_cap);
    free(vm->eff_cont.frames);
    free(vm->exits);
    vm->exits = NULL;
    for (int i = 0; i < vm->eff_stack_cap; i++) {   /* past count: kept for reuse */
        if (i < vm->eff_stack_count) eff_cont_release_snapshot(&vm->eff_stack[i]);
        frames_free_extras(vm->eff_stack[i].frames, vm->eff_stack[i].frames_cap);
        free(vm->eff_stack[i].frames);
    }
    free(vm->eff_stack);
    for (int i = 0; i < vm->nursery_stack_cap; i++) free(vm->nursery_stack[i]);
    free(vm->nursery_stack);
    free(vm->nursery_lens);
    free(vm->nursery_caps);
    free(vm->nursery_ids);
    free(vm->nursery_prev_ids);
    /* a run that stopped on an error leaves its frames and stack */
    upvalue_close_all(&vm->open_upvalues, vm->stack);
    while (vm->sp > vm->stack) value_decref(*--vm->sp);
    for (int f = vm->frame_count - 1; f >= 0; f--) {
        CallFrame *cf = &vm->frames[f];
        for (int d = 0; d < cf->defer_depth; d++)
            if (defer_at(cf, d)->fn) value_decref(defer_at(cf, d)->fn);
        if (cf->closure_val) value_decref(cf->closure_val);
    }
    vm->frame_count = 0;
    if (vm->globals) { map_free(vm->globals); vm->globals = NULL; }
    free(vm->stack);
    frames_free_extras(vm->frames, vm->frames_cap);
    free(vm->frames);
    free(vm);
}

/* Worker VM for spawn: shares the parent's globals map (so stdlib /
   user-defined globals stay live without redoing register_stdlib) but
   keeps its own stack, frames, and effect continuations. The shared
   pointer is borrowed -- vm_free_child clears it before vm_free runs so
   the parent retains ownership. */
VM *vm_new_child(VM *parent) {
    /* singletons are already initialised by the main thread; calling
       value_init_singletons here would race the parent and leak. */
    VM *vm = xs_malloc(sizeof *vm);
    memset(vm, 0, sizeof *vm);
    vm->stack_cap  = VM_STACK_INIT;
    vm->stack      = xs_malloc(vm->stack_cap * sizeof(Value *));
    memset(vm->stack, 0, vm->stack_cap * sizeof(Value *));
    vm->sp         = vm->stack;
    vm->stack_soft_limit = vm->stack + (vm->stack_cap - 16);
    vm->frames_cap = VM_FRAMES_INIT;
    vm->frames     = xs_malloc(vm->frames_cap * sizeof(CallFrame));
    memset(vm->frames, 0, vm->frames_cap * sizeof(CallFrame));
    /* parent==NULL means the caller will set globals manually (used by
       the spawn worker so it can borrow the root VM's globals even when
       the immediate spawner is itself a worker that's about to exit). */
    vm->globals    = parent ? parent->globals : NULL;
    vm->n_tasks    = 0;
    vm->pending_throw_frame = -1;
    return vm;
}

void vm_free_child(VM *vm) {
    if (!vm) return;
    /* Don't free shared globals; the parent owns them. */
    vm->globals = NULL;
    vm->eff_cont.valid = 0;
    eff_cont_release_snapshot(&vm->eff_cont);
    frames_free_extras(vm->eff_cont.frames, vm->eff_cont.frames_cap);
    free(vm->eff_cont.frames);
    free(vm->exits);
    vm->exits = NULL;
    for (int i = 0; i < vm->eff_stack_cap; i++) {   /* past count: kept for reuse */
        if (i < vm->eff_stack_count) eff_cont_release_snapshot(&vm->eff_stack[i]);
        frames_free_extras(vm->eff_stack[i].frames, vm->eff_stack[i].frames_cap);
        free(vm->eff_stack[i].frames);
    }
    free(vm->eff_stack);
    for (int i = 0; i < vm->nursery_stack_cap; i++) free(vm->nursery_stack[i]);
    free(vm->nursery_stack);
    free(vm->nursery_lens);
    free(vm->nursery_caps);
    free(vm->nursery_ids);
    free(vm->nursery_prev_ids);
    while (vm->sp > vm->stack) value_decref(*--vm->sp);
    free(vm->stack);
    frames_free_extras(vm->frames, vm->frames_cap);
    free(vm->frames);
    free(vm);
}

/* Public wrapper around the file-static vm_invoke so vm_thread.c can
   drive the same dispatch path the in-process callbacks use. The fresh
   worker VM starts with main_called=0, which would make OP_RETURN at
   the top frame try to dispatch a "main" entry point on the way out;
   pre-mark it as already called so the spawn body's RETURN unwinds
   cleanly back to us. We also push a sentinel frame so vm_dispatch's
   "frame_count <= stop_frame" check at the spawn body's RETURN treats
   the spawn frame as a nested call (PUSH result + return) instead of
   the top-level "decref the trailing main return" path. */
Value *vm_invoke_public(VM *vm, Value *fn, Value **args, int argc) {
    return vm_invoke_public_given(vm, fn, args, argc, 0);
}

static Value *vm_invoke_public_given(VM *vm, Value *fn, Value **args, int argc, uint64_t given) {
    VM *saved_invoke = g_vm_for_invoke;
    VM *saved_plugin = g_plugin_vm;
    g_vm_for_invoke = vm;
    g_plugin_vm = vm;
    int saved_main_called = vm->main_called;
    vm->main_called = 1;

    /* Sentinel frame so the spawn body's OP_RETURN sees a non-empty
       call stack underneath and pushes its result back instead of
       falling into the "main entry" cleanup. */
    if (vm->frame_count >= vm->frames_cap) {
        int new_cap = vm->frames_cap > 0 ? vm->frames_cap * 2 : 64;
        vm->frames = realloc(vm->frames, new_cap * sizeof(CallFrame));
        memset(vm->frames + vm->frames_cap, 0,
               (size_t)(new_cap - vm->frames_cap) * sizeof(CallFrame));
        vm->frames_cap = new_cap;
    }
    CallFrame *sentinel = &vm->frames[vm->frame_count++];
    memset(sentinel, 0, sizeof(*sentinel));
    sentinel->base = vm->sp;
    sentinel->args_given = ~0ULL;

    Value *r = vm_invoke_given(vm, fn, args, argc, given);

    vm->frame_count--;     /* drop the sentinel */
    vm->main_called = saved_main_called;
    g_vm_for_invoke = saved_invoke;
    g_plugin_vm = saved_plugin;
    return r;
}

void vm_grow_stack(VM *vm) {
    int sp_off = (int)(vm->sp - vm->stack);
    /* save frame base offsets before realloc */
    int *base_offs = xs_malloc((size_t)(vm->frame_count + 1) * sizeof(int));
    for (int i = 0; i < vm->frame_count; i++)
        base_offs[i] = (int)(vm->frames[i].base - vm->stack);
    /* Fresh-VM case: stack_cap == 0 doubles to 0. Pick a real minimum. */
    int new_cap = vm->stack_cap > 0 ? vm->stack_cap * 2 : 1024;
    ptrdiff_t old_base = (ptrdiff_t)vm->stack;
    vm->stack = realloc(vm->stack, new_cap * sizeof(Value *));
    memset(vm->stack + vm->stack_cap, 0, (new_cap - vm->stack_cap) * sizeof(Value *));
    vm->sp = vm->stack + sp_off;
    vm->stack_soft_limit = vm->stack + (new_cap - 16);
    /* fix frame base pointers and try_stack stack_top pointers */
    for (int i = 0; i < vm->frame_count; i++) {
        vm->frames[i].base = vm->stack + base_offs[i];
        for (int t = 0; t < vm->frames[i].try_depth; t++) {
            TryEntry *te = &vm->frames[i].try_stack[t];
            if (te->stack_top) {
                ptrdiff_t off = (ptrdiff_t)te->stack_top - old_base;
                te->stack_top = (Value **)((char *)vm->stack + off);
            }
        }
    }
    /* fix open upvalue pointers if realloc moved the buffer */
    if ((ptrdiff_t)vm->stack != old_base) {
        for (Upvalue *u = vm->open_upvalues; u; u = u->next) {
            if (u->is_open) {
                ptrdiff_t off = (ptrdiff_t)u->ptr - old_base;
                u->ptr = (Value **)((char *)vm->stack + off);
            }
        }
    }
    vm->stack_cap = new_cap;
    free(base_offs);
}

/* Compiled code stores operands straight into vm->sp, up to a callee and
   IR_MAX_CALL_ARGS arguments at a time, without the capacity check PUSH
   does; a new frame leaves room for that, so deep recursion grows the
   stack here instead of writing past it. */
static void vm_stack_headroom(VM *vm) {
    while (vm->sp - vm->stack + 64 >= vm->stack_cap) vm_grow_stack(vm);
}

static void vm_grow_frames(VM *vm) {
    /* Handle the fresh-VM case: frames_cap == 0 means doubling stays at 0,
       which realloc treats as "free and allocate 1 byte" and the caller
       then writes 8 bytes into it. Start with a reasonable minimum. */
    int new_cap = vm->frames_cap > 0 ? vm->frames_cap * 2 : 64;
    vm->frames = realloc(vm->frames, new_cap * sizeof(CallFrame));
    memset(vm->frames + vm->frames_cap, 0, (new_cap - vm->frames_cap) * sizeof(CallFrame));
    vm->frames_cap = new_cap;
}

/* ---- generators ----
   Calling a `fn*` doesn't run its body: it makes a generator, whose
   frame lives on a VM of its own (sharing the globals) under a sentinel
   frame, so it can stop at a `yield` and go on from there when the next
   value is asked for. The generator is a map {__type: "generator",
   _gen: slot}; the slot table maps it to that VM and is checked against
   the map, so a copy of the map can't reach a VM that's gone. */
typedef struct { XSMap *owner; VM *vm; int running; } GenSlot;
static GenSlot *g_gen_slots;
static int      g_gen_n, g_gen_cap;
static int     *g_gen_free;
static int      g_gen_nfree, g_gen_free_cap;

static void gen_vm_release(VM *g) {
    upvalue_close_all(&g->open_upvalues, g->stack);
    for (int f = g->frame_count - 1; f >= 0; f--) {
        CallFrame *cf = &g->frames[f];
        for (int d = 0; d < cf->defer_depth; d++)
            if (defer_at(cf, d)->fn) value_decref(defer_at(cf, d)->fn);
        if (cf->closure_val) value_decref(cf->closure_val);
    }
    g->frame_count = 0;
    vm_free_child(g);
}

static GenSlot *gen_slot_of(Value *gen) {
    if (!gen || VAL_TAG(gen) != XS_MAP || !gen->map) return NULL;
    Value *sv = map_get_lit(gen->map, "_gen");
    if (!sv || VAL_TAG(sv) != XS_INT) return NULL;
    int64_t s = VAL_INT(sv);
    if (s < 0 || s >= g_gen_n || g_gen_slots[s].owner != gen->map) return NULL;
    return &g_gen_slots[s];
}

static inline int is_generator_val(Value *v) {
    if (VAL_TAG(v) != XS_MAP || !v->map) return 0;
    Value *t = map_get_lit(v->map, "__type");
    return t && VAL_TAG(t) == XS_STR && strcmp(t->s, "generator") == 0;
}

static void gen_on_free(XSMap *m) {
    Value *sv = map_get_lit(m, "_gen");
    if (!sv || VAL_TAG(sv) != XS_INT) return;
    int64_t s = VAL_INT(sv);
    if (s < 0 || s >= g_gen_n || g_gen_slots[s].owner != m) return;
    VM *g = g_gen_slots[s].vm;
    g_gen_slots[s].owner = NULL;
    g_gen_slots[s].vm = NULL;
    if (g_gen_nfree == g_gen_free_cap) {
        g_gen_free_cap = g_gen_free_cap ? g_gen_free_cap * 2 : 16;
        g_gen_free = xs_realloc(g_gen_free, (size_t)g_gen_free_cap * sizeof(int));
    }
    g_gen_free[g_gen_nfree++] = (int)s;
    if (g) gen_vm_release(g);
}

/* The frame a generator call leaves in the caller: its one instruction
   returns the generator, so every path that pushes a call frame and
   runs it works unchanged. */
static Value *gen_trampoline(void) {
    static Value *tv;
    if (!tv) {
        XSProto *p = proto_new("<generator>", 0);
        chunk_write(&p->chunk, MAKE_A(OP_RETURN, 0, 0));
        p->jit_tried = 1;
        XSClosure *cl = xs_calloc(1, sizeof *cl);
        cl->proto = p;
        cl->refcount = 1 << 30;
        tv = xs_calloc(1, sizeof *tv);
        tv->tag = XS_CLOSURE;
        tv->refcount = 1 << 30;
        tv->cl = cl;
    }
    return tv;
}

static int call_frame_push(VM *vm, Value *closure_val, int argc);

static int gen_create(VM *vm, Value *closure_val, int argc) {
    VM *g = vm_new_child(vm);
    g->main_called = 1;
    if (g->frame_count >= g->frames_cap) vm_grow_frames(g);
    CallFrame *s = &g->frames[g->frame_count++];
    memset(s, 0, sizeof *s);
    s->base = g->sp;
    s->args_given = ~0ULL;
    Value **src = vm->sp - argc;
    for (int i = 0; i < argc; i++) {
        if (g->sp - g->stack >= g->stack_cap) vm_grow_stack(g);
        *g->sp++ = src[i];
    }
    vm->sp -= argc;
    g->gen_building = 1;
    int rc = call_frame_push(g, closure_val, argc);
    g->gen_building = 0;
    if (rc) {
        gen_vm_release(g);
        return rc;
    }
    int slot;
    if (g_gen_nfree > 0) slot = g_gen_free[--g_gen_nfree];
    else {
        if (g_gen_n == g_gen_cap) {
            g_gen_cap = g_gen_cap ? g_gen_cap * 2 : 16;
            g_gen_slots = xs_realloc(g_gen_slots, (size_t)g_gen_cap * sizeof(GenSlot));
        }
        slot = g_gen_n++;
    }
    Value *gen = xs_map_new();
    Value *tv = xs_str("generator");
    map_set(gen->map, "__type", tv); value_decref(tv);
    Value *sv = xs_int(slot);
    map_set(gen->map, "_gen", sv); value_decref(sv);
    gen->map->on_free = gen_on_free;
    g_gen_slots[slot].owner = gen->map;
    g_gen_slots[slot].vm = g;
    g_gen_slots[slot].running = 0;

    if (vm->frame_count >= vm->frames_cap) vm_grow_frames(vm);
    PUSH(gen);
    Value *tramp = gen_trampoline();
    CallFrame *f = &vm->frames[vm->frame_count++];
    frame_drop_extra(f);
    memset(f, 0, sizeof *f);
    f->closure_val = value_incref(tramp);
    f->ip = tramp->cl->proto->chunk.code;
    f->base = vm->sp - 1;
    f->args_given = ~0ULL;
    vm_stack_headroom(vm);
    return 0;
}

/* Run a generator to its next `yield`. 1: *out is the value. 0: it has
   finished. -1: it threw, and the error is pending for the caller. */
static int gen_resume(Value *gen, Value **out) {
    GenSlot *gs = gen_slot_of(gen);
    if (!gs || !gs->vm) return 0;
    if (gs->running) {
        extern Value *xs_error_new(const char *, const char *, Value *);
        if (!g_xs_pending_throw)
            g_xs_pending_throw = xs_error_new("ValueError",
                "generator is already running", NULL);
        return -1;
    }
    VM *g = gs->vm;
    gs->running = 1;
    g->gen_yield_val = NULL;
    /* calls natives make back into XS while the body runs go on the
       generator's own VM, so the resumer's frames stay where they are
       (compiled code holds a pointer into them) */
    VM *saved_invoke = g_vm_for_invoke;
    g_vm_for_invoke = g;
    g->unwind_stop = 1;
    (void)vm_dispatch(g, 1);
    g_vm_for_invoke = saved_invoke;
    gs = gen_slot_of(gen);  /* the table may have grown meanwhile */
    if (gs) gs->running = 0;
    if (g->gen_yield_val) {
        *out = g->gen_yield_val;
        g->gen_yield_val = NULL;
        return 1;
    }
    if (gs && gs->vm) {
        gs->vm = NULL;
        gen_vm_release(g);
    }
    return g_xs_pending_throw ? -1 : 0;
}

/* The JIT's next item from a generator, or NULL once it's done (with
   iter and idx released). Kept out of line so the fast iteration
   helper stays small. */
static __attribute__((noinline)) Value *iter_next_generator(Value *iter, Value *idx) {
    Value *r = NULL;
    if (gen_resume(iter, &r) != 1) {
        value_decref(idx);
        value_decref(iter);
        return NULL;
    }
    return r;
}

/* Every value a generator has left, for .to_array() and friends. */
static Value *gen_drain(Value *gen) {
    Value *arr = xs_array_new();
    Value *v = NULL;
    while (gen_resume(gen, &v) == 1) {
        array_push(arr->arr, v);
        value_decref(v);
    }
    return arr;
}

static int call_frame_push(VM *vm, Value *closure_val, int argc) {
    if (vm->frame_count >= 2048) {
        /* Raise a catchable StackOverflow by unwinding to the nearest
           try. If there is no try on the call stack, fall through to the
           normal error-return path. */
        XSClosure *cl = closure_val ? closure_val->cl : NULL;
        const char *fname = (cl && cl->proto && cl->proto->name) ? cl->proto->name : "<anon>";
        Value *err = xs_map_new();
        Value *kind = xs_str("StackOverflow");
        map_set(err->map, "kind", kind); value_decref(kind);
        char msg[128];
        snprintf(msg, sizeof msg, "stack overflow in '%s' (depth %d)",
                 fname, vm->frame_count);
        Value *mv = xs_str(msg);
        map_set(err->map, "message", mv); value_decref(mv);

        /* By the time we reach here OP_CALL has already shifted the
           callee out of the stack and decremented sp, so only the args
           remain above the caller's base. Drop them. */
        for (int i = 0; i < argc; i++) value_decref(POP());

        /* raised at the top of the caller's loop, like any other error */
        if (g_xs_pending_throw) value_decref(g_xs_pending_throw);
        g_xs_pending_throw = err;
        g_xs_throw_from_runtime = 0;
        return 0;
    }
    if (vm->frame_count >= vm->frames_cap) {
        vm_grow_frames(vm);
    }
    XSClosure *cl = closure_val->cl;
    int raw_arity = cl->proto->arity;
    int is_gen = cl->proto->is_generator;
    if (is_gen && !vm->gen_building) return gen_create(vm, closure_val, argc);
    int is_variadic = cl->proto->is_variadic;
    int arity = raw_arity;
    if (arity < 0) arity = -(arity + 1);
    uint64_t given = (uint64_t)argc;
    if (is_variadic) {
        /* arity = the parameters before the rest one; any left out are
           null until their defaults fill them, as for other calls.
           What's past them goes into the rest array. */
        for (; argc < arity; argc++) PUSH(value_incref(XS_NULL_VAL));
        /* collect variadic args into an array */
        int n_extra = argc - arity;
        Value *varargs = xs_array_new();
        Value *te_s[256], **tmp_extra = n_extra <= 256 ? te_s : malloc(n_extra * sizeof(Value*));
        for (int i = n_extra - 1; i >= 0; i--) tmp_extra[i] = POP();
        for (int i = 0; i < n_extra; i++) {
            array_push(varargs->arr, tmp_extra[i]);
            value_decref(tmp_extra[i]);
        }
        if (tmp_extra != te_s) free(tmp_extra);
        PUSH(varargs);
        argc = arity + 1; /* required + 1 varargs array */
    } else {
        if (argc < arity) {
            /* fill missing args with null for default params */
            for (int i = argc; i < arity; i++) PUSH(value_incref(XS_NULL_VAL));
            argc = arity;
        } else if (argc > arity && !is_gen) {
            /* too many args: pop extras */
            for (int i = argc; i > arity; i--) value_decref(POP());
            argc = arity;
        }
    }
    CallFrame *frame = &vm->frames[vm->frame_count++];
    frame->closure_val = value_incref(closure_val);
    frame->ip          = cl->proto->chunk.code;
    frame->base        = vm->sp - argc;
    frame->try_depth   = 0;
    frame->defer_depth = 0;
    /* a defer_extra left in this slot is kept, as room for the next
       frame's defers past VM_DEFER_MAX */
    frame->defer_return_ip = NULL;
    frame->args_given  = given;
    frame->is_generator = is_gen;
    frame->yield_arr    = NULL;
    frame->yield_index  = 0;
    frame->owns_init_inst = 0;
    for (int i = 0; i < cl->proto->nlocals - arity; i++) PUSH(xs_null());
    vm_stack_headroom(vm);
    return 0;
}

/* await on a Promise or an async.spawn task: push what it came to, or
   leave what it failed with as the pending throw */
static int vm_await_settled(VM *vm, Value **task) {
    extern int async_settle(Value *v, Value **out, Value **err);
    Value *out = NULL, *err = NULL;
    if (VAL_TAG(*task) != XS_MAP || !async_settle(*task, &out, &err)) return 0;
    value_decref(*task);
    if (err) g_xs_pending_throw = err;
    else PUSH(out);
    return 1;
}

static Value *vm_invoke(VM *vm, Value *fn, Value **args, int argc) {
    return vm_invoke_given(vm, fn, args, argc, 0);
}

static int num_of(Value *v, double *out) {
    if (VAL_TAG(v) == XS_INT) *out = (double)VAL_INT(v);
    else if (VAL_TAG(v) == XS_BIGINT) *out = bigint_to_double(v->bigint);
    else if (VAL_TAG(v) == XS_FLOAT) *out = v->f;
    else return 0;
    return 1;
}

/* a / b, a % b or a ** b where one is a float, or something that has no
   such operator */
static Value *vm_float_op(VM *vm, Value *a, Value *b, const char *op) {
    double x, y;
    if (!num_of(a, &x) || !num_of(b, &y)) {
        xs_runtime_error(vm_current_span(vm), "type mismatch", NULL,
                         "operator '%s' is not defined for these operands", op);
        return value_incref(XS_NULL_VAL);
    }
    if (op[0] == '%') return xs_numeric_mod(a, b);
    /* Float division follows IEEE 754: 1.0/0 -> Infinity,
       0.0/0.0 -> NaN. Only int/int by zero throws. */
    return xs_float(op[0] == '/' ? x / y : pow(x, y));
}

/* what a native may be handed besides a function: a class, a set of
   overloads, a decorated function */
static Value *vm_invoke_other(VM *vm, Value *fn, Value **args, int argc, uint64_t given) {
    if (g_xs_pending_throw) return value_incref(XS_NULL_VAL);
    if (VAL_TAG(fn) == XS_OVERLOAD && fn->overload) {
        Value *best = NULL;
        for (int i = 0; i < fn->overload->len; i++) {
            Value *c = fn->overload->items[i];
            int max = VAL_TAG(c) == XS_CLOSURE ? c->cl->proto->arity : argc;
            int min = VAL_TAG(c) == XS_CLOSURE ? proto_min_args(c->cl->proto) : 0;
            if (argc == max) { best = c; break; }
            if (argc >= min && argc <= max) best = c;
        }
        if (best) return vm_invoke_given(vm, best, args, argc, given);
        xs_runtime_error(vm_current_span(vm), "no overload matches argument count",
                         "check the number of arguments",
                         "called with %d argument(s), no matching overload found", argc);
    }
    if ((VAL_TAG(fn) == XS_MAP || VAL_TAG(fn) == XS_MODULE) && fn->map) {
        if (map_get_lit(fn->map, "_wrap_kind")) return vm_call_wrapped(vm, fn, NULL, args, argc);
        if (map_get_lit(fn->map, "__fields")) return vm_construct(vm, fn, args, argc, given);
    }
    return value_incref(XS_NULL_VAL);
}

/* given: bit i is set when argument i was passed, for a call by name
   that skipped some (the rest take their defaults); 0 when all were */
static Value *vm_invoke_given(VM *vm, Value *fn, Value **args, int argc, uint64_t given) {
    if (VAL_TAG(fn) == XS_NATIVE) {
        return fn->native(NULL, args, argc);
    }
    if (VAL_TAG(fn) != XS_CLOSURE) return vm_invoke_other(vm, fn, args, argc, given);
    /* an earlier callback threw: the native's loop has to run out first */
    if (g_xs_pending_throw) return value_incref(XS_NULL_VAL);
#if defined(__wasm__)
    /* each level is a vm_dispatch on the engine's call stack, which ends
       long before the frame limit does */
    static int nested = 0;
    if (nested >= 100) {
        xs_runtime_error(vm_current_span(vm), "StackOverflow", NULL,
                         "stack overflow: callbacks nested too deep");
        return value_incref(XS_NULL_VAL);
    }
#endif

    for (int i = 0; i < argc; i++) PUSH(value_incref(args[i]));

    int saved_fc = vm->frame_count;
    value_incref(fn);
    if (call_frame_push(vm, fn, argc)) {
        value_decref(fn);
        for (int i = 0; i < argc; i++) value_decref(POP());
        return value_incref(XS_NULL_VAL);
    }
    value_decref(fn);
    if (given && vm->frame_count > saved_fc) FRAME->args_given = given | (1ULL << 63);

    /* Run the callee to completion regardless of the JIT's single-step
       mode. Otherwise a JIT-driven step that triggers a callback (e.g.
       array.map) would only run one opcode of the callback before
       unwinding back to native code. */
    int saved_step = vm->single_step;
    vm->single_step = 0;
    int saved_stop = vm->unwind_stop;
    vm->unwind_stop = saved_fc;
#if defined(__wasm__)
    nested++;
#endif
    int rc = vm_dispatch(vm, saved_fc);
#if defined(__wasm__)
    nested--;
#endif
    vm->unwind_stop = saved_stop;
    vm->single_step = saved_step;
    if (rc != 0) return value_incref(XS_NULL_VAL);
    return POP();
}

/* Duration arithmetic: returns a fresh Value or NULL when the op can't
   apply. Mirrors the interp's eval_binop duration branch. */
static Value *vm_try_duration_op(Value *a, const char *op, Value *b) {
    int ad = VAL_TAG(a) == XS_DURATION;
    int bd = VAL_TAG(b) == XS_DURATION;
    if (!ad && !bd) return NULL;
    int as = VAL_TAG(a) == XS_INT || VAL_TAG(a) == XS_FLOAT;
    int bs = VAL_TAG(b) == XS_INT || VAL_TAG(b) == XS_FLOAT;
    int64_t lns = ad ? a->i : 0;
    int64_t rns = bd ? b->i : 0;
    double ascale = as ? (VAL_TAG(a) == XS_FLOAT ? a->f : (double)VAL_INT(a)) : 0.0;
    double bscale = bs ? (VAL_TAG(b) == XS_FLOAT ? b->f : (double)VAL_INT(b)) : 0.0;
    if (op[0]=='=' && op[1]=='=') return value_incref(ad && bd && lns == rns ? XS_TRUE_VAL : XS_FALSE_VAL);
    if (op[0]=='!' && op[1]=='=') return value_incref(!(ad && bd && lns == rns) ? XS_TRUE_VAL : XS_FALSE_VAL);
    if (ad && bd) {
        if (op[0]=='<' && op[1]=='\0') return value_incref(lns <  rns ? XS_TRUE_VAL : XS_FALSE_VAL);
        if (op[0]=='>' && op[1]=='\0') return value_incref(lns >  rns ? XS_TRUE_VAL : XS_FALSE_VAL);
        if (op[0]=='<' && op[1]=='=') return value_incref(lns <= rns ? XS_TRUE_VAL : XS_FALSE_VAL);
        if (op[0]=='>' && op[1]=='=') return value_incref(lns >= rns ? XS_TRUE_VAL : XS_FALSE_VAL);
        if (op[0]=='+' && op[1]=='\0') return xs_duration(lns + rns);
        if (op[0]=='-' && op[1]=='\0') return xs_duration(lns - rns);
        if (op[0]=='/' && op[1]=='\0') {
            if (rns == 0) {
                Span s = {0};
                xs_runtime_error(s, "division by zero", NULL, "cannot divide by zero");
                return value_incref(XS_NULL_VAL);
            }
            return xs_float((double)lns / (double)rns);
        }
        if (op[0]=='%' && op[1]=='\0') {
            if (rns == 0) {
                Span s = {0};
                xs_runtime_error(s, "modulo by zero", NULL, "cannot take modulo with zero divisor");
                return value_incref(XS_NULL_VAL);
            }
            return xs_duration(lns % rns);
        }
    }
    if (ad && bs && op[0]=='*' && op[1]=='\0') return xs_duration((int64_t)((double)lns * bscale));
    if (as && bd && op[0]=='*' && op[1]=='\0') return xs_duration((int64_t)(ascale * (double)rns));
    if (ad && bs && op[0]=='/' && op[1]=='\0') {
        if (bscale == 0.0) {
            Span s = {0};
            xs_runtime_error(s, "division by zero", NULL, "cannot divide by zero");
            return value_incref(XS_NULL_VAL);
        }
        return xs_duration((int64_t)((double)lns / bscale));
    }
    return NULL;
}

static Value *vm_try_struct_op(VM *vm, Value *a, const char *op, Value *b) {
    if (VAL_TAG(a) != XS_STRUCT_VAL || !a->st || !a->st->type_name) return NULL;
    /* look up the operator method from globals: stored by impl under the op name */
    Value *fn = map_get(vm->globals, op);
    if (!fn || (VAL_TAG(fn) != XS_CLOSURE && VAL_TAG(fn) != XS_FUNC && VAL_TAG(fn) != XS_NATIVE))
        return NULL;
    Value *args[2] = { a, b };
    return vm_invoke(vm, fn, args, 2);
}

/* True only if `a` and `b` have a sensible ordering: numeric/numeric,
   string/string, char/char, or array/array, tuple/tuple of identical tags.
   Without this guard, value_cmp's tag-comparison fallback would silently
   accept things like `bool < int`, which the interpreter rejects. */
static int vm_orderable_pair(Value *a, Value *b) {
    if (!a || !b) return 0;
    int ta = VAL_TAG(a), tb = VAL_TAG(b);
    int a_num = (ta == XS_INT || ta == XS_FLOAT || ta == XS_BIGINT);
    int b_num = (tb == XS_INT || tb == XS_FLOAT || tb == XS_BIGINT);
    if (a_num && b_num) return 1;
    if (ta == XS_STR   && tb == XS_STR)   return 1;
    if (ta == XS_CHAR  && tb == XS_CHAR)  return 1;
    if (ta == XS_ARRAY && tb == XS_ARRAY) return 1;
    if (ta == XS_TUPLE && tb == XS_TUPLE) return 1;
    if (ta == XS_DURATION && tb == XS_DURATION) return 1;
    return 0;
}

static Value *vm_try_dunder(VM *vm, Value *obj, const char *dunder, Value *other) {
    if (VAL_TAG(obj) != XS_MAP) return NULL;
    Value *fn = map_get(obj->map, dunder);
    if (!fn) {
        Value *methods = map_get_lit(obj->map, "__methods");
        if (methods && VAL_TAG(methods) == XS_MAP)
            fn = map_get(methods->map, dunder);
    }
    if (!fn || (VAL_TAG(fn) != XS_CLOSURE && VAL_TAG(fn) != XS_NATIVE)) return NULL;
    Value *args[2] = { obj, other };
    return vm_invoke(vm, fn, args, 2);
}

/* Try an operator method (e.g. "+", "-") on an instance-shaped map.
   Structs compiled with OP_MAKE_INST live as maps tagged with __type; the
   operator impl is registered on the class global's __methods. */
static Value *vm_try_map_op(VM *vm, Value *a, const char *op, Value *b) {
    if (VAL_TAG(a) != XS_MAP || !a->map) return NULL;
    Value *type = map_get_lit(a->map, "__type");
    if (!type || VAL_TAG(type) != XS_STR || !type->s) return NULL;
    Value *cls = map_get(vm->globals, type->s);
    if (!cls || (VAL_TAG(cls) != XS_MAP && VAL_TAG(cls) != XS_MODULE) || !cls->map) return NULL;
    Value *methods = map_get_lit(cls->map, "__methods");
    if (!methods || VAL_TAG(methods) != XS_MAP) return NULL;
    Value *fn = map_get(methods->map, op);
    if (!fn || (VAL_TAG(fn) != XS_CLOSURE && VAL_TAG(fn) != XS_FUNC && VAL_TAG(fn) != XS_NATIVE))
        return NULL;
    Value *args[2] = { a, b };
    return vm_invoke(vm, fn, args, 2);
}

/* Per-opcode execution histogram, populated only when XS_VM_OPCOUNTS=1.
 * Atexit handler dumps a sorted top-N so you can see exactly where each
 * benchmark spends its dispatch cycles. Cost when disabled is one
 * never-taken branch per dispatched opcode. */
static int g_opcounts_enabled = -1;
static uint64_t g_opcounts[OP__MAX];
static uint64_t g_opcounts_jit_step[OP__MAX];   /* subset dispatched via single_step */

static void vm_opcounts_dump(void) {
    uint64_t total = 0, total_jit = 0;
    for (int i = 0; i < OP__MAX; i++) {
        total     += g_opcounts[i];
        total_jit += g_opcounts_jit_step[i];
    }
    if (total == 0) return;
    fprintf(stderr, "xs vm opcounts: %llu ops dispatched"
            " (%llu via JIT single-step, %llu in pure VM)\n",
            (unsigned long long)total, (unsigned long long)total_jit,
            (unsigned long long)(total - total_jit));
    typedef struct { int op; uint64_t n; } Row;
    Row rows[OP__MAX];
    for (int i = 0; i < OP__MAX; i++) { rows[i].op = i; rows[i].n = g_opcounts[i]; }
    /* selection sort top-20; we only need the top of the list */
    for (int i = 0; i < 20 && i < OP__MAX; i++) {
        int best = i;
        for (int j = i + 1; j < OP__MAX; j++)
            if (rows[j].n > rows[best].n) best = j;
        Row tmp = rows[i]; rows[i] = rows[best]; rows[best] = tmp;
        if (rows[i].n == 0) break;
    }
    for (int i = 0; i < 20; i++) {
        if (rows[i].n == 0) break;
        const char *nm = bytecode_op_name((Opcode)rows[i].op);
        fprintf(stderr, "  %-18s %12llu  (%5.2f%%)\n",
                nm ? nm : "?", (unsigned long long)rows[i].n,
                100.0 * rows[i].n / total);
    }
    if (total_jit > 0) {
        fprintf(stderr, "xs vm opcounts (JIT single-step residue):\n");
        Row jrows[OP__MAX];
        for (int i = 0; i < OP__MAX; i++) {
            jrows[i].op = i; jrows[i].n = g_opcounts_jit_step[i];
        }
        for (int i = 0; i < 20 && i < OP__MAX; i++) {
            int best = i;
            for (int j = i + 1; j < OP__MAX; j++)
                if (jrows[j].n > jrows[best].n) best = j;
            Row tmp = jrows[i]; jrows[i] = jrows[best]; jrows[best] = tmp;
            if (jrows[i].n == 0) break;
        }
        for (int i = 0; i < 20; i++) {
            if (jrows[i].n == 0) break;
            const char *nm = bytecode_op_name((Opcode)jrows[i].op);
            fprintf(stderr, "  %-18s %12llu  (%5.2f%%)\n",
                    nm ? nm : "?", (unsigned long long)jrows[i].n,
                    100.0 * jrows[i].n / total_jit);
        }
    }
}

static void vm_opcounts_init(void) {
    if (g_opcounts_enabled >= 0) return;
    const char *env = getenv("XS_VM_OPCOUNTS");
    g_opcounts_enabled = (env && *env && env[0] != '0') ? 1 : 0;
    if (g_opcounts_enabled) atexit(vm_opcounts_dump);
}

int vm_run(VM *vm, XSProto *proto) {
    xs_limits_reset();
    vm_opcounts_init();
    g_vm_for_invoke = vm;
    g_plugin_vm = vm;
    XSClosure *top_cl    = xs_malloc(sizeof *top_cl);
    top_cl->proto        = proto; proto->refcount++;
    top_cl->upvalues     = NULL;
    top_cl->refcount     = 1;
    top_cl->globals      = vm->globals;
    Value *top_val       = xs_malloc(sizeof *top_val);
    top_val->tag = XS_CLOSURE;
    top_val->refcount    = 1;
    top_val->cl          = top_cl;

    /* Ensure frames is allocated. Plugin loads create a freshly-zeroed VM
       (via memset), so frames is NULL until grown; the first frame push
       would otherwise deref a null pointer. */
    if (vm->frame_count >= vm->frames_cap) {
        vm_grow_frames(vm);
    }
    CallFrame *frame     = &vm->frames[vm->frame_count++];
    frame->closure_val   = top_val;
    frame->ip            = proto->chunk.code;
    frame->base          = vm->sp;
    frame->try_depth     = 0;
    frame->args_given    = ~0ULL;
    for (int i = 0; i < proto->nlocals; i++) PUSH(xs_null());

    return vm_dispatch(vm, 0);
}

/* Cache `frame->closure_val->cl->proto` and its constants/code pointers
 * in locals so the hot opcodes (PUSH_CONST, LOAD_GLOBAL, LOAD_FIELD,
 * METHOD_CALL) skip a four-pointer chase per dispatch. Refreshed
 * whenever `frame` is reassigned (CALL push, RETURN pop, throw unwind).
 * NULL slots are safe -- only the opcodes that read them hold a valid
 * frame, and they re-read after frame mutations. */
#define VM_REFRESH_PROTO_LOCALS() do {                              \
    if (vm->frame_count > 0 && frame->closure_val                   \
        && frame->closure_val->cl                                   \
        && frame->closure_val->cl->proto) {                         \
        XSProto *_p   = frame->closure_val->cl->proto;              \
        cur_proto     = _p;                                         \
        cur_chunk     = &_p->chunk;                                 \
        cur_consts    = _p->chunk.consts;                           \
    } else {                                                        \
        cur_proto     = NULL;                                       \
        cur_chunk     = NULL;                                       \
        cur_consts    = NULL;                                       \
    }                                                               \
} while (0)

/* A new instance of a struct or class: the fields with their defaults, in
   declaration order (so it prints like the interpreter's), and the
   type's methods behind them. */
static Value *vm_new_instance(Value *cls) {
    Value *inst = xs_map_new();
    Value *fields = map_get_lit(cls->map, "__fields");
    if (fields && VAL_TAG(fields) == XS_MAP) {
        XSMap *fm = fields->map;
        for (int oi = 0; oi < fm->len; oi++) {
            int j = fm->order[oi];
            if (j < 0 || j >= fm->cap || !fm->keys[j]) continue;
            Value *fv = fm->vals[j];
            /* mutable defaults are templates: cloned, so two instances
               don't share the same array or map */
            if (fv && (VAL_TAG(fv) == XS_ARRAY || VAL_TAG(fv) == XS_MAP)) {
                Value *cv = value_copy(fv);
                map_set(inst->map, fm->keys[j], cv);
                value_decref(cv);
            } else {
                map_set(inst->map, fm->keys[j], fv);
            }
        }
    }
    map_set_proto(inst->map, map_get_lit(cls->map, "__methods"));
    return inst;
}

/* a loop over a map goes by its keys, in the order they were added; over
   a Set or a Stack, by the values in it */
static __attribute__((noinline)) Value *iter_map_len(Value *m) {
    Value *items = collection_items(m);
    if (!items) items = m;
    return xs_int(VAL_TAG(items) == XS_ARRAY ? items->arr->len : items->map->len);
}

/* a loop over something with nothing to go through */
static __attribute__((noinline)) Value *iter_bad_len(VM *vm, Value *v) {
    char *s = value_str(v);
    xs_runtime_error(vm_current_span(vm), "TypeError", NULL,
                     "for-in expected an iterable, got %s", s);
    free(s);
    return xs_int(0);
}

static __attribute__((noinline)) Value *iter_map_item(Value *m, int64_t i, int want_pairs) {
    Value *items = collection_items(m);
    if (items) m = items;
    if (VAL_TAG(m) == XS_ARRAY)
        return value_incref(i >= 0 && i < m->arr->len ? m->arr->items[i] : XS_NULL_VAL);
    if (i < 0 || i >= m->map->len) return value_incref(XS_NULL_VAL);
    int j = m->map->order[i];
    if (j < 0 || j >= m->map->cap || !m->map->keys[j]) return value_incref(XS_NULL_VAL);
    Value *k = xs_str(m->map->keys[j]);
    if (!want_pairs) return k;
    Value *t = xs_tuple_new();
    array_push(t->arr, k);
    array_push(t->arr, m->map->vals[j] ? m->map->vals[j] : XS_NULL_VAL);
    value_decref(k);
    return t;
}

/* impl Trait for Cls: mark the class as having it, for `is`, and give it
   the trait's default methods it doesn't define itself */
static __attribute__((noinline)) void vm_trait_apply(Value *cls, Value *trait) {
    if ((VAL_TAG(cls) != XS_MAP && VAL_TAG(cls) != XS_MODULE) ||
        (VAL_TAG(trait) != XS_MAP && VAL_TAG(trait) != XS_MODULE)) return;
    Value *methods  = map_get_lit(cls->map, "__methods");
    Value *defaults = map_get_lit(trait->map, "__defaults");
    Value *name     = map_get_lit(trait->map, "__name");
    if (!methods || VAL_TAG(methods) != XS_MAP) return;
    if (name && VAL_TAG(name) == XS_STR) {
        char mark[160];
        snprintf(mark, sizeof mark, "__is_%s", name->s);
        map_set(methods->map, mark, XS_TRUE_VAL);
    }
    if (!defaults || VAL_TAG(defaults) != XS_MAP) return;
    XSMap *dm = defaults->map;
    for (int j = 0; j < dm->cap; j++)
        if (dm->keys[j] && !map_get(methods->map, dm->keys[j]))
            map_set(methods->map, dm->keys[j], dm->vals[j]);
}

/* {1: x}: keys are strings, as m[1] = x makes them */
static __attribute__((noinline)) void map_set_by_value(XSMap *m, Value *k, Value *v) {
    char *ks = value_str(k);
    map_set(m, ks, v);
    free(ks);
}

/* how many leading arguments a function can't do without */
static int proto_min_args(XSProto *p) {
    int min = p->arity < 0 ? -(p->arity + 1) : p->arity;
    for (int i = 0; i < p->chunk.len; i++) {
        Instruction in = p->chunk.code[i];
        if (INSTR_OPCODE(in) == OP_ARG_GIVEN && (int)INSTR_A(in) < min) min = (int)INSTR_A(in);
    }
    return min;
}

/* Cls(args) outside OP_CALL: the instance, with init already run */
static Value *vm_construct(VM *vm, Value *cls, Value **args, int argc, uint64_t given) {
    Value *inst = vm_new_instance(cls);
    Value *name = map_get_lit(cls->map, "__name");
    if (name) map_set(inst->map, "__type", name);
    Value *bases = map_get_lit(cls->map, "__bases");
    if (bases) map_set(inst->map, "__bases", bases);
    Value *init = map_get_lit(inst->map, "init");
    if (!init || !value_is_callable(init)) {
        Value *fields = map_get_lit(cls->map, "__fields");
        for (int oi = 0, fi = 0; fields && oi < fields->map->len && fi < argc; oi++) {
            int j = fields->map->order[oi];
            if (j < 0 || j >= fields->map->cap || !fields->map->keys[j]) continue;
            map_set(inst->map, fields->map->keys[j], args[fi++]);
        }
        return inst;
    }
    if (VAL_TAG(init) == XS_CLOSURE && init->cl->proto->arity > 0 &&
        (argc >= init->cl->proto->arity ||
         (!given && argc + 1 < proto_min_args(init->cl->proto)))) {
        int want = init->cl->proto->arity - 1;
        xs_runtime_error(vm_current_span(vm), "type mismatch", NULL,
            "init for '%s' expected %d arg%s, got %d",
            name && VAL_TAG(name) == XS_STR ? name->s : "<class>",
            want, want == 1 ? "" : "s", argc);
        value_decref(inst);
        return value_incref(XS_NULL_VAL);
    }
    Value **full = xs_malloc((size_t)(argc + 1) * sizeof(Value *));
    full[0] = value_incref(inst);
    for (int i = 0; i < argc; i++) full[i + 1] = value_incref(args[i]);
    Value *r = vm_invoke_public_given(vm, init, full, argc + 1, given ? (given << 1) | 1 : 0);
    if (r) value_decref(r);
    for (int i = 0; i <= argc; i++) value_decref(full[i]);
    free(full);
    return inst;
}

/* a decorated function found by name on a module or an instance */
static Value *vm_call_wrapped(VM *vm, Value *wrap, Value *self, Value **args, int argc) {
    extern Value *wrap_call_dispatch(Interp *, Value *, Value **, int);
    (void)vm;
    Value *inner = map_get_lit(wrap->map, "_wrap_fn");
    int with_self = inner && VAL_TAG(inner) == XS_CLOSURE && inner->cl->proto->takes_self;
    Value **full = xs_malloc((size_t)(argc + 1) * sizeof(Value *));
    int n = 0;
    if (with_self) full[n++] = self;
    for (int i = 0; i < argc; i++) full[n++] = args[i];
    for (int i = 0; i < n; i++) value_incref(full[i]);
    value_incref(wrap);
    Value *r = wrap_call_dispatch(NULL, wrap, full, n);
    value_decref(wrap);
    for (int i = 0; i < n; i++) value_decref(full[i]);
    free(full);
    return r ? r : value_incref(XS_NULL_VAL);
}

/* Line the arguments of a call up with p's parameters: pos[0..npos) in
   order, then the name/value pairs in kw. Returns new references, null
   for the ones left out; *given gets a bit for each that was passed.
   skip: parameters before the ones pos starts at (self). */
static Value **bind_kw(XSProto *p, int skip, Value **pos, int npos,
                       Value **kw, int nkw, int *n_out, uint64_t *given) {
    int fixed = (p->is_variadic ? p->n_params - 1 : p->n_params) - skip;
    if (fixed < 0) fixed = 0;
    int extra = p->is_variadic && npos > fixed ? npos - fixed : 0;
    Value **out = xs_calloc((size_t)(fixed + extra) + 1, sizeof(Value *));
    uint64_t g = 0;
    for (int i = 0; i < npos && i < fixed + extra; i++) {
        out[i] = value_incref(pos[i]);
        if (i < 62) g |= 1ULL << i;
    }
    for (int k = 0; k < nkw; k++) {
        Value *name = kw[k * 2];
        if (!name || VAL_TAG(name) != XS_STR) continue;
        for (int i = 0; i < fixed; i++) {
            if (!p->param_names[i + skip] || strcmp(p->param_names[i + skip], name->s) != 0) continue;
            if (out[i]) value_decref(out[i]);
            out[i] = value_incref(kw[k * 2 + 1]);
            if (i < 62) g |= 1ULL << i;
            break;
        }
    }
    for (int i = 0; i < fixed + extra; i++)
        if (!out[i]) out[i] = value_incref(XS_NULL_VAL);
    *n_out = fixed + extra;
    *given = g;
    return out;
}

/* Cls(a, b: 2) */
static Value *vm_construct_kw(VM *vm, Value *cls, Value **pos, int npos, Value **kw, int nkw) {
    Value *methods = map_get_lit(cls->map, "__methods");
    Value *init = methods && VAL_TAG(methods) == XS_MAP ? map_get_lit(methods->map, "init") : NULL;
    if (init && VAL_TAG(init) == XS_CLOSURE && init->cl->proto->param_names) {
        int n; uint64_t given;
        Value **args = bind_kw(init->cl->proto, 1, pos, npos, kw, nkw, &n, &given);
        /* bit 62 keeps the mask from looking like "all given" */
        Value *inst = vm_construct(vm, cls, args, n, given | (1ULL << 61));
        for (int i = 0; i < n; i++) value_decref(args[i]);
        free(args);
        return inst;
    }
    Value *inst = vm_construct(vm, cls, pos, npos, 0);
    for (int k = 0; !init && k < nkw && VAL_TAG(inst) == XS_MAP; k++)
        if (VAL_TAG(kw[k * 2]) == XS_STR) map_set(inst->map, kw[k * 2]->s, kw[k * 2 + 1]);
    return inst;
}

/* a call of something that isn't a function: raise it, and leave a value
   where the result would be */
static __attribute__((noinline)) void vm_not_callable(VM *vm, int argc) {
    for (int i = 0; i < argc; i++) value_decref(POP());
    Value *callee = POP();
    char *repr = value_repr(callee);
    xs_runtime_error(vm_current_span(vm), "not a function: cannot call this", NULL,
                     "value of type '%s' is not callable (got %s)", value_type_str(callee), repr);
    free(repr);
    value_decref(callee);
    PUSH(value_incref(XS_NULL_VAL));
}

/* f(a, b: 2). Stack: callee, the positional arguments, then a name and a
   value for each named one. */
static __attribute__((noinline)) int vm_call_kw(VM *vm, int nargs, int nkw) {
    Value **kw  = vm->sp - 2 * nkw;
    Value **pos = kw - nargs;
    Value *callee = value_incref(pos[-1]);
    Value *inner = callee;
    if (VAL_TAG(callee) == XS_MAP && map_get_lit(callee->map, "_wrap_kind"))
        inner = map_get_lit(callee->map, "_wrap_fn");
    int n = 0, rc = 0;
    uint64_t given = 0;
    Value **args = NULL, *result = NULL;
    if (inner && VAL_TAG(inner) == XS_CLOSURE && inner->cl->proto->param_names)
        args = bind_kw(inner->cl->proto, 0, pos, nargs, kw, nkw, &n, &given);
    else if (VAL_TAG(callee) == XS_MAP && map_get_lit(callee->map, "__fields"))
        result = vm_construct_kw(vm, callee, pos, nargs, kw, nkw);
    if (!args && !result) {
        /* no parameter names to go by (a native): the positional ones */
        args = xs_malloc((size_t)(nargs + 1) * sizeof(Value *));
        for (n = 0; n < nargs; n++) args[n] = value_incref(pos[n]);
    }
    for (int i = 0; i < 2 * nkw + nargs + 1; i++) value_decref(POP());
    if (result) {
        PUSH(result);
    } else if (VAL_TAG(callee) == XS_CLOSURE) {
        for (int i = 0; i < n; i++) PUSH(value_incref(args[i]));
        int depth = vm->frame_count;
        rc = call_frame_push(vm, callee, n);
        if (!rc && given && vm->frame_count > depth) FRAME->args_given = given | (1ULL << 63);
    } else if (value_is_callable(callee)) {
        Value *call_value(struct Interp *i, Value *callee, Value **args, int argc, const char *label);
        Value *r = call_value(NULL, callee, args, n, "call");
        PUSH(r ? r : value_incref(XS_NULL_VAL));
    } else {
        PUSH(value_incref(callee));
        vm_not_callable(vm, 0);
    }
    for (int i = 0; args && i < n; i++) value_decref(args[i]);
    free(args);
    value_decref(callee);
    return rc;
}

/* Whether an instance is of a type: its own, one it inherits from, or a
   trait either implements (OP_TRAIT_APPLY marks the method map). */
int vm_inst_is(Value *inst, const char *type) {
    char mark[160];
    snprintf(mark, sizeof mark, "__is_%s", type);
    Value *tn = map_get_lit(inst->map, "__type");
    if (!tn || VAL_TAG(tn) != XS_STR) return 0;
    if (strcmp(tn->s, type) == 0 || map_get(inst->map, mark)) return 1;
    Value *queue[64];
    int head = 0, tail = 0;
    Value *bases = map_get_lit(inst->map, "__bases");
    for (;;) {
        for (int b = 0; bases && VAL_TAG(bases) == XS_ARRAY && b < bases->arr->len && tail < 64; b++)
            queue[tail++] = bases->arr->items[b];
        if (head == tail) return 0;
        Value *base = queue[head++];
        bases = NULL;
        if (!base || VAL_TAG(base) != XS_MAP) continue;
        Value *name = map_get_lit(base->map, "__name");
        if (name && VAL_TAG(name) == XS_STR && strcmp(name->s, type) == 0) return 1;
        Value *methods = map_get_lit(base->map, "__methods");
        if (methods && VAL_TAG(methods) == XS_MAP && map_get(methods->map, mark)) return 1;
        bases = map_get_lit(base->map, "__bases");
    }
}

/* the method obj.name finds on a map, module or instance, or NULL */
static Value *vm_find_method(Value *obj, const char *name) {
    if ((VAL_TAG(obj) != XS_MAP && VAL_TAG(obj) != XS_MODULE) || !obj->map) return NULL;
    Value *fn = map_get(obj->map, name), *t;
    if (!fn && (t = map_get_lit(obj->map, "__methods")) && VAL_TAG(t) == XS_MAP)
        fn = map_get(t->map, name);
    if (!fn && (t = map_get_lit(obj->map, "__impl__")) && VAL_TAG(t) == XS_MAP)
        fn = map_get(t->map, name);
    return fn && (value_is_callable(fn) ||
                  (VAL_TAG(fn) == XS_MAP && map_get_lit(fn->map, "__fields"))) ? fn : NULL;
}

/* obj.name(args...) for a method built into the VM: those live in
   OP_METHOD_CALL, so run one */
static Value *vm_builtin_method(VM *vm, Value *obj, const char *name, Value **args, int argc) {
    if (argc > 200) argc = 200;
    XSProto *p = proto_new(name, argc + 1);
    p->nlocals = argc + 1;
    Value *ns = xs_str(name);
    int nk = chunk_add_const(&p->chunk, ns);
    value_decref(ns);
    for (int i = 0; i <= argc; i++) chunk_write(&p->chunk, MAKE_A(OP_LOAD_LOCAL, 0, (uint16_t)i));
    chunk_write(&p->chunk, MAKE_A(OP_METHOD_CALL, (uint8_t)argc, (uint16_t)nk));
    chunk_write(&p->chunk, MAKE_A(OP_RETURN, 0, 0));
    Span at = vm_current_span(vm);
    if (at.file) p->source_file = xs_strdup(at.file);
    for (int i = 0; i < p->chunk.len; i++) chunk_set_loc(&p->chunk, i, at.line, at.col);
    p->jit_tried = 1;
    XSClosure *cl = xs_calloc(1, sizeof *cl);
    cl->proto    = p;
    cl->refcount = 1;
    cl->globals  = vm->globals;
    Value *fn = xs_calloc(1, sizeof *fn);
    fn->tag = XS_CLOSURE;
    fn->refcount = 1;
    fn->cl  = cl;
    Value **full = xs_malloc((size_t)(argc + 1) * sizeof(Value *));
    full[0] = obj;
    for (int i = 0; i < argc; i++) full[i + 1] = args[i];
    Value *r = vm_invoke_public(vm, fn, full, argc + 1);
    free(full);
    value_decref(fn);
    return r;
}

/* the end of a `with` */
static Value *vm_close_native(Interp *ig, Value **a, int n) {
    if (n < 1 || !vm_find_method(a[0], "close")) return value_incref(XS_NULL_VAL);
    Value *name = xs_str("close"), *none = xs_array_new();
    Value *args[4] = { a[0], name, none, none };
    Value *r = vm_method_kw(ig, args, 4);
    value_decref(name);
    value_decref(none);
    return r;
}

/* obj.name(a, b: 2), compiled to __xs_method_kw(obj, "name", [a], ["b", 2]) */
static Value *vm_method_kw(Interp *ig, Value **a, int n) {
    (void)ig;
    VM *vm = g_vm_for_invoke;
    if (n < 4 || !vm) return value_incref(XS_NULL_VAL);
    Value *obj = a[0];
    const char *name = a[1]->s;
    Value **pos = a[2]->arr->items, **kw = a[3]->arr->items;
    int npos = a[2]->arr->len, nkw = a[3]->arr->len / 2;
    Value *fn = vm_find_method(obj, name);
    if (!fn) return vm_builtin_method(vm, obj, name, pos, npos);
    XSMap *m = obj->map;
    if (VAL_TAG(fn) == XS_MAP && map_get_lit(fn->map, "__fields"))
        return vm_construct_kw(vm, fn, pos, npos, kw, nkw);

    /* whether obj is self: as OP_METHOD_CALL decides it */
    int plain = VAL_TAG(obj) == XS_MODULE ||
        (!m->proto && !map_get_lit(m, "__type") && !map_get_lit(m, "__self"));
    Value *inner = VAL_TAG(fn) == XS_MAP ? map_get_lit(fn->map, "_wrap_fn") : fn;
    XSProto *p = inner && VAL_TAG(inner) == XS_CLOSURE ? inner->cl->proto : NULL;
    int with_self = !plain && (!p || p->takes_self);
    Value *self = map_get_lit(m, "__self");
    if (!self) self = obj;

    int na; uint64_t given = 0;
    Value **args;
    if (p && p->param_names) {
        args = bind_kw(p, with_self, pos, npos, kw, nkw, &na, &given);
        given |= 1ULL << 61;
    } else {
        args = xs_malloc((size_t)(npos + 1) * sizeof(Value *));
        for (na = 0; na < npos; na++) args[na] = value_incref(pos[na]);
    }
    if (with_self) {
        args = xs_realloc(args, (size_t)(na + 1) * sizeof(Value *));
        memmove(args + 1, args, (size_t)na * sizeof(Value *));
        args[0] = value_incref(self);
        na++;
        if (given) given = (given << 1) | 1;
    }
    value_incref(fn);
    Value *r;
    if (VAL_TAG(fn) == XS_CLOSURE) {
        r = vm_invoke_public_given(vm, fn, args, na, given);
    } else {
        Value *call_value(struct Interp *i, Value *callee, Value **args, int argc, const char *label);
        r = call_value(NULL, fn, args, na, name);
    }
    value_decref(fn);
    for (int i = 0; i < na; i++) value_decref(args[i]);
    free(args);
    return r ? r : value_incref(XS_NULL_VAL);
}

static void vm_drop_frame(VM *vm) {
    CallFrame *cf = &vm->frames[vm->frame_count - 1];
    upvalue_close_all(&vm->open_upvalues, cf->base);
    while (vm->sp > cf->base) {
        Value *v = POP();
        if (v) value_decref(v);
    }
    value_decref(cf->closure_val);
    vm->frame_count--;
}

/* The arguments of a perform, as the one value an arm starts with: itself
   when there's one, else all of them for __xs_eff_arg to pick from. */
static __attribute__((noinline)) Value *eff_pack_args(VM *vm, int n) {
    if (n == 0) return value_incref(XS_NULL_VAL);
    if (n == 1) return POP();
    Value *all = xs_array_new();
    for (int i = 0; i < n; i++) array_push(all->arr, vm->sp[i - n]);
    for (int i = 0; i < n; i++) value_decref(POP());
    Value *m = xs_map_new();
    map_take(m->map, "__eff_args", all);
    return m;
}

static Value *vm_eff_arg(Interp *ig, Value **a, int n) {
    (void)ig;
    int64_t i = n > 1 ? VAL_INT(a[1]) : 0;
    Value *all = VAL_TAG(a[0]) == XS_MAP ? map_get_lit(a[0]->map, "__eff_args") : NULL;
    if (!all) return value_incref(i == 0 ? a[0] : XS_NULL_VAL);
    return value_incref(i < all->arr->len ? all->arr->items[i] : XS_NULL_VAL);
}

/* The innermost handle in cf with an arm for `name`: its place on the try
   stack, or -1. The arms are right where its entry points: CATCH, then for
   each one DUP, its name, EQ and a jump to the next (NODE_HANDLE). */
static int frame_handler(CallFrame *cf, const char *name) {
    if (!cf->closure_val) return -1;
    XSChunk *ch = &cf->closure_val->cl->proto->chunk;
    for (int t = cf->try_depth - 1; t >= 0; t--) {
        TryEntry *te = &cf->try_stack[t];
        if (te->handle_local_base < 0) continue;
        Instruction *ip = te->catch_ip + 1, *end = ch->code + ch->len;
        while (ip + 3 < end && INSTR_OPCODE(ip[0]) == OP_DUP &&
               INSTR_OPCODE(ip[1]) == OP_PUSH_CONST && INSTR_OPCODE(ip[2]) == OP_EQ) {
            Value *k = ch->consts[INSTR_Bx(ip[1])];
            if (VAL_TAG(k) == XS_STR && strcmp(k->s, name) == 0) return t;
            ip += 4 + INSTR_sBx(ip[3]);
        }
    }
    return -1;
}

/* put the suspended body of a handle back on the stack, as it was when it
   performed */
static void eff_restore_body(VM *vm, EffectCont *cur) {
    if (vm->frames_cap < cur->frame_count) {
        vm->frames = realloc(vm->frames, (size_t)cur->frame_count * sizeof(CallFrame));
        memset(vm->frames + vm->frames_cap, 0,
               (size_t)(cur->frame_count - vm->frames_cap) * sizeof(CallFrame));
        vm->frames_cap = cur->frame_count;
    }
    frames_copy(vm->frames, cur->frames, cur->frame_count);
    vm->frame_count = cur->frame_count;
    eff_frames_ref(vm->frames, cur->handler_frame + 1, cur->frame_count, +1);
    g_xs_in_try += cur->tries;
    int lo = cur->stack_top_off, hi = cur->sp_off;
    if (lo < 0) lo = 0;
    if (hi < lo) hi = lo;
    eff_stack_restore(vm, lo, cur->stack_snapshot,
                      cur->stack_snapshot ? cur->snapshot_len : 0, hi);
}

/* An arm that resumed is waiting for what its resume gives: if it belongs
   to the handle at (frame, try_at, top), go back to it with value. */
static int eff_back_to_arm(VM *vm, int frame, int try_at, int top, Value *value) {
    for (int k = vm->eff_stack_count - 1; k >= 0; k--) {
        EffectCont *ec = &vm->eff_stack[k];
        if (!ec->valid || !ec->in_resume || ec->handler_frame != frame ||
            ec->handler_try != try_at || ec->stack_top_off != top) continue;
        if (vm->frames_cap < ec->arm_frame_count) {
            vm->frames = realloc(vm->frames, (size_t)ec->arm_frame_count * sizeof(CallFrame));
            memset(vm->frames + vm->frames_cap, 0,
                   (size_t)(ec->arm_frame_count - vm->frames_cap) * sizeof(CallFrame));
            vm->frames_cap = ec->arm_frame_count;
        }
        frames_copy(vm->frames, ec->arm_frames, ec->arm_frame_count);
        vm->frame_count = ec->arm_frame_count;
        eff_stack_restore(vm, ec->arm_local_base < 0 ? 0 : ec->arm_local_base,
                          ec->arm_stack_snapshot,
                          ec->arm_stack_snapshot ? ec->arm_snapshot_len : 0, ec->arm_sp_off);
        /* its next resume takes a new snapshot of the arm */
        ec->in_resume = 0;
        PUSH(value);
        return 1;
    }
    return 0;
}

static void eff_pop_cont(VM *vm) {
    EffectCont *cur = &vm->eff_stack[vm->eff_stack_count - 1];
    eff_cont_release_snapshot(cur);
    cur->valid = 0;
    vm->eff_stack_count--;
}

/* An error was caught outside these handles, so their arms are over */
static void eff_forget_past(VM *vm, int frame, int try_at) {
    while (vm->eff_stack_count > 0) {
        EffectCont *ec = &vm->eff_stack[vm->eff_stack_count - 1];
        if (ec->handler_frame < frame ||
            (ec->handler_frame == frame && ec->handler_try <= try_at)) break;
        eff_pop_cont(vm);
    }
}

/* The end of an arm; its value is on top of the stack. */
static __attribute__((noinline, cold)) void vm_effect_done(VM *vm) {
    Value *value = POP();
    if (vm->eff_stack_count == 0) { PUSH(value); return; }
    EffectCont *cur = &vm->eff_stack[vm->eff_stack_count - 1];
    struct HandleExit x = { value, FRAME->ip, cur->handler_frame, cur->handler_try,
                            cur->stack_top_off };
    if (cur->resumed) {
        /* the body ran to its end already */
        eff_pop_cont(vm);
        if (eff_back_to_arm(vm, x.frame, x.try_at, x.top, value)) return;
        /* what the body had half worked out when it performed (the 1 of
           `1 + perform A.n()`) is still there, where whatever the handle
           is part of expects its own operands */
        while (vm->sp > vm->stack + x.top) {
            Value *left = POP();
            if (left) value_decref(left);
        }
        PUSH(value);
        return;
    }
    /* Never resumed: put the body back where it performed and leave it the
       way an error would, through its defers and finallys and whatever
       natives are waiting on the C stack, with only this handle to stop
       it. */
    eff_restore_body(vm, cur);
    eff_pop_cont(vm);
    if (vm->n_exits == vm->cap_exits) {
        vm->cap_exits = vm->cap_exits ? vm->cap_exits * 2 : 4;
        vm->exits = xs_realloc(vm->exits, (size_t)vm->cap_exits * sizeof *vm->exits);
    }
    vm->exits[vm->n_exits++] = x;
    g_xs_pending_throw = value_incref(g_xs_handle_exit);
}

/* perform Eff.op(...): hand over to the nearest arm for it. Nonzero ends
   the dispatch, with the error where a spawned task keeps its own. */
static __attribute__((noinline, cold)) int vm_effect_call(VM *vm, int argc_eff, Value *name_v) {
    const char *eff_name = name_v->s;
    Value *eff_val = eff_pack_args(vm, argc_eff);

    /* A perform in the body of another handle's suspended one gets a
     * continuation of its own, so the outer's snapshot stays untouched
     * while the inner handler runs. */
    if (vm->eff_stack_count >= vm->eff_stack_cap) {
        int new_cap = vm->eff_stack_cap ? vm->eff_stack_cap * 2 : 8;
        vm->eff_stack = realloc(vm->eff_stack,
            (size_t)new_cap * sizeof(EffectCont));
        memset(vm->eff_stack + vm->eff_stack_cap, 0,
               (size_t)(new_cap - vm->eff_stack_cap) * sizeof(EffectCont));
        vm->eff_stack_cap = new_cap;
    }

    /* find handler (scan try stack) */
    int eff_handled = 0;
    for (int fi = vm->frame_count - 1; fi >= 0; fi--) {
        CallFrame *cf = &vm->frames[fi];
        int ht = cf->try_depth > 0 ? frame_handler(cf, eff_name) : -1;
        if (ht >= 0) {
            TryEntry *te = &cf->try_stack[ht];
            /* Capture frames + suspended-body stack slice now
             * that we know which handler matched. We snapshot
             * BEFORE the try entry is consumed, so resume can
             * re-enter the handler context (a second perform
             * inside the same handle still finds the same
             * try entry to dispatch on). The slice is
             * [te->stack_top, vm->sp): everything above the
             * handler frame's TRY_BEGIN sp belongs to the
             * suspended body and inner calls. The handler's
             * own frame stays untouched so closure mutations
             * the arm body performs persist past resume. */
            EffectCont *cur = &vm->eff_stack[vm->eff_stack_count++];
            cur->frame_count = vm->frame_count;
            /* the frames above the handler's move into the
               snapshot (the live stack drops them below) */
            cur->handler_frame = fi;
            cur->owns_frames = 1;
            if (cur->frames_cap < vm->frame_count) {
                cur->frames = realloc(cur->frames,
                    (size_t)vm->frame_count * sizeof(CallFrame));
                memset(cur->frames + cur->frames_cap, 0,
                       (size_t)(vm->frame_count - cur->frames_cap) * sizeof(CallFrame));
                cur->frames_cap = vm->frame_count;
            }
            frames_copy(cur->frames, vm->frames, vm->frame_count);
            /* The arm runs outside the handle, so without its
               entry and whatever was opened inside it. */
            cur->handler_try = ht;
            cur->tries = cf->try_depth - ht;
            for (int k = fi + 1; k < vm->frame_count; k++)
                cur->tries += vm->frames[k].try_depth;
            g_xs_in_try -= cur->tries;
            cf->try_depth = ht;
            cur->sp_off = (int)(vm->sp - vm->stack);
            cur->stack_top_off = (int)(te->stack_top - vm->stack);
            cur->arm_local_base = te->handle_local_base;
            cur->valid = 1;
            cur->in_resume = cur->resumed = 0;
            {
                int lo = cur->stack_top_off;
                int hi = cur->sp_off;
                if (lo < 0) lo = 0;
                if (hi < lo) hi = lo;
                int n = hi - lo;
                if (cur->snapshot_cap < n) {
                    cur->stack_snapshot = realloc(cur->stack_snapshot,
                        (size_t)n * sizeof(Value *));
                    cur->snapshot_cap = n;
                }
                for (int si = 0; si < n; si++) {
                    Value *sv = vm->stack[lo + si];
                    cur->stack_snapshot[si] =
                        sv ? value_incref(sv) : NULL;
                }
                cur->snapshot_len = n;
            }
            /* mirror into legacy single slot. */
            vm->eff_cont = *cur;
            vm->eff_cont.frames = NULL;
            vm->eff_cont.frames_cap = 0;
            vm->eff_cont.arm_frames = NULL;
            vm->eff_cont.arm_frames_cap = 0;
            vm->eff_cont.arm_frame_count = 0;
            vm->eff_cont.arm_stack_snapshot = NULL;
            vm->eff_cont.arm_snapshot_len = 0;
            vm->eff_cont.arm_snapshot_cap = 0;
            vm->eff_cont.stack_snapshot = NULL;
            vm->eff_cont.snapshot_cap = 0;
            vm->eff_cont.snapshot_len = 0;
            vm->eff_cont.valid = 0;

            /* DON'T truncate sp to te->stack_top: the memory
             * between there and sp_off is the suspended nested
             * frames' live local slots. Resume will rewind
             * cleanly via sp_off + the snapshot. */
            PUSH(eff_val);
            PUSH(value_incref(name_v));
            vm->frame_count = fi + 1;
            cf->ip = te->catch_ip;
            vm->step_unwound = 1;
            eff_handled = 1;
            break;
        }
    }
    if (!eff_handled) {
        if (vm->is_thread_worker) {
            /* Spawn worker has no access to the parent's
               handler stack. Surface the unhandled effect as a
               throw so `await` can rethrow it on the awaiter
               (where a handler may exist). */
            Value *err = xs_map_new();
            Value *kind = xs_str("UnhandledEffect");
            map_set(err->map, "kind", kind); value_decref(kind);
            Value *msg = xs_str("effect performed in spawn worker without an in-thread handler");
            map_set(err->map, "message", msg); value_decref(msg);
            map_set(err->map, "effect", eff_val);
            vm->uncaught_thread_exc = err;
            return 1;
        }
        value_decref(eff_val);
        xs_runtime_error(vm_current_span(vm), "UnhandledEffect",
                         "perform it inside a `handle` with an arm for it",
                         "unhandled effect: %s", eff_name);
        PUSH(value_incref(XS_NULL_VAL));
    }
    return 0;
}

static __attribute__((noinline, cold)) void vm_effect_resume(VM *vm) {
    Value *resume_val = POP();
    EffectCont *cur = NULL;
    if (vm->eff_stack_count > 0) {
        cur = &vm->eff_stack[vm->eff_stack_count - 1];
        if (!cur->valid) cur = NULL;
    }
    if (cur) {
        /* First resume in this arm body: snapshot the arm's
         * current frames + stack so a later HANDLE_BODY_END
         * can return body's value here. The body snapshot
         * (cur->frames / stack_snapshot) is left intact so a
         * second resume after the body returns can replay it
         * fresh -- multi-shot resume is just multiple replays
         * of the same captured continuation. */
        if (!cur->in_resume) {
            cur->arm_frame_count = vm->frame_count;
            if (cur->arm_frames_cap < vm->frame_count) {
                cur->arm_frames = realloc(cur->arm_frames,
                    (size_t)vm->frame_count * sizeof(CallFrame));
                memset(cur->arm_frames + cur->arm_frames_cap, 0,
                       (size_t)(vm->frame_count - cur->arm_frames_cap) * sizeof(CallFrame));
                cur->arm_frames_cap = vm->frame_count;
            }
            frames_copy(cur->arm_frames, vm->frames, vm->frame_count);
            cur->arm_sp_off = (int)(vm->sp - vm->stack);
            /* Capture the in-handle slice [arm_local_base,
             * arm_sp_off) -- arm-state and body-inside-handle
             * locals + the eval stack. Locals at lower
             * indices are outer-frame state and stay shared
             * across resume so inner arms can mutate them
             * persistently (see vm.h/EffectCont). */
            int lo = cur->arm_local_base;
            if (lo < 0) lo = 0;
            int hi = cur->arm_sp_off;
            if (hi < lo) hi = lo;
            int n = hi - lo;
            if (cur->arm_snapshot_cap < n) {
                cur->arm_snapshot_cap = n;
                cur->arm_stack_snapshot = realloc(cur->arm_stack_snapshot,
                    (size_t)n * sizeof(Value *));
            }
            for (int si = 0; si < n; si++) {
                Value *v = vm->stack[lo + si];
                cur->arm_stack_snapshot[si] = v ? value_incref(v) : NULL;
            }
            cur->arm_snapshot_len = n;
            cur->in_resume = 1;
        }
        cur->resumed = 1;

        eff_restore_body(vm, cur);
        PUSH(resume_val);
    } else {
        PUSH(resume_val);
    }
}

/* The body of a handle ran to its end. If a resume in one of its arms got
   it there, the arm carries on with the body's value. */
static __attribute__((noinline, cold)) void vm_handle_body_end(VM *vm) {
    if (vm->eff_stack_count == 0) return;
    Value *v = POP();
    *vm->sp = NULL;
    if (!eff_back_to_arm(vm, vm->frame_count - 1, FRAME->try_depth,
                         (int)(vm->sp - vm->stack), v)) PUSH(v);
}

/* left is t, t the name of a type or one of the shapes patterns ask for */
static __attribute__((noinline)) int vm_is(Value *left, const char *t) {
    int match = 0;
    int known = value_is_type(left, t);
    if (known >= 0) match = known;
    /* shape predicates used by the match-pattern compiler.
       Slice patterns ([a, b]) only match arrays; tuple
       patterns ((a, b)) only match tuples. Without this
       strictness `match (1,2) { [a,b] => ... }` would
       spuriously fire on a tuple subject. */
    else if (strcmp(t, "<array-like>") == 0)
        match = (VAL_TAG(left) == XS_ARRAY);
    else if (strcmp(t, "<tuple-like>") == 0)
        match = (VAL_TAG(left) == XS_TUPLE);
    else if (strcmp(t, "<map-like>") == 0)
        match = (VAL_TAG(left) == XS_MAP || VAL_TAG(left) == XS_MODULE ||
                 VAL_TAG(left) == XS_STRUCT_VAL || VAL_TAG(left) == XS_INST);
    else if (VAL_TAG(left) == XS_STRUCT_VAL && left->st) match = (strcmp(left->st->type_name, t) == 0);
    else if (VAL_TAG(left) == XS_ENUM_VAL && left->en) match = (strcmp(left->en->type_name, t) == 0);
    else if (VAL_TAG(left) == XS_INST && left->inst && left->inst->class_) {
        XSClass *c = left->inst->class_;
        XSClass *stack[64]; int sp = 0;
        stack[sp++] = c;
        while (sp > 0) {
            XSClass *cur = stack[--sp];
            if (cur && cur->name && strcmp(cur->name, t) == 0) {
                match = 1; break;
            }
            if (cur)
                for (int b = 0; b < cur->nbases && sp < 64; b++)
                    if (cur->bases[b]) stack[sp++] = cur->bases[b];
        }
    }
    /* vm-side classes live as XS_MAP{__type, __bases}: each
       entry in __bases is a class-def map with __name and
       its own __bases. Walk transitively so `puppy is Animal`
       sees Dog -> Animal. Cap at 64 to dodge cycles in the
       rare case the runtime mis-builds the chain. */
    else if (VAL_TAG(left) == XS_MAP && left->map)
        match = vm_inst_is(left, t);
    return match;
}

/* vm_unwind_pending for that */
static int vm_unwind_to_handle(VM *vm) {
    if (vm->n_exits == 0) { g_xs_pending_throw = NULL; return 0; }
    struct HandleExit x = vm->exits[vm->n_exits - 1];
    for (;;) {
        if (vm->frame_count <= vm->unwind_stop) return 1;   /* further down */
        CallFrame *cf = &vm->frames[vm->frame_count - 1];
        int here = vm->frame_count - 1 == x.frame, finally = 0;
        while (cf->try_depth > (here ? x.try_at : 0) && !finally) {
            TryEntry *te = &cf->try_stack[--cf->try_depth];
            if (g_xs_in_try > 0) g_xs_in_try--;
            if (te->handle_local_base != TRY_FINALLY) continue;
            while (vm->sp > te->stack_top) value_decref(POP());
            PUSH(g_xs_pending_throw);    /* it throws this again when done */
            cf->ip = te->catch_ip;
            finally = 1;
        }
        if (finally) break;
        if (here) {
            vm->n_exits--;
            if (eff_back_to_arm(vm, x.frame, x.try_at, x.top, x.value)) break;
            while (vm->sp > vm->stack + x.top) {
                Value *v = POP();
                if (v) value_decref(v);
            }
            PUSH(x.value);
            cf->ip = x.ip;
            break;
        }
        if (cf->defer_depth > 0) {
            vm->pending_throw_frame = vm->frame_count - 1;
            if (vm->pending_throw_exc) value_decref(vm->pending_throw_exc);
            vm->pending_throw_exc = g_xs_pending_throw;
            cf->defer_return_ip = cf->ip;
            vm_enter_defer(vm, cf);
            break;
        }
        vm_drop_frame(vm);
    }
    g_xs_pending_throw = NULL;
    if (vm->single_step) {
        vm->step_unwound = 1;
        vm->step_yielded = 1;
        return 2;
    }
    return 0;
}

/* A throw queued by xs_runtime_error (from an arithmetic op, a builtin,
   a resource limit) is drained before the next opcode is fetched, with
   the same unwind OP_THROW does. Kept out of vm_dispatch: it is rare,
   and inlined it costs the hot loop registers.
   Returns 0: landed in a handler (catch or defer), carry on there;
           1: nothing caught it, vm_dispatch returns 1;
           2: landed in a handler while single-stepping, vm_dispatch
              returns 0 before the handler runs. */
__attribute__((noinline, cold))
static int vm_unwind_pending(VM *vm) {
    Value *exc = g_xs_pending_throw;
    if (exc == g_xs_handle_exit) return vm_unwind_to_handle(vm);
    g_xs_pending_throw = NULL;
    int handled = 0;
    /* Frames at unwind_stop and below belong to a vm_dispatch further up
       the C stack, waiting on the native that called us back. An error
       on its way to one of them is left pending: that dispatch takes it
       from there, once the C code in between has returned. */
    while (vm->frame_count > vm->unwind_stop) {
        CallFrame *cf = &vm->frames[vm->frame_count - 1];
        if (cf->try_depth > 0) {
            TryEntry *te = &cf->try_stack[--cf->try_depth];
            if (g_xs_in_try > 0) g_xs_in_try--;
            if (te->handle_local_base >= 0) continue;   /* a handle, not a catch */
            while (vm->sp > te->stack_top) value_decref(POP());
            PUSH(exc);
            cf->ip = te->catch_ip;
            eff_forget_past(vm, vm->frame_count - 1, cf->try_depth);
            g_xs_throw_from_runtime = 0;
            handled = 1;
            break;
        }
        /* a frame's defers run before the error leaves it */
        if (cf->defer_depth > 0) {
            vm->pending_throw_frame = vm->frame_count - 1;
            if (vm->pending_throw_exc) value_decref(vm->pending_throw_exc);
            vm->pending_throw_exc = exc;
            cf->defer_return_ip = cf->ip;
            vm_enter_defer(vm, cf);
            handled = 1;
            break;
        }
        vm_drop_frame(vm);
    }
    if (!handled && vm->unwind_stop > 0) {
        g_xs_pending_throw = exc;
        return 1;
    }
    if (!handled) {
        if (vm->is_thread_worker) {
            /* Capture for the spawn-thread's future to surface on await;
               otherwise stderr races between threads and an unjoined
               spawn would print every time. */
            vm->uncaught_thread_exc = exc;
            return 1;
        }
        extern int g_xs_runtime_error_count;
        if (!g_xs_throw_from_runtime) {
            char *s = value_str(exc);
            fprintf(stderr, "uncaught: %s\n", s);
            free(s);
            g_xs_runtime_error_count++;
        }
        value_decref(exc);
        g_xs_throw_from_runtime = 0;
        return 1;
    }
    /* Stepping one op at a time (compiled code driving us): the unwind is
       this step's work. Stop at the handler so the caller can hand its
       frame back before the handler runs; running its first op here would
       let compiled code carry on as if nothing had been thrown. */
    if (vm->single_step) {
        vm->step_unwound = 1;
        vm->step_yielded = 1;
        return 2;
    }
    return 0;
}

/* What `import name` gives: a module already there (declared, injected by
   a plugin, imported before), a standard one, or an installed package. */
static __attribute__((noinline, cold)) Value *vm_import(VM *vm, const char *name) {
    Value *mod = map_get(vm->globals, name);
    /* a builtin function can share a module's name; import means the module */
    if (mod && (VAL_TAG(mod) == XS_MAP || VAL_TAG(mod) == XS_MODULE)) return value_incref(mod);
    mod = stdlib_load_module(NULL, name);
    if (!mod) {
        char path[PATH_MAX];
        if (xs_package_path(name, path, sizeof path)) mod = vm_load_user_module_file(path);
    }
    if (!mod) {
        if (!g_xs_pending_throw) xs_import_error(name);
        return value_incref(XS_NULL_VAL);
    }
    map_set(vm->globals, name, mod);
    return mod;
}

/* one name out of `from module import { ... }`; takes mod */
static __attribute__((noinline, cold)) Value *vm_import_item(Value *mod, const char *item) {
    Value *v = NULL;
    if (VAL_TAG(mod) == XS_MAP || VAL_TAG(mod) == XS_MODULE) v = map_get(mod->map, item);
    if (v) value_incref(v);
    else if (VAL_TAG(mod) != XS_NULL) xs_import_item_error(item);
    value_decref(mod);
    return v ? v : value_incref(XS_NULL_VAL);
}

/* A function kept on a map itself is the answer whatever the method cache
   says, and two maps that land on the same address can hold different
   ones, so those never go in the cache and hide what is there. Modules
   live as long as the program and keep it. These stay out of vm_dispatch,
   where one more variable costs every opcode. */
static int map_holds_fn(Value *obj, const char *name) {
    if (VAL_TAG(obj) != XS_MAP) return 0;
    Value *own = map_get(obj->map, name);
    return own && (VAL_TAG(own) == XS_CLOSURE || VAL_TAG(own) == XS_NATIVE);
}

static __attribute__((noinline)) Value *map_ic_lookup(int site, int64_t tag, const char *name,
                                                      uint8_t *is_module, uint8_t *needs_self,
                                                      Value *obj) {
    if (map_holds_fn(obj, name)) return NULL;
    return ic_lookup_ex(site, tag, name, is_module, needs_self);
}

static __attribute__((noinline)) void map_ic_update(int site, int64_t tag, const char *name,
                                                    Value *fn, uint8_t is_module,
                                                    uint8_t needs_self, Value *obj) {
    if (!map_holds_fn(obj, name)) ic_update_ex(site, tag, name, fn, is_module, needs_self);
}

static int vm_dispatch(VM *vm, int stop_frame) {
    CallFrame   *frame      = FRAME;
    XSProto     *cur_proto  = NULL;
    XSChunk     *cur_chunk  = NULL;
    Value      **cur_consts = NULL;
    Instruction  instr;
    Opcode       op;
    const int    fast = !vm->single_step && !g_xs_limits_on && g_opcounts_enabled <= 0;
    VM_REFRESH_PROTO_LOCALS();
    for (;;) {
        /* Per-opcode resource-limit tick. Bails out through the same
           pending-throw path so try/catch can catch it. */
        if (XS_LIMITS_TICK()) {
            xs_runtime_error(vm_current_span(vm), "ResourceLimit", NULL,
                             "%s exceeded", xs_limits_exceeded_name());
        }
        /* If xs_runtime_error queued a throw (e.g. from an arithmetic
           op or builtin), drain it before fetching the next opcode and
           run the same unwind logic OP_THROW would. */
        if (__builtin_expect(g_xs_pending_throw != NULL, 0)) {
            int ur = vm_unwind_pending(vm);
            if (ur == 1) return 1;
            frame = FRAME; VM_REFRESH_PROTO_LOCALS();
            if (ur == 2) return 0;
            continue; /* re-enter loop at the handler */
        }
        instr = *frame->ip++;
        op = INSTR_OPCODE(instr);

        if (g_opcounts_enabled > 0) {
            g_opcounts[op]++;
            if (vm->single_step) g_opcounts_jit_step[op]++;
        }

    dispatch:
        switch (op) {

        case OP_NOP: break;

        case OP_PUSH_CONST:
            PUSH(value_incref(cur_consts[INSTR_Bx(instr)]));
            NEXT_FAST();
        case OP_PUSH_NULL:  PUSH(value_incref(XS_NULL_VAL));  NEXT_FAST();
        case OP_PUSH_TRUE:  PUSH(value_incref(XS_TRUE_VAL));  NEXT_FAST();
        case OP_PUSH_FALSE: PUSH(value_incref(XS_FALSE_VAL)); NEXT_FAST();
        case OP_POP:  value_decref(POP()); NEXT_FAST();
        case OP_DUP:  { Value *_top = PEEK(0); PUSH(value_incref(_top)); NEXT_FAST(); }

        case OP_LOAD_LOCAL: {
            Value *v = frame->base[INSTR_Bx(instr)];
            if (xs_is_smi(v)) { PUSH(v); NEXT_FAST(); }
            if (v == XS_DELETED_VAL) {
                xs_runtime_error(vm_current_span(vm), "NameError", NULL,
                                 "variable was deleted from this scope");
                PUSH(value_incref(XS_NULL_VAL)); /* placeholder; unwind pops it */
                break;
            }
            if (v == XS_UNSET_VAL) {
                xs_runtime_error(vm_current_span(vm), "not found in this scope", NULL,
                                 "name is not defined: used before its declaration ran");
                PUSH(value_incref(XS_NULL_VAL));
                break;
            }
            PUSH(value_incref(v ? v : XS_NULL_VAL));
            NEXT_FAST();
        }
        case OP_STORE_LOCAL: {
            int slot   = (int)INSTR_Bx(instr);
            Value *old = frame->base[slot];
            frame->base[slot] = POP();
            if (xs_is_smi(old)) NEXT_FAST();
            if (old && old != XS_DELETED_VAL && old != XS_UNSET_VAL) value_decref(old);
            NEXT_FAST();
        }
        case OP_DEL_LOCAL: {
            /* A = 1 marks a top-level slot reserved ahead of its
               declaration (see NODE_PROGRAM in the compiler) */
            int slot   = (int)INSTR_Bx(instr);
            Value *old = frame->base[slot];
            frame->base[slot] = INSTR_A(instr) ? XS_UNSET_VAL : XS_DELETED_VAL;
            if (old && old != XS_DELETED_VAL) value_decref(old);
            break;
        }
        case OP_LOAD_UPVALUE: {
            Value *uvv = *CL->upvalues[INSTR_Bx(instr)]->ptr;
            if (uvv == XS_UNSET_VAL) {
                /* a hoisted fn reading a top-level variable whose
                   declaration hasn't run, as the interpreter reports */
                xs_runtime_error(vm_current_span(vm), "not found in this scope", NULL,
                                 "name is not defined: used before its declaration ran");
                PUSH(value_incref(XS_NULL_VAL));
                break;
            }
            PUSH(value_incref(uvv));
            NEXT_FAST();
        }
        case OP_STORE_UPVALUE: {
            Upvalue *uv = CL->upvalues[INSTR_Bx(instr)];
            Value *old  = *uv->ptr;
            *uv->ptr    = POP();
            if (old && old != XS_UNSET_VAL && old != XS_DELETED_VAL) value_decref(old);
            break;
        }
        case OP_LOAD_GLOBAL: {
            XSChunk *chk = cur_chunk;
            int ip_idx = (int)(frame->ip - chk->code) - 1;
            if (__builtin_expect(ip_idx < 0 || ip_idx >= chk->len, 0)) {
                /* ip out of range (e.g., proto executing via cached
                   closure after reload) -- take the non-cached path. */
                const char *name = cur_consts[INSTR_Bx(instr)]->s;
                Value *v = map_get(frame_globals(vm, frame), name);
                PUSH(v ? value_incref(v) : value_incref(XS_NULL_VAL));
                break;
            }
            if (__builtin_expect(chk->ic == NULL, 0)) {
                chk->ic = xs_calloc((size_t)chk->len, sizeof(Value *));
                if (!chk->ic_version)
                    chk->ic_version = xs_calloc((size_t)chk->len,
                                                sizeof(uint64_t));
            }
            /* The field IC also writes to ic_version, but only when the
             * receiver is XS_INST -- different opcode at the same IP can
             * never happen, so the two never alias. The version field
             * for LOAD_GLOBAL means "global_version snapshot"; for
             * LOAD_FIELD it means "(cap << 32) | bucket". */
            Value *cached = chk->ic[ip_idx];
            if (__builtin_expect(cached != NULL
                && chk->ic_version[ip_idx] == vm->global_version, 1)) {
                PUSH(value_incref(cached));
                break;
            }
            const char *name = cur_consts[INSTR_Bx(instr)]->s;
            Value *v = map_get(frame_globals(vm, frame), name);
            if (!v) v = XS_NULL_VAL;
            if (chk->ic[ip_idx]) value_decref(chk->ic[ip_idx]);
            chk->ic[ip_idx] = value_incref(v);
            chk->ic_version[ip_idx] = vm->global_version;
            PUSH(value_incref(v));
            break;
        }
        case OP_STORE_GLOBAL: {
            vm->global_version++;
            XSMap *g = frame_globals(vm, frame);
            const char *name = cur_consts[INSTR_Bx(instr)]->s;
            Value *v = POP();
            /* Overload accumulation: if a user function with the same
               name is already bound and the new value is also a user
               function, merge them into an XS_OVERLOAD wrapper. We
               deliberately do NOT pull XS_NATIVE built-ins into the
               overload set: a user `fn sum(...)` should shadow the
               built-in `sum`, not co-exist with it (otherwise the
               arity-pick would route some calls back to the builtin). */
            if (VAL_TAG(v) == XS_CLOSURE || VAL_TAG(v) == XS_FUNC) {
                Value *existing = map_get(g, name);
                if (existing && VAL_TAG(existing) == XS_OVERLOAD) {
                    array_push(existing->overload, v);
                    value_decref(v);
                    break;
                }
                if (existing && (VAL_TAG(existing) == XS_FUNC ||
                                 VAL_TAG(existing) == XS_CLOSURE)) {
                    Value *oset = xs_overload_new();
                    array_push(oset->overload, existing);
                    array_push(oset->overload, v);
                    map_set(g, name, oset);
                    value_decref(oset);
                    value_decref(v);
                    break;
                }
            }
            map_set(g, name, v);
            value_decref(v);
            break;
        }

        case OP_ADD: {
            SMI_ARITH(__builtin_add_overflow);
            Value *b = POP(), *a = POP(); Value *r;
            if ((VAL_TAG(a) == XS_DURATION || VAL_TAG(b) == XS_DURATION)
                && (r = vm_try_duration_op(a, "+", b)) != NULL) {
                /* duration handled */
            } else if (VAL_TAG(a) == XS_INT && VAL_TAG(b) == XS_INT) {
                r = xs_safe_add(VAL_INT(a), VAL_INT(b));
            } else if ((VAL_TAG(a) == XS_INT || VAL_TAG(a) == XS_BIGINT) &&
                       (VAL_TAG(b) == XS_INT || VAL_TAG(b) == XS_BIGINT)) {
                r = xs_numeric_add(a, b);
            } else if (VAL_TAG(a) == XS_STR || VAL_TAG(b) == XS_STR) {
                r = xs_str_cat(a, b);
            } else if (VAL_TAG(a) == XS_ARRAY && VAL_TAG(b) == XS_ARRAY) {
                r = xs_array_new();
                for (int ai = 0; ai < a->arr->len; ai++) array_push(r->arr, a->arr->items[ai]);
                for (int bi = 0; bi < b->arr->len; bi++) array_push(r->arr, b->arr->items[bi]);
            } else if (VAL_TAG(a) == XS_MAP && (r = vm_try_dunder(vm, a, "__add__", b)) != NULL) {
            } else if (VAL_TAG(a) == XS_MAP && (r = vm_try_map_op(vm, a, "+", b)) != NULL) {
            } else if (VAL_TAG(a) == XS_STRUCT_VAL && (r = vm_try_struct_op(vm, a, "+", b)) != NULL) {
            /* mixed-type fallback when LHS is not an instance: let the
             * RHS's class handle the op. The receiver becomes b so the
             * user's method runs as `self.+(other_lhs)`; commutative
             * intent is on the user, but the call gets dispatched. */
            } else if (VAL_TAG(b) == XS_MAP && (r = vm_try_map_op(vm, b, "+", a)) != NULL) {
            } else if ((VAL_TAG(a) == XS_INT || VAL_TAG(a) == XS_FLOAT || VAL_TAG(a) == XS_BIGINT) &&
                       (VAL_TAG(b) == XS_INT || VAL_TAG(b) == XS_FLOAT || VAL_TAG(b) == XS_BIGINT)) {
                double av = VAL_TAG(a)==XS_INT?(double)VAL_INT(a):(VAL_TAG(a)==XS_BIGINT?bigint_to_double(a->bigint):a->f);
                double bv = VAL_TAG(b)==XS_INT?(double)VAL_INT(b):(VAL_TAG(b)==XS_BIGINT?bigint_to_double(b->bigint):b->f);
                r = xs_float(av + bv);
            } else {
                xs_runtime_error(vm_current_span(vm), "type mismatch", NULL,
                    "cannot add %s and %s",
                    value_type_str(a), value_type_str(b));
                r = value_incref(XS_NULL_VAL);
            }
            value_decref(a); value_decref(b); PUSH(r); break;
        }
        case OP_SUB: {
            SMI_ARITH(__builtin_sub_overflow);
            Value *b=POP(), *a=POP(); Value *r;
            if ((VAL_TAG(a) == XS_DURATION || VAL_TAG(b) == XS_DURATION)
                && (r = vm_try_duration_op(a, "-", b)) != NULL) {
                /* duration handled */
            } else if (VAL_TAG(a)==XS_INT && VAL_TAG(b)==XS_INT) {
                r = xs_safe_sub(VAL_INT(a), VAL_INT(b));
            } else if ((VAL_TAG(a)==XS_INT||VAL_TAG(a)==XS_BIGINT) && (VAL_TAG(b)==XS_INT||VAL_TAG(b)==XS_BIGINT)) {
                r = xs_numeric_sub(a, b);
            } else if (VAL_TAG(a) == XS_MAP && (r = vm_try_dunder(vm, a, "__sub__", b)) != NULL) {
                /* dunder */
            } else if (VAL_TAG(a) == XS_MAP && (r = vm_try_map_op(vm, a, "-", b)) != NULL) {
            } else if (VAL_TAG(a) == XS_STRUCT_VAL && (r = vm_try_struct_op(vm, a, "-", b)) != NULL) {
            } else if (VAL_TAG(b) == XS_MAP && (r = vm_try_map_op(vm, b, "-", a)) != NULL) {
            } else if ((VAL_TAG(a) == XS_INT || VAL_TAG(a) == XS_FLOAT || VAL_TAG(a) == XS_BIGINT) &&
                       (VAL_TAG(b) == XS_INT || VAL_TAG(b) == XS_FLOAT || VAL_TAG(b) == XS_BIGINT)) {
                double av = VAL_TAG(a)==XS_INT?(double)VAL_INT(a):(VAL_TAG(a)==XS_BIGINT?bigint_to_double(a->bigint):a->f);
                double bv = VAL_TAG(b)==XS_INT?(double)VAL_INT(b):(VAL_TAG(b)==XS_BIGINT?bigint_to_double(b->bigint):b->f);
                r = xs_float(av - bv);
            } else {
                xs_runtime_error(vm_current_span(vm), "type mismatch", NULL,
                    "cannot subtract %s and %s",
                    value_type_str(a), value_type_str(b));
                r = value_incref(XS_NULL_VAL);
            }
            value_decref(a); value_decref(b); PUSH(r); break;
        }
        case OP_MUL: {
            SMI_ARITH(__builtin_mul_overflow);
            Value *b=POP(), *a=POP(); Value *r;
            if ((VAL_TAG(a) == XS_DURATION || VAL_TAG(b) == XS_DURATION)
                && (r = vm_try_duration_op(a, "*", b)) != NULL) {
                /* duration handled */
            } else if (VAL_TAG(a)==XS_INT && VAL_TAG(b)==XS_INT) {
                r = xs_safe_mul(VAL_INT(a), VAL_INT(b));
            } else if ((VAL_TAG(a)==XS_INT||VAL_TAG(a)==XS_BIGINT) && (VAL_TAG(b)==XS_INT||VAL_TAG(b)==XS_BIGINT)) {
                r = xs_numeric_mul(a, b);
            } else if (VAL_TAG(a) == XS_MAP && (r = vm_try_dunder(vm, a, "__mul__", b)) != NULL) {
                /* dunder */
            } else if (VAL_TAG(a) == XS_MAP && (r = vm_try_map_op(vm, a, "*", b)) != NULL) {
            } else if (VAL_TAG(a) == XS_STRUCT_VAL && (r = vm_try_struct_op(vm, a, "*", b)) != NULL) {
            } else if (VAL_TAG(b) == XS_MAP && (r = vm_try_map_op(vm, b, "*", a)) != NULL) {
            } else if ((VAL_TAG(a)==XS_STR && VAL_TAG(b)==XS_INT)
                    || (VAL_TAG(b)==XS_STR && VAL_TAG(a)==XS_INT)) {
                /* Make repetition commutative: 3 * "ab" should match
                   "ab" * 3 since users expect it to mirror Python. */
                Value *sv = VAL_TAG(a)==XS_STR ? a : b;
                Value *iv = VAL_TAG(a)==XS_STR ? b : a;
                int64_t count = VAL_INT(iv);
                if (count <= 0) { r = xs_str(""); }
                else {
                    size_t slen = strlen(sv->s);
                    char *buf = xs_malloc(slen * (size_t)count + 1);
                    buf[0] = '\0';
                    for (int64_t ci = 0; ci < count; ci++) memcpy(buf + slen * (size_t)ci, sv->s, slen);
                    buf[slen * (size_t)count] = '\0';
                    r = xs_str(buf); free(buf);
                }
            } else if ((VAL_TAG(a)==XS_ARRAY && VAL_TAG(b)==XS_INT)
                    || (VAL_TAG(b)==XS_ARRAY && VAL_TAG(a)==XS_INT)) {
                /* arr * n / n * arr: repeat the array. Mirrors string
                   repetition; commutative for ergonomics. */
                Value *av = VAL_TAG(a)==XS_ARRAY ? a : b;
                Value *iv = VAL_TAG(a)==XS_ARRAY ? b : a;
                int64_t count = VAL_INT(iv);
                Value *out = xs_array_new();
                if (count > 0 && av->arr) {
                    for (int64_t ci = 0; ci < count; ci++)
                        for (int j = 0; j < av->arr->len; j++)
                            array_push(out->arr, av->arr->items[j]);
                }
                r = out;
            } else if ((VAL_TAG(a) == XS_INT || VAL_TAG(a) == XS_FLOAT || VAL_TAG(a) == XS_BIGINT) &&
                       (VAL_TAG(b) == XS_INT || VAL_TAG(b) == XS_FLOAT || VAL_TAG(b) == XS_BIGINT)) {
                double av = VAL_TAG(a)==XS_INT?(double)VAL_INT(a):(VAL_TAG(a)==XS_BIGINT?bigint_to_double(a->bigint):a->f);
                double bv = VAL_TAG(b)==XS_INT?(double)VAL_INT(b):(VAL_TAG(b)==XS_BIGINT?bigint_to_double(b->bigint):b->f);
                r = xs_float(av * bv);
            } else {
                xs_runtime_error(vm_current_span(vm), "type mismatch", NULL,
                    "cannot multiply %s and %s",
                    value_type_str(a), value_type_str(b));
                r = value_incref(XS_NULL_VAL);
            }
            value_decref(a); value_decref(b); PUSH(r); break;
        }
        case OP_DIV: {
            Value *b=POP(), *a=POP(); Value *r;
            if ((VAL_TAG(a) == XS_DURATION || VAL_TAG(b) == XS_DURATION)
                && (r = vm_try_duration_op(a, "/", b)) != NULL) {
                /* duration handled */
            } else if (VAL_TAG(a)==XS_INT && VAL_TAG(b)==XS_INT) {
                if (VAL_INT(b) == 0) {
                    Span s = {0};
                    xs_runtime_error(s, "division by zero", NULL, "cannot divide by zero");
                    r = value_incref(XS_NULL_VAL);
                } else if (VAL_INT(b) == -1) {
                    r = xs_safe_neg(VAL_INT(a)); /* MIN / -1 is past 64 bits */
                } else r = xs_int(VAL_INT(a) / VAL_INT(b));
            } else if ((VAL_TAG(a)==XS_INT||VAL_TAG(a)==XS_BIGINT) && (VAL_TAG(b)==XS_INT||VAL_TAG(b)==XS_BIGINT)) {
                r = xs_numeric_div(a, b);
            } else if (VAL_TAG(a) == XS_MAP && (r = vm_try_dunder(vm, a, "__div__", b)) != NULL) {
                /* dunder */
            } else if (VAL_TAG(a) == XS_MAP && (r = vm_try_map_op(vm, a, "/", b)) != NULL) {
            } else if (VAL_TAG(b) == XS_MAP && (r = vm_try_map_op(vm, b, "/", a)) != NULL) {
            } else {
                r = vm_float_op(vm, a, b, "/");
            }
            value_decref(a); value_decref(b); PUSH(r); break;
        }
        case OP_MOD: {
            if (SMI_PAIR()) {
                int64_t x = xs_smi_to_int(vm->sp[-2]), y = xs_smi_to_int(vm->sp[-1]);
                if (y != 0) {
                    vm->sp--;
                    vm->sp[-1] = xs_int_to_smi(y == -1 ? 0 : x % y);
                    NEXT_FAST();
                }
            }
            Value *b=POP(), *a=POP();
            Value *r;
            if ((VAL_TAG(a) == XS_DURATION || VAL_TAG(b) == XS_DURATION)
                && (r = vm_try_duration_op(a, "%", b)) != NULL) {
                /* duration handled */
            } else if (VAL_TAG(a)==XS_INT && VAL_TAG(b)==XS_INT) {
                if (VAL_INT(b) == 0) {
                    Span s = {0};
                    xs_runtime_error(s, "modulo by zero", NULL, "cannot take modulo with zero divisor");
                    r = value_incref(XS_NULL_VAL);
                } else {
                    /* Truncated modulo (sign of dividend), matches C;
                       MIN % -1 traps in C, and x % -1 is 0 anyway */
                    r = xs_int(VAL_INT(b) == -1 ? 0 : VAL_INT(a) % VAL_INT(b));
                }
            } else if (VAL_TAG(a) == XS_MAP && (r = vm_try_dunder(vm, a, "__mod__", b)) != NULL) {
                /* dunder */
            } else if (VAL_TAG(a) == XS_MAP && (r = vm_try_map_op(vm, a, "%", b)) != NULL) {
            } else if (VAL_TAG(b) == XS_MAP && (r = vm_try_map_op(vm, b, "%", a)) != NULL) {
            } else {
                r = vm_float_op(vm, a, b, "%");
            }
            value_decref(a); value_decref(b); PUSH(r); break;
        }
        case OP_POW: {
            Value *b=POP(), *a=POP();
            if (VAL_TAG(a)==XS_INT && VAL_TAG(b)==XS_INT && VAL_INT(b) >= 0) {
                Value *r = xs_safe_pow(VAL_INT(a), VAL_INT(b));
                value_decref(a); value_decref(b); PUSH(r);
            } else if ((VAL_TAG(a)==XS_INT||VAL_TAG(a)==XS_BIGINT) && (VAL_TAG(b)==XS_INT||VAL_TAG(b)==XS_BIGINT)) {
                Value *r = xs_numeric_pow(a, b);
                value_decref(a); value_decref(b); PUSH(r);
            } else {
                Value *r = vm_float_op(vm, a, b, "**");
                value_decref(a); value_decref(b); PUSH(r);
            }
            break;
        }
        case OP_NEG: {
            Value *a = POP();
            if (VAL_TAG(a) == XS_INT) {
                PUSH(xs_safe_neg(VAL_INT(a)));
            } else if (VAL_TAG(a) == XS_BIGINT) {
                PUSH(xs_numeric_neg(a));
            } else if (VAL_TAG(a) == XS_FLOAT) {
                PUSH(xs_float(-a->f));
            } else if (VAL_TAG(a) == XS_DURATION) {
                PUSH(xs_duration(-a->i));
            } else {
                xs_runtime_error(vm_current_span(vm), "type mismatch", NULL,
                    "operator '-' is not defined for %s", value_type_str(a));
                PUSH(value_incref(XS_NULL_VAL));
            }
            value_decref(a); break;
        }
        case OP_NOT: {
            Value *a = POP();
            PUSH(xs_bool(!value_truthy(a)));
            value_decref(a); break;
        }
        case OP_CONCAT: {
            Value *b=POP(), *a=POP();
            if (VAL_TAG(a) == XS_ARRAY && VAL_TAG(b) == XS_ARRAY) {
                Value *r = xs_array_new();
                int alen = a->arr ? a->arr->len : 0;
                int blen = b->arr ? b->arr->len : 0;
                for (int k = 0; k < alen; k++)
                    array_push(r->arr, a->arr->items[k]);
                for (int k = 0; k < blen; k++)
                    array_push(r->arr, b->arr->items[k]);
                value_decref(a); value_decref(b);
                PUSH(r); break;
            }
            /* ++ on two plain maps merges the right side onto the left,
               matching .merge() semantics. Skip when either side carries
               a _type tag (Set / Deque / Counter / class instance) so
               typed wrappers don't silently lose their identity. */
            if (VAL_TAG(a) == XS_MAP && VAL_TAG(b) == XS_MAP &&
                a->map && b->map &&
                !map_get_lit(a->map, "_type") && !map_get_lit(b->map, "_type")) {
                Value *r = xs_map_new();
                int nk = 0;
                char **keys = map_keys(a->map, &nk);
                for (int j = 0; j < nk; j++) {
                    Value *v = map_get(a->map, keys[j]);
                    if (v) map_set(r->map, keys[j], v);
                    free(keys[j]);
                }
                free(keys);
                keys = map_keys(b->map, &nk);
                for (int j = 0; j < nk; j++) {
                    Value *v = map_get(b->map, keys[j]);
                    if (v) map_set(r->map, keys[j], v);
                    free(keys[j]);
                }
                free(keys);
                value_decref(a); value_decref(b);
                PUSH(r); break;
            }
            Value *r = xs_str_cat(a, b);
            value_decref(a); value_decref(b);
            PUSH(r); break;
        }

        // --- comparisons
        /* For instance-shaped maps we try the dunder first (`__eq__`,
         * `__lt__`, ...), then the literal operator method (`==`, `<`)
         * declared in the user's `impl` block. Without the second lookup,
         * arithmetic ops dispatched correctly but comparisons silently
         * fell back to value_equal / value_cmp on the struct fields. */
        case OP_EQ:  { SMI_CMP(==); Value *b=POP(),*a=POP(); Value *r;
                       if (VAL_TAG(a)==XS_MAP && (r=vm_try_dunder(vm,a,"__eq__",b))!=NULL) { value_decref(a);value_decref(b);PUSH(r); }
                       else if (VAL_TAG(a)==XS_MAP && (r=vm_try_map_op(vm,a,"==",b))!=NULL) { value_decref(a);value_decref(b);PUSH(r); }
                       else { PUSH(xs_bool(value_equal(a,b))); value_decref(a);value_decref(b); } break; }
        case OP_NEQ: { SMI_CMP(!=); Value *b=POP(),*a=POP(); Value *r;
                       if (VAL_TAG(a)==XS_MAP && (r=vm_try_dunder(vm,a,"__ne__",b))!=NULL) { value_decref(a);value_decref(b);PUSH(r); }
                       else if (VAL_TAG(a)==XS_MAP && (r=vm_try_map_op(vm,a,"!=",b))!=NULL) { value_decref(a);value_decref(b);PUSH(r); }
                       /* no != of its own: the opposite of its == */
                       else if (VAL_TAG(a)==XS_MAP && ((r=vm_try_dunder(vm,a,"__eq__",b))!=NULL ||
                                                       (r=vm_try_map_op(vm,a,"==",b))!=NULL)) {
                           int t = value_truthy(r); value_decref(r);
                           value_decref(a);value_decref(b);PUSH(xs_bool(!t)); }
                       else { PUSH(xs_bool(!value_equal(a,b))); value_decref(a);value_decref(b); } break; }
#define VM_CMP_OP(opname, sym, predicate, cmp)                                  \
        { SMI_CMP(cmp);                                                         \
          Value *b=POP(),*a=POP(); Value *r;                                    \
          if (VAL_TAG(a)==XS_MAP && (r=vm_try_dunder(vm,a,opname,b))!=NULL) {   \
              value_decref(a);value_decref(b);PUSH(r);                          \
          } else if (VAL_TAG(a)==XS_MAP && (r=vm_try_map_op(vm,a,sym,b))!=NULL){ \
              value_decref(a);value_decref(b);PUSH(r);                          \
          } else if (!vm_orderable_pair(a, b)) {                                \
              Span s = {0};                                                     \
              xs_runtime_error(s, "type mismatch", NULL,                        \
                  "operator '%s' is not defined for these operands", sym);      \
              value_decref(a); value_decref(b);                                 \
              PUSH(value_incref(XS_NULL_VAL));                                  \
          } else { PUSH(xs_bool(predicate)); value_decref(a);value_decref(b); } \
          break; }
        case OP_LT:  VM_CMP_OP("__lt__", "<",  value_cmp(a,b)<0, <)
        case OP_GT:  VM_CMP_OP("__gt__", ">",  value_cmp(a,b)>0, >)
        case OP_LTE: VM_CMP_OP("__le__", "<=", value_cmp(a,b)<=0, <=)
        case OP_GTE: VM_CMP_OP("__ge__", ">=", value_cmp(a,b)>=0, >=)
#undef VM_CMP_OP

        /* collections */
        case OP_MAKE_ARRAY: {
            int n = (int)INSTR_C(instr);
            Value *arr = xs_array_new();
            Value *tmp_s[256], **tmp = n <= 256 ? tmp_s : malloc(n * sizeof(Value*));
            for (int i = n-1; i >= 0; i--) tmp[i] = POP();
            for (int i = 0; i < n; i++) {
                array_push(arr->arr, tmp[i]);
                value_decref(tmp[i]);
            }
            if (tmp != tmp_s) free(tmp);
            PUSH(arr); break;
        }
        case OP_MAKE_TUPLE: {
            int n = (int)INSTR_C(instr);
            Value *tup = xs_tuple_new();
            Value *tmp_s[256], **tmp = n <= 256 ? tmp_s : malloc(n * sizeof(Value*));
            for (int i = n-1; i >= 0; i--) tmp[i] = POP();
            for (int i = 0; i < n; i++) {
                array_push(tup->arr, tmp[i]);
                value_decref(tmp[i]);
            }
            if (tmp != tmp_s) free(tmp);
            PUSH(tup); break;
        }
        case OP_INDEX_GET: {
            Value *idx = POP(), *col = POP(); Value *r;
            if ((VAL_TAG(col)==XS_ARRAY||VAL_TAG(col)==XS_TUPLE) && VAL_TAG(idx)==XS_INT) {
                int64_t orig = VAL_INT(idx);
                int64_t i = orig;
                if (i < 0) i += col->arr->len;
                if (i < 0 || i >= col->arr->len) {
                    xs_runtime_error(vm_current_span(vm), "IndexError",
                                     "use .get(i) for nullable lookup",
                                     "index %lld out of bounds (len %d)",
                                     (long long)orig, col->arr->len);
                    r = value_incref(XS_NULL_VAL);
                } else {
                    r = value_incref(col->arr->items[i]);
                }
            } else if ((VAL_TAG(col)==XS_ARRAY||VAL_TAG(col)==XS_TUPLE) && VAL_TAG(idx)==XS_RANGE && idx->range) {
                int64_t start = idx->range->start;
                int64_t end = idx->range->end;
                if (idx->range->inclusive) end++;
                if (start < 0) start += col->arr->len;
                if (end < 0) end += col->arr->len;
                if (start < 0) start = 0;
                if (end > col->arr->len) end = col->arr->len;
                Value *arr = xs_array_new();
                for (int64_t j = start; j < end; j++)
                    array_push(arr->arr, col->arr->items[j]);
                r = arr;
            } else if ((VAL_TAG(col)==XS_MAP || VAL_TAG(col)==XS_MODULE) && (VAL_TAG(idx)==XS_STR
                                                || VAL_TAG(idx)==XS_INT
                                                || VAL_TAG(idx)==XS_BOOL
                                                || VAL_TAG(idx)==XS_NULL
                                                || VAL_TAG(idx)==XS_FLOAT)) {
                /* OP_INDEX_SET stringifies non-string keys; do the same
                   on lookup so m[14]=v; m[14] round-trips. */
                char kbuf[64];
                const char *key;
                if (VAL_TAG(idx) == XS_STR) key = idx->s;
                else {
                    if (VAL_TAG(idx)==XS_INT) snprintf(kbuf, sizeof kbuf, "%lld", (long long)VAL_INT(idx));
                    else if (VAL_TAG(idx)==XS_BOOL) snprintf(kbuf, sizeof kbuf, "%s", VAL_INT(idx)?"true":"false");
                    else if (VAL_TAG(idx)==XS_NULL) snprintf(kbuf, sizeof kbuf, "null");
                    else snprintf(kbuf, sizeof kbuf, "%g", idx->f);
                    key = kbuf;
                }
                Value *cid = map_get_lit(col->map, "_chan_id");
                int is_chan = (cid && VAL_TAG(cid) == XS_INT);
                if (is_chan && (strcmp(key, "_buf") == 0 ||
                                strcmp(key, "_cap") == 0 ||
                                strcmp(key, "_chan_id") == 0 ||
                                strcmp(key, "_type") == 0 ||
                                strcmp(key, "__type") == 0)) {
                    r = value_incref(XS_NULL_VAL);
                } else {
                    Value *v = map_get(col->map, key);
                    r = v ? value_incref(v) : value_incref(XS_NULL_VAL);
                }
            } else if (VAL_TAG(col)==XS_RANGE && VAL_TAG(idx)==XS_INT && col->range) {
                r = xs_int(col->range->start + VAL_INT(idx));
            } else if (VAL_TAG(col)==XS_STR && VAL_TAG(idx)==XS_INT) {
                const char *s = col->s;
                int64_t slen = (int64_t)strlen(s);
                int64_t i = VAL_INT(idx);
                if (i < 0) i += slen;
                if (i >= 0 && i < slen) { char buf[2] = {s[i], 0}; r = xs_str(buf); }
                else r = value_incref(XS_NULL_VAL);
            } else if (VAL_TAG(col)==XS_STR && VAL_TAG(idx)==XS_RANGE && idx->range) {
                const char *s = col->s;
                int64_t slen = (int64_t)strlen(s);
                int64_t start = idx->range->start;
                int64_t end = idx->range->end;
                if (idx->range->inclusive) end++;
                if (start < 0) start += slen;
                if (end < 0) end += slen;
                if (start < 0) start = 0;
                if (end > slen) end = slen;
                if (start >= end) { r = xs_str(""); }
                else {
                    int64_t len = end - start;
                    char *buf = malloc(len + 1);
                    memcpy(buf, s + start, len);
                    buf[len] = '\0';
                    r = xs_str(buf);
                    free(buf);
                }
            } else if (VAL_TAG(col)==XS_NULL) {
                Span s = {0};
                xs_runtime_error(s, "null index", NULL,
                    "cannot index a null value");
                r = value_incref(XS_NULL_VAL);
            } else if (VAL_TAG(col)==XS_INT || VAL_TAG(col)==XS_FLOAT ||
                       VAL_TAG(col)==XS_BOOL || VAL_TAG(col)==XS_BIGINT) {
                Span s = {0};
                xs_runtime_error(s, "not indexable", NULL,
                    "cannot index a value of tag %d (only arrays, tuples, maps, strings, ranges)",
                    (int)VAL_TAG(col));
                r = value_incref(XS_NULL_VAL);
            } else {
                /* Unknown collection/key combo: keep null fallback for
                   user-defined types so dunder lookups stay open-ended. */
                r = value_incref(XS_NULL_VAL);
            }
            value_decref(idx); value_decref(col); PUSH(r); break;
        }
        case OP_INDEX_SET: {
            Value *val = POP(), *idx = POP(), *col = POP();
            if (VAL_TAG(col) == XS_STR) {
                /* Strings are immutable; silent no-op was masking the
                   error for users coming from languages with mutable
                   string buffers. */
                value_decref(val); value_decref(idx); value_decref(col);
                xs_runtime_error(vm_current_span(vm), "TypeError", NULL,
                                 "strings are immutable; cannot assign by index");
                break;
            }
            if (VAL_TAG(col) == XS_TUPLE) {
                value_decref(val); value_decref(idx); value_decref(col);
                xs_runtime_error(vm_current_span(vm), "TypeError", NULL,
                                 "tuples are immutable; cannot assign by index");
                break;
            }
            if ((VAL_TAG(col)==XS_ARRAY) && VAL_TAG(idx)==XS_INT) {
                int64_t i = VAL_INT(idx);
                int64_t n = col->arr->len;
                /* allow Python-style negative indexing on assign too */
                if (i < 0) i += n;
                if (i>=0 && i<n) {
                    value_decref(col->arr->items[i]);
                    col->arr->items[i] = value_incref(val);
                } else {
                    /* Out-of-bounds set used to silently no-op, masking
                       bugs (e.g. growing the array via assign at idx==N
                       was expected but not supported). Raise instead. */
                    int64_t orig_idx = VAL_INT(idx);
                    value_decref(val); value_decref(idx); value_decref(col);
                    xs_runtime_error(vm_current_span(vm), "IndexError", NULL,
                                     "index %lld out of bounds (len %lld)",
                                     (long long)orig_idx, (long long)n);
                    break;
                }
            } else if (VAL_TAG(col)==XS_MAP && (VAL_TAG(idx)==XS_STR || VAL_TAG(idx)==XS_INT
                                                || VAL_TAG(idx)==XS_BOOL || VAL_TAG(idx)==XS_NULL
                                                || VAL_TAG(idx)==XS_FLOAT)) {
                if (VAL_TAG(idx)==XS_STR) {
                    map_set(col->map, idx->s, val);
                } else {
                    /* Stringify non-string keys so the literal-vs-runtime
                       asymmetry (`m[1]=...` vs `#{1: "one"}`) matches up:
                       both produce the stringified key. */
                    char kbuf[64];
                    if (VAL_TAG(idx)==XS_INT) snprintf(kbuf, sizeof kbuf, "%lld", (long long)VAL_INT(idx));
                    else if (VAL_TAG(idx)==XS_BOOL) snprintf(kbuf, sizeof kbuf, "%s", VAL_INT(idx)?"true":"false");
                    else if (VAL_TAG(idx)==XS_NULL) snprintf(kbuf, sizeof kbuf, "null");
                    else snprintf(kbuf, sizeof kbuf, "%g", idx->f);
                    map_set(col->map, kbuf, val);
                }
            }
            value_decref(val); value_decref(idx); value_decref(col); break;
        }
        case OP_LOAD_FIELD: {
            const char *name = cur_consts[INSTR_Bx(instr)]->s;
            Value *obj = POP(); Value *r = NULL;
            /* Inline cache for the dominant case: instance-of-class
             * field reads. Cache shape = (XSClass*, fields->cap) and
             * the bucket index where `name` lives. Hot benchmarks
             * (n-body, anything with a per-iteration `obj.field`) call
             * this thousands to millions of times on the same shape;
             * skipping hash+probe + collision walking is a big win for
             * both --vm and --jit (the JIT routes IR_LOAD_FIELD through
             * vm_step_jit, so this case is shared). */
            XSChunk *chk = cur_chunk;
            int ip_idx = (int)(frame->ip - chk->code) - 1;
            if (VAL_TAG(obj) == XS_INST && obj->inst && obj->inst->fields
                && ip_idx >= 0 && ip_idx < chk->len) {
                if (!chk->ic_class) {
                    chk->ic_class = xs_calloc((size_t)chk->len,
                                              sizeof(struct XSClass *));
                    if (!chk->ic_version)
                        chk->ic_version = xs_calloc((size_t)chk->len,
                                                    sizeof(uint64_t));
                }
                XSClass *expected = chk->ic_class[ip_idx];
                uint64_t packed = chk->ic_version[ip_idx];
                int cached_cap    = (int)(packed >> 32);
                int cached_bucket = (int)(packed & 0xFFFFFFFFu);
                XSMap *fields = obj->inst->fields;
                if (expected && expected == obj->inst->class_
                    && cached_cap == fields->cap
                    && cached_bucket >= 0 && cached_bucket < fields->cap
                    && fields->keys[cached_bucket]
                    && strcmp(fields->keys[cached_bucket], name) == 0) {
                    Value *v = fields->vals[cached_bucket];
                    if (v) {
                        r = value_incref(v);
                        value_decref(obj); PUSH(r); break;
                    }
                }
                /* Cold or stale -- do the lookup, record (class, cap, bucket). */
                int bucket = -1;
                Value *v = map_get_at(fields, name, &bucket);
                if (v && bucket >= 0) {
                    chk->ic_class[ip_idx]   = obj->inst->class_;
                    chk->ic_version[ip_idx] =
                        ((uint64_t)(uint32_t)fields->cap << 32) |
                        (uint64_t)(uint32_t)bucket;
                    r = value_incref(v);
                    value_decref(obj); PUSH(r); break;
                }
                /* Field not on the instance directly -- fall through to
                 * the slow path so methods / inherited fallbacks still
                 * resolve correctly. */
            }
            if (VAL_TAG(obj) == XS_MAP || VAL_TAG(obj) == XS_MODULE) {
                /* Same idea for plain maps (structs, objects): remember
                   the bucket. A bucket whose key is still `name` is the
                   entry, whatever map this is, since keys are unique. */
                XSMap *om = obj->map;
                if (name[0] != '_' && ip_idx >= 0 && ip_idx < chk->len) {
                    if (chk->ic_version) {
                        uint64_t packed = chk->ic_version[ip_idx];
                        int cb = (int)(packed & 0xFFFFFFFFu);
                        if ((int)(packed >> 32) == om->cap && cb >= 0 && cb < om->cap) {
                            const char *bk = om->keys[cb];
                            if (bk && (bk == name || strcmp(bk, name) == 0) && om->vals[cb]) {
                                r = value_incref(om->vals[cb]);
                                value_decref(obj); PUSH(r); break;
                            }
                        }
                    }
                    int bucket = -1;
                    Value *v = map_get_at(om, name, &bucket);
                    if (v && bucket >= 0) {
                        if (!chk->ic_version)
                            chk->ic_version = xs_calloc((size_t)chk->len, sizeof(uint64_t));
                        if (chk->ic_class) chk->ic_class[ip_idx] = NULL;
                        chk->ic_version[ip_idx] =
                            ((uint64_t)(uint32_t)om->cap << 32) | (uint64_t)(uint32_t)bucket;
                        r = value_incref(v);
                        value_decref(obj); PUSH(r); break;
                    }
                }
                /* the channel's private keys all start with '_' */
                Value *cid = name[0] == '_' ? map_get_lit(obj->map, "_chan_id") : NULL;
                int is_chan = (cid && VAL_TAG(cid) == XS_INT);
                if (is_chan && (strcmp(name, "_buf") == 0 ||
                                strcmp(name, "_cap") == 0 ||
                                strcmp(name, "_chan_id") == 0 ||
                                strcmp(name, "_type") == 0 ||
                                strcmp(name, "__type") == 0)) {
                    r = value_incref(XS_NULL_VAL);
                    value_decref(obj); PUSH(r); break;
                }
                Value *v = map_get(obj->map, name);
                if (v) {
                    r = value_incref(v);
                } else {
                    Value *methods = map_get_lit(obj->map, "__methods");
                    if (methods && VAL_TAG(methods) == XS_MAP) {
                        Value *mv = map_get(methods->map, name);
                        if (mv) r = value_incref(mv);
                    }
                    if (!r) {
                        Value *impl = map_get_lit(obj->map, "__impl__");
                        if (impl && VAL_TAG(impl) == XS_MAP) {
                            Value *mv = map_get(impl->map, name);
                            if (mv) r = value_incref(mv);
                        }
                    }
                }
            } else if (VAL_TAG(obj) == XS_ENUM_VAL && obj->en) {
                if (strcmp(name, "variant") == 0 || strcmp(name, "_tag") == 0)
                    r = xs_str(obj->en->variant);
                else if (strcmp(name, "type") == 0 || strcmp(name, "__type") == 0)
                    r = xs_str(obj->en->type_name);
                else if (strcmp(name, "_val") == 0) {
                    /* the payload, as enum patterns read it: the value
                       itself for one field, a tuple for more */
                    XSArray *d = obj->en->arr_data;
                    if (!d || d->len == 0) r = value_incref(XS_NULL_VAL);
                    else if (d->len == 1) r = value_incref(d->items[0]);
                    else {
                        r = xs_tuple_new();
                        for (int k = 0; k < d->len; k++)
                            array_push(r->arr, d->items[k]);
                    }
                }
            } else if ((VAL_TAG(obj) == XS_TUPLE || VAL_TAG(obj) == XS_ARRAY) && name[0] >= '0' && name[0] <= '9') {
                int64_t idx2 = atoll(name);
                if (idx2 >= 0 && idx2 < obj->arr->len)
                    r = value_incref(obj->arr->items[idx2]);
            } else if (VAL_TAG(obj) == XS_STRUCT_VAL && obj->st && obj->st->fields) {
                Value *v = map_get(obj->st->fields, name);
                if (v) r = value_incref(v);
            } else if (VAL_TAG(obj) == XS_INST && obj->inst && obj->inst->fields) {
                Value *v = map_get(obj->inst->fields, name);
                if (v) r = value_incref(v);
            } else if (VAL_TAG(obj) == XS_DURATION) {
                int64_t ns = obj->i;
                if      (strcmp(name, "ns") == 0) r = xs_int(ns);
                else if (strcmp(name, "us") == 0) r = xs_float((double)ns / 1e3);
                else if (strcmp(name, "ms") == 0) r = xs_float((double)ns / 1e6);
                else if (strcmp(name, "s")  == 0) r = xs_float((double)ns / 1e9);
                else if (strcmp(name, "m")  == 0) r = xs_float((double)ns / 60e9);
                else if (strcmp(name, "h")  == 0) r = xs_float((double)ns / 3600e9);
                else if (strcmp(name, "d")  == 0) r = xs_float((double)ns / 86400e9);
            }
            if (!r) r = value_incref(XS_NULL_VAL);
            value_decref(obj); PUSH(r); break;
        }
        case OP_STORE_FIELD: {
            const char *name = cur_consts[INSTR_Bx(instr)]->s;
            Value *val = POP(), *obj = POP();
            if (VAL_TAG(obj) == XS_MAP || VAL_TAG(obj) == XS_MODULE) {
                /* same bucket cache as LOAD_FIELD: a bucket whose key is
                   still `name` is the entry */
                XSMap *om = obj->map;
                XSChunk *chk = cur_chunk;
                int ip_idx = (int)(frame->ip - chk->code) - 1;
                uint64_t packed = chk->ic_version ? chk->ic_version[ip_idx] : 0;
                int cb = (int)(packed & 0xFFFFFFFFu);
                const char *bk = (int)(packed >> 32) == om->cap && cb < om->cap
                                 ? om->keys[cb] : NULL;
                if (bk && strcmp(bk, name) == 0) {
                    Value *old = om->vals[cb];
                    om->vals[cb] = value_incref(val);
                    value_decref(old);
                } else {
                    map_set(om, name, val);
                    int at = -1;
                    map_get_at(om, name, &at);
                    if (!chk->ic_version)
                        chk->ic_version = xs_calloc((size_t)chk->len, sizeof(uint64_t));
                    if (at >= 0)
                        chk->ic_version[ip_idx] =
                            ((uint64_t)(uint32_t)om->cap << 32) | (uint64_t)(uint32_t)at;
                }
            } else if (VAL_TAG(obj) == XS_TUPLE) {
                value_decref(val); value_decref(obj);
                xs_runtime_error(vm_current_span(vm), "TypeError", NULL,
                                 "tuples are immutable; cannot assign field '%s'", name);
                break;
            }
            value_decref(val); value_decref(obj); break;
        }
        case OP_MAKE_MAP: {
            int n = (int)INSTR_C(instr); /* n key-value pairs */
            Value *m = xs_map_new();
            Value *tmp_s[512], **tmp = n*2 <= 512 ? tmp_s : malloc(n * 2 * sizeof(Value*));
            for (int i = n*2-1; i >= 0; i--) tmp[i] = POP();
            for (int i = 0; i < n; i++) {
                Value *k = tmp[i*2], *v = tmp[i*2+1];
                if (VAL_TAG(k) == XS_STR) map_set(m->map, k->s, v);
                else map_set_by_value(m->map, k, v);
                value_decref(k); value_decref(v);
            }
            if (tmp != tmp_s) free(tmp);
            if (INSTR_A(instr)) m->tag = XS_MODULE;
            PUSH(m); break;
        }

        case OP_JUMP:
            frame->ip += INSTR_sBx(instr); NEXT_FAST();
        case OP_JUMP_IF_FALSE: {
            Value *cond = POP();
            int t = cond == XS_TRUE_VAL ? 1 : cond == XS_FALSE_VAL ? 0 : value_truthy(cond);
            if (!t) frame->ip += INSTR_sBx(instr);
            value_decref(cond); NEXT_FAST();
        }
        case OP_JUMP_IF_TRUE: {
            Value *cond = POP();
            int t = cond == XS_TRUE_VAL ? 1 : cond == XS_FALSE_VAL ? 0 : value_truthy(cond);
            if (t) frame->ip += INSTR_sBx(instr);
            value_decref(cond); NEXT_FAST();
        }

        case OP_MAKE_CLOSURE: {
            int inner_idx = (int)VAL_INT(cur_consts[INSTR_Bx(instr)]);
            XSProto *inner = cur_proto->inner[inner_idx];
            int nuv = inner->n_upvalues;
            Upvalue **uvs = nuv ? xs_malloc((size_t)nuv * sizeof(Upvalue*)) : NULL;
            for (int i = 0; i < nuv; i++) {
                UVDesc *d = &inner->uv_descs[i];
                uvs[i] = d->is_local
                    ? capture_upvalue(vm, &frame->base[d->index])
                    : CL->upvalues[d->index];
                uvs[i]->refcount++;
            }
            XSClosure *cl = xs_malloc(sizeof *cl);
            cl->proto    = inner; inner->refcount++;
            cl->upvalues = uvs;  cl->refcount = 1;
            /* Capture the module this closure is born in so its body keeps
               resolving globals there once it's called from elsewhere. */
            cl->globals  = frame_globals(vm, frame);
            Value *v     = xs_malloc(sizeof *v);
            v->tag = XS_CLOSURE; v->refcount = 1; v->cl = cl;
            PUSH(v); break;
        }

        case OP_CALL: op_call: {
            int argc   = (int)INSTR_C(instr);
            Value *callee = vm->sp[-argc - 1];
            /* Overload set: pick a candidate whose arity matches argc.
               If multiple match, the one whose declared arity equals
               argc wins; otherwise fall back to the last candidate
               whose min_arity <= argc <= max_arity. Mirrors interp. */
            if (VAL_TAG(callee) == XS_OVERLOAD && callee->overload) {
                XSArray *cs = callee->overload;
                Value *best = NULL;
                for (int oi = 0; oi < cs->len; oi++) {
                    Value *cand = cs->items[oi];
                    int min_a = 0, max_a = 0;
                    if (VAL_TAG(cand) == XS_FUNC) {
                        max_a = cand->fn->nparams;
                        min_a = max_a;
                        if (cand->fn->default_vals) {
                            for (int pi = 0; pi < max_a; pi++)
                                if (cand->fn->default_vals[pi]) min_a--;
                        }
                    } else if (VAL_TAG(cand) == XS_CLOSURE) {
                        max_a = cand->cl->proto->arity;
                        min_a = max_a;
                    } else {
                        min_a = 0; max_a = argc;
                    }
                    if (argc == max_a) { best = cand; break; }
                    if (argc >= min_a && argc <= max_a) best = cand;
                }
                if (best) {
                    /* Replace the overload value on the stack with the
                       chosen candidate so the existing dispatch arms
                       handle it directly. */
                    value_incref(best);
                    value_decref(callee);
                    vm->sp[-argc - 1] = best;
                    callee = best;
                }
            }
            /* Wrapping decorator? The fn name's binding is a map with
               _wrap_kind; route to the runtime helper that handles the
               around-call logic and may dispatch back to the original. */
            if (VAL_TAG(callee) == XS_MAP && callee->map &&
                map_get_lit(callee->map, "_wrap_kind")) {
                extern Value *wrap_call_dispatch(Interp *, Value *, Value **, int);
                Value **args = vm->sp - argc;
                Value *result = wrap_call_dispatch(NULL, callee, args, argc);
                for (int i = 0; i < argc; i++) value_decref(POP());
                value_decref(POP());
                PUSH(result ? result : value_incref(XS_NULL_VAL));
                break;
            }
            if (VAL_TAG(callee) == XS_NATIVE) {
                Value **args = vm->sp - argc;
                Value *result = callee->native(NULL, args, argc);
                for (int i = 0; i < argc; i++) value_decref(POP());
                value_decref(POP()); /* callee */
                PUSH(result ? result : value_incref(XS_NULL_VAL));
            } else if (VAL_TAG(callee) == XS_CLOSURE) {
                Value *saved = callee;
                value_incref(saved);
                for (int i = -argc-1; i < -1; i++) vm->sp[i] = vm->sp[i+1];
                vm->sp--;
                value_decref(saved);
                if (call_frame_push(vm, saved, argc)) {
                    value_decref(saved);
                    return 1;
                }
                value_decref(saved);
                frame = FRAME; VM_REFRESH_PROTO_LOCALS();
#ifdef XSC_ENABLE_JIT
                if (g_vm_enter_jit && !vm->single_step && cur_proto->jit_entry &&
                    frame->ip == cur_chunk->code) {
                    int caller_fc = vm->frame_count - 1;
                    int rc = tier2_run_until(vm, caller_fc);
                    vm->single_step = 0;
                    if (vm->frame_count == 0) return rc < 0 ? 1 : 0;
                    /* rc != 0 with the caller still there is a throw the
                       compiled code left: either caught in this frame
                       (frame->ip is on the catch) or pending, which the
                       top of the loop unwinds. Only an unwind that took
                       the caller too ends this dispatch. */
                    if (rc != 0 && !g_xs_pending_throw && vm->frame_count < caller_fc)
                        return 1;
                    frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                }
#endif
            } else if (VAL_TAG(callee) == XS_MAP || VAL_TAG(callee) == XS_MODULE) {
                Value *fields = map_get_lit(callee->map, "__fields");
                if (fields && VAL_TAG(fields) == XS_MAP) {
                    Value *inst = vm_new_instance(callee);
                    Value *cls_name = map_get_lit(callee->map, "__name");
                    if (cls_name) map_set(inst->map, "__type", cls_name);
                    Value *bases = map_get_lit(callee->map, "__bases");
                    if (bases) {
                        map_set(inst->map, "__bases", bases);
                    }
                    /* Positional arg -> field binding only happens when
                     * the class has no init method. With an init defined,
                     * the args go to init and shouldn't shadow defaults
                     * field-by-field. */
                    if (argc > 0 && fields->map->len > 0 &&
                        !map_get_lit(callee->map, "__methods") /* no methods at all */) {
                        int fi = 0;
                        for (int oi = 0; oi < fields->map->len && fi < argc; oi++) {
                            int j = fields->map->order ? fields->map->order[oi] : oi;
                            if (j < fields->map->cap && fields->map->keys[j])
                                map_set(inst->map, fields->map->keys[j],
                                        vm->sp[-argc + fi++]);
                        }
                    } else if (argc > 0 && fields->map->len > 0) {
                        /* class has methods (incl. init?) — only do positional
                         * binding if there's no init. */
                        Value *m = map_get_lit(callee->map, "__methods");
                        int has_init = (m && VAL_TAG(m) == XS_MAP && map_has(m->map, "init"));
                        if (!has_init) {
                            int fi = 0;
                            for (int oi = 0; oi < fields->map->len && fi < argc; oi++) {
                                int j = fields->map->order ? fields->map->order[oi] : oi;
                                if (j < fields->map->cap && fields->map->keys[j])
                                    map_set(inst->map, fields->map->keys[j],
                                            vm->sp[-argc + fi++]);
                            }
                        }
                    }
                    Value *init_fn = map_get_lit(inst->map, "init");
                    Value *ca_s[256], **ctor_args = argc <= 256 ? ca_s : malloc(argc * sizeof(Value*));
                    for (int j = 0; j < argc; j++)
                        ctor_args[j] = value_incref(vm->sp[-argc + j]);
                    for (int j = 0; j < argc; j++) value_decref(POP());
                    value_decref(POP()); /* callee */
                    /* Verify the call's arg count against init's declared
                       arity. `expected` is the count without self. Skip
                       this check when init is missing (default-only ctor)
                       or has 0 params (legacy zero-arg init). */
                    int init_arity = -1;
                    if (init_fn && VAL_TAG(init_fn) == XS_CLOSURE && init_fn->cl->proto)
                        init_arity = init_fn->cl->proto->arity;
                    if (init_arity > 0 && argc != init_arity - 1 &&
                        (argc >= init_arity || argc + 1 < proto_min_args(init_fn->cl->proto))) {
                        Span s = {0};
                        const char *cname = "<class>";
                        Value *cname_v = map_get_lit(inst->map, "__type");
                        if (cname_v && VAL_TAG(cname_v) == XS_STR && cname_v->s)
                            cname = cname_v->s;
                        xs_runtime_error(s, "type mismatch", NULL,
                            "init for '%s' expected %d arg%s, got %d",
                            cname, init_arity - 1,
                            init_arity - 1 == 1 ? "" : "s", argc);
                        for (int j = 0; j < argc; j++) value_decref(ctor_args[j]);
                        if (ctor_args != ca_s) free(ctor_args);
                        value_decref(inst);
                        PUSH(value_incref(XS_NULL_VAL));
                        break;
                    }
                    if (init_fn && VAL_TAG(init_fn) == XS_NATIVE) {
                        Value *init_call_args[257];
                        init_call_args[0] = inst;
                        for (int j = 0; j < argc; j++)
                            init_call_args[j + 1] = ctor_args[j];
                        Value *ir = init_fn->native(NULL, init_call_args, argc + 1);
                        if (ir) value_decref(ir);
                        for (int j = 0; j < argc; j++) value_decref(ctor_args[j]);
                        if (ctor_args != ca_s) free(ctor_args);
                        PUSH(inst);
                    } else if (init_fn && VAL_TAG(init_fn) == XS_CLOSURE) {
                        PUSH(inst);
                        PUSH(value_incref(inst));
                        for (int j = 0; j < argc; j++) PUSH(ctor_args[j]);
                        if (ctor_args != ca_s) free(ctor_args);
                        value_incref(init_fn);
                        if (call_frame_push(vm, init_fn, argc + 1) == 0) {
                            value_decref(init_fn);
                            frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                            vm->init_inst = value_incref(inst);
                            frame->owns_init_inst = 1;
                            break;
                        } else {
                            value_decref(init_fn);
                        }
                    } else {
                        for (int j = 0; j < argc; j++) value_decref(ctor_args[j]);
                        if (ctor_args != ca_s) free(ctor_args);
                        PUSH(inst);
                    }
                } else {
                    for (int j = 0; j < argc; j++) value_decref(POP());
                    value_decref(POP());
                    PUSH(value_incref(XS_NULL_VAL));
                }
            } else {
                vm_not_callable(vm, argc);
            }
            break;
        }

        case OP_CALL_KW: {
            if (vm_call_kw(vm, (int)INSTR_A(instr), (int)INSTR_C(instr))) return 1;
            frame = FRAME; VM_REFRESH_PROTO_LOCALS();
            break;
        }

        case OP_TAIL_CALL: {
            /* `return f(...)` with nothing left to run after it (the
               compiler leaves out returns inside a try and functions
               with a defer): drop this frame first, so f takes its
               place and deep tail recursion runs in constant frames.
               The call itself is OP_CALL's, from the caller's frame;
               when anything here still needs the frame it's just an
               ordinary call and the RETURN after it does the rest. */
            int argc = (int)INSTR_C(instr);
            Value *callee = vm->sp[-argc - 1];
            /* Compiled code never steps this with its own frame still
               live: it hands the locals back first (IR_TAIL_CALL). */
            if (VAL_TAG(callee) == XS_CLOSURE &&
                vm->frame_count - 1 > stop_frame &&
                frame->closure_val && !frame->is_generator && !frame->yield_arr &&
                !frame->owns_init_inst && !vm->init_inst &&
                frame->defer_depth == 0 && frame->try_depth == 0 &&
                !frame->defer_return_ip && argc < 64) {
                Value *moved[65];
                Value **from = vm->sp - argc - 1;
                for (int k = 0; k <= argc; k++) moved[k] = from[k];
                vm->sp = from;
                upvalue_close_all(&vm->open_upvalues, frame->base);
                while (vm->sp > frame->base) value_decref(POP());
                value_decref(frame->closure_val);
                vm->frame_count--;
                frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                for (int k = 0; k <= argc; k++) PUSH(moved[k]);
            }
            goto op_call;
        }

        case OP_RETURN: {
            if (frame->defer_return_ip) {
                Value *dret = POP();
                value_decref(dret);
                if (frame->defer_depth > 0) {
                    vm_enter_defer(vm, frame);
                } else if (vm->pending_throw_exc &&
                           vm->pending_throw_frame == vm->frame_count - 1) {
                    /* This frame was mid-throw; all defers have run.
                       Drop the frame and resume the unwind with the
                       parked exception value. */
                    Value *exc = vm->pending_throw_exc;
                    vm->pending_throw_exc = NULL;
                    vm->pending_throw_frame = -1;
                    frame->defer_return_ip = NULL;
                    upvalue_close_all(&vm->open_upvalues, frame->base);
                    while (vm->sp > frame->base) value_decref(POP());
                    value_decref(frame->closure_val);
                    vm->frame_count--;
                    g_xs_pending_throw = exc;
                } else {
                    frame->ip = frame->defer_return_ip;
                    frame->defer_return_ip = NULL;
                }
                break;
            }
            Value *result = POP();
            /* run deferred blocks before returning */
            if (frame->defer_depth > 0) {
                PUSH(result);
                frame->defer_return_ip = frame->ip - 1;
                vm_enter_defer(vm, frame);
                break;
            }
            /* a return from inside a try leaves its entries open; they
               go with the frame (or every later error would think it's
               about to be caught, and not report itself) */
            if (frame->try_depth > 0) {
                g_xs_in_try -= frame->try_depth;
                if (g_xs_in_try < 0) g_xs_in_try = 0;
                frame->try_depth = 0;
            }
            int returning_frame_owned_init_inst = frame->owns_init_inst;
            upvalue_close_all(&vm->open_upvalues, frame->base);
            while (vm->sp > frame->base) value_decref(POP());
            value_decref(frame->closure_val);
            vm->frame_count--;
            if (vm->frame_count <= stop_frame) {
                if (stop_frame > 0) {
                    PUSH(result);
                    return 0;
                }
                value_decref(result);
                if (!vm->main_called) {
                    Value *main_fn = map_get_lit(vm->globals, "main");
                    if (main_fn && VAL_TAG(main_fn) == XS_CLOSURE) {
                        vm->main_called = 1;
                        value_incref(main_fn);
                        if (call_frame_push(vm, main_fn, 0) == 0) {
                            value_decref(main_fn);
                            frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                            break;
                        }
                        value_decref(main_fn);
                    }
                }
                return 0;
            }
            frame = FRAME; VM_REFRESH_PROTO_LOCALS();
            PUSH(result);
            /* Only the constructor's own init frame consumes init_inst.
               Without this guard, a nested super.init(...) returning
               while init_inst is still live strips operand-stack values
               from the outer init's frame and the original instance
               surfaces with its fields wiped. */
            if (vm->init_inst && returning_frame_owned_init_inst) {
                Value *init_retval = POP();
                value_decref(init_retval);
                Value *saved_inst = POP();
                value_decref(saved_inst);
                PUSH(vm->init_inst);
                vm->init_inst = NULL;
            }
            if (vm->spawn_task) {
                Value *spawn_retval = POP();
                Value *saved_task = POP();
                { Value *sv = xs_str("done"); map_set(saved_task->map, "_status", sv); value_decref(sv); }
                map_set(saved_task->map, "_result", spawn_retval);
                value_decref(spawn_retval);
                value_decref(vm->spawn_task);
                vm->spawn_task = NULL;
                PUSH(saved_task);
            }
            break;
        }

        case OP_MAKE_RANGE: {
            int inclusive = (int)INSTR_A(instr);
            Value *end_v = POP(), *start_v = POP();
            int64_t s = VAL_TAG(start_v)==XS_INT ? VAL_INT(start_v) : (int64_t)start_v->f;
            int64_t e = VAL_TAG(end_v)==XS_INT   ? VAL_INT(end_v)   : (int64_t)end_v->f;
            Value *r = xs_range(s, e, inclusive);
            value_decref(start_v); value_decref(end_v); PUSH(r); break;
        }

        case OP_ITER_LEN: {
            Value *iter = POP(); Value *r;
            if (VAL_TAG(iter)==XS_ARRAY||VAL_TAG(iter)==XS_TUPLE) r = xs_int(iter->arr->len);
            else if (VAL_TAG(iter)==XS_STR) r = xs_int((int64_t)utf8_strlen(iter->s, (int)strlen(iter->s)));
            else if (is_generator_val(iter)) {
                /* like a channel: ITER_GET leaves the loop when it ends */
                r = xs_int(INT64_MAX);
            }
            else if ((VAL_TAG(iter)==XS_MAP || VAL_TAG(iter)==XS_MODULE) &&
                     iter->map && map_get_lit(iter->map, "_chan_id") &&
                     VAL_TAG(map_get_lit(iter->map, "_chan_id")) == XS_INT) {
                /* Channel: report INT64_MAX so the loop's idx<len check
                   never aborts the iteration prematurely. ITER_GET does
                   blocking recv and bails to the post-loop label via
                   its sBx when the channel is closed-and-drained. */
                r = xs_int(INT64_MAX);
            }
            else if (VAL_TAG(iter)==XS_MAP||VAL_TAG(iter)==XS_MODULE) r = iter_map_len(iter);
            else if (VAL_TAG(iter)==XS_RANGE && iter->range) {
                int64_t span = iter->range->end - iter->range->start;
                if (iter->range->inclusive) span += (span >= 0) ? 1 : -1;
                int64_t step = iter->range->step ? iter->range->step : 1;
                int64_t len;
                if (step > 0) len = (span > 0) ? (span + step - 1) / step : 0;
                else           len = (span < 0) ? (-span + (-step) - 1) / (-step) : 0;
                r = xs_int(len);
            } else r = iter_bad_len(vm, iter);
            value_decref(iter); PUSH(r); break;
        }
        case OP_ITER_GET: {
            int want_pairs = INSTR_A(instr);
            Value *idx = POP(), *iter = POP(); Value *r;
            int64_t i = VAL_TAG(idx)==XS_INT ? VAL_INT(idx) : (int64_t)idx->f;
            if (VAL_TAG(iter)==XS_ARRAY||VAL_TAG(iter)==XS_TUPLE) {
                r = (i>=0&&i<iter->arr->len) ? value_incref(iter->arr->items[i]) : value_incref(XS_NULL_VAL);
            } else if (VAL_TAG(iter)==XS_STR) {
                r = iter_str_char(iter->s, i);
            } else if (is_generator_val(iter)) {
                Value *gv = NULL;
                int gr = gen_resume(iter, &gv);
                frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                if (gr != 1) {
                    /* finished (or threw, which the loop top unwinds):
                       leave through the loop's exit like a closed channel */
                    value_decref(idx);
                    value_decref(iter);
                    frame->ip += INSTR_sBx(instr);
                    break;
                }
                r = gv;
            } else if ((VAL_TAG(iter)==XS_MAP || VAL_TAG(iter)==XS_MODULE) &&
                       iter->map && map_get_lit(iter->map, "_chan_id") &&
                       VAL_TAG(map_get_lit(iter->map, "_chan_id")) == XS_INT) {
                /* Channel iteration: blocking recv until the producer
                   closes the channel. Returns null only when the buffer
                   is drained AND the channel is closed; in that case
                   skip past the loop body via the ITER_GET sBx encoded
                   by the compiler so we don't bind a phantom null. */
                extern Value *xs_chan_recv(Value *, struct Interp *);
                r = xs_chan_recv(iter, NULL);
                int chan_done = (!r || VAL_TAG(r) == XS_NULL);
                if (chan_done) {
                    if (r) value_decref(r);
                    value_decref(idx);
                    value_decref(iter);
                    int exit_off = INSTR_sBx(instr);
                    frame->ip += exit_off;
                    break;
                }
            } else if ((VAL_TAG(iter)==XS_MAP||VAL_TAG(iter)==XS_MODULE) && iter->map) {
                r = iter_map_item(iter, i, want_pairs);
            } else if (VAL_TAG(iter)==XS_RANGE && iter->range) {
                int64_t step = iter->range->step ? iter->range->step : 1;
                r = xs_int(iter->range->start + i * step);
            } else r = value_incref(XS_NULL_VAL);
            value_decref(idx); value_decref(iter); PUSH(r); break;
        }

        /* method call */
        case OP_METHOD_CALL: {
            int mc_argc   = (int)INSTR_A(instr);
            const char *mc_name = cur_consts[INSTR_Bx(instr)]->s;
            Value *mc_obj = vm->sp[-mc_argc - 1];
            Value **mc_args = vm->sp - mc_argc;
            Value *mc_result = NULL;
            int mc_called = 0; /* set to 1 if we pushed a call frame */
            int mc_unknown = 0; /* type-specific dispatch fell through */
            int mc_plugin_matched = 0;

            /* inline cache: key the site by the caller proto + IP offset so
               it survives across vm_invoke reentry without aliasing between
               protos. */
            int mc_site_id = ic_site_id(
                (int)((uintptr_t)cur_proto ^
                      (uintptr_t)(frame->ip - cur_chunk->code)));
            Value *mc_cached_fn = NULL;
            uint8_t mc_cached_is_module = 0;
            uint8_t mc_cached_needs_self = 0;
            int mc_cache_hit = 0;

            /* Universal to_str / to_string: works on every value (incl.
               instances stored as XS_MAP{__type}). Inserted before the
               XS_MAP/XS_MODULE method-resolution path so a class without
               an explicit __str__ still gets a sensible string instead
               of "no method to_str". */
            if ((strcmp(mc_name, "to_str") == 0 || strcmp(mc_name, "to_string") == 0) &&
                VAL_TAG(mc_obj) != XS_INST) {
                char *s = inst_to_str_export(NULL, mc_obj, 0);
                Value *r = xs_str(s);
                free(s);
                for (int j = 0; j < mc_argc; j++) value_decref(POP());
                value_decref(POP());
                PUSH(r);
                break;
            }

            /* Result / Option values (and null as None) */
            if ((VAL_TAG(mc_obj) == XS_NULL || xs_is_result(mc_obj)) &&
                xs_is_result_method(mc_name)) {
                Value *r = xs_result_method(mc_obj, mc_name, mc_args, mc_argc,
                                            vm_result_call, vm);
                frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                for (int j = 0; j < mc_argc; j++) value_decref(POP());
                value_decref(POP());
                PUSH(r ? r : value_incref(XS_NULL_VAL));
                break;
            }

            /* Stopwatch: { _start: float } from time.stopwatch(). */
            if (VAL_TAG(mc_obj) == XS_MAP && mc_obj->map &&
                (strcmp(mc_name, "elapsed") == 0 ||
                 strcmp(mc_name, "elapsed_ms") == 0 ||
                 strcmp(mc_name, "reset") == 0) &&
                map_get_lit(mc_obj->map, "_start")) {
                Value *sv = map_get_lit(mc_obj->map, "_start");
                double start = sv && VAL_TAG(sv) == XS_FLOAT ? sv->f
                              : sv && VAL_TAG(sv) == XS_INT ? (double)VAL_INT(sv) : 0.0;
                struct timespec ts2; clock_gettime(CLOCK_REALTIME, &ts2);
                double now2 = (double)ts2.tv_sec + (double)ts2.tv_nsec/1e9;
                if (strcmp(mc_name, "reset") == 0) {
                    Value *nv = xs_float(now2);
                    map_set(mc_obj->map, "_start", nv);
                    value_decref(nv);
                    mc_result = value_incref(XS_NULL_VAL);
                } else {
                    double e = now2 - start;
                    if (strcmp(mc_name, "elapsed_ms") == 0) e *= 1000.0;
                    mc_result = xs_float(e);
                }
                for (int j = 0; j < mc_argc; j++) value_decref(POP());
                value_decref(POP());
                PUSH(mc_result);
                break;
            }

            /* Collections wrappers (Stack, Set, Counter, Deque, PQ,
               OrderedMap) are stored as XS_MAP{_type, _data}. The
               interp had a full dispatch path; the vm previously fell
               through to the generic map-method machinery and rejected
               .push/.contains/etc with "no method". Mirror the most
               common methods here. */
            if (VAL_TAG(mc_obj) == XS_MAP && mc_obj->map && !mc_obj->map->proto) {
                Value *_ct = map_get_lit(mc_obj->map, "_type");
                if (_ct && VAL_TAG(_ct) == XS_STR && _ct->s) {
                    const char *ct = _ct->s;
                    Value *_data = map_get_lit(mc_obj->map, "_data");
                    int matched = 1;
                    if (strcmp(ct, "Stack") == 0 && _data && VAL_TAG(_data) == XS_ARRAY) {
                        XSArray *a = _data->arr;
                        if (strcmp(mc_name, "push") == 0) {
                            if (mc_argc >= 1) array_push(a, mc_args[0]);
                            mc_result = value_incref(XS_NULL_VAL);
                        } else if (strcmp(mc_name, "pop") == 0) {
                            if (a->len == 0) mc_result = value_incref(XS_NULL_VAL);
                            else { mc_result = a->items[a->len-1]; a->len--; }
                        } else if (strcmp(mc_name, "peek") == 0) {
                            mc_result = a->len ? value_incref(a->items[a->len-1])
                                                : value_incref(XS_NULL_VAL);
                        } else if (strcmp(mc_name, "len") == 0 || strcmp(mc_name, "size") == 0) {
                            mc_result = xs_int(a->len);
                        } else if (strcmp(mc_name, "is_empty") == 0) {
                            mc_result = xs_bool(a->len == 0);
                        } else if (strcmp(mc_name, "to_array") == 0) {
                            Value *r = xs_array_new();
                            for (int j = 0; j < a->len; j++)
                                array_push(r->arr, a->items[j]);
                            mc_result = r;
                        } else if (strcmp(mc_name, "clear") == 0) {
                            for (int j = 0; j < a->len; j++) value_decref(a->items[j]);
                            a->len = 0;
                            mc_result = value_incref(XS_NULL_VAL);
                        } else matched = 0;
                    } else if (strcmp(ct, "Set") == 0 && _data && VAL_TAG(_data) == XS_MAP) {
                        XSMap *sd = _data->map;
                        if (strcmp(mc_name, "add") == 0) {
                            if (mc_argc >= 1) {
                                char *k = value_str(mc_args[0]);
                                Value *tv = value_incref(XS_TRUE_VAL);
                                map_set(sd, k, tv); value_decref(tv);
                                free(k);
                            }
                            mc_result = value_incref(XS_NULL_VAL);
                        } else if (strcmp(mc_name, "remove") == 0) {
                            if (mc_argc >= 1) {
                                char *k = value_str(mc_args[0]);
                                map_del(sd, k); free(k);
                            }
                            mc_result = value_incref(XS_NULL_VAL);
                        } else if (strcmp(mc_name, "has") == 0 ||
                                   strcmp(mc_name, "contains") == 0 ||
                                   strcmp(mc_name, "includes") == 0) {
                            int hit = 0;
                            if (mc_argc >= 1) {
                                char *k = value_str(mc_args[0]);
                                hit = map_has(sd, k);
                                free(k);
                            }
                            mc_result = xs_bool(hit);
                        } else if (strcmp(mc_name, "len") == 0 || strcmp(mc_name, "size") == 0) {
                            mc_result = xs_int(sd->len);
                        } else if (strcmp(mc_name, "is_empty") == 0) {
                            mc_result = xs_bool(sd->len == 0);
                        } else if (strcmp(mc_name, "to_array") == 0) {
                            Value *r = xs_array_new();
                            int nk = 0; char **ks = map_keys(sd, &nk);
                            for (int j = 0; j < nk; j++) {
                                array_take(r->arr, xs_str(ks[j]));
                                free(ks[j]);
                            }
                            free(ks);
                            mc_result = r;
                        } else if (strcmp(mc_name, "clear") == 0) {
                            int nk = 0; char **ks = map_keys(sd, &nk);
                            for (int j = 0; j < nk; j++) {
                                map_del(sd, ks[j]); free(ks[j]);
                            }
                            free(ks);
                            mc_result = value_incref(XS_NULL_VAL);
                        } else if (strcmp(mc_name, "union") == 0 ||
                                   strcmp(mc_name, "intersection") == 0 ||
                                   strcmp(mc_name, "difference") == 0) {
                            /* Build a fresh Set wrapper and populate
                               from sd / other based on the op. */
                            int op_union = strcmp(mc_name, "union") == 0;
                            int op_inter = strcmp(mc_name, "intersection") == 0;
                            Value *ns = xs_map_new();
                            Value *nt = xs_str("Set"); map_set(ns->map, "_type", nt); value_decref(nt);
                            Value *nd = xs_map_new(); map_set(ns->map, "_data", nd); value_decref(nd);
                            XSMap *odata = NULL;
                            if (mc_argc >= 1 && VAL_TAG(mc_args[0]) == XS_MAP) {
                                Value *od = map_get_lit(mc_args[0]->map, "_data");
                                if (od && VAL_TAG(od) == XS_MAP) odata = od->map;
                            }
                            int nk = 0; char **ks = map_keys(sd, &nk);
                            for (int j = 0; j < nk; j++) {
                                int has_other = odata && map_has(odata, ks[j]);
                                int keep = op_union ? 1 :
                                            op_inter ? has_other : !has_other;
                                if (keep) {
                                    Value *tv = value_incref(XS_TRUE_VAL);
                                    map_set(nd->map, ks[j], tv);
                                    value_decref(tv);
                                }
                                free(ks[j]);
                            }
                            free(ks);
                            if (op_union && odata) {
                                int nk2 = 0; char **ks2 = map_keys(odata, &nk2);
                                for (int j = 0; j < nk2; j++) {
                                    Value *tv = value_incref(XS_TRUE_VAL);
                                    map_set(nd->map, ks2[j], tv);
                                    value_decref(tv);
                                    free(ks2[j]);
                                }
                                free(ks2);
                            }
                            mc_result = ns;
                        } else matched = 0;
                    } else if (strcmp(ct, "Deque") == 0 && _data && VAL_TAG(_data) == XS_ARRAY) {
                        XSArray *a = _data->arr;
                        if (strcmp(mc_name, "push_back") == 0 ||
                            strcmp(mc_name, "push") == 0 ||
                            strcmp(mc_name, "append") == 0) {
                            if (mc_argc >= 1) array_push(a, mc_args[0]);
                            mc_result = value_incref(XS_NULL_VAL);
                        } else if (strcmp(mc_name, "push_front") == 0) {
                            if (mc_argc >= 1) {
                                array_push(a, XS_NULL_VAL);
                                for (int j = a->len - 1; j > 0; j--) a->items[j] = a->items[j - 1];
                                a->items[0] = value_incref(mc_args[0]);
                            }
                            mc_result = value_incref(XS_NULL_VAL);
                        } else if (strcmp(mc_name, "pop_back") == 0 ||
                                   strcmp(mc_name, "pop") == 0) {
                            if (a->len == 0) mc_result = value_incref(XS_NULL_VAL);
                            else { mc_result = a->items[a->len - 1]; a->len--; }
                        } else if (strcmp(mc_name, "pop_front") == 0) {
                            if (a->len == 0) mc_result = value_incref(XS_NULL_VAL);
                            else {
                                mc_result = a->items[0];
                                for (int j = 0; j < a->len - 1; j++) a->items[j] = a->items[j + 1];
                                a->len--;
                            }
                        } else if (strcmp(mc_name, "front") == 0 || strcmp(mc_name, "first") == 0) {
                            mc_result = a->len ? value_incref(a->items[0]) : value_incref(XS_NULL_VAL);
                        } else if (strcmp(mc_name, "back") == 0 || strcmp(mc_name, "last") == 0) {
                            mc_result = a->len ? value_incref(a->items[a->len - 1]) : value_incref(XS_NULL_VAL);
                        } else if (strcmp(mc_name, "len") == 0 || strcmp(mc_name, "size") == 0) {
                            mc_result = xs_int(a->len);
                        } else if (strcmp(mc_name, "is_empty") == 0) {
                            mc_result = xs_bool(a->len == 0);
                        } else if (strcmp(mc_name, "to_array") == 0) {
                            Value *r = xs_array_new();
                            for (int j = 0; j < a->len; j++)
                                array_push(r->arr, a->items[j]);
                            mc_result = r;
                        } else matched = 0;
                    } else if (strcmp(ct, "OrderedMap") == 0) {
                        Value *_keys = map_get_lit(mc_obj->map, "_keys");
                        Value *_dt = map_get_lit(mc_obj->map, "_data");
                        if (_keys && VAL_TAG(_keys) == XS_ARRAY &&
                            _dt && VAL_TAG(_dt) == XS_MAP) {
                            XSArray *ka = _keys->arr;
                            XSMap *dm = _dt->map;
                            if (strcmp(mc_name, "set") == 0 || strcmp(mc_name, "insert") == 0) {
                                if (mc_argc >= 2 && VAL_TAG(mc_args[0]) == XS_STR) {
                                    if (!map_has(dm, mc_args[0]->s))
                                        array_take(ka, xs_str(mc_args[0]->s));
                                    map_set(dm, mc_args[0]->s, mc_args[1]);
                                }
                                mc_result = value_incref(XS_NULL_VAL);
                            } else if (strcmp(mc_name, "get") == 0 && mc_argc >= 1 && VAL_TAG(mc_args[0]) == XS_STR) {
                                Value *v = map_get(dm, mc_args[0]->s);
                                mc_result = v ? value_incref(v)
                                              : (mc_argc >= 2 ? value_incref(mc_args[1])
                                                              : value_incref(XS_NULL_VAL));
                            } else if (strcmp(mc_name, "keys") == 0) {
                                Value *r = xs_array_new();
                                for (int j = 0; j < ka->len; j++)
                                    array_push(r->arr, ka->items[j]);
                                mc_result = r;
                            } else if (strcmp(mc_name, "values") == 0) {
                                Value *r = xs_array_new();
                                for (int j = 0; j < ka->len; j++) {
                                    Value *k = ka->items[j];
                                    if (k && VAL_TAG(k) == XS_STR) {
                                        Value *v = map_get(dm, k->s);
                                        if (v) array_push(r->arr, v);
                                    }
                                }
                                mc_result = r;
                            } else if (strcmp(mc_name, "entries") == 0 || strcmp(mc_name, "items") == 0) {
                                Value *r = xs_array_new();
                                for (int j = 0; j < ka->len; j++) {
                                    Value *k = ka->items[j];
                                    if (k && VAL_TAG(k) == XS_STR) {
                                        Value *v = map_get(dm, k->s);
                                        Value *t = xs_tuple_new();
                                        array_push(t->arr, k);
                                        array_push(t->arr, v ? v : XS_NULL_VAL);
                                        array_push(r->arr, t);
                                    }
                                }
                                mc_result = r;
                            } else if (strcmp(mc_name, "len") == 0 || strcmp(mc_name, "size") == 0) {
                                mc_result = xs_int(ka->len);
                            } else if (strcmp(mc_name, "contains") == 0 ||
                                       strcmp(mc_name, "has_key") == 0 ||
                                       strcmp(mc_name, "includes") == 0) {
                                mc_result = (mc_argc >= 1 && VAL_TAG(mc_args[0]) == XS_STR &&
                                             map_has(dm, mc_args[0]->s))
                                            ? value_incref(XS_TRUE_VAL)
                                            : value_incref(XS_FALSE_VAL);
                            } else matched = 0;
                        } else matched = 0;
                    } else if (strcmp(ct, "Counter") == 0) {
                        XSMap *cm = mc_obj->map;
                        if (strcmp(mc_name, "values") == 0) {
                            Value *r = xs_array_new();
                            int nk = 0; char **ks = map_keys(cm, &nk);
                            for (int j = 0; j < nk; j++) {
                                if (strcmp(ks[j], "_type") != 0) {
                                    Value *v = map_get(cm, ks[j]);
                                    if (v) array_push(r->arr, v);
                                }
                                free(ks[j]);
                            }
                            free(ks);
                            mc_result = r;
                        } else if (strcmp(mc_name, "keys") == 0) {
                            Value *r = xs_array_new();
                            int nk = 0; char **ks = map_keys(cm, &nk);
                            for (int j = 0; j < nk; j++) {
                                if (strcmp(ks[j], "_type") != 0)
                                    array_take(r->arr, xs_str(ks[j]));
                                free(ks[j]);
                            }
                            free(ks);
                            mc_result = r;
                        } else if (strcmp(mc_name, "len") == 0 || strcmp(mc_name, "size") == 0) {
                            int64_t sz = 0;
                            int nk = 0; char **ks = map_keys(cm, &nk);
                            for (int j = 0; j < nk; j++) {
                                if (strcmp(ks[j], "_type") != 0) sz++;
                                free(ks[j]);
                            }
                            free(ks);
                            mc_result = xs_int(sz);
                        } else if (strcmp(mc_name, "total") == 0) {
                            int64_t total = 0;
                            int nk = 0; char **ks = map_keys(cm, &nk);
                            for (int j = 0; j < nk; j++) {
                                if (strcmp(ks[j], "_type") != 0) {
                                    Value *v = map_get(cm, ks[j]);
                                    if (v && VAL_TAG(v) == XS_INT) total += VAL_INT(v);
                                }
                                free(ks[j]);
                            }
                            free(ks);
                            mc_result = xs_int(total);
                        } else matched = 0;
                    } else if (strcmp(ct, "PriorityQueue") == 0 && _data && VAL_TAG(_data) == XS_ARRAY) {
                        XSArray *a = _data->arr;
                        if (strcmp(mc_name, "push") == 0 && mc_argc >= 1) {
                            /* push(item, priority) -- priority defaults to
                               0 when missing; entries store [item, prio]
                               so pop returns the item, sorted descending
                               by priority (matches interp). */
                            double prio = 0.0;
                            if (mc_argc >= 2) {
                                if (VAL_TAG(mc_args[1]) == XS_INT) prio = (double)VAL_INT(mc_args[1]);
                                else if (VAL_TAG(mc_args[1]) == XS_FLOAT) prio = mc_args[1]->f;
                            }
                            Value *entry = xs_array_new();
                            array_push(entry->arr, mc_args[0]);
                            array_take(entry->arr, xs_float(prio));
                            int pos = a->len;
                            for (int j = 0; j < a->len; j++) {
                                Value *ej = a->items[j];
                                if (VAL_TAG(ej) == XS_ARRAY && ej->arr->len >= 2) {
                                    double ep = VAL_TAG(ej->arr->items[1]) == XS_FLOAT
                                                ? ej->arr->items[1]->f
                                                : (double)VAL_INT(ej->arr->items[1]);
                                    if (prio > ep) { pos = j; break; }
                                }
                            }
                            array_push(a, XS_NULL_VAL);
                            for (int j = a->len - 1; j > pos; j--) a->items[j] = a->items[j - 1];
                            a->items[pos] = entry;
                            mc_result = value_incref(XS_NULL_VAL);
                        } else if (strcmp(mc_name, "pop") == 0) {
                            if (a->len == 0) mc_result = value_incref(XS_NULL_VAL);
                            else {
                                Value *entry = a->items[0];
                                for (int j = 0; j < a->len - 1; j++) a->items[j] = a->items[j + 1];
                                a->len--;
                                Value *item = (VAL_TAG(entry) == XS_ARRAY && entry->arr->len >= 1)
                                              ? value_incref(entry->arr->items[0])
                                              : value_incref(XS_NULL_VAL);
                                value_decref(entry);
                                mc_result = item;
                            }
                        } else if (strcmp(mc_name, "peek") == 0) {
                            if (a->len == 0) mc_result = value_incref(XS_NULL_VAL);
                            else {
                                Value *entry = a->items[0];
                                mc_result = (VAL_TAG(entry) == XS_ARRAY && entry->arr->len >= 1)
                                            ? value_incref(entry->arr->items[0])
                                            : value_incref(XS_NULL_VAL);
                            }
                        } else if (strcmp(mc_name, "len") == 0) {
                            mc_result = xs_int(a->len);
                        } else if (strcmp(mc_name, "is_empty") == 0) {
                            mc_result = xs_bool(a->len == 0);
                        } else matched = 0;
                    } else {
                        matched = 0;
                    }
                    if (matched && mc_result) {
                        for (int j = 0; j < mc_argc; j++) value_decref(POP());
                        value_decref(POP());
                        PUSH(mc_result);
                        break;
                    }
                }
            }

            if (VAL_TAG(mc_obj) == XS_MAP || VAL_TAG(mc_obj) == XS_MODULE) {
                /* hot path: the cache already has the resolved callable
                   and the dispatch flags (module-vs-self, self arity)
                   from the first miss, so we can skip every map_get
                   probe below and drop straight into invocation. The
                   method-name key is the const-pool pointer so hit
                   checks are a pointer compare, not a strcmp.
                   For struct/class instances we fold __type's string
                   content into the tag so two distinct types whose
                   instance maps happen to land in the same heap slot
                   (the classic short-lived `greet(A()); greet(B())`
                   shape) don't share a cache slot and dispatch the
                   first type's method to the second. */
                if (mc_obj->map->proto) {
                    /* an instance: its method table is one lookup away,
                       and caching by map address would miss for every
                       new instance */
                    Value *m = map_get(mc_obj->map, mc_name);
                    if (m && (VAL_TAG(m) == XS_CLOSURE || VAL_TAG(m) == XS_NATIVE ||
                              VAL_TAG(m) == XS_FUNC)) {
                        mc_cached_fn = m;
                        goto map_generic_method;
                    }
                } else {
                    int64_t type_tag = (int64_t)(intptr_t)mc_obj->map;
                    Value *type_name = map_get_lit(mc_obj->map, "__type");
                    if (type_name && VAL_TAG(type_name) == XS_STR && type_name->s) {
                        uint64_t h = 1469598103934665603ULL;
                        for (const char *p = type_name->s; *p; p++) {
                            h ^= (uint8_t)*p; h *= 1099511628211ULL;
                        }
                        type_tag ^= (int64_t)h;
                    }
                    Value *cached = map_ic_lookup(mc_site_id, type_tag, mc_name,
                                                  &mc_cached_is_module,
                                                  &mc_cached_needs_self, mc_obj);
                    if (cached && (VAL_TAG(cached) == XS_CLOSURE ||
                                   VAL_TAG(cached) == XS_NATIVE ||
                                   VAL_TAG(cached) == XS_FUNC)) {
                        mc_cached_fn = cached;
                        mc_cache_hit = 1;
                        goto map_generic_method;
                    }
                }
                /* Prefer a user-defined method stored on the map over
                   generic fallbacks. Modules like `fs` define their own
                   size/len that must not be shadowed by the map method. */
                {
                    Value *user_fn = map_get(mc_obj->map, mc_name);
                    if (user_fn && (VAL_TAG(user_fn) == XS_NATIVE ||
                                    VAL_TAG(user_fn) == XS_CLOSURE ||
                                    VAL_TAG(user_fn) == XS_FUNC)) {
                        goto map_generic_method;
                    }
                }
                Value *_gen_type = map_get_lit(mc_obj->map, "__type");
                if (_gen_type && VAL_TAG(_gen_type) == XS_STR &&
                    strcmp(_gen_type->s, "generator") == 0 &&
                    (strcmp(mc_name, "to_array") == 0 ||
                     strcmp(mc_name, "collect") == 0 ||
                     strcmp(mc_name, "to_list") == 0)) {
                    mc_result = gen_drain(mc_obj);
                    frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                } else if (_gen_type && VAL_TAG(_gen_type) == XS_STR &&
                    strcmp(_gen_type->s, "generator") == 0 &&
                    strcmp(mc_name, "next") == 0) {
                    Value *gv = NULL;
                    int gr = gen_resume(mc_obj, &gv);
                    frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                    mc_result = xs_map_new();
                    map_set(mc_result->map, "value", gr == 1 ? gv : XS_NULL_VAL);
                    if (gr == 1) value_decref(gv);
                    map_set(mc_result->map, "done", gr == 1 ? XS_FALSE_VAL : XS_TRUE_VAL);
                } else if (strcmp(mc_name,"keys")==0) {
                    /* walk m->order so callers see insertion order, not
                       bucket order; the bucket walk used to leak hash
                       layout to user code and made interp / vm disagree
                       on .keys() / .values() / .entries() output. */
                    Value *arr=xs_array_new();
                    for(int oi=0; oi < mc_obj->map->len; oi++) {
                        int bi = mc_obj->map->order[oi];
                        if (bi >= 0 && bi < mc_obj->map->cap &&
                            mc_obj->map->keys[bi]) {
                            Value *k=xs_str(mc_obj->map->keys[bi]);
                            array_push(arr->arr,k); value_decref(k);
                        }
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"values")==0) {
                    Value *arr=xs_array_new();
                    for(int oi=0; oi < mc_obj->map->len; oi++) {
                        int bi = mc_obj->map->order[oi];
                        if (bi >= 0 && bi < mc_obj->map->cap &&
                            mc_obj->map->keys[bi])
                            array_push(arr->arr, mc_obj->map->vals[bi]);
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"entries")==0||strcmp(mc_name,"items")==0||
                           strcmp(mc_name,"to_array")==0||strcmp(mc_name,"to_pairs")==0) {
                    Value *arr=xs_array_new();
                    for(int oi=0; oi < mc_obj->map->len; oi++) {
                        int bi = mc_obj->map->order[oi];
                        if (bi >= 0 && bi < mc_obj->map->cap &&
                            mc_obj->map->keys[bi]) {
                            Value *pair=xs_tuple_new();
                            array_take(pair->arr, xs_str(mc_obj->map->keys[bi]));
                            array_push(pair->arr, mc_obj->map->vals[bi]);
                            array_push(arr->arr,pair);
                        }
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"map")==0 && mc_argc>=1) {
                    Value *out = xs_map_new();
                    for (int oj_ = 0, j = 0; oj_ < mc_obj->map->len && ((j = mc_obj->map->order[oj_]), 1); oj_++) {
                        if (!mc_obj->map->keys[j]) continue;
                        Value *k = xs_str(mc_obj->map->keys[j]);
                        Value *v = mc_obj->map->vals[j];
                        Value *a[2] = { k, v ? v : XS_NULL_VAL };
                        Value *r = vm_invoke(vm, mc_args[0], a, 2);
                        frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                        if (r) { map_set(out->map, mc_obj->map->keys[j], r); value_decref(r); }
                        value_decref(k);
                    }
                    mc_result = out;
                } else if (strcmp(mc_name,"filter")==0 && mc_argc>=1) {
                    Value *out = xs_map_new();
                    for (int oj_ = 0, j = 0; oj_ < mc_obj->map->len && ((j = mc_obj->map->order[oj_]), 1); oj_++) {
                        if (!mc_obj->map->keys[j]) continue;
                        Value *k = xs_str(mc_obj->map->keys[j]);
                        Value *v = mc_obj->map->vals[j];
                        Value *a[2] = { k, v ? v : XS_NULL_VAL };
                        Value *r = vm_invoke(vm, mc_args[0], a, 2);
                        frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                        int keep = r && value_truthy(r);
                        if (r) value_decref(r);
                        if (keep && v) map_set(out->map, mc_obj->map->keys[j], v);
                        value_decref(k);
                    }
                    mc_result = out;
                } else if (strcmp(mc_name,"merge")==0 && mc_argc>=1 &&
                           (VAL_TAG(mc_args[0])==XS_MAP || VAL_TAG(mc_args[0])==XS_MODULE)) {
                    Value *out = xs_map_new();
                    for (int oj_ = 0, j = 0; oj_ < mc_obj->map->len && ((j = mc_obj->map->order[oj_]), 1); oj_++)
                        if (mc_obj->map->keys[j])
                            map_set(out->map, mc_obj->map->keys[j], mc_obj->map->vals[j]);
                    for (int oj_ = 0, j = 0; oj_ < mc_args[0]->map->len && ((j = mc_args[0]->map->order[oj_]), 1); oj_++)
                        if (mc_args[0]->map->keys[j])
                            map_set(out->map, mc_args[0]->map->keys[j], mc_args[0]->map->vals[j]);
                    mc_result = out;
                } else if (strcmp(mc_name,"len")==0||strcmp(mc_name,"size")==0||
                           strcmp(mc_name,"length")==0||(strcmp(mc_name,"count")==0&&mc_argc==0)) {
                    Value *ch_type = map_get_lit(mc_obj->map, "__type");
                    if (ch_type && VAL_TAG(ch_type) == XS_STR && strcmp(ch_type->s, "channel") == 0) {
                        Value *buf = map_get_lit(mc_obj->map, "_buf");
                        mc_result = xs_int(buf && VAL_TAG(buf) == XS_ARRAY ? buf->arr->len : 0);
                    } else
                    mc_result=xs_int(mc_obj->map->len);
                } else if (strcmp(mc_name,"has")==0||strcmp(mc_name,"contains_key")==0||
                           strcmp(mc_name,"has_key")==0||strcmp(mc_name,"contains")==0||
                           strcmp(mc_name,"includes")==0) {
                    mc_result=(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR&&map_get(mc_obj->map,mc_args[0]->s))
                        ? value_incref(XS_TRUE_VAL) : value_incref(XS_FALSE_VAL);
                } else if ((strcmp(mc_name,"get")==0 || strcmp(mc_name,"get_or")==0)
                           && mc_argc>=1 && VAL_TAG(mc_args[0])==XS_STR) {
                    Value *v=map_get(mc_obj->map,mc_args[0]->s);
                    mc_result=v?value_incref(v):(mc_argc>=2?value_incref(mc_args[1]):value_incref(XS_NULL_VAL));
                } else if ((strcmp(mc_name,"set")==0||strcmp(mc_name,"insert")==0)&&mc_argc>=2&&VAL_TAG(mc_args[0])==XS_STR) {
                    /* check if this is a plugin global.set: delegate to native */
                    Value *set_fn = map_get_lit(mc_obj->map, "set");
                    if (set_fn && VAL_TAG(set_fn) == XS_NATIVE) {
                        goto map_generic_method;
                    }
                    map_set(mc_obj->map,mc_args[0]->s,mc_args[1]);
                    mc_result=value_incref(XS_NULL_VAL);
                } else if ((strcmp(mc_name,"delete")==0||strcmp(mc_name,"remove")==0) &&
                           !map_get_lit(mc_obj->map, "__type") &&
                           !map_get_lit(mc_obj->map, "__methods")) {
                    if(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR) {
                        map_del(mc_obj->map,mc_args[0]->s);
                    }
                    mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"send")==0 && mc_argc>=1) {
                    Value *ch_type = map_get_lit(mc_obj->map, "__type");
                    if (ch_type && VAL_TAG(ch_type) == XS_STR && strcmp(ch_type->s, "channel") == 0) {
                        extern int xs_chan_send(Value *, Value *);
                        if (!xs_chan_send(mc_obj, mc_args[0])) {
                            Value *err = xs_error_new("ChannelClosed",
                                "send on closed channel", NULL);
                            g_xs_pending_throw = err;
                            mc_result = value_incref(XS_NULL_VAL);
                        } else {
                            mc_result = value_incref(XS_NULL_VAL);
                        }
                    } else goto map_generic_method;
                } else if (strcmp(mc_name,"recv")==0 || strcmp(mc_name,"try_recv")==0
                                                        || strcmp(mc_name,"recv_pair")==0) {
                    Value *ch_type = map_get_lit(mc_obj->map, "__type");
                    if (ch_type && VAL_TAG(ch_type) == XS_STR && strcmp(ch_type->s, "channel") == 0) {
                        if (strcmp(mc_name, "try_recv") == 0) {
                            extern Value *xs_chan_try_recv(Value *);
                            mc_result = xs_chan_try_recv(mc_obj);
                        } else if (strcmp(mc_name, "recv_pair") == 0) {
                            extern Value *xs_chan_recv(Value *, struct Interp *);
                            extern int xs_chan_is_closed(Value *);
                            extern int xs_chan_len(Value *);
                            Value *v = xs_chan_recv(mc_obj, NULL);
                            int ok = !(VAL_TAG(v) == XS_NULL
                                       && xs_chan_is_closed(mc_obj)
                                       && xs_chan_len(mc_obj) == 0);
                            Value *t = xs_tuple_new();
                            array_push(t->arr, v);
                            array_push(t->arr, ok ? XS_TRUE_VAL : XS_FALSE_VAL);
                            mc_result = t;
                        } else {
                            extern Value *xs_chan_recv(Value *, struct Interp *);
                            mc_result = xs_chan_recv(mc_obj, NULL);
                        }
                    } else goto map_generic_method;
                } else if (strcmp(mc_name,"close")==0) {
                    Value *ch_type = map_get_lit(mc_obj->map, "__type");
                    if (ch_type && VAL_TAG(ch_type) == XS_STR && strcmp(ch_type->s, "channel") == 0) {
                        extern void xs_chan_close(Value *);
                        xs_chan_close(mc_obj);
                        mc_result = value_incref(XS_NULL_VAL);
                    } else goto map_generic_method;
                } else if (strcmp(mc_name,"is_closed")==0) {
                    Value *ch_type = map_get_lit(mc_obj->map, "__type");
                    if (ch_type && VAL_TAG(ch_type) == XS_STR && strcmp(ch_type->s, "channel") == 0) {
                        extern int xs_chan_is_closed(Value *);
                        mc_result = xs_bool(xs_chan_is_closed(mc_obj));
                    } else goto map_generic_method;
                } else if (strcmp(mc_name,"cap")==0) {
                    Value *ch_type = map_get_lit(mc_obj->map, "__type");
                    if (ch_type && VAL_TAG(ch_type) == XS_STR && strcmp(ch_type->s, "channel") == 0) {
                        extern int xs_chan_cap(Value *);
                        mc_result = xs_int(xs_chan_cap(mc_obj));
                    } else goto map_generic_method;
                } else if (strcmp(mc_name,"is_empty")==0) {
                    Value *ch_type = map_get_lit(mc_obj->map, "__type");
                    if (ch_type && VAL_TAG(ch_type) == XS_STR && strcmp(ch_type->s, "channel") == 0) {
                        extern int xs_chan_len(Value *);
                        mc_result = xs_bool(xs_chan_len(mc_obj) == 0);
                    } else {
                        mc_result = xs_bool(mc_obj->map->len == 0);
                    }
                } else if (strcmp(mc_name,"is_full")==0) {
                    Value *ch_type = map_get_lit(mc_obj->map, "__type");
                    if (ch_type && VAL_TAG(ch_type) == XS_STR && strcmp(ch_type->s, "channel") == 0) {
                        extern int xs_chan_is_full(Value *);
                        mc_result = xs_bool(xs_chan_is_full(mc_obj));
                    } else goto map_generic_method;
                } else if (strcmp(mc_name,"merge")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_MAP) {
                    for(int oj_=0,j=0;oj_<mc_args[0]->map->len&&((j=mc_args[0]->map->order[oj_]),1);oj_++){
                        if(mc_args[0]->map->keys[j])
                            map_set(mc_obj->map,mc_args[0]->map->keys[j], mc_args[0]->map->vals[j]);
                    }
                    mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"clone")==0||strcmp(mc_name,"copy")==0) {
                    Value *m=xs_map_new();
                    for(int oj_=0,j=0;oj_<mc_obj->map->len&&((j=mc_obj->map->order[oj_]),1);oj_++){
                        if(mc_obj->map->keys[j])
                            map_set(m->map,mc_obj->map->keys[j],mc_obj->map->vals[j]);
                    }
                    map_set_proto(m->map, mc_obj->map->proto);
                    mc_result=m;
                } else if (strcmp(mc_name,"items")==0) {
                    /* alias for entries */
                    Value *arr=xs_array_new();
                    for(int oj_=0,j=0;oj_<mc_obj->map->len&&((j=mc_obj->map->order[oj_]),1);oj_++){
                        if(mc_obj->map->keys[j]){
                            Value *pair=xs_tuple_new();
                            array_take(pair->arr, xs_str(mc_obj->map->keys[j]));
                            array_push(pair->arr, mc_obj->map->vals[j]);
                            array_push(arr->arr,pair);
                        }
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"has_key")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR) {
                    mc_result=map_get(mc_obj->map,mc_args[0]->s)?value_incref(XS_TRUE_VAL):value_incref(XS_FALSE_VAL);
                } else if (strcmp(mc_name,"intersection")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_MAP) {
                    Value *m=xs_map_new();
                    for(int oj_=0,j=0;oj_<mc_obj->map->len&&((j=mc_obj->map->order[oj_]),1);oj_++){
                        if(mc_obj->map->keys[j]&&map_get(mc_args[0]->map,mc_obj->map->keys[j]))
                            map_set(m->map,mc_obj->map->keys[j], mc_obj->map->vals[j]);
                    }
                    mc_result=m;
                } else if (strcmp(mc_name,"union")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_MAP) {
                    Value *m=xs_map_new();
                    for(int oj_=0,j=0;oj_<mc_obj->map->len&&((j=mc_obj->map->order[oj_]),1);oj_++){
                        if(mc_obj->map->keys[j])
                            map_set(m->map,mc_obj->map->keys[j], mc_obj->map->vals[j]);
                    }
                    for(int oj_=0,j=0;oj_<mc_args[0]->map->len&&((j=mc_args[0]->map->order[oj_]),1);oj_++){
                        if(mc_args[0]->map->keys[j]&&!map_get(m->map,mc_args[0]->map->keys[j]))
                            map_set(m->map,mc_args[0]->map->keys[j], mc_args[0]->map->vals[j]);
                    }
                    mc_result=m;
                } else if (strcmp(mc_name,"difference")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_MAP) {
                    Value *m=xs_map_new();
                    for(int oj_=0,j=0;oj_<mc_obj->map->len&&((j=mc_obj->map->order[oj_]),1);oj_++){
                        if(mc_obj->map->keys[j]&&!map_get(mc_args[0]->map,mc_obj->map->keys[j]))
                            map_set(m->map,mc_obj->map->keys[j], mc_obj->map->vals[j]);
                    }
                    mc_result=m;
                } else if (strcmp(mc_name,"most_common")==0) {
                    /* collect non-meta entries, sort by value descending,
                       return top n. Skips _type so a Counter doesn't
                       leak its tag into the most-common list. */
                    Value *arr=xs_array_new();
                    for(int oj_=0,j=0;oj_<mc_obj->map->len&&((j=mc_obj->map->order[oj_]),1);oj_++){
                        if(mc_obj->map->keys[j] &&
                           strcmp(mc_obj->map->keys[j], "_type") != 0){
                            Value *pair=xs_tuple_new();
                            array_take(pair->arr, xs_str(mc_obj->map->keys[j]));
                            array_push(pair->arr, mc_obj->map->vals[j]);
                            array_push(arr->arr,pair);
                        }
                    }
                    int alen=arr->arr->len;
                    int64_t n2=(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT)?VAL_INT(mc_args[0]):alen;
                    for(int j=0;j<alen-1;j++) for(int k=0;k<alen-1-j;k++){
                        Value *va=arr->arr->items[k]->arr->items[1];
                        Value *vb=arr->arr->items[k+1]->arr->items[1];
                        if(value_cmp(va,vb)<0){
                            Value *tmp=arr->arr->items[k]; arr->arr->items[k]=arr->arr->items[k+1]; arr->arr->items[k+1]=tmp;
                        }
                    }
                    while(arr->arr->len>n2&&arr->arr->len>0) value_decref(arr->arr->items[--arr->arr->len]);
                    mc_result=arr;
                } else if (strcmp(mc_name,"clear")==0&&!mc_obj->map->proto) {
                    int nk=0; char **ks=map_keys(mc_obj->map,&nk);
                    for(int j=0;j<nk;j++){ map_del(mc_obj->map,ks[j]); free(ks[j]); }
                    free(ks);
                    mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"elapsed")==0) {
                    Value *start_v = map_get_lit(mc_obj->map, "_start");
                    if (start_v && (VAL_TAG(start_v) == XS_FLOAT || VAL_TAG(start_v) == XS_INT)) {
                        struct timespec _ts; clock_gettime(CLOCK_REALTIME, &_ts);
                        double now = (double)_ts.tv_sec + (double)_ts.tv_nsec/1e9;
                        double start = VAL_TAG(start_v) == XS_FLOAT ? start_v->f : (double)VAL_INT(start_v);
                        mc_result = xs_float(now - start);
                    } else mc_result = value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"to_map")==0) {
                    mc_result=value_incref(mc_obj);
                } else if (strcmp(mc_name,"unwrap")==0) {
                    Value *tag_v = map_get_lit(mc_obj->map, "_tag");
                    Value *val_v = map_get_lit(mc_obj->map, "_val");
                    if (tag_v && VAL_TAG(tag_v) == XS_STR && strcmp(tag_v->s, "Err")==0) {
                        char *es = val_v ? value_str(val_v) : xs_strdup("Err");
                        fprintf(stderr, "unwrap called on Err: %s\n", es); free(es);
                        mc_result = value_incref(XS_NULL_VAL);
                    } else if (tag_v && VAL_TAG(tag_v) == XS_STR && strcmp(tag_v->s, "None")==0) {
                        fprintf(stderr, "unwrap called on None\n");
                        mc_result = value_incref(XS_NULL_VAL);
                    } else {
                        mc_result = val_v ? value_incref(val_v) : value_incref(XS_NULL_VAL);
                    }
                } else if (strcmp(mc_name,"unwrap_or")==0&&mc_argc>=1) {
                    Value *tag_v = map_get_lit(mc_obj->map, "_tag");
                    Value *val_v = map_get_lit(mc_obj->map, "_val");
                    int is_err = tag_v && VAL_TAG(tag_v) == XS_STR &&
                        (strcmp(tag_v->s,"Err")==0 || strcmp(tag_v->s,"None")==0);
                    mc_result = is_err ? value_incref(mc_args[0]) : (val_v ? value_incref(val_v) : value_incref(XS_NULL_VAL));
                } else if (strcmp(mc_name,"is_ok")==0) {
                    Value *tag_v = map_get_lit(mc_obj->map, "_tag");
                    mc_result = xs_bool(tag_v && VAL_TAG(tag_v) == XS_STR && strcmp(tag_v->s,"Ok")==0);
                } else if (strcmp(mc_name,"is_err")==0) {
                    Value *tag_v = map_get_lit(mc_obj->map, "_tag");
                    mc_result = xs_bool(tag_v && VAL_TAG(tag_v) == XS_STR && strcmp(tag_v->s,"Err")==0);
                } else if (strcmp(mc_name,"is_some")==0) {
                    Value *tag_v = map_get_lit(mc_obj->map, "_tag");
                    mc_result = xs_bool(tag_v && VAL_TAG(tag_v) == XS_STR && strcmp(tag_v->s,"Some")==0);
                } else if (strcmp(mc_name,"is_none")==0) {
                    Value *tag_v = map_get_lit(mc_obj->map, "_tag");
                    mc_result = xs_bool(tag_v && VAL_TAG(tag_v) == XS_STR && strcmp(tag_v->s,"None")==0);
                } else if (strcmp(mc_name,"ok")==0) {
                    Value *tag_v = map_get_lit(mc_obj->map, "_tag");
                    Value *val_v = map_get_lit(mc_obj->map, "_val");
                    if (tag_v && VAL_TAG(tag_v) == XS_STR && strcmp(tag_v->s,"Ok")==0)
                        mc_result = val_v ? value_incref(val_v) : value_incref(XS_NULL_VAL);
                    else mc_result = value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"or_else")==0&&mc_argc>=1) {
                    Value *tag_v = map_get_lit(mc_obj->map, "_tag");
                    if (tag_v && VAL_TAG(tag_v) == XS_STR && strcmp(tag_v->s,"Err")==0) {
                        Value *val_v = map_get_lit(mc_obj->map, "_val");
                        Value *arg = val_v ? val_v : XS_NULL_VAL;
                        mc_result = vm_invoke(vm, mc_args[0], &arg, 1);
                        frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                        if (!mc_result) mc_result = value_incref(XS_NULL_VAL);
                    } else mc_result = value_incref(mc_obj);
                } else if (strcmp(mc_name,"map_err")==0&&mc_argc>=1) {
                    Value *tag_v = map_get_lit(mc_obj->map, "_tag");
                    if (tag_v && VAL_TAG(tag_v) == XS_STR && strcmp(tag_v->s,"Err")==0) {
                        Value *val_v = map_get_lit(mc_obj->map, "_val");
                        Value *arg = val_v ? val_v : XS_NULL_VAL;
                        Value *new_err = vm_invoke(vm, mc_args[0], &arg, 1);
                        frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                        Value *m = xs_map_new();
                        Value *etag = xs_str("Err");
                        map_set(m->map, "_tag", etag); value_decref(etag);
                        if (new_err) { map_set(m->map, "_val", new_err); value_decref(new_err); }
                        mc_result = m;
                    } else mc_result = value_incref(mc_obj);
                } else if (strcmp(mc_name,"is_a")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR) {
                    mc_result = xs_bool(vm_inst_is(mc_obj, mc_args[0]->s));
                } else if (strcmp(mc_name,"subscribe")==0||strcmp(mc_name,"reset")==0||
                           strcmp(mc_name,"peek")==0||strcmp(mc_name,"step")==0||
                           strcmp(mc_name,"elapsed_ms")==0) {
                    mc_result = value_incref(XS_NULL_VAL);
                } else { map_generic_method: {
                    Value *fn = mc_cached_fn;
                    if (!fn) fn = map_get(mc_obj->map, mc_name);
                    if (!fn) {
                        Value *methods = map_get_lit(mc_obj->map, "__methods");
                        if (methods && VAL_TAG(methods) == XS_MAP)
                            fn = map_get(methods->map, mc_name);
                    }
                    if (!fn) {
                        Value *impl = map_get_lit(mc_obj->map, "__impl__");
                        if (impl && VAL_TAG(impl) == XS_MAP)
                            fn = map_get(impl->map, mc_name);
                    }
                    /* look up methods on the type (for struct impl) */
                    if (!fn) {
                        Value *type_name = map_get_lit(mc_obj->map, "__type");
                        if (type_name && VAL_TAG(type_name) == XS_STR) {
                            Value *type_val = map_get(frame_globals(vm, frame), type_name->s);
                            if (type_val && VAL_TAG(type_val) == XS_MAP) {
                                Value *tm = map_get_lit(type_val->map, "__methods");
                                if (tm && VAL_TAG(tm) == XS_MAP)
                                    fn = map_get(tm->map, mc_name);
                                if (!fn) {
                                    Value *ti = map_get_lit(type_val->map, "__impl__");
                                    if (ti && VAL_TAG(ti) == XS_MAP)
                                        fn = map_get(ti->map, mc_name);
                                }
                            }
                        }
                    }
                    if (fn && (VAL_TAG(fn) == XS_CLOSURE || VAL_TAG(fn) == XS_NATIVE)) {
                        int is_module_call;
                        int needs_self;
                        if (mc_cache_hit) {
                            /* flags came from the cache: no map_get probes */
                            is_module_call = mc_cached_is_module;
                            needs_self     = mc_cached_needs_self;
                        } else {
                            is_module_call = (VAL_TAG(mc_obj) == XS_MODULE) ||
                                (VAL_TAG(mc_obj) == XS_MAP && !mc_obj->map->proto && !map_get_lit(mc_obj->map, "__type") &&
                                 !map_get_lit(mc_obj->map, "__methods") && !map_get_lit(mc_obj->map, "__fields") &&
                                 !map_get_lit(mc_obj->map, "__self"));
                            /* async.channel() / async.signal() return an
                               XS_MODULE whose methods (send/recv/close)
                               must still see the channel itself as the
                               first arg. Drop the module flag when the
                               receiver carries a channel id so the
                               native gets ch as a[0]. */
                            if (is_module_call && mc_obj->map &&
                                map_get_lit(mc_obj->map, "_chan_id"))
                                is_module_call = 0;
                            /* `super` proxy: has __self pointing at the
                               real instance. The dispatch path below
                               will swap it in for self before calling. */
                            /* Check if first param is 'self' for struct/class methods */
                            /* a method takes the receiver when its first
                               parameter is `self`, as on the interpreter;
                               counting arguments can't tell once some
                               are left to their defaults. Called on the
                               type itself (`S.m(s, ...)`), self is
                               passed explicitly. */
                            needs_self = 0;
                            int on_type = VAL_TAG(mc_obj) == XS_MAP &&
                                !mc_obj->map->proto &&
                                map_get_lit(mc_obj->map, "__methods") &&
                                map_get_lit(mc_obj->map, "__fields");
                            if (VAL_TAG(fn) == XS_CLOSURE && !on_type) {
                                XSProto *fp = fn->cl->proto;
                                if (fp->n_params > 0 && fp->param_names)
                                    needs_self = fp->takes_self;
                                else {
                                    int fn_arity = fp->arity;
                                    if (fn_arity < 0) fn_arity = -(fn_arity + 1);
                                    needs_self = (fn_arity == mc_argc + 1);
                                }
                            }
                            /* Populate the inline cache so the next call with
                               the same receiver + method name hits fast and
                               can skip the probes above. Match the lookup
                               keying above: fold __type into the tag. */
                            if (!mc_obj->map->proto) {
                            int64_t upd_tag = (int64_t)(intptr_t)mc_obj->map;
                            Value *tn = map_get_lit(mc_obj->map, "__type");
                            if (tn && VAL_TAG(tn) == XS_STR && tn->s) {
                                uint64_t h = 1469598103934665603ULL;
                                for (const char *p = tn->s; *p; p++) {
                                    h ^= (uint8_t)*p; h *= 1099511628211ULL;
                                }
                                upd_tag ^= (int64_t)h;
                            }
                            map_ic_update(mc_site_id,
                                          upd_tag,
                                          mc_name, fn,
                                          (uint8_t)is_module_call,
                                          (uint8_t)needs_self, mc_obj);
                            }
                        }
                        if (VAL_TAG(fn) == XS_CLOSURE && needs_self && !is_module_call) {
                            /* super proxy: replace self with __self */
                            Value *self_ref = map_get_lit(mc_obj->map, "__self");
                            if (self_ref) {
                                value_incref(self_ref);
                                value_decref(vm->sp[-mc_argc - 1]);
                                vm->sp[-mc_argc - 1] = self_ref;
                            }
                            /* self is on stack below args */
                            Value *fn_val = value_incref(fn);
                            if (call_frame_push(vm, fn_val, mc_argc + 1)) {
                                value_decref(fn_val); return 1;
                            }
                            value_decref(fn_val); frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                            mc_called = 1;
                        } else if (VAL_TAG(fn) == XS_NATIVE) {
                            if (is_module_call) {
                                /* module call: don't pass module as self */
                                Value *r2 = fn->native(NULL, mc_args, mc_argc);
                                for (int j = 0; j < mc_argc; j++) value_decref(POP());
                                value_decref(POP());
                                PUSH(r2 ? r2 : value_incref(XS_NULL_VAL));
                            } else {
                                Value *nargs[17];
                                nargs[0] = mc_obj;
                                int total = 1 + mc_argc;
                                if (total > 17) total = 17;
                                for (int j = 0; j < mc_argc && j < 16; j++) nargs[j+1] = mc_args[j];
                                Value *r2 = fn->native(NULL, nargs, total);
                                for (int j = 0; j < mc_argc; j++) value_decref(POP());
                                value_decref(POP());
                                PUSH(r2 ? r2 : value_incref(XS_NULL_VAL));
                            }
                        } else {
                            /* closure without self: treat as plain call */
                            value_decref(mc_obj);
                            vm->sp[-mc_argc - 1] = value_incref(fn);
                            Value *sv = vm->sp[-mc_argc - 1]; value_incref(sv);
                            for (int j = -mc_argc-1; j < -1; j++) vm->sp[j] = vm->sp[j+1];
                            vm->sp--; value_decref(sv);
                            if (call_frame_push(vm, sv, mc_argc)) { value_decref(sv); return 1; }
                            value_decref(sv); frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                            mc_called = 1;
                        }
                        break;
                    }
                    /* If the looked-up name is a class/struct constructor
                       (XS_MAP with __fields), treat `mod.Name(args)` as
                       `(mod.Name)(args)`. The same for a function under
                       a decorator like @memoize, which is a map too. */
                    if (fn && VAL_TAG(fn) == XS_MAP && fn->map &&
                        map_get_lit(fn->map, "_wrap_kind")) {
                        mc_result = vm_call_wrapped(vm, fn, mc_obj, mc_args, mc_argc);
                        frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                        for (int j = 0; j < mc_argc; j++) value_decref(POP());
                        value_decref(POP());
                        PUSH(mc_result);
                        break;
                    }
                    if (fn && VAL_TAG(fn) == XS_MAP && fn->map &&
                        map_get_lit(fn->map, "__fields")) {
                        Value *inst = vm_construct(vm, fn, mc_args, mc_argc, 0);
                        frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                        for (int j = 0; j < mc_argc; j++) value_decref(POP());
                        value_decref(POP());
                        PUSH(inst);
                        break;
                    }
                    /* No method found on this map / module / instance.
                       Raise rather than silently returning null - matches
                       interp behaviour and surfaces typos like fs.lst()
                       instead of leaking nulls down the call chain.
                       The dispatch loop's top-of-iteration check on
                       g_xs_pending_throw will unwind on the next pass. */
                    {
                        const char *tname = value_type_str(mc_obj);
                        char label[160];
                        snprintf(label, sizeof label,
                                 "no method '%s' on type '%s'",
                                 mc_name, tname ? tname : "?");
                        xs_runtime_error(vm_current_span(vm), label, NULL,
                                         "value of type '%s' has no method '%s'",
                                         tname ? tname : "?", mc_name);
                        for (int j = 0; j < mc_argc; j++) value_decref(POP());
                        value_decref(POP());
                        PUSH(value_incref(XS_NULL_VAL));
                        break;
                    }
                }}
            }

            else if (VAL_TAG(mc_obj) == XS_SIGNAL && mc_obj->signal) {
                XSSignal *sig = mc_obj->signal;
                if (strcmp(mc_name,"get")==0 || strcmp(mc_name,"value")==0) {
                    if (sig->compute) {
                        mc_result = vm_invoke(vm, sig->compute, NULL, 0);
                        frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                        if (!mc_result) mc_result = value_incref(XS_NULL_VAL);
                    } else {
                        mc_result = sig->value ? value_incref(sig->value) : value_incref(XS_NULL_VAL);
                    }
                } else if (strcmp(mc_name,"set")==0 && mc_argc>=1) {
                    if (sig->value) value_decref(sig->value);
                    sig->value = value_incref(mc_args[0]);
                    if (!sig->notifying) {
                        sig->notifying = 1;
                        for (int j = 0; j < sig->nsubs; j++) {
                            Value *r = vm_invoke(vm, sig->subscribers[j], mc_args, 1);
                            frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                            if (r) value_decref(r);
                        }
                        sig->notifying = 0;
                    }
                    mc_result = value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"subscribe")==0 && mc_argc>=1) {
                    if (sig->nsubs >= sig->subcap) {
                        sig->subcap = sig->subcap ? sig->subcap * 2 : 4;
                        sig->subscribers = xs_realloc(sig->subscribers,
                            (size_t)sig->subcap * sizeof(Value*));
                    }
                    sig->subscribers[sig->nsubs++] = value_incref(mc_args[0]);
                    mc_result = value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"update")==0 && mc_argc>=1) {
                    Value *cur = sig->value ? sig->value : XS_NULL_VAL;
                    Value *nv = vm_invoke(vm, mc_args[0], &cur, 1);
                    frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                    if (nv) {
                        if (sig->value) value_decref(sig->value);
                        sig->value = nv;
                    }
                    mc_result = value_incref(XS_NULL_VAL);
                } else {
                    mc_result = value_incref(XS_NULL_VAL);
                    mc_unknown = 1;
                }
            }

            else if (strcmp(mc_name,"is_none")==0) {
                mc_result = (VAL_TAG(mc_obj) == XS_NULL)
                            ? value_incref(XS_TRUE_VAL) : value_incref(XS_FALSE_VAL);
            }
            else if (strcmp(mc_name,"is_some")==0) {
                mc_result = (VAL_TAG(mc_obj) == XS_NULL)
                            ? value_incref(XS_FALSE_VAL) : value_incref(XS_TRUE_VAL);
            }
            else if (strcmp(mc_name,"unwrap_or")==0) {
                if (VAL_TAG(mc_obj) == XS_NULL)
                    mc_result = (mc_argc >= 1) ? value_incref(mc_args[0])
                                               : value_incref(XS_NULL_VAL);
                else mc_result = value_incref(mc_obj);
            }
            else if (strcmp(mc_name,"to_str")==0||strcmp(mc_name,"to_string")==0) {
                char *s = value_str(mc_obj);
                mc_result = xs_str(s);
                free(s);
            }
            else if (VAL_TAG(mc_obj) == XS_STR) {
                const char *s = mc_obj->s;
                int slen = (int)strlen(s);
                if (strcmp(mc_name,"len")==0||strcmp(mc_name,"size")==0||strcmp(mc_name,"length")==0)
                    mc_result = xs_int(utf8_strlen(s, slen));
                else if (strcmp(mc_name,"byte_len")==0||strcmp(mc_name,"bytes_len")==0)
                    mc_result = xs_int(slen);
                else if (strcmp(mc_name,"char_len")==0)
                    mc_result = xs_int(utf8_strlen(s, slen));
                else if (strcmp(mc_name,"upper")==0||strcmp(mc_name,"to_upper")==0) {
                    int out_len = 0;
                    char *r = utf8_str_upper(s, slen, &out_len);
                    mc_result = xs_str(r); free(r);
                } else if (strcmp(mc_name,"lower")==0||strcmp(mc_name,"to_lower")==0) {
                    int out_len = 0;
                    char *r = utf8_str_lower(s, slen, &out_len);
                    mc_result = xs_str(r); free(r);
                } else if (strcmp(mc_name,"trim")==0) {
                    if (slen == 0) { mc_result = xs_str(""); }
                    else {
                    const char *cs = (mc_argc > 0 && VAL_TAG(mc_args[0]) == XS_STR) ? mc_args[0]->s : NULL;
                    const char *p2 = s;
                    const char *e2 = s + slen - 1;
                    if (cs) {
                        while (*p2 && strchr(cs, *p2)) p2++;
                        while (e2 > p2 && strchr(cs, *e2)) e2--;
                    } else {
                        while (*p2==' '||*p2=='\t'||*p2=='\n'||*p2=='\r') p2++;
                        while (e2>p2&&(*e2==' '||*e2=='\t'||*e2=='\n'||*e2=='\r')) e2--;
                    }
                    size_t n2 = (e2 >= p2) ? (size_t)(e2-p2+1) : 0;
                    char *r = xs_malloc(n2+1);
                    memcpy(r, p2, n2); r[n2]='\0';
                    mc_result = xs_str(r); free(r);
                    }
                } else if (strcmp(mc_name,"contains")==0||strcmp(mc_name,"includes")==0) {
                    mc_result = (mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR&&strstr(s,mc_args[0]->s))
                        ? value_incref(XS_TRUE_VAL) : value_incref(XS_FALSE_VAL);
                } else if (strcmp(mc_name,"starts_with")==0) {
                    if (mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR) {
                        size_t pl=strlen(mc_args[0]->s);
                        mc_result=strncmp(s,mc_args[0]->s,pl)==0
                            ? value_incref(XS_TRUE_VAL):value_incref(XS_FALSE_VAL);
                    } else mc_result=value_incref(XS_FALSE_VAL);
                } else if (strcmp(mc_name,"ends_with")==0) {
                    if (mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR) {
                        size_t pl=strlen(mc_args[0]->s);
                        mc_result=(size_t)slen>=pl&&strcmp(s+slen-(int)pl,mc_args[0]->s)==0
                            ? value_incref(XS_TRUE_VAL):value_incref(XS_FALSE_VAL);
                    } else mc_result=value_incref(XS_FALSE_VAL);
                } else if (strcmp(mc_name,"split")==0) {
                    const char *sep=(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR)?mc_args[0]->s:" ";
                    Value *arr=xs_array_new(); size_t seplen=strlen(sep); const char *p3=s;
                    if (seplen==0) {
                        for(int j=0;j<slen;j++){char b[2]={s[j],0};Value*cv=xs_str(b);array_push(arr->arr,cv);value_decref(cv);}
                    } else {
                        const char *fnd;
                        while((fnd=strstr(p3,sep))!=NULL){
                            size_t chunk=(size_t)(fnd-p3); char *b=xs_malloc(chunk+1);
                            memcpy(b,p3,chunk); b[chunk]='\0';
                            Value *cv=xs_str(b); free(b); array_push(arr->arr,cv); value_decref(cv);
                            p3=fnd+seplen;
                        }
                        Value *cv=xs_str(p3); array_push(arr->arr,cv); value_decref(cv);
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"chars")==0 || strcmp(mc_name,"graphemes")==0) {
                    Value *arr=xs_array_new();
                    int j=0;
                    while (j < slen) {
                        int cp;
                        int n = utf8_decode(s+j, slen-j, &cp);
                        if (n <= 0) n = 1;
                        Value *cv = xs_str_n(s+j, (size_t)n);
                        array_push(arr->arr, cv); value_decref(cv);
                        j += n;
                    }
                    mc_result=arr;
                } else if ((strcmp(mc_name,"replace")==0||strcmp(mc_name,"replace_all")==0||
                            strcmp(mc_name,"replace_first")==0||strcmp(mc_name,"replace_one")==0)
                           &&mc_argc>=2&&VAL_TAG(mc_args[0])==XS_STR&&VAL_TAG(mc_args[1])==XS_STR) {
                    const char *from=mc_args[0]->s,*to=mc_args[1]->s;
                    size_t fl=strlen(from),tl=strlen(to);
                    /* Optional 3rd arg caps the number of replacements,
                       matching the interp. Without this `replace(x, y, 1)`
                       silently replaced every occurrence under --vm. */
                    int max_replace;
                    if (strcmp(mc_name,"replace_first")==0||strcmp(mc_name,"replace_one")==0) max_replace = 1;
                    else max_replace = (mc_argc >= 3 && VAL_TAG(mc_args[2]) == XS_INT)
                                       ? (int)VAL_INT(mc_args[2]) : -1;
                    size_t cap=strlen(s)*2+64; char *buf=xs_malloc(cap); size_t wpos=0;
                    const char *p3=s; const char *fnd2;
                    int replaced = 0;
                    while(fl&&(fnd2=strstr(p3,from))!=NULL){
                        if (max_replace >= 0 && replaced >= max_replace) break;
                        size_t prefix=(size_t)(fnd2-p3);
                        while(wpos+prefix+tl+1>cap){cap*=2;buf=xs_realloc(buf,cap);}
                        memcpy(buf+wpos,p3,prefix); wpos+=prefix;
                        memcpy(buf+wpos,to,tl); wpos+=tl;
                        p3=fnd2+fl;
                        replaced++;
                    }
                    size_t rest=strlen(p3);
                    while(wpos+rest+1>cap){cap*=2;buf=xs_realloc(buf,cap);}
                    memcpy(buf+wpos,p3,rest); buf[wpos+rest]='\0';
                    mc_result=xs_str(buf); free(buf);
                } else if (strcmp(mc_name,"parse_int")==0) {
                    /* Match interp's contract: null on bad input,
                       optional base arg (default 10). The to_int alias
                       keeps the lossy atoll fallback so the packages
                       that already lean on `s.to_int() > 0` don't
                       suddenly start crashing on null. */
                    int base = (mc_argc > 0 && VAL_TAG(mc_args[0]) == XS_INT)
                               ? (int)VAL_INT(mc_args[0]) : 10;
                    char *endp = NULL;
                    long long iv = strtoll(s, &endp, base);
                    mc_result = (endp == s) ? value_incref(XS_NULL_VAL) : xs_int(iv);
                } else if (strcmp(mc_name,"to_int")==0)
                    mc_result=xs_int(atoll(s));
                else if (strcmp(mc_name,"parse_float")==0) {
                    char *endp = NULL;
                    double fv = strtod(s, &endp);
                    mc_result = (endp == s) ? value_incref(XS_NULL_VAL) : xs_float(fv);
                } else if (strcmp(mc_name,"to_float")==0)
                    mc_result=xs_float(atof(s));
                else if (strcmp(mc_name,"index_of")==0) {
                    mc_result=xs_int(-1);
                    if(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR){
                        const char *fnd=strstr(s,mc_args[0]->s);
                        if(fnd){value_decref(mc_result);mc_result=xs_int((int64_t)(fnd-s));}
                    }
                } else if (strcmp(mc_name,"last_index_of")==0) {
                    mc_result=xs_int(-1);
                    if(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR){
                        size_t sl2=strlen(mc_args[0]->s);
                        if(sl2>0){
                            for(int j=slen-(int)sl2;j>=0;j--){
                                if(strncmp(s+j,mc_args[0]->s,sl2)==0){value_decref(mc_result);mc_result=xs_int(j);break;}
                            }
                        }
                    }
                } else if (strcmp(mc_name,"repeat")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) {
                    int64_t n2=VAL_INT(mc_args[0]); if(n2<0) n2=0;
                    size_t rlen=(size_t)slen*(size_t)n2;
                    char *buf=xs_malloc(rlen+1); size_t wpos=0;
                    for(int64_t j=0;j<n2;j++){memcpy(buf+wpos,s,(size_t)slen);wpos+=(size_t)slen;}
                    buf[wpos]='\0'; mc_result=xs_str(buf); free(buf);
                } else if (strcmp(mc_name,"slice")==0) {
                    int64_t st2=0, en2=(int64_t)slen;
                    if(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) st2=VAL_INT(mc_args[0]);
                    if(mc_argc>=2&&VAL_TAG(mc_args[1])==XS_INT) en2=VAL_INT(mc_args[1]);
                    if(st2<0) st2+=(int64_t)slen;
                    if(en2<0) en2+=(int64_t)slen;
                    if(st2<0) st2=0;
                    if(en2>(int64_t)slen) en2=(int64_t)slen;
                    if(st2>=en2){mc_result=xs_str("");}
                    else{
                        size_t n2=(size_t)(en2-st2); char *buf=xs_malloc(n2+1);
                        memcpy(buf,s+st2,n2); buf[n2]='\0'; mc_result=xs_str(buf); free(buf);
                    }
                } else if (strcmp(mc_name,"bytes")==0) {
                    Value *arr=xs_array_new();
                    for(int j=0;j<slen;j++) array_take(arr->arr, xs_int((unsigned char)s[j]));
                    mc_result=arr;
                } else if (strcmp(mc_name,"capitalize")==0) {
                    char *r=xs_strdup(s);
                    if(r[0]) r[0]=(char)toupper((unsigned char)r[0]);
                    for(int j=1;r[j];j++) r[j]=(char)tolower((unsigned char)r[j]);
                    mc_result=xs_str(r); free(r);
                } else if (strcmp(mc_name,"count")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR) {
                    int cnt=0; size_t sl2=strlen(mc_args[0]->s);
                    if(sl2>0){const char *p3=s;while((p3=strstr(p3,mc_args[0]->s))!=NULL){cnt++;p3+=sl2;}}
                    mc_result=xs_int(cnt);
                } else if (strcmp(mc_name,"pad_left")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) {
                    int64_t n2=VAL_INT(mc_args[0]); char ch=' ';
                    if(mc_argc>=2 && (VAL_TAG(mc_args[1])==XS_STR || VAL_TAG(mc_args[1])==XS_CHAR) && mc_args[1]->s && mc_args[1]->s[0]) ch=mc_args[1]->s[0];
                    if(n2<=(int64_t)slen) mc_result=xs_str(s);
                    else{
                        char *buf=xs_malloc((size_t)n2+1);
                        int64_t pad=n2-(int64_t)slen;
                        for(int64_t j=0;j<pad;j++) buf[j]=ch;
                        memcpy(buf+pad,s,(size_t)slen); buf[n2]='\0';
                        mc_result=xs_str(buf); free(buf);
                    }
                } else if (strcmp(mc_name,"pad_right")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) {
                    int64_t n2=VAL_INT(mc_args[0]); char ch=' ';
                    if(mc_argc>=2 && (VAL_TAG(mc_args[1])==XS_STR || VAL_TAG(mc_args[1])==XS_CHAR) && mc_args[1]->s && mc_args[1]->s[0]) ch=mc_args[1]->s[0];
                    if(n2<=(int64_t)slen) mc_result=xs_str(s);
                    else{
                        char *buf=xs_malloc((size_t)n2+1);
                        memcpy(buf,s,(size_t)slen);
                        for(int64_t j=(int64_t)slen;j<n2;j++) buf[j]=ch;
                        buf[n2]='\0'; mc_result=xs_str(buf); free(buf);
                    }
                } else if (strcmp(mc_name,"reverse")==0) {
                    /* Walk codepoints in reverse so multi-byte UTF-8
                       sequences stay intact (byte-level reverse breaks them). */
                    char *r=xs_malloc((size_t)slen+1);
                    int wpos = 0;
                    int i2 = slen;
                    while (i2 > 0) {
                        int start = i2 - 1;
                        while (start > 0 && (((unsigned char)s[start] & 0xC0) == 0x80)) start--;
                        int n2 = i2 - start;
                        memcpy(r + wpos, s + start, (size_t)n2);
                        wpos += n2;
                        i2 = start;
                    }
                    r[wpos]='\0'; mc_result=xs_str(r); free(r);
                } else if (strcmp(mc_name,"join")==0&&mc_argc>=1) {
                    /* "sep".join(arr) */
                    if(VAL_TAG(mc_args[0])==XS_ARRAY||VAL_TAG(mc_args[0])==XS_TUPLE){
                        size_t cap=256; char *buf=xs_malloc(cap); size_t wpos=0;
                        for(int j=0;j<mc_args[0]->arr->len;j++){
                            char *sv=value_str(mc_args[0]->arr->items[j]); size_t svl=strlen(sv);
                            if(j>0){while(wpos+(size_t)slen+svl+2>cap){cap*=2;buf=xs_realloc(buf,cap);}memcpy(buf+wpos,s,(size_t)slen);wpos+=(size_t)slen;}
                            while(wpos+svl+2>cap){cap*=2;buf=xs_realloc(buf,cap);}
                            memcpy(buf+wpos,sv,svl); wpos+=svl; free(sv);
                        }
                        buf[wpos]='\0'; mc_result=xs_str(buf); free(buf);
                    } else mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"trim_start")==0||strcmp(mc_name,"ltrim")==0||strcmp(mc_name,"trim_left")==0) {
                    const char *cs = (mc_argc > 0 && VAL_TAG(mc_args[0]) == XS_STR) ? mc_args[0]->s : NULL;
                    const char *p2 = s;
                    if (cs) while (*p2 && strchr(cs, *p2)) p2++;
                    else    while (*p2==' '||*p2=='\t'||*p2=='\n'||*p2=='\r') p2++;
                    mc_result = xs_str(p2);
                } else if (strcmp(mc_name,"trim_end")==0||strcmp(mc_name,"rtrim")==0||strcmp(mc_name,"trim_right")==0) {
                    const char *cs = (mc_argc > 0 && VAL_TAG(mc_args[0]) == XS_STR) ? mc_args[0]->s : NULL;
                    char *r = xs_strdup(s); int rlen = (int)strlen(r);
                    if (cs) while (rlen > 0 && strchr(cs, r[rlen-1])) rlen--;
                    else    while (rlen > 0 && (r[rlen-1]==' '||r[rlen-1]=='\t'||r[rlen-1]=='\n'||r[rlen-1]=='\r')) rlen--;
                    r[rlen]='\0';
                    mc_result = xs_str(r); free(r);
                } else if (strcmp(mc_name,"title")==0) {
                    char *r=xs_strdup(s); int prev_space=1;
                    for(int j=0;r[j];j++){
                        if(r[j]==' '||r[j]=='\t'||r[j]=='\n'||r[j]=='\r'){prev_space=1;}
                        else if(prev_space){r[j]=(char)toupper((unsigned char)r[j]);prev_space=0;}
                        else{r[j]=(char)tolower((unsigned char)r[j]);}
                    }
                    mc_result=xs_str(r); free(r);
                } else if (strcmp(mc_name,"center")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) {
                    int64_t n2=VAL_INT(mc_args[0]); char ch=' ';
                    if(mc_argc>=2&&VAL_TAG(mc_args[1])==XS_STR&&mc_args[1]->s[0]) ch=mc_args[1]->s[0];
                    if(n2<=(int64_t)slen) mc_result=xs_str(s);
                    else{
                        int64_t total_pad=n2-(int64_t)slen;
                        int64_t lpad=total_pad/2, rpad=total_pad-lpad;
                        char *buf=xs_malloc((size_t)n2+1);
                        for(int64_t j=0;j<lpad;j++) buf[j]=ch;
                        memcpy(buf+lpad,s,(size_t)slen);
                        for(int64_t j=0;j<rpad;j++) buf[lpad+(int64_t)slen+j]=ch;
                        buf[n2]='\0'; mc_result=xs_str(buf); free(buf);
                    }
                } else if (strcmp(mc_name,"char_at")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) {
                    mc_result=xs_str_char_at(s, slen, VAL_INT(mc_args[0]));
                } else if (strcmp(mc_name,"lines")==0) {
                    Value *arr=xs_array_new(); const char *p2=s;
                    while(1){
                        const char *nl=strchr(p2,'\n');
                        if(!nl){Value *cv=xs_str(p2);array_push(arr->arr,cv);value_decref(cv);break;}
                        size_t chunk=(size_t)(nl-p2);
                        /* strip trailing \r */
                        size_t clen=chunk; if(clen>0&&p2[clen-1]=='\r') clen--;
                        char *b=xs_malloc(clen+1); memcpy(b,p2,clen); b[clen]='\0';
                        Value *cv=xs_str(b); free(b); array_push(arr->arr,cv); value_decref(cv);
                        p2=nl+1;
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"is_empty")==0) {
                    mc_result=slen==0?value_incref(XS_TRUE_VAL):value_incref(XS_FALSE_VAL);
                } else if (strcmp(mc_name,"is_ascii")==0) {
                    int ok=1; for(int j=0;j<slen;j++) if((unsigned char)s[j]>=128){ok=0;break;}
                    mc_result=ok?value_incref(XS_TRUE_VAL):value_incref(XS_FALSE_VAL);
                } else if (strcmp(mc_name,"is_digit")==0||strcmp(mc_name,"is_numeric")==0) {
                    int ok=(slen>0); for(int j=0;j<slen;j++) if(!isdigit((unsigned char)s[j])){ok=0;break;}
                    mc_result=ok?value_incref(XS_TRUE_VAL):value_incref(XS_FALSE_VAL);
                } else if (strcmp(mc_name,"is_alpha")==0) {
                    int ok=(slen>0); for(int j=0;j<slen;j++) if(!isalpha((unsigned char)s[j])){ok=0;break;}
                    mc_result=ok?value_incref(XS_TRUE_VAL):value_incref(XS_FALSE_VAL);
                } else if (strcmp(mc_name,"is_alnum")==0) {
                    int ok=(slen>0); for(int j=0;j<slen;j++) if(!isalnum((unsigned char)s[j])){ok=0;break;}
                    mc_result=ok?value_incref(XS_TRUE_VAL):value_incref(XS_FALSE_VAL);
                } else if (strcmp(mc_name,"is_upper")==0||strcmp(mc_name,"is_lower")==0) {
                    /* every letter in that case, and at least one letter */
                    int up=mc_name[3]=='u', ok=0;
                    for(int j=0;j<slen;j++){
                        unsigned char c=(unsigned char)s[j];
                        if(!isalpha(c)) continue;
                        if(up?islower(c):isupper(c)){ok=0;break;}
                        ok=1;
                    }
                    mc_result=ok?value_incref(XS_TRUE_VAL):value_incref(XS_FALSE_VAL);
                } else if (strcmp(mc_name,"is_space")==0||strcmp(mc_name,"is_whitespace")==0) {
                    int ok=(slen>0); for(int j=0;j<slen;j++) if(!isspace((unsigned char)s[j])){ok=0;break;}
                    mc_result=ok?value_incref(XS_TRUE_VAL):value_incref(XS_FALSE_VAL);
                } else if (strcmp(mc_name,"swap_case")==0) {
                    char *out=xs_malloc(slen+1);
                    for(int j=0;j<slen;j++){
                        unsigned char c=(unsigned char)s[j];
                        if(isupper(c)) out[j]=(char)tolower(c);
                        else if(islower(c)) out[j]=(char)toupper(c);
                        else out[j]=(char)c;
                    }
                    out[slen]='\0'; mc_result=xs_str(out); free(out);
                } else if (strcmp(mc_name,"remove_prefix")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR) {
                    size_t pl=strlen(mc_args[0]->s);
                    if(pl>0&&strncmp(s,mc_args[0]->s,pl)==0) mc_result=xs_str(s+pl);
                    else mc_result=xs_str(s);
                } else if (strcmp(mc_name,"remove_suffix")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR) {
                    size_t pl=strlen(mc_args[0]->s);
                    if(pl>0&&(size_t)slen>=pl&&strcmp(s+slen-pl,mc_args[0]->s)==0){
                        char *r=xs_malloc(slen-pl+1); memcpy(r,s,slen-pl); r[slen-pl]='\0';
                        mc_result=xs_str(r); free(r);
                    } else mc_result=xs_str(s);
                } else if (strcmp(mc_name,"truncate")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) {
                    mc_result=xs_str_truncate(s, slen, VAL_INT(mc_args[0]),
                        (mc_argc>=2&&VAL_TAG(mc_args[1])==XS_STR)?mc_args[1]->s:"...");
                } else if (strcmp(mc_name,"substr")==0||strcmp(mc_name,"substring")==0) {
                    int64_t st2=0, en2=(int64_t)slen;
                    if(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) st2=VAL_INT(mc_args[0]);
                    if(mc_argc>=2&&VAL_TAG(mc_args[1])==XS_INT) en2=VAL_INT(mc_args[1]);
                    if(st2<0) st2+=(int64_t)slen;
                    if(en2<0) en2+=(int64_t)slen;
                    if(st2<0) st2=0;
                    if(en2>(int64_t)slen) en2=(int64_t)slen;
                    if(st2>=en2){mc_result=xs_str("");}
                    else{
                        size_t n2=(size_t)(en2-st2); char *buf=xs_malloc(n2+1);
                        memcpy(buf,s+st2,n2); buf[n2]='\0'; mc_result=xs_str(buf); free(buf);
                    }
                } else if (strcmp(mc_name,"to_str")==0||strcmp(mc_name,"to_string")==0) {
                    mc_result=value_incref(mc_obj);
                } else if (strcmp(mc_name,"startswith")==0) {
                    if(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR){
                        size_t pl=strlen(mc_args[0]->s);
                        mc_result=strncmp(s,mc_args[0]->s,pl)==0
                            ?value_incref(XS_TRUE_VAL):value_incref(XS_FALSE_VAL);
                    } else mc_result=value_incref(XS_FALSE_VAL);
                } else if (strcmp(mc_name,"endswith")==0) {
                    if(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR){
                        size_t pl=strlen(mc_args[0]->s);
                        mc_result=(size_t)slen>=pl&&strcmp(s+slen-pl,mc_args[0]->s)==0
                            ?value_incref(XS_TRUE_VAL):value_incref(XS_FALSE_VAL);
                    } else mc_result=value_incref(XS_FALSE_VAL);
                } else if (strcmp(mc_name,"rfind")==0) {
                    mc_result=xs_int(-1);
                    if(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR){
                        size_t sl2=strlen(mc_args[0]->s);
                        if(sl2>0){
                            for(int j=slen-(int)sl2;j>=0;j--){
                                if(strncmp(s+j,mc_args[0]->s,sl2)==0){value_decref(mc_result);mc_result=xs_int(j);break;}
                            }
                        }
                    }
                } else if (strcmp(mc_name,"split_at")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) {
                    int64_t idx=VAL_INT(mc_args[0]);
                    if(idx<0) idx+=slen;
                    if(idx<0) idx=0;
                    if(idx>(int64_t)slen) idx=(int64_t)slen;
                    Value *arr=xs_tuple_new();
                    array_take(arr->arr,xs_str_n(s,(size_t)idx));
                    array_take(arr->arr,xs_str(s+idx));
                    mc_result=arr;
                } else if (strcmp(mc_name,"to_chars")==0) {
                    Value *arr=xs_array_new();
                    for(int j=0;j<slen;j++){char b[2]={s[j],0};Value*cv=xs_str(b);array_push(arr->arr,cv);value_decref(cv);}
                    mc_result=arr;
                } else if (strcmp(mc_name,"to_bytes")==0) {
                    Value *arr=xs_array_new();
                    for(int j=0;j<slen;j++) array_take(arr->arr, xs_int((unsigned char)s[j]));
                    mc_result=arr;
                } else if (strcmp(mc_name,"length")==0) {
                    mc_result=xs_int(slen);
                } else if (strcmp(mc_name,"lpad")==0||strcmp(mc_name,"pad_start")==0) {
                    int64_t n2=(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT)?VAL_INT(mc_args[0]):(int64_t)slen;
                    char ch=' ';
                    if(mc_argc>=2&&VAL_TAG(mc_args[1])==XS_STR&&mc_args[1]->s[0]) ch=mc_args[1]->s[0];
                    if(n2<=(int64_t)slen) mc_result=xs_str(s);
                    else{
                        char *buf=xs_malloc((size_t)n2+1);
                        int64_t pad=n2-(int64_t)slen;
                        for(int64_t j=0;j<pad;j++) buf[j]=ch;
                        memcpy(buf+pad,s,(size_t)slen); buf[n2]='\0';
                        mc_result=xs_str(buf); free(buf);
                    }
                } else if (strcmp(mc_name,"rpad")==0||strcmp(mc_name,"pad_end")==0) {
                    int64_t n2=(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT)?VAL_INT(mc_args[0]):(int64_t)slen;
                    char ch=' ';
                    if(mc_argc>=2&&VAL_TAG(mc_args[1])==XS_STR&&mc_args[1]->s[0]) ch=mc_args[1]->s[0];
                    if(n2<=(int64_t)slen) mc_result=xs_str(s);
                    else{
                        char *buf=xs_malloc((size_t)n2+1);
                        memcpy(buf,s,(size_t)slen);
                        for(int64_t j=(int64_t)slen;j<n2;j++) buf[j]=ch;
                        buf[n2]='\0'; mc_result=xs_str(buf); free(buf);
                    }
                } else if (strcmp(mc_name,"reversed")==0) {
                    char *r=xs_malloc((size_t)slen+1);
                    for(int j=0;j<slen;j++) r[j]=s[slen-1-j];
                    r[slen]='\0'; mc_result=xs_str(r); free(r);
                } else if (strcmp(mc_name,"find")==0) {
                    mc_result=xs_int(-1);
                    if(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR){
                        const char *fnd=strstr(s,mc_args[0]->s);
                        if(fnd){value_decref(mc_result);mc_result=xs_int((int64_t)(fnd-s));}
                    }
                } else if (strcmp(mc_name,"format")==0) {
                    /* {} consumes the next arg, {N} pulls positional N,
                       {{ and }} escape literal braces. Mirrors interp. */
                    size_t cap = strlen(s) * 2 + 64;
                    char *buf = xs_malloc(cap);
                    size_t wpos = 0;
                    int ai = 0;
                    int slen2 = (int)strlen(s);
                    for (int j = 0; j < slen2; j++) {
                        if (s[j] == '{' && j+1 < slen2 && s[j+1] == '{') {
                            while (wpos + 2 > cap) { cap *= 2; buf = xs_realloc(buf, cap); }
                            buf[wpos++] = '{'; j++;
                        } else if (s[j] == '}' && j+1 < slen2 && s[j+1] == '}') {
                            while (wpos + 2 > cap) { cap *= 2; buf = xs_realloc(buf, cap); }
                            buf[wpos++] = '}'; j++;
                        } else if (s[j] == '{' && j+1 < slen2) {
                            int k = j + 1;
                            while (k < slen2 && s[k] != '}') k++;
                            if (k >= slen2) {
                                while (wpos + 2 > cap) { cap *= 2; buf = xs_realloc(buf, cap); }
                                buf[wpos++] = s[j];
                                continue;
                            }
                            int idx = -1;
                            if (k > j + 1) {
                                char ibuf[32]; int il = k - j - 1;
                                if (il < (int)sizeof(ibuf)) {
                                    memcpy(ibuf, s + j + 1, il); ibuf[il] = '\0';
                                    char *endp = NULL;
                                    long iv = strtol(ibuf, &endp, 10);
                                    if (endp && *endp == '\0') idx = (int)iv;
                                }
                            }
                            if (idx < 0) idx = ai++;
                            char *rep = (idx >= 0 && idx < mc_argc) ?
                                         value_str(mc_args[idx]) : xs_strdup("");
                            size_t rl = strlen(rep);
                            while (wpos + rl + 1 > cap) { cap *= 2; buf = xs_realloc(buf, cap); }
                            memcpy(buf + wpos, rep, rl); wpos += rl;
                            free(rep);
                            j = k;
                        } else {
                            while (wpos + 2 > cap) { cap *= 2; buf = xs_realloc(buf, cap); }
                            buf[wpos++] = s[j];
                        }
                    }
                    buf[wpos] = '\0';
                    mc_result = xs_str(buf); free(buf);
                } else if (strcmp(mc_name,"as_int")==0)
                    mc_result=xs_int(atoll(s));
                else if (strcmp(mc_name,"as_float")==0)
                    mc_result=xs_float(atof(s));
                else if (strcmp(mc_name,"as_str")==0)
                    mc_result=value_incref(mc_obj);
                else if (strcmp(mc_name,"parse")==0) {
                    int base=(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT)?(int)VAL_INT(mc_args[0]):10;
                    mc_result=xs_int((int64_t)strtoll(s,NULL,base));
                } else if (strcmp(mc_name,"from_chars")==0) {
                    mc_result=(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_ARRAY)
                        ? xs_str_from_chars(mc_args[0]->arr) : xs_str("");
                } else if (strcmp(mc_name,"is_a")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR) {
                    mc_result=xs_bool(strcmp(mc_args[0]->s,"str")==0||strcmp(mc_args[0]->s,"String")==0);
                } else { mc_result=value_incref(XS_NULL_VAL); mc_unknown=1; }
            }
            else if (VAL_TAG(mc_obj)==XS_ARRAY||VAL_TAG(mc_obj)==XS_TUPLE) {
              mc_array_methods:
                if (strcmp(mc_name,"len")==0||strcmp(mc_name,"size")==0||strcmp(mc_name,"length")==0)
                    mc_result=xs_int(mc_obj->arr->len);
                else if (strcmp(mc_name,"push")==0||strcmp(mc_name,"append")==0) {
                    for(int j=0;j<mc_argc;j++) array_push(mc_obj->arr, mc_args[j]);
                    mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"pop")==0) {
                    if(mc_obj->arr->len>0){
                        mc_result=value_incref(mc_obj->arr->items[mc_obj->arr->len-1]);
                        value_decref(mc_obj->arr->items[--mc_obj->arr->len]);
                    } else mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"first")==0||strcmp(mc_name,"head")==0)
                    mc_result=mc_obj->arr->len>0?value_incref(mc_obj->arr->items[0]):value_incref(XS_NULL_VAL);
                else if (strcmp(mc_name,"last")==0)
                    mc_result=mc_obj->arr->len>0?value_incref(mc_obj->arr->items[mc_obj->arr->len-1]):value_incref(XS_NULL_VAL);
                else if (strcmp(mc_name,"tail")==0) {
                    Value *r=xs_array_new();
                    for(int j=1;j<mc_obj->arr->len;j++) array_push(r->arr, mc_obj->arr->items[j]);
                    mc_result=r;
                } else if (strcmp(mc_name,"init")==0) {
                    Value *r=xs_array_new();
                    for(int j=0;j+1<mc_obj->arr->len;j++) array_push(r->arr, mc_obj->arr->items[j]);
                    mc_result=r;
                } else if (strcmp(mc_name,"clone")==0||strcmp(mc_name,"copy")==0) {
                    Value *r=xs_array_new();
                    for(int j=0;j<mc_obj->arr->len;j++) array_push(r->arr, mc_obj->arr->items[j]);
                    mc_result=r;
                }
                else if (strcmp(mc_name,"get")==0) {
                    if (mc_argc<1||VAL_TAG(mc_args[0])!=XS_INT) {
                        mc_result = mc_argc>=2 ? value_incref(mc_args[1]) : value_incref(XS_NULL_VAL);
                    } else {
                        int gi = (int)VAL_INT(mc_args[0]);
                        if (gi < 0) gi += mc_obj->arr->len;
                        if (gi < 0 || gi >= mc_obj->arr->len)
                            mc_result = mc_argc>=2 ? value_incref(mc_args[1]) : value_incref(XS_NULL_VAL);
                        else
                            mc_result = value_incref(mc_obj->arr->items[gi]);
                    }
                }
                else if (strcmp(mc_name,"contains")==0||strcmp(mc_name,"includes")==0) {
                    /* arr.contains(value) for equality, arr.contains(pred)
                       to ask whether any element satisfies the predicate. */
                    mc_result=value_incref(XS_FALSE_VAL);
                    if(mc_argc>=1){
                        Value *arg = mc_args[0];
                        int is_pred = arg && (VAL_TAG(arg)==XS_CLOSURE ||
                                              VAL_TAG(arg)==XS_FUNC ||
                                              VAL_TAG(arg)==XS_NATIVE);
                        if (is_pred) {
                            for(int j=0;j<mc_obj->arr->len;j++){
                                Value *elem=mc_obj->arr->items[j];
                                Value *r=vm_invoke(vm,arg,&elem,1);
                                int t=value_truthy(r);
                                value_decref(r);
                                if(t){value_decref(mc_result);mc_result=value_incref(XS_TRUE_VAL);break;}
                            }
                            frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                        } else {
                            for(int j=0;j<mc_obj->arr->len;j++){
                                if(value_equal(mc_obj->arr->items[j],arg)){
                                    value_decref(mc_result);mc_result=value_incref(XS_TRUE_VAL);break;}
                            }
                        }
                    }
                } else if (strcmp(mc_name,"join")==0) {
                    const char *sep=(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR)?mc_args[0]->s:"";
                    size_t cap=256; char *buf=xs_malloc(cap); size_t wpos=0;
                    for(int j=0;j<mc_obj->arr->len;j++){
                        char *sv=value_str(mc_obj->arr->items[j]); size_t svl=strlen(sv);
                        if(j>0){size_t sl=strlen(sep);while(wpos+sl+svl+2>cap){cap*=2;buf=xs_realloc(buf,cap);}memcpy(buf+wpos,sep,sl);wpos+=sl;}
                        while(wpos+svl+2>cap){cap*=2;buf=xs_realloc(buf,cap);}
                        memcpy(buf+wpos,sv,svl); wpos+=svl; free(sv);
                    }
                    buf[wpos]='\0'; mc_result=xs_str(buf); free(buf);
                } else if (strcmp(mc_name,"reverse")==0) {
                    int n2=mc_obj->arr->len;
                    for(int j=0;j<n2/2;j++){
                        Value *tmp=mc_obj->arr->items[j];
                        mc_obj->arr->items[j]=mc_obj->arr->items[n2-1-j];
                        mc_obj->arr->items[n2-1-j]=tmp;
                    }
                    mc_result=value_incref(mc_obj);
                } else if (strcmp(mc_name,"shift")==0) {
                    if(mc_obj->arr->len>0){
                        mc_result=value_incref(mc_obj->arr->items[0]);
                        value_decref(mc_obj->arr->items[0]);
                        for(int j=1;j<mc_obj->arr->len;j++) mc_obj->arr->items[j-1]=mc_obj->arr->items[j];
                        mc_obj->arr->len--;
                    } else mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"unshift")==0) {
                    for(int j=0;j<mc_argc;j++){
                        array_push(mc_obj->arr, XS_NULL_VAL);
                        for(int k=mc_obj->arr->len-1;k>0;k--) mc_obj->arr->items[k]=mc_obj->arr->items[k-1];
                        mc_obj->arr->items[0]=value_incref(mc_args[j]);
                    }
                    mc_result=xs_int(mc_obj->arr->len);
                } else if (strcmp(mc_name,"insert")==0&&mc_argc>=2&&VAL_TAG(mc_args[0])==XS_INT) {
                    int64_t pos=VAL_INT(mc_args[0]);
                    if(pos<0) pos=0;
                    if(pos>mc_obj->arr->len) pos=mc_obj->arr->len;
                    array_push(mc_obj->arr, XS_NULL_VAL);
                    for(int k=mc_obj->arr->len-1;k>(int)pos;k--) mc_obj->arr->items[k]=mc_obj->arr->items[k-1];
                    mc_obj->arr->items[(int)pos]=value_incref(mc_args[1]);
                    mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"remove")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) {
                    int64_t pos=VAL_INT(mc_args[0]);
                    if(pos<0) pos+=mc_obj->arr->len;
                    if(pos>=0&&pos<mc_obj->arr->len){
                        mc_result=value_incref(mc_obj->arr->items[pos]);
                        value_decref(mc_obj->arr->items[pos]);
                        for(int k=(int)pos;k<mc_obj->arr->len-1;k++) mc_obj->arr->items[k]=mc_obj->arr->items[k+1];
                        mc_obj->arr->len--;
                    } else mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"slice")==0) {
                    int64_t start=0, end=mc_obj->arr->len;
                    if(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) start=VAL_INT(mc_args[0]);
                    if(mc_argc>=2&&VAL_TAG(mc_args[1])==XS_INT) end=VAL_INT(mc_args[1]);
                    if(start<0) start+=mc_obj->arr->len;
                    if(end<0) end+=mc_obj->arr->len;
                    if(start<0) start=0;
                    if(end>mc_obj->arr->len) end=mc_obj->arr->len;
                    Value *arr=xs_array_new();
                    for(int64_t j=start;j<end;j++) array_push(arr->arr, mc_obj->arr->items[j]);
                    mc_result=arr;
                } else if (strcmp(mc_name,"concat")==0&&mc_argc>=1) {
                    Value *arr=xs_array_new();
                    for(int j=0;j<mc_obj->arr->len;j++) array_push(arr->arr, mc_obj->arr->items[j]);
                    for(int a2=0;a2<mc_argc;a2++){
                        if(VAL_TAG(mc_args[a2])==XS_ARRAY) for(int j=0;j<mc_args[a2]->arr->len;j++) array_push(arr->arr, mc_args[a2]->arr->items[j]);
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"sort")==0) {
                    /* Bottom-up merge sort, same shape as the interp.
                     * Falls back to value_cmp without a comparator. */
                    Value *cmp_fn = (mc_argc >= 1 && mc_args[0] &&
                                     (VAL_TAG(mc_args[0])==XS_NATIVE ||
                                      VAL_TAG(mc_args[0])==XS_CLOSURE))
                                    ? mc_args[0] : NULL;
                    XSArray *sa = mc_obj->arr;
                    int n = sa->len;
                    if (n > 1) {
                        Value **buf = xs_malloc((size_t)n * sizeof(Value*));
                        for (int width = 1; width < n; width *= 2) {
                            for (int s = 0; s < n; s += 2 * width) {
                                int lo = s;
                                int mid = (s + width < n) ? s + width : n;
                                int hi  = (s + 2 * width < n) ? s + 2 * width : n;
                                int p = lo, q = mid, k = lo;
                                while (p < mid && q < hi) {
                                    int cmp;
                                    if (cmp_fn) {
                                        Value *pair[2] = { sa->items[p], sa->items[q] };
                                        Value *r = vm_invoke(vm, cmp_fn, pair, 2);
                                        frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                                        cmp = (r && VAL_TAG(r) == XS_INT) ? (int)VAL_INT(r) : 0;
                                        if (r) value_decref(r);
                                    } else {
                                        cmp = value_cmp(sa->items[p], sa->items[q]);
                                    }
                                    if (cmp <= 0) buf[k++] = sa->items[p++];
                                    else          buf[k++] = sa->items[q++];
                                }
                                while (p < mid) buf[k++] = sa->items[p++];
                                while (q < hi)  buf[k++] = sa->items[q++];
                                for (int j = lo; j < hi; j++) sa->items[j] = buf[j];
                            }
                        }
                        free(buf);
                    }
                    mc_result=value_incref(mc_obj);
                } else if (strcmp(mc_name,"filter")==0&&mc_argc>=1) {
                    Value *arr=xs_array_new();
                    Value *pred=mc_args[0];
                    for(int j=0;j<mc_obj->arr->len;j++){
                        Value *elem=mc_obj->arr->items[j];
                        Value *r=vm_invoke(vm,pred,&elem,1);
                        if(value_truthy(r)) array_push(arr->arr, elem);
                        value_decref(r);
                    }
                    frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                    mc_result=arr;
                } else if (strcmp(mc_name,"map")==0&&mc_argc>=1) {
                    Value *arr=xs_array_new();
                    Value *fn=mc_args[0];
                    for(int j=0;j<mc_obj->arr->len;j++){
                        Value *elem=mc_obj->arr->items[j];
                        Value *r=vm_invoke(vm,fn,&elem,1);
                        array_take(arr->arr,r?r:value_incref(XS_NULL_VAL));
                    }
                    frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                    mc_result=arr;
                } else if (strcmp(mc_name,"find")==0&&mc_argc>=1) {
                    mc_result=value_incref(XS_NULL_VAL);
                    Value *pred=mc_args[0];
                    for(int j=0;j<mc_obj->arr->len;j++){
                        Value *elem=mc_obj->arr->items[j];
                        Value *r=vm_invoke(vm,pred,&elem,1);
                        if(value_truthy(r)){value_decref(mc_result);mc_result=value_incref(elem);value_decref(r);break;}
                        value_decref(r);
                    }
                    frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                } else if (strcmp(mc_name,"reduce")==0||strcmp(mc_name,"fold")==0) {
                    /* Accept either (fn, init) or (init, fn); fold is
                       always (init, fn). Pick whichever arg is callable. */
                    int is_fn_0 = mc_argc>=1 && mc_args[0] &&
                                  (VAL_TAG(mc_args[0])==XS_NATIVE ||
                                   VAL_TAG(mc_args[0])==XS_CLOSURE);
                    int is_fn_1 = mc_argc>=2 && mc_args[1] &&
                                  (VAL_TAG(mc_args[1])==XS_NATIVE ||
                                   VAL_TAG(mc_args[1])==XS_CLOSURE);
                    Value *fn; Value *acc;
                    int start_j = 0;
                    if (strcmp(mc_name,"fold")==0 && mc_argc>=2) {
                        acc = value_incref(mc_args[0]); fn = mc_args[1];
                    } else if (mc_argc>=2 && is_fn_1 && !is_fn_0) {
                        acc = value_incref(mc_args[0]); fn = mc_args[1];
                    } else if (mc_argc>=2) {
                        fn = mc_args[0]; acc = value_incref(mc_args[1]);
                    } else {
                        fn = mc_argc>=1 ? mc_args[0] : NULL;
                        if (mc_obj->arr->len>0) { acc=value_incref(mc_obj->arr->items[0]); start_j=1; }
                        else acc = value_incref(XS_NULL_VAL);
                    }
                    if(fn&&(VAL_TAG(fn)==XS_NATIVE||VAL_TAG(fn)==XS_CLOSURE)){
                        for(int j=start_j;j<mc_obj->arr->len;j++){
                            Value *pair[2]={acc,mc_obj->arr->items[j]};
                            Value *r=vm_invoke(vm,fn,pair,2);
                            value_decref(acc); acc=r?r:value_incref(XS_NULL_VAL);
                        }
                        frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                    }
                    mc_result=acc;
                } else if (strcmp(mc_name,"index_of")==0||strcmp(mc_name,"find_index")==0) {
                    /* index_of(value): first index where item equals
                       value. find_index(pred): first index where the
                       predicate returns truthy. The arg's tag tells
                       us which one we got: a callable means predicate,
                       anything else means an equality probe. */
                    mc_result=xs_int(-1);
                    if(mc_argc>=1){
                        Value *arg = mc_args[0];
                        int is_pred = arg && (VAL_TAG(arg)==XS_CLOSURE ||
                                              VAL_TAG(arg)==XS_FUNC ||
                                              VAL_TAG(arg)==XS_NATIVE);
                        if (is_pred) {
                            for(int j=0;j<mc_obj->arr->len;j++){
                                Value *elem=mc_obj->arr->items[j];
                                Value *r=vm_invoke(vm,arg,&elem,1);
                                int t = value_truthy(r);
                                value_decref(r);
                                if(t){value_decref(mc_result);mc_result=xs_int(j);break;}
                            }
                            frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                        } else {
                            for(int j=0;j<mc_obj->arr->len;j++){
                                if(value_equal(mc_obj->arr->items[j],arg)){value_decref(mc_result);mc_result=xs_int(j);break;}
                            }
                        }
                    }
                } else if (strcmp(mc_name,"any")==0&&mc_argc>=1) {
                    mc_result=value_incref(XS_FALSE_VAL);
                    for(int j=0;j<mc_obj->arr->len;j++){
                        Value *r=vm_invoke(vm,mc_args[0],&mc_obj->arr->items[j],1);
                        if(value_truthy(r)){value_decref(mc_result);mc_result=value_incref(XS_TRUE_VAL);value_decref(r);break;}
                        value_decref(r);
                    }
                    frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                } else if (strcmp(mc_name,"all")==0&&mc_argc>=1) {
                    mc_result=value_incref(XS_TRUE_VAL);
                    for(int j=0;j<mc_obj->arr->len;j++){
                        Value *r=vm_invoke(vm,mc_args[0],&mc_obj->arr->items[j],1);
                        if(!value_truthy(r)){value_decref(mc_result);mc_result=value_incref(XS_FALSE_VAL);value_decref(r);break;}
                        value_decref(r);
                    }
                    frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                } else if (strcmp(mc_name,"count")==0) {
                    /* count(): length. count(value): equal-count.
                       count(fn): predicate-count. The plain-length form
                       was the only one wired here; the predicate form
                       interp already had silently returned the length. */
                    if (mc_argc < 1) {
                        mc_result = xs_int(mc_obj->arr->len);
                    } else if (is_callable_tag(VAL_TAG(mc_args[0]))) {
                        int64_t c = 0;
                        for (int j = 0; j < mc_obj->arr->len; j++) {
                            Value *e = mc_obj->arr->items[j];
                            Value *r = vm_invoke(vm, mc_args[0], &e, 1);
                            frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                            if (r && value_truthy(r)) c++;
                            if (r) value_decref(r);
                        }
                        mc_result = xs_int(c);
                    } else {
                        int64_t c = 0;
                        for (int j = 0; j < mc_obj->arr->len; j++)
                            if (value_equal(mc_obj->arr->items[j], mc_args[0])) c++;
                        mc_result = xs_int(c);
                    }
                }
                else if (strcmp(mc_name,"sum")==0) {
                    int64_t si=0; double sf=0; int is_float=0;
                    for(int j=0;j<mc_obj->arr->len;j++){
                        if(VAL_TAG(mc_obj->arr->items[j])==XS_INT) si+=VAL_INT(mc_obj->arr->items[j]);
                        else if(VAL_TAG(mc_obj->arr->items[j])==XS_FLOAT){sf+=mc_obj->arr->items[j]->f;is_float=1;}
                    }
                    mc_result=is_float?xs_float(sf+(double)si):xs_int(si);
                } else if (strcmp(mc_name,"windows")==0) {
                    int wn = (mc_argc > 0 && VAL_TAG(mc_args[0]) == XS_INT)
                             ? (int)VAL_INT(mc_args[0]) : 2;
                    if (wn < 1) wn = 1;
                    Value *res = xs_array_new();
                    for (int j = 0; j + wn <= mc_obj->arr->len; j++) {
                        Value *win = xs_array_new();
                        for (int k = 0; k < wn; k++)
                            array_push(win->arr, mc_obj->arr->items[j + k]);
                        array_push(res->arr, win);
                    }
                    mc_result = res;
                } else if (strcmp(mc_name,"pairwise")==0) {
                    Value *res = xs_array_new();
                    for (int j = 0; j + 1 < mc_obj->arr->len; j++) {
                        Value *t = xs_tuple_new();
                        array_push(t->arr, mc_obj->arr->items[j]);
                        array_push(t->arr, mc_obj->arr->items[j + 1]);
                        array_push(res->arr, t);
                    }
                    mc_result = res;
                } else if (strcmp(mc_name,"to_map")==0) {
                    Value *res = xs_map_new();
                    for (int j = 0; j < mc_obj->arr->len; j++) {
                        Value *p = mc_obj->arr->items[j];
                        if (!p || (VAL_TAG(p) != XS_TUPLE && VAL_TAG(p) != XS_ARRAY) ||
                            !p->arr || p->arr->len < 2) continue;
                        Value *k = p->arr->items[0];
                        if (!k) continue;
                        char *ks = value_str(k);
                        map_set(res->map, ks, p->arr->items[1]);
                        free(ks);
                    }
                    mc_result = res;
                } else if (strcmp(mc_name,"avg")==0||strcmp(mc_name,"mean")==0) {
                    if (mc_obj->arr->len == 0) mc_result = xs_float(0.0);
                    else {
                        double s = 0;
                        for (int j = 0; j < mc_obj->arr->len; j++) {
                            if (VAL_TAG(mc_obj->arr->items[j]) == XS_FLOAT) s += mc_obj->arr->items[j]->f;
                            else if (VAL_TAG(mc_obj->arr->items[j]) == XS_INT) s += (double)VAL_INT(mc_obj->arr->items[j]);
                        }
                        mc_result = xs_float(s / (double)mc_obj->arr->len);
                    }
                } else if (strcmp(mc_name,"cycle")==0) {
                    int n = (mc_argc>0&&VAL_TAG(mc_args[0])==XS_INT)?(int)VAL_INT(mc_args[0]):1;
                    if (n < 0) n = 0;
                    Value *arr = xs_array_new();
                    for (int rep = 0; rep < n; rep++)
                        for (int j = 0; j < mc_obj->arr->len; j++)
                            array_push(arr->arr, mc_obj->arr->items[j]);
                    mc_result = arr;
                } else if (strcmp(mc_name,"count_by")==0 && mc_argc >= 1) {
                    Value *res = xs_map_new();
                    for (int j = 0; j < mc_obj->arr->len; j++) {
                        Value *elem = mc_obj->arr->items[j];
                        Value *k = vm_invoke(vm, mc_args[0], &elem, 1);
                        frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                        if (!k) k = value_incref(XS_NULL_VAL);
                        char *ks = value_str(k);
                        Value *cur = map_get(res->map, ks);
                        int64_t c = (cur && VAL_TAG(cur) == XS_INT) ? VAL_INT(cur) : 0;
                        Value *nv = xs_int(c + 1);
                        map_set(res->map, ks, nv);
                        value_decref(nv);
                        free(ks);
                        value_decref(k);
                    }
                    mc_result = res;
                } else if (strcmp(mc_name,"min")==0) {
                    mc_result=mc_obj->arr->len>0?value_incref(mc_obj->arr->items[0]):value_incref(XS_NULL_VAL);
                    for(int j=1;j<mc_obj->arr->len;j++) if(value_cmp(mc_obj->arr->items[j],mc_result)<0){value_decref(mc_result);mc_result=value_incref(mc_obj->arr->items[j]);}
                } else if (strcmp(mc_name,"max")==0) {
                    mc_result=mc_obj->arr->len>0?value_incref(mc_obj->arr->items[0]):value_incref(XS_NULL_VAL);
                    for(int j=1;j<mc_obj->arr->len;j++) if(value_cmp(mc_obj->arr->items[j],mc_result)>0){value_decref(mc_result);mc_result=value_incref(mc_obj->arr->items[j]);}
                } else if (strcmp(mc_name,"enumerate")==0) {
                    Value *arr=xs_array_new();
                    for(int j=0;j<mc_obj->arr->len;j++){
                        Value *pair=xs_tuple_new();
                        array_take(pair->arr, xs_int(j));
                        array_push(pair->arr, mc_obj->arr->items[j]);
                        array_push(arr->arr,pair);
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"flat")==0||strcmp(mc_name,"flatten")==0) {
                    Value *arr=xs_array_new();
                    for(int j=0;j<mc_obj->arr->len;j++){
                        if(VAL_TAG(mc_obj->arr->items[j])==XS_ARRAY){
                            for(int k=0;k<mc_obj->arr->items[j]->arr->len;k++)
                                array_push(arr->arr, mc_obj->arr->items[j]->arr->items[k]);
                        } else array_push(arr->arr, mc_obj->arr->items[j]);
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"step")==0||strcmp(mc_name,"stride")==0) {
                    int64_t n = (mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT)?VAL_INT(mc_args[0])
                              : (mc_argc>=1&&VAL_TAG(mc_args[0])==XS_FLOAT)?(int64_t)mc_args[0]->f : 1;
                    if (n<=0) {
                        g_xs_pending_throw = xs_error_new("ValueError",
                            "step() requires a positive integer", NULL);
                        mc_result=value_incref(XS_NULL_VAL);
                    } else {
                        Value *arr=xs_array_new();
                        for(int j=0;j<mc_obj->arr->len;j+=(int)n)
                            array_push(arr->arr, mc_obj->arr->items[j]);
                        mc_result=arr;
                    }
                } else if (strcmp(mc_name,"chunks")==0) {
                    int64_t sz = (mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT)?VAL_INT(mc_args[0])
                               : (mc_argc>=1&&VAL_TAG(mc_args[0])==XS_FLOAT)?(int64_t)mc_args[0]->f : 0;
                    if (sz<=0) {
                        g_xs_pending_throw = xs_error_new("ValueError",
                            "chunks() requires a positive integer size", NULL);
                        mc_result=value_incref(XS_NULL_VAL);
                    } else {
                        Value *arr=xs_array_new();
                        for(int j=0;j<mc_obj->arr->len;j+=(int)sz){
                            Value *chunk=xs_array_new();
                            int end=j+(int)sz; if(end>mc_obj->arr->len) end=mc_obj->arr->len;
                            for(int k=j;k<end;k++) array_push(chunk->arr, mc_obj->arr->items[k]);
                            array_push(arr->arr,chunk);
                        }
                        mc_result=arr;
                    }
                } else if (strcmp(mc_name,"unique")==0) {
                    Value *arr=xs_array_new();
                    for(int j=0;j<mc_obj->arr->len;j++){
                        int dup=0;
                        for(int k=0;k<arr->arr->len;k++) if(value_equal(mc_obj->arr->items[j],arr->arr->items[k])){dup=1;break;}
                        if(!dup) array_push(arr->arr, mc_obj->arr->items[j]);
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"is_empty")==0) {
                    mc_result=xs_bool(mc_obj->arr->len==0);
                } else if (strcmp(mc_name,"each")==0||strcmp(mc_name,"for_each")==0) {
                    if(mc_argc>=1){
                        for(int j=0;j<mc_obj->arr->len;j++){
                            Value *r=vm_invoke(vm,mc_args[0],&mc_obj->arr->items[j],1);
                            value_decref(r);
                        }
                        frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                    }
                    mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"take")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) {
                    int64_t n2=VAL_INT(mc_args[0]); if(n2<0) n2=0;
                    if(n2>mc_obj->arr->len) n2=mc_obj->arr->len;
                    Value *arr=xs_array_new();
                    for(int64_t j=0;j<n2;j++) array_push(arr->arr, mc_obj->arr->items[j]);
                    mc_result=arr;
                } else if (strcmp(mc_name,"drop")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) {
                    int64_t n2=VAL_INT(mc_args[0]); if(n2<0) n2=0;
                    if(n2>mc_obj->arr->len) n2=mc_obj->arr->len;
                    Value *arr=xs_array_new();
                    for(int64_t j=n2;j<mc_obj->arr->len;j++) array_push(arr->arr, mc_obj->arr->items[j]);
                    mc_result=arr;
                } else if (strcmp(mc_name,"take_while")==0&&mc_argc>=1) {
                    Value *arr=xs_array_new();
                    for(int j=0;j<mc_obj->arr->len;j++){
                        Value *r=vm_invoke(vm,mc_args[0],&mc_obj->arr->items[j],1);
                        int ok=value_truthy(r); value_decref(r);
                        if(!ok) break;
                        array_push(arr->arr, mc_obj->arr->items[j]);
                    }
                    frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                    mc_result=arr;
                } else if (strcmp(mc_name,"drop_while")==0&&mc_argc>=1) {
                    Value *arr=xs_array_new();
                    int dropping=1;
                    for(int j=0;j<mc_obj->arr->len;j++){
                        if(dropping){
                            Value *r=vm_invoke(vm,mc_args[0],&mc_obj->arr->items[j],1);
                            dropping=value_truthy(r); value_decref(r);
                        }
                        if(!dropping) array_push(arr->arr, mc_obj->arr->items[j]);
                    }
                    frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                    mc_result=arr;
                } else if (strcmp(mc_name,"flat_map")==0&&mc_argc>=1) {
                    Value *arr=xs_array_new();
                    for(int j=0;j<mc_obj->arr->len;j++){
                        Value *r=vm_invoke(vm,mc_args[0],&mc_obj->arr->items[j],1);
                        if(r&&(VAL_TAG(r)==XS_ARRAY||VAL_TAG(r)==XS_TUPLE)){
                            for(int k=0;k<r->arr->len;k++) array_push(arr->arr, r->arr->items[k]);
                            value_decref(r);
                        } else if(r) { array_push(arr->arr,r); }
                        else { array_push(arr->arr, XS_NULL_VAL); }
                    }
                    frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                    mc_result=arr;
                } else if (strcmp(mc_name,"zip")==0&&mc_argc>=1&&(VAL_TAG(mc_args[0])==XS_ARRAY||VAL_TAG(mc_args[0])==XS_TUPLE)) {
                    Value *arr=xs_array_new();
                    int n2=mc_obj->arr->len<mc_args[0]->arr->len?mc_obj->arr->len:mc_args[0]->arr->len;
                    for(int j=0;j<n2;j++){
                        Value *pair=xs_tuple_new();
                        array_push(pair->arr, mc_obj->arr->items[j]);
                        array_push(pair->arr, mc_args[0]->arr->items[j]);
                        array_push(arr->arr,pair);
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"zip_with")==0&&mc_argc>=2&&(VAL_TAG(mc_args[0])==XS_ARRAY||VAL_TAG(mc_args[0])==XS_TUPLE)) {
                    Value *arr=xs_array_new();
                    int n2=mc_obj->arr->len<mc_args[0]->arr->len?mc_obj->arr->len:mc_args[0]->arr->len;
                    for(int j=0;j<n2;j++){
                        Value *pair[2]={mc_obj->arr->items[j],mc_args[0]->arr->items[j]};
                        Value *r=vm_invoke(vm,mc_args[1],pair,2);
                        array_take(arr->arr,r?r:value_incref(XS_NULL_VAL));
                    }
                    frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                    mc_result=arr;
                } else if (strcmp(mc_name,"partition")==0&&mc_argc>=1) {
                    Value *yes=xs_array_new(), *no=xs_array_new();
                    for(int j=0;j<mc_obj->arr->len;j++){
                        Value *r=vm_invoke(vm,mc_args[0],&mc_obj->arr->items[j],1);
                        if(value_truthy(r)) array_push(yes->arr, mc_obj->arr->items[j]);
                        else array_push(no->arr, mc_obj->arr->items[j]);
                        value_decref(r);
                    }
                    frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                    /* a pair: (matching, the rest) */
                    Value *parr=xs_tuple_new();
                    array_push(parr->arr,yes); array_push(parr->arr,no);
                    mc_result=parr;
                } else if (strcmp(mc_name,"group_by")==0&&mc_argc>=1) {
                    Value *m=xs_map_new();
                    for(int j=0;j<mc_obj->arr->len;j++){
                        Value *k=vm_invoke(vm,mc_args[0],&mc_obj->arr->items[j],1);
                        if(!k) k=value_incref(XS_NULL_VAL);
                        char *ks=value_str(k); value_decref(k);
                        Value *bucket=map_get(m->map,ks);
                        if(!bucket){bucket=xs_array_new();map_set(m->map,ks,bucket);value_decref(bucket);bucket=map_get(m->map,ks);}
                        array_push(bucket->arr, mc_obj->arr->items[j]);
                        free(ks);
                    }
                    frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                    mc_result=m;
                } else if (strcmp(mc_name,"sort_by")==0&&mc_argc>=1) {
                    Value *arr=xs_array_new();
                    for(int j=0;j<mc_obj->arr->len;j++) array_push(arr->arr, mc_obj->arr->items[j]);
                    {
                        int slen2=arr->arr->len;
                        Value **skeys=(Value**)xs_malloc(sizeof(Value*)*(size_t)(slen2>0?slen2:1));
                        for(int j=0;j<slen2;j++){skeys[j]=vm_invoke(vm,mc_args[0],&arr->arr->items[j],1);if(!skeys[j])skeys[j]=value_incref(XS_NULL_VAL);}
                        frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                        for(int j=0;j<slen2-1;j++) for(int k=0;k<slen2-1-j;k++){
                            if(value_cmp(skeys[k],skeys[k+1])>0){
                                Value *tv=arr->arr->items[k]; arr->arr->items[k]=arr->arr->items[k+1]; arr->arr->items[k+1]=tv;
                                Value *tk=skeys[k]; skeys[k]=skeys[k+1]; skeys[k+1]=tk;
                            }
                        }
                        for(int j=0;j<slen2;j++) value_decref(skeys[j]);
                        free(skeys);
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"min_by")==0&&mc_argc>=1) {
                    if(mc_obj->arr->len==0){mc_result=value_incref(XS_NULL_VAL);}
                    else{
                        Value *best=mc_obj->arr->items[0];
                        Value *bkey=vm_invoke(vm,mc_args[0],&best,1); if(!bkey) bkey=value_incref(XS_NULL_VAL);
                        for(int j=1;j<mc_obj->arr->len;j++){
                            Value *k=vm_invoke(vm,mc_args[0],&mc_obj->arr->items[j],1); if(!k) k=value_incref(XS_NULL_VAL);
                            if(value_cmp(k,bkey)<0){value_decref(bkey);bkey=k;best=mc_obj->arr->items[j];}
                            else value_decref(k);
                        }
                        value_decref(bkey);
                        frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                        mc_result=value_incref(best);
                    }
                } else if (strcmp(mc_name,"max_by")==0&&mc_argc>=1) {
                    if(mc_obj->arr->len==0){mc_result=value_incref(XS_NULL_VAL);}
                    else{
                        Value *best=mc_obj->arr->items[0];
                        Value *bkey=vm_invoke(vm,mc_args[0],&best,1); if(!bkey) bkey=value_incref(XS_NULL_VAL);
                        for(int j=1;j<mc_obj->arr->len;j++){
                            Value *k=vm_invoke(vm,mc_args[0],&mc_obj->arr->items[j],1); if(!k) k=value_incref(XS_NULL_VAL);
                            if(value_cmp(k,bkey)>0){value_decref(bkey);bkey=k;best=mc_obj->arr->items[j];}
                            else value_decref(k);
                        }
                        value_decref(bkey);
                        frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                        mc_result=value_incref(best);
                    }
                } else if (strcmp(mc_name,"dedup")==0) {
                    Value *arr=xs_array_new();
                    for(int j=0;j<mc_obj->arr->len;j++){
                        if(j==0||!value_equal(mc_obj->arr->items[j],mc_obj->arr->items[j-1]))
                            array_push(arr->arr, mc_obj->arr->items[j]);
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"intersperse")==0&&mc_argc>=1) {
                    Value *arr=xs_array_new();
                    for(int j=0;j<mc_obj->arr->len;j++){
                        if(j>0) array_push(arr->arr, mc_args[0]);
                        array_push(arr->arr, mc_obj->arr->items[j]);
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"window")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) {
                    int64_t n2=VAL_INT(mc_args[0]); Value *arr=xs_array_new();
                    if(n2>0){
                        for(int j=0;j<=mc_obj->arr->len-(int)n2;j++){
                            Value *win=xs_array_new();
                            for(int64_t k=0;k<n2;k++) array_push(win->arr, mc_obj->arr->items[j+k]);
                            array_push(arr->arr,win);
                        }
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"chunk")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) {
                    int64_t n2=VAL_INT(mc_args[0]); if(n2<1) n2=1;
                    Value *arr=xs_array_new();
                    for(int j=0;j<mc_obj->arr->len;){
                        Value *ch=xs_array_new();
                        for(int64_t k=0;k<n2&&j<mc_obj->arr->len;k++,j++) array_push(ch->arr, mc_obj->arr->items[j]);
                        array_push(arr->arr,ch);
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"rotate")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) {
                    int alen=mc_obj->arr->len;
                    Value *arr=xs_array_new();
                    if(alen>0){
                        int64_t n2=VAL_INT(mc_args[0])%alen;
                        if(n2<0) n2+=alen;
                        for(int j=(int)n2;j<alen;j++) array_push(arr->arr, mc_obj->arr->items[j]);
                        for(int j=0;j<(int)n2;j++) array_push(arr->arr, mc_obj->arr->items[j]);
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"sample")==0) {
                    int64_t n2=(mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT)?VAL_INT(mc_args[0]):1;
                    if(n2<0) n2=0;
                    if(n2>mc_obj->arr->len) n2=mc_obj->arr->len;
                    Value *arr=xs_array_new();
                    for(int64_t j=0;j<n2;j++) array_push(arr->arr, mc_obj->arr->items[j]);
                    mc_result=arr;
                } else if (strcmp(mc_name,"product")==0) {
                    int64_t pi=1; double pf=1.0; int is_float=0;
                    for(int j=0;j<mc_obj->arr->len;j++){
                        if(VAL_TAG(mc_obj->arr->items[j])==XS_INT) pi*=VAL_INT(mc_obj->arr->items[j]);
                        else if(VAL_TAG(mc_obj->arr->items[j])==XS_FLOAT){pf*=mc_obj->arr->items[j]->f;is_float=1;}
                    }
                    mc_result=is_float?xs_float(pf*(double)pi):xs_int(pi);
                } else if (strcmp(mc_name,"frequencies")==0) {
                    Value *m=xs_map_new();
                    for(int j=0;j<mc_obj->arr->len;j++){
                        char *ks=value_str(mc_obj->arr->items[j]);
                        Value *cur=map_get(m->map,ks);
                        int64_t cnt=cur&&VAL_TAG(cur)==XS_INT?VAL_INT(cur):0;
                        Value *nv=xs_int(cnt+1); map_set(m->map,ks,nv); value_decref(nv);
                        free(ks);
                    }
                    mc_result=m;
                } else if (strcmp(mc_name,"reversed")==0) {
                    Value *arr=xs_array_new();
                    for(int j=mc_obj->arr->len-1;j>=0;j--) array_push(arr->arr, mc_obj->arr->items[j]);
                    mc_result=arr;
                } else if (strcmp(mc_name,"sorted")==0) {
                    /* Return a sorted copy; optional comparator fn. */
                    Value *arr=xs_array_new();
                    for(int j=0;j<mc_obj->arr->len;j++) array_push(arr->arr, mc_obj->arr->items[j]);
                    Value *cmp_fn=(mc_argc>=1&&mc_args[0]&&
                                   (VAL_TAG(mc_args[0])==XS_NATIVE||VAL_TAG(mc_args[0])==XS_CLOSURE))
                                  ?mc_args[0]:NULL;
                    int slen=arr->arr->len;
                    if(slen>1){
                        Value **buf=xs_malloc((size_t)slen*sizeof(Value*));
                        for(int width=1;width<slen;width*=2){
                            for(int s=0;s<slen;s+=2*width){
                                int lo=s,mid=(s+width<slen)?s+width:slen,hi=(s+2*width<slen)?s+2*width:slen;
                                int p=lo,q=mid,k=lo;
                                while(p<mid&&q<hi){
                                    int cmp;
                                    if(cmp_fn){
                                        Value *pair[2]={arr->arr->items[p],arr->arr->items[q]};
                                        Value *r=vm_invoke(vm,cmp_fn,pair,2);
                                        frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                                        cmp=(r&&VAL_TAG(r)==XS_INT)?(int)VAL_INT(r):0;
                                        if(r) value_decref(r);
                                    } else { cmp=value_cmp(arr->arr->items[p],arr->arr->items[q]); }
                                    if(cmp<=0) buf[k++]=arr->arr->items[p++];
                                    else       buf[k++]=arr->arr->items[q++];
                                }
                                while(p<mid) buf[k++]=arr->arr->items[p++];
                                while(q<hi)  buf[k++]=arr->arr->items[q++];
                                for(int j=lo;j<hi;j++) arr->arr->items[j]=buf[j];
                            }
                        }
                        free(buf);
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"scan")==0&&mc_argc>=2) {
                    /* scan(init, fn): init first, fn second, matching interpreter */
                    Value *acc=value_incref(mc_args[0]);
                    Value *arr=xs_array_new();
                    array_push(arr->arr, acc);
                    for(int j=0;j<mc_obj->arr->len;j++){
                        Value *pair[2]={acc,mc_obj->arr->items[j]};
                        Value *r=vm_invoke(vm,mc_args[1],pair,2);
                        value_decref(acc); acc=r?r:value_incref(XS_NULL_VAL);
                        array_push(arr->arr, acc);
                    }
                    value_decref(acc);
                    frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                    mc_result=arr;
                } else if (strcmp(mc_name,"prepend")==0&&mc_argc>=1) {
                    array_push(mc_obj->arr, XS_NULL_VAL);
                    for(int k=mc_obj->arr->len-1;k>0;k--) mc_obj->arr->items[k]=mc_obj->arr->items[k-1];
                    mc_obj->arr->items[0]=value_incref(mc_args[0]);
                    mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"clear")==0) {
                    for(int j=0;j<mc_obj->arr->len;j++) value_decref(mc_obj->arr->items[j]);
                    mc_obj->arr->len=0;
                    mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"push_back")==0||strcmp(mc_name,"add")==0) {
                    for(int j=0;j<mc_argc;j++) array_push(mc_obj->arr, mc_args[j]);
                    mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"push_front")==0) {
                    for(int j=0;j<mc_argc;j++){
                        array_push(mc_obj->arr, XS_NULL_VAL);
                        for(int k=mc_obj->arr->len-1;k>0;k--) mc_obj->arr->items[k]=mc_obj->arr->items[k-1];
                        mc_obj->arr->items[0]=value_incref(mc_args[j]);
                    }
                    mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"pop_back")==0) {
                    if(mc_obj->arr->len>0){
                        mc_result=value_incref(mc_obj->arr->items[mc_obj->arr->len-1]);
                        value_decref(mc_obj->arr->items[--mc_obj->arr->len]);
                    } else mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"pop_front")==0) {
                    if(mc_obj->arr->len>0){
                        mc_result=value_incref(mc_obj->arr->items[0]);
                        value_decref(mc_obj->arr->items[0]);
                        for(int j=1;j<mc_obj->arr->len;j++) mc_obj->arr->items[j-1]=mc_obj->arr->items[j];
                        mc_obj->arr->len--;
                    } else mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"extend")==0&&mc_argc>=1&&(VAL_TAG(mc_args[0])==XS_ARRAY||VAL_TAG(mc_args[0])==XS_TUPLE)) {
                    for(int j=0;j<mc_args[0]->arr->len;j++) array_push(mc_obj->arr, mc_args[0]->arr->items[j]);
                    mc_result=value_incref(XS_NULL_VAL);
                } else if (strcmp(mc_name,"shuffle")==0) {
                    int n2=mc_obj->arr->len;
                    for(int j=n2-1;j>0;j--){
                        int k=rand()%(j+1);
                        Value *tmp=mc_obj->arr->items[j]; mc_obj->arr->items[j]=mc_obj->arr->items[k]; mc_obj->arr->items[k]=tmp;
                    }
                    mc_result=value_incref(mc_obj);
                } else if (strcmp(mc_name,"skip")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_INT) {
                    int64_t n2=VAL_INT(mc_args[0]); if(n2<0) n2=0;
                    if(n2>mc_obj->arr->len) n2=mc_obj->arr->len;
                    Value *arr=xs_array_new();
                    for(int64_t j=n2;j<mc_obj->arr->len;j++) array_push(arr->arr, mc_obj->arr->items[j]);
                    mc_result=arr;
                } else if (strcmp(mc_name,"to_array")==0) {
                    mc_result=value_incref(mc_obj);
                } else if (strcmp(mc_name,"total")==0) {
                    int64_t si=0; double sf=0; int is_float=0;
                    for(int j=0;j<mc_obj->arr->len;j++){
                        if(VAL_TAG(mc_obj->arr->items[j])==XS_INT) si+=VAL_INT(mc_obj->arr->items[j]);
                        else if(VAL_TAG(mc_obj->arr->items[j])==XS_FLOAT){sf+=mc_obj->arr->items[j]->f;is_float=1;}
                    }
                    mc_result=is_float?xs_float(sf+(double)si):xs_int(si);
                } else if (strcmp(mc_name,"sum_by")==0&&mc_argc>=1) {
                    int64_t si=0; double sf=0; int is_float=0;
                    for(int j=0;j<mc_obj->arr->len;j++){
                        Value *r=vm_invoke(vm,mc_args[0],&mc_obj->arr->items[j],1);
                        if(r&&VAL_TAG(r)==XS_INT) si+=VAL_INT(r);
                        else if(r&&VAL_TAG(r)==XS_FLOAT){sf+=r->f;is_float=1;}
                        value_decref(r);
                    }
                    frame=FRAME; VM_REFRESH_PROTO_LOCALS();
                    mc_result=is_float?xs_float(sf+(double)si):xs_int(si);
                } else if (strcmp(mc_name,"from_chars")==0) {
                    /* join array of chars into a string */
                    size_t cap=256; char *buf=xs_malloc(cap); size_t wpos=0;
                    for(int j=0;j<mc_obj->arr->len;j++){
                        if(VAL_TAG(mc_obj->arr->items[j])==XS_STR){
                            size_t cl=strlen(mc_obj->arr->items[j]->s);
                            while(wpos+cl+1>cap){cap*=2;buf=xs_realloc(buf,cap);}
                            memcpy(buf+wpos,mc_obj->arr->items[j]->s,cl); wpos+=cl;
                        }
                    }
                    buf[wpos]='\0'; mc_result=xs_str(buf); free(buf);
                } else if (strcmp(mc_name,"is_a")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR) {
                    mc_result=xs_bool(strcmp(mc_args[0]->s,"array")==0||strcmp(mc_args[0]->s,"Array")==0||strcmp(mc_args[0]->s,"List")==0);
                } else { mc_result=value_incref(XS_NULL_VAL); mc_unknown=1; }
            }
            else if (VAL_TAG(mc_obj)==XS_INT||VAL_TAG(mc_obj)==XS_FLOAT||VAL_TAG(mc_obj)==XS_BIGINT) {
                double num_f=(VAL_TAG(mc_obj)==XS_FLOAT)?mc_obj->f:(VAL_TAG(mc_obj)==XS_BIGINT?bigint_to_double(mc_obj->bigint):(double)VAL_INT(mc_obj));
                int64_t num_i=(VAL_TAG(mc_obj)==XS_INT)?VAL_INT(mc_obj):(VAL_TAG(mc_obj)==XS_BIGINT?(int64_t)bigint_to_double(mc_obj->bigint):(int64_t)mc_obj->f);
                if (strcmp(mc_name,"is_even")==0) {
                    if (VAL_TAG(mc_obj)==XS_INT) mc_result=xs_bool(VAL_INT(mc_obj)%2==0);
                    else if (VAL_TAG(mc_obj)==XS_BIGINT)
                        mc_result=xs_bool((mc_obj->bigint->len==0) || (mc_obj->bigint->limbs[0]%2==0));
                    else mc_result=value_incref(XS_FALSE_VAL);
                }
                else if (strcmp(mc_name,"is_odd")==0) {
                    if (VAL_TAG(mc_obj)==XS_INT) mc_result=xs_bool(VAL_INT(mc_obj)%2!=0);
                    else if (VAL_TAG(mc_obj)==XS_BIGINT)
                        mc_result=xs_bool((mc_obj->bigint->len>0) && (mc_obj->bigint->limbs[0]%2!=0));
                    else mc_result=value_incref(XS_FALSE_VAL);
                }
                else if (strcmp(mc_name,"is_nan")==0)
                    mc_result=VAL_TAG(mc_obj)==XS_FLOAT?xs_bool(isnan(mc_obj->f)):value_incref(XS_FALSE_VAL);
                else if (strcmp(mc_name,"is_inf")==0)
                    mc_result=VAL_TAG(mc_obj)==XS_FLOAT?xs_bool(isinf(mc_obj->f)):value_incref(XS_FALSE_VAL);
                else if (strcmp(mc_name,"abs")==0) {
                    if(VAL_TAG(mc_obj)==XS_INT) mc_result=VAL_INT(mc_obj)<0?xs_safe_neg(VAL_INT(mc_obj)):xs_int(VAL_INT(mc_obj));
                    else if(VAL_TAG(mc_obj)==XS_BIGINT) mc_result=xs_bigint_val(bigint_abs(mc_obj->bigint));
                    else mc_result=xs_float(fabs(mc_obj->f));
                } else if (strcmp(mc_name,"floor")==0) {
                    if(VAL_TAG(mc_obj)==XS_INT) mc_result=xs_int(VAL_INT(mc_obj));
                    else mc_result=xs_int_from_double(floor(mc_obj->f));
                } else if (strcmp(mc_name,"ceil")==0) {
                    if(VAL_TAG(mc_obj)==XS_INT) mc_result=xs_int(VAL_INT(mc_obj));
                    else mc_result=xs_int_from_double(ceil(mc_obj->f));
                } else if (strcmp(mc_name,"round")==0) {
                    int digits = (mc_argc > 0 && VAL_TAG(mc_args[0]) == XS_INT) ?
                                 (int)VAL_INT(mc_args[0]) : -1;
                    if (digits >= 0) {
                        double v = (VAL_TAG(mc_obj)==XS_INT) ? (double)VAL_INT(mc_obj) : mc_obj->f;
                        double scale = 1.0;
                        for (int k = 0; k < digits; k++) scale *= 10.0;
                        mc_result = xs_float(xs_round_away(v * scale) / scale);
                    } else if(VAL_TAG(mc_obj)==XS_INT) mc_result=xs_int(VAL_INT(mc_obj));
                    else mc_result=xs_int_from_double(xs_round_away(mc_obj->f));
                } else if (strcmp(mc_name,"trunc")==0) {
                    if(VAL_TAG(mc_obj)==XS_INT) mc_result=xs_int(VAL_INT(mc_obj));
                    else mc_result=xs_int_from_double(trunc(mc_obj->f));
                } else if (strcmp(mc_name,"sign")==0) {
                    if(VAL_TAG(mc_obj)==XS_INT) mc_result=xs_int(VAL_INT(mc_obj)>0?1:(VAL_INT(mc_obj)<0?-1:0));
                    else mc_result=xs_int(mc_obj->f>0.0?1:(mc_obj->f<0.0?-1:0));
                } else if (strcmp(mc_name,"clamp")==0&&mc_argc>=2) {
                    /* the bound itself when out of range, as the operators compare */
                    if(value_cmp(mc_obj,mc_args[0])<0) mc_result=value_incref(mc_args[0]);
                    else if(value_cmp(mc_obj,mc_args[1])>0) mc_result=value_incref(mc_args[1]);
                    else mc_result=value_incref(mc_obj);
                } else if (strcmp(mc_name,"to_str")==0||strcmp(mc_name,"to_string")==0||strcmp(mc_name,"as_str")==0) {
                    if(VAL_TAG(mc_obj)==XS_BIGINT) {
                        char *s = value_str(mc_obj);
                        mc_result = xs_str(s);
                        free(s);
                    } else {
                        char buf[64];
                        if(VAL_TAG(mc_obj)==XS_INT) snprintf(buf,sizeof(buf),"%lld",(long long)VAL_INT(mc_obj));
                        else snprintf(buf,sizeof(buf),"%g",mc_obj->f);
                        mc_result=xs_str(buf);
                    }
                } else if (strcmp(mc_name,"to_float")==0||strcmp(mc_name,"as_float")==0) {
                    mc_result = xs_float(num_f);
                } else if (strcmp(mc_name,"to_int")==0||strcmp(mc_name,"as_int")==0) {
                    mc_result = xs_int(num_i);
                } else if (strcmp(mc_name,"to_char")==0||strcmp(mc_name,"chr")==0) {
                    char buf[2]={(char)(num_i&0xFF),0};
                    mc_result=xs_str(buf);
                } else if (strcmp(mc_name,"digits")==0) {
                    int64_t n2=VAL_TAG(mc_obj)==XS_INT?VAL_INT(mc_obj):(int64_t)mc_obj->f;
                    if(n2<0) n2=-n2;
                    Value *arr=xs_array_new();
                    if(n2==0){ array_take(arr->arr, xs_int(0)); }
                    else {
                        char tmp[32]; int tlen=snprintf(tmp,sizeof(tmp),"%lld",(long long)n2);
                        for(int j=0;j<tlen;j++) array_take(arr->arr, xs_int(tmp[j]-'0'));
                    }
                    mc_result=arr;
                } else if (strcmp(mc_name,"to_hex")==0||strcmp(mc_name,"to_oct")==0||strcmp(mc_name,"to_bin")==0) {
                    mc_result=xs_int_radix_str(num_i, mc_name[3]=='h'?16:mc_name[3]=='o'?8:2);
                } else if ((strcmp(mc_name,"max")==0||strcmp(mc_name,"min")==0)&&mc_argc>=1) {
                    int c=value_cmp(mc_obj,mc_args[0]);
                    int keep=mc_name[1]=='a'?c>=0:c<=0;
                    mc_result=value_incref(keep?mc_obj:mc_args[0]);
                } else if (strcmp(mc_name,"pow")==0&&mc_argc>=1) {
                    mc_result=xs_numeric_pow(mc_obj,mc_args[0]);
                } else if (strcmp(mc_name,"sqrt")==0) {
                    mc_result=xs_float(sqrt(num_f));
                } else if (strcmp(mc_name,"is_a")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR) {
                    int match=(VAL_TAG(mc_obj)==XS_INT&&(strcmp(mc_args[0]->s,"int")==0||strcmp(mc_args[0]->s,"Int")==0))||
                              (VAL_TAG(mc_obj)==XS_FLOAT&&(strcmp(mc_args[0]->s,"float")==0||strcmp(mc_args[0]->s,"Float")==0));
                    mc_result=xs_bool(match);
                } else { mc_result=value_incref(XS_NULL_VAL); mc_unknown=1; }
                (void)num_f; (void)num_i;
            }
            else if (VAL_TAG(mc_obj) == XS_RANGE && mc_obj->range) {
                XSRange *rr = mc_obj->range;
                int64_t len = range_count(rr);
                if (strcmp(mc_name,"len")==0 || strcmp(mc_name,"size")==0)
                    mc_result = xs_int(len);
                else if (strcmp(mc_name,"start")==0)
                    mc_result = xs_int(rr->start);
                else if (strcmp(mc_name,"end")==0)
                    mc_result = xs_int(rr->end);
                else if (strcmp(mc_name,"is_empty")==0)
                    mc_result = xs_bool(len == 0);
                else if (strcmp(mc_name,"contains")==0 && mc_argc>=1) {
                    mc_result = xs_bool(VAL_TAG(mc_args[0])==XS_INT && range_has(rr, VAL_INT(mc_args[0])));
                }
                else if (strcmp(mc_name,"to_array")==0 || strcmp(mc_name,"collect")==0) {
                    mc_result = range_to_array(rr);
                }
                else if (strcmp(mc_name,"step")==0) {
                    if (mc_argc>=1 && VAL_TAG(mc_args[0])==XS_INT) {
                        Value *r2 = xs_range_step(rr->start, rr->end,
                                                  rr->inclusive,
                                                  VAL_INT(mc_args[0]));
                        mc_result = r2;
                    } else mc_result = xs_int(rr->step ? rr->step : 1);
                }
                else {
                    /* the rest work on the values, as an array's do */
                    Value *arr = range_to_array(rr);
                    vm->sp[-mc_argc - 1] = arr;
                    value_decref(mc_obj);
                    mc_obj = arr;
                    goto mc_array_methods;
                }
            }
            else if (VAL_TAG(mc_obj) == XS_REGEX && mc_obj->s) {
                /* Regex methods: .test/.is_match, .match/.find, .replace,
                   .source/.pattern. Mirrors interp.c. */
                const char *pat = mc_obj->s;
                if ((strcmp(mc_name,"test")==0 || strcmp(mc_name,"is_match")==0)
                        && mc_argc>=1 && VAL_TAG(mc_args[0])==XS_STR) {
                    regex_t re;
                    if (regcomp(&re, pat, REG_EXTENDED | REG_NOSUB) == 0) {
                        int ok = (regexec(&re, mc_args[0]->s, 0, NULL, 0) == 0);
                        regfree(&re);
                        mc_result = xs_bool(ok);
                    } else {
                        mc_result = value_incref(XS_FALSE_VAL);
                    }
                } else if ((strcmp(mc_name,"match")==0 || strcmp(mc_name,"find")==0)
                        && mc_argc>=1 && VAL_TAG(mc_args[0])==XS_STR) {
                    regex_t re;
                    if (regcomp(&re, pat, REG_EXTENDED) == 0) {
                        regmatch_t m[1];
                        if (regexec(&re, mc_args[0]->s, 1, m, 0) == 0) {
                            int len = m[0].rm_eo - m[0].rm_so;
                            mc_result = xs_str_n(mc_args[0]->s + m[0].rm_so, (size_t)len);
                        } else {
                            mc_result = value_incref(XS_NULL_VAL);
                        }
                        regfree(&re);
                    } else {
                        mc_result = value_incref(XS_NULL_VAL);
                    }
                } else if (strcmp(mc_name,"replace")==0 && mc_argc>=2
                        && VAL_TAG(mc_args[0])==XS_STR && VAL_TAG(mc_args[1])==XS_STR) {
                    regex_t re;
                    if (regcomp(&re, pat, REG_EXTENDED) == 0) {
                        regmatch_t m[1];
                        if (regexec(&re, mc_args[0]->s, 1, m, 0) == 0) {
                            int pre_len = m[0].rm_so;
                            int post_start = m[0].rm_eo;
                            int rlen = (int)strlen(mc_args[1]->s);
                            int slen = (int)strlen(mc_args[0]->s);
                            char *buf = xs_malloc((size_t)(pre_len + rlen + slen - post_start + 1));
                            memcpy(buf, mc_args[0]->s, (size_t)pre_len);
                            memcpy(buf + pre_len, mc_args[1]->s, (size_t)rlen);
                            memcpy(buf + pre_len + rlen, mc_args[0]->s + post_start, (size_t)(slen - post_start));
                            buf[pre_len + rlen + slen - post_start] = '\0';
                            mc_result = xs_str(buf); free(buf);
                        } else {
                            mc_result = value_incref(mc_args[0]);
                        }
                        regfree(&re);
                    } else {
                        mc_result = value_incref(mc_args[0]);
                    }
                } else if (strcmp(mc_name,"source")==0 || strcmp(mc_name,"pattern")==0) {
                    mc_result = xs_str(pat);
                } else {
                    mc_result = value_incref(XS_NULL_VAL);
                    mc_unknown = 1;
                }
            }
            else {
                /* generic methods for any remaining types */
                if (strcmp(mc_name,"is_a")==0&&mc_argc>=1&&VAL_TAG(mc_args[0])==XS_STR) {
                    const char *tn = mc_args[0]->s;
                    int match = 0;
                    if (VAL_TAG(mc_obj)==XS_STR && (strcmp(tn,"str")==0||strcmp(tn,"String")==0)) match=1;
                    else if (VAL_TAG(mc_obj)==XS_INT && (strcmp(tn,"int")==0||strcmp(tn,"Int")==0)) match=1;
                    else if (VAL_TAG(mc_obj)==XS_FLOAT && (strcmp(tn,"float")==0||strcmp(tn,"Float")==0)) match=1;
                    else if ((VAL_TAG(mc_obj)==XS_ARRAY||VAL_TAG(mc_obj)==XS_TUPLE) && (strcmp(tn,"array")==0||strcmp(tn,"Array")==0||strcmp(tn,"List")==0)) match=1;
                    else if (VAL_TAG(mc_obj)==XS_BOOL && (strcmp(tn,"bool")==0||strcmp(tn,"Bool")==0)) match=1;
                    mc_result = xs_bool(match);
                } else {
                /* check plugin methods */
                Value *pmethods = map_get_lit(vm->globals, "__plugin_methods");
                int generic_matched = 0;
                if (pmethods && VAL_TAG(pmethods) == XS_MAP) {
                    const char *type_name = NULL;
                    if (VAL_TAG(mc_obj) == XS_STR) type_name = "str";
                    else if (VAL_TAG(mc_obj) == XS_INT) type_name = "int";
                    else if (VAL_TAG(mc_obj) == XS_FLOAT) type_name = "float";
                    else if (VAL_TAG(mc_obj) == XS_ARRAY) type_name = "array";
                    else if (VAL_TAG(mc_obj) == XS_BOOL) type_name = "bool";
                    if (type_name) {
                        Value *tm = map_get(pmethods->map, type_name);
                        if (tm && VAL_TAG(tm) == XS_MAP) {
                            Value *pfn = map_get(tm->map, mc_name);
                            if (pfn && (VAL_TAG(pfn) == XS_CLOSURE || VAL_TAG(pfn) == XS_NATIVE)) {
                                /* call plugin method with self as first arg */
                                Value *pargs[17];
                                pargs[0] = mc_obj;
                                int total = 1 + mc_argc;
                                if (total > 17) total = 17;
                                for (int pj = 0; pj < mc_argc && pj < 16; pj++) pargs[pj+1] = mc_args[pj];
                                mc_result = vm_invoke(vm, pfn, pargs, total);
                                frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                                if (!mc_result) mc_result = value_incref(XS_NULL_VAL);
                                generic_matched = 1;
                                mc_plugin_matched = 1;
                            }
                        }
                    }
                }
                if (!generic_matched) { mc_result = value_incref(XS_NULL_VAL); mc_unknown = 1; }
                } /* end is_a else */
            }

            /* check plugin methods if result is null */
            if (!mc_called && mc_result && VAL_TAG(mc_result) == XS_NULL) {
                Value *pmethods = map_get_lit(vm->globals, "__plugin_methods");
                if (pmethods && VAL_TAG(pmethods) == XS_MAP) {
                    const char *ptype = NULL;
                    if (VAL_TAG(mc_obj) == XS_STR) ptype = "str";
                    else if (VAL_TAG(mc_obj) == XS_INT) ptype = "int";
                    else if (VAL_TAG(mc_obj) == XS_FLOAT) ptype = "float";
                    else if (VAL_TAG(mc_obj) == XS_ARRAY) ptype = "array";
                    else if (VAL_TAG(mc_obj) == XS_BOOL) ptype = "bool";
                    if (ptype) {
                        Value *tm = map_get(pmethods->map, ptype);
                        if (tm && VAL_TAG(tm) == XS_MAP) {
                            Value *pfn = map_get(tm->map, mc_name);
                            if (pfn && (VAL_TAG(pfn) == XS_CLOSURE || VAL_TAG(pfn) == XS_NATIVE)) {
                                Value *pargs[17];
                                pargs[0] = mc_obj;
                                int ptotal = 1 + mc_argc;
                                if (ptotal > 17) ptotal = 17;
                                for (int pj = 0; pj < mc_argc && pj < 16; pj++) pargs[pj+1] = mc_args[pj];
                                value_decref(mc_result);
                                mc_result = vm_invoke(vm, pfn, pargs, ptotal);
                                frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                                if (!mc_result) mc_result = value_incref(XS_NULL_VAL);
                                mc_plugin_matched = 1;
                            }
                        }
                    }
                }
            }
            /* Type-specific dispatch fell through and no plugin method
               picked it up: surface a runtime error like the map path
               does. Without this str.foo() / [1].foo() / 1.foo()
               silently evaluated to null and exited 0. */
            if (!mc_called && mc_unknown && !mc_plugin_matched) {
                const char *tname = value_type_str(mc_obj);
                char label[160];
                snprintf(label, sizeof label,
                         "no method '%s' on type '%s'",
                         mc_name, tname ? tname : "?");
                xs_runtime_error(vm_current_span(vm), label, NULL,
                                 "value of type '%s' has no method '%s'",
                                 tname ? tname : "?", mc_name);
            }
            if (!mc_called) {
                for(int j=0;j<mc_argc;j++) value_decref(POP());
                value_decref(POP()); /* obj */
                PUSH(mc_result ? mc_result : value_incref(XS_NULL_VAL));
            }
            break;
        }

        case OP_SWAP: {
            Value *b = POP(), *a = POP();
            PUSH(b); PUSH(a);
            break;
        }

        /* bitwise: ints only. Anything else used to be read through
           VAL_INT anyway, so `1 | 2.5` mixed in the float's bits and
           `0xFF & true` quietly gave 1. */
#define VM_BITWISE_INTS(A, B, OPS) \
            if ((VAL_TAG(A) == XS_BIGINT || VAL_TAG(B) == XS_BIGINT) && \
                (VAL_IS_INT(A) || VAL_TAG(A) == XS_BIGINT) && \
                (VAL_IS_INT(B) || VAL_TAG(B) == XS_BIGINT)) { \
                if ((OPS)[0] == '<' || (OPS)[0] == '>') { \
                    if (VAL_TAG(B) == XS_BIGINT || VAL_INT(B) < 0) { \
                        xs_runtime_error(vm_current_span(vm), "ValueError", NULL, \
                            VAL_TAG(B) == XS_BIGINT ? "shift count too large" \
                                                    : "shift count cannot be negative"); \
                        value_decref(A); value_decref(B); \
                        PUSH(value_incref(XS_NULL_VAL)); \
                        break; \
                    } \
                } \
                PUSH(xs_numeric_bitop(A, B, OPS)); \
                value_decref(A); value_decref(B); \
                break; \
            } \
            if (!VAL_IS_INT(A) || !VAL_IS_INT(B)) { \
                xs_runtime_error(vm_current_span(vm), "type mismatch", NULL, \
                    "operator '" OPS "' is not defined for %s and %s", \
                    value_type_str(A), value_type_str(B)); \
                value_decref(A); value_decref(B); \
                PUSH(value_incref(XS_NULL_VAL)); \
                break; \
            }
        case OP_BAND: { Value *b=POP(),*a=POP(); VM_BITWISE_INTS(a, b, "&"); PUSH(xs_int(VAL_INT(a) & VAL_INT(b))); value_decref(a);value_decref(b); break; }
        case OP_BOR:  { Value *b=POP(),*a=POP(); VM_BITWISE_INTS(a, b, "|"); PUSH(xs_int(VAL_INT(a) | VAL_INT(b))); value_decref(a);value_decref(b); break; }
        case OP_BXOR: { Value *b=POP(),*a=POP(); VM_BITWISE_INTS(a, b, "^"); PUSH(xs_int(VAL_INT(a) ^ VAL_INT(b))); value_decref(a);value_decref(b); break; }
        case OP_BNOT: {
            Value *a=POP();
            if (VAL_TAG(a) == XS_BIGINT) { PUSH(xs_numeric_bnot(a)); value_decref(a); break; }
            if (!VAL_IS_INT(a)) {
                xs_runtime_error(vm_current_span(vm), "type mismatch", NULL,
                    "operator '~' is not defined for %s", value_type_str(a));
                value_decref(a);
                PUSH(value_incref(XS_NULL_VAL));
                break;
            }
            PUSH(xs_int(~VAL_INT(a))); value_decref(a); break;
        }
        case OP_SHL:  {
            Value *b=POP(),*a=POP();
            VM_BITWISE_INTS(a, b, "<<");
            int64_t n2 = VAL_INT(b);
            if (n2 < 0) {
                value_decref(a); value_decref(b);
                xs_runtime_error(vm_current_span(vm), "ValueError", NULL,
                                 "shift count cannot be negative");
                PUSH(value_incref(XS_NULL_VAL));
                break;
            }
            int64_t av = VAL_INT(a);
            /* Detect signed overflow before doing the shift; promote to
               bigint when the result wouldn't fit in i64 (a count of 64
               or more always outgrows it, unless a is 0). */
            if (av != 0 && (n2 >= 64 || (n2 > 0 && (av >> (63 - n2)) != 0 && (av >> (63 - n2)) != -1))) {
                XSBigInt *bi = bigint_from_i64(av);
                XSBigInt *out = bigint_shl(bi, (int)n2);
                bigint_free(bi);
                PUSH(xs_bigint_val(out));
            } else {
                PUSH(xs_int(n2 >= 64 ? 0 : av << n2));
            }
            value_decref(a); value_decref(b); break;
        }
        case OP_SHR:  {
            Value *b=POP(),*a=POP();
            VM_BITWISE_INTS(a, b, ">>");
            int64_t n2 = VAL_INT(b);
            if (n2 < 0) {
                value_decref(a); value_decref(b);
                xs_runtime_error(vm_current_span(vm), "ValueError", NULL,
                                 "shift count cannot be negative");
                PUSH(value_incref(XS_NULL_VAL));
                break;
            }
            if (n2 >= 64) {
                /* Arithmetic shift: -1 stays -1, otherwise 0. */
                int64_t av = VAL_INT(a);
                value_decref(a); value_decref(b);
                PUSH(xs_int(av < 0 ? -1 : 0));
                break;
            }
            PUSH(xs_int(VAL_INT(a) >> n2));
            value_decref(a); value_decref(b); break;
        }

        case OP_TRY_BEGIN: {
            if (frame->try_depth < VM_TRY_STACK_MAX) {
                TryEntry *te = &frame->try_stack[frame->try_depth++];
                te->catch_ip  = frame->ip + INSTR_sBx(instr);
                te->stack_top = vm->sp;
                te->handle_local_base = INSTR_A(instr) ? TRY_FINALLY : -1;
                g_xs_in_try++;
            }
            break;
        }
        case OP_TRY_END: {
            if (frame->try_depth > 0) {
                frame->try_depth--;
                if (g_xs_in_try > 0) g_xs_in_try--;
            }
            break;
        }
        case OP_THROW: {
            /* the top of the loop unwinds it, like any other error */
            g_xs_pending_throw = POP();
            g_xs_throw_from_runtime = 0;
            break;
        }
        case OP_CATCH:
            break;

        // --- trace
        case OP_TRACE_CALL: {
#ifdef XSC_ENABLE_TRACER
            if (vm->tracer) {
                const char *fn_name = PROTO->name ? PROTO->name : "<anon>";
                tracer_record_call(vm->tracer, fn_name, 0);
            }
#endif
            break;
        }
        case OP_TRACE_RETURN: {
#ifdef XSC_ENABLE_TRACER
            if (vm->tracer) {
                const char *fn_name = PROTO->name ? PROTO->name : "<anon>";
                Value *retval = (vm->sp > vm->stack) ? PEEK(0) : NULL;
                tracer_record_return(vm->tracer, fn_name, retval);
            }
#endif
            break;
        }
        case OP_TRACE_STORE: {
#ifdef XSC_ENABLE_TRACER
            if (vm->tracer) {
                uint16_t name_idx = INSTR_Bx(instr);
                Value *name_val = PROTO->chunk.consts[name_idx];
                const char *var_name = (name_val && VAL_TAG(name_val) == XS_STR) ? name_val->s : "?";
                Value *val = (vm->sp > vm->stack) ? PEEK(0) : NULL;
                tracer_record_store(vm->tracer, var_name, val);
            }
#endif
            break;
        }
        case OP_TRACE_IO: {
#ifdef XSC_ENABLE_TRACER
            if (vm->tracer) {
                Value *top = (vm->sp > vm->stack) ? PEEK(0) : NULL;
                const char *buf = NULL;
                int buf_len = 0;
                if (top && VAL_TAG(top) == XS_STR && top->s) {
                    buf = top->s;
                    buf_len = (int)strlen(top->s);
                }
                tracer_record_io(vm->tracer, "io", (void *)buf, buf_len);
            }
#endif
            break;
        }

        // --- logical
        case OP_AND: {
            Value *b = POP(), *a = POP();
            int at = value_truthy(a);
            if (!at) { PUSH(a); value_decref(b); }
            else     { PUSH(b); value_decref(a); }
            break;
        }
        case OP_OR: {
            Value *b = POP(), *a = POP();
            int at = value_truthy(a);
            if (at) { PUSH(a); value_decref(b); }
            else    { PUSH(b); value_decref(a); }
            break;
        }

        /* spread */
        case OP_SPREAD: {
            Value *arr = POP();
            if (VAL_TAG(arr) == XS_ARRAY) {
                for (int si = 0; si < arr->arr->len; si++) {
                    value_incref(arr->arr->items[si]);
                    PUSH(arr->arr->items[si]);
                }
            }
            value_decref(arr);
            break;
        }

        case OP_LOOP:
            frame->ip += INSTR_sBx(instr);
            NEXT_FAST();

        // --- effects
        case OP_EFFECT_HANDLE: {
            if (frame->try_depth < VM_TRY_STACK_MAX) {
                TryEntry *te = &frame->try_stack[frame->try_depth++];
                te->catch_ip  = frame->ip + INSTR_sBx(instr);
                te->stack_top = vm->sp;
                /* Convert proto-relative local count to an absolute
                 * stack offset: frame->base is where this proto's
                 * locals start, A is the local-count before the
                 * handle body. The arm-state snapshot covers stack
                 * positions >= this offset only, so outer-frame
                 * locals (declared before the handle, or in any
                 * caller) survive a multi-shot resume restore. */
                te->handle_local_base =
                    (int)(frame->base - vm->stack) + (int)INSTR_A(instr);
                g_xs_in_try++;
            }
            break;
        }
        case OP_EFFECT_CALL:
            if (vm_effect_call(vm, (int)INSTR_A(instr), cur_consts[INSTR_Bx(instr)])) return 1;
            frame = FRAME; VM_REFRESH_PROTO_LOCALS();
            break;
        case OP_EFFECT_RESUME:
            vm_effect_resume(vm);
            frame = FRAME; VM_REFRESH_PROTO_LOCALS();
            break;

        case OP_HANDLE_BODY_END:
            vm_handle_body_end(vm);
            frame = FRAME; VM_REFRESH_PROTO_LOCALS();
            break;

        case OP_EFFECT_DONE: {
            vm_effect_done(vm);
            frame = FRAME; VM_REFRESH_PROTO_LOCALS();
            break;
        }

        // --- async/generators
        case OP_AWAIT: {
            Value *task = POP();
            if (vm_await_settled(vm, &task)) break;
            if (VAL_TAG(task) == XS_MAP) {
                Value *kind = map_get_lit(task->map, "_kind");
                Value *tid_val = map_get_lit(task->map, "_task_id");
                /* Threaded spawn future: kind=="task" + _task_id refers to
                   the OS-thread task table. Block on its condvar until
                   the worker finishes, surfacing any captured throw. */
                if (kind && VAL_TAG(kind) == XS_STR && strcmp(kind->s, "task") == 0
                    && tid_val && VAL_TAG(tid_val) == XS_INT) {
                    extern Value *vm_await_task(int task_id, int *errored_out, Value **err_out);
                    int tid = (int)VAL_INT(tid_val);
                    int errored = 0;
                    Value *err = NULL;
                    Value *r = vm_await_task(tid, &errored, &err);
                    /* Mirror the result into the future map so callers
                       can read _status / _result after await. */
                    {
                        Value *sv = xs_str(errored ? "error" : "done");
                        map_set(task->map, "_status", sv); value_decref(sv);
                    }
                    if (errored && err) {
                        map_set(task->map, "_error", err);
                        value_decref(task);
                        if (r) value_decref(r);
                        /* Re-raise the captured throw on the awaiter's
                           VM so try/catch around the await sees it. */
                        g_xs_pending_throw = err;
                        break;
                    }
                    if (err) value_decref(err);
                    if (r) map_set(task->map, "_result", r);
                    else { Value *nv = value_incref(XS_NULL_VAL); map_set(task->map, "_result", nv); value_decref(nv); }
                    value_decref(task);
                    PUSH(r ? r : value_incref(XS_NULL_VAL));
                    break;
                }
                if (tid_val && VAL_TAG(tid_val) == XS_INT) {
                    int tid = (int)VAL_INT(tid_val);
                    for (int t = 0; t <= tid && t < vm->n_tasks; t++) {
                        if (vm->tasks[t].done) continue;
                        Value *tfn = vm->tasks[t].fn;
                        Value *tres = NULL;
                        if (VAL_TAG(tfn) == XS_NATIVE) {
                            tres = tfn->native(NULL, NULL, 0);
                        } else if (VAL_TAG(tfn) == XS_CLOSURE) {
                            tres = vm_invoke(vm, tfn, NULL, 0);
                        }
                        vm->tasks[t].result = tres ? tres : value_incref(XS_NULL_VAL);
                        vm->tasks[t].done = 1;
                    }
                    if (tid >= 0 && tid < vm->n_tasks && vm->tasks[tid].done) {
                        Value *await_result = vm->tasks[tid].result;
                        PUSH(await_result ? value_incref(await_result) : value_incref(XS_NULL_VAL));
                        { Value *sv = xs_str("done"); map_set(task->map, "_status", sv); value_decref(sv); }
                        if (await_result) map_set(task->map, "_result", await_result);
                    } else {
                        PUSH(value_incref(XS_NULL_VAL));
                    }
                    value_decref(task);
                } else {
                    Value *status = map_get_lit(task->map, "_status");
                    if (status && VAL_TAG(status) == XS_STR && strcmp(status->s, "done") == 0) {
                        Value *await_result = map_get_lit(task->map, "_result");
                        PUSH(await_result ? value_incref(await_result) : value_incref(XS_NULL_VAL));
                        value_decref(task);
                    } else if (status && VAL_TAG(status) == XS_STR && strcmp(status->s, "pending") == 0) {
                        Value *task_fn = map_get_lit(task->map, "_fn");
                        if (task_fn && VAL_TAG(task_fn) == XS_NATIVE) {
                            Value *await_result = task_fn->native(NULL, NULL, 0);
                            { Value *sv = xs_str("done"); map_set(task->map, "_status", sv); value_decref(sv); }
                            map_set(task->map, "_result", await_result ? await_result : value_incref(XS_NULL_VAL));
                            PUSH(await_result ? await_result : value_incref(XS_NULL_VAL));
                            if (await_result) value_decref(await_result);
                            value_decref(task);
                        } else if (task_fn && VAL_TAG(task_fn) == XS_CLOSURE) {
                            int cl_arity = task_fn->cl->proto->arity;
                            if (cl_arity < 0) cl_arity = -(cl_arity + 1);
                            if (cl_arity == 0) {
                                PUSH(task);
                                value_incref(task_fn);
                                if (call_frame_push(vm, task_fn, 0) == 0) {
                                    value_decref(task_fn);
                                    frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                                    vm->spawn_task = value_incref(task);
                                    value_decref(task);
                                    break;
                                }
                                value_decref(task_fn);
                                Value *st = POP();
                                PUSH(st);
                            } else {
                                PUSH(task);
                            }
                        } else {
                            Value *await_result = map_get_lit(task->map, "_result");
                            PUSH(await_result ? value_incref(await_result) : value_incref(task));
                            if (!await_result) value_decref(task);
                            else value_decref(task);
                        }
                    } else {
                        Value *await_result = map_get_lit(task->map, "_result");
                        if (await_result) {
                            PUSH(value_incref(await_result));
                            value_decref(task);
                        } else {
                            PUSH(task);
                        }
                    }
                }
            } else if (VAL_TAG(task) == XS_NATIVE) {
                Value *await_result = task->native(NULL, NULL, 0);
                value_decref(task);
                PUSH(await_result ? await_result : value_incref(XS_NULL_VAL));
            } else {
                PUSH(task);
            }
            break;
        }
        case OP_YIELD: {
            Value *val = POP();
            if (frame->is_generator) {
                /* a generator's frame: stop here and hand the value to
                   whoever resumed it; the next resume carries on after */
                vm->gen_yield_val = val;
                return 0;
            } else {
                Value *result = xs_map_new();
                { Value *dv = value_incref(XS_FALSE_VAL); map_set(result->map, "done", dv); value_decref(dv); }
                map_set(result->map, "value", val);
                value_decref(val);
                upvalue_close_all(&vm->open_upvalues, frame->base);
                while (vm->sp > frame->base) value_decref(POP());
                value_decref(frame->closure_val);
                vm->frame_count--;
                if (vm->frame_count == 0) { value_decref(result); return 0; }
                frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                PUSH(result);
            }
            break;
        }
        case OP_SPAWN: {
            Value *fn = POP();
            /* The closure path runs the body on a real OS thread so two
               sleep / IO bound spawns actually overlap. Synchronous
               execution is wrong even ignoring parallelism: it lets a
               throw inside the body unwind all the way out and crash the
               parent. The thread captures any uncaught error on the
               returned future instead. */
            if (VAL_TAG(fn) == XS_CLOSURE) {
                int cl_arity = fn->cl->proto->arity;
                if (cl_arity < 0) cl_arity = -(cl_arity + 1);
                if (cl_arity == 0) {
                    extern Value *vm_spawn_real(VM *vm, Value *closure);
                    Value *fut = vm_spawn_real(vm, fn);
                    value_decref(fn);
                    /* Register the new task with the enclosing nursery (if
                       any) so its OP_NURSERY_END will join on it. */
                    if (vm->nursery_depth > 0 && fut && VAL_TAG(fut) == XS_MAP) {
                        Value *tid_v = map_get_lit(fut->map, "_task_id");
                        if (tid_v && VAL_TAG(tid_v) == XS_INT) {
                            int d = vm->nursery_depth - 1;
                            if (vm->nursery_lens[d] >= vm->nursery_caps[d]) {
                                int nc = vm->nursery_caps[d] > 0 ? vm->nursery_caps[d] * 2 : 16;
                                vm->nursery_stack[d] = realloc(vm->nursery_stack[d], nc * sizeof(int));
                                vm->nursery_caps[d] = nc;
                            }
                            vm->nursery_stack[d][vm->nursery_lens[d]++] = (int)VAL_INT(tid_v);
                        }
                    }
                    PUSH(fut);
                    break;
                }
                /* Closures with required arguments can't be spawned with
                   no caller-supplied args; preserve the historical
                   "future with no body" placeholder so the remaining
                   tests that exercise this path don't lose semantics. */
                Value *task = xs_map_new();
                { Value *sv = xs_str("done"); map_set(task->map, "_status", sv); value_decref(sv); }
                map_set(task->map, "_result", XS_NULL_VAL);
                value_decref(fn);
                PUSH(task);
                break;
            }
            if (VAL_TAG(fn) == XS_NATIVE) {
                /* Native callables bypass the threaded path: they're
                   typically used as actor message handlers and rely on
                   running synchronously under the parent's GIL. */
                Value *task = xs_map_new();
                Value *result = fn->native(NULL, NULL, 0);
                { Value *sv = xs_str("done"); map_set(task->map, "_status", sv); value_decref(sv); }
                map_set(task->map, "_result", result ? result : value_incref(XS_NULL_VAL));
                if (result) value_decref(result);
                value_decref(fn);
                PUSH(task);
                break;
            }
            Value *task = xs_map_new();
            if (0) {
            } else if (VAL_TAG(fn) == XS_MAP && map_get_lit(fn->map, "__actor_name")) {
                /* spawn an actor: create instance with state + methods merged */
                value_decref(task);
                Value *actor_inst = xs_map_new();
                Value *state = map_get_lit(fn->map, "__state");
                if (state && VAL_TAG(state) == XS_MAP) {
                    for (int j = 0; j < state->map->cap; j++)
                        if (state->map->keys[j])
                            map_set(actor_inst->map, state->map->keys[j], state->map->vals[j]);
                }
                Value *methods = map_get_lit(fn->map, "__methods");
                if (methods && VAL_TAG(methods) == XS_MAP) {
                    map_set(actor_inst->map, "__methods", methods);
                }
                Value *aname = map_get_lit(fn->map, "__actor_name");
                if (aname) map_set(actor_inst->map, "__type", aname);
                value_decref(fn);
                PUSH(actor_inst);
                break;
            } else {
                { Value *sv = xs_str("done"); map_set(task->map, "_status", sv); value_decref(sv); }
                map_set(task->map, "_result", fn);
            }
            value_decref(fn);
            PUSH(task);
            break;
        }

        case OP_NURSERY_BEGIN: {
            if (vm->nursery_depth >= vm->nursery_stack_cap) {
                int newcap = vm->nursery_stack_cap > 0 ? vm->nursery_stack_cap * 2 : 4;
                vm->nursery_stack = realloc(vm->nursery_stack, newcap * sizeof(int *));
                vm->nursery_lens  = realloc(vm->nursery_lens, newcap * sizeof(int));
                vm->nursery_caps  = realloc(vm->nursery_caps, newcap * sizeof(int));
                vm->nursery_ids   = realloc(vm->nursery_ids,  newcap * sizeof(int));
                vm->nursery_prev_ids = realloc(vm->nursery_prev_ids,
                                               newcap * sizeof(int));
                for (int i = vm->nursery_stack_cap; i < newcap; i++) {
                    vm->nursery_stack[i] = NULL;
                    vm->nursery_lens[i] = 0;
                    vm->nursery_caps[i] = 0;
                    vm->nursery_ids[i]  = 0;
                    vm->nursery_prev_ids[i] = 0;
                }
                vm->nursery_stack_cap = newcap;
            }
            vm->nursery_lens[vm->nursery_depth] = 0;
            {
                extern int xs_nursery_alloc_id(void);
                extern int xs_nursery_current_id(void);
                extern void xs_nursery_set_current_id(int);
                int new_id = xs_nursery_alloc_id();
                vm->nursery_prev_ids[vm->nursery_depth] = xs_nursery_current_id();
                vm->nursery_ids[vm->nursery_depth] = new_id;
                xs_nursery_set_current_id(new_id);
            }
            vm->nursery_depth++;
            break;
        }

        case OP_NURSERY_END: {
            if (vm->nursery_depth <= 0) break;
            int d = vm->nursery_depth - 1;
            int *ids = vm->nursery_stack[d];
            int n = vm->nursery_lens[d];
            extern Value *vm_await_task(int task_id, int *errored_out, Value **err_out);
            for (int i = 0; i < n; i++) {
                int err = 0;
                Value *e = NULL;
                Value *r = vm_await_task(ids[i], &err, &e);
                if (r) value_decref(r);
                if (err && e) {
                    /* Cancelled errors are sibling cleanup noise from
                       the cancellation propagation -- the *original*
                       throw is the one we want to surface. Suppress
                       Cancelled if a real error already won, and don't
                       let Cancelled mask a later real error either. */
                    int is_cancel = 0;
                    if (VAL_TAG(e) == XS_MAP) {
                        Value *kind = map_get_lit(e->map, "kind");
                        if (kind && VAL_TAG(kind) == XS_STR &&
                            strcmp(kind->s, "Cancelled") == 0) is_cancel = 1;
                    }
                    if (is_cancel) {
                        value_decref(e);
                    } else if (!g_xs_pending_throw) {
                        g_xs_pending_throw = e;
                    } else {
                        /* If pending is a Cancelled, replace with the
                           real error; else keep first-real-error. */
                        Value *cur = g_xs_pending_throw;
                        int cur_is_cancel = 0;
                        if (VAL_TAG(cur) == XS_MAP) {
                            Value *kind = map_get_lit(cur->map, "kind");
                            if (kind && VAL_TAG(kind) == XS_STR &&
                                strcmp(kind->s, "Cancelled") == 0) cur_is_cancel = 1;
                        }
                        if (cur_is_cancel) {
                            value_decref(cur);
                            g_xs_pending_throw = e;
                        } else {
                            value_decref(e);
                        }
                    }
                } else if (e) value_decref(e);
            }
            vm->nursery_lens[d] = 0;
            {
                extern void xs_nursery_set_current_id(int);
                xs_nursery_set_current_id(vm->nursery_prev_ids[d]);
            }
            vm->nursery_depth--;
            break;
        }

        /* MAKE_CLASS */
        case OP_MAKE_CLASS: {
            int nfields = (int)INSTR_A(instr);
            const char *cls_name = PROTO->chunk.consts[INSTR_Bx(instr)]->s;
            Value *cls = xs_map_new();
            { Value *nv = xs_str(cls_name); map_set(cls->map, "__name", nv); value_decref(nv); }
            { Value *nv = xs_str(cls_name); map_set(cls->map, "__type", nv); value_decref(nv); }
            Value *fields = xs_map_new();
            int ntmp = nfields*2;
            Value *tmp_s[512], **tmp = ntmp <= 512 ? tmp_s : malloc(ntmp * sizeof(Value*));
            for (int i = ntmp-1; i >= 0; i--) tmp[i] = POP();
            for (int i = 0; i < nfields; i++) {
                Value *k = tmp[i*2], *v = tmp[i*2+1];
                if (VAL_TAG(k) == XS_STR) map_set(fields->map, k->s, v);
                value_decref(k); value_decref(v);
            }
            if (tmp != tmp_s) free(tmp);
            map_set(cls->map, "__fields", fields);
            value_decref(fields);
            Value *methods = xs_map_new();
            map_set(cls->map, "__methods", methods);
            value_decref(methods);
            PUSH(cls);
            break;
        }

        case OP_TRAIT_APPLY: {
            /* stack: class, trait  ->  copy trait.__defaults methods onto
               class.__methods for any method the class does not already
               define. */
            Value *trait_val = POP();
            Value *class_val = POP();
            vm_trait_apply(class_val, trait_val);
            value_decref(trait_val);
            value_decref(class_val);
            break;
        }

        case OP_IMPL_METHOD: {
            Value *closure = POP();
            Value *name_val = POP();
            Value *type_val = POP();
            if (VAL_TAG(type_val) == XS_MAP || VAL_TAG(type_val) == XS_MODULE) {
                Value *methods = map_get_lit(type_val->map, "__methods");
                if (methods && VAL_TAG(methods) == XS_MAP && VAL_TAG(name_val) == XS_STR) {
                    map_set(methods->map, name_val->s, closure);
                } else if (VAL_TAG(name_val) == XS_STR) {
                    Value *impl = map_get_lit(type_val->map, "__impl__");
                    if (!impl) {
                        impl = xs_map_new();
                        map_set(type_val->map, "__impl__", impl);
                        value_decref(impl);
                        impl = map_get_lit(type_val->map, "__impl__");
                    }
                    if (impl && VAL_TAG(impl) == XS_MAP)
                        map_set(impl->map, name_val->s, closure);
                }
            }
            value_decref(closure);
            value_decref(name_val);
            value_decref(type_val);
            break;
        }

        case OP_DEFER_PUSH: {
            /* A=1: the defer body is a closure on the stack */
            Value *dfn = INSTR_A(instr) ? POP() : NULL;
            if (frame->defer_depth >= VM_DEFER_MAX + frame->defer_extra_cap) {
                int ncap = frame->defer_extra_cap ? frame->defer_extra_cap * 2 : VM_DEFER_MAX;
                frame->defer_extra = xs_realloc(frame->defer_extra, (size_t)ncap * sizeof(DeferEntry));
                frame->defer_extra_cap = ncap;
            }
            {
                DeferEntry *e = defer_at(frame, frame->defer_depth++);
                e->defer_ip = frame->ip; /* ip already advanced past DEFER_PUSH */
                e->fn = dfn;
            }
            frame->ip += INSTR_sBx(instr);
            break;
        }
        case OP_EQ_STRICT: {
            Value *b = POP(), *a = POP();
            int eq = VAL_TAG(a) == VAL_TAG(b) && value_equal(a, b);
            value_decref(a); value_decref(b);
            PUSH(value_incref(eq ? XS_TRUE_VAL : XS_FALSE_VAL));
            break;
        }
        case OP_IN_RANGE: {
            Value *hi = POP(), *lo = POP(), *v = POP();
            int in = value_in_range(v, VAL_TAG(lo) == XS_NULL ? NULL : lo,
                                    VAL_TAG(hi) == XS_NULL ? NULL : hi, INSTR_A(instr));
            value_decref(hi); value_decref(lo); value_decref(v);
            PUSH(value_incref(in ? XS_TRUE_VAL : XS_FALSE_VAL));
            break;
        }
        case OP_ARG_GIVEN: {
            int pi = (int)INSTR_A(instr);
            uint64_t ag = frame->args_given;
            int given = !(ag >> 63) ? (uint64_t)pi < ag
                      : pi < 63 ? (int)((ag >> pi) & 1)
                      : VAL_TAG(frame->base[pi]) != XS_NULL;
            PUSH(value_incref(given ? XS_TRUE_VAL : XS_FALSE_VAL));
            break;
        }
        case OP_DEFER_RUN: {
            if (frame->defer_depth > 0) {
                frame->defer_return_ip = frame->ip;
                vm_enter_defer(vm, frame);
            }
            break;
        }

        /* actor send */
        case OP_SEND: {
            Value *msg = POP();
            Value *actor_val = POP();
            Value *result = value_incref(XS_NULL_VAL);
            if (VAL_TAG(actor_val) == XS_MAP) {
                Value *methods = map_get_lit(actor_val->map, "__methods");
                if (methods && VAL_TAG(methods) == XS_MAP) {
                    Value *handle_fn = map_get_lit(methods->map, "handle");
                    if (handle_fn && VAL_TAG(handle_fn) == XS_CLOSURE) {
                        /* call handle(self, msg) via vm_invoke */
                        Value *args2[2] = { actor_val, msg };
                        value_decref(result);
                        result = vm_invoke(vm, handle_fn, args2, 2);
                        frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                        if (!result) result = value_incref(XS_NULL_VAL);
                    }
                }
            } else if (VAL_TAG(actor_val) == XS_ACTOR && actor_val->actor) {
                XSActor *act = actor_val->actor;
                if (act->handle_fn) {
                    if (act->methods) {
                        Value *hfn = map_get_lit(act->methods, "handle");
                        if (hfn && VAL_TAG(hfn) == XS_NATIVE) {
                            Value *hargs[1] = { msg };
                            Value *hr = hfn->native(NULL, hargs, 1);
                            value_decref(result);
                            result = hr ? hr : value_incref(XS_NULL_VAL);
                        } else if (hfn && VAL_TAG(hfn) == XS_CLOSURE) {
                            value_decref(result);
                            value_incref(hfn);
                            PUSH(value_incref(msg));
                            if (call_frame_push(vm, hfn, 1) == 0) {
                                value_decref(hfn);
                                frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                                value_decref(msg);
                                value_decref(actor_val);
                                break;
                            }
                            value_decref(hfn);
                            result = value_incref(XS_NULL_VAL);
                        }
                    }
                }
            }
            value_decref(msg);
            value_decref(actor_val);
            PUSH(result);
            break;
        }

        case OP_FLOOR_DIV: {
            /* same as the interpreter: ints (and bigints) floor to an
               int, a float operand gives a float, int // 0 is an error */
            Value *b = POP(), *a = POP();
            Value *r;
            int a_int = VAL_TAG(a) == XS_INT || VAL_TAG(a) == XS_BIGINT;
            int b_int = VAL_TAG(b) == XS_INT || VAL_TAG(b) == XS_BIGINT;
            if (a_int && b_int) {
                if (VAL_TAG(b) == XS_INT && VAL_INT(b) == 0) {
                    Span s = {0};
                    xs_runtime_error(s, "division by zero", NULL, "cannot divide by zero");
                    r = value_incref(XS_NULL_VAL);
                } else {
                    r = xs_numeric_floordiv(a, b);
                }
            } else if ((a_int || VAL_TAG(a) == XS_FLOAT) && (b_int || VAL_TAG(b) == XS_FLOAT)) {
                double av = VAL_TAG(a)==XS_INT?(double)VAL_INT(a):(VAL_TAG(a)==XS_BIGINT?bigint_to_double(a->bigint):a->f);
                double bv = VAL_TAG(b)==XS_INT?(double)VAL_INT(b):(VAL_TAG(b)==XS_BIGINT?bigint_to_double(b->bigint):b->f);
                r = xs_float(floor(av / bv));
            } else {
                Span s = {0};
                xs_runtime_error(s, "type mismatch", NULL,
                                 "operator '//' is not defined for these operands");
                r = value_incref(XS_NULL_VAL);
            }
            value_decref(a); value_decref(b); PUSH(r);
            break;
        }
        case OP_SPACESHIP: {
            Value *b = POP(), *a = POP();
            int cmp = value_cmp(a, b);
            Value *r = xs_int(cmp < 0 ? -1 : cmp > 0 ? 1 : 0);
            value_decref(a); value_decref(b); PUSH(r);
            break;
        }

        case OP_MAKE_ENUM: {
            int nvariants = (int)INSTR_A(instr);
            const char *enum_name = PROTO->chunk.consts[INSTR_Bx(instr)]->s;
            Value *enum_map = xs_map_new();
            int ne = nvariants * 2;
            Value *te_s[512], **tmp_e = ne <= 512 ? te_s : malloc(ne * sizeof(Value*));
            for (int i = ne - 1; i >= 0; i--) tmp_e[i] = POP();
            for (int i = 0; i < nvariants; i++) {
                Value *k = tmp_e[i * 2], *v = tmp_e[i * 2 + 1];
                if (VAL_TAG(k) == XS_STR) map_set(enum_map->map, k->s, v);
                value_decref(k); value_decref(v);
            }
            if (tmp_e != te_s) free(tmp_e);
            { Value *nv = xs_str(enum_name); map_set(enum_map->map, "__type", nv); value_decref(nv); }
            { Value *nv = xs_str(enum_name); map_set(enum_map->map, "__name", nv); value_decref(nv); }
            PUSH(enum_map);
            break;
        }

        case OP_MAKE_INST: {
            int nargs = (int)INSTR_A(instr);
            const char *cls_name = PROTO->chunk.consts[INSTR_Bx(instr)]->s;
            Value *ia_s[256], **inst_args = nargs <= 256 ? ia_s : malloc(nargs * sizeof(Value*));
            for (int i = nargs - 1; i >= 0; i--) inst_args[i] = POP();
            Value *cls_val = POP();
            Value *inst = NULL, *type_val = NULL;
            if (VAL_TAG(cls_val) == XS_MAP || VAL_TAG(cls_val) == XS_MODULE) {
                /* the type's own name, not the spelling at the literal:
                   `P { ... }` after `let P = Point` is a Point */
                Value *own = map_get_lit(cls_val->map, "__type");
                if (!own || VAL_TAG(own) != XS_STR) own = map_get_lit(cls_val->map, "__name");
                if (own && VAL_TAG(own) == XS_STR && own->s && own->s[0]) type_val = own;
                inst = vm_new_instance(cls_val);
            } else {
                inst = xs_map_new();
            }
            if (type_val) map_set(inst->map, "__type", type_val);
            else { Value *nv = xs_str(cls_name); map_set(inst->map, "__type", nv); value_decref(nv); }
            {
                Value *mi_init = map_get_lit(inst->map, "init");
                if (mi_init && VAL_TAG(mi_init) == XS_NATIVE && nargs > 0) {
                    Value *mi_call_args[257];
                    mi_call_args[0] = inst;
                    for (int i = 0; i < nargs; i++)
                        mi_call_args[i + 1] = inst_args[i];
                    Value *ir = mi_init->native(NULL, mi_call_args, nargs + 1);
                    if (ir) value_decref(ir);
                    for (int i = 0; i < nargs; i++) value_decref(inst_args[i]);
                    if (inst_args != ia_s) free(inst_args);
                    value_decref(cls_val);
                    PUSH(inst);
                } else if (mi_init && VAL_TAG(mi_init) == XS_CLOSURE && nargs > 0) {
                    value_decref(cls_val);
                    PUSH(inst);
                    PUSH(value_incref(inst));
                    for (int i = 0; i < nargs; i++) PUSH(inst_args[i]);
                    if (inst_args != ia_s) free(inst_args);
                    value_incref(mi_init);
                    if (call_frame_push(vm, mi_init, nargs + 1) == 0) {
                        value_decref(mi_init);
                        frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                        vm->init_inst = value_incref(inst);
                        frame->owns_init_inst = 1;
                        break;
                    } else {
                        value_decref(mi_init);
                    }
                } else {
                    for (int i = 0; i < nargs; i++) value_decref(inst_args[i]);
                    if (inst_args != ia_s) free(inst_args);
                    value_decref(cls_val);
                    PUSH(inst);
                }
            }
            break;
        }

        case OP_INHERIT: {
            Value *base = POP();
            Value *child = POP();
            if ((VAL_TAG(base) == XS_MAP || VAL_TAG(base) == XS_MODULE) &&
                (VAL_TAG(child) == XS_MAP || VAL_TAG(child) == XS_MODULE)) {
                Value *base_fields = map_get_lit(base->map, "__fields");
                Value *child_fields = map_get_lit(child->map, "__fields");
                if (base_fields && VAL_TAG(base_fields) == XS_MAP && child_fields && VAL_TAG(child_fields) == XS_MAP) {
                    /* base fields first, then the child's own, in
                       declaration order (an override keeps the base's
                       position), as in the interpreter */
                    Value *merged = xs_map_new();
                    XSMap *bm = base_fields->map, *cm = child_fields->map;
                    for (int oi = 0; oi < bm->len; oi++) {
                        int j = bm->order[oi];
                        if (j < 0 || j >= bm->cap || !bm->keys[j]) continue;
                        Value *own = map_get(cm, bm->keys[j]);
                        map_set(merged->map, bm->keys[j], own ? own : bm->vals[j]);
                    }
                    for (int oi = 0; oi < cm->len; oi++) {
                        int j = cm->order[oi];
                        if (j < 0 || j >= cm->cap || !cm->keys[j]) continue;
                        if (!map_get(merged->map, cm->keys[j]))
                            map_set(merged->map, cm->keys[j], cm->vals[j]);
                    }
                    map_set(child->map, "__fields", merged);
                    value_decref(merged);
                }
                Value *base_methods = map_get_lit(base->map, "__methods");
                Value *child_methods = map_get_lit(child->map, "__methods");
                if (base_methods && VAL_TAG(base_methods) == XS_MAP && child_methods && VAL_TAG(child_methods) == XS_MAP) {
                    for (int j = 0; j < base_methods->map->cap; j++) {
                        if (base_methods->map->keys[j] &&
                            !map_get(child_methods->map, base_methods->map->keys[j]))
                            map_set(child_methods->map, base_methods->map->keys[j], base_methods->map->vals[j]);
                    }
                }
            }
            value_decref(base);
            PUSH(child);
            break;
        }

        case OP_MAKE_MODULE: {
            Value *mod = xs_map_new();
            mod->tag = XS_MODULE;
            const char *mod_name = PROTO->chunk.consts[INSTR_Bx(instr)]->s;
            { Value *nv = xs_str(mod_name); map_set(mod->map, "__name", nv); value_decref(nv); }
            PUSH(mod);
            break;
        }

        case OP_END_MODULE: {
            break;
        }

        case OP_IMPORT: {
            Value *mod = vm_import(vm, PROTO->chunk.consts[INSTR_Bx(instr)]->s);
            PUSH(mod);
            break;
        }

        case OP_IMPORT_ITEM: {
            Value *mod = POP();
            Value *item = vm_import_item(mod, PROTO->chunk.consts[INSTR_Bx(instr)]->s);
            PUSH(item);
            break;
        }

        case OP_MAKE_ACTOR: {
            int nstate = (int)INSTR_A(instr);
            const char *actor_name = PROTO->chunk.consts[INSTR_Bx(instr)]->s;
            Value *methods_map = POP();
            int ns2 = nstate * 2;
            Value *st_s[512], **state_tmp = ns2 <= 512 ? st_s : malloc(ns2 * sizeof(Value*));
            for (int i = ns2 - 1; i >= 0; i--) state_tmp[i] = POP();
            Value *actor = xs_map_new();
            { Value *nv = xs_str(actor_name); map_set(actor->map, "__actor_name", nv); value_decref(nv); }
            Value *state = xs_map_new();
            for (int i = 0; i < nstate; i++) {
                Value *k = state_tmp[i * 2], *v = state_tmp[i * 2 + 1];
                if (VAL_TAG(k) == XS_STR) map_set(state->map, k->s, v);
                value_decref(k); value_decref(v);
            }
            if (state_tmp != st_s) free(state_tmp);
            map_set(actor->map, "__state", state);
            value_decref(state);
            map_set(actor->map, "__methods", methods_map);
            value_decref(methods_map);
            PUSH(actor);
            break;
        }

        case OP_OPT_CHAIN: {
            const char *field_name = PROTO->chunk.consts[INSTR_Bx(instr)]->s;
            Value *obj = POP();
            if (VAL_TAG(obj) == XS_NULL) {
                value_decref(obj);
                PUSH(value_incref(XS_NULL_VAL));
            } else if (VAL_TAG(obj) == XS_MAP || VAL_TAG(obj) == XS_MODULE) {
                Value *val = map_get(obj->map, field_name);
                PUSH(val ? value_incref(val) : value_incref(XS_NULL_VAL));
                value_decref(obj);
            } else {
                value_decref(obj);
                PUSH(value_incref(XS_NULL_VAL));
            }
            break;
        }

        case OP_NULL_COALESCE: {
            Value *b = POP(), *a = POP();
            if (VAL_TAG(a) == XS_NULL) {
                value_decref(a);
                PUSH(b);
            } else {
                value_decref(b);
                PUSH(a);
            }
            break;
        }

        case OP_TRY_OP: {
            /* `expr?` -- if the value is an Err variant, propagate it
               by returning from the enclosing function; if it's an Ok
               variant, unwrap to the inner value; otherwise pass it
               through. Two encodings live in the wild: the older
               XS_MAP-with-_tag/_val shape, and the current XS_ENUM_VAL
               shape that carries variant + arr_data. The interp's
               NODE_UNARY case keys off the latter; we accept both so
               handwritten Result-style maps still work. */
            Value *val = POP();
            int is_err = 0, is_ok = 0;
            Value *inner = NULL;
            if (VAL_TAG(val) == XS_ENUM_VAL && val->en) {
                if (val->en->variant) {
                    if (strcmp(val->en->variant, "Err") == 0) is_err = 1;
                    else if (strcmp(val->en->variant, "Ok") == 0) is_ok = 1;
                }
                if (is_ok && val->en->arr_data && val->en->arr_data->len > 0)
                    inner = val->en->arr_data->items[0];
            } else if (VAL_TAG(val) == XS_MAP) {
                Value *tag_val = map_get_lit(val->map, "_tag");
                if (tag_val && VAL_TAG(tag_val) == XS_STR) {
                    if (strcmp(tag_val->s, "Err") == 0) is_err = 1;
                    else if (strcmp(tag_val->s, "Ok") == 0) is_ok = 1;
                }
                if (is_ok) inner = map_get_lit(val->map, "_val");
            }
            if (is_err) {
                upvalue_close_all(&vm->open_upvalues, frame->base);
                while (vm->sp > frame->base) value_decref(POP());
                value_decref(frame->closure_val);
                vm->frame_count--;
                if (vm->frame_count == 0) { value_decref(val); return 0; }
                frame = FRAME; VM_REFRESH_PROTO_LOCALS();
                PUSH(val);
                break;
            }
            if (is_ok && inner) {
                PUSH(value_incref(inner));
                value_decref(val);
            } else {
                PUSH(val);
            }
            break;
        }

        case OP_PIPE: {
            Value *fn = POP();
            Value *arg = POP();
            if (VAL_TAG(fn) == XS_NATIVE) {
                Value *args[1] = { arg };
                Value *result = fn->native(NULL, args, 1);
                value_decref(arg);
                value_decref(fn);
                PUSH(result ? result : value_incref(XS_NULL_VAL));
            } else if (VAL_TAG(fn) == XS_CLOSURE) {
                PUSH(arg);
                value_incref(fn);
                if (call_frame_push(vm, fn, 1)) {
                    value_decref(fn);
                    return 1;
                }
                value_decref(fn);
                frame = FRAME; VM_REFRESH_PROTO_LOCALS();
            } else {
                fprintf(stderr, "pipe to non-callable\n");
                value_decref(fn);
                value_decref(arg);
                return 1;
            }
            break;
        }

        // --- membership/type
        case OP_IN: {
            Value *right = POP(), *left = POP();
            int found = value_in(right, left);
            value_decref(left); value_decref(right);
            PUSH(xs_bool(found));
            break;
        }
        case OP_IS: {
            Value *right = POP(), *left = POP();
            int match = VAL_TAG(right) == XS_STR && vm_is(left, right->s);
            value_decref(left); value_decref(right);
            PUSH(xs_bool(match));
            break;
        }

        case OP_MAP_MERGE: {
            Value *src = POP(), *dst = POP();
            if (VAL_TAG(dst) == XS_MAP && VAL_TAG(src) == XS_MAP) {
                int nk = 0;
                char **keys = map_keys(src->map, &nk);
                for (int i = 0; i < nk; i++) {
                    Value *v = map_get(src->map, keys[i]);
                    if (v) { value_incref(v); map_set(dst->map, keys[i], v); value_decref(v); }
                    free(keys[i]);
                }
                free(keys);
                if (src->map->proto && !dst->map->proto)
                    map_set_proto(dst->map, src->map->proto);
            }
            value_decref(src);
            PUSH(dst);
            break;
        }
        case OP_CLOSE_UPVALUES: {
            int slot = (int)INSTR_Bx(instr);
            upvalue_close_all(&vm->open_upvalues, frame->base + slot);
            break;
        }

        default:
            fprintf(stderr, "bad opcode %d\n", (int)op);
            return 1;
        }
    next_op:
        /* Cooperative single-step exit for the JIT: when the JIT-emitted
           machine code wants to drive one opcode per call, it sets
           vm->single_step before invoking and we bail out right here.
           step_yielded distinguishes "paused after one op" from
           "program completed". */
        if (vm->single_step) {
            vm->step_yielded = 1;
            return 0;
        }
    }
}

int vm_step(VM *vm) {
    if (!vm || vm->frame_count == 0) return 1;
    int saved = vm->single_step;
    vm->single_step = 1;
    vm->step_yielded = 0;
    int rc = vm_dispatch(vm, 0);
    vm->single_step = saved;
    if (rc != 0) return -1; /* error / uncaught throw */
    if (vm->step_yielded) return 0; /* one op done, more to do */
    return 1; /* program finished */
}

/* JIT-only fast variant: assumes single_step is already 1 (set once
   by the JIT prologue) so we skip the save/restore. Avoids three
   memory writes per step in the hottest path. */
int vm_jit_pending_throw(void) {
    return g_xs_pending_throw != NULL;
}

int vm_step_jit(VM *vm) {
    if (vm->frame_count == 0) return 1;
    vm->step_yielded = 0;
    vm->step_unwound = 0;
    int rc = vm_dispatch(vm, 0);
    if (rc != 0) return -1;
    /* landed in a handler: compiled code has to leave (as for an error)
       so the VM runs the handler on the frame it hands back */
    if (vm->step_unwound) return -1;
    /* If a runtime_error fired during the step, propagate the throw
       instead of returning 0 -- otherwise the JIT pops a stale null
       result and keeps executing past the fault. */
    if (g_xs_pending_throw) return -1;
    if (vm->step_yielded) return 0;
    return 1;
}

/* JIT helper for OP_NEG on a float: takes +1 ownership of v, returns
   a fresh +1 negated float on success, or NULL when v isn't a float so
   the caller knows to fall through to the slow path. The SMI path is
   still inlined in machine code (1 cycle), so this only runs when the
   tag check there missed. */
Value *vm_float_neg(Value *v) {
    if (VAL_TAG(v) != XS_FLOAT) return NULL;
    Value *r = xs_float(-v->f);
    value_decref(v);
    return r;
}

/* JIT helper for OP_INDEX_GET. Returns a fresh +1 result on hit and
   consumes the +1 references on col / idx; returns NULL on miss with
   refs untouched so the caller can run the full slow path. Covers the
   three high-frequency shapes the bytecode handler does inline:
     - array / tuple [int]   (with negative-index wrap)
     - map [str]             (skipping channel-private keys)
     - range [int]
   String indexing, range slices, and map-with-non-str-key all go to
   the slow path; their codepaths allocate or surface errors and the
   wins of inlining them are smaller. */
Value *vm_index_get_fast(Value *col, Value *idx) {
    if ((VAL_TAG(col) == XS_ARRAY || VAL_TAG(col) == XS_TUPLE) &&
        VAL_TAG(idx) == XS_INT) {
        int64_t i = VAL_INT(idx);
        int64_t n = col->arr->len;
        if (i < 0) i += n;
        if (i < 0 || i >= n) return NULL;
        Value *r = value_incref(col->arr->items[i]);
        value_decref(idx); value_decref(col);
        return r;
    }
    if (VAL_TAG(col) == XS_MAP && VAL_TAG(idx) == XS_STR) {
        /* Channels store a few private keys we hide from index_get;
           punt those to the slow path so the existing logic runs. */
        Value *cid = map_get_lit(col->map, "_chan_id");
        if (cid && VAL_TAG(cid) == XS_INT) return NULL;
        Value *v = map_get(col->map, idx->s);
        Value *r = v ? value_incref(v) : value_incref(XS_NULL_VAL);
        value_decref(idx); value_decref(col);
        return r;
    }
    if (VAL_TAG(col) == XS_RANGE && VAL_TAG(idx) == XS_INT && col->range) {
        int64_t step = col->range->step ? col->range->step : 1;
        Value *r = xs_int(col->range->start + VAL_INT(idx) * step);
        value_decref(idx); value_decref(col);
        return r;
    }
    return NULL;
}

/* JIT helper for OP_MAKE_ARRAY / OP_MAKE_TUPLE. The JIT pushes `n`
   items onto vm->sp before the call; the helper consumes them in
   insertion order, packages them into a fresh array (or tuple),
   adjusts vm->sp by -n, and returns the +1 result for the JIT to
   store into dst. `is_tuple` selects xs_tuple_new vs xs_array_new
   so one helper covers both ops. */
Value *vm_make_array_fast(VM *vm, int n, int is_tuple) {
    Value *r = is_tuple ? xs_tuple_new() : xs_array_new();
    Value **base = vm->sp - n;
    for (int i = 0; i < n; i++) {
        array_push(r->arr, base[i]);
        value_decref(base[i]);
    }
    vm->sp -= n;
    return r;
}

/* JIT helper for OP_MAKE_MAP. JIT pushed `2*npairs` items (k0, v0,
   k1, v1, ...) onto vm->sp; helper consumes them, builds the map,
   pops them off, returns +1 result. Non-string keys are ignored
   here, mirroring the interpreter's check. */
Value *vm_make_map_fast(VM *vm, int npairs) {
    Value *m = xs_map_new();
    int n = npairs * 2;
    Value **base = vm->sp - n;
    for (int i = 0; i < npairs; i++) {
        Value *k = base[i*2], *v = base[i*2 + 1];
        if (VAL_TAG(k) == XS_STR) map_set(m->map, k->s, v);
        value_decref(k); value_decref(v);
    }
    vm->sp -= n;
    return m;
}

/* JIT helper for `s == s` / `s != s`: returns the TRUE / FALSE
   singleton (incref'd) and consumes both string operands. The JIT
   tag-checks both for XS_STR before the call, so we trust both
   `s` pointers are non-NULL. `invert` is 1 for IR_NE, 0 for IR_EQ. */
Value *vm_str_eq_fast(Value *a, Value *b, int invert) {
    int eq = strcmp(a->s, b->s) == 0;
    Value *r = value_incref((eq ^ invert) ? XS_TRUE_VAL : XS_FALSE_VAL);
    value_decref(a); value_decref(b);
    return r;
}

/* JIT helper for the IR_CMP_BR fused string path: skip materialising
   a TRUE/FALSE singleton and report directly whether the branch
   should be taken. `take_when_equal` is 1 if the caller wants to
   branch on equality (kind=EQ + fall-through, or kind=NE + branch-
   if-false), 0 otherwise. The codegen pre-XORs kind/branch_if_false
   into one bit at compile time so this helper sees a single flag. */
int vm_str_eq_branch(Value *a, Value *b, int take_when_equal) {
    int eq = strcmp(a->s, b->s) == 0;
    value_decref(a); value_decref(b);
    return eq == take_when_equal;
}

/* JIT helper for OP_CONCAT: stringifies both operands, concatenates,
   returns a fresh +1 string. Both inputs are decref'd. Mirror of
   the OP_CONCAT case body in vm_dispatch with the operand pop and
   stack push factored out -- the JIT calls this directly so the
   per-instr vm_step_jit setup (limits tick, instr fetch, switch
   dispatch) is skipped on every concat. Hot on json/string-heavy
   workloads where it eats 30-40% of vm_step dispatches. */
Value *vm_concat_fast(Value *a, Value *b) {
    if (VAL_TAG(a) == XS_ARRAY && VAL_TAG(b) == XS_ARRAY) {
        Value *r = xs_array_new();
        int alen = a->arr ? a->arr->len : 0;
        int blen = b->arr ? b->arr->len : 0;
        for (int k = 0; k < alen; k++) array_push(r->arr, a->arr->items[k]);
        for (int k = 0; k < blen; k++) array_push(r->arr, b->arr->items[k]);
        value_decref(a); value_decref(b);
        return r;
    }
    Value *r = xs_str_cat(a, b);
    value_decref(a); value_decref(b);
    return r;
}

/* JIT helper for OP_ITER_GET: returns the i-th element of an
   iterable. Mirror of the case body in vm_dispatch but with the
   operand pop and stack push factored out. Same shape as
   vm_concat_fast: both operands are owned (caller transfers +1),
   return is a fresh +1.

   Covers all the iter shapes the interpreter handles (array,
   tuple, str, range, map, generator, channel) so the JIT never
   has to fall back to vm_step_jit for ITER_GET. The map-pairs
   case reads INSTR_A so we take it as an explicit arg. */
Value *vm_iter_get_fast(Value *iter, Value *idx, int want_pairs) {
    int64_t i = VAL_TAG(idx) == XS_INT ? VAL_INT(idx)
              : (VAL_TAG(idx) == XS_FLOAT ? (int64_t)idx->f : 0);
    Value *r = NULL;
    if (VAL_TAG(iter) == XS_ARRAY || VAL_TAG(iter) == XS_TUPLE) {
        r = (i >= 0 && i < iter->arr->len)
            ? value_incref(iter->arr->items[i])
            : value_incref(XS_NULL_VAL);
    } else if (VAL_TAG(iter) == XS_STR) {
        r = iter_str_char(iter->s, i);
    } else if (VAL_TAG(iter) == XS_RANGE && iter->range) {
        int64_t start = iter->range->start;
        int64_t step  = iter->range->step ? iter->range->step : 1;
        r = xs_int(start + i * step);
    } else if (VAL_TAG(iter) == XS_MAP && is_generator_val(iter)) {
        /* NULL ends the loop, as for a closed channel */
        r = iter_next_generator(iter, idx);
        if (!r) return NULL;
    } else if (VAL_TAG(iter) == XS_MAP && iter->map &&
               map_get_lit(iter->map, "_chan_id") &&
               VAL_TAG(map_get_lit(iter->map, "_chan_id")) == XS_INT) {
        /* Channel: wait for the next value like OP_ITER_GET does. Once
           it's closed and drained, NULL tells the compiled loop to leave
           through the instruction's exit offset. */
        extern Value *xs_chan_recv(Value *, struct Interp *);
        r = xs_chan_recv(iter, NULL);
        if (!r || VAL_TAG(r) == XS_NULL) {
            if (r) value_decref(r);
            value_decref(idx);
            value_decref(iter);
            return NULL;
        }
    } else if ((VAL_TAG(iter) == XS_MAP || VAL_TAG(iter) == XS_MODULE)
               && iter->map) {
        /* Generic map iteration: i-th inserted key (m->order), optionally
           as (key, value) tuple. Bucket order leaked hash layout. */
        r = value_incref(XS_NULL_VAL);
        if (i >= 0 && i < iter->map->len) {
            int j = iter->map->order[i];
            if (j >= 0 && j < iter->map->cap && iter->map->keys[j]) {
                if (want_pairs) {
                    value_decref(r);
                    r = xs_tuple_new();
                    Value *ks = xs_str(iter->map->keys[j]);
                    Value *vv = iter->map->vals[j];
                    array_push(r->arr, ks);
                    array_push(r->arr, vv ? vv : XS_NULL_VAL);
                    value_decref(ks);
                } else {
                    value_decref(r);
                    r = xs_str(iter->map->keys[j]);
                }
            }
        }
    } else {
        r = value_incref(XS_NULL_VAL);
    }
    value_decref(idx);
    value_decref(iter);
    return r;
}

/* JIT helper for OP_LOAD_GLOBAL: resolves a global name via the
   current proto's inline cache. Populates the cache on miss. Returns
   an incref'd value ready to push on the stack. */
Value *vm_load_global_ic(VM *vm, int ip_idx, uint16_t const_idx) {
    CallFrame *frame = &vm->frames[vm->frame_count - 1];
    XSProto *proto = frame->closure_val->cl->proto;
    XSChunk *chk = &proto->chunk;
    XSMap *g = frame_globals(vm, frame);
    if (ip_idx < 0 || ip_idx >= chk->len) {
        /* ip out of range -- shouldn't happen but be safe */
        const char *name = chk->consts[const_idx]->s;
        Value *v = map_get(g, name);
        return value_incref(v ? v : XS_NULL_VAL);
    }
    if (!chk->ic) {
        chk->ic = xs_calloc((size_t)chk->len, sizeof(Value *));
        if (!chk->ic_version)
            chk->ic_version = xs_calloc((size_t)chk->len, sizeof(uint64_t));
    }
    Value *cached = chk->ic[ip_idx];
    if (cached && chk->ic_version[ip_idx] == vm->global_version) {
        return value_incref(cached);
    }
    const char *name = chk->consts[const_idx]->s;
    Value *v = map_get(g, name);
    if (!v) v = XS_NULL_VAL;
    if (chk->ic[ip_idx]) value_decref(chk->ic[ip_idx]);
    chk->ic[ip_idx] = value_incref(v);
    chk->ic_version[ip_idx] = vm->global_version;
    return value_incref(v);
}

/* JIT fast path for OP_RETURN on a plain frame (no defer, no
   generator, no init_inst/spawn_task baggage, no top-level main
   transition). Pops result, tears down locals + closure, pushes
   result on caller's stack. Returns 0 on success, 1 to fall back. */
int vm_return_fast(VM *vm) {
    if (vm->frame_count == 0) return 1;
    CallFrame *frame = &vm->frames[vm->frame_count - 1];
    if (frame->defer_return_ip) return 1;
    if (frame->is_generator) return 1;
    if (frame->defer_depth > 0) return 1;
    if (frame->try_depth > 0) return 1;       /* slow path closes the trys */
    if (vm->frame_count <= 1) return 1;       /* top frame: let slow path */
    if (vm->init_inst) return 1;
    if (vm->spawn_task) return 1;
    if (vm->open_upvalues) return 1;          /* let slow path close them */
    Value *result = *--vm->sp;
    while (vm->sp > frame->base) value_decref(*--vm->sp);
    value_decref(frame->closure_val);
    vm->frame_count--;
    if (vm->sp - vm->stack >= vm->stack_cap) vm_grow_stack(vm);
    *vm->sp++ = result;
    return 0;
}

/* JIT side of OP_TAIL_CALL. The compiled frame has handed its locals
   back and pushed the callee and its args; when the callee is a plain
   closure and nothing in this frame still needs it, drop the frame and
   push the callee's in its place (returns 0), the way the VM's own
   OP_TAIL_CALL does. Otherwise leave everything as it is (returns 1):
   frame->ip is on the TAIL_CALL, so the VM runs it as a normal call. */
int vm_tail_call_jit(VM *vm, int argc) {
    if (vm->frame_count < 2 || argc > 16) return 1;
    CallFrame *frame = &vm->frames[vm->frame_count - 1];
    Value *callee = vm->sp[-argc - 1];
    if (VAL_TAG(callee) != XS_CLOSURE) return 1;
    XSProto *proto = callee->cl->proto;
    if (proto->arity != argc || proto->is_variadic || proto->is_generator) return 1;
    if (!frame->closure_val || frame->is_generator || frame->yield_arr ||
        frame->owns_init_inst || vm->init_inst || frame->defer_depth ||
        frame->try_depth || frame->defer_return_ip) return 1;
    Value *moved[17];
    Value **from = vm->sp - argc - 1;
    for (int k = 0; k <= argc; k++) moved[k] = from[k];
    vm->sp = from;
    upvalue_close_all(&vm->open_upvalues, frame->base);
    while (vm->sp > frame->base) value_decref(*--vm->sp);
    value_decref(frame->closure_val);
    for (int k = 1; k <= argc; k++) *vm->sp++ = moved[k];
    frame->closure_val     = moved[0];
    frame->ip              = proto->chunk.code;
    frame->base            = vm->sp - argc;
    frame->try_depth       = 0;
    frame->defer_depth     = 0;
    frame->defer_return_ip = NULL;
    frame->is_generator    = 0;
    frame->yield_arr       = NULL;
    frame->yield_index     = 0;
    frame->owns_init_inst  = 0;
    for (int i = 0; i < proto->nlocals - argc; i++) {
        if (vm->sp - vm->stack >= vm->stack_cap) vm_grow_stack(vm);
        *vm->sp++ = value_incref(XS_NULL_VAL);
    }
    vm_stack_headroom(vm);
    return 0;
}

/* JIT fast path for OP_CALL on a plain closure (no overload, no
   native, no map/struct constructor, no variadic, no generator,
   exact-arity). Returns 0 on success (frame pushed, ip advanced past
   the CALL instruction), 1 to tell the JIT "not eligible, run the
   slow path". On error returns 1 too -- vm_dispatch will be the one
   to surface it on the next step. */
int vm_call_closure_fast(VM *vm, int argc) {
    Value *callee = vm->sp[-argc - 1];
    /* Native fast path: most builtins are just a C function. The slow
       OP_CALL arm does exactly this; doing it here saves the
       vm_step_jit dispatch tax (~50ns) on every native call from JIT'd
       code. If the native queues a throw, we return 1 so vm_step_jit's
       vm_dispatch top-of-loop unwinds; the args+result we just touched
       are still on the stack but unwind clears them. */
    if (VAL_TAG(callee) == XS_NATIVE) {
        Value **args = vm->sp - argc;
        Value *result = callee->native(NULL, args, argc);
        for (int i = 0; i < argc; i++) value_decref(*--vm->sp);
        value_decref(*--vm->sp); /* callee */
        if (vm->sp - vm->stack >= vm->stack_cap) vm_grow_stack(vm);
        *vm->sp++ = result ? result : value_incref(XS_NULL_VAL);
        if (g_xs_pending_throw) return 1;
        vm->frames[vm->frame_count - 1].ip += 1; /* past OP_CALL */
        return 0;
    }
    if (VAL_TAG(callee) != XS_CLOSURE) return 1;
    XSClosure *cl = callee->cl;
    XSProto *proto = cl->proto;
    if (proto->arity < 0) return 1;          /* signed-encoded variadic */
    if (proto->is_variadic) return 1;
    if (proto->is_generator) return 1;
    if (proto->arity != argc) return 1;       /* requires exact arity */
    if (vm->frame_count >= 2048) return 1;    /* let slow path do StackOverflow */
    if (vm->frame_count >= vm->frames_cap) vm_grow_frames(vm);
    /* Shift the callee out from under the args (matches OP_CALL). */
    Value *saved = callee;
    value_incref(saved);
    for (int i = -argc - 1; i < -1; i++) vm->sp[i] = vm->sp[i + 1];
    vm->sp--;
    value_decref(saved);
    CallFrame *frame = &vm->frames[vm->frame_count++];
    frame->closure_val      = value_incref(saved);
    frame->ip               = proto->chunk.code;
    frame->base             = vm->sp - argc;
    frame->try_depth        = 0;
    frame->defer_depth      = 0;
    frame->defer_return_ip  = NULL;
    frame->args_given       = ~0ULL;
    frame->is_generator     = 0;
    frame->yield_arr        = NULL;
    frame->yield_index      = 0;
    value_decref(saved);
    /* Fill rest of locals with null. */
    for (int i = 0; i < proto->nlocals - argc; i++) {
        if (vm->sp - vm->stack >= vm->stack_cap) vm_grow_stack(vm);
        *vm->sp++ = value_incref(XS_NULL_VAL);
    }
    vm_stack_headroom(vm);
    /* Advance the CALLER's ip past the OP_CALL: when this fast path
       returns to the JIT, the JIT's loop_top sees the new top frame
       and runs from its first instruction. The caller frame's ip is
       restored when OP_RETURN pops back. We do NOT touch caller ip
       here -- vm_dispatch's OP_CALL doesn't either; the *frame->ip++
       at the top of the dispatch loop already moved past it before
       the case ran. We mirror that: bump the caller's ip by 4. */
    if (vm->frame_count >= 2) {
        vm->frames[vm->frame_count - 2].ip += 1;
    }
    /* Intentionally NOT dispatching proto->jit_entry here. Doing so
     * caused tier-1 to route into partially-tested tier-2 code paths
     * for inner protos (the match-compiler / deep-pattern tests pull
     * in IR shapes the tier-2 codegen doesn't yet handle cleanly).
     * The tier-2 inner-frame dispatcher (tier2_run_until) still picks
     * up proto->jit_entry when the enclosing caller is itself a
     * tier-2 frame, so recursive self-calls inside a compiled proto
     * still land on native code. */
    return 0;
}

/* JIT fast path for OP_METHOD_CALL. Two routes:

   1. Array / string workhorse methods (.push, .len, .size, .pop) get
      a tag-checked inline implementation. These dominate in real code
      (every push or len in a tight loop) and aren't covered by the IC
      because the interpreter dispatches them through hardcoded type
      switches rather than caching a resolved Value*.

   2. Map / module receivers with a previously-resolved XS_NATIVE go
      through the inline cache, mirroring the interp's hot path.

   Everything else returns 1 so vm_step_jit's full OP_METHOD_CALL
   handles it (closures, signals, channels, generic map methods,
   tuples writing to themselves, etc.). */
int vm_method_call_fast(VM *vm, int argc) {
    if (vm->frame_count == 0) return 1;
    CallFrame *frame = &vm->frames[vm->frame_count - 1];
    Instruction instr = *frame->ip;
    if (INSTR_OPCODE(instr) != OP_METHOD_CALL) return 1;
    XSProto *proto = frame->closure_val->cl->proto;
    Value *name_const = proto->chunk.consts[INSTR_Bx(instr)];
    if (!name_const || VAL_TAG(name_const) != XS_STR) return 1;
    const char *name = name_const->s;
    Value *obj = vm->sp[-argc - 1];
    Value **args = vm->sp - argc;

    /* ---- Array .push / .len / .size / .pop / .concat ---- */
    if (VAL_TAG(obj) == XS_ARRAY) {
        Value *r = NULL;
        if ((name[0] == 'p' && name[1] == 'u' &&
             strcmp(name, "push") == 0) ||
            (name[0] == 'a' && strcmp(name, "append") == 0)) {
            for (int j = 0; j < argc; j++)
                array_push(obj->arr, args[j]);
            r = value_incref(XS_NULL_VAL);
        } else if (argc == 0 && name[0] == 'l' && strcmp(name, "len") == 0) {
            r = xs_int(obj->arr->len);
        } else if (argc == 0 && name[0] == 's' && strcmp(name, "size") == 0) {
            r = xs_int(obj->arr->len);
        } else if (argc == 0 && name[0] == 'p' && name[1] == 'o' &&
                   strcmp(name, "pop") == 0) {
            if (obj->arr->len > 0) {
                r = value_incref(obj->arr->items[obj->arr->len - 1]);
                value_decref(obj->arr->items[--obj->arr->len]);
            } else {
                r = value_incref(XS_NULL_VAL);
            }
        } else if (name[0] == 'c' && strcmp(name, "concat") == 0 &&
                   argc >= 1) {
            /* Build a new array combining receiver + each array arg.
               Non-array args get dropped, mirroring the slow-path. */
            Value *out = xs_array_new();
            for (int j = 0; j < obj->arr->len; j++)
                array_push(out->arr, obj->arr->items[j]);
            for (int a2 = 0; a2 < argc; a2++) {
                /* match the slow path: only XS_ARRAY contributes;
                   tuple args go through the slow path's null-fallback. */
                if (VAL_TAG(args[a2]) == XS_ARRAY) {
                    for (int j = 0; j < args[a2]->arr->len; j++)
                        array_push(out->arr, args[a2]->arr->items[j]);
                }
            }
            r = out;
        }
        if (!r) return 1;
        for (int j = 0; j < argc; j++) value_decref(*--vm->sp);
        value_decref(*--vm->sp); /* receiver */
        if (vm->sp - vm->stack >= vm->stack_cap) vm_grow_stack(vm);
        *vm->sp++ = r;
        if (g_xs_pending_throw) return 1;
        frame->ip += 1;
        return 0;
    }

    /* ---- String workhorse methods (no-arg transforms) ---- */
    if (VAL_TAG(obj) == XS_STR && argc == 0) {
        const char *s = obj->s;
        int slen = (int)strlen(s);
        Value *r = NULL;
        if (strcmp(name, "len") == 0 || strcmp(name, "size") == 0 ||
            strcmp(name, "length") == 0) {
            r = xs_int((int64_t)utf8_strlen(s, slen));
        } else if (strcmp(name, "upper") == 0 ||
                   strcmp(name, "to_upper") == 0) {
            int olen = 0;
            char *u = utf8_str_upper(s, slen, &olen);
            r = xs_str(u);
            free(u);
        } else if (strcmp(name, "lower") == 0 ||
                   strcmp(name, "to_lower") == 0) {
            int olen = 0;
            char *u = utf8_str_lower(s, slen, &olen);
            r = xs_str(u);
            free(u);
        } else if (strcmp(name, "trim") == 0) {
            int b = 0, e = slen;
            while (b < e && (s[b] == ' ' || s[b] == '\t' ||
                             s[b] == '\n' || s[b] == '\r')) b++;
            while (e > b && (s[e-1] == ' ' || s[e-1] == '\t' ||
                             s[e-1] == '\n' || s[e-1] == '\r')) e--;
            char *buf = xs_malloc((size_t)(e - b) + 1);
            memcpy(buf, s + b, (size_t)(e - b));
            buf[e - b] = 0;
            r = xs_str(buf);
            free(buf);
        } else if (strcmp(name, "byte_len") == 0) {
            r = xs_int(slen);
        }
        if (r) {
            value_decref(*--vm->sp); /* receiver */
            if (vm->sp - vm->stack >= vm->stack_cap) vm_grow_stack(vm);
            *vm->sp++ = r;
            frame->ip += 1;
            return 0;
        }
    }

    /* ---- Map / module IC route ---- */
    if (VAL_TAG(obj) != XS_MAP && VAL_TAG(obj) != XS_MODULE) return 1;
    if (obj->map->proto) return 1;   /* instances aren't cached */
    /* The slow-path OP_METHOD_CALL keys its IC slot off the IP that
       has already been advanced past this opcode (the dispatch loop
       does `*frame->ip++`). We're called BEFORE that bump, so add 1
       here to land on the same site_id; otherwise every IC lookup
       misses and the fast path is no better than the slow path. */
    int site_id = ic_site_id(
        (int)((uintptr_t)proto ^
              (uintptr_t)(frame->ip + 1 - proto->chunk.code)));
    int64_t type_tag = (int64_t)(intptr_t)obj->map;
    /* match the slow-path keying: fold __type into the tag so two
       distinct types whose instance maps land in the same heap slot
       don't share a cache slot. */
    Value *tn = map_get_lit(obj->map, "__type");
    if (tn && VAL_TAG(tn) == XS_STR && tn->s) {
        uint64_t h = 1469598103934665603ULL;
        for (const char *p = tn->s; *p; p++) {
            h ^= (uint8_t)*p; h *= 1099511628211ULL;
        }
        type_tag ^= (int64_t)h;
    }
    uint8_t is_module = 0, needs_self = 0;
    Value *fn = ic_lookup_ex(site_id, type_tag, name,
                             &is_module, &needs_self);
    if (!fn || VAL_TAG(fn) != XS_NATIVE) return 1;
    Value *r;
    if (is_module) {
        r = fn->native(NULL, args, argc);
    } else {
        Value *nargs[17];
        nargs[0] = obj;
        int total = 1 + argc;
        if (total > 17) total = 17;
        for (int j = 0; j < argc && j < 16; j++) nargs[j + 1] = args[j];
        r = fn->native(NULL, nargs, total);
    }
    for (int j = 0; j < argc; j++) value_decref(*--vm->sp);
    value_decref(*--vm->sp); /* receiver */
    if (vm->sp - vm->stack >= vm->stack_cap) vm_grow_stack(vm);
    *vm->sp++ = r ? r : value_incref(XS_NULL_VAL);
    if (g_xs_pending_throw) return 1;
    frame->ip += 1;
    return 0;
}

int vm_run_with(VM *vm, XSProto *proto, int (*entry)(VM *)) {
    if (!vm || !proto || !entry) return 1;
    vm_opcounts_init();
    g_vm_for_invoke = vm;
    g_plugin_vm = vm;
    XSClosure *top_cl = xs_malloc(sizeof *top_cl);
    top_cl->proto    = proto; proto->refcount++;
    top_cl->upvalues = NULL;
    top_cl->refcount = 1;
    top_cl->globals  = vm->globals;
    Value *top_val = xs_malloc(sizeof *top_val);
    top_val->tag = XS_CLOSURE;
    top_val->refcount = 1;
    top_val->cl       = top_cl;

    if (vm->frame_count >= vm->frames_cap) vm_grow_frames(vm);
    CallFrame *frame   = &vm->frames[vm->frame_count++];
    frame->closure_val = top_val;
    frame->ip          = proto->chunk.code;
    frame->base        = vm->sp;
    frame->try_depth   = 0;
    frame->args_given  = ~0ULL;
    for (int i = 0; i < proto->nlocals; i++) PUSH(xs_null());

    return entry(vm);
}
