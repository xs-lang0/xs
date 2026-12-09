#include "transpiler/classes.h"
#include "core/xs.h"
#include <stdio.h>
#include <string.h>

static char g_err[256];

typedef struct { char **v; int n, cap; } Names;

static int names_has(Names *s, const char *name) {
    for (int i = 0; i < s->n; i++)
        if (strcmp(s->v[i], name) == 0) return 1;
    return 0;
}
static void names_add(Names *s, const char *name) {
    if (!name || names_has(s, name)) return;
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 16;
        s->v = xs_realloc(s->v, (size_t)s->cap * sizeof(char *));
    }
    s->v[s->n++] = xs_strdup(name);
}
static void names_free(Names *s) {
    for (int i = 0; i < s->n; i++) free(s->v[i]);
    free(s->v);
    memset(s, 0, sizeof *s);
}

/* ---- types declared inside functions ---- */

static int is_type_decl(Node *n) {
    if (!n) return 0;
    switch (VAL_TAG(n)) {
    case NODE_STRUCT_DECL: case NODE_CLASS_DECL: case NODE_ENUM_DECL:
    case NODE_IMPL_DECL: case NODE_TRAIT_DECL: return 1;
    default: return 0;
    }
}

static const char *type_decl_name(Node *n) {
    switch (VAL_TAG(n)) {
    case NODE_STRUCT_DECL: return n->struct_decl.name;
    case NODE_CLASS_DECL:  return n->class_decl.name;
    case NODE_ENUM_DECL:   return n->enum_decl.name;
    case NODE_TRAIT_DECL:  return n->trait_decl.name;
    default:               return NULL;
    }
}

static void add_params(Names *s, ParamList *pl) {
    for (int i = 0; i < pl->len; i++) names_add(s, pl->items[i].name);
}

/* every name bound anywhere under a node, not looking into type decls */
static void bound_names(Node **slot, void *ud) {
    Node *n = *slot;
    Names *s = ud;
    if (is_type_decl(n)) return;
    switch (VAL_TAG(n)) {
    case NODE_LET: case NODE_VAR: names_add(s, n->let.name); break;
    case NODE_CONST:       names_add(s, n->const_.name); break;
    case NODE_PAT_IDENT:   names_add(s, n->pat_ident.name); break;
    case NODE_PAT_CAPTURE: names_add(s, n->pat_capture.name); break;
    case NODE_FN_DECL: names_add(s, n->fn_decl.name); add_params(s, &n->fn_decl.params); break;
    case NODE_LAMBDA:  add_params(s, &n->lambda.params); break;
    case NODE_TAG_DECL: add_params(s, &n->tag_decl.params); break;
    default: break;
    }
    wv_children(n, bound_names, ud);
}

typedef struct { Names *outer, own; const char *hit; } FreeCtx;

static void find_outer_use(Node **slot, void *ud) {
    FreeCtx *c = ud;
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_IDENT && n->ident.name && !c->hit &&
        names_has(c->outer, n->ident.name) && !names_has(&c->own, n->ident.name))
        c->hit = n->ident.name;
    wv_children(n, find_outer_use, ud);
}

typedef struct { NodeList out; Names types, locals; } HoistCtx;

static void hoist_one(Node *decl, HoistCtx *h) {
    const char *name = type_decl_name(decl);
    if (name && names_has(&h->types, name)) {
        snprintf(g_err, sizeof g_err, "two types named '%s'", name);
        return;
    }
    if (name) names_add(&h->types, name);
    /* at the top level the function's variables are out of reach */
    FreeCtx fc = { &h->locals, {0}, NULL };
    wv_children(decl, bound_names, &fc.own);
    wv_children(decl, find_outer_use, &fc);
    if (fc.hit)
        snprintf(g_err, sizeof g_err,
                 "a type that uses '%s', a variable of the function it is declared in,", fc.hit);
    names_free(&fc.own);
}

static void hoist_walk(Node **slot, void *ud) {
    HoistCtx *h = ud;
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_BLOCK) {
        int w = 0;
        for (int i = 0; i < n->block.stmts.len; i++) {
            Node *st = n->block.stmts.items[i];
            if (is_type_decl(st)) {
                hoist_one(st, h);
                wv_children(st, hoist_walk, h);
                nodelist_push(&h->out, st);
            } else {
                n->block.stmts.items[w++] = st;
            }
        }
        n->block.stmts.len = w;
    }
    wv_children(n, hoist_walk, ud);
}

static void hoist_types(Node *program) {
    HoistCtx h = {0};
    NodeList stmts = program->program.stmts;
    for (int i = 0; i < stmts.len; i++)
        if (is_type_decl(stmts.items[i])) {
            const char *name = type_decl_name(stmts.items[i]);
            if (name) names_add(&h.types, name);
        }
    NodeList all = nodelist_new();
    int moved = 0;
    for (int i = 0; i < stmts.len; i++) {
        Node *st = stmts.items[i];
        if (st) {
            h.out = nodelist_new();
            /* what's bound inside this statement; a top-level let's own
               name stays reachable */
            wv_children(st, bound_names, &h.locals);
            if (VAL_TAG(st) == NODE_FN_DECL) add_params(&h.locals, &st->fn_decl.params);
            wv_children(st, hoist_walk, &h);
            for (int k = 0; k < h.out.len; k++) nodelist_push(&all, h.out.items[k]);
            moved += h.out.len;
            free(h.out.items);
            names_free(&h.locals);
        }
        nodelist_push(&all, st);
    }
    names_free(&h.types);
    if (moved) {
        free(stmts.items);
        program->program.stmts = all;
    } else {
        free(all.items);
    }
}

/* ---- inheritance ---- */

static Node *find_class(Node *program, const char *name) {
    NodeList *l = &program->program.stmts;
    for (int i = 0; name && i < l->len; i++) {
        Node *st = l->items[i];
        if (st && VAL_TAG(st) == NODE_CLASS_DECL && st->class_decl.name &&
            strcmp(st->class_decl.name, name) == 0) return st;
    }
    return NULL;
}

static const char *member_name(Node *m) {
    if (!m) return NULL;
    if (VAL_TAG(m) == NODE_FN_DECL) return m->fn_decl.name;
    if (VAL_TAG(m) == NODE_LET || VAL_TAG(m) == NODE_VAR) return m->let.name;
    return NULL;
}

static Node *find_member(NodeList *l, const char *name, int method) {
    for (int i = 0; name && i < l->len; i++) {
        const char *mn = member_name(l->items[i]);
        if (mn && (VAL_TAG(l->items[i]) == NODE_FN_DECL) == method &&
            strcmp(mn, name) == 0) return l->items[i];
    }
    return NULL;
}

typedef struct { Node *cls, *base; } SuperCtx;

/* super.m(args) -> self.__super_Base_m(args) */
static void rewrite_super(Node **slot, void *ud) {
    SuperCtx *c = ud;
    Node *n = *slot;
    if (VAL_TAG(n) == NODE_METHOD_CALL && n->method_call.obj &&
        VAL_TAG(n->method_call.obj) == NODE_IDENT &&
        strcmp(n->method_call.obj->ident.name, "super") == 0) {
        const char *m = n->method_call.method;
        if (!c->base) {
            snprintf(g_err, sizeof g_err, "super in '%s', whose base class isn't in this file,",
                     c->cls->class_decl.name);
            return;
        }
        Node *target = find_member(&c->base->class_decl.members, m, 1);
        if (!target) {
            snprintf(g_err, sizeof g_err, "super.%s: '%s' has no such method; it's",
                     m, c->base->class_decl.name);
            return;
        }
        char hidden[256];
        snprintf(hidden, sizeof hidden, "__super_%s_%s", c->base->class_decl.name, m);
        if (!find_member(&c->cls->class_decl.members, hidden, 1)) {
            Node *copy = c_clone_node(target);
            if (VAL_TAG(copy) == NODE_FN_DECL) {
                free(copy->fn_decl.name);
                copy->fn_decl.name = xs_strdup(hidden);
                nodelist_push(&c->cls->class_decl.members, copy);
            }
        }
        free(n->method_call.method);
        n->method_call.method = xs_strdup(hidden);
        free(n->method_call.obj->ident.name);
        n->method_call.obj->ident.name = xs_strdup("self");
    } else if (VAL_TAG(n) == NODE_IDENT && n->ident.name &&
               strcmp(n->ident.name, "super") == 0) {
        snprintf(g_err, sizeof g_err, "super outside super.method(...)");
        return;
    }
    wv_children(n, rewrite_super, ud);
}

static void flatten_class(Node *program, Node *cls, Names *done) {
    if (names_has(done, cls->class_decl.name)) return;
    names_add(done, cls->class_decl.name);
    Node *first = NULL;
    for (int b = 0; b < cls->class_decl.nbases; b++) {
        Node *base = find_class(program, cls->class_decl.bases[b]);
        if (!base || base == cls) continue;
        flatten_class(program, base, done);
        if (b == 0) first = base;
    }
    /* the class's own methods first, while their super is still theirs */
    int own = cls->class_decl.members.len;
    SuperCtx sc = { cls, first };
    for (int i = 0; i < own; i++) {
        Node *m = cls->class_decl.members.items[i];
        if (m && VAL_TAG(m) == NODE_FN_DECL) wv_children(m, rewrite_super, &sc);
    }
    if (cls->class_decl.nbases == 0) return;

    NodeList old = cls->class_decl.members, all = nodelist_new();
    /* fields: the bases' in their order (with this class's default where
       it has one), then this class's */
    for (int b = 0; b < cls->class_decl.nbases; b++) {
        Node *base = find_class(program, cls->class_decl.bases[b]);
        if (!base || base == cls) continue;
        NodeList *bm = &base->class_decl.members;
        for (int i = 0; i < bm->len; i++) {
            Node *f = bm->items[i];
            const char *fn = member_name(f);
            if (!fn || VAL_TAG(f) == NODE_FN_DECL || find_member(&all, fn, 0)) continue;
            Node *mine = find_member(&old, fn, 0);
            nodelist_push(&all, mine ? mine : c_clone_node(f));
        }
    }
    for (int i = 0; i < old.len; i++) {
        Node *m = old.items[i];
        if (m && VAL_TAG(m) != NODE_FN_DECL && find_member(&all, member_name(m), 0) == m) continue;
        nodelist_push(&all, m);
    }
    for (int b = 0; b < cls->class_decl.nbases; b++) {
        Node *base = find_class(program, cls->class_decl.bases[b]);
        if (!base || base == cls) continue;
        NodeList *bm = &base->class_decl.members;
        for (int i = 0; i < bm->len; i++) {
            Node *m = bm->items[i];
            if (!m || VAL_TAG(m) != NODE_FN_DECL || find_member(&all, m->fn_decl.name, 1)) continue;
            nodelist_push(&all, c_clone_node(m));
        }
    }
    free(old.items);
    cls->class_decl.members = all;
}

const char *lower_classes(Node *program) {
    if (!program || VAL_TAG(program) != NODE_PROGRAM) return NULL;
    g_err[0] = '\0';
    hoist_types(program);

    int failures = c_clone_failures;
    Names done = {0};
    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *st = program->program.stmts.items[i];
        if (st && VAL_TAG(st) == NODE_CLASS_DECL && st->class_decl.name)
            flatten_class(program, st, &done);
    }
    names_free(&done);
    /* super in an impl block: the class's base */
    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *st = program->program.stmts.items[i];
        if (!st || VAL_TAG(st) != NODE_IMPL_DECL) continue;
        Node *cls = find_class(program, st->impl_decl.type_name);
        if (!cls) continue;
        SuperCtx sc = { cls, cls->class_decl.nbases
                             ? find_class(program, cls->class_decl.bases[0]) : NULL };
        wv_children(st, rewrite_super, &sc);
    }
    if (!g_err[0] && c_clone_failures != failures)
        snprintf(g_err, sizeof g_err, "inheriting a method that uses effects or a plugin construct is");
    return g_err[0] ? g_err : NULL;
}

/* ---- named arguments ---- */

typedef struct { const char *name; ParamList *params; int count; } FnSig;
typedef struct { FnSig *v; int n, cap; } Sigs;

static void collect_sigs(Node **slot, void *ud) {
    Node *n = *slot;
    Sigs *s = ud;
    if (!n) return;
    if (VAL_TAG(n) == NODE_FN_DECL && n->fn_decl.name) {
        int found = 0;
        for (int i = 0; i < s->n; i++)
            if (strcmp(s->v[i].name, n->fn_decl.name) == 0) { s->v[i].count++; found = 1; break; }
        if (!found) {
            if (s->n == s->cap) {
                s->cap = s->cap ? s->cap * 2 : 32;
                s->v = xs_realloc(s->v, (size_t)s->cap * sizeof(FnSig));
            }
            s->v[s->n].name = n->fn_decl.name;
            s->v[s->n].params = &n->fn_decl.params;
            s->v[s->n].count = 1;
            s->n++;
        }
    }
    wv_children(n, collect_sigs, ud);
}

static int g_kw_seq;
static int g_pack_rest;

static Node *kw_ident(const char *name, Span sp) {
    Node *id = node_new(NODE_IDENT, sp);
    id->ident.name = xs_strdup(name);
    return id;
}

/* f(a, b, ...rest-args) with a rest parameter at k: the args from k on
   become one array literal (spreads stay spreads inside it) */
static void pack_rest_args(Node *n, int k) {
    Node *arr = node_new(NODE_LIT_ARRAY, n->span);
    arr->lit_array.elems = nodelist_new();
    for (int i = k; i < n->call.args.len; i++)
        nodelist_push(&arr->lit_array.elems, n->call.args.items[i]);
    n->call.args.len = k < n->call.args.len ? k : n->call.args.len;
    while (n->call.args.len < k)
        nodelist_push(&n->call.args, kw_ident(XS_MISSING_ARG, n->span));
    nodelist_push(&n->call.args, arr);
}

/* the sigs, and the names bound in the functions around the node being
   looked at (a parameter or local named like a fn is that value) */
typedef struct { Sigs *sigs; Names *scopes[128]; int depth; } CallCtx;

static int shadowed(CallCtx *c, const char *name) {
    for (int i = 0; i < c->depth && i < 128; i++)
        if (names_has(c->scopes[i], name)) return 1;
    return 0;
}

static void rewrite_kwargs(Node **slot, void *ud) {
    Node *n = *slot;
    CallCtx *cc = ud;
    Sigs *s = cc->sigs;
    if (!n) return;
    if (VAL_TAG(n) == NODE_FN_DECL || VAL_TAG(n) == NODE_LAMBDA) {
        Names own = {0};
        if (VAL_TAG(n) == NODE_FN_DECL) {
            add_params(&own, &n->fn_decl.params);
            if (n->fn_decl.body) bound_names(&n->fn_decl.body, &own);
        } else {
            add_params(&own, &n->lambda.params);
            if (n->lambda.body) bound_names(&n->lambda.body, &own);
        }
        if (cc->depth < 128) cc->scopes[cc->depth] = &own;
        cc->depth++;
        wv_children(n, rewrite_kwargs, ud);
        cc->depth--;
        names_free(&own);
        return;
    }
    wv_children(n, rewrite_kwargs, ud);
    if (VAL_TAG(n) != NODE_CALL) return;
    Node *callee = n->call.callee;
    if (!callee || VAL_TAG(callee) != NODE_IDENT || !callee->ident.name) return;
    if (shadowed(cc, callee->ident.name)) return;
    ParamList *pl = NULL;
    for (int i = 0; i < s->n; i++)
        if (strcmp(s->v[i].name, callee->ident.name) == 0) {
            if (s->v[i].count == 1) pl = s->v[i].params;
            break;
        }
    if (!pl) return;
    int np = pl->len;
    int rest = -1;
    for (int i = 0; i < np; i++) if (pl->items[i].variadic) { rest = i; break; }
    int na = n->call.args.len;
    int spreads = 0;
    for (int i = 0; i < na; i++)
        if (n->call.args.items[i] && VAL_TAG(n->call.args.items[i]) == NODE_SPREAD) spreads = 1;
    if (n->call.kwargs.len == 0) {
        if (rest >= 0) {
            /* spreads before the rest parameter can't be placed */
            for (int i = 0; i < na && i < rest; i++)
                if (VAL_TAG(n->call.args.items[i]) == NODE_SPREAD) return;
            if (g_pack_rest) pack_rest_args(n, rest);
            return;
        }
        if (spreads) return;
        /* pass every parameter: the left-out ones as "not passed" */
        while (n->call.args.len < np)
            nodelist_push(&n->call.args, kw_ident(XS_MISSING_ARG, n->span));
        return;
    }
    if (rest >= 0 || spreads || na > np) return;
    /* where each named one goes; leave the call alone if a name isn't a
       parameter or repeats one, so the target reports it */
    int *at = xs_calloc((size_t)n->call.kwargs.len, sizeof(int));
    char *taken = xs_calloc((size_t)(np ? np : 1), 1);
    for (int i = 0; i < na; i++) taken[i] = 1;
    for (int k = 0; k < n->call.kwargs.len; k++) {
        const char *key = n->call.kwargs.items[k].key;
        int p = -1;
        for (int i = 0; i < np; i++)
            if (pl->items[i].name && key && strcmp(pl->items[i].name, key) == 0) { p = i; break; }
        if (p < 0 || taken[p]) { free(at); free(taken); return; }
        taken[p] = 1;
        at[k] = p;
    }
    Span sp = n->span;
    Node *blk = node_new(NODE_BLOCK, sp);
    blk->block.stmts = nodelist_new();
    blk->block.has_decls = -1;
    Node **slots = xs_calloc((size_t)(np ? np : 1), sizeof(Node *));
    char nm[48];
    for (int i = 0; i < na; i++) {
        snprintf(nm, sizeof nm, "__kwa%d", g_kw_seq++);
        Node *let = node_new(NODE_LET, sp);
        let->let.name = xs_strdup(nm);
        let->let.value = n->call.args.items[i];
        nodelist_push(&blk->block.stmts, let);
        slots[i] = kw_ident(nm, sp);
    }
    for (int k = 0; k < n->call.kwargs.len; k++) {
        snprintf(nm, sizeof nm, "__kwa%d", g_kw_seq++);
        Node *let = node_new(NODE_LET, sp);
        let->let.name = xs_strdup(nm);
        let->let.value = n->call.kwargs.items[k].val;
        n->call.kwargs.items[k].val = NULL;
        nodelist_push(&blk->block.stmts, let);
        slots[at[k]] = kw_ident(nm, sp);
    }
    n->call.args.len = 0;
    for (int i = 0; i < np; i++)
        nodelist_push(&n->call.args, slots[i] ? slots[i] : kw_ident(XS_MISSING_ARG, sp));
    for (int k = 0; k < n->call.kwargs.len; k++) free(n->call.kwargs.items[k].key);
    n->call.kwargs.len = 0;
    free(slots); free(at); free(taken);
    blk->block.expr = n;
    *slot = blk;
}

void lower_calls(Node *program, int pack_rest) {
    Sigs s = {0};
    g_pack_rest = pack_rest;
    collect_sigs(&program, &s);
    if (s.n > 0) {
        /* names the top level binds as variables */
        Names top = {0};
        if (VAL_TAG(program) == NODE_PROGRAM)
            for (int i = 0; i < program->program.stmts.len; i++) {
                Node **st = &program->program.stmts.items[i];
                if (*st && VAL_TAG(*st) != NODE_FN_DECL && !is_type_decl(*st))
                    bound_names(st, &top);
            }
        CallCtx cc = { .sigs = &s, .depth = 1 };
        cc.scopes[0] = &top;
        rewrite_kwargs(&program, &cc);
        names_free(&top);
    }
    free(s.v);
}

/* ---- finally on early exits ---- */

/* The trys around the node being looked at (innermost last) with the
   number of loops between each one and it, and the labels of those
   loops: a break / continue to a loop outside a try leaves it. */
typedef struct {
    Node *fin[64];            /* NULL for a try without one */
    int   in_body[64];        /* in the try's body (its handler is up) */
    int   loops_inside[64];   /* loops entered since that try */
    char *labels[64][16];
    int   n_labels[64];
    int   n;
} FinCtx;

static int g_fin_seq;

static Node *fin_copy(Node *f) {
    Node *c = c_clone_node(f);
    return c;
}

static void fin_push_flat(NodeList *l, Node *f, Span sp);

/* {pre...; exit} as a block statement */
static Node *fin_wrap(Node *exit_node, FinCtx *fc, int upto, Node *ret_val) {
    Span sp = exit_node->span;
    Node *blk = node_new(NODE_BLOCK, sp);
    blk->block.stmts = nodelist_new();
    blk->block.has_decls = -1;
    char nm[32] = {0};
    if (ret_val) {
        snprintf(nm, sizeof nm, "__fr%d", g_fin_seq++);
        Node *let = node_new(NODE_LET, sp);
        let->let.name = xs_strdup(nm);
        let->let.value = ret_val;
        nodelist_push(&blk->block.stmts, let);
        Node *id = node_new(NODE_IDENT, sp);
        id->ident.name = xs_strdup(nm);
        exit_node->ret.value = id;
    }
    /* innermost first: leave the try, then run its finally */
    for (int i = fc->n - 1; i >= upto; i--) {
        if (fc->in_body[i]) {
            Node *c = node_new(NODE_CALL, sp);
            c->call.callee = node_new(NODE_IDENT, sp);
            c->call.callee->ident.name = xs_strdup(XS_LEAVE_TRY);
            c->call.args = nodelist_new();
            c->call.kwargs = nodepairlist_new();
            Node *e = node_new(NODE_EXPR_STMT, sp);
            e->expr_stmt.expr = c;
            nodelist_push(&blk->block.stmts, e);
        }
        if (fc->fin[i]) fin_push_flat(&blk->block.stmts, fin_copy(fc->fin[i]), sp);
    }
    nodelist_push(&blk->block.stmts, exit_node);
    blk->block.expr = NULL;
    return blk;
}

static int fin_is_loop(Node *n) {
    return VAL_TAG(n) == NODE_FOR || VAL_TAG(n) == NODE_WHILE || VAL_TAG(n) == NODE_LOOP;
}
static const char *fin_loop_label(Node *n) {
    switch (VAL_TAG(n)) {
    case NODE_FOR: return n->for_loop.label;
    case NODE_WHILE: return n->while_loop.label;
    case NODE_LOOP: return n->loop.label;
    default: return NULL;
    }
}

static void fin_walk(Node **slot, void *ud);

/* tries restructured below and the finally each one stands for */
static Node **g_fin_try, **g_fin_body;
static int g_fin_ntry, g_fin_captry;
static Node *fin_of(Node *t) {
    for (int i = 0; i < g_fin_ntry; i++) if (g_fin_try[i] == t) return g_fin_body[i];
    return NULL;
}

/* F's statements into l, its last expression as a statement too (a
   block as a statement doesn't keep its value everywhere) */
static void fin_push_flat(NodeList *l, Node *f, Span sp) {
    if (f && VAL_TAG(f) == NODE_BLOCK) {
        for (int k = 0; k < f->block.stmts.len; k++)
            nodelist_push(l, f->block.stmts.items[k]);
        if (f->block.expr) {
            Node *e = node_new(NODE_EXPR_STMT, sp);
            e->expr_stmt.expr = f->block.expr;
            nodelist_push(l, e);
        }
        f->block.stmts.len = 0;
        f->block.expr = NULL;
        node_free(f);
    } else if (f) {
        Node *e = node_new(NODE_EXPR_STMT, sp);
        e->expr_stmt.expr = f;
        nodelist_push(l, e);
    }
}

static Node *fin_mk_ident(const char *name, Span sp) {
    Node *id = node_new(NODE_IDENT, sp);
    id->ident.name = xs_strdup(name);
    return id;
}

/* try B [catch e C] finally F, wherever it is, becomes
     { let __fv = try { try B catch e C } catch __fe { F; throw __fe }
       F
       __fv }
   so F runs when it completes and when an error leaves it, by code the
   targets already handle. The outer try is remembered as standing for
   F: the walk puts copies of F in front of the jumps out of it. */
static Node *fin_restructure_try(Node *n, int as_stmt);
static void fin_restructure(Node **slot, void *ud) {
    Node *n = *slot;
    if (!n) return;
    /* a try that's a statement needn't give a value */
    if (VAL_TAG(n) == NODE_BLOCK || VAL_TAG(n) == NODE_PROGRAM) {
        NodeList *l = VAL_TAG(n) == NODE_BLOCK ? &n->block.stmts : &n->program.stmts;
        for (int i = 0; i < l->len; i++) {
            Node *st = l->items[i];
            Node *t = st && VAL_TAG(st) == NODE_EXPR_STMT ? st->expr_stmt.expr : st;
            if (t && VAL_TAG(t) == NODE_TRY && t->try_.finally_block) {
                wv_children(t, fin_restructure, ud);
                Node *r = fin_restructure_try(t, 1);
                if (t == st) l->items[i] = r;
                else st->expr_stmt.expr = r;
            } else {
                fin_restructure(&l->items[i], ud);
            }
        }
        if (VAL_TAG(n) == NODE_BLOCK) fin_restructure(&n->block.expr, ud);
        return;
    }
    wv_children(n, fin_restructure, ud);
    if (VAL_TAG(n) != NODE_TRY || !n->try_.finally_block) return;
    *slot = fin_restructure_try(n, 0);
}

static Node *fin_restructure_try(Node *n, int as_stmt) {
    Span sp = n->span;
    Node *F = n->try_.finally_block;
    n->try_.finally_block = NULL;
    Node *inner = n;
    Node *body = n->try_.catch_arms.len > 0 ? inner : n->try_.body;
    if (n->try_.catch_arms.len == 0) {
        n->try_.body = NULL;
        node_free(n);
    }
    char fe[32], fv[32];
    snprintf(fe, sizeof fe, "__fe%d", g_fin_seq);
    snprintf(fv, sizeof fv, "__fv%d", g_fin_seq++);
    Node *outer = node_new(NODE_TRY, sp);
    outer->try_.body = body;
    outer->try_.catch_arms = matcharmlist_new();
    outer->try_.finally_block = NULL;
    Node *on_err = node_new(NODE_BLOCK, sp);
    on_err->block.stmts = nodelist_new();
    on_err->block.has_decls = -1;
    fin_push_flat(&on_err->block.stmts, c_clone_node(F), sp);
    Node *th = node_new(NODE_THROW, sp);
    th->throw_.value = fin_mk_ident(fe, sp);
    nodelist_push(&on_err->block.stmts, th);
    MatchArm arm = {0};
    arm.pattern = node_new(NODE_PAT_IDENT, sp);
    arm.pattern->pat_ident.name = xs_strdup(fe);
    arm.body = on_err;
    matcharmlist_push(&outer->try_.catch_arms, arm);
    if (g_fin_ntry == g_fin_captry) {
        g_fin_captry = g_fin_captry ? g_fin_captry * 2 : 32;
        g_fin_try = xs_realloc(g_fin_try, (size_t)g_fin_captry * sizeof(Node *));
        g_fin_body = xs_realloc(g_fin_body, (size_t)g_fin_captry * sizeof(Node *));
    }
    g_fin_try[g_fin_ntry] = outer;
    g_fin_body[g_fin_ntry] = F;
    g_fin_ntry++;
    Node *blk = node_new(NODE_BLOCK, sp);
    blk->block.stmts = nodelist_new();
    blk->block.has_decls = -1;
    if (as_stmt) {
        Node *e = node_new(NODE_EXPR_STMT, sp);
        e->expr_stmt.expr = outer;
        nodelist_push(&blk->block.stmts, e);
        fin_push_flat(&blk->block.stmts, c_clone_node(F), sp);
        blk->block.expr = NULL;
        return blk;
    }
    Node *let = node_new(NODE_LET, sp);
    let->let.name = xs_strdup(fv);
    let->let.value = outer;
    nodelist_push(&blk->block.stmts, let);
    fin_push_flat(&blk->block.stmts, c_clone_node(F), sp);
    blk->block.expr = fin_mk_ident(fv, sp);
    return blk;
}

/* the outermost try (index) a break/continue with this label leaves */
static int fin_left_by_jump(FinCtx *fc, const char *label) {
    int first = fc->n;
    for (int i = fc->n - 1; i >= 0; i--) {
        if (!label) {
            if (fc->loops_inside[i] > 0) break;
        } else {
            int found = 0;
            for (int k = 0; k < fc->n_labels[i]; k++)
                if (fc->labels[i][k] && strcmp(fc->labels[i][k], label) == 0) found = 1;
            if (found) break;
        }
        first = i;
    }
    return first;
}

/* nodes already handled: one reachable twice (a node shared between
   two places in the tree) gets its finally copies once */
static Node **g_fin_seen;
static int g_fin_nseen, g_fin_capseen;
static int fin_seen(Node *n) {
    for (int i = 0; i < g_fin_nseen; i++) if (g_fin_seen[i] == n) return 1;
    if (g_fin_nseen == g_fin_capseen) {
        g_fin_capseen = g_fin_capseen ? g_fin_capseen * 2 : 256;
        g_fin_seen = xs_realloc(g_fin_seen, (size_t)g_fin_capseen * sizeof(Node *));
    }
    g_fin_seen[g_fin_nseen++] = n;
    return 0;
}

static void fin_walk(Node **slot, void *ud) {
    Node *n = *slot;
    FinCtx *fc = ud;
    if (!n) return;
    if ((VAL_TAG(n) == NODE_RETURN || VAL_TAG(n) == NODE_BREAK ||
         VAL_TAG(n) == NODE_CONTINUE || VAL_TAG(n) == NODE_TRY) && fin_seen(n))
        return;
    if (VAL_TAG(n) == NODE_FN_DECL || VAL_TAG(n) == NODE_LAMBDA || is_type_decl(n)) {
        /* a function's exits are its own */
        FinCtx inner = {0};
        wv_children(n, fin_walk, &inner);
        return;
    }
    if (VAL_TAG(n) == NODE_TRY) {
        Node *fin = fin_of(n);
        if (fc->n < 64) {
            int k = fc->n++;
            fc->fin[k] = fin;
            fc->in_body[k] = 1;
            fc->loops_inside[k] = 0;
            fc->n_labels[k] = 0;
            fin_walk(&n->try_.body, fc);
            fc->in_body[k] = 0;
            for (int j = 0; j < n->try_.catch_arms.len; j++)
                fin_walk(&n->try_.catch_arms.items[j].body, fc);
            fc->n--;
        }
        return;
    }
    if (fin_is_loop(n)) {
        const char *lbl = fin_loop_label(n);
        for (int i = 0; i < fc->n; i++) {
            fc->loops_inside[i]++;
            if (lbl && fc->n_labels[i] < 16) fc->labels[i][fc->n_labels[i]++] = (char *)lbl;
        }
        wv_children(n, fin_walk, ud);
        for (int i = 0; i < fc->n; i++) {
            fc->loops_inside[i]--;
            if (lbl && fc->n_labels[i] > 0) fc->n_labels[i]--;
        }
        return;
    }
    if (fc->n > 0 && VAL_TAG(n) == NODE_UNARY && n->unary.op[0] == '?' && !n->unary.op[1]) {
        /* x? leaves the function on an Err: spell the return out, so it
           gets the finallys like any other
             match x { Err(_) => return __q, Ok(v) => v, _ => __q } */
        Span sp = n->span;
        char q[32], v[32];
        snprintf(q, sizeof q, "__q%d", g_fin_seq);
        snprintf(v, sizeof v, "__qv%d", g_fin_seq++);
        Node *m = node_new(NODE_MATCH, sp);
        m->match.subject = n->unary.expr;
        n->unary.expr = NULL;
        m->match.arms = matcharmlist_new();
        /* bind the whole value first: q @ ... */
        MatchArm a1 = {0}, a2 = {0}, a3 = {0};
        Node *perr = node_new(NODE_PAT_ENUM, sp);
        perr->pat_enum.path = xs_strdup("Err");
        perr->pat_enum.args = nodelist_new();
        nodelist_push(&perr->pat_enum.args, node_new(NODE_PAT_WILD, sp));
        Node *cap = node_new(NODE_PAT_CAPTURE, sp);
        cap->pat_capture.name = xs_strdup(q);
        cap->pat_capture.pattern = perr;
        a1.pattern = cap;
        Node *ret = node_new(NODE_RETURN, sp);
        ret->ret.value = fin_mk_ident(q, sp);
        a1.body = ret;
        Node *pok = node_new(NODE_PAT_ENUM, sp);
        pok->pat_enum.path = xs_strdup("Ok");
        pok->pat_enum.args = nodelist_new();
        Node *pv = node_new(NODE_PAT_IDENT, sp);
        pv->pat_ident.name = xs_strdup(v);
        nodelist_push(&pok->pat_enum.args, pv);
        a2.pattern = pok;
        a2.body = fin_mk_ident(v, sp);
        Node *pall = node_new(NODE_PAT_IDENT, sp);
        pall->pat_ident.name = xs_strdup(q);
        a3.pattern = pall;
        a3.body = fin_mk_ident(q, sp);
        matcharmlist_push(&m->match.arms, a1);
        matcharmlist_push(&m->match.arms, a2);
        matcharmlist_push(&m->match.arms, a3);
        node_free(n);
        *slot = m;
        fin_walk(slot, ud);
        return;
    }
    wv_children(n, fin_walk, ud);
    if (fc->n == 0) return;
    if (VAL_TAG(n) == NODE_RETURN) {
        Node *v = n->ret.value;
        n->ret.value = NULL;
        *slot = fin_wrap(n, fc, 0, v ? v : node_new(NODE_LIT_NULL, n->span));
    } else if (VAL_TAG(n) == NODE_BREAK || VAL_TAG(n) == NODE_CONTINUE) {
        const char *label = VAL_TAG(n) == NODE_BREAK ? n->brk.label : n->cont.label;
        int from = fin_left_by_jump(fc, label);
        if (from < fc->n) {
            if (VAL_TAG(n) == NODE_BREAK && n->brk.value) {
                /* break v: v first, then the finallys */
                Span sp = n->span;
                char nm[32];
                snprintf(nm, sizeof nm, "__fb%d", g_fin_seq++);
                Node *let = node_new(NODE_LET, sp);
                let->let.name = xs_strdup(nm);
                let->let.value = n->brk.value;
                Node *id = node_new(NODE_IDENT, sp);
                id->ident.name = xs_strdup(nm);
                n->brk.value = id;
                Node *blk = fin_wrap(n, fc, from, NULL);
                /* put the let first */
                nodelist_push(&blk->block.stmts, NULL);
                for (int k = blk->block.stmts.len - 1; k > 0; k--)
                    blk->block.stmts.items[k] = blk->block.stmts.items[k - 1];
                blk->block.stmts.items[0] = let;
                *slot = blk;
            } else {
                *slot = fin_wrap(n, fc, from, NULL);
            }
        }
    }
}

void lower_finally(Node *program) {
    FinCtx fc = {0};
    g_fin_nseen = 0;
    g_fin_ntry = 0;
    fin_restructure(&program, NULL);
    fin_walk(&program, &fc);
    /* the finallys were copied wherever they run */
    for (int i = 0; i < g_fin_ntry; i++) node_free(g_fin_body[i]);
    g_fin_ntry = 0;
}
