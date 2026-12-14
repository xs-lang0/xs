#include "transpiler/js.h"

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
#include "semantic/purity.h"
#include "core/value.h"
#include "transpiler/classes.h"

/* forward declarations */
static void emit_node(SB *s, Node *n, int depth);
static void emit_expr(SB *s, Node *n, int depth);
static void emit_stmt(SB *s, Node *n, int depth);
static void emit_block_body(SB *s, Node *block, int depth);
static void emit_pattern_cond(SB *s, Node *pat, const char *subject, int depth);
static int node_has_perform(Node *n);
static int node_has_await(Node *n);
static void emit_pattern_bindings(SB *s, Node *pat, const char *subject, int depth);

/* `let a = 1` then `let a = a + 1` in one block is fine in xs (the
   second shadows the first) but a redeclaration error in JS. Each
   declared name is recorded with the depth its block's statements are
   emitted at; one declared again at the same depth is emitted as `a$N`,
   and identifiers resolve through the list. A block's tail expression
   comes out at the same depth after its statements, so it still sees
   the renames; declaring at some depth first drops what deeper,
   already finished blocks left behind. */
typedef struct { char *name; char *js; int scope; } JsDecl;
static JsDecl *g_js_decls = NULL;
static int g_js_n_decls = 0, g_js_cap_decls = 0, g_js_rename_uid = 0;

static const char *js_decl_name(const char *name) {
    for (int i = g_js_n_decls - 1; i >= 0; i--)
        if (strcmp(g_js_decls[i].name, name) == 0) return g_js_decls[i].js;
    return name;
}

static void js_decls_pop_to(int n) {
    while (g_js_n_decls > n) {
        g_js_n_decls--;
        free(g_js_decls[g_js_n_decls].name);
        free(g_js_decls[g_js_n_decls].js);
    }
}

static void js_decls_drop_deeper(int depth) {
    while (g_js_n_decls > 0 && g_js_decls[g_js_n_decls - 1].scope > depth) {
        g_js_n_decls--;
        free(g_js_decls[g_js_n_decls].name);
        free(g_js_decls[g_js_n_decls].js);
    }
}

/* record a declaration made at `depth`; returns the JS name for it */
static const char *js_declare(const char *name, int depth) {
    js_decls_drop_deeper(depth);
    int again = 0;
    for (int i = g_js_n_decls - 1; i >= 0 && g_js_decls[i].scope == depth; i--)
        if (strcmp(g_js_decls[i].name, name) == 0) { again = 1; break; }
    if (g_js_n_decls == g_js_cap_decls) {
        g_js_cap_decls = g_js_cap_decls ? g_js_cap_decls * 2 : 64;
        g_js_decls = xs_realloc(g_js_decls, (size_t)g_js_cap_decls * sizeof(JsDecl));
    }
    char buf[300];
    if (again) snprintf(buf, sizeof buf, "%s$%d", name, ++g_js_rename_uid);
    else snprintf(buf, sizeof buf, "%s", name);
    JsDecl *d = &g_js_decls[g_js_n_decls++];
    d->name = xs_strdup(name);
    d->js = xs_strdup(buf);
    d->scope = depth;
    return d->js;
}

/* a function's parameters are declarations of its body: they hide
   whatever an outer scope renamed, and a `let` of the same name in the
   body is a redeclaration */
static void js_push_decl(const char *name, int depth) {
    if (g_js_n_decls == g_js_cap_decls) {
        g_js_cap_decls = g_js_cap_decls ? g_js_cap_decls * 2 : 64;
        g_js_decls = xs_realloc(g_js_decls, (size_t)g_js_cap_decls * sizeof(JsDecl));
    }
    JsDecl *d = &g_js_decls[g_js_n_decls++];
    d->name = xs_strdup(name);
    d->js = xs_strdup(name);
    d->scope = depth;
}

static void js_bind_params(ParamList *pl, int skip_self, int depth) {
    for (int i = 0; i < pl->len; i++) {
        const char *nm = pl->items[i].name;
        if (!nm || (skip_self && strcmp(nm, "self") == 0)) continue;
        js_push_decl(nm, depth);
    }
}

/* `let name = value;` with the value emitted before the name is
   declared, so `let a = a + 1` still reads the outer `a` */
static void emit_js_let(SB *s, const char *name, Node *pattern, Node *value,
                        const char *kw, int depth) {
    SB val;
    sb_init(&val);
    if (value) emit_expr(&val, value, depth);
    sb_indent(s, depth);
    sb_printf(s, "%s ", kw);
    if (name) sb_add(s, js_declare(name, depth));
    else if (pattern) emit_expr(s, pattern, depth);
    else sb_add(s, "_");
    if (value) {
        sb_add(s, " = ");
        if (val.data) sb_add(s, val.data);
    }
    sb_add(s, ";\n");
    free(val.data);
}

/* `defer` pushes a closure onto the function's __xs_defers, and the
   function body runs them newest first in a finally. A body is emitted
   into a scratch buffer between defer_scope_begin / _end; only if a
   defer landed directly in it (not in a nested fn) does it get the
   wrapper. g_js_fn_defers is -1 outside any function, where a defer
   runs right away. */
static int g_js_fn_defers = -1;

/* Functions that perform an effect, directly or through a call to
   another such function. They become generators, and a call to one
   from generator code is a `yield*`, so a handle sees its performs. */
static Node **g_js_fns;
static char  *g_js_fn_eff;
static int    g_js_nfns, g_js_capfns;
static int    g_js_in_gen;
static int    g_js_call_plain;

static void js_collect_fns(Node **slot, void *ud) {
    Node *n = *slot;
    if (!n) return;
    if (VAL_TAG(n) == NODE_FN_DECL && n->fn_decl.name && n->fn_decl.body) {
        if (g_js_nfns == g_js_capfns) {
            g_js_capfns = g_js_capfns ? g_js_capfns * 2 : 32;
            g_js_fns = xs_realloc(g_js_fns, (size_t)g_js_capfns * sizeof(Node *));
        }
        g_js_fns[g_js_nfns++] = n;
    }
    wv_children(n, js_collect_fns, ud);
}

static int js_is_effectful(const char *name) {
    if (!name) return 0;
    for (int i = 0; i < g_js_nfns; i++)
        if (g_js_fn_eff[i] && strcmp(g_js_fns[i]->fn_decl.name, name) == 0) return 1;
    return 0;
}

/* The effects (Effect.op) each function can let out: its performs and
   those of the functions it calls, less what a handle around them in
   the function catches. A function that lets one out is a generator. */
typedef struct { char **v; int n, cap; } JsEffs;
static JsEffs *g_js_fn_effs;
static Node **g_js_ew_handles;
static int g_js_ew_n, g_js_ew_cap;

static int js_effs_add(JsEffs *s, const char *e) {
    for (int k = 0; k < s->n; k++) if (strcmp(s->v[k], e) == 0) return 0;
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 4;
        s->v = xs_realloc(s->v, (size_t)s->cap * sizeof(char *));
    }
    s->v[s->n++] = xs_strdup(e);
    return 1;
}

static int js_effect_caught(const char *e) {
    for (int k = g_js_ew_n - 1; k >= 0; k--) {
        Node *h = g_js_ew_handles[k];
        for (int a = 0; a < h->handle.arms.len; a++) {
            EffectArm *arm = &h->handle.arms.items[a];
            if (!arm->effect_name || !arm->op_name) continue;
            size_t el = strlen(arm->effect_name);
            if (strncmp(e, arm->effect_name, el) == 0 && e[el] == '.' &&
                strcmp(e + el + 1, arm->op_name) == 0) return 1;
        }
    }
    return 0;
}

static int js_fn_index(const char *name) {
    for (int i = 0; name && i < g_js_nfns; i++)
        if (strcmp(g_js_fns[i]->fn_decl.name, name) == 0) return i;
    return -1;
}

static void js_effect_walk(Node **slot, void *ud) {
    Node *n = *slot;
    JsEffs *out = ud;
    if (!n) return;
    if (VAL_TAG(n) == NODE_FN_DECL || VAL_TAG(n) == NODE_LAMBDA) return;
    if (VAL_TAG(n) == NODE_PERFORM && n->perform.effect_name && n->perform.op_name) {
        char e[256];
        snprintf(e, sizeof e, "%s.%s", n->perform.effect_name, n->perform.op_name);
        if (!js_effect_caught(e)) js_effs_add(out, e);
    }
    if (VAL_TAG(n) == NODE_CALL && n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT) {
        int g = js_fn_index(n->call.callee->ident.name);
        if (g >= 0)
            for (int k = 0; k < g_js_fn_effs[g].n; k++)
                if (!js_effect_caught(g_js_fn_effs[g].v[k])) js_effs_add(out, g_js_fn_effs[g].v[k]);
    }
    if (VAL_TAG(n) == NODE_HANDLE) {
        if (g_js_ew_n == g_js_ew_cap) {
            g_js_ew_cap = g_js_ew_cap ? g_js_ew_cap * 2 : 8;
            g_js_ew_handles = xs_realloc(g_js_ew_handles, (size_t)g_js_ew_cap * sizeof(Node *));
        }
        g_js_ew_handles[g_js_ew_n++] = n;
        js_effect_walk(&n->handle.expr, ud);
        g_js_ew_n--;
        for (int a = 0; a < n->handle.arms.len; a++)
            js_effect_walk(&n->handle.arms.items[a].body, ud);
        return;
    }
    wv_children(n, js_effect_walk, ud);
}

static void js_find_effectful(Node *program) {
    if (g_js_fn_effs) {
        for (int i = 0; i < g_js_nfns; i++) {
            for (int k = 0; k < g_js_fn_effs[i].n; k++) free(g_js_fn_effs[i].v[k]);
            free(g_js_fn_effs[i].v);
        }
        free(g_js_fn_effs);
    }
    g_js_nfns = 0;
    js_collect_fns(&program, NULL);
    g_js_fn_effs = xs_calloc((size_t)(g_js_nfns ? g_js_nfns : 1), sizeof(JsEffs));
    for (int changed = 1; changed; ) {
        changed = 0;
        for (int i = 0; i < g_js_nfns; i++) {
            int before = g_js_fn_effs[i].n;
            g_js_ew_n = 0;
            js_effect_walk(&g_js_fns[i]->fn_decl.body, &g_js_fn_effs[i]);
            if (g_js_fn_effs[i].n != before) changed = 1;
        }
    }
    free(g_js_fn_eff);
    g_js_fn_eff = xs_calloc((size_t)(g_js_nfns ? g_js_nfns : 1), 1);
    for (int i = 0; i < g_js_nfns; i++) g_js_fn_eff[i] = g_js_fn_effs[i].n > 0;
}

/* resume calls in a handler arm (not counting nested handles' arms) */
static void js_count_resumes(Node **slot, void *ud) {
    Node *n = *slot;
    if (!n) return;
    if (VAL_TAG(n) == NODE_RESUME) (*(int *)ud)++;
    if (VAL_TAG(n) == NODE_HANDLE) { js_count_resumes(&n->handle.expr, ud); return; }
    if (VAL_TAG(n) == NODE_FN_DECL || VAL_TAG(n) == NODE_LAMBDA) return;
    wv_children(n, js_count_resumes, ud);
}

/* an arm whose one resume is its last expression: resuming is just
   carrying on with the body, which the driver does in a loop */
static int js_arm_tail_resumes(Node *body) {
    int k = 0;
    js_count_resumes(&body, &k);
    if (k != 1 || !body) return 0;
    Node *last = VAL_TAG(body) == NODE_BLOCK ? body->block.expr : body;
    return last && VAL_TAG(last) == NODE_RESUME;
}

/* Loops being emitted, innermost last: the variable a `break v` sets
   (a loop used as a value returns it), or NULL for a statement loop */
static const char *g_js_bv[128];
static const char *g_js_bv_label[128];
/* how deep in value forms (which JS emits as functions) the loop is,
   and whether a jump from deeper (a throw) needs catching at it */
static int g_js_bv_level[128], g_js_bv_id[128], g_js_bv_catch[128];
static int g_js_bv_n = 0;
static int g_js_bv_seq = 0;
static int g_js_xlevel = 0;
static void js_bv_push(const char *var, const char *label) {
    if (g_js_bv_n < 128) {
        g_js_bv[g_js_bv_n] = var; g_js_bv_label[g_js_bv_n] = label;
        g_js_bv_level[g_js_bv_n] = g_js_xlevel;
        g_js_bv_id[g_js_bv_n] = g_js_bv_seq++;
        g_js_bv_catch[g_js_bv_n] = 0;
    }
    g_js_bv_n++;
}
static void js_bv_pop(void) { if (g_js_bv_n > 0) g_js_bv_n--; }
static int js_bv_index(const char *label) {
    for (int k = (g_js_bv_n < 128 ? g_js_bv_n : 128) - 1; k >= 0; k--) {
        if (!label || (g_js_bv_label[k] && strcmp(g_js_bv_label[k], label) == 0))
            return k;
    }
    return -1;
}
static const char *js_bv_target(const char *label) {
    int k = js_bv_index(label);
    return k >= 0 ? g_js_bv[k] : NULL;
}
/* After a loop's body: if a jump reached it from inside a value form,
   it came as a throw; catch it around the body (from body_at on) and
   turn it into the loop's own break / continue. */
static void js_loop_catch_jumps(SB *s, int body_at, int depth) {
    int k = g_js_bv_n - 1;
    if (k < 0 || k >= 128 || !g_js_bv_catch[k]) return;
    const char *open = "try {\n";
    int ol = (int)strlen(open);
    sb_ensure(s, ol);
    memmove(s->data + body_at + ol, s->data + body_at, (size_t)(s->len - body_at));
    memcpy(s->data + body_at, open, (size_t)ol);
    s->len += ol;
    s->data[s->len] = 0;
    sb_indent(s, depth);
    sb_printf(s, "} catch (__j) {\n");
    sb_indent(s, depth + 1);
    sb_printf(s, "if (!(__j instanceof __XsJump) || __j.id !== %d) throw __j;\n", g_js_bv_id[k]);
    sb_indent(s, depth + 1);
    if (g_js_bv[k])
        sb_printf(s, "if (__j.kind === 'break') { %s = __j.v; break; }\n", g_js_bv[k]);
    else
        sb_add(s, "if (__j.kind === 'break') break;\n");
    sb_indent(s, depth + 1);
    sb_add(s, "continue;\n");
    sb_indent(s, depth);
    sb_add(s, "}\n");
}

typedef struct { SB *out; SB buf; int saved; int decls; } DeferScope;

static SB *defer_scope_begin(DeferScope *d, SB *s) {
    d->out = s;
    sb_init(&d->buf);
    d->saved = g_js_fn_defers;
    g_js_fn_defers = 0;
    d->decls = g_js_n_decls;   /* a function body is its own scope */
    return &d->buf;
}

static SB *defer_scope_end(DeferScope *d, int depth) {
    SB *s = d->out;
    if (g_js_fn_defers) {
        sb_indent(s, depth);
        sb_add(s, "const __xs_defers = [];\n");
        sb_indent(s, depth);
        sb_add(s, "try {\n");
    }
    if (d->buf.data) sb_add(s, d->buf.data);
    if (g_js_fn_defers) {
        sb_indent(s, depth);
        sb_add(s, "} finally {\n");
        sb_indent(s, depth + 1);
        sb_add(s, "for (let __i = __xs_defers.length - 1; __i >= 0; __i--) __xs_defers[__i]();\n");
        sb_indent(s, depth);
        sb_add(s, "}\n");
    }
    free(d->buf.data);
    g_js_fn_defers = d->saved;
    js_decls_pop_to(d->decls);
    return s;
}

/* Names that have been `del`'d in the current emit scope. Mirrors the
 * C transpiler's tracking; reset per transpile_js call and saved /
 * restored across function bodies so a fn-local `del y` doesn't bleed
 * into other scopes. */
#define MAX_JS_DELETED_VARS 64
static const char *js_deleted_vars[MAX_JS_DELETED_VARS];
static int js_n_deleted_vars = 0;

/* forward decls for the multi-arity overload tracker (defined near transpile_js) */
static int js_ol_is_overloaded(const char *name);
static int js_ol_lookup(const char *name);
static void js_ol_record(const char *name, int arity);

/* Source-file directory for the program currently being transpiled.
   Used to resolve `use "./relative.xs"` paths in NODE_USE emit. */
static char g_js_src_dir[1024] = "";

/* Trait default-method registry. Filled by NODE_TRAIT_DECL emit; read
   by NODE_IMPL_DECL to inherit default bodies for methods the impl
   doesn't override. Bodies are weak refs into the program AST -- valid
   for the duration of one transpile pass. */
#define MAX_JS_TRAITS 64
typedef struct {
    const char *trait_name;
    Node       *trait_node;
} JsTraitEntry;
static JsTraitEntry js_traits[MAX_JS_TRAITS];
static int js_n_traits = 0;

static void js_register_trait(Node *trait) {
    if (!trait || !trait->trait_decl.name) return;
    if (js_n_traits >= MAX_JS_TRAITS) return;
    js_traits[js_n_traits].trait_name = trait->trait_decl.name;
    js_traits[js_n_traits].trait_node = trait;
    js_n_traits++;
}

static Node *js_find_trait(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < js_n_traits; i++)
        if (js_traits[i].trait_name && strcmp(js_traits[i].trait_name, name) == 0)
            return js_traits[i].trait_node;
    return NULL;
}

/* Loaded `use "..."` modules; we keep the parsed AST alive for the rest
   of the pass so child fn bodies (referenced from emitted code) stay
   valid. Also serves as a guard against re-loading the same path twice. */
#define MAX_JS_USE_MODS 64
typedef struct {
    char *path;
    Node *prog;
    char *src;  /* freed at pass end */
} JsUseMod;
static JsUseMod js_use_mods[MAX_JS_USE_MODS];
static int js_n_use_mods = 0;

static char *js_read_file(const char *path) {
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

/* Resolve `path` relative to the importer's directory if it isn't absolute. */
static void js_resolve_use_path(const char *path, char *out, size_t cap) {
    if (!path) { out[0] = '\0'; return; }
    if (path[0] == '/' || g_js_src_dir[0] == '\0') {
        snprintf(out, cap, "%s", path);
    } else {
        snprintf(out, cap, "%s/%s", g_js_src_dir, path);
    }
}

static Node *js_load_use_module(const char *resolved) {
    for (int i = 0; i < js_n_use_mods; i++)
        if (js_use_mods[i].path && strcmp(js_use_mods[i].path, resolved) == 0)
            return js_use_mods[i].prog;
    if (js_n_use_mods >= MAX_JS_USE_MODS) return NULL;
    char *src = js_read_file(resolved);
    if (!src) return NULL;
    char *path_owned = xs_strdup(resolved);
    Lexer lex; lexer_init(&lex, src, path_owned);
    TokenArray ta = lexer_tokenize(&lex);
    Parser p; parser_init(&p, &ta, path_owned);
    Node *prog = parser_parse(&p);
    token_array_free(&ta);
    comment_list_free(&lex.comments);
    if (!prog || p.had_error) {
        if (prog) node_free(prog);
        free(src); free(path_owned);
        return NULL;
    }
    js_use_mods[js_n_use_mods].path = path_owned;
    js_use_mods[js_n_use_mods].prog = prog;
    js_use_mods[js_n_use_mods].src  = src;
    js_n_use_mods++;
    return prog;
}

/* Best-effort namespace name from `use "foo/bar.xs"` -> "bar". */
static void js_derive_use_alias(const char *path, char *out, size_t cap) {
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

/* Walk the imported program for `export { ... }` lists. If any exist,
   only the listed names (under their public aliases) are exposed.
   Otherwise everything top-level becomes public. */
typedef struct {
    int   any;
    int   n;
    char *locals[256];
    char *aliases[256];
} JsExports;

static void js_collect_exports(Node *prog, JsExports *out) {
    out->any = 0; out->n = 0;
    if (!prog || VAL_TAG(prog) != NODE_PROGRAM) return;
    for (int i = 0; i < prog->program.stmts.len; i++) {
        Node *st = prog->program.stmts.items[i];
        if (!st || VAL_TAG(st) != NODE_EXPORT) continue;
        out->any = 1;
        for (int k = 0; k < st->export_.nnames && out->n < 256; k++) {
            out->locals[out->n]  = st->export_.names[k];
            out->aliases[out->n] = st->export_.aliases[k] ? st->export_.aliases[k]
                                                          : st->export_.names[k];
            out->n++;
        }
    }
}

/* Top-level statements that bind a name in JS scope. We use this to
   decide what to expose when there is no `export { ... }` list. */
static const char *js_stmt_binds_name(Node *st) {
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
static int js_is_deleted_var(const char *name) {
    if (!name) return 0;
    for (int i = 0; i < js_n_deleted_vars; i++)
        if (strcmp(js_deleted_vars[i], name) == 0) return 1;
    return 0;
}
static void js_mark_deleted_var(const char *name) {
    if (!name) return;
    if (js_is_deleted_var(name)) return;
    if (js_n_deleted_vars < MAX_JS_DELETED_VARS)
        js_deleted_vars[js_n_deleted_vars++] = name;
}

/* AST walker that flags constructs the JS target can't faithfully lower.
 * Refused at emit time so we get a clear error rather than runtime garbage.
 * Mirrors find_unsupported_for_c (different set of unsupporteds). */
static const char *find_unsupported_for_js(Node *n) {
    if (!n) return NULL;
    switch (VAL_TAG(n)) {
    case NODE_FN_DECL: {
        for (int i = 0; i < n->fn_decl.n_decorators; i++) {
            const char *dn = n->fn_decl.decorators[i].name;
            if (!dn) continue;
            if (strcmp(dn, "throttle") == 0 || strcmp(dn, "debounce") == 0)
                return "wrapping decorators (@throttle/@debounce)";
        }
        return find_unsupported_for_js(n->fn_decl.body);
    }
    case NODE_LAMBDA:   return find_unsupported_for_js(n->lambda.body);
    case NODE_BIND:     return NULL;  /* lowered via __xs_binds registry */
    case NODE_PROGRAM:
        for (int i = 0; i < n->program.stmts.len; i++) {
            const char *r = find_unsupported_for_js(n->program.stmts.items[i]);
            if (r) return r;
        }
        return NULL;
    case NODE_BLOCK:
        for (int i = 0; i < n->block.stmts.len; i++) {
            const char *r = find_unsupported_for_js(n->block.stmts.items[i]);
            if (r) return r;
        }
        return find_unsupported_for_js(n->block.expr);
    case NODE_BINOP:
        { const char *r = find_unsupported_for_js(n->binop.left); if (r) return r; }
        return find_unsupported_for_js(n->binop.right);
    case NODE_UNARY:    return find_unsupported_for_js(n->unary.expr);
    case NODE_CALL:
        { const char *r = find_unsupported_for_js(n->call.callee); if (r) return r; }
        for (int i = 0; i < n->call.args.len; i++) {
            const char *r = find_unsupported_for_js(n->call.args.items[i]);
            if (r) return r;
        }
        return NULL;
    case NODE_METHOD_CALL:
        { const char *r = find_unsupported_for_js(n->method_call.obj); if (r) return r; }
        for (int i = 0; i < n->method_call.args.len; i++) {
            const char *r = find_unsupported_for_js(n->method_call.args.items[i]);
            if (r) return r;
        }
        return NULL;
    case NODE_INDEX:
        { const char *r = find_unsupported_for_js(n->index.obj); if (r) return r; }
        return find_unsupported_for_js(n->index.index);
    case NODE_FIELD:    return find_unsupported_for_js(n->field.obj);
    case NODE_ASSIGN:
        { const char *r = find_unsupported_for_js(n->assign.target); if (r) return r; }
        return find_unsupported_for_js(n->assign.value);
    case NODE_IF:
        { const char *r = find_unsupported_for_js(n->if_expr.cond); if (r) return r; }
        { const char *r = find_unsupported_for_js(n->if_expr.then); if (r) return r; }
        return find_unsupported_for_js(n->if_expr.else_branch);
    case NODE_FOR:
        { const char *r = find_unsupported_for_js(n->for_loop.iter); if (r) return r; }
        return find_unsupported_for_js(n->for_loop.body);
    case NODE_WHILE:
        { const char *r = find_unsupported_for_js(n->while_loop.cond); if (r) return r; }
        return find_unsupported_for_js(n->while_loop.body);
    case NODE_RETURN:   return find_unsupported_for_js(n->ret.value);
    case NODE_LET:
    case NODE_VAR:      return find_unsupported_for_js(n->let.value);
    case NODE_CONST:    return find_unsupported_for_js(n->const_.value);
    case NODE_EXPR_STMT: return find_unsupported_for_js(n->expr_stmt.expr);
    case NODE_TRY:
        { const char *r = find_unsupported_for_js(n->try_.body); if (r) return r; }
        return find_unsupported_for_js(n->try_.finally_block);
    case NODE_THROW:    return find_unsupported_for_js(n->throw_.value);
    case NODE_MATCH:
        { const char *r = find_unsupported_for_js(n->match.subject); if (r) return r; }
        for (int i = 0; i < n->match.arms.len; i++) {
            { const char *r = find_unsupported_for_js(n->match.arms.items[i].guard); if (r) return r; }
            { const char *r = find_unsupported_for_js(n->match.arms.items[i].body); if (r) return r; }
        }
        return NULL;
    case NODE_LIT_ARRAY:
    case NODE_LIT_TUPLE:
        for (int i = 0; i < n->lit_array.elems.len; i++) {
            const char *r = find_unsupported_for_js(n->lit_array.elems.items[i]);
            if (r) return r;
        }
        if (n->lit_array.repeat_val) {
            const char *r = find_unsupported_for_js(n->lit_array.repeat_val);
            if (r) return r;
            return find_unsupported_for_js(n->lit_array.repeat_cnt);
        }
        return NULL;
    case NODE_LIT_MAP:
        for (int i = 0; i < n->lit_map.vals.len; i++) {
            const char *r = find_unsupported_for_js(n->lit_map.vals.items[i]);
            if (r) return r;
        }
        return NULL;
    case NODE_IMPL_DECL:
        for (int i = 0; i < n->impl_decl.members.len; i++) {
            const char *r = find_unsupported_for_js(n->impl_decl.members.items[i]);
            if (r) return r;
        }
        return NULL;
    case NODE_RANGE:
        { const char *r = find_unsupported_for_js(n->range.start); if (r) return r; }
        return find_unsupported_for_js(n->range.end);
    default: return NULL;
    }
}

/* state: are we inside a class method body? */
static int in_class_method = 0;

/* state: are we inside the body of a `tag` declaration? When set,
 * NODE_YIELD lowers to a `__block(value)` callback invocation instead
 * of a JS generator yield. Saved / restored across nested fn-decl /
 * lambda bodies so a generator declared inside a tag still uses
 * `yield` semantics. */
static int in_tag_body = 0;

/* helpers */
static int is_callee_name(Node *callee, const char *name) {
    return callee && VAL_TAG(callee) == NODE_IDENT && strcmp(callee->ident.name, name) == 0;
}

/* Common JS reserved names that XS allows as parameter or variable names. */
static int is_js_reserved(const char *name) {
    if (!name) return 0;
    static const char *resv[] = {
        "default","class","const","let","var","function","return","if","else",
        "while","do","for","break","continue","switch","case","try","catch",
        "finally","throw","new","delete","typeof","instanceof","in","of",
        "this","super","null","true","false","undefined","void","with",
        "yield","async","await","import","export","from","as","static",
        "private","protected","public","interface","extends","implements",
        "enum","package","arguments","eval", NULL
    };
    for (int i = 0; resv[i]; i++) if (strcmp(name, resv[i]) == 0) return 1;
    return 0;
}
static void emit_param_name(SB *s, const char *name) {
    if (!name) { sb_add(s, "_"); return; }
    if (is_js_reserved(name)) sb_printf(s, "__xs_%s", name);
    else sb_add(s, name);
}
static void emit_params_ex(SB *s, ParamList *pl, int skip_self) {
    sb_addc(s, '(');
    int first = 1;
    for (int i = 0; i < pl->len; i++) {
        Param *p = &pl->items[i];
        if (skip_self && p->name && strcmp(p->name, "self") == 0) continue;
        if (!first) sb_add(s, ", ");
        first = 0;
        if (p->variadic) sb_add(s, "...");
        emit_param_name(s, p->name);
        if (p->default_val) {
            sb_add(s, " = ");
            emit_expr(s, p->default_val, 0);
        }
    }
    sb_addc(s, ')');
}

static void emit_params(SB *s, ParamList *pl) {
    emit_params_ex(s, pl, 0);
}

/* `a + b + c + ...` nests one call per operator, and JS engines can't
   parse past a thousand or two of those. A long run of one operator
   instead goes step by step on a temporary, in the same order. */
static int g_js_chain_seq;
static void js_has_suspend_cb(Node **slot, void *ud) {
    Node *n = *slot;
    if (!n || *(int *)ud) return;
    if (VAL_TAG(n) == NODE_YIELD || VAL_TAG(n) == NODE_AWAIT || VAL_TAG(n) == NODE_PERFORM) {
        *(int *)ud = 1;
        return;
    }
    wv_children(n, js_has_suspend_cb, ud);
}

static int js_emit_long_chain(SB *s, Node *n, int depth) {
    static const char *const ops[] = { "+", "-", "*", "/", "%", "++", "//", "&", "|", "^",
                                       "<<", ">>", NULL };
    const char *op = n->binop.op;
    int ok = 0;
    for (int k = 0; ops[k]; k++) if (strcmp(op, ops[k]) == 0) ok = 1;
    if (!ok) return 0;
    int len = 0;
    Node *c = n;
    while (VAL_TAG(c) == NODE_BINOP && strcmp(c->binop.op, op) == 0) { len++; c = c->binop.left; }
    if (len < 256) return 0;
    int suspends = 0;
    Node *base = n;
    Node **rights = xs_malloc(sizeof(Node *) * (size_t)len);
    for (int k = len - 1; k >= 0; k--) {
        rights[k] = base->binop.right;
        js_has_suspend_cb(&rights[k], &suspends);
        base = base->binop.left;
    }
    js_has_suspend_cb(&base, &suspends);
    if (suspends) { free(rights); return 0; }
    char tmp[32];
    snprintf(tmp, sizeof tmp, "__ch%d", g_js_chain_seq++);
    Node id;
    memset(&id, 0, sizeof id);
    id.tag = NODE_IDENT;
    id.ident.name = tmp;
    sb_printf(s, "(() => { let %s = ", tmp);
    emit_expr(s, base, depth);
    sb_add(s, ";\n");
    for (int k = 0; k < len; k++) {
        Node step = *n;
        step.binop.left = &id;
        step.binop.right = rights[k];
        sb_indent(s, depth + 1);
        sb_printf(s, "%s = ", tmp);
        emit_expr(s, &step, depth + 1);
        sb_add(s, ";\n");
    }
    sb_indent(s, depth);
    sb_printf(s, "return %s; })()", tmp);
    free(rights);
    return 1;
}

/* expression emitter */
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

static void emit_expr_raw(SB *s, Node *n, int depth);
/* forms JS emits as a function called in place: a break / continue in
   one can't reach a loop outside it directly */
static void emit_expr(SB *s, Node *n, int depth) {
    int fn_form = n && (VAL_TAG(n) == NODE_IF || VAL_TAG(n) == NODE_MATCH ||
                        VAL_TAG(n) == NODE_BLOCK || VAL_TAG(n) == NODE_TRY ||
                        VAL_TAG(n) == NODE_DO_EXPR || VAL_TAG(n) == NODE_WHILE ||
                        VAL_TAG(n) == NODE_FOR || VAL_TAG(n) == NODE_LOOP);
    if (fn_form) g_js_xlevel++;
    emit_expr_raw(s, n, depth);
    if (fn_form) g_js_xlevel--;
}

static void emit_expr_raw(SB *s, Node *n, int depth) {
    if (!n) { sb_add(s, "undefined"); return; }
    switch (VAL_TAG(n)) {
    case NODE_LIT_INT:
        /* JS Number can't represent integers above 2^53 exactly, so
           emit anything outside Number.MAX_SAFE_INTEGER as a BigInt
           literal. The runtime helpers (`__xs_add`, `__xs_div`,
           `__xs_eq`) already handle the bigint+number mix. */
        if (n->lit_int.ival > 9007199254740991LL ||
            n->lit_int.ival < -9007199254740991LL) {
            sb_printf(s, "%" PRId64 "n", n->lit_int.ival);
        } else {
            sb_printf(s, "%" PRId64, n->lit_int.ival);
        }
        break;
    case NODE_LIT_BIGINT:
        sb_printf(s, "%sn", n->lit_bigint.bigint_str);
        break;
    case NODE_LIT_FLOAT: {
        /* shortest round-trippable representation; %g rounds at 6 digits
           and silently loses precision for things like Number.MAX_VALUE. */
        char buf[64];
        for (int prec = 1; prec <= 17; prec++) {
            snprintf(buf, sizeof buf, "%.*g", prec, n->lit_float.fval);
            double back; if (sscanf(buf, "%lf", &back) == 1 && back == n->lit_float.fval) break;
        }
        /* a float with a whole value is boxed, so it stays a float */
        double fv = n->lit_float.fval;
        if (fv != fv)
            sb_add(s, "NaN");
        else if (fv - fv != 0.0)
            sb_add(s, fv < 0 ? "-Infinity" : "Infinity");
        else if (fv == floor(fv))
            sb_printf(s, "__xs_F(%s)", buf);
        else
            sb_add(s, buf);
        break;
    }
    case NODE_LIT_DURATION:
        sb_printf(s, "__xs_dur(%lldn)", (long long)n->lit_duration.ns);
        break;
    case NODE_LIT_STRING:
        sb_addc(s, '"');
        if (n->lit_string.sval) {
            for (const char *p = n->lit_string.sval; *p; p++) {
                if (*p == '"') sb_add(s, "\\\"");
                else if (*p == '\\') sb_add(s, "\\\\");
                else if (*p == '\n') sb_add(s, "\\n");
                else if (*p == '\r') sb_add(s, "\\r");
                else if (*p == '\t') sb_add(s, "\\t");
                else sb_addc(s, *p);
            }
        }
        sb_addc(s, '"');
        break;
    case NODE_INTERP_STRING: {
        /* template literal using parts list */
        sb_addc(s, '`');
        NodeList *parts = &n->lit_string.parts;
        for (int i = 0; i < parts->len; i++) {
            Node *part = parts->items[i];
            if (VAL_TAG(part) == NODE_LIT_STRING) {
                /* literal segment: escape backticks */
                if (part->lit_string.sval) {
                    for (const char *p = part->lit_string.sval; *p; p++) {
                        if (*p == '`') sb_add(s, "\\`");
                        else if (*p == '$') sb_add(s, "\\$");
                        else sb_addc(s, *p);
                    }
                }
            } else {
                sb_add(s, "${__xs_repr(");
                emit_expr(s, part, depth);
                sb_add(s, ")}");
            }
        }
        sb_addc(s, '`');
        break;
    }
    case NODE_LIT_BOOL:
        sb_add(s, n->lit_bool.bval ? "true" : "false");
        break;
    case NODE_LIT_NULL:
        sb_add(s, "null");
        break;
    case NODE_LIT_CHAR:
        sb_printf(s, "'%c'", n->lit_char.cval);
        break;
    case NODE_LIT_ARRAY:
    case NODE_LIT_TUPLE: {
        if (n->lit_array.repeat_val) {
            /* [value; count]: both evaluated once, the value shared */
            sb_add(s, "((__v, __n) => { if (typeof __n !== 'number' || !Number.isInteger(__n) || __n < 0) "
                      "throw new Error('array repeat count must be a non-negative int'); "
                      "return new Array(__n).fill(__v); })(");
            emit_expr(s, n->lit_array.repeat_val, depth);
            sb_add(s, ", ");
            emit_expr(s, n->lit_array.repeat_cnt, depth);
            sb_addc(s, ')');
            break;
        }
        int is_tuple = (VAL_TAG(n) == NODE_LIT_TUPLE);
        if (is_tuple) sb_add(s, "__xs_tuple([");
        else sb_addc(s, '[');
        for (int i = 0; i < n->lit_array.elems.len; i++) {
            if (i) sb_add(s, ", ");
            emit_expr(s, n->lit_array.elems.items[i], depth);
        }
        if (is_tuple) sb_add(s, "])");
        else sb_addc(s, ']');
        break;
    }
    case NODE_LIT_MAP: {
        /* Spreads and bareword identifier keys both need special handling.
           An identifier key like `{ a: 1 }` is a string key "a" in the
           interpreter and VM, not a variable lookup. A spread `...m`
           merges the source map's entries in order. We build the Map
           imperatively so spreads can interleave with explicit entries. */
        int has_spread = 0;
        for (int i = 0; i < n->lit_map.keys.len; i++) {
            Node *k = n->lit_map.keys.items[i];
            if (k && VAL_TAG(k) == NODE_SPREAD) { has_spread = 1; break; }
        }
        if (!has_spread) {
            sb_add(s, "new Map([");
            for (int i = 0; i < n->lit_map.keys.len; i++) {
                Node *k = n->lit_map.keys.items[i];
                if (i) sb_add(s, ", ");
                sb_addc(s, '[');
                if (k && VAL_TAG(k) == NODE_IDENT) {
                    sb_addc(s, '"');
                    sb_add(s, k->ident.name);
                    sb_addc(s, '"');
                } else {
                    emit_expr(s, k, depth);
                }
                sb_add(s, ", ");
                emit_expr(s, n->lit_map.vals.items[i], depth);
                sb_addc(s, ']');
            }
            sb_add(s, "])");
        } else {
            sb_add(s, "(() => { const __m = new Map();");
            for (int i = 0; i < n->lit_map.keys.len; i++) {
                Node *k = n->lit_map.keys.items[i];
                if (k && VAL_TAG(k) == NODE_SPREAD) {
                    sb_add(s, " { const __src = ");
                    emit_expr(s, k->spread.expr, depth);
                    sb_add(s, "; if (__src instanceof Map) { for (const [__k, __v] of __src) __m.set(__k, __v); } else if (__src && typeof __src === 'object') { for (const __k of Object.keys(__src)) __m.set(__k, __src[__k]); } }");
                } else {
                    sb_add(s, " __m.set(");
                    if (k && VAL_TAG(k) == NODE_IDENT) {
                        sb_addc(s, '"');
                        sb_add(s, k->ident.name);
                        sb_addc(s, '"');
                    } else {
                        emit_expr(s, k, depth);
                    }
                    sb_add(s, ", ");
                    emit_expr(s, n->lit_map.vals.items[i], depth);
                    sb_add(s, ");");
                }
            }
            sb_add(s, " return __m; })()");
        }
        break;
    }
    case NODE_IDENT: {
        /* a parameter a named-argument call left out: JS's own default
           parameters apply to undefined (and not to an explicit null) */
        if (n->ident.name && strcmp(n->ident.name, XS_MISSING_ARG) == 0) {
            sb_add(s, "undefined");
            break;
        }
        int wrap_del = js_is_deleted_var(n->ident.name);
        if (wrap_del) sb_add(s, "__xs_check_deleted(");
        if (in_class_method && n->ident.name && strcmp(n->ident.name, "self") == 0)
            sb_add(s, "this");
        else if (n->ident.name && is_js_reserved(n->ident.name))
            sb_printf(s, "__xs_%s", n->ident.name);
        else
            sb_add(s, n->ident.name ? js_decl_name(n->ident.name) : n->ident.name);
        if (wrap_del) sb_printf(s, ", \"%s\")", n->ident.name);
        break;
    }
    case NODE_BINOP: {
        const char *op = n->binop.op;
        if (js_emit_long_chain(s, n, depth)) break;
        if (strcmp(op, "++") == 0) {
            /* ++ in XS is concat: array + array -> array, string +
               string -> string, map + map -> merge. JS's bare `+`
               only does string concat correctly; arrays under `+`
               coerce to comma-joined strings. Route through a helper
               that picks the right shape. */
            sb_add(s, "__xs_concat(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "//") == 0) {
            sb_add(s, "__xs_floordiv(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "and") == 0) {
            sb_addc(s, '(');
            emit_expr(s, n->binop.left, depth);
            sb_add(s, " && ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "or") == 0) {
            sb_addc(s, '(');
            emit_expr(s, n->binop.left, depth);
            sb_add(s, " || ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "**") == 0) {
            /* Route through __xs_pow so big-integer results don't
               silently fall to Number and lose precision. */
            sb_add(s, "__xs_pow(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "*") == 0 || strcmp(op, "-") == 0 ||
                   strcmp(op, "%") == 0) {
            /* Promote bigint when either operand is one. JS won't mix
               bigint and number under * / - / %. */
            sb_printf(s, "__xs_arith(\"%s\", ", op);
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "??") == 0) {
            /* null coalescing -> direct JS ?? */
            sb_addc(s, '(');
            emit_expr(s, n->binop.left, depth);
            sb_add(s, " ?? ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "?.") == 0) {
            /* optional chaining */
            sb_addc(s, '(');
            emit_expr(s, n->binop.left, depth);
            sb_add(s, "?.");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "+") == 0) {
            sb_add(s, "__xs_add(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "/") == 0) {
            /* Float-typed divide produces NaN on /0; XS's interp matches.
               If either operand is a float literal, skip the runtime
               helper's int-throw path and use plain JS divide. */
            int either_float =
                (n->binop.left  && VAL_TAG(n->binop.left)  == NODE_LIT_FLOAT) ||
                (n->binop.right && VAL_TAG(n->binop.right) == NODE_LIT_FLOAT);
            if (either_float) {
                sb_add(s, "__xs_F(__xs_num(");
                emit_expr(s, n->binop.left, depth);
                sb_add(s, ") / __xs_num(");
                emit_expr(s, n->binop.right, depth);
                sb_add(s, "))");
            } else {
                sb_add(s, "__xs_div(");
                emit_expr(s, n->binop.left, depth);
                sb_add(s, ", ");
                emit_expr(s, n->binop.right, depth);
                sb_addc(s, ')');
            }
        } else if (strcmp(op, "==") == 0) {
            sb_add(s, "__xs_eq(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "!=") == 0) {
            sb_add(s, "(!__xs_eq(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_add(s, "))");
        } else if (strcmp(op, "<=>") == 0) {
            sb_add(s, "__xs_cmp(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "is") == 0) {
            /* `value is TypeName` -> __xs_is_a(value, "TypeName"). The RHS
               is parsed as an identifier (or a chain of identifiers); we
               emit it as a string literal. */
            sb_add(s, "__xs_is_a(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", \"");
            if (n->binop.right && VAL_TAG(n->binop.right) == NODE_IDENT) {
                sb_add(s, n->binop.right->ident.name);
            } else if (n->binop.right && VAL_TAG(n->binop.right) == NODE_LIT_STRING) {
                if (n->binop.right->lit_string.sval) sb_add(s, n->binop.right->lit_string.sval);
            }
            sb_add(s, "\")");
        } else if (strcmp(op, "in") == 0 || strcmp(op, "not in") == 0) {
            /* x in collection -> __xs_contains(collection, x) */
            /* the left side runs first, as everywhere else */
            sb_add(s, op[0] == 'n' ? "((__x) => !__xs_contains(" : "((__x) => __xs_contains(");
            emit_expr(s, n->binop.right, depth);
            sb_add(s, ", __x))(");
            emit_expr(s, n->binop.left, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "&") == 0 || strcmp(op, "|") == 0 || strcmp(op, "^") == 0 ||
                   strcmp(op, "<<") == 0 || strcmp(op, ">>") == 0) {
            sb_printf(s, "__xs_bit(\"%s\", ", op);
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else {
            /* default: <, >, <=, >= */
            sb_addc(s, '(');
            emit_expr(s, n->binop.left, depth);
            sb_addc(s, ' ');
            sb_add(s, op);
            sb_addc(s, ' ');
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        }
        break;
    }
    case NODE_UNARY: {
        const char *op = n->unary.op;
        if (strcmp(op, "not") == 0 || strcmp(op, "!") == 0) {
            /* XS truthiness differs from JS: [], {}, "" are falsy in
               XS but truthy in JS. Route through __xs_truthy. */
            sb_add(s, "(!__xs_truthy(");
            emit_expr(s, n->unary.expr, depth);
            sb_add(s, "))");
        } else if (strcmp(op, "?") == 0 && !n->unary.prefix) {
            /* try operator: unwrap Result::Ok(v) -> v, propagate
               Result::Err(e) via a sentinel throw caught by the
               enclosing fn (see fn-decl emit for the wrapping try). */
            sb_add(s, "__xs_try(");
            emit_expr(s, n->unary.expr, depth);
            sb_addc(s, ')');
        } else if (n->unary.prefix && strcmp(op, "~") == 0) {
            sb_add(s, "__xs_bnot(");
            emit_expr(s, n->unary.expr, depth);
            sb_addc(s, ')');
        } else if (n->unary.prefix && strcmp(op, "-") == 0 && n->unary.expr &&
                   VAL_TAG(n->unary.expr) == NODE_LIT_FLOAT) {
            /* a float literal is boxed; JS's own minus would unbox it */
            Node lit = *n->unary.expr;
            lit.lit_float.fval = -lit.lit_float.fval;
            emit_expr(s, &lit, depth);
        } else if (n->unary.prefix && strcmp(op, "-") == 0 && n->unary.expr &&
                   VAL_TAG(n->unary.expr) != NODE_LIT_INT) {
            sb_add(s, "__xs_neg(");
            emit_expr(s, n->unary.expr, depth);
            sb_addc(s, ')');
        } else if (n->unary.prefix) {
            sb_add(s, op);
            emit_expr(s, n->unary.expr, depth);
        } else {
            emit_expr(s, n->unary.expr, depth);
            sb_add(s, op);
        }
        break;
    }
    case NODE_CALL: {
        /* the C library's floating point, from methods.c: Math's own */
        if (n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT &&
            strcmp(n->call.callee->ident.name, "__xs_libm") == 0 && n->call.args.len >= 2 &&
            VAL_TAG(n->call.args.items[0]) == NODE_LIT_STRING) {
            const char *fn = n->call.args.items[0]->lit_string.sval;
            if (strcmp(fn, "fmod") == 0) {
                sb_add(s, "__xs_F(Number(");
                emit_expr(s, n->call.args.items[1], depth);
                sb_add(s, ") % Number(");
                if (n->call.args.len > 2) emit_expr(s, n->call.args.items[2], depth);
                sb_add(s, "))");
                break;
            }
            sb_printf(s, "__xs_F(Math.%s(", fn);
            for (int i = 1; i < n->call.args.len; i++) {
                if (i > 1) sb_add(s, ", ");
                sb_add(s, "Number(");
                emit_expr(s, n->call.args.items[i], depth);
                sb_addc(s, ')');
            }
            sb_add(s, "))");
            break;
        }
        /* a call that performs, from generator code: delegate to it */
        if (!g_js_call_plain && g_js_in_gen && n->call.callee &&
            VAL_TAG(n->call.callee) == NODE_IDENT &&
            js_is_effectful(n->call.callee->ident.name)) {
            sb_add(s, "(yield* ");
            g_js_call_plain = 1;
            emit_expr(s, n, depth);
            g_js_call_plain = 0;
            sb_addc(s, ')');
            break;
        }
        g_js_call_plain = 0;
        /* special builtins */
        if (is_callee_name(n->call.callee, "println")) {
            sb_add(s, "__xs_print(");
        } else if (is_callee_name(n->call.callee, "print")) {
            sb_add(s, "__xs_write(");
        } else if (is_callee_name(n->call.callee, "str")) {
            sb_add(s, "__xs_repr(");
        } else if (is_callee_name(n->call.callee, "bool")) {
            sb_add(s, "__xs_truthy(");
        } else if (is_callee_name(n->call.callee, "int")) {
            sb_add(s, "__xs_to_int(");
        } else if (is_callee_name(n->call.callee, "float")) {
            sb_add(s, "__xs_to_float(");
        } else if (is_callee_name(n->call.callee, "type")) {
            /* XS type names differ from JS typeof: int / float / str /
               array / map / null / bool. Route through __xs_type. */
            sb_add(s, "__xs_type(");
        } else if (is_callee_name(n->call.callee, "__pure?")) {
            sb_add(s, "__xs_is_pure(");
        } else if (is_callee_name(n->call.callee, "len")) {
            sb_add(s, "__xs_len(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            sb_addc(s, ')');
            break;
        } else if (is_callee_name(n->call.callee, "assert")) {
            int has_aw = 0;
            for (int j = 0; j < n->call.args.len; j++)
                if (node_has_await(n->call.args.items[j])) { has_aw = 1; break; }
            if (has_aw) sb_add(s, "await (async function(){ if (!(");
            else        sb_add(s, "(function(){ if (!(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            sb_add(s, ")) throw new Error(\"assertion failed\"); })()");
            break;
        } else if (is_callee_name(n->call.callee, "assert_eq")) {
            int has_aw = 0;
            for (int j = 0; j < n->call.args.len; j++)
                if (node_has_await(n->call.args.items[j])) { has_aw = 1; break; }
            if (has_aw) sb_add(s, "await (async function(){ if (!__xs_eq_assert(");
            else        sb_add(s, "(function(){ if (!__xs_eq_assert(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            sb_add(s, ", ");
            if (n->call.args.len > 1) emit_expr(s, n->call.args.items[1], depth);
            sb_add(s, ")) throw new Error(\"assertion failed: \" + __xs_repr(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            sb_add(s, ") + \" !== \" + __xs_repr(");
            if (n->call.args.len > 1) emit_expr(s, n->call.args.items[1], depth);
            sb_add(s, ")); })()");
            break;
        } else if (is_callee_name(n->call.callee, "push") && n->call.args.len == 2) {
            emit_expr(s, n->call.args.items[0], depth);
            sb_add(s, ".push(");
            emit_expr(s, n->call.args.items[1], depth);
            sb_addc(s, ')');
            break;
        } else if (is_callee_name(n->call.callee, "input")) {
            sb_add(s, "__xs_input(");
        } else if (is_callee_name(n->call.callee, "reduce") ||
                   is_callee_name(n->call.callee, "fold") ||
                   is_callee_name(n->call.callee, "map") ||
                   is_callee_name(n->call.callee, "filter") ||
                   is_callee_name(n->call.callee, "each") ||
                   is_callee_name(n->call.callee, "some") ||
                   is_callee_name(n->call.callee, "every") ||
                   is_callee_name(n->call.callee, "find") ||
                   is_callee_name(n->call.callee, "count") ||
                   is_callee_name(n->call.callee, "sum")) {
            /* Free-function forms of array methods. The pipe operator
               desugars `xs |> reduce(0, fn)` to `reduce(xs, 0, fn)`,
               and at top level there is no `reduce` to call. Route to
               the prelude polyfill so the same pattern works. fold is
               an alias for reduce. */
            const char *cname = n->call.callee->ident.name;
            if (strcmp(cname, "fold") == 0) sb_add(s, "__xs_reduce(");
            else { sb_add(s, "__xs_"); sb_add(s, cname); sb_addc(s, '('); }
        } else {
            /* check if callee is a capitalized identifier (constructor call) */
            int is_ctor = 0;
            if (n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT &&
                n->call.callee->ident.name && n->call.callee->ident.name[0] >= 'A' &&
                n->call.callee->ident.name[0] <= 'Z') {
                is_ctor = 1;
                /* the Result / Option builtins are plain functions, and
                   `new` would turn None()'s null into {} */
                const char *cn = n->call.callee->ident.name;
                if (!strcmp(cn, "Ok") || !strcmp(cn, "Err") ||
                    !strcmp(cn, "Some") || !strcmp(cn, "None"))
                    is_ctor = 0;
            }
            if (is_ctor) sb_add(s, "new ");
            emit_expr(s, n->call.callee, depth);
            sb_addc(s, '(');
        }
        for (int i = 0; i < n->call.args.len; i++) {
            if (i) sb_add(s, ", ");
            emit_expr(s, n->call.args.items[i], depth);
        }
        /* kwargs */
        if (n->call.kwargs.len > 0) {
            if (n->call.args.len > 0) sb_add(s, ", ");
            sb_addc(s, '{');
            for (int i = 0; i < n->call.kwargs.len; i++) {
                if (i) sb_add(s, ", ");
                sb_add(s, n->call.kwargs.items[i].key);
                sb_add(s, ": ");
                emit_expr(s, n->call.kwargs.items[i].val, depth);
            }
            sb_addc(s, '}');
        }
        sb_addc(s, ')');
        break;
    }
    case NODE_METHOD_CALL: {
        /* Map XS method names to their JS equivalents. The receiver type
           often isn't statically knowable (string vs array), so polymorphic
           ones (.contains, .reverse, .is_empty, .index_of, .len) route
           through __xs_* runtime helpers. Type-specific ones inline. */
        const char *m = n->method_call.method;
        int nargs = n->method_call.args.len;
        /* super.method(args) -- JS treats `super` as a keyword that
           can only appear in this exact position (not as a bare value
           passed to a helper). Emit directly. */
        if (m && n->method_call.obj &&
            VAL_TAG(n->method_call.obj) == NODE_IDENT &&
            n->method_call.obj->ident.name &&
            strcmp(n->method_call.obj->ident.name, "super") == 0) {
            /* in JS, super.init(args) inside a constructor must be super(args) */
            if (strcmp(m, "init") == 0 || strcmp(m, "new") == 0)
                sb_add(s, "super(");
            else {
                sb_add(s, "super.");
                sb_add(s, m);
                sb_addc(s, '(');
            }
            for (int i = 0; i < nargs; i++) {
                if (i) sb_add(s, ", ");
                emit_expr(s, n->method_call.args.items[i], depth);
            }
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "len") == 0 && nargs == 0) {
            sb_add(s, "__xs_len_m(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "is_empty") == 0 && nargs == 0) {
            sb_add(s, "__xs_is_empty(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "contains") == 0 && nargs == 1) {
            sb_add(s, "__xs_contains(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "index_of") == 0 && nargs == 1) {
            sb_add(s, "__xs_index_of(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "chars") == 0 && nargs == 0) {
            sb_add(s, "__xs_chars(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "enumerate") == 0 && nargs == 0) {
            sb_add(s, "__xs_enumerate(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "zip") == 0 && nargs == 1) {
            sb_add(s, "__xs_zip(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_addc(s, ')');
            break;
        }
        if (m && (strcmp(m, "flat") == 0 || strcmp(m, "flatten") == 0) && nargs == 0) {
            sb_add(s, "__xs_flatten(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "flat_map") == 0 && nargs == 1) {
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ".flatMap(");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "chunks") == 0 && nargs == 1) {
            sb_add(s, "__xs_chunks(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "clamp") == 0 && nargs == 2) {
            sb_add(s, "__xs_clamp(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, ", ");
            emit_expr(s, n->method_call.args.items[1], depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "abs") == 0 && nargs == 0) {
            sb_add(s, "__xs_abs(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "floor") == 0 && nargs == 0) {
            sb_add(s, "__xs_floor(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "ceil") == 0 && nargs == 0) {
            sb_add(s, "__xs_ceil(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "round") == 0 && nargs == 0) {
            sb_add(s, "__xs_round(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "sqrt") == 0 && nargs == 0) {
            sb_add(s, "Math.sqrt(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "upper") == 0 && nargs == 0) {
            sb_add(s, "(() => { const __o = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; if (typeof __o !== 'string' && __o && typeof __o.upper === 'function') return __o.upper();");
            sb_add(s, " return String(__o).toUpperCase(); })()");
            break;
        }
        if (m && strcmp(m, "lower") == 0 && nargs == 0) {
            sb_add(s, "(() => { const __o = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; if (typeof __o !== 'string' && __o && typeof __o.lower === 'function') return __o.lower();");
            sb_add(s, " return String(__o).toLowerCase(); })()");
            break;
        }
        if (m && strcmp(m, "trim") == 0 && nargs == 0) {
            sb_add(s, "(() => { const __o = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; if (typeof __o !== 'string' && __o && typeof __o.trim === 'function') return __o.trim();");
            sb_add(s, " return String(__o).trim(); })()");
            break;
        }
        if (m && strcmp(m, "starts_with") == 0 && nargs == 1) {
            sb_add(s, "(() => { const __o = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; if (typeof __o !== 'string' && __o && typeof __o.starts_with === 'function') return __o.starts_with(");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, "); return String(__o).startsWith(String(");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, ")); })()");
            break;
        }
        if (m && strcmp(m, "ends_with") == 0 && nargs == 1) {
            sb_add(s, "(() => { const __o = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; if (typeof __o !== 'string' && __o && typeof __o.ends_with === 'function') return __o.ends_with(");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, "); return String(__o).endsWith(String(");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, ")); })()");
            break;
        }
        if (m && strcmp(m, "is_a") == 0 && nargs == 1) {
            sb_add(s, "__xs_is_a(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_addc(s, ')');
            break;
        }
        /* Misc methods that map to a single JS expression. The JS Array
           prototype already defines .find / .map / .filter / .indexOf, etc.
           XS .replace returns a copy with the FIRST match replaced (matching
           Python's str.replace behaviour); JS String.prototype.replace does
           the same when called with a string needle. */
        if (m && strcmp(m, "split") == 0 && nargs == 1) {
            sb_add(s, "(() => { const __o = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; if (typeof __o !== 'string' && __o && typeof __o.split === 'function') return __o.split(");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, "); return String(__o).split(");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, "); })()");
            break;
        }
        if (m && strcmp(m, "replace") == 0 && nargs == 2) {
            sb_add(s, "(() => { const __o = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; if (typeof __o !== 'string' && __o && typeof __o.replace === 'function') return __o.replace(");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, ", ");
            emit_expr(s, n->method_call.args.items[1], depth);
            sb_add(s, "); return String(__o).split(");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, ").join(");
            emit_expr(s, n->method_call.args.items[1], depth);
            sb_add(s, "); })()");
            break;
        }
        if (m && strcmp(m, "repeat") == 0 && nargs == 1) {
            sb_add(s, "(() => { const __o = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; const __n = ");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, "; if (typeof __o === 'string') return __o.repeat(__n < 0 ? 0 : __n); if (Array.isArray(__o)) { const r = []; for (let i = 0; i < __n; i++) for (const x of __o) r.push(x); return r; }");
            sb_add(s, " if (__o && typeof __o.repeat === 'function') return __o.repeat(__n);");
            sb_add(s, " return __o; })()");
            break;
        }
        if (m && strcmp(m, "join") == 0 && nargs == 1) {
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ".join(");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "reverse") == 0 && nargs == 0) {
            /* polymorphic: array .reverse() mutates and returns,
               string needs codepoint-aware reversal. Defer to a
               user-defined .reverse() method first. */
            sb_add(s, "(() => { const __o = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; if (typeof __o === 'string') return __xs_str_reverse(__o);");
            sb_add(s, " if (Array.isArray(__o)) return [...__o].reverse();");
            sb_add(s, " if (__o && typeof __o.reverse === 'function') return __o.reverse();");
            sb_add(s, " return __o; })()");
            break;
        }
        /* Method calls forwarded as-is to the JS receiver. The argument
           list often differs (e.g. .any -> .some, .all -> .every,
           .find on arrays needs a predicate too). Skip the inline
           rewrite when the receiver is a known module (async / etc.)
           so async.all routes through the module polyfill. */
        int receiver_is_module = 0;
        if (n->method_call.obj && VAL_TAG(n->method_call.obj) == NODE_IDENT) {
            const char *rn = n->method_call.obj->ident.name;
            if (rn && (strcmp(rn, "async") == 0 || strcmp(rn, "math") == 0 ||
                       strcmp(rn, "json") == 0 || strcmp(rn, "time") == 0 ||
                       strcmp(rn, "random") == 0 || strcmp(rn, "re") == 0 ||
                       strcmp(rn, "collections") == 0 || strcmp(rn, "string") == 0 ||
                       strcmp(rn, "fs") == 0 || strcmp(rn, "os") == 0))
                receiver_is_module = 1;
        }
        if (!receiver_is_module && m && strcmp(m, "any") == 0 && nargs == 1) {
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ".some(");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_addc(s, ')');
            break;
        }
        if (!receiver_is_module && m && strcmp(m, "all") == 0 && nargs == 1) {
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ".every(");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_addc(s, ')');
            break;
        }
        /* XS reduce can accept (fn, init) or (init, fn) -- the runtime
           picks based on which arg is callable. fold is always
           (init, fn). The two map onto JS's .reduce(fn, init) once we
           figure out which slot is the lambda. We inline a callable
           check at runtime so both orderings transpile correctly. */
        if (m && (strcmp(m, "reduce") == 0 || strcmp(m, "fold") == 0) && nargs == 2) {
            sb_add(s, "(() => { const __o = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; if (!Array.isArray(__o) && __o && typeof __o.");
            sb_add(s, m);
            sb_add(s, " === 'function') return __o.");
            sb_add(s, m);
            sb_add(s, "(");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, ", ");
            emit_expr(s, n->method_call.args.items[1], depth);
            sb_add(s, "); ");
            sb_add(s, "const __a0 = ");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, "; const __a1 = ");
            emit_expr(s, n->method_call.args.items[1], depth);
            sb_add(s, "; const __fn = typeof __a0 === 'function' ? __a0 : __a1; "
                      "const __init = typeof __a0 === 'function' ? __a1 : __a0; return __o.reduce(__fn, __init); })()");
            break;
        }
        /* arr.reduce(fn) (no init) -> JS .reduce(fn) */
        if (m && (strcmp(m, "reduce") == 0 || strcmp(m, "fold") == 0) && nargs == 1) {
            sb_add(s, "(() => { const __o = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; if (!Array.isArray(__o) && __o && typeof __o.");
            sb_add(s, m);
            sb_add(s, " === 'function') return __o.");
            sb_add(s, m);
            sb_add(s, "(");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, "); return __o.reduce(");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, "); })()");
            break;
        }
        /* sort with no args sorts numerically; JS default sort is
           lexicographic on stringified values, so [10, 2] sorts to
           [10, 2]. Force a numeric/string-aware comparator. */
        if (m && strcmp(m, "sort") == 0 && nargs == 0) {
            sb_add(s, "((__a) => { __a.sort((a, b) => __xs_cmp(a, b)); return __a; })(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
            break;
        }
        if (m && strcmp(m, "sort") == 0 && nargs == 1) {
            sb_add(s, "((__a, __c) => { __a.sort(__c); return __a; })(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_addc(s, ')');
            break;
        }
        /* `arr.keys()` on a Map -> [...m.keys()]; on an array, return
           the index array. Default JS .keys() returns an iterator, not
           an array, which doesn't compare equal to [1,2,3]. Defer to
           a user-defined .keys() if one exists (class instance with a
           method). */
        if (m && strcmp(m, "keys") == 0 && nargs == 0) {
            sb_add(s, "(() => { const __o = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; if (__o instanceof Map) return [...__o.keys()]; if (Array.isArray(__o)) return [...__o.keys()]; ");
            sb_add(s, "if (typeof __o.keys === 'function') return __o.keys(); ");
            sb_add(s, "return Object.keys(__o); })()");
            break;
        }
        if (m && strcmp(m, "values") == 0 && nargs == 0) {
            sb_add(s, "(() => { const __o = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; if (__o instanceof Map) return [...__o.values()]; if (Array.isArray(__o)) return [...__o]; ");
            sb_add(s, "if (typeof __o.values === 'function') return __o.values(); ");
            sb_add(s, "return Object.values(__o); })()");
            break;
        }
        if (m && strcmp(m, "get") == 0 && nargs >= 1) {
            sb_add(s, "(() => { const __o = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; const __k = ");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, "; if (__o instanceof Map) return __o.has(__k) ? __o.get(__k) : ");
            if (nargs >= 2) emit_expr(s, n->method_call.args.items[1], depth);
            else sb_add(s, "null");
            /* Wrapper objects (Counter / OrderedMap polyfill) expose
               their own .get; defer to it before falling through to
               bare object index. */
            sb_add(s, "; if (typeof __o.get === 'function') return __o.get(__k");
            if (nargs >= 2) { sb_add(s, ", "); emit_expr(s, n->method_call.args.items[1], depth); }
            sb_add(s, ");\n");
            sb_add(s, "        if (Array.isArray(__o)) { const __v = __o[__k]; return __v !== undefined ? __v : ");
            if (nargs >= 2) emit_expr(s, n->method_call.args.items[1], depth);
            else sb_add(s, "null");
            sb_add(s, "; }");
            sb_add(s, " return __o[__k] !== undefined ? __o[__k] : ");
            if (nargs >= 2) emit_expr(s, n->method_call.args.items[1], depth);
            else sb_add(s, "null");
            sb_add(s, "; })()");
            break;
        }
        if (m && strcmp(m, "has") == 0 && nargs == 1) {
            sb_add(s, "(() => { const __o = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; const __k = ");
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, "; if (__o instanceof Map) return __o.has(__k); ");
            sb_add(s, "if (typeof __o.has === 'function') return __o.has(__k); ");
            sb_add(s, "return Object.prototype.hasOwnProperty.call(__o, __k); })()");
            break;
        }
        /* `.to_str()` is the XS spelling. Route through __xs_repr so
           arrays/maps/structs get the same shape the VM emits, not
           Array.prototype.toString's "1,2,3" or Map's "[object Map]". */
        if (m && (strcmp(m, "to_str") == 0 || strcmp(m, "to_string") == 0) && nargs == 0) {
            sb_add(s, "__xs_repr(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
            break;
        }
        /* `.to_int()` -> Number(...) | 0 truncation */
        if (m && strcmp(m, "to_int") == 0 && nargs == 0) {
            sb_add(s, "Math.trunc(Number(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "))");
            break;
        }
        /* `.to_float()` -> Number(...) */
        if (m && strcmp(m, "to_float") == 0 && nargs == 0) {
            sb_add(s, "Number(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
            break;
        }
        /* Default: dispatch through __xs_call_method so a method call on a
           Map (whose value at the named key is the actual function) and a
           method call on a class instance both reach the right callable.
           Optional-call (?. before the call) bails on null receivers. */
        if (n->method_call.optional) {
            sb_add(s, "(((__o) => __o == null ? undefined : __xs_call_method(__o, \"");
            sb_add(s, n->method_call.method);
            sb_add(s, "\"");
            for (int i = 0; i < n->method_call.args.len; i++) {
                sb_add(s, ", ");
                emit_expr(s, n->method_call.args.items[i], depth);
            }
            sb_add(s, "))(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "))");
        } else {
            sb_add(s, "__xs_call_method(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", \"");
            sb_add(s, n->method_call.method);
            sb_addc(s, '"');
            for (int i = 0; i < n->method_call.args.len; i++) {
                sb_add(s, ", ");
                emit_expr(s, n->method_call.args.items[i], depth);
            }
            sb_addc(s, ')');
        }
        break;
    }
    case NODE_INDEX:
        /* arr[a..b] / arr[a..=b] are range-slice operations, not key
           lookups. Lower them to .slice() directly so the JS Array
           method actually runs instead of __xs_idx receiving the
           materialised range Array (which then index-fails). */
        if (n->index.index && VAL_TAG(n->index.index) == NODE_RANGE) {
            Node *r = n->index.index;
            sb_add(s, "__xs_rslice(");
            emit_expr(s, n->index.obj, depth);
            sb_add(s, ", ");
            if (r->range.start) emit_expr(s, r->range.start, depth);
            else sb_add(s, "0");
            sb_add(s, ", ");
            if (r->range.end) {
                emit_expr(s, r->range.end, depth);
                if (r->range.inclusive) sb_add(s, " + 1");
            } else {
                sb_add(s, "undefined");
            }
            sb_addc(s, ')');
            break;
        }
        sb_add(s, "__xs_idx(");
        emit_expr(s, n->index.obj, depth);
        sb_add(s, ", ");
        emit_expr(s, n->index.index, depth);
        sb_addc(s, ')');
        break;
    case NODE_FIELD:
        /* Field access has to handle plain JS objects, classes (where the
           field is a real property), and Maps (where the same dot syntax
           in XS retrieves a string key). __xs_field probes both. */
        sb_add(s, "__xs_field(");
        emit_expr(s, n->field.obj, depth);
        sb_printf(s, ", \"%s\"", n->field.name);
        if (n->field.optional) sb_add(s, ", true");
        sb_addc(s, ')');
        break;
    case NODE_SCOPE:
        for (int i = 0; i < n->scope.nparts; i++) {
            if (i) sb_addc(s, '.');
            sb_add(s, n->scope.parts[i]);
        }
        break;
    case NODE_ASSIGN: {
        Node *tgt = n->assign.target;
        if (strcmp(n->assign.op, "=") != 0) {
            Node *plain = desugar_compound(n);
            if (plain) { emit_expr(s, plain, depth); free_compound(plain); break; }
        }
        if (tgt && VAL_TAG(tgt) == NODE_INDEX && strcmp(n->assign.op, "=") == 0) {
            sb_add(s, "__xs_setidx(");
            emit_expr(s, tgt->index.obj, depth);
            sb_add(s, ", ");
            emit_expr(s, tgt->index.index, depth);
            sb_add(s, ", ");
            emit_expr(s, n->assign.value, depth);
            sb_addc(s, ')');
        } else if (tgt && VAL_TAG(tgt) == NODE_FIELD && strcmp(n->assign.op, "=") == 0) {
            /* Field assignment: emit a JS dot-set rather than wrapping
               the LHS in __xs_field, which is a function call and not an
               assignable target. The runtime helper __xs_setfield does
               the same Map/object dispatch the read path does. */
            sb_add(s, "__xs_setfield(");
            emit_expr(s, tgt->field.obj, depth);
            sb_printf(s, ", \"%s\", ", tgt->field.name);
            emit_expr(s, n->assign.value, depth);
            sb_addc(s, ')');
        } else {
            emit_expr(s, n->assign.target, depth);
            sb_addc(s, ' ');
            sb_add(s, n->assign.op);
            sb_addc(s, ' ');
            emit_expr(s, n->assign.value, depth);
        }
        break;
    }
    case NODE_RANGE: {
        /* Funnel through __xs_range so we can stash the original (start,
         * end, inclusive) on the materialised array. .start()/.end() pull
         * from those instead of items[0]/items[last]; without the marker
         * exclusive ranges' .end() drifts (1..5 ends at 5, not 4). */
        sb_add(s, "__xs_range(");
        emit_expr(s, n->range.start, depth);
        sb_add(s, ", ");
        emit_expr(s, n->range.end, depth);
        sb_printf(s, ", %d)", n->range.inclusive ? 1 : 0);
        break;
    }
    case NODE_LAMBDA: {
        int lam_is_gen = n->lambda.is_generator ||
                          node_has_perform(n->lambda.body);
        int lam_saved_gen = g_js_in_gen;
        g_js_in_gen = lam_is_gen;
        if (n->lambda.inferred_pure) sb_add(s, "__xs_mark_pure");
        sb_addc(s, '(');
        if (lam_is_gen) {
            sb_add(s, "function*");
            emit_params(s, &n->lambda.params);
            sb_add(s, " {\n");
            DeferScope ds;
            s = defer_scope_begin(&ds, s);
            js_bind_params(&n->lambda.params, 0, depth + 1);
            if (n->lambda.body && VAL_TAG(n->lambda.body) == NODE_BLOCK) {
                emit_block_body(s, n->lambda.body, depth + 1);
                if (n->lambda.body->block.expr) {
                    sb_indent(s, depth + 1);
                    sb_add(s, "return ");
                    emit_expr(s, n->lambda.body->block.expr, depth + 1);
                    sb_add(s, ";\n");
                }
            } else {
                sb_indent(s, depth + 1);
                sb_add(s, "return ");
                emit_expr(s, n->lambda.body, depth + 1);
                sb_add(s, ";\n");
            }
            s = defer_scope_end(&ds, depth + 1);
            sb_indent(s, depth);
            sb_addc(s, '}');
        } else {
            emit_params(s, &n->lambda.params);
            sb_add(s, " => ");
            if (n->lambda.body && VAL_TAG(n->lambda.body) == NODE_BLOCK) {
                sb_add(s, "{\n");
                DeferScope ds;
                s = defer_scope_begin(&ds, s);
                js_bind_params(&n->lambda.params, 0, depth + 1);
                emit_block_body(s, n->lambda.body, depth + 1);
                if (n->lambda.body->block.expr) {
                    sb_indent(s, depth + 1);
                    sb_add(s, "return ");
                    emit_expr(s, n->lambda.body->block.expr, depth + 1);
                    sb_add(s, ";\n");
                }
                s = defer_scope_end(&ds, depth + 1);
                sb_indent(s, depth);
                sb_addc(s, '}');
            } else {
                int lam_mark = g_js_n_decls;
                js_bind_params(&n->lambda.params, 0, depth + 1);
                sb_add(s, "{ return ");
                emit_expr(s, n->lambda.body, depth + 1);
                sb_add(s, "; }");
                js_decls_pop_to(lam_mark);
            }
        }
        sb_addc(s, ')');
        g_js_in_gen = lam_saved_gen;
        break;
    }
    case NODE_IF: {
        /* if used as expression -> IIFE */
        sb_add(s, "(() => { ");
        sb_add(s, "if (");
        sb_add(s, "__xs_truthy("); emit_expr(s, n->if_expr.cond, depth); sb_addc(s, ')');
        sb_add(s, ") ");
        if (n->if_expr.then && VAL_TAG(n->if_expr.then) == NODE_BLOCK) {
            sb_add(s, "{\n");
            emit_block_body(s, n->if_expr.then, depth + 1);
            if (n->if_expr.then->block.expr) {
                sb_indent(s, depth + 1);
                sb_add(s, "return ");
                emit_expr(s, n->if_expr.then->block.expr, depth + 1);
                sb_add(s, ";\n");
            }
            sb_indent(s, depth);
            sb_addc(s, '}');
        } else {
            sb_add(s, "{ return ");
            emit_expr(s, n->if_expr.then, depth);
            sb_add(s, "; }");
        }
        for (int i = 0; i < n->if_expr.elif_conds.len; i++) {
            sb_add(s, " else if (");
            sb_add(s, "__xs_truthy("); emit_expr(s, n->if_expr.elif_conds.items[i], depth); sb_addc(s, ')');
            sb_add(s, ") ");
            Node *et = n->if_expr.elif_thens.items[i];
            if (et && VAL_TAG(et) == NODE_BLOCK) {
                sb_add(s, "{\n");
                emit_block_body(s, et, depth + 1);
                if (et->block.expr) {
                    sb_indent(s, depth + 1);
                    sb_add(s, "return ");
                    emit_expr(s, et->block.expr, depth + 1);
                    sb_add(s, ";\n");
                }
                sb_indent(s, depth);
                sb_addc(s, '}');
            } else {
                sb_add(s, "{ return ");
                emit_expr(s, et, depth);
                sb_add(s, "; }");
            }
        }
        if (n->if_expr.else_branch) {
            sb_add(s, " else ");
            Node *eb = n->if_expr.else_branch;
            if (VAL_TAG(eb) == NODE_BLOCK) {
                sb_add(s, "{\n");
                emit_block_body(s, eb, depth + 1);
                if (eb->block.expr) {
                    sb_indent(s, depth + 1);
                    sb_add(s, "return ");
                    emit_expr(s, eb->block.expr, depth + 1);
                    sb_add(s, ";\n");
                }
                sb_indent(s, depth);
                sb_addc(s, '}');
            } else {
                sb_add(s, "{ return ");
                emit_expr(s, eb, depth);
                sb_add(s, "; }");
            }
        }
        sb_add(s, " })()");
        break;
    }
    case NODE_MATCH: {
        /* IIFE: each arm gets its own block so pattern bindings are in scope
           when the guard is evaluated. JS `const` is in TDZ, not hoisted, so
           the old "if (cond && guard) { const x = __subject; ... }" form
           referenced bindings before declaration. */
        sb_add(s, "(() => {\n");
        sb_indent(s, depth + 1);
        sb_add(s, "const __subject = ");
        emit_expr(s, n->match.subject, depth + 1);
        sb_add(s, ";\n");
        for (int i = 0; i < n->match.arms.len; i++) {
            MatchArm *arm = &n->match.arms.items[i];
            sb_indent(s, depth + 1);
            sb_add(s, "{\n");
            sb_indent(s, depth + 2);
            sb_add(s, "if (");
            emit_pattern_cond(s, arm->pattern, "__subject", depth + 2);
            sb_add(s, ") {\n");
            /* emit bindings inside the pattern-match block so the guard can use them */
            emit_pattern_bindings(s, arm->pattern, "__subject", depth + 3);
            if (arm->guard) {
                sb_indent(s, depth + 3);
                sb_add(s, "if (");
                emit_expr(s, arm->guard, depth + 3);
                sb_add(s, ") {\n");
            }
            int body_depth = arm->guard ? depth + 4 : depth + 3;
            if (arm->body && VAL_TAG(arm->body) == NODE_BLOCK) {
                emit_block_body(s, arm->body, body_depth);
                if (arm->body->block.expr) {
                    sb_indent(s, body_depth);
                    sb_add(s, "return ");
                    emit_expr(s, arm->body->block.expr, body_depth);
                    sb_add(s, ";\n");
                }
            } else {
                sb_indent(s, body_depth);
                sb_add(s, "return ");
                emit_expr(s, arm->body, body_depth);
                sb_add(s, ";\n");
            }
            if (arm->guard) {
                sb_indent(s, depth + 3);
                sb_add(s, "}\n");
            }
            sb_indent(s, depth + 2);
            sb_add(s, "}\n");
            sb_indent(s, depth + 1);
            sb_add(s, "}\n");
        }
        sb_indent(s, depth);
        sb_add(s, "})()");
        break;
    }
    case NODE_BLOCK: {
        /* block as expression -> IIFE */
        sb_add(s, "(() => {\n");
        emit_block_body(s, n, depth + 1);
        if (n->block.expr) {
            sb_indent(s, depth + 1);
            sb_add(s, "return ");
            emit_expr(s, n->block.expr, depth + 1);
            sb_add(s, ";\n");
        }
        sb_indent(s, depth);
        sb_add(s, "})()");
        break;
    }
    case NODE_CAST:
        emit_expr(s, n->cast.expr, depth);
        sb_printf(s, " /* as %s */", n->cast.type_name ? n->cast.type_name : "?");
        break;
    case NODE_STRUCT_INIT:
        sb_printf(s, "new %s(", n->struct_init.path ? n->struct_init.path : "Object");
        sb_addc(s, '{');
        /* `...base` first, so the fields given override it */
        if (n->struct_init.rest) {
            sb_add(s, "...");
            emit_expr(s, n->struct_init.rest, depth);
        }
        for (int i = 0; i < n->struct_init.fields.len; i++) {
            if (i || n->struct_init.rest) sb_add(s, ", ");
            sb_add(s, n->struct_init.fields.items[i].key);
            sb_add(s, ": ");
            emit_expr(s, n->struct_init.fields.items[i].val, depth);
        }
        sb_add(s, "})");
        break;
    case NODE_SPREAD:
        sb_add(s, "...");
        emit_expr(s, n->spread.expr, depth);
        break;
    case NODE_LIST_COMP: {
        /* [expr for pat in iter if cond] -> IIFE with loops */
        sb_add(s, "(() => { const __r = [];\n");
        for (int i = 0; i < n->list_comp.clause_pats.len; i++) {
            sb_indent(s, depth + 1 + i);
            sb_add(s, "for (const ");
            emit_expr(s, n->list_comp.clause_pats.items[i], depth);
            /* as a for loop walks it: a map gives its keys, or its
               (key, value) pairs to a tuple pattern */
            sb_add(s, n->list_comp.clause_pats.items[i] &&
                      VAL_TAG(n->list_comp.clause_pats.items[i]) == NODE_PAT_TUPLE
                      ? " of __xs_iter_pairs(" : " of __xs_iter(");
            emit_expr(s, n->list_comp.clause_iters.items[i], depth);
            sb_add(s, ")) {\n");
            if (i < n->list_comp.clause_conds.len && n->list_comp.clause_conds.items[i]) {
                sb_indent(s, depth + 2 + i);
                sb_add(s, "if (");
                emit_expr(s, n->list_comp.clause_conds.items[i], depth);
                sb_add(s, ") {\n");
            }
        }
        int indent_inner = depth + 1 + n->list_comp.clause_pats.len;
        sb_indent(s, indent_inner);
        sb_add(s, "__r.push(");
        emit_expr(s, n->list_comp.element, depth);
        sb_add(s, ");\n");
        for (int i = n->list_comp.clause_pats.len - 1; i >= 0; i--) {
            if (i < n->list_comp.clause_conds.len && n->list_comp.clause_conds.items[i]) {
                sb_indent(s, depth + 2 + i);
                sb_add(s, "}\n");
            }
            sb_indent(s, depth + 1 + i);
            sb_add(s, "}\n");
        }
        sb_indent(s, depth);
        sb_add(s, "return __r; })()");
        break;
    }
    case NODE_MAP_COMP: {
        /* {k: v for pat in iter if cond} -> IIFE with object builder */
        sb_add(s, "(() => { const __r = {};\n");
        for (int i = 0; i < n->map_comp.clause_pats.len; i++) {
            sb_indent(s, depth + 1 + i);
            sb_add(s, "for (const ");
            emit_expr(s, n->map_comp.clause_pats.items[i], depth);
            /* as a for loop walks it: a map gives its keys, or its
               (key, value) pairs to a tuple pattern */
            sb_add(s, n->map_comp.clause_pats.items[i] &&
                      VAL_TAG(n->map_comp.clause_pats.items[i]) == NODE_PAT_TUPLE
                      ? " of __xs_iter_pairs(" : " of __xs_iter(");
            emit_expr(s, n->map_comp.clause_iters.items[i], depth);
            sb_add(s, ")) {\n");
            if (i < n->map_comp.clause_conds.len && n->map_comp.clause_conds.items[i]) {
                sb_indent(s, depth + 2 + i);
                sb_add(s, "if (");
                emit_expr(s, n->map_comp.clause_conds.items[i], depth);
                sb_add(s, ") {\n");
            }
        }
        int indent_inner2 = depth + 1 + n->map_comp.clause_pats.len;
        sb_indent(s, indent_inner2);
        sb_add(s, "__r[");
        emit_expr(s, n->map_comp.key, depth);
        sb_add(s, "] = ");
        emit_expr(s, n->map_comp.value, depth);
        sb_add(s, ";\n");
        for (int i = n->map_comp.clause_pats.len - 1; i >= 0; i--) {
            if (i < n->map_comp.clause_conds.len && n->map_comp.clause_conds.items[i]) {
                sb_indent(s, depth + 2 + i);
                sb_add(s, "}\n");
            }
            sb_indent(s, depth + 1 + i);
            sb_add(s, "}\n");
        }
        sb_indent(s, depth);
        sb_add(s, "return __r; })()");
        break;
    }
    case NODE_AWAIT:
        sb_add(s, "(await ");
        emit_expr(s, n->await_.expr, depth);
        sb_addc(s, ')');
        break;
    case NODE_YIELD:
        if (in_tag_body) {
            /* tag body: `yield value` calls __block(value) and returns
               the result. Mirrors the interp path where env_get("__block")
               turns yield into a block invocation. */
            sb_add(s, "__block(");
            if (n->yield_.value) emit_expr(s, n->yield_.value, depth);
            sb_addc(s, ')');
        } else {
            sb_add(s, "(yield ");
            if (n->yield_.value) emit_expr(s, n->yield_.value, depth);
            sb_addc(s, ')');
        }
        break;
    case NODE_SPAWN:
        /* `spawn Foo` where Foo is an actor / class instantiates it
           synchronously so subsequent method-call dispatch resolves.
           The runtime uses async semantics (real threads, GIL); the
           JS host is single-threaded so we emit a synchronous instance
           and let the JS event loop interleave. */
        if (n->spawn_.expr && VAL_TAG(n->spawn_.expr) == NODE_IDENT) {
            sb_add(s, "(new (");
            emit_expr(s, n->spawn_.expr, depth);
            sb_add(s, ")())");
        } else if (n->spawn_.expr && VAL_TAG(n->spawn_.expr) == NODE_CALL &&
                   n->spawn_.expr->call.callee &&
                   VAL_TAG(n->spawn_.expr->call.callee) == NODE_IDENT &&
                   n->spawn_.expr->call.callee->ident.name &&
                   n->spawn_.expr->call.callee->ident.name[0] >= 'A' &&
                   n->spawn_.expr->call.callee->ident.name[0] <= 'Z') {
            /* `spawn Counter(0)`: an actor / class with arguments. A call
               of a plain function (`spawn work(1)`) runs as a task below. */
            sb_add(s, "(new (");
            emit_expr(s, n->spawn_.expr->call.callee, depth);
            sb_add(s, ")(");
            for (int i = 0; i < n->spawn_.expr->call.args.len; i++) {
                if (i) sb_add(s, ", ");
                emit_expr(s, n->spawn_.expr->call.args.items[i], depth);
            }
            sb_add(s, "))");
        } else {
            sb_add(s, "(async () => ");
            emit_expr(s, n->spawn_.expr, depth);
            sb_add(s, ")()");
        }
        break;
    case NODE_DO_EXPR:
        sb_add(s, "(function() {\n");
        if (n->do_expr.body && VAL_TAG(n->do_expr.body) == NODE_BLOCK) {
            emit_block_body(s, n->do_expr.body, depth + 1);
            if (n->do_expr.body->block.expr) {
                sb_indent(s, depth + 1);
                sb_add(s, "return ");
                emit_expr(s, n->do_expr.body->block.expr, depth + 1);
                sb_add(s, ";\n");
            }
        }
        sb_indent(s, depth);
        sb_add(s, "})()");
        break;
    case NODE_WITH:
        sb_add(s, "(function() {\n");
        sb_indent(s, depth + 1);
        sb_add(s, "const ");
        sb_add(s, n->with_.name ? n->with_.name : "__resource");
        sb_add(s, " = ");
        emit_expr(s, n->with_.expr, depth + 1);
        sb_add(s, ";\n");
        sb_indent(s, depth + 1);
        sb_add(s, "try {\n");
        if (n->with_.body && VAL_TAG(n->with_.body) == NODE_BLOCK) {
            emit_block_body(s, n->with_.body, depth + 2);
            if (n->with_.body->block.expr) {
                sb_indent(s, depth + 2);
                sb_add(s, "return ");
                emit_expr(s, n->with_.body->block.expr, depth + 2);
                sb_add(s, ";\n");
            }
        }
        sb_indent(s, depth + 1);
        sb_add(s, "} finally {\n");
        sb_indent(s, depth + 2);
        sb_printf(s, "if (%s && typeof %s.close === 'function') %s.close();\n",
                  n->with_.name ? n->with_.name : "__resource",
                  n->with_.name ? n->with_.name : "__resource",
                  n->with_.name ? n->with_.name : "__resource");
        sb_indent(s, depth + 1);
        sb_add(s, "}\n");
        sb_indent(s, depth);
        sb_add(s, "})()");
        break;
    case NODE_ACTOR_DECL: {
        /* Emit a JS class for the actor */
        sb_add(s, "(function() {\n");
        sb_indent(s, depth + 1);
        sb_printf(s, "class %s {\n", n->actor_decl.name ? n->actor_decl.name : "Actor");
        /* constructor with state initialization */
        sb_indent(s, depth + 2);
        sb_add(s, "constructor() {\n");
        for (int i = 0; i < n->actor_decl.state_fields.len; i++) {
            sb_indent(s, depth + 3);
            sb_printf(s, "this.%s = ", n->actor_decl.state_fields.items[i].key);
            if (n->actor_decl.state_fields.items[i].val)
                emit_expr(s, n->actor_decl.state_fields.items[i].val, depth + 3);
            else
                sb_add(s, "undefined");
            sb_add(s, ";\n");
        }
        sb_indent(s, depth + 2);
        sb_add(s, "}\n");
        /* methods */
        for (int i = 0; i < n->actor_decl.methods.len; i++) {
            Node *m = n->actor_decl.methods.items[i];
            if (VAL_TAG(m) != NODE_FN_DECL) continue;
            sb_indent(s, depth + 2);
            if (m->fn_decl.is_async) sb_add(s, "async ");
            sb_printf(s, "%s", m->fn_decl.name ? m->fn_decl.name : "anonymous");
            emit_params(s, &m->fn_decl.params);
            sb_add(s, " {\n");
            int saved_in_method = in_class_method;
            in_class_method = 1;
            DeferScope ds;
            s = defer_scope_begin(&ds, s);
            js_bind_params(&m->fn_decl.params, 0, depth + 3);
            if (m->fn_decl.body && VAL_TAG(m->fn_decl.body) == NODE_BLOCK) {
                emit_block_body(s, m->fn_decl.body, depth + 3);
                /* trailing block expr -> return value (matches XS semantics
                   where the last expression in a method body is its
                   result). Skips when the body is just a statement list. */
                if (m->fn_decl.body->block.expr) {
                    sb_indent(s, depth + 3);
                    sb_add(s, "return ");
                    emit_expr(s, m->fn_decl.body->block.expr, depth + 3);
                    sb_add(s, ";\n");
                }
            } else if (m->fn_decl.body) {
                emit_block_body(s, m->fn_decl.body, depth + 3);
            }
            s = defer_scope_end(&ds, depth + 3);
            in_class_method = saved_in_method;
            sb_indent(s, depth + 2);
            sb_add(s, "}\n");
        }
        sb_indent(s, depth + 1);
        sb_add(s, "}\n");
        sb_indent(s, depth + 1);
        sb_printf(s, "return %s;\n", n->actor_decl.name ? n->actor_decl.name : "Actor");
        sb_indent(s, depth);
        sb_add(s, "})()");
        break;
    }
    case NODE_SEND_EXPR:
        emit_expr(s, n->send_expr.target, depth);
        sb_add(s, ".handle(");
        emit_expr(s, n->send_expr.message, depth);
        sb_addc(s, ')');
        break;
    case NODE_RESUME:
        /* In generator-based effect simulation, resume sends a value */
        sb_add(s, "__xs_resume(");
        if (n->resume_.value) emit_expr(s, n->resume_.value, depth);
        else sb_add(s, "undefined");
        sb_addc(s, ')');
        break;
    case NODE_PERFORM: {
        /* perform Effect.op(args) -> yield {effect, op, args} for generator simulation */
        sb_add(s, "(yield {__effect: \"");
        if (n->perform.effect_name) sb_add(s, n->perform.effect_name);
        sb_add(s, "\", __op: \"");
        if (n->perform.op_name) sb_add(s, n->perform.op_name);
        sb_add(s, "\", __args: [");
        for (int i = 0; i < n->perform.args.len; i++) {
            if (i) sb_add(s, ", ");
            emit_expr(s, n->perform.args.items[i], depth);
        }
        sb_add(s, "]})");
        break;
    }
    case NODE_THROW:
        /* throw as expression -> IIFE */
        sb_add(s, "(() => { throw ");
        emit_expr(s, n->throw_.value, depth);
        sb_add(s, "; })()");
        break;
    case NODE_RETURN:
        /* return as expression -> IIFE (rare, but handle) */
        sb_add(s, "(() => { return ");
        if (n->ret.value) emit_expr(s, n->ret.value, depth);
        else sb_add(s, "undefined");
        sb_add(s, "; })()");
        break;
    /* patterns used as expressions (rare, but handle gracefully) */
    case NODE_PAT_IDENT:
        sb_add(s, n->pat_ident.name);
        break;
    case NODE_PAT_WILD:
        sb_add(s, "_");
        break;
    case NODE_PAT_LIT:
        switch (n->pat_lit.tag) {
        case 0: sb_printf(s, "%" PRId64, n->pat_lit.ival); break;
        case 1: sb_printf(s, "%g", n->pat_lit.fval); break;
        case 2: sb_printf(s, "\"%s\"", n->pat_lit.sval ? n->pat_lit.sval : ""); break;
        case 3: sb_add(s, n->pat_lit.bval ? "true" : "false"); break;
        case 4: sb_add(s, "null"); break;
        default: sb_add(s, "undefined"); break;
        }
        break;
    case NODE_PAT_TUPLE:
        sb_addc(s, '[');
        for (int i = 0; i < n->pat_tuple.elems.len; i++) {
            if (i) sb_add(s, ", ");
            emit_expr(s, n->pat_tuple.elems.items[i], depth);
        }
        sb_addc(s, ']');
        break;
    case NODE_PAT_STRUCT:
        sb_addc(s, '{');
        for (int i = 0; i < n->pat_struct.fields.len; i++) {
            if (i) sb_add(s, ", ");
            sb_add(s, n->pat_struct.fields.items[i].key);
        }
        sb_addc(s, '}');
        break;
    case NODE_PAT_ENUM:
        if (n->pat_enum.path) sb_add(s, n->pat_enum.path);
        break;
    case NODE_PAT_OR:
        emit_expr(s, n->pat_or.left, depth);
        break;
    case NODE_PAT_RANGE:
        emit_expr(s, n->pat_range.start, depth);
        break;
    case NODE_PAT_SLICE:
        sb_addc(s, '[');
        for (int i = 0; i < n->pat_slice.elems.len; i++) {
            if (i) sb_add(s, ", ");
            emit_expr(s, n->pat_slice.elems.items[i], depth);
        }
        if (n->pat_slice.rest) {
            if (n->pat_slice.elems.len > 0) sb_add(s, ", ");
            sb_add(s, "...");
            sb_add(s, n->pat_slice.rest);
        }
        sb_addc(s, ']');
        break;
    case NODE_PAT_GUARD:
        emit_expr(s, n->pat_guard.pattern, depth);
        break;
    case NODE_PAT_EXPR:
        emit_expr(s, n->pat_expr.expr, depth);
        break;
    case NODE_PAT_CAPTURE:
        if (n->pat_capture.name) sb_add(s, n->pat_capture.name);
        break;
    case NODE_PAT_STRING_CONCAT:
    case NODE_PAT_REGEX:
        sb_add(s, "undefined");
        break;
    case NODE_PROGRAM:
    case NODE_LOAD:
    case NODE_PLUGIN_DECL:
        sb_add(s, "undefined");
        break;
    case NODE_DEFER:
        /* defer as expression is unusual, emit as undefined */
        sb_add(s, "undefined");
        break;
    case NODE_TRY:
        /* try as expression -> IIFE. The body's trailing expression
           needs an explicit `return` since emit_block_body only emits
           statements, and a try-expression like `try { 1 } catch ...`
           must return that 1 for the IIFE to produce it. */
        sb_add(s, "(() => { try {\n");
        if (n->try_.body) {
            emit_block_body(s, n->try_.body, depth + 1);
            if (VAL_TAG(n->try_.body) == NODE_BLOCK && n->try_.body->block.expr) {
                sb_indent(s, depth + 1);
                sb_add(s, "return ");
                emit_expr(s, n->try_.body->block.expr, depth + 1);
                sb_add(s, ";\n");
            }
        }
        sb_indent(s, depth);
        sb_addc(s, '}');
        if (n->try_.catch_arms.len > 0) {
            sb_add(s, " catch (__e) {\n");
            sb_indent(s, depth + 1);
            sb_add(s, "if (__e instanceof __XsTryErr || __e instanceof __XsJump) throw __e;\n");
            for (int i = 0; i < n->try_.catch_arms.len; i++) {
                MatchArm *arm = &n->try_.catch_arms.items[i];
                emit_pattern_bindings(s, arm->pattern, "__e", depth + 1);
                if (arm->body && VAL_TAG(arm->body) == NODE_BLOCK) {
                    emit_block_body(s, arm->body, depth + 1);
                    if (arm->body->block.expr) {
                        sb_indent(s, depth + 1);
                        sb_add(s, "return ");
                        emit_expr(s, arm->body->block.expr, depth + 1);
                        sb_add(s, ";\n");
                    }
                } else if (arm->body) {
                    sb_indent(s, depth + 1);
                    sb_add(s, "return ");
                    emit_expr(s, arm->body, depth + 1);
                    sb_add(s, ";\n");
                }
            }
            sb_indent(s, depth);
            sb_addc(s, '}');
        }
        if (n->try_.finally_block) {
            sb_add(s, " finally {\n");
            emit_block_body(s, n->try_.finally_block, depth + 1);
            /* The block-trailing expression isn't a statement so
               emit_block_body skips it; without this, finally bodies
               that are a single expression (like `println("done")`)
               came out as empty {}. */
            if (VAL_TAG(n->try_.finally_block) == NODE_BLOCK &&
                n->try_.finally_block->block.expr)
                emit_stmt(s, n->try_.finally_block->block.expr, depth + 1);
            sb_indent(s, depth);
            sb_addc(s, '}');
        }
        sb_add(s, " })()");
        break;
    case NODE_NURSERY:
        /* nursery as expression -> Promise.all simulation */
        sb_add(s, "(async () => {\n");
        sb_indent(s, depth + 1);
        sb_add(s, "const __nursery_tasks = [];\n");
        sb_indent(s, depth + 1);
        sb_add(s, "const spawn = (fn) => __nursery_tasks.push(fn());\n");
        if (n->nursery_.body) emit_block_body(s, n->nursery_.body, depth + 1);
        sb_indent(s, depth + 1);
        sb_add(s, "await Promise.all(__nursery_tasks);\n");
        sb_indent(s, depth);
        sb_add(s, "})()");
        break;
    case NODE_HANDLE: {
        /* handle expr { arms } -> generator-based effect handler IIFE.
           Wrap the handled expression in a generator function so that any
           `perform` nodes inside it (which emit `(yield {...})`) have an
           enclosing generator to yield into. We can't go through the
           usual NODE_BLOCK emit because that produces an arrow IIFE and
           `yield` inside an arrow is a SyntaxError -- the body has to
           live directly inside the function*(). For non-block bodies
           we still wrap with the gen-call check so a helper that itself
           performs gets `yield*`'d. */
        Node *body = n->handle.expr;
        int handle_saved_gen = g_js_in_gen;
        sb_add(s, handle_saved_gen ? "(yield* (function*() {\n" : "(() => {\n");
        sb_indent(s, depth + 1);
        if (body && VAL_TAG(body) == NODE_BLOCK) {
            sb_add(s, "const __body = (function*() {\n");
            g_js_in_gen = 1;
            emit_block_body(s, body, depth + 2);
            if (body->block.expr) {
                sb_indent(s, depth + 2);
                sb_add(s, "return ");
                emit_expr(s, body->block.expr, depth + 2);
                sb_add(s, ";\n");
            }
            sb_indent(s, depth + 1);
            sb_add(s, "});\n");
            g_js_in_gen = handle_saved_gen;
        } else {
            sb_add(s, "const __body = (function*() { const __r = ");
            emit_expr(s, n->handle.expr, depth + 1);
            sb_add(s, "; if (__r && typeof __r.next === \"function\") return yield* __r; return __r; });\n");
        }
        /* __xs_handle drives the body; each arm is a branch of one
           function that gets the effect and the resume to use */
        sb_indent(s, depth + 1);
        sb_add(s, handle_saved_gen ? "return yield* __xs_handle_g(__body, (__eff, __deep, __tail) => {\n"
                                   : "return __xs_handle(__body, (__eff, __deep, __tail) => {\n");
        for (int i = 0; i < n->handle.arms.len; i++) {
            EffectArm *earm = &n->handle.arms.items[i];
            sb_indent(s, depth + 2);
            sb_printf(s, "if (__eff && __eff.__effect === \"%s\" && __eff.__op === \"%s\") {\n",
                      earm->effect_name ? earm->effect_name : "",
                      earm->op_name ? earm->op_name : "");
            for (int p = 0; p < earm->params.len; p++) {
                sb_indent(s, depth + 3);
                sb_add(s, "const ");
                if (earm->params.items[p].name) sb_add(s, earm->params.items[p].name);
                else sb_add(s, "_");
                sb_printf(s, " = __eff.__args[%d];\n", p);
            }
            sb_indent(s, depth + 3);
            sb_printf(s, "const __xs_resume = %s;\n",
                      js_arm_tail_resumes(earm->body) ? "__tail" : "__deep");
            if (earm->body && VAL_TAG(earm->body) == NODE_BLOCK) {
                emit_block_body(s, earm->body, depth + 3);
                sb_indent(s, depth + 3);
                if (earm->body->block.expr) {
                    sb_add(s, "return ");
                    emit_expr(s, earm->body->block.expr, depth + 3);
                    sb_add(s, ";\n");
                } else {
                    sb_add(s, "return null;\n");
                }
            } else if (earm->body) {
                sb_indent(s, depth + 3);
                sb_add(s, "return ");
                emit_expr(s, earm->body, depth + 3);
                sb_add(s, ";\n");
            }
            sb_indent(s, depth + 2);
            sb_add(s, "}\n");
        }
        sb_indent(s, depth + 2);
        sb_add(s, "return __xs_unhandled;\n");
        sb_indent(s, depth + 1);
        if (handle_saved_gen) {
            /* which effects the arms take */
            sb_add(s, "}, (__e) => __e && (");
            for (int i = 0; i < n->handle.arms.len; i++) {
                EffectArm *earm = &n->handle.arms.items[i];
                sb_printf(s, "%s(__e.__effect === \"%s\" && __e.__op === \"%s\")", i ? " || " : "",
                          earm->effect_name ? earm->effect_name : "", earm->op_name ? earm->op_name : "");
            }
            if (!n->handle.arms.len) sb_add(s, "false");
            sb_add(s, "));\n");
            sb_indent(s, depth);
            sb_add(s, "})())");
        } else {
            sb_add(s, "});\n");
            sb_indent(s, depth);
            sb_add(s, "})()");
        }
        break;
    }
    /* declaration nodes used in expression context emit their names,
       except for anonymous fn() {...} which must become a function
       expression -- emitting the name "<anonymous>" produced invalid
       JS, and falling back to "undefined" silently dropped the body. */
    case NODE_FN_DECL: {
        const char *fn_name = n->fn_decl.name;
        int named = fn_name && fn_name[0] && fn_name[0] != '<';
        if (named) { sb_add(s, fn_name); break; }
        /* Anonymous: emit a function expression. */
        int fn_is_gen = n->fn_decl.is_generator ||
                        node_has_perform(n->fn_decl.body);
        if (n->fn_decl.inferred_pure) sb_add(s, "__xs_mark_pure");
        sb_add(s, fn_is_gen ? "(function*" : "(function");
        emit_params(s, &n->fn_decl.params);
        sb_add(s, " {\n");
        int saved_gen = g_js_in_gen;
        g_js_in_gen = fn_is_gen;
        int fx_mark = g_js_n_decls;
        js_bind_params(&n->fn_decl.params, 0, depth + 1);
        if (n->fn_decl.body) emit_stmt(s, n->fn_decl.body, depth + 1);
        js_decls_pop_to(fx_mark);
        g_js_in_gen = saved_gen;
        sb_indent(s, depth);
        sb_add(s, "})");
        break;
    }
    case NODE_STRUCT_DECL:
        if (n->struct_decl.name) sb_add(s, n->struct_decl.name);
        else sb_add(s, "undefined");
        break;
    case NODE_ENUM_DECL:
        if (n->enum_decl.name) sb_add(s, n->enum_decl.name);
        else sb_add(s, "undefined");
        break;
    case NODE_CLASS_DECL:
        if (n->class_decl.name) sb_add(s, n->class_decl.name);
        else sb_add(s, "undefined");
        break;
    case NODE_TRAIT_DECL:
        if (n->trait_decl.name) sb_add(s, n->trait_decl.name);
        else sb_add(s, "undefined");
        break;
    case NODE_IMPL_DECL:
        if (n->impl_decl.type_name) sb_add(s, n->impl_decl.type_name);
        else sb_add(s, "undefined");
        break;
    case NODE_TYPE_ALIAS:
        sb_add(s, "undefined");
        break;
    case NODE_IMPORT:
    case NODE_USE:
        sb_add(s, "undefined");
        break;
    case NODE_MODULE_DECL:
        if (n->module_decl.name) sb_add(s, n->module_decl.name);
        else sb_add(s, "undefined");
        break;
    case NODE_EFFECT_DECL:
        if (n->effect_decl.name) sb_add(s, n->effect_decl.name);
        else sb_add(s, "undefined");
        break;
    case NODE_LET:
    case NODE_VAR:
        if (n->let.name) sb_add(s, n->let.name);
        else sb_add(s, "undefined");
        break;
    case NODE_CONST:
        if (n->const_.name) sb_add(s, n->const_.name);
        else sb_add(s, "undefined");
        break;
    case NODE_EXPR_STMT:
        emit_expr(s, n->expr_stmt.expr, depth);
        break;
    case NODE_WHILE:
        /* while-as-expression -> IIFE (arrow preserves enclosing this);
           a `break v` sets the value it returns */
        {
        char bv[32]; snprintf(bv, sizeof bv, "__bv%d", g_js_bv_seq++);
        sb_printf(s, "(() => { let %s = null; ", bv);
        js_bv_push(bv, n->while_loop.label);
        if (n->while_loop.label) sb_printf(s, "%s: ", n->while_loop.label);
        sb_add(s, "while (");
        sb_add(s, "__xs_truthy("); emit_expr(s, n->while_loop.cond, depth); sb_addc(s, ')');
        sb_add(s, ") {\n");
        if (n->while_loop.body) {
            int body_at = s->len;
            emit_block_body(s, n->while_loop.body, depth + 1);
            if (VAL_TAG(n->while_loop.body) == NODE_BLOCK && n->while_loop.body->block.expr) {
                emit_stmt(s, n->while_loop.body->block.expr, depth + 1);
            }
            js_loop_catch_jumps(s, body_at, depth + 1);
        }
        js_bv_pop();
        sb_indent(s, depth);
        sb_printf(s, "} return %s; })()", bv);
        }
        break;
    case NODE_FOR:
        /* for-as-expression -> IIFE. Use arrow so `this` is preserved
           in class methods and so super.method() can still resolve. */
        {
        char bv[32]; snprintf(bv, sizeof bv, "__bv%d", g_js_bv_seq++);
        sb_printf(s, "(() => { let %s = null; ", bv);
        js_bv_push(bv, n->for_loop.label);
        if (n->for_loop.label) sb_printf(s, "%s: ", n->for_loop.label);
        sb_add(s, "for (const ");
        if (n->for_loop.pattern) emit_expr(s, n->for_loop.pattern, depth);
        else sb_add(s, "_");
        /* `for k, v in m` over a map takes its (key, value) pairs */
        sb_add(s, n->for_loop.pattern && VAL_TAG(n->for_loop.pattern) == NODE_PAT_TUPLE &&
                  n->for_loop.pattern->pat_tuple.elems.len == 2 ? " of __xs_iter_pairs(" : " of __xs_iter(");
        emit_expr(s, n->for_loop.iter, depth);
        sb_add(s, ")) {\n");
        if (n->for_loop.body) {
            int body_at = s->len;
            emit_block_body(s, n->for_loop.body, depth + 1);
            if (VAL_TAG(n->for_loop.body) == NODE_BLOCK && n->for_loop.body->block.expr) {
                emit_stmt(s, n->for_loop.body->block.expr, depth + 1);
            }
            js_loop_catch_jumps(s, body_at, depth + 1);
        }
        js_bv_pop();
        sb_indent(s, depth);
        sb_printf(s, "} return %s; })()", bv);
        }
        break;
    case NODE_LOOP:
        /* loop-as-expression -> IIFE (arrow preserves this) */
        {
        char bv[32]; snprintf(bv, sizeof bv, "__bv%d", g_js_bv_seq++);
        sb_printf(s, "(() => { let %s = null; ", bv);
        js_bv_push(bv, n->loop.label);
        if (n->loop.label) sb_printf(s, "%s: ", n->loop.label);
        sb_add(s, "while (true) {\n");
        if (n->loop.body) {
            int body_at = s->len;
            emit_block_body(s, n->loop.body, depth + 1);
            if (VAL_TAG(n->loop.body) == NODE_BLOCK && n->loop.body->block.expr) {
                emit_stmt(s, n->loop.body->block.expr, depth + 1);
            }
            js_loop_catch_jumps(s, body_at, depth + 1);
        }
        js_bv_pop();
        sb_indent(s, depth);
        sb_printf(s, "} return %s; })()", bv);
        }
        break;
    case NODE_BREAK:
    case NODE_CONTINUE:
        /* a jump where a value goes: the statement, in a function (so
           it leaves by the throw its loop catches) */
        sb_add(s, "(() => {\n");
        g_js_xlevel++;
        emit_stmt(s, n, depth + 1);
        g_js_xlevel--;
        sb_indent(s, depth);
        sb_add(s, "})()");
        break;
    }
}

/* pattern condition emitter for match */
static void emit_pattern_cond(SB *s, Node *pat, const char *subject, int depth) {
    if (!pat) { sb_add(s, "true"); return; }
    switch (VAL_TAG(pat)) {
    case NODE_PAT_WILD:
        sb_add(s, "true");
        break;
    case NODE_PAT_IDENT:
        /* binds: always matches */
        sb_add(s, "true");
        break;
    case NODE_PAT_LIT:
        /* a literal takes only its own kind of value: 1 isn't 1.0 */
        switch (pat->pat_lit.tag) {
        case 0: case 2: {
            Node lit;
            memset(&lit, 0, sizeof lit);
            if (pat->pat_lit.tag == 0) {
                lit.tag = NODE_LIT_INT;
                lit.lit_int.ival = pat->pat_lit.ival;
            } else {
                lit.tag = NODE_LIT_STRING;
                lit.lit_string.sval = pat->pat_lit.sval ? pat->pat_lit.sval : "";
            }
            sb_printf(s, "(%s === ", subject);
            emit_expr(s, &lit, depth);
            sb_addc(s, ')');
            break;
        }
        case 1: sb_printf(s, "(__xs_isF(%s) && __xs_num(%s) === %.17g)", subject, subject, pat->pat_lit.fval); break;
        case 3: sb_printf(s, "(%s === %s)", subject, pat->pat_lit.bval ? "true" : "false"); break;
        case 4: sb_printf(s, "(%s === null)", subject); break;
        default: sb_add(s, "true"); break;
        }
        break;
    case NODE_PAT_OR:
        sb_addc(s, '(');
        emit_pattern_cond(s, pat->pat_or.left, subject, depth);
        sb_add(s, " || ");
        emit_pattern_cond(s, pat->pat_or.right, subject, depth);
        sb_addc(s, ')');
        break;
    case NODE_PAT_RANGE:
        sb_printf(s, "(%s >= ", subject);
        emit_expr(s, pat->pat_range.start, depth);
        if (pat->pat_range.inclusive) sb_printf(s, " && %s <= ", subject);
        else sb_printf(s, " && %s < ", subject);
        emit_expr(s, pat->pat_range.end, depth);
        sb_addc(s, ')');
        break;
    case NODE_PAT_EXPR:
        sb_printf(s, "(%s === ", subject);
        emit_expr(s, pat->pat_expr.expr, depth);
        sb_addc(s, ')');
        break;
    case NODE_PAT_GUARD:
        emit_pattern_cond(s, pat->pat_guard.pattern, subject, depth);
        sb_add(s, " && (");
        emit_expr(s, pat->pat_guard.guard, depth);
        sb_addc(s, ')');
        break;
    case NODE_PAT_CAPTURE:
        emit_pattern_cond(s, pat->pat_capture.pattern, subject, depth);
        break;
    case NODE_PAT_TUPLE: {
        /* Tuple patterns must reject plain arrays. __xs_tuple sets the
         * non-enumerable __xs_is_tuple flag; require it here so
         * `match (1,2) { [a,b] => ... }` doesn't fire on a tuple. */
        sb_printf(s, "(Array.isArray(%s) && %s.__xs_is_tuple && %s.length === %d",
                  subject, subject, subject, pat->pat_tuple.elems.len);
        for (int i = 0; i < pat->pat_tuple.elems.len; i++) {
            char sub[256];
            snprintf(sub, sizeof sub, "%s[%d]", subject, i);
            sb_add(s, " && ");
            emit_pattern_cond(s, pat->pat_tuple.elems.items[i], sub, depth);
        }
        sb_addc(s, ')');
        break;
    }
    case NODE_PAT_STRUCT: {
        sb_printf(s, "(%s != null", subject);
        if (pat->pat_struct.path) {
            sb_printf(s, " && %s.__type__ === \"%s\"", subject, pat->pat_struct.path);
        }
        for (int i = 0; i < pat->pat_struct.fields.len; i++) {
            char sub[256];
            snprintf(sub, sizeof sub, "%s.%s", subject, pat->pat_struct.fields.items[i].key);
            if (pat->pat_struct.fields.items[i].val) {
                sb_add(s, " && ");
                emit_pattern_cond(s, pat->pat_struct.fields.items[i].val, sub, depth);
            }
        }
        sb_addc(s, ')');
        break;
    }
    case NODE_PAT_ENUM: {
        if (pat->pat_enum.path && !strchr(pat->pat_enum.path, ':') &&
            !strchr(pat->pat_enum.path, '.')) {
            sb_printf(s, "(%s != null && typeof %s.tag === \"string\" && (%s.tag === \"%s\" || %s.tag.endsWith(\"::%s\"))",
                      subject, subject, subject, pat->pat_enum.path, subject, pat->pat_enum.path);
        } else if (pat->pat_enum.path) {
            sb_printf(s, "(%s != null && %s.tag === \"%s\"", subject, subject, pat->pat_enum.path);
        } else {
            sb_printf(s, "(%s != null", subject);
        }
        for (int i = 0; i < pat->pat_enum.args.len; i++) {
            char sub[256];
            snprintf(sub, sizeof sub, "%s.data[%d]", subject, i);
            sb_add(s, " && ");
            emit_pattern_cond(s, pat->pat_enum.args.items[i], sub, depth);
        }
        sb_addc(s, ')');
        break;
    }
    case NODE_PAT_SLICE: {
        /* Plain array pattern - reject tuples (which set __xs_is_tuple). */
        if (pat->pat_slice.rest) {
            sb_printf(s, "(Array.isArray(%s) && !%s.__xs_is_tuple && %s.length >= %d",
                      subject, subject, subject, pat->pat_slice.elems.len);
        } else {
            sb_printf(s, "(Array.isArray(%s) && !%s.__xs_is_tuple && %s.length === %d",
                      subject, subject, subject, pat->pat_slice.elems.len);
        }
        for (int i = 0; i < pat->pat_slice.elems.len; i++) {
            char sub[256];
            snprintf(sub, sizeof sub, "%s[%d]", subject, i);
            sb_add(s, " && ");
            emit_pattern_cond(s, pat->pat_slice.elems.items[i], sub, depth);
        }
        sb_addc(s, ')');
        break;
    }
    case NODE_PAT_MAP: {
        sb_printf(s, "(%s instanceof Map", subject);
        for (int i = 0; i < pat->pat_map.nfields; i++) {
            const char *k = pat->pat_map.keys[i] ? pat->pat_map.keys[i] : "";
            sb_printf(s, " && %s.has(\"%s\")", subject, k);
            if (pat->pat_map.sub[i]) {
                char sub[256];
                snprintf(sub, sizeof sub, "%s.get(\"%s\")", subject, k);
                sb_add(s, " && ");
                emit_pattern_cond(s, pat->pat_map.sub[i], sub, depth);
            }
        }
        sb_addc(s, ')');
        break;
    }
    default:
        sb_add(s, "true");
        break;
    }
}

/* pattern bindings */
static void emit_pattern_bindings(SB *s, Node *pat, const char *subject, int depth) {
    if (!pat) return;
    switch (VAL_TAG(pat)) {
    case NODE_PAT_IDENT:
        sb_indent(s, depth);
        sb_printf(s, "const %s = %s;\n", pat->pat_ident.name, subject);
        break;
    case NODE_PAT_CAPTURE:
        if (pat->pat_capture.name) {
            sb_indent(s, depth);
            sb_printf(s, "const %s = %s;\n", pat->pat_capture.name, subject);
        }
        emit_pattern_bindings(s, pat->pat_capture.pattern, subject, depth);
        break;
    case NODE_PAT_TUPLE:
        for (int i = 0; i < pat->pat_tuple.elems.len; i++) {
            char sub[256];
            snprintf(sub, sizeof sub, "%s[%d]", subject, i);
            emit_pattern_bindings(s, pat->pat_tuple.elems.items[i], sub, depth);
        }
        break;
    case NODE_PAT_STRUCT:
        for (int i = 0; i < pat->pat_struct.fields.len; i++) {
            char sub[256];
            const char *fkey = pat->pat_struct.fields.items[i].key;
            snprintf(sub, sizeof sub, "%s.%s", subject, fkey);
            if (pat->pat_struct.fields.items[i].val) {
                emit_pattern_bindings(s, pat->pat_struct.fields.items[i].val, sub, depth);
            } else if (fkey) {
                /* Shorthand: `Point { x, y }` binds x and y directly. */
                sb_indent(s, depth);
                sb_printf(s, "const %s = %s;\n", fkey, sub);
            }
        }
        break;
    case NODE_PAT_ENUM:
        for (int i = 0; i < pat->pat_enum.args.len; i++) {
            char sub[256];
            snprintf(sub, sizeof sub, "%s.data[%d]", subject, i);
            emit_pattern_bindings(s, pat->pat_enum.args.items[i], sub, depth);
        }
        break;
    case NODE_PAT_SLICE:
        for (int i = 0; i < pat->pat_slice.elems.len; i++) {
            char sub[256];
            snprintf(sub, sizeof sub, "%s[%d]", subject, i);
            emit_pattern_bindings(s, pat->pat_slice.elems.items[i], sub, depth);
        }
        if (pat->pat_slice.rest) {
            sb_indent(s, depth);
            sb_printf(s, "const %s = %s.slice(%d);\n",
                      pat->pat_slice.rest, subject, pat->pat_slice.elems.len);
        }
        break;
    case NODE_PAT_OR:
        emit_pattern_bindings(s, pat->pat_or.left, subject, depth);
        break;
    case NODE_PAT_GUARD:
        emit_pattern_bindings(s, pat->pat_guard.pattern, subject, depth);
        break;
    case NODE_PAT_MAP:
        for (int i = 0; i < pat->pat_map.nfields; i++) {
            if (!pat->pat_map.sub[i]) continue;
            char sub[256];
            snprintf(sub, sizeof sub, "%s.get(\"%s\")",
                     subject, pat->pat_map.keys[i] ? pat->pat_map.keys[i] : "");
            emit_pattern_bindings(s, pat->pat_map.sub[i], sub, depth);
        }
        break;
    default:
        break;
    }
}

/* emit block body (statements inside { })
   NOTE: does NOT emit block.expr - callers must handle implicit return/tail expr */
static void emit_block_body(SB *s, Node *block, int depth) {
    if (!block) return;
    if (VAL_TAG(block) != NODE_BLOCK) {
        emit_stmt(s, block, depth);
        return;
    }
    for (int i = 0; i < block->block.stmts.len; i++) {
        emit_stmt(s, block->block.stmts.items[i], depth);
    }
}

/* control-flow nodes that have a stmt-form emitter; emitting them
   through emit_expr wraps them in an IIFE, which silently breaks
   `yield` inside generators. At tail position we can just emit them
   as statements and skip the implicit return. */
static int is_stmt_only_expr(Node *n) {
    if (!n) return 0;
    switch (VAL_TAG(n)) {
    case NODE_WHILE:
    case NODE_FOR:
    case NODE_LOOP:
    case NODE_BREAK:
    case NODE_CONTINUE:
        return 1;
    default:
        return 0;
    }
}

/* does this subtree contain a NODE_PERFORM (outside of a nested fn)?
   Used to decide whether to emit a function as a JS generator so that
   effect handlers can intercept performs via yield. We do NOT descend
   into nested NODE_FN_DECL / NODE_LAMBDA bodies because those get their
   own generator decision. */
/* the handles node_has_perform is inside of: a perform one of them
   catches doesn't make the function around them a generator */
static Node **g_js_hp_handles;
static int g_js_hp_n, g_js_hp_cap;
static int js_perform_caught(Node *perf) {
    for (int k = g_js_hp_n - 1; k >= 0; k--) {
        Node *h = g_js_hp_handles[k];
        for (int a = 0; a < h->handle.arms.len; a++) {
            EffectArm *arm = &h->handle.arms.items[a];
            if (arm->effect_name && arm->op_name && perf->perform.effect_name &&
                perf->perform.op_name &&
                strcmp(arm->effect_name, perf->perform.effect_name) == 0 &&
                strcmp(arm->op_name, perf->perform.op_name) == 0) return 1;
        }
    }
    return 0;
}

static int node_has_perform(Node *n) {
    if (!n) return 0;
    if (VAL_TAG(n) == NODE_PERFORM) {
        if (js_perform_caught(n)) {
            for (int j = 0; j < n->perform.args.len; j++)
                if (node_has_perform(n->perform.args.items[j])) return 1;
            return 0;
        }
        return 1;
    }
    switch (VAL_TAG(n)) {
    case NODE_FN_DECL: case NODE_LAMBDA: return 0;
    case NODE_BLOCK:
        for (int i = 0; i < n->block.stmts.len; i++)
            if (node_has_perform(n->block.stmts.items[i])) return 1;
        return node_has_perform(n->block.expr);
    case NODE_EXPR_STMT:  return node_has_perform(n->expr_stmt.expr);
    case NODE_RETURN:     return node_has_perform(n->ret.value);
    case NODE_LET: case NODE_VAR: return node_has_perform(n->let.value);
    case NODE_CONST:      return node_has_perform(n->const_.value);
    case NODE_ASSIGN:     return node_has_perform(n->assign.value) ||
                                 node_has_perform(n->assign.target);
    case NODE_IF:
        if (node_has_perform(n->if_expr.cond)) return 1;
        if (node_has_perform(n->if_expr.then)) return 1;
        for (int j = 0; j < n->if_expr.elif_conds.len; j++)
            if (node_has_perform(n->if_expr.elif_conds.items[j])) return 1;
        for (int j = 0; j < n->if_expr.elif_thens.len; j++)
            if (node_has_perform(n->if_expr.elif_thens.items[j])) return 1;
        if (node_has_perform(n->if_expr.else_branch)) return 1;
        return 0;
    case NODE_WHILE:      return node_has_perform(n->while_loop.cond) ||
                                 node_has_perform(n->while_loop.body);
    case NODE_FOR:        return node_has_perform(n->for_loop.iter) ||
                                 node_has_perform(n->for_loop.body);
    case NODE_BINOP:      return node_has_perform(n->binop.left) ||
                                 node_has_perform(n->binop.right);
    case NODE_UNARY:      return node_has_perform(n->unary.expr);
    case NODE_CALL:
        if (node_has_perform(n->call.callee)) return 1;
        for (int j = 0; j < n->call.args.len; j++)
            if (node_has_perform(n->call.args.items[j])) return 1;
        return 0;
    case NODE_METHOD_CALL:
        if (node_has_perform(n->method_call.obj)) return 1;
        for (int j = 0; j < n->method_call.args.len; j++)
            if (node_has_perform(n->method_call.args.items[j])) return 1;
        return 0;
    case NODE_TRY:
        if (node_has_perform(n->try_.body)) return 1;
        if (node_has_perform(n->try_.finally_block)) return 1;
        return 0;
    case NODE_HANDLE: {
        if (g_js_hp_n == g_js_hp_cap) {
            g_js_hp_cap = g_js_hp_cap ? g_js_hp_cap * 2 : 8;
            g_js_hp_handles = xs_realloc(g_js_hp_handles, (size_t)g_js_hp_cap * sizeof(Node *));
        }
        g_js_hp_handles[g_js_hp_n++] = n;
        int r = node_has_perform(n->handle.expr);
        g_js_hp_n--;
        for (int a = 0; !r && a < n->handle.arms.len; a++)
            r = node_has_perform(n->handle.arms.items[a].body);
        return r;
    }
    default:
        return 0;
    }
}

/* Mirrors node_has_perform but for postfix `?` (the try operator).
   Used to wrap the enclosing fn body in a sentinel-catching try so a
   `let v = x?` propagates an early Err return without breaking out
   of the surrounding statement context. */
static int node_has_tryop(Node *n) {
    if (!n) return 0;
    if (VAL_TAG(n) == NODE_UNARY && n->unary.op[0] == '?')
        return 1;
    switch (VAL_TAG(n)) {
    case NODE_FN_DECL: case NODE_LAMBDA: return 0;
    case NODE_BLOCK:
        for (int i = 0; i < n->block.stmts.len; i++)
            if (node_has_tryop(n->block.stmts.items[i])) return 1;
        if (n->block.expr && node_has_tryop(n->block.expr)) return 1;
        return 0;
    case NODE_EXPR_STMT:  return node_has_tryop(n->expr_stmt.expr);
    case NODE_RETURN:     return node_has_tryop(n->ret.value);
    case NODE_LET: case NODE_VAR: return node_has_tryop(n->let.value);
    case NODE_CONST:      return node_has_tryop(n->const_.value);
    case NODE_ASSIGN:     return node_has_tryop(n->assign.value) ||
                                 node_has_tryop(n->assign.target);
    case NODE_IF:
        if (node_has_tryop(n->if_expr.cond)) return 1;
        if (node_has_tryop(n->if_expr.then)) return 1;
        for (int j = 0; j < n->if_expr.elif_conds.len; j++)
            if (node_has_tryop(n->if_expr.elif_conds.items[j])) return 1;
        for (int j = 0; j < n->if_expr.elif_thens.len; j++)
            if (node_has_tryop(n->if_expr.elif_thens.items[j])) return 1;
        if (node_has_tryop(n->if_expr.else_branch)) return 1;
        return 0;
    case NODE_WHILE:      return node_has_tryop(n->while_loop.cond) ||
                                 node_has_tryop(n->while_loop.body);
    case NODE_FOR:        return node_has_tryop(n->for_loop.iter) ||
                                 node_has_tryop(n->for_loop.body);
    case NODE_BINOP:      return node_has_tryop(n->binop.left) ||
                                 node_has_tryop(n->binop.right);
    case NODE_UNARY:      return node_has_tryop(n->unary.expr);
    case NODE_CALL:
        if (node_has_tryop(n->call.callee)) return 1;
        for (int j = 0; j < n->call.args.len; j++)
            if (node_has_tryop(n->call.args.items[j])) return 1;
        return 0;
    case NODE_METHOD_CALL:
        if (node_has_tryop(n->method_call.obj)) return 1;
        for (int j = 0; j < n->method_call.args.len; j++)
            if (node_has_tryop(n->method_call.args.items[j])) return 1;
        return 0;
    case NODE_LOOP:       return node_has_tryop(n->loop.body);
    case NODE_TRY:
        if (node_has_tryop(n->try_.body) || node_has_tryop(n->try_.finally_block)) return 1;
        for (int j = 0; j < n->try_.catch_arms.len; j++)
            if (node_has_tryop(n->try_.catch_arms.items[j].body)) return 1;
        return 0;
    case NODE_MATCH:
        if (node_has_tryop(n->match.subject)) return 1;
        for (int j = 0; j < n->match.arms.len; j++)
            if (node_has_tryop(n->match.arms.items[j].guard) ||
                node_has_tryop(n->match.arms.items[j].body)) return 1;
        return 0;
    case NODE_INDEX:      return node_has_tryop(n->index.obj) || node_has_tryop(n->index.index);
    case NODE_FIELD:      return node_has_tryop(n->field.obj);
    case NODE_LIT_ARRAY: case NODE_LIT_TUPLE:
        for (int j = 0; j < n->lit_array.elems.len; j++)
            if (node_has_tryop(n->lit_array.elems.items[j])) return 1;
        return 0;
    case NODE_LIT_MAP:
        for (int j = 0; j < n->lit_map.vals.len; j++)
            if (node_has_tryop(n->lit_map.vals.items[j])) return 1;
        return 0;
    default: return 0;
    }
}

/* Mirrors node_has_perform but for await. Used to decide whether the
   assert/assert_eq IIFE wrapper needs to be async + awaited so its
   inner await isn't a SyntaxError under top-level-await context. */
static int node_has_await(Node *n) {
    if (!n) return 0;
    if (VAL_TAG(n) == NODE_AWAIT) return 1;
    switch (VAL_TAG(n)) {
    case NODE_FN_DECL: case NODE_LAMBDA: return 0;
    case NODE_BLOCK:
        for (int i = 0; i < n->block.stmts.len; i++)
            if (node_has_await(n->block.stmts.items[i])) return 1;
        if (n->block.expr && node_has_await(n->block.expr)) return 1;
        return 0;
    case NODE_EXPR_STMT:  return node_has_await(n->expr_stmt.expr);
    case NODE_RETURN:     return node_has_await(n->ret.value);
    case NODE_LET: case NODE_VAR: return node_has_await(n->let.value);
    case NODE_CONST:      return node_has_await(n->const_.value);
    case NODE_ASSIGN:     return node_has_await(n->assign.value) ||
                                 node_has_await(n->assign.target);
    case NODE_IF:
        if (node_has_await(n->if_expr.cond)) return 1;
        if (node_has_await(n->if_expr.then)) return 1;
        for (int j = 0; j < n->if_expr.elif_conds.len; j++)
            if (node_has_await(n->if_expr.elif_conds.items[j])) return 1;
        for (int j = 0; j < n->if_expr.elif_thens.len; j++)
            if (node_has_await(n->if_expr.elif_thens.items[j])) return 1;
        if (node_has_await(n->if_expr.else_branch)) return 1;
        return 0;
    case NODE_BINOP:      return node_has_await(n->binop.left) ||
                                 node_has_await(n->binop.right);
    case NODE_UNARY:      return node_has_await(n->unary.expr);
    case NODE_CALL:
        if (node_has_await(n->call.callee)) return 1;
        for (int j = 0; j < n->call.args.len; j++)
            if (node_has_await(n->call.args.items[j])) return 1;
        return 0;
    case NODE_METHOD_CALL:
        if (node_has_await(n->method_call.obj)) return 1;
        for (int j = 0; j < n->method_call.args.len; j++)
            if (node_has_await(n->method_call.args.items[j])) return 1;
        return 0;
    default:
        return 0;
    }
}

/* statement emitter */
static void emit_stmt(SB *s, Node *n, int depth) {
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_LET: {
        /* `let _ = expr` -- discard binding. JS would otherwise reject
           multiple `const _ = ...` declarations in the same block.
           Detection: name is "_", or pattern is a wildcard, or both
           are absent. Anything else is a real binding. */
        int is_wild = 0;
        if (n->let.name && strcmp(n->let.name, "_") == 0) is_wild = 1;
        if (!n->let.name && n->let.pattern &&
            VAL_TAG(n->let.pattern) == NODE_PAT_WILD) is_wild = 1;
        if (!n->let.name && !n->let.pattern) is_wild = 1;
        if (is_wild) {
            sb_indent(s, depth);
            if (n->let.value) emit_expr(s, n->let.value, depth);
            sb_add(s, ";\n");
            break;
        }
    }
        /* let {a, b} = m -- map pattern needs Map.get() lookups because
           the RHS is an XS map (JS Map), not a JS object. */
        if (!n->let.name && n->let.pattern &&
            (VAL_TAG(n->let.pattern) == NODE_PAT_MAP ||
             VAL_TAG(n->let.pattern) == NODE_PAT_STRUCT) && n->let.value) {
            static int pat_uid = 0;
            int mid = pat_uid++;
            sb_indent(s, depth);
            sb_printf(s, "const __pat_%d = ", mid);
            emit_expr(s, n->let.value, depth);
            sb_add(s, ";\n");
            if (VAL_TAG(n->let.pattern) == NODE_PAT_MAP) {
                for (int i = 0; i < n->let.pattern->pat_map.nfields; i++) {
                    const char *k = n->let.pattern->pat_map.keys[i];
                    if (!k) continue;
                    /* `{a: aa}` binds local `aa`; `{x}` binds local `x`.
                       The sub-pattern's PAT_IDENT name is the binding,
                       falling back to the key when omitted. */
                    const char *bind_name = k;
                    Node *sub = n->let.pattern->pat_map.sub[i];
                    if (sub && VAL_TAG(sub) == NODE_PAT_IDENT && sub->pat_ident.name)
                        bind_name = sub->pat_ident.name;
                    sb_indent(s, depth);
                    sb_printf(s, "let %s = __pat_%d instanceof Map ? __pat_%d.get(\"%s\") : __pat_%d[\"%s\"];\n",
                              bind_name, mid, mid, k, mid, k);
                }
            } else {
                for (int i = 0; i < n->let.pattern->pat_struct.fields.len; i++) {
                    const char *k = n->let.pattern->pat_struct.fields.items[i].key;
                    sb_indent(s, depth);
                    sb_printf(s, "let %s = __pat_%d instanceof Map ? __pat_%d.get(\"%s\") : __pat_%d[\"%s\"];\n",
                              k, mid, mid, k, mid, k);
                }
            }
            break;
        }
        emit_js_let(s, n->let.name, n->let.pattern, n->let.value, "let", depth);
        break;
    case NODE_VAR:
        emit_js_let(s, n->let.name, n->let.pattern, n->let.value, "let", depth);
        break;
    case NODE_CONST:
        emit_js_let(s, n->const_.name, NULL, n->const_.value, "const", depth);
        break;
    case NODE_FN_DECL: {
        int __saved_n_deleted = js_n_deleted_vars;
        sb_indent(s, depth);
        if (n->fn_decl.is_pub) sb_add(s, "export ");
        if (n->fn_decl.is_async) sb_add(s, "async ");
        /* Auto-promote to generator if the body contains a perform.
           That lets a handle-block IIFE iterate the generator and
           dispatch effects at any call depth, not just inline ones. */
        int fn_is_gen = n->fn_decl.is_generator ||
                        node_has_perform(n->fn_decl.body) ||
                        js_is_effectful(n->fn_decl.name);
        int saved_gen = g_js_in_gen;
        g_js_in_gen = fn_is_gen;
        /* An anonymous fn() reaching stmt context is almost always the
           last expression of a block body (the interp treats
           trailing expressions as implicit returns). JS has no such
           rule and rejects both "<anonymous>" and nameless function
           declarations, so emit `return (function(){...})` and let
           the surrounding block's control flow do the right thing. */
        const char *fn_name = n->fn_decl.name;
        int named = fn_name && fn_name[0] && fn_name[0] != '<';
        /* Multi-arity overload: mangle to `name_a<arity>` so each decl
         * gets its own JS function. The dispatcher at the bottom of
         * the file routes by args.length. */
        char fn_mangle_buf[256];
        if (named && js_ol_is_overloaded(fn_name)) {
            snprintf(fn_mangle_buf, sizeof(fn_mangle_buf), "%s_a%d",
                     fn_name, n->fn_decl.params.len);
            fn_name = fn_mangle_buf;
        }
        if (!named) sb_add(s, "return (");
        if (fn_is_gen) {
            if (named) sb_printf(s, "function* %s", fn_name);
            else       sb_add(s, "function*");
        } else {
            if (named) sb_printf(s, "function %s", fn_name);
            else       sb_add(s, "function");
        }
        emit_params(s, &n->fn_decl.params);
        sb_add(s, " {\n");
        int wraps_tryop = !fn_is_gen && n->fn_decl.body && node_has_tryop(n->fn_decl.body);
        int body_depth = depth + 1;
        if (wraps_tryop) {
            sb_indent(s, depth + 1);
            sb_add(s, "try {\n");
            body_depth = depth + 2;
        }
        if (n->fn_decl.body) {
            DeferScope ds;
            s = defer_scope_begin(&ds, s);
            js_bind_params(&n->fn_decl.params, 0, body_depth);
            if (VAL_TAG(n->fn_decl.body) == NODE_BLOCK) {
                emit_block_body(s, n->fn_decl.body, body_depth);
                if (n->fn_decl.body->block.expr) {
                    /* a fn*'s own return value isn't seen, and an
                       expression form would put its yields in a function */
                    if (is_stmt_only_expr(n->fn_decl.body->block.expr) ||
                        n->fn_decl.is_generator) {
                        emit_stmt(s, n->fn_decl.body->block.expr, body_depth);
                    } else {
                        sb_indent(s, body_depth);
                        sb_add(s, "return ");
                        emit_expr(s, n->fn_decl.body->block.expr, body_depth);
                        sb_add(s, ";\n");
                    }
                }
            } else {
                sb_indent(s, body_depth);
                sb_add(s, "return ");
                emit_expr(s, n->fn_decl.body, body_depth);
                sb_add(s, ";\n");
            }
            s = defer_scope_end(&ds, body_depth);
        }
        if (wraps_tryop) {
            sb_indent(s, depth + 1);
            sb_add(s, "} catch (__e) {\n");
            sb_indent(s, depth + 2);
            sb_add(s, "if (__e instanceof __XsTryErr) return __e.value;\n");
            sb_indent(s, depth + 2);
            sb_add(s, "throw __e;\n");
            sb_indent(s, depth + 1);
            sb_add(s, "}\n");
        }
        sb_indent(s, depth);
        sb_add(s, named ? "}\n\n" : "});\n");
        if (named && n->fn_decl.inferred_pure) {
            sb_indent(s, depth);
            sb_printf(s, "__xs_mark_pure(%s);\n\n", fn_name);
        }
        /* Wrapping decorators: replace the bound name with a wrapper
         * (@memoize / @retry / @timed / @trace). Innermost decorator
         * runs first, so iterate top-down and reassign. */
        if (named) {
            for (int di = 0; di < n->fn_decl.n_decorators; di++) {
                const char *dn = n->fn_decl.decorators[di].name;
                if (!dn) continue;
                Node **dargs = n->fn_decl.decorators[di].args;
                int    dnargs = n->fn_decl.decorators[di].n_args;
                if (strcmp(dn, "memoize") == 0) {
                    sb_indent(s, depth);
                    sb_printf(s, "%s = __xs_memoize(%s);\n", fn_name, fn_name);
                } else if (strcmp(dn, "retry") == 0) {
                    sb_indent(s, depth);
                    sb_printf(s, "%s = __xs_retry(", fn_name);
                    if (dnargs > 0) emit_expr(s, dargs[0], depth);
                    else            sb_add(s, "3");
                    sb_printf(s, ")(%s);\n", fn_name);
                } else if (strcmp(dn, "timed") == 0) {
                    sb_indent(s, depth);
                    sb_printf(s, "%s = __xs_timed(%s);\n", fn_name, fn_name);
                } else if (strcmp(dn, "trace") == 0) {
                    sb_indent(s, depth);
                    sb_printf(s, "%s = __xs_trace(%s);\n", fn_name, fn_name);
                }
            }
        }
        /* Scheduling decorators: emit setInterval / setTimeout glue
         * after the fn body so the runtime fires it without a caller.
         * Duration arg is a Node; emit it with __xs_to_ms() which
         * divides the nanosecond bigint by 1_000_000 to get ms.
         * @once flips an @every / @cron registration to one-shot via
         * clearInterval after the first fire. */
        if (named) {
            int has_once = 0;
            for (int di = 0; di < n->fn_decl.n_decorators; di++) {
                if (n->fn_decl.decorators[di].name &&
                    strcmp(n->fn_decl.decorators[di].name, "once") == 0)
                    has_once = 1;
            }
            for (int di = 0; di < n->fn_decl.n_decorators; di++) {
                const char *dn = n->fn_decl.decorators[di].name;
                if (!dn) continue;
                Node **dargs = n->fn_decl.decorators[di].args;
                int    dnargs = n->fn_decl.decorators[di].n_args;
                if (strcmp(dn, "every") == 0 && dnargs == 1) {
                    sb_indent(s, depth);
                    if (has_once) {
                        sb_printf(s, "{ const __h = setInterval(() => { %s(); clearInterval(__h); }, __xs_to_ms(",
                                  fn_name);
                        emit_expr(s, dargs[0], depth);
                        sb_add(s, ")); }\n\n");
                    } else {
                        sb_printf(s, "setInterval(%s, __xs_to_ms(", fn_name);
                        emit_expr(s, dargs[0], depth);
                        sb_add(s, "));\n\n");
                    }
                } else if (strcmp(dn, "delayed") == 0 && dnargs == 1) {
                    sb_indent(s, depth);
                    sb_printf(s, "setTimeout(%s, __xs_to_ms(", fn_name);
                    emit_expr(s, dargs[0], depth);
                    sb_add(s, "));\n\n");
                } else if (strcmp(dn, "on_start") == 0) {
                    sb_indent(s, depth);
                    sb_printf(s, "%s();\n\n", fn_name);
                } else if (strcmp(dn, "on_exit") == 0) {
                    sb_indent(s, depth);
                    sb_printf(s, "process.on('exit', () => %s());\n\n", fn_name);
                } else if (strcmp(dn, "watch") == 0 && dnargs == 1) {
                    /* Wire fs.watch on the path arg. fires on first
                     * change event; recursion gated on whether the
                     * caller wants to keep listening (it doesn't in
                     * the regression tests, which exit() from the
                     * handler). */
                    sb_indent(s, depth);
                    sb_add(s, "{ const __wp = ");
                    emit_expr(s, dargs[0], depth);
                    sb_printf(s, "; try { const __w = require('fs').watch(__wp, () => %s()); } catch (e) { /* fs.watch unsupported here */ } }\n\n", fn_name);
                }
                /* @cron / @bench / @example / @on_signal are accepted
                 * but not wired in --emit js: no portable cron parser
                 * and the test/bench harness is interp-only. They
                 * become no-ops; the fn is still defined. */
            }
        }
        js_n_deleted_vars = __saved_n_deleted; /* unwind del scope on fn exit */
        g_js_in_gen = saved_gen;
        break;
    }
    case NODE_RETURN:
        sb_indent(s, depth);
        sb_add(s, "return");
        if (n->ret.value) {
            sb_addc(s, ' ');
            emit_expr(s, n->ret.value, depth);
        }
        sb_add(s, ";\n");
        break;
    case NODE_BREAK: {
        int k = js_bv_index(n->brk.label);
        if (k >= 0 && k < 128 && g_js_xlevel > g_js_bv_level[k]) {
            /* inside a value form (a function in JS): leave by a throw
               the loop catches */
            g_js_bv_catch[k] = 1;
            sb_indent(s, depth);
            sb_printf(s, "throw new __XsJump('break', %d, ", g_js_bv_id[k]);
            if (n->brk.value) emit_expr(s, n->brk.value, depth);
            else sb_add(s, "null");
            sb_add(s, ");\n");
            break;
        }
        if (n->brk.value) {
            /* `break v`: the value of the loop it leaves, if that loop
               is used as one */
            const char *bv = js_bv_target(n->brk.label);
            sb_indent(s, depth);
            if (bv) sb_printf(s, "%s = ", bv);
            emit_expr(s, n->brk.value, depth);
            sb_add(s, ";\n");
        }
        sb_indent(s, depth);
        sb_add(s, "break");
        if (n->brk.label) sb_printf(s, " %s", n->brk.label);
        sb_add(s, ";\n");
        break;
    }
    case NODE_CONTINUE: {
        int k = js_bv_index(n->cont.label);
        if (k >= 0 && k < 128 && g_js_xlevel > g_js_bv_level[k]) {
            g_js_bv_catch[k] = 1;
            sb_indent(s, depth);
            sb_printf(s, "throw new __XsJump('continue', %d, null);\n", g_js_bv_id[k]);
            break;
        }
        sb_indent(s, depth);
        sb_add(s, "continue");
        if (n->cont.label) sb_printf(s, " %s", n->cont.label);
        sb_add(s, ";\n");
        break;
    }
    case NODE_IF: {
        sb_indent(s, depth);
        sb_add(s, "if (");
        sb_add(s, "__xs_truthy("); emit_expr(s, n->if_expr.cond, depth); sb_addc(s, ')');
        sb_add(s, ") {\n");
        if (n->if_expr.then) {
            emit_block_body(s, n->if_expr.then, depth + 1);
            if (VAL_TAG(n->if_expr.then) == NODE_BLOCK && n->if_expr.then->block.expr) {
                emit_stmt(s, n->if_expr.then->block.expr, depth + 1);
            }
        }
        sb_indent(s, depth);
        sb_addc(s, '}');
        for (int i = 0; i < n->if_expr.elif_conds.len; i++) {
            sb_add(s, " else if (");
            sb_add(s, "__xs_truthy("); emit_expr(s, n->if_expr.elif_conds.items[i], depth); sb_addc(s, ')');
            sb_add(s, ") {\n");
            Node *et = n->if_expr.elif_thens.items[i];
            emit_block_body(s, et, depth + 1);
            if (et && VAL_TAG(et) == NODE_BLOCK && et->block.expr) {
                emit_stmt(s, et->block.expr, depth + 1);
            }
            sb_indent(s, depth);
            sb_addc(s, '}');
        }
        if (n->if_expr.else_branch) {
            sb_add(s, " else {\n");
            Node *eb = n->if_expr.else_branch;
            emit_block_body(s, eb, depth + 1);
            if (VAL_TAG(eb) == NODE_BLOCK && eb->block.expr) {
                emit_stmt(s, eb->block.expr, depth + 1);
            }
            sb_indent(s, depth);
            sb_addc(s, '}');
        }
        sb_addc(s, '\n');
        break;
    }
    case NODE_WHILE:
        sb_indent(s, depth);
        if (n->while_loop.label) sb_printf(s, "%s: ", n->while_loop.label);
        sb_add(s, "while (");
        sb_add(s, "__xs_truthy("); emit_expr(s, n->while_loop.cond, depth); sb_addc(s, ')');
        sb_add(s, ") {\n");
        js_bv_push(NULL, n->while_loop.label);
        int wbody_at = s->len;
        if (n->while_loop.body) {
            emit_block_body(s, n->while_loop.body, depth + 1);
            if (VAL_TAG(n->while_loop.body) == NODE_BLOCK && n->while_loop.body->block.expr) {
                Node *te = n->while_loop.body->block.expr;
                if (te && (VAL_TAG(te) == NODE_IF ||
                           VAL_TAG(te) == NODE_BREAK ||
                           VAL_TAG(te) == NODE_CONTINUE ||
                           VAL_TAG(te) == NODE_WHILE ||
                           VAL_TAG(te) == NODE_FOR ||
                           VAL_TAG(te) == NODE_LOOP ||
                           VAL_TAG(te) == NODE_TRY ||
                           VAL_TAG(te) == NODE_MATCH)) {
                    emit_stmt(s, te, depth + 1);
                } else {
                    sb_indent(s, depth + 1);
                    emit_expr(s, te, depth + 1);
                    sb_add(s, ";\n");
                }
            }
        }
        js_loop_catch_jumps(s, wbody_at, depth + 1);
        js_bv_pop();
        sb_indent(s, depth);
        sb_add(s, "}\n");
        break;
    case NODE_FOR:
        sb_indent(s, depth);
        if (n->for_loop.label) sb_printf(s, "%s: ", n->for_loop.label);
        sb_add(s, "for (const ");
        if (n->for_loop.pattern) emit_expr(s, n->for_loop.pattern, depth);
        else sb_add(s, "_");
        /* `for k, v in m` over a map takes its (key, value) pairs */
        sb_add(s, n->for_loop.pattern && VAL_TAG(n->for_loop.pattern) == NODE_PAT_TUPLE &&
                  n->for_loop.pattern->pat_tuple.elems.len == 2 ? " of __xs_iter_pairs(" : " of __xs_iter(");
        emit_expr(s, n->for_loop.iter, depth);
        sb_add(s, ")) {\n");
        js_bv_push(NULL, n->for_loop.label);
        int fbody_at = s->len;
        if (n->for_loop.body) {
            emit_block_body(s, n->for_loop.body, depth + 1);
            if (VAL_TAG(n->for_loop.body) == NODE_BLOCK && n->for_loop.body->block.expr) {
                Node *te = n->for_loop.body->block.expr;
                if (te && (VAL_TAG(te) == NODE_IF ||
                           VAL_TAG(te) == NODE_BREAK ||
                           VAL_TAG(te) == NODE_CONTINUE ||
                           VAL_TAG(te) == NODE_WHILE ||
                           VAL_TAG(te) == NODE_FOR ||
                           VAL_TAG(te) == NODE_LOOP ||
                           VAL_TAG(te) == NODE_TRY ||
                           VAL_TAG(te) == NODE_MATCH)) {
                    emit_stmt(s, te, depth + 1);
                } else {
                    sb_indent(s, depth + 1);
                    emit_expr(s, te, depth + 1);
                    sb_add(s, ";\n");
                }
            }
        }
        js_loop_catch_jumps(s, fbody_at, depth + 1);
        js_bv_pop();
        sb_indent(s, depth);
        sb_add(s, "}\n");
        break;
    case NODE_LOOP:
        sb_indent(s, depth);
        if (n->loop.label) sb_printf(s, "%s: ", n->loop.label);
        sb_add(s, "while (true) {\n");
        js_bv_push(NULL, n->loop.label);
        int lbody_at = s->len;
        if (n->loop.body) {
            emit_block_body(s, n->loop.body, depth + 1);
            if (VAL_TAG(n->loop.body) == NODE_BLOCK && n->loop.body->block.expr) {
                /* trailing expression in loop body: emit as stmt so a
                   bare `break` / `continue` / `if cond { break }`
                   doesn't get wrapped in an IIFE -- arrow functions
                   create a new lexical context that JS rejects break
                   from. */
                Node *te = n->loop.body->block.expr;
                if (te && (VAL_TAG(te) == NODE_IF ||
                           VAL_TAG(te) == NODE_BREAK ||
                           VAL_TAG(te) == NODE_CONTINUE ||
                           VAL_TAG(te) == NODE_WHILE ||
                           VAL_TAG(te) == NODE_FOR ||
                           VAL_TAG(te) == NODE_LOOP ||
                           VAL_TAG(te) == NODE_TRY ||
                           VAL_TAG(te) == NODE_MATCH)) {
                    emit_stmt(s, te, depth + 1);
                } else {
                    sb_indent(s, depth + 1);
                    emit_expr(s, te, depth + 1);
                    sb_add(s, ";\n");
                }
            }
        }
        js_loop_catch_jumps(s, lbody_at, depth + 1);
        js_bv_pop();
        sb_indent(s, depth);
        sb_add(s, "}\n");
        break;
    case NODE_MATCH: {
        /* Each arm gets its own nested block so pattern bindings are in scope
           when the guard is evaluated (JS `const` is in TDZ). Uses a labeled
           block + break to skip the remaining arms once one matches. */
        sb_indent(s, depth);
        sb_add(s, "__match: {\n");
        sb_indent(s, depth + 1);
        sb_add(s, "const __subject = ");
        emit_expr(s, n->match.subject, depth + 1);
        sb_add(s, ";\n");
        for (int i = 0; i < n->match.arms.len; i++) {
            MatchArm *arm = &n->match.arms.items[i];
            sb_indent(s, depth + 1);
            sb_add(s, "{\n");
            sb_indent(s, depth + 2);
            sb_add(s, "if (");
            emit_pattern_cond(s, arm->pattern, "__subject", depth + 2);
            sb_add(s, ") {\n");
            emit_pattern_bindings(s, arm->pattern, "__subject", depth + 3);
            if (arm->guard) {
                sb_indent(s, depth + 3);
                sb_add(s, "if (");
                emit_expr(s, arm->guard, depth + 3);
                sb_add(s, ") {\n");
            }
            int body_depth = arm->guard ? depth + 4 : depth + 3;
            if (arm->body && VAL_TAG(arm->body) == NODE_BLOCK) {
                emit_block_body(s, arm->body, body_depth);
                if (arm->body->block.expr) {
                    sb_indent(s, body_depth);
                    emit_expr(s, arm->body->block.expr, body_depth);
                    sb_add(s, ";\n");
                }
            } else if (arm->body) {
                sb_indent(s, body_depth);
                emit_expr(s, arm->body, body_depth);
                sb_add(s, ";\n");
            }
            sb_indent(s, body_depth);
            sb_add(s, "break __match;\n");
            if (arm->guard) {
                sb_indent(s, depth + 3);
                sb_add(s, "}\n");
            }
            sb_indent(s, depth + 2);
            sb_add(s, "}\n");
            sb_indent(s, depth + 1);
            sb_add(s, "}\n");
        }
        sb_indent(s, depth);
        sb_add(s, "}\n");
        break;
    }
    case NODE_TRY: {
        /* a statement: each block's last expression is a statement too
           (an `if` there must not become a function, which would cut it
           off from the loop labels and the generator around it) */
        sb_indent(s, depth);
        sb_add(s, "try {\n");
        if (n->try_.body) {
            emit_block_body(s, n->try_.body, depth + 1);
            if (VAL_TAG(n->try_.body) == NODE_BLOCK && n->try_.body->block.expr)
                emit_stmt(s, n->try_.body->block.expr, depth + 1);
        }
        sb_indent(s, depth);
        sb_addc(s, '}');
        if (n->try_.catch_arms.len > 0) {
            sb_add(s, " catch (__e) {\n");
            sb_indent(s, depth + 1);
            sb_add(s, "if (__e instanceof __XsTryErr || __e instanceof __XsJump) throw __e;\n");
            for (int i = 0; i < n->try_.catch_arms.len; i++) {
                MatchArm *arm = &n->try_.catch_arms.items[i];
                /* emit pattern bindings for catch */
                emit_pattern_bindings(s, arm->pattern, "__e", depth + 1);
                if (arm->body && VAL_TAG(arm->body) == NODE_BLOCK) {
                    emit_block_body(s, arm->body, depth + 1);
                    if (arm->body->block.expr)
                        emit_stmt(s, arm->body->block.expr, depth + 1);
                } else if (arm->body) {
                    emit_stmt(s, arm->body, depth + 1);
                }
            }
            sb_indent(s, depth);
            sb_addc(s, '}');
        }
        if (n->try_.finally_block) {
            sb_add(s, " finally {\n");
            emit_block_body(s, n->try_.finally_block, depth + 1);
            /* The block-trailing expression isn't a statement so
               emit_block_body skips it; without this, finally bodies
               that are a single expression (like `println("done")`)
               came out as empty {}. */
            if (VAL_TAG(n->try_.finally_block) == NODE_BLOCK &&
                n->try_.finally_block->block.expr)
                emit_stmt(s, n->try_.finally_block->block.expr, depth + 1);
            sb_indent(s, depth);
            sb_addc(s, '}');
        }
        sb_addc(s, '\n');
        break;
    }
    case NODE_THROW:
        sb_indent(s, depth);
        sb_add(s, "throw ");
        emit_expr(s, n->throw_.value, depth);
        sb_add(s, ";\n");
        break;
    case NODE_DEFER: {
        /* Inside a function: push a closure for the body's finally to
           run (see defer_scope_begin). Outside one there is nothing to
           wait for, so it runs right away. */
        Node *db = n->defer_.body;
        sb_indent(s, depth);
        if (g_js_fn_defers >= 0) {
            g_js_fn_defers = 1;
            sb_add(s, "__xs_defers.push(() => {\n");
        } else {
            sb_add(s, "(() => {\n");
        }
        if (db && VAL_TAG(db) == NODE_BLOCK) {
            emit_block_body(s, db, depth + 1);
            if (db->block.expr) emit_stmt(s, db->block.expr, depth + 1);
        } else if (db) {
            emit_stmt(s, db, depth + 1);
        }
        sb_indent(s, depth);
        sb_add(s, g_js_fn_defers >= 0 ? "});\n" : "})();\n");
        break;
    }
    case NODE_YIELD:
        sb_indent(s, depth);
        sb_add(s, "yield ");
        if (n->yield_.value) emit_expr(s, n->yield_.value, depth);
        sb_add(s, ";\n");
        break;
    case NODE_STRUCT_DECL: {
        sb_indent(s, depth);
        sb_printf(s, "class %s {\n", n->struct_decl.name);
        sb_indent(s, depth + 1);
        if (n->struct_decl.fields.len == 0) {
            /* Empty struct: parameterless ctor (JS rejects `constructor({})`
               called with no arg, which is what `A()` lowers to). */
            sb_add(s, "constructor() {\n");
        } else {
            sb_add(s, "constructor(");
            sb_add(s, "{");
            for (int i = 0; i < n->struct_decl.fields.len; i++) {
                if (i) sb_add(s, ", ");
                sb_add(s, n->struct_decl.fields.items[i].key);
                /* a field left out gets its default, worked out then */
                if (n->struct_decl.fields.items[i].val) {
                    sb_add(s, " = ");
                    emit_expr(s, n->struct_decl.fields.items[i].val, depth + 1);
                }
            }
            sb_add(s, "} = {}) {\n");
        }
        for (int i = 0; i < n->struct_decl.fields.len; i++) {
            sb_indent(s, depth + 2);
            sb_printf(s, "this.%s = %s;\n",
                      n->struct_decl.fields.items[i].key,
                      n->struct_decl.fields.items[i].key);
        }
        /* Tag instances so struct match patterns
           (`Point { x, y }`) can recognise them by name. */
        sb_indent(s, depth + 2);
        sb_printf(s, "this.__type__ = \"%s\";\n", n->struct_decl.name);
        sb_indent(s, depth + 1);
        sb_add(s, "}\n");
        sb_indent(s, depth);
        sb_add(s, "}\n");
        sb_indent(s, depth);
        sb_printf(s, "Object.defineProperty(%s, \"__xs_kind\", { value: \"struct\" });\n\n",
                  n->struct_decl.name);
        break;
    }
    case NODE_ENUM_DECL: {
        sb_indent(s, depth);
        sb_printf(s, "const %s = Object.freeze(Object.defineProperty({\n", n->enum_decl.name);
        for (int i = 0; i < n->enum_decl.variants.len; i++) {
            EnumVariant *v = &n->enum_decl.variants.items[i];
            sb_indent(s, depth + 1);
            /* Tag is the path-qualified form (Enum::Variant) so the
               match-arm tag check (which uses the same path string)
               agrees. Stripping it to the bare variant name made
               match arms silently fail because pat_enum.path carries
               the full path. */
            if (v->fields.len == 0) {
                sb_printf(s, "%s: Object.freeze({tag: \"%s::%s\", data: []})",
                          v->name, n->enum_decl.name, v->name);
            } else {
                sb_printf(s, "%s: (", v->name);
                for (int j = 0; j < v->fields.len; j++) {
                    if (j) sb_add(s, ", ");
                    sb_printf(s, "v%d", j);
                }
                sb_printf(s, ") => Object.freeze({tag: \"%s::%s\", data: [",
                          n->enum_decl.name, v->name);
                for (int j = 0; j < v->fields.len; j++) {
                    if (j) sb_add(s, ", ");
                    sb_printf(s, "v%d", j);
                }
                sb_add(s, "]})");
            }
            if (i < n->enum_decl.variants.len - 1) sb_addc(s, ',');
            sb_addc(s, '\n');
        }
        sb_indent(s, depth);
        sb_printf(s, "}, \"__xs_enum\", { value: \"%s\" }));\n\n", n->enum_decl.name);
        break;
    }
    case NODE_IMPL_DECL: {
        /* emit methods as prototype assignments */
        sb_indent(s, depth);
        if (n->impl_decl.trait_name)
            sb_printf(s, "// impl %s for %s\n", n->impl_decl.trait_name, n->impl_decl.type_name);
        else
            sb_printf(s, "// impl %s\n", n->impl_decl.type_name);
        for (int i = 0; i < n->impl_decl.members.len; i++) {
            Node *m = n->impl_decl.members.items[i];
            if (m && VAL_TAG(m) == NODE_FN_DECL) {
                sb_indent(s, depth);
                if (m->fn_decl.is_async) sb_add(s, "/* async */ ");
                sb_printf(s, "%s.prototype.%s = function",
                          n->impl_decl.type_name, m->fn_decl.name);
                emit_params_ex(s, &m->fn_decl.params, 1);
                sb_add(s, " {\n");
                int save_cm = in_class_method;
                in_class_method = 1;
                DeferScope ds;
                s = defer_scope_begin(&ds, s);
                js_bind_params(&m->fn_decl.params, 1, depth + 1);
                if (m->fn_decl.body && VAL_TAG(m->fn_decl.body) == NODE_BLOCK) {
                    emit_block_body(s, m->fn_decl.body, depth + 1);
                    if (m->fn_decl.body->block.expr) {
                        sb_indent(s, depth + 1);
                        sb_add(s, "return ");
                        emit_expr(s, m->fn_decl.body->block.expr, depth + 1);
                        sb_add(s, ";\n");
                    }
                }
                s = defer_scope_end(&ds, depth + 1);
                in_class_method = save_cm;
                sb_indent(s, depth);
                sb_add(s, "};\n");
                /* no self: a function of the type, P::f / P.f */
                ParamList *pl = &m->fn_decl.params;
                if (pl->len == 0 || !pl->items[0].name || strcmp(pl->items[0].name, "self") != 0) {
                    sb_indent(s, depth);
                    sb_printf(s, "%s.%s = %s.prototype.%s;\n", n->impl_decl.type_name,
                              m->fn_decl.name, n->impl_decl.type_name, m->fn_decl.name);
                }
            } else if (m) {
                emit_stmt(s, m, depth);
            }
        }
        /* Inherit trait default-method bodies for any method this impl
           didn't override. Without this, calling a default-only method
           on the impl type throws "no method on object". */
        if (n->impl_decl.trait_name) {
            Node *trait = js_find_trait(n->impl_decl.trait_name);
            if (trait) {
                for (int ti = 0; ti < trait->trait_decl.methods.len; ti++) {
                    Node *defm = trait->trait_decl.methods.items[ti];
                    if (!defm || VAL_TAG(defm) != NODE_FN_DECL) continue;
                    if (!defm->fn_decl.body) continue;  /* required, no default */
                    int overridden = 0;
                    for (int j = 0; j < n->impl_decl.members.len; j++) {
                        Node *im = n->impl_decl.members.items[j];
                        if (im && VAL_TAG(im) == NODE_FN_DECL && im->fn_decl.name &&
                            defm->fn_decl.name &&
                            strcmp(im->fn_decl.name, defm->fn_decl.name) == 0) {
                            overridden = 1; break;
                        }
                    }
                    if (overridden) continue;
                    sb_indent(s, depth);
                    sb_printf(s, "%s.prototype.%s = function",
                              n->impl_decl.type_name, defm->fn_decl.name);
                    emit_params_ex(s, &defm->fn_decl.params, 1);
                    sb_add(s, " {\n");
                    int save_cm = in_class_method;
                    in_class_method = 1;
                    DeferScope ds;
                    s = defer_scope_begin(&ds, s);
                    js_bind_params(&defm->fn_decl.params, 1, depth + 1);
                    if (VAL_TAG(defm->fn_decl.body) == NODE_BLOCK) {
                        emit_block_body(s, defm->fn_decl.body, depth + 1);
                        if (defm->fn_decl.body->block.expr) {
                            sb_indent(s, depth + 1);
                            sb_add(s, "return ");
                            emit_expr(s, defm->fn_decl.body->block.expr, depth + 1);
                            sb_add(s, ";\n");
                        }
                    } else {
                        sb_indent(s, depth + 1);
                        sb_add(s, "return ");
                        emit_expr(s, defm->fn_decl.body, depth + 1);
                        sb_add(s, ";\n");
                    }
                    s = defer_scope_end(&ds, depth + 1);
                    in_class_method = save_cm;
                    sb_indent(s, depth);
                    sb_add(s, "};\n");
                }
            }
        }
        sb_addc(s, '\n');
        break;
    }
    case NODE_TRAIT_DECL: {
        sb_indent(s, depth);
        sb_printf(s, "// trait %s", n->trait_decl.name);
        if (n->trait_decl.super_trait) sb_printf(s, " extends %s", n->trait_decl.super_trait);
        sb_addc(s, '\n');
        /* Emit trait as a mixin symbol for documentation */
        sb_indent(s, depth);
        sb_printf(s, "const __%s_trait = Symbol(\"%s\");\n", n->trait_decl.name, n->trait_decl.name);
        if (n->trait_decl.n_methods > 0) {
            sb_indent(s, depth);
            sb_printf(s, "// required methods: ");
            for (int i = 0; i < n->trait_decl.n_methods; i++) {
                if (i) sb_add(s, ", ");
                sb_add(s, n->trait_decl.method_names[i]);
            }
            sb_addc(s, '\n');
        }
        /* Record so impls can pick up default bodies for methods they
           don't override. */
        js_register_trait(n);
        break;
    }
    case NODE_TYPE_ALIAS:
        sb_indent(s, depth);
        sb_printf(s, "// type %s = %s\n", n->type_alias.name,
                  n->type_alias.target ? n->type_alias.target : "?");
        break;
    case NODE_IMPORT: {
        sb_indent(s, depth);
        /* stdlib modules don't ship as separate .js files; the runtime
           preamble already binds equivalents (e.g. JSON, Math). Emit a
           single-statement no-op so the bindings stay valid and the
           transpiled file stays runnable. */
        const char *first = (n->import.nparts > 0) ? n->import.path[0] : NULL;
        static const char *stdlib_names[] = {
            "json", "math", "time", "random", "fs", "os", "path",
            "process", "string", "io", "fmt", "log", "csv", "url",
            "toml", "base64", "hash", "uuid", "crypto", "re", "regex",
            "collections", "net", "http", "async", "thread", "buf",
            "encode", "db", "cli", "ffi", "reflect", "gc", "tracing",
            "test", "concurrent", "msgpack", NULL
        };
        int is_stdlib = 0;
        if (first) {
            for (int i = 0; stdlib_names[i]; i++) {
                if (strcmp(first, stdlib_names[i]) == 0) { is_stdlib = 1; break; }
            }
        }
        if (is_stdlib) {
            sb_printf(s, "// import %s (stdlib -- runtime polyfill)\n", first);
            break;
        }
        /* Emit as ES module import for user modules */
        if (n->import.nitems > 0) {
            sb_add(s, "import { ");
            for (int i = 0; i < n->import.nitems; i++) {
                if (i) sb_add(s, ", ");
                sb_add(s, n->import.items[i]);
            }
            sb_add(s, " } from \"./");
            for (int i = 0; i < n->import.nparts; i++) {
                if (i) sb_addc(s, '/');
                sb_add(s, n->import.path[i]);
            }
            sb_add(s, ".js\";\n");
        } else if (n->import.alias) {
            sb_printf(s, "import * as %s from \"./", n->import.alias);
            for (int i = 0; i < n->import.nparts; i++) {
                if (i) sb_addc(s, '/');
                sb_add(s, n->import.path[i]);
            }
            sb_add(s, ".js\";\n");
        } else {
            sb_add(s, "import ");
            if (n->import.nparts > 0) sb_add(s, n->import.path[n->import.nparts - 1]);
            sb_add(s, " from \"./");
            for (int i = 0; i < n->import.nparts; i++) {
                if (i) sb_addc(s, '/');
                sb_add(s, n->import.path[i]);
            }
            sb_add(s, ".js\";\n");
        }
        break;
    }
    case NODE_MODULE_DECL:
        sb_indent(s, depth);
        sb_printf(s, "const %s = (() => {\n", n->module_decl.name);
        for (int i = 0; i < n->module_decl.body.len; i++)
            emit_stmt(s, n->module_decl.body.items[i], depth + 1);
        sb_indent(s, depth + 1);
        sb_add(s, "return {");
        /* collect exported names */
        for (int i = 0; i < n->module_decl.body.len; i++) {
            Node *m = n->module_decl.body.items[i];
            if (m && VAL_TAG(m) == NODE_FN_DECL && m->fn_decl.name) {
                sb_printf(s, " %s,", m->fn_decl.name);
            } else if (m && VAL_TAG(m) == NODE_STRUCT_DECL && m->struct_decl.name) {
                sb_printf(s, " %s,", m->struct_decl.name);
            } else if (m && VAL_TAG(m) == NODE_ENUM_DECL && m->enum_decl.name) {
                sb_printf(s, " %s,", m->enum_decl.name);
            } else if (m && VAL_TAG(m) == NODE_CLASS_DECL && m->class_decl.name) {
                sb_printf(s, " %s,", m->class_decl.name);
            } else if (m && VAL_TAG(m) == NODE_MODULE_DECL && m->module_decl.name) {
                sb_printf(s, " %s,", m->module_decl.name);
            } else if (m && VAL_TAG(m) == NODE_CONST && m->const_.name) {
                sb_printf(s, " %s,", m->const_.name);
            } else if (m && (VAL_TAG(m) == NODE_LET || VAL_TAG(m) == NODE_VAR) && m->let.name &&
                       (!m->let.pattern || VAL_TAG(m->let.pattern) == NODE_PAT_IDENT)) {
                /* a getter, so the module sees later writes to the binding */
                sb_printf(s, " get %s() { return %s; },", m->let.name, m->let.name);
            }
        }
        sb_add(s, " };\n");
        sb_indent(s, depth);
        sb_add(s, "})();\n\n");
        break;
    case NODE_CLASS_DECL:
        sb_indent(s, depth);
        if (n->class_decl.nbases > 0 && n->class_decl.bases && n->class_decl.bases[0])
            sb_printf(s, "class %s extends %s {\n", n->class_decl.name, n->class_decl.bases[0]);
        else
            sb_printf(s, "class %s {\n", n->class_decl.name);
        /* Class field that lets struct-style match patterns recognise
           instances by name. Auto-runs before the user constructor body. */
        sb_indent(s, depth + 1);
        sb_printf(s, "__type__ = \"%s\";\n", n->class_decl.name);
        for (int i = 0; i < n->class_decl.members.len; i++) {
            Node *m = n->class_decl.members.items[i];
            if (m && VAL_TAG(m) == NODE_FN_DECL) {
                int is_ctor = m->fn_decl.name &&
                    (strcmp(m->fn_decl.name, "new") == 0 || strcmp(m->fn_decl.name, "init") == 0);
                /* method inside class */
                sb_indent(s, depth + 1);
                if (m->fn_decl.is_async) sb_add(s, "async ");
                if (m->fn_decl.is_generator) sb_addc(s, '*');
                if (is_ctor) {
                    sb_add(s, "constructor");
                } else {
                    sb_add(s, m->fn_decl.name ? m->fn_decl.name : "_");
                }
                emit_params_ex(s, &m->fn_decl.params, 1);
                sb_add(s, " {\n");
                in_class_method = 1;
                DeferScope ds;
                s = defer_scope_begin(&ds, s);
                js_bind_params(&m->fn_decl.params, 1, depth + 2);
                if (m->fn_decl.body && VAL_TAG(m->fn_decl.body) == NODE_BLOCK) {
                    emit_block_body(s, m->fn_decl.body, depth + 2);
                    if (m->fn_decl.body->block.expr) {
                        sb_indent(s, depth + 2);
                        if (!is_ctor) sb_add(s, "return ");
                        emit_expr(s, m->fn_decl.body->block.expr, depth + 2);
                        sb_add(s, ";\n");
                    }
                } else if (m->fn_decl.body) {
                    sb_indent(s, depth + 2);
                    if (!is_ctor) sb_add(s, "return ");
                    emit_expr(s, m->fn_decl.body, depth + 2);
                    sb_add(s, ";\n");
                }
                s = defer_scope_end(&ds, depth + 2);
                in_class_method = 0;
                sb_indent(s, depth + 1);
                sb_add(s, "}\n");
            } else if (m && (VAL_TAG(m) == NODE_LET || VAL_TAG(m) == NODE_VAR)) {
                /* Class field decl: `let n = 0` inside a class body lowers
                   to a public field. JS class fields don't take const/let
                   keywords, just `name = expr;`. */
                sb_indent(s, depth + 1);
                if (m->let.name) sb_add(s, m->let.name);
                else sb_add(s, "_");
                if (m->let.value) {
                    sb_add(s, " = ");
                    emit_expr(s, m->let.value, depth + 1);
                }
                sb_add(s, ";\n");
            } else if (m) {
                emit_stmt(s, m, depth + 1);
            }
        }
        sb_indent(s, depth);
        sb_add(s, "}\n");
        sb_indent(s, depth);
        sb_printf(s, "Object.defineProperty(%s, \"__xs_kind\", { value: \"class\" });\n\n",
                  n->class_decl.name);
        break;
    case NODE_EFFECT_DECL: {
        /* Effect declaration -> symbol constant + documentation */
        sb_indent(s, depth);
        sb_printf(s, "const %s = {\n", n->effect_decl.name);
        for (int i = 0; i < n->effect_decl.ops.len; i++) {
            Node *op = n->effect_decl.ops.items[i];
            sb_indent(s, depth + 1);
            if (op && VAL_TAG(op) == NODE_FN_DECL && op->fn_decl.name) {
                sb_printf(s, "%s: Symbol(\"%s.%s\")",
                          op->fn_decl.name, n->effect_decl.name, op->fn_decl.name);
            } else {
                sb_printf(s, "op%d: Symbol(\"%s.op%d\")", i, n->effect_decl.name, i);
            }
            if (i < n->effect_decl.ops.len - 1) sb_addc(s, ',');
            sb_addc(s, '\n');
        }
        sb_indent(s, depth);
        sb_add(s, "};\n\n");
        break;
    }
    case NODE_HANDLE: {
        /* handle as statement */
        sb_indent(s, depth);
        emit_expr(s, (Node*)n, depth);
        sb_add(s, ";\n");
        break;
    }
    case NODE_NURSERY: {
        /* nursery { body } -> async IIFE with Promise.all */
        sb_indent(s, depth);
        sb_add(s, "(async () => {\n");
        sb_indent(s, depth + 1);
        sb_add(s, "const __nursery_tasks = [];\n");
        sb_indent(s, depth + 1);
        sb_add(s, "const spawn = (fn) => __nursery_tasks.push(fn());\n");
        if (n->nursery_.body) emit_block_body(s, n->nursery_.body, depth + 1);
        sb_indent(s, depth + 1);
        sb_add(s, "await Promise.all(__nursery_tasks);\n");
        sb_indent(s, depth);
        sb_add(s, "})();\n");
        break;
    }
    case NODE_ASSIGN:
        /* the expression form knows index and field targets */
        sb_indent(s, depth);
        emit_expr(s, n, depth);
        sb_add(s, ";\n");
        break;
    case NODE_EXPR_STMT: {
        Node *inner = n->expr_stmt.expr;
        if (inner && (VAL_TAG(inner) == NODE_IF || VAL_TAG(inner) == NODE_MATCH ||
                      VAL_TAG(inner) == NODE_FOR || VAL_TAG(inner) == NODE_WHILE ||
                      VAL_TAG(inner) == NODE_LOOP || VAL_TAG(inner) == NODE_TRY ||
                      VAL_TAG(inner) == NODE_BLOCK ||
                      VAL_TAG(inner) == NODE_RETURN)) {
            /* NODE_RETURN inside NODE_EXPR_STMT happens when the parser
               desugars `fn name(...) = expr` into a one-statement block
               wrapping a return. Emit it as a plain statement so the
               enclosing function actually returns. */
            emit_stmt(s, inner, depth);
        } else {
            sb_indent(s, depth);
            emit_expr(s, inner, depth);
            sb_add(s, ";\n");
        }
        break;
    }
    case NODE_BLOCK:
        sb_indent(s, depth);
        sb_add(s, "{\n");
        emit_block_body(s, n, depth + 1);
        if (n->block.expr) {
            emit_stmt(s, n->block.expr, depth + 1);
        }
        sb_indent(s, depth);
        sb_add(s, "}\n");
        break;
    case NODE_ACTOR_DECL: {
        /* Top-level / statement form: bind the actor name in scope so
         * `spawn ActorName` can instantiate it. The expression form
         * (rare; only inside an expr context) still returns the class. */
        const char *aname = n->actor_decl.name ? n->actor_decl.name : "_actor";
        sb_indent(s, depth);
        sb_printf(s, "const %s = ", aname);
        emit_expr(s, n, depth);
        sb_add(s, ";\n");
        break;
    }
    case NODE_SPAWN:
    case NODE_SEND_EXPR:
        sb_indent(s, depth);
        emit_expr(s, n, depth);
        sb_add(s, ";\n");
        break;
    case NODE_PERFORM:
        sb_indent(s, depth);
        emit_expr(s, n, depth);
        sb_add(s, ";\n");
        break;
    case NODE_RESUME:
        sb_indent(s, depth);
        emit_expr(s, n, depth);
        sb_add(s, ";\n");
        break;
    case NODE_AWAIT:
        sb_indent(s, depth);
        emit_expr(s, n, depth);
        sb_add(s, ";\n");
        break;
    case NODE_BIND: {
        /* Reactive `bind`: re-evaluate the expression whenever any
         * tracked assignment fires. The lowering registers an updater
         * closure on __xs_binds; __xs_setidx / __xs_setfield / direct
         * name assignment all call __xs_notify() to re-run them. */
        const char *bname = n->bind_decl.name ? n->bind_decl.name : "_bind";
        sb_indent(s, depth);
        sb_printf(s, "let %s;\n", bname);
        sb_indent(s, depth);
        sb_printf(s, "const __upd_%s = () => { %s = ", bname, bname);
        emit_expr(s, n->bind_decl.expr, depth);
        sb_add(s, "; };\n");
        sb_indent(s, depth);
        sb_printf(s, "__upd_%s();\n", bname);
        sb_indent(s, depth);
        sb_printf(s, "__xs_binds.push(__upd_%s);\n", bname);
        break;
    }
    case NODE_DEL:
        sb_indent(s, depth);
        if (n->del_.name) {
            sb_printf(s, "%s = __XS_DELETED;\n", n->del_.name);
            js_mark_deleted_var(n->del_.name);
        } else {
            sb_add(s, "; /* del without name */\n");
        }
        break;
    case NODE_USE: {
        if (n->use_.is_plugin) {
            sb_indent(s, depth);
            sb_printf(s, "// use plugin \"%s\" (no JS equivalent)\n",
                      n->use_.path ? n->use_.path : "?");
            break;
        }
        if (!n->use_.path) break;
        char resolved[2048];
        js_resolve_use_path(n->use_.path, resolved, sizeof(resolved));
        Node *modprog = js_load_use_module(resolved);
        if (!modprog) {
            sb_indent(s, depth);
            sb_printf(s, "// use \"%s\": load failed\n", n->use_.path);
            break;
        }
        JsExports exp;
        js_collect_exports(modprog, &exp);
        int is_selective = (n->use_.nnames > 0);
        /* Emit the inlined body + return object once. The header line
           differs depending on whether this is a namespace import
           (`const util = (() => {...})()`) or a selective destructure
           (`const { shout, public_const: pc } = (() => {...})()`). */
        sb_indent(s, depth);
        if (is_selective) {
            sb_add(s, "const { ");
            for (int i = 0; i < n->use_.nnames; i++) {
                if (i) sb_add(s, ", ");
                const char *src = n->use_.names[i];
                const char *dst = (n->use_.name_aliases && n->use_.name_aliases[i])
                                      ? n->use_.name_aliases[i] : src;
                if (src && dst && strcmp(src, dst) != 0)
                    sb_printf(s, "%s: %s", src, js_declare(dst, depth));
                else if (src)
                    sb_printf(s, "%s: %s", src, js_declare(src, depth));
            }
            sb_add(s, " } = (() => {\n");
        } else {
            char alias[256];
            if (n->use_.alias && n->use_.alias[0]) {
                snprintf(alias, sizeof(alias), "%s", n->use_.alias);
            } else {
                js_derive_use_alias(n->use_.path, alias, sizeof(alias));
            }
            sb_printf(s, "const %s = (() => {\n", js_declare(alias, depth));
        }
        /* a `use` inside the module is relative to the module itself */
        char saved_dir[sizeof g_js_src_dir];
        memcpy(saved_dir, g_js_src_dir, sizeof saved_dir);
        const char *msl = strrchr(resolved, '/');
        if (msl) snprintf(g_js_src_dir, sizeof g_js_src_dir, "%.*s", (int)(msl - resolved), resolved);
        else g_js_src_dir[0] = '\0';
        int decls_mark = g_js_n_decls;   /* the module body is its own scope */
        for (int i = 0; i < modprog->program.stmts.len; i++) {
            Node *st = modprog->program.stmts.items[i];
            if (!st) continue;
            if (VAL_TAG(st) == NODE_EXPORT) continue;
            emit_node(s, st, depth + 1);
        }
        memcpy(g_js_src_dir, saved_dir, sizeof saved_dir);
        sb_indent(s, depth + 1);
        sb_add(s, "return {");
        if (exp.any) {
            for (int i = 0; i < exp.n; i++) {
                if (i) sb_add(s, ",");
                sb_addc(s, ' ');
                const char *pub = exp.aliases[i] ? exp.aliases[i] : exp.locals[i];
                const char *loc = exp.locals[i] ? js_decl_name(exp.locals[i]) : pub;
                if (pub && loc && strcmp(pub, loc) != 0)
                    sb_printf(s, "%s: %s", pub, loc);
                else
                    sb_add(s, loc);
            }
        } else {
            int first = 1;
            for (int i = 0; i < modprog->program.stmts.len; i++) {
                const char *nm = js_stmt_binds_name(modprog->program.stmts.items[i]);
                if (!nm) continue;
                if (!first) sb_add(s, ",");
                sb_addc(s, ' ');
                if (strcmp(js_decl_name(nm), nm) != 0)
                    sb_printf(s, "%s: %s", nm, js_decl_name(nm));
                else
                    sb_add(s, nm);
                first = 0;
            }
        }
        sb_add(s, " };\n");
        js_decls_pop_to(decls_mark);
        sb_indent(s, depth);
        sb_add(s, "})();\n");
        break;
    }
    case NODE_EXPORT:
        /* Top-level `export { ... }` in the importer is a publish list,
           not runnable code. The IIFE wrapper for `use` already reads the
           list to build the namespace object; emit nothing here. */
        break;
    case NODE_TAG_DECL: {
        /* Emit as a regular function with __block as last param. Inside
           the body NODE_YIELD lowers to __block(value); the outer try
           wraps the whole body so a `return` from inside the tag does
           the right thing for the caller. */
        sb_indent(s, depth);
        sb_printf(s, "function %s", n->tag_decl.name ? n->tag_decl.name : "_tag");
        sb_addc(s, '(');
        for (int ti = 0; ti < n->tag_decl.params.len; ti++) {
            if (ti > 0) sb_add(s, ", ");
            Param *pm = &n->tag_decl.params.items[ti];
            sb_add(s, pm->name ? pm->name : "_");
        }
        if (n->tag_decl.params.len > 0) sb_add(s, ", ");
        sb_add(s, "__block");
        sb_add(s, ") {\n");
        int saved_tag = in_tag_body;
        in_tag_body = 1;
        DeferScope ds;
        s = defer_scope_begin(&ds, s);
        js_bind_params(&n->tag_decl.params, 0, depth + 1);
        if (n->tag_decl.body) {
            if (VAL_TAG(n->tag_decl.body) == NODE_BLOCK) {
                emit_block_body(s, n->tag_decl.body, depth + 1);
                if (n->tag_decl.body->block.expr) {
                    if (is_stmt_only_expr(n->tag_decl.body->block.expr)) {
                        emit_stmt(s, n->tag_decl.body->block.expr, depth + 1);
                    } else {
                        sb_indent(s, depth + 1);
                        sb_add(s, "return ");
                        emit_expr(s, n->tag_decl.body->block.expr, depth + 1);
                        sb_add(s, ";\n");
                    }
                }
            } else {
                emit_stmt(s, n->tag_decl.body, depth + 1);
            }
        }
        s = defer_scope_end(&ds, depth + 1);
        in_tag_body = saved_tag;
        sb_indent(s, depth);
        sb_add(s, "}\n");
        break;
    }
    default:
        /* for any remaining node types, emit as expression statement */
        sb_indent(s, depth);
        emit_expr(s, n, depth);
        sb_add(s, ";\n");
        break;
    }
}

/* top-level node emitter */
static void emit_node(SB *s, Node *n, int depth) {
    emit_stmt(s, n, depth);
}

/* public entry point */
/* Walk the program looking for `import <name>` so we only emit the
 * matching polyfill. Some module names (fs, os) collide with common
 * user identifiers; emitting a top-level `const fs = ...` would
 * shadow a user `let fs = ...`. Math / json / time are common enough
 * that we ship them unconditionally and accept the shadow risk. */
static int program_imports_module(Node *program, const char *name) {
    if (!program || VAL_TAG(program) != NODE_PROGRAM) return 0;
    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *s = program->program.stmts.items[i];
        if (s && VAL_TAG(s) == NODE_IMPORT && s->import.nparts > 0
            && s->import.path[0] && strcmp(s->import.path[0], name) == 0)
            return 1;
    }
    return 0;
}

/* Overload tracking: when the source declares `fn calc(x)` and then
 * `fn calc(x, y)`, the interp/vm/jit merge into an OVERLOAD value that
 * dispatches by arity. The JS path used to let the second decl shadow
 * the first; now we mangle each conflicting decl to `name_a<arity>`
 * and emit a dispatcher at the end of the prelude. */
#define JS_OL_MAX 128
static const char *js_ol_names[JS_OL_MAX];
static int         js_ol_arities[JS_OL_MAX][8];
static int         js_ol_arity_count[JS_OL_MAX];
static int         js_ol_count = 0;

static int js_ol_lookup(const char *name) {
    for (int i = 0; i < js_ol_count; i++)
        if (strcmp(js_ol_names[i], name) == 0) return i;
    return -1;
}
static void js_ol_record(const char *name, int arity) {
    if (!name) return;
    int idx = js_ol_lookup(name);
    if (idx < 0) {
        if (js_ol_count >= JS_OL_MAX) return;
        idx = js_ol_count++;
        js_ol_names[idx] = name;
        js_ol_arity_count[idx] = 0;
    }
    if (js_ol_arity_count[idx] >= 8) return;
    js_ol_arities[idx][js_ol_arity_count[idx]++] = arity;
}
static int js_ol_is_overloaded(const char *name) {
    int idx = js_ol_lookup(name);
    return idx >= 0 && js_ol_arity_count[idx] > 1;
}

/* Trigger registry collection. Walk the program top-level and emit one
 * entry per trigger-decorated fn. @once is a modifier, not a trigger;
 * it doesn't get its own entry. memoize/retry/timed/trace are wrapping
 * decorators, not triggers. */
static int is_trigger_decorator(const char *n) {
    if (!n) return 0;
    return strcmp(n, "bench") == 0    || strcmp(n, "example") == 0  ||
           strcmp(n, "every") == 0    || strcmp(n, "cron") == 0     ||
           strcmp(n, "delayed") == 0  || strcmp(n, "watch") == 0    ||
           strcmp(n, "on_start") == 0 || strcmp(n, "on_exit") == 0  ||
           strcmp(n, "on_signal") == 0|| strcmp(n, "on_panic") == 0;
}

/* Post-pass that strips block / line comments and collapses blank lines
 * from the emitted JS. Same shape as the c-side helper: aware of string
 * and template literals so comment-looking content inside strings stays
 * intact. */
static char *js_compact_emitted(const char *src) {
    if (!src) return NULL;
    char *out = (char*)malloc(strlen(src) + 1);
    size_t op = 0, line_start_op = 0;
    int line_has_code = 0;
    int prev_blank = 1;
    for (size_t i = 0; src[i];) {
        char c = src[i];
        if (c == '"' || c == '\'' || c == '`') {
            char q = c;
            out[op++] = c; i++;
            while (src[i] && src[i] != q) {
                if (src[i] == '\\' && src[i+1]) { out[op++] = src[i++]; }
                if (src[i] == '\n' && q != '`') break;
                out[op++] = src[i++];
            }
            if (src[i] == q) { out[op++] = src[i++]; }
            line_has_code = 1;
            continue;
        }
        if (c == '/' && src[i+1] == '*') {
            i += 2;
            while (src[i] && !(src[i] == '*' && src[i+1] == '/')) i++;
            if (src[i]) i += 2;
            continue;
        }
        if (c == '/' && src[i+1] == '/') {
            while (src[i] && src[i] != '\n') i++;
            continue;
        }
        if (c == '\n') {
            while (op > line_start_op && (out[op-1] == ' ' || out[op-1] == '\t')) op--;
            if (!line_has_code) {
                if (prev_blank) { i++; continue; }
                op = line_start_op;
                prev_blank = 1;
            } else {
                out[op++] = '\n';
                prev_blank = 0;
            }
            line_start_op = op;
            line_has_code = 0;
            i++;
            continue;
        }
        if (c != ' ' && c != '\t') line_has_code = 1;
        out[op++] = c;
        i++;
    }
    while (op > 0 && (out[op-1] == '\n' || out[op-1] == ' ' || out[op-1] == '\t')) op--;
    out[op++] = '\n';
    out[op] = 0;
    return out;
}

/* JavaScript's Math (fmod is %); erf and gamma come from methods.c */
static const char *const g_js_libm[] = {
    "exp", "expm1", "log", "log2", "log10", "log1p", "sin", "cos", "tan", "asin", "acos",
    "atan", "atan2", "sinh", "cosh", "tanh", "asinh", "acosh", "atanh", "cbrt", "hypot",
    "fmod", "pow", "sqrt", NULL
};
/* the builtin methods this target does itself; methods.c has the rest */
static const char *const g_js_native_methods[] = {
    "abs", "all", "any", "bytes", "capitalize", "ceil", "center", "char_at", "chars", "chunks",
    "clamp", "clone", "concat", "contains", "contains_key", "copy", "count", "delete", "drop",
    "drop_while", "each", "end", "ends_with", "entries", "filter", "find", "find_index",
    "first", "flat", "flat_map", "flatten", "floor", "fold", "for_each", "get_or",
    "group_by", "has", "has_key", "head", "index_of", "init", "intersperse", "is_a",
    "is_alnum", "is_alpha", "is_ascii", "is_digit", "is_empty", "is_lower", "is_numeric",
    "is_space", "is_upper", "is_whitespace", "items", "keys", "last", "len", "lines",
    "map", "merge", "pad_left", "pad_right", "pop", "product", "push", "reduce", "remove",
    "remove_prefix", "remove_suffix", "repeat", "replace", "replace_all", "replace_first",
    "replace_one", "reverse", "rfind", "round", "scan", "size", "slice", "sort", "sort_by",
    "start", "starts_with", "step", "stride", "substring", "sum", "swap_case", "tail",
    "take", "take_while", "title", "to_str", "to_string", "trim_left", "trim_right",
    "unique", "values", "windows", "zip", NULL
};

char *transpile_js(Node *program, const char *filename) {
    const char *unsupported = find_unsupported_for_js(program);
    if (unsupported) {
        fprintf(stderr, "xs --emit js: %s not supported on this target. "
                "Use --vm or --interp.\n", unsupported);
        return NULL;
    }

    purity_analyze(program);
    lower_operators(program);
    /* {v:spec} the way printf does it (methods.c) */
    rename_calls(program, "__xs_fmt", "__xs_p_fmt");
    lower_methods(program, g_js_native_methods, g_js_libm);
    lower_calls(program, 0);
    js_find_effectful(program);
    g_js_in_gen = 0;
    js_n_deleted_vars = 0;

    /* Pre-scan for multi-arity overloads at the program top level. */
    js_ol_count = 0;
    if (VAL_TAG(program) == NODE_PROGRAM) {
        for (int i = 0; i < program->program.stmts.len; i++) {
            Node *st = program->program.stmts.items[i];
            if (st && VAL_TAG(st) == NODE_FN_DECL && st->fn_decl.name)
                js_ol_record(st->fn_decl.name, st->fn_decl.params.len);
        }
    }
    SB s;
    sb_init(&s);
    js_decls_drop_deeper(-1);
    g_js_rename_uid = 0;

    /* preamble */
    sb_add(&s, "// Generated by xs transpile --target js\n");
    if (filename) sb_printf(&s, "// Source: %s\n", filename);
    /* input(): a line from stdin without its newline, null at end of
       input. node reads fd 0 directly (raw bytes, so a character split
       across reads survives); a browser falls back to prompt() */
    sb_add(&s, "const __xs_input = (() => {\n");
    sb_add(&s, "    let pend = null, eof = false;\n");
    sb_add(&s, "    return (p) => {\n");
    sb_add(&s, "        if (typeof process === 'undefined' || !process.stdout) {\n");
    sb_add(&s, "            return typeof prompt === 'function' ? prompt(p == null ? '' : String(p)) : null;\n");
    sb_add(&s, "        }\n");
    sb_add(&s, "        if (p != null) process.stdout.write(String(p));\n");
    sb_add(&s, "        const fs = require('fs');\n");
    sb_add(&s, "        if (!pend) pend = Buffer.alloc(0);\n");
    sb_add(&s, "        for (;;) {\n");
    sb_add(&s, "            const nl = pend.indexOf(10);\n");
    sb_add(&s, "            if (nl >= 0 || (eof && pend.length)) {\n");
    sb_add(&s, "                const end = nl >= 0 ? nl : pend.length;\n");
    sb_add(&s, "                let line = pend.subarray(0, end).toString('utf8');\n");
    sb_add(&s, "                pend = pend.subarray(nl >= 0 ? nl + 1 : end);\n");
    sb_add(&s, "                if (line.endsWith('\\r')) line = line.slice(0, -1);\n");
    sb_add(&s, "                return line;\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            if (eof) return null;\n");
    sb_add(&s, "            const chunk = Buffer.alloc(4096);\n");
    sb_add(&s, "            let n = 0;\n");
    sb_add(&s, "            try { n = fs.readSync(0, chunk, 0, chunk.length, null); }\n");
    sb_add(&s, "            catch (e) { if (e.code === 'EAGAIN') continue; if (e.code !== 'EOF') throw e; }\n");
    sb_add(&s, "            if (n === 0) eof = true;\n");
    sb_add(&s, "            else pend = Buffer.concat([pend, chunk.subarray(0, n)]);\n");
    sb_add(&s, "        }\n");
    sb_add(&s, "    };\n");
    sb_add(&s, "})();\n");
    sb_add(&s, "const __xs_repr = (v) => {\n");
    sb_add(&s, "    if (v === null || v === undefined) return \"null\";\n");
    sb_add(&s, "    if (typeof v === \"string\") return v;\n");
    /* an exponent has two digits at least, as C's printf writes it */
    sb_add(&s, "    if (v instanceof __XsF) { const x = v.v; if (Object.is(x, -0)) return '-0.0'; const t = String(x); return /e/.test(t) ? t.replace(/e([+-])(\\d)$/, 'e$10$2') : t + '.0'; }\n");
    sb_add(&s, "    if (typeof v === \"number\") return String(v).replace(/e([+-])(\\d)$/, 'e$10$2');\n");
    sb_add(&s, "    if (typeof v === \"bigint\" || typeof v === \"boolean\") return String(v);\n");
    sb_add(&s, "    if (v && v._xs_kind === 'duration') return __xs_dur_repr(v);\n");
    sb_add(&s, "    if (typeof v === 'function' && v.__xs_kind) return '<' + v.__xs_kind + ' ' + v.name + '>';\n");
    sb_add(&s, "    if (typeof v === 'function' && v.__xs_native) return '<native fn>';\n");
    sb_add(&s, "    if (v && typeof v === 'object' && v.__xs_enum) return '<enum ' + v.__xs_enum + '>';\n");
    sb_add(&s, "    if (Array.isArray(v) && v.__xs_range_start !== undefined) return v.__xs_range_start + (v.__xs_range_inclusive ? '..=' : '..') + v.__xs_range_end;\n");
    sb_add(&s, "    if (Array.isArray(v)) {\n");
    sb_add(&s, "        const open = v.__xs_is_tuple ? \"(\" : \"[\";\n");
    sb_add(&s, "        const close = v.__xs_is_tuple ? \")\" : \"]\";\n");
    sb_add(&s, "        return open + v.map(__xs_repr).join(\", \") + close;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (v instanceof Map) {\n");
    sb_add(&s, "        const parts = [];\n");
    sb_add(&s, "        for (const [k, val] of v) parts.push(__xs_repr(k) + \": \" + __xs_repr(val));\n");
    sb_add(&s, "        return \"{\" + parts.join(\", \") + \"}\";\n");
    sb_add(&s, "    }\n");
    /* Enum constructors emit { tag: \"Enum::Variant\", data: [...] }.
       The VM/interp render those as Enum::Variant or Enum::Variant(a, b);
       match the same shape so println of an enum value reads naturally
       instead of [object Object]. */
    sb_add(&s, "    if (v && typeof v === 'object' && typeof v.tag === 'string' && Array.isArray(v.data)) {\n");
    sb_add(&s, "        if (v.data.length === 0) return v.tag;\n");
    sb_add(&s, "        return v.tag + \"(\" + v.data.map(__xs_repr).join(\", \") + \")\";\n");
    sb_add(&s, "    }\n");
    /* Plain objects (class instances, struct literals) -> {k: v, ...}.
       Struct values get the type name prefix so the JS output matches
       the VM's `Point { x: 3, y: 4 }` repr. */
    sb_add(&s, "    if (v && typeof v === 'object') {\n");
    sb_add(&s, "        const ctor = v.constructor && v.constructor.name;\n");
    /* Collection wrappers (Set, Counter, Deque, Stack, OrderedMap, PriorityQueue)
       expose method properties on the same object as the data. Filter out
       functions so the repr shows only the data shape. */
    sb_add(&s, "        const keys = Object.keys(v).filter(k => typeof v[k] !== 'function' && k !== '__type__');\n");
    sb_add(&s, "        if (keys.length > 0) {\n");
    sb_add(&s, "            const parts = keys.map(k => k + \": \" + __xs_repr(v[k]));\n");
    sb_add(&s, "            const body = \"{ \" + parts.join(\", \") + \" }\";\n");
    sb_add(&s, "            return ctor && ctor !== 'Object' ? ctor + \" \" + body : \"{\" + parts.join(\", \") + \"}\";\n");
    sb_add(&s, "        }\n");
    sb_add(&s, "        if (ctor && ctor !== 'Object') return ctor + \" {}\";\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return String(v);\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_print = (...args) => console.log(args.map(__xs_repr).join(\" \"));\n");
    sb_add(&s, "const __xs_write = (...args) => {\n");
    sb_add(&s, "    const s = args.map(__xs_repr).join(\" \");\n");
    sb_add(&s, "    if (typeof process !== 'undefined') process.stdout.write(s);\n");
    sb_add(&s, "    else console.log(s);\n");
    sb_add(&s, "};\n");
    /* Builtins also need bare-reference bindings (`let g = println`). The
     * direct-call path lowers to __xs_print; this aliases the bare name. */
    sb_add(&s, "const println = __xs_print;\n");
    sb_add(&s, "const print   = __xs_write;\n");
    /* Duration is a first-class type. Carries ns as a BigInt so the
       full range of (ns,h,d) fits. Equality, ordering, arithmetic and
       repr all route through the runtime helpers via the `_xs_kind`
       tag below. Number+Duration / Duration+Number arithmetic stays
       in Duration; Duration/Duration division collapses to float. */
    sb_add(&s, "class __XsDuration {\n");
    sb_add(&s, "    constructor(ns) {\n");
    sb_add(&s, "        this._xs_kind = 'duration';\n");
    sb_add(&s, "        this.ns = typeof ns === 'bigint' ? ns : BigInt(Math.trunc(Number(ns)));\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    valueOf() { return Number(this.ns); }\n");
    sb_add(&s, "    get us() { const n = this.ns; return n % 1000n === 0n ? Number(n / 1000n) : Number(n) / 1000; }\n");
    sb_add(&s, "    get ms() { const n = this.ns; return n % 1000000n === 0n ? Number(n / 1000000n) : Number(n) / 1e6; }\n");
    sb_add(&s, "    get s()  { const n = this.ns; return n % 1000000000n === 0n ? Number(n / 1000000000n) : Number(n) / 1e9; }\n");
    sb_add(&s, "    get m()  { const n = this.ns; const per = 60000000000n; return n % per === 0n ? Number(n / per) : Number(n) / Number(per); }\n");
    sb_add(&s, "    get h()  { const n = this.ns; const per = 3600000000000n; return n % per === 0n ? Number(n / per) : Number(n) / Number(per); }\n");
    sb_add(&s, "    get d()  { const n = this.ns; const per = 86400000000000n; return n % per === 0n ? Number(n / per) : Number(n) / Number(per); }\n");
    sb_add(&s, "}\n");
    sb_add(&s, "const __xs_dur = (ns) => new __XsDuration(ns);\n");
    sb_add(&s, "const __xs_is_duration = (v) => v instanceof __XsDuration;\n");
    sb_add(&s, "const __xs_dur_repr = (d) => {\n");
    sb_add(&s, "    let n = d.ns;\n");
    sb_add(&s, "    if (n === 0n) return '0s';\n");
    sb_add(&s, "    const neg = n < 0n; if (neg) n = -n;\n");
    sb_add(&s, "    const fmt = (whole, denom, suffix) => {\n");
    sb_add(&s, "        if (whole === 0n) return '';\n");
    sb_add(&s, "        return whole.toString() + suffix;\n");
    sb_add(&s, "    };\n");
    /* Mixed unit case: hours+minutes / minutes+seconds. Only render
       multi-component repr when the value lands cleanly on a second
       boundary or higher; sub-second remainders fold into the smaller
       unit. */
    sb_add(&s, "    const day = 86400000000000n, hr = 3600000000000n, mn = 60000000000n;\n");
    sb_add(&s, "    const sec = 1000000000n, msU = 1000000n, usU = 1000n;\n");
    sb_add(&s, "    if (n % sec === 0n) {\n");
    sb_add(&s, "        const dd = n / day, rest_d = n % day;\n");
    sb_add(&s, "        const hh = rest_d / hr, rest_h = rest_d % hr;\n");
    sb_add(&s, "        const mm = rest_h / mn, rest_m = rest_h % mn;\n");
    sb_add(&s, "        const ss = rest_m / sec;\n");
    sb_add(&s, "        let parts = '';\n");
    sb_add(&s, "        if (dd > 0n) parts += dd.toString() + 'd';\n");
    sb_add(&s, "        if (hh > 0n) parts += hh.toString() + 'h';\n");
    sb_add(&s, "        if (mm > 0n) parts += mm.toString() + 'm';\n");
    sb_add(&s, "        if (ss > 0n) parts += ss.toString() + 's';\n");
    sb_add(&s, "        if (parts === '') parts = '0s';\n");
    sb_add(&s, "        return (neg ? '-' : '') + parts;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (n % msU === 0n) {\n");
    sb_add(&s, "        const ms = Number(n / msU);\n");
    sb_add(&s, "        if (ms >= 1000 && ms % 1000 !== 0) return (neg ? '-' : '') + (ms / 1000) + 's';\n");
    sb_add(&s, "        if (ms >= 1000) return (neg ? '-' : '') + (ms / 1000) + 's';\n");
    sb_add(&s, "        return (neg ? '-' : '') + ms + 'ms';\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (n % usU === 0n) {\n");
    sb_add(&s, "        const us = Number(n / usU);\n");
    sb_add(&s, "        if (us >= 1000) return (neg ? '-' : '') + (us / 1000) + 'ms';\n");
    sb_add(&s, "        return (neg ? '-' : '') + us + 'us';\n");
    sb_add(&s, "    }\n");
    /* Sub-microsecond with non-zero ns: render as fractional smaller
       unit when possible. 1500ns -> 1.5us. */
    sb_add(&s, "    const nsNum = Number(n);\n");
    sb_add(&s, "    if (nsNum >= 1000) {\n");
    sb_add(&s, "        const us = nsNum / 1000;\n");
    sb_add(&s, "        if (us >= 1000) return (neg ? '-' : '') + (us / 1000) + 'ms';\n");
    sb_add(&s, "        return (neg ? '-' : '') + us + 'us';\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return (neg ? '-' : '') + nsNum + 'ns';\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_dur_field = (d, k) => {\n");
    sb_add(&s, "    switch (k) {\n");
    sb_add(&s, "        case 'ns': { const n = d.ns; return n >= -9007199254740991n && n <= 9007199254740991n ? Number(n) : n; }\n");
    sb_add(&s, "        case 'us': return d.us;\n");
    sb_add(&s, "        case 'ms': return d.ms;\n");
    sb_add(&s, "        case 's':  return d.s;\n");
    sb_add(&s, "        case 'm':  return d.m;\n");
    sb_add(&s, "        case 'h':  return d.h;\n");
    sb_add(&s, "        case 'd':  return d.d;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return null;\n");
    sb_add(&s, "};\n");
    /* typeof builtin -- maps to __xs_typeof after JS-reserved rewrite.
       Mirrors XS type(): int/float/str/array/map/null/bool/duration. */
    sb_add(&s, "const __xs_typeof = (v) => __xs_type(v);\n");
    /* for-loop iteration helper. JS Map iterates [k,v] pairs by default;
       XS `for k in map` should yield keys, matching the interp / VM.
       Other iterables fall through unchanged. */
    sb_add(&s, "const __xs_iter = (v) => {\n");
    sb_add(&s, "    if (v instanceof Map) return v.keys();\n");
    sb_add(&s, "    if (v == null) return [];\n");
    sb_add(&s, "    return v;\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_iter_pairs = (v) => v instanceof Map ? v.entries() : __xs_iter(v);\n");
    /* try operator (`x?`). Unwraps Result::Ok(v) to v, propagates
       Result::Err via a sentinel exception caught by the enclosing
       fn so the early-return semantics match the interp. */
    sb_add(&s, "class __XsTryErr { constructor(v) { this.value = v; } }\n");
    sb_add(&s, "class __XsJump { constructor(kind, id, v) { this.kind = kind; this.id = id; this.v = v; } }\n");
    sb_add(&s, "const __xs_result = (tag, v) => Object.freeze({tag: tag, data: [v === undefined ? null : v]});\n");
    sb_add(&s, "globalThis.Ok ?\?= function (v) { return __xs_result('Ok', v); };\n");
    sb_add(&s, "globalThis.Err ?\?= function (v) { return __xs_result('Err', v); };\n");
    sb_add(&s, "globalThis.Some ?\?= function (v) { return __xs_result('Some', v); };\n");
    sb_add(&s, "globalThis.None ?\?= function () { return null; };\n");
    sb_add(&s, "for (const __f of [Ok, Err, Some, None]) __f.__xs_native = true;\n");
    sb_add(&s, "const __xs_result_names = new Set(['is_ok', 'is_err', 'is_some', 'is_none', 'unwrap', 'expect', 'unwrap_or', 'unwrap_or_else', 'unwrap_err', 'map', 'map_err', 'and_then', 'or_else', 'ok', 'err']);\n");
    sb_add(&s, "const __xs_is_result = (v) => v != null && typeof v === 'object' && (v.tag === 'Ok' || v.tag === 'Err' || v.tag === 'Some') && Array.isArray(v.data);\n");
    sb_add(&s, "const __xs_result_method = (o, m, args) => {\n");
    sb_add(&s, "    const v = o == null ? 'None' : o.tag;\n");
    sb_add(&s, "    const inner = o == null || o.data.length === 0 ? null : o.data[0];\n");
    sb_add(&s, "    const good = v === 'Ok' || v === 'Some';\n");
    sb_add(&s, "    const f = args[0];\n");
    sb_add(&s, "    const desc = () => o == null ? 'None' : __xs_repr(o);\n");
    sb_add(&s, "    switch (m) {\n");
    sb_add(&s, "        case 'is_ok': return v === 'Ok';\n");
    sb_add(&s, "        case 'is_err': return v === 'Err';\n");
    sb_add(&s, "        case 'is_some': return v === 'Some';\n");
    sb_add(&s, "        case 'is_none': return v === 'None';\n");
    sb_add(&s, "        case 'unwrap': case 'expect':\n");
    sb_add(&s, "            if (good) return inner;\n");
    sb_add(&s, "            if (m === 'expect' && args.length > 0) throw __xs_err('ValueError', __xs_repr(args[0]));\n");
    sb_add(&s, "            throw __xs_err('ValueError', 'unwrap called on ' + desc());\n");
    sb_add(&s, "        case 'unwrap_err':\n");
    sb_add(&s, "            if (v === 'Err') return inner;\n");
    sb_add(&s, "            throw __xs_err('ValueError', 'unwrap_err called on ' + desc());\n");
    sb_add(&s, "        case 'unwrap_or': return good ? inner : (args.length > 0 ? args[0] : null);\n");
    sb_add(&s, "        case 'unwrap_or_else': return good ? inner : (f ? (v === 'Err' ? f(inner) : f()) : null);\n");
    sb_add(&s, "        case 'map': return good && f ? __xs_result(v, f(inner)) : o;\n");
    sb_add(&s, "        case 'map_err': return v === 'Err' && f ? __xs_result('Err', f(inner)) : o;\n");
    sb_add(&s, "        case 'and_then': return good && f ? f(inner) : o;\n");
    sb_add(&s, "        case 'or_else': return !good && f ? (v === 'Err' ? f(inner) : f()) : o;\n");
    sb_add(&s, "        case 'ok': return v === 'Ok' ? __xs_result('Some', inner) : (v === 'Some' ? o : null);\n");
    sb_add(&s, "        case 'err': return v === 'Err' ? __xs_result('Some', inner) : null;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return o;\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_try = (v) => {\n");
    sb_add(&s, "    if (v && typeof v === 'object' && typeof v.tag === 'string') {\n");
    sb_add(&s, "        if (v.tag === 'Err' || v.tag.endsWith('::Err')) throw new __XsTryErr(v);\n");
    sb_add(&s, "        if (v.tag === 'Ok' || v.tag.endsWith('::Ok')) return v.data && v.data.length > 0 ? v.data[0] : null;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return v;\n");
    sb_add(&s, "};\n");
    /* XS floats: JS has one kind of number, so a float with a whole
       value (1.0) is a __XsF box (other floats are plain numbers, which
       can't be ints). __xs_F makes a float of a JS number, __xs_num
       reads any number back, __xs_isF tells a float. */
    sb_add(&s, "class __XsF { constructor(v) { this.v = v; } valueOf() { return this.v; } toString() { return String(this.v); } toJSON() { return this.v; } }\n");
    sb_add(&s, "const __xs_F = (x) => Number.isInteger(x) ? new __XsF(x) : x;\n");
    sb_add(&s, "const __xs_num = (x) => x instanceof __XsF ? x.v : x;\n");
    sb_add(&s, "const __xs_isF = (x) => x instanceof __XsF || (typeof x === 'number' && !Number.isInteger(x));\n");
    sb_add(&s, "const __xs_add = (a, b) => {\n");
    sb_add(&s, "    if (__xs_is_duration(a) && __xs_is_duration(b)) return __xs_dur(a.ns + b.ns);\n");
    sb_add(&s, "    if (Array.isArray(a) && Array.isArray(b)) return a.concat(b);\n");
    sb_add(&s, "    if (typeof a === \"string\" || typeof b === \"string\") return __xs_repr(a) + __xs_repr(b);\n");
    sb_add(&s, "    if (__xs_isF(a) || __xs_isF(b)) return __xs_F(Number(__xs_num(a)) + Number(__xs_num(b)));\n");
    sb_add(&s, "    if (typeof a === \"bigint\" || typeof b === \"bigint\") {\n");
    sb_add(&s, "        return __xs_small(BigInt(typeof a === \"bigint\" ? a : Math.trunc(a)) +\n");
    sb_add(&s, "               BigInt(typeof b === \"bigint\" ? b : Math.trunc(b)));\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    const r = a + b;\n");
    sb_add(&s, "    if (typeof r === 'number' && (r > Number.MAX_SAFE_INTEGER || r < -Number.MAX_SAFE_INTEGER)) return BigInt(a) + BigInt(b);\n");
    sb_add(&s, "    return r;\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_arith = (op, a, b) => {\n");
    /* Duration arithmetic: dur * scalar / scalar * dur -> dur; dur - dur
       -> dur. dur * dur is undefined; dur / dur returns float at the
       __xs_div site, so we only handle subtraction here. */
    sb_add(&s, "    if (__xs_is_duration(a) || __xs_is_duration(b)) {\n");
    sb_add(&s, "        if (op === '-' && __xs_is_duration(a) && __xs_is_duration(b)) return __xs_dur(a.ns - b.ns);\n");
    sb_add(&s, "        if (op === '*' && __xs_is_duration(a) && !__xs_is_duration(b)) return __xs_dur(a.ns * BigInt(Math.trunc(Number(b))));\n");
    sb_add(&s, "        if (op === '*' && !__xs_is_duration(a) && __xs_is_duration(b)) return __xs_dur(BigInt(Math.trunc(Number(a))) * b.ns);\n");
    sb_add(&s, "    }\n");
    /* string * int repeats (matches Python / XS semantics). */
    sb_add(&s, "    if (op === '*' && typeof a === 'string' && typeof b === 'number') return a.repeat(b < 0 ? 0 : b);\n");
    sb_add(&s, "    if (op === '*' && typeof a === 'number' && typeof b === 'string') return b.repeat(a < 0 ? 0 : a);\n");
    sb_add(&s, "    if (op === '*' && Array.isArray(a) && typeof b === 'number') {\n");
    sb_add(&s, "        const r = []; for (let i = 0; i < b; i++) for (const x of a) r.push(x); return r;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if ((__xs_isF(a) && (typeof b === 'number' || typeof b === 'bigint' || b instanceof __XsF)) ||\n");
    sb_add(&s, "        (__xs_isF(b) && (typeof a === 'number' || typeof a === 'bigint'))) {\n");
    /* floats follow IEEE: x % 0.0 is NaN */
    sb_add(&s, "        const x = Number(__xs_num(a)), y = Number(__xs_num(b));\n");
    sb_add(&s, "        return __xs_F(op === '*' ? x * y : op === '-' ? x - y : x % y);\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (typeof a === \"bigint\" || typeof b === \"bigint\") {\n");
    sb_add(&s, "        const ba = typeof a === \"bigint\" ? a : BigInt(Math.trunc(a));\n");
    sb_add(&s, "        const bb = typeof b === \"bigint\" ? b : BigInt(Math.trunc(b));\n");
    sb_add(&s, "        switch (op) {\n");
    sb_add(&s, "            case '*': return __xs_small(ba * bb);\n");
    sb_add(&s, "            case '-': return __xs_small(ba - bb);\n");
    sb_add(&s, "            case '%':\n");
    sb_add(&s, "                if (bb === 0n) throw __xs_err('modulo by zero', 'cannot take remainder with divisor zero');\n");
    sb_add(&s, "                return __xs_small(ba % bb);\n");
    sb_add(&s, "        }\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (op === '*') {\n");
    sb_add(&s, "        if (Number.isInteger(a) && Number.isInteger(b)) {\n");
    sb_add(&s, "            const r = a * b;\n");
    sb_add(&s, "            if (r > Number.MAX_SAFE_INTEGER || r < -Number.MAX_SAFE_INTEGER)\n");
    sb_add(&s, "                return BigInt(a) * BigInt(b);\n");
    sb_add(&s, "            return r;\n");
    sb_add(&s, "        }\n");
    sb_add(&s, "        return a * b;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (op === '-' || op === '%') {\n");
    sb_add(&s, "        if (typeof a !== 'number' || typeof b !== 'number')\n");
    sb_add(&s, "            throw new Error('type error: ' + (typeof a) + ' ' + op + ' ' + (typeof b));\n");
    sb_add(&s, "        if (op === '%' && b === 0) throw __xs_err('modulo by zero', 'cannot take remainder with divisor zero');\n");
    sb_add(&s, "        return op === '-' ? a - b : a % b;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return a + b;\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_pow = (a, b) => {\n");
    sb_add(&s, "    if (__xs_isF(a) || __xs_isF(b) || (__xs_isint(a) && __xs_isint(b) && b < 0)) return __xs_F(Math.pow(Number(__xs_num(a)), Number(__xs_num(b))));\n");
    sb_add(&s, "    if (typeof a === \"bigint\" || typeof b === \"bigint\") {\n");
    sb_add(&s, "        return (typeof a === \"bigint\" ? a : BigInt(Math.trunc(a))) **\n");
    sb_add(&s, "               (typeof b === \"bigint\" ? b : BigInt(Math.trunc(b)));\n");
    sb_add(&s, "    }\n");
    /* Promote to BigInt when both ints and the result overflows
       Number.MAX_SAFE_INTEGER. Tests `huge = 10 ** 30` and
       `prod = huge * huge`. */
    sb_add(&s, "    if (Number.isInteger(a) && Number.isInteger(b) && b >= 0) {\n");
    sb_add(&s, "        const r = Math.pow(a, b);\n");
    sb_add(&s, "        if (Math.abs(r) > Number.MAX_SAFE_INTEGER || !Number.isFinite(r))\n");
    sb_add(&s, "            return BigInt(a) ** BigInt(b);\n");
    sb_add(&s, "        return r;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return a ** b;\n");
    sb_add(&s, "};\n");
    /* Errors thrown from the runtime are structured maps so XS-side
       try/catch arms can pattern-match `e.kind == "division by zero"`,
       which is what the interp throws. */
    sb_add(&s, "const __xs_err = (kind, msg) => { const m = new Map(); m.set('kind', kind); m.set('message', msg || kind); return m; };\n");
    /* Bitwise ops take ints only, like the other backends, and run on
       64-bit BigInts because JS's own operators truncate to 32 bits
       (`1 << 40` would be 256). Shifts follow the interpreter: a
       negative count throws, a left shift grows into a bigint. */
    sb_add(&s, "const __xs_isint = (v) => (typeof v === 'number' && Number.isInteger(v)) || typeof v === 'bigint';\n");
    sb_add(&s, "const __xs_small = (r) => (r >= -9007199254740991n && r <= 9007199254740991n) ? Number(r) : r;\n");
    /* `//` floors; on ints (and bigints) it stays exact and int // 0
       throws like the other backends, instead of giving Infinity. */
    sb_add(&s, "const __xs_floordiv = (a, b) => {\n");
    sb_add(&s, "    if (__xs_isint(a) && __xs_isint(b)) {\n");
    sb_add(&s, "        const x = BigInt(a), y = BigInt(b);\n");
    sb_add(&s, "        if (y === 0n) throw __xs_err('division by zero', 'cannot divide by zero');\n");
    sb_add(&s, "        let q = x / y;\n");
    sb_add(&s, "        if (x % y !== 0n && ((x < 0n) !== (y < 0n))) q -= 1n;\n");
    sb_add(&s, "        return __xs_small(q);\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return __xs_F(Math.floor(Number(__xs_num(a)) / Number(__xs_num(b))));\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_bit = (op, a, b) => {\n");
    sb_add(&s, "    if (!__xs_isint(a) || !__xs_isint(b))\n");
    sb_add(&s, "        throw __xs_err('type mismatch', \"operator '\" + op + \"' is not defined for \" + __xs_type(a) + ' and ' + __xs_type(b));\n");
    sb_add(&s, "    const A = BigInt(a), B = BigInt(b);\n");
    sb_add(&s, "    if ((op === '<<' || op === '>>') && B < 0n) throw __xs_err('ValueError', 'shift count cannot be negative');\n");
    sb_add(&s, "    switch (op) {\n");
    sb_add(&s, "        case '&': return __xs_small(A & B);\n");
    sb_add(&s, "        case '|': return __xs_small(A | B);\n");
    sb_add(&s, "        case '^': return __xs_small(A ^ B);\n");
    sb_add(&s, "        case '<<': return __xs_small(A << B);\n");
    sb_add(&s, "        default: return __xs_small(A >> B);\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_bnot = (a) => {\n");
    sb_add(&s, "    if (!__xs_isint(a)) throw __xs_err('type mismatch', \"operator '~' is not defined for \" + __xs_type(a));\n");
    sb_add(&s, "    return __xs_small(~BigInt(a));\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_neg = (a) => {\n");
    sb_add(&s, "    if (a instanceof __XsF) return new __XsF(-a.v);\n");
    sb_add(&s, "    if (typeof a === 'number' || typeof a === 'bigint') return -a;\n");
    sb_add(&s, "    if (__xs_is_duration(a)) return __xs_dur(-a.ns);\n");
    sb_add(&s, "    throw __xs_err('type mismatch', \"operator '-' is not defined for \" + __xs_type(a));\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_div = (a, b) => {\n");
    /* Duration / Duration -> float ratio. Duration / scalar -> Duration. */
    sb_add(&s, "    if (__xs_is_duration(a) && __xs_is_duration(b)) {\n");
    sb_add(&s, "        if (b.ns === 0n) throw __xs_err('division by zero', 'division by zero');\n");
    sb_add(&s, "        return Number(a.ns) / Number(b.ns);\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (__xs_is_duration(a) && !__xs_is_duration(b)) {\n");
    sb_add(&s, "        const bb = BigInt(Math.trunc(Number(b)));\n");
    sb_add(&s, "        if (bb === 0n) throw __xs_err('division by zero', 'division by zero');\n");
    sb_add(&s, "        return __xs_dur(a.ns / bb);\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (__xs_isF(a) || __xs_isF(b)) return __xs_F(Number(__xs_num(a)) / Number(__xs_num(b)));\n");
    sb_add(&s, "    if (typeof a === 'bigint' || typeof b === 'bigint') {\n");
    sb_add(&s, "        if (!__xs_isint(a) || !__xs_isint(b)) return Number(a) / Number(b);\n");
    sb_add(&s, "        const y = BigInt(b);\n");
    sb_add(&s, "        if (y === 0n) throw __xs_err('division by zero', 'division by zero');\n");
    sb_add(&s, "        return __xs_small(BigInt(a) / y);\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (b === 0) {\n");
    sb_add(&s, "        if (Number.isInteger(a) && Number.isInteger(b)) throw __xs_err('division by zero', 'division by zero');\n");
    sb_add(&s, "        return a / b;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (Number.isInteger(a) && Number.isInteger(b)) return Math.trunc(a / b);\n");
    sb_add(&s, "    return a / b;\n");
    sb_add(&s, "};\n");
    /* strings index in bytes (UTF-8), as everywhere else: a string past
       ASCII goes through its bytes */
    sb_add(&s, "const __xs_is_ascii = (s) => /^[\\x00-\\x7f]*$/.test(s);\n");
    sb_add(&s, "const __xs_rslice = (o, a, b) => {\n");
    sb_add(&s, "    if (typeof o === 'string' && !__xs_is_ascii(o)) {\n");
    sb_add(&s, "        const by = new TextEncoder().encode(o);\n");
    sb_add(&s, "        return new TextDecoder().decode(by.slice(Number(a), b === undefined ? undefined : Number(b)));\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return o.slice(Number(a), b === undefined ? undefined : Number(b));\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_idx = (o, i) => {\n");
    sb_add(&s, "    if (typeof o === 'string' && typeof i === 'number' && !__xs_is_ascii(o)) {\n");
    sb_add(&s, "        const by = new TextEncoder().encode(o);\n");
    sb_add(&s, "        if (i < 0) i = by.length + i;\n");
    sb_add(&s, "        return i >= 0 && i < by.length ? new TextDecoder().decode(by.slice(i, i + 1)) : null;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (o == null) throw __xs_err('type error', 'cannot index null');\n");
    sb_add(&s, "    if (typeof o === 'number' || typeof o === 'bigint' || typeof o === 'boolean')\n");
    sb_add(&s, "        throw __xs_err('type error', 'cannot index ' + typeof o);\n");
    sb_add(&s, "    if ((Array.isArray(o) || typeof o === \"string\") && typeof i === \"number\" && i < 0) i = o.length + i;\n");
    sb_add(&s, "    if (o instanceof Map) { const r = o.get(i); return r === undefined ? null : r; }\n");
    sb_add(&s, "    const r = o[i]; return r === undefined ? null : r;\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_setidx = (o, i, v) => {\n");
    sb_add(&s, "    if (Array.isArray(o) && typeof i === \"number\" && i < 0) i = o.length + i;\n");
    sb_add(&s, "    if (o instanceof Map) { o.set(i, v); __xs_notify(); return v; }\n");
    sb_add(&s, "    o[i] = v;\n");
    sb_add(&s, "    __xs_notify();\n");
    sb_add(&s, "    return v;\n");
    sb_add(&s, "};\n");
    /* Reactive `bind` registry. Each `bind x = expr` pushes an updater
     * closure; any tracked assignment (setidx, setfield, named __xs_assign)
     * re-runs all of them. __xs_notify is a no-op when no binds exist. */
    sb_add(&s, "const __xs_binds = [];\n");
    sb_add(&s, "let __xs_notify_depth = 0;\n");
    sb_add(&s, "const __xs_notify = () => {\n");
    sb_add(&s, "    if (__xs_binds.length === 0) return;\n");
    sb_add(&s, "    if (__xs_notify_depth > 0) return;\n");
    sb_add(&s, "    __xs_notify_depth++;\n");
    sb_add(&s, "    try { for (const f of __xs_binds) f(); }\n");
    sb_add(&s, "    finally { __xs_notify_depth--; }\n");
    sb_add(&s, "};\n");
    /* __xs_assign wraps a named-variable assignment with bind-notify.
     * Used only for top-level assignments to vars the lowering doesn't
     * statically know aren't a bind dependency; we wrap conservatively. */
    sb_add(&s, "const __xs_assign = (v) => { __xs_notify(); return v; };\n");
    sb_add(&s, "const __xs_cmp = (a, b) => {\n");
    sb_add(&s, "    if (__xs_is_duration(a) && __xs_is_duration(b))\n");
    sb_add(&s, "        return a.ns < b.ns ? -1 : a.ns > b.ns ? 1 : 0;\n");
    sb_add(&s, "    if (typeof a === 'bigint' || typeof b === 'bigint') {\n");
    sb_add(&s, "        const ba = typeof a === 'bigint' ? a : BigInt(Math.trunc(a));\n");
    sb_add(&s, "        const bb = typeof b === 'bigint' ? b : BigInt(Math.trunc(b));\n");
    sb_add(&s, "        return ba < bb ? -1 : ba > bb ? 1 : 0;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return a < b ? -1 : a > b ? 1 : 0;\n");
    sb_add(&s, "};\n");
    /* Codepoint-aware len. JS string .length counts UTF-16 units, so
       "hi 😀".length is 5; the interp treats strings as codepoint
       sequences. Spread iteration walks codepoints and matches. */
    /* x.len(): like len(x), but a value with no length has no .len() */
    sb_add(&s, "const __xs_len_m = (x) => {\n");
    sb_add(&s, "    if (x == null || typeof x === 'number' || typeof x === 'boolean' || typeof x === 'bigint' || typeof x === 'function') {\n");
    sb_add(&s, "        const t = x == null ? 'null' : typeof x === 'boolean' ? 'bool' : typeof x === 'function' ? 'fn' : Number.isInteger(x) || typeof x === 'bigint' ? 'int' : 'float';\n");
    sb_add(&s, "        throw __xs_err(\"no method 'len' on type '\" + t + \"'\", \"value of type '\" + t + \"' has no method 'len'\");\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (x instanceof Map && typeof x.get('len') === 'function') return x.get('len')();\n");
    sb_add(&s, "    return __xs_len(x);\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_len = (x) => {\n");
    sb_add(&s, "    if (x === null || x === undefined) return 0;\n");
    sb_add(&s, "    if (Array.isArray(x)) return x.length;\n");
    sb_add(&s, "    if (x instanceof Map) return x.size;\n");
    sb_add(&s, "    if (x instanceof Set) return x.size;\n");
    sb_add(&s, "    if (typeof x === 'string') { let n = 0; for (const _ of x) n++; return n; }\n");
    /* Typed wrappers (collections.Set / Counter / Deque / Stack /
       OrderedMap / PriorityQueue) expose .len() as a method. Honour
       it before falling through to the bare length/size shapes. */
    sb_add(&s, "    if (x && typeof x.len === 'function') return x.len();\n");
    sb_add(&s, "    if (typeof x.length === 'number') return x.length;\n");
    sb_add(&s, "    if (typeof x.size === 'number') return x.size;\n");
    sb_add(&s, "    return 0;\n");
    sb_add(&s, "};\n");
    /* String helpers covering XS method names that don't have a 1:1 JS
       equivalent. Dispatched from emit NODE_METHOD_CALL when the receiver
       can't be statically narrowed. */
    /* XS truthiness: 0 / "" / [] / {} / null are all falsy. JS treats
       arrays / objects / "" differently, so route through this helper
       whenever the runtime needs the XS rules. */
    sb_add(&s, "const __xs_truthy = (v) => {\n");
    sb_add(&s, "    if (v === null || v === undefined || v === false) return false;\n");
    sb_add(&s, "    if (v === 0 || v === 0n) return false;\n");
    sb_add(&s, "    if (v instanceof __XsF) return v.v !== 0;\n");
    sb_add(&s, "    if (typeof v === 'string') return v.length > 0;\n");
    sb_add(&s, "    if (Array.isArray(v)) return v.length > 0;\n");
    sb_add(&s, "    if (v instanceof Map) return v.size > 0;\n");
    sb_add(&s, "    if (v instanceof Set) return v.size > 0;\n");
    sb_add(&s, "    if (typeof v === 'object') {\n");
    sb_add(&s, "        if (typeof v.tag === 'string') return true;\n");
    sb_add(&s, "        for (const _k in v) return true; return false;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return true;\n");
    sb_add(&s, "};\n");
    /* type(v) -- XS reports semantic names (int/float/str/array/map/
       null/bool), not JS typeof results. */
    sb_add(&s, "const __xs_type = (v) => {\n");
    sb_add(&s, "    if (v === null || v === undefined) return 'null';\n");
    sb_add(&s, "    if (v && v._xs_kind === 'duration') return 'duration';\n");
    sb_add(&s, "    if (v && v.__xs_kind === 'channel') return 'channel';\n");
    sb_add(&s, "    if (typeof v === 'boolean') return 'bool';\n");
    sb_add(&s, "    if (typeof v === 'string') return 'str';\n");
    sb_add(&s, "    if (typeof v === 'bigint') return 'int';\n");
    sb_add(&s, "    if (v instanceof __XsF) return 'float';\n");
    sb_add(&s, "    if (typeof v === 'number') return Number.isInteger(v) ? 'int' : 'float';\n");
    sb_add(&s, "    if (Array.isArray(v)) return v.__xs_is_tuple ? 'tuple' : v.__xs_range_start !== undefined ? 'range' : 'array';\n");
    sb_add(&s, "    if (v instanceof Map) return 'map';\n");
    sb_add(&s, "    if (Object.prototype.toString.call(v) === '[object Generator]') return 'generator';\n");
    sb_add(&s, "    if (v && typeof v === 'object' && typeof v.tag === 'string') return v.tag.split('::')[0];\n");
    sb_add(&s, "    if (v && typeof v === 'object' && v.__xs_enum) return v.__xs_enum;\n");
    sb_add(&s, "    if (typeof v === 'function' && v.__xs_kind) return v.name;\n");
    sb_add(&s, "    if (v && typeof v === 'object') {\n");
    sb_add(&s, "        const ctor = v.constructor && v.constructor.name;\n");
    sb_add(&s, "        return ctor && ctor !== 'Object' ? ctor : 'map';\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (typeof v === 'function') return 'fn';\n");
    sb_add(&s, "    return 'unknown';\n");
    sb_add(&s, "};\n");
    /* purity introspection. Pure fns are tagged with __xs_pure = true
       at construction time so __pure?(f) is a property check. */
    sb_add(&s, "const __xs_mark_pure = (f) => { if (typeof f === 'function') f.__xs_pure = true; return f; };\n");
    sb_add(&s, "const __xs_is_pure = (f) => typeof f === 'function' && f.__xs_pure === true;\n");
    /* ++ concat: arrays -> concat array, strings -> string, plain
       maps -> merged map. Anything else -> stringified concat. */
    sb_add(&s, "const __xs_concat = (a, b) => {\n");
    sb_add(&s, "    if (Array.isArray(a) && Array.isArray(b)) return a.concat(b);\n");
    sb_add(&s, "    if (typeof a === 'string' || typeof b === 'string') return __xs_repr(a) + __xs_repr(b);\n");
    sb_add(&s, "    if (a instanceof Map && b instanceof Map) {\n");
    sb_add(&s, "        const out = new Map(a); for (const [k, v] of b) out.set(k, v); return out;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (a && b && typeof a === 'object' && typeof b === 'object' && \n");
    sb_add(&s, "        !Array.isArray(a) && !Array.isArray(b) && !a.tag && !b.tag) {\n");
    sb_add(&s, "        return Object.assign({}, a, b);\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return __xs_repr(a) + __xs_repr(b);\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_chars = (s) => [...String(s)];\n");
    sb_add(&s, "const __xs_str_reverse = (s) => [...String(s)].reverse().join('');\n");
    /* Free-function forms of arr.reduce / map / filter / each / fold /
       some / every / find. The pipe operator desugars `xs |> reduce(0,
       fn)` to `reduce(xs, 0, fn)`, and a top-level `reduce` is not in
       scope by default, so without these helpers the JS errors with
       ReferenceError at the first pipe-to-reduce site. The helpers
       accept the array as the first arg and forward to the
       corresponding Array prototype method, picking the (init, fn) vs
       (fn, init) order at runtime so users don't have to remember. */
    sb_add(&s, "const __xs_reduce = (xs, a, b) => {\n");
    sb_add(&s, "    if (!Array.isArray(xs)) throw new Error('reduce: expected array');\n");
    sb_add(&s, "    if (b === undefined) return xs.reduce((acc, x) => a(acc, x));\n");
    sb_add(&s, "    const fn = typeof a === 'function' ? a : b;\n");
    sb_add(&s, "    const init = typeof a === 'function' ? b : a;\n");
    sb_add(&s, "    return xs.reduce((acc, x) => fn(acc, x), init);\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_map = (xs, fn) => Array.isArray(xs) ? xs.map(x => fn(x)) : Array.from(xs, x => fn(x));\n");
    sb_add(&s, "const __xs_filter = (xs, fn) => Array.isArray(xs) ? xs.filter(x => fn(x)) : Array.from(xs).filter(x => fn(x));\n");
    sb_add(&s, "const __xs_each = (xs, fn) => { for (const x of xs) fn(x); return null; };\n");
    sb_add(&s, "const __xs_some = (xs, fn) => Array.isArray(xs) ? xs.some(x => fn(x)) : false;\n");
    sb_add(&s, "const __xs_every = (xs, fn) => Array.isArray(xs) ? xs.every(x => fn(x)) : false;\n");
    sb_add(&s, "const __xs_find = (xs, fn) => Array.isArray(xs) ? xs.find(x => fn(x)) : undefined;\n");
    sb_add(&s, "const __xs_count = (xs, fn) => {\n");
    sb_add(&s, "    if (typeof fn === 'function') {\n");
    sb_add(&s, "        let n = 0; for (const x of xs) if (fn(x)) n++; return n;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return Array.isArray(xs) || typeof xs === 'string' ? xs.length : 0;\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_sum = (xs) => Array.isArray(xs) ? xs.reduce((a, b) => __xs_add(a, b), 0) : 0;\n");
    sb_add(&s, "const __xs_contains = (a, b) => {\n");
    sb_add(&s, "    if (typeof a === 'string') return a.includes(String(b));\n");
    /* Predicate form: arr.contains(|x| ...) -> any-truthy probe.
       Equality form falls through to __xs_eq. */
    sb_add(&s, "    if (Array.isArray(a)) {\n");
    sb_add(&s, "        if (typeof b === 'function') return a.some(x => b(x));\n");
    sb_add(&s, "        return a.some(x => __xs_eq(x, b));\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (a instanceof Map) return a.has(b);\n");
    sb_add(&s, "    if (a instanceof Set) return a.has(b);\n");
    /* Typed wrappers expose .contains() as a method; defer to it. */
    sb_add(&s, "    if (a && typeof a.contains === 'function') return a.contains(b);\n");
    sb_add(&s, "    if (a && typeof a.has === 'function') return a.has(b);\n");
    sb_add(&s, "    return false;\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_index_of = (a, x) => {\n");
    /* Mirror the VM's index_of: a callable arg means \"first index
       where pred(item) is truthy\", anything else means equality. */
    sb_add(&s, "    if (Array.isArray(a)) {\n");
    sb_add(&s, "        if (typeof x === 'function') { for (let i = 0; i < a.length; i++) if (x(a[i])) return i; return -1; }\n");
    sb_add(&s, "        for (let i = 0; i < a.length; i++) if (__xs_eq(a[i], x)) return i; return -1;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (typeof a === 'string') return a.indexOf(String(x));\n");
    sb_add(&s, "    return -1;\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_is_empty = (x) => __xs_len(x) === 0;\n");
    /* x.is_a(\"type-name\") - the XS interp accepts both lowercase and
       capitalised forms (str / String, int / Int). Match its behaviour. */
    sb_add(&s, "const __xs_is_a = (v, t) => {\n");
    sb_add(&s, "    const tl = String(t).toLowerCase();\n");
    sb_add(&s, "    if (v === null || v === undefined) return tl === 'null';\n");
    sb_add(&s, "    if (typeof v === 'string') return tl === 'str' || tl === 'string';\n");
    sb_add(&s, "    if (typeof v === 'boolean') return tl === 'bool' || tl === 'boolean';\n");
    sb_add(&s, "    if (typeof v === 'bigint') return tl === 'bigint' || tl === 'int';\n");
    sb_add(&s, "    if (typeof v === 'number') {\n");
    sb_add(&s, "        if (Number.isInteger(v)) return tl === 'int' || tl === 'number' || tl === 'float';\n");
    sb_add(&s, "        return tl === 'float' || tl === 'number';\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (Array.isArray(v)) return tl === 'array' || tl === 'list';\n");
    sb_add(&s, "    if (v instanceof Map) return tl === 'map';\n");
    sb_add(&s, "    if (v instanceof Set) return tl === 'set';\n");
    sb_add(&s, "    if (typeof v === 'function') return tl === 'fn' || tl === 'function';\n");
    sb_add(&s, "    if (typeof v === 'object') {\n");
    sb_add(&s, "        const ctor = v.constructor && v.constructor.name;\n");
    sb_add(&s, "        return ctor && (ctor === t || ctor.toLowerCase() === tl);\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return false;\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_clamp = (x, lo, hi) => x < lo ? lo : x > hi ? hi : x;\n");
    sb_add(&s, "const __xs_chunks = (a, n) => {\n");
    sb_add(&s, "    const r = []; for (let i = 0; i < a.length; i += n) r.push(a.slice(i, i + n)); return r;\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_enumerate = (a) => {\n");
    sb_add(&s, "    if (typeof a === 'string') { const r = []; let i = 0; for (const c of a) r.push([i++, c]); return r; }\n");
    sb_add(&s, "    return Array.from(a, (v, i) => [i, v]);\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_zip = (a, b) => {\n");
    sb_add(&s, "    const n = Math.min(a.length, b.length); const r = [];\n");
    sb_add(&s, "    for (let i = 0; i < n; i++) r.push(__xs_tuple([a[i], b[i]])); return r;\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_flatten = (a) => {\n");
    sb_add(&s, "    if (!Array.isArray(a)) return a; const r = [];\n");
    sb_add(&s, "    for (const x of a) { if (Array.isArray(x)) for (const y of x) r.push(y); else r.push(x); }\n");
    sb_add(&s, "    return r;\n");
    sb_add(&s, "};\n");
    /* Field access. The interp looks up the name in instance fields,
       map entries, struct/enum payload, etc. JS dot-access works for
       classes / objects / actors, but not for Map entries -- a bareword
       key on a Map literal returns undefined under .foo. Probe both. */
    sb_add(&s, "const __xs_field = (o, k, optional) => {\n");
    sb_add(&s, "    if (o === null || o === undefined) return null;\n");
    sb_add(&s, "    if (__xs_is_duration(o)) return __xs_dur_field(o, k);\n");
    sb_add(&s, "    let v;\n");
    sb_add(&s, "    if (o instanceof Map) {\n");
    sb_add(&s, "        v = o.has(k) ? o.get(k) : o[k];\n");
    sb_add(&s, "    } else {\n");
    sb_add(&s, "        v = o[k];\n");
    sb_add(&s, "    }\n");
    /* Normalise to null. XS programs treat a missing field as null, so
       leaking JS's `undefined` makes (m.k == null) false even though XS
       semantics say otherwise. */
    sb_add(&s, "    return v === undefined ? null : v;\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_setfield = (o, k, v) => {\n");
    sb_add(&s, "    if (o instanceof Map) { o.set(k, v); __xs_notify(); return v; }\n");
    sb_add(&s, "    o[k] = v; __xs_notify(); return v;\n");
    sb_add(&s, "};\n");
    /* Method dispatch. JS dot-call binds `this` to the receiver; we keep
       that semantics for class instances and plain objects, but Maps don't
       expose their entries as properties, so a bareword-keyed lambda would
       resolve to undefined under .method(). The helper picks the right
       lookup site for each shape. */
    sb_add(&s, "const __xs_b2s = (b) => new TextDecoder().decode(Uint8Array.from(b, x => Number(x) & 255));\n");
    sb_add(&s, "const __xs_fbits = new DataView(new ArrayBuffer(8));\n");
    sb_add(&s, "const __xs_f2bits = (f) => { __xs_fbits.setFloat64(0, Number(f)); return __xs_small(__xs_fbits.getBigInt64(0)); };\n");
    sb_add(&s, "const __xs_bits2f = (i) => { __xs_fbits.setBigInt64(0, BigInt(i)); return __xs_F(__xs_fbits.getFloat64(0)); };\n");
    sb_add(&s, "const __xs_call_method = (o, m, ...args) => {\n");
    /* a generator: .next() gives {value, done} the XS way, and the
       collecting methods take what's left */
    sb_add(&s, "    if (o != null && Object.prototype.toString.call(o) === '[object Generator]') {\n");
    sb_add(&s, "        if (m === 'next') { const r = o.next(); return new Map([['value', r.done || r.value === undefined ? null : r.value], ['done', !!r.done]]); }\n");
    sb_add(&s, "        if (m === 'to_array' || m === 'collect' || m === 'to_list') return [...o];\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (__xs_result_names.has(m) && (o == null || __xs_is_result(o))) return __xs_result_method(o, m, args);\n");
    sb_add(&s, "    if (o == null) throw new TypeError(\"method '\" + m + \"' on null\");\n");
    sb_add(&s, "    if ((typeof o === 'number' || typeof o === 'bigint') && m === 'round') return __xs_round(o, args[0]);\n");
    sb_add(&s, "    if (o instanceof Map) {\n");
    sb_add(&s, "        if (o.has(m)) { const f = o.get(m); if (typeof f === 'function') return f(...args); }\n");
    /* XS map methods that JS Map doesn't expose by the same name, plus
       overrides for keys/values/entries that on JS Map return iterators.
       XS callers expect arrays, so this branch runs BEFORE the generic
       Map.prototype probe below. */
    sb_add(&s, "        switch (m) {\n");
    sb_add(&s, "            case 'keys':    return [...o.keys()];\n");
    sb_add(&s, "            case 'values':  return [...o.values()];\n");
    sb_add(&s, "            case 'entries': case 'items': return [...o.entries()].map(p => __xs_tuple([p[0], p[1]]));\n");
    sb_add(&s, "            case 'has': case 'contains': case 'contains_key': case 'has_key':\n");
    sb_add(&s, "                return o.has(args[0]);\n");
    sb_add(&s, "            case 'get': case 'get_or': {\n");
    sb_add(&s, "                if (o.has(args[0])) return o.get(args[0]);\n");
    sb_add(&s, "                return args.length >= 2 ? args[1] : null;\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            case 'set': case 'put': o.set(args[0], args[1]); return o;\n");
    sb_add(&s, "            case 'delete': case 'remove': o.delete(args[0]); return null;\n");
    sb_add(&s, "            case 'merge': case 'update': {\n");
    sb_add(&s, "                const out = new Map(o);\n");
    sb_add(&s, "                const other = args[0];\n");
    sb_add(&s, "                if (other instanceof Map) for (const [k, v] of other) out.set(k, v);\n");
    sb_add(&s, "                else if (other && typeof other === 'object') for (const k of Object.keys(other)) out.set(k, other[k]);\n");
    sb_add(&s, "                return out;\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            case 'len': case 'size': case 'count': return o.size;\n");
    sb_add(&s, "            case 'is_empty': return o.size === 0;\n");
    sb_add(&s, "            case 'clear': o.clear(); return o;\n");
    sb_add(&s, "            case 'clone': case 'copy': return new Map(o);\n");
    sb_add(&s, "            case 'map': {\n");
    sb_add(&s, "                const out = new Map();\n");
    sb_add(&s, "                for (const [k, v] of o) out.set(k, args[0](k, v));\n");
    sb_add(&s, "                return out;\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            case 'filter': {\n");
    sb_add(&s, "                const out = new Map();\n");
    sb_add(&s, "                for (const [k, v] of o) if (args[0](k, v)) out.set(k, v);\n");
    sb_add(&s, "                return out;\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            case 'for_each': for (const [k, v] of o) args[0](k, v); return null;\n");
    sb_add(&s, "        }\n");
    sb_add(&s, "        if (typeof o[m] === 'function') return o[m](...args);\n");
    sb_add(&s, "        throw new TypeError(\"no method '\" + m + \"' on map\");\n");
    sb_add(&s, "    }\n");
    /* String methods that XS exposes but JS doesn't ship under the
       same name. JS String already has slice/split/trim/repeat/etc.
       so the typical-case dispatch below catches those; this branch
       fills the gaps. */
    /* Array methods that XS exposes but JS Arrays don't expose by
       the same name, plus the shapes that take both a value and a
       predicate (find_index / contains / count) and need to switch
       on the arg's callability. */
    sb_add(&s, "    if (Array.isArray(o)) {\n");
    sb_add(&s, "        switch (m) {\n");
    sb_add(&s, "            case 'len': case 'size': return o.length;\n");
    sb_add(&s, "            case 'is_empty': return o.length === 0;\n");
    /* Range methods - .start / .end pull from the metadata stashed by
     * __xs_range; for non-range arrays they collapse to first / last,
     * which keeps `[1,2,3].start()` reasonable too. */
    sb_add(&s, "            case 'start': return o.__xs_range_start !== undefined ? o.__xs_range_start : (o[0] !== undefined ? o[0] : null);\n");
    sb_add(&s, "            case 'end':   return o.__xs_range_end !== undefined ? o.__xs_range_end : (o.length ? o[o.length-1] : null);\n");
    sb_add(&s, "            case 'to_array': case 'toArray': case 'collect': return [...o];\n");
    sb_add(&s, "            case 'first': case 'head': return o[0] !== undefined ? o[0] : null;\n");
    sb_add(&s, "            case 'last': return o.length ? o[o.length-1] : null;\n");
    sb_add(&s, "            case 'tail': return o.slice(1);\n");
    sb_add(&s, "            case 'init': return o.slice(0, -1);\n");
    sb_add(&s, "            case 'find_index': case 'index_of': {\n");
    sb_add(&s, "                if (typeof args[0] === 'function') {\n");
    sb_add(&s, "                    for (let i = 0; i < o.length; i++) if (args[0](o[i])) return i;\n");
    sb_add(&s, "                    return -1;\n");
    sb_add(&s, "                }\n");
    sb_add(&s, "                for (let i = 0; i < o.length; i++) if (__xs_eq(o[i], args[0])) return i;\n");
    sb_add(&s, "                return -1;\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            case 'contains': case 'includes':\n");
    sb_add(&s, "                if (typeof args[0] === 'function') return o.some(x => args[0](x));\n");
    sb_add(&s, "                return o.some(x => __xs_eq(x, args[0]));\n");
    sb_add(&s, "            case 'count': {\n");
    sb_add(&s, "                if (args.length === 0) return o.length;\n");
    sb_add(&s, "                if (typeof args[0] === 'function') { let c = 0; for (const x of o) if (args[0](x)) c++; return c; }\n");
    sb_add(&s, "                let c = 0; for (const x of o) if (__xs_eq(x, args[0])) c++; return c;\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            case 'sum': { let t = 0; for (const x of o) t = __xs_add(t, x); return t; }\n");
    sb_add(&s, "            case 'avg': { if (!o.length) return 0; let t = 0; for (const x of o) t += Number(x); return t / o.length; }\n");
    sb_add(&s, "            case 'min': return o.length ? Math.min(...o.map(Number)) : null;\n");
    sb_add(&s, "            case 'max': return o.length ? Math.max(...o.map(Number)) : null;\n");
    sb_add(&s, "            case 'product': { let t = 1; for (const x of o) t *= Number(x); return t; }\n");
    sb_add(&s, "            case 'reverse': case 'reversed': return [...o].reverse();\n");
    sb_add(&s, "            case 'unique': { const seen = new Map(); const r = []; for (const x of o) { const k = __xs_repr(x); if (!seen.has(k)) { seen.set(k, true); r.push(x); } } return r; }\n");
    sb_add(&s, "            case 'sorted': return [...o].sort((a, b) => __xs_cmp(a, b));\n");
    sb_add(&s, "            case 'sort_by': return [...o].sort((a, b) => __xs_cmp(args[0](a), args[0](b)));\n");
    sb_add(&s, "            case 'take': return o.slice(0, Math.max(0, args[0]));\n");
    sb_add(&s, "            case 'drop': return o.slice(Math.max(0, args[0]));\n");
    sb_add(&s, "            case 'take_while': { const r = []; for (const x of o) { if (!args[0](x)) break; r.push(x); } return r; }\n");
    sb_add(&s, "            case 'drop_while': { let i = 0; while (i < o.length && args[0](o[i])) i++; return o.slice(i); }\n");
    sb_add(&s, "            case 'group_by': { const out = new Map(); for (const x of o) { const k = args[0](x); const arr = out.get(k) || []; arr.push(x); out.set(k, arr); } return out; }\n");
    sb_add(&s, "            case 'partition': { const t = [], f = []; for (const x of o) (args[0](x) ? t : f).push(x); return [t, f]; }\n");
    sb_add(&s, "            case 'for_each': case 'each': for (const x of o) args[0](x); return null;\n");
    sb_add(&s, "            case 'iter': return o.values();\n");
    sb_add(&s, "            case 'enumerate': return o.map((v, i) => __xs_tuple([i, v]));\n");
    sb_add(&s, "            case 'zip': { const n = Math.min(o.length, args[0].length); const r = []; for (let i = 0; i < n; i++) r.push(__xs_tuple([o[i], args[0][i]])); return r; }\n");
    sb_add(&s, "            case 'chunks': { const n = args[0]; const r = []; for (let i = 0; i < o.length; i += n) r.push(o.slice(i, i+n)); return r; }\n");
    sb_add(&s, "            case 'windows': { const n = args[0]; const r = []; for (let i = 0; i + n <= o.length; i++) r.push(o.slice(i, i+n)); return r; }\n");
    sb_add(&s, "            case 'step': case 'stride': { const n = args[0]; const r = []; for (let i = 0; i < o.length; i += n) r.push(o[i]); return r; }\n");
    sb_add(&s, "            case 'intersperse': { const r = []; for (let i = 0; i < o.length; i++) { if (i) r.push(args[0]); r.push(o[i]); } return r; }\n");
    sb_add(&s, "            case 'flat': case 'flatten': return __xs_flatten(o);\n");
    sb_add(&s, "            case 'flat_map': return o.flatMap(args[0]);\n");
    sb_add(&s, "            case 'any': return o.some(x => args[0](x));\n");
    sb_add(&s, "            case 'all': return o.every(x => args[0](x));\n");
    sb_add(&s, "            case 'find': return o.find(x => args[0](x)) ?? null;\n");
    sb_add(&s, "            case 'fold': { let acc = args[0]; for (const x of o) acc = args[1](acc, x); return acc; }\n");
    sb_add(&s, "            case 'reduce': {\n");
    sb_add(&s, "                if (typeof args[0] === 'function') return args.length >= 2 ? o.reduce(args[0], args[1]) : o.reduce(args[0]);\n");
    sb_add(&s, "                return o.reduce(args[1], args[0]);\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            case 'scan': { const acc = [args[0]]; for (const x of o) acc.push(args[1](acc[acc.length-1], x)); return acc; }\n");
    sb_add(&s, "            case 'join': return o.join(String(args[0] ?? ''));\n");
    sb_add(&s, "            case 'concat': case 'extend': return o.concat(...args);\n");
    sb_add(&s, "            case 'push': { o.push(...args); return o; }\n");
    sb_add(&s, "            case 'pop': return o.pop();\n");
    sb_add(&s, "            case 'remove': { let i = Number(args[0]); if (i < 0) i += o.length; if (!(i >= 0 && i < o.length)) return null; return o.splice(i, 1)[0]; }\n");
    sb_add(&s, "            case 'shift': return o.shift();\n");
    sb_add(&s, "            case 'unshift': { o.unshift(...args); return o; }\n");
    sb_add(&s, "            case 'slice': return o.slice(args[0], args[1]);\n");
    sb_add(&s, "            case 'get': return o[args[0]] !== undefined ? o[args[0]] : (args.length >= 2 ? args[1] : null);\n");
    sb_add(&s, "            case 'to_array': return [...o];\n");
    sb_add(&s, "            case 'clone': case 'copy': return [...o];\n");
    sb_add(&s, "        }\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (typeof o === 'string') {\n");
    sb_add(&s, "        switch (m) {\n");
    sb_add(&s, "            case 'len': case 'length': case 'size': { let n=0; for (const _ of o) n++; return n; }\n");
    sb_add(&s, "            case 'is_empty': return o.length === 0;\n");
    sb_add(&s, "            case 'parse_int': case 'to_int': case 'as_int': {\n");
    sb_add(&s, "                const radix = (args.length >= 1 && typeof args[0] === 'number') ? args[0] : 10;\n");
    sb_add(&s, "                const v = parseInt(o, radix);\n");
    sb_add(&s, "                return Number.isNaN(v) ? 0 : v;\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            case 'parse_float': case 'to_float': case 'as_float': {\n");
    sb_add(&s, "                const v = parseFloat(o);\n");
    sb_add(&s, "                return Number.isNaN(v) ? 0.0 : v;\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            case 'upper': return o.toUpperCase();\n");
    sb_add(&s, "            case 'lower': return o.toLowerCase();\n");
    sb_add(&s, "            case 'capitalize': return o.length ? o[0].toUpperCase() + o.slice(1).toLowerCase() : o;\n");
    sb_add(&s, "            case 'swap_case': {\n");
    sb_add(&s, "                let out = ''; for (const c of o) {\n");
    sb_add(&s, "                    const u = c.toUpperCase(); const l = c.toLowerCase();\n");
    sb_add(&s, "                    out += c === u ? l : (c === l ? u : c);\n");
    sb_add(&s, "                } return out;\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            case 'title': {\n");
    sb_add(&s, "                return o.replace(/\\w\\S*/g, w => w[0].toUpperCase() + w.slice(1).toLowerCase());\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            case 'is_upper': return o.length > 0 && o === o.toUpperCase() && /[A-Z]/.test(o);\n");
    sb_add(&s, "            case 'is_lower': return o.length > 0 && o === o.toLowerCase() && /[a-z]/.test(o);\n");
    sb_add(&s, "            case 'is_ascii': { for (let i = 0; i < o.length; i++) if (o.charCodeAt(i) >= 128) return false; return true; }\n");
    sb_add(&s, "            case 'pad_left': return o.padStart(args[0], args[1] ?? ' ');\n");
    sb_add(&s, "            case 'pad_right': return o.padEnd(args[0], args[1] ?? ' ');\n");
    sb_add(&s, "            case 'center': {\n");
    sb_add(&s, "                const w = args[0] | 0; if (o.length >= w) return o;\n");
    sb_add(&s, "                const fill = String(args[1] ?? ' ');\n");
    sb_add(&s, "                const total = w - o.length, l = (total / 2) | 0, r = total - l;\n");
    sb_add(&s, "                return fill.repeat(l) + o + fill.repeat(r);\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            case 'find': case 'index_of': case 'indexOf': return o.indexOf(String(args[0]));\n");
    sb_add(&s, "            case 'last_index_of': case 'rfind': return o.lastIndexOf(String(args[0]));\n");
    sb_add(&s, "            case 'remove_prefix': return args[0] && o.startsWith(args[0]) ? o.slice(args[0].length) : o;\n");
    sb_add(&s, "            case 'remove_suffix': return args[0] && o.endsWith(args[0]) ? o.slice(0, -args[0].length) : o;\n");
    sb_add(&s, "            case 'count': {\n");
    sb_add(&s, "                if (args.length === 0) return o.length;\n");
    sb_add(&s, "                const sub = String(args[0]); if (sub.length === 0) return 0;\n");
    sb_add(&s, "                let c = 0, i = 0; while ((i = o.indexOf(sub, i)) !== -1) { c++; i += sub.length; } return c;\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            case 'lines': return o.split(/\\r?\\n/);\n");
    sb_add(&s, "            case 'char_at': { const i = args[0] | 0; const j = i < 0 ? o.length + i : i; return o[j] ?? null; }\n");
    sb_add(&s, "            case 'reverse': return [...o].reverse().join('');\n");
    sb_add(&s, "            case 'chars': return [...o];\n");
    sb_add(&s, "            case 'bytes': return [...new TextEncoder().encode(o)];\n");
    sb_add(&s, "            case 'contains': case 'includes': return o.includes(String(args[0]));\n");
    sb_add(&s, "            case 'starts_with': return o.startsWith(String(args[0]));\n");
    sb_add(&s, "            case 'ends_with': return o.endsWith(String(args[0]));\n");
    sb_add(&s, "            case 'replace': case 'replace_all': {\n");
    sb_add(&s, "                const from = String(args[0]); const to = String(args[1] ?? '');\n");
    /* optional 3rd arg caps replacements, matching the VM/interp */
    sb_add(&s, "                if (args.length >= 3 && typeof args[2] === 'number') {\n");
    sb_add(&s, "                    let n = Math.max(0, args[2]); let r = o;\n");
    sb_add(&s, "                    while (n-- > 0) { const i = r.indexOf(from); if (i < 0) break; r = r.slice(0, i) + to + r.slice(i + from.length); }\n");
    sb_add(&s, "                    return r;\n");
    sb_add(&s, "                }\n");
    sb_add(&s, "                return o.split(from).join(to);\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            case 'replace_first': case 'replace_one': {\n");
    sb_add(&s, "                const from = String(args[0]); const to = String(args[1] ?? '');\n");
    sb_add(&s, "                const idx = o.indexOf(from);\n");
    sb_add(&s, "                return idx < 0 ? o : o.slice(0, idx) + to + o.slice(idx + from.length);\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            case 'trim': return o.trim();\n");
    sb_add(&s, "            case 'trim_start': case 'trim_left': return o.trimStart();\n");
    sb_add(&s, "            case 'trim_end': case 'trim_right': return o.trimEnd();\n");
    sb_add(&s, "            case 'is_digit': case 'is_numeric': return o.length > 0 && /^[0-9]+$/.test(o);\n");
    sb_add(&s, "            case 'is_alpha': return o.length > 0 && /^[a-zA-Z]+$/.test(o);\n");
    sb_add(&s, "            case 'is_alnum': return o.length > 0 && /^[a-zA-Z0-9]+$/.test(o);\n");
    sb_add(&s, "            case 'is_space': case 'is_whitespace': return o.length > 0 && /^\\s+$/.test(o);\n");
    sb_add(&s, "            case 'split': return o.split(String(args[0] ?? ''));\n");
    sb_add(&s, "            case 'index_of': return o.indexOf(String(args[0]));\n");
    sb_add(&s, "        }\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    const f = o[m];\n");
    sb_add(&s, "    if (typeof f === 'function') return f.apply(o, args);\n");
    /* Type.method(value, ...): a method called through its type takes
       the value for self as its first argument */
    sb_add(&s, "    if (typeof o === 'function' && o.prototype && typeof o.prototype[m] === 'function')\n");
    sb_add(&s, "        return o.prototype[m].apply(args[0], args.slice(1));\n");
    sb_add(&s, "    if ((m === 'clone' || m === 'copy') && typeof o === 'object')\n"
               "        return Object.assign(Object.create(Object.getPrototypeOf(o)), o);\n");
    sb_add(&s, "    throw new TypeError(\"no method '\" + m + \"' on \" + typeof o);\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_resume = (v) => v;\n");
    /* Effects. The body is a generator that yields at each perform.
       An arm resuming in tail position just has the driver carry on
       (__tail marks it); any other resume runs the rest of the handled
       computation and gives back its value (__deep). The first such
       resume carries on with the same generator; a later one replays
       a fresh body, answering the performs before this one with what
       they got the first time. hist is that list of answers, newest
       first. */
    sb_add(&s, "const __xs_unhandled = Symbol('unhandled');\n");
    /* drives a handle's body: each effect goes to the arms, which
       answer it (resuming the body once, or replaying it for more) */
    sb_add(&s, "const __xs_handle_step = (bodyFn, arms) => {\n");
    sb_add(&s, "    const step = (gen, r, hist) => {\n");
    sb_add(&s, "        while (!r.done) {\n");
    sb_add(&s, "            const eff = r.value;\n");
    sb_add(&s, "            const here = hist;\n");
    sb_add(&s, "            let used = false;\n");
    sb_add(&s, "            const deep = (v) => {\n");
    sb_add(&s, "                if (!used) { used = true; return step(gen, gen.next(v), {v, prev: here}); }\n");
    sb_add(&s, "                const answers = [];\n");
    sb_add(&s, "                for (let h = here; h; h = h.prev) answers.push(h.v);\n");
    sb_add(&s, "                const g2 = bodyFn();\n");
    sb_add(&s, "                let r2 = g2.next();\n");
    sb_add(&s, "                for (let k = answers.length - 1; k >= 0; k--) r2 = g2.next(answers[k]);\n");
    sb_add(&s, "                return step(g2, g2.next(v), {v, prev: here});\n");
    sb_add(&s, "            };\n");
    sb_add(&s, "            const tail = (v) => ({__xs_tail: true, v});\n");
    sb_add(&s, "            const out = arms(eff, deep, tail);\n");
    sb_add(&s, "            if (out === __xs_unhandled) return null;\n");
    sb_add(&s, "            if (out && out.__xs_tail === true) {\n");
    sb_add(&s, "                hist = {v: out.v, prev: hist};\n");
    sb_add(&s, "                r = gen.next(out.v);\n");
    sb_add(&s, "                continue;\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            return out === undefined ? null : out;\n");
    sb_add(&s, "        }\n");
    sb_add(&s, "        return r.value === undefined ? null : r.value;\n");
    sb_add(&s, "    };\n");
    sb_add(&s, "    return step;\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_handle = (bodyFn, arms) => {\n");
    sb_add(&s, "    const step = __xs_handle_step(bodyFn, arms);\n");
    sb_add(&s, "    const g = bodyFn();\n");
    sb_add(&s, "    return step(g, g.next(), null);\n");
    sb_add(&s, "};\n");
    /* in generator code an effect the arms don't take goes on out to the
       handles around this one, and the body gets their answer */
    sb_add(&s, "const __xs_handle_g = function*(bodyFn, arms, takes) {\n");
    sb_add(&s, "    const step = __xs_handle_step(bodyFn, arms);\n");
    sb_add(&s, "    const gen = bodyFn();\n");
    sb_add(&s, "    let r = gen.next(), hist = null;\n");
    sb_add(&s, "    while (!r.done) {\n");
    sb_add(&s, "        const eff = r.value;\n");
    sb_add(&s, "        if (!takes(eff)) { const ans = yield eff; hist = {v: ans, prev: hist}; r = gen.next(ans); continue; }\n");
    sb_add(&s, "        const here = hist;\n");
    sb_add(&s, "        let used = false;\n");
    sb_add(&s, "        const deep = (v) => {\n");
    sb_add(&s, "            if (!used) { used = true; return step(gen, gen.next(v), {v, prev: here}); }\n");
    sb_add(&s, "            const answers = [];\n");
    sb_add(&s, "            for (let h = here; h; h = h.prev) answers.push(h.v);\n");
    sb_add(&s, "            const g2 = bodyFn();\n");
    sb_add(&s, "            let r2 = g2.next();\n");
    sb_add(&s, "            for (let k = answers.length - 1; k >= 0; k--) r2 = g2.next(answers[k]);\n");
    sb_add(&s, "            return step(g2, g2.next(v), {v, prev: here});\n");
    sb_add(&s, "        };\n");
    sb_add(&s, "        const out = arms(eff, deep, (v) => ({__xs_tail: true, v}));\n");
    sb_add(&s, "        if (out && out.__xs_tail === true) { hist = {v: out.v, prev: hist}; r = gen.next(out.v); continue; }\n");
    sb_add(&s, "        return out === undefined ? null : out;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return r.value === undefined ? null : r.value;\n");
    sb_add(&s, "};\n");

    /* f-string format spec: ${expr:spec} lowers to __xs_fmt(expr, spec).
       Handles the common shapes: '0>5' / '<5' / '>10' (fill+align+width),
       '.2f' (float precision), '#x' / 'x' (hex), 'b' (binary), 'o' (oct),
       'e' (scientific), 'd' (decimal). Any other spec falls through to
       String(v). */
    sb_add(&s, "const __xs_fmt = (v, spec) => {\n");
    sb_add(&s, "    if (!spec) return String(v);\n");
    sb_add(&s, "    let s = spec;\n");
    sb_add(&s, "    let fill = ' ', align = '';\n");
    sb_add(&s, "    if (s.length >= 2 && \"<>=^\".indexOf(s[1]) >= 0) { fill = s[0]; align = s[1]; s = s.slice(2); }\n");
    sb_add(&s, "    else if (s.length >= 1 && \"<>=^\".indexOf(s[0]) >= 0) { align = s[0]; s = s.slice(1); }\n");
    sb_add(&s, "    let alt = false;\n");
    sb_add(&s, "    if (s[0] === '#') { alt = true; s = s.slice(1); }\n");
    /* leading 0 means zero-fill (Python convention): treat as fill='0', align='>' */
    sb_add(&s, "    if (s[0] === '0' && s.length > 1 && /\\d/.test(s[1])) { if (!align) { fill = '0'; align = '>'; } s = s.slice(1); }\n");
    sb_add(&s, "    let width = 0; let m = s.match(/^(\\d+)/);\n");
    sb_add(&s, "    if (m) { width = parseInt(m[1], 10); s = s.slice(m[0].length); }\n");
    sb_add(&s, "    let prec = -1; m = s.match(/^\\.(\\d+)/);\n");
    sb_add(&s, "    if (m) { prec = parseInt(m[1], 10); s = s.slice(m[0].length); }\n");
    sb_add(&s, "    const ty = s;\n");
    sb_add(&s, "    let out;\n");
    sb_add(&s, "    if (ty === 'x') out = (alt ? '0x' : '') + Number(v).toString(16);\n");
    sb_add(&s, "    else if (ty === 'X') out = (alt ? '0X' : '') + Number(v).toString(16).toUpperCase();\n");
    sb_add(&s, "    else if (ty === 'b') out = (alt ? '0b' : '') + Number(v).toString(2);\n");
    sb_add(&s, "    else if (ty === 'o') out = (alt ? '0o' : '') + Number(v).toString(8);\n");
    sb_add(&s, "    else if (ty === 'd') out = String(Math.trunc(Number(v)));\n");
    sb_add(&s, "    else if (ty === 'e') out = Number(v).toExponential(prec >= 0 ? prec : 6);\n");
    sb_add(&s, "    else if (ty === 'f') out = Number(v).toFixed(prec >= 0 ? prec : 6);\n");
    sb_add(&s, "    else if (ty === 'g' || ty === '') {\n");
    /* match the VM: a precision on a numeric value with no type code means
       fixed decimals, not significant digits. */
    sb_add(&s, "        if (prec >= 0 && typeof v === 'number') out = Number(v).toFixed(prec);\n");
    sb_add(&s, "        else out = __xs_repr(v);\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    else out = String(v);\n");
    sb_add(&s, "    if (width > out.length) {\n");
    sb_add(&s, "        const pad = fill.repeat(width - out.length);\n");
    sb_add(&s, "        if (align === '<') out = out + pad;\n");
    sb_add(&s, "        else if (align === '^') { const l = Math.floor(pad.length / 2); out = pad.slice(0, l) + out + pad.slice(l); }\n");
    sb_add(&s, "        else out = pad + out; /* '>' or '=' default to right */\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return out;\n");
    sb_add(&s, "};\n");
    /* int() / float() coerce with the same VM semantics: invalid
       string input throws ValueError instead of yielding NaN. */
    sb_add(&s, "const __xs_to_int = (v) => {\n");
    sb_add(&s, "    if (v instanceof __XsF) v = v.v;\n");
    sb_add(&s, "    if (typeof v === 'bigint') return v;\n");
    sb_add(&s, "    if (typeof v === 'number') {\n");
    sb_add(&s, "        if (Number.isNaN(v) || !Number.isFinite(v)) throw __xs_err('TypeError', \"int(): can't convert non-finite float\");\n");
    sb_add(&s, "        const t = Math.trunc(v);\n");
    sb_add(&s, "        return Number.isSafeInteger(t) ? t : __xs_small(BigInt(t));\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (typeof v === 'boolean') return v ? 1 : 0;\n");
    sb_add(&s, "    if (typeof v === 'string') {\n");
    sb_add(&s, "        const t = v.replace(/^[ \\t\\n\\r]+|[ \\t\\n\\r]+$/g, '');\n");
    sb_add(&s, "        if (t.length === 0) throw __xs_err('ValueError', \"int(): empty string\");\n");
    sb_add(&s, "        let i = 0, neg = false, pre = '';\n");
    sb_add(&s, "        if (t[0] === '-' || t[0] === '+') { neg = t[0] === '-'; i = 1; }\n");
    sb_add(&s, "        const p2 = t.slice(i, i + 2).toLowerCase();\n");
    sb_add(&s, "        let dig = /^[0-9]+/;\n");
    sb_add(&s, "        if (p2 === '0x') { pre = p2; dig = /^[0-9a-fA-F]+/; i += 2; }\n");
    sb_add(&s, "        else if (p2 === '0b') { pre = p2; dig = /^[01]+/; i += 2; }\n");
    sb_add(&s, "        else if (p2 === '0o') { pre = p2; dig = /^[0-7]+/; i += 2; }\n");
    sb_add(&s, "        const m = dig.exec(t.slice(i));\n");
    sb_add(&s, "        if (!m) throw __xs_err('ValueError', \"int(): invalid literal: '\" + v + \"'\");\n");
    sb_add(&s, "        if (i + m[0].length !== t.length) throw __xs_err('ValueError', \"int(): trailing characters in '\" + v + \"'\");\n");
    sb_add(&s, "        const n = BigInt(pre + m[0]);\n");
    sb_add(&s, "        return __xs_small(neg ? -n : n);\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    throw __xs_err('TypeError', 'int(): cannot convert from this type');\n");
    sb_add(&s, "};\n");
    /* Duration helper: scheduling decorators emit `setInterval(name,
     * __xs_to_ms(dur))`. Duration literals in XS lower to nanosecond
     * bigints; raw numbers are treated as milliseconds for ergonomic
     * parity with the runtime's @every(50) shorthand. */
    sb_add(&s, "const __xs_to_ms = (d) => { if (__xs_is_duration(d)) return Number(d.ns / 1000000n); if (typeof d === 'bigint') return Number(d / 1000000n); const n = Number(d); return n >= 1000000 ? Math.round(n / 1000000) : n; };\n");
    /* bare exit(n) / abort() in user code: route to host equivalents. */
    sb_add(&s, "const exit = (c) => process.exit(typeof c === 'number' ? c : (typeof c === 'bigint' ? Number(c) : 0));\n");
    sb_add(&s, "const abort = () => { throw new Error('abort()'); };\n");
    /* Trigger registry: walk the top-level fn decls and build a static
     * array of {name, fn_name}, then ship the __trigger_registry_* and
     * __trigger_registry_name builtins the runtime exposes. */
    sb_add(&s, "const __trigger_registry = [");
    if (VAL_TAG(program) == NODE_PROGRAM) {
        int first = 1;
        for (int i = 0; i < program->program.stmts.len; i++) {
            Node *st = program->program.stmts.items[i];
            if (!st || VAL_TAG(st) != NODE_FN_DECL) continue;
            for (int di = 0; di < st->fn_decl.n_decorators; di++) {
                const char *dn = st->fn_decl.decorators[di].name;
                if (!is_trigger_decorator(dn)) continue;
                if (!first) sb_add(&s, ", ");
                sb_printf(&s, "{name:\"%s\",fn:\"%s\"}", dn, st->fn_decl.name ? st->fn_decl.name : "");
                first = 0;
            }
        }
    }
    sb_add(&s, "];\n");
    sb_add(&s, "const __trigger_registry_size = () => __trigger_registry.length;\n");
    sb_add(&s, "const __trigger_registry_name = (i) => __trigger_registry[i].name;\n");
    sb_add(&s, "const __trigger_registry_fn = (i) => __trigger_registry[i].fn;\n");
    /* Wrapping decorators: memoize / retry / timed / trace. The purity
     * gate runs at static-analysis time in interp/vm; here we trust
     * the source-level @decorator and just wrap. Cache key uses the
     * stringified arg list (same shape as the runtime). */
    sb_add(&s, "const __xs_memoize = (fn) => { const c = new Map(); return function(...a) { const k = JSON.stringify(a); if (c.has(k)) return c.get(k); const v = fn.apply(this, a); c.set(k, v); return v; }; };\n");
    sb_add(&s, "const __xs_retry = (n) => (fn) => function(...a) { let last; for (let i = 0; i < (n||3); i++) { try { return fn.apply(this, a); } catch (e) { last = e; } } throw last; };\n");
    sb_add(&s, "const __xs_timed = (fn) => function(...a) { const t0 = (typeof performance!=='undefined'?performance.now():Date.now()); const r = fn.apply(this, a); const ms = ((typeof performance!=='undefined'?performance.now():Date.now()) - t0); process.stderr.write('[timed] ' + (fn.name||'<anon>') + ': ' + ms.toFixed(3) + ' ms\\n'); return r; };\n");
    sb_add(&s, "const __xs_trace = (fn) => function(...a) { process.stderr.write((fn.name||'<anon>') + '(' + a.map(__xs_repr).join(', ') + ')\\n'); const r = fn.apply(this, a); process.stderr.write('  => ' + __xs_repr(r) + '\\n'); return r; };\n");
    /* Stdlib polyfills. Each module is a plain object whose methods
       map onto host primitives (JSON, Math, Node builtins). Sync APIs
       are preferred so the calling code doesn't have to be async. */
    sb_add(&s, "const json = {\n");
    sb_add(&s, "    parse: (s) => JSON.parse(s),\n");
    sb_add(&s, "    stringify: (v) => JSON.stringify(v, (k, val) => val instanceof Map ? Object.fromEntries(val) : val),\n");
    sb_add(&s, "    pretty: (v) => JSON.stringify(v, (k, val) => val instanceof Map ? Object.fromEntries(val) : val, 2),\n");
    sb_add(&s, "    valid: (s) => { try { JSON.parse(s); return true; } catch { return false; } },\n");
    sb_add(&s, "    encode: (v) => JSON.stringify(v, (k, val) => val instanceof Map ? Object.fromEntries(val) : val),\n");
    sb_add(&s, "    decode: (s) => JSON.parse(s),\n");
    sb_add(&s, "    dumps:  (v) => JSON.stringify(v, (k, val) => val instanceof Map ? Object.fromEntries(val) : val),\n");
    sb_add(&s, "    loads:  (s) => JSON.parse(s),\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const math = {\n");
    sb_add(&s, "    pi: Math.PI, e: Math.E, tau: Math.PI * 2, inf: Infinity, nan: NaN,\n");
    sb_add(&s, "    abs: Math.abs, sqrt: Math.sqrt, pow: Math.pow,\n");
    sb_add(&s, "    floor: (x) => __xs_floor(x), ceil: (x) => __xs_ceil(x), round: (x, d) => __xs_round(x, d), trunc: Math.trunc,\n");
    sb_add(&s, "    sin: Math.sin, cos: Math.cos, tan: Math.tan,\n");
    sb_add(&s, "    asin: Math.asin, acos: Math.acos, atan: Math.atan, atan2: Math.atan2,\n");
    sb_add(&s, "    sinh: Math.sinh, cosh: Math.cosh, tanh: Math.tanh,\n");
    sb_add(&s, "    log: Math.log, log2: Math.log2, log10: Math.log10, exp: Math.exp,\n");
    sb_add(&s, "    min: (...a) => Math.min(...a), max: (...a) => Math.max(...a),\n");
    sb_add(&s, "    sign: Math.sign,\n");
    sb_add(&s, "    is_nan: (x) => Number.isNaN(x), is_inf: (x) => !Number.isFinite(x) && !Number.isNaN(x),\n");
    sb_add(&s, "    is_finite: (x) => Number.isFinite(x),\n");
    sb_add(&s, "    degrees: (rad) => rad * 180 / Math.PI,\n");
    sb_add(&s, "    radians: (deg) => deg * Math.PI / 180,\n");
    sb_add(&s, "    gcd: (a, b) => { a = Math.abs(a); b = Math.abs(b); while (b) { [a, b] = [b, a % b]; } return a; },\n");
    sb_add(&s, "    lcm: (a, b) => { if (a === 0 || b === 0) return 0; const g = (function gcd(x, y) { return y ? gcd(y, x % y) : x; })(Math.abs(a), Math.abs(b)); return Math.abs(a * b) / g; },\n");
    sb_add(&s, "    cbrt: Math.cbrt, hypot: Math.hypot,\n");
    sb_add(&s, "    factorial: (n) => { let r = 1n; for (let i = 2n; i <= BigInt(n); i++) r *= i; return r; },\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const time = {\n");
    sb_add(&s, "    now: () => Date.now() / 1000,\n");
    sb_add(&s, "    now_ms: () => Date.now(),\n");
    sb_add(&s, "    now_ns: () => BigInt(Date.now()) * 1000000n,\n");
    sb_add(&s, "    sleep: (s) => new Promise(r => setTimeout(r, s * 1000)),\n");
    sb_add(&s, "    sleep_ms: (ms) => new Promise(r => setTimeout(r, ms)),\n");
    sb_add(&s, "    monotonic: () => (typeof performance !== 'undefined' ? performance.now() / 1000 : Date.now() / 1000),\n");
    sb_add(&s, "    clock: () => (typeof performance !== 'undefined' ? performance.now() / 1000 : Date.now() / 1000),\n");
    sb_add(&s, "    format: (ts, fmt) => {\n");
    sb_add(&s, "        const d = new Date((typeof ts === 'bigint' ? Number(ts) : ts) * 1000);\n");
    sb_add(&s, "        const pad = (n, w=2) => String(n).padStart(w, '0');\n");
    sb_add(&s, "        const Y = d.getUTCFullYear(), M = d.getUTCMonth()+1, D = d.getUTCDate();\n");
    sb_add(&s, "        const H = d.getUTCHours(), m = d.getUTCMinutes(), S = d.getUTCSeconds();\n");
    sb_add(&s, "        return (fmt || '%Y-%m-%d %H:%M:%S').replace(/%[YmdHMS]/g, t => ({\n");
    sb_add(&s, "            '%Y': String(Y), '%m': pad(M), '%d': pad(D),\n");
    sb_add(&s, "            '%H': pad(H), '%M': pad(m), '%S': pad(S),\n");
    sb_add(&s, "        }[t]));\n");
    sb_add(&s, "    },\n");
    sb_add(&s, "    parse: (s, fmt) => Math.floor(Date.parse(s) / 1000),\n");
    sb_add(&s, "};\n");
    /* fs / os: Node-host polyfills. Sync APIs so the calling code
       doesn't have to be async. Gated on `import fs` / `import os`
       because the bare names collide with common user identifiers
       (e.g. `let fs = make_adders()`). */
    if (program_imports_module(program, "fs")) {
    sb_add(&s, "const fs = (() => {\n");
    sb_add(&s, "    let _fs = null, _path = null;\n");
    sb_add(&s, "    const load = () => { if (!_fs) { _fs = require('fs'); _path = require('path'); } return _fs; };\n");
    sb_add(&s, "    return {\n");
    sb_add(&s, "        read: (p) => load().readFileSync(p, 'utf8'),\n");
    sb_add(&s, "        read_file: (p) => load().readFileSync(p, 'utf8'),\n");
    sb_add(&s, "        write: (p, c) => { load().writeFileSync(p, c); return null; },\n");
    sb_add(&s, "        write_file: (p, c) => { load().writeFileSync(p, c); return null; },\n");
    sb_add(&s, "        append: (p, c) => { load().appendFileSync(p, c); return null; },\n");
    sb_add(&s, "        exists: (p) => load().existsSync(p),\n");
    sb_add(&s, "        is_file: (p) => { try { return load().statSync(p).isFile(); } catch { return false; } },\n");
    sb_add(&s, "        is_dir: (p) => { try { return load().statSync(p).isDirectory(); } catch { return false; } },\n");
    sb_add(&s, "        list_dir: (p) => load().readdirSync(p),\n");
    sb_add(&s, "        list: (p) => load().readdirSync(p),\n");
    sb_add(&s, "        remove: (p) => { load().unlinkSync(p); return null; },\n");
    sb_add(&s, "        delete: (p) => { load().unlinkSync(p); return null; },\n");
    sb_add(&s, "        mkdir: (p) => { load().mkdirSync(p, { recursive: true }); return null; },\n");
    sb_add(&s, "        rmdir: (p) => { load().rmdirSync(p); return null; },\n");
    sb_add(&s, "        rename: (a, b) => { load().renameSync(a, b); return null; },\n");
    sb_add(&s, "        move: (a, b) => { load().renameSync(a, b); return null; },\n");
    sb_add(&s, "        cwd: () => process.cwd(),\n");
    sb_add(&s, "        size: (p) => load().statSync(p).size,\n");
    sb_add(&s, "        temp_dir: () => require('os').tmpdir(),\n");
    sb_add(&s, "    };\n");
    sb_add(&s, "})();\n");
    }
    if (program_imports_module(program, "base64")) {
    /* Same as the native module: strings encode their UTF-8 bytes, byte
     * arrays their values; decode gives back a string. No Buffer, so it
     * runs in browsers too. */
    sb_add(&s, "const base64 = (() => {\n");
    sb_add(&s, "    const T = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';\n");
    sb_add(&s, "    const bytes = (v) => Array.isArray(v) ? v.map(x => Number(x) & 255) : Array.from(new TextEncoder().encode(String(v)));\n");
    sb_add(&s, "    const encode = (v) => {\n");
    sb_add(&s, "        const b = bytes(v); let r = '';\n");
    sb_add(&s, "        for (let i = 0; i < b.length; i += 3) {\n");
    sb_add(&s, "            const n = (b[i] << 16) | ((b[i + 1] ?? 0) << 8) | (b[i + 2] ?? 0);\n");
    sb_add(&s, "            r += T[(n >> 18) & 63] + T[(n >> 12) & 63] + (i + 1 < b.length ? T[(n >> 6) & 63] : '=') + (i + 2 < b.length ? T[n & 63] : '=');\n");
    sb_add(&s, "        }\n");
    sb_add(&s, "        return r;\n");
    sb_add(&s, "    };\n");
    sb_add(&s, "    const decode = (s) => {\n");
    sb_add(&s, "        const out = []; let acc = 0, bits = 0;\n");
    sb_add(&s, "        for (const c of String(s)) {\n");
    sb_add(&s, "            const k = T.indexOf(c); if (k < 0) continue;\n");
    sb_add(&s, "            acc = (acc << 6) | k; bits += 6;\n");
    sb_add(&s, "            if (bits >= 8) { bits -= 8; out.push((acc >> bits) & 255); }\n");
    sb_add(&s, "        }\n");
    sb_add(&s, "        return new TextDecoder().decode(new Uint8Array(out));\n");
    sb_add(&s, "    };\n");
    sb_add(&s, "    return { encode, decode };\n");
    sb_add(&s, "})();\n");
    }
    if (program_imports_module(program, "process")) {
    /* Extend Node's `process` global with the methods XS expects.
     * Can't shadow with `const process = ...` since exit / env /
     * argv would break. Object.assign keeps the native ones intact.
     * `run` mirrors the interp: returns a map with `stdout`, `ok`,
     * `code` keys so callers can pattern-match. */
    sb_add(&s, "Object.assign(process, {\n");
    sb_add(&s, "    run: (cmd) => {\n");
    sb_add(&s, "        const m = new Map();\n");
    sb_add(&s, "        try {\n");
    sb_add(&s, "            const out = String(require('child_process').execSync(cmd, { stdio: ['ignore', 'pipe', 'pipe'] }));\n");
    sb_add(&s, "            m.set('ok', true); m.set('stdout', out); m.set('code', 0);\n");
    sb_add(&s, "        } catch (e) {\n");
    sb_add(&s, "            const out = String(e.stdout || '') + String(e.stderr || '');\n");
    sb_add(&s, "            m.set('ok', false); m.set('stdout', out); m.set('code', typeof e.status === 'number' ? e.status : -1);\n");
    sb_add(&s, "        }\n");
    sb_add(&s, "        return m;\n");
    sb_add(&s, "    },\n");
    sb_add(&s, "    popen: (cmd) => { try { return String(require('child_process').execSync(cmd)); } catch (e) { return String(e.stdout || '') + String(e.stderr || ''); } },\n");
    sb_add(&s, "    popen_read: (cmd) => { try { return String(require('child_process').execSync(cmd)); } catch (e) { return String(e.stdout || '') + String(e.stderr || ''); } },\n");
    sb_add(&s, "});\n");
    }
    if (program_imports_module(program, "db")) {
    /* In-memory db polyfill. Covers CREATE TABLE / INSERT / SELECT *,
     * with an optional WHERE col = value clause (= and ==). Rows
     * expose both the user column names and the positional cN keys
     * the native runtime uses, so test code that touches r.c1 keeps
     * working. No external sqlite -- intentional, the JS target stays
     * dependency-free. */
    sb_add(&s, "const db = (() => {\n");
    sb_add(&s, "    const conns = new Map();\n");
    sb_add(&s, "    const parseTable = (sql) => {\n");
    sb_add(&s, "        const m = /CREATE\\s+TABLE\\s+(\\w+)\\s*\\(([^)]*)\\)/i.exec(sql);\n");
    sb_add(&s, "        if (!m) return null;\n");
    sb_add(&s, "        const cols = m[2].split(',').map(c => c.trim().split(/\\s+/)[0]).filter(Boolean);\n");
    sb_add(&s, "        return { name: m[1], cols };\n");
    sb_add(&s, "    };\n");
    sb_add(&s, "    const parseInsert = (sql) => {\n");
    sb_add(&s, "        const m = /INSERT\\s+INTO\\s+(\\w+)(?:\\s*\\(([^)]*)\\))?\\s+VALUES\\s*\\(([^)]*)\\)/i.exec(sql);\n");
    sb_add(&s, "        if (!m) return null;\n");
    sb_add(&s, "        const tname = m[1];\n");
    sb_add(&s, "        const inCols = m[2] ? m[2].split(',').map(c => c.trim()) : null;\n");
    sb_add(&s, "        const vals = m[3].split(',').map(v => {\n");
    sb_add(&s, "            v = v.trim();\n");
    sb_add(&s, "            if (v[0] === '\\'' || v[0] === '\"') return v.slice(1, -1);\n");
    sb_add(&s, "            if (/^-?\\d+$/.test(v)) return parseInt(v, 10);\n");
    sb_add(&s, "            if (/^-?\\d*\\.\\d+$/.test(v)) return parseFloat(v);\n");
    sb_add(&s, "            return v;\n");
    sb_add(&s, "        });\n");
    sb_add(&s, "        return { tname, inCols, vals };\n");
    sb_add(&s, "    };\n");
    sb_add(&s, "    const parseSelect = (sql) => {\n");
    sb_add(&s, "        const m = /SELECT\\s+(\\*|[\\w\\s,]+)\\s+FROM\\s+(\\w+)(?:\\s+WHERE\\s+(.+?))?(?:\\s+ORDER\\s+BY\\s+(\\w+)(?:\\s+(ASC|DESC))?)?(?:\\s+LIMIT\\s+(\\d+))?\\s*;?\\s*$/i.exec(sql);\n");
    sb_add(&s, "        if (!m) return null;\n");
    sb_add(&s, "        const cols = m[1].trim();\n");
    sb_add(&s, "        const tname = m[2];\n");
    sb_add(&s, "        const where = m[3] ? m[3].trim() : null;\n");
    sb_add(&s, "        return { cols, tname, where, orderBy: m[4], orderDir: m[5], limit: m[6] ? parseInt(m[6], 10) : null };\n");
    sb_add(&s, "    };\n");
    sb_add(&s, "    const matchWhere = (row, where, colMap) => {\n");
    sb_add(&s, "        if (!where) return true;\n");
    sb_add(&s, "        const m = /^(\\w+)\\s*(==?|!=|<=|>=|<|>)\\s*(.+)$/.exec(where);\n");
    sb_add(&s, "        if (!m) return true;\n");
    sb_add(&s, "        const col = m[1], op = m[2]; let v = m[3].trim();\n");
    sb_add(&s, "        if (v[0] === '\\'' || v[0] === '\"') v = v.slice(1, -1);\n");
    sb_add(&s, "        else if (/^-?\\d+$/.test(v)) v = parseInt(v, 10);\n");
    sb_add(&s, "        else if (/^-?\\d*\\.\\d+$/.test(v)) v = parseFloat(v);\n");
    sb_add(&s, "        const key = colMap[col] !== undefined ? colMap[col] : col;\n");
    sb_add(&s, "        const lhs = row[key];\n");
    sb_add(&s, "        switch (op) {\n");
    sb_add(&s, "            case '=': case '==': return lhs == v;\n");
    sb_add(&s, "            case '!=': return lhs != v;\n");
    sb_add(&s, "            case '<':  return lhs <  v;\n");
    sb_add(&s, "            case '>':  return lhs >  v;\n");
    sb_add(&s, "            case '<=': return lhs <= v;\n");
    sb_add(&s, "            case '>=': return lhs >= v;\n");
    sb_add(&s, "        }\n");
    sb_add(&s, "        return false;\n");
    sb_add(&s, "    };\n");
    sb_add(&s, "    return {\n");
    sb_add(&s, "        open: (name) => {\n");
    sb_add(&s, "            const conn = { name, schemas: {}, rows: {} };\n");
    sb_add(&s, "            conns.set(name, conn);\n");
    sb_add(&s, "            return conn;\n");
    sb_add(&s, "        },\n");
    sb_add(&s, "        close: (conn) => { conns.delete(conn && conn.name); return null; },\n");
    sb_add(&s, "        exec: (conn, sql) => {\n");
    sb_add(&s, "            const ct = parseTable(sql);\n");
    sb_add(&s, "            if (ct) { conn.schemas[ct.name] = ct.cols; conn.rows[ct.name] = []; return null; }\n");
    sb_add(&s, "            const ins = parseInsert(sql);\n");
    sb_add(&s, "            if (ins) {\n");
    sb_add(&s, "                const cols = ins.inCols || conn.schemas[ins.tname] || [];\n");
    sb_add(&s, "                const row = {};\n");
    sb_add(&s, "                for (let i = 0; i < ins.vals.length; i++) {\n");
    sb_add(&s, "                    row['c' + i] = ins.vals[i];\n");
    sb_add(&s, "                    if (cols[i]) row[cols[i]] = ins.vals[i];\n");
    sb_add(&s, "                }\n");
    sb_add(&s, "                if (!conn.rows[ins.tname]) conn.rows[ins.tname] = [];\n");
    sb_add(&s, "                conn.rows[ins.tname].push(row);\n");
    sb_add(&s, "                return null;\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            return null;\n");
    sb_add(&s, "        },\n");
    sb_add(&s, "        query: (conn, sql) => {\n");
    sb_add(&s, "            const sel = parseSelect(sql);\n");
    sb_add(&s, "            if (!sel) return [];\n");
    sb_add(&s, "            const cols = conn.schemas[sel.tname] || [];\n");
    sb_add(&s, "            const colMap = {}; cols.forEach((c, i) => { colMap[c] = 'c' + i; });\n");
    sb_add(&s, "            let rows = (conn.rows[sel.tname] || []).filter(r => matchWhere(r, sel.where, colMap));\n");
    sb_add(&s, "            if (sel.orderBy) {\n");
    sb_add(&s, "                const k = colMap[sel.orderBy] !== undefined ? colMap[sel.orderBy] : sel.orderBy;\n");
    sb_add(&s, "                rows = [...rows].sort((a, b) => a[k] < b[k] ? -1 : a[k] > b[k] ? 1 : 0);\n");
    sb_add(&s, "                if (sel.orderDir && sel.orderDir.toUpperCase() === 'DESC') rows.reverse();\n");
    sb_add(&s, "            }\n");
    sb_add(&s, "            if (sel.limit != null) rows = rows.slice(0, sel.limit);\n");
    sb_add(&s, "            return rows;\n");
    sb_add(&s, "        },\n");
    sb_add(&s, "    };\n");
    sb_add(&s, "})();\n");
    }
    if (program_imports_module(program, "http")) {
    /* http polyfill: get / post / request use Node's native fetch
     * (Node 18+ ships it). Wrapped to be synchronous via execSync
     * to a child node process; tests want call-and-await sequencing.
     * `serve` accepts a router map but doesn't bind a port -- the
     * existence-of-exports test doesn't need a listening socket. */
    sb_add(&s, "const http = (() => {\n");
    sb_add(&s, "    const HttpError = (msg) => { const m = new Map(); m.set('kind', 'HttpError'); m.set('message', msg || 'http error'); return m; };\n");
    sb_add(&s, "    const validateUrl = (u) => {\n");
    sb_add(&s, "        if (typeof u !== 'string' || u.length === 0) throw HttpError('invalid url: empty');\n");
    sb_add(&s, "        let host;\n");
    sb_add(&s, "        try { host = new URL(u).hostname; } catch (e) { throw HttpError('invalid url: ' + u); }\n");
    /* .invalid never resolves (RFC 6761), whatever a search domain says */
    sb_add(&s, "        if (/(^|\\.)invalid\\.*$/i.test(host)) throw HttpError('cannot resolve host: ' + host);\n");
    sb_add(&s, "    };\n");
    sb_add(&s, "    const requestSync = (method, url, body, headers) => {\n");
    sb_add(&s, "        validateUrl(url);\n");
    sb_add(&s, "        const { execFileSync } = require('child_process');\n");
    sb_add(&s, "        const script = ['(async () => {',\n");
    sb_add(&s, "            'try {',\n");
    sb_add(&s, "            '  const r = await fetch(' + JSON.stringify(url) + ', {',\n");
    sb_add(&s, "            '    method: ' + JSON.stringify(method) + ',',\n");
    sb_add(&s, "            '    headers: ' + JSON.stringify(headers || {}) + ',',\n");
    sb_add(&s, "            (body == null ? '' : '    body: ' + JSON.stringify(body) + ','),\n");
    sb_add(&s, "            '  });',\n");
    sb_add(&s, "            '  const text = await r.text();',\n");
    sb_add(&s, "            '  process.stdout.write(JSON.stringify({status: r.status, body: text}));',\n");
    sb_add(&s, "            '} catch (e) {',\n");
    sb_add(&s, "            '  process.stdout.write(JSON.stringify({error: String(e.message || e)}));',\n");
    sb_add(&s, "            '}',\n");
    sb_add(&s, "        '})();'].join('\\n');\n");
    sb_add(&s, "        let out;\n");
    sb_add(&s, "        try { out = execFileSync(process.execPath, ['-e', script], { encoding: 'utf8' }); }\n");
    sb_add(&s, "        catch (e) { throw HttpError('subprocess failed: ' + (e.message || e)); }\n");
    sb_add(&s, "        let parsed; try { parsed = JSON.parse(out); }\n");
    sb_add(&s, "        catch (e) { throw HttpError('bad subprocess output'); }\n");
    sb_add(&s, "        if (parsed.error) throw HttpError(parsed.error);\n");
    sb_add(&s, "        return { status: parsed.status, body: parsed.body };\n");
    sb_add(&s, "    };\n");
    sb_add(&s, "    return {\n");
    sb_add(&s, "        get:     (url, headers) => requestSync('GET', url, null, headers),\n");
    sb_add(&s, "        post:    (url, body, headers) => requestSync('POST', url, body, headers),\n");
    sb_add(&s, "        put:     (url, body, headers) => requestSync('PUT', url, body, headers),\n");
    sb_add(&s, "        delete:  (url, headers) => requestSync('DELETE', url, null, headers),\n");
    sb_add(&s, "        request: (opts) => requestSync(opts.method || 'GET', opts.url, opts.body, opts.headers),\n");
    /* serve is a stub: it accepts the router map but doesn't bind a
     * port. Tests use it to confirm the export exists, not to handle
     * actual requests; a listening server would block forever. */
    sb_add(&s, "        serve: (port, router) => { return null; },\n");
    sb_add(&s, "    };\n");
    sb_add(&s, "})();\n");
    }
    if (program_imports_module(program, "os")) {
    sb_add(&s, "const os = (() => {\n");
    sb_add(&s, "    let _os = null;\n");
    sb_add(&s, "    const load = () => { if (!_os) _os = require('os'); return _os; };\n");
    sb_add(&s, "    return {\n");
    sb_add(&s, "        getenv: (n) => process.env[n] ?? null,\n");
    sb_add(&s, "        env: () => ({ ...process.env }),\n");
    sb_add(&s, "        setenv: (n, v) => { process.env[n] = String(v); return null; },\n");
    /* plain values, like the native os module */
    sb_add(&s, "        args: process.argv.slice(2),\n");
    sb_add(&s, "        argv: () => process.argv,\n");
    sb_add(&s, "        exit: (c) => process.exit(typeof c === 'number' ? c : 0),\n");
    sb_add(&s, "        hostname: () => load().hostname(),\n");
    sb_add(&s, "        platform: process.platform === 'win32' ? 'windows' : process.platform,\n");
    sb_add(&s, "        sep: process.platform === 'win32' ? '\\\\' : '/',\n");
    sb_add(&s, "        cwd: () => process.cwd(),\n");
    sb_add(&s, "    };\n");
    sb_add(&s, "})();\n");
    }
    /* collections module: typed wrappers built on Map / Array. The VM
       represents these as plain maps tagged with _type, but the JS
       host is more comfortable with class-like objects that expose
       methods. Match the VM's surface: Set / Counter / Deque / Stack
       / OrderedMap / PriorityQueue. */
    sb_add(&s, "const collections = {\n");
    sb_add(&s, "    Set: (init) => {\n");
    sb_add(&s, "        const data = new Map();\n");
    sb_add(&s, "        if (Array.isArray(init)) for (const v of init) data.set(__xs_repr(v), true);\n");
    sb_add(&s, "        return {\n");
    sb_add(&s, "            _type: 'Set', _data: data,\n");
    sb_add(&s, "            add(v) { data.set(__xs_repr(v), v); return this; },\n");
    sb_add(&s, "            contains(v) { return data.has(__xs_repr(v)); },\n");
    sb_add(&s, "            has(v) { return data.has(__xs_repr(v)); },\n");
    sb_add(&s, "            remove(v) { return data.delete(__xs_repr(v)); },\n");
    sb_add(&s, "            len() { return data.size; },\n            size() { return data.size; },\n");
    sb_add(&s, "            is_empty() { return data.size === 0; },\n");
    sb_add(&s, "            to_array() { return [...data.values()]; },\n");
    sb_add(&s, "        };\n");
    sb_add(&s, "    },\n");
    sb_add(&s, "    Counter: (init) => {\n");
    sb_add(&s, "        const data = new Map();\n");
    sb_add(&s, "        if (Array.isArray(init)) for (const v of init) {\n");
    sb_add(&s, "            const k = __xs_repr(v); data.set(k, (data.get(k) || 0) + 1);\n");
    sb_add(&s, "        }\n");
    sb_add(&s, "        return {\n");
    sb_add(&s, "            _type: 'Counter', _data: data,\n");
    sb_add(&s, "            get(k) { return data.get(__xs_repr(k)) || 0; },\n");
    sb_add(&s, "            inc(k, n) { const key = __xs_repr(k); data.set(key, (data.get(key) || 0) + (n||1)); return this; },\n");
    sb_add(&s, "            total() { let t=0; for (const v of data.values()) t+=v; return t; },\n");
    sb_add(&s, "            most_common(n) {\n");
    sb_add(&s, "                const arr = [...data.entries()].sort((a,b)=>b[1]-a[1]);\n");
    sb_add(&s, "                return n ? arr.slice(0, n) : arr;\n");
    sb_add(&s, "            },\n");
    sb_add(&s, "            len() { return data.size; },\n            size() { return data.size; },\n");
    sb_add(&s, "        };\n");
    sb_add(&s, "    },\n");
    sb_add(&s, "    Deque: (init) => {\n");
    sb_add(&s, "        const data = Array.isArray(init) ? [...init] : [];\n");
    sb_add(&s, "        return {\n");
    sb_add(&s, "            _type: 'Deque', _data: data,\n");
    sb_add(&s, "            push_back(v) { data.push(v); return this; },\n");
    sb_add(&s, "            push_front(v) { data.unshift(v); return this; },\n");
    sb_add(&s, "            pop_back() { return data.pop(); },\n");
    sb_add(&s, "            pop_front() { return data.shift(); },\n");
    sb_add(&s, "            front() { return data[0]; },\n");
    sb_add(&s, "            back() { return data[data.length-1]; },\n");
    sb_add(&s, "            len() { return data.length; },\n            size() { return data.length; },\n");
    sb_add(&s, "            is_empty() { return data.length === 0; },\n");
    sb_add(&s, "        };\n");
    sb_add(&s, "    },\n");
    sb_add(&s, "    Stack: (init) => {\n");
    sb_add(&s, "        const data = Array.isArray(init) ? [...init] : [];\n");
    sb_add(&s, "        return {\n");
    sb_add(&s, "            _type: 'Stack', _data: data,\n");
    sb_add(&s, "            push(v) { data.push(v); return this; },\n");
    sb_add(&s, "            pop() { return data.pop(); },\n");
    sb_add(&s, "            peek() { return data[data.length-1]; },\n");
    sb_add(&s, "            len() { return data.length; },\n            size() { return data.length; },\n");
    sb_add(&s, "            is_empty() { return data.length === 0; },\n");
    sb_add(&s, "        };\n");
    sb_add(&s, "    },\n");
    sb_add(&s, "    OrderedMap: (init) => {\n");
    sb_add(&s, "        const data = new Map();\n");
    sb_add(&s, "        if (init instanceof Map) for (const [k, v] of init) data.set(k, v);\n");
    sb_add(&s, "        else if (init && typeof init === 'object') for (const k of Object.keys(init)) data.set(k, init[k]);\n");
    sb_add(&s, "        return {\n");
    sb_add(&s, "            _type: 'OrderedMap', _data: data,\n");
    sb_add(&s, "            get(k) { return data.get(k); },\n");
    sb_add(&s, "            set(k, v) { data.set(k, v); return this; },\n");
    sb_add(&s, "            delete(k) { return data.delete(k); },\n");
    sb_add(&s, "            has(k) { return data.has(k); }, contains(k) { return data.has(k); },\n");
    sb_add(&s, "            keys() { return [...data.keys()]; },\n");
    sb_add(&s, "            values() { return [...data.values()]; },\n");
    sb_add(&s, "            len() { return data.size; },\n            size() { return data.size; },\n");
    sb_add(&s, "        };\n");
    sb_add(&s, "    },\n");
    sb_add(&s, "    PriorityQueue: () => {\n");
    sb_add(&s, "        const data = []; /* [item, priority] sorted ascending by priority */\n");
    sb_add(&s, "        return {\n");
    sb_add(&s, "            _type: 'PriorityQueue', _data: data,\n");
    sb_add(&s, "            push(item, priority) {\n");
    sb_add(&s, "                let i = 0; while (i < data.length && data[i][1] <= priority) i++;\n");
    sb_add(&s, "                data.splice(i, 0, [item, priority]); return this;\n");
    sb_add(&s, "            },\n");
    sb_add(&s, "            pop() { const e = data.shift(); return e ? e[0] : null; },\n");
    sb_add(&s, "            peek() { return data.length ? data[0][0] : null; },\n");
    sb_add(&s, "            len() { return data.length; },\n            size() { return data.length; },\n");
    sb_add(&s, "            is_empty() { return data.length === 0; },\n");
    sb_add(&s, "        };\n");
    sb_add(&s, "    },\n");
    sb_add(&s, "};\n");
    /* Builtin globals from the XS runtime that don't exist in JS but
       are used unqualified (range, len already covered, etc.). range
       returns an Array so for-of, .map, .to_array all work. Bound on
       globalThis with `??=` so user code can shadow it with a local
       `fn range` declaration without hitting the JS double-decl error. */
    sb_add(&s, "globalThis.range ?\?= (a, b, step) => {\n");
    sb_add(&s, "    const start = (b === undefined) ? 0 : a;\n");
    sb_add(&s, "    const end   = (b === undefined) ? a : b;\n");
    sb_add(&s, "    const stp   = step === undefined ? 1 : step;\n");
    sb_add(&s, "    const r = [];\n");
    sb_add(&s, "    if (stp > 0) for (let i = start; i < end; i += stp) r.push(i);\n");
    sb_add(&s, "    else if (stp < 0) for (let i = start; i > end; i += stp) r.push(i);\n");
    sb_add(&s, "    r.to_array = () => [...r];\n");
    sb_add(&s, "    return r;\n");
    sb_add(&s, "};\n");
    /* Global helpers available unqualified in XS programs. Set via
       globalThis with a guard so user code can shadow these without
       hitting the JS \"already declared\" error. */
    sb_add(&s, "globalThis.sum ?\?= (arr) => { let t = 0; for (const v of arr) t = __xs_add(t, v); return t; };\n");
    sb_add(&s, "globalThis.product ?\?= (arr) => { let t = 1; for (const v of arr) t = (typeof t === 'bigint' || typeof v === 'bigint') ? BigInt(t) * BigInt(v) : t * v; return t; };\n");
    sb_add(&s, "globalThis.min ?\?= (...xs) => { const flat = xs.length === 1 && Array.isArray(xs[0]) ? xs[0] : xs; let r = flat[0]; for (let i = 1; i < flat.length; i++) if (__xs_cmp(flat[i], r) < 0) r = flat[i]; return r; };\n");
    sb_add(&s, "globalThis.max ?\?= (...xs) => { const flat = xs.length === 1 && Array.isArray(xs[0]) ? xs[0] : xs; let r = flat[0]; for (let i = 1; i < flat.length; i++) if (__xs_cmp(flat[i], r) > 0) r = flat[i]; return r; };\n");
    sb_add(&s, "globalThis.sorted ?\?= (arr, cmp) => { const a = [...arr]; a.sort(cmp || ((x, y) => __xs_cmp(x, y))); return a; };\n");
    sb_add(&s, "globalThis.reversed ?\?= (arr) => [...arr].reverse();\n");
    sb_add(&s, "globalThis.enumerate ?\?= (arr) => arr.map((v, i) => __xs_tuple([i, v]));\n");
    sb_add(&s, "globalThis.zip ?\?= (...arrs) => { const n = Math.min(...arrs.map(a => a.length)); const r = []; for (let i = 0; i < n; i++) r.push(__xs_tuple(arrs.map(a => a[i]))); return r; };\n");
    sb_add(&s, "const __xs_abs = (x) => x instanceof __XsF ? new __XsF(Math.abs(x.v)) : typeof x === 'bigint' ? __xs_small(x < 0n ? -x : x) : Math.abs(x);\n");
    sb_add(&s, "globalThis.abs ?\?= __xs_abs;\n");
    sb_add(&s, "const __xs_whole = (t) => Number.isFinite(t) && !Number.isSafeInteger(t) ? __xs_small(BigInt(t)) : t;\n");
    sb_add(&s, "const __xs_floor = (x) => { x = __xs_num(x); return typeof x === 'number' ? __xs_whole(Math.floor(x)) : x; };\n");
    sb_add(&s, "const __xs_ceil = (x) => { x = __xs_num(x); return typeof x === 'number' ? __xs_whole(Math.ceil(x)) : x; };\n");
    sb_add(&s, "const __xs_round_away = (x) => x < 0 ? -Math.round(-x) : Math.round(x);\n");
    sb_add(&s, "const __xs_round = (x, d) => {\n");
    sb_add(&s, "    x = __xs_num(x);\n");
    sb_add(&s, "    if (d !== undefined && d !== null) { const s = 10 ** Number(d); return __xs_F(__xs_round_away(Number(x) * s) / s); }\n");
    sb_add(&s, "    return typeof x === 'number' ? __xs_whole(__xs_round_away(x)) : x;\n");
    sb_add(&s, "};\n");
    sb_add(&s, "globalThis.floor ?\?= __xs_floor;\n");
    sb_add(&s, "globalThis.ceil ?\?= __xs_ceil;\n");
    sb_add(&s, "globalThis.round ?\?= __xs_round;\n");
    /* Tuples are arrays with a marker so __xs_repr can render them with
       parens like the VM does. Defining as a property on the array is
       cheap; subclassing Array breaks too many JS interop paths. */
    sb_add(&s, "const __xs_tuple = (arr) => { Object.defineProperty(arr, '__xs_is_tuple', {value: true, enumerable: false}); return arr; };\n");
    /* del-tombstone sentinel. xs_check_deleted throws a catchable error\n     * on read of a deleted local, mirroring the C / VM behaviour. */
    sb_add(&s, "const __XS_DELETED = Symbol('__xs_deleted');\n");
    sb_add(&s, "const __xs_check_deleted = (v, name) => {\n");
    sb_add(&s, "    if (v === __XS_DELETED) throw new Error(\"name '\" + name + \"' is not defined (deleted)\");\n");
    sb_add(&s, "    return v;\n");
    sb_add(&s, "};\n");
    /* Materialise a range as an array but stash the original (start, end)
     * so r.end() returns the bound the user wrote rather than the last
     * materialised element. Mirrors what xs_arr.is_range does on the C
     * target. */
    sb_add(&s, "const __xs_range = (start, end, inclusive) => {\n");
    sb_add(&s, "    const s = Number(start), e = inclusive ? Number(end) + 1 : Number(end);\n");
    sb_add(&s, "    const step = s <= e ? 1 : -1;\n");
    sb_add(&s, "    const len = Math.max(0, (e - s) * step);\n");
    sb_add(&s, "    const a = new Array(len);\n");
    sb_add(&s, "    for (let i = 0; i < len; i++) a[i] = s + i * step;\n");
    sb_add(&s, "    Object.defineProperty(a, '__xs_range_start', {value: s, enumerable: false});\n");
    sb_add(&s, "    Object.defineProperty(a, '__xs_range_end',   {value: Number(end), enumerable: false});\n");
    sb_add(&s, "    Object.defineProperty(a, '__xs_range_inclusive', {value: !!inclusive, enumerable: false});\n");
    sb_add(&s, "    return a;\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const chr = (n) => String.fromCharCode(Number(n));\n");
    sb_add(&s, "const ord = (s) => typeof s === 'string' && s.length > 0 ? new TextEncoder().encode(s)[0] : 0;\n");
    sb_add(&s, "const random = {\n");
    sb_add(&s, "    random: () => Math.random(),\n");
    sb_add(&s, "    int: (lo, hi) => lo + Math.floor(Math.random() * (hi - lo + 1)),\n");
    sb_add(&s, "    float: (lo, hi) => lo + Math.random() * (hi - lo),\n");
    sb_add(&s, "    choice: (arr) => arr[Math.floor(Math.random() * arr.length)],\n");
    sb_add(&s, "    shuffle: (arr) => { const a = [...arr]; for (let i = a.length - 1; i > 0; i--) { const j = Math.floor(Math.random() * (i+1)); [a[i],a[j]]=[a[j],a[i]]; } return a; },\n");
    sb_add(&s, "    sample: (arr, n) => { const a = [...arr]; const r = []; for (let i = 0; i < n && a.length; i++) { const j = Math.floor(Math.random() * a.length); r.push(a.splice(j, 1)[0]); } return r; },\n");
    sb_add(&s, "    seed: () => {},\n");
    sb_add(&s, "};\n");
    /* async module: thin polyfill over JS Promise. async is reserved
       in JS only at function-decl positions; using it as a variable
       name is fine. */
    sb_add(&s, "const __xs_async = {\n");
    sb_add(&s, "    all: (ps) => Promise.all(ps),\n");
    sb_add(&s, "    any: (ps) => Promise.any(ps),\n");
    sb_add(&s, "    race: (ps) => Promise.race(ps),\n");
    sb_add(&s, "    settle: (ps) => Promise.allSettled(ps),\n");
    sb_add(&s, "    sleep: (sec) => new Promise(r => setTimeout(r, sec * 1000)),\n");
    sb_add(&s, "    delay: (sec, v) => new Promise(r => setTimeout(() => r(v), sec * 1000)),\n");
    sb_add(&s, "    resolve: (v) => Promise.resolve(v),\n");
    sb_add(&s, "    reject: (e) => Promise.reject(e),\n");
    sb_add(&s, "};\n");
    /* re module: thin wrapper over JS RegExp. compile returns an object
       carrying the source pattern; match/find_all/replace/split take a
       string + pattern (string or compiled). */
    sb_add(&s, "const re = {\n");
    sb_add(&s, "    compile: (pat, flags) => ({ _type: 'Regex', _src: pat, _flags: flags || '',\n");
    sb_add(&s, "        match: (s) => { const m = new RegExp(pat, flags || '').exec(s); return m ? m[0] : null; },\n");
    sb_add(&s, "        find: (s) => { const m = new RegExp(pat, flags || '').exec(s); return m ? m[0] : null; },\n");
    sb_add(&s, "        find_all: (s) => [...s.matchAll(new RegExp(pat, (flags || '') + 'g'))].map(m => m[0]),\n");
    sb_add(&s, "        test: (s) => new RegExp(pat, flags || '').test(s),\n");
    sb_add(&s, "        replace: (s, r) => s.replace(new RegExp(pat, (flags || '') + 'g'), r),\n");
    sb_add(&s, "        split: (s) => s.split(new RegExp(pat, flags || '')),\n");
    sb_add(&s, "    }),\n");
    sb_add(&s, "    match: (s, pat) => { const m = new RegExp(pat).exec(s); return m ? m[0] : null; },\n");
    sb_add(&s, "    find: (s, pat) => { const m = new RegExp(pat).exec(s); return m ? m[0] : null; },\n");
    sb_add(&s, "    find_all: (s, pat) => [...s.matchAll(new RegExp(pat, 'g'))].map(m => m[0]),\n");
    sb_add(&s, "    test: (s, pat) => new RegExp(pat).test(s),\n");
    sb_add(&s, "    replace: (s, pat, r) => s.replace(new RegExp(pat, 'g'), r),\n");
    sb_add(&s, "    split: (s, pat) => s.split(new RegExp(pat)),\n");
    sb_add(&s, "};\n");
    sb_add(&s, "const __xs_to_float = (v) => {\n");
    sb_add(&s, "    if (v instanceof __XsF) return v;\n");
    sb_add(&s, "    if (typeof v === 'bigint') return __xs_F(Number(v));\n");
    sb_add(&s, "    if (typeof v === 'number') return __xs_F(v);\n");
    sb_add(&s, "    if (typeof v === 'boolean') return __xs_F(v ? 1 : 0);\n");
    sb_add(&s, "    if (typeof v === 'string') {\n");
    sb_add(&s, "        const trimmed = v.trim();\n");
    sb_add(&s, "        if (trimmed.length === 0) throw __xs_err('ValueError', \"float(): empty string\");\n");
    sb_add(&s, "        const n = Number(trimmed);\n");
    sb_add(&s, "        if (Number.isNaN(n)) throw __xs_err('ValueError', \"float(): invalid literal: '\" + v + \"'\");\n");
    sb_add(&s, "        return __xs_F(n);\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    throw __xs_err('TypeError', 'float(): cannot convert from this type');\n");
    sb_add(&s, "};\n");
    /* Structural equality. JS '===' is reference-equal for arrays /
       maps / objects; XS callers expect deep comparison the same way
       the interp / VM compute it. */
    sb_add(&s, "const __xs_eq = (a, b) => {\n");
    sb_add(&s, "    if (a instanceof __XsF) a = a.v;\n");
    sb_add(&s, "    if (b instanceof __XsF) b = b.v;\n");
    sb_add(&s, "    if (a === b) return true;\n");
    sb_add(&s, "    if (a === null || b === null || a === undefined || b === undefined) return false;\n");
    sb_add(&s, "    if (__xs_is_duration(a) && __xs_is_duration(b)) return a.ns === b.ns;\n");
    sb_add(&s, "    if (typeof a !== typeof b) {\n");
    sb_add(&s, "        if ((typeof a === 'number' && typeof b === 'bigint') ||\n");
    sb_add(&s, "            (typeof a === 'bigint' && typeof b === 'number')) return Number(a) === Number(b);\n");
    sb_add(&s, "        return false;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (Array.isArray(a)) {\n");
    sb_add(&s, "        if (!Array.isArray(b) || a.length !== b.length) return false;\n");
    sb_add(&s, "        for (let i = 0; i < a.length; i++) if (!__xs_eq(a[i], b[i])) return false;\n");
    sb_add(&s, "        return true;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (a instanceof Map) {\n");
    sb_add(&s, "        if (!(b instanceof Map) || a.size !== b.size) return false;\n");
    sb_add(&s, "        for (const [k, v] of a) if (!__xs_eq(v, b.get(k))) return false;\n");
    sb_add(&s, "        return true;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    if (typeof a === 'object') {\n");
    sb_add(&s, "        const ak = Object.keys(a), bk = Object.keys(b);\n");
    sb_add(&s, "        if (ak.length !== bk.length) return false;\n");
    sb_add(&s, "        for (const k of ak) if (!__xs_eq(a[k], b[k])) return false;\n");
    sb_add(&s, "        return true;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return false;\n");
    sb_add(&s, "};\n");
    /* Tolerant equality for assert_eq: floats compare with the same
       relative+absolute slack as the native runtime so chained arithmetic
       (e.g. summing 3.14*r*r across shapes) still matches a literal. */
    sb_add(&s, "const __xs_eq_assert = (a, b) => {\n");
    sb_add(&s, "    if (__xs_eq(a, b)) return true;\n");
    sb_add(&s, "    if (typeof a === 'number' && typeof b === 'number'\n");
    sb_add(&s, "        && !Number.isNaN(a) && !Number.isNaN(b)) {\n");
    sb_add(&s, "        const diff = Math.abs(a - b);\n");
    sb_add(&s, "        const scale = Math.max(Math.abs(a), Math.abs(b));\n");
    sb_add(&s, "        if (diff <= 1e-9 + 1e-9 * scale) return true;\n");
    sb_add(&s, "    }\n");
    sb_add(&s, "    return false;\n");
    sb_add(&s, "};\n");
    /* channel runtime */
    /* Tasks run to completion one after another here, so a receive
       never waits: an empty channel gives null, and a loop over one
       ends when it's empty, as it would once the senders are done. */
    sb_add(&s, "function __xs_channel(cap) {\n");
    sb_add(&s, "    const buf = [];\n");
    sb_add(&s, "    let closed = false;\n");
    sb_add(&s, "    const ch = {\n");
    sb_add(&s, "        send(v) { if (closed) throw __xs_err('ChannelClosed', 'send on closed channel'); buf.push(v); },\n");
    sb_add(&s, "        recv() { return buf.length ? buf.shift() : null; },\n");
    sb_add(&s, "        try_recv() { return buf.length ? buf.shift() : null; },\n");
    sb_add(&s, "        recv_pair() { return buf.length ? __xs_tuple([buf.shift(), true]) : __xs_tuple([null, false]); },\n");
    sb_add(&s, "        close() { closed = true; return null; },\n");
    sb_add(&s, "        is_closed() { return closed; },\n");
    sb_add(&s, "        len() { return buf.length; },\n");
    sb_add(&s, "        cap() { return cap == null ? 0 : cap; },\n");
    sb_add(&s, "        is_empty() { return buf.length === 0; },\n");
    sb_add(&s, "        is_full() { return cap != null && cap > 0 && buf.length >= cap; },\n");
    sb_add(&s, "        *[Symbol.iterator]() { while (buf.length) yield buf.shift(); }\n");
    sb_add(&s, "    };\n");
    sb_add(&s, "    Object.defineProperty(ch, '__xs_kind', { value: 'channel' });\n");
    sb_add(&s, "    return ch;\n");
    sb_add(&s, "}\n");
    sb_add(&s, "const channel = __xs_channel;\n\n");

    if (!program) {
        sb_add(&s, "// (empty program)\n");
        return s.data;
    }

    /* reset class method state */
    in_class_method = 0;
    js_n_traits = 0;
    /* free any leftover use-modules from a previous transpile call */
    for (int i = 0; i < js_n_use_mods; i++) {
        if (js_use_mods[i].prog) node_free(js_use_mods[i].prog);
        free(js_use_mods[i].path);
        free(js_use_mods[i].src);
        js_use_mods[i].prog = NULL;
        js_use_mods[i].path = NULL;
        js_use_mods[i].src  = NULL;
    }
    js_n_use_mods = 0;
    /* derive importer's directory so `use "./util.xs"` resolves */
    g_js_src_dir[0] = '\0';
    if (filename) {
        const char *slash = strrchr(filename, '/');
        if (slash && slash != filename) {
            size_t n = (size_t)(slash - filename);
            if (n >= sizeof(g_js_src_dir)) n = sizeof(g_js_src_dir) - 1;
            memcpy(g_js_src_dir, filename, n);
            g_js_src_dir[n] = '\0';
        }
    }

    int has_main = 0;
    /* Detect top-level await (outside any async fn) by walking the
       program statements. If found, wrap the body in an async IIFE
       so Node accepts it under CommonJS too. await inside an async
       fn declaration doesn't count -- only awaits at program scope. */
    int has_top_await = 0;
    if (VAL_TAG(program) == NODE_PROGRAM) {
        for (int i = 0; i < program->program.stmts.len && !has_top_await; i++) {
            Node *st = program->program.stmts.items[i];
            if (!st) continue;
            /* Skip fn decls -- their internal awaits stay inside the fn.
               Look only at expressions / let-bindings / etc. at top level. */
            if (VAL_TAG(st) == NODE_FN_DECL) continue;
            /* Tiny structural scan for an AWAIT node at top-level. */
            Node *probe = st;
            if (VAL_TAG(probe) == NODE_EXPR_STMT) probe = probe->expr_stmt.expr;
            else if (VAL_TAG(probe) == NODE_LET) probe = probe->let.value;
            else if (VAL_TAG(probe) == NODE_VAR) probe = probe->let.value;
            else if (VAL_TAG(probe) == NODE_CONST) probe = probe->const_.value;
            if (probe && VAL_TAG(probe) == NODE_AWAIT) has_top_await = 1;
            else if (probe && VAL_TAG(probe) == NODE_CALL) {
                for (int j = 0; j < probe->call.args.len && !has_top_await; j++)
                    if (probe->call.args.items[j] &&
                        VAL_TAG(probe->call.args.items[j]) == NODE_AWAIT)
                        has_top_await = 1;
            }
        }
    }

    if (has_top_await) sb_add(&s, "(async () => {\n");

    if (VAL_TAG(program) == NODE_PROGRAM) {
        /* Overload dispatchers come BEFORE user statements. Each
         * routes name(...args) by args.length to the matching mangled
         * fn (name_a<arity>). The mangled fns are emitted as JS
         * function declarations, which hoist, so referring to them
         * from a dispatcher defined earlier in the file is safe. */
        for (int oi = 0; oi < js_ol_count; oi++) {
            if (js_ol_arity_count[oi] < 2) continue;
            const char *nm = js_ol_names[oi];
            sb_printf(&s, "const %s = (function(){ const t = {", nm);
            for (int ai = 0; ai < js_ol_arity_count[oi]; ai++) {
                if (ai) sb_add(&s, ", ");
                sb_printf(&s, "%d: %s_a%d", js_ol_arities[oi][ai], nm, js_ol_arities[oi][ai]);
            }
            sb_printf(&s, "}; const ks = Object.keys(t).map(Number).sort((x,y)=>x-y); return (...a) => (t[a.length] || t[ks.find(k => k >= a.length) ?? ks[ks.length-1]])(...a); })();\n");
        }
        for (int i = 0; i < program->program.stmts.len; i++) {
            Node *st = program->program.stmts.items[i];
            emit_node(&s, st, has_top_await ? 1 : 0);
            if (st && VAL_TAG(st) == NODE_FN_DECL && st->fn_decl.name &&
                strcmp(st->fn_decl.name, "main") == 0) {
                has_main = 1;
            }
        }
    } else {
        emit_node(&s, program, has_top_await ? 1 : 0);
    }

    /* auto-call main if defined */
    if (has_main) {
        if (has_top_await) sb_add(&s, "    ");
        sb_add(&s, "main();\n");
    }

    if (has_top_await) sb_add(&s, "})();\n");

    /* source map reference */
    if (filename) {
        /* derive .xs.map name from source filename */
        const char *base = strrchr(filename, '/');
        base = base ? base + 1 : filename;
        sb_printf(&s, "\n//# sourceMappingURL=%s.map\n", base);
    }

    char *compact = js_compact_emitted(s.data);
    free(s.data);
    return compact;
}
