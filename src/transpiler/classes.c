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
