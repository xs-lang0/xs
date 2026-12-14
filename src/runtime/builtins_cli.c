#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "core/xs_compat.h"
#include "runtime/interp.h"
#include "runtime/builtins.h"
#include "core/value.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* cli arg parsing */

/* What cli.flag, cli.option and cli.positional have declared, in order:
   maps of {name, type, default, help}. */
static Value *g_spec = NULL;

static Value *spec_find(const char *name, const char *type) {
    for (int i = 0; g_spec && i < g_spec->arr->len; i++) {
        XSMap *m = g_spec->arr->items[i]->map;
        if (strcmp(map_get_lit(m, "type")->s, type) == 0 &&
            strcmp(map_get_lit(m, "name")->s, name) == 0) return g_spec->arr->items[i];
    }
    return NULL;
}

static Value *declare(Value **a, int n, const char *type) {
    if (n < 1 || VAL_TAG(a[0]) != XS_STR) return value_incref(XS_NULL_VAL);
    Value *spec = xs_map_new();
    map_set(spec->map, "name", a[0]);
    map_take(spec->map, "type", xs_str(type));
    int at = 1;
    if (strcmp(type, "option") == 0) {
        map_set(spec->map, "default", n > 1 ? a[1] : XS_NULL_VAL);
        at = 2;
    } else if (n > 1 && VAL_TAG(a[1]) == XS_MAP) {
        int klen; char **keys = map_keys(a[1]->map, &klen);
        for (int i = 0; i < klen; i++) {
            Value *v = map_get(a[1]->map, keys[i]);
            if (v) map_set(spec->map, keys[i], v);
            free(keys[i]);
        }
        free(keys);
    }
    if (n > at && VAL_TAG(a[at]) == XS_STR) map_set(spec->map, "help", a[at]);
    if (!g_spec) g_spec = xs_array_new();
    Value *old = spec_find(a[0]->s, type);
    for (int i = 0; old && i < g_spec->arr->len; i++)
        if (g_spec->arr->items[i] == old) {
            g_spec->arr->items[i] = value_incref(spec);
            value_decref(old);
            return spec;
        }
    array_push(g_spec->arr, spec);
    return spec;
}

/* the text given for an option, as the type its default has */
static Value *option_value(Value *spec, const char *s) {
    Value *d = spec ? map_get_lit(spec->map, "default") : NULL;
    char *end;
    if (d && VAL_TAG(d) == XS_INT) {
        long long v = strtoll(s, &end, 10);
        if (*s && !*end) return xs_int(v);
    } else if (d && VAL_TAG(d) == XS_FLOAT) {
        double v = strtod(s, &end);
        if (*s && !*end) return xs_float(v);
    } else if (d && VAL_TAG(d) == XS_BOOL) {
        return value_incref(strcmp(s, "false") == 0 || strcmp(s, "0") == 0 ? XS_FALSE_VAL : XS_TRUE_VAL);
    }
    return xs_str(s);
}

/* parse(args) -> a map: every --name=value, --flag and -k value it finds,
   plus the declared ones that weren't given, and `args` for the rest. A
   declared option also takes its value as the next argument. */
static Value *native_cli_parse(Interp *ig, Value **a, int n) {
    (void)ig;
    Value *out = xs_map_new();
    Value *rest = xs_array_new();
    XSArray *args = n > 0 && VAL_TAG(a[0]) == XS_ARRAY ? a[0]->arr : NULL;
    int only_args = 0;
    for (int i = 0; args && i < args->len; i++) {
        Value *arg = args->items[i];
        const char *s = VAL_TAG(arg) == XS_STR ? arg->s : "";
        const char *next = i + 1 < args->len && VAL_TAG(args->items[i + 1]) == XS_STR
                         ? args->items[i + 1]->s : NULL;
        if (only_args || s[0] != '-' || !s[1]) {
            array_push(rest->arr, arg);
        } else if (strcmp(s, "--") == 0) {
            only_args = 1;
        } else if (s[1] == '-') {
            const char *eq = strchr(s + 2, '=');
            char *key = eq ? xs_strndup(s + 2, (size_t)(eq - s - 2)) : xs_strdup(s + 2);
            Value *spec = spec_find(key, "option");
            if (eq)                map_take(out->map, key, option_value(spec, eq + 1));
            else if (spec && next) { map_take(out->map, key, option_value(spec, next)); i++; }
            else                   map_set(out->map, key, XS_TRUE_VAL);
            free(key);
        } else {
            char key[2] = { s[1], '\0' };
            if (!s[2] && next && next[0] != '-' && !spec_find(key, "flag")) {
                map_take(out->map, key, option_value(spec_find(key, "option"), next));
                i++;
            } else {
                map_set(out->map, key, XS_TRUE_VAL);
            }
        }
    }
    int at = 0;
    for (int i = 0; g_spec && i < g_spec->arr->len; i++) {
        XSMap *m = g_spec->arr->items[i]->map;
        const char *name = map_get_lit(m, "name")->s, *type = map_get_lit(m, "type")->s;
        if (strcmp(type, "positional") == 0) {
            map_set(out->map, name, at < rest->arr->len ? rest->arr->items[at] : XS_NULL_VAL);
            at++;
        } else if (!map_has(out->map, name)) {
            Value *d = map_get_lit(m, "default");
            map_set(out->map, name, d ? d : strcmp(type, "flag") == 0 ? XS_FALSE_VAL : XS_NULL_VAL);
        }
    }
    map_set(out->map, "args", rest);
    value_decref(rest);
    return out;
}

static Value *native_cli_flag(Interp *ig, Value **a, int n)       { (void)ig; return declare(a, n, "flag"); }
static Value *native_cli_option(Interp *ig, Value **a, int n)     { (void)ig; return declare(a, n, "option"); }
static Value *native_cli_positional(Interp *ig, Value **a, int n) { (void)ig; return declare(a, n, "positional"); }

Value *make_cli_module(void) {
    XSMap *m = map_new();
    map_take(m, "parse",      xs_native(native_cli_parse));
    map_take(m, "flag",       xs_native(native_cli_flag));
    map_take(m, "option",     xs_native(native_cli_option));
    map_take(m, "positional", xs_native(native_cli_positional));
    return xs_module(m);
}
