#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "core/xs_compat.h"
#include "runtime/interp.h"
#include "runtime/builtins.h"
#include "core/xs_utils.h"
#include "runtime/error.h"
#include "core/xs_bigint.h"
#ifdef XSC_ENABLE_VM
#include "vm/bytecode.h"
#endif
#include "core/utf8.h"
#include "tls/xs_tls.h"
#include "core/gc.h"
#include "core/msgpack.h"
#include "runtime/async.h"
#include "runtime/concurrent.h"
#include "runtime/triggers.h"
#if !defined(__wasi__) && !defined(XS_NO_BEARSSL)
#include "bearssl_hash.h"
#include "bearssl_hmac.h"
#include "bearssl_kdf.h"
#include "bearssl_block.h"
#include "bearssl_aead.h"
#endif
#include <strings.h>
/* custom NFA engine uses 'nsub', POSIX uses 're_nsub' */
#ifndef re_nsub
#define re_nsub nsub
#endif


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <ctype.h>

int    g_xs_argc = 0;
char **g_xs_argv = NULL;
int    g_xs_user_argc = 0;
char **g_xs_user_argv = NULL;

void xs_set_argv(int argc, char **argv) {
    g_xs_argc = argc;
    g_xs_argv = argv;
    g_xs_user_argc = 0;
    g_xs_user_argv = argv + argc;
}

void xs_set_user_args(int argc, char **argv) {
    g_xs_user_argc = argc;
    g_xs_user_argv = argv;
}
#if !defined(_WIN32) && !defined(__wasi__)
#  include <unistd.h>
#  include <sys/select.h>
#  include <sys/time.h>
#  include <sys/stat.h>
#  include <dirent.h>
#  include <glob.h>
#  include <fcntl.h>
#  if defined(__linux__)
#    include <sys/inotify.h>
#  endif
#  if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || \
      defined(__OpenBSD__) || defined(__DragonFly__)
#    include <sys/event.h>
#  endif
#  include <sys/wait.h>
#  include <signal.h>
#  include <netinet/tcp.h>
#elif defined(_WIN32) && !defined(__wasi__)
#  include <windows.h>
#elif !defined(_WIN32)
#  include <sys/stat.h>
#  include <errno.h>
#endif
/* always use the custom NFA regex engine for consistent cross-platform behavior */
#include "core/xs_regex.h"
#include <errno.h>

#ifndef M_PI
#define M_PI   3.14159265358979323846
#endif
#ifndef M_E
#define M_E    2.71828182845904523536
#endif
#ifndef M_TAU
#define M_TAU  6.28318530717958647692
#endif

char *inst_to_str_export(Interp *interp, Value *v, int repr_mode);

static char *inst_to_str(Interp *interp, Value *v, int repr_mode) {
    /* The vm stores class instances as XS_MAP {__type: "Foo", ...} so
       __str__ / __repr__ / to_string have to be looked up on the map.
       Without this, vm-mode println(some_instance) skipped over
       user-defined __str__ and printed the raw map repr. */
    if (v && VAL_TAG(v) == XS_MAP && v->map &&
        map_get(v->map, "__type")) {
        const char *mname = repr_mode ? "__repr__" : "__str__";
        Value *fn = map_get(v->map, mname);
        if (!fn && !repr_mode) fn = map_get(v->map, "to_string");
        if (fn && (VAL_TAG(fn) == XS_FUNC || VAL_TAG(fn) == XS_CLOSURE ||
                   VAL_TAG(fn) == XS_NATIVE)) {
            Value *call_args[1] = { v };
            Value *result = call_value(interp, fn, call_args, 1, mname);
            if (result && VAL_TAG(result) == XS_STR) {
                char *s = xs_strdup(result->s);
                value_decref(result);
                return s;
            }
            if (result) value_decref(result);
        }
    }
    if (VAL_TAG(v) == XS_INST && v->inst) {
        const char *mname = repr_mode ? "__repr__" : "__str__";
        Value *fn = inst_method(v->inst, mname);
        if (!fn && v->inst->class_ && v->inst->class_->methods)
            fn = map_get(v->inst->class_->methods, mname);
        if (!fn && !repr_mode) {
            fn = inst_method(v->inst, "to_string");
            if (!fn && v->inst->class_ && v->inst->class_->methods)
                fn = map_get(v->inst->class_->methods, "to_string");
        }
        if (fn && (VAL_TAG(fn) == XS_FUNC || VAL_TAG(fn) == XS_NATIVE)) {
            int has_self = 0;
            if (VAL_TAG(fn) == XS_FUNC && fn->fn->nparams > 0) {
                Node *p0 = fn->fn->params[0];
                if (VAL_TAG(p0) == NODE_PAT_IDENT && strcmp(p0->pat_ident.name, "self") == 0)
                    has_self = 1;
            }
            if (VAL_TAG(fn) == XS_NATIVE) has_self = 1;
            Value *result;
            if (has_self) {
                Value *call_args[1] = { v };
                result = call_value(interp, fn, call_args, 1, mname);
            } else {
                result = call_value(interp, fn, NULL, 0, mname);
            }
            if (result && VAL_TAG(result) == XS_STR) {
                char *s = xs_strdup(result->s);
                value_decref(result);
                return s;
            }
            if (result) {
                char *s = value_str(result);
                value_decref(result);
                return s;
            }
        }
    }
    return repr_mode ? value_repr(v) : value_str(v);
}

char *inst_to_str_export(Interp *interp, Value *v, int repr_mode) {
    return inst_to_str(interp, v, repr_mode);
}

static Value *builtin_print_impl(Interp *i, Value **args, int argc, int with_newline) {
    for (int j = 0; j < argc; j++) {
        if (j) printf(" ");
        char *s = inst_to_str(i, args[j], 0);
        printf("%s", s);
        free(s);
    }
    if (with_newline) printf("\n");
    return value_incref(XS_NULL_VAL);
}

static Value *builtin_print(Interp *i, Value **args, int argc) {
    return builtin_print_impl(i, args, argc, 0);
}

static Value *builtin_println(Interp *i, Value **args, int argc) {
    return builtin_print_impl(i, args, argc, 1);
}

static Value *builtin_print_no_nl(Interp *i, Value **args, int argc) {
    (void)i;
    for (int j = 0; j < argc; j++) {
        if (j) printf(" ");
        char *s = value_str(args[j]);
        printf("%s", s);
        free(s);
    }
    fflush(stdout);
    return value_incref(XS_NULL_VAL);
}

static Value *builtin_eprint_impl(Interp *i, Value **args, int argc, int with_newline) {
    (void)i;
    for (int j = 0; j < argc; j++) {
        if (j) fprintf(stderr," ");
        char *s = value_str(args[j]);
        fprintf(stderr,"%s",s); free(s);
    }
    if (with_newline) fprintf(stderr,"\n");
    return value_incref(XS_NULL_VAL);
}

static Value *builtin_eprint(Interp *i, Value **args, int argc) {
    return builtin_eprint_impl(i, args, argc, 0);
}

static Value *builtin_eprintln(Interp *i, Value **args, int argc) {
    return builtin_eprint_impl(i, args, argc, 1);
}

/* type predicates */
Value *builtin_type(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc < 1) return xs_str("null");
    switch (VAL_TAG(args[0])) {
    case XS_NULL:   return xs_str("null");
    case XS_BOOL:   return xs_str("bool");
    case XS_INT:    return xs_str("int");
    case XS_BIGINT: return xs_str("int");
    case XS_FLOAT:  return xs_str("float");
    case XS_DURATION: return xs_str("duration");
    case XS_STR:    return xs_str("str");
    case XS_CHAR:   return xs_str("char");
    case XS_ARRAY:  return xs_str("array");
    case XS_TUPLE:  return xs_str("tuple");
    case XS_MAP: {
        /* The VM stores struct/class instances as XS_MAP tagged with
           __type so the constructor can be a map literal. Return the
           tagged type name so `type(Foo())` is "Foo" on every backend
           rather than "map" under --vm and "Foo" under --interp. */
        Value *tn = args[0]->map ? map_get(args[0]->map, "__type") : NULL;
        if (tn && VAL_TAG(tn) == XS_STR && tn->s && tn->s[0])
            return xs_str(tn->s);
        /* the tree-walker's channels are maps with an id */
        Value *cid = args[0]->map ? map_get(args[0]->map, "_chan_id") : NULL;
        if (cid && VAL_TAG(cid) == XS_INT) return xs_str("channel");
        return xs_str("map");
    }
    case XS_FUNC:   return xs_str("fn");
    case XS_NATIVE: return xs_str("fn");
    case XS_CLOSURE: return xs_str("fn");
    /* Named `fn h(){}` under --interp wraps the function in an
       XS_OVERLOAD set of size 1 (so adding a second arity later is
       transparent). The wrapper is still callable like a fn -- report
       the same name so backend choice doesn't change type() output. */
    case XS_OVERLOAD: return xs_str("fn");
    case XS_STRUCT_VAL: return xs_str(args[0]->st->type_name ? args[0]->st->type_name : "struct");
    case XS_ENUM_VAL:   return xs_str(args[0]->en->type_name ? args[0]->en->type_name : "enum");
    case XS_CLASS_VAL:  return xs_str(args[0]->cls->name ? args[0]->cls->name : "class");
    case XS_INST:       return xs_str(args[0]->inst->class_->name ? args[0]->inst->class_->name : "object");
    case XS_RANGE:  return xs_str("range");
    case XS_SIGNAL: return xs_str("signal");
    case XS_ACTOR:  return xs_str("actor");
    case XS_REGEX:  return xs_str("re");
    case XS_MODULE: return xs_str("module");
    default:        return xs_str("unknown");
    }
}

static Value *builtin_typeof(Interp *i, Value **args, int argc) {
    return builtin_type(i, args, argc);
}

/* type_of returns Python-compat capitalized type names */
Value *builtin_type_of(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc < 1) return xs_str("Null");
    switch (VAL_TAG(args[0])) {
    case XS_NULL:   return xs_str("Null");
    case XS_BOOL:   return xs_str("Bool");
    case XS_INT:    return xs_str("Int");
    case XS_BIGINT: return xs_str("Int");
    case XS_FLOAT:  return xs_str("Float");
    case XS_DURATION: return xs_str("Duration");
    case XS_STR:    return xs_str("Str");
    case XS_CHAR:   return xs_str("Char");
    case XS_ARRAY:  return xs_str("Array");
    case XS_TUPLE:  return xs_str("Tuple");
    case XS_MAP:    return xs_str("Map");
    case XS_MODULE: return xs_str("Map");
    case XS_FUNC:   return xs_str("Fn");
    case XS_NATIVE: return xs_str("Fn");
    case XS_STRUCT_VAL: return xs_str(args[0]->st->type_name ? args[0]->st->type_name : "Struct");
    case XS_ENUM_VAL:   return xs_str(args[0]->en->type_name ? args[0]->en->type_name : "Enum");
    case XS_CLASS_VAL:  return xs_str(args[0]->cls->name ? args[0]->cls->name : "Class");
    case XS_INST:       return xs_str(args[0]->inst->class_->name ? args[0]->inst->class_->name : "Object");
    case XS_RANGE:  return xs_str("Range");
    case XS_SIGNAL: return xs_str("Signal");
    case XS_ACTOR:  return xs_str("Actor");
    case XS_REGEX:  return xs_str("Re");
    default:        return xs_str("Unknown");
    }
}

static inline Value *tag_check(Value **args, int argc, ValueTag tag) {
    return xs_bool(argc > 0 && VAL_TAG(args[0]) == tag);
}

static inline Value *tag_check2(Value **args, int argc, ValueTag t1, ValueTag t2) {
    return xs_bool(argc > 0 && (VAL_TAG(args[0]) == t1 || VAL_TAG(args[0]) == t2));
}

static Value *builtin_is_null(Interp *i, Value **a, int n)  { (void)i; return n < 1 ? xs_bool(1) : tag_check(a,n,XS_NULL); }
static Value *builtin_is_int(Interp *i, Value **a, int n)   { (void)i; return xs_bool(n >= 1 && (VAL_TAG(a[0]) == XS_INT || VAL_TAG(a[0]) == XS_BIGINT)); }
static Value *builtin_is_float(Interp *i, Value **a, int n) { (void)i; return tag_check(a, n, XS_FLOAT); }
static Value *builtin_is_str(Interp *i, Value **a, int n)   { (void)i; return tag_check(a, n, XS_STR); }
static Value *builtin_is_bool(Interp *i, Value **a, int n)  { (void)i; return tag_check(a, n, XS_BOOL); }
static Value *builtin_is_array(Interp *i, Value **a, int n) { (void)i; return tag_check(a, n, XS_ARRAY); }
static Value *builtin_is_fn(Interp *i, Value **a, int n)    { (void)i; return tag_check2(a, n, XS_FUNC, XS_NATIVE); }

int rt_is_pure(Value *v) {
    if (!v) return 0;
    if (xs_is_smi(v)) return 0;
    switch (VAL_TAG(v)) {
    case XS_FUNC:
        return v->fn ? v->fn->is_pure : 0;
#ifdef XSC_ENABLE_VM
    case XS_CLOSURE:
        return v->cl && v->cl->proto ? v->cl->proto->is_pure : 0;
#endif
    case XS_OVERLOAD:
        if (v->overload) {
            for (int i = 0; i < v->overload->len; i++)
                if (!rt_is_pure(v->overload->items[i])) return 0;
            return v->overload->len > 0;
        }
        return 0;
    case XS_MAP:
        /* Decorator wrappers stash the underlying callable in
           _wrap_fn. Unwrap so a stack of pure wrappers reads as
           pure (the wrappers themselves don't introduce side
           effects beyond what they delegate to). */
        if (v->map) {
            Value *kv = map_get(v->map, "_wrap_kind");
            Value *fn = map_get(v->map, "_wrap_fn");
            if (kv && VAL_TAG(kv) == XS_STR && fn) {
                /* @trace and @timed log to stderr; treat them as
                   side-effect carriers regardless of inner. */
                const char *k = kv->s;
                if (k && (strcmp(k, "trace") == 0 || strcmp(k, "timed") == 0))
                    return 0;
                return rt_is_pure(fn);
            }
        }
        return 0;
    default:
        return 0;
    }
}

static Value *builtin_is_pure_q(Interp *i, Value **a, int n) {
    (void)i;
    if (n < 1) return xs_bool(0);
    return xs_bool(rt_is_pure(a[0]));
}

/* conversions */
static Value *builtin_int(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc<1) return xs_int(0);
    Value *v=args[0];
    if (VAL_TAG(v)==XS_INT) return value_incref(v);
    if (VAL_TAG(v)==XS_BIGINT) {
        if (bigint_fits_i64(v->bigint)) return xs_int(bigint_to_i64(v->bigint));
        return value_incref(v);
    }
    if (VAL_TAG(v)==XS_BOOL) return xs_int(VAL_INT(v) ? 1 : 0);
    if (VAL_TAG(v)==XS_FLOAT) {
        if (isnan(v->f) || isinf(v->f)) {
            xs_runtime_error(span_zero(), "TypeError", NULL,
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
            xs_runtime_error(span_zero(), "ValueError", NULL, "int(): empty string");
            break;
        case 2:
            xs_runtime_error(span_zero(), "ValueError", NULL,
                             "int(): invalid literal: '%s'", v->s);
            break;
        default:
            xs_runtime_error(span_zero(), "ValueError", NULL,
                             "int(): trailing characters in '%s'", v->s);
        }
        return value_incref(XS_NULL_VAL);
    }
    xs_runtime_error(span_zero(), "TypeError", NULL,
                     "int(): cannot convert from this type");
    return value_incref(XS_NULL_VAL);
}

static Value *builtin_float(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc<1) return xs_float(0.0);
    Value *v=args[0];
    if (VAL_TAG(v)==XS_FLOAT) return value_incref(v);
    if (VAL_TAG(v)==XS_INT) return xs_float((double)VAL_INT(v));
    if (VAL_TAG(v)==XS_BIGINT) return xs_float(bigint_to_double(v->bigint));
    if (VAL_TAG(v)==XS_BOOL) return xs_float(VAL_INT(v) ? 1.0 : 0.0);
    if (VAL_TAG(v)==XS_STR) {
        const char *s=v->s;
        while (*s==' '||*s=='\t') s++;
        if (!*s) {
            xs_runtime_error(span_zero(), "ValueError", NULL,
                             "float(): empty string");
            return value_incref(XS_NULL_VAL);
        }
        char *end=NULL;
        double d=strtod(s, &end);
        if (end==s) {
            xs_runtime_error(span_zero(), "ValueError", NULL,
                             "float(): invalid literal: '%s'", v->s);
            return value_incref(XS_NULL_VAL);
        }
        while (end && (*end==' '||*end=='\t')) end++;
        if (end && *end) {
            xs_runtime_error(span_zero(), "ValueError", NULL,
                             "float(): trailing characters in '%s'", v->s);
            return value_incref(XS_NULL_VAL);
        }
        return xs_float(d);
    }
    xs_runtime_error(span_zero(), "TypeError", NULL,
                     "float(): cannot convert from this type");
    return value_incref(XS_NULL_VAL);
}

static Value *builtin_str(Interp *i, Value **args, int argc) {
    if (argc<1) return xs_str("");
    char *s = inst_to_str(i, args[0], 0);
    Value *v = xs_str(s); free(s); return v;
}

static Value *builtin_bool(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc<1) return value_incref(XS_FALSE_VAL);
    return value_truthy(args[0])?value_incref(XS_TRUE_VAL):value_incref(XS_FALSE_VAL);
}

Value *builtin_chr(Interp *i, Value **args, int argc);
/* char(n) is chr(n); char(s) the first character of s */
Value *builtin_char(Interp *i, Value **args, int argc) {
    if (argc >= 1 && (VAL_TAG(args[0]) == XS_STR || VAL_TAG(args[0]) == XS_CHAR) && args[0]->s[0]) {
        const char *s = args[0]->s, *at = s;
        utf8_next(&s, s + strlen(s));
        return xs_str_n(at, (int)(s - at));
    }
    return builtin_chr(i, args, argc);
}

static Value *builtin_repr(Interp *i, Value **args, int argc) {
    if (argc<1) return xs_str("null");
    char *s = inst_to_str(i, args[0], 1);
    Value *v = xs_str(s); free(s); return v;
}

/* Helper for spread calls: __xs_call_with_array(fn, [a, b, c]) calls
   fn with the array's elements as positional arguments. The VM
   lowering for `f(...arr)` emits this so the static argc immediate on
   OP_CALL stays correct -- the array is built (with all spreads
   inline-expanded) and unpacked by the helper. */
static Value *builtin_xs_call_with_array(Interp *interp, Value **args, int argc) {
    if (argc < 1 || !args[0]) return value_incref(XS_NULL_VAL);
    Value *callee = args[0];
    Value *arr = (argc >= 2) ? args[1] : NULL;
    int n = (arr && (VAL_TAG(arr) == XS_ARRAY || VAL_TAG(arr) == XS_TUPLE) &&
             arr->arr) ? arr->arr->len : 0;
    Value **pargs = n ? xs_malloc(sizeof(Value*) * n) : NULL;
    for (int j = 0; j < n; j++) pargs[j] = arr->arr->items[j];
    Value *r = call_value(interp, callee, pargs, n, "apply");
    free(pargs);
    return r ? r : value_incref(XS_NULL_VAL);
}

/* Apply an f-string format spec like "%.2f" / ">5" / "x" / "b" / "%".
 * Mirrors the Python mini-language: alignment + width + precision +
 * type. Unknown specs leave the value as-is (default str). */
Value *builtin_xs_fmt_export(Interp *i, Value **args, int argc);
static Value *builtin_xs_fmt(Interp *i, Value **args, int argc) {
    if (argc < 1) return xs_str("");
    Value *v = args[0];
    const char *spec = (argc >= 2 && VAL_TAG(args[1]) == XS_STR) ? args[1]->s : "";
    int slen = (int)strlen(spec);

    char align = 0;
    char fill = ' ';
    char sign = 0;       /* '+', '-', ' ', or 0 */
    int alt_form = 0;    /* '#' alternate form (0b/0o/0x prefixes) */
    int zero_pad = 0;    /* leading '0' before width: sign-aware zero fill */
    int width = 0;
    int precision = -1;
    char type = 0;
    int has_pct = 0;
    int comma = 0;

    int sp = 0;
    if (slen >= 2 && (spec[1] == '<' || spec[1] == '>' || spec[1] == '^')) {
        fill = spec[0];
        align = spec[1];
        sp = 2;
    } else if (slen >= 1 && (spec[0] == '<' || spec[0] == '>' || spec[0] == '^')) {
        align = spec[0];
        sp = 1;
    }
    if (sp < slen && (spec[sp] == '+' || spec[sp] == '-' || spec[sp] == ' ')) {
        sign = spec[sp]; sp++;
    }
    if (sp < slen && spec[sp] == '#') { alt_form = 1; sp++; }
    if (sp < slen && spec[sp] == '0' && !align) {
        zero_pad = 1; fill = '0'; align = '>'; sp++;
    }
    while (sp < slen && spec[sp] >= '0' && spec[sp] <= '9') {
        width = width * 10 + (spec[sp] - '0'); sp++;
    }
    if (sp < slen && spec[sp] == ',') { comma = 1; sp++; }
    if (sp < slen && spec[sp] == '.') {
        sp++;
        precision = 0;
        while (sp < slen && spec[sp] >= '0' && spec[sp] <= '9') {
            precision = precision * 10 + (spec[sp] - '0'); sp++;
        }
    }
    if (sp < slen) {
        if (spec[sp] == '%') { has_pct = 1; type = 'f'; if (precision < 0) precision = 2; }
        else type = spec[sp];
    }

    char buf[256];
    char *body = NULL;
    int radix_big = 0;
    if ((type == 'x' || type == 'X' || type == 'b' || type == 'o') && VAL_TAG(v) == XS_FLOAT &&
        (v->f != v->f || v->f >= 9223372036854775808.0 || v->f < -9223372036854775808.0)) {
        /* past an int64 (or not a number at all): the whole value, signed */
        if (v->f != v->f || isinf(v->f)) {
            body = xs_strdup(v->f != v->f ? "nan" : v->f < 0 ? "-inf" : "inf");
        } else {
            Value *bv = xs_int_from_double(v->f);
            body = bigint_to_str(bv->bigint, type == 'b' ? 2 : type == 'o' ? 8 : 16);
            value_decref(bv);
        }
        radix_big = 1;
    } else if ((type == 'x' || type == 'X' || type == 'b' || type == 'o') && VAL_TAG(v) == XS_BIGINT) {
        body = bigint_to_str(v->bigint, type == 'b' ? 2 : type == 'o' ? 8 : 16);
        radix_big = 1;
    }
    if (radix_big) {
        if (type == 'X') for (char *q = body; *q; q++) *q = (char)toupper((unsigned char)*q);
        if (alt_form && body[0] != 'n' && body[0] != 'i' && !(body[0] == '-' && body[1] == 'i')) {
            const char *prefix = type == 'x' ? "0x" : type == 'X' ? "0X" : type == 'o' ? "0o" : "0b";
            int neg = (body[0] == '-');
            int bl = (int)strlen(body);
            char *nb = xs_malloc(bl + 3);
            int wi = 0;
            if (neg) nb[wi++] = '-';
            nb[wi++] = prefix[0]; nb[wi++] = prefix[1];
            memcpy(nb + wi, body + neg, (size_t)(bl - neg));
            nb[wi + bl - neg] = '\0';
            free(body); body = nb;
        }
    } else if (type == 'x' || type == 'X' || type == 'b' || type == 'o') {
        int64_t iv = (VAL_TAG(v) == XS_INT) ? VAL_INT(v)
                    : (VAL_TAG(v) == XS_FLOAT) ? (int64_t)v->f : 0;
        if (type == 'x') snprintf(buf, sizeof(buf), "%llx", (long long)iv);
        else if (type == 'X') snprintf(buf, sizeof(buf), "%llX", (long long)iv);
        else if (type == 'o') snprintf(buf, sizeof(buf), "%llo", (long long)iv);
        else {
            uint64_t uv = (uint64_t)(iv < 0 ? -iv : iv);
            char tmp[68]; int p = 66; tmp[66] = '\0';
            if (uv == 0) tmp[--p] = '0';
            while (uv) { tmp[--p] = (uv & 1) ? '1' : '0'; uv >>= 1; }
            if (iv < 0) tmp[--p] = '-';
            snprintf(buf, sizeof(buf), "%s", tmp + p);
        }
        body = xs_strdup(buf);
        if (alt_form) {
            const char *prefix =
                type == 'x' ? "0x" : type == 'X' ? "0X" :
                type == 'o' ? "0o" : "0b";
            int neg = (body[0] == '-');
            int bl = (int)strlen(body);
            char *nb = xs_malloc(bl + 3);
            int wi = 0;
            if (neg) nb[wi++] = '-';
            nb[wi++] = prefix[0]; nb[wi++] = prefix[1];
            memcpy(nb + wi, body + neg, (size_t)(bl - neg));
            nb[wi + bl - neg] = '\0';
            free(body); body = nb;
        }
    } else if (type == 'e' || type == 'E' || type == 'g' || type == 'G') {
        double fv = (VAL_TAG(v) == XS_FLOAT) ? v->f
                  : (VAL_TAG(v) == XS_INT) ? (double)VAL_INT(v) : 0.0;
        int p = precision >= 0 ? precision : 6;
        char cf[6];
        snprintf(cf, sizeof cf, alt_form ? "%%#.*%c" : "%%.*%c", type);
        int need = snprintf(NULL, 0, cf, p, fv);
        body = xs_malloc((size_t)need + 1);
        snprintf(body, (size_t)need + 1, cf, p, fv);
    } else if (type == 'd' && (VAL_TAG(v) == XS_INT || VAL_TAG(v) == XS_FLOAT)) {
        if (VAL_TAG(v) == XS_INT) {
            snprintf(buf, sizeof buf, "%lld", (long long)VAL_INT(v));
            body = xs_strdup(buf);
        } else {
            Value *iv = xs_int_from_double(v->f);
            body = value_str(iv);
            value_decref(iv);
        }
    } else if (type == 'f' || type == 'F' ||
               (type == 0 && precision >= 0 && (VAL_TAG(v) == XS_FLOAT || VAL_TAG(v) == XS_INT))) {
        double fv = (VAL_TAG(v) == XS_FLOAT) ? v->f
                  : (VAL_TAG(v) == XS_INT) ? (double)VAL_INT(v) : 0.0;
        if (has_pct) fv *= 100.0;
        int p = precision >= 0 ? precision : 6;
        /* %f of a big float runs past any fixed buffer */
        int need = snprintf(NULL, 0, "%.*f", p, fv);
        body = xs_malloc((size_t)need + 2);
        snprintf(body, (size_t)need + 1, "%.*f", p, fv);
        if (has_pct) {
            int bl = (int)strlen(body);
            body = xs_realloc(body, bl + 2);
            body[bl] = '%'; body[bl+1] = '\0';
        }
    } else {
        body = inst_to_str(i, v, 0);
        if (precision >= 0 && body) {
            int bl = (int)strlen(body);
            if (bl > precision) body[precision] = '\0';
        }
    }
    if (comma && body) {
        int neg = (body[0] == '-') ? 1 : 0;
        char *dot = strchr(body, '.');
        int int_end = dot ? (int)(dot - body) : (int)strlen(body);
        int int_len = int_end - neg;
        int n_commas = (int_len - 1) / 3;
        if (n_commas > 0) {
            int new_len = (int)strlen(body) + n_commas + 1;
            char *nb = xs_malloc(new_len);
            int wi = 0;
            if (neg) nb[wi++] = '-';
            int first = int_len % 3; if (first == 0) first = 3;
            for (int j = 0; j < int_len; j++) {
                if (j > 0 && (j - first) % 3 == 0) nb[wi++] = ',';
                nb[wi++] = body[neg + j];
            }
            int tail_len = (int)strlen(body) - int_end;
            memcpy(nb + wi, body + int_end, tail_len);
            wi += tail_len;
            nb[wi] = '\0';
            free(body); body = nb;
        }
    }
    if (!body) body = xs_strdup("");

    /* Sign prefix: '+' forces a sign on non-negatives; ' ' uses a space
       in front of non-negatives; '-' is the default. Numbers already
       carry a leading '-' when negative, so we only synthesise the
       prefix for non-negative numeric output. */
    int is_numeric = (type == 'd' || type == 'f' || type == 'e' ||
                      type == 'E' || type == 'g' || type == 'G' ||
                      type == 'x' || type == 'X' || type == 'b' ||
                      type == 'o' || type == 0 ||
                      VAL_TAG(v) == XS_INT || VAL_TAG(v) == XS_FLOAT);
    if (sign && is_numeric && body[0] != '-' &&
        body[0] != '\0' && (sign == '+' || sign == ' ')) {
        int bl = (int)strlen(body);
        char *nb = xs_malloc(bl + 2);
        nb[0] = sign;
        memcpy(nb + 1, body, (size_t)(bl + 1));
        free(body); body = nb;
    }

    int blen = (int)strlen(body);
    if (width > blen) {
        int pad = width - blen;
        char *r;
        if (align == '<') {
            r = xs_malloc(width + 1);
            memcpy(r, body, blen);
            for (int j = 0; j < pad; j++) r[blen + j] = fill;
            r[width] = '\0';
        } else if (align == '^') {
            int lpad = pad / 2, rpad = pad - lpad;
            r = xs_malloc(width + 1);
            for (int j = 0; j < lpad; j++) r[j] = fill;
            memcpy(r + lpad, body, blen);
            for (int j = 0; j < rpad; j++) r[lpad + blen + j] = fill;
            r[width] = '\0';
        } else if (zero_pad && is_numeric) {
            /* Sign- and alt-form-aware zero pad: keep any sign and the
               `0x`/`0b`/`0o` prefix anchored at the front, fill between
               the prefix and digits with '0'. Without this `{-42:05}`
               would render `00-42` and `{42:#08x}` `00000x2a`. */
            int prefix_len = 0;
            int neg = (body[0] == '-' || body[0] == '+' || body[0] == ' ');
            if (neg) prefix_len = 1;
            if (alt_form && (type == 'x' || type == 'X' ||
                             type == 'b' || type == 'o') &&
                blen - prefix_len >= 2 &&
                body[prefix_len] == '0' &&
                (body[prefix_len+1] == 'x' || body[prefix_len+1] == 'X' ||
                 body[prefix_len+1] == 'b' || body[prefix_len+1] == 'o')) {
                prefix_len += 2;
            }
            r = xs_malloc(width + 1);
            for (int j = 0; j < prefix_len; j++) r[j] = body[j];
            for (int j = 0; j < pad; j++) r[prefix_len + j] = '0';
            memcpy(r + prefix_len + pad, body + prefix_len,
                   (size_t)(blen - prefix_len));
            r[width] = '\0';
        } else {
            r = xs_malloc(width + 1);
            for (int j = 0; j < pad; j++) r[j] = fill;
            memcpy(r + pad, body, blen);
            r[width] = '\0';
        }
        free(body); body = r;
    }
    Value *out = xs_str(body);
    free(body);
    return out;
}

Value *builtin_abs(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc<1) return xs_int(0);
    if (VAL_TAG(args[0])==XS_INT) {
        int64_t v = VAL_INT(args[0]);
        if (v == INT64_MIN) {
            /* -INT64_MIN doesn't fit in int64; promote to bigint. */
            XSBigInt *bi = bigint_from_i64(v);
            XSBigInt *neg = bigint_neg(bi);
            bigint_free(bi);
            return xs_bigint_val(neg);
        }
        return xs_int(v < 0 ? -v : v);
    }
    if (VAL_TAG(args[0])==XS_FLOAT) return xs_float(fabs(args[0]->f));
    if (VAL_TAG(args[0])==XS_BIGINT) {
        XSBigInt *bi = args[0]->bigint;
        if (bi->sign) return xs_bigint_val(bigint_neg(bi));
        return value_incref(args[0]);
    }
    if (VAL_TAG(args[0])==XS_DURATION) return xs_duration(args[0]->i < 0 ? -args[0]->i : args[0]->i);
    xs_runtime_error(span_zero(), "TypeError", NULL, "abs() expected a number, got %s", value_type_str(args[0]));
    return value_incref(XS_NULL_VAL);
}

Value *builtin_min(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc==0) return value_incref(XS_NULL_VAL);
    if (argc==1 && VAL_TAG(args[0])==XS_ARRAY) {
        XSArray *arr=args[0]->arr;
        if (arr->len==0) return value_incref(XS_NULL_VAL);
        Value *m=arr->items[0];
        for (int j=1;j<arr->len;j++) if(value_cmp(arr->items[j],m)<0) m=arr->items[j];
        return value_incref(m);
    }
    Value *m=args[0];
    for (int j=1;j<argc;j++) if(value_cmp(args[j],m)<0) m=args[j];
    return value_incref(m);
}

Value *builtin_max(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc==0) return value_incref(XS_NULL_VAL);
    if (argc==1 && VAL_TAG(args[0])==XS_ARRAY) {
        XSArray *arr=args[0]->arr;
        if (arr->len==0) return value_incref(XS_NULL_VAL);
        Value *m=arr->items[0];
        for (int j=1;j<arr->len;j++) if(value_cmp(arr->items[j],m)>0) m=arr->items[j];
        return value_incref(m);
    }
    Value *m=args[0];
    for (int j=1;j<argc;j++) if(value_cmp(args[j],m)>0) m=args[j];
    return value_incref(m);
}

/* a number as a double for the math functions; anything else is an error
   (it used to be read as a number from whatever its bits were) */
int xs_num_arg(Value **args, int argc, int k, const char *fn, double *out) {
    Value *v = k < argc ? args[k] : NULL;
    if (v && VAL_TAG(v) == XS_FLOAT) { *out = v->f; return 1; }
    if (v && VAL_TAG(v) == XS_INT) { *out = (double)VAL_INT(v); return 1; }
    if (v && VAL_TAG(v) == XS_BIGINT) { *out = bigint_to_double(v->bigint); return 1; }
    xs_runtime_error(span_zero(), "TypeError", NULL, "%s() expected a number, got %s",
                     fn, v ? value_type_str(v) : "nothing");
    return 0;
}

Value *builtin_pow(Interp *i, Value **args, int argc) {
    (void)i;
    double base, exp2;
    if (!xs_num_arg(args, argc, 0, "pow", &base) || !xs_num_arg(args, argc, 1, "pow", &exp2))
        return value_incref(XS_NULL_VAL);
    return xs_float(pow(base,exp2));
}

/* one-arg math wrappers: shared with the Math.* module (builtins_math.c) */
#define MATH1(name, fn) \
    Value *builtin_##name(Interp *i, Value **args, int argc) { \
        (void)i; \
        double v; \
        if (!xs_num_arg(args, argc, 0, #name, &v)) return value_incref(XS_NULL_VAL); \
        return xs_float(fn(v)); \
    }
MATH1(sqrt,  sqrt)

/* floor / ceil / round give an int, like the methods; round(x, n) keeps
   n decimals and stays a float */
static Value *to_whole(Value **args, int argc, double (*fn)(double), const char *name) {
    if (argc < 1) return xs_int(0);
    Value *v = args[0];
    if (VAL_TAG(v) == XS_INT || VAL_TAG(v) == XS_BIGINT) return value_incref(v);
    if (VAL_TAG(v) != XS_FLOAT) {
        xs_runtime_error(span_zero(), "TypeError", NULL, "%s(): expected a number", name);
        return value_incref(XS_NULL_VAL);
    }
    return xs_int_from_double(fn(v->f));
}
Value *builtin_floor(Interp *i, Value **args, int argc) {
    (void)i; return to_whole(args, argc, floor, "floor");
}
Value *builtin_ceil(Interp *i, Value **args, int argc) {
    (void)i; return to_whole(args, argc, ceil, "ceil");
}
Value *builtin_round(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc > 1 && VAL_TAG(args[1]) == XS_INT && VAL_INT(args[1]) >= 0) {
        Value *v = args[0];
        double x = VAL_TAG(v) == XS_FLOAT ? v->f : VAL_TAG(v) == XS_INT ? (double)VAL_INT(v) : 0.0;
        double scale = 1.0;
        for (int64_t k = 0; k < VAL_INT(args[1]); k++) scale *= 10.0;
        return xs_float(xs_round_away(x * scale) / scale);
    }
    return to_whole(args, argc, xs_round_away, "round");
}

Value *builtin_log(Interp *i, Value **args, int argc) {
    (void)i;
    double v, base;
    if (!xs_num_arg(args, argc, 0, "log", &v)) return value_incref(XS_NULL_VAL);
    if (argc>1) {
        if (!xs_num_arg(args, argc, 1, "log", &base)) return value_incref(XS_NULL_VAL);
        return xs_float(log(v)/log(base));
    }
    return xs_float(log(v));
}

MATH1(sin, sin)
MATH1(cos, cos)

MATH1(tan, tan)
#undef MATH1

/* collections */
static Value *builtin_len(Interp *i, Value **args, int argc) {
    if (argc<1) return xs_int(0);
    Value *v=args[0];
    if (VAL_TAG(v)==XS_ARRAY||VAL_TAG(v)==XS_TUPLE) return xs_int(v->arr->len);
    if (VAL_TAG(v)==XS_STR) {
        /* Codepoint count, not byte count: matches `chars()` and the
           VM's len(). For raw byte length use `str.bytes().len`. */
        int blen = (int)strlen(v->s);
        return xs_int((int64_t)utf8_strlen(v->s, blen));
    }
    if (VAL_TAG(v)==XS_MAP||VAL_TAG(v)==XS_MODULE) return xs_int(v->map->len);
    if (VAL_TAG(v)==XS_RANGE) {
        int64_t span = v->range->end - v->range->start;
        if (v->range->inclusive) span += (span >= 0) ? 1 : -1;
        int64_t step = v->range->step ? v->range->step : 1;
        int64_t n2;
        if (step > 0) n2 = (span > 0) ? (span + step - 1) / step : 0;
        else           n2 = (span < 0) ? (-span + (-step) - 1) / (-step) : 0;
        return xs_int(n2);
    }
    /* __len__ dunder method on instances */
    if (VAL_TAG(v)==XS_INST && v->inst) {
        Value *fn = inst_method(v->inst, "__len__");
        if (!fn && v->inst->class_ && v->inst->class_->methods)
            fn = map_get(v->inst->class_->methods, "__len__");
        if (fn && (VAL_TAG(fn) == XS_FUNC || VAL_TAG(fn) == XS_NATIVE)) {
            int has_self = 0;
            if (VAL_TAG(fn) == XS_FUNC && fn->fn->nparams > 0) {
                Node *p0 = fn->fn->params[0];
                if (VAL_TAG(p0) == NODE_PAT_IDENT && strcmp(p0->pat_ident.name, "self") == 0)
                    has_self = 1;
            }
            Value *result;
            if (has_self) {
                Value *call_args[1] = { v };
                result = call_value(i, fn, call_args, 1, "__len__");
            } else {
                result = call_value(i, fn, NULL, 0, "__len__");
            }
            return result;
        }
    }
    return xs_int(0);
}

/* range(end), range(start, end), range(start, end, step), of ints */
Value *builtin_range(Interp *i, Value **args, int argc) {
    (void)i;
    int64_t v[3] = { 0, 0, 1 };
    if (argc < 1 || argc > 3) {
        xs_runtime_error(span_zero(), "TypeError", NULL, "range() takes 1 to 3 ints, got %d arguments", argc);
        return value_incref(XS_NULL_VAL);
    }
    for (int k = 0; k < argc; k++) {
        if (VAL_TAG(args[k]) != XS_INT) {
            xs_runtime_error(span_zero(), "TypeError", NULL, "range() expected ints, got %s", value_type_str(args[k]));
            return value_incref(XS_NULL_VAL);
        }
        v[argc == 1 ? 1 : k] = VAL_INT(args[k]);
    }
    if (v[2] == 0) {
        xs_runtime_error(span_zero(), "ValueError", NULL, "range() step cannot be zero");
        return value_incref(XS_NULL_VAL);
    }
    return xs_range_step(v[0], v[1], 0, v[2]);
}

static Value *builtin_array(Interp *i, Value **args, int argc) {
    (void)i;
    Value *arr = xs_array_new();
    for (int j=0;j<argc;j++) array_push(arr->arr, args[j]);
    return arr;
}

/* map(arr, f) and the like take the two either way round */
static int col_and_fn(Value **args, int argc, const char *fn, Value **col, Value **f) {
    if (argc >= 2 && value_is_callable(args[0]) && !value_is_callable(args[1])) {
        *f = args[0]; *col = args[1];
    } else if (argc >= 2) {
        *col = args[0]; *f = args[1];
    } else {
        xs_runtime_error(span_zero(), "TypeError", NULL, "%s() takes an array and a function", fn);
        return 0;
    }
    if (VAL_TAG(*col) != XS_ARRAY && VAL_TAG(*col) != XS_TUPLE) {
        xs_runtime_error(span_zero(), "TypeError", NULL, "%s() expected an array, got %s", fn, value_type_str(*col));
        return 0;
    }
    if (!value_is_callable(*f) && VAL_TAG(*f) != XS_MAP) {
        xs_runtime_error(span_zero(), "TypeError", NULL, "%s() expected a function, got %s", fn, value_type_str(*f));
        return 0;
    }
    return 1;
}

Value *builtin_map(Interp *i, Value **args, int argc) {
    /* map() -> empty map, map(arr, fn) -> mapped array.
       The fn-arg type check covers OVERLOAD too because top-level
       `fn foo(...)` declarations end up as overload sets after the
       hoist+stmt double pass. */
    if (argc == 0) return xs_map_new();
    Value *arr, *fn;
    if (!col_and_fn(args, argc, "map", &arr, &fn)) return value_incref(XS_NULL_VAL);
    Value *result = xs_array_new();
    for (int j = 0; j < arr->arr->len; j++) {
        Value *call_args[] = { arr->arr->items[j] };
        Value *mapped = call_value(i, fn, call_args, 1, "map");
        array_take(result->arr, mapped ? mapped : value_incref(XS_NULL_VAL));
        if ((i && i->cf.signal) || (!i && g_xs_pending_throw)) break;
    }
    return result;
}

Value *builtin_filter(Interp *i, Value **args, int argc) {
    Value *arr, *fn;
    if (!col_and_fn(args, argc, "filter", &arr, &fn)) return value_incref(XS_NULL_VAL);
    Value *result = xs_array_new();
    for (int j = 0; j < arr->arr->len; j++) {
        Value *elem = arr->arr->items[j];
        Value *call_args[] = { elem };
        Value *keep = call_value(i, fn, call_args, 1, "filter");
        if (value_truthy(keep)) array_push(result->arr, elem);
        value_decref(keep);
    }
    return result;
}

Value *builtin_reduce(Interp *i, Value **args, int argc) {
    Value *arr, *fn;
    if (!col_and_fn(args, argc, "reduce", &arr, &fn)) return value_incref(XS_NULL_VAL);
    Value *acc = (argc >= 3) ? value_incref(args[2]) : (arr->arr->len > 0 ? value_incref(arr->arr->items[0]) : value_incref(XS_NULL_VAL));
    int start = (argc >= 3) ? 0 : 1;
    for (int j = start; j < arr->arr->len; j++) {
        Value *call_args[] = { acc, arr->arr->items[j] };
        Value *next = call_value(i, fn, call_args, 2, "reduce");
        value_decref(acc);
        acc = next;
    }
    return acc;
}

static Value *builtin_keys(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc<1) return xs_array_new();
    Value *obj=args[0];
    if (VAL_TAG(obj)==XS_MAP||VAL_TAG(obj)==XS_MODULE) {
        int nk=0; char **ks=map_keys(obj->map,&nk);
        Value *arr=xs_array_new();
        for (int j=0;j<nk;j++){array_take(arr->arr, xs_str(ks[j]));free(ks[j]);}
        free(ks); return arr;
    }
    return xs_array_new();
}

static Value *builtin_values(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc<1) return xs_array_new();
    Value *obj=args[0];
    if (VAL_TAG(obj)==XS_MAP||VAL_TAG(obj)==XS_MODULE) {
        int nk=0; char **ks=map_keys(obj->map,&nk);
        Value *arr=xs_array_new();
        for (int j=0;j<nk;j++){
            Value *v=map_get(obj->map,ks[j]);
            array_push(arr->arr, v ? v : XS_NULL_VAL);
            free(ks[j]);
        }
        free(ks); return arr;
    }
    return xs_array_new();
}

static Value *builtin_entries(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc<1) return xs_array_new();
    Value *obj=args[0];
    if (VAL_TAG(obj)==XS_MAP||VAL_TAG(obj)==XS_MODULE) {
        int nk=0; char **ks=map_keys(obj->map,&nk);
        Value *arr=xs_array_new();
        for (int j=0;j<nk;j++){
            Value *tup=xs_tuple_new();
            Value *v=map_get(obj->map,ks[j]);
            array_take(tup->arr, xs_str(ks[j]));
            array_push(tup->arr, v ? v : XS_NULL_VAL);
            array_push(arr->arr,tup);
            free(ks[j]);
        }
        free(ks); return arr;
    }
    return xs_array_new();
}

static Value *builtin_flatten(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc<1||VAL_TAG(args[0])!=XS_ARRAY) return xs_array_new();
    Value *res=xs_array_new();
    XSArray *arr=args[0]->arr;
    for (int j=0;j<arr->len;j++) {
        if (VAL_TAG(arr->items[j])==XS_ARRAY) {
            XSArray *inner=arr->items[j]->arr;
            for (int k=0;k<inner->len;k++) array_push(res->arr, inner->items[k]);
        } else {
            array_push(res->arr, arr->items[j]);
        }
    }
    return res;
}

static Value *builtin_chars(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc<1||VAL_TAG(args[0])!=XS_STR) return xs_array_new();
    Value *arr=xs_array_new();
    const char *s=args[0]->s;
    for (int j=0;s[j];j++) array_take(arr->arr, xs_str_n(s+j,1));
    return arr;
}

static Value *builtin_bytes(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc<1||VAL_TAG(args[0])!=XS_STR) return xs_array_new();
    Value *arr=xs_array_new();
    const char *s=args[0]->s;
    for (int j=0;s[j];j++) array_take(arr->arr, xs_int((unsigned char)s[j]));
    return arr;
}

static Value *builtin_zip(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc<2||VAL_TAG(args[0])!=XS_ARRAY||VAL_TAG(args[1])!=XS_ARRAY) return xs_array_new();
    XSArray *a=args[0]->arr, *b=args[1]->arr;
    int n2=a->len<b->len?a->len:b->len;
    Value *res=xs_array_new();
    for (int j=0;j<n2;j++) {
        Value *tup=xs_tuple_new();
        array_push(tup->arr, a->items[j]);
        array_push(tup->arr, b->items[j]);
        array_push(res->arr,tup);
    }
    return res;
}

/* what a collection builtin goes through: an array or tuple, or null
   after an error naming the function */
static XSArray *seq_arg(Value **args, int argc, int k, const char *fn) {
    Value *v = k < argc ? args[k] : NULL;
    if (v && (VAL_TAG(v) == XS_ARRAY || VAL_TAG(v) == XS_TUPLE)) return v->arr;
    xs_runtime_error(span_zero(), "TypeError", NULL, "%s() expected an array, got %s",
                     fn, v ? value_type_str(v) : "nothing");
    return NULL;
}

Value *builtin_enumerate(Interp *i, Value **args, int argc) {
    (void)i;
    if (!seq_arg(args, argc, 0, "enumerate")) return value_incref(XS_NULL_VAL);
    int64_t start = 0;
    if (argc >= 2 && VAL_TAG(args[1]) == XS_INT) start = VAL_INT(args[1]);
    else if (argc >= 2 && VAL_TAG(args[1]) == XS_FLOAT) start = (int64_t)args[1]->f;
    Value *res=xs_array_new();
    XSArray *arr=args[0]->arr;
    for (int j=0;j<arr->len;j++) {
        Value *tup=xs_tuple_new();
        array_take(tup->arr, xs_int(start + j));
        array_push(tup->arr, arr->items[j]);
        array_push(res->arr,tup);
    }
    return res;
}

/* the sum (or product) of numbers: an int grows past 64 bits, a float in
   it makes it a float. Anything that isn't a number is an error, not 0. */
Value *xs_fold_numbers(Value **items, int n, int mul, const char *who) {
    Value *acc = xs_int(mul ? 1 : 0);
    for (int j = 0; j < n; j++) {
        Value *v = items[j];
        if (!v || (VAL_TAG(v) != XS_INT && VAL_TAG(v) != XS_BIGINT && VAL_TAG(v) != XS_FLOAT)) {
            value_decref(acc);
            xs_runtime_error(span_zero(), "TypeError", NULL, "%s expected numbers, got %s",
                             who, v ? value_type_str(v) : "null");
            return value_incref(XS_NULL_VAL);
        }
        Value *r = mul ? xs_numeric_mul(acc, v) : xs_numeric_add(acc, v);
        value_decref(acc);
        acc = r;
    }
    return acc;
}

/* the mean of numbers, a float; 0.0 for none */
Value *xs_mean_numbers(Value **items, int n, const char *who) {
    if (n == 0) return xs_float(0.0);
    Value *s = xs_fold_numbers(items, n, 0, who);
    double d = VAL_TAG(s) == XS_FLOAT ? s->f : VAL_TAG(s) == XS_BIGINT ? bigint_to_double(s->bigint)
             : VAL_TAG(s) == XS_INT ? (double)VAL_INT(s) : 0.0;
    int ok = VAL_TAG(s) != XS_NULL;
    value_decref(s);
    return ok ? xs_float(d / (double)n) : value_incref(XS_NULL_VAL);
}


Value *builtin_sum(Interp *i, Value **args, int argc) {
    (void)i;
    XSArray *arr = seq_arg(args, argc, 0, "sum");
    return arr ? xs_fold_numbers(arr->items, arr->len, 0, "sum()") : value_incref(XS_NULL_VAL);
}

Value *builtin_format(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc < 1) return xs_str("");
    if (VAL_TAG(args[0]) != XS_STR) { char *s = value_str(args[0]); Value *r = xs_str(s); free(s); return r; }
    const char *fmt = args[0]->s;
    int argidx = 1;
    char *result = xs_strdup(""); int rlen = 0;
    for (const char *p = fmt; *p; ) {
        if (*p == '{' && *(p+1) == '{') {
            result = xs_realloc(result, rlen + 2);
            result[rlen++] = '{'; result[rlen] = '\0';
            p += 2;
            continue;
        }
        if (*p == '}' && *(p+1) == '}') {
            result = xs_realloc(result, rlen + 2);
            result[rlen++] = '}'; result[rlen] = '\0';
            p += 2;
            continue;
        }
        if (*p == '{') {
            const char *q = p + 1;
            int idx = -1;
            while (*q >= '0' && *q <= '9') {
                if (idx < 0) idx = 0;
                idx = idx * 10 + (*q - '0'); q++;
            }
            const char *spec_start = NULL;
            if (*q == ':') { spec_start = q + 1; q = spec_start; while (*q && *q != '}') q++; }
            if (*q != '}') {
                /* malformed; emit literally */
                result = xs_realloc(result, rlen + 2);
                result[rlen++] = *p++; result[rlen] = '\0';
                continue;
            }
            char specbuf[64];
            int speclen = spec_start ? (int)(q - spec_start) : 0;
            if (speclen >= (int)sizeof(specbuf)) speclen = sizeof(specbuf) - 1;
            if (spec_start) memcpy(specbuf, spec_start, speclen);
            specbuf[speclen] = '\0';
            int use_idx = idx >= 0 ? (idx + 1) : argidx++;
            /* the same spec language as "{x:spec}" in a string */
            char *piece;
            if (use_idx >= argc) piece = xs_strdup("");
            else {
                Value *sv = xs_str(specbuf);
                Value *fa[2] = { args[use_idx], sv };
                Value *r = builtin_xs_fmt(i, fa, 2);
                piece = r && VAL_TAG(r) == XS_STR ? xs_strdup(r->s) : value_str(args[use_idx]);
                if (r) value_decref(r);
                value_decref(sv);
            }
            int slen = (int)strlen(piece);
            result = xs_realloc(result, rlen + slen + 1);
            memcpy(result + rlen, piece, slen + 1); rlen += slen;
            free(piece);
            p = q + 1;
        } else {
            result = xs_realloc(result, rlen + 2);
            result[rlen++] = *p++; result[rlen] = '\0';
        }
    }
    Value *v = xs_str(result); free(result); return v;
}

/* global stdin override for WASM playground */
FILE *g_xs_stdin_override = NULL;

FILE *xs_stdin(void) {
    return g_xs_stdin_override ? g_xs_stdin_override : stdin;
}

char *xs_read_line(FILE *f) {
    size_t cap = 128, n = 0;
    char *b = xs_malloc(cap);
    int c, got = 0;
    while ((c = fgetc(f)) != EOF) {
        got = 1;
        if (c == '\n') break;
        if (n + 1 >= cap) { cap *= 2; b = xs_realloc(b, cap); }
        b[n++] = (char)c;
    }
    if (!got) { free(b); return NULL; }
    if (n > 0 && b[n - 1] == '\r') n--;
    b[n] = '\0';
    return b;
}

/* input(prompt?): a line from stdin, null at end of input */
static Value *builtin_input(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc>0) {
        char *s=value_str(args[0]); printf("%s",s); free(s); fflush(stdout);
    }
    char *line = xs_read_line(xs_stdin());
    if (!line) return value_incref(XS_NULL_VAL);
    Value *v = xs_str(line);
    free(line);
    return v;
}

static Value *builtin_exit(Interp *i, Value **args, int argc) {
    (void)i;
    int code = (argc>0&&VAL_TAG(args[0])==XS_INT)?(int)VAL_INT(args[0]):0;
    exit(code);
}

static Value *builtin_clear(Interp *i, Value **args, int argc) {
    (void)i;(void)args;(void)argc;
    printf("\033[2J\033[H");
    fflush(stdout);
    return value_incref(XS_NULL_VAL);
}

/* sorted(arr [, key_fn]): returns a sorted copy */
static int cmp_values(const void *a, const void *b) {
    Value *va = *(Value **)a;
    Value *vb = *(Value **)b;
    if (VAL_TAG(va) == XS_INT && VAL_TAG(vb) == XS_INT)
        return (VAL_INT(va) > VAL_INT(vb)) - (VAL_INT(va) < VAL_INT(vb));
    if ((VAL_TAG(va) == XS_FLOAT || VAL_TAG(va) == XS_INT) &&
        (VAL_TAG(vb) == XS_FLOAT || VAL_TAG(vb) == XS_INT)) {
        double fa = VAL_TAG(va)==XS_FLOAT ? va->f : (double)VAL_INT(va);
        double fb = VAL_TAG(vb)==XS_FLOAT ? vb->f : (double)VAL_INT(vb);
        return (fa > fb) - (fa < fb);
    }
    char *sa = value_str(va); char *sb = value_str(vb);
    int r = strcmp(sa, sb); free(sa); free(sb);
    return r;
}
/* stable, as .sorted() is; with cmp, cmp(a, b) < 0 puts a first */
static int sort_less(Interp *i, Value *cmp, Value *a, Value *b) {
    if (!cmp) return value_cmp(a, b) < 0;
    if ((i && i->cf.signal) || (!i && g_xs_pending_throw)) return 0;
    Value *args[2] = { a, b };
    Value *r = call_value(i, cmp, args, 2, "sorted");
    int less = r && (VAL_TAG(r) == XS_INT ? VAL_INT(r) < 0 : VAL_TAG(r) == XS_FLOAT ? r->f < 0 :
                     VAL_TAG(r) == XS_BOOL ? value_truthy(r) : 0);
    if (r) value_decref(r);
    return less;
}

static void merge_sort(Interp *i, Value *cmp, Value **a, Value **tmp, int n) {
    if (n < 2) return;
    int h = n / 2;
    merge_sort(i, cmp, a, tmp, h);
    merge_sort(i, cmp, a + h, tmp, n - h);
    int x = 0, y = h, k = 0;
    while (x < h && y < n) tmp[k++] = sort_less(i, cmp, a[y], a[x]) ? a[y++] : a[x++];
    while (x < h) tmp[k++] = a[x++];
    while (y < n) tmp[k++] = a[y++];
    memcpy(a, tmp, (size_t)n * sizeof *a);
}

Value *builtin_sorted(Interp *i, Value **args, int argc) {
    (void)i;
    Value *copy;
    if (argc >= 1 && VAL_TAG(args[0]) == XS_STR) copy = xs_str_chars(args[0]);
    else {
        copy = xs_array_new();
        XSArray *src = seq_arg(args, argc, 0, "sorted");
        if (!src) { value_decref(copy); return value_incref(XS_NULL_VAL); }
        for (int j = 0; j < src->len; j++) array_push(copy->arr, src->items[j]);
    }
    int n = copy->arr->len;
    Value **tmp = xs_malloc((size_t)(n ? n : 1) * sizeof *tmp);
    Value *cmp = argc >= 2 && value_is_callable(args[1]) ? args[1] : NULL;
    merge_sort(i, cmp, copy->arr->items, tmp, n);
    free(tmp);
    return copy;
}

static Value *builtin_assert_eq(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc < 2) {
        xs_runtime_error(span_zero(), "AssertionError", NULL, "assert_eq requires 2 arguments");
        return value_incref(XS_NULL_VAL);
    }
    int equal = value_equal(args[0], args[1]);
    /* Float comparisons: allow a small relative/absolute tolerance so
       chained arithmetic (e.g. 3.14*r*r summed across shapes) still
       compares equal to a literal expected value. NaN stays unequal. */
    if (!equal && argc == 2) {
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
            if (diff <= 1e-9 + 1e-9 * scale) equal = 1;
        }
    }
    if (!equal) {
        char *a = value_repr(args[0]);
        char *b = value_repr(args[1]);
        const char *msg = (argc >= 3 && VAL_TAG(args[2]) == XS_STR) ? args[2]->s : "";
        char detail[512];
        if (msg[0])
            snprintf(detail, sizeof detail, "assert_eq(%s, %s): %s", a, b, msg);
        else
            snprintf(detail, sizeof detail, "assert_eq(%s, %s)", a, b);
        free(a); free(b);
        xs_runtime_error(span_zero(), "AssertionError", NULL, "assertion failed: %s", detail);
    }
    return value_incref(XS_NULL_VAL);
}

static Value *builtin_assert(Interp *i, Value **args, int argc) {
    if (argc<1||!value_truthy(args[0])) {
        const char *msg = (argc>1&&VAL_TAG(args[1])==XS_STR)?args[1]->s:"assertion failed";
        (void)i;
        xs_runtime_error(span_zero(), "AssertionError", NULL, "%s", msg);
    }
    return value_incref(XS_NULL_VAL);
}

static Value *builtin_panic(Interp *i, Value **args, int argc) {
    char *msg;
    if (argc>0) msg=value_str(args[0]);
    else msg=xs_strdup("panic");
    fprintf(stderr,"xs: panic: %s\n",msg);
    free(msg);
    if (i) {
        i->cf.signal=CF_PANIC;
        i->cf.value=xs_str("panic");
    }
    exit(1);
}

static Value *builtin_copy(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc<1) return value_incref(XS_NULL_VAL);
    return value_copy(args[0]);
}

/* The canonical builtin_clone now lives in interp_derive.c (it's
 * exposed via interp.h). This file used to ship a small wrapper that
 * just delegated to value_copy; the impl in interp_derive does the
 * proper deep XSInst clone, which is what classes expect. */

/* Runtime for the todo() builtin -- panics with a message, like Rust's todo!() */
/* todo() / unreachable(): à la Rust */
static Value *builtin_todo(Interp *i, Value **args, int argc) {
    const char *msg = (argc >= 1 && VAL_TAG(args[0]) == XS_STR) ? args[0]->s : "not yet implemented";
    fprintf(stderr, "todo: %s\n", msg);
    if (i) { i->cf.signal = CF_PANIC; i->cf.value = xs_str(msg); }
    exit(1);
}

static Value *builtin_unreachable(Interp *i, Value **args, int argc) {
    (void)args; (void)argc;
    fprintf(stderr, "xs: Reached unreachable code\n");
    if (i) { i->cf.signal = CF_PANIC; i->cf.value = xs_str("Reached unreachable code"); }
    exit(1);
}

static Value *builtin_vec(Interp *i, Value **args, int argc) {
    (void)i;
    Value *arr = xs_array_new();
    for (int j = 0; j < argc; j++) {
        array_push(arr->arr, args[j]);
    }
    return arr;
}

Value *builtin_dbg(Interp *i, Value **args, int argc) {
    (void)i;
    for (int j=0;j<argc;j++) {
        char *s=value_repr(args[j]);
        fprintf(stderr,"[dbg] %s\n",s); free(s);
    }
    if (argc==1) return value_incref(args[0]);
    return value_incref(XS_NULL_VAL);
}

/* pprint */
static void pprint_value(Value *v, int indent) {
    char *pad = xs_malloc(indent + 1);
    memset(pad, ' ', indent); pad[indent] = '\0';

    if (VAL_TAG(v) == XS_MAP) {
        fprintf(stdout, "{\n");
        int printed = 0;
        for (int j = 0; j < v->map->cap; j++) {
            if (!v->map->keys[j]) continue;
            if (printed > 0) fprintf(stdout, ",\n");
            fprintf(stdout, "%s  \"%s\": ", pad, v->map->keys[j]);
            pprint_value(v->map->vals[j], indent + 2);
            printed++;
        }
        if (printed > 0) fprintf(stdout, "\n");
        fprintf(stdout, "%s}", pad);
    } else if (VAL_TAG(v) == XS_ARRAY) {
        fprintf(stdout, "[\n");
        for (int j = 0; j < v->arr->len; j++) {
            fprintf(stdout, "%s  ", pad);
            pprint_value(v->arr->items[j], indent + 2);
            if (j < v->arr->len - 1) fprintf(stdout, ",");
            fprintf(stdout, "\n");
        }
        fprintf(stdout, "%s]", pad);
    } else {
        char *s = value_repr(v);
        fprintf(stdout, "%s", s);
        free(s);
    }
    free(pad);
}

Value *builtin_pprint(Interp *i, Value **args, int argc) {
    (void)i;
    for (int j = 0; j < argc; j++) {
        pprint_value(args[j], 0);
        fprintf(stdout, "\n");
    }
    return value_incref(XS_NULL_VAL);
}

/* the code point of a character, and the other way round */
Value *builtin_ord(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc < 1 || (VAL_TAG(args[0]) != XS_STR && VAL_TAG(args[0]) != XS_CHAR) || !args[0]->s[0]) {
        xs_runtime_error(span_zero(), "TypeError", NULL, "ord() expected a character, got %s",
                         argc < 1 ? "nothing" : VAL_TAG(args[0]) == XS_STR ? "an empty string" : value_type_str(args[0]));
        return value_incref(XS_NULL_VAL);
    }
    int cp = 0;
    utf8_decode(args[0]->s, (int)strlen(args[0]->s), &cp);
    return xs_int(cp);
}

Value *builtin_chr(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc < 1 || VAL_TAG(args[0]) != XS_INT || VAL_INT(args[0]) < 0 || VAL_INT(args[0]) > 0x10FFFF) {
        xs_runtime_error(span_zero(), argc >= 1 && VAL_TAG(args[0]) == XS_INT ? "ValueError" : "TypeError", NULL,
                         "chr() expected a code point from 0 to 0x10FFFF, got %s",
                         argc < 1 ? "nothing" : value_type_str(args[0]));
        return value_incref(XS_NULL_VAL);
    }
    char buf[8];
    int n = utf8_encode((int)VAL_INT(args[0]), buf);
    return xs_str_n(buf, n);
}






/* channel(capacity) */
Value *native_channel_send(Interp *ig, Value **a, int n);
Value *native_channel_recv(Interp *ig, Value **a, int n);
Value *native_channel_recv_pair(Interp *ig, Value **a, int n);
Value *native_channel_try_recv(Interp *ig, Value **a, int n);
Value *native_channel_close(Interp *ig, Value **a, int n);
Value *native_channel_is_closed(Interp *ig, Value **a, int n);
Value *native_channel_len(Interp *ig, Value **a, int n);
Value *native_channel_cap(Interp *ig, Value **a, int n);
Value *native_channel_is_empty(Interp *ig, Value **a, int n);
Value *native_channel_is_full(Interp *ig, Value **a, int n);

static Value *builtin_channel(Interp *i, Value **args, int argc) {
    (void)i;
    /* `channel()` returns a real concurrent channel: send wakes
       blocked recvs, recv blocks while empty (releasing the GIL so a
       sender on another thread can run). With a positive cap, send
       blocks while the buffer is full. */
    int cap = 0;
    if (argc > 0 && args[0]) {
        if (VAL_TAG(args[0]) == XS_INT) cap = (int)VAL_INT(args[0]);
        else if (VAL_TAG(args[0]) == XS_FLOAT) cap = (int)args[0]->f;
    }
    int chid = xs_chan_alloc(cap);
    Value *ch = xs_map_new();
    Value *t = xs_str("Channel");        map_set(ch->map,"_type",t);     value_decref(t);
    Value *idv = xs_int(chid);           map_set(ch->map,"_chan_id",idv); value_decref(idv);
    Value *capv = xs_int(cap);           map_set(ch->map,"_cap",capv);    value_decref(capv);
    Value *data = xs_array_new();        map_set(ch->map,"_buf",data);    value_decref(data);
    map_take(ch->map, "send", xs_native(native_channel_send));
    map_take(ch->map, "recv", xs_native(native_channel_recv));
    map_take(ch->map, "recv_pair", xs_native(native_channel_recv_pair));
    map_take(ch->map, "try_recv", xs_native(native_channel_try_recv));
    map_take(ch->map, "close", xs_native(native_channel_close));
    map_take(ch->map, "is_closed", xs_native(native_channel_is_closed));
    map_take(ch->map, "len", xs_native(native_channel_len));
    map_take(ch->map, "cap", xs_native(native_channel_cap));
    map_take(ch->map, "is_empty", xs_native(native_channel_is_empty));
    map_take(ch->map, "is_full", xs_native(native_channel_is_full));
    return ch;
}

/* contains */
/* a new array the other way round; a string's characters, reversed */
Value *builtin_reversed(Interp *i, Value **args, int argc) {
    (void)i;
    Value *src;
    if (argc >= 1 && VAL_TAG(args[0]) == XS_STR) src = xs_str_chars(args[0]);
    else {
        XSArray *a = seq_arg(args, argc, 0, "reversed");
        if (!a) return value_incref(XS_NULL_VAL);
        src = value_incref(args[0]);
    }
    Value *r = xs_array_new();
    for (int j = src->arr->len - 1; j >= 0; j--) array_push(r->arr, src->arr->items[j]);
    value_decref(src);
    return r;
}

Value *builtin_contains(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 2) return value_incref(XS_FALSE_VAL);
    Value *col = args[0], *item = args[1];
    if (VAL_TAG(col) == XS_ARRAY || VAL_TAG(col) == XS_TUPLE) {
        for (int j = 0; j < col->arr->len; j++)
            if (value_equal(col->arr->items[j], item)) return value_incref(XS_TRUE_VAL);
        return value_incref(XS_FALSE_VAL);
    }
    if (VAL_TAG(col) == XS_STR && (VAL_TAG(item) == XS_STR || VAL_TAG(item) == XS_CHAR))
        return xs_bool(strstr(col->s, item->s) != NULL);
    if ((VAL_TAG(col) == XS_MAP || VAL_TAG(col) == XS_MODULE) && VAL_TAG(item) == XS_STR)
        return xs_bool(map_get(col->map, item->s) != NULL);
    return value_incref(XS_FALSE_VAL);
}

/* Result / Option constructors */
static Value *make_result_enum(const char *type_name, const char *variant, Value **args, int argc) {
    XSEnum *en = xs_calloc(1, sizeof(XSEnum));
    en->type_name = xs_strdup(type_name);
    en->variant   = xs_strdup(variant);
    en->arr_data  = array_new();
    en->refcount  = 1;
    for (int k = 0; k < argc; k++)
        array_push(en->arr_data, args[k]);
    Value *ev = xs_calloc(1, sizeof(Value));
    ev->tag = XS_ENUM_VAL; ev->refcount = 1; ev->en = en;
    return ev;
}

Value *xs_make_result(const char *variant, Value *payload) {
    Value *a[1] = { payload };
    return make_result_enum(variant, variant, a, payload ? 1 : 0);
}

int xs_is_result(Value *v) {
    if (!v || VAL_TAG(v) != XS_ENUM_VAL) return 0;
    if (!v->en || !v->en->variant ||
        !v->en->type_name || strcmp(v->en->type_name, v->en->variant) != 0)
        return 0;
    const char *n = v->en->variant;
    return !strcmp(n, "Ok") || !strcmp(n, "Err") || !strcmp(n, "Some");
}

static const char *const g_result_methods[] = {
    "is_ok", "is_err", "is_some", "is_none", "unwrap", "expect",
    "unwrap_or", "unwrap_or_else", "unwrap_err", "map", "map_err",
    "and_then", "or_else", "ok", "err", NULL
};

int xs_is_result_method(const char *name) {
    for (int k = 0; g_result_methods[k]; k++)
        if (strcmp(g_result_methods[k], name) == 0) return 1;
    return 0;
}

/* `expr?` and its handwritten-map cousin #{"_tag": "Err", ...} */
int xs_result_is_err(Value *v) {
    if (xs_is_result(v)) return strcmp(v->en->variant, "Err") == 0;
    if (v && VAL_TAG(v) == XS_MAP) {
        Value *t = map_get(v->map, "_tag");
        return t && VAL_TAG(t) == XS_STR && strcmp(t->s, "Err") == 0;
    }
    return 0;
}

Value *xs_result_unwrap_ok(Value *v) {
    if (xs_is_result(v) && strcmp(v->en->variant, "Ok") == 0)
        return value_incref(v->en->arr_data && v->en->arr_data->len > 0
                            ? v->en->arr_data->items[0] : XS_NULL_VAL);
    if (v && VAL_TAG(v) == XS_MAP) {
        Value *t = map_get(v->map, "_tag");
        if (t && VAL_TAG(t) == XS_STR && strcmp(t->s, "Ok") == 0) {
            Value *in = map_get(v->map, "_val");
            return value_incref(in ? in : XS_NULL_VAL);
        }
    }
    return value_incref(v);
}

Value *xs_result_method(Value *obj, const char *name, Value **args, int argc,
                        XSCallFn call, void *ctx) {
    /* the receiver first: it rules out almost every call for free */
    int is_res = xs_is_result(obj);
    if (!is_res && VAL_TAG(obj) != XS_NULL) return NULL;
    if (!xs_is_result_method(name)) return NULL;
    const char *var = is_res ? obj->en->variant : "None";
    Value *inner = is_res && obj->en->arr_data && obj->en->arr_data->len > 0
                   ? obj->en->arr_data->items[0] : XS_NULL_VAL;
    int good = !strcmp(var, "Ok") || !strcmp(var, "Some");
    Value *fn = argc > 0 ? args[0] : NULL;

    if (!strcmp(name, "is_ok"))   return xs_bool(!strcmp(var, "Ok"));
    if (!strcmp(name, "is_err"))  return xs_bool(!strcmp(var, "Err"));
    if (!strcmp(name, "is_some")) return xs_bool(!strcmp(var, "Some"));
    if (!strcmp(name, "is_none")) return xs_bool(!strcmp(var, "None"));
    if (!strcmp(name, "unwrap") || !strcmp(name, "expect")) {
        if (good) return value_incref(inner);
        if (!strcmp(name, "expect") && argc > 0) {
            char *m = value_str(args[0]);
            xs_runtime_error(span_zero(), "ValueError", NULL, "%s", m);
            free(m);
        } else if (is_res) {
            char *s = value_str(obj);
            xs_runtime_error(span_zero(), "ValueError", NULL, "unwrap called on %s", s);
            free(s);
        } else {
            xs_runtime_error(span_zero(), "ValueError", NULL, "unwrap called on None");
        }
        return value_incref(XS_NULL_VAL);
    }
    if (!strcmp(name, "unwrap_err")) {
        if (!strcmp(var, "Err")) return value_incref(inner);
        char *s = is_res ? value_str(obj) : xs_strdup("None");
        xs_runtime_error(span_zero(), "ValueError", NULL, "unwrap_err called on %s", s);
        free(s);
        return value_incref(XS_NULL_VAL);
    }
    if (!strcmp(name, "unwrap_or"))
        return value_incref(good ? inner : (argc > 0 ? args[0] : XS_NULL_VAL));
    if (!strcmp(name, "unwrap_or_else")) {
        if (good) return value_incref(inner);
        if (!fn) return value_incref(XS_NULL_VAL);
        return !strcmp(var, "Err") ? call(ctx, fn, &inner, 1) : call(ctx, fn, NULL, 0);
    }
    if (!strcmp(name, "map")) {
        if (!good || !fn) return value_incref(obj);
        Value *r = call(ctx, fn, &inner, 1);
        Value *w = xs_make_result(var, r ? r : XS_NULL_VAL);
        if (r) value_decref(r);
        return w;
    }
    if (!strcmp(name, "map_err")) {
        if (strcmp(var, "Err") || !fn) return value_incref(obj);
        Value *r = call(ctx, fn, &inner, 1);
        Value *w = xs_make_result("Err", r ? r : XS_NULL_VAL);
        if (r) value_decref(r);
        return w;
    }
    if (!strcmp(name, "and_then")) {
        if (!good || !fn) return value_incref(obj);
        return call(ctx, fn, &inner, 1);
    }
    if (!strcmp(name, "or_else")) {
        if (good || !fn) return value_incref(obj);
        return !strcmp(var, "Err") ? call(ctx, fn, &inner, 1) : call(ctx, fn, NULL, 0);
    }
    if (!strcmp(name, "ok"))
        return !strcmp(var, "Ok") ? xs_make_result("Some", inner)
                                  : value_incref(!strcmp(var, "Some") ? obj : XS_NULL_VAL);
    if (!strcmp(name, "err"))
        return !strcmp(var, "Err") ? xs_make_result("Some", inner) : value_incref(XS_NULL_VAL);
    return NULL;
}

static Value *builtin_ok(Interp *interp, Value **args, int argc) {
    (void)interp;
    /* Ok(a, b) is Ok(a), as on the VM; Ok() is Ok(null) */
    Value *nv = XS_NULL_VAL;
    return make_result_enum("Ok", "Ok", argc > 0 ? args : &nv, 1);
}
static Value *builtin_err(Interp *interp, Value **args, int argc) {
    (void)interp;
    Value *nv = XS_NULL_VAL;
    return make_result_enum("Err", "Err", argc > 0 ? args : &nv, 1);
}
static Value *builtin_some(Interp *interp, Value **args, int argc) {
    (void)interp;
    Value *nv = XS_NULL_VAL;
    return make_result_enum("Some", "Some", argc > 0 ? args : &nv, 1);
}
static Value *builtin_none_fn(Interp *interp, Value **args, int argc) {
    (void)interp; (void)args; (void)argc;
    return value_incref(XS_NULL_VAL);
}

/* forward declarations for new modules (defined below) */
Value *make_async_module(void);
Value *make_net_module(void);
Value *make_crypto_module(void);
Value *make_thread_module(void);
Value *make_buf_module(void);
Value *make_encode_module(void);
Value *make_db_module(void);
Value *make_cli_module(void);
Value *make_ffi_module(void);
Value *make_reflect_module(void);
Value *make_gc_module(void);
Value *make_toml_module(void);
Value *make_http_module(void);
Value *make_fs_module(void);
Value *make_gfx_module(void);

/* register all */
void stdlib_register(Interp *i) {
    /* Core */
    interp_define_native(i, "print",     builtin_print);
    interp_define_native(i, "println",   builtin_println);
    interp_define_native(i, "eprint",    builtin_eprint);
    interp_define_native(i, "eprintln",  builtin_eprintln);
    interp_define_native(i, "print_no_nl", builtin_print_no_nl);
    interp_define_native(i, "type",      builtin_type);
    interp_define_native(i, "typeof",    builtin_typeof);
    interp_define_native(i, "is_null",   builtin_is_null);
    interp_define_native(i, "is_int",    builtin_is_int);
    interp_define_native(i, "is_float",  builtin_is_float);
    interp_define_native(i, "is_str",    builtin_is_str);
    interp_define_native(i, "is_bool",   builtin_is_bool);
    interp_define_native(i, "is_array",  builtin_is_array);
    interp_define_native(i, "is_fn",     builtin_is_fn);
    /* purity introspection: returns true when the static analyzer
       proved the callable has no observable side effects. Used by
       @memoize / @retry to refuse impure decoratees and by user
       code that wants to gate caching or property tests. */
    interp_define_native(i, "__pure?",   builtin_is_pure_q);
    interp_define_native(i, "int",       builtin_int);
    interp_define_native(i, "i64",       builtin_int);
    interp_define_native(i, "float",     builtin_float);
    interp_define_native(i, "f64",       builtin_float);
    interp_define_native(i, "str",       builtin_str);
    interp_define_native(i, "bool",      builtin_bool);
    interp_define_native(i, "char",      builtin_char);
    interp_define_native(i, "repr",      builtin_repr);
    interp_define_native(i, "__xs_fmt",  builtin_xs_fmt);
    interp_define_native(i, "__xs_call_with_array", builtin_xs_call_with_array);
    {
        extern Value *builtin_wrap_memoize_export(Interp *, Value **, int);
        extern Value *builtin_wrap_retry_export(Interp *, Value **, int);
        extern Value *builtin_wrap_trace_export(Interp *, Value **, int);
        extern Value *builtin_wrap_timed_export(Interp *, Value **, int);
        interp_define_native(i, "__wrap_memoize", builtin_wrap_memoize_export);
        interp_define_native(i, "__wrap_retry",   builtin_wrap_retry_export);
        interp_define_native(i, "__wrap_trace",   builtin_wrap_trace_export);
        interp_define_native(i, "__wrap_timed",   builtin_wrap_timed_export);
    }
    interp_define_native(i, "dbg",       builtin_dbg);
    interp_define_native(i, "pprint",    builtin_pprint);
    interp_define_native(i, "len",       builtin_len);
    interp_define_native(i, "range",     builtin_range);
    interp_define_native(i, "array",     builtin_array);
    interp_define_native(i, "map",       builtin_map);
    interp_define_native(i, "filter",    builtin_filter);
    interp_define_native(i, "reduce",    builtin_reduce);
    interp_define_native(i, "keys",      builtin_keys);
    interp_define_native(i, "values",    builtin_values);
    interp_define_native(i, "entries",   builtin_entries);
    interp_define_native(i, "flatten",   builtin_flatten);
    interp_define_native(i, "chars",     builtin_chars);
    interp_define_native(i, "bytes",     builtin_bytes);
    interp_define_native(i, "zip",       builtin_zip);
    interp_define_native(i, "enumerate", builtin_enumerate);
    interp_define_native(i, "sum",       builtin_sum);
    interp_define_native(i, "abs",       builtin_abs);
    interp_define_native(i, "min",       builtin_min);
    interp_define_native(i, "max",       builtin_max);
    interp_define_native(i, "pow",       builtin_pow);
    interp_define_native(i, "sqrt",      builtin_sqrt);
    interp_define_native(i, "floor",     builtin_floor);
    interp_define_native(i, "ceil",      builtin_ceil);
    interp_define_native(i, "round",     builtin_round);
    interp_define_native(i, "log",       builtin_log);
    interp_define_native(i, "sin",       builtin_sin);
    interp_define_native(i, "cos",       builtin_cos);
    interp_define_native(i, "tan",       builtin_tan);
    interp_define_native(i, "format",    builtin_format);
    interp_define_native(i, "sprintf",   builtin_format);
    interp_define_native(i, "todo",      builtin_todo);
    interp_define_native(i, "unreachable", builtin_unreachable);
    interp_define_native(i, "vec",       builtin_vec);
    interp_define_native(i, "sorted",    builtin_sorted);
    interp_define_native(i, "input",     builtin_input);
    interp_define_native(i, "exit",      builtin_exit);
    interp_define_native(i, "clear",     builtin_clear);
    interp_define_native(i, "assert",    builtin_assert);
    interp_define_native(i, "assert_eq", builtin_assert_eq);
    interp_define_native(i, "panic",     builtin_panic);
    interp_define_native(i, "__trigger_registry_size", trigger_native_size);
    interp_define_native(i, "__trigger_registry_name", trigger_native_name);
    interp_define_native(i, "__register_decorator",    trigger_native_register);
    interp_define_native(i, "copy",      builtin_copy);
    interp_define_native(i, "clone",     builtin_clone);
    interp_define_native(i, "ord",       builtin_ord);
    interp_define_native(i, "chr",       builtin_chr);
    interp_define_native(i, "type_of",   builtin_type_of);
    interp_define_native(i, "contains",  builtin_contains);
    interp_define_native(i, "reversed",  builtin_reversed);
    interp_define_native(i, "channel",   builtin_channel);
    {
        extern Value *native_async_select(Interp *, Value **, int);
        interp_define_native(i, "select", native_async_select);
    }

    /* Result / Option constructors */
    interp_define_native(i, "Ok",   builtin_ok);
    interp_define_native(i, "Err",  builtin_err);
    interp_define_native(i, "Some", builtin_some);
    interp_define_native(i, "None", builtin_none_fn);

    /* Stdlib modules used to be auto-bound on every Interp init; now
       they require an explicit `import math` / `import os` / etc. The
       lookup table for lazy materialisation lives in stdlib_load_module
       at the bottom of this file. The one bit of init that still has
       to happen at startup is the random seed, since that's
       process-wide rather than per-module. */
    srand((unsigned)time(NULL));

    /* Constants */
    {
        Value *v = xs_float(M_PI);
        env_define(i->globals, "PI", v, 0); value_decref(v);
    }
    {
        Value *v = xs_float(M_E);
        env_define(i->globals, "E", v, 0); value_decref(v);
    }
    {
        Value *v = xs_float(HUGE_VAL);
        env_define(i->globals, "INF", v, 0); value_decref(v);
    }
    {
        Value *v = xs_float(NAN);
        env_define(i->globals, "NAN", v, 0); value_decref(v);
    }

    /* Also expose math functions directly */
    interp_define_native(i, "sqrt", builtin_sqrt);
    interp_define_native(i, "floor",builtin_floor);
    interp_define_native(i, "ceil", builtin_ceil);
    interp_define_native(i, "round",builtin_round);

    /* new stdlib modules (12) */
    /* Modules also gated on import; see stdlib_load_module below. */
}

/* name -> constructor, for the modules that need nothing more */
static const struct StdMod { const char *n; Value *(*make)(void); } stdmods[] = {
    { "math",        make_math_module },
    { "time",        make_time_module },
    { "string",      make_string_module },
    { "path",        make_path_module },
    { "base64",      make_base64_module },
    { "hash",        make_hash_module },
    { "uuid",        make_uuid_module },
    { "collections", make_collections_module },
    { "process",     make_process_module },
    { "random",      make_random_module },
    { "json",        make_json_module },
    { "log",         make_log_module },
    { "fmt",         make_fmt_module },
    { "test",        make_test_module },
    { "tracing",     make_tracing_module },
    { "csv",         make_csv_module },
    { "url",         make_url_module },
    { "re",          make_re_module },
    { "msgpack",     make_msgpack_module },
    { "Promise",     make_promise_module },
    { "async",       make_async_module },
    { "net",         make_net_module },
    { "crypto",      make_crypto_module },
    { "thread",      make_thread_module },
    { "buf",         make_buf_module },
    { "encode",      make_encode_module },
    { "db",          make_db_module },
    { "cli",         make_cli_module },
    { "ffi",         make_ffi_module },
    { "reflect",     make_reflect_module },
    { "gc",          make_gc_module },
    { "toml",        make_toml_module },
    { "http",        make_http_module },
    { "fs",          make_fs_module },
    { "gfx",         make_gfx_module },
    { NULL,          NULL }
};

int stdlib_has_module(const char *name) {
    if (!name) return 0;
    if (strcmp(name, "io") == 0 || strcmp(name, "os") == 0) return 1;
    for (const struct StdMod *m = stdmods; m->n; m++)
        if (strcmp(m->n, name) == 0) return 1;
    return 0;
}

/* the module a misspelt name was probably meant for, or NULL */
const char *stdlib_closest_module(const char *name) {
    const char *best = NULL;
    int best_d = strlen(name) > 3 ? 3 : 2;
    for (const struct StdMod *m = stdmods; m->n; m++) {
        int d = xs_edit_distance(name, m->n);
        if (d < best_d) { best_d = d; best = m->n; }
    }
    return best;
}

/* Lazy stdlib materialisation. The import statement (NODE_IMPORT in
   the interp, OP_IMPORT in the VM) calls in here when env_get
   doesn't find the name -- we either build the module fresh and
   hand it back, or return null so the caller can fall through to
   plugin / file-based modules. */
Value *stdlib_load_module(Interp *i, const char *name) {
    if (!name) return NULL;

    /* The io module patches read_json / write_json onto its map
       after construction so it can borrow json's parser. */
    if (strcmp(name, "io") == 0) {
        Value *m = make_io_module();
        extern Value *native_io_read_json(Interp *, Value **, int);
        extern Value *native_io_write_json(Interp *, Value **, int);
        map_take(m->map, "read_json",  xs_native(native_io_read_json));
        map_take(m->map, "write_json", xs_native(native_io_write_json));
        return m;
    }
    /* os reads g_xs_argc / g_xs_argv but doesn't actually need the
       interp pointer passed in; we forward it so the existing
       signature stays untouched. */
    if (strcmp(name, "os") == 0) return make_os_module(i);

    for (const struct StdMod *m = stdmods; m->n; m++) {
        if (strcmp(m->n, name) == 0) return m->make();
    }
    return NULL;
}

/* ═══════════════════════════════════════════════════════════════
 *  12 NEW STDLIB MODULES
 * ═══════════════════════════════════════════════════════════════ */












Value *builtin_xs_fmt_export(Interp *i, Value **args, int argc) {
    return builtin_xs_fmt(i, args, argc);
}

Value *builtin_xs_call_with_array_export(Interp *i, Value **args, int argc) {
    return builtin_xs_call_with_array(i, args, argc);
}

/* === Wrapping decorators ============================================
 * The fn_decl runtime path detects @memoize / @retry / @trace / @timed
 * and calls the matching __wrap_*_make below to produce a wrapper map
 * that the call dispatchers (interp call_value, vm OP_CALL) recognise
 * via _wrap_kind. Wrappers carry the original fn in _wrap_fn and
 * whatever per-decorator state they need (cache, retry count, name).
 * The dispatch enters wrap_call_dispatch which runs the wrapper logic
 * and may invoke the original through the same call_value path. */

static Value *wrap_make_base(const char *kind, Value *fn, const char *name) {
    Value *m = xs_map_new();
    Value *kv = xs_str(kind);
    map_set(m->map, "_wrap_kind", kv); value_decref(kv);
    Value *fv = value_incref(fn);
    map_set(m->map, "_wrap_fn", fv); value_decref(fv);
    if (name) {
        Value *nv = xs_str(name);
        map_set(m->map, "_wrap_name", nv); value_decref(nv);
    }
    return m;
}

/* Decoration-time purity gate. @memoize and @retry both require their
   target to be statically pure: a memoized impure fn would silently
   skip side effects on cache hits, and a retried impure fn would
   replay them on each attempt. Refuse at decoration time so the
   problem surfaces at startup, not after the first cache miss. */
static int wrap_require_pure(const char *kind, Value *fn, const char *name) {
    if (rt_is_pure(fn)) return 1;
    char buf[256];
    snprintf(buf, sizeof buf,
        "@%s requires a pure function; got impure '%s'",
        kind, name ? name : "<anonymous>");
    xs_runtime_error(span_zero(), "PurityError", NULL, "%s", buf);
    return 0;
}

static Value *builtin_wrap_memoize(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc < 1) return value_incref(XS_NULL_VAL);
    const char *name = (argc >= 2 && VAL_TAG(args[argc-1]) == XS_STR) ? args[argc-1]->s : NULL;
    if (!wrap_require_pure("memoize", args[0], name))
        return value_incref(XS_NULL_VAL);
    Value *m = wrap_make_base("memoize", args[0], name);
    Value *cache = xs_map_new();
    map_set(m->map, "_wrap_cache", cache); value_decref(cache);
    return m;
}

static Value *builtin_wrap_retry(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc < 1) return value_incref(XS_NULL_VAL);
    /* The hoist always passes the fn name as the trailing string arg.
       With @retry it lands at args[1]; with @retry(n) it's at args[2].
       Pick whichever trailing slot holds a string so the wrapper map
       carries _wrap_name in both forms. */
    const char *name = NULL;
    if (argc >= 2 && VAL_TAG(args[argc-1]) == XS_STR)
        name = args[argc-1]->s;
    if (!wrap_require_pure("retry", args[0], name))
        return value_incref(XS_NULL_VAL);
    Value *m = wrap_make_base("retry", args[0], name);
    int64_t n = 3;
    if (argc >= 2 && VAL_TAG(args[1]) == XS_INT) n = VAL_INT(args[1]);
    if (n < 1) n = 1;
    Value *nv = xs_int(n);
    map_set(m->map, "_wrap_n", nv); value_decref(nv);
    return m;
}

static Value *builtin_wrap_trace(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc < 1) return value_incref(XS_NULL_VAL);
    const char *name = (argc >= 2 && VAL_TAG(args[1]) == XS_STR) ? args[1]->s : NULL;
    return wrap_make_base("trace", args[0], name);
}

static Value *builtin_wrap_timed(Interp *i, Value **args, int argc) {
    (void)i;
    if (argc < 1) return value_incref(XS_NULL_VAL);
    const char *name = (argc >= 2 && VAL_TAG(args[1]) == XS_STR) ? args[1]->s : NULL;
    return wrap_make_base("timed", args[0], name);
}

/* Dispatch a call on a wrapper map. Returns NULL if the receiver
   isn't a wrapper (caller falls through to ordinary dispatch). */
Value *call_value_catching(Interp *i, Value *callee, Value **args, int argc,
                           const char *label, Value **err) {
    *err = NULL;
    /* as inside a try: errors are parked for us instead of reported */
    g_xs_in_try++;
    if (i) i->try_depth++;
    Value *r = call_value(i, callee, args, argc, label);
    if (i) i->try_depth--;
    g_xs_in_try--;
    if (i && (i->cf.signal == CF_THROW || i->cf.signal == CF_ERROR ||
              i->cf.signal == CF_PANIC)) {
        *err = i->cf.value ? value_incref(i->cf.value) : xs_str("error");
        CF_CLEAR(i);
    }
    if (g_xs_pending_throw && g_xs_pending_throw != g_xs_handle_exit) {
        if (*err) value_decref(g_xs_pending_throw);
        else *err = g_xs_pending_throw;
        g_xs_pending_throw = NULL;
    }
    return r ? r : value_incref(XS_NULL_VAL);
}

Value *wrap_call_dispatch(Interp *interp, Value *wrap, Value **args, int argc) {
    if (!wrap || VAL_TAG(wrap) != XS_MAP || !wrap->map) return NULL;
    Value *kv = map_get(wrap->map, "_wrap_kind");
    if (!kv || VAL_TAG(kv) != XS_STR || !kv->s) return NULL;
    const char *kind = kv->s;
    if (strncmp(kind, "promise_", 8) == 0) {
        extern void promise_settle_by_id(int id, int reject, Value *v);
        Value *id = map_get(wrap->map, "_promise");
        if (id && VAL_TAG(id) == XS_INT)
            promise_settle_by_id((int)VAL_INT(id), strcmp(kind, "promise_reject") == 0,
                                 argc > 0 ? args[0] : XS_NULL_VAL);
        return value_incref(XS_NULL_VAL);
    }
    Value *fn = map_get(wrap->map, "_wrap_fn");
    if (!fn) return value_incref(XS_NULL_VAL);
    Value *name_v = map_get(wrap->map, "_wrap_name");
    const char *name = (name_v && VAL_TAG(name_v) == XS_STR) ? name_v->s : "fn";

    if (strcmp(kind, "memoize") == 0) {
        Value *cache_v = map_get(wrap->map, "_wrap_cache");
        if (!cache_v || VAL_TAG(cache_v) != XS_MAP)
            return call_value(interp, fn, args, argc, name);
        /* Build a key from arg values; their str repr is the storage
           index. Cheap and cycle-free; meant for value-typed inputs. */
        size_t cap = 64;
        char *kbuf = xs_malloc(cap);
        size_t kp = 0;
        kbuf[kp] = '\0';
        for (int j = 0; j < argc; j++) {
            char *as = value_str(args[j]);
            size_t al = strlen(as);
            while (kp + al + 2 > cap) { cap *= 2; kbuf = xs_realloc(kbuf, cap); }
            if (j) kbuf[kp++] = '|';
            memcpy(kbuf + kp, as, al); kp += al;
            kbuf[kp] = '\0';
            free(as);
        }
        Value *cached = map_get(cache_v->map, kbuf);
        if (cached) { Value *r = value_incref(cached); free(kbuf); return r; }
        Value *r = call_value(interp, fn, args, argc, name);
        if (r) map_set(cache_v->map, kbuf, r);
        free(kbuf);
        return r;
    }
    if (strcmp(kind, "retry") == 0) {
        Value *nv = map_get(wrap->map, "_wrap_n");
        int64_t n = (nv && VAL_TAG(nv) == XS_INT) ? VAL_INT(nv) : 3;
        Value *r = NULL;
        extern __thread int g_xs_in_try;
        Value *last_exc = NULL;
        int last_threw = 0;
        for (int64_t a = 0; a < n; a++) {
            /* Pre-clear any stale throw left from a previous attempt. */
            if (g_xs_pending_throw) {
                value_decref(g_xs_pending_throw);
                g_xs_pending_throw = NULL;
            }
            if (interp) {
                if (interp->cf.value) value_decref(interp->cf.value);
                interp->cf.value = NULL;
                interp->cf.signal = 0;
            }
            /* Mark this region as inside a try so xs_runtime_error
               parks the throw on g_xs_pending_throw / cf.signal
               instead of unwinding past us. interp counts try_depth;
               vm uses g_xs_in_try. */
            g_xs_in_try++;
            int saved_try_depth = 0;
            if (interp) { saved_try_depth = interp->try_depth; interp->try_depth++; }
            r = call_value(interp, fn, args, argc, name);
            g_xs_in_try--;
            if (interp) interp->try_depth = saved_try_depth;
            if (g_xs_pending_throw && g_xs_pending_throw == g_xs_handle_exit)
                return r ? r : value_incref(XS_NULL_VAL);
            int threw = (g_xs_pending_throw != NULL) ||
                        (interp && interp->cf.signal == CF_THROW);
            if (!threw) { last_threw = 0; break; }
            last_threw = 1;
            /* swallow the error so next attempt sees a clean slate;
               keep a copy in case all attempts fail and we re-throw. */
            if (last_exc) { value_decref(last_exc); last_exc = NULL; }
            if (g_xs_pending_throw) {
                last_exc = g_xs_pending_throw;
                g_xs_pending_throw = NULL;
            } else if (interp && interp->cf.value) {
                last_exc = value_incref(interp->cf.value);
            }
            if (interp) {
                interp->cf.signal = 0;
                if (interp->cf.value) {
                    value_decref(interp->cf.value);
                    interp->cf.value = NULL;
                }
            }
            if (r) value_decref(r);
            r = NULL;
        }
        if (last_threw) {
            /* All attempts failed; re-raise the last exception so the
               caller's surrounding try/catch (or top-level) sees it. */
            if (interp) {
                interp->cf.signal = CF_THROW;
                interp->cf.value  = last_exc;
            } else {
                g_xs_pending_throw = last_exc;
            }
            last_exc = NULL;
            if (r) { value_decref(r); r = NULL; }
            return value_incref(XS_NULL_VAL);
        }
        if (last_exc) value_decref(last_exc);
        return r ? r : value_incref(XS_NULL_VAL);
    }
    if (strcmp(kind, "trace") == 0) {
        fprintf(stderr, "[trace] -> %s(", name);
        for (int j = 0; j < argc; j++) {
            char *as = value_str(args[j]);
            fprintf(stderr, "%s%s", j ? ", " : "", as);
            free(as);
        }
        fprintf(stderr, ")\n");
        Value *r = call_value(interp, fn, args, argc, name);
        char *rs = value_str(r);
        fprintf(stderr, "[trace] <- %s = %s\n", name, rs);
        free(rs);
        return r;
    }
    if (strcmp(kind, "timed") == 0) {
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        Value *r = call_value(interp, fn, args, argc, name);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double ms = (t1.tv_sec - t0.tv_sec) * 1000.0 +
                    (t1.tv_nsec - t0.tv_nsec) / 1e6;
        fprintf(stderr, "[timed] %s: %.3f ms\n", name, ms);
        return r;
    }
    return call_value(interp, fn, args, argc, name);
}

Value *builtin_wrap_memoize_export(Interp *i, Value **a, int n) { return builtin_wrap_memoize(i, a, n); }
Value *builtin_wrap_retry_export(Interp *i, Value **a, int n) { return builtin_wrap_retry(i, a, n); }
Value *builtin_wrap_trace_export(Interp *i, Value **a, int n) { return builtin_wrap_trace(i, a, n); }
Value *builtin_wrap_timed_export(Interp *i, Value **a, int n) { return builtin_wrap_timed(i, a, n); }
