#include "transpiler/js.h"
#include "transpiler/js_runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <inttypes.h>
#include <math.h>

#include "core/strbuf.h"
#include "core/lexer.h"
#include "core/parser.h"
#include "core/ast.h"
#include "core/value.h"
#include "semantic/purity.h"
#include "transpiler/classes.h"

/* XS to JavaScript. An expression comes out as the text of a JS
   expression (ex); whatever of it needs statements in JS (a match, a
   loop, a return in the middle) goes in front of it first, and the
   operands already worked out by then are kept in temporaries so
   everything still happens in order. Nothing is wrapped in a function to
   make it an expression, so return, break, yield and await work wherever
   they're written.

   Where part of a program has to wait (tasks, channels, effects), the
   functions that may do so come out as JS generators, and calls to them
   as yield*; which ones those are is worked out first (find_waiting).
   The runtime is in js_runtime.c. */

static SB *O;             /* where statements go */
static int D;             /* how deep */

static char *fmt(const char *f, ...) {
    va_list ap, aq;
    va_start(ap, f);
    va_copy(aq, ap);
    int n = vsnprintf(NULL, 0, f, ap);
    va_end(ap);
    char *s = xs_malloc((size_t)n + 1);
    vsnprintf(s, (size_t)n + 1, f, aq);
    va_end(aq);
    return s;
}

/* a line of output */
static void out(const char *f, ...) {
    va_list ap, aq;
    va_start(ap, f);
    va_copy(aq, ap);
    int n = vsnprintf(NULL, 0, f, ap);
    va_end(ap);
    char *s = xs_malloc((size_t)n + 1);
    vsnprintf(s, (size_t)n + 1, f, aq);
    va_end(aq);
    sb_indent(O, D);
    sb_add(O, s);
    sb_addc(O, '\n');
    free(s);
}

static void sb_insert(SB *s, int at, const char *t) {
    int n = (int)strlen(t);
    sb_ensure(s, n);
    memmove(s->data + at + n, s->data + at, (size_t)(s->len - at));
    memcpy(s->data + at, t, (size_t)n);
    s->len += n;
    s->data[s->len] = '\0';
}

/* ---- what can't be done is said here, and nothing is emitted ---- */

static char g_refused[512];
static const char *g_file;

static void refuse(Node *n, const char *f, ...) {
    if (g_refused[0]) return;
    char what[360];
    va_list ap;
    va_start(ap, f);
    vsnprintf(what, sizeof what, f, ap);
    va_end(ap);
    const char *file = n && n->span.file ? n->span.file : g_file;
    if (n && n->span.line > 0)
        snprintf(g_refused, sizeof g_refused, "%s (%s:%d)", what, file ? file : "?", n->span.line);
    else snprintf(g_refused, sizeof g_refused, "%s", what);
}

/* ---- facts about names, gathered before anything is emitted ---- */

enum {
    N_FN = 1, N_VAR = 2, N_METHOD = 4, N_KEY = 8, N_TYPE = 16, N_ASSIGNED = 32,
    N_DELETED = 64, N_FN_WAITS = 128, N_METHOD_WAITS = 256, N_GEN = 512, N_DEP = 1024,
    N_USED = 2048, N_IMPORTED = 4096,
};
typedef struct Fact { char *name; int f; int live; struct Fact *next; } Fact;
#define N_BUCKETS 4096
static Fact *g_facts[N_BUCKETS];

static unsigned hash_name(const char *s) {
    unsigned h = 2166136261u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}
static Fact *fact(const char *name, int make) {
    Fact **b = &g_facts[hash_name(name) % N_BUCKETS];
    for (Fact *f = *b; f; f = f->next) if (strcmp(f->name, name) == 0) return f;
    if (!make) return NULL;
    Fact *f = xs_calloc(1, sizeof *f);
    f->name = xs_strdup(name);
    f->next = *b;
    *b = f;
    return f;
}
static void note(const char *name, int f) { if (name) fact(name, 1)->f |= f; }
static int known(const char *name, int f) {
    Fact *x = name ? fact(name, 0) : NULL;
    return x && (x->f & f);
}
static void facts_free(void) {
    for (int i = 0; i < N_BUCKETS; i++) {
        while (g_facts[i]) {
            Fact *f = g_facts[i];
            g_facts[i] = f->next;
            free(f->name);
            free(f);
        }
    }
}

static int g_waits;        /* something in the program waits */
static int g_multi;        /* an arm may resume more than once */
static int g_iter_waits;   /* a for loop may have to wait for its next value */
static int g_names;        /* functions keep their parameters' names */
static int g_own_ops;      /* a type defines an operator */
static int g_sched;        /* a function is on a schedule */

static int is_in(const char *const *l, const char *s) {
    for (int i = 0; s && l[i]; i++) if (strcmp(l[i], s) == 0) return 1;
    return 0;
}

/* a name list of the runtime's ("len *map ..."): 0 when name isn't in it,
   2 when it's one that may wait, else 1 */
static int rt_lists(const char *list, const char *name) {
    size_t n = strlen(name);
    for (const char *p = list; *p; ) {
        while (*p == ' ') p++;
        const char *e = p;
        while (*e && *e != ' ') e++;
        int star = *p == '*';
        if ((size_t)(e - p) == n + (size_t)star && strncmp(p + star, name, n) == 0) return star ? 2 : 1;
        p = e;
    }
    return 0;
}

static const JsModule *rt_module(const char *name) {
    for (int i = 0; js_rt_modules[i].name; i++)
        if (strcmp(js_rt_modules[i].name, name) == 0) return &js_rt_modules[i];
    return NULL;
}

/* files a `use` brings in, kept until the program is emitted */
typedef struct { char *path, *src; Node *prog; int busy; } UseMod;
static UseMod *g_uses;
static int g_n_uses, g_cap_uses;
static char g_dir[1024];

static void use_path(const char *path, char *buf, size_t cap) {
    if (path[0] == '/' || (path[0] && path[1] == ':') || !g_dir[0]) snprintf(buf, cap, "%s", path);
    else snprintf(buf, cap, "%s/%s", g_dir, path);
}
static void set_dir(const char *file) {
    const char *a = strrchr(file, '/'), *b = strrchr(file, '\\');
    if (b && (!a || b > a)) a = b;
    snprintf(g_dir, sizeof g_dir, "%.*s", a ? (int)(a - file) : 0, file);
    if (a == file) strcpy(g_dir, "/");
}
static int use_load(const char *path) {
    char full[2048];
    use_path(path, full, sizeof full);
    for (int i = 0; i < g_n_uses; i++) if (strcmp(g_uses[i].path, full) == 0) return i;
    FILE *f = fopen(full, "rb");
    if (!f) return -1;
    SB src;
    sb_init(&src);
    char buf[4096];
    for (size_t k; (k = fread(buf, 1, sizeof buf, f)) > 0; ) sb_addn(&src, buf, (int)k);
    fclose(f);
    UseMod m = {0};
    m.path = xs_strdup(full);
    m.src = sb_finish(&src);
    Lexer lex;
    lexer_init(&lex, m.src, m.path);
    TokenArray ta = lexer_tokenize(&lex);
    Parser p;
    parser_init(&p, &ta, m.path);
    m.prog = parser_parse(&p);
    int bad = !m.prog || p.had_error;
    token_array_free(&ta);
    comment_list_free(&lex.comments);
    if (bad) {
        if (m.prog) node_free(m.prog);
        free(m.path);
        free(m.src);
        return -1;
    }
    if (g_n_uses == g_cap_uses) {
        g_cap_uses = g_cap_uses ? g_cap_uses * 2 : 8;
        g_uses = xs_realloc(g_uses, (size_t)g_cap_uses * sizeof *g_uses);
    }
    g_uses[g_n_uses] = m;
    return g_n_uses++;
}

static void kids(Node *n, WvFn f, void *ud) {
    wv_children(n, f, ud);
    if ((VAL_TAG(n) == NODE_LET || VAL_TAG(n) == NODE_VAR) && n->let.contract) f(&n->let.contract, ud);
    if (VAL_TAG(n) == NODE_STRUCT_DECL)
        for (int i = 0; i < n->struct_decl.fields.len; i++)
            if (n->struct_decl.fields.items[i].val) f(&n->struct_decl.fields.items[i].val, ud);
    ParamList *pl = VAL_TAG(n) == NODE_FN_DECL ? &n->fn_decl.params :
                    VAL_TAG(n) == NODE_LAMBDA ? &n->lambda.params : NULL;
    for (int i = 0; pl && i < pl->len; i++)
        if (pl->items[i].contract) f(&pl->items[i].contract, ud);
}

static const char *last_part(const char *path) {
    const char *r = path;
    for (const char *p = path; *p; p++) if (*p == ':' || *p == '.') r = p + 1;
    return r;
}

static int takes_self(ParamList *pl) {
    return pl->len > 0 && pl->items[0].name && strcmp(pl->items[0].name, "self") == 0;
}

static const char *const g_triggers[] = { "bench", "example", "every", "cron", "delayed", "watch",
    "on_start", "on_exit", "on_signal", "on_panic", NULL };
static const char *const g_wrappers[] = { "memoize", "retry", "timed", "trace", NULL };

static const char *fn_wrapper(Node *fn) {
    for (int i = 0; i < fn->fn_decl.n_decorators; i++)
        if (is_in(g_wrappers, fn->fn_decl.decorators[i].name)) return fn->fn_decl.decorators[i].name;
    return NULL;
}

static void scan_params(ParamList *pl) {
    for (int i = 0; i < pl->len; i++) note(pl->items[i].name, N_VAR);
}
static void scan_methods(NodeList *l) {
    for (int i = 0; i < l->len; i++) {
        Node *m = l->items[i];
        if (!m || VAL_TAG(m) != NODE_FN_DECL || !m->fn_decl.name) continue;
        note(m->fn_decl.name, N_METHOD | (m->fn_decl.is_generator ? N_GEN : 0));
        if (strchr("+-*/%=!<>&|", m->fn_decl.name[0])) g_own_ops = 1;
    }
}

/* how often an arm can get to a resume: 2 is "maybe more than once" */
static int resumes(Node *n);
static void resumes_sum(Node **slot, void *ud) { *(int *)ud += resumes(*slot); }
static int resumes(Node *n) {
    if (!n) return 0;
    int k = 0;
    switch (VAL_TAG(n)) {
    case NODE_RESUME: return 1 + resumes(n->resume_.value);
    case NODE_IF: {
        int most = resumes(n->if_expr.else_branch), t = resumes(n->if_expr.then);
        if (t > most) most = t;
        k = resumes(n->if_expr.cond);
        for (int i = 0; i < n->if_expr.elif_conds.len; i++) k += resumes(n->if_expr.elif_conds.items[i]);
        for (int i = 0; i < n->if_expr.elif_thens.len; i++) {
            t = resumes(n->if_expr.elif_thens.items[i]);
            if (t > most) most = t;
        }
        return k + most;
    }
    case NODE_MATCH: {
        int most = 0;
        k = resumes(n->match.subject);
        for (int i = 0; i < n->match.arms.len; i++) {
            int t = resumes(n->match.arms.items[i].body) + resumes(n->match.arms.items[i].guard);
            if (t > most) most = t;
        }
        return k + most;
    }
    case NODE_HANDLE: return resumes(n->handle.expr);
    case NODE_FOR: case NODE_WHILE: case NODE_LOOP: case NODE_LIST_COMP: case NODE_MAP_COMP:
    case NODE_LAMBDA: case NODE_FN_DECL: case NODE_SPAWN: case NODE_DEFER:
        kids(n, resumes_sum, &k);
        return k ? 2 : 0;
    default:
        kids(n, resumes_sum, &k);
        return k;
    }
}

static void scan_dep(Node **slot, void *ud) {
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_IDENT) note(n->ident.name, N_DEP);
    kids(n, scan_dep, ud);
}

/* ud is the type a function is a method of, if any */
static void scan(Node **slot, void *ud) {
    Node *n = *slot;
    if (!n) return;
    NodeList *methods = NULL;
    switch (VAL_TAG(n)) {
    case NODE_FN_DECL:
        scan_params(&n->fn_decl.params);
        if (!ud) note(n->fn_decl.name, N_FN | (n->fn_decl.is_generator ? N_GEN : 0));
        for (int i = 0; i < n->fn_decl.n_decorators; i++)
            if (is_in(g_triggers, n->fn_decl.decorators[i].name)) g_sched = 1;
        break;
    case NODE_LAMBDA: scan_params(&n->lambda.params); break;
    case NODE_TAG_DECL: scan_params(&n->tag_decl.params); note(n->tag_decl.name, N_FN); break;
    case NODE_LET: case NODE_VAR: note(n->let.name, N_VAR); break;
    case NODE_CONST: note(n->const_.name, N_VAR); break;
    case NODE_PAT_IDENT: note(n->pat_ident.name, N_VAR); break;
    case NODE_PAT_CAPTURE: note(n->pat_capture.name, N_VAR); break;
    case NODE_PAT_SLICE: note(n->pat_slice.rest, N_VAR); break;
    case NODE_PAT_MAP:
        for (int i = 0; i < n->pat_map.nfields; i++) note(n->pat_map.keys[i], N_VAR);
        break;
    case NODE_PAT_STRUCT:
        for (int i = 0; i < n->pat_struct.fields.len; i++) note(n->pat_struct.fields.items[i].key, N_VAR);
        break;
    case NODE_WITH: note(n->with_.name, N_VAR); break;
    case NODE_STRUCT_DECL: note(n->struct_decl.name, N_TYPE); break;
    case NODE_ENUM_DECL: note(n->enum_decl.name, N_TYPE); break;
    case NODE_CLASS_DECL: note(n->class_decl.name, N_TYPE); methods = &n->class_decl.members; break;
    case NODE_IMPL_DECL: methods = &n->impl_decl.members; break;
    case NODE_TRAIT_DECL: methods = &n->trait_decl.methods; break;
    case NODE_ACTOR_DECL: note(n->actor_decl.name, N_TYPE); methods = &n->actor_decl.methods; break;
    case NODE_ASSIGN: {
        Node *t = n->assign.target;
        if (VAL_TAG(t) == NODE_IDENT) note(t->ident.name, N_ASSIGNED);
        if (VAL_TAG(t) == NODE_FIELD) note(t->field.name, N_KEY);
        if (VAL_TAG(t) == NODE_INDEX && t->index.index && VAL_TAG(t->index.index) == NODE_LIT_STRING)
            note(t->index.index->lit_string.sval, N_KEY);
        if (VAL_TAG(t) == NODE_LIT_TUPLE || VAL_TAG(t) == NODE_LIT_ARRAY)
            for (int i = 0; i < t->lit_array.elems.len; i++) {
                Node *e = t->lit_array.elems.items[i];
                if (VAL_TAG(e) == NODE_IDENT) note(e->ident.name, N_ASSIGNED);
                if (VAL_TAG(e) == NODE_FIELD) note(e->field.name, N_KEY);
            }
        break;
    }
    case NODE_DEL: note(n->del_.name, N_DELETED | N_ASSIGNED); break;
    case NODE_LIT_MAP:
        for (int i = 0; i < n->lit_map.keys.len; i++) {
            Node *k = n->lit_map.keys.items[i];
            if (k && VAL_TAG(k) == NODE_IDENT) note(k->ident.name, N_KEY);
            if (k && VAL_TAG(k) == NODE_LIT_STRING) note(k->lit_string.sval, N_KEY);
        }
        break;
    case NODE_STRUCT_INIT:
        for (int i = 0; i < n->struct_init.fields.len; i++) note(n->struct_init.fields.items[i].key, N_KEY);
        break;
    case NODE_CALL: if (n->call.kwargs.len) g_names = 1; break;
    case NODE_METHOD_CALL:
        if (n->method_call.kwargs.len) g_names = 1;
        break;
    case NODE_IMPORT: {
        const JsModule *m = n->import.nparts ? rt_module(n->import.path[0]) : NULL;
        if (m) note(m->name, N_IMPORTED);
        if (m && m->waits) g_waits = 1;
        if (m && strcmp(m->name, "reflect") == 0) g_names = 1;
        note(n->import.alias, N_VAR);
        for (int i = 0; i < n->import.nitems; i++) note(n->import.items[i], N_VAR);
        break;
    }
    case NODE_USE:
        if (n->use_.path && !n->use_.is_plugin) {
            int had = g_n_uses, k = use_load(n->use_.path);
            if (k >= had) {
                char dir[sizeof g_dir];
                memcpy(dir, g_dir, sizeof dir);
                set_dir(g_uses[k].path);
                Node *p = g_uses[k].prog;
                purity_analyze(p);
                scan(&p, NULL);
                memcpy(g_dir, dir, sizeof dir);
            }
        }
        for (int i = 0; i < n->use_.nnames; i++)
            if (n->use_.name_aliases && n->use_.name_aliases[i] &&
                strcmp(n->use_.name_aliases[i], n->use_.names[i]) != 0)
                note(n->use_.name_aliases[i], N_VAR);
        break;
    case NODE_BIND: note(n->bind_decl.name, N_VAR | N_ASSIGNED); scan_dep(&n->bind_decl.expr, NULL); break;
    case NODE_IDENT:
        if (n->ident.name && (!strcmp(n->ident.name, "channel") || !strcmp(n->ident.name, "select"))) {
            g_waits = 1;
            note(n->ident.name, N_USED);
        }
        if (n->ident.name && strcmp(n->ident.name, "__pure?") == 0) note(n->ident.name, N_USED);
        break;
    case NODE_HANDLE:
        g_waits = 1;
        for (int i = 0; i < n->handle.arms.len; i++) {
            scan_params(&n->handle.arms.items[i].params);
            if (resumes(n->handle.arms.items[i].body) > 1) g_multi = 1;
        }
        break;
    case NODE_PERFORM: case NODE_AWAIT: case NODE_SPAWN: case NODE_NURSERY: case NODE_SEND_EXPR:
        g_waits = 1;
        break;
    default: break;
    }
    if (methods) scan_methods(methods);
    kids(n, scan, methods ? n : NULL);
}

/* ---- which functions may wait ---- */

static int method_waits(const char *m) {
    if (known(m, N_METHOD_WAITS | N_FN_WAITS | N_KEY)) return 1;
    int k = rt_lists(js_rt_methods, m);
    return k == 2 || (k == 0 && !known(m, N_METHOD | N_FN | N_GEN));
}

static int iter_waits(Node *it) {
    if (!g_iter_waits || !it) return 0;
    switch (VAL_TAG(it)) {
    case NODE_RANGE: case NODE_LIT_ARRAY: case NODE_LIT_MAP: case NODE_LIT_STRING: case NODE_INTERP_STRING:
    case NODE_LIST_COMP: case NODE_MAP_COMP: case NODE_LIT_TUPLE: return 0;
    default: return 1;
    }
}

/* the standard module a name stands for, by what the program imports */
static struct { const char *name; const JsModule *mod; } g_mods[128];
static int g_n_mods;
static const JsModule *mod_named(const char *name) {
    for (int i = 0; name && i < g_n_mods; i++) if (strcmp(g_mods[i].name, name) == 0) return g_mods[i].mod;
    return NULL;
}
static void scan_mods(Node **slot, void *ud) {
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_IMPORT && n->import.nparts == 1 && g_n_mods < 128 && n->import.nitems == 0) {
        const JsModule *m = rt_module(n->import.path[0]);
        if (m) {
            g_mods[g_n_mods].name = n->import.alias ? n->import.alias : n->import.path[0];
            g_mods[g_n_mods++].mod = m;
        }
    }
    kids(n, scan_mods, ud);
}

static int call_waits(Node *n) {
    if (!g_waits) return 0;
    if (VAL_TAG(n) == NODE_METHOD_CALL) {
        Node *o = n->method_call.obj;
        const JsModule *m = o && VAL_TAG(o) == NODE_IDENT ? mod_named(o->ident.name) : NULL;
        return m ? rt_lists(m->names, n->method_call.method) != 1 : method_waits(n->method_call.method);
    }
    Node *c = n->call.callee;
    if (c && VAL_TAG(c) == NODE_SCOPE && c->scope.nparts > 1)
        return !known(c->scope.parts[0], N_TYPE) ||
               known(c->scope.parts[c->scope.nparts - 1], N_METHOD_WAITS | N_KEY);
    if (!c || VAL_TAG(c) != NODE_IDENT) return 1;
    const char *f = c->ident.name;
    if (known(f, N_VAR | N_ASSIGNED)) return 1;
    if (known(f, N_FN)) return known(f, N_FN_WAITS);
    if (known(f, N_TYPE)) return known("init", N_METHOD_WAITS) || known("new", N_METHOD_WAITS);
    return rt_lists(js_rt_builtins, f) != 1 && strcmp(f, "__xs_fmt") != 0;
}

static int op_waits(const char *op) {
    return g_own_ops && (known(op, N_METHOD_WAITS) || (strcmp(op, "!=") == 0 && known("==", N_METHOD_WAITS)));
}

static int node_waits(Node *n) {
    switch (VAL_TAG(n)) {
    case NODE_PERFORM: case NODE_AWAIT: case NODE_NURSERY: case NODE_HANDLE: case NODE_RESUME:
    case NODE_PAUSE: case NODE_YIELD: return 1;
    case NODE_SEND_EXPR: return known("handle", N_METHOD_WAITS);
    case NODE_WITH: return known("close", N_METHOD_WAITS | N_KEY);
    case NODE_CALL: case NODE_METHOD_CALL: return call_waits(n);
    case NODE_BINOP: return op_waits(n->binop.op);
    case NODE_FOR: return iter_waits(n->for_loop.iter);
    case NODE_SPREAD: return iter_waits(n->spread.expr);
    case NODE_LIST_COMP:
        for (int i = 0; i < n->list_comp.clause_iters.len; i++)
            if (iter_waits(n->list_comp.clause_iters.items[i])) return 1;
        return 0;
    case NODE_MAP_COMP:
        for (int i = 0; i < n->map_comp.clause_iters.len; i++)
            if (iter_waits(n->map_comp.clause_iters.items[i])) return 1;
        return 0;
    default: return 0;
    }
}

static void waits_walk(Node **slot, void *ud) {
    Node *n = *slot;
    if (!n || *(int *)ud) return;
    switch (VAL_TAG(n)) {
    case NODE_FN_DECL: case NODE_LAMBDA: case NODE_SPAWN: case NODE_TAG_DECL: case NODE_CLASS_DECL:
    case NODE_IMPL_DECL: case NODE_TRAIT_DECL: case NODE_ACTOR_DECL: return;
    default: break;
    }
    if (node_waits(n)) { *(int *)ud = 1; return; }
    kids(n, waits_walk, ud);
}
static int waits(Node *n) {
    int r = 0;
    if (g_waits && n) waits_walk(&n, &r);
    return r;
}
static int fn_waits(ParamList *pl, Node *body) {
    for (int i = 0; i < pl->len; i++)
        if (waits(pl->items[i].default_val) || waits(pl->items[i].contract)) return 1;
    return waits(body);
}

static void waiting_methods(NodeList *l, int *more) {
    for (int i = 0; i < l->len; i++) {
        Node *m = l->items[i];
        if (!m || VAL_TAG(m) != NODE_FN_DECL || !m->fn_decl.name || m->fn_decl.is_generator) continue;
        if (!known(m->fn_decl.name, N_METHOD_WAITS) && fn_waits(&m->fn_decl.params, m->fn_decl.body)) {
            note(m->fn_decl.name, N_METHOD_WAITS);
            *more = 1;
        }
    }
}
static void waiting(Node **slot, void *ud) {
    Node *n = *slot;
    int *more = ud;
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_FN_DECL:
        if (!n->fn_decl.name) break;
        if (n->fn_decl.is_generator) {
            if (!g_iter_waits && fn_waits(&n->fn_decl.params, n->fn_decl.body)) g_iter_waits = *more = 1;
        } else if (!known(n->fn_decl.name, N_FN_WAITS) &&
                   (fn_wrapper(n) || fn_waits(&n->fn_decl.params, n->fn_decl.body))) {
            note(n->fn_decl.name, N_FN_WAITS);
            *more = 1;
        }
        break;
    case NODE_TAG_DECL:
        if (!known(n->tag_decl.name, N_FN_WAITS)) { note(n->tag_decl.name, N_FN_WAITS); *more = 1; }
        break;
    case NODE_CLASS_DECL: waiting_methods(&n->class_decl.members, more); break;
    case NODE_IMPL_DECL:  waiting_methods(&n->impl_decl.members, more); break;
    case NODE_TRAIT_DECL: waiting_methods(&n->trait_decl.methods, more); break;
    case NODE_ACTOR_DECL: waiting_methods(&n->actor_decl.methods, more); break;
    default: break;
    }
    kids(n, waiting, ud);
}
static void find_waiting(Node *program) {
    if (!g_waits) return;
    g_iter_waits = known("channel", N_USED);
    for (int more = 1; more; ) {
        more = 0;
        waiting(&program, &more);
        for (int i = 0; i < g_n_uses; i++) waiting(&g_uses[i].prog, &more);
    }
}

/* ---- functions and names being emitted ---- */

typedef struct {
    const char *label;
    char *js;              /* its JS label */
    char *val;             /* what `break v` sets, or NULL */
    int used_label;
} Loop;

typedef struct Fn {
    struct Fn *up;
    int level;
    int gen;               /* comes out as a JS generator */
    int inlined;           /* a handle or nursery body: return and break leave it */
    int replay;            /* may be run again up to where an effect was performed */
    int arm;               /* a handler arm */
    int trys;              /* try, with and loops open: no tail resume in one */
    int defers;
    int temps, needs_r;
    Loop loops[64];
    int n_loops;
    char **names;
    int n_names, cap_names;
} Fn;
static Fn *F;

enum { B_VAR, B_FN, B_TYPE, B_ENUM, B_MOD, B_STATE, B_SUPER, B_NONE };
typedef struct {
    char *name, *js;
    int kind;
    Node *decl;            /* a fn's, type's or enum's */
    const JsModule *mod;
    Fn *fn;                /* whose local it is */
    int fixed;             /* never assigned */
    int shared;            /* a closure uses it too, and it changes */
    int pending;           /* a later declaration in this scope fills it */
    Node *more[7];         /* further fns of the name */
    char *more_js[7];
    int n_more;
    int prev;
} Bind;
static Bind *g_b;
static int g_nb, g_capb;
static int g_heads[N_BUCKETS];
static int g_floor;        /* names below are another file's */

static Bind *lookup(const char *name) {
    for (int i = g_heads[hash_name(name) % N_BUCKETS]; i >= g_floor; i = g_b[i].prev)
        if (strcmp(g_b[i].name, name) == 0) return &g_b[i];
    return NULL;
}
static void scope_pop(int mark) {
    while (g_nb > mark) {
        Bind *b = &g_b[--g_nb];
        g_heads[hash_name(b->name) % N_BUCKETS] = b->prev;
        free(b->name);
        free(b->js);
        for (int i = 0; i < b->n_more; i++) free(b->more_js[i]);
    }
}

static const char *const g_reserved[] = {
    "break", "case", "catch", "class", "const", "continue", "debugger", "default", "delete", "do", "else",
    "enum", "export", "extends", "false", "finally", "for", "function", "if", "import", "in", "instanceof",
    "new", "null", "return", "super", "switch", "this", "throw", "true", "try", "typeof", "var", "void",
    "while", "with", "yield", "let", "static", "await", "implements", "interface", "package", "private",
    "protected", "public", "arguments", "eval", "undefined", "NaN", "Infinity", NULL
};

/* a JS name no name in sight has; it stays taken until the function ends */
static char *js_name(const char *name) {
    char *js = xs_strdup(name);
    for (char *p = js; *p; p++) if (*p == '?' || *p == '<' || *p == '>') *p = '_';
    if (is_in(g_reserved, js)) { char *t = fmt("%s$", js); free(js); js = t; }
    char *base = xs_strdup(js);
    for (int k = 1; ; k++) {
        Fact *f = fact(js, 1);
        if (!f->live) {
            f->live = 1;
            break;
        }
        free(js);
        js = fmt("%s$%d", base, k);
    }
    free(base);
    if (F->n_names == F->cap_names) {
        F->cap_names = F->cap_names ? F->cap_names * 2 : 8;
        F->names = xs_realloc(F->names, (size_t)F->cap_names * sizeof(char *));
    }
    F->names[F->n_names++] = xs_strdup(js);
    return js;
}

static Bind *bind_as(const char *name, char *js, int kind, Node *decl) {
    if (g_nb == g_capb) {
        g_capb = g_capb ? g_capb * 2 : 256;
        g_b = xs_realloc(g_b, (size_t)g_capb * sizeof *g_b);
    }
    Bind *b = &g_b[g_nb];
    memset(b, 0, sizeof *b);
    b->name = xs_strdup(name);
    b->js = js;
    b->kind = kind;
    b->decl = decl;
    b->fn = F;
    b->fixed = !known(name, N_ASSIGNED);
    unsigned h = hash_name(name) % N_BUCKETS;
    b->prev = g_heads[h];
    g_heads[h] = g_nb++;
    return b;
}
static Bind *declare(const char *name, int kind, Node *decl) { return bind_as(name, js_name(name), kind, decl); }

static char *temp(void) { F->temps++; return fmt("$_%d", F->temps); }

static void fn_push(Fn *f, int gen) {
    memset(f, 0, sizeof *f);
    f->up = F;
    f->level = F ? F->level + 1 : 0;
    f->gen = gen;
    F = f;
}
static void fn_pop(void) {
    for (int i = 0; i < F->n_names; i++) {
        fact(F->names[i], 1)->live = 0;
        free(F->names[i]);
    }
    free(F->names);
    F = F->up;
}

/* ---- text ---- */

/* how many bytes of UTF-8 start at p, as a strict decoder takes them; 0
   for a byte that isn't, which the runtime keeps as U+DC00 + the byte */
static int utf8_seq(const unsigned char *p) {
    int n = p[0] >= 0xc2 && p[0] < 0xe0 ? 2 : p[0] >= 0xe0 && p[0] < 0xf0 ? 3 : p[0] >= 0xf0 && p[0] < 0xf5 ? 4 : 0;
    for (int k = 1; k < n; k++) if ((p[k] & 0xc0) != 0x80) return 0;
    if ((p[0] == 0xe0 && p[1] < 0xa0) || (p[0] == 0xed && p[1] >= 0xa0) ||
        (p[0] == 0xf0 && p[1] < 0x90) || (p[0] == 0xf4 && p[1] >= 0x90)) return 0;
    return n;
}

/* a byte from 0x80 up: copied when it starts a character, escaped when not */
static const unsigned char *high_byte(SB *s, const unsigned char *p) {
    int n = utf8_seq(p);
    if (n) { sb_addn(s, (const char *)p, n); return p + n - 1; }
    char b[8];
    snprintf(b, sizeof b, "\\udc%02x", *p);
    sb_add(s, b);
    return p;
}

static char *str_lit(const char *v) {
    SB s;
    sb_init(&s);
    sb_addc(&s, '"');
    for (const unsigned char *p = (const unsigned char *)(v ? v : ""); *p; p++) {
        if (*p == '"' || *p == '\\') { sb_addc(&s, '\\'); sb_addc(&s, (char)*p); }
        else if (*p == '\n') sb_add(&s, "\\n");
        else if (*p == '\t') sb_add(&s, "\\t");
        else if (*p == '\r') sb_add(&s, "\\r");
        else if (*p < 32 || *p == 127) { char b[8]; snprintf(b, sizeof b, "\\x%02x", *p); sb_add(&s, b); }
        else if (*p >= 0x80) p = high_byte(&s, p);
        else sb_addc(&s, (char)*p);
    }
    sb_addc(&s, '"');
    return sb_finish(&s);
}

static int is_word(const char *s) {
    if (!*s || (*s >= '0' && *s <= '9')) return 0;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_' ||
              (unsigned char)*s >= 128)) return 0;
    return 1;
}
/* a property name in an object literal; __proto__ would set the prototype */
static char *prop(const char *name) {
    if (strcmp(name, "__proto__") == 0) return xs_strdup("[\"__proto__\"]");
    return is_word(name) ? xs_strdup(name) : str_lit(name);
}
static char *dot(const char *obj, const char *name) {
    if (is_word(name)) return fmt("%s.%s", obj, name);
    char *q = str_lit(name), *r = fmt("%s[%s]", obj, q);
    free(q);
    return r;
}

static char *int_lit(int64_t v) {
    if (v > 9007199254740991LL || v < -9007199254740991LL) return fmt(v < 0 ? "(%" PRId64 "n)" : "%" PRId64 "n", v);
    return fmt(v < 0 ? "(%" PRId64 ")" : "%" PRId64, v);
}
static char *float_lit(double v) {
    if (v != v) return xs_strdup("NaN");
    if (v - v != 0) return xs_strdup(v < 0 ? "(-Infinity)" : "Infinity");
    char b[64];
    for (int p = 1; p <= 17; p++) {
        snprintf(b, sizeof b, "%.*g", p, v);
        if (strtod(b, NULL) == v) break;
    }
    if (v == floor(v)) return fmt("new $F(%s)", b);
    return fmt(v < 0 ? "(%s)" : "%s", b);
}

/* ---- expressions ---- */

typedef struct { int k; const char *v; } Dest;
enum { TO_NOTHING, TO_RETURN, TO_VAR };
static const Dest NOWHERE = { TO_NOTHING, NULL };
static const Dest RESULT = { TO_RETURN, NULL };

static char *ex(Node *n);
static void st(Node *n, Dest d);
static void block(Node *n, Dest d);
static char *fn_text(const char *name, ParamList *pl, Node *body, int gen, int xs_gen, Node *who);

static void finish(Dest d, char *e) {
    size_t n = strlen(e);
    if (d.k == TO_RETURN) {
        out("return %s;", e);
    } else if (d.k == TO_VAR) {
        if (strcmp(d.v, e) != 0) out("%s = %s;", d.v, e);
    } else if (strcmp(e, "null") != 0 && !(n > 2 && e[0] == '$' && e[1] == '_' && strspn(e + 2, "0123456789") == n - 2)) {
        if (strncmp(e, "function", 8) == 0 || e[0] == '{') out("(%s);", e);
        else out("%s;", e);
    }
    free(e);
}

/* text that says the same thing however much happens before it's read */
static int is_stable(Node *n, const char *e) {
    if (e[0] == '$' && e[1] == '_' && strspn(e + 2, "0123456789") == strlen(e + 2)) return 1;
    if (!n) return 0;
    switch (VAL_TAG(n)) {
    case NODE_LIT_INT: case NODE_LIT_FLOAT: case NODE_LIT_STRING: case NODE_LIT_BOOL: case NODE_LIT_NULL:
    case NODE_LIT_BIGINT: case NODE_LIT_CHAR: return 1;
    case NODE_IDENT: {
        if (!n->ident.name) return 1;
        Bind *b = lookup(n->ident.name);
        return (!b || (b->fixed && b->kind != B_STATE)) && strncmp(e, "$L", 2) != 0;
    }
    default: return 0;
    }
}

static char *spill_at(int at, char *e) {
    char *t = temp(), *line;
    SB s;
    sb_init(&s);
    sb_indent(&s, D);
    line = fmt("%s = %s;\n", t, e);
    sb_add(&s, line);
    sb_insert(O, at, s.data);
    free(line);
    free(s.data);
    free(e);
    return t;
}
static char *spill(char *e) { return spill_at(O->len, e); }

/* the operands in order: whatever one of them needs put in front goes
   after the ones before it have been worked out */
static void operands(Node **ns, int n, char **e, int all) {
    int done = 0;
    for (int i = 0; i < n; i++) {
        int at = O->len;
        e[i] = ex(ns[i]);
        int moved = O->len != at;
        if (all && strstr(e[i], "yield")) { e[i] = spill(e[i]); moved = 1; }
        if (!moved) continue;
        for (int j = done; j < i; j++) {
            if (is_stable(ns[j], e[j])) continue;
            int before = O->len;
            if (strncmp(e[j], "...", 3) == 0) {
                char *t = spill_at(at, xs_strdup(e[j] + 3));
                free(e[j]);
                e[j] = fmt("...%s", t);
                free(t);
            } else e[j] = spill_at(at, e[j]);
            at += O->len - before;
        }
        done = i;
    }
}
static char *join(char **e, int n) {
    SB s;
    sb_init(&s);
    for (int i = 0; i < n; i++) {
        if (i) sb_add(&s, ", ");
        sb_add(&s, e[i]);
        free(e[i]);
    }
    return sb_finish(&s);
}

/* in code that may be run again, the locals a closure may have changed */
static char *shared_locals(void) {
    SB a;
    sb_init(&a);
    int from = g_nb;
    while (from > 0 && g_b[from - 1].fn == F) from--;
    for (int i = from; i < g_nb; i++)
        if (g_b[i].shared && !g_b[i].pending) {
            if (a.len) sb_add(&a, ", ");
            sb_add(&a, g_b[i].js);
        }
    if (!a.len) return xs_strdup("");
    char *r = fmt(", () => [%s], ($s) => { [%s] = $s; }", a.data, a.data);
    free(a.data);
    return r;
}
/* something that isn't just this function's locals, kept from being done
   twice when the code is run again (see 05_m in the runtime) */
static char *once(char *e) {
    if (!F->replay) return e;
    char *l = shared_locals(), *r = fmt(e[0] == '{' ? "$L(() => (%s)%s)" : "$L(() => %s%s)", e, l);
    free(l);
    free(e);
    return r;
}
static int strict(void) { return F->replay; }
/* an operand of something that goes through once: no yield in its text */
static char *plain(Node *n) {
    char *e = ex(n);
    return F->replay && strstr(e, "yield") ? spill(e) : e;
}

/* a call that may hand back a generator to run */
static char *maybe_wait(char *e) {
    char *r;
    if (F->replay) {
        char *l = shared_locals();
        r = fmt("(yield* $W(() => %s%s))", e, l);
        free(l);
    } else {
        F->needs_r = 1;
        r = fmt("($isg($r = %s) ? yield* $r : $r)", e);
    }
    free(e);
    return r;
}
static char *done_call(char *e, int may_wait) { return may_wait && F->gen ? maybe_wait(e) : once(e); }

static Bind *resolve(const char *name) {
    Bind *b = lookup(name);
    if (b && b->fn != F && !b->fixed && b->fn->replay) b->shared = 1;
    return b;
}

static char *load_name(Node *n, const char *name) {
    if (strcmp(name, XS_MISSING_ARG) == 0) return xs_strdup("undefined");
    Bind *b = resolve(name);
    if (!b) {
        if (rt_lists(js_rt_builtins, name)) return dot("$bi", name);
        if (strcmp(name, "super") == 0) refuse(n, "super outside a class with a base");
        else refuse(n, rt_lists(js_rt_unsupported, name) ? "the builtin %s" : "the name %s, which isn't defined", name);
        return xs_strdup("null");
    }
    if (b->kind == B_NONE) return xs_strdup("null");
    if (b->kind == B_FN && b->n_more) {
        SB s;
        sb_init(&s);
        sb_add(&s, "$over([");
        for (int i = -1; i < b->n_more; i++) {
            ParamList *pl = &(i < 0 ? b->decl : b->more[i])->fn_decl.params;
            int rest = pl->len && pl->items[pl->len - 1].variadic;
            char *t = fmt("%s[%s, %d]", i < 0 ? "" : ", ", i < 0 ? b->js : b->more_js[i], rest ? -1 : pl->len);
            sb_add(&s, t);
            free(t);
        }
        sb_add(&s, "])");
        return sb_finish(&s);
    }
    char *r = xs_strdup(b->js);
    if (known(name, N_DELETED)) { char *t = fmt("$live(%s, \"%s\")", r, name); free(r); r = t; }
    if (F->replay && !b->fixed && b->fn != F) r = once(r);
    return r;
}

/* what `x = v` does beyond the assignment: reactive values that use x */
static char *root_name(Node *n) {
    while (n) {
        if (VAL_TAG(n) == NODE_INDEX) n = n->index.obj;
        else if (VAL_TAG(n) == NODE_FIELD) n = n->field.obj;
        else break;
    }
    if (!n || VAL_TAG(n) != NODE_IDENT || !known(n->ident.name, N_DEP)) return NULL;
    Bind *b = lookup(n->ident.name);
    return b ? b->js : NULL;
}
static char *notify(Node *target, char *e) {
    char *js = root_name(target);
    if (!js) return e;
    char *r = fmt("$hit(%s, \"%s\")", e, js);
    free(e);
    return r;
}

static int is_comparison(const char *op) {
    static const char *const ops[] = { "==", "!=", "<", ">", "<=", ">=", "is", "in", "not in", NULL };
    return is_in(ops, op);
}
/* expressions that only ever give a JS boolean */
static int is_boolean(Node *n) {
    switch (VAL_TAG(n)) {
    case NODE_LIT_BOOL: return 1;
    case NODE_UNARY: return n->unary.op[0] == '!' || strcmp(n->unary.op, "not") == 0;
    case NODE_BINOP:
        if (is_comparison(n->binop.op)) return !known(n->binop.op, N_METHOD);
        return (!strcmp(n->binop.op, "and") || !strcmp(n->binop.op, "or") ||
                !strcmp(n->binop.op, "&&") || !strcmp(n->binop.op, "||")) &&
               is_boolean(n->binop.left) && is_boolean(n->binop.right);
    default: return 0;
    }
}
/* as a JS condition */
static char *test(Node *n) {
    char *e = ex(n);
    if (is_boolean(n)) return e;
    char *r = fmt("$t(%s)", e);
    free(e);
    return r;
}

/* runs f with statements going to a buffer of their own; gives its text
   ("" for none) and leaves the expression in *e */
static char *apart(char *(*f)(Node *), Node *n, char **e, int deeper) {
    SB s, *o = O;
    sb_init(&s);
    O = &s;
    D += deeper;
    *e = f(n);
    D -= deeper;
    O = o;
    return sb_finish(&s);
}

static char *cond_op(Node *n) {
    const char *op = n->binop.op;
    int is_and = op[0] == 'a' || op[0] == '&', is_or = op[0] == 'o' || op[0] == '|';
    const char *own = is_and ? "&&" : "||";
    int user = !strcmp(op, "??") ? 0 : known(own, N_METHOD);
    char *l = ex(n->binop.left), *r, *res;
    char *pre = apart(ex, n->binop.right, &r, 1);
    if (user) {
        char *t = spill(l);
        out("if ($uop(\"%s\", %s)) {", own, t);
        sb_add(O, pre);
        D++;
        char *c = fmt("$uop(\"%s\", %s)(%s, %s)", own, t, t, r);
        out("%s = %s;", t, c = done_call(c, op_waits(own)));
        free(c);
        D--;
        out("} else if (%s$t(%s)) {", is_and ? "" : "!", t);
        char *r2, *pre2 = apart(ex, n->binop.right, &r2, 1);
        sb_add(O, pre2);
        D++;
        out("%s = %s;", t, r2);
        D--;
        out("}");
        free(pre); free(pre2); free(r); free(r2);
        return t;
    }
    if (!*pre) {
        if (!is_and && !is_or) res = fmt("(%s ?? %s)", l, r);
        else if (is_boolean(n->binop.left)) res = fmt("(%s %s %s)", l, own, r);
        else {
            char *t = is_stable(n->binop.left, l) ? xs_strdup(l) : temp();
            char *set = strcmp(t, l) == 0 ? xs_strdup(l) : fmt("%s = %s", t, l);
            res = is_and ? fmt("($t(%s) ? %s : %s)", set, r, t) : fmt("($t(%s) ? %s : %s)", set, t, r);
            free(t);
            free(set);
        }
        free(l); free(r); free(pre);
        return res;
    }
    char *t = spill(l);
    if (is_and) out("if ($t(%s)) {", t);
    else if (is_or) out("if (!$t(%s)) {", t);
    else out("if (%s == null) {", t);
    sb_add(O, pre);
    D++;
    out("%s = %s;", t, r);
    D--;
    out("}");
    free(pre);
    free(r);
    return t;
}

static const char *alias_of(const char *name) {
    static const char *from[256], *to[256];
    static int n;
    if (!name) { n = 0; return NULL; }
    const char *eq = strchr(name, '=');
    if (eq) {
        if (n < 256) {
            char *k = fmt("%.*s", (int)(eq - name), name);
            fact(k, 1);
            from[n] = fact(k, 1)->name;
            fact(eq + 1, 1);
            to[n++] = fact(eq + 1, 1)->name;
            free(k);
        }
        return NULL;
    }
    for (int hops = 0; hops < 16; hops++) {
        int i = n - 1;
        while (i >= 0 && strcmp(from[i], name) != 0) i--;
        if (i < 0) break;
        name = to[i];
    }
    return name;
}

/* the type a name in `is`, `as` or a pattern means */
static char *type_text(const char *name) {
    name = alias_of(name);
    /* what's written out after a type alias: (int, int), [str], map<..> */
    if (name[0] == '(') name = "tuple";
    else if (name[0] == '[') name = "array";
    else if (strncmp(name, "map<", 4) == 0) name = "map";
    else if (strncmp(name, "fn(", 3) == 0) name = "fn";
    return str_lit(last_part(name));
}

static char *binop_text(Node *n, const char *op, char *l, char *r) {
    static const struct { const char *op, *fn; } fns[] = {
        {"+", "$add"}, {"-", "$sub"}, {"*", "$mul"}, {"/", "$div"}, {"%", "$mod"}, {"**", "$pow"},
        {"//", "$fdiv"}, {"++", "$cat"}, {"==", "$eq"}, {"!=", "$ne"}, {"<", "$lt"}, {">", "$gt"},
        {"<=", "$le"}, {">=", "$ge"}, {"<=>", "$cmp"}, {"in", "$in"}, {"not in", "!$in"}, {NULL, NULL}
    };
    char *res = NULL;
    for (int i = 0; fns[i].op; i++)
        if (strcmp(fns[i].op, op) == 0) res = fmt("%s(%s, %s)", fns[i].fn, l, r);
    if (!res) {
        if (!strcmp(op, "&") || !strcmp(op, "|") || !strcmp(op, "^") || !strcmp(op, "<<") || !strcmp(op, ">>"))
            res = fmt("$bit(\"%s\", %s, %s)", op, l, r);
        else { refuse(n, "the operator %s", op); res = xs_strdup("null"); }
    }
    free(l);
    free(r);
    if (g_own_ops && (known(op, N_METHOD) || (!strcmp(op, "!=") && known("==", N_METHOD)))) return done_call(res, op_waits(op));
    /* these look inside what they're given */
    if (F->replay && (!strcmp(op, "==") || !strcmp(op, "!=") || !strcmp(op, "++") || !strcmp(op, "in") || !strcmp(op, "not in")))
        return once(res);
    return res;
}

static char *binop(Node *n) {
    const char *op = n->binop.op;
    if (!strcmp(op, "and") || !strcmp(op, "or") || !strcmp(op, "&&") || !strcmp(op, "||") || !strcmp(op, "??"))
        return cond_op(n);
    if (!strcmp(op, "is")) {
        Node *t = n->binop.right;
        const char *name = !t ? "null" : VAL_TAG(t) == NODE_IDENT ? t->ident.name :
            VAL_TAG(t) == NODE_LIT_STRING ? t->lit_string.sval :
            VAL_TAG(t) == NODE_SCOPE ? t->scope.parts[t->scope.nparts - 1] :
            VAL_TAG(t) == NODE_FIELD ? t->field.name : "null";
        char *l = ex(n->binop.left), *q = type_text(name), *r = fmt("$is(%s, %s)", l, q);
        free(l);
        free(q);
        return r;
    }
    char *e[2];
    Node *ns[2] = { n->binop.left, n->binop.right };
    operands(ns, 2, e, strict());
    /* JS gives up on an expression nested a few thousand deep */
    for (int i = 0; i < 2; i++)
        if (strlen(e[i]) > 1500 && !strchr(e[i], '\n')) {
            if (i == 1 && !is_stable(ns[0], e[0])) e[0] = spill(e[0]);
            e[i] = spill(e[i]);
        }
    return binop_text(n, op, e[0], e[1]);
}

/* a value needed more than once, or after something else has happened */
static char *keep(Node *n, char *e) { return is_stable(n, e) ? e : spill(e); }

static char *store_name(Node *n, const char *name, char *v) {
    Bind *b = resolve(name);
    if (!b) {
        refuse(n, "the name %s, which isn't defined", name);
        free(v);
        return xs_strdup("null");
    }
    char *r = fmt("(%s = %s)", b->js, v);
    free(v);
    if (known(name, N_DEP)) { char *t = fmt("$hit(%s, \"%s\")", r, b->js); free(r); r = t; }
    return F->replay && b->fn != F ? once(r) : r;
}

static char *assign(Node *n) {
    Node *t = n->assign.target;
    char op[8] = {0};
    size_t ol = strlen(n->assign.op);
    if (ol > 1) memcpy(op, n->assign.op, ol - 1);
    if (VAL_TAG(t) == NODE_IDENT) {
        if (!op[0]) return store_name(n, t->ident.name, ex(n->assign.value));
        char *e[2];
        Node *ns[2] = { t, n->assign.value };
        operands(ns, 2, e, strict());
        return store_name(n, t->ident.name, binop_text(n, op, e[0], e[1]));
    }
    if (VAL_TAG(t) == NODE_INDEX || VAL_TAG(t) == NODE_FIELD) {
        int field = VAL_TAG(t) == NODE_FIELD;
        Node *ns[3] = { field ? t->field.obj : t->index.obj, field ? n->assign.value : t->index.index, n->assign.value };
        char *e[3], *r, *k;
        if (!op[0]) {
            operands(ns, field ? 2 : 3, e, strict());
            k = field ? str_lit(t->field.name) : e[1];
            r = fmt(field ? "$sf(%s, %s, %s)" : "$si(%s, %s, %s)", e[0], k, field ? e[1] : e[2]);
            free(e[0]); free(e[1]);
            if (field) free(k); else free(e[2]);
            return notify(t, once(r));
        }
        operands(ns, field ? 1 : 2, e, strict());
        char *o = keep(ns[0], e[0]);
        k = field ? str_lit(t->field.name) : keep(ns[1], e[1]);
        char *cur = once(fmt(field ? "$g(%s, %s)" : "$ix(%s, %s)", o, k));
        int at = O->len;
        char *v = ex(n->assign.value);
        if (O->len != at || (strict() && strstr(v, "yield"))) {
            if (strict() && strstr(v, "yield")) v = spill(v);
            cur = spill_at(at, cur);
        }
        v = binop_text(n, op, cur, v);
        if (strict() && strstr(v, "yield")) v = spill(v);
        r = fmt(field ? "$sf(%s, %s, %s)" : "$si(%s, %s, %s)", o, k, v);
        free(o); free(k); free(v);
        return notify(t, once(r));
    }
    if (VAL_TAG(t) == NODE_LIT_TUPLE || VAL_TAG(t) == NODE_LIT_ARRAY) {
        char *v = spill(ex(n->assign.value));
        for (int i = 0; i < t->lit_array.elems.len; i++) {
            Node *one = t->lit_array.elems.items[i];
            char *part = once(fmt("$ix(%s, %d)", v, i));
            char *r;
            if (VAL_TAG(one) == NODE_IDENT) r = strcmp(one->ident.name, "_") == 0 && !lookup("_") ? part : store_name(one, one->ident.name, part);
            else if (VAL_TAG(one) == NODE_FIELD || VAL_TAG(one) == NODE_INDEX) {
                Node *ns[2] = { VAL_TAG(one) == NODE_FIELD ? one->field.obj : one->index.obj,
                                VAL_TAG(one) == NODE_FIELD ? NULL : one->index.index };
                char *e[2];
                part = spill(part);
                operands(ns, ns[1] ? 2 : 1, e, strict());
                char *k = ns[1] ? e[1] : str_lit(one->field.name);
                r = notify(one, once(fmt(ns[1] ? "$si(%s, %s, %s)" : "$sf(%s, %s, %s)", e[0], k, part)));
                free(e[0]); free(k); free(part);
            } else { refuse(one, "this on the left of an assignment"); r = part; }
            finish(NOWHERE, r);
        }
        return v;
    }
    refuse(n, "this on the left of an assignment");
    return xs_strdup("null");
}

/* ---- calls ---- */

/* the arguments in the order they're written; named ones after */
static char **arg_texts(NodeList *args, NodePairList *kw, int *count) {
    int na = args->len, nk = kw ? kw->len : 0;
    Node **ns = xs_calloc((size_t)(na + nk + 1), sizeof(Node *));
    char **e = xs_calloc((size_t)(na + nk + 1), sizeof(char *));
    for (int i = 0; i < na; i++) ns[i] = args->items[i];
    for (int i = 0; i < nk; i++) ns[na + i] = kw->items[i].val;
    operands(ns, na + nk, e, strict());
    free(ns);
    *count = na + nk;
    return e;
}
static int has_spread(NodeList *l) {
    for (int i = 0; i < l->len; i++) if (l->items[i] && VAL_TAG(l->items[i]) == NODE_SPREAD) return 1;
    return 0;
}
/* { b: .., c: .. } of the named arguments' texts, from e[na] on */
static char *kw_text(NodePairList *kw, char **e, int na) {
    SB s;
    sb_init(&s);
    sb_add(&s, "{ ");
    for (int i = 0; i < kw->len; i++) {
        char *k = prop(kw->items[i].key ? kw->items[i].key : "");
        sb_add(&s, i ? ", " : "");
        sb_add(&s, k);
        sb_add(&s, ": ");
        sb_add(&s, e[na + i]);
        free(k);
        free(e[na + i]);
    }
    sb_add(&s, " }");
    return sb_finish(&s);
}

static int fn_takes(Node *fn, int n) {
    ParamList *pl = &fn->fn_decl.params;
    int need = 0, rest = 0;
    for (int i = 0; i < pl->len; i++) {
        if (pl->items[i].variadic) rest = 1;
        else if (!pl->items[i].default_val) need = i + 1;
    }
    return n >= need && (rest || n <= pl->len);
}

/* a call of a fn whose declaration is known: the named arguments go
   straight to their places */
static char *known_call(Node *n, Node *fn, const char *js) {
    ParamList *pl = &fn->fn_decl.params;
    int na = n->call.args.len, nk = n->call.kwargs.len, cnt;
    int nn = nk;
    for (int i = 0; i < pl->len; i++) if (pl->items[i].variadic && i < na) nn = -1;
    char **e, *args;
    if (nk && (nn < 0 || has_spread(&n->call.args))) {
        e = arg_texts(&n->call.args, &n->call.kwargs, &cnt);
        char *kw = kw_text(&n->call.kwargs, e, na), *a = join(e, na);
        args = fmt("$ck(%s, [%s], %s)", js, a, kw);
        free(a); free(kw); free(e);
        return args;
    }
    e = arg_texts(&n->call.args, &n->call.kwargs, &cnt);
    if (nk) {
        int np = pl->len > na ? pl->len : na, top = na;
        char **at = xs_calloc((size_t)(np + 1), sizeof(char *));
        int last = -1, shuffled = 0;
        for (int i = 0; i < na; i++) { at[i] = e[i]; last = i; }
        for (int k = 0; k < nk; k++) {
            int p = -1;
            for (int i = 0; i < pl->len; i++)
                if (pl->items[i].name && !pl->items[i].variadic && strcmp(pl->items[i].name, n->call.kwargs.items[k].key) == 0) p = i;
            if (p < last || p < 0) shuffled = 1;
            if (p > last) last = p;
        }
        /* worked out as written, so they're kept first if places differ */
        for (int k = 0; k < nk; k++) {
            if (shuffled) {
                if (k == 0) for (int i = 0; i < na; i++) at[i] = keep(n->call.args.items[i], at[i]);
                e[na + k] = keep(n->call.kwargs.items[k].val, e[na + k]);
            }
            int p = -1;
            for (int i = 0; i < pl->len; i++)
                if (pl->items[i].name && !pl->items[i].variadic && strcmp(pl->items[i].name, n->call.kwargs.items[k].key) == 0) p = i;
            if (p < 0) { free(e[na + k]); continue; }
            free(at[p]);
            at[p] = e[na + k];
            if (p + 1 > top) top = p + 1;
        }
        for (int i = 0; i < top; i++) if (!at[i]) at[i] = xs_strdup("undefined");
        args = join(at, top);
        free(at);
    } else args = join(e, na);
    free(e);
    char *r = fmt("%s(%s)", js, args);
    free(args);
    return r;
}

/* a call of a method or of a value we can't see: o.m(...) */
static char *method_text(const char *obj, const char *m, NodePairList *kw, char **e, int na) {
    char *q = str_lit(m), *r;
    if (kw && kw->len) {
        char *k = kw_text(kw, e, na), *a = join(e, na);
        r = fmt("$mk(%s, %s, [%s], %s)", obj, q, a, k);
        free(k); free(a);
    } else {
        char *a = join(e, na);
        r = fmt("$m(%s, %s%s%s)", obj, q, na ? ", " : "", a);
        free(a);
    }
    free(q);
    return r;
}

static const struct { const char *name, *js; } g_direct[] = {
    {"println", "$println"}, {"print", "$print"}, {"str", "$str"}, {"len", "$len"}, {"type", "$type"},
    {"int", "$toint"}, {"float", "$tofloat"}, {"bool", "$t"}, {"assert", "$assert"}, {"assert_eq", "$asserteq"},
    {"panic", "$panic"}, {"exit", "$exit"}, {"__xs_fmt", "$fmt"}, {NULL, NULL}
};

static int enum_has(Node *decl, const char *v) {
    for (int i = 0; i < decl->enum_decl.variants.len; i++)
        if (strcmp(decl->enum_decl.variants.items[i].name, v) == 0) return 1;
    return 0;
}
/* E::V or E.V, when E is an enum we know */
static char *variant(Node *obj, const char *v) {
    if (!obj || VAL_TAG(obj) != NODE_IDENT) return NULL;
    Bind *b = lookup(obj->ident.name);
    if (!b || b->kind != B_ENUM || !b->fixed || !enum_has(b->decl, v)) return NULL;
    char *o = fmt("%s.v", b->js), *r = dot(o, v);
    free(o);
    return r;
}

static char *call(Node *n) {
    Node *c = n->call.callee;
    int na = n->call.args.len, nk = n->call.kwargs.len, cnt, w = call_waits(n);
    char **e, *r, *a;
    if (VAL_TAG(c) == NODE_SCOPE && c->scope.nparts >= 2) {
        /* T::m(..): the same as T.m(..) */
        Node id, obj, mc;
        memset(&id, 0, sizeof id);
        id.tag = NODE_IDENT;
        id.span = n->span;
        id.ident.name = c->scope.parts[0];
        Node *o = &id;
        memset(&obj, 0, sizeof obj);
        if (c->scope.nparts > 2) {
            obj = *c;
            obj.scope.nparts--;
            o = &obj;
        }
        memset(&mc, 0, sizeof mc);
        mc.tag = NODE_METHOD_CALL;
        mc.span = n->span;
        mc.method_call.obj = o;
        mc.method_call.method = c->scope.parts[c->scope.nparts - 1];
        mc.method_call.args = n->call.args;
        mc.method_call.kwargs = n->call.kwargs;
        return ex(&mc);
    }
    if (VAL_TAG(c) == NODE_IDENT) {
        const char *f = c->ident.name;
        Bind *b = resolve(f);
        if (b && b->kind == B_FN && b->fixed) {
            Node *fn = b->decl;
            const char *js = b->js;
            if (b->n_more) {
                int hit = -2;
                for (int i = -1; i < b->n_more && hit == -2; i++)
                    if ((i < 0 ? b->decl : b->more[i])->fn_decl.params.len == na + nk) hit = i;
                for (int i = -1; i < b->n_more && hit == -2; i++)
                    if (fn_takes(i < 0 ? b->decl : b->more[i], na + nk)) hit = i;
                if (hit == -2 || has_spread(&n->call.args)) goto unseen;
                if (hit >= 0) { fn = b->more[hit]; js = b->more_js[hit]; }
            }
            if (VAL_TAG(fn) == NODE_FN_DECL) {
                char *name = xs_strdup(js);
                r = known_call(n, fn, name);
                free(name);
                /* a wrapped one is a generator whatever the program does */
                if (fn->fn_decl.is_generator || !w || !F->gen) return once(r);
                if (fn_wrapper(fn)) return maybe_wait(r);
                char *t = fmt("(yield* %s)", r);
                free(r);
                return t;
            }
        }
        if (b && b->kind == B_TYPE && b->fixed) {
            e = arg_texts(&n->call.args, &n->call.kwargs, &cnt);
            char *js = xs_strdup(lookup(f)->js);
            char *kw = nk ? kw_text(&n->call.kwargs, e, na) : NULL;
            a = join(e, na);
            r = kw ? fmt("$make(%s, [%s], %s)", js, a, kw) : fmt("$make(%s, [%s])", js, a);
            free(e); free(a); free(kw); free(js);
            return done_call(r, w);
        }
        if (!b) {
            for (int i = 0; g_direct[i].name; i++) {
                if (strcmp(g_direct[i].name, f) != 0) continue;
                e = arg_texts(&n->call.args, &n->call.kwargs, &cnt);
                a = join(e, cnt);
                r = fmt("%s(%s)", g_direct[i].js, a);
                free(a);
                free(e);
                return once(r);
            }
        }
    }
unseen:;
    Node **ns = xs_calloc((size_t)(na + nk + 1), sizeof(Node *));
    e = xs_calloc((size_t)(na + nk + 1), sizeof(char *));
    ns[0] = c;
    for (int i = 0; i < na; i++) ns[1 + i] = n->call.args.items[i];
    for (int i = 0; i < nk; i++) ns[1 + na + i] = n->call.kwargs.items[i].val;
    operands(ns, 1 + na + nk, e, strict());
    free(ns);
    char *f = e[0];
    int plain = VAL_TAG(c) == NODE_IDENT && !lookup(c->ident.name);   /* a builtin */
    if (nk && !plain) {
        char *kw = kw_text(&n->call.kwargs, e, 1 + na);
        a = join(e + 1, na);
        r = fmt("$ck(%s, [%s], %s)", f, a, kw);
        free(kw);
    } else {
        a = join(e + 1, na + nk);
        r = fmt(plain ? "%s(%s)" : "$fn(%s)(%s)", f, a);
    }
    free(a); free(f); free(e);
    return done_call(r, w);
}

static char *method_call(Node *n) {
    Node *o = n->method_call.obj;
    const char *m = n->method_call.method;
    NodeList *args = &n->method_call.args;
    NodePairList *kw = &n->method_call.kwargs;
    int na = args->len, nk = kw->len, cnt;
    char **e, *r, *a;
    int w = call_waits(n);
    if (o && VAL_TAG(o) == NODE_IDENT) {
        Bind *b = lookup(o->ident.name);
        if (strcmp(o->ident.name, "super") == 0) {
            Bind *self = resolve("self");
            if (!b || !self) { refuse(n, "super outside a class with a base"); return xs_strdup("null"); }
            char *cls = xs_strdup(b->js), *me = xs_strdup(self->js), *q = str_lit(m);
            e = arg_texts(args, kw, &cnt);
            char *ks = nk ? kw_text(kw, e, na) : NULL;
            a = join(e, na);
            r = ks ? fmt("$supk(%s, %s, %s, [%s], %s)", cls, q, me, a, ks)
                   : fmt("$sup(%s, %s)(%s%s%s)", cls, q, me, na ? ", " : "", a);
            free(cls); free(me); free(q); free(ks); free(a); free(e);
            return done_call(r, w || known(m, N_METHOD_WAITS));
        }
        if (b && b->kind == B_MOD && b->fixed) {
            const JsModule *mod = b->mod;
            int k = rt_lists(mod->names, m);
            if (!k) {
                refuse(n, rt_lists(mod->missing, m) ? "%s.%s" : "%s.%s, which the module doesn't have", mod->name, m);
                return xs_strdup("null");
            }
            char *f = dot(b->js, "f"), *fn = dot(f, m);
            e = arg_texts(args, kw, &cnt);
            a = join(e, na);
            for (int i = na; i < cnt; i++) { finish(NOWHERE, e[i]); }
            r = fmt("%s(%s)", fn, a);
            free(f); free(fn); free(a); free(e);
            return done_call(r, k == 2);
        }
        char *v = variant(o, m);
        if (v) {
            e = arg_texts(args, NULL, &cnt);
            if (nk) { for (int i = 0; i < nk; i++) finish(NOWHERE, ex(kw->items[i].val)); }
            a = join(e, na);
            r = fmt("$fn(%s)(%s)", v, a);
            free(a); free(v); free(e);
            return once(r);
        }
    }
    if (n->method_call.optional) {
        char *obj = keep(o, ex(o)), *res = temp(), *pre;
        SB s, *was = O;
        sb_init(&s);
        O = &s;
        D++;
        e = arg_texts(args, kw, &cnt);
        r = done_call(method_text(obj, m, kw, e, na), w);
        D--;
        O = was;
        pre = sb_finish(&s);
        char *t;
        if (!*pre) { t = fmt("(%s == null ? null : %s)", obj, r); free(res); }
        else {
            out("%s = null;", res);
            out("if (%s != null) {", obj);
            sb_add(O, pre);
            D++;
            out("%s = %s;", res, r);
            D--;
            out("}");
            t = res;
        }
        free(pre); free(r); free(obj); free(e);
        return t;
    }
    Node **ns = xs_calloc((size_t)(na + nk + 1), sizeof(Node *));
    e = xs_calloc((size_t)(na + nk + 1), sizeof(char *));
    ns[0] = o;
    for (int i = 0; i < na; i++) ns[1 + i] = args->items[i];
    for (int i = 0; i < nk; i++) ns[1 + na + i] = kw->items[i].val;
    operands(ns, 1 + na + nk, e, strict());
    free(ns);
    if (strlen(e[0]) > 1500 && !strchr(e[0], '\n')) {
        for (int i = 1; i <= na + nk; i++) if (!is_stable(NULL, e[i])) { e[0] = spill(e[0]); break; }
        if (na + nk == 0) e[0] = spill(e[0]);
    }
    char *obj = e[0];
    r = done_call(method_text(obj, m, kw, e + 1, na), w);
    free(obj);
    free(e);
    return r;
}

/* ---- the rest of the expressions ---- */

static char *array_text(NodeList *l) {
    int cnt;
    char **e = arg_texts(l, NULL, &cnt), *a = join(e, cnt);
    free(e);
    return a;
}

static char *map_lit(Node *n) {
    int cnt = n->lit_map.keys.len;
    Node **ns = xs_calloc((size_t)cnt * 2 + 1, sizeof(Node *));
    char **e = xs_calloc((size_t)cnt * 2 + 1, sizeof(char *));
    int m = 0;
    for (int i = 0; i < cnt; i++) {
        Node *k = n->lit_map.keys.items[i];
        if (k && VAL_TAG(k) == NODE_SPREAD) { ns[m++] = k->spread.expr; continue; }
        if (!(k && (VAL_TAG(k) == NODE_IDENT || VAL_TAG(k) == NODE_LIT_STRING))) ns[m++] = k;
        ns[m++] = n->lit_map.vals.items[i];
    }
    operands(ns, m, e, strict());
    char *acc = NULL;
    SB s;
    sb_init(&s);
    m = 0;
    for (int i = 0; i <= cnt; i++) {
        Node *k = i < cnt ? n->lit_map.keys.items[i] : NULL;
        int spread = k && VAL_TAG(k) == NODE_SPREAD;
        if (i == cnt || spread) {
            char *part = sb_finish(&s), *t;
            if (!acc) t = fmt("$map(%s)", part);
            else t = *part ? fmt("$put(%s, %s)", acc, part) : xs_strdup(acc);
            free(acc);
            free(part);
            sb_init(&s);
            acc = t;
            if (spread) {
                t = fmt("$spread(%s, %s)", acc, e[m]);
                free(e[m++]);
                free(acc);
                acc = t;
            }
            continue;
        }
        if (s.len) sb_add(&s, ", ");
        char *key;
        if (k && VAL_TAG(k) == NODE_IDENT) key = str_lit(k->ident.name);
        else if (k && VAL_TAG(k) == NODE_LIT_STRING) key = str_lit(k->lit_string.sval);
        else { key = fmt("$key(%s)", e[m]); free(e[m++]); }
        sb_add(&s, key);
        sb_add(&s, ", ");
        sb_add(&s, e[m]);
        free(key);
        free(e[m++]);
    }
    free(ns);
    free(e);
    return once(acc);
}

static char *interp(Node *n) {
    NodeList *l = &n->lit_string.parts;
    Node **ns = xs_calloc((size_t)l->len + 1, sizeof(Node *));
    char **e = xs_calloc((size_t)l->len + 1, sizeof(char *));
    int m = 0;
    for (int i = 0; i < l->len; i++) if (VAL_TAG(l->items[i]) != NODE_LIT_STRING) ns[m++] = l->items[i];
    operands(ns, m, e, strict());
    SB s;
    sb_init(&s);
    sb_addc(&s, '`');
    m = 0;
    for (int i = 0; i < l->len; i++) {
        Node *p = l->items[i];
        if (VAL_TAG(p) != NODE_LIT_STRING) {
            sb_add(&s, "${$str(");
            sb_add(&s, e[m]);
            sb_add(&s, ")}");
            free(e[m++]);
            continue;
        }
        for (const char *c = p->lit_string.sval ? p->lit_string.sval : ""; *c; c++) {
            if (*c == '`' || *c == '\\' || *c == '$') sb_addc(&s, '\\');
            if (*c == '\r') sb_add(&s, "\\r");
            else if ((unsigned char)*c < 32 && *c != '\n' && *c != '\t') { char b[8]; snprintf(b, sizeof b, "\\x%02x", *c); sb_add(&s, b); }
            else if ((unsigned char)*c >= 0x80) c = (const char *)high_byte(&s, (const unsigned char *)c);
            else sb_addc(&s, *c);
        }
    }
    sb_addc(&s, '`');
    free(ns);
    free(e);
    return m ? once(sb_finish(&s)) : sb_finish(&s);
}

/* name of a path's last part looked up from its first: a.b.C */
static char *path_text(Node *n, const char *path) {
    char part[256];
    char *r = NULL;
    for (const char *p = path; *p; ) {
        size_t k = strcspn(p, ".:");
        snprintf(part, sizeof part, "%.*s", (int)k, p);
        if (!r) r = load_name(n, part);
        else { char *q = str_lit(part), *t = fmt("$g(%s, %s)", r, q); free(q); free(r); r = t; }
        p += k;
        p += strspn(p, ".:");
    }
    return r ? r : xs_strdup("null");
}

static char *struct_init(Node *n) {
    NodePairList *f = &n->struct_init.fields;
    const char *path = n->struct_init.path ? n->struct_init.path : "";
    int nr = n->struct_init.rest ? 1 : 0;
    Node **ns = xs_calloc((size_t)f->len + 2, sizeof(Node *));
    char **e = xs_calloc((size_t)f->len + 2, sizeof(char *));
    if (nr) ns[0] = n->struct_init.rest;
    for (int i = 0; i < f->len; i++) ns[nr + i] = f->items[i].val;
    operands(ns, nr + f->len, e, strict());
    SB s;
    sb_init(&s);
    for (int i = 0; i < f->len; i++) {
        char *k = str_lit(f->items[i].key);
        if (i) sb_add(&s, ", ");
        sb_add(&s, k);
        sb_add(&s, ", ");
        sb_add(&s, e[nr + i]);
        free(k);
        free(e[nr + i]);
    }
    char *kv = sb_finish(&s), *r;
    const char *last = last_part(path);
    char head[256];
    size_t hl = last > path ? (size_t)(last - path) : 0;
    while (hl && (path[hl - 1] == ':' || path[hl - 1] == '.')) hl--;
    snprintf(head, sizeof head, "%.*s", (int)hl, path);
    Bind *b = hl && !strpbrk(head, ".:") ? lookup(head) : NULL;
    if (b && b->kind == B_ENUM) r = fmt("$evar(%s, \"%s\", [%s])", b->js, last, kv);
    else {
        char *t = !hl && !lookup(path) ? fmt("$anon(\"%s\")", path) : path_text(n, path);
        r = nr ? fmt("$inst(%s, [%s], %s)", t, kv, e[0]) : fmt("$inst(%s, [%s])", t, kv);
        free(t);
    }
    if (nr) free(e[0]);
    free(kv); free(ns); free(e);
    return once(r);
}

static void let_pat(Node *p, char *v);
static void hoist(NodeList *l, int top);

/* [x for p in it if c ...] and the map form */
static char *comprehension(Node *n, NodeList *pats, NodeList *iters, NodeList *conds, int is_map);
static char *handle(Node *n);
static char *nursery(Node *n);

static int g_arm_exits;    /* ways out of the body of the handle whose arms these are */
static void jump(Node *n, int kind, const char *label, char *v);

static char *ternary(Node *n) {
    /* if c { a } else { b }, all plain */
    Node *t = n->if_expr.then, *f = n->if_expr.else_branch;
    if (n->if_expr.elif_conds.len || !t || !f) return NULL;
    Node *b[2] = { t, f };
    for (int i = 0; i < 2; i++) {
        if (VAL_TAG(b[i]) != NODE_BLOCK) continue;
        if (b[i]->block.stmts.len || !b[i]->block.expr) return NULL;
        b[i] = b[i]->block.expr;
    }
    char *c = test(n->if_expr.cond), *e[2], *pre[2], *r;
    for (int i = 0; i < 2; i++) pre[i] = apart(ex, b[i], &e[i], 1);
    if (!*pre[0] && !*pre[1]) r = fmt("(%s ? %s : %s)", c, e[0], e[1]);
    else {
        r = temp();
        for (int i = 0; i < 2; i++) {
            if (i) out("} else {");
            else out("if (%s) {", c);
            sb_add(O, pre[i]);
            D++;
            out("%s = %s;", r, e[i]);
            D--;
        }
        out("}");
    }
    free(c); free(e[0]); free(e[1]); free(pre[0]); free(pre[1]);
    return r;
}

static char *resume(Node *n) {
    char *v = n->resume_.value ? ex(n->resume_.value) : xs_strdup("null");
    Fn *f = F;
    while (f && !f->arm) f = f->up;
    Bind *k = lookup("resume ");
    if (!f || !k) { refuse(n, "a resume outside a handler arm"); return v; }
    if (!F->gen) { refuse(n, "a resume in a function the arm hands on"); return v; }
    char *r = fmt("(yield* %s(%s))", resolve("resume ")->js, v);
    free(v);
    if (g_arm_exits && F->arm) {
        /* the body may have left by a return or a break */
        r = spill(r);
        out("if (%s instanceof $Exit) return %s;", r, r);
    }
    return r;
}

static char *lambda_text(ParamList *pl, Node *body, int xs_gen, Node *who, const char *name) {
    return fn_text(name, pl, body, !xs_gen && fn_waits(pl, body), xs_gen, who);
}
static char *closure(Node *body) {
    ParamList none = paramlist_new();
    char *r = fn_text(NULL, &none, body, waits(body), 0, NULL);
    return r;
}

static char *ex(Node *n) {
    if (!n) return xs_strdup("null");
    switch (VAL_TAG(n)) {
    case NODE_LIT_INT: return int_lit(n->lit_int.ival);
    case NODE_LIT_BIGINT: return fmt("%sn", n->lit_bigint.bigint_str);
    case NODE_LIT_FLOAT: return float_lit(n->lit_float.fval);
    case NODE_LIT_BOOL: return xs_strdup(n->lit_bool.bval ? "true" : "false");
    case NODE_LIT_NULL: return xs_strdup("null");
    case NODE_LIT_DURATION: return fmt("new $D(%" PRId64 "n)", n->lit_duration.ns);
    case NODE_LIT_REGEX: {
        char *q = str_lit(n->lit_regex.pattern), *r = fmt("new $Rx(%s)", q);
        free(q);
        return r;
    }
    case NODE_LIT_CHAR: {
        char b[2] = { n->lit_char.cval, 0 }, *q = str_lit(b), *r = fmt("new $C(%s)", q);
        free(q);
        return r;
    }
    case NODE_LIT_STRING:
        if (!n->lit_string.interpolated || !n->lit_string.parts.len) return str_lit(n->lit_string.sval);
        /* fall through */
    case NODE_INTERP_STRING: return interp(n);
    case NODE_LIT_ARRAY: case NODE_LIT_TUPLE: {
        char *r, *a;
        if (n->lit_array.repeat_val) {
            char *e[2];
            Node *ns[2] = { n->lit_array.repeat_val, n->lit_array.repeat_cnt };
            operands(ns, 2, e, strict());
            a = join(e, 2);
            r = fmt("$reparr(%s)", a);
        } else {
            a = array_text(&n->lit_array.elems);
            r = fmt(VAL_TAG(n) == NODE_LIT_TUPLE ? "new $T([%s])" : "[%s]", a);
        }
        free(a);
        return once(r);
    }
    case NODE_LIT_MAP: return map_lit(n);
    case NODE_IDENT: return load_name(n, n->ident.name ? n->ident.name : "null");
    case NODE_BINOP: return binop(n);
    case NODE_UNARY: {
        const char *op = n->unary.op;
        Node *x = n->unary.expr;
        if (op[0] == '-' && x && VAL_TAG(x) == NODE_LIT_INT && x->lit_int.ival != INT64_MIN) return int_lit(-x->lit_int.ival);
        if (op[0] == '-' && x && VAL_TAG(x) == NODE_LIT_FLOAT) return float_lit(-x->lit_float.fval);
        if (op[0] == '!' || strcmp(op, "not") == 0) {
            char *t = test(x), *r = fmt("!%s", t);
            free(t);
            return r;
        }
        if (op[0] == '?') {
            /* an Err leaves the function */
            char *t = keep(x, ex(x));
            out("if ($iserr(%s)) {", t);
            D++;
            jump(n, 0, NULL, xs_strdup(t));
            D--;
            out("}");
            char *r = fmt("$unq(%s)", t);
            free(t);
            return r;
        }
        char *t = ex(x);
        if (strlen(t) > 1500 && !strchr(t, '\n')) t = spill(t);
        char *r = fmt(op[0] == '-' ? "$neg(%s)" : op[0] == '~' ? "$bnot(%s)" : "%s", t);
        free(t);
        return r;
    }
    case NODE_ASSIGN: return assign(n);
    case NODE_CALL: return call(n);
    case NODE_METHOD_CALL: return method_call(n);
    case NODE_INDEX: {
        Node *i = n->index.index;
        if (i && VAL_TAG(i) == NODE_RANGE) {
            Node *ns[3] = { n->index.obj, i->range.start, i->range.end };
            char *e[3];
            int k = i->range.start ? 1 : 0;
            if (!k) ns[1] = ns[2];
            operands(ns, 1 + k + (i->range.end ? 1 : 0), e, strict());
            char *r = fmt("$sl(%s, %s, %s%s)", e[0], k ? e[1] : "0", i->range.end ? e[1 + k] : "undefined",
                          i->range.inclusive && i->range.end ? ", true" : "");
            for (int j = 0; j < 1 + k + (i->range.end ? 1 : 0); j++) free(e[j]);
            return once(r);
        }
        char *e[2];
        Node *ns[2] = { n->index.obj, i };
        operands(ns, 2, e, strict());
        char *a = join(e, 2), *r = fmt("$ix(%s)", a);
        free(a);
        return once(r);
    }
    case NODE_FIELD: {
        Node *o = n->field.obj;
        if (o && VAL_TAG(o) == NODE_IDENT) {
            Bind *b = lookup(o->ident.name);
            if (b && b->kind == B_MOD && b->fixed) {
                if (rt_lists(b->mod->missing, n->field.name)) refuse(n, "%s.%s", b->mod->name, n->field.name);
                if (!rt_lists(b->mod->names, n->field.name)) return xs_strdup("null");
                char *f = dot(b->js, "f"), *r = dot(f, n->field.name);
                free(f);
                return r;
            }
            if (strcmp(o->ident.name, "super") == 0 && b) {
                char *q = str_lit(n->field.name), *r = fmt("$g(%s, %s)", resolve("self") ? resolve("self")->js : "null", q);
                free(q);
                return r;
            }
            char *v = variant(o, n->field.name);
            if (v) return v;
        }
        char *e = plain(o), *q = str_lit(n->field.name), *r = fmt("$g(%s, %s)", e, q);
        free(e);
        free(q);
        return once(r);
    }
    case NODE_SCOPE: {
        if (n->scope.nparts == 2) {
            Node id;
            memset(&id, 0, sizeof id);
            id.tag = NODE_IDENT;
            id.ident.name = n->scope.parts[0];
            char *v = variant(&id, n->scope.parts[1]);
            if (v) return v;
        }
        if (!n->scope.nparts) return xs_strdup("null");
        char *r = load_name(n, n->scope.parts[0]);
        for (int i = 1; i < n->scope.nparts; i++) {
            char *q = str_lit(n->scope.parts[i]), *t = fmt("$g(%s, %s)", r, q);
            free(q);
            free(r);
            r = t;
        }
        return once(r);
    }
    case NODE_IF: {
        char *r = ternary(n);
        if (r) return r;
        break;
    }
    case NODE_CAST: {
        const char *t = alias_of(n->cast.type_name ? n->cast.type_name : "any");
        static const char *const ints[] = { "int", "i8", "i16", "i32", "i64", "i128", "isize", "u8", "u16",
            "u32", "u64", "u128", "usize", NULL };
        static const char *const floats[] = { "float", "f32", "f64", NULL };
        char *e = plain(n->cast.expr), *r;
        const char *f = is_in(ints, t) ? "$toint" : is_in(floats, t) ? "$tofloat" : !strcmp(t, "str") || !strcmp(t, "String") ? "$str" :
                        !strcmp(t, "bool") ? "$t" : !strcmp(t, "char") ? "$tochar" : NULL;
        if (!f) return e;
        r = fmt("%s(%s)", f, e);
        free(e);
        return once(r);
    }
    case NODE_RANGE: {
        Node zero, *ns[2];
        memset(&zero, 0, sizeof zero);
        zero.tag = NODE_LIT_INT;
        ns[0] = n->range.start ? n->range.start : &zero;
        ns[1] = n->range.end;
        char *e[2];
        operands(ns, n->range.end ? 2 : 1, e, strict());
        char *r = fmt("$range(%s, %s%s)", e[0], n->range.end ? e[1] : "$MAX", n->range.inclusive ? ", true" : "");
        free(e[0]);
        if (n->range.end) free(e[1]);
        return r;
    }
    case NODE_STRUCT_INIT: return struct_init(n);
    case NODE_SPREAD: {
        char *e = plain(n->spread.expr), *r;
        if (iter_waits(n->spread.expr) && F->gen) r = fmt(F->replay ? "...(yield* $W(() => $arrs(%s)))" : "...(yield* $arrs(%s))", e);
        else { char *a = once(fmt("$arr(%s)", e)); r = fmt("...%s", a); free(a); }
        free(e);
        return r;
    }
    case NODE_LIST_COMP:
        return comprehension(n, &n->list_comp.clause_pats, &n->list_comp.clause_iters, &n->list_comp.clause_conds, 0);
    case NODE_MAP_COMP:
        return comprehension(n, &n->map_comp.clause_pats, &n->map_comp.clause_iters, &n->map_comp.clause_conds, 1);
    case NODE_LAMBDA: {
        char *f = lambda_text(&n->lambda.params, n->lambda.body, n->lambda.is_generator, n, NULL);
        if (n->lambda.inferred_pure && known("__pure?", N_USED)) { char *t = fmt("$pure(%s)", f); free(f); f = t; }
        return once(f);
    }
    case NODE_FN_DECL:
        if (!n->fn_decl.name || !n->fn_decl.name[0] || n->fn_decl.name[0] == '<') {
            char *f = lambda_text(&n->fn_decl.params, n->fn_decl.body, n->fn_decl.is_generator, n, NULL);
            if (n->fn_decl.inferred_pure && known("__pure?", N_USED)) { char *t = fmt("$pure(%s)", f); free(f); f = t; }
            return once(f);
        }
        st(n, NOWHERE);
        return load_name(n, n->fn_decl.name);
    case NODE_AWAIT: {
        char *e = plain(n->await_.expr), *r = fmt(F->replay ? "(yield* $S(() => $await(%s)))" : "(yield* $await(%s))", e);
        free(e);
        return r;
    }
    case NODE_YIELD: {
        Bind *b = lookup("yield ");
        if (b && b->kind != B_NONE) {
            char *r = fmt("$fn(%s)()", resolve("yield ")->js);
            return done_call(r, 1);
        }
        char *e = ex(n->yield_.value), *r = fmt("(yield new $Yv(%s))", e);
        free(e);
        return r;
    }
    case NODE_SPAWN: {
        Node *x = n->spawn_.expr;
        if (x && VAL_TAG(x) == NODE_IDENT) {
            char *e = plain(x), *r = fmt("$spawnv(%s)", e);
            free(e);
            return once(r);
        }
        char *f = closure(x), *r = fmt("$spawn(%s)", f);
        free(f);
        return once(r);
    }
    case NODE_SEND_EXPR: {
        Node *ns[2] = { n->send_expr.target, n->send_expr.message };
        char *e[2];
        operands(ns, 2, e, strict());
        char *r = fmt("$m(%s, \"handle\", %s)", e[0], e[1]);
        free(e[0]);
        free(e[1]);
        return done_call(r, 1);
    }
    case NODE_RESUME: return resume(n);
    case NODE_PERFORM: {
        char *a = array_text(&n->perform.args);
        char *r = fmt("(yield* $perform(\"%s.%s\", [%s]))", n->perform.effect_name, n->perform.op_name, a);
        free(a);
        return r;
    }
    case NODE_HANDLE: return handle(n);
    case NODE_NURSERY: return nursery(n);
    case NODE_PAUSE: {
        char *e = plain(n->pause_.duration), *r = fmt("$slp($ms(%s))", e);
        free(e);
        return done_call(r, 1);
    }
    case NODE_LOAD: case NODE_PLUGIN_DECL:
        refuse(n, "plugins");
        return xs_strdup("null");
    case NODE_LET: case NODE_VAR: case NODE_CONST: case NODE_DEFER: case NODE_STRUCT_DECL: case NODE_ENUM_DECL:
    case NODE_CLASS_DECL: case NODE_IMPL_DECL: case NODE_TRAIT_DECL: case NODE_IMPORT: case NODE_USE:
    case NODE_EXPORT: case NODE_MODULE_DECL: case NODE_TYPE_ALIAS: case NODE_EFFECT_DECL: case NODE_ACTOR_DECL:
    case NODE_TAG_DECL: case NODE_BIND: case NODE_DEL:
    case NODE_RETURN: case NODE_BREAK: case NODE_CONTINUE: case NODE_THROW:
        st(n, NOWHERE);
        return xs_strdup("null");
    default: break;
    }
    /* something JS only has as a statement */
    char *t = temp();
    Dest d = { TO_VAR, t };
    st(n, d);
    return t;
}

/* ---- functions ---- */

static char *indented(const char *t) {
    SB s;
    sb_init(&s);
    for (const char *p = t; *p; ) {
        const char *e = strchr(p, '\n');
        int n = e ? (int)(e - p) + 1 : (int)strlen(p);
        if (*p != '\n') sb_add(&s, "    ");
        sb_addn(&s, p, n);
        p += n;
    }
    return sb_finish(&s);
}

/* what goes before a body's statements, once they're known */
static char *with_temps(const char *body) {
    if (!F->temps && !F->needs_r) return xs_strdup(body);
    SB s;
    sb_init(&s);
    sb_indent(&s, D);
    sb_add(&s, "let ");
    for (int i = 1; i <= F->temps; i++) {
        char b[24];
        snprintf(b, sizeof b, "%s$_%d", i > 1 ? ", " : "", i);
        sb_add(&s, b);
    }
    if (F->needs_r) sb_add(&s, F->temps ? ", $r" : "$r");
    sb_add(&s, ";\n");
    sb_add(&s, body);
    return sb_finish(&s);
}

static void body_to(Node *body, Dest d) {
    if (body && VAL_TAG(body) == NODE_BLOCK) block(body, d);
    else st(body, d);
}

/* the parameters' list; what defaults and destructuring need goes to O */
static char *params_text(ParamList *pl, const char *first) {
    SB h;
    sb_init(&h);
    if (first) sb_add(&h, first);
    char **late = xs_calloc((size_t)pl->len + 1, sizeof(char *));
    for (int i = 0; i < pl->len; i++) {
        Param *p = &pl->items[i];
        char *js;
        if (p->name) js = xs_strdup(declare(p->name, B_VAR, NULL)->js);
        else js = late[i] = js_name("arg");
        if (h.len) sb_add(&h, ", ");
        if (p->variadic) sb_add(&h, "...");
        sb_add(&h, js);
        if (!p->variadic && !(i == 0 && takes_self(pl))) {
            Node *v = p->default_val;
            if (!v) sb_add(&h, " = null");
            else if (VAL_TAG(v) == NODE_LIT_INT || VAL_TAG(v) == NODE_LIT_BOOL || VAL_TAG(v) == NODE_LIT_NULL ||
                     VAL_TAG(v) == NODE_LIT_FLOAT || (VAL_TAG(v) == NODE_LIT_STRING && !v->lit_string.interpolated)) {
                char *e = ex(v);
                sb_add(&h, " = ");
                sb_add(&h, e);
                free(e);
            } else {
                out("if (%s === undefined) {", js);
                D++;
                char *e = ex(v);
                out("%s = %s;", js, e);
                D--;
                out("}");
                free(e);
            }
        }
        if (!late[i]) free(js);
    }
    for (int i = 0; i < pl->len; i++) if (late[i]) { let_pat(pl->items[i].pattern, late[i]); free(late[i]); }
    free(late);
    return sb_finish(&h);
}

static char *fn_text(const char *name, ParamList *pl, Node *body, int gen, int xs_gen, Node *who) {
    Fn f;
    SB s, *o = O;
    int mark = g_nb, d = D;
    const char *called = who && VAL_TAG(who) == NODE_FN_DECL && who->fn_decl.name ? who->fn_decl.name : "<anonymous>";
    fn_push(&f, gen || xs_gen);
    f.replay = g_multi && gen && !xs_gen;
    sb_init(&s);
    O = &s;
    D = d + (xs_gen ? 2 : 1);
    char *first = NULL, *blk = NULL;
    if (who && VAL_TAG(who) == NODE_ACTOR_DECL) {
        Bind *self = declare("self", B_VAR, NULL);
        first = xs_strdup(self->js);
    }
    char *h = params_text(pl, first);
    if (first) {
        for (int i = 0; i < who->actor_decl.state_fields.len; i++) {
            const char *k = who->actor_decl.state_fields.items[i].key;
            bind_as(k, dot(first, k), B_STATE, NULL);
        }
    }
    if (who && VAL_TAG(who) == NODE_TAG_DECL) {
        blk = js_name("block");
        char *t = fmt(*h ? "%s, %s" : "%s%s", h, blk);
        free(h);
        h = t;
        bind_as("yield ", blk, B_VAR, NULL)->fixed = 1;
    } else if (xs_gen) bind_as("yield ", xs_strdup(""), B_NONE, NULL);
    for (int i = 0; i < pl->len; i++) {
        if (!pl->items[i].contract) continue;
        char *c = test(pl->items[i].contract);
        char *m = fmt("contract violation: parameter %d of '%s' does not satisfy 'where' constraint", i + 1, called);
        char *q = str_lit(m);
        out("if (!%s) throw %s;", c, q);
        free(c); free(m); free(q);
    }
    body_to(body, RESULT);
    char *text = with_temps(s.data ? s.data : "");
    free(s.data);
    if (f.defers) {
        char *in = indented(text), *run = xs_strdup("$df.pop()()");
        free(text);
        if (f.gen && g_waits) { free(run); run = xs_strdup(f.replay ? "yield* $W($df.pop())" : "yield* $y($df.pop()())"); }
        sb_init(&s);
        O = &s;
        out("const $df = [];");
        out("try {");
        sb_add(O, in);
        out("} finally {");
        out("    while ($df.length) %s;", run);
        out("}");
        text = sb_finish(&s);
        free(in);
        free(run);
    }
    O = o;
    D = d;
    fn_pop();
    scope_pop(mark);
    SB r;
    sb_init(&r);
    char *end;
    if (xs_gen) {
        char *t = fmt("function %s(%s) {\n%*sreturn new $Gen((function* () {\n%s%*s})());\n%*s}",
                      name ? name : "", h, (D + 1) * 4, "", text, (D + 1) * 4, "", D * 4, "");
        sb_add(&r, t);
        free(t);
    } else if (name || gen) {
        char *t = fmt("function%s %s(%s) {\n%s%*s}", gen ? "*" : "", name ? name : "", h, text, D * 4, "");
        sb_add(&r, t);
        free(t);
    } else if (strncmp(text + D * 4 + 4, "return ", 7) == 0 && (end = strchr(text, '\n')) && !end[1]) {
        /* just a value */
        char *v = text + D * 4 + 11;
        end[-1] = '\0';
        char *t = fmt(v[0] == '{' ? "(%s) => (%s)" : "(%s) => %s", h, v);
        sb_add(&r, t);
        free(t);
    } else {
        char *t = fmt("(%s) => {\n%s%*s}", h, text, D * 4, "");
        sb_add(&r, t);
        free(t);
    }
    free(text);
    free(h);
    free(first);
    char *res = sb_finish(&r);
    if (!name && strncmp(res, "function", 8) != 0) { char *t = fmt("(%s)", res); free(res); res = t; }
    if (!name && g_names && pl->len) {
        sb_init(&r);
        for (int i = 0; i < pl->len; i++) {
            char *t = fmt("%s\"%s%s\"", i ? ", " : "", pl->items[i].variadic ? "..." : "", pl->items[i].name ? pl->items[i].name : "");
            sb_add(&r, t);
            free(t);
        }
        char *t = fmt("$names(%s, [%s%s])", res, first ? "\"self\", " : "", r.data);
        free(r.data);
        free(res);
        res = t;
    }
    return res;
}

/* ---- handle and nursery: bodies that are JS functions, but that
   return, break and continue leave like any other block ---- */

typedef struct { int kind; const char *label; } Way;    /* 0 return, 1 break, 2 continue */
static void jump(Node *n, int kind, const char *label, char *v);

typedef struct { Way w[64]; int n; } Ways;
static Ways *g_ways;

static int way(int kind, const char *label) {
    for (int i = 0; i < g_ways->n; i++)
        if (g_ways->w[i].kind == kind && (label == g_ways->w[i].label ||
            (label && g_ways->w[i].label && strcmp(label, g_ways->w[i].label) == 0))) return i;
    if (g_ways->n == 64) return 63;
    g_ways->w[g_ways->n].kind = kind;
    g_ways->w[g_ways->n].label = label;
    return g_ways->n++;
}

static char *inlined(Node *body, int replay, int arm, void (*emit)(Node *, Dest), const char *params) {
    Fn f;
    SB s, *o = O;
    int mark = g_nb, d = D;
    fn_push(&f, 1);
    f.inlined = 1;
    f.arm = arm;
    f.replay = replay;
    sb_init(&s);
    O = &s;
    D = d + 1;
    emit(body, RESULT);
    char *t = with_temps(s.data ? s.data : "");
    free(s.data);
    O = o;
    D = d;
    fn_pop();
    scope_pop(mark);
    char *r = fmt("function* (%s) {\n%s%*s}", params, t, D * 4, "");
    free(t);
    return r;
}

static char *leave_by(char *e, Ways *w, Node *n) {
    char *t = spill(e);
    if (!w->n) return t;
    out("if (%s instanceof $Exit) {", t);
    D++;
    for (int i = 0; i < w->n; i++) {
        if (w->n > 1) { out("if (%s.k === %d) {", t, i); D++; }
        jump(n, w->w[i].kind, w->w[i].label, fmt("%s.v", t));
        if (w->n > 1) { D--; out("}"); }
    }
    D--;
    out("}");
    return t;
}

static void arms(Node *n, Dest d) {
    char *i = js_name("$i"), *a = js_name("$a"), *k = js_name("$k");
    for (int j = 0; j < n->handle.arms.len; j++) {
        EffectArm *arm = &n->handle.arms.items[j];
        int mark = g_nb;
        bind_as("resume ", xs_strdup(k), B_VAR, NULL)->fixed = 1;
        out("%sif (%s === %d) {", j ? "} else " : "", i, j);
        D++;
        for (int p = 0; p < arm->params.len; p++) {
            if (!arm->params.items[p].name) continue;
            Bind *b = declare(arm->params.items[p].name, B_VAR, NULL);
            out("let %s = %s[%d] ?? null;", b->js, a, p);
        }
        body_to(arm->body, d);
        D--;
        scope_pop(mark);
    }
    if (n->handle.arms.len) out("}");
    free(i); free(a); free(k);
}

static char *handle(Node *n) {
    Ways w = { .n = 0 }, *was = g_ways;
    int was_exits = g_arm_exits;
    g_ways = &w;
    char *b = inlined(n->handle.expr, g_multi, 0, body_to, "");
    g_arm_exits = w.n;
    char *a = inlined(n, F->replay, 1, arms, "$i, $a, $k");
    g_ways = was;
    g_arm_exits = was_exits;
    SB t;
    sb_init(&t);
    for (int i = 0; i < n->handle.arms.len; i++) {
        EffectArm *m = &n->handle.arms.items[i];
        int seen = 0;
        for (int j = 0; j < i; j++)
            if (!strcmp(n->handle.arms.items[j].effect_name, m->effect_name) &&
                !strcmp(n->handle.arms.items[j].op_name, m->op_name)) seen = 1;
        if (seen) continue;
        char *p = fmt("%s\"%s.%s\": %d", t.len ? ", " : " ", m->effect_name, m->op_name, i);
        sb_add(&t, p);
        free(p);
    }
    char *r = fmt("(yield* $handle(%s, {%s }, %s))", b, t.data ? t.data : "", a);
    free(t.data); free(a); free(b);
    return w.n ? leave_by(r, &w, n) : r;
}

static char *nursery(Node *n) {
    Ways w = { .n = 0 }, *was = g_ways;
    g_ways = &w;
    char *b = inlined(n->nursery_.body, F->replay, 0, body_to, "");
    g_ways = was;
    char *r = fmt("(yield* $nursery(%s))", b);
    free(b);
    char *t = leave_by(r, &w, n);
    free(t);
    return xs_strdup("null");
}

/* ---- leaving loops and functions ---- */

static void jump(Node *n, int kind, const char *label, char *v) {
    if (kind == 0) {
        if (F->inlined) out("return new $Exit(%d, %s);", way(0, NULL), v);
        else out("return %s;", v);
        free(v);
        return;
    }
    for (int i = F->n_loops - 1; i >= 0; i--) {
        Loop *l = &F->loops[i];
        if (label && (!l->label || strcmp(l->label, label) != 0)) continue;
        if (kind == 1 && l->val && strcmp(v, "null") != 0) out("%s = %s;", l->val, v);
        else if (kind == 1) finish(NOWHERE, xs_strdup(v));
        const char *word = kind == 1 ? "break" : "continue";
        if (i == F->n_loops - 1) out("%s;", word);
        else { l->used_label = 1; out("%s %s;", word, l->js); }
        free(v);
        return;
    }
    if (F->inlined) out("return new $Exit(%d, %s);", way(kind, label), v);
    else refuse(n, "a break or continue outside a loop");
    free(v);
}

static void loop_push(const char *label, char *val) {
    if (F->n_loops == 64) { refuse(NULL, "loops more than 64 deep"); F->n_loops--; }
    Loop *l = &F->loops[F->n_loops++];
    l->label = label;
    l->val = val;
    l->used_label = 0;
    l->js = js_name(label ? label : "loop");
}

/* binds a for's or comprehension's variable to the next value, v */
static void loop_var(Node *pat, const char *v) {
    if (!pat) return;
    if (VAL_TAG(pat) == NODE_PAT_IDENT || VAL_TAG(pat) == NODE_IDENT) {
        const char *name = VAL_TAG(pat) == NODE_IDENT ? pat->ident.name : pat->pat_ident.name;
        Bind *b = declare(name, B_VAR, NULL);
        out("%s %s = %s;", b->fixed ? "const" : "let", b->js, v);
    } else let_pat(pat, (char *)v);
}

/* for (...) {, with the loop variable bound inside; the caller closes it */
static void loop_open(Node *pat, Node *it) {
    const char *name = pat && VAL_TAG(pat) == NODE_PAT_IDENT ? pat->pat_ident.name :
                       pat && VAL_TAG(pat) == NODE_IDENT ? pat->ident.name : NULL;
    int wild = !pat || VAL_TAG(pat) == NODE_PAT_WILD;
    int pairs = pat && VAL_TAG(pat) == NODE_PAT_TUPLE;
    if (it && VAL_TAG(it) == NODE_RANGE && it->range.end && (name || wild)) {
        Node zero, *ns[2];
        memset(&zero, 0, sizeof zero);
        zero.tag = NODE_LIT_INT;
        ns[0] = it->range.start ? it->range.start : &zero;
        ns[1] = it->range.end;
        char *e[2];
        operands(ns, 2, e, strict());
        for (int i = 0; i < 2; i++) {
            if (VAL_TAG(ns[i]) == NODE_LIT_INT) continue;
            char *t = fmt("$lim(%s)", e[i]);
            free(e[i]);
            e[i] = i ? spill(t) : t;
        }
        Bind *b = name && !known(name, N_ASSIGNED) ? declare(name, B_VAR, NULL) : NULL;
        char *i = b ? xs_strdup(b->js) : js_name("i");
        out("for (let %s = %s; %s %s %s; %s++) {", i, e[0], i, it->range.inclusive ? "<=" : "<", e[1], i);
        D++;
        if (name && !b) loop_var(pat, i);
        free(i); free(e[0]); free(e[1]);
        return;
    }
    char *v = plain(it);
    if (F->gen && (iter_waits(it) || F->replay)) {
        char *i = js_name("it"), *t = temp(), *mk = once(fmt("$its(%s%s)", v, pairs ? ", true" : ""));
        out("const %s = %s;", i, mk);
        out("for (;;) {");
        D++;
        char *nx = maybe_wait(fmt("%s.n()", i));
        out("%s = %s;", t, nx);
        out("if (%s === $END) break;", t);
        loop_var(pat, t);
        free(i); free(t); free(mk); free(nx);
    } else {
        int plain = name && !known(name, N_ASSIGNED);
        char *js = plain ? xs_strdup(declare(name, B_VAR, NULL)->js) : js_name("item");
        out("for (const %s of $it(%s%s)) {", js, v, pairs ? ", true" : "");
        D++;
        if (!plain) loop_var(pat, js);
        free(js);
    }
    free(v);
}

static char *comprehension(Node *n, NodeList *pats, NodeList *iters, NodeList *conds, int is_map) {
    char *r = temp();
    int mark = g_nb, closes = 0;
    out("%s = %s;", r, is_map ? "new Map()" : "[]");
    for (int i = 0; i < pats->len; i++) {
        loop_open(pats->items[i], iters->items[i]);
        closes++;
        if (i < conds->len && conds->items[i]) {
            char *c = test(conds->items[i]);
            out("if (!%s) continue;", c);
            free(c);
        }
    }
    if (is_map) {
        Node *ns[2] = { n->map_comp.key, n->map_comp.value };
        char *e[2];
        operands(ns, 2, e, strict());
        out("%s.set($key(%s), %s);", r, e[0], e[1]);
        free(e[0]);
        free(e[1]);
    } else {
        char *e = ex(n->list_comp.element);
        out("%s.push(%s);", r, e);
        free(e);
    }
    while (closes--) { D--; out("}"); }
    scope_pop(mark);
    return r;
}

static void loop(Node *n, Dest d) {
    int tag = VAL_TAG(n), mark = g_nb;
    const char *label = tag == NODE_FOR ? n->for_loop.label : tag == NODE_WHILE ? n->while_loop.label : n->loop.label;
    char *val = d.k == TO_NOTHING ? NULL : d.k == TO_VAR ? xs_strdup(d.v) : temp();
    if (val) out("%s = null;", val);
    SB s, *o = O;
    sb_init(&s);
    O = &s;
    Node *body;
    if (tag == NODE_FOR) {
        /* what comes before the `for` stays before its label */
        loop_open(n->for_loop.pattern, n->for_loop.iter);
        body = n->for_loop.body;
    } else if (tag == NODE_WHILE) {
        char *c, *pre = apart(test, n->while_loop.cond, &c, 1);
        out(*pre ? "while (true) {" : "while (%s) {", c);
        sb_add(O, pre);
        D++;
        if (*pre) out("if (!%s) break;", c);
        free(c);
        free(pre);
        body = n->while_loop.body;
    } else {
        out("while (true) {");
        D++;
        body = n->loop.body;
    }
    loop_push(label, val);
    body_to(body, NOWHERE);
    Loop *l = &F->loops[--F->n_loops];
    D--;
    out("}");
    O = o;
    if (l->used_label) {
        /* in front of the line that opens the loop */
        char *tl = fmt("%*s", D * 4, ""), *p = s.data;
        size_t tn = strlen(tl);
        for (;;) {
            if (strncmp(p, tl, tn) == 0 && (strncmp(p + tn, "for (", 5) == 0 || strncmp(p + tn, "while (", 7) == 0)) break;
            char *q = strchr(p, '\n');
            if (!q || !q[1]) break;
            p = q + 1;
        }
        sb_addn(O, s.data, (int)(p - s.data));
        sb_add(O, tl);
        sb_add(O, l->js);
        sb_add(O, ": ");
        sb_add(O, p + tn);
        free(tl);
    } else sb_add(O, s.data);
    free(l->js);
    free(s.data);
    scope_pop(mark);
    if (d.k == TO_RETURN) finish(d, xs_strdup(val));
    free(val);
}

/* ---- patterns ---- */

/* let and for patterns take a value apart without testing it */
static void let_one(const char *name, char *v) {
    Bind *b = declare(name, B_VAR, NULL);
    out("%s %s = %s;", b->fixed ? "const" : "let", b->js, v);
    free(v);
}
static void let_pat(Node *p, char *v) {
    if (!p) return;
    switch (VAL_TAG(p)) {
    case NODE_PAT_IDENT: if (p->pat_ident.name) let_one(p->pat_ident.name, xs_strdup(v)); return;
    case NODE_PAT_TUPLE: case NODE_PAT_SLICE: {
        NodeList *l = VAL_TAG(p) == NODE_PAT_TUPLE ? &p->pat_tuple.elems : &p->pat_slice.elems;
        for (int i = 0; i < l->len; i++) {
            char *e = once(fmt("$ix(%s, %d)", v, i));
            if (l->items[i] && VAL_TAG(l->items[i]) != NODE_PAT_IDENT) e = spill(e);
            let_pat(l->items[i], e);
            free(e);
        }
        if (VAL_TAG(p) == NODE_PAT_SLICE && p->pat_slice.rest && strcmp(p->pat_slice.rest, "_") != 0)
            let_one(p->pat_slice.rest, once(fmt("$rest(%s, %d)", v, l->len)));
        return;
    }
    case NODE_PAT_STRUCT: case NODE_PAT_MAP: {
        int map = VAL_TAG(p) == NODE_PAT_MAP, n = map ? p->pat_map.nfields : p->pat_struct.fields.len;
        for (int i = 0; i < n; i++) {
            const char *k = map ? p->pat_map.keys[i] : p->pat_struct.fields.items[i].key;
            Node *sub = map ? p->pat_map.sub[i] : p->pat_struct.fields.items[i].val;
            char *q = str_lit(k), *e = once(fmt("$g(%s, %s)", v, q));
            free(q);
            if (!sub) { let_one(k, e); continue; }
            if (VAL_TAG(sub) != NODE_PAT_IDENT) e = spill(e);
            let_pat(sub, e);
            free(e);
        }
        return;
    }
    case NODE_PAT_WILD: return;
    default: refuse(p, "this pattern outside a match"); return;
    }
}

/* Tests of a match arm: a JS condition, which also sets the names the
   pattern binds (declared by the time it's read) */
static SB *g_pat_names;
static char *pat_bind(const char *name, const char *v) {
    Bind *b = lookup(name);
    if (!b || b->pending != 3) {     /* not an earlier alternative's */
        b = declare(name, B_VAR, NULL);
        b->pending = 3;
        if (g_pat_names->len) sb_add(g_pat_names, ", ");
        sb_add(g_pat_names, b->js);
    }
    return fmt("((%s = %s), true)", b->js, v);
}
static char *both(char *a, char *b) {
    if (strcmp(a, "true") == 0) { free(a); return b; }
    if (strcmp(b, "true") == 0) { free(b); return a; }
    char *r = fmt("%s && %s", a, b);
    free(a);
    free(b);
    return r;
}

static char *pat_test(Node *p, const char *v) {
    if (!p) return xs_strdup("true");
    switch (VAL_TAG(p)) {
    case NODE_PAT_WILD: return xs_strdup("true");
    case NODE_PAT_IDENT: return p->pat_ident.name && strcmp(p->pat_ident.name, "_") != 0 ? pat_bind(p->pat_ident.name, v) : xs_strdup("true");
    case NODE_PAT_LIT: {
        char *q, *r;
        switch (p->pat_lit.tag) {
        case 0: q = int_lit(p->pat_lit.ival); r = fmt("%s === %s", v, q); free(q); return r;
        case 1: return fmt("($isF(%s) && $num(%s) === %.17g)", v, v, p->pat_lit.fval);
        case 2: q = str_lit(p->pat_lit.sval); r = fmt("%s === %s", v, q); free(q); return r;
        case 3: return fmt("%s === %s", v, p->pat_lit.bval ? "true" : "false");
        default: return fmt("%s == null", v);
        }
    }
    case NODE_PAT_RANGE: case NODE_RANGE: {
        int pr = VAL_TAG(p) == NODE_PAT_RANGE;
        char *a = ex(pr ? p->pat_range.start : p->range.start), *b = ex(pr ? p->pat_range.end : p->range.end);
        char *r = fmt("$inr(%s, %s, %s, %s)", v, a, b, (pr ? p->pat_range.inclusive : p->range.inclusive) ? "true" : "false");
        free(a);
        free(b);
        return r;
    }
    case NODE_PAT_CAPTURE: {
        char *t = pat_test(p->pat_capture.pattern, v);
        return p->pat_capture.name ? both(t, pat_bind(p->pat_capture.name, v)) : t;
    }
    case NODE_PAT_GUARD: {
        char *t = pat_test(p->pat_guard.pattern, v);
        return p->pat_guard.guard ? both(t, test(p->pat_guard.guard)) : t;
    }
    case NODE_PAT_EXPR: {
        char *e = ex(p->pat_expr.expr), *r = fmt("$eqv(%s, %s)", v, e);
        free(e);
        return r;
    }
    case NODE_PAT_OR: {
        char *a = pat_test(p->pat_or.left, v), *b = pat_test(p->pat_or.right, v), *r = fmt("(%s || %s)", a, b);
        free(a);
        free(b);
        return r;
    }
    case NODE_PAT_ENUM: {
        const char *path = p->pat_enum.path ? p->pat_enum.path : "", *last = last_part(path);
        char *r = fmt("(%s instanceof $E && %s.v === \"%s\")", v, v, last);
        int n = p->pat_enum.args.len;
        for (int i = 0; i < n; i++) {
            char *one = n == 1 ? fmt("$pl(%s)", v) : fmt("(%s.d[%d] ?? null)", v, i);
            r = both(r, pat_test(p->pat_enum.args.items[i], one));
            free(one);
        }
        return r;
    }
    case NODE_PAT_TUPLE: case NODE_PAT_SLICE: {
        int tup = VAL_TAG(p) == NODE_PAT_TUPLE;
        NodeList *l = tup ? &p->pat_tuple.elems : &p->pat_slice.elems;
        const char *rest = tup ? NULL : p->pat_slice.rest;
        char *a = tup ? fmt("%s.a", v) : xs_strdup(v);
        char *r = tup ? fmt("%s instanceof $T && %s.length === %d", v, a, l->len)
                      : fmt("Array.isArray(%s) && %s.length %s %d", v, a, rest ? ">=" : "===", l->len);
        for (int i = 0; i < l->len; i++) {
            char *one = fmt("%s[%d]", a, i);
            r = both(r, pat_test(l->items[i], one));
            free(one);
        }
        if (rest && strcmp(rest, "_") != 0 && *rest) {
            char *t = fmt("%s.slice(%d)", a, l->len);
            r = both(r, pat_bind(rest, t));
            free(t);
        }
        free(a);
        char *t = fmt("(%s)", r);
        free(r);
        return t;
    }
    case NODE_PAT_STRUCT: case NODE_PAT_MAP: {
        int map = VAL_TAG(p) == NODE_PAT_MAP, n = map ? p->pat_map.nfields : p->pat_struct.fields.len;
        char *r;
        if (map) r = fmt("$ish(%s)", v);
        else if (p->pat_struct.path) {
            char *q = type_text(p->pat_struct.path);
            r = fmt("$isp(%s, %s)", v, q);
            free(q);
        } else r = fmt("%s != null", v);
        for (int i = 0; i < n; i++) {
            const char *k = map ? p->pat_map.keys[i] : p->pat_struct.fields.items[i].key;
            Node *sub = map ? p->pat_map.sub[i] : p->pat_struct.fields.items[i].val;
            Node *def = !map && i < p->pat_struct.defaults.len ? p->pat_struct.defaults.items[i] : NULL;
            char *q = str_lit(k), *one = fmt("$g(%s, %s)", v, q);
            free(q);
            if (def) { char *e = ex(def), *t = fmt("(%s ?? %s)", one, e); free(e); free(one); one = t; }
            /* a key that isn't there reads as null, which only _ takes */
            if (map && !(sub && VAL_TAG(sub) == NODE_PAT_WILD)) r = both(r, fmt("%s != null", one));
            r = both(r, sub ? pat_test(sub, one) : pat_bind(k, one));
            free(one);
        }
        return r;
    }
    case NODE_PAT_STRING_CONCAT: {
        char *q = str_lit(p->pat_str_concat.prefix);
        char *r = fmt("(typeof %s === \"string\" && %s.startsWith(%s))", v, v, q);
        if (p->pat_str_concat.rest) {
            char *t = fmt("%s.slice(%s.length)", v, q);
            r = both(r, pat_test(p->pat_str_concat.rest, t));
            free(t);
        }
        free(q);
        return r;
    }
    case NODE_PAT_REGEX: {
        char *q = str_lit(p->pat_regex.pattern), *r = fmt("$full(%s, %s)", v, q);
        free(q);
        return r;
    }
    default:
        refuse(p, "this pattern");
        return xs_strdup("true");
    }
}

static void match(Node *n, Dest d) {
    char *v = ex(n->match.subject);
    if (VAL_TAG(n->match.subject) != NODE_IDENT || !is_stable(n->match.subject, v)) v = spill(v);
    int closes = 0, open = 0, covered = 0;
    for (int i = 0; i < n->match.arms.len && !covered; i++) {
        MatchArm *arm = &n->match.arms.items[i];
        int mark = g_nb;
        SB names, *was = g_pat_names, pre, *o = O;
        sb_init(&names);
        sb_init(&pre);
        g_pat_names = &names;
        O = &pre;
        if (open) D++;
        char *t = pat_test(arm->pattern, v);
        for (int k = mark; k < g_nb; k++) g_b[k].pending = 0;
        int before = pre.len;
        char *g = NULL, *gp = NULL;
        if (arm->guard) gp = apart(test, arm->guard, &g, 0);
        if (open) D--;
        O = o;
        g_pat_names = was;
        int statements = before > 0 || names.len > 0 || (gp && *gp);
        if (open && statements) { out("} else {"); D++; closes++; open = 0; }
        if (names.len) out("let %s;", names.data);
        if (before) sb_add(O, pre.data);
        if (g && *gp) {
            /* the guard takes statements of its own */
            char *ok = temp();
            out("%s = false;", ok);
            out("if (%s) {", t);
            D++;
            sb_add(O, gp);
            out("%s = %s;", ok, g);
            D--;
            out("}");
            free(t);
            t = ok;
        } else if (g) t = both(t, xs_strdup(g));
        covered = strcmp(t, "true") == 0;
        if (covered && open) out("} else {");
        else if (covered) out("{");
        else out("%sif (%s) {", open ? "} else " : "", t);
        D++;
        body_to(arm->body, d);
        D--;
        open = 1;
        free(t); free(g); free(gp); free(names.data); free(pre.data);
        scope_pop(mark);
    }
    if (!covered) {
        if (open) out("} else {");
        out(open ? "    $nomatch();" : "$nomatch();");
    }
    if (open) out("}");
    while (closes--) { D--; out("}"); }
    free(v);
}

/* ---- declarations ---- */

static int g_scope;        /* where the block being emitted has its names from */

/* let name = v, in the scope's own variable if it was set aside */
static void let_to(const char *name, char *v) {
    if (strcmp(name, "_") == 0) { finish(NOWHERE, v); return; }
    for (int i = g_heads[hash_name(name) % N_BUCKETS]; i >= g_scope; i = g_b[i].prev) {
        if (strcmp(g_b[i].name, name) != 0 || g_b[i].kind != B_VAR) continue;
        if (g_b[i].pending == 1) {
            g_b[i].pending = 0;
            out("%s %s = %s;", g_b[i].fixed ? "const" : "let", g_b[i].js, v);
            free(v);
            return;
        }
        if (g_b[i].pending == 2) {       /* the top level has one of each name */
            out("%s%s = %s;", g_b[i].decl ? "" : "let ", g_b[i].js, v);
            g_b[i].decl = (Node *)g_b[i].js;
            free(v);
            return;
        }
        break;
    }
    Bind *b = declare(name, B_VAR, NULL);
    out("%s %s = %s;", b->fixed ? "const" : "let", b->js, v);
    free(v);
}

static char *param_names(ParamList *pl) {
    SB s;
    sb_init(&s);
    sb_addc(&s, '[');
    for (int i = 0; i < pl->len; i++) {
        char *t = fmt("%s\"%s%s\"", i ? ", " : "", pl->items[i].variadic ? "..." : "", pl->items[i].name ? pl->items[i].name : "");
        sb_add(&s, t);
        free(t);
    }
    sb_addc(&s, ']');
    return sb_finish(&s);
}

static void fn_decl(Node *n, const char *js) {
    int gen = !n->fn_decl.is_generator && known(n->fn_decl.name, N_FN_WAITS);
    char *f = fn_text(js, &n->fn_decl.params, n->fn_decl.body, gen && g_waits, n->fn_decl.is_generator, n);
    sb_indent(O, D);
    sb_add(O, f);
    sb_addc(O, '\n');
    free(f);
}

/* decorators that wrap, then the ones that put a function on a schedule */
static void decorated(Node *n, const char *js) {
    if (fn_wrapper(n)) {
        char *f = fn_text(NULL, &n->fn_decl.params, n->fn_decl.body,
                          g_waits && known(n->fn_decl.name, N_FN_WAITS), n->fn_decl.is_generator, n);
        for (int i = 0; i < n->fn_decl.n_decorators; i++) {
            Decorator *d = &n->fn_decl.decorators[i];
            if (!is_in(g_wrappers, d->name)) continue;
            char *a = d->n_args ? ex(d->args[0]) : xs_strdup("null"), *t;
            if (strcmp(d->name, "retry") == 0) t = fmt("$wrap.retry(%s, %s)", f, a);
            else t = fmt("$wrap.%s(%s, \"%s\")", d->name, f, n->fn_decl.name);
            free(a);
            free(f);
            f = t;
        }
        out("const %s = %s;", js, f);
        free(f);
    }
    int once_ = 0;
    for (int i = 0; i < n->fn_decl.n_decorators; i++) if (strcmp(n->fn_decl.decorators[i].name, "once") == 0) once_ = 1;
    for (int i = 0; i < n->fn_decl.n_decorators; i++) {
        Decorator *d = &n->fn_decl.decorators[i];
        if (strcmp(d->name, "throttle") == 0 || strcmp(d->name, "debounce") == 0) refuse(n, "@%s", d->name);
        if (strcmp(d->name, "export") == 0 && d->n_args && VAL_TAG(d->args[0]) == NODE_LIT_STRING)
            bind_as(d->args[0]->lit_string.sval, xs_strdup(js), B_FN, n);
        if (!is_in(g_triggers, d->name)) continue;
        NodeList l = { d->args, d->n_args, d->n_args };
        char *a = array_text(&l);
        out("$trig.push({ name: \"%s\", fn: \"%s\", f: %s, a: [%s], once: %s });", d->name, n->fn_decl.name, js, a,
            once_ ? "true" : "false");
        free(a);
    }
}

static const char *decl_name(Node *s, int *kind) {
    switch (VAL_TAG(s)) {
    case NODE_STRUCT_DECL: *kind = B_TYPE; return s->struct_decl.name;
    case NODE_CLASS_DECL:  *kind = B_TYPE; return s->class_decl.name;
    case NODE_ACTOR_DECL:  *kind = B_TYPE; return s->actor_decl.name;
    case NODE_ENUM_DECL:   *kind = B_ENUM; return s->enum_decl.name;
    case NODE_TRAIT_DECL:  *kind = B_NONE; return s->trait_decl.name;
    case NODE_EFFECT_DECL: *kind = B_NONE; return s->effect_decl.name;
    case NODE_MODULE_DECL: *kind = B_VAR;  return s->module_decl.name;
    case NODE_TAG_DECL:    *kind = B_FN;   return s->tag_decl.name;
    case NODE_BIND:        *kind = B_VAR;  return s->bind_decl.name;
    default: return NULL;
    }
}

static void import_names(Node *n) {
    const char *name = n->import.nparts ? n->import.path[0] : "";
    const JsModule *m = n->import.nparts == 1 ? rt_module(name) : NULL;
    if (!m) {
        refuse(n, rt_lists(js_rt_no_modules, name) ? "the %s module" : "import %s, which isn't a standard module", name);
        return;
    }
    char *js = fmt("$mod_%s", m->name);
    if (!n->import.nitems) {
        Bind *b = bind_as(n->import.alias ? n->import.alias : name, js, B_MOD, NULL);
        b->mod = m;
        b->fixed = !known(b->name, N_ASSIGNED);
        return;
    }
    for (int i = 0; i < n->import.nitems; i++) {
        const char *it = n->import.items[i];
        if (!rt_lists(m->names, it)) {
            refuse(n, rt_lists(m->missing, it) ? "%s.%s" : "%s.%s, which the module doesn't have", m->name, it);
            continue;
        }
        char *f = fmt("%s.f", js);
        bind_as(it, dot(f, it), B_VAR, NULL)->fixed = 1;
        free(f);
    }
    free(js);
}

/* Names the block's statements can use before they're declared: its
   functions, which JS hoists too, its types, and at the top level of a
   program or module its variables. */
static void hoist(NodeList *l, int top) {
    int from = g_nb;
    for (int i = 0; i < l->len; i++) {
        Node *s = l->items[i];
        if (!s) continue;
        if (VAL_TAG(s) == NODE_EXPR_STMT && s->expr_stmt.expr && VAL_TAG(s->expr_stmt.expr) == NODE_IMPORT) s = s->expr_stmt.expr;
        const char *name = NULL;
        int kind = B_VAR;
        if (VAL_TAG(s) == NODE_IMPORT) { import_names(s); continue; }
        if (VAL_TAG(s) == NODE_FN_DECL && s->fn_decl.name && s->fn_decl.name[0] && s->fn_decl.name[0] != '<' && s->fn_decl.body) {
            Bind *b = NULL;
            for (int k = from; k < g_nb; k++) if (g_b[k].kind == B_FN && g_b[k].decl == NULL) continue;
                else if (g_b[k].kind == B_FN && strcmp(g_b[k].name, s->fn_decl.name) == 0) b = &g_b[k];
            if (!b) { declare(s->fn_decl.name, B_FN, s); continue; }
            /* a second one, by how many it takes */
            int same = b->decl->fn_decl.params.len == s->fn_decl.params.len;
            for (int k = 0; k < b->n_more; k++) if (b->more[k]->fn_decl.params.len == s->fn_decl.params.len) same = 1;
            if (same) continue;
            if (b->n_more == 7) { refuse(s, "more than 8 functions named %s", s->fn_decl.name); continue; }
            b->more[b->n_more] = s;
            char *js = js_name(s->fn_decl.name);
            b->more_js[b->n_more++] = js;
            continue;
        }
        name = decl_name(s, &kind);
        if (name) {
            Bind *b = declare(name, kind, s);
            if (kind == B_NONE) continue;
            if (kind != B_FN) b->pending = kind == B_VAR ? 1 : 0;
            continue;
        }
        if (!top) continue;
        if ((VAL_TAG(s) == NODE_LET || VAL_TAG(s) == NODE_VAR) && s->let.name &&
            (!s->let.pattern || VAL_TAG(s->let.pattern) == NODE_PAT_IDENT)) name = s->let.name;
        else if (VAL_TAG(s) == NODE_CONST) name = s->const_.name;
        else if (VAL_TAG(s) == NODE_USE && !s->use_.is_plugin) {
            for (int k = 0; k < s->use_.nnames; k++)
                declare(s->use_.name_aliases && s->use_.name_aliases[k] ? s->use_.name_aliases[k] : s->use_.names[k], B_VAR, NULL)->pending = 1;
            if (!s->use_.nnames && s->use_.alias) name = s->use_.alias;
        }
        if (!name || strcmp(name, "_") == 0) continue;
        Bind *b = NULL;
        for (int k = from; k < g_nb; k++) if (g_b[k].kind == B_VAR && strcmp(g_b[k].name, name) == 0) b = &g_b[k];
        if (b) { b->fixed = 0; b->pending = 2; }
        else declare(name, B_VAR, NULL)->pending = 1;
    }
    int to = g_nb;
    for (int k = from; k < to; k++) {
        if (g_b[k].kind != B_FN || !g_b[k].decl || VAL_TAG(g_b[k].decl) != NODE_FN_DECL) continue;
        char *js = xs_strdup(g_b[k].js);
        Node *d = g_b[k].decl;
        decorated(d, js);
        if (!fn_wrapper(d)) {
            if (g_names && d->fn_decl.params.len) {
                char *p = param_names(&d->fn_decl.params);
                out("$names(%s, %s);", js, p);
                free(p);
            }
            if (d->fn_decl.inferred_pure && known("__pure?", N_USED)) out("$pure(%s);", js);
        }
        free(js);
    }
}

static char *method_one(Node *m, Node *actor) {
    ParamList *pl = &m->fn_decl.params;
    const char *name = m->fn_decl.name;
    int gen = g_waits && !m->fn_decl.is_generator && known(name, N_METHOD_WAITS);
    char *f = fn_text(NULL, pl, m->fn_decl.body, gen, m->fn_decl.is_generator, actor ? actor : m), *t;
    if (actor) {
        if (gen) { t = fmt("$lock(%s)", f); free(f); f = t; }
        return f;
    }
    if (strcmp(name, "init") == 0 || strcmp(name, "new") == 0) {
        int need = 0, rest = 0, n = pl->len - (takes_self(pl) ? 1 : 0);
        for (int i = takes_self(pl) ? 1 : 0; i < pl->len; i++) {
            if (pl->items[i].variadic) rest = 1;
            else if (!pl->items[i].default_val) need = i + (takes_self(pl) ? 0 : 1);
        }
        t = fmt("$arity(%s, %d, %d, %s)", f, need, n, rest ? "true" : "false");
        free(f);
        f = t;
    }
    if (!takes_self(pl)) { t = fmt("$stat(%s)", f); free(f); f = t; }
    return f;
}

static char *methods_text(NodeList *l, Node *actor) {
    SB s;
    sb_init(&s);
    sb_add(&s, "{\n");
    D++;
    for (int i = 0; i < l->len; i++) {
        Node *m = l->items[i];
        if (!m || VAL_TAG(m) != NODE_FN_DECL || !m->fn_decl.name || !m->fn_decl.body) continue;
        char *f = method_one(m, actor), *k = prop(m->fn_decl.name);
        sb_indent(&s, D);
        sb_add(&s, k);
        sb_add(&s, ": ");
        sb_add(&s, f);
        sb_add(&s, ",\n");
        free(f);
        free(k);
    }
    D--;
    sb_indent(&s, D);
    sb_addc(&s, '}');
    return sb_finish(&s);
}

static char *fields_text(NodePairList *l) {
    Node **ns = xs_calloc((size_t)l->len + 1, sizeof(Node *));
    char **e = xs_calloc((size_t)l->len + 1, sizeof(char *));
    for (int i = 0; i < l->len; i++) ns[i] = l->items[i].val;
    operands(ns, l->len, e, strict());
    SB s;
    sb_init(&s);
    for (int i = 0; i < l->len; i++) {
        char *k = str_lit(l->items[i].key), *t = fmt("%s[%s, %s]", i ? ", " : "", k, e[i]);
        sb_add(&s, t);
        free(k); free(t); free(e[i]);
    }
    free(ns);
    free(e);
    return sb_finish(&s);
}

static void type_decl(const char *kind, const char *name, char *bases, NodePairList *fields) {
    char *f = fields_text(fields);
    out("const %s = new $Type(\"%s\", \"%s\", [%s], [%s]);", lookup(name)->js, kind, name, bases, f);
    free(f);
}

static void class_decl(Node *n) {
    SB b;
    sb_init(&b);
    for (int i = 0; i < n->class_decl.nbases; i++) {
        char *e = load_name(n, n->class_decl.bases[i]);
        if (i) sb_add(&b, ", ");
        sb_add(&b, e);
        free(e);
    }
    NodePairList f = nodepairlist_new();
    for (int i = 0; i < n->class_decl.members.len; i++) {
        Node *m = n->class_decl.members.items[i];
        if (m && (VAL_TAG(m) == NODE_LET || VAL_TAG(m) == NODE_VAR) && m->let.name) nodepairlist_push(&f, m->let.name, m->let.value);
    }
    type_decl("class", n->class_decl.name, sb_finish(&b), &f);
    for (int i = 0; i < f.len; i++) free(f.items[i].key);
    free(f.items);
    free(b.data);
    int mark = g_nb;
    char *js = xs_strdup(lookup(n->class_decl.name)->js);
    if (n->class_decl.nbases) bind_as("super", xs_strdup(js), B_SUPER, NULL)->fixed = 1;
    char *m = methods_text(&n->class_decl.members, NULL);
    scope_pop(mark);
    if (strlen(m) > 8 || strchr(m, ':')) out("$impl(%s, null, %s);", js, m);
    free(m);
    free(js);
}

static void enum_decl(Node *n) {
    SB s;
    sb_init(&s);
    for (int i = 0; i < n->enum_decl.variants.len; i++) {
        EnumVariant *v = &n->enum_decl.variants.items[i];
        char *k = prop(v->name), *t;
        if (v->is_struct && v->field_names.len) {
            SB f;
            sb_init(&f);
            for (int j = 0; j < v->field_names.len; j++) {
                Node *fn = v->field_names.items[j];
                const char *nm = !fn ? "?" : VAL_TAG(fn) == NODE_IDENT ? fn->ident.name : VAL_TAG(fn) == NODE_LIT_STRING ? fn->lit_string.sval : "?";
                char *q = str_lit(nm);
                if (j) sb_add(&f, ", ");
                sb_add(&f, q);
                free(q);
            }
            t = fmt("%s%s: [%s]", i ? ", " : "", k, f.data);
            free(f.data);
        } else t = fmt("%s%s: %d", i ? ", " : "", k, v->fields.len);
        sb_add(&s, t);
        free(t);
        free(k);
    }
    out("const %s = new $Enum(\"%s\", { %s });", lookup(n->enum_decl.name)->js, n->enum_decl.name, sb_finish(&s));
    free(s.data);
}

static void statements(NodeList *l) {
    for (int i = 0; i < l->len && !g_refused[0]; i++) st(l->items[i], NOWHERE);
}

/* the names a file or module gives out, as "a", a, "b", b */
static void member(SB *s, const char *pub, const char *name, int obj) {
    Bind *b = lookup(name);
    if (!b || b->kind == B_NONE) return;
    char *v = load_name(NULL, name), *q = str_lit(pub);
    char *t = fmt(obj ? "%s%s: %s" : "%s%s, %s", s->len ? ", " : "", q, v);
    sb_add(s, t);
    free(t); free(q); free(v);
}
static const char *stmt_name(Node *s) {
    int k;
    if (VAL_TAG(s) == NODE_LET || VAL_TAG(s) == NODE_VAR) return s->let.name;
    if (VAL_TAG(s) == NODE_CONST) return s->const_.name;
    if (VAL_TAG(s) == NODE_FN_DECL) return s->fn_decl.name;
    return VAL_TAG(s) == NODE_TRAIT_DECL || VAL_TAG(s) == NODE_EFFECT_DECL ? NULL : decl_name(s, &k);
}

/* every `use` runs the file again, with its own variables */
static void use(Node *n) {
    if (n->use_.is_plugin) { refuse(n, "plugins"); return; }
    if (!n->use_.path) return;
    int k = use_load(n->use_.path);
    if (k < 0) { refuse(n, "use \"%s\", which can't be loaded", n->use_.path); return; }
    if (g_uses[k].busy) { refuse(n, "use \"%s\", which uses this file", n->use_.path); return; }
    Node *p = g_uses[k].prog;
    int any = 0;
    for (int i = 0; i < p->program.stmts.len; i++) if (VAL_TAG(p->program.stmts.items[i]) == NODE_EXPORT) any = 1;
    /* the names it has, for what a selective use asks for */
    for (int j = 0; j < n->use_.nnames; j++) {
        int has = 0;
        for (int i = 0; i < p->program.stmts.len; i++) {
            Node *s = p->program.stmts.items[i];
            const char *nm = any ? NULL : stmt_name(s);
            if (nm && strcmp(nm, n->use_.names[j]) == 0) has = 1;
            for (int e = 0; VAL_TAG(s) == NODE_EXPORT && e < s->export_.nnames; e++)
                if (strcmp(s->export_.aliases[e] ? s->export_.aliases[e] : s->export_.names[e], n->use_.names[j]) == 0) has = 1;
        }
        if (!has) refuse(n, "%s, which \"%s\" doesn't have", n->use_.names[j], n->use_.path);
    }
    char dir[sizeof g_dir];
    int mark = g_nb, floor = g_floor, scope = g_scope;
    memcpy(dir, g_dir, sizeof dir);
    set_dir(g_uses[k].path);
    g_uses[k].busy = 1;
    g_floor = g_scope = g_nb;
    hoist(&p->program.stmts, 1);
    statements(&p->program.stmts);
    SB s;
    sb_init(&s);
    for (int i = 0; i < p->program.stmts.len; i++) {
        Node *x = p->program.stmts.items[i];
        if (VAL_TAG(x) == NODE_EXPORT)
            for (int e = 0; e < x->export_.nnames; e++) {
                if (!lookup(x->export_.names[e])) refuse(x, "export of %s, which isn't defined", x->export_.names[e]);
                member(&s, x->export_.aliases[e] ? x->export_.aliases[e] : x->export_.names[e], x->export_.names[e], 1);
            }
        else if (!any && stmt_name(x)) member(&s, stmt_name(x), stmt_name(x), 1);
    }
    scope_pop(mark);
    g_floor = floor;
    g_scope = scope;
    g_uses[k].busy = 0;
    memcpy(g_dir, dir, sizeof dir);
    char *js = js_name("$file");
    out("const %s = new $Mod(\"%s\", { __proto__: null, %s });", js, n->use_.alias ? n->use_.alias : "", s.data ? s.data : "");
    free(s.data);
    if (n->use_.nnames) {
        for (int j = 0; j < n->use_.nnames; j++) {
            char *q = str_lit(n->use_.names[j]), *v = fmt("$g(%s, %s)", js, q);
            let_to(n->use_.name_aliases && n->use_.name_aliases[j] ? n->use_.name_aliases[j] : n->use_.names[j], v);
            free(q);
        }
    } else if (n->use_.alias) let_to(n->use_.alias, xs_strdup(js));
    free(js);
}

static void module_decl(Node *n) {
    int mark = g_nb, scope = g_scope;
    g_scope = g_nb;
    hoist(&n->module_decl.body, 1);
    statements(&n->module_decl.body);
    SB s;
    sb_init(&s);
    for (int i = 0; i < n->module_decl.body.len; i++) {
        const char *nm = stmt_name(n->module_decl.body.items[i]);
        if (nm) member(&s, nm, nm, 0);
    }
    scope_pop(mark);
    g_scope = scope;
    let_to(n->module_decl.name, fmt("$module(%s)", s.data ? s.data : ""));
    free(s.data);
}

static void dep_walk(Node **slot, void *ud) {
    Node *n = *slot;
    Bind *b = VAL_TAG(n) == NODE_IDENT && n->ident.name ? lookup(n->ident.name) : NULL;
    if (b && b->kind == B_VAR) {
        char *q = fmt("%s\"%s\"", ((SB *)ud)->len ? ", " : "", b->js);
        sb_add(ud, q);
        free(q);
    }
    kids(n, dep_walk, ud);
}

/* bind name = expr: worked out again whenever something it names changes */
static void reactive(Node *n) {
    SB deps;
    sb_init(&deps);
    if (waits(n->bind_decl.expr)) refuse(n, "a bind that waits");
    dep_walk(&n->bind_decl.expr, &deps);
    char *f = closure(n->bind_decl.expr);
    let_to(n->bind_decl.name, xs_strdup("null"));
    const char *js = lookup(n->bind_decl.name)->js;
    out("$react([%s], %s, ($v) => { %s = $v; }, \"%s\");", deps.data ? deps.data : "", f, js, js);
    free(f);
    free(deps.data);
}

/* ---- statements ---- */

static void try_(Node *n, Dest d) {
    int has = n->try_.catch_arms.len > 0;
    F->trys++;
    out("try {");
    D++;
    body_to(n->try_.body, d);
    D--;
    if (has || !n->try_.finally_block) {
        char *e = js_name("$e");
        out("} catch (%s) {", e);
        D++;
        int mark = g_nb;
        if (has) {
            MatchArm *a = &n->try_.catch_arms.items[0];
            Node *p = a->pattern;
            const char *name = p && VAL_TAG(p) == NODE_PAT_IDENT ? p->pat_ident.name : p && VAL_TAG(p) == NODE_IDENT ? p->ident.name : NULL;
            if (name && strcmp(name, "_") != 0) let_one(name, fmt("$caught(%s)", e));
            else out("$caught(%s);", e);
            body_to(a->body, d);
        } else {
            out("$caught(%s);", e);
            finish(d, xs_strdup("null"));
        }
        scope_pop(mark);
        D--;
        free(e);
    }
    F->trys--;
    if (n->try_.finally_block) {
        out("} finally {");
        D++;
        F->trys++;
        body_to(n->try_.finally_block, NOWHERE);
        F->trys--;
        D--;
    }
    out("}");
}

static void with(Node *n, Dest d) {
    int mark = g_nb;
    char *v = spill(ex(n->with_.expr));
    if (n->with_.name) let_one(n->with_.name, xs_strdup(v));
    F->trys++;
    out("try {");
    D++;
    body_to(n->with_.body, d);
    D--;
    F->trys--;
    out("} finally {");
    D++;
    finish(NOWHERE, done_call(fmt("$shut(%s)", v), known("close", N_METHOD_WAITS | N_KEY)));
    D--;
    out("}");
    free(v);
    scope_pop(mark);
}

/* a branch of an if: its text, so a condition that takes statements can
   go in front of it */
static void if_(Node *n, Dest d) {
    int closes = 0;
    for (int i = -1; i < n->if_expr.elif_conds.len; i++) {
        Node *c = i < 0 ? n->if_expr.cond : n->if_expr.elif_conds.items[i];
        char *t, *pre = apart(test, c, &t, i < 0 ? 0 : 1);
        if (i < 0) { sb_add(O, pre); out("if (%s) {", t); }
        else if (!*pre) out("} else if (%s) {", t);
        else {
            out("} else {");
            D++;
            closes++;
            sb_add(O, pre);
            out("if (%s) {", t);
        }
        free(t);
        free(pre);
        D++;
        body_to(i < 0 ? n->if_expr.then : n->if_expr.elif_thens.items[i], d);
        D--;
    }
    if (n->if_expr.else_branch || d.k != TO_NOTHING) {
        out("} else {");
        D++;
        if (n->if_expr.else_branch) body_to(n->if_expr.else_branch, d);
        else finish(d, xs_strdup("null"));
        D--;
    }
    out("}");
    while (closes--) { D--; out("}"); }
}

/* a block's statements, in the JS block around them: names are never
   reused in sight of each other, so it needs none of its own */
static void block(Node *n, Dest d) {
    if (VAL_TAG(n) != NODE_BLOCK) { st(n, d); return; }
    int mark = g_nb, scope = g_scope;
    g_scope = g_nb;
    hoist(&n->block.stmts, 0);
    statements(&n->block.stmts);
    if (n->block.expr) st(n->block.expr, d);
    else if (d.k != TO_NOTHING) {
        Node *last = n->block.stmts.len ? n->block.stmts.items[n->block.stmts.len - 1] : NULL;
        if (!(last && (VAL_TAG(last) == NODE_RETURN || VAL_TAG(last) == NODE_THROW))) finish(d, xs_strdup("null"));
    }
    scope_pop(mark);
    g_scope = scope;
}

static void st(Node *n, Dest d) {
    if (g_refused[0]) return;
    if (!n) { finish(d, xs_strdup("null")); return; }
    switch (VAL_TAG(n)) {
    case NODE_EXPR_STMT: st(n->expr_stmt.expr, d); return;
    case NODE_BLOCK: {
        /* a block in a loop or with closures gets fresh variables each
           time round from the JS block it's in */
        block(n, d);
        return;
    }
    case NODE_DO_EXPR: body_to(n->do_expr.body, d); return;
    case NODE_IF: if_(n, d); return;
    case NODE_MATCH: match(n, d); return;
    case NODE_FOR: case NODE_WHILE: case NODE_LOOP: loop(n, d); return;
    case NODE_TRY: try_(n, d); return;
    case NODE_WITH: with(n, d); return;
    case NODE_RETURN: {
        if (!F->inlined) { st(n->ret.value, RESULT); return; }
        jump(n, 0, NULL, ex(n->ret.value));
        return;
    }
    case NODE_BREAK: jump(n, 1, n->brk.label, ex(n->brk.value)); return;
    case NODE_CONTINUE: jump(n, 2, n->cont.label, xs_strdup("null")); return;
    case NODE_THROW: {
        char *e = ex(n->throw_.value);
        out("throw %s;", e);
        free(e);
        return;
    }
    case NODE_RESUME:
        if (d.k == TO_RETURN && F->arm && !F->trys) {
            char *v = ex(n->resume_.value);
            out("return new $Tail(%s);", v);
            free(v);
            return;
        }
        break;
    case NODE_DEFER: {
        char *f = closure(n->defer_.body);
        Fn *f0 = F;
        while (f0->inlined) f0 = f0->up;
        f0->defers = 1;
        char *t = once(fmt("$df.push(%s)", f));
        out("%s;", t);
        free(f);
        free(t);
        finish(d, xs_strdup("null"));
        return;
    }
    case NODE_LET: case NODE_VAR: {
        Node *p = n->let.pattern;
        char *v = n->let.value ? ex(n->let.value) : xs_strdup("null");
        if (p && (VAL_TAG(p) == NODE_PAT_TUPLE || VAL_TAG(p) == NODE_PAT_SLICE || VAL_TAG(p) == NODE_PAT_STRUCT ||
                  VAL_TAG(p) == NODE_PAT_MAP)) {
            v = keep(n->let.value, v);
            let_pat(p, v);
            free(v);
        } else {
            const char *name = n->let.name ? n->let.name : p && VAL_TAG(p) == NODE_PAT_IDENT ? p->pat_ident.name : "_";
            let_to(name, v);
            if (n->let.contract) {
                char *c = test(n->let.contract);
                char *m = fmt("contract violation: value does not satisfy 'where' constraint for '%s'", name), *q = str_lit(m);
                out("if (!%s) throw %s;", c, q);
                free(c); free(m); free(q);
            }
        }
        finish(d, xs_strdup("null"));
        return;
    }
    case NODE_CONST: let_to(n->const_.name, ex(n->const_.value)); finish(d, xs_strdup("null")); return;
    case NODE_FN_DECL: {
        if (!n->fn_decl.name || !n->fn_decl.name[0] || n->fn_decl.name[0] == '<') break;
        Bind *b = lookup(n->fn_decl.name);
        if (n->fn_decl.body && !(b && b->kind == B_FN)) {
            /* the last thing in a block, which hoisting doesn't look at */
            NodeList one = { &n, 1, 1 };
            hoist(&one, 0);
            b = lookup(n->fn_decl.name);
        }
        if (b && b->kind == B_FN && n->fn_decl.body) {
            const char *js = b->decl == n ? b->js : NULL;
            for (int i = 0; i < b->n_more; i++) if (b->more[i] == n) js = b->more_js[i];
            if (js && !fn_wrapper(n)) { char *t = xs_strdup(js); fn_decl(n, t); free(t); }
        }
        finish(d, d.k == TO_NOTHING ? xs_strdup("null") : load_name(n, n->fn_decl.name));
        return;
    }
    case NODE_TAG_DECL: {
        Bind *b = lookup(n->tag_decl.name);
        if (!b || b->kind != B_FN) b = declare(n->tag_decl.name, B_FN, n);
        char *js = xs_strdup(b->js), *f = fn_text(js, &n->tag_decl.params, n->tag_decl.body, g_waits, 0, n);
        out("%s", f);
        free(f);
        free(js);
        finish(d, xs_strdup("null"));
        return;
    }
    case NODE_STRUCT_DECL: case NODE_CLASS_DECL: case NODE_ENUM_DECL: case NODE_ACTOR_DECL: {
        int k;
        const char *name = decl_name(n, &k);
        Bind *b = lookup(name);
        if (!b || b->decl != n) declare(name, k, n);
        if (VAL_TAG(n) == NODE_STRUCT_DECL) type_decl("struct", name, "", &n->struct_decl.fields);
        else if (VAL_TAG(n) == NODE_CLASS_DECL) class_decl(n);
        else if (VAL_TAG(n) == NODE_ENUM_DECL) enum_decl(n);
        else {
            type_decl("actor", name, "", &n->actor_decl.state_fields);
            char *m = methods_text(&n->actor_decl.methods, n);
            out("$impl(%s, null, %s);", lookup(name)->js, m);
            free(m);
        }
        finish(d, xs_strdup("null"));
        return;
    }
    case NODE_IMPL_DECL: {
        Bind *b = lookup(n->impl_decl.type_name);
        static const char *const builtin[] = { "int", "float", "str", "bool", "array", "map", "tuple", "range", NULL };
        if (!b && is_in(builtin, n->impl_decl.type_name)) { refuse(n, "impl for %s", n->impl_decl.type_name); return; }
        char *js = b ? load_name(n, n->impl_decl.type_name) : fmt("$anon(\"%s\")", n->impl_decl.type_name), *m = methods_text(&n->impl_decl.members, NULL);
        if (n->impl_decl.trait_name) out("$impl(%s, \"%s\", %s);", js, last_part(n->impl_decl.trait_name), m);
        else out("$impl(%s, null, %s);", js, m);
        free(js);
        free(m);
        finish(d, xs_strdup("null"));
        return;
    }
    case NODE_TRAIT_DECL: {
        char *m = methods_text(&n->trait_decl.methods, NULL);
        char *s = n->trait_decl.super_trait ? fmt("\"%s\"", n->trait_decl.super_trait) : xs_strdup("null");
        out("$trait(\"%s\", %s, %s);", n->trait_decl.name, s, m);
        free(m);
        free(s);
        finish(d, xs_strdup("null"));
        return;
    }
    case NODE_IMPORT: {
        /* bound by hoist, where that looked */
        const char *nm = n->import.nitems ? n->import.items[0] : n->import.alias ? n->import.alias : n->import.nparts ? n->import.path[0] : "";
        if (!lookup(nm)) import_names(n);
        return;
    }
    case NODE_USE: use(n); return;
    case NODE_EXPORT: case NODE_EFFECT_DECL: case NODE_TYPE_ALIAS: finish(d, xs_strdup("null")); return;
    case NODE_MODULE_DECL: module_decl(n); finish(d, xs_strdup("null")); return;
    case NODE_BIND: reactive(n); finish(d, xs_strdup("null")); return;
    case NODE_DEL: {
        Bind *b = resolve(n->del_.name);
        if (!b) refuse(n, "the name %s, which isn't defined", n->del_.name);
        else out("%s = $DEL;", b->js);
        finish(d, xs_strdup("null"));
        return;
    }
    default: break;
    }
    finish(d, ex(n));
}

/* ---- the program ---- */

/* the runtime's text, with its generators made plain functions when
   nothing in the program waits */
static void runtime_text(SB *s, const char *t) {
    if (g_waits) { sb_add(s, t); return; }
    for (const char *p = t; *p; ) {
        const char *a = strstr(p, "yield* "), *b = strstr(p, "function*");
        const char *e = a && (!b || a < b) ? a : b;
        if (!e) { sb_add(s, p); return; }
        sb_addn(s, p, (int)(e - p));
        if (e == b) sb_add(s, "function");
        p = e + (e == b ? 9 : 7);
    }
}

static void scan_alias(Node **slot, void *ud) {
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_TYPE_ALIAS && n->type_alias.name && n->type_alias.target) {
        char *t = fmt("%s=%s", n->type_alias.name, n->type_alias.target);
        alias_of(t);
        free(t);
    }
    kids(n, scan_alias, ud);
}

char *transpile_js(Node *program, const char *filename) {
    if (!program || VAL_TAG(program) != NODE_PROGRAM) return xs_strdup("");
    g_refused[0] = 0;
    g_file = filename;
    g_waits = g_multi = g_iter_waits = g_names = g_own_ops = g_sched = 0;
    g_n_mods = g_n_uses = 0;
    g_nb = g_floor = g_scope = 0;
    g_ways = NULL;
    F = NULL;
    for (int i = 0; i < N_BUCKETS; i++) g_heads[i] = -1;
    alias_of(NULL);
    g_dir[0] = 0;
    if (filename) set_dir(filename);

    purity_analyze(program);
    Node *p = program;
    scan(&p, NULL);
    scan_alias(&p, NULL);
    scan_mods(&p, NULL);
    for (int i = 0; i < g_n_uses; i++) {
        scan_alias(&g_uses[i].prog, NULL);
        scan_mods(&g_uses[i].prog, NULL);
    }
    find_waiting(program);

    SB body, all;
    Fn f;
    sb_init(&body);
    sb_init(&all);
    O = &body;
    D = 1;
    fn_push(&f, g_waits);
    hoist(&program->program.stmts, 1);
    statements(&program->program.stmts);
    int has_main = 0;
    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *s = program->program.stmts.items[i];
        if (s && VAL_TAG(s) == NODE_FN_DECL && s->fn_decl.name && strcmp(s->fn_decl.name, "main") == 0) has_main = 1;
    }
    if (has_main && !g_refused[0]) {
        Node id, c;
        memset(&id, 0, sizeof id);
        memset(&c, 0, sizeof c);
        id.tag = NODE_IDENT;
        id.ident.name = "main";
        c.tag = NODE_CALL;
        c.call.callee = &id;
        st(&c, NOWHERE);
    }
    char *text = with_temps(body.data ? body.data : "");
    if (f.defers) {
        char *in = indented(text);
        free(text);
        text = fmt("    const $df = [];\n    try {\n%s    } finally {\n        while ($df.length) %s;\n    }\n", in,
                   g_waits ? "yield* $y($df.pop()())" : "$df.pop()()");
        free(in);
    }
    fn_pop();
    scope_pop(0);
    free(body.data);

    if (!g_refused[0]) {
        if (filename) {
            const char *a = strrchr(filename, '/'), *b = strrchr(filename, '\\');
            const char *base = a > b ? a + 1 : b ? b + 1 : filename;
            sb_add(&all, "// from ");
            sb_add(&all, base);
            sb_addc(&all, '\n');
        }
        sb_add(&all, "\"use strict\";\n");
        runtime_text(&all, js_rt_core);
        runtime_text(&all, g_waits ? js_rt_waits : js_rt_plain);
        if (g_waits) sb_add(&all, g_multi ? js_rt_multi : js_rt_handle);
        runtime_text(&all, g_sched ? js_rt_triggers : js_rt_no_triggers);
        const char *had[16];
        int n_had = 0;
        for (int i = 0; js_rt_modules[i].name; i++) {
            const JsModule *m = &js_rt_modules[i];
            if (!known(m->name, N_IMPORTED)) continue;
            for (int k = 0; k < 2 && m->uses[k]; k++) {
                int seen = 0;
                for (int j = 0; j < n_had; j++) if (had[j] == m->uses[k]) seen = 1;
                if (!seen && n_had < 16) { runtime_text(&all, m->uses[k]); had[n_had++] = m->uses[k]; }
            }
            runtime_text(&all, m->src);
        }
        sb_add(&all, g_waits ? "\n$main(function* () {\n" : "\n$main(() => {\n");
        sb_add(&all, text);
        sb_add(&all, "});\n");
    }
    free(text);
    for (int i = 0; i < g_n_uses; i++) {
        node_free(g_uses[i].prog);
        free(g_uses[i].path);
        free(g_uses[i].src);
    }
    g_n_uses = 0;
    facts_free();
    if (g_refused[0]) {
        fprintf(stderr, "error: --emit js can't take %s; run the program with xs\n", g_refused);
        free(all.data);
        return NULL;
    }
    return sb_finish(&all);
}
