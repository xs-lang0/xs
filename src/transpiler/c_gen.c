#include "transpiler/classes.h"
#include "transpiler/c_gen.h"
#include "transpiler/c_runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <inttypes.h>
#include <math.h>
#include <sys/stat.h>

#include "core/strbuf.h"
#include "core/xs.h"
#include "core/value.h"
#include "core/xs_bigint.h"
#include "core/utf8.h"
#include "core/lexer.h"
#include "core/parser.h"
#include "diagnostic/diagnostic.h"
#include "runtime/builtins.h"
#include "vm/bytecode.h"
#include "vm/compiler.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

/* C from the bytecode: every function the compiler makes becomes a C
   function, its locals and operand slots C variables, each opcode a line
   or two that does the work or calls the runtime (c_runtime.c). The
   compiler has already settled scoping, patterns, defaults, finally and
   the rest, so they mean here what they mean on the VM.

   Errors don't jump: the runtime sets xs_err and returns, and the code
   after each operation that can fail goes to the handler the operation is
   inside of.

   A function that has to stop halfway (a generator, or one with a
   `handle`) keeps its variables in an xs_frame and starts with a switch
   to where it left off. */

/* ---- copies of syntax trees, for the other targets ---- */

int c_clone_failures = 0;

static NodeList c_clone_nodelist(NodeList src) {
    NodeList r = nodelist_new();
    if (!src.items) return r;
    for (int i = 0; i < src.len; i++)
        nodelist_push(&r, c_clone_node(src.items[i]));
    return r;
}
static NodePairList c_clone_nodepairlist(NodePairList src) {
    NodePairList r = nodepairlist_new();
    for (int i = 0; i < src.len; i++)
        nodepairlist_push(&r, src.items[i].key, c_clone_node(src.items[i].val));
    return r;
}
static ParamList c_clone_paramlist(ParamList src) {
    ParamList r = paramlist_new();
    for (int i = 0; i < src.len; i++) {
        Param p = src.items[i];
        Param np = (Param){0};
        np.name = p.name ? xs_strdup(p.name) : NULL;
        np.pattern = c_clone_node(p.pattern);
        np.default_val = c_clone_node(p.default_val);
        np.variadic = p.variadic;
        np.keyword_only = p.keyword_only;
        np.type_ann = NULL;     /* type info is for sema, not codegen */
        np.contract = NULL;
        np.span = p.span;
        paramlist_push(&r, np);
    }
    return r;
}

Node *c_clone_node(Node *src) {
    if (!src) return NULL;
    Node *n = node_new(VAL_TAG(src), src->span);
    switch (VAL_TAG(src)) {
    case NODE_IDENT:
        n->ident.name = src->ident.name ? xs_strdup(src->ident.name) : NULL;
        break;
    case NODE_LIT_INT:    n->lit_int.ival = src->lit_int.ival; break;
    case NODE_LIT_FLOAT:  n->lit_float.fval = src->lit_float.fval; break;
    case NODE_LIT_BOOL:   n->lit_bool.bval = src->lit_bool.bval; break;
    case NODE_LIT_NULL:   break;
    case NODE_LIT_STRING:
        n->lit_string.sval = src->lit_string.sval ? xs_strdup(src->lit_string.sval) : NULL;
        n->lit_string.parts = c_clone_nodelist(src->lit_string.parts);
        n->lit_string.interpolated = src->lit_string.interpolated;
        break;
    case NODE_INTERP_STRING:
        n->lit_string.sval = src->lit_string.sval ? xs_strdup(src->lit_string.sval) : NULL;
        n->lit_string.parts = c_clone_nodelist(src->lit_string.parts);
        n->lit_string.interpolated = 1;
        break;
    case NODE_BINOP:
        memcpy(n->binop.op, src->binop.op, sizeof n->binop.op);
        n->binop.left = c_clone_node(src->binop.left);
        n->binop.right = c_clone_node(src->binop.right);
        break;
    case NODE_UNARY:
        memcpy(n->unary.op, src->unary.op, sizeof n->unary.op);
        n->unary.expr = c_clone_node(src->unary.expr);
        n->unary.prefix = src->unary.prefix;
        break;
    case NODE_CALL:
        n->call.callee = c_clone_node(src->call.callee);
        n->call.args = c_clone_nodelist(src->call.args);
        n->call.kwargs = c_clone_nodepairlist(src->call.kwargs);
        break;
    case NODE_METHOD_CALL:
        n->method_call.obj = c_clone_node(src->method_call.obj);
        n->method_call.method = src->method_call.method ? xs_strdup(src->method_call.method) : NULL;
        n->method_call.args = c_clone_nodelist(src->method_call.args);
        n->method_call.kwargs = c_clone_nodepairlist(src->method_call.kwargs);
        n->method_call.optional = src->method_call.optional;
        break;
    case NODE_INDEX:
        n->index.obj = c_clone_node(src->index.obj);
        n->index.index = c_clone_node(src->index.index);
        break;
    case NODE_FIELD:
        n->field.obj = c_clone_node(src->field.obj);
        n->field.name = src->field.name ? xs_strdup(src->field.name) : NULL;
        n->field.optional = src->field.optional;
        break;
    case NODE_ASSIGN:
        memcpy(n->assign.op, src->assign.op, sizeof n->assign.op);
        n->assign.target = c_clone_node(src->assign.target);
        n->assign.value = c_clone_node(src->assign.value);
        break;
    case NODE_IF:
        n->if_expr.cond = c_clone_node(src->if_expr.cond);
        n->if_expr.then = c_clone_node(src->if_expr.then);
        n->if_expr.elif_conds = c_clone_nodelist(src->if_expr.elif_conds);
        n->if_expr.elif_thens = c_clone_nodelist(src->if_expr.elif_thens);
        n->if_expr.else_branch = c_clone_node(src->if_expr.else_branch);
        break;
    case NODE_WHILE:
        n->while_loop.cond = c_clone_node(src->while_loop.cond);
        n->while_loop.body = c_clone_node(src->while_loop.body);
        n->while_loop.label = src->while_loop.label ? xs_strdup(src->while_loop.label) : NULL;
        break;
    case NODE_FOR:
        n->for_loop.pattern = c_clone_node(src->for_loop.pattern);
        n->for_loop.iter = c_clone_node(src->for_loop.iter);
        n->for_loop.body = c_clone_node(src->for_loop.body);
        n->for_loop.label = src->for_loop.label ? xs_strdup(src->for_loop.label) : NULL;
        break;
    case NODE_LOOP:
        n->loop.body = c_clone_node(src->loop.body);
        n->loop.label = src->loop.label ? xs_strdup(src->loop.label) : NULL;
        break;
    case NODE_RETURN:
        n->ret.value = c_clone_node(src->ret.value);
        break;
    case NODE_BREAK:
        n->brk.label = src->brk.label ? xs_strdup(src->brk.label) : NULL;
        n->brk.value = c_clone_node(src->brk.value);
        break;
    case NODE_CONTINUE:
        n->cont.label = src->cont.label ? xs_strdup(src->cont.label) : NULL;
        break;
#define DUP(f) n->f = src->f ? xs_strdup(src->f) : NULL
#define CLONE(f) n->f = c_clone_node(src->f)
#define CLONE_LIST(f) n->f = c_clone_nodelist(src->f)
    case NODE_LIT_BIGINT: DUP(lit_bigint.bigint_str); break;
    case NODE_LIT_CHAR:   n->lit_char.cval = src->lit_char.cval; break;
    case NODE_LIT_REGEX:  DUP(lit_regex.pattern); break;
    case NODE_LIT_DURATION: n->lit_duration.ns = src->lit_duration.ns; break;
    case NODE_SCOPE:
        n->scope.nparts = src->scope.nparts;
        n->scope.parts = xs_calloc((size_t)src->scope.nparts + 1, sizeof(char *));
        for (int i = 0; i < src->scope.nparts; i++)
            n->scope.parts[i] = xs_strdup(src->scope.parts[i]);
        break;
    case NODE_MATCH:
        CLONE(match.subject);
        n->match.arms = (MatchArmList){0};
        for (int i = 0; i < src->match.arms.len; i++) {
            MatchArm *from = &src->match.arms.items[i], a = {0};
            a.pattern = c_clone_node(from->pattern);
            a.guard = c_clone_node(from->guard);
            a.body = c_clone_node(from->body);
            a.span = from->span;
            matcharmlist_push(&n->match.arms, a);
        }
        break;
    case NODE_CAST: CLONE(cast.expr); DUP(cast.type_name); break;
    case NODE_STRUCT_INIT:
        DUP(struct_init.path);
        n->struct_init.fields = c_clone_nodepairlist(src->struct_init.fields);
        CLONE(struct_init.rest);
        break;
    case NODE_SPREAD: CLONE(spread.expr); break;
    case NODE_LIST_COMP:
        CLONE(list_comp.element);
        CLONE_LIST(list_comp.clause_pats);
        CLONE_LIST(list_comp.clause_iters);
        CLONE_LIST(list_comp.clause_conds);
        break;
    case NODE_MAP_COMP:
        CLONE(map_comp.key); CLONE(map_comp.value);
        CLONE_LIST(map_comp.clause_pats);
        CLONE_LIST(map_comp.clause_iters);
        CLONE_LIST(map_comp.clause_conds);
        break;
    case NODE_NURSERY: CLONE(nursery_.body); break;
    case NODE_PAUSE:   CLONE(pause_.duration); break;
    case NODE_DEL:     DUP(del_.name); break;
    case NODE_DO_EXPR: CLONE(do_expr.body); break;
    case NODE_WITH: CLONE(with_.expr); DUP(with_.name); CLONE(with_.body); break;
    case NODE_PAT_WILD: break;
    case NODE_PAT_IDENT:
        DUP(pat_ident.name);
        n->pat_ident.mutable = src->pat_ident.mutable;
        break;
    case NODE_PAT_LIT:
        n->pat_lit = src->pat_lit;
        DUP(pat_lit.sval);
        break;
    case NODE_PAT_TUPLE: CLONE_LIST(pat_tuple.elems); break;
    case NODE_PAT_STRUCT:
        DUP(pat_struct.path);
        n->pat_struct.fields = c_clone_nodepairlist(src->pat_struct.fields);
        CLONE_LIST(pat_struct.defaults);
        n->pat_struct.rest = src->pat_struct.rest;
        break;
    case NODE_PAT_ENUM: DUP(pat_enum.path); CLONE_LIST(pat_enum.args); break;
    case NODE_PAT_OR: CLONE(pat_or.left); CLONE(pat_or.right); break;
    case NODE_PAT_RANGE:
        CLONE(pat_range.start); CLONE(pat_range.end);
        n->pat_range.inclusive = src->pat_range.inclusive;
        break;
    case NODE_PAT_SLICE: CLONE_LIST(pat_slice.elems); DUP(pat_slice.rest); break;
    case NODE_PAT_GUARD: CLONE(pat_guard.pattern); CLONE(pat_guard.guard); break;
    case NODE_PAT_EXPR: CLONE(pat_expr.expr); break;
    case NODE_PAT_CAPTURE: DUP(pat_capture.name); CLONE(pat_capture.pattern); break;
    case NODE_PAT_STRING_CONCAT: DUP(pat_str_concat.prefix); CLONE(pat_str_concat.rest); break;
    case NODE_PAT_REGEX: DUP(pat_regex.pattern); break;
    case NODE_PAT_MAP:
        n->pat_map.nfields = src->pat_map.nfields;
        n->pat_map.rest = src->pat_map.rest;
        n->pat_map.keys = xs_calloc((size_t)src->pat_map.nfields + 1, sizeof(char *));
        n->pat_map.sub = xs_calloc((size_t)src->pat_map.nfields + 1, sizeof(Node *));
        for (int i = 0; i < src->pat_map.nfields; i++) {
            n->pat_map.keys[i] = xs_strdup(src->pat_map.keys[i]);
            n->pat_map.sub[i] = c_clone_node(src->pat_map.sub[i]);
        }
        break;
#undef DUP
#undef CLONE
#undef CLONE_LIST
    case NODE_LET: case NODE_VAR:
        n->let.name = src->let.name ? xs_strdup(src->let.name) : NULL;
        n->let.pattern = c_clone_node(src->let.pattern);
        n->let.value = c_clone_node(src->let.value);
        n->let.mutable = src->let.mutable;
        n->let.is_scoped = src->let.is_scoped;
        n->let.is_pub = src->let.is_pub;
        n->let.type_ann = NULL;
        n->let.contract = NULL;
        break;
    case NODE_CONST:
        n->const_.name = src->const_.name ? xs_strdup(src->const_.name) : NULL;
        n->const_.value = c_clone_node(src->const_.value);
        n->const_.type_ann = NULL;
        n->const_.contract = NULL;
        n->const_.is_pub = src->const_.is_pub;
        break;
    case NODE_EXPR_STMT:
        n->expr_stmt.expr = c_clone_node(src->expr_stmt.expr);
        n->expr_stmt.has_semicolon = src->expr_stmt.has_semicolon;
        break;
    case NODE_BLOCK:
        n->block.stmts = c_clone_nodelist(src->block.stmts);
        n->block.expr = c_clone_node(src->block.expr);
        n->block.has_decls = -1;
        n->block.is_unsafe = src->block.is_unsafe;
        break;
    case NODE_THROW:
        n->throw_.value = c_clone_node(src->throw_.value);
        break;
    case NODE_TRY:
        n->try_.body = c_clone_node(src->try_.body);
        n->try_.finally_block = c_clone_node(src->try_.finally_block);
        n->try_.catch_arms = (MatchArmList){0};
        for (int i = 0; i < src->try_.catch_arms.len; i++) {
            MatchArm a = (MatchArm){0};
            a.pattern = c_clone_node(src->try_.catch_arms.items[i].pattern);
            a.guard = c_clone_node(src->try_.catch_arms.items[i].guard);
            a.body = c_clone_node(src->try_.catch_arms.items[i].body);
            if (n->try_.catch_arms.len >= n->try_.catch_arms.cap) {
                n->try_.catch_arms.cap = n->try_.catch_arms.cap ? n->try_.catch_arms.cap * 2 : 4;
                n->try_.catch_arms.items = (MatchArm*)realloc(
                    n->try_.catch_arms.items,
                    n->try_.catch_arms.cap * sizeof(MatchArm));
            }
            n->try_.catch_arms.items[n->try_.catch_arms.len++] = a;
        }
        break;
    case NODE_RANGE:
        n->range.start = c_clone_node(src->range.start);
        n->range.end = c_clone_node(src->range.end);
        n->range.inclusive = src->range.inclusive;
        break;
    case NODE_LIT_ARRAY: case NODE_LIT_TUPLE:
        n->lit_array.elems = c_clone_nodelist(src->lit_array.elems);
        n->lit_array.repeat_val = c_clone_node(src->lit_array.repeat_val);
        n->lit_array.repeat_cnt = c_clone_node(src->lit_array.repeat_cnt);
        break;
    case NODE_LIT_MAP:
        n->lit_map.keys = c_clone_nodelist(src->lit_map.keys);
        n->lit_map.vals = c_clone_nodelist(src->lit_map.vals);
        break;
    case NODE_LAMBDA:
        n->lambda.params = c_clone_paramlist(src->lambda.params);
        n->lambda.body = c_clone_node(src->lambda.body);
        n->lambda.is_generator = src->lambda.is_generator;
        break;
    case NODE_FN_DECL:
        n->fn_decl.name = src->fn_decl.name ? xs_strdup(src->fn_decl.name) : NULL;
        n->fn_decl.params = c_clone_paramlist(src->fn_decl.params);
        n->fn_decl.body = c_clone_node(src->fn_decl.body);
        n->fn_decl.is_async = src->fn_decl.is_async;
        n->fn_decl.is_pub = src->fn_decl.is_pub;
        n->fn_decl.is_generator = src->fn_decl.is_generator;
        n->fn_decl.is_pure = src->fn_decl.is_pure;
        n->fn_decl.is_test = src->fn_decl.is_test;
        n->fn_decl.is_static = src->fn_decl.is_static;
        n->fn_decl.is_macro = src->fn_decl.is_macro;
        n->fn_decl.deprecated_msg = NULL;
        n->fn_decl.ret_type = NULL;
        n->fn_decl.type_params = NULL;
        n->fn_decl.type_bounds = NULL;
        n->fn_decl.type_param_variance = NULL;
        n->fn_decl.n_type_params = 0;
        n->fn_decl.decorators = NULL;
        n->fn_decl.n_decorators = 0;
        break;
    case NODE_DEFER:
        n->defer_.body = c_clone_node(src->defer_.body);
        break;
    case NODE_YIELD:
        n->yield_.value = c_clone_node(src->yield_.value);
        break;
    case NODE_AWAIT:
        n->await_.expr = c_clone_node(src->await_.expr);
        break;
    case NODE_SPAWN:
        n->spawn_.expr = c_clone_node(src->spawn_.expr);
        break;
    default:
        /* Unknown node tag in a trait default-method body; degrade to a
         * null literal rather than risk a shallow memcpy that would
         * leave dangling pointers. Trait default methods are typically
         * single expressions (string lit, arithmetic, method call), so
         * hitting this case is rare in practice. */
        node_free(n);
        c_clone_failures++;
        return node_new(NODE_LIT_NULL, span_zero());
    }
    return n;
}

#ifdef XSC_ENABLE_VM

/* ---- the program: its files, their functions and their names ---- */

typedef struct {
    char *name;
    int stores;         /* STORE_GLOBALs of it */
    XSProto *fn;        /* what the only one of them stores, if a function */
    const char *module; /* ... or an import */
} CGlobal;

typedef struct {
    XSProto *main;
    Node *ast;
    char *path;
    int from;           /* the module that brought it in */
    int once;           /* an installed package: loaded the first time only */
    CGlobal *globals;
    int n_globals, cap_globals;
} CModule;

/* a try, or the body or an arm of a handle, that code can be inside of */
typedef enum { CT_CATCH, CT_FINALLY, CT_BODY, CT_ARM } CTryKind;
typedef struct { CTryKind kind; int prev, target, depth, used; } CTry;

typedef struct {
    int at, body, arm, over;        /* EFFECT_HANDLE, its parts, what follows */
    int lo, hi;                     /* locals the arms own */
} CHandle;

typedef struct CFn {
    XSProto *p;
    struct CFn *up;
    int mod, id;
    int frame;                      /* keeps its state in an xs_frame */
    int tails;                      /* may answer with a tail call */
    int defers, nursery, loads_self;
    int *depth, *chain;             /* operands and innermost try at each ip */
    char *label, *entry;            /* jumped to; entered through the switch */
    unsigned char *boxed, *unset;   /* locals: captured; may be unset */
    const char **mods;              /* locals that hold a standard module */
    int *box_at, n_boxes;
    int max_depth;
    CTry *tries;
    int n_tries, cap_tries;
    CHandle *handles;
    int n_handles;
} CFn;

static struct {
    CModule *mods;
    int n_mods, cap_mods;
    CFn **fns;
    int n_fns, cap_fns;
    char **keys;                    /* names used as fields and methods */
    int n_keys, cap_keys;
    char **used;                    /* what's used of a module: "fs.read" */
    int n_used, cap_used;
    char **imports;                 /* standard modules */
    int n_imports, cap_imports;
    const char *file;
    int failed;
    int need_eff, need_task, need_re;
} G;

#define GROW(arr, n, cap) do { if ((n) == (cap)) { \
    (cap) = (cap) ? (cap) * 2 : 16; \
    (arr) = xs_realloc((arr), (size_t)(cap) * sizeof *(arr)); } } while (0)

/* one line on stderr, and no output */
static void refuse(XSProto *p, int ip, const char *fmt, ...) {
    char what[256];
    va_list ap;
    if (G.failed) return;
    va_start(ap, fmt);
    vsnprintf(what, sizeof what, fmt, ap);
    va_end(ap);
    const char *file = p && p->source_file ? p->source_file : G.file;
    int line = 0;
    for (int i = ip; p && p->chunk.lines && i >= 0 && !line; i--) line = p->chunk.lines[i];
    fprintf(stderr, "error: --emit c can't take %s", what);
    if (file && line) fprintf(stderr, " (%s:%d)", file, line);
    else if (file) fprintf(stderr, " (%s)", file);
    fprintf(stderr, "; run the program with xs\n");
    G.failed = 1;
}

static const char *const_str(XSProto *p, Instruction in) {
    Value *v = p->chunk.consts[INSTR_Bx(in)];
    return VAL_TAG(v) == XS_STR ? v->s : "";
}

static int builtin_index(const char *name) {
    for (int i = 0; c_builtins()[i].name; i++)
        if (strcmp(c_builtins()[i].name, name) == 0) return i;
    return -1;
}

static CGlobal *global_of(int mod, const char *name) {
    CModule *m = &G.mods[mod];
    for (int i = 0; i < m->n_globals; i++)
        if (strcmp(m->globals[i].name, name) == 0) return &m->globals[i];
    GROW(m->globals, m->n_globals, m->cap_globals);
    CGlobal *g = &m->globals[m->n_globals++];
    memset(g, 0, sizeof *g);
    g->name = xs_strdup(name);
    return g;
}

static int key_of(const char *name) {
    for (int i = 0; i < G.n_keys; i++) if (strcmp(G.keys[i], name) == 0) return i;
    GROW(G.keys, G.n_keys, G.cap_keys);
    G.keys[G.n_keys] = xs_strdup(name);
    return G.n_keys++;
}

/* name as part of a C identifier */
static void put_id(SB *s, const char *name) {
    for (const char *c = name; *c; c++) {
        if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_') sb_addc(s, *c);
        else sb_printf(s, "x%02x", (unsigned char)*c);
    }
}
static void put_global(SB *s, int mod, const char *name) {
    /* a method in xs goes with the kinds of value it's for */
    sb_printf(s, "G%d_", mod);
    put_id(s, name);
    if (mod == 0 && strncmp(name, "__xs_m_", 7) == 0) sb_add(s, "[0]");
}
static void put_str(SB *s, const char *t) {
    sb_addc(s, '"');
    for (int col = 0; *t; t++, col++) {
        unsigned char c = (unsigned char)*t;
        if (col && col % 400 == 0) sb_add(s, "\" \"");
        if (c == '"' || c == '\\') sb_printf(s, "\\%c", c);
        else if (c == '\n') sb_add(s, "\\n");
        else if (c == '\t') sb_add(s, "\\t");
        else if (c < 32 || c > 126 || c == '?') sb_printf(s, "\\%03o", c);
        else sb_addc(s, (char)c);
    }
    sb_addc(s, '"');
}

/* ---- reading a function ---- */

static int jump_to(XSProto *p, int ip) { return ip + 1 + INSTR_sBx(p->chunk.code[ip]); }

/* operands an opcode takes and leaves */
static void op_effect(Instruction in, int *pops, int *pushes) {
    int a = (int)INSTR_A(in), c = (int)INSTR_C(in);
    *pops = 0; *pushes = 0;
    switch (INSTR_OPCODE(in)) {
    case OP_PUSH_CONST: case OP_PUSH_NULL: case OP_PUSH_TRUE: case OP_PUSH_FALSE: case OP_LOAD_LOCAL:
    case OP_LOAD_UPVALUE: case OP_LOAD_GLOBAL: case OP_MAKE_CLOSURE: case OP_IMPORT: case OP_ARG_GIVEN:
        *pushes = 1; break;
    case OP_POP: case OP_STORE_LOCAL: case OP_STORE_UPVALUE: case OP_STORE_GLOBAL: case OP_JUMP_IF_FALSE:
    case OP_JUMP_IF_TRUE: case OP_THROW: case OP_RETURN:
        *pops = 1; break;
    case OP_DUP: *pops = 1; *pushes = 2; break;
    case OP_SWAP: *pops = *pushes = 2; break;
    case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD: case OP_POW: case OP_EQ: case OP_NEQ:
    case OP_LT: case OP_GT: case OP_LTE: case OP_GTE: case OP_CONCAT: case OP_INDEX_GET: case OP_MAKE_RANGE:
    case OP_BAND: case OP_BOR: case OP_BXOR: case OP_SHL: case OP_SHR: case OP_FLOOR_DIV: case OP_SPACESHIP:
    case OP_IN: case OP_IS: case OP_EQ_STRICT: case OP_MAP_MERGE: case OP_INHERIT: case OP_SEND: case OP_ITER_GET:
        *pops = 2; *pushes = 1; break;
    case OP_NEG: case OP_NOT: case OP_BNOT: case OP_LOAD_FIELD: case OP_ITER_LEN: case OP_AWAIT: case OP_SPAWN:
    case OP_EFFECT_RESUME: case OP_IMPORT_ITEM: case OP_HANDLE_BODY_END: case OP_EFFECT_DONE:
        *pops = *pushes = 1; break;
    case OP_YIELD: *pops = 1; break;
    case OP_IN_RANGE: *pops = 3; *pushes = 1; break;
    case OP_INDEX_SET: case OP_IMPL_METHOD: *pops = 3; break;
    case OP_STORE_FIELD: case OP_TRAIT_APPLY: *pops = 2; break;
    case OP_MAKE_ARRAY: case OP_MAKE_TUPLE: *pops = c; *pushes = 1; break;
    case OP_MAKE_MAP: *pops = 2 * c; *pushes = 1; break;
    case OP_METHOD_CALL: *pops = a + 1; *pushes = 1; break;
    case OP_CALL: case OP_TAIL_CALL: *pops = c + 1; *pushes = 1; break;
    case OP_CALL_KW: *pops = a + 2 * c + 1; *pushes = 1; break;
    case OP_EFFECT_CALL: *pops = a; *pushes = 1; break;
    case OP_MAKE_CLASS: *pops = 2 * a; *pushes = 1; break;
    case OP_MAKE_INST: *pops = a + 1; *pushes = 1; break;
    case OP_DEFER_PUSH: *pops = a ? 1 : 0; break;
    default: break;
    }
}

static int add_try(CFn *f, CTryKind kind, int prev, int target, int depth) {
    GROW(f->tries, f->n_tries, f->cap_tries);
    f->tries[f->n_tries] = (CTry){ kind, prev, target, depth, 0 };
    return f->n_tries++;
}

/* the innermost handle part ip is in: 2k for handle k's body, 2k+1 for
   its arms, -1 outside */
static int part_of(CFn *f, int ip) {
    int best = -1, size = 1 << 30;
    for (int k = 0; k < f->n_handles; k++) {
        CHandle *h = &f->handles[k];
        int r = ip >= h->body && ip < h->arm ? 2 * k : ip >= h->arm && ip < h->over ? 2 * k + 1 : -1;
        if (r >= 0 && h->over - h->body < size) { best = r; size = h->over - h->body; }
    }
    return best;
}
static int part_up(CFn *f, int part) {
    /* the part the whole handle is in */
    int best = -1, size = 1 << 30, at = f->handles[part / 2].at;
    for (int k = 0; k < f->n_handles; k++) {
        CHandle *h = &f->handles[k];
        int r = at >= h->body && at < h->arm ? 2 * k : at >= h->arm && at < h->over ? 2 * k + 1 : -1;
        if (r >= 0 && h->over - h->body < size) { best = r; size = h->over - h->body; }
    }
    return best;
}
/* how many handle parts a jump from one ip to another leaves */
static int parts_left(CFn *f, int from, int to) {
    int n = 0;
    for (int r = part_of(f, from); r >= 0; r = part_up(f, r), n++) {
        CHandle *h = &f->handles[r / 2];
        if (r & 1 ? to >= h->arm && to < h->over : to >= h->body && to < h->arm) break;
    }
    return n;
}

/* Where code can still go. A place reached two ways takes the depth it
   has when run straight into, so those go first and jumps wait. */
typedef struct { int ip, depth, chain; } Edge;
typedef struct { Edge *e; int n, cap; } Work;
static void later(CFn *f, Work *w, int from, int to, int depth, int chain) {
    if (to < 0 || to >= f->p->chunk.len) return;
    /* leaving a handle leaves what was opened in it */
    for (int n = from >= 0 ? parts_left(f, from, to) : 0; n > 0 && chain >= 0; chain = f->tries[chain].prev)
        if (f->tries[chain].kind >= CT_BODY) n--;
    GROW(w->e, w->n, w->cap);
    w->e[w->n++] = (Edge){ to, depth < 0 ? 0 : depth, chain };
}

/* The depth a loop's end is meant to have: a break can come with a value,
   or from the middle of an expression, and what matters after the loop is
   the depth it started at (one more when the loop's value is used). */
static int loop_end_depth(CFn *f, int ip) {
    Instruction *c = f->p->chunk.code;
    if (ip >= 1 && INSTR_OPCODE(c[ip - 1]) == OP_JUMP && INSTR_sBx(c[ip - 1]) < 0) {
        int top = jump_to(f->p, ip - 1);
        return top >= 0 ? f->depth[top] : -1;
    }
    if (ip >= 2 && INSTR_OPCODE(c[ip - 1]) == OP_PUSH_NULL && INSTR_OPCODE(c[ip - 2]) == OP_JUMP &&
        INSTR_sBx(c[ip - 2]) < 0) {
        int top = jump_to(f->p, ip - 2);
        return top >= 0 && f->depth[top] >= 0 ? f->depth[top] + 1 : -1;
    }
    return -1;
}

static void read_fn(CFn *f) {
    XSProto *p = f->p;
    XSChunk *ch = &p->chunk;
    int n = ch->len;
    f->depth = xs_malloc((size_t)(n + 1) * sizeof(int));
    f->chain = xs_malloc((size_t)(n + 1) * sizeof(int));
    f->label = xs_calloc((size_t)n + 1, 1);
    f->entry = xs_calloc((size_t)n + 1, 1);
    f->boxed = xs_calloc((size_t)p->nlocals + 1, 1);
    f->unset = xs_calloc((size_t)p->nlocals + 1, 1);
    f->mods = xs_calloc((size_t)p->nlocals + 1, sizeof *f->mods);
    f->box_at = xs_calloc((size_t)p->nlocals + 1, sizeof(int));
    for (int i = 0; i <= n; i++) { f->depth[i] = -1; f->chain[i] = -1; }

    for (int i = 0; i < p->n_inner; i++)
        for (int u = 0; u < p->inner[i]->n_upvalues; u++)
            if (p->inner[i]->uv_descs[u].is_local) f->boxed[p->inner[i]->uv_descs[u].index] = 1;
    for (int i = 0; i < p->nlocals; i++) if (f->boxed[i]) f->box_at[i] = f->n_boxes++;

    for (int ip = 0; ip < n; ip++)
        if (INSTR_OPCODE(ch->code[ip]) == OP_EFFECT_HANDLE) f->n_handles++;
    f->handles = xs_calloc((size_t)f->n_handles + 1, sizeof *f->handles);
    for (int ip = 0, k = 0; ip < n; ip++) {
        Instruction in = ch->code[ip];
        switch (INSTR_OPCODE(in)) {
        case OP_EFFECT_HANDLE: {
            CHandle *h = &f->handles[k++];
            h->at = ip; h->body = ip + 1; h->arm = jump_to(p, ip); h->over = jump_to(p, h->arm - 1);
            /* the arms' locals come after the body's: theirs start with the
               first one they store to */
            h->lo = h->hi = p->nlocals;
            int lo = p->nlocals, hi = 0;
            for (int i = h->arm; i < h->over; i++)
                if (INSTR_OPCODE(ch->code[i]) == OP_STORE_LOCAL) {
                    int s = (int)INSTR_Bx(ch->code[i]);
                    if (lo == p->nlocals) lo = s;
                    if (s + 1 > hi) hi = s + 1;
                }
            if (hi > lo) { h->lo = lo; h->hi = hi; }
            f->frame = 1;
            G.need_eff = 1;
            break;
        }
        case OP_DEL_LOCAL: f->unset[INSTR_Bx(in)] = 1; break;
        case OP_DEFER_PUSH: f->defers = 1; break;
        case OP_TAIL_CALL: f->tails = 1; break;
        case OP_NURSERY_BEGIN: f->nursery = 1; G.need_task = 1; break;
        case OP_SPAWN: case OP_AWAIT: case OP_SEND: G.need_task = 1; break;
        case OP_EFFECT_CALL: case OP_EFFECT_RESUME: G.need_eff = 1; break;
        default: break;
        }
    }
    if (p->is_generator) f->frame = 1;
    if (f->frame) f->tails = 0;

    Work w = {0};
    later(f, &w, -1, 0, 0, -1);
    for (int at = 0, ip = -1, d = 0, c = -1; ip >= 0 || at < w.n;) {
        if (ip < 0 || ip >= n || f->depth[ip] >= 0) {
            ip = -1;
            if (at < w.n) { ip = w.e[at].ip; d = w.e[at].depth; c = w.e[at].chain; at++; }
            if (ip < 0 || f->depth[ip] >= 0) { ip = -1; continue; }
        }
        f->depth[ip] = d;
        f->chain[ip] = c;
        int pops, pushes;
        Instruction in = ch->code[ip];
        Opcode op = INSTR_OPCODE(in);
        op_effect(in, &pops, &pushes);
        int after = (d > pops ? d - pops : 0) + pushes, to;
        if (after > f->max_depth) f->max_depth = after;
        if (d > f->max_depth) f->max_depth = d;
        switch (op) {
        case OP_JUMP:
            to = jump_to(p, ip);
            f->label[to] = 1;
            if (to > ip && loop_end_depth(f, to) >= 0) later(f, &w, ip, to, loop_end_depth(f, to), c);
            else later(f, &w, ip, to, d, c);
            ip = -1;
            continue;
        case OP_JUMP_IF_FALSE: case OP_JUMP_IF_TRUE:
            f->label[jump_to(p, ip)] = 1;
            later(f, &w, ip, jump_to(p, ip), after, c);
            break;
        case OP_ITER_GET:
            f->label[jump_to(p, ip)] = 1;
            later(f, &w, ip, jump_to(p, ip), after - 1, c);
            break;
        case OP_DEFER_PUSH:
            f->label[jump_to(p, ip)] = 1;
            later(f, &w, ip, jump_to(p, ip), after, c);
            ip = -1;
            continue;
        case OP_TRY_BEGIN: {
            int t = add_try(f, INSTR_A(in) ? CT_FINALLY : CT_CATCH, c, jump_to(p, ip), d);
            f->label[jump_to(p, ip)] = 1;
            later(f, &w, ip, jump_to(p, ip), d + 1, c);
            c = t;
            break;
        }
        case OP_EFFECT_HANDLE: {
            CHandle *h = NULL;
            for (int k = 0; k < f->n_handles; k++) if (f->handles[k].at == ip) h = &f->handles[k];
            f->entry[h->body] = f->entry[h->arm] = 1;
            f->label[h->over] = 1;
            later(f, &w, -1, h->arm, d + 2, add_try(f, CT_ARM, c, h->arm, d));
            later(f, &w, -1, h->body, d, add_try(f, CT_BODY, c, h->arm, d));
            later(f, &w, -1, h->over, d + 1, c);
            if (d + 2 > f->max_depth) f->max_depth = d + 2;
            ip = -1;
            continue;
        }
        case OP_TRY_END: if (c >= 0) c = f->tries[c].prev; break;
        case OP_RETURN: case OP_THROW: case OP_EFFECT_DONE: case OP_HANDLE_BODY_END: ip = -1; continue;
        case OP_YIELD: if (p->is_generator) f->entry[ip + 1] = 1; break;
        default: break;
        }
        d = after;
        ip++;
    }
    free(w.e);
    f->max_depth += 2;
}

static const char *add_import(const char *name) {
    for (int i = 0; i < G.n_imports; i++) if (strcmp(G.imports[i], name) == 0) return G.imports[i];
    GROW(G.imports, G.n_imports, G.cap_imports);
    return G.imports[G.n_imports++] = xs_strdup(name);
}

/* a function and those inside it; what it stores where */
static void add_fn(XSProto *p, CFn *up, int mod) {
    CFn *f = xs_calloc(1, sizeof *f);
    f->p = p; f->up = up; f->mod = mod;
    GROW(G.fns, G.n_fns, G.cap_fns);
    f->id = G.n_fns;
    G.fns[G.n_fns++] = f;
    read_fn(f);
    XSChunk *ch = &p->chunk;
    for (int ip = 0; ip < ch->len; ip++) {
        Instruction in = ch->code[ip], prev = ip ? ch->code[ip - 1] : 0;
        Opcode op = INSTR_OPCODE(in);
        if (op == OP_IMPORT) {
            const char *m = add_import(const_str(p, in));
            if (strcmp(m, "async") == 0) G.need_task = 1;
            /* it's a global too, for functions declared above the import */
            if (c_module_def(m)) { CGlobal *g = global_of(mod, m); if (!g->module) { g->stores++; g->module = m; g->fn = NULL; } }
        }
        if (op == OP_STORE_LOCAL && ip && INSTR_OPCODE(prev) == OP_IMPORT)
            f->mods[INSTR_Bx(in)] = add_import(const_str(p, prev));
        if (op == OP_LOAD_GLOBAL) {
            CGlobal *g = global_of(mod, const_str(p, in));
            int b = builtin_index(g->name);
            if (b >= 0 && strstr(c_builtins()[b].parts, "task")) G.need_task = 1;
        }
        if (op == OP_STORE_GLOBAL) {
            CGlobal *g = global_of(mod, const_str(p, in));
            g->stores++;
            g->fn = NULL; g->module = NULL;
            if (g->stores == 1 && ip && !up) {
                if (INSTR_OPCODE(prev) == OP_MAKE_CLOSURE)
                    g->fn = p->inner[VAL_INT(ch->consts[INSTR_Bx(prev)])];
                else if (INSTR_OPCODE(prev) == OP_IMPORT) g->module = add_import(const_str(p, prev));
            }
        }
        if (op == OP_PUSH_CONST && VAL_TAG(ch->consts[INSTR_Bx(in)]) == XS_REGEX) G.need_re = 1;
    }
    for (int i = 0; i < p->n_inner; i++) add_fn(p->inner[i], f, mod);
}
static CFn *fn_of(XSProto *p) {
    for (int i = 0; i < G.n_fns; i++) if (G.fns[i]->p == p) return G.fns[i];
    return NULL;
}

/* ---- files brought in with use, and installed packages ---- */

static Node *parse_source(const char *path, char *src) {
    DiagContext *d = diag_context_new();
    char *own = xs_strdup(path);
    diag_context_add_source(d, own, src);
    Lexer lex;
    lexer_init(&lex, src, own);
    TokenArray ta = lexer_tokenize(&lex);
    Parser ps;
    parser_init(&ps, &ta, own);
    ps.source = src;
    ps.diag = d;
    Node *prog = parser_parse(&ps);
    token_array_free(&ta);
    comment_list_free(&lex.comments);
    if (!prog || ps.had_error || diag_context_error_count(d) > 0 || lex.n_errors > 0) {
        diag_render_all(d);
        prog = NULL;
    }
    diag_context_free(d);
    return prog;
}
static char *read_file(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0 || S_ISDIR(st.st_mode)) return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    SB s;
    sb_init(&s);
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) sb_addn(&s, buf, n);
    fclose(f);
    sb_addc(&s, '\0');
    return s.data;
}
static int add_module(XSProto *main, Node *ast, const char *path) {
    GROW(G.mods, G.n_mods, G.cap_mods);
    memset(&G.mods[G.n_mods], 0, sizeof *G.mods);
    G.mods[G.n_mods].main = main;
    G.mods[G.n_mods].ast = ast;
    G.mods[G.n_mods].path = xs_strdup(path ? path : "");
    return G.n_mods++;
}
/* The module a file becomes, or -1. Each `use` gets one of its own, as on
   the VM, which runs the file again; an imported package is shared. */
static int load_file(const char *path, int from, int once) {
    for (int i = 1; once && i < G.n_mods; i++) if (G.mods[i].once && strcmp(G.mods[i].path, path) == 0) return i;
    for (int i = from; i > 0; i = G.mods[i].from)
        if (strcmp(G.mods[i].path, path) == 0) { refuse(NULL, 0, "%s using itself", path); return -1; }
    char *src = read_file(path);
    if (!src) return -1;
    Node *prog = parse_source(path, src);
    if (!prog) { G.failed = 1; return -1; }
    int saved = g_compile_for_module;
    g_compile_for_module = 1;
    XSProto *p = compile_program(prog);
    g_compile_for_module = saved;
    int m = add_module(p, prog, path);
    G.mods[m].from = from;
    G.mods[m].once = once;
    add_fn(p, NULL, m);
    return m;
}
/* where `use "path"` in src_file finds its file; as the VM looks for it */
static int load_use(const char *use, const char *src_file, int from) {
    char at[PATH_MAX], try[PATH_MAX + 16];
    const char *slash = src_file ? strrchr(src_file, '/') : NULL;
    if (!slash && src_file) slash = strrchr(src_file, '\\');
    if (use[0] != '/' && slash) snprintf(at, sizeof at, "%.*s/%s", (int)(slash - src_file), src_file, use);
    else snprintf(at, sizeof at, "%s", use);
    int m = load_file(at, from, 0);
    if (m < 0 && !G.failed) { snprintf(try, sizeof try, "%s/mod.xs", at); m = load_file(try, from, 0); }
    if (m < 0 && !G.failed) { snprintf(try, sizeof try, "%s/index.xs", at); m = load_file(try, from, 0); }
    if (m < 0 && !G.failed && !strchr(use, '/')) {
        size_t n = strlen(use);
        if (n > 3 && strcmp(use + n - 3, ".xs") == 0) n -= 3;
        snprintf(try, sizeof try, "%.*s", (int)n, use);
        if (xs_package_path(try, at, sizeof at)) m = load_file(at, from, 0);
    }
    return m;
}

/* ---- writing a function ---- */

/* what's known about an operand while its value is on its way */
typedef struct { XSProto *fn; const char *mod; const char *use; int konst; } Known;

typedef struct {
    SB *s;
    CFn *f;
    Known *k;
    int ip;
} Em;

static void S_(SB *s, CFn *f, int i) { sb_printf(s, f->frame ? "s[%d]" : "s%d", i < 0 ? 0 : i); }
static void L_(SB *s, CFn *f, int i) {
    if (f->boxed[i]) sb_printf(s, f->frame ? "*b[%d]" : "*b%d", f->frame ? f->box_at[i] : i);
    else sb_printf(s, f->frame ? "l[%d]" : "l%d", i);
}
/* text with %S for an operand, %L for a local and %d, %s as usual */
static void out(Em *e, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    sb_add(e->s, "    ");
    for (const char *c = fmt; *c; c++) {
        if (*c != '%') { sb_addc(e->s, *c); continue; }
        switch (*++c) {
        case 'S': S_(e->s, e->f, va_arg(ap, int)); break;
        case 'L': L_(e->s, e->f, va_arg(ap, int)); break;
        case 'd': sb_printf(e->s, "%d", va_arg(ap, int)); break;
        case 's': sb_add(e->s, va_arg(ap, const char *)); break;
        case 'Q': put_str(e->s, va_arg(ap, const char *)); break;
        case 'K': sb_printf(e->s, "&K%d", key_of(va_arg(ap, const char *))); break;
        case 'G': { const char *g = va_arg(ap, const char *); put_global(e->s, e->f->mod, g); break; }
        default: sb_addc(e->s, *c); break;
        }
    }
    sb_addc(e->s, '\n');
    va_end(ap);
}
static void fn_name(SB *s, CFn *f) {
    sb_printf(s, "f%d_", f->id);
    put_id(s, f->p->name && f->p->name[0] != '<' ? f->p->name : "fn");
}

/* where an error at this point goes */
static void on_error(Em *e, int chain) {
    if (chain < 0) { sb_add(e->s, "goto fail;\n"); return; }
    e->f->tries[chain].used = 1;
    sb_printf(e->s, "goto e%d;\n", chain);
}
static void check(Em *e) {
    sb_add(e->s, "    if (XS_UNLIKELY(xs_err)) ");
    on_error(e, e->f->chain[e->ip]);
}
/* what has to move when a jump arrives deeper or shallower than its target */
static void settle(Em *e, int from, int to_ip) {
    int to = e->f->depth[to_ip];
    for (int i = from; i < to; i++) out(e, "%S = XS_NULL;", i);
    if (from > to && to > 0 && loop_end_depth(e->f, to_ip) == to && to_ip >= 2 &&
        INSTR_OPCODE(e->f->p->chunk.code[to_ip - 1]) == OP_PUSH_NULL)
        out(e, "%S = %S;", to - 1, from - 1);
}
static void go(Em *e, int from, int to_ip) {
    int n = parts_left(e->f, e->ip, to_ip);
    settle(e, from, to_ip);
    if (!n) { out(e, "goto L%d;", to_ip); return; }
    /* out of a handle: the code after it belongs to the function itself */
    e->f->entry[to_ip] = 1;
    int at = e->f->depth[to_ip];
    if (at > from) at = from;
    out(e, "F->kind = XK_JUMP; F->jpc = %d; F->lev = %d; F->jd = %d;", to_ip, n, at);
    if (at > 0) out(e, "return %S;", at - 1); else out(e, "return XS_NULL;");
}
/* n operands from at on, ready to pass */
static const char *args(Em *e, int at, int n) {
    for (int i = 0; i < n; i++) out(e, "t[%d] = %S;", i, at + i);
    return n ? "t" : "NULL";
}
static void leave(Em *e, int v) {
    CFn *f = e->f;
    if (part_of(f, e->ip) >= 0) { out(e, "F->kind = XK_RET; return %S;", v); return; }
    if (f->defers || f->frame) { out(e, "rv = %S; goto done;", v); return; }
    out(e, "xs_depth--; return %S;", v);
}

static int can_be_unset(CFn *f, int uv) {
    for (; f; f = f->up) {
        UVDesc d = f->p->uv_descs[uv];
        if (d.is_local) return f->up ? f->up->unset[d.index] : 0;
        uv = d.index;
    }
    return 1;
}
static const char *upvalue_module(CFn *f, int uv) {
    for (; f; f = f->up) {
        UVDesc d = f->p->uv_descs[uv];
        if (d.is_local) return f->up ? f->up->mods[d.index] : NULL;
        uv = d.index;
    }
    return NULL;
}

static void put_const(Em *e, int at, Value *v) {
    SB *s = e->s;
    char b[64];
    sb_add(s, "    ");
    S_(s, e->f, at);
    sb_add(s, " = ");
    switch (VAL_TAG(v)) {
    case XS_INT:
        if (VAL_INT(v) == INT64_MIN) sb_add(s, "XS_INT(INT64_MIN)");
        else sb_printf(s, VAL_INT(v) > INT32_MAX || VAL_INT(v) < -INT32_MAX ? "XS_INT(%lldLL)" : "XS_INT(%lld)", (long long)VAL_INT(v));
        break;
    case XS_FLOAT:
        if (isnan(v->f)) sb_add(s, "XS_FLOAT(NAN)");
        else if (isinf(v->f)) sb_add(s, v->f > 0 ? "XS_FLOAT(INFINITY)" : "XS_FLOAT(-INFINITY)");
        else {
            snprintf(b, sizeof b, "%.17g", v->f);
            sb_printf(s, strpbrk(b, ".e") ? "XS_FLOAT(%s)" : "XS_FLOAT(%s.0)", b);
        }
        break;
    case XS_STR: sb_add(s, "XS_STR("); put_str(s, v->s); sb_addc(s, ')'); break;
    case XS_DURATION: sb_printf(s, "XS_DUR(%lldLL)", (long long)v->i); break;
    case XS_BIGINT: {
        char *d = bigint_to_str(v->bigint, 10);
        sb_add(s, "XS_BIG("); put_str(s, d); sb_addc(s, ')');
        free(d);
        break;
    }
    case XS_CHAR: case XS_REGEX:
        sb_printf(s, "(xs_val){.tag = %s, .s = (char *)", VAL_TAG(v) == XS_CHAR ? "XT_CHAR" : "XT_RE");
        put_str(s, v->s); sb_addc(s, '}');
        break;
    default: sb_add(s, "XS_NULL"); break;
    }
    sb_add(s, ";\n");
}

static void put_closure(Em *e, int at, int inner) {
    CFn *f = e->f, *q = fn_of(f->p->inner[inner]);
    int n = q->p->n_upvalues;
    SB *s = e->s;
    if (!n) { out(e, "%S = (xs_val){.tag = XT_FN, .c = &C%d};", at, q->id); return; }
    out(e, "{ xs_val **u = xs_alloc(%d * sizeof *u);", n);
    for (int i = 0; i < n; i++) {
        UVDesc d = q->p->uv_descs[i];
        sb_printf(s, "      u[%d] = ", i);
        if (d.is_local) sb_printf(s, f->frame ? "b[%d];\n" : "b%d;\n", f->frame ? f->box_at[d.index] : d.index);
        else sb_printf(s, "c->up[%d];\n", d.index);
    }
    out(e, "  %S = xs_mkfn(&P%d, u); }", at, q->id);
}

static int is_used(const char *module, const char *name) {
    size_t n = strlen(module);
    for (int i = 0; i < G.n_used; i++)
        if (strncmp(G.used[i], module, n) == 0 && G.used[i][n] == '.' && strcmp(G.used[i] + n + 1, name) == 0) return 1;
    return 0;
}
static void add_used(const char *module, const char *name) {
    if (is_used(module, name)) return;
    GROW(G.used, G.n_used, G.cap_used);
    char *u = xs_malloc(strlen(module) + strlen(name) + 2);
    sprintf(u, "%s.%s", module, name);
    G.used[G.n_used++] = u;
}
/* the program asks module for a name: one that's there but not here is
   refused now rather than missed later */
static void uses_member(Em *e, const char *module, const char *name) {
    const CModuleDef *m = c_module_def(module);
    if (!m) return;
    for (int i = 0; m->names[i]; i++)
        if (strcmp(m->names[i] + (m->names[i][0] == '='), name) == 0) { add_used(module, name); return; }
    Value *real = stdlib_load_module(NULL, module);
    if (real && (VAL_TAG(real) == XS_MODULE || VAL_TAG(real) == XS_MAP) && map_get(real->map, name))
        refuse(e->f->p, e->ip, "%s.%s", module, name);
    if (real) value_decref(real);
}

static const char *handler_names(Em *e, CHandle *h, int id) {
    /* the arms are right where the handler's entry points: CATCH, then for
       each one DUP, its name, EQ and a jump to the next */
    static char b[32];
    XSProto *p = e->f->p;
    Instruction *c = p->chunk.code;
    sb_printf(e->s, "    static const char *const h%d[] = { ", id);
    int ip = h->arm + 1;
    while (ip + 3 < p->chunk.len && INSTR_OPCODE(c[ip]) == OP_DUP && INSTR_OPCODE(c[ip + 1]) == OP_PUSH_CONST &&
           INSTR_OPCODE(c[ip + 2]) == OP_EQ) {
        put_str(e->s, const_str(p, c[ip + 1]));
        sb_add(e->s, ", ");
        ip = jump_to(p, ip + 3);
    }
    sb_add(e->s, "NULL };\n");
    snprintf(b, sizeof b, "h%d", id);
    return b;
}

/* whether an arm can come to a second resume after this one */
static int resumes_again(CFn *f, int from) {
    XSChunk *ch = &f->p->chunk;
    int part = part_of(f, from), n = 0, found = 0;
    char *seen = xs_calloc((size_t)ch->len + 1, 1);
    int *todo = xs_malloc((size_t)(ch->len * 2 + 4) * sizeof(int));
    todo[n++] = from + 1;
    while (n && !found) {
        int ip = todo[--n];
        if (ip < 0 || ip >= ch->len || seen[ip] || parts_left(f, from, ip)) continue;
        seen[ip] = 1;
        Opcode op = INSTR_OPCODE(ch->code[ip]);
        if (op == OP_EFFECT_RESUME && part_of(f, ip) == part) found = 1;
        if (op == OP_RETURN || op == OP_THROW || op == OP_EFFECT_DONE) continue;
        if (op == OP_JUMP || op == OP_JUMP_IF_FALSE || op == OP_JUMP_IF_TRUE || op == OP_ITER_GET ||
            op == OP_TRY_BEGIN || op == OP_EFFECT_HANDLE) todo[n++] = jump_to(f->p, ip);
        if (op != OP_JUMP) todo[n++] = ip + 1;
    }
    free(seen); free(todo);
    return found;
}

static void put_call(Em *e, int at, int n, int tail) {
    CFn *f = e->f;
    XSProto *q = e->k[at].fn;
    CFn *g = q ? fn_of(q) : NULL;
    if (e->k[at].use) {
        const char *u = e->k[at].use;
        if (!strchr(u, '/') && !strstr(u, ".xs") && stdlib_has_module(u)) {
            /* a bare name is a standard module first */
            if (!c_module_def(u)) { refuse(f->p, e->ip, "the %s module", u); return; }
            add_import(u);
            add_used(u, "*");
            if (strcmp(u, "async") == 0) G.need_task = 1;
            out(e, "%S = xs_mod_%s();", at, u);
            return;
        }
        int m = load_use(e->k[at].use, f->p->source_file ? f->p->source_file : G.file, f->mod);
        if (m >= 0) out(e, "%S = U%d();", at, m);
        else out(e, "%S = xs_fail(\"ImportError\", \"could not load '%%s'\", %Q);", at, e->k[at].use);
        check(e);
        return;
    }
    int direct = g && !q->is_generator && !q->is_variadic && n == (q->arity < 0 ? -(q->arity + 1) : q->arity);
    tail = tail && f->tails && n < 64;
    if (tail && direct && g == f) {
        args(e, at + 1, n);
        for (int i = 0; i < n; i++) out(e, "u[%d] = t[%d];", i, i);
        out(e, "a = u; given = %d; goto again;", n);
        return;
    }
    const char *a = args(e, at + 1, n);
    if (tail) { out(e, "xs_depth--; return xs_tail(%S, %s, %d);", at, n ? a : "t", n); return; }
    if (direct) {
        sb_add(e->s, "    ");
        S_(e->s, f, at);
        /* it holds this function or, above its declaration, nothing yet */
        sb_add(e->s, " = XS_LIKELY(");
        S_(e->s, f, at);
        sb_add(e->s, ".tag == XT_FN) ? ");
        fn_name(e->s, g);
        sb_addc(e->s, '(');
        S_(e->s, f, at);
        sb_printf(e->s, ".c, %s, %d) : xs_call(", a, n);
        S_(e->s, f, at);
        sb_printf(e->s, ", %s, %d);\n", a, n);
        if (g->tails) out(e, "if (xs_tcn) %S = xs_tail_run();", at);
    } else out(e, "%S = xs_call(%S, %s, %d);", at, at, a, n);
    check(e);
}

static const char *binary(Opcode op) {
    switch (op) {
    case OP_ADD: return "xs_add"; case OP_SUB: return "xs_sub"; case OP_MUL: return "xs_mul";
    case OP_DIV: return "xs_div"; case OP_MOD: return "xs_mod"; case OP_POW: return "xs_pow";
    case OP_LT: return "xs_lt"; case OP_GT: return "xs_gt"; case OP_LTE: return "xs_le"; case OP_GTE: return "xs_ge";
    case OP_CONCAT: return "xs_concat"; case OP_FLOOR_DIV: return "xs_fdiv"; case OP_INDEX_GET: return "xs_index";
    case OP_SEND: return "xs_send";
    default: return NULL;
    }
}

static void put_op(Em *e, int nursery) {
    CFn *f = e->f;
    XSProto *p = f->p;
    XSChunk *ch = &p->chunk;
    int ip = e->ip, d = f->depth[ip], a, n, x, y;
    Instruction in = ch->code[ip];
    Opcode op = INSTR_OPCODE(in);
    Known *k = e->k, top = {0};
    const char *name;
    int bx = (int)INSTR_Bx(in);
    a = (int)INSTR_A(in);
    n = (int)INSTR_C(in);
    op_effect(in, &x, &y);
    int after = (d > x ? d - x : 0) + y;
    for (int i = d; i < x; i++) out(e, "%S = XS_NULL;", i);   /* operands that never came */
    if (d < x) d = x;
    /* a module that goes anywhere but `module.name` could be asked for
       anything: "*" stands for that */
    for (int i = d - x; i < d; i++)
        if (k[i].mod && op != OP_LOAD_FIELD && op != OP_POP && !(op == OP_METHOD_CALL && i == d - a - 1) &&
            !((op == OP_STORE_LOCAL || op == OP_STORE_GLOBAL) && ip && INSTR_OPCODE(ch->code[ip - 1]) == OP_IMPORT))
            add_used(k[i].mod, "*");

    if (binary(op)) {
        out(e, "%S = %s(%S, %S);", d - 2, binary(op), d - 2, d - 1);
        check(e);
    } else switch (op) {
    case OP_NOP: case OP_CATCH: break;
    case OP_PUSH_CONST: put_const(e, d, ch->consts[bx]); top.konst = bx + 1; break;
    case OP_PUSH_NULL:  out(e, "%S = XS_NULL;", d); break;
    case OP_PUSH_TRUE:  out(e, "%S = XS_BOOL(1);", d); break;
    case OP_PUSH_FALSE: out(e, "%S = XS_BOOL(0);", d); break;
    case OP_POP: break;
    case OP_DUP: out(e, "%S = %S;", d, d - 1); top = k[d - 1]; break;
    case OP_SWAP: out(e, "{ xs_val v = %S; %S = %S; %S = v; }", d - 1, d - 1, d - 2, d - 2); k[d - 2] = top; break;
    case OP_LOAD_LOCAL:
        if (f->unset[bx]) {
            out(e, "if (XS_UNLIKELY((%L).tag >= XT_UNSET)) {", bx);
            out(e, "xs_unset(%L);", bx);
            sb_add(e->s, "    ");
            on_error(e, f->chain[ip]);
            out(e, "}");
        }
        out(e, "%S = %L;", d, bx);
        top.mod = f->mods[bx];
        break;
    case OP_STORE_LOCAL: out(e, "%L = %S;", bx, d - 1); break;
    case OP_DEL_LOCAL: out(e, "%L = (xs_val){.tag = %s};", bx, a ? "XT_UNSET" : "XT_DEL"); break;
    case OP_LOAD_UPVALUE:
        out(e, "%S = *c->up[%d];", d, bx);
        if (can_be_unset(f, bx)) { out(e, "if (XS_UNLIKELY(%S.tag >= XT_UNSET)) xs_unset(%S);", d, d); check(e); }
        top.mod = upvalue_module(f, bx);
        break;
    case OP_STORE_UPVALUE: out(e, "*c->up[%d] = %S;", bx, d - 1); break;
    case OP_LOAD_GLOBAL: {
        name = const_str(p, in);
        CGlobal *g = global_of(f->mod, name);
        out(e, "%S = %G;", d, name);
        if (g->stores == 1) { top.fn = g->fn; top.mod = g->module; }
        if (strcmp(name, "__load_plugin") == 0) refuse(p, ip, "plugins, which need the xs runtime");
        if (strcmp(name, "__use_file") == 0 && ip + 1 < ch->len && INSTR_OPCODE(ch->code[ip + 1]) == OP_PUSH_CONST)
            top.use = const_str(p, ch->code[ip + 1]);
        break;
    }
    case OP_STORE_GLOBAL:
        name = const_str(p, in);
        if (global_of(f->mod, name)->stores > 1) out(e, "xs_setglobal(&%G, %S);", name, d - 1);
        else out(e, "%G = %S;", name, d - 1);
        break;
    case OP_EQ: case OP_NEQ: out(e, "%S = xs_equal(%S, %S, %d);", d - 2, d - 2, d - 1, op == OP_EQ); check(e); break;
    case OP_EQ_STRICT: out(e, "%S = XS_BOOL(%S.tag == %S.tag && xs_eq(%S, %S));", d - 2, d - 2, d - 1, d - 2, d - 1); break;
    case OP_SPACESHIP: out(e, "%S = XS_INT(xs_cmp(%S, %S));", d - 2, d - 2, d - 1); break;
    case OP_NEG:  out(e, "%S = xs_neg(%S);", d - 1, d - 1); check(e); break;
    case OP_BNOT: out(e, "%S = xs_bnot(%S);", d - 1, d - 1); check(e); break;
    case OP_NOT:  out(e, "%S = XS_BOOL(!xs_truthy(%S));", d - 1, d - 1); break;
    case OP_BAND: case OP_BOR: case OP_BXOR: case OP_SHL: case OP_SHR:
        out(e, "%S = xs_bitop('%s', %S, %S);", d - 2,
            op == OP_BAND ? "&" : op == OP_BOR ? "|" : op == OP_BXOR ? "^" : op == OP_SHL ? "<" : ">", d - 2, d - 1);
        check(e);
        break;
    case OP_IN: out(e, "%S = xs_in_op(%S, %S);", d - 2, d - 2, d - 1); check(e); break;
    case OP_IS: out(e, "%S = XS_BOOL(%S.tag == XT_STR && xs_is(%S, %S.s));", d - 2, d - 1, d - 2, d - 1); break;
    case OP_IN_RANGE: out(e, "%S = XS_BOOL(xs_in_range(%S, %S, %S, %d));", d - 3, d - 3, d - 2, d - 1, a); break;
    case OP_MAKE_RANGE: out(e, "%S = xs_mkrange(%S, %S, %d);", d - 2, d - 2, d - 1, a); break;
    case OP_MAKE_ARRAY: case OP_MAKE_TUPLE:
        name = args(e, d - n, n);
        if (n) out(e, "%S = xs_arr_of(%s, %s, %d);", d - n, op == OP_MAKE_ARRAY ? "XT_ARR" : "XT_TUP", name, n);
        else if (op == OP_MAKE_ARRAY) out(e, "%S = xs_arr_new(0);", d);
        else out(e, "%S = xs_arr_of(XT_TUP, NULL, 0);", d);
        break;
    case OP_MAKE_MAP:
        name = args(e, d - 2 * n, 2 * n);
        if (n) out(e, "%S = xs_mkmap(%s, %d);", d - 2 * n, name, n);
        else out(e, "%S = xs_map_new();", d);
        if (INSTR_A(in)) out(e, "%S.tag = XT_MOD;", d - 2 * n);
        break;
    case OP_INDEX_SET: out(e, "xs_setindex(%S, %S, %S);", d - 3, d - 2, d - 1); check(e); break;
    case OP_LOAD_FIELD:
        name = const_str(p, in);
        if (k[d - 1].mod) uses_member(e, k[d - 1].mod, name);
        out(e, "%S = xs_field(%S, %K);", d - 1, d - 1, name);
        break;
    case OP_STORE_FIELD: out(e, "xs_setfield(%S, %K, %S);", d - 2, const_str(p, in), d - 1); check(e); break;
    case OP_MAP_MERGE: out(e, "xs_merge(%S, %S);", d - 2, d - 1); break;
    case OP_JUMP: go(e, d, jump_to(p, ip)); return;
    case OP_JUMP_IF_FALSE: case OP_JUMP_IF_TRUE:
        out(e, "if (%sxs_truthy(%S)) {", op == OP_JUMP_IF_FALSE ? "!" : "", d - 1);
        go(e, d - 1, jump_to(p, ip));
        out(e, "}");
        break;
    case OP_ITER_LEN: out(e, "%S = xs_iter_len(%S);", d - 1, d - 1); check(e); break;
    case OP_ITER_GET:
        out(e, "if (!xs_iter_get(%S, %S, %d, &%S)) {", d - 2, d - 1, a, d - 2);
        check(e);
        go(e, d - 2, jump_to(p, ip));
        out(e, "}");
        break;
    case OP_METHOD_CALL:
        name = const_str(p, in);
        if (k[d - a - 1].mod) uses_member(e, k[d - a - 1].mod, name);
        { const char *t = args(e, d - a, a); out(e, "%S = xs_mcall(%S, %K, %s, %d);", d - a - 1, d - a - 1, name, t, a); }
        check(e);
        break;
    case OP_MAKE_CLOSURE: put_closure(e, d, (int)VAL_INT(ch->consts[bx])); break;
    case OP_CALL: case OP_TAIL_CALL:
        /* a method called by name with named arguments: __xs_method_kw */
        if (n == 4 && k[d - 3].konst && k[d - 4].mod) {
            Value *m = ch->consts[k[d - 3].konst - 1];
            if (VAL_TAG(m) == XS_STR) uses_member(e, k[d - 4].mod, m->s);
        }
        put_call(e, d - n - 1, n, op == OP_TAIL_CALL);
        if (op == OP_TAIL_CALL && f->tails && n < 64) return;
        break;
    case OP_CALL_KW:
        args(e, d - a - 2 * n, a + 2 * n);
        out(e, "%S = xs_call_kw(%S, t, %d, t + %d, %d);", d - a - 2 * n - 1, d - a - 2 * n - 1, a, a, n);
        check(e);
        break;
    case OP_RETURN: leave(e, d - 1); return;
    case OP_THROW: out(e, "xs_throw(%S);", d - 1); sb_add(e->s, "    "); on_error(e, f->chain[ip]); return;
    case OP_TRY_BEGIN: case OP_TRY_END: break;
    case OP_ARG_GIVEN: out(e, "%S = XS_BOOL(XS_GIVEN(%d));", d, a); break;
    case OP_CLOSE_UPVALUES:
        for (int i = bx; i < p->nlocals; i++)
            if (f->boxed[i]) out(e, f->frame ? "b[%d] = xs_box(*b[%d]);" : "b%d = xs_box(*b%d);",
                                 f->frame ? f->box_at[i] : i, f->frame ? f->box_at[i] : i);
        break;
    case OP_DEFER_PUSH:
        out(e, f->frame ? "xs_push(F->d, %S);" : "xs_push(&df, %S);", d - 1);
        go(e, d - 1, jump_to(p, ip));
        return;

    case OP_MAKE_CLASS:
        name = args(e, d - 2 * a, 2 * a);
        out(e, "%S = xs_mkclass(%Q, %s, %d);", d - 2 * a, const_str(p, in), name, a);
        break;
    case OP_MAKE_INST: out(e, "%S = xs_mkinst(%S, %Q);", d - 1, d - 1, const_str(p, in)); break;
    case OP_IMPL_METHOD: out(e, "xs_impl(%S, %S, %S);", d - 3, d - 2, d - 1); break;
    case OP_TRAIT_APPLY: out(e, "xs_trait_apply(%S, %S);", d - 2, d - 1); break;
    case OP_INHERIT: out(e, "%S = xs_inherit(%S, %S);", d - 2, d - 2, d - 1); break;

    case OP_IMPORT: {
        name = const_str(p, in);
        char path[PATH_MAX];
        if (c_module_def(name)) { out(e, "%S = xs_mod_%s();", d, name); out(e, "%G = %S;", name, d); }
        else if (xs_package_path(name, path, sizeof path)) {
            int m = load_file(path, f->mod, 1);
            if (m >= 0) { out(e, "%S = U%d();", d, m); check(e); }
        } else if (stdlib_has_module(name)) refuse(p, ip, "the %s module", name);
        else {
            const char *close = stdlib_closest_module(name);
            global_of(f->mod, name);
            if (close) out(e, "%S = xs_import(%G, %Q, %Q);", d, name, name, close);
            else out(e, "%S = xs_import(%G, %Q, NULL);", d, name, name);
            check(e);
        }
        top.mod = c_module_def(name) ? name : NULL;
        break;
    }
    case OP_IMPORT_ITEM:
        name = const_str(p, in);
        for (int i = ip; i >= 0 && i > ip - 400; i--)
            if (INSTR_OPCODE(ch->code[i]) == OP_IMPORT) { uses_member(e, const_str(p, ch->code[i]), name); break; }
        out(e, "%S = xs_import_item(%S, %Q);", d - 1, d - 1, name);
        check(e);
        break;

    case OP_SPAWN: out(e, "%S = xs_spawn(%S);", d - 1, d - 1); check(e); break;
    case OP_AWAIT: out(e, "%S = xs_await(%S);", d - 1, d - 1); check(e); break;
    case OP_NURSERY_BEGIN: out(e, f->frame ? "l[%d] = XS_INT(xs_nursery_begin());" : "nu%d = xs_nursery_begin();", (f->frame ? p->nlocals : 0) + nursery); break;
    case OP_NURSERY_END: out(e, f->frame ? "xs_nursery_end((int)l[%d].i);" : "xs_nursery_end(nu%d);", (f->frame ? p->nlocals : 0) + nursery - 1); check(e); break;

    case OP_YIELD:
        if (!p->is_generator) {
            /* outside a generator it ends the function with a value that
               looks like a generator's next() */
            out(e, "%S = xs_mkmap((xs_val[]){XS_STR(\"done\"), XS_BOOL(0), XS_STR(\"value\"), %S}, 2);", d - 1, d - 1);
            leave(e, d - 1);
            return;
        }
        if (part_of(f, ip) >= 0) refuse(p, ip, "a yield inside a handle");
        out(e, "F->pc = %d; F->kind = XK_YIELD; return %S;", ip + 1, d - 1);
        f->entry[ip + 1] = 1;
        return;

    case OP_EFFECT_CALL:
        name = args(e, d - a, a);
        out(e, "%S = xs_perform(%Q, %s, %d);", d - a, const_str(p, in), name, a);
        check(e);
        break;
    case OP_EFFECT_RESUME: {
        int part = part_of(f, ip), q = ip + 1;
        if (part < 0 || !(part & 1)) { refuse(p, ip, "a resume outside the arm it's for"); return; }
        if (resumes_again(f, ip)) { refuse(p, ip, "an effect arm that can resume more than once"); return; }
        while (INSTR_OPCODE(ch->code[q]) == OP_CLOSE_UPVALUES || INSTR_OPCODE(ch->code[q]) == OP_NOP) q++;
        if (INSTR_OPCODE(ch->code[q]) == OP_EFFECT_DONE) { out(e, "F->kind = XK_TAIL; return %S;", d - 1); return; }
        out(e, "%S = xs_resume(F, %S);", d - 1, d - 1);
        out(e, "if (F->kind == XK_GONE) return XS_NULL;");
        check(e);
        break;
    }
    case OP_EFFECT_DONE: case OP_HANDLE_BODY_END: out(e, "F->kind = XK_DONE; return %S;", d - 1); return;
    case OP_EFFECT_HANDLE: {
        CHandle *h = NULL;
        int id = 0, boxes = 0;
        for (int i = 0; i < f->n_handles; i++) if (f->handles[i].at == ip) { h = &f->handles[i]; id = i; }
        out(e, "{");
        name = handler_names(e, h, id);
        sb_printf(e->s, "    static const int hb%d[] = { ", id);
        for (int i = h->lo; i < h->hi; i++) if (f->boxed[i]) { sb_printf(e->s, "%d, ", f->box_at[i]); boxes++; }
        sb_add(e->s, "-1 };\n");
        if (boxes > 63) refuse(p, ip, "an effect arm this big");
        sb_add(e->s, "    ");
        S_(e->s, f, d);
        sb_add(e->s, " = xs_handle(F, ");
        fn_name(e->s, f);
        sb_printf(e->s, "_run, %s, %d, %d, %d, %d, %d, %d, hb%d);\n", name, h->body, h->arm, d, f->max_depth, h->lo, h->hi, id);
        out(e, "}");
        sb_add(e->s, "    if (F->kind == XK_THROW) ");
        on_error(e, f->chain[ip]);
        out(e, "if (F->kind == XK_RET) {");
        leave(e, d);
        out(e, "}");
        out(e, "if (F->kind == XK_JUMP) { if (--F->lev > 0) return %S; if (F->jd > 0) s[F->jd - 1] = %S; pc = F->jpc; goto again; }", d, d);
        out(e, "goto L%d;", h->over);
        f->label[h->over] = 1;
        return;
    }
    case OP_SPREAD: refuse(p, ip, "a spread here"); break;
    default: refuse(p, ip, "this (opcode %s)", bytecode_op_name(op)); break;
    }

    if (y && after > 0) k[after - 1] = top;
    if (ip + 1 < ch->len) settle(e, after, ip + 1);
}

static void put_fn(SB *s, CFn *f) {
    XSProto *p = f->p;
    XSChunk *ch = &p->chunk;
    int arity = p->arity < 0 ? -(p->arity + 1) : p->arity, np = arity + (p->is_variadic ? 1 : 0);
    int targs = 0, nur = 0, max_nur = 0;
    Em e = { s, f, xs_calloc((size_t)f->max_depth + 520, sizeof(Known)), 0 };
    SB body;
    sb_init(&body);
    e.s = &body;

    for (int ip = 0; ip < ch->len; ip++) {
        if (f->depth[ip] < 0) continue;
        Opcode op = INSTR_OPCODE(ch->code[ip]);
        int x, y;
        op_effect(ch->code[ip], &x, &y);
        if (x > targs) targs = x;
        if (f->label[ip] || f->entry[ip]) memset(e.k, 0, (size_t)(f->max_depth + 520) * sizeof(Known));
        sb_printf(&body, "\x01%d\n", ip);          /* a label goes here if anything needs one */
        e.ip = ip;
        put_op(&e, nur);
        if (op == OP_NURSERY_BEGIN && ++nur > max_nur) max_nur = nur;
        if (op == OP_NURSERY_END && nur) nur--;
        if (G.failed) { free(body.data); free(e.k); return; }
    }

    sb_addc(s, '\n');
    if (f->frame) {
        sb_add(s, "static xs_val "); fn_name(s, f);
        sb_add(s, "_run(xs_frame *F) {\n    xs_val *l = F->l, *s = F->s, rv = XS_NULL, t[");
        sb_printf(s, "%d];\n", targs + 1);
        sb_add(s, "    xs_val **b = F->b, *a = F->a;\n    xs_clo *c = F->c;\n    uint64_t given = F->given;\n    int pc = F->pc;\n"
                  "    (void)l; (void)s; (void)t; (void)b; (void)a; (void)c; (void)given;\nagain:\n    switch (pc) {\n    case 0: break;\n");
        for (int i = 0; i < ch->len; i++) if (f->entry[i] && f->depth[i] >= 0) { sb_printf(s, "    case %d: goto L%d;\n", i, i); f->label[i] = 1; }
        sb_add(s, "    default: return XS_NULL;\n    }\n");
        for (int i = 0; i < p->nlocals; i++) {
            if (f->boxed[i]) sb_printf(s, "    b[%d] = xs_box(%s", f->box_at[i], i < np ? "" : "XS_NULL);\n");
            else if (i < np) sb_printf(s, "    l[%d] = ", i);
            if (i < np) sb_printf(s, f->boxed[i] ? "a[%d]);\n" : "a[%d];\n", i);
        }
    } else {
        sb_add(s, "static xs_val "); fn_name(s, f);
        sb_add(s, "(xs_clo *c, xs_val *a, uint64_t given) {\n    xs_val rv = XS_NULL");
        for (int i = 0; i < p->nlocals; i++) if (!f->boxed[i]) sb_printf(s, ", l%d", i);
        for (int i = 0; i < f->max_depth; i++) sb_printf(s, ", s%d", i);
        sb_printf(s, ", t[%d];\n", targs + 1);
        for (int i = 0; i < p->nlocals; i++) if (f->boxed[i]) sb_printf(s, "    xs_val *b%d;\n", i);
        for (int i = 0; i < max_nur; i++) sb_printf(s, "    int nu%d = 0;\n", i);
        if (f->defers) sb_add(s, "    xs_arr df = {0};\n");
        if (f->tails) sb_printf(s, "    xs_val u[%d];\n", np + 1);
        sb_add(s, "    (void)c; (void)a; (void)given; (void)t;\n    XS_ENTER(");
        put_str(s, p->name ? p->name : "fn");
        sb_add(s, ");\n");
        if (f->tails) sb_add(s, "again: XS_UNUSED;\n");
        for (int i = 0; i < p->nlocals; i++) {
            sb_printf(s, f->boxed[i] ? "    b%d = xs_box(" : "    l%d = ", i);
            if (i < np) sb_printf(s, "a[%d]", i); else sb_add(s, "XS_NULL");
            sb_add(s, f->boxed[i] ? ");\n" : ";\n");
        }
    }
    for (int i = 0, n = body.len; i < n;) {
        if (body.data[i] != '\x01') {
            int j = i;
            while (j < n && body.data[j] != '\n') j++;
            sb_addn(s, body.data + i, j + 1 - i);
            i = j + 1;
            continue;
        }
        int ip = atoi(body.data + i + 1);
        while (body.data[i] != '\n') i++;
        i++;
        if (f->label[ip]) sb_printf(s, "L%d:;\n", ip);
    }
    e.s = s;
    /* a handler's catch may itself be inside of more */
    for (int i = f->n_tries - 1; i >= 0; i--) {
        CTry *t = &f->tries[i];
        if (!t->used) continue;
        sb_printf(s, "e%d:\n", i);
        if (t->kind == CT_BODY || t->kind == CT_ARM) { out(&e, "F->kind = XK_THROW; return XS_NULL;"); continue; }
        if (t->kind == CT_CATCH) { sb_add(s, "    if (xs_err == 2) "); on_error(&e, t->prev); }
        out(&e, "%S = xs_catch(); goto L%d;", t->depth, t->target);
    }
    if (f->frame) {
        sb_add(s, "fail: XS_UNUSED;\ndone: XS_UNUSED;\n    xs_defers(F->d);\n    F->kind = xs_err ? XK_THROW : XK_RET;\n    return xs_err ? XS_NULL : rv;\n}\n");
        sb_add(s, "static xs_val "); fn_name(s, f);
        sb_add(s, "(xs_clo *c, xs_val *a, uint64_t given) {\n");
        if (p->is_generator) {
            sb_printf(s, "    return xs_gen_new(&P%d, ", f->id);
            fn_name(s, f);
            sb_printf(s, "_run, %d, %d, %d, c, a, given);\n}\n", p->nlocals + max_nur + 1, f->max_depth + 1, f->n_boxes + 1);
        } else {
            sb_printf(s, "    xs_val l[%d] = {{0}}, s[%d] = {{0}}, r;\n    xs_val *b[%d] = {0};\n    xs_arr d = {0};\n",
                      p->nlocals + max_nur + 1, f->max_depth + 1, f->n_boxes + 1);
            sb_add(s, "    xs_frame F = {.l = l, .s = s, .b = b, .c = c, .a = a, .given = given, .d = &d};\n    XS_ENTER(");
            put_str(s, p->name ? p->name : "fn");
            sb_add(s, ");\n    r = "); fn_name(s, f);
            sb_add(s, "_run(&F);\n    xs_depth--;\n    return r;\n}\n");
        }
    } else {
        sb_add(s, "fail: XS_UNUSED;\n");
        if (f->defers) sb_add(s, "done: XS_UNUSED;\n    xs_defers(&df);\n    if (xs_err) rv = XS_NULL;\n");
        sb_add(s, "    xs_depth--;\n    return rv;\n}\n");
    }
    free(body.data);
    free(e.k);
}

static void put_proto(SB *s, CFn *f) {
    XSProto *p = f->p;
    int arity = p->arity < 0 ? -(p->arity + 1) : p->arity, min = arity;
    for (int i = 0; i < p->chunk.len; i++)
        if (INSTR_OPCODE(p->chunk.code[i]) == OP_ARG_GIVEN && (int)INSTR_A(p->chunk.code[i]) < min)
            min = (int)INSTR_A(p->chunk.code[i]);
    sb_printf(s, "static const char *const N%d[] = { ", f->id);
    for (int i = 0; i < p->n_params; i++) { put_str(s, p->param_names[i]); sb_add(s, ", "); }
    sb_printf(s, "NULL };\nstatic const xs_proto P%d = { ", f->id);
    put_str(s, p->name ? p->name : "<fn>");
    sb_add(s, ", "); fn_name(s, f);
    int self = p->n_params > 0 ? p->takes_self : p->is_actor_method;
    sb_printf(s, ", %d, %d, %d, %d, %d, %d, N%d };\n", arity, p->n_params, p->is_variadic, self, p->is_pure, min, f->id);
    sb_printf(s, "static XS_UNUSED xs_clo C%d = { &P%d, NULL };\n", f->id, f->id);
}

/* ---- bind ----
   `bind x = e` works e out again whenever a variable in it is assigned.
   x becomes a variable, and each assignment to something e mentions is
   followed by one to x. */
typedef struct { const char *name; Node *expr; int line; } Bind;
typedef struct { Bind *b; int n, cap; const char *clash; } Binds;
typedef struct { const char *name; int found; } Mention;

static void bind_find(Node **slot, void *ud) {
    Binds *b = ud;
    Node *n = *slot;
    if (!n) return;
    if (VAL_TAG(n) == NODE_BIND && n->bind_decl.name) {
        for (int i = 0; i < b->n; i++) if (strcmp(b->b[i].name, n->bind_decl.name) == 0) b->clash = n->bind_decl.name;
        GROW(b->b, b->n, b->cap);
        b->b[b->n++] = (Bind){ n->bind_decl.name, c_clone_node(n->bind_decl.expr), n->span.line };
    }
    wv_children(n, bind_find, ud);
}
static void mentions(Node **slot, void *ud) {
    Mention *m = ud;
    Node *n = *slot;
    if (!n) return;
    if (VAL_TAG(n) == NODE_IDENT && n->ident.name && strcmp(n->ident.name, m->name) == 0) m->found = 1;
    wv_children(n, mentions, ud);
}
static Node *bind_set(const char *name, Node *value, Span sp) {
    Node *as = node_new(NODE_ASSIGN, sp), *id = node_new(NODE_IDENT, sp), *es = node_new(NODE_EXPR_STMT, sp);
    id->ident.name = xs_strdup(name);
    as->assign.target = id;
    as->assign.value = value;
    strcpy(as->assign.op, "=");
    es->expr_stmt.expr = as;
    es->expr_stmt.has_semicolon = 1;
    return es;
}
/* the binds that follow an assignment to name, and those that follow them */
static void bind_after(Binds *b, const char *name, int line, NodeList *out, int depth) {
    for (int i = 0; i < b->n && depth < 32; i++) {
        Mention m = { name, 0 };
        Node *e = b->b[i].expr;
        if (line && line < b->b[i].line) continue;
        mentions(&e, &m);
        if (!m.found || strcmp(b->b[i].name, name) == 0) continue;
        nodelist_push(out, bind_set(b->b[i].name, c_clone_node(e), span_zero()));
        bind_after(b, b->b[i].name, 0, out, depth + 1);
    }
}
typedef struct { Binds *b; int in_fn; } BindWalk;
static void bind_use(Node **slot, void *ud) {
    BindWalk *w = ud;
    Node *n = *slot;
    if (!n) return;
    int fn = VAL_TAG(n) == NODE_FN_DECL || VAL_TAG(n) == NODE_LAMBDA;
    w->in_fn += fn;
    wv_children(n, bind_use, ud);
    w->in_fn -= fn;
    if (VAL_TAG(n) == NODE_BIND) {
        Node *v = node_new(NODE_VAR, n->span);
        v->let.name = xs_strdup(n->bind_decl.name);
        v->let.value = n->bind_decl.expr;
        v->let.mutable = 1;
        *slot = v;
    } else if (VAL_TAG(n) == NODE_ASSIGN) {
        Node *t = n->assign.target;
        while (t && (VAL_TAG(t) == NODE_INDEX || VAL_TAG(t) == NODE_FIELD)) t = VAL_TAG(t) == NODE_INDEX ? t->index.obj : t->field.obj;
        if (!t || VAL_TAG(t) != NODE_IDENT) return;
        NodeList after = nodelist_new();
        bind_after(w->b, t->ident.name, w->in_fn ? 0 : n->span.line, &after, 0);
        if (!after.len) return;
        /* { let v = (the assignment); the binds; v } */
        static int seq;
        char tmp[32];
        snprintf(tmp, sizeof tmp, "__assigned%d", seq++);
        Node *blk = node_new(NODE_BLOCK, n->span), *let = node_new(NODE_LET, n->span), *id = node_new(NODE_IDENT, n->span);
        let->let.name = xs_strdup(tmp);
        let->let.value = n;
        id->ident.name = xs_strdup(tmp);
        blk->block.stmts = nodelist_new();
        blk->block.has_decls = -1;
        nodelist_push(&blk->block.stmts, let);
        for (int i = 0; i < after.len; i++) nodelist_push(&blk->block.stmts, after.items[i]);
        blk->block.expr = id;
        *slot = blk;
    }
}
static void lower_binds(Node *program) {
    Binds b = {0};
    BindWalk w = { &b, 0 };
    wv_children(program, bind_find, &b);
    if (b.n) wv_children(program, bind_use, &w);
    if (b.clash && !G.failed) {
        fprintf(stderr, "error: --emit c can't take two binds of the name '%s' (%s); run the program with xs\n",
                b.clash, G.file ? G.file : "?");
        G.failed = 1;
    }
    free(b.b);
}

/* ---- the methods written in xs ---- */

/* Types each of them is for: s strings, a arrays and tuples, n numbers.
   The rest of methods.c's are done by the runtime itself. */
static const struct { const char *name, *kinds; } g_xs_methods[] = {
    { "title", "s" }, { "capitalize", "s" }, { "swap_case", "s" }, { "upper", "s" }, { "to_upper", "s" },
    { "lower", "s" }, { "to_lower", "s" }, { "trim", "s" }, { "trim_start", "s" }, { "ltrim", "s" },
    { "trim_left", "s" }, { "trim_end", "s" }, { "rtrim", "s" }, { "trim_right", "s" }, { "parse_int", "s" },
    { "parse", "s" }, { "parse_float", "s" }, { "to_int", "s" }, { "as_int", "s" }, { "to_float", "s" },
    { "as_float", "s" }, { "substr", "s" }, { "substring", "s" }, { "lines", "s" }, { "center", "s" },
    { "pad_left", "s" }, { "lpad", "s" }, { "pad_start", "s" }, { "pad_right", "s" }, { "rpad", "s" },
    { "pad_end", "s" }, { "remove_prefix", "s" }, { "remove_suffix", "s" }, { "is_ascii", "s" }, { "is_digit", "s" },
    { "is_numeric", "s" }, { "is_alpha", "s" }, { "is_alnum", "s" }, { "is_space", "s" }, { "is_whitespace", "s" },
    { "is_upper", "s" }, { "is_lower", "s" }, { "char_at", "s" }, { "truncate", "s" }, { "split_at", "s" },
    { "format", "s" }, { "from_chars", "s" }, { "reverse", "s" }, { "reversed", "sa" }, { "count", "s" },
    { "is_a", "s" }, { "dedup", "a" }, { "sorted", "a" }, { "sort_by", "a" }, { "chunk", "a" }, { "zip", "a" },
    { "zip_with", "a" }, { "product", "a" }, { "window", "a" }, { "frequencies", "a" }, { "group_by", "a" },
    { "partition", "a" }, { "min_by", "a" }, { "max_by", "a" }, { "drop", "a" }, { "take_while", "a" },
    { "drop_while", "a" }, { "scan", "a" }, { "intersperse", "a" }, { "rotate", "a" }, { "flat_map", "a" },
    { "clamp", "n" }, { "digits", "n" }, { "is_even", "n" }, { "is_odd", "n" }, { "is_nan", "n" }, { "is_inf", "n" },
    { "pow", "n" }, { "sqrt", "n" }, { "sign", "n" }, { "to_hex", "n" }, { "to_oct", "n" }, { "to_bin", "n" },
    { "to_char", "n" }, { "chr", "n" }, { "as_str", "n" }, { NULL, NULL }
};
static const char *xs_method_kinds(const char *name) {
    for (int i = 0; g_xs_methods[i].name; i++) if (strcmp(g_xs_methods[i].name, name) == 0) return g_xs_methods[i].kinds;
    return NULL;
}

/* the C library's floating point, which is the interpreter's */
static const char *const g_c_libm[] = {
    "exp", "expm1", "log", "log2", "log10", "log1p", "sin", "cos", "tan", "asin", "acos",
    "atan", "atan2", "sinh", "cosh", "tanh", "asinh", "acosh", "atanh", "cbrt", "hypot",
    "fmod", "pow", "erf", "erfc", "lgamma", "tgamma", "sqrt", NULL
};

static int names_table(Node *st, int up) {
    return st && VAL_TAG(st) == NODE_LET && st->let.name &&
           strcmp(st->let.name, up ? "__xs_p_UPCASE" : "__xs_p_LOWCASE") == 0;
}
static int imported(const char *name) {
    for (int i = 0; i < G.n_imports; i++) if (strcmp(G.imports[i], name) == 0) return 1;
    return 0;
}

/* module 0: whatever methods.c has that this program may call. A program
   of nothing but their names goes through lower_methods, which puts the
   functions it needs in front. */
static void load_xs_methods(int tables[2]) {
    Node *prog = node_new(NODE_PROGRAM, span_zero());
    prog->program.stmts = nodelist_new();
    NodeList names = nodelist_new();
    for (int i = 0; i < G.n_keys; i++) {
        char fn[128];
        if (!xs_method_kinds(G.keys[i])) continue;
        snprintf(fn, sizeof fn, "__xs_m_%s", G.keys[i]);
        Node *id = node_new(NODE_IDENT, span_zero());
        id->ident.name = xs_strdup(fn);
        nodelist_push(&names, id);
    }
    if (imported("math")) {
        const CModuleDef *m = c_module_def("math");
        for (int i = 0; m && m->names[i]; i++) {
            char fn[128];
            const char *nm = m->names[i] + (m->names[i][0] == '=');
            if (!is_used("math", nm) && !is_used("math", "*")) continue;
            snprintf(fn, sizeof fn, "__xs_p_math_%s", nm);
            Node *id = node_new(NODE_IDENT, span_zero());
            id->ident.name = xs_strdup(fn);
            nodelist_push(&names, id);
        }
    }
    for (int i = 0; i < names.len; i++) {
        Node *es = node_new(NODE_EXPR_STMT, span_zero());
        es->expr_stmt.expr = names.items[i];
        nodelist_push(&prog->program.stmts, es);
    }
    lower_methods(prog, NULL, g_c_libm);
    NodeList kept = nodelist_new();
    for (int i = 0; i < prog->program.stmts.len; i++) {
        Node *st = prog->program.stmts.items[i];
        if (names_table(st, 1)) { tables[1] = 1; continue; }
        if (names_table(st, 0)) { tables[0] = 1; continue; }
        if (VAL_TAG(st) == NODE_EXPR_STMT) continue;
        nodelist_push(&kept, st);
    }
    prog->program.stmts = kept;
    /* its constants go in its globals like its functions */
    int saved = g_compile_for_module;
    g_compile_for_module = 1;
    G.mods[0].main = compile_program(prog);
    g_compile_for_module = saved;
    G.mods[0].path = xs_strdup("");
    add_fn(G.mods[0].main, NULL, 0);
}

/* ---- the runtime's parts ---- */

typedef struct { char *text; char **defs; int n_defs; int on; } Chunk;

static int id_char(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

/* text without comments and blank lines */
static char *compact(const char *src) {
    size_t n = strlen(src), o = 0;
    char *r = xs_malloc(n + 2);
    for (size_t i = 0; i < n;) {
        char c = src[i];
        if (c == '"' || c == '\'') {
            r[o++] = src[i++];
            while (i < n && src[i] != c) { if (src[i] == '\\' && i + 1 < n) r[o++] = src[i++]; r[o++] = src[i++]; }
            if (i < n) r[o++] = src[i++];
            continue;
        }
        if (c == '/' && src[i + 1] == '*') {
            for (i += 2; i < n && !(src[i] == '*' && src[i + 1] == '/'); i++) { }
            i += 2;
            continue;
        }
        if (c == '\n') {
            while (o && (r[o - 1] == ' ' || r[o - 1] == '\t')) o--;
            if (!o || r[o - 1] == '\n') { i++; continue; }
        }
        r[o++] = src[i++];
    }
    r[o] = '\0';
    return r;
}

/* Only the pieces of the runtime that something uses go in. Each is a
   top-level declaration with the names it gives; a piece brings in the
   pieces whose names it mentions. */
static void mark(Chunk *c, int n, const char *text);
static void mark_name(Chunk *c, int n, const char *id, size_t len) {
    for (int i = 0; i < n; i++)
        for (int k = 0; k < c[i].n_defs; k++)
            if (strlen(c[i].defs[k]) == len && strncmp(c[i].defs[k], id, len) == 0 && !c[i].on) {
                c[i].on = 1;
                mark(c, n, c[i].text);
            }
}
static void mark(Chunk *c, int n, const char *t) {
    while (*t) {
        if (*t == '"' || *t == '\'') {
            char q = *t;
            for (t++; *t && *t != q; t++) if (*t == '\\' && t[1]) t++;
            if (*t) t++;
            continue;
        }
        if (!id_char(*t)) { t++; continue; }
        const char *s = t;
        while (id_char(*t)) t++;
        size_t len = (size_t)(t - s);
        if (len > 2 && (s[0] == 'x' || s[0] == 'X')) mark_name(c, n, s, len);
    }
}

static char *runtime_for(const char *program) {
    Chunk *c = NULL;
    int n = 0, cap = 0;
    const CRuntimePart *parts = c_runtime_parts();
    for (int p = 0; parts[p].part; p++) {
        const char *part = parts[p].part;
        if (strcmp(part, "core") != 0) {
            int on = 0;
            if (strcmp(part, "co") == 0) on = G.need_eff || G.need_task;
            else if (strcmp(part, "eff") == 0) on = G.need_eff;
            else if (strcmp(part, "task") == 0) on = G.need_task;
            else if (strcmp(part, "re") == 0) on = G.need_re || imported("re");
            for (int i = 0; i < G.n_imports && !on; i++) {
                const CModuleDef *m = c_module_def(G.imports[i]);
                on = m && m->part && strcmp(m->part, part) == 0;
            }
            if (!on) continue;
        }
        GROW(c, n, cap);
        Chunk *k = &c[n++];
        memset(k, 0, sizeof *k);
        k->text = compact(parts[p].text);
        int nd = 0, cd = 0;
        for (const char *d = parts[p].defs; *d;) {
            const char *e = strchr(d, ' ');
            size_t len = e ? (size_t)(e - d) : strlen(d);
            GROW(k->defs, nd, cd);
            k->defs[nd] = xs_malloc(len + 1);
            memcpy(k->defs[nd], d, len);
            k->defs[nd++][len] = '\0';
            d += len + (e != NULL);
        }
        k->n_defs = nd;
        if (!nd) k->on = 1;     /* includes and the like */
    }
    for (int i = 0; i < n; i++) if (c[i].on) mark(c, n, c[i].text);
    mark(c, n, program);
    SB s;
    sb_init(&s);
    for (int i = 0; i < n; i++) if (c[i].on) { sb_add(&s, c[i].text); if (s.len && s.data[s.len - 1] != '\n') sb_addc(&s, '\n'); }
    return sb_finish(&s);
}

/* ---- everything together ---- */

static void put_globals(SB *s) {
    for (int m = 0; m < G.n_mods; m++)
        for (int i = 0; i < G.mods[m].n_globals; i++) {
            const char *name = G.mods[m].globals[i].name;
            int b = builtin_index(name);
            sb_printf(s, "static XS_UNUSED xs_val G%d_", m);
            put_id(s, name);
            if (m == 0 && strncmp(name, "__xs_m_", 7) == 0) {
                sb_add(s, "[2] = { {0}, {.tag = XT_STR, .s = (char *)\"");
                const char *k = xs_method_kinds(name + 7);
                sb_add(s, k ? k : "");
                sb_add(s, "\"} };\n");
            } else if (b >= 0 && c_builtins()[b].fn) sb_printf(s, " = {.tag = XT_NAT, .n = %s};\n", c_builtins()[b].fn);
            /* spelled out: the macros aren't constants to every compiler.
               What isn't a float is XS_NULL, all zeros */
            else if (b >= 0 && strncmp(c_builtins()[b].parts, "XS_FLOAT", 8) == 0)
                sb_printf(s, " = {.tag = XT_FLOAT, .f = %s};\n", c_builtins()[b].parts + 8);
            else sb_add(s, ";\n");
        }
}

static int case_table(SB *s, int up) {
    const int *pairs;
    int n = utf8_case_table(up, &pairs);
    sb_printf(s, "static const int xs_case%d[] = {", up);
    for (int i = 0; i < 2 * n; i++) sb_printf(s, i % 16 ? " %d," : "\n    %d,", pairs[i]);
    sb_add(s, "\n};\n");
    return n;
}

/* runs a module's file once and gives what it exports */
static void put_module(SB *s, int m) {
    CModule *md = &G.mods[m];
    CFn *f = fn_of(md->main);
    int any = 0;
    sb_printf(s, md->once ? "\nstatic xs_val U%d(void) {\n    static xs_val m;\n    if (m.tag) return m;\n" :
                          "\nstatic xs_val U%d(void) {\n    xs_val m;\n", m);
    /* it may have run before */
    for (int i = 0; !md->once && i < md->n_globals; i++) {
        if (!md->globals[i].stores) continue;
        int b = builtin_index(md->globals[i].name);
        sb_printf(s, "    G%d_", m);
        put_id(s, md->globals[i].name);
        if (b >= 0 && c_builtins()[b].fn) sb_printf(s, " = XS_NAT(%s);\n", c_builtins()[b].fn);
        else if (b >= 0) sb_printf(s, " = %s;\n", c_builtins()[b].parts);
        else sb_add(s, " = XS_NULL;\n");
    }
    sb_add(s, "    ");
    fn_name(s, f);
    sb_printf(s, "(&C%d, NULL, 0);\n    if (xs_err) return XS_NULL;\n", f->id);
    /* a main of its own runs after it */
    for (int i = 0; i < md->n_globals; i++)
        if (strcmp(md->globals[i].name, "main") == 0 && md->globals[i].stores)
            sb_printf(s, "    xs_call(G%d_main, NULL, 0);\n    if (xs_err) return XS_NULL;\n", m);
    sb_add(s, "    m = xs_map_new();\n    m.tag = XT_MOD;\n");
    for (int j = 0; md->ast && j < md->ast->program.stmts.len; j++) {
        Node *st = md->ast->program.stmts.items[j];
        if (!st || VAL_TAG(st) != NODE_EXPORT) continue;
        any = 1;
        for (int k = 0; k < st->export_.nnames; k++) {
            const char *n = st->export_.names[k];
            if (!n) continue;
            int known = 0;
            for (int i = 0; i < md->n_globals; i++) if (strcmp(md->globals[i].name, n) == 0) known = 1;
            if (!known) continue;
            sb_add(s, "    xs_set(m.m, ");
            put_str(s, st->export_.aliases[k] ? st->export_.aliases[k] : n);
            sb_printf(s, ", G%d_", m); put_id(s, n); sb_add(s, ");\n");
        }
    }
    for (int i = 0; !any && i < md->n_globals; i++) {
        if (!md->globals[i].stores || builtin_index(md->globals[i].name) >= 0) continue;
        sb_add(s, "    xs_set(m.m, ");
        put_str(s, md->globals[i].name);
        sb_printf(s, ", G%d_", m); put_id(s, md->globals[i].name); sb_add(s, ");\n");
    }
    sb_add(s, "    return m;\n}\n");
}

/* import name: a map of what the program uses of it */
static void put_import(SB *s, const CModuleDef *m) {
    int all = is_used(m->name, "*");
    sb_printf(s, "\nstatic xs_val xs_mod_%s(void) {\n    static xs_val m;\n    if (m.tag) return m;\n"
                 "    m = xs_map_new();\n    m.tag = XT_MOD;\n", m->name);
    for (int i = 0; m->names[i]; i++) {
        const char *n = m->names[i] + (m->names[i][0] == '=');
        if (!all && !is_used(m->name, n)) continue;
        if (strcmp(m->name, "math") == 0) sb_printf(s, "    xs_set(m.m, \"%s\", G0___xs_p_math_%s);\n", n, n);
        else sb_printf(s, m->names[i][0] == '=' ? "    xs_set(m.m, \"%s\", xs_%s_%s());\n" : "    xs_set(m.m, \"%s\", XS_NAT(xs_%s_%s));\n", n, m->name, n);
    }
    Value *real = all ? stdlib_load_module(NULL, m->name) : NULL;
    for (int k = 0; real && k < real->map->len; k++) {
        const char *n = real->map->keys[real->map->order[k]];
        int have = 0;
        for (int i = 0; m->names[i]; i++) if (strcmp(m->names[i] + (m->names[i][0] == '='), n) == 0) have = 1;
        if (!have) sb_printf(s, "    xs_set(m.m, \"%s\", XS_NAT(xs_not_here));\n", n);
    }
    if (real) value_decref(real);
    sb_add(s, "    return m;\n}\n");
}

static void reset(void) {
    for (int i = 0; i < G.n_fns; i++) {
        CFn *f = G.fns[i];
        free(f->depth); free(f->chain); free(f->label); free(f->entry); free(f->boxed); free(f->unset);
        free(f->mods); free(f->box_at); free(f->tries); free(f->handles); free(f);
    }
    for (int i = 0; i < G.n_mods; i++) {
        for (int k = 0; k < G.mods[i].n_globals; k++) free(G.mods[i].globals[k].name);
        free(G.mods[i].globals); free(G.mods[i].path);
    }
    for (int i = 0; i < G.n_keys; i++) free(G.keys[i]);
    for (int i = 0; i < G.n_imports; i++) free(G.imports[i]);
    for (int i = 0; i < G.n_used; i++) free(G.used[i]);
    free(G.used); free(G.fns); free(G.mods); free(G.keys); free(G.imports);
    memset(&G, 0, sizeof G);
}

char *transpile_c(Node *program, const char *filename) {
    if (!program || VAL_TAG(program) != NODE_PROGRAM) return NULL;
    reset();
    G.file = filename;
    lower_binds(program);
    add_module(NULL, NULL, NULL);               /* 0: methods written in xs */
    XSProto *main = compile_program(program);
    if (!main->source_file && filename) main->source_file = xs_strdup(filename);
    add_module(main, program, filename);
    add_fn(main, NULL, 1);

    /* Functions first: writing them finds the names used, and the files
       `use` brings in, whose functions join the end of the list. */
    SB code;
    sb_init(&code);
    for (int i = 0; i < G.n_fns && !G.failed; i++) put_fn(&code, G.fns[i]);
    int tables[2] = { 0, 0 }, from = G.n_fns;
    if (!G.failed) {
        load_xs_methods(tables);
        for (int i = from; i < G.n_fns && !G.failed; i++) put_fn(&code, G.fns[i]);
    }
    if (G.failed) { free(code.data); reset(); return NULL; }

    SB s;
    sb_init(&s);
    for (int i = 0; i < G.n_fns; i++) { sb_add(&s, "static xs_val "); fn_name(&s, G.fns[i]); sb_add(&s, "(xs_clo *c, xs_val *a, uint64_t given);\n"); }
    for (int i = 0; i < G.n_fns; i++) put_proto(&s, G.fns[i]);
    for (int i = 0; i < G.n_fns; i++)
        if (G.fns[i]->frame) { sb_add(&s, "static xs_val "); fn_name(&s, G.fns[i]); sb_add(&s, "_run(xs_frame *F);\n"); }
    for (int m = 2; m < G.n_mods; m++) sb_printf(&s, "static xs_val U%d(void);\n", m);
    for (int i = 0; i < G.n_imports; i++) if (c_module_def(G.imports[i])) sb_printf(&s, "static xs_val xs_mod_%s(void);\n", G.imports[i]);
    put_globals(&s);
    /* numbers the runtime gives the methods it does itself */
    const char *const *methods = c_names(g_c_methods);
    for (int i = 0; i < G.n_keys; i++) {
        uint32_t h = 5381;
        for (const unsigned char *c = (const unsigned char *)G.keys[i]; *c; c++) h = ((h << 5) + h) + *c;
        sb_printf(&s, "static xs_key K%d = { ", i);
        put_str(&s, G.keys[i]);
        int native = 0;
        for (int k = 0; methods[k]; k++) if (strcmp(methods[k], G.keys[i]) == 0) native = 1;
        sb_printf(&s, native ? ", %uu, XM_%s, 0, " : ", %uu, 0, 0, ", h, G.keys[i]);
        char fn[128];
        snprintf(fn, sizeof fn, "__xs_m_%s", G.keys[i]);
        int have = 0;
        for (int k = 0; k < G.mods[0].n_globals; k++)
            if (strcmp(G.mods[0].globals[k].name, fn) == 0 && G.mods[0].globals[k].stores) have = 1;
        if (have) { sb_printf(&s, "G0_"); put_id(&s, fn); sb_add(&s, " };\n"); } else sb_add(&s, "NULL };\n");
    }
    sb_add(&s, "static xs_key **xs_key_list(void) {\n    static xs_key *k[] = { ");
    for (int i = 0; i < G.n_keys; i++) sb_printf(&s, "&K%d, ", i);
    sb_add(&s, "NULL };\n    return k;\n}\nstatic const xs_glob *xs_glob_list(void) {\n    static const xs_glob g[] = {\n");
    for (int i = 0; i < G.mods[1].n_globals; i++) {
        sb_add(&s, "    { "); put_str(&s, G.mods[1].globals[i].name); sb_add(&s, ", &G1_");
        put_id(&s, G.mods[1].globals[i].name); sb_add(&s, " },\n");
    }
    sb_add(&s, "    { NULL, NULL }\n    };\n    return g;\n}\n");
    int ncase[2] = { 0, 0 };
    for (int up = 0; up < 2; up++) if (tables[up]) ncase[up] = case_table(&s, up);
    sb_add(&s, code.data ? code.data : "");
    free(code.data);
    for (int m = 2; m < G.n_mods; m++) put_module(&s, m);
    for (int i = 0; i < G.n_imports; i++) if (c_module_def(G.imports[i])) put_import(&s, c_module_def(G.imports[i]));

    /* xs_setup: what has to be there before the program starts */
    sb_add(&s, "\nstatic void xs_setup(void) {\n");
    for (int up = 0; up < 2; up++)
        if (tables[up]) {
            sb_printf(&s, "    G0___xs_p_%s = xs_case_map(xs_case%d, %d);\n", up ? "UPCASE" : "LOWCASE", up, ncase[up]);
            global_of(0, up ? "__xs_p_UPCASE" : "__xs_p_LOWCASE");
        }
    for (int m = 1; m < G.n_mods; m++)
        for (int i = 0; i < G.mods[m].n_globals; i++)
            if (strcmp(G.mods[m].globals[i].name, "argv") == 0) sb_printf(&s, "    G%d_argv = xs_args();\n", m);
    CFn *pf = fn_of(G.mods[0].main);
    sb_add(&s, "    "); fn_name(&s, pf); sb_printf(&s, "(&C%d, NULL, 0);\n", pf->id);
    sb_add(&s, "}\nstatic void xs_program(void) {\n    ");
    CFn *mf = fn_of(main);
    fn_name(&s, mf); sb_printf(&s, "(&C%d, NULL, 0);\n", mf->id);
    /* a main nothing called runs after the top level */
    for (int i = 0; i < G.mods[1].n_globals; i++)
        if (strcmp(G.mods[1].globals[i].name, "main") == 0 && G.mods[1].globals[i].stores)
            sb_add(&s, "    if (!xs_err && G1_main.tag == XT_FN) xs_call(G1_main, NULL, 0);\n");
    sb_add(&s, "}\n");
    sb_add(&s, G.need_task ? "static void xs_finish(void) { xs_drain(); }\n" : "static void xs_finish(void) { }\n");
    sb_add(&s, "int main(int argc, char **argv) { return xs_start(argc, argv); }\n");

    /* what xs_start runs is defined after it, like the program itself */
    char *body = compact(sb_finish(&s));
    char *rt = runtime_for(body);
    SB o;
    sb_init(&o);
    sb_add(&o, "/* Generated by xs transpile --target c */\n");
    if (filename) { sb_add(&o, "/* Source: "); sb_add(&o, filename); sb_add(&o, " */\n"); }
    sb_add(&o, rt);
    sb_add(&o, body);
    free(rt); free(body); free(s.data);
    reset();
    return sb_finish(&o);
}

#else
char *transpile_c(Node *program, const char *filename) {
    (void)program; (void)filename;
    fprintf(stderr, "error: --emit c needs a build of xs with the VM in it\n");
    return NULL;
}
#endif
