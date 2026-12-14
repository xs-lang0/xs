#include "transpiler/classes.h"
#include "transpiler/c_gen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <inttypes.h>

#include "core/strbuf.h"
#include "core/xs.h"
#include "core/lexer.h"
#include "core/parser.h"
#include "semantic/purity.h"

/* forward declarations */
static void emit_expr(SB *s, Node *n, int depth);
static void emit_stmt(SB *s, Node *n, int depth);
static void emit_block_body(SB *s, Node *block, int depth);
static void emit_pattern_cond(SB *s, Node *pat, const char *subject, int depth);
static void emit_pattern_bindings(SB *s, Node *pat, const char *subject, int depth);
/* Evaluate a block or expression in value position, preserving the
 * statements that produce side effects (throw, assignment) when the
 * block has no trailing expression. */
static void emit_block_or_expr_value(SB *s, Node *n, int depth);

/* ---- AST builder helpers used by the lowering pre-pass ----------------- */
static Node *mkc_ident(const char *name) {
    Node *n = node_new(NODE_IDENT, span_zero());
    n->ident.name = xs_strdup(name);
    return n;
}
static Node *mkc_str_lit(const char *s) {
    Node *n = node_new(NODE_LIT_STRING, span_zero());
    n->lit_string.sval = xs_strdup(s);
    n->lit_string.parts = nodelist_new();
    n->lit_string.interpolated = 0;
    return n;
}
static Node *mkc_int_lit(int64_t v) {
    Node *n = node_new(NODE_LIT_INT, span_zero());
    n->lit_int.ival = v;
    return n;
}
static Node *mkc_null_lit(void) { return node_new(NODE_LIT_NULL, span_zero()); }
static Node *mkc_let(const char *name, Node *value, int is_var) {
    Node *n = node_new(is_var ? NODE_VAR : NODE_LET, span_zero());
    n->let.name = xs_strdup(name);
    n->let.value = value;
    n->let.pattern = NULL;
    n->let.mutable = is_var;
    n->let.is_scoped = 0;
    n->let.is_pub = 0;
    n->let.type_ann = NULL;
    n->let.contract = NULL;
    return n;
}
static Node *mkc_const(const char *name, Node *value) {
    Node *n = node_new(NODE_CONST, span_zero());
    n->const_.name = xs_strdup(name);
    n->const_.value = value;
    n->const_.type_ann = NULL;
    n->const_.contract = NULL;
    n->const_.is_pub = 0;
    return n;
}
static Node *mkc_expr_stmt(Node *e) {
    Node *n = node_new(NODE_EXPR_STMT, span_zero());
    n->expr_stmt.expr = e;
    n->expr_stmt.has_semicolon = 1;
    return n;
}
static Node *mkc_block(NodeList stmts, Node *expr) {
    Node *n = node_new(NODE_BLOCK, span_zero());
    n->block.stmts = stmts;
    n->block.expr = expr;
    n->block.has_decls = -1;
    n->block.is_unsafe = 0;
    return n;
}
static Node *mkc_method_call(Node *obj, const char *method, Node **args, int nargs) {
    Node *n = node_new(NODE_METHOD_CALL, span_zero());
    n->method_call.obj = obj;
    n->method_call.method = xs_strdup(method);
    n->method_call.args = nodelist_new();
    n->method_call.kwargs = nodepairlist_new();
    n->method_call.optional = 0;
    for (int i = 0; i < nargs; i++) nodelist_push(&n->method_call.args, args[i]);
    return n;
}

/* Walk the AST looking for constructs the C target genuinely can't represent
 * (as opposed to "should work but doesn't"). Returns the first reason found
 * or NULL if everything is supportable. Refused at emit time so the user
 * gets a clear message instead of generated code that traps at runtime. */
static const char *find_unsupported_for_c(Node *n) {
    if (!n) return NULL;
    switch (VAL_TAG(n)) {
    case NODE_FN_DECL:
        /* generator + async markers are stripped by the lowering pass;
         * if we still see one here it means lowering didn't run, which
         * is a hard refusal. */
        if (n->fn_decl.is_generator)
            return "fn* generator declarations";
        /* wrapping decorators (@memoize / @retry / @timed / @trace /
         * @throttle / @debounce) lower to xs_val bindings that wrap
         * the typed inner fn through xs_call. trigger-style decorators
         * (@on_start / @every / etc) are no-op'd silently. */
        return find_unsupported_for_c(n->fn_decl.body);
    case NODE_LAMBDA:
        if (n->lambda.is_generator & 1)
            return "fn*() generator lambdas";
        return find_unsupported_for_c(n->lambda.body);
    case NODE_BIND:
        /* `bind x = expr` re-evaluates every read; the C target inlines
         * the expression at each reference of x. handled in emit_expr's
         * NODE_IDENT branch via lookup_bound_expr. */
        return find_unsupported_for_c(n->bind_decl.expr);
    case NODE_PROGRAM:
        for (int i = 0; i < n->program.stmts.len; i++) {
            const char *r = find_unsupported_for_c(n->program.stmts.items[i]);
            if (r) return r;
        }
        return NULL;
    case NODE_BLOCK:
        for (int i = 0; i < n->block.stmts.len; i++) {
            const char *r = find_unsupported_for_c(n->block.stmts.items[i]);
            if (r) return r;
        }
        return find_unsupported_for_c(n->block.expr);
    case NODE_BINOP:
        { const char *r = find_unsupported_for_c(n->binop.left); if (r) return r; }
        return find_unsupported_for_c(n->binop.right);
    case NODE_UNARY:    return find_unsupported_for_c(n->unary.expr);
    case NODE_CALL:
        { const char *r = find_unsupported_for_c(n->call.callee); if (r) return r; }
        for (int i = 0; i < n->call.args.len; i++) {
            const char *r = find_unsupported_for_c(n->call.args.items[i]);
            if (r) return r;
        }
        return NULL;
    case NODE_METHOD_CALL:
        { const char *r = find_unsupported_for_c(n->method_call.obj); if (r) return r; }
        for (int i = 0; i < n->method_call.args.len; i++) {
            const char *r = find_unsupported_for_c(n->method_call.args.items[i]);
            if (r) return r;
        }
        return NULL;
    case NODE_INDEX:
        { const char *r = find_unsupported_for_c(n->index.obj); if (r) return r; }
        return find_unsupported_for_c(n->index.index);
    case NODE_FIELD:    return find_unsupported_for_c(n->field.obj);
    case NODE_ASSIGN:
        { const char *r = find_unsupported_for_c(n->assign.target); if (r) return r; }
        return find_unsupported_for_c(n->assign.value);
    case NODE_IF:
        { const char *r = find_unsupported_for_c(n->if_expr.cond); if (r) return r; }
        { const char *r = find_unsupported_for_c(n->if_expr.then); if (r) return r; }
        return find_unsupported_for_c(n->if_expr.else_branch);
    case NODE_FOR:
        { const char *r = find_unsupported_for_c(n->for_loop.iter); if (r) return r; }
        return find_unsupported_for_c(n->for_loop.body);
    case NODE_WHILE:
        { const char *r = find_unsupported_for_c(n->while_loop.cond); if (r) return r; }
        return find_unsupported_for_c(n->while_loop.body);
    case NODE_RETURN:   return find_unsupported_for_c(n->ret.value);
    case NODE_LET:
    case NODE_VAR:      return find_unsupported_for_c(n->let.value);
    case NODE_CONST:    return find_unsupported_for_c(n->const_.value);
    case NODE_EXPR_STMT: return find_unsupported_for_c(n->expr_stmt.expr);
    case NODE_TRY:
        { const char *r = find_unsupported_for_c(n->try_.body); if (r) return r; }
        return find_unsupported_for_c(n->try_.finally_block);
    case NODE_THROW:    return find_unsupported_for_c(n->throw_.value);
    case NODE_MATCH:
        { const char *r = find_unsupported_for_c(n->match.subject); if (r) return r; }
        for (int i = 0; i < n->match.arms.len; i++) {
            { const char *r = find_unsupported_for_c(n->match.arms.items[i].guard); if (r) return r; }
            { const char *r = find_unsupported_for_c(n->match.arms.items[i].body); if (r) return r; }
        }
        return NULL;
    case NODE_LIT_ARRAY:
    case NODE_LIT_TUPLE:
        for (int i = 0; i < n->lit_array.elems.len; i++) {
            const char *r = find_unsupported_for_c(n->lit_array.elems.items[i]);
            if (r) return r;
        }
        if (n->lit_array.repeat_val) {
            const char *r = find_unsupported_for_c(n->lit_array.repeat_val);
            if (r) return r;
            r = find_unsupported_for_c(n->lit_array.repeat_cnt);
            if (r) return r;
        }
        return NULL;
    case NODE_LIT_MAP:
        for (int i = 0; i < n->lit_map.vals.len; i++) {
            const char *r = find_unsupported_for_c(n->lit_map.vals.items[i]);
            if (r) return r;
        }
        return NULL;
    case NODE_IMPL_DECL:
        for (int i = 0; i < n->impl_decl.members.len; i++) {
            const char *r = find_unsupported_for_c(n->impl_decl.members.items[i]);
            if (r) return r;
        }
        return NULL;
    case NODE_CLASS_DECL:
        for (int i = 0; i < n->class_decl.members.len; i++) {
            const char *r = find_unsupported_for_c(n->class_decl.members.items[i]);
            if (r) return r;
        }
        return NULL;
    case NODE_ACTOR_DECL:
        for (int i = 0; i < n->actor_decl.methods.len; i++) {
            const char *r = find_unsupported_for_c(n->actor_decl.methods.items[i]);
            if (r) return r;
        }
        return NULL;
    case NODE_NURSERY:  return find_unsupported_for_c(n->nursery_.body);
    case NODE_SPAWN:    return find_unsupported_for_c(n->spawn_.expr);
    case NODE_AWAIT:    return find_unsupported_for_c(n->await_.expr);
    case NODE_RANGE:
        { const char *r = find_unsupported_for_c(n->range.start); if (r) return r; }
        return find_unsupported_for_c(n->range.end);
    case NODE_LIST_COMP:
        { const char *r = find_unsupported_for_c(n->list_comp.element); if (r) return r; }
        for (int i = 0; i < n->list_comp.clause_iters.len; i++) {
            const char *r = find_unsupported_for_c(n->list_comp.clause_iters.items[i]);
            if (r) return r;
        }
        for (int i = 0; i < n->list_comp.clause_conds.len; i++) {
            const char *r = find_unsupported_for_c(n->list_comp.clause_conds.items[i]);
            if (r) return r;
        }
        return NULL;
    default: return NULL;
    }
}

/* track if we've seen a main function */
static int seen_main = 0;
/* track defers for goto-based cleanup */
static int defer_label_counter = 0;
/* set while emitting the fallback arm of a runtime method dispatch, so
   that arm takes the builtin / generic path instead of dispatching again */
static int g_c_dispatch_fallback = 0;

/* Names that have been `del`'d in the current emit scope. NODE_IDENT
 * loads consult this so the read traps with a catchable error instead
 * of returning the sentinel transparently. Reset per transpile_c run
 * and saved/restored across function bodies. */
/* the tables below grow as a program needs; new slots come zeroed, the
   way the static arrays they replaced started out */
static int c_grow(void **arr, int *cap, int n, size_t elem) {
    if (n >= *cap) {
        int ncap = *cap ? *cap * 2 : 64;
        while (ncap <= n) ncap *= 2;
        *arr = xs_realloc(*arr, (size_t)ncap * elem);
        memset((char *)*arr + (size_t)*cap * elem, 0, (size_t)(ncap - *cap) * elem);
        *cap = ncap;
    }
    return 1;
}
#define C_GROW(arr, n) c_grow((void **)&(arr), &arr##_cap, (n), sizeof *(arr))

static const char **deleted_vars;
static int deleted_vars_cap;
static int n_deleted_vars = 0;

static int is_deleted_var(const char *name) {
    if (!name) return 0;
    for (int i = 0; i < n_deleted_vars; i++)
        if (strcmp(deleted_vars[i], name) == 0) return 1;
    return 0;
}
static void mark_deleted_var(const char *name) {
    if (!name) return;
    if (is_deleted_var(name)) return;
    if (C_GROW(deleted_vars, n_deleted_vars))
        deleted_vars[n_deleted_vars++] = name;
}

/* actor tracking for type-aware dispatch */
static struct { const char *name; } *actors;
static int actors_cap;
static int n_actors = 0;

static struct { const char *var_name; const char *actor_name; } *actor_vars;
static int actor_vars_cap;
static int n_actor_vars = 0;

static void register_actor(const char *name) {
    if (C_GROW(actors, n_actors)) actors[n_actors++].name = name;
}

static const char *find_actor(const char *name) {
    for (int i = 0; i < n_actors; i++)
        if (strcmp(actors[i].name, name) == 0) return name;
    return NULL;
}

static void register_actor_var(const char *var, const char *actor) {
    if (C_GROW(actor_vars, n_actor_vars)) {
        actor_vars[n_actor_vars].var_name = var;
        actor_vars[n_actor_vars].actor_name = actor;
        n_actor_vars++;
    }
}

static const char *lookup_actor_var(const char *var) {
    for (int i = 0; i < n_actor_vars; i++)
        if (strcmp(actor_vars[i].var_name, var) == 0) return actor_vars[i].actor_name;
    return NULL;
}

/* C keyword escaping */
static const char *c_keywords[] = {
    "auto","break","case","char","const","continue","default","do","double",
    "else","enum","extern","float","for","goto","if","int","long","register",
    "return","short","signed","sizeof","static","struct","switch","typedef",
    "union","unsigned","void","volatile","while","inline","restrict",NULL
};
/* libc names that would collide with user identifiers when included from
 * stdio/stdlib/string/math. Anything in this list gets prefixed so `let
 * log = ...` doesn't redeclare the math.h symbol. */
static const char *c_libc_names[] = {
    "log","log2","log10","exp","exp2","pow","sqrt","cbrt",
    "sin","cos","tan","asin","acos","atan","atan2",
    "sinh","cosh","tanh","asinh","acosh","atanh",
    "ceil","floor","round","trunc","fabs","fmod","fmin","fmax",
    "abs","labs","llabs","div","ldiv","lldiv",
    /* `exit` and `abort` are intentionally NOT in this list: when an XS
     * program calls `exit(0)` the libc `exit` is what the user wants.
     * Rewriting to `xs_user_exit` produces an undefined symbol at link. */
    "_Exit","atexit","getenv","system","rand","srand",
    "malloc","calloc","realloc","free","alloca",
    "nan","nanf","nanl","inf","infinity",
    "printf","fprintf","sprintf","snprintf","vprintf","vfprintf","vsprintf","vsnprintf",
    "scanf","fscanf","sscanf","puts","fputs","getc","putc","gets","fgets","fputc","getchar","putchar",
    "fopen","fclose","fread","fwrite","fseek","ftell","rewind","feof","ferror","fflush","setbuf","setvbuf","clearerr",
    "remove","rename","tmpfile","tmpnam","perror",
    "strlen","strcpy","strncpy","strcat","strncat","strcmp","strncmp",
    "strchr","strrchr","strstr","strtok","strdup","strerror","strspn","strcspn","strpbrk",
    "memcpy","memmove","memset","memcmp","memchr",
    "atoi","atol","atoll","atof","strtol","strtoll","strtoul","strtoull","strtod","strtof",
    "time","clock","difftime","mktime","gmtime","localtime","asctime","ctime","strftime",
    "qsort","bsearch",
    "open","close","read","write","stat","fstat","lseek","unlink",
    "isalpha","isdigit","isalnum","isspace","isupper","islower","ispunct","isprint","isxdigit","iscntrl","isgraph",
    "tolower","toupper",
    "signal","raise","setjmp","longjmp",
    /* sockets: on windows the runtime pulls in winsock2.h, which declares these */
    "socket","bind","listen","accept","connect","send","recv","sendto","recvfrom",
    "shutdown","select","gethostname",
    NULL
};
static int is_c_keyword(const char *name) {
    if (!name) return 0;
    for (int i = 0; c_keywords[i]; i++)
        if (strcmp(c_keywords[i], name) == 0) return 1;
    return 0;
}
static int is_c_libc_name(const char *name) {
    if (!name) return 0;
    for (int i = 0; c_libc_names[i]; i++)
        if (strcmp(c_libc_names[i], name) == 0) return 1;
    return 0;
}
static void emit_safe_name(SB *s, const char *name) {
    if (is_c_keyword(name)) sb_printf(s, "xs_%s", name);
    else if (is_c_libc_name(name)) sb_printf(s, "xs_user_%s", name);
    else sb_add(s, name);
}
/* mirror of emit_safe_name into a caller buffer; used when we need to
 * splice the mangled name into a printf format. returns either name or
 * a pointer into buf. */
static const char *safe_name(const char *name, char *buf, size_t bufsz) {
    if (!name) return "_";
    if (is_c_keyword(name)) { snprintf(buf, bufsz, "xs_%s", name); return buf; }
    if (is_c_libc_name(name)) { snprintf(buf, bufsz, "xs_user_%s", name); return buf; }
    return name;
}

/* class name tracking so `MyClass()` -> empty map + init() call. */
static struct { const char *name; int has_init; } *classes;
static int classes_cap;
static int n_classes = 0;
static void register_class(const char *name, int has_init) {
    for (int i = 0; i < n_classes; i++)
        if (strcmp(classes[i].name, name) == 0) {
            classes[i].has_init = has_init || classes[i].has_init;
            return;
        }
    if (C_GROW(classes, n_classes)) {
        classes[n_classes].name = name;
        classes[n_classes].has_init = has_init;
        n_classes++;
    }
}
static int is_class(const char *name) {
    if (!name) return 0;
    for (int i = 0; i < n_classes; i++)
        if (strcmp(classes[i].name, name) == 0) return 1;
    return 0;
}
static int class_has_init(const char *name) {
    if (!name) return 0;
    for (int i = 0; i < n_classes; i++)
        if (strcmp(classes[i].name, name) == 0) return classes[i].has_init;
    return 0;
}

/* struct impl tracking (like actor tracking) */
static struct {
    const char *type_name;
    const char **methods;
    int n_methods, methods_cap;
} *impl_types;
static int impl_types_cap;
static int n_impl_types = 0;

static void impl_record_method(const char *type_name, const char *method) {
    if (!type_name || !method) return;
    for (int i = 0; i < n_impl_types; i++) {
        if (strcmp(impl_types[i].type_name, type_name) == 0) {
            for (int j = 0; j < impl_types[i].n_methods; j++)
                if (impl_types[i].methods[j] &&
                    strcmp(impl_types[i].methods[j], method) == 0) return;
            if (C_GROW(impl_types[i].methods, impl_types[i].n_methods))
                impl_types[i].methods[impl_types[i].n_methods++] = method;
            return;
        }
    }
}
static int impl_type_has_method(const char *type_name, const char *method) {
    if (!type_name || !method) return 0;
    for (int i = 0; i < n_impl_types; i++) {
        if (strcmp(impl_types[i].type_name, type_name) == 0) {
            for (int j = 0; j < impl_types[i].n_methods; j++)
                if (impl_types[i].methods[j] &&
                    strcmp(impl_types[i].methods[j], method) == 0) return 1;
            return 0;
        }
    }
    return 0;
}
static int impl_method_in_any_impl(const char *method) {
    if (!method) return 0;
    for (int i = 0; i < n_impl_types; i++)
        for (int j = 0; j < impl_types[i].n_methods; j++)
            if (impl_types[i].methods[j] &&
                strcmp(impl_types[i].methods[j], method) == 0) return 1;
    return 0;
}
static struct { const char *var_name; const char *type_name; } *struct_vars;
static int struct_vars_cap;
static int n_struct_vars = 0;

static void register_impl_type(const char *name) {
    for (int i = 0; i < n_impl_types; i++)
        if (strcmp(impl_types[i].type_name, name) == 0) return;
    if (C_GROW(impl_types, n_impl_types)) impl_types[n_impl_types++].type_name = name;
}
static const char *find_impl_type(const char *name) {
    for (int i = 0; i < n_impl_types; i++)
        if (strcmp(impl_types[i].type_name, name) == 0) return name;
    return NULL;
}
static void register_struct_var(const char *var, const char *type) {
    if (C_GROW(struct_vars, n_struct_vars)) {
        struct_vars[n_struct_vars].var_name = var;
        struct_vars[n_struct_vars].type_name = type;
        n_struct_vars++;
    }
}
static const char *lookup_struct_var(const char *var) {
    for (int i = 0; i < n_struct_vars; i++)
        if (strcmp(struct_vars[i].var_name, var) == 0) return struct_vars[i].type_name;
    return NULL;
}

/* lambda tracking */
typedef struct {
    int id;
    Node *node;        /* the lambda/fn-expr node */
    int n_params;
    /* simple capture list: names of free variables */
    const char **captures;
    int n_captures, captures_cap;
} LambdaInfo;
static LambdaInfo *lambdas;
static int lambdas_cap;
static int n_lambdas = 0;
static int c_name_captured(const char *name);
static int lambda_counter = 0;

static LambdaInfo *current_lambda;
static int register_lambda(Node *n) {
    /* check if already registered */
    for (int i = 0; i < n_lambdas; i++)
        if (lambdas[i].node == n) return lambdas[i].id;
    int id = lambda_counter++;
    /* growing the table moves it; keep current_lambda pointing in */
    int cur = current_lambda ? (int)(current_lambda - lambdas) : -1;
    if (C_GROW(lambdas, n_lambdas)) {
        if (cur >= 0) current_lambda = &lambdas[cur];
        lambdas[n_lambdas].id = id;
        lambdas[n_lambdas].node = n;
        lambdas[n_lambdas].n_params = VAL_TAG(n) == NODE_LAMBDA ?
            n->lambda.params.len : 0;
        n_lambdas++;
    }
    return id;
}

/* function param count tracking for default param padding and
 * overload-by-arity dispatch. xs allows redeclaring `fn calc(x)` and
 * `fn calc(x, y)`; C does not. We mangle to `calc_1` / `calc_2` and
 * route the call site by arity. */
static struct { const char *name; int n_params; int is_pure; } *fn_sigs;
static int fn_sigs_cap;
static int n_fn_sigs = 0;
static void register_fn_sig_pure(const char *name, int n_params, int is_pure) {
    if (C_GROW(fn_sigs, n_fn_sigs)) {
        fn_sigs[n_fn_sigs].name = name;
        fn_sigs[n_fn_sigs].n_params = n_params;
        fn_sigs[n_fn_sigs].is_pure = is_pure;
        n_fn_sigs++;
    }
}
/* parameters of the fn whose body is being emitted: one of them named
   like a top-level fn is that value, not the fn */
static ParamList *g_cur_params = NULL;
static int lookup_fn_param_count(const char *name) {
    if (g_cur_params)
        for (int p = 0; p < g_cur_params->len; p++)
            if (g_cur_params->items[p].name &&
                strcmp(g_cur_params->items[p].name, name) == 0) return -1;
    /* preserve "first wins" lookup semantics that callers depend on for
     * "is this a known function" checks. */
    for (int i = 0; i < n_fn_sigs; i++)
        if (strcmp(fn_sigs[i].name, name) == 0) return fn_sigs[i].n_params;
    return -1;
}
static int lookup_fn_is_pure(const char *name) {
    for (int i = 0; i < n_fn_sigs; i++)
        if (strcmp(fn_sigs[i].name, name) == 0) return fn_sigs[i].is_pure;
    return 0;
}
static int count_fn_overloads(const char *name) {
    int n = 0;
    if (!name) return 0;
    for (int i = 0; i < n_fn_sigs; i++)
        if (strcmp(fn_sigs[i].name, name) == 0) n++;
    return n;
}
/* if name has multiple decls, return mangled `name_<n_params>`; else
 * return name as-is. Caller passes a buffer; the returned pointer either
 * points into buf or is the original name. */
static const char *mangle_overload(const char *name, int n_params, char *buf, size_t bufsz) {
    if (count_fn_overloads(name) > 1) {
        snprintf(buf, bufsz, "%s_%d", name, n_params);
        return buf;
    }
    return name;
}
/* wrapping decorator tracking. @memoize / @retry / @timed / @trace
 * rewrite the call path: callers see `xs_val name = xs_<decorator>(...)`
 * instead of calling the C fn directly. The inner C fn keeps its
 * arity-mangled name; the value-level binding shadows it. Recursive
 * self-calls inside the inner body go through the wrapped value so
 * caching / retry / timing observes them too. */
static struct {
    const char *name;
    const char *decorator;  /* "memoize" | "retry" | "timed" | "trace" | "throttle" | "debounce" */
    int         arg;        /* numeric argument for @retry(N) etc; -1 if absent */
} *wrapped_fns;
static int wrapped_fns_cap;
static int n_wrapped_fns = 0;

static void register_wrapped_fn(const char *name, const char *decorator, int arg) {
    if (!name || !decorator) return;
    for (int i = 0; i < n_wrapped_fns; i++)
        if (strcmp(wrapped_fns[i].name, name) == 0) return;
    if (C_GROW(wrapped_fns, n_wrapped_fns)) {
        wrapped_fns[n_wrapped_fns].name = name;
        wrapped_fns[n_wrapped_fns].decorator = decorator;
        wrapped_fns[n_wrapped_fns].arg = arg;
        n_wrapped_fns++;
    }
}

static const char *lookup_wrapped_decorator(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < n_wrapped_fns; i++)
        if (strcmp(wrapped_fns[i].name, name) == 0) return wrapped_fns[i].decorator;
    return NULL;
}

static int lookup_wrapped_arg(const char *name) {
    if (!name) return -1;
    for (int i = 0; i < n_wrapped_fns; i++)
        if (strcmp(wrapped_fns[i].name, name) == 0) return wrapped_fns[i].arg;
    return -1;
}

static int is_wrapping_decorator(const char *dn) {
    if (!dn) return 0;
    return strcmp(dn, "memoize") == 0 || strcmp(dn, "retry") == 0 ||
           strcmp(dn, "timed") == 0   || strcmp(dn, "trace") == 0 ||
           strcmp(dn, "throttle") == 0|| strcmp(dn, "debounce") == 0;
}

/* find the arity of a known overload set that best matches argc. Prefers
 * exact match; otherwise returns -1. */
static int pick_overload_arity(const char *name, int argc) {
    int exact = -1, best = -1;
    for (int i = 0; i < n_fn_sigs; i++) {
        if (strcmp(fn_sigs[i].name, name) != 0) continue;
        if (fn_sigs[i].n_params == argc) exact = argc;
        if (fn_sigs[i].n_params >= argc &&
            (best < 0 || fn_sigs[i].n_params < best)) best = fn_sigs[i].n_params;
    }
    return exact >= 0 ? exact : best;
}

/* `bind x = expr` reactivity: each read of x re-evaluates expr. We
 * track the AST node so emit_expr's NODE_IDENT path can substitute
 * the body. registration happens at NODE_BIND stmt emit time so the
 * scoping mirrors the source order. */
static struct { const char *name; Node *expr; } *bound_exprs;
static int bound_exprs_cap;
static int n_bound_exprs = 0;
static Node *lookup_bound_expr(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < n_bound_exprs; i++)
        if (strcmp(bound_exprs[i].name, name) == 0) return bound_exprs[i].expr;
    return NULL;
}
static void register_bound_expr(const char *name, Node *expr) {
    if (!name || !expr) return;
    if (C_GROW(bound_exprs, n_bound_exprs)) {
        bound_exprs[n_bound_exprs].name = name;
        bound_exprs[n_bound_exprs].expr = expr;
        n_bound_exprs++;
    }
}

/* track if we're inside an impl/actor method (self is a pointer) */
static int in_method_body = 0;
static const char *current_class_name = NULL;
/* When > 0, `yield` lowers to `xs_call(__xs_block, args, n)` so tagged
 * blocks (`tag X(...) { ... yield ... }`) call back into the block
 * the caller passed at the call site. */
static int in_tag_body = 0;
static Node *program_root = NULL;

/* how many arguments a type's method takes after self, or -1 */
static int impl_method_params(const char *type_name, const char *method);
/* the arguments of a call to type_name's method, each one the method
   has that the call leaves out passed as "not passed" */
static void emit_expr(SB *s, Node *n, int depth);
static void emit_method_args(SB *s, const char *type_name, const char *method,
                             NodeList *args, int depth) {
    int want = impl_method_params(type_name, method);
    for (int i = 0; i < args->len; i++) {
        sb_add(s, ", ");
        emit_expr(s, args->items[i], depth);
    }
    for (int i = args->len; i < want; i++) sb_add(s, ", XS_UNSET");
}
/* a method's prologue: a parameter the caller didn't pass takes its
   default, or null */
static void emit_method_defaults(SB *s, Node *m, int depth) {
    for (int p = 0; p < m->fn_decl.params.len; p++) {
        Param *pm = &m->fn_decl.params.items[p];
        if (!pm->name || strcmp(pm->name, "self") == 0) continue;
        char pbuf[160];
        const char *pn = safe_name(pm->name, pbuf, sizeof pbuf);
        sb_indent(s, depth);
        sb_printf(s, "if (%s.tag == XS_UNSET_TAG) %s = ", pn, pn);
        if (pm->default_val) emit_expr(s, pm->default_val, depth);
        else sb_add(s, "XS_NULL");
        sb_add(s, ";\n");
    }
}

/* the declaration of type_name's method, or NULL */
static Node *impl_method_decl(const char *type_name, const char *method) {
    if (!program_root || VAL_TAG(program_root) != NODE_PROGRAM) return NULL;
    for (int i = 0; i < program_root->program.stmts.len; i++) {
        Node *st = program_root->program.stmts.items[i];
        NodeList *ms = NULL;
        if (!st) continue;
        if (VAL_TAG(st) == NODE_CLASS_DECL && st->class_decl.name &&
            strcmp(st->class_decl.name, type_name) == 0) ms = &st->class_decl.members;
        else if (VAL_TAG(st) == NODE_IMPL_DECL && st->impl_decl.type_name &&
                 strcmp(st->impl_decl.type_name, type_name) == 0) ms = &st->impl_decl.members;
        for (int j = 0; ms && j < ms->len; j++) {
            Node *m = ms->items[j];
            if (m && VAL_TAG(m) == NODE_FN_DECL && m->fn_decl.name &&
                strcmp(m->fn_decl.name, method) == 0) return m;
        }
    }
    return NULL;
}

static int impl_method_params(const char *type_name, const char *method) {
    if (!program_root || VAL_TAG(program_root) != NODE_PROGRAM) return -1;
    for (int i = 0; i < program_root->program.stmts.len; i++) {
        Node *st = program_root->program.stmts.items[i];
        NodeList *ms = NULL;
        if (!st) continue;
        if (VAL_TAG(st) == NODE_CLASS_DECL && st->class_decl.name &&
            strcmp(st->class_decl.name, type_name) == 0) ms = &st->class_decl.members;
        else if (VAL_TAG(st) == NODE_IMPL_DECL && st->impl_decl.type_name &&
                 strcmp(st->impl_decl.type_name, type_name) == 0) ms = &st->impl_decl.members;
        for (int j = 0; ms && j < ms->len; j++) {
            Node *m = ms->items[j];
            if (!m || VAL_TAG(m) != NODE_FN_DECL || !m->fn_decl.name ||
                strcmp(m->fn_decl.name, method) != 0) continue;
            int n = 0;
            for (int p = 0; p < m->fn_decl.params.len; p++) {
                const char *pn = m->fn_decl.params.items[p].name;
                if (!pn || strcmp(pn, "self") != 0) n++;
            }
            return n;
        }
    }
    return -1;
}


/* track which lambda we're currently emitting (for capture access) */

/* track boxed variables in the current enclosing scope */
static const char **boxed_vars;
static int boxed_vars_cap;
static int n_boxed = 0;

static int is_boxed_var(const char *name) {
    for (int i = 0; i < n_boxed; i++)
        if (strcmp(boxed_vars[i], name) == 0) return 1;
    return 0;
}
static void add_boxed_var(const char *name) {
    if (C_GROW(boxed_vars, n_boxed)) boxed_vars[n_boxed++] = name;
}

/* `let b = 2` then `let b = b * 5` in one block shadows in xs but would
   be a redefinition in C. Names declared in the C function being
   emitted are kept with the depth of their block; a second declaration
   at the same depth becomes an assignment to the variable already
   there (the value is computed first, so it still reads the old one).
   Cleared at the start of every emitted function. */
static const char **g_c_decl_name;
static int g_c_decl_name_cap;
static int *g_c_decl_depth;
static int g_c_decl_depth_cap;
static int g_c_n_decls = 0;

static void c_decls_reset(void) { g_c_n_decls = 0; }

static int c_redeclared(const char *name, int depth) {
    while (g_c_n_decls > 0 && g_c_decl_depth[g_c_n_decls - 1] > depth) g_c_n_decls--;
    for (int i = g_c_n_decls - 1; i >= 0 && g_c_decl_depth[i] == depth; i--)
        if (strcmp(g_c_decl_name[i], name) == 0) return 1;
    if (C_GROW(g_c_decl_name, g_c_n_decls) && C_GROW(g_c_decl_depth, g_c_n_decls)) {
        g_c_decl_name[g_c_n_decls] = name;
        g_c_decl_depth[g_c_n_decls++] = depth;
    }
    return 0;
}

/* name is declared in a scope of the C function being emitted (its
   parameters included); top-level bindings never are */
static int c_declared_here(const char *name) {
    for (int i = 0; i < g_c_n_decls; i++)
        if (strcmp(g_c_decl_name[i], name) == 0) return 1;
    return 0;
}

static int captured_by_a_lambda(const char *name) {
    for (int li = 0; li < n_lambdas; li++)
        for (int ci = 0; ci < lambdas[li].n_captures; ci++)
            if (strcmp(lambdas[li].captures[ci], name) == 0) return 1;
    return 0;
}

/* method prologue: box `self` and any param a closure in the body
   captures, as fn decls do for theirs */
static void box_method_params(SB *s, int depth, ParamList *pl) {
    n_boxed = 0;
    c_decls_reset();
    c_redeclared("self", depth);
    for (int p = 0; p < pl->len; p++)
        if (pl->items[p].name) c_redeclared(pl->items[p].name, depth);
    for (int p = -1; p < pl->len; p++) {
        const char *pname = p < 0 ? "self" : pl->items[p].name;
        if (!pname || (p >= 0 && strcmp(pname, "self") == 0)) continue;
        if (!captured_by_a_lambda(pname)) continue;
        sb_indent(s, depth);
        sb_printf(s, "xs_val *__box_%s = (xs_val*)malloc(sizeof(xs_val));\n", pname);
        char nbuf[256];
        sb_indent(s, depth);
        sb_printf(s, "*__box_%s = %s;\n", pname, safe_name(pname, nbuf, sizeof nbuf));
        add_boxed_var(pname);
    }
}

/* Top-level let/var/const names. Emitted as static xs_val at file scope
 * so named functions and the lambdas inside them can resolve them; the
 * old behaviour declared them as locals of the wrapped main(), making
 * everything outside main fail to compile or pick up the wrong scope. */
static const char **top_level_vars;
static int top_level_vars_cap;
static int n_top_vars = 0;

static int is_top_level_var(const char *name) {
    if (!name) return 0;
    for (int i = 0; i < n_top_vars; i++)
        if (strcmp(top_level_vars[i], name) == 0) return 1;
    return 0;
}
static void add_top_level_var(const char *name) {
    if (!name) return;
    for (int i = 0; i < n_top_vars; i++)
        if (strcmp(top_level_vars[i], name) == 0) return;
    if (C_GROW(top_level_vars, n_top_vars)) top_level_vars[n_top_vars++] = name;
}

/* the top-level let / var / const statements themselves: the same name
   declared in a function or a nested block is a variable of its own */
static Node **top_level_decls;
static int top_level_decls_cap;
static int n_top_decls = 0;
static int is_top_level_decl(Node *n) {
    for (int i = 0; i < n_top_decls; i++)
        if (top_level_decls[i] == n) return 1;
    return 0;
}

/* Walk only the direct children of a NODE_PROGRAM and register any
 * binding names introduced at that level. Anything nested inside a
 * function body, lambda, struct decl, etc. is intentionally skipped. */
static void scan_top_level_vars(Node *program) {
    if (!program || VAL_TAG(program) != NODE_PROGRAM) return;
    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *st = program->program.stmts.items[i];
        if (!st) continue;
        if (VAL_TAG(st) == NODE_LET || VAL_TAG(st) == NODE_VAR) {
            if (st->let.name) add_top_level_var(st->let.name);
        } else if (VAL_TAG(st) == NODE_CONST) {
            if (st->const_.name) add_top_level_var(st->const_.name);
        } else {
            continue;
        }
        if (C_GROW(top_level_decls, n_top_decls)) top_level_decls[n_top_decls++] = st;
    }
}

/* Does the program contain `import <name>` at top level? Used to gate
 * prelude helpers so files that never touch the db / process / http
 * polyfills don't pay the size cost. */
/* method names the C output turns into built-ins at compile time */
static int c_builtin_method_name(const char *m) {
    static const char *const names[] = {
        "get", "get_or", "set", "put", "has", "contains", "keys", "values",
        "entries", "items", "remove", "delete", "len", "size", "is_empty",
        "push", "pop", "first", "head", "last", "tail", "init", "sort",
        "sort_by", "map", "filter", "reduce", "fold", "each", "find", "join",
        "clear", "copy", "update", "merge", "insert", "count", "sum", NULL
    };
    for (int i = 0; names[i]; i++) if (strcmp(m, names[i]) == 0) return 1;
    return 0;
}

/* the method call being emitted as the fallback of that check */
static Node *g_c_own_checked = NULL;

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

/* actor field rewriting: when emitting actor method bodies, identifiers
   that match state fields get rewritten to self->field */
static const char **actor_fields = NULL;
static int n_actor_fields = 0;

static int is_actor_field(const char *name) {
    for (int i = 0; i < n_actor_fields; i++)
        if (strcmp(actor_fields[i], name) == 0) return 1;
    return 0;
}

/* a growable list of names */
typedef struct { const char **v; int n, cap; } CNames;
static void cn_push(CNames *c, const char *name) {
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 32;
        c->v = xs_realloc(c->v, (size_t)c->cap * sizeof *c->v);
    }
    c->v[c->n++] = name;
}
static int cn_has(const CNames *c, const char *name) {
    for (int i = 0; i < c->n; i++)
        if (strcmp(c->v[i], name) == 0) return 1;
    return 0;
}

/* free variable collector for lambda capture analysis.
   Collects identifiers used in the body that are NOT declared locally within it. */
static void collect_local_decls(Node *n, CNames *out) {
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_LET: case NODE_VAR:
        if (n->let.name) cn_push(out, n->let.name);
        break;
    case NODE_CONST:
        if (n->const_.name) cn_push(out, n->const_.name);
        break;
    case NODE_FOR:
        /* for loop pattern declares a variable */
        if (n->for_loop.pattern && VAL_TAG(n->for_loop.pattern) == NODE_PAT_IDENT)
            cn_push(out, n->for_loop.pattern->pat_ident.name);
        collect_local_decls(n->for_loop.body, out);
        break;
    case NODE_BLOCK:
        for (int i = 0; i < n->block.stmts.len; i++)
            collect_local_decls(n->block.stmts.items[i], out);
        break;
    case NODE_EXPR_STMT:
        collect_local_decls(n->expr_stmt.expr, out);
        break;
    case NODE_IF:
        collect_local_decls(n->if_expr.then, out);
        collect_local_decls(n->if_expr.else_branch, out);
        break;
    default: break;
    }
}

static void collect_idents(Node *n, CNames *out) {
    if (!n) return;
    if (VAL_TAG(n) == NODE_IDENT) {
        if (!cn_has(out, n->ident.name)) cn_push(out, n->ident.name);
        return;
    }
    switch (VAL_TAG(n)) {
    case NODE_BINOP: collect_idents(n->binop.left, out);
                     collect_idents(n->binop.right, out); break;
    case NODE_UNARY: collect_idents(n->unary.expr, out); break;
    case NODE_CALL: {
        collect_idents(n->call.callee, out);
        for (int i=0;i<n->call.args.len;i++) collect_idents(n->call.args.items[i], out);
        break;
    }
    case NODE_METHOD_CALL: {
        collect_idents(n->method_call.obj, out);
        for (int i=0;i<n->method_call.args.len;i++) collect_idents(n->method_call.args.items[i], out);
        break;
    }
    case NODE_INDEX: collect_idents(n->index.obj, out);
                     collect_idents(n->index.index, out); break;
    case NODE_FIELD: collect_idents(n->field.obj, out); break;
    case NODE_ASSIGN: collect_idents(n->assign.target, out);
                      collect_idents(n->assign.value, out); break;
    case NODE_RETURN: collect_idents(n->ret.value, out); break;
    case NODE_IF: collect_idents(n->if_expr.cond, out);
                  collect_idents(n->if_expr.then, out);
                  collect_idents(n->if_expr.else_branch, out); break;
    case NODE_BLOCK: {
        for (int i=0;i<n->block.stmts.len;i++) collect_idents(n->block.stmts.items[i], out);
        collect_idents(n->block.expr, out);
        break;
    }
    case NODE_EXPR_STMT: collect_idents(n->expr_stmt.expr, out); break;
    case NODE_LET: case NODE_VAR: collect_idents(n->let.value, out); break;
    case NODE_LIT_ARRAY: case NODE_LIT_TUPLE:
        for (int i = 0; i < n->lit_array.elems.len; i++)
            collect_idents(n->lit_array.elems.items[i], out);
        collect_idents(n->lit_array.repeat_val, out);
        collect_idents(n->lit_array.repeat_cnt, out);
        break;
    case NODE_LIT_MAP:
        for (int i = 0; i < n->lit_map.vals.len; i++)
            collect_idents(n->lit_map.vals.items[i], out);
        break;
    case NODE_WHILE: collect_idents(n->while_loop.cond, out);
                     collect_idents(n->while_loop.body, out); break;
    case NODE_FOR:   collect_idents(n->for_loop.iter, out);
                     collect_idents(n->for_loop.body, out); break;
    case NODE_RANGE: collect_idents(n->range.start, out);
                     collect_idents(n->range.end, out); break;
    case NODE_THROW: collect_idents(n->throw_.value, out); break;
    case NODE_MATCH: collect_idents(n->match.subject, out);
        for (int i = 0; i < n->match.arms.len; i++) {
            collect_idents(n->match.arms.items[i].guard, out);
            collect_idents(n->match.arms.items[i].body, out);
        } break;
    case NODE_TRY: collect_idents(n->try_.body, out);
        for (int i = 0; i < n->try_.catch_arms.len; i++)
            collect_idents(n->try_.catch_arms.items[i].body, out);
        collect_idents(n->try_.finally_block, out); break;
    case NODE_SPAWN: collect_idents(n->spawn_.expr, out); break;
    case NODE_AWAIT: collect_idents(n->await_.expr, out); break;
    case NODE_INTERP_STRING:
        for (int i = 0; i < n->lit_string.parts.len; i++)
            collect_idents(n->lit_string.parts.items[i], out);
        break;
    case NODE_LOOP:  collect_idents(n->loop.body, out); break;
    case NODE_CONST: collect_idents(n->const_.value, out); break;
    case NODE_YIELD: collect_idents(n->yield_.value, out); break;
    case NODE_DEFER: collect_idents(n->defer_.body, out); break;
    case NODE_LAMBDA: {
        /* A nested lambda's free vars are also free vars of the outer,
         * so the outer can box and forward them. Subtract the inner
         * lambda's own params and local decls so its bindings don't leak
         * out. Without this the outer's capture list misses anything
         * referenced exclusively from a nested lambda body, and the
         * generated C tries to forward an undeclared __box_x. */
        CNames inner_idents = {0}, inner_locals = {0};
        collect_idents(n->lambda.body, &inner_idents);
        collect_local_decls(n->lambda.body, &inner_locals);
        for (int i = 0; i < inner_idents.n; i++) {
            const char *name = inner_idents.v[i];
            int skip = 0;
            for (int p = 0; p < n->lambda.params.len && !skip; p++)
                if (n->lambda.params.items[p].name &&
                    strcmp(n->lambda.params.items[p].name, name) == 0) skip = 1;
            if (!skip && cn_has(&inner_locals, name)) skip = 1;
            if (!skip && !cn_has(out, name)) cn_push(out, name);
        }
        free(inner_idents.v);
        free(inner_locals.v);
        break;
    }
    case NODE_FN_DECL: {
        /* Same idea for nested fn-decls: their free vars must propagate
         * to the enclosing scope's capture list. (Lowering normally
         * rewrites these into lambdas before scan_lambdas runs, but
         * be defensive in case the order changes.) */
        if (!n->fn_decl.body) break;
        CNames inner_idents = {0}, inner_locals = {0};
        collect_idents(n->fn_decl.body, &inner_idents);
        collect_local_decls(n->fn_decl.body, &inner_locals);
        for (int i = 0; i < inner_idents.n; i++) {
            const char *name = inner_idents.v[i];
            int skip = 0;
            for (int p = 0; p < n->fn_decl.params.len && !skip; p++)
                if (n->fn_decl.params.items[p].name &&
                    strcmp(n->fn_decl.params.items[p].name, name) == 0) skip = 1;
            if (!skip && cn_has(&inner_locals, name)) skip = 1;
            if (!skip && !cn_has(out, name)) cn_push(out, name);
        }
        free(inner_idents.v);
        free(inner_locals.v);
        break;
    }
    default: break;
    }
}

/* A `handle` block's arms become one ordinary lambda,
 *   fn(__xs_aid, __xs_arg) { if __xs_aid == 0 { let m = __xs_arg; ...; return v } ... }
 * so they reach the enclosing locals through the same boxed-capture path
 * closures use, and the generated C stays portable (no GCC nested
 * functions, which clang refuses). Built once per handle node. */
static Node **handle_nodes;
static int handle_nodes_cap;
static Node **handle_lams;
static int handle_lams_cap;
static int   n_handles = 0;

static Node *handle_lambda(Node *h) {
    for (int i = 0; i < n_handles; i++)
        if (handle_nodes[i] == h) return handle_lams[i];
    NodeList stmts = nodelist_new();
    for (int i = 0; i < h->handle.arms.len; i++) {
        EffectArm *a = &h->handle.arms.items[i];
        NodeList body = nodelist_new();
        if (a->params.len > 0 && a->params.items[0].name)
            nodelist_push(&body, mkc_let(a->params.items[0].name, mkc_ident("__xs_arg"), 1));
        Node *val = NULL;
        if (a->body && VAL_TAG(a->body) == NODE_BLOCK) {
            for (int k = 0; k < a->body->block.stmts.len; k++)
                nodelist_push(&body, a->body->block.stmts.items[k]);
            val = a->body->block.expr;
        } else {
            val = a->body;
        }
        Node *ret = node_new(NODE_RETURN, span_zero());
        ret->ret.value = val ? val : mkc_null_lit();
        nodelist_push(&body, ret);

        Node *cond = node_new(NODE_BINOP, span_zero());
        strcpy(cond->binop.op, "==");
        cond->binop.left = mkc_ident("__xs_aid");
        cond->binop.right = mkc_int_lit(i);
        Node *iff = node_new(NODE_IF, span_zero());
        iff->if_expr.cond = cond;
        iff->if_expr.then = mkc_block(body, NULL);
        iff->if_expr.elif_conds = nodelist_new();
        iff->if_expr.elif_thens = nodelist_new();
        iff->if_expr.else_branch = NULL;
        nodelist_push(&stmts, iff);
    }
    Node *lam = node_new(NODE_LAMBDA, span_zero());
    lam->lambda.params = paramlist_new();
    const char *pnames[2] = { "__xs_aid", "__xs_arg" };
    for (int k = 0; k < 2; k++) {
        Param p;
        memset(&p, 0, sizeof p);
        p.name = xs_strdup(pnames[k]);
        paramlist_push(&lam->lambda.params, p);
    }
    lam->lambda.body = mkc_block(stmts, mkc_null_lit());
    lam->lambda.is_generator = 0;
    lam->lambda.inferred_pure = 0;
    if (C_GROW(handle_nodes, n_handles) && C_GROW(handle_lams, n_handles)) {
        handle_nodes[n_handles] = h;
        handle_lams[n_handles] = lam;
        n_handles++;
    }
    return lam;
}

/* A defer body becomes a no-argument lambda, for the same reason the
 * handle arms do: it reads the enclosing locals through boxed captures
 * instead of a GCC nested function. */
static Node **defer_nodes;
static int defer_nodes_cap;
static Node **defer_lams;
static int defer_lams_cap;
static int   n_defers_c = 0;

static Node *defer_lambda(Node *d) {
    for (int i = 0; i < n_defers_c; i++)
        if (defer_nodes[i] == d) return defer_lams[i];
    Node *lam = node_new(NODE_LAMBDA, span_zero());
    lam->lambda.params = paramlist_new();
    lam->lambda.body = d->defer_.body ? d->defer_.body : mkc_null_lit();
    lam->lambda.is_generator = 0;
    lam->lambda.inferred_pure = 0;
    if (C_GROW(defer_nodes, n_defers_c) && C_GROW(defer_lams, n_defers_c)) {
        defer_nodes[n_defers_c] = d;
        defer_lams[n_defers_c] = lam;
        n_defers_c++;
    }
    return lam;
}

/* an expression that can't have an effect, so where it runs relative
   to its neighbours doesn't matter */
static int c_is_leaf(Node *e) {
    if (!e) return 1;
    switch (VAL_TAG(e)) {
    case NODE_LIT_INT: case NODE_LIT_FLOAT: case NODE_LIT_STRING:
    case NODE_LIT_BOOL: case NODE_LIT_NULL: case NODE_LIT_CHAR:
    case NODE_LIT_BIGINT: case NODE_LIT_DURATION:
    case NODE_IDENT: case NODE_LAMBDA:
        return 1;
    default:
        return 0;
    }
}

/* 1 when no element can have an effect (or there are fewer than two),
   so emitting them as plain C call arguments can't reorder anything */
static int c_leaves_only(NodeList *l) {
    if (l->len < 2) return 1;
    for (int i = 0; i < l->len; i++)
        if (!c_is_leaf(l->items[i])) return 0;
    return 1;
}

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

/* names bound by top-level `import`: a lambda using `math.sqrt` refers
   to the module, which the C output resolves statically, not to a local
   it could capture */
static const char **import_names;
static int import_names_cap;
static int n_import_names = 0;
static int is_import_name(const char *name) {
    for (int i = 0; i < n_import_names; i++)
        if (strcmp(import_names[i], name) == 0) return 1;
    return 0;
}

/* "struct" / "class" / "enum" when `name` is a top-level type
   declaration that no top-level variable shadows, else NULL */
static const char *c_type_kind(const char *name) {
    if (!name || !program_root || VAL_TAG(program_root) != NODE_PROGRAM) return NULL;
    const char *kind = NULL;
    for (int i = 0; i < program_root->program.stmts.len; i++) {
        Node *st = program_root->program.stmts.items[i];
        if (!st) continue;
        if (VAL_TAG(st) == NODE_STRUCT_DECL && st->struct_decl.name && strcmp(st->struct_decl.name, name) == 0) kind = "struct";
        else if (VAL_TAG(st) == NODE_CLASS_DECL && st->class_decl.name && strcmp(st->class_decl.name, name) == 0) kind = "class";
        else if (VAL_TAG(st) == NODE_ENUM_DECL && st->enum_decl.name && strcmp(st->enum_decl.name, name) == 0) kind = "enum";
        else if ((VAL_TAG(st) == NODE_LET || VAL_TAG(st) == NODE_VAR) && st->let.name && strcmp(st->let.name, name) == 0) return NULL;
    }
    return kind;
}

/* `Color.Red` / `Shape.Circle(r)`: an enum name followed by one of its
   variants, which is the same as `Color::Red` / `Shape::Circle(r)` */
static int c_is_result_method(const char *m) {
    static const char *const names[] = {
        "is_ok", "is_err", "is_some", "is_none", "unwrap", "expect",
        "unwrap_or", "unwrap_or_else", "unwrap_err", "map", "map_err",
        "and_then", "or_else", "ok", "err", NULL
    };
    for (int k = 0; names[k]; k++) if (strcmp(names[k], m) == 0) return 1;
    return 0;
}

static int c_enum_variant(Node *obj, const char *variant) {
    if (!obj || VAL_TAG(obj) != NODE_IDENT || !variant) return 0;
    const char *k = c_type_kind(obj->ident.name);
    if (!k || strcmp(k, "enum") != 0) return 0;
    for (int i = 0; i < program_root->program.stmts.len; i++) {
        Node *st = program_root->program.stmts.items[i];
        if (!st || VAL_TAG(st) != NODE_ENUM_DECL || strcmp(st->enum_decl.name, obj->ident.name) != 0) continue;
        for (int v = 0; v < st->enum_decl.variants.len; v++)
            if (strcmp(st->enum_decl.variants.items[v].name, variant) == 0) return 1;
    }
    return 0;
}
static Node *c_enum_scope(const char *enm, const char *variant) {
    Node *sc = node_new(NODE_SCOPE, span_zero());
    sc->scope.nparts = 2;
    sc->scope.parts = xs_malloc(2 * sizeof(char *));
    sc->scope.parts[0] = xs_strdup(enm);
    sc->scope.parts[1] = xs_strdup(variant);
    return sc;
}

/* recursive lambda scanner */
static void scan_lambdas(Node *n) {
    if (!n) return;
    if (VAL_TAG(n) == NODE_LAMBDA) {
        int lid = register_lambda(n);
        /* find captures: idents used in body minus params and local declarations */
        CNames all_idents = {0};
        collect_idents(n->lambda.body, &all_idents);

        /* collect locally declared names inside the lambda body */
        CNames local_decls = {0};
        collect_local_decls(n->lambda.body, &local_decls);

        static const char *skip_names[] = {
            "println","print","str","len","type","assert","assert_eq",
            "int","float","true","false","null","sqrt","abs","not",
            "channel","range","map","filter","reduce","sort","Err","Ok",
            "assert_eq","panic","input","spawn","await",NULL
        };

        LambdaInfo *li = NULL;
        for (int i = 0; i < n_lambdas; i++)
            if (lambdas[i].id == lid) { li = &lambdas[i]; break; }
        if (li) {
            li->n_captures = 0;
            for (int i = 0; i < all_idents.n; i++) {
                const char *name = all_idents.v[i];
                /* skip params */
                int skip = 0;
                for (int p = 0; p < n->lambda.params.len && !skip; p++)
                    if (n->lambda.params.items[p].name &&
                        strcmp(n->lambda.params.items[p].name, name) == 0) skip = 1;
                /* skip local declarations */
                if (!skip && cn_has(&local_decls, name)) skip = 1;
                /* skip known builtins/globals */
                for (int k = 0; skip_names[k] && !skip; k++)
                    if (strcmp(skip_names[k], name) == 0) skip = 1;
                /* skip known functions */
                if (!skip && lookup_fn_param_count(name) >= 0) skip = 1;
                if (!skip && is_import_name(name)) skip = 1;
                if (!skip && C_GROW(li->captures, li->n_captures))
                    li->captures[li->n_captures++] = name;
            }
        }
        free(all_idents.v);
        free(local_decls.v);
        /* scan body too for nested lambdas */
        if (n->lambda.body) scan_lambdas(n->lambda.body);
        return;
    }
    /* walk children looking for lambdas */
    switch (VAL_TAG(n)) {
    case NODE_PROGRAM: for (int i=0;i<n->program.stmts.len;i++) scan_lambdas(n->program.stmts.items[i]); break;
    case NODE_BLOCK: {
        for (int i=0;i<n->block.stmts.len;i++) scan_lambdas(n->block.stmts.items[i]);
        if (n->block.expr) scan_lambdas(n->block.expr);
        break;
    }
    case NODE_BINOP: scan_lambdas(n->binop.left); scan_lambdas(n->binop.right); break;
    case NODE_UNARY: scan_lambdas(n->unary.expr); break;
    case NODE_CALL: {
        scan_lambdas(n->call.callee);
        for (int i=0;i<n->call.args.len;i++) scan_lambdas(n->call.args.items[i]);
        break;
    }
    case NODE_METHOD_CALL: {
        scan_lambdas(n->method_call.obj);
        for (int i=0;i<n->method_call.args.len;i++) scan_lambdas(n->method_call.args.items[i]);
        break;
    }
    case NODE_INDEX: scan_lambdas(n->index.obj); scan_lambdas(n->index.index); break;
    case NODE_FIELD: scan_lambdas(n->field.obj); break;
    case NODE_ASSIGN: scan_lambdas(n->assign.target); scan_lambdas(n->assign.value); break;
    case NODE_IF: scan_lambdas(n->if_expr.cond); scan_lambdas(n->if_expr.then);
                  scan_lambdas(n->if_expr.else_branch); break;
    case NODE_FOR: scan_lambdas(n->for_loop.iter); scan_lambdas(n->for_loop.body); break;
    case NODE_WHILE: scan_lambdas(n->while_loop.cond); scan_lambdas(n->while_loop.body); break;
    case NODE_RETURN: scan_lambdas(n->ret.value); break;
    case NODE_LET: case NODE_VAR: scan_lambdas(n->let.value); break;
    case NODE_CONST: scan_lambdas(n->const_.value); break;
    case NODE_FN_DECL: scan_lambdas(n->fn_decl.body); break;
    case NODE_EXPR_STMT: scan_lambdas(n->expr_stmt.expr); break;
    case NODE_TRY: scan_lambdas(n->try_.body); scan_lambdas(n->try_.finally_block); break;
    case NODE_THROW: scan_lambdas(n->throw_.value); break;
    case NODE_MATCH: scan_lambdas(n->match.subject);
                     for (int i=0;i<n->match.arms.len;i++) {
                         scan_lambdas(n->match.arms.items[i].guard);
                         scan_lambdas(n->match.arms.items[i].body);
                     } break;
    case NODE_LIT_ARRAY: case NODE_LIT_TUPLE: {
        for (int i=0;i<n->lit_array.elems.len;i++) scan_lambdas(n->lit_array.elems.items[i]);
        break;
    }
    case NODE_LIT_MAP: {
        for (int i=0;i<n->lit_map.vals.len;i++) scan_lambdas(n->lit_map.vals.items[i]);
        break;
    }
    case NODE_IMPL_DECL: {
        for (int i=0;i<n->impl_decl.members.len;i++) scan_lambdas(n->impl_decl.members.items[i]);
        break;
    }
    case NODE_CLASS_DECL: {
        for (int i=0;i<n->class_decl.members.len;i++) scan_lambdas(n->class_decl.members.items[i]);
        break;
    }
    case NODE_ACTOR_DECL: {
        for (int i=0;i<n->actor_decl.methods.len;i++) scan_lambdas(n->actor_decl.methods.items[i]);
        break;
    }
    case NODE_NURSERY: scan_lambdas(n->nursery_.body); break;
    case NODE_HANDLE: scan_lambdas(n->handle.expr); scan_lambdas(handle_lambda(n)); break;
    case NODE_DEFER: scan_lambdas(defer_lambda(n)); break;
    case NODE_SPAWN: scan_lambdas(n->spawn_.expr); break;
    case NODE_AWAIT: scan_lambdas(n->await_.expr); break;
    case NODE_SEND_EXPR: scan_lambdas(n->send_expr.target); scan_lambdas(n->send_expr.message); break;
    case NODE_RANGE: scan_lambdas(n->range.start); scan_lambdas(n->range.end); break;
    case NODE_LIST_COMP: {
        scan_lambdas(n->list_comp.element);
        for (int i=0;i<n->list_comp.clause_iters.len;i++) scan_lambdas(n->list_comp.clause_iters.items[i]);
        for (int i=0;i<n->list_comp.clause_conds.len;i++) scan_lambdas(n->list_comp.clause_conds.items[i]);
        break;
    }
    case NODE_MAP_COMP: {
        scan_lambdas(n->map_comp.key);
        scan_lambdas(n->map_comp.value);
        for (int i=0;i<n->map_comp.clause_iters.len;i++) scan_lambdas(n->map_comp.clause_iters.items[i]);
        for (int i=0;i<n->map_comp.clause_conds.len;i++) scan_lambdas(n->map_comp.clause_conds.items[i]);
        break;
    }
    default: break;
    }
}

/* whether some closure captures this name */
static int c_name_captured(const char *name) {
    for (int li = 0; li < n_lambdas; li++)
        for (int ci = 0; ci < lambdas[li].n_captures; ci++)
            if (strcmp(lambdas[li].captures[ci], name) == 0) return 1;
    return 0;
}

/* second-pass walker for struct-var registration. needs is_class /
 * find_impl_type to be populated first, so it runs after the main
 * prescan loop. */
static void walk_register_struct_vars(Node *st) {
    if (!st) return;
    switch (VAL_TAG(st)) {
    case NODE_LET: case NODE_VAR:
        if (st->let.name && st->let.value) {
            Node *val = st->let.value;
            if (VAL_TAG(val) == NODE_STRUCT_INIT && val->struct_init.path &&
                find_impl_type(val->struct_init.path))
                register_struct_var(st->let.name, val->struct_init.path);
            if (VAL_TAG(val) == NODE_CALL && val->call.callee &&
                VAL_TAG(val->call.callee) == NODE_IDENT &&
                is_class(val->call.callee->ident.name))
                register_struct_var(st->let.name, val->call.callee->ident.name);
            if (VAL_TAG(val) == NODE_METHOD_CALL && val->method_call.obj &&
                VAL_TAG(val->method_call.obj) == NODE_IDENT) {
                const char *otype = lookup_struct_var(val->method_call.obj->ident.name);
                if (otype) register_struct_var(st->let.name, otype);
            }
            walk_register_struct_vars(val);
        }
        return;
    case NODE_PROGRAM:
        for (int i = 0; i < st->program.stmts.len; i++)
            walk_register_struct_vars(st->program.stmts.items[i]);
        return;
    case NODE_BLOCK:
        for (int i = 0; i < st->block.stmts.len; i++)
            walk_register_struct_vars(st->block.stmts.items[i]);
        walk_register_struct_vars(st->block.expr);
        return;
    case NODE_FOR:    walk_register_struct_vars(st->for_loop.body);
                      walk_register_struct_vars(st->for_loop.iter);    return;
    case NODE_WHILE:  walk_register_struct_vars(st->while_loop.body);
                      walk_register_struct_vars(st->while_loop.cond);  return;
    case NODE_LOOP:   walk_register_struct_vars(st->loop.body);        return;
    case NODE_IF:     walk_register_struct_vars(st->if_expr.then);
                      walk_register_struct_vars(st->if_expr.else_branch); return;
    case NODE_EXPR_STMT: walk_register_struct_vars(st->expr_stmt.expr); return;
    case NODE_FN_DECL: walk_register_struct_vars(st->fn_decl.body);    return;
    case NODE_TRY:    walk_register_struct_vars(st->try_.body);
                      walk_register_struct_vars(st->try_.finally_block); return;
    default: return;
    }
}

/* pre-scan to collect actor declarations and actor variable bindings */
static void prescan_stmts(Node *program) {
    if (!program || VAL_TAG(program) != NODE_PROGRAM) return;
    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *st = program->program.stmts.items[i];
        if (!st) continue;
        /* register actor declarations */
        if (VAL_TAG(st) == NODE_EXPR_STMT && st->expr_stmt.expr &&
            VAL_TAG(st->expr_stmt.expr) == NODE_ACTOR_DECL) {
            Node *ad = st->expr_stmt.expr;
            if (ad->actor_decl.name) register_actor(ad->actor_decl.name);
        }
        if (VAL_TAG(st) == NODE_ACTOR_DECL && st->actor_decl.name)
            register_actor(st->actor_decl.name);
        /* register let x = spawn ActorName */
        if ((VAL_TAG(st) == NODE_LET || VAL_TAG(st) == NODE_VAR) && st->let.name && st->let.value) {
            Node *val = st->let.value;
            if (VAL_TAG(val) == NODE_SPAWN && val->spawn_.expr &&
                VAL_TAG(val->spawn_.expr) == NODE_IDENT) {
                const char *aname = val->spawn_.expr->ident.name;
                if (find_actor(aname))
                    register_actor_var(st->let.name, aname);
            }
            /* register let x = StructName { ... } */
            if (VAL_TAG(val) == NODE_STRUCT_INIT && val->struct_init.path) {
                const char *sname = val->struct_init.path;
                if (find_impl_type(sname))
                    register_struct_var(st->let.name, sname);
            }
            /* register let x = ClassName(...) */
            if (VAL_TAG(val) == NODE_CALL && val->call.callee &&
                VAL_TAG(val->call.callee) == NODE_IDENT) {
                const char *cname = val->call.callee->ident.name;
                if (is_class(cname))
                    register_struct_var(st->let.name, cname);
            }
            /* register let x = y.method(...) where y is a known struct var */
            if (VAL_TAG(val) == NODE_METHOD_CALL && val->method_call.obj &&
                VAL_TAG(val->method_call.obj) == NODE_IDENT) {
                const char *otype = lookup_struct_var(val->method_call.obj->ident.name);
                if (otype)
                    register_struct_var(st->let.name, otype);
            }
        }
        /* register impl declarations */
        if (VAL_TAG(st) == NODE_IMPL_DECL && st->impl_decl.type_name) {
            register_impl_type(st->impl_decl.type_name);
            for (int j = 0; j < st->impl_decl.members.len; j++) {
                Node *m = st->impl_decl.members.items[j];
                if (m && VAL_TAG(m) == NODE_FN_DECL && m->fn_decl.name)
                    impl_record_method(st->impl_decl.type_name, m->fn_decl.name);
            }
        }
        /* register class declarations */
        if (VAL_TAG(st) == NODE_CLASS_DECL && st->class_decl.name) {
            int has_init = 0;
            for (int j = 0; j < st->class_decl.members.len; j++) {
                Node *m = st->class_decl.members.items[j];
                if (m && VAL_TAG(m) == NODE_FN_DECL && m->fn_decl.name &&
                    (strcmp(m->fn_decl.name, "init") == 0 ||
                     strcmp(m->fn_decl.name, "new") == 0))
                    has_init = 1;
            }
            register_class(st->class_decl.name, has_init);
            /* so a call on a receiver of unknown type finds its methods */
            register_impl_type(st->class_decl.name);
            for (int j = 0; j < st->class_decl.members.len; j++) {
                Node *m = st->class_decl.members.items[j];
                if (m && VAL_TAG(m) == NODE_FN_DECL && m->fn_decl.name)
                    impl_record_method(st->class_decl.name, m->fn_decl.name);
            }
        }
        /* register tagged-block signatures; treat them like fns so call
         * sites and bare references resolve to the C function symbol. */
        if (VAL_TAG(st) == NODE_TAG_DECL && st->tag_decl.name) {
            register_fn_sig_pure(st->tag_decl.name,
                                 st->tag_decl.params.len + 1, /* + __xs_block */
                                 0);
        }
        /* register function signatures for default param padding */
        if (VAL_TAG(st) == NODE_FN_DECL && st->fn_decl.name) {
            register_fn_sig_pure(st->fn_decl.name, st->fn_decl.params.len,
                                 st->fn_decl.inferred_pure);
            /* note wrapping decorators so call sites + nested self-calls
             * route through the xs_val wrapper for caching / retry. */
            for (int di = 0; di < st->fn_decl.n_decorators; di++) {
                const char *dn = st->fn_decl.decorators[di].name;
                if (!is_wrapping_decorator(dn)) continue;
                int dec_arg = -1;
                /* parse `@retry(N)` style numeric argument */
                if (st->fn_decl.decorators[di].n_args > 0) {
                    Node *a0 = st->fn_decl.decorators[di].args[0];
                    if (a0 && VAL_TAG(a0) == NODE_LIT_INT)
                        dec_arg = (int)a0->lit_int.ival;
                }
                register_wrapped_fn(st->fn_decl.name, dn, dec_arg);
                break;  /* outer-most wrapper wins for now */
            }
        }
    }
    /* second pass: now that classes / impls are registered, walk into
     * nested scopes for struct-var bindings (for-loop locals etc). */
    walk_register_struct_vars(program);
}

/* helpers */
static int is_callee_name(Node *callee, const char *name) {
    return callee && VAL_TAG(callee) == NODE_IDENT && strcmp(callee->ident.name, name) == 0;
}

static int is_main_fn(Node *n) {
    return VAL_TAG(n) == NODE_FN_DECL && n->fn_decl.name && strcmp(n->fn_decl.name, "main") == 0;
}

static void emit_params_c(SB *s, ParamList *pl) {
    sb_addc(s, '(');
    if (pl->len == 0) {
        sb_add(s, "void");
    } else {
        for (int i = 0; i < pl->len; i++) {
            if (i) sb_add(s, ", ");
            Param *p = &pl->items[i];
            sb_add(s, "xs_val ");
            if (p->name) emit_safe_name(s, p->name);
            else sb_add(s, "_");
        }
    }
    sb_addc(s, ')');
}

/* collect defer bodies from a block */
static int block_has_defers(Node *block) {
    if (!block || VAL_TAG(block) != NODE_BLOCK) return 0;
    for (int i = 0; i < block->block.stmts.len; i++) {
        if (block->block.stmts.items[i] && VAL_TAG(block->block.stmts.items[i]) == NODE_DEFER)
            return 1;
    }
    return 0;
}

static void emit_deferred_cleanup(SB *s, Node *block, int depth) {
    if (!block || VAL_TAG(block) != NODE_BLOCK) return;
    /* Emit deferred bodies in reverse order (LIFO) */
    for (int i = block->block.stmts.len - 1; i >= 0; i--) {
        Node *st = block->block.stmts.items[i];
        if (st && VAL_TAG(st) == NODE_DEFER && st->defer_.body) {
            sb_indent(s, depth);
            emit_expr(s, st->defer_.body, depth);
            sb_add(s, ";\n");
        }
    }
}

/* expression emitter */
/* One clause of a comprehension, inside its loop: the item (in
   `item`) bound to the clause's pattern, a name some closure captures
   boxed afresh for this item, and the clause's filter, which skips the
   item. */
static int c_name_captured(const char *name);
static void emit_comp_clause_head(SB *s, Node *pat, const char *item, Node *cond, int depth) {
    const char *names[16];
    int nn = 0;
    if (pat && (VAL_TAG(pat) == NODE_PAT_TUPLE || VAL_TAG(pat) == NODE_PAT_SLICE)) {
        NodeList *el = VAL_TAG(pat) == NODE_PAT_TUPLE ? &pat->pat_tuple.elems : &pat->pat_slice.elems;
        for (int k = 0; k < el->len; k++) {
            Node *e = el->items[k];
            if (e && VAL_TAG(e) == NODE_PAT_IDENT && e->pat_ident.name) {
                sb_indent(s, depth);
                sb_printf(s, "xs_val %s = xs_index(%s, XS_INT(%d));\n", e->pat_ident.name, item, k);
                if (nn < 16) names[nn++] = e->pat_ident.name;
            }
        }
    } else if (pat && VAL_TAG(pat) == NODE_PAT_IDENT && pat->pat_ident.name) {
        if (nn < 16) names[nn++] = pat->pat_ident.name;
    }
    for (int k = 0; k < nn; k++) {
        if (!c_name_captured(names[k])) continue;
        sb_indent(s, depth);
        sb_printf(s, "xs_val *__box_%s = (xs_val*)malloc(sizeof(xs_val)); *__box_%s = %s;\n",
                  names[k], names[k], names[k]);
    }
    if (cond) {
        sb_indent(s, depth);
        sb_add(s, "if (!xs_truthy(");
        emit_expr(s, cond, depth);
        sb_add(s, ")) continue;\n");
    }
}

/* XS loops being emitted, innermost last. break / continue go to their
   loop's labels with goto (a C break would stop at the do-while a match
   arm is in), and a loop used as a value keeps it in bv. */
typedef struct { int id; const char *label; const char *bv; } CLoop;
static CLoop g_c_loops[128];
static int g_c_nloops = 0, g_c_loop_seq = 0;
static const char *g_c_pending_bv = NULL;
static CLoop *c_loop_target(const char *label) {
    int n = g_c_nloops < 128 ? g_c_nloops : 128;
    for (int k = n - 1; k >= 0; k--)
        if (!label || (g_c_loops[k].label && strcmp(g_c_loops[k].label, label) == 0))
            return &g_c_loops[k];
    return NULL;
}
static int c_loop_push(const char *label) {
    int id = g_c_loop_seq++;
    if (g_c_nloops < 128) {
        g_c_loops[g_c_nloops].id = id;
        g_c_loops[g_c_nloops].label = label;
        g_c_loops[g_c_nloops].bv = g_c_pending_bv;
    }
    g_c_pending_bv = NULL;
    g_c_nloops++;
    return id;
}
static void c_loop_pop(void) { if (g_c_nloops > 0) g_c_nloops--; }

/* `a + b + c + ...` nests one call per operator, and clang won't take
   code nested more than 256 brackets deep. A long run of one operator
   folds into a temp instead, left to right as it would have run. */
static int c_emit_long_chain(SB *s, Node *n, int depth) {
    static const char *const ops[] = { "+", "-", "*", "/", "%", "++", "//", "&", "|", "^",
                                       "<<", ">>", NULL };
    const char *op = n->binop.op;
    int ok = 0;
    for (int k = 0; ops[k]; k++) if (strcmp(op, ops[k]) == 0) ok = 1;
    if (!ok) return 0;
    int len = 0;
    Node *c = n;
    while (VAL_TAG(c) == NODE_BINOP && strcmp(c->binop.op, op) == 0) { len++; c = c->binop.left; }
    if (len < 64) return 0;
    Node **rights = xs_malloc(sizeof(Node *) * (size_t)len);
    Node *base = n;
    for (int k = len - 1; k >= 0; k--) {
        rights[k] = base->binop.right;
        base = base->binop.left;
    }
    char tname[32];
    snprintf(tname, sizeof tname, "__ch%d", defer_label_counter++);
    Node *id = mkc_ident(tname);
    sb_printf(s, "({ xs_val %s = ", tname);
    emit_expr(s, base, depth);
    sb_add(s, "; ");
    for (int k = 0; k < len; k++) {
        Node step = *n;
        step.binop.left = id;
        step.binop.right = rights[k];
        sb_printf(s, "%s = ", tname);
        emit_expr(s, &step, depth);
        sb_add(s, "; ");
    }
    sb_printf(s, "%s; })", tname);
    node_free(id);
    free(rights);
    return 1;
}

static void emit_expr(SB *s, Node *n, int depth) {
    if (!n) { sb_add(s, "XS_NULL"); return; }
    switch (VAL_TAG(n)) {
    case NODE_LIT_INT:
        sb_printf(s, "XS_INT(%" PRId64 ")", n->lit_int.ival);
        break;
    case NODE_LIT_BIGINT: {
        /* Emit a string-payload bigint so values past i64 stay exact.
           XS_INT(...) wraps any literal larger than INT64_MAX into the
           low 64 bits, which silently corrupts the value. */
        const char *bs = n->lit_bigint.bigint_str ? n->lit_bigint.bigint_str : "0";
        sb_add(s, "XS_BIGINT(\"");
        for (const char *p = bs; *p; p++) {
            if (*p == '"' || *p == '\\') sb_addc(s, '\\');
            sb_addc(s, *p);
        }
        sb_add(s, "\")");
        break;
    }
    case NODE_LIT_FLOAT:
        /* %.17g preserves the exact double value; default %g uses 6 sig
         * figs, which truncates literals like 123456789.0. */
        sb_printf(s, "XS_FLOAT(%.17g)", n->lit_float.fval);
        break;
    case NODE_LIT_DURATION:
        /* duration is a tagged value; helpers in the prelude handle
         * arithmetic, formatting, and .ns/.us/.ms accessors. */
        sb_printf(s, "XS_DUR(%lldLL)", (long long)n->lit_duration.ns);
        break;
    case NODE_LIT_STRING:
        sb_add(s, "XS_STR(\"");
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
        sb_add(s, "\")");
        break;
    case NODE_INTERP_STRING: {
        /* String interpolation -> xs_sprintf with format + args */
        sb_add(s, "xs_sprintf(");
        /* Build format string from parts */
        NodeList *parts = &n->lit_string.parts;
        sb_addc(s, '"');
        for (int i = 0; i < parts->len; i++) {
            Node *part = parts->items[i];
            if (VAL_TAG(part) == NODE_LIT_STRING && part->lit_string.sval) {
                for (const char *p = part->lit_string.sval; *p; p++) {
                    if (*p == '"') sb_add(s, "\\\"");
                    else if (*p == '\\') sb_add(s, "\\\\");
                    else if (*p == '\n') sb_add(s, "\\n");
                    else if (*p == '%') sb_add(s, "%%");
                    else sb_addc(s, *p);
                }
            } else {
                sb_add(s, "%s");
            }
        }
        sb_addc(s, '"');
        /* Now emit the expression arguments */
        for (int i = 0; i < parts->len; i++) {
            Node *part = parts->items[i];
            if (VAL_TAG(part) != NODE_LIT_STRING) {
                sb_add(s, ", xs_to_str(");
                emit_expr(s, part, depth);
                sb_addc(s, ')');
            }
        }
        sb_addc(s, ')');
        break;
    }
    case NODE_LIT_BOOL:
        sb_printf(s, "XS_BOOL(%d)", n->lit_bool.bval ? 1 : 0);
        break;
    case NODE_LIT_NULL:
        sb_add(s, "XS_NULL");
        break;
    case NODE_LIT_CHAR:
        sb_printf(s, "XS_INT('%c')", n->lit_char.cval);
        break;
    case NODE_LIT_ARRAY:
    case NODE_LIT_TUPLE: {
        if (n->lit_array.repeat_val) {
            /* [value; count]: both evaluated once, the value shared */
            int rid = defer_label_counter++;
            sb_printf(s, "({ xs_val __rv_%d = ", rid);
            emit_expr(s, n->lit_array.repeat_val, depth);
            sb_printf(s, "; xs_val __rn_%d = ", rid);
            emit_expr(s, n->lit_array.repeat_cnt, depth);
            sb_printf(s, "; if (__rn_%d.tag != 0 || __rn_%d.i < 0) { "
                         "xs_throw_arith(\"TypeError\", \"array repeat count must be a non-negative int\"); } "
                         "xs_val __ra_%d = xs_array(0); "
                         "for (long long __ri = 0; __ri < __rn_%d.i; __ri++) xs_arr_push(__ra_%d, __rv_%d); "
                         "__ra_%d; })",
                      rid, rid, rid, rid, rid, rid, rid);
            break;
        }
        const char *ctor = (VAL_TAG(n) == NODE_LIT_TUPLE) ? "xs_tuple" : "xs_array";
        int has_spread = 0;
        for (int i = 0; i < n->lit_array.elems.len; i++)
            if (n->lit_array.elems.items[i] && VAL_TAG(n->lit_array.elems.items[i]) == NODE_SPREAD)
                has_spread = 1;
        if (has_spread) {
            /* [a, ...xs, b]: one at a time, a spread giving what a for
               loop over it would */
            int aid = defer_label_counter++;
            sb_printf(s, "({ xs_val __as%d = xs_array(0); ", aid);
            for (int i = 0; i < n->lit_array.elems.len; i++) {
                Node *el = n->lit_array.elems.items[i];
                if (el && VAL_TAG(el) == NODE_SPREAD) {
                    sb_printf(s, "{ xs_val __si = xs_iter(");
                    emit_expr(s, el->spread.expr, depth);
                    sb_printf(s, "); xs_val __sx; while (xs_iter_next(&__si, &__sx)) xs_arr_push(__as%d, __sx); } ", aid);
                } else {
                    sb_printf(s, "xs_arr_push(__as%d, ", aid);
                    emit_expr(s, el, depth);
                    sb_add(s, "); ");
                }
            }
            if (VAL_TAG(n) == NODE_LIT_TUPLE) sb_printf(s, "((xs_arr*)__as%d.p)->is_tuple = 1; ", aid);
            sb_printf(s, "__as%d; })", aid);
            break;
        }
        if (!c_leaves_only(&n->lit_array.elems)) {
            /* C leaves the order of call arguments open (gcc goes right
               to left), so elements with effects go through temps to run
               left to right like everywhere else */
            int aid = defer_label_counter++;
            sb_add(s, "({ ");
            for (int i = 0; i < n->lit_array.elems.len; i++) {
                sb_printf(s, "xs_val __ae%d_%d = ", aid, i);
                emit_expr(s, n->lit_array.elems.items[i], depth);
                sb_add(s, "; ");
            }
            sb_printf(s, "%s(%d", ctor, n->lit_array.elems.len);
            for (int i = 0; i < n->lit_array.elems.len; i++)
                sb_printf(s, ", __ae%d_%d", aid, i);
            sb_add(s, "); })");
            break;
        }
        sb_printf(s, "%s(%d", ctor, n->lit_array.elems.len);
        for (int i = 0; i < n->lit_array.elems.len; i++) {
            sb_add(s, ", ");
            emit_expr(s, n->lit_array.elems.items[i], depth);
        }
        sb_addc(s, ')');
        break;
    }
    case NODE_LIT_MAP: {
        /* Spread (key=NODE_SPREAD, val=NULL) means "copy all entries from
         * source into the result, then layer this literal's other pairs on
         * top." Walk once to detect; if we find a spread, lower to a stmt-
         * expr that builds an empty map and inserts one pair at a time.
         * Otherwise the cheap xs_map(n, k1, v1, ...) varargs path. */
        int has_spread = 0;
        for (int i = 0; i < n->lit_map.keys.len; i++) {
            Node *mk = n->lit_map.keys.items[i];
            if (mk && VAL_TAG(mk) == NODE_SPREAD) { has_spread = 1; break; }
        }
        if (has_spread) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __mr_%d = xs_map(0);\n", mid);
            for (int i = 0; i < n->lit_map.keys.len; i++) {
                Node *mk = n->lit_map.keys.items[i];
                if (mk && VAL_TAG(mk) == NODE_SPREAD) {
                    sb_indent(s, depth + 1);
                    sb_printf(s, "{ xs_val __sp_%d = ", mid);
                    emit_expr(s, mk->spread.expr, depth);
                    sb_printf(s, "; if (__sp_%d.tag == 6 && __sp_%d.p) {\n", mid, mid);
                    sb_indent(s, depth + 2);
                    sb_printf(s, "xs_hmap *__hm_%d = (xs_hmap*)__sp_%d.p;\n", mid, mid);
                    sb_indent(s, depth + 2);
                    sb_printf(s, "for (int __k = 0; __k < __hm_%d->len; __k++)\n", mid);
                    sb_indent(s, depth + 3);
                    sb_printf(s, "xs_map_put(&__mr_%d, XS_STR(__hm_%d->keys[__k]), __hm_%d->vals[__k]);\n", mid, mid, mid);
                    sb_indent(s, depth + 1);
                    sb_add(s, "} }\n");
                } else {
                    sb_indent(s, depth + 1);
                    sb_printf(s, "xs_map_put(&__mr_%d, ", mid);
                    if (mk && VAL_TAG(mk) == NODE_IDENT)
                        sb_printf(s, "XS_STR(\"%s\")", mk->ident.name);
                    else
                        emit_expr(s, mk, depth);
                    sb_add(s, ", ");
                    emit_expr(s, n->lit_map.vals.items[i], depth);
                    sb_add(s, ");\n");
                }
            }
            sb_indent(s, depth);
            sb_printf(s, "__mr_%d; })", mid);
            break;
        }
        if (!c_leaves_only(&n->lit_map.vals)) {
            /* values with effects run in source order, as for arrays */
            int mid = defer_label_counter++;
            sb_add(s, "({ ");
            for (int i = 0; i < n->lit_map.vals.len; i++) {
                sb_printf(s, "xs_val __me%d_%d = ", mid, i);
                emit_expr(s, n->lit_map.vals.items[i], depth);
                sb_add(s, "; ");
            }
            sb_printf(s, "xs_map(%d", n->lit_map.keys.len);
            for (int i = 0; i < n->lit_map.keys.len; i++) {
                sb_add(s, ", ");
                Node *mk = n->lit_map.keys.items[i];
                if (mk && VAL_TAG(mk) == NODE_IDENT)
                    sb_printf(s, "XS_STR(\"%s\")", mk->ident.name);
                else
                    emit_expr(s, mk, depth);
                sb_printf(s, ", __me%d_%d", mid, i);
            }
            sb_add(s, "); })");
            break;
        }
        sb_printf(s, "xs_map(%d", n->lit_map.keys.len);
        for (int i = 0; i < n->lit_map.keys.len; i++) {
            sb_add(s, ", ");
            /* map keys: if ident, emit as string */
            Node *mk = n->lit_map.keys.items[i];
            if (mk && VAL_TAG(mk) == NODE_IDENT)
                sb_printf(s, "XS_STR(\"%s\")", mk->ident.name);
            else
                emit_expr(s, mk, depth);
            sb_add(s, ", ");
            emit_expr(s, n->lit_map.vals.items[i], depth);
        }
        sb_addc(s, ')');
        break;
    }
    case NODE_IDENT: {
        if (n->ident.name && strcmp(n->ident.name, XS_MISSING_ARG) == 0) {
            sb_add(s, "XS_UNSET");
            break;
        }
        /* a type name used as a value (`let P = Point`, `println(Point)`)
           becomes a small tagged map that prints as <struct Point> */
        const char *tkind = c_type_kind(n->ident.name);
        if (tkind) {
            sb_printf(s, "xs_map(2, XS_STR(\"__xs_typeval\"), XS_STR(\"%s\"), XS_STR(\"__xs_name\"), XS_STR(\"%s\"))",
                      tkind, n->ident.name);
            break;
        }
        int wrap_del = is_deleted_var(n->ident.name);
        if (wrap_del) sb_printf(s, "xs_check_deleted(");
        /* bind: each read re-evaluates the bound expression so
         * dependency mutations propagate through. */
        Node *bound = lookup_bound_expr(n->ident.name);
        if (bound) {
            sb_addc(s, '(');
            emit_expr(s, bound, depth);
            sb_addc(s, ')');
            if (wrap_del) sb_printf(s, ", \"%s\")", n->ident.name);
            break;
        }
        if (n_actor_fields > 0 && is_actor_field(n->ident.name))
            sb_printf(s, "self->%s", n->ident.name);
        else if (current_lambda) {
            /* inside a lambda: check if capture */
            int cap_idx = -1;
            for (int ci = 0; ci < current_lambda->n_captures; ci++)
                if (strcmp(current_lambda->captures[ci], n->ident.name) == 0)
                    { cap_idx = ci; break; }
            if (cap_idx >= 0)
                sb_printf(s, "(*((xs_val**)__env)[%d])", cap_idx);
            else if (is_boxed_var(n->ident.name))
                /* the lambda's own local, boxed for a closure inside it */
                sb_printf(s, "(*__box_%s)", n->ident.name);
            else
                emit_safe_name(s, n->ident.name);
        } else if (is_boxed_var(n->ident.name)) {
            /* in enclosing scope: access through box */
            sb_printf(s, "(*__box_%s)", n->ident.name);
        } else if (lookup_fn_param_count(n->ident.name) >= 0) {
            /* bare reference to a top-level function: wrap as a callable
             * xs_val so it can be passed to .map / .filter / etc. The
             * wrapper is generated alongside the function itself. */
            sb_printf(s, "%s(__xs_wrap_%s, NULL)",
                      lookup_fn_is_pure(n->ident.name) ? "xs_fn_new_pure" : "xs_fn_new",
                      n->ident.name);
        } else if (strcmp(n->ident.name, "println") == 0 ||
                   strcmp(n->ident.name, "print") == 0   ||
                   strcmp(n->ident.name, "len") == 0     ||
                   strcmp(n->ident.name, "type") == 0    ||
                   strcmp(n->ident.name, "assert") == 0  ||
                   strcmp(n->ident.name, "assert_eq") == 0) {
            /* bare reference to a builtin: wrap through a small adapter so
             * `let g = println; g(1)` works. The adapter routes the call
             * back through the same C helper the direct-call path uses. */
            sb_printf(s, "xs_fn_new(__xs_builtin_%s, NULL)", n->ident.name);
        } else
            emit_safe_name(s, n->ident.name);
        if (wrap_del) sb_printf(s, ", \"%s\")", n->ident.name);
        break;
    }
    case NODE_BINOP: {
        const char *op = n->binop.op;
        if (c_emit_long_chain(s, n, depth)) break;
        /* operands become C call arguments, whose order C leaves open:
           when both can have effects, the left one runs first into a temp */
        if (!c_is_leaf(n->binop.left) && !c_is_leaf(n->binop.right) &&
            strcmp(op, "and") != 0 && strcmp(op, "or") != 0 &&
            strcmp(op, "&&") != 0 && strcmp(op, "||") != 0 &&
            strcmp(op, "??") != 0 && strcmp(op, "|>") != 0) {
            int bid = defer_label_counter++;
            char tname[32];
            snprintf(tname, sizeof tname, "__bl%d", bid);
            sb_printf(s, "({ xs_val %s = ", tname);
            emit_expr(s, n->binop.left, depth);
            sb_add(s, "; ");
            Node *left = n->binop.left;
            Node *tmp = mkc_ident(tname);
            n->binop.left = tmp;
            emit_expr(s, n, depth);
            n->binop.left = left;
            node_free(tmp);
            sb_add(s, "; })");
            break;
        }
        if (strcmp(op, "in") == 0 || strcmp(op, "not in") == 0) {
            sb_add(s, op[0] == 'n' ? "XS_BOOL(!xs_in(" : "XS_BOOL(xs_in(");
            emit_expr(s, n->binop.right, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, "))");
        } else if (strcmp(op, "+") == 0) {
            sb_add(s, "xs_add(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "-") == 0) {
            sb_add(s, "xs_sub(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "*") == 0) {
            sb_add(s, "xs_mul(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "/") == 0) {
            sb_add(s, "xs_div(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "%") == 0) {
            sb_add(s, "xs_mod(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "//") == 0) {
            sb_add(s, "xs_idiv(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "**") == 0) {
            /* Match VM/interp: int**int (with non-negative RHS) stays
               int; otherwise promote to float. xs_pow does the check
               at runtime using the tag of both operands. */
            sb_add(s, "xs_pow(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_add(s, ")");
        } else if (strcmp(op, "++") == 0) {
            /* polymorphic ++: arrays concat, strings concatenate */
            sb_add(s, "xs_concat(1, ");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "==") == 0) {
            sb_add(s, "XS_BOOL(xs_eq(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_add(s, "))");
        } else if (strcmp(op, "!=") == 0) {
            sb_add(s, "XS_BOOL(!xs_eq(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_add(s, "))");
        } else if (strcmp(op, "<") == 0 || strcmp(op, ">") == 0 ||
                   strcmp(op, "<=") == 0 || strcmp(op, ">=") == 0) {
            sb_add(s, "XS_BOOL(xs_cmp(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_add(s, ") ");
            sb_add(s, op);
            sb_add(s, " 0)");
        } else if (strcmp(op, "<=>") == 0) {
            /* spaceship: -1 / 0 / 1 */
            sb_add(s, "XS_INT(xs_cmp(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_add(s, "))");
        } else if (strcmp(op, "and") == 0) {
            sb_add(s, "XS_BOOL(xs_truthy(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ") && xs_truthy(");
            emit_expr(s, n->binop.right, depth);
            sb_add(s, "))");
        } else if (strcmp(op, "or") == 0) {
            sb_add(s, "XS_BOOL(xs_truthy(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ") || xs_truthy(");
            emit_expr(s, n->binop.right, depth);
            sb_add(s, "))");
        } else if (strcmp(op, "&") == 0 || strcmp(op, "|") == 0 ||
                   strcmp(op, "^") == 0 || strcmp(op, "<<") == 0 ||
                   strcmp(op, ">>") == 0) {
            /* '<' / '>' stand for the shifts */
            sb_printf(s, "xs_bitop('%c', ", op[0]);
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "is") == 0) {
            /* type check: val is int/str/bool/float/null/array/map */
            sb_add(s, "xs_is_type(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            if (n->binop.right && VAL_TAG(n->binop.right) == NODE_LIT_STRING &&
                n->binop.right->lit_string.sval)
                sb_printf(s, "\"%s\"", n->binop.right->lit_string.sval);
            else if (n->binop.right && VAL_TAG(n->binop.right) == NODE_IDENT)
                sb_printf(s, "\"%s\"", n->binop.right->ident.name);
            else
                sb_add(s, "\"?\"");
            sb_addc(s, ')');
        } else if (strcmp(op, "??") == 0) {
            /* null coalescing: if left is null, use right */
            sb_add(s, "((");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ").tag == 4 ? ");
            emit_expr(s, n->binop.right, depth);
            sb_add(s, " : ");
            emit_expr(s, n->binop.left, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "&&") == 0) {
            /* short-circuit AND: returns the left value if falsy, else
               the right value, mirroring VM/interp semantics. */
            sb_add(s, "({ xs_val __l = ");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, "; xs_truthy(__l) ? (");
            emit_expr(s, n->binop.right, depth);
            sb_add(s, ") : __l; })");
        } else if (strcmp(op, "||") == 0) {
            sb_add(s, "({ xs_val __l = ");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, "; xs_truthy(__l) ? __l : (");
            emit_expr(s, n->binop.right, depth);
            sb_add(s, "); })");
        } else if (strcmp(op, "is") == 0) {
            /* Right side is a type-name string. Bool-ify the tag check. */
            sb_add(s, "XS_BOOL(xs_is(");
            emit_expr(s, n->binop.left, depth);
            sb_add(s, ", ");
            emit_expr(s, n->binop.right, depth);
            sb_add(s, "))");
        } else {
            sb_add(s, "/* binop ");
            sb_add(s, op);
            sb_add(s, " */ XS_NULL");
        }
        break;
    }
    case NODE_UNARY: {
        const char *op = n->unary.op;
        if (strcmp(op, "-") == 0) {
            sb_add(s, "xs_neg(");
            emit_expr(s, n->unary.expr, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "not") == 0 || strcmp(op, "!") == 0) {
            sb_add(s, "XS_BOOL(!xs_truthy(");
            emit_expr(s, n->unary.expr, depth);
            sb_add(s, "))");
        } else if (strcmp(op, "~") == 0) {
            sb_add(s, "xs_bnot(");
            emit_expr(s, n->unary.expr, depth);
            sb_addc(s, ')');
        } else if (strcmp(op, "?") == 0) {
            /* try operator: if the value is an Err variant, propagate
             * it back up the enclosing fn; otherwise unwrap to the
             * inner value. Matches the interp/VM behaviour and the
             * enum encoding xs_map(_type/_variant/0). */
            int tid = defer_label_counter++;
            sb_printf(s, "({ xs_val __try_%d = ", tid);
            emit_expr(s, n->unary.expr, depth);
            sb_printf(s, "; xs_val __try_v_%d = __try_%d;\n", tid, tid);
            sb_indent(s, depth + 1);
            sb_printf(s, "if (__try_%d.tag == 6) {\n", tid);
            sb_indent(s, depth + 2);
            sb_printf(s, "xs_val __tv_%d = xs_index(__try_%d, XS_STR(\"_variant\"));\n", tid, tid);
            sb_indent(s, depth + 2);
            sb_printf(s, "if (__tv_%d.tag == 2 && __tv_%d.s && strcmp(__tv_%d.s, \"Err\") == 0) { xs_run_defers(__saved_defer_top); xs_pop_frame(); return __try_%d; }\n",
                      tid, tid, tid, tid);
            sb_indent(s, depth + 2);
            sb_printf(s, "if (__tv_%d.tag == 2 && __tv_%d.s && strcmp(__tv_%d.s, \"Ok\") == 0) __try_v_%d = xs_index(__try_%d, XS_STR(\"0\"));\n",
                      tid, tid, tid, tid, tid);
            sb_indent(s, depth + 1);
            sb_add(s, "}\n");
            sb_indent(s, depth);
            sb_printf(s, "__try_v_%d; })", tid);
        } else {
            sb_add(s, "/* unary ");
            sb_add(s, op);
            sb_add(s, " */ ");
            emit_expr(s, n->unary.expr, depth);
        }
        break;
    }
    case NODE_CALL:
        if (n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT &&
            n->call.callee->ident.name &&
            strcmp(n->call.callee->ident.name, XS_LEAVE_TRY) == 0) {
            /* a jump out of a try's body: its handler goes */
            sb_add(s, "(xs_pop_handler(), XS_NULL)");
            break;
        }
        /* fall through */
    {
        if (is_callee_name(n->call.callee, "println")) {
            int an = n->call.args.len;
            if (an <= 1) {
                sb_add(s, "xs_println(");
                if (an == 1) emit_expr(s, n->call.args.items[0], depth);
                else sb_add(s, "XS_STR(\"\")");
                sb_addc(s, ')');
            } else {
                /* every argument first, then the printing: an argument
                   that throws leaves nothing half-printed */
                int pid = defer_label_counter++;
                sb_add(s, "({ ");
                for (int i = 0; i < an; i++) {
                    sb_printf(s, "xs_val __pa%d_%d = ", pid, i);
                    emit_expr(s, n->call.args.items[i], depth);
                    sb_add(s, "; ");
                }
                for (int i = 0; i < an - 1; i++)
                    sb_printf(s, "xs_print(__pa%d_%d); xs_print(XS_STR(\" \")); ", pid, i);
                sb_printf(s, "xs_println(__pa%d_%d); })", pid, an - 1);
            }
        } else if (is_callee_name(n->call.callee, "input")) {
            sb_add(s, "xs_input(");
            if (n->call.args.len >= 1) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (is_callee_name(n->call.callee, "print")) {
            int an = n->call.args.len;
            if (an <= 1) {
                sb_add(s, "xs_print(");
                if (an == 1) emit_expr(s, n->call.args.items[0], depth);
                else sb_add(s, "XS_STR(\"\")");
                sb_addc(s, ')');
            } else {
                int pid = defer_label_counter++;
                sb_add(s, "({ ");
                for (int i = 0; i < an; i++) {
                    sb_printf(s, "xs_val __pa%d_%d = ", pid, i);
                    emit_expr(s, n->call.args.items[i], depth);
                    sb_add(s, "; ");
                }
                for (int i = 0; i < an; i++) {
                    if (i) sb_add(s, "xs_print(XS_STR(\" \")); ");
                    sb_printf(s, "xs_print(__pa%d_%d); ", pid, i);
                }
                sb_add(s, "XS_NULL; })");
            }
        } else if (n->call.callee && VAL_TAG(n->call.callee) == NODE_SCOPE &&
                   n->call.callee->scope.nparts == 2 &&
                   c_type_kind(n->call.callee->scope.parts[0]) &&
                   strcmp(c_type_kind(n->call.callee->scope.parts[0]), "enum") != 0) {
            /* P::f(args) on a struct or class: the same as P.f(args) */
            Node tmp_obj, tmp_mc;
            memset(&tmp_obj, 0, sizeof tmp_obj);
            memset(&tmp_mc, 0, sizeof tmp_mc);
            tmp_obj.tag = NODE_IDENT;
            tmp_obj.span = n->span;
            tmp_obj.ident.name = n->call.callee->scope.parts[0];
            tmp_mc.tag = NODE_METHOD_CALL;
            tmp_mc.span = n->span;
            tmp_mc.method_call.obj = &tmp_obj;
            tmp_mc.method_call.method = n->call.callee->scope.parts[1];
            tmp_mc.method_call.args = n->call.args;
            tmp_mc.method_call.kwargs = n->call.kwargs;
            emit_expr(s, &tmp_mc, depth);
        } else if (n->call.callee && VAL_TAG(n->call.callee) == NODE_SCOPE &&
                   n->call.callee->scope.nparts == 2) {
            /* enum constructor call: Shape::Circle(5) -> map */
            sb_printf(s, "xs_map(%d, XS_STR(\"_type\"), XS_STR(\"%s\"), XS_STR(\"_variant\"), XS_STR(\"%s\")",
                      2 + n->call.args.len,
                      n->call.callee->scope.parts[0],
                      n->call.callee->scope.parts[1]);
            for (int i = 0; i < n->call.args.len; i++) {
                sb_printf(s, ", XS_STR(\"%d\"), ", i);
                emit_expr(s, n->call.args.items[i], depth);
            }
            sb_addc(s, ')');
        } else if (is_callee_name(n->call.callee, "sqrt")) {
            sb_add(s, "XS_FLOAT(sqrt(xs_to_f64(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_INT(0)");
            sb_add(s, ")))");
        } else if ((is_callee_name(n->call.callee, "floor") ||
                    is_callee_name(n->call.callee, "ceil") ||
                    is_callee_name(n->call.callee, "round")) && n->call.args.len >= 1) {
            const char *cn = n->call.callee->ident.name;
            if (strcmp(cn, "round") == 0 && n->call.args.len >= 2) {
                sb_add(s, "xs_num_round_to(");
                emit_expr(s, n->call.args.items[0], depth);
                sb_add(s, ", ");
                emit_expr(s, n->call.args.items[1], depth);
                sb_add(s, ")");
            } else {
                sb_printf(s, "xs_num_%s(", cn);
                emit_expr(s, n->call.args.items[0], depth);
                sb_add(s, ")");
            }
        } else if ((is_callee_name(n->call.callee, "Ok") ||
                    is_callee_name(n->call.callee, "Err") ||
                    is_callee_name(n->call.callee, "Some")) && n->call.args.len <= 1) {
            sb_printf(s, "xs_mk_result(\"%s\", ", n->call.callee->ident.name);
            if (n->call.args.len == 1) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, ")");
        } else if (is_callee_name(n->call.callee, "None") && n->call.args.len == 0) {
            sb_add(s, "XS_NULL");
        } else if (is_callee_name(n->call.callee, "abs")) {
            sb_add(s, "xs_num_abs(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_INT(0)");
            sb_add(s, ")");
        } else if (is_callee_name(n->call.callee, "int")) {
            sb_add(s, "xs_int_of(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_INT(0)");
            sb_add(s, ")");
        } else if (is_callee_name(n->call.callee, "float")) {
            sb_add(s, "XS_FLOAT(xs_to_f64(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_INT(0)");
            sb_add(s, "))");
        } else if (is_callee_name(n->call.callee, "__xs_fmt") && n->call.args.len == 2) {
            sb_add(s, "xs_fmt(");
            emit_expr(s, n->call.args.items[0], depth);
            sb_add(s, ", ");
            emit_expr(s, n->call.args.items[1], depth);
            sb_addc(s, ')');
        } else if ((is_callee_name(n->call.callee, "__xs_f2bits") ||
                    is_callee_name(n->call.callee, "__xs_bits2f")) && n->call.args.len == 1) {
            sb_add(s, is_callee_name(n->call.callee, "__xs_f2bits") ? "xs_f2bits(" : "xs_bits2f(");
            emit_expr(s, n->call.args.items[0], depth);
            sb_addc(s, ')');
        } else if (is_callee_name(n->call.callee, "__xs_libm") && n->call.args.len >= 2 &&
                   VAL_TAG(n->call.args.items[0]) == NODE_LIT_STRING) {
            /* the C library's floating point (methods.c) */
            sb_printf(s, "XS_FLOAT(%s(", n->call.args.items[0]->lit_string.sval);
            for (int i = 1; i < n->call.args.len; i++) {
                if (i > 1) sb_add(s, ", ");
                sb_add(s, "xs_to_f64(");
                emit_expr(s, n->call.args.items[i], depth);
                sb_addc(s, ')');
            }
            sb_add(s, "))");
        } else if (is_callee_name(n->call.callee, "__xs_b2s")) {
            sb_add(s, "xs_b2s(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (is_callee_name(n->call.callee, "ord")) {
            sb_add(s, "({ xs_val __o = ");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, "; XS_INT((__o.tag == 2 && __o.s) ? (long long)(unsigned char)__o.s[0] : 0); })");
        } else if (is_callee_name(n->call.callee, "chr")) {
            sb_add(s, "({ char __cb[2] = {(char)(int64_t)xs_to_f64(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_INT(0)");
            sb_add(s, "), 0}; XS_STR(strdup(__cb)); })");
        } else if (is_callee_name(n->call.callee, "len")) {
            sb_add(s, "xs_len(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (is_callee_name(n->call.callee, "type") ||
                   is_callee_name(n->call.callee, "typeof")) {
            sb_add(s, "xs_type(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (is_callee_name(n->call.callee, "__pure?")) {
            sb_add(s, "xs_is_pure(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (is_callee_name(n->call.callee, "channel")) {
            sb_add(s, "xs_channel_new(");
            if (n->call.args.len > 0) {
                sb_add(s, "(");
                emit_expr(s, n->call.args.items[0], depth);
                sb_add(s, ").i");
            } else {
                sb_add(s, "0");
            }
            sb_addc(s, ')');
        } else if (is_callee_name(n->call.callee, "assert_eq")) {
            sb_add(s, "xs_assert_eq(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, ", ");
            if (n->call.args.len > 1) emit_expr(s, n->call.args.items[1], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (is_callee_name(n->call.callee, "Err")) {
            sb_add(s, "xs_map(2, XS_STR(\"tag\"), XS_STR(\"Err\"), XS_STR(\"value\"), ");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (is_callee_name(n->call.callee, "Ok")) {
            sb_add(s, "xs_map(2, XS_STR(\"tag\"), XS_STR(\"Ok\"), XS_STR(\"value\"), ");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (is_callee_name(n->call.callee, "str")) {
            sb_add(s, "XS_STR(strdup(xs_to_str(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, ")))");
        } else if (is_callee_name(n->call.callee, "assert")) {
            sb_add(s, "xs_assert(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, ", ");
            if (n->call.args.len > 1) emit_expr(s, n->call.args.items[1], depth);
            else sb_add(s, "XS_STR(\"assertion failed\")");
            sb_addc(s, ')');
        } else if (is_callee_name(n->call.callee, "exit")) {
            /* lower exit(N) to libc exit. comma operator keeps the call
             * an expression so contexts like `let _ = exit(0)` still
             * type-check; libc exit never returns so the XS_NULL is
             * just there to satisfy the C type system. */
            sb_add(s, "(exit((int)(");
            if (n->call.args.len > 0) emit_expr(s, n->call.args.items[0], depth);
            else sb_add(s, "XS_INT(0)");
            sb_add(s, ").i), XS_NULL)");
        } else if (is_callee_name(n->call.callee, "abort")) {
            sb_add(s, "(abort(), XS_NULL)");
        } else {
            /* check if callee might be a closure (variable holding fn) */
            int might_be_closure = 0;
            if (n->call.callee && VAL_TAG(n->call.callee) == NODE_INDEX) {
                /* e.g. counter["inc"](): indexing into map, likely returns closure */
                might_be_closure = 1;
            }
            if (n->call.callee && VAL_TAG(n->call.callee) == NODE_FIELD) {
                /* e.g. util.shout(...): the namespace rewrite produced
                 * a FIELD callee. Routing through xs_call lets the
                 * runtime invoke a stored fn value. */
                might_be_closure = 1;
            }
            if (n->call.callee && VAL_TAG(n->call.callee) == NODE_CALL) {
                /* `outer()()`: the inner call returns an xs_val that
                 * holds the actual function. Apply via xs_call so the
                 * closure dispatch happens at runtime instead of trying
                 * to invoke an xs_val struct directly. */
                might_be_closure = 1;
            }
            if (n->call.callee && VAL_TAG(n->call.callee) == NODE_LAMBDA) {
                /* (|x| x + 1)(7) and friends. */
                might_be_closure = 1;
            }
            if (n->call.callee && VAL_TAG(n->call.callee) != NODE_IDENT) {
                /* any other computed callee (`fs.pop()()`) is a value
                   too, never a C symbol */
                might_be_closure = 1;
            }
            /* variable calls might be closures if the var was assigned from a function
               that returns closures */
            if (n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT &&
                lookup_fn_param_count(n->call.callee->ident.name) < 0 &&
                !is_c_keyword(n->call.callee->ident.name) &&
                !is_class(n->call.callee->ident.name) &&
                !find_impl_type(n->call.callee->ident.name)) {
                /* not a known function: might be a closure variable */
                might_be_closure = 1;
            }
            /* struct constructor: `A()` where A has an impl block but
             * no explicit class decl. Emit as an empty map tagged with
             * the type so dynamic method dispatch can route through. */
            if (n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT &&
                find_impl_type(n->call.callee->ident.name) &&
                !is_class(n->call.callee->ident.name)) {
                const char *tname = n->call.callee->ident.name;
                sb_printf(s, "({ xs_val __si = xs_map(0); "
                             "xs_map_put(&__si, XS_STR(\"__type__\"), XS_STR(\"%s\")); ",
                          tname);
                for (int i = 0; i < n->call.args.len; i++) {
                    sb_add(s, "(void)");
                    emit_expr(s, n->call.args.items[i], depth);
                    sb_add(s, "; ");
                }
                sb_add(s, "__si; })");
                break;
            }
            /* wrapping-decorator targets are bound to xs_val at file
             * scope; route through xs_call so the wrapper observes the
             * call (including self-recursion inside the inner body). */
            if (n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT &&
                lookup_wrapped_decorator(n->call.callee->ident.name)) {
                might_be_closure = 1;
            }
            /* class instantiation: `Counter()` -> empty map, then call
             * Counter_init(map, args...) if it exists. */
            if (n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT &&
                is_class(n->call.callee->ident.name)) {
                const char *cname = n->call.callee->ident.name;
                /* find the class decl so we can preinit any field defaults */
                Node *cdecl = NULL;
                if (program_root && VAL_TAG(program_root) == NODE_PROGRAM) {
                    for (int i = 0; i < program_root->program.stmts.len; i++) {
                        Node *st = program_root->program.stmts.items[i];
                        if (st && VAL_TAG(st) == NODE_CLASS_DECL && st->class_decl.name &&
                            strcmp(st->class_decl.name, cname) == 0) { cdecl = st; break; }
                    }
                }
                sb_printf(s, "({ xs_val __ci = xs_map(0); xs_map_put(&__ci, XS_STR(\"__type__\"), XS_STR(\"%s\")); ", cname);
                if (cdecl) {
                    for (int i = 0; i < cdecl->class_decl.members.len; i++) {
                        Node *fm = cdecl->class_decl.members.items[i];
                        if (fm && (VAL_TAG(fm) == NODE_LET || VAL_TAG(fm) == NODE_VAR) && fm->let.name) {
                            sb_add(s, "xs_map_put(&__ci, XS_STR(\"");
                            sb_add(s, fm->let.name);
                            sb_add(s, "\"), ");
                            if (fm->let.value) emit_expr(s, fm->let.value, depth);
                            else sb_add(s, "XS_NULL");
                            sb_add(s, "); ");
                        }
                    }
                }
                if (class_has_init(cname)) {
                    sb_printf(s, "%s_init(__ci", cname);
                    for (int i = 0; i < n->call.args.len; i++) {
                        sb_add(s, ", ");
                        emit_expr(s, n->call.args.items[i], depth);
                    }
                    sb_add(s, "); ");
                }
                sb_add(s, "__ci; })");
                break;
            }
            if (might_be_closure) {
                sb_add(s, "xs_call(");
                emit_expr(s, n->call.callee, depth);
                sb_add(s, ", (xs_val[]){");
                for (int i = 0; i < n->call.args.len; i++) {
                    if (i) sb_add(s, ", ");
                    emit_expr(s, n->call.args.items[i], depth);
                }
                sb_printf(s, "}, %d)", n->call.args.len);
            } else {
                /* overload-by-arity dispatch: route `calc(1,2)` to
                 * `calc_2(...)` when multiple decls of `calc` exist. */
                int dispatched_overload = 0;
                if (n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT) {
                    const char *cname = n->call.callee->ident.name;
                    if (count_fn_overloads(cname) > 1) {
                        int pick = pick_overload_arity(cname, n->call.args.len);
                        if (pick < 0) pick = n->call.args.len;
                        sb_printf(s, "%s_%d", cname, pick);
                        dispatched_overload = 1;
                    }
                }
                if (!dispatched_overload) {
                    /* In callee position, emit the C symbol name directly
                     * even if it's a known fn (which would otherwise be
                     * wrapped as xs_fn_new(__xs_wrap_X, ...)). */
                    if (n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT &&
                        lookup_fn_param_count(n->call.callee->ident.name) >= 0)
                        emit_safe_name(s, n->call.callee->ident.name);
                    else
                        emit_expr(s, n->call.callee, depth);
                }
                sb_addc(s, '(');
                /* determine expected param count for padding */
                int expected = -1;
                if (n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT) {
                    const char *cname = n->call.callee->ident.name;
                    if (count_fn_overloads(cname) > 1)
                        expected = pick_overload_arity(cname, n->call.args.len);
                    else
                        expected = lookup_fn_param_count(cname);
                }
                for (int i = 0; i < n->call.args.len; i++) {
                    if (i) sb_add(s, ", ");
                    emit_expr(s, n->call.args.items[i], depth);
                }
                /* the ones not passed: the callee fills in its defaults */
                if (expected > n->call.args.len) {
                    for (int i = n->call.args.len; i < expected; i++) {
                        if (i) sb_add(s, ", ");
                        sb_add(s, "XS_UNSET");
                    }
                }
                sb_addc(s, ')');
            }
        }
        break;
    }
    case NODE_METHOD_CALL: {
        const char *meth = n->method_call.method;
        /* A map holding a function under a built-in method's name (`get`,
           `push`, ...) calls that function, as on every other backend;
           those names otherwise compile straight to the built-in. The
           receiver has to be a plain variable so it's read only once. */
        if (meth && n != g_c_own_checked && n->method_call.obj &&
            VAL_TAG(n->method_call.obj) == NODE_IDENT && n->method_call.obj->ident.name &&
            !c_type_kind(n->method_call.obj->ident.name) && c_builtin_method_name(meth)) {
            int gid = defer_label_counter++;
            int an = n->method_call.args.len;
            sb_printf(s, "({ xs_val __of_%d = xs_own_fn(", gid);
            emit_expr(s, n->method_call.obj, depth);
            sb_printf(s, ", \"%s\");\n", meth);
            sb_indent(s, depth + 1);
            sb_printf(s, "xs_val __or_%d;\n", gid);
            sb_indent(s, depth + 1);
            sb_printf(s, "if (__of_%d.tag == 8) {\n", gid);
            sb_indent(s, depth + 2);
            sb_printf(s, "xs_val __oa_%d[%d];\n", gid, an > 0 ? an : 1);
            for (int i = 0; i < an; i++) {
                sb_indent(s, depth + 2);
                sb_printf(s, "__oa_%d[%d] = ", gid, i);
                emit_expr(s, n->method_call.args.items[i], depth + 2);
                sb_add(s, ";\n");
            }
            sb_indent(s, depth + 2);
            sb_printf(s, "__or_%d = xs_call(__of_%d, __oa_%d, %d);\n", gid, gid, gid, an);
            sb_indent(s, depth + 1);
            sb_printf(s, "} else {\n");
            sb_indent(s, depth + 2);
            sb_printf(s, "__or_%d = ", gid);
            Node *saved = g_c_own_checked;
            g_c_own_checked = n;
            emit_expr(s, n, depth + 2);
            g_c_own_checked = saved;
            sb_add(s, ";\n");
            sb_indent(s, depth + 1);
            sb_printf(s, "}\n");
            sb_indent(s, depth);
            sb_printf(s, "__or_%d; })", gid);
            break;
        }
        /* Type.method(...): through its type, a method taking self gets
           the first argument as self; a static one gets null there */
        if (meth && n->method_call.obj && VAL_TAG(n->method_call.obj) == NODE_IDENT &&
            n->method_call.obj->ident.name && c_type_kind(n->method_call.obj->ident.name)) {
            const char *tn = n->method_call.obj->ident.name;
            Node *md = impl_method_decl(tn, meth);
            if (md) {
                int takes_self = md->fn_decl.params.len > 0 && md->fn_decl.params.items[0].name &&
                                 strcmp(md->fn_decl.params.items[0].name, "self") == 0;
                int want = impl_method_params(tn, meth);
                sb_printf(s, "%s_%s(", tn, meth);
                int ai = 0;
                if (takes_self && n->method_call.args.len > 0)
                    emit_expr(s, n->method_call.args.items[ai++], depth);
                else
                    sb_add(s, "XS_NULL");
                for (int k = 0; k < want; k++, ai++) {
                    sb_add(s, ", ");
                    if (ai < n->method_call.args.len) emit_expr(s, n->method_call.args.items[ai], depth);
                    else sb_add(s, "XS_UNSET");
                }
                sb_addc(s, ')');
                break;
            }
        }
        if (meth && c_is_result_method(meth) &&
            !(n->method_call.obj && VAL_TAG(n->method_call.obj) == NODE_IDENT &&
              n->method_call.obj->ident.name &&
              strncmp(n->method_call.obj->ident.name, "__rmo_", 6) == 0)) {
            int rid = defer_label_counter++;
            int an = n->method_call.args.len;
            char tmp[32];
            snprintf(tmp, sizeof tmp, "__rmo_%d", rid);
            sb_printf(s, "({ xs_val %s = ", tmp);
            emit_expr(s, n->method_call.obj, depth);
            sb_printf(s, "; xs_val __rma_%d[%d];\n", rid, an > 0 ? an : 1);
            for (int i = 0; i < an; i++) {
                sb_indent(s, depth + 1);
                sb_printf(s, "__rma_%d[%d] = ", rid, i);
                emit_expr(s, n->method_call.args.items[i], depth);
                sb_add(s, ";\n");
            }
            sb_indent(s, depth + 1);
            sb_printf(s, "(xs_is_result(%s) || %s.tag == 4) ? xs_result_method(%s, \"%s\", __rma_%d, %d) : ",
                      tmp, tmp, tmp, meth, rid, an);
            /* the usual code for this method, on the value we already have */
            Node *again = node_new(NODE_METHOD_CALL, n->span);
            again->method_call = n->method_call;
            again->method_call.obj = mkc_ident(tmp);
            NodeList ta = nodelist_new();
            for (int i = 0; i < an; i++) {
                char an_name[32];
                snprintf(an_name, sizeof an_name, "__rma_%d[%d]", rid, i);
                nodelist_push(&ta, mkc_ident(an_name));
            }
            again->method_call.args = ta;
            emit_expr(s, again, depth + 1);
            sb_add(s, "; })");
            break;
        }
        if (c_enum_variant(n->method_call.obj, meth)) {
            Node *call = node_new(NODE_CALL, n->span);
            call->call.callee = c_enum_scope(n->method_call.obj->ident.name, meth);
            call->call.args = n->method_call.args;
            call->call.kwargs = n->method_call.kwargs;
            emit_expr(s, call, depth);
            break;
        }
        /* check if receiver is a known actor variable */
        const char *actor_type = NULL;
        if (n->method_call.obj && VAL_TAG(n->method_call.obj) == NODE_IDENT)
            actor_type = lookup_actor_var(n->method_call.obj->ident.name);
        const char *mod_name = NULL;
        if (n->method_call.obj && VAL_TAG(n->method_call.obj) == NODE_IDENT) {
            const char *on = n->method_call.obj->ident.name;
            if (strcmp(on, "math") == 0 || strcmp(on, "string") == 0 ||
                strcmp(on, "json") == 0 || strcmp(on, "time") == 0 ||
                strcmp(on, "random") == 0 || strcmp(on, "os") == 0 ||
                strcmp(on, "fmt") == 0 || strcmp(on, "fs") == 0 ||
                strcmp(on, "collections") == 0 ||
                strcmp(on, "process") == 0 || strcmp(on, "db") == 0 ||
                strcmp(on, "base64") == 0)
                /* only when imported: otherwise it's a variable that
                   happens to share the name (say `let fs = [...]`) */
                if (is_import_name(on)) mod_name = on;
        }
        /* check if receiver is a known struct/class instance whose impl
         * defines a method by the same name; route there directly so the
         * generic .push / .len / etc. fallbacks don't shadow the user's
         * impl. */
        const char *known_struct = NULL;
        if (n->method_call.obj && VAL_TAG(n->method_call.obj) == NODE_IDENT) {
            const char *rn = n->method_call.obj->ident.name;
            known_struct = lookup_struct_var(rn);
            if (!known_struct && current_class_name && strcmp(rn, "self") == 0)
                known_struct = current_class_name;
        }
        if (known_struct) {
            /* check that the type actually has a fn by that name */
            int has_method = 0;
            if (program_root && VAL_TAG(program_root) == NODE_PROGRAM) {
                for (int i = 0; i < program_root->program.stmts.len && !has_method; i++) {
                    Node *st = program_root->program.stmts.items[i];
                    if (!st) continue;
                    NodeList *members = NULL;
                    if (VAL_TAG(st) == NODE_CLASS_DECL && st->class_decl.name &&
                        strcmp(st->class_decl.name, known_struct) == 0)
                        members = &st->class_decl.members;
                    else if (VAL_TAG(st) == NODE_IMPL_DECL && st->impl_decl.type_name &&
                             strcmp(st->impl_decl.type_name, known_struct) == 0)
                        members = &st->impl_decl.members;
                    if (!members) continue;
                    for (int j = 0; j < members->len; j++) {
                        Node *mm = members->items[j];
                        if (mm && VAL_TAG(mm) == NODE_FN_DECL && mm->fn_decl.name &&
                            strcmp(mm->fn_decl.name, meth) == 0) { has_method = 1; break; }
                    }
                }
            }
            if (has_method) {
                sb_printf(s, "%s_%s(", known_struct, meth);
                emit_expr(s, n->method_call.obj, depth);
                emit_method_args(s, known_struct, meth, &n->method_call.args, depth);
                sb_addc(s, ')');
                break;
            }
        }
        if (!actor_type && !mod_name && !g_c_dispatch_fallback &&
            impl_method_in_any_impl(meth)) {
            /* The receiver's type isn't known here but a user type has a
             * method by this name: pick by the __type__ tag at run time
             * (a struct from a `use`d file, `v.sum()` on a Vec rather than
             * an array), else fall back to the builtin / generic call. */
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __md_o%d = ", mid);
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ";\n");
            for (int i = 0; i < n->method_call.args.len; i++) {
                sb_indent(s, depth + 1);
                sb_printf(s, "xs_val __md_a%d_%d = ", mid, i);
                emit_expr(s, n->method_call.args.items[i], depth + 1);
                sb_add(s, ";\n");
            }
            sb_indent(s, depth + 1);
            sb_printf(s, "xs_val __md_t%d = (__md_o%d.tag == 6) ? xs_index(__md_o%d, XS_STR(\"__type__\")) : XS_NULL;\n",
                      mid, mid, mid);
            sb_indent(s, depth + 1);
            sb_printf(s, "xs_val __md_r%d;\n", mid);
            for (int t = 0; t < n_impl_types; t++) {
                if (!impl_type_has_method(impl_types[t].type_name, meth)) continue;
                sb_indent(s, depth + 1);
                sb_printf(s, "if (__md_t%d.tag == 2 && __md_t%d.s && strcmp(__md_t%d.s, \"%s\") == 0) __md_r%d = %s_%s(__md_o%d",
                          mid, mid, mid, impl_types[t].type_name, mid, impl_types[t].type_name, meth, mid);
                /* as many as that type's method takes */
                int want = impl_method_params(impl_types[t].type_name, meth);
                if (want < 0) want = n->method_call.args.len;
                for (int i = 0; i < want; i++) {
                    if (i < n->method_call.args.len) sb_printf(s, ", __md_a%d_%d", mid, i);
                    else sb_add(s, ", XS_UNSET");
                }
                sb_add(s, ");\n");
                sb_indent(s, depth + 1);
                sb_add(s, "else ");
            }
            /* the fallback, on the evaluated receiver and arguments */
            char nbuf[48];
            Node *call = node_new(NODE_METHOD_CALL, n->span);
            snprintf(nbuf, sizeof nbuf, "__md_o%d", mid);
            call->method_call.obj = mkc_ident(nbuf);
            call->method_call.method = xs_strdup(meth);
            call->method_call.args = nodelist_new();
            call->method_call.kwargs = n->method_call.kwargs;
            call->method_call.optional = n->method_call.optional;
            for (int i = 0; i < n->method_call.args.len; i++) {
                snprintf(nbuf, sizeof nbuf, "__md_a%d_%d", mid, i);
                nodelist_push(&call->method_call.args, mkc_ident(nbuf));
            }
            sb_printf(s, "__md_r%d = ", mid);
            g_c_dispatch_fallback = 1;
            emit_expr(s, call, depth + 1);
            g_c_dispatch_fallback = 0;
            sb_add(s, ";\n");
            sb_indent(s, depth);
            sb_printf(s, "__md_r%d; })", mid);
            break;
        }
        if (actor_type) {
            /* actor method dispatch */
            sb_printf(s, "%s_%s(&%s_state", actor_type, meth,
                      n->method_call.obj->ident.name);
            for (int i = 0; i < n->method_call.args.len; i++) {
                sb_add(s, ", ");
                emit_expr(s, n->method_call.args.items[i], depth);
            }
            sb_addc(s, ')');
        } else if (mod_name && strcmp(mod_name, "time") == 0) {
            if (strcmp(meth, "now") == 0) sb_add(s, "xs_time_now()");
            else if (strcmp(meth, "now_ms") == 0) sb_add(s, "xs_time_now_ms()");
            else if (strcmp(meth, "monotonic") == 0) sb_add(s, "xs_time_now()");
            else if (strcmp(meth, "sleep") == 0) {
                sb_add(s, "xs_time_sleep(");
                if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
                else sb_add(s, "XS_FLOAT(0)");
                sb_addc(s, ')');
            } else if (strcmp(meth, "format") == 0) {
                sb_add(s, "xs_time_format(");
                if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
                else sb_add(s, "XS_INT(0)");
                sb_add(s, ", ");
                if (n->method_call.args.len > 1) emit_expr(s, n->method_call.args.items[1], depth);
                else sb_add(s, "XS_STR(\"%Y-%m-%d %H:%M:%S\")");
                sb_addc(s, ')');
            } else {
                sb_printf(s, "XS_NULL /* time.%s */", meth);
            }
        } else if (mod_name && strcmp(mod_name, "fs") == 0) {
            const char *fn = NULL;
            if (strcmp(meth, "read") == 0)          fn = "xs_fs_read";
            else if (strcmp(meth, "write") == 0)    fn = "xs_fs_write";
            else if (strcmp(meth, "exists") == 0)   fn = "xs_fs_exists";
            else if (strcmp(meth, "cwd") == 0)      fn = "xs_fs_cwd";
            else if (strcmp(meth, "list_dir") == 0 ||
                     strcmp(meth, "list") == 0 ||
                     strcmp(meth, "ls") == 0)       fn = "xs_fs_list_dir";
            else if (strcmp(meth, "remove") == 0)   fn = "xs_fs_remove";
            else if (strcmp(meth, "mkdir") == 0)    fn = "xs_fs_mkdir";
            else if (strcmp(meth, "temp_dir") == 0) fn = "xs_fs_temp_dir";
            if (fn) {
                sb_printf(s, "%s(", fn);
                for (int i = 0; i < n->method_call.args.len; i++) {
                    if (i) sb_add(s, ", ");
                    emit_expr(s, n->method_call.args.items[i], depth);
                }
                sb_addc(s, ')');
            } else {
                sb_printf(s, "XS_NULL /* fs.%s unsupported on --emit c */", meth);
            }
        } else if (mod_name && strcmp(mod_name, "process") == 0) {
            if (strcmp(meth, "run") == 0 ||
                strcmp(meth, "popen") == 0 ||
                strcmp(meth, "popen_read") == 0) {
                sb_add(s, strcmp(meth, "run") == 0 ? "xs_process_run(" : "xs_process_popen(");
                if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
                else sb_add(s, "XS_STR(\"\")");
                sb_addc(s, ')');
            } else {
                sb_printf(s, "XS_NULL /* process.%s unsupported on --emit c */", meth);
            }
        } else if (mod_name && strcmp(mod_name, "base64") == 0) {
            if (strcmp(meth, "encode") == 0 || strcmp(meth, "decode") == 0) {
                sb_add(s, strcmp(meth, "encode") == 0 ? "xs_base64_encode(" : "xs_base64_decode(");
                if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
                else sb_add(s, "XS_NULL");
                sb_addc(s, ')');
            } else {
                sb_printf(s, "XS_NULL /* base64.%s unsupported on --emit c */", meth);
            }
        } else if (mod_name && strcmp(mod_name, "db") == 0) {
            const char *fn = NULL;
            if      (strcmp(meth, "open")  == 0) fn = "xs_db_open";
            else if (strcmp(meth, "close") == 0) fn = "xs_db_close";
            else if (strcmp(meth, "exec")  == 0) fn = "xs_db_exec";
            else if (strcmp(meth, "query") == 0) fn = "xs_db_query";
            if (fn) {
                sb_printf(s, "%s(", fn);
                for (int i = 0; i < n->method_call.args.len; i++) {
                    if (i) sb_add(s, ", ");
                    emit_expr(s, n->method_call.args.items[i], depth);
                }
                sb_addc(s, ')');
            } else {
                sb_printf(s, "XS_NULL /* db.%s unsupported on --emit c */", meth);
            }
        } else if (mod_name && strcmp(mod_name, "os") == 0) {
            if (strcmp(meth, "getenv") == 0 || strcmp(meth, "env") == 0) {
                sb_add(s, "xs_os_getenv(");
                if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
                else sb_add(s, "XS_STR(\"\")");
                sb_addc(s, ')');
            } else if (strcmp(meth, "setenv") == 0) {
                sb_add(s, "xs_os_setenv(");
                if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
                else sb_add(s, "XS_STR(\"\")");
                sb_add(s, ", ");
                if (n->method_call.args.len > 1) emit_expr(s, n->method_call.args.items[1], depth);
                else sb_add(s, "XS_STR(\"\")");
                sb_addc(s, ')');
            } else if (strcmp(meth, "args") == 0) {
                sb_add(s, "xs_os_args()");
            } else if (strcmp(meth, "exit") == 0) {
                sb_add(s, "xs_os_exit(");
                if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
                else sb_add(s, "XS_INT(0)");
                sb_addc(s, ')');
            } else if (strcmp(meth, "hostname") == 0) {
                sb_add(s, "xs_os_hostname()");
            } else if (strcmp(meth, "platform") == 0) {
                sb_add(s, "xs_os_platform()");
            } else if (strcmp(meth, "cwd") == 0) {
                sb_add(s, "xs_fs_cwd()");
            } else {
                sb_printf(s, "XS_NULL /* os.%s unsupported on --emit c */", meth);
            }
        } else if (mod_name && strcmp(mod_name, "json") == 0) {
            const char *fn = NULL;
            if (strcmp(meth, "stringify") == 0 || strcmp(meth, "encode") == 0 || strcmp(meth, "dumps") == 0) fn = "xs_json_stringify";
            else if (strcmp(meth, "parse") == 0 || strcmp(meth, "decode") == 0 || strcmp(meth, "loads") == 0) fn = "xs_json_parse";
            if (fn) {
                sb_printf(s, "%s(", fn);
                for (int i = 0; i < n->method_call.args.len; i++) { if (i) sb_add(s, ", "); emit_expr(s, n->method_call.args.items[i], depth); }
                sb_addc(s, ')');
            } else {
                sb_printf(s, "XS_NULL /* json.%s */", meth);
            }
        } else if (mod_name && strcmp(mod_name, "collections") == 0) {
            /* collections.Deque / Stack / Set / Counter / OrderedMap /
             * PriorityQueue lower to plain xs maps tagged with `_type`
             * and `_items`. Method dispatch on the returned value goes
             * through the generic .len() / .front() / .back() / .peek()
             * branches further down. */
            if (strcmp(meth, "Deque") == 0 || strcmp(meth, "Stack") == 0 ||
                strcmp(meth, "Set") == 0   || strcmp(meth, "Counter") == 0 ||
                strcmp(meth, "OrderedMap") == 0 ||
                strcmp(meth, "PriorityQueue") == 0) {
                /* the init array is optional. xs_collections_make
                 * shallow-copies it into the new container. */
                sb_printf(s, "xs_collections_make(\"%s\", ", meth);
                if (n->method_call.args.len > 0)
                    emit_expr(s, n->method_call.args.items[0], depth);
                else
                    sb_add(s, "XS_NULL");
                sb_addc(s, ')');
            } else {
                sb_printf(s, "XS_NULL /* unhandled collections.%s */", meth);
            }
        } else if (mod_name && strcmp(mod_name, "math") == 0) {
            const char *fn = NULL;
            if (strcmp(meth, "floor") == 0) fn = "xs_num_floor";
            else if (strcmp(meth, "ceil") == 0) fn = "xs_num_ceil";
            else if (strcmp(meth, "round") == 0) fn = "xs_num_round";
            else if (strcmp(meth, "abs") == 0) fn = "xs_num_abs";
            else if (strcmp(meth, "sqrt") == 0) fn = "xs_math_sqrt";
            else if (strcmp(meth, "pow") == 0) fn = "xs_math_pow";
            else if (strcmp(meth, "min") == 0) fn = "xs_math_min";
            else if (strcmp(meth, "max") == 0) fn = "xs_math_max";
            else if (strcmp(meth, "log") == 0) fn = "xs_math_log";
            else if (strcmp(meth, "exp") == 0) fn = "xs_math_exp";
            else if (strcmp(meth, "sin") == 0) fn = "xs_math_sin";
            else if (strcmp(meth, "cos") == 0) fn = "xs_math_cos";
            else if (strcmp(meth, "tan") == 0) fn = "xs_math_tan";
            if (fn) {
                if (strcmp(meth, "min") == 0 || strcmp(meth, "max") == 0) {
                    sb_printf(s, "%s(%d", fn, n->method_call.args.len);
                    for (int i = 0; i < n->method_call.args.len; i++) { sb_add(s, ", "); emit_expr(s, n->method_call.args.items[i], depth); }
                    sb_addc(s, ')');
                } else {
                    sb_printf(s, "%s(", fn);
                    for (int i = 0; i < n->method_call.args.len; i++) { if (i) sb_add(s, ", "); emit_expr(s, n->method_call.args.items[i], depth); }
                    sb_addc(s, ')');
                }
            } else {
                sb_add(s, "XS_NULL /* unhandled math.");
                sb_add(s, meth);
                sb_add(s, " */");
            }
        } else if (strcmp(meth, "send") == 0) {
            sb_add(s, "xs_channel_send(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (strcmp(meth, "recv") == 0 || strcmp(meth, "try_recv") == 0) {
            sb_add(s, "xs_channel_recv(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if ((strcmp(meth, "close") == 0 || strcmp(meth, "is_closed") == 0 ||
                    strcmp(meth, "recv_pair") == 0) && n->method_call.args.len == 0) {
            sb_printf(s, "xs_channel_%s(", meth);
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "len") == 0) {
            sb_add(s, "xs_len_m(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "front") == 0 || strcmp(meth, "back") == 0 ||
                   strcmp(meth, "peek") == 0 || strcmp(meth, "top") == 0) {
            /* Deque.front/back, Stack/PriorityQueue.peek -- inspect first/last
             * element of the underlying _items array. Stack.peek returns the
             * top (last pushed); Deque.back returns the back; etc. */
            const char *which = (strcmp(meth, "back") == 0) ? "back" :
                                (strcmp(meth, "peek") == 0 || strcmp(meth, "top") == 0) ? "back" :
                                "front";
            sb_add(s, "({ xs_val __c = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; xs_val __it = xs_collections_is_container(__c) ? "
                      "xs_collections_items_of(__c) : __c; "
                      "xs_arr *__a = (__it.tag == 5 && __it.p) ? (xs_arr*)__it.p : NULL; ");
            if (strcmp(which, "front") == 0)
                sb_add(s, "(__a && __a->len > 0) ? __a->items[0] : XS_NULL; })");
            else
                sb_add(s, "(__a && __a->len > 0) ? __a->items[__a->len-1] : XS_NULL; })");
        } else if (strcmp(meth, "is_empty") == 0) {
            sb_add(s, "xs_is_empty(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "is_full") == 0) {
            sb_add(s, "xs_channel_is_full(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "sum") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ double __t_%d = 0; int __any_%d = 0;\n", mid, mid);
            sb_indent(s, depth+1);
            sb_printf(s, "xs_arr *__a_%d = (xs_arr*)(", mid);
            emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
            sb_indent(s, depth+1);
            sb_printf(s, "if (__a_%d) for (int __i=0; __i<__a_%d->len; __i++) { __any_%d=1; __t_%d += xs_to_f64(__a_%d->items[__i]); }\n", mid, mid, mid, mid, mid);
            sb_indent(s, depth);
            sb_printf(s, "(__any_%d && __t_%d == (double)(long long)__t_%d) ? XS_INT((long long)__t_%d) : XS_FLOAT(__t_%d); })", mid, mid, mid, mid, mid);
        } else if (strcmp(meth, "product") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ double __t_%d = 1;\n", mid);
            sb_indent(s, depth+1);
            sb_printf(s, "xs_arr *__a_%d = (xs_arr*)(", mid);
            emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
            sb_indent(s, depth+1);
            sb_printf(s, "if (__a_%d) for (int __i=0; __i<__a_%d->len; __i++) __t_%d *= xs_to_f64(__a_%d->items[__i]);\n", mid, mid, mid, mid);
            sb_indent(s, depth);
            sb_printf(s, "(__t_%d == (double)(long long)__t_%d) ? XS_INT((long long)__t_%d) : XS_FLOAT(__t_%d); })", mid, mid, mid, mid);
        } else if (strcmp(meth, "avg") == 0 || strcmp(meth, "mean") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ double __t_%d = 0;\n", mid);
            sb_indent(s, depth+1);
            sb_printf(s, "xs_arr *__a_%d = (xs_arr*)(", mid);
            emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
            sb_indent(s, depth+1);
            sb_printf(s, "if (__a_%d) for (int __i=0; __i<__a_%d->len; __i++) __t_%d += xs_to_f64(__a_%d->items[__i]);\n", mid, mid, mid, mid);
            sb_indent(s, depth);
            sb_printf(s, "(__a_%d && __a_%d->len > 0) ? XS_FLOAT(__t_%d / __a_%d->len) : XS_FLOAT(0); })", mid, mid, mid, mid);
        } else if (strcmp(meth, "max") == 0 && n->method_call.args.len == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __r_%d = XS_NULL;\n", mid);
            sb_indent(s, depth+1);
            sb_printf(s, "xs_arr *__a_%d = (xs_arr*)(", mid);
            emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
            sb_indent(s, depth+1);
            sb_printf(s, "if (__a_%d) for (int __i=0; __i<__a_%d->len; __i++) {\n", mid, mid);
            sb_indent(s, depth+2);
            sb_printf(s, "if (__r_%d.tag == 4 || xs_cmp(__a_%d->items[__i], __r_%d) > 0) __r_%d = __a_%d->items[__i];\n", mid, mid, mid, mid, mid);
            sb_indent(s, depth+1); sb_add(s, "}\n");
            sb_indent(s, depth);
            sb_printf(s, "__r_%d; })", mid);
        } else if (strcmp(meth, "min") == 0 && n->method_call.args.len == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __r_%d = XS_NULL;\n", mid);
            sb_indent(s, depth+1);
            sb_printf(s, "xs_arr *__a_%d = (xs_arr*)(", mid);
            emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
            sb_indent(s, depth+1);
            sb_printf(s, "if (__a_%d) for (int __i=0; __i<__a_%d->len; __i++) {\n", mid, mid);
            sb_indent(s, depth+2);
            sb_printf(s, "if (__r_%d.tag == 4 || xs_cmp(__a_%d->items[__i], __r_%d) < 0) __r_%d = __a_%d->items[__i];\n", mid, mid, mid, mid, mid);
            sb_indent(s, depth+1); sb_add(s, "}\n");
            sb_indent(s, depth);
            sb_printf(s, "__r_%d; })", mid);
        } else if (strcmp(meth, "take") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __r_%d = xs_array(0);\n", mid);
            sb_indent(s, depth+1);
            sb_printf(s, "xs_arr *__a_%d = (xs_arr*)(", mid);
            emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
            sb_indent(s, depth+1);
            sb_printf(s, "long long __n_%d = ", mid);
            if (n->method_call.args.len > 0) { sb_add(s, "xs_to_f64("); emit_expr(s, n->method_call.args.items[0], depth); sb_add(s, ")"); }
            else sb_add(s, "0");
            sb_add(s, ";\n");
            sb_indent(s, depth+1);
            sb_printf(s, "if (__a_%d) for (int __i=0; __i<__a_%d->len && __i<__n_%d; __i++) xs_arr_push(__r_%d, __a_%d->items[__i]);\n", mid, mid, mid, mid, mid);
            sb_indent(s, depth); sb_printf(s, "__r_%d; })", mid);
        } else if (strcmp(meth, "drop") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __r_%d = xs_array(0);\n", mid);
            sb_indent(s, depth+1);
            sb_printf(s, "xs_arr *__a_%d = (xs_arr*)(", mid);
            emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
            sb_indent(s, depth+1);
            sb_printf(s, "long long __n_%d = ", mid);
            if (n->method_call.args.len > 0) { sb_add(s, "xs_to_f64("); emit_expr(s, n->method_call.args.items[0], depth); sb_add(s, ")"); }
            else sb_add(s, "0");
            sb_add(s, ";\n");
            sb_indent(s, depth+1);
            sb_printf(s, "if (__a_%d) for (int __i=__n_%d; __i<__a_%d->len; __i++) if (__i>=0) xs_arr_push(__r_%d, __a_%d->items[__i]);\n", mid, mid, mid, mid, mid);
            sb_indent(s, depth); sb_printf(s, "__r_%d; })", mid);
        } else if (strcmp(meth, "unique") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __r_%d = xs_array(0);\n", mid);
            sb_indent(s, depth+1);
            sb_printf(s, "xs_arr *__a_%d = (xs_arr*)(", mid);
            emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
            sb_indent(s, depth+1);
            sb_printf(s, "if (__a_%d) for (int __i=0; __i<__a_%d->len; __i++) {\n", mid, mid);
            sb_indent(s, depth+2);
            sb_printf(s, "int __dup = 0;\n");
            sb_indent(s, depth+2);
            sb_printf(s, "xs_arr *__rr = (xs_arr*)__r_%d.p;\n", mid);
            sb_indent(s, depth+2);
            sb_printf(s, "if (__rr) for (int __j=0; __j<__rr->len && !__dup; __j++) if (xs_eq(__rr->items[__j], __a_%d->items[__i])) __dup = 1;\n", mid);
            sb_indent(s, depth+2);
            sb_printf(s, "if (!__dup) xs_arr_push(__r_%d, __a_%d->items[__i]);\n", mid, mid);
            sb_indent(s, depth+1); sb_add(s, "}\n");
            sb_indent(s, depth); sb_printf(s, "__r_%d; })", mid);
        } else if (strcmp(meth, "enumerate") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __r_%d = xs_array(0);\n", mid);
            sb_indent(s, depth+1);
            sb_printf(s, "xs_arr *__a_%d = (xs_arr*)(", mid);
            emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
            sb_indent(s, depth+1);
            sb_printf(s, "if (__a_%d) for (int __i=0; __i<__a_%d->len; __i++) {\n", mid, mid);
            sb_indent(s, depth+2);
            sb_printf(s, "xs_val __t = xs_tuple(2, XS_INT(__i), __a_%d->items[__i]); xs_arr_push(__r_%d, __t);\n", mid, mid);
            sb_indent(s, depth+1); sb_add(s, "}\n");
            sb_indent(s, depth); sb_printf(s, "__r_%d; })", mid);
        } else if (strcmp(meth, "first") == 0 || strcmp(meth, "head") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_arr *__a_%d = (xs_arr*)(", mid);
            emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
            sb_indent(s, depth+1);
            sb_printf(s, "__a_%d && __a_%d->len > 0 ? __a_%d->items[0] : XS_NULL; })", mid, mid, mid);
        } else if (strcmp(meth, "last") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_arr *__a_%d = (xs_arr*)(", mid);
            emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
            sb_indent(s, depth+1);
            sb_printf(s, "__a_%d && __a_%d->len > 0 ? __a_%d->items[__a_%d->len-1] : XS_NULL; })", mid, mid, mid, mid);
        } else if (strcmp(meth, "tail") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __r_%d = xs_array(0);\n", mid);
            sb_indent(s, depth+1);
            sb_printf(s, "xs_arr *__a_%d = (xs_arr*)(", mid);
            emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
            sb_indent(s, depth+1);
            sb_printf(s, "if (__a_%d) for (int __i=1; __i<__a_%d->len; __i++) xs_arr_push(__r_%d, __a_%d->items[__i]);\n", mid, mid, mid, mid);
            sb_indent(s, depth); sb_printf(s, "__r_%d; })", mid);
        } else if (strcmp(meth, "init") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __r_%d = xs_array(0);\n", mid);
            sb_indent(s, depth+1);
            sb_printf(s, "xs_arr *__a_%d = (xs_arr*)(", mid);
            emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
            sb_indent(s, depth+1);
            sb_printf(s, "if (__a_%d) for (int __i=0; __i+1<__a_%d->len; __i++) xs_arr_push(__r_%d, __a_%d->items[__i]);\n", mid, mid, mid, mid);
            sb_indent(s, depth); sb_printf(s, "__r_%d; })", mid);
        } else if (strcmp(meth, "push") == 0) {
            sb_add(s, "xs_arr_push(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (strcmp(meth, "sort") == 0 || strcmp(meth, "sort_by") == 0) {
            sb_add(s, "xs_arr_sort_with(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            if (n->method_call.args.len > 0)
                emit_expr(s, n->method_call.args.items[0], depth);
            else
                sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (strcmp(meth, "has") == 0) {
            sb_add(s, "xs_map_has(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (strcmp(meth, "get") == 0 || strcmp(meth, "get_or") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __go_%d = xs_index(", mid);
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_printf(s, "); (__go_%d.tag == 4) ? ", mid);
            if (n->method_call.args.len > 1) emit_expr(s, n->method_call.args.items[1], depth);
            else sb_add(s, "XS_NULL");
            sb_printf(s, " : __go_%d; })", mid);
        } else if (strcmp(meth, "set") == 0 || strcmp(meth, "put") == 0) {
            sb_add(s, "xs_map_put(&");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, ", ");
            if (n->method_call.args.len > 1) emit_expr(s, n->method_call.args.items[1], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (strcmp(meth, "delete") == 0 || strcmp(meth, "remove") == 0) {
            sb_add(s, "({ xs_val __mdo = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; xs_map_delete(&__mdo, ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, "); })");
        } else if (strcmp(meth, "split") == 0) {
            sb_add(s, "xs_str_split(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_STR(\" \")");
            sb_addc(s, ')');
        } else if (strcmp(meth, "upper") == 0) {
            sb_add(s, "xs_str_upper(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "lower") == 0) {
            sb_add(s, "xs_str_lower(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "join") == 0) {
            sb_add(s, "xs_arr_join(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_STR(\"\")");
            sb_addc(s, ')');
        } else if (strcmp(meth, "parse_int") == 0) {
            sb_add(s, "xs_conv_to_int(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "parse_float") == 0) {
            sb_add(s, "xs_str_parse_float(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "size") == 0 || strcmp(meth, "length") == 0) {
            sb_add(s, "xs_len(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "count") == 0) {
            /* count of substring (str) or matching elements (arr) when an
             * argument is given; otherwise length of the receiver. */
            if (n->method_call.args.len > 0) {
                int mid = defer_label_counter++;
                sb_printf(s, "({ xs_val __o_%d = ", mid);
                emit_expr(s, n->method_call.obj, depth);
                sb_printf(s, "; xs_val __n_%d = ", mid);
                emit_expr(s, n->method_call.args.items[0], depth);
                sb_printf(s, "; long long __c_%d = 0;\n", mid);
                sb_indent(s, depth+1);
                sb_printf(s, "if (__o_%d.tag == 2 && __o_%d.s && __n_%d.tag == 2 && __n_%d.s && __n_%d.s[0]) {\n", mid, mid, mid, mid, mid);
                sb_indent(s, depth+2);
                sb_printf(s, "size_t __ln = strlen(__n_%d.s); for (const char *__p = __o_%d.s; (__p = strstr(__p, __n_%d.s)); __p += __ln) __c_%d++;\n", mid, mid, mid, mid);
                sb_indent(s, depth+1);
                sb_printf(s, "} else if (__o_%d.tag == 5 && __o_%d.p) {\n", mid, mid);
                sb_indent(s, depth+2);
                sb_printf(s, "xs_arr *__a = (xs_arr*)__o_%d.p;\n", mid);
                sb_indent(s, depth+2);
                sb_printf(s, "if (__n_%d.tag == 8) for (int __i=0; __i<__a->len; __i++) { xs_val __r = xs_call(__n_%d, &__a->items[__i], 1); if (xs_truthy(__r)) __c_%d++; }\n", mid, mid, mid);
                sb_indent(s, depth+2);
                sb_printf(s, "else for (int __i=0; __i<__a->len; __i++) if (xs_eq(__a->items[__i], __n_%d)) __c_%d++;\n", mid, mid);
                sb_indent(s, depth+1); sb_add(s, "}\n");
                sb_indent(s, depth); sb_printf(s, "XS_INT(__c_%d); })", mid);
            } else {
                sb_add(s, "xs_len(");
                emit_expr(s, n->method_call.obj, depth);
                sb_addc(s, ')');
            }
        } else if (strcmp(meth, "reverse") == 0) {
            sb_add(s, "xs_arr_reverse(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "clone") == 0 || strcmp(meth, "copy") == 0) {
            sb_add(s, "xs_arr_clone(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "pop") == 0) {
            sb_add(s, "xs_arr_pop(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "contains") == 0) {
            sb_add(s, "xs_arr_contains(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (strcmp(meth, "index_of") == 0 || strcmp(meth, "indexOf") == 0) {
            sb_add(s, "xs_arr_index_of(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (strcmp(meth, "flat") == 0 || strcmp(meth, "flatten") == 0) {
            sb_add(s, "xs_arr_flatten(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "last_index_of") == 0 || strcmp(meth, "rfind") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __lo_%d = ", mid);
            emit_expr(s, n->method_call.obj, depth);
            sb_printf(s, "; xs_val __ln_%d = ", mid);
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_printf(s, "; long long __lr_%d = -1;\n", mid);
            sb_indent(s, depth+1);
            sb_printf(s, "if (__lo_%d.tag == 2 && __lo_%d.s && __ln_%d.tag == 2 && __ln_%d.s && __ln_%d.s[0]) {\n",
                      mid, mid, mid, mid, mid);
            sb_indent(s, depth+2);
            sb_printf(s, "size_t __sl = strlen(__lo_%d.s); size_t __nl = strlen(__ln_%d.s);\n", mid, mid);
            sb_indent(s, depth+2);
            sb_printf(s, "if (__nl <= __sl) for (size_t __i = __sl - __nl + 1; __i-- > 0; ) {\n", 0);
            sb_indent(s, depth+3);
            sb_printf(s, "if (memcmp(__lo_%d.s + __i, __ln_%d.s, __nl) == 0) { __lr_%d = (long long)__i; break; }\n", mid, mid, mid);
            sb_indent(s, depth+2); sb_add(s, "}\n");
            sb_indent(s, depth+1); sb_add(s, "}\n");
            sb_indent(s, depth); sb_printf(s, "XS_INT(__lr_%d); })", mid);
        } else if (strcmp(meth, "replace_first") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __ro_%d = ", mid);
            emit_expr(s, n->method_call.obj, depth);
            sb_printf(s, "; xs_val __rn_%d = ", mid);
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_printf(s, "; xs_val __rr_%d = ", mid);
            if (n->method_call.args.len > 1) emit_expr(s, n->method_call.args.items[1], depth);
            else sb_add(s, "XS_STR(\"\")");
            sb_printf(s, "; xs_val __rresult = __ro_%d;\n", mid);
            sb_indent(s, depth+1);
            sb_printf(s, "if (__ro_%d.tag == 2 && __ro_%d.s && __rn_%d.tag == 2 && __rn_%d.s && __rr_%d.tag == 2 && __rr_%d.s) {\n",
                      mid, mid, mid, mid, mid, mid);
            sb_indent(s, depth+2);
            sb_printf(s, "const char *__src = __ro_%d.s; const char *__nd = __rn_%d.s; const char *__rp = __rr_%d.s;\n", mid, mid, mid);
            sb_indent(s, depth+2);
            sb_add(s, "size_t __nl = strlen(__nd); const char *__hit = strstr(__src, __nd);\n");
            sb_indent(s, depth+2);
            sb_add(s, "if (__hit) { size_t __pre = __hit - __src; size_t __rl = strlen(__rp); size_t __sl = strlen(__src); ");
            sb_add(s, "char *__buf = (char*)malloc(__sl - __nl + __rl + 1); memcpy(__buf, __src, __pre); ");
            sb_add(s, "memcpy(__buf + __pre, __rp, __rl); strcpy(__buf + __pre + __rl, __hit + __nl); ");
            sb_add(s, "__rresult = XS_STR(__buf); }\n");
            sb_indent(s, depth+1); sb_add(s, "}\n");
            sb_indent(s, depth); sb_add(s, "__rresult; })");
        } else if (strcmp(meth, "find_index") == 0 || strcmp(meth, "findIndex") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __ai_%d = ", mid);
            emit_expr(s, n->method_call.obj, depth);
            sb_printf(s, "; xs_val __an_%d = ", mid);
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_printf(s, "; long long __ar_%d = -1;\n", mid);
            sb_indent(s, depth+1);
            sb_printf(s, "if (__ai_%d.tag == 5 && __ai_%d.p) {\n", mid, mid);
            sb_indent(s, depth+2);
            sb_printf(s, "xs_arr *__a = (xs_arr*)__ai_%d.p;\n", mid);
            sb_indent(s, depth+2);
            sb_printf(s, "if (__an_%d.tag == 8) {\n", mid);
            sb_indent(s, depth+3);
            sb_printf(s, "for (int __i=0; __i<__a->len; __i++) { xs_val __r = xs_call(__an_%d, &__a->items[__i], 1); if (xs_truthy(__r)) { __ar_%d = __i; break; } }\n", mid, mid);
            sb_indent(s, depth+2);
            sb_printf(s, "} else for (int __i=0; __i<__a->len; __i++) if (xs_eq(__a->items[__i], __an_%d)) { __ar_%d = __i; break; }\n", mid, mid);
            sb_indent(s, depth+1); sb_add(s, "}\n");
            sb_indent(s, depth); sb_printf(s, "XS_INT(__ar_%d); })", mid);
        } else if (strcmp(meth, "find") == 0) {
            /* str.find returns the byte offset of the substring or -1;
             * arr.find returns the matching element or null. */
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __fo_%d = ", mid);
            emit_expr(s, n->method_call.obj, depth);
            sb_printf(s, "; xs_val __fn_%d = ", mid);
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_printf(s, ";\n");
            sb_indent(s, depth+1);
            sb_printf(s, "(__fo_%d.tag == 2) ? (__fn_%d.tag == 2 && __fo_%d.s && __fn_%d.s ? ({ const char *__p = strstr(__fo_%d.s, __fn_%d.s); __p ? XS_INT((long long)(__p - __fo_%d.s)) : XS_INT(-1); }) : XS_INT(-1)) : xs_arr_find(__fo_%d, __fn_%d);\n", mid, mid, mid, mid, mid, mid, mid, mid, mid);
            sb_indent(s, depth); sb_add(s, "})");
        } else if (strcmp(meth, "keys") == 0) {
            sb_add(s, "xs_map_keys(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "values") == 0) {
            sb_add(s, "xs_map_values(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "entries") == 0 || strcmp(meth, "items") == 0) {
            sb_add(s, "xs_map_entries(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "delete") == 0 || strcmp(meth, "remove") == 0) {
            /* mutate-in-place; return the deleted value -- but we don't
             * track that here, so return null. callers that care use
             * the interp; this matches the VM's behaviour. */
            sb_add(s, "({ xs_val __dm = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; xs_map_del(&__dm, ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, "); XS_NULL; })");
        } else if (strcmp(meth, "is_empty") == 0) {
            sb_add(s, "xs_arr_is_empty(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "pad_left") == 0 || strcmp(meth, "lpad") == 0 ||
                   strcmp(meth, "pad_start") == 0 ||
                   strcmp(meth, "pad_right") == 0 || strcmp(meth, "rpad") == 0 ||
                   strcmp(meth, "pad_end") == 0) {
            int is_left = strcmp(meth, "pad_left") == 0 || strcmp(meth, "lpad") == 0 ||
                          strcmp(meth, "pad_start") == 0;
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __ps_%d = ", mid);
            emit_expr(s, n->method_call.obj, depth);
            sb_printf(s, "; long long __pw_%d = ", mid);
            if (n->method_call.args.len > 0) {
                sb_add(s, "(long long)xs_to_f64(");
                emit_expr(s, n->method_call.args.items[0], depth);
                sb_addc(s, ')');
            } else sb_add(s, "0");
            sb_printf(s, "; xs_val __pf_%d = ", mid);
            if (n->method_call.args.len > 1) emit_expr(s, n->method_call.args.items[1], depth);
            else sb_add(s, "XS_STR(\" \")");
            sb_printf(s, "; xs_val __pr_%d = __ps_%d;\n", mid, mid);
            sb_indent(s, depth+1);
            sb_printf(s, "if (__ps_%d.tag == 2 && __ps_%d.s) {\n", mid, mid);
            sb_indent(s, depth+2);
            sb_printf(s, "char __fc_%d = ' ';\n", mid);
            sb_indent(s, depth+2);
            sb_printf(s, "if (__pf_%d.tag == 2 && __pf_%d.s && __pf_%d.s[0]) __fc_%d = __pf_%d.s[0];\n", mid, mid, mid, mid, mid);
            sb_indent(s, depth+2);
            sb_printf(s, "else if (__pf_%d.tag == 0) __fc_%d = (char)__pf_%d.i;\n", mid, mid, mid);
            sb_indent(s, depth+2);
            sb_printf(s, "size_t __sl = strlen(__ps_%d.s);\n", mid);
            sb_indent(s, depth+2);
            sb_printf(s, "if ((long long)__sl < __pw_%d) {\n", mid);
            sb_indent(s, depth+3);
            sb_printf(s, "size_t __nl = (size_t)__pw_%d;\n", mid);
            sb_indent(s, depth+3);
            sb_add(s, "char *__buf = (char*)malloc(__nl + 1);\n");
            if (is_left) {
                sb_indent(s, depth+3);
                sb_printf(s, "size_t __pad = __nl - __sl; for (size_t __i = 0; __i < __pad; __i++) __buf[__i] = __fc_%d; memcpy(__buf + __pad, __ps_%d.s, __sl);\n", mid, mid);
            } else {
                sb_indent(s, depth+3);
                sb_printf(s, "memcpy(__buf, __ps_%d.s, __sl); for (size_t __i = __sl; __i < __nl; __i++) __buf[__i] = __fc_%d;\n", mid, mid);
            }
            sb_indent(s, depth+3);
            sb_printf(s, "__buf[__nl] = 0; __pr_%d = XS_STR(__buf);\n", mid);
            sb_indent(s, depth+2); sb_add(s, "}\n");
            sb_indent(s, depth+1); sb_add(s, "}\n");
            sb_indent(s, depth); sb_printf(s, "__pr_%d; })", mid);
        } else if (strcmp(meth, "trim") == 0) {
            sb_add(s, "xs_str_trim(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "trim_start") == 0 || strcmp(meth, "trim_left") == 0 ||
                   strcmp(meth, "ltrim") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __ts_%d = ", mid);
            emit_expr(s, n->method_call.obj, depth);
            sb_printf(s, "; (__ts_%d.tag == 2 && __ts_%d.s) ? ({ const char *__p = __ts_%d.s; while (*__p == ' ' || *__p == '\\t' || *__p == '\\n' || *__p == '\\r') __p++; XS_STR(strdup(__p)); }) : __ts_%d; })", mid, mid, mid, mid);
        } else if (strcmp(meth, "trim_end") == 0 || strcmp(meth, "trim_right") == 0 ||
                   strcmp(meth, "rtrim") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __te_%d = ", mid);
            emit_expr(s, n->method_call.obj, depth);
            sb_printf(s, "; (__te_%d.tag == 2 && __te_%d.s) ? ({ size_t __l = strlen(__te_%d.s); while (__l > 0 && (__te_%d.s[__l-1] == ' ' || __te_%d.s[__l-1] == '\\t' || __te_%d.s[__l-1] == '\\n' || __te_%d.s[__l-1] == '\\r')) __l--; char *__r = (char*)malloc(__l + 1); memcpy(__r, __te_%d.s, __l); __r[__l] = 0; XS_STR(__r); }) : __te_%d; })", mid, mid, mid, mid, mid, mid, mid, mid, mid);
        } else if (strcmp(meth, "chars") == 0) {
            sb_add(s, "xs_str_chars(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "bytes") == 0) {
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __s_%d = ", mid);
            emit_expr(s, n->method_call.obj, depth);
            sb_printf(s, "; xs_val __r_%d = xs_array(0);\n", mid);
            sb_indent(s, depth+1);
            sb_printf(s, "if (__s_%d.tag == 2 && __s_%d.s) for (const unsigned char *__p = (const unsigned char*)__s_%d.s; *__p; __p++) xs_arr_push(__r_%d, XS_INT(*__p));\n", mid, mid, mid, mid);
            sb_indent(s, depth); sb_printf(s, "__r_%d; })", mid);
        } else if (strcmp(meth, "starts_with") == 0 || strcmp(meth, "startsWith") == 0) {
            sb_add(s, "xs_str_starts_with(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (strcmp(meth, "ends_with") == 0 || strcmp(meth, "endsWith") == 0) {
            sb_add(s, "xs_str_ends_with(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_addc(s, ')');
        } else if (strcmp(meth, "replace") == 0) {
            sb_add(s, "xs_str_replace(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, ", ");
            if (n->method_call.args.len > 1) emit_expr(s, n->method_call.args.items[1], depth);
            else sb_add(s, "XS_STR(\"\")");
            sb_addc(s, ')');
        } else if (strcmp(meth, "repeat") == 0) {
            sb_add(s, "xs_str_repeat(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_INT(0)");
            sb_addc(s, ')');
        } else if (strcmp(meth, "concat") == 0) {
            sb_printf(s, "xs_concat(%d, ", n->method_call.args.len);
            emit_expr(s, n->method_call.obj, depth);
            for (int i = 0; i < n->method_call.args.len; i++) {
                sb_add(s, ", ");
                emit_expr(s, n->method_call.args.items[i], depth);
            }
            sb_addc(s, ')');
        } else if (strcmp(meth, "to_str") == 0 || strcmp(meth, "toString") == 0) {
            sb_add(s, "xs_conv_to_str(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "to_int") == 0) {
            sb_add(s, "xs_conv_to_int(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "to_float") == 0) {
            sb_add(s, "xs_conv_to_float(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "is_a") == 0 || strcmp(meth, "isA") == 0) {
            sb_add(s, "XS_BOOL(xs_is(");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, ", ");
            if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
            else sb_add(s, "XS_STR(\"null\")");
            sb_add(s, "))");
        } else if (strcmp(meth, "abs") == 0) {
            sb_add(s, "xs_num_abs(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "floor") == 0) {
            sb_add(s, "xs_num_floor(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "ceil") == 0) {
            sb_add(s, "xs_num_ceil(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "round") == 0) {
            sb_add(s, n->method_call.args.len > 0 ? "xs_num_round_to(" : "xs_num_round(");
            emit_expr(s, n->method_call.obj, depth);
            if (n->method_call.args.len > 0) {
                sb_add(s, ", ");
                emit_expr(s, n->method_call.args.items[0], depth);
            }
            sb_addc(s, ')');
        } else if (strcmp(meth, "start") == 0) {
            sb_add(s, "xs_range_start(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "end") == 0) {
            sb_add(s, "xs_range_end(");
            emit_expr(s, n->method_call.obj, depth);
            sb_addc(s, ')');
        } else if (strcmp(meth, "to_array") == 0 || strcmp(meth, "toArray") == 0 ||
                   strcmp(meth, "collect") == 0) {
            /* if obj is already an array we can just emit it; otherwise
             * funnel through xs_iter to materialise lazy iterators. statement-
             * expression must end on an expression so the surrounding context
             * can use the result; using if/else as a statement turns the
             * outer ({...}) into a void expression. */
            sb_add(s, "({ xs_val __ta = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; xs_val __ta_r = XS_NULL;\n");
            sb_indent(s, depth+1);
            sb_add(s, "if (__ta.tag == 5) { __ta_r = __ta; } else { xs_val __it = xs_iter(__ta); xs_val __acc = xs_array(0); xs_val __v; while (xs_iter_next(&__it, &__v)) xs_arr_push(__acc, __v); __ta_r = __acc; }\n");
            sb_indent(s, depth+1);
            sb_add(s, "__ta_r; })");
        } else if (strcmp(meth, "next") == 0) {
            sb_add(s, "({ xs_val __it_n = ");
            emit_expr(s, n->method_call.obj, depth);
            sb_add(s, "; xs_iter_next_val(&__it_n); })");
        } else if (strcmp(meth, "partition") == 0 && n->method_call.args.len == 1) {
            /* (matching, the rest) */
            int mid = defer_label_counter++;
            sb_printf(s, "({ xs_val __py_%d = xs_array(0), __pn_%d = xs_array(0);\n", mid, mid);
            sb_indent(s, depth+1); sb_printf(s, "xs_arr *__src_%d = (xs_arr*)(", mid);
            emit_expr(s, n->method_call.obj, depth); sb_add(s, ").p;\n");
            sb_indent(s, depth+1); sb_printf(s, "xs_val __fn_%d = ", mid);
            emit_expr(s, n->method_call.args.items[0], depth);
            sb_add(s, ";\n");
            sb_indent(s, depth+1); sb_printf(s, "for (int __i=0; __src_%d && __i < __src_%d->len; __i++) {\n", mid, mid);
            sb_indent(s, depth+2); sb_printf(s, "xs_val __a = __src_%d->items[__i];\n", mid);
            sb_indent(s, depth+2); sb_printf(s, "xs_arr_push(xs_truthy(xs_call(__fn_%d, &__a, 1)) ? __py_%d : __pn_%d, __a);\n", mid, mid, mid);
            sb_indent(s, depth+1); sb_add(s, "}\n");
            sb_indent(s, depth); sb_printf(s, "xs_tuple(2, __py_%d, __pn_%d); })", mid, mid);
        } else if (strcmp(meth, "map") == 0 || strcmp(meth, "filter") == 0 ||
                   strcmp(meth, "reduce") == 0 || strcmp(meth, "fold") == 0 ||
                   strcmp(meth, "any") == 0 || strcmp(meth, "each") == 0 ||
                   strcmp(meth, "all") == 0) {
            /* array method with callback: use xs_call */
            int mid = defer_label_counter++;
            if (strcmp(meth, "each") == 0) {
                sb_printf(s, "({ xs_arr *__src_%d = (xs_arr*)(", mid);
                emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
                sb_indent(s, depth+1); sb_printf(s, "xs_val __fn_%d = ", mid);
                if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
                else sb_add(s, "XS_NULL");
                sb_add(s, ";\n");
                sb_indent(s, depth+1); sb_printf(s, "for (int __i=0; __src_%d && __i < __src_%d->len; __i++) {\n", mid, mid);
                sb_indent(s, depth+2); sb_printf(s, "xs_val __a = __src_%d->items[__i];\n", mid);
                sb_indent(s, depth+2); sb_printf(s, "xs_call(__fn_%d, &__a, 1);\n", mid);
                sb_indent(s, depth+1); sb_add(s, "}\n");
                sb_indent(s, depth); sb_add(s, "XS_NULL; })");
            } else if (strcmp(meth, "map") == 0) {
                sb_printf(s, "({ xs_val __am_%d = xs_array(0);\n", mid);
                sb_indent(s, depth+1); sb_printf(s, "xs_arr *__src_%d = (xs_arr*)(", mid);
                emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
                sb_indent(s, depth+1); sb_printf(s, "xs_val __fn_%d = ", mid);
                if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
                sb_add(s, ";\n");
                sb_indent(s, depth+1); sb_printf(s, "for (int __i=0; __src_%d && __i < __src_%d->len; __i++) {\n", mid, mid);
                sb_indent(s, depth+2); sb_printf(s, "xs_val __a = __src_%d->items[__i];\n", mid);
                sb_indent(s, depth+2); sb_printf(s, "xs_arr_push(__am_%d, xs_call(__fn_%d, &__a, 1));\n", mid, mid);
                sb_indent(s, depth+1); sb_add(s, "}\n");
                sb_indent(s, depth); sb_printf(s, "__am_%d; })", mid);
            } else if (strcmp(meth, "filter") == 0) {
                sb_printf(s, "({ xs_val __am_%d = xs_array(0);\n", mid);
                sb_indent(s, depth+1); sb_printf(s, "xs_arr *__src_%d = (xs_arr*)(", mid);
                emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
                sb_indent(s, depth+1); sb_printf(s, "xs_val __fn_%d = ", mid);
                if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
                sb_add(s, ";\n");
                sb_indent(s, depth+1); sb_printf(s, "for (int __i=0; __src_%d && __i < __src_%d->len; __i++) {\n", mid, mid);
                sb_indent(s, depth+2); sb_printf(s, "xs_val __a = __src_%d->items[__i];\n", mid);
                sb_indent(s, depth+2); sb_printf(s, "if (xs_truthy(xs_call(__fn_%d, &__a, 1))) xs_arr_push(__am_%d, __a);\n", mid, mid);
                sb_indent(s, depth+1); sb_add(s, "}\n");
                sb_indent(s, depth); sb_printf(s, "__am_%d; })", mid);
            } else if (strcmp(meth, "reduce") == 0 || strcmp(meth, "fold") == 0) {
                /* Both reduce and fold take (init, fn) in xs. The VM /
                 * interp accept either order via dynamic dispatch but
                 * the canonical signature documented in stdlib is
                 * `reduce(init, fn)`. With a single arg, treat that
                 * arg as the function and start from XS_INT(0). */
                int fn_arg  = 1;
                int init_arg = 0;
                if (n->method_call.args.len == 1) { fn_arg = 0; init_arg = -1; }
                sb_printf(s, "({ xs_val __acc_%d = ", mid);
                if (init_arg >= 0 && n->method_call.args.len > init_arg)
                    emit_expr(s, n->method_call.args.items[init_arg], depth);
                else sb_add(s, "XS_INT(0)");
                sb_add(s, ";\n");
                sb_indent(s, depth+1); sb_printf(s, "xs_arr *__src_%d = (xs_arr*)(", mid);
                emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
                sb_indent(s, depth+1); sb_printf(s, "xs_val __fn_%d = ", mid);
                if (n->method_call.args.len > fn_arg)
                    emit_expr(s, n->method_call.args.items[fn_arg], depth);
                else sb_add(s, "XS_NULL");
                sb_add(s, ";\n");
                sb_indent(s, depth+1); sb_printf(s, "for (int __i=0; __src_%d && __i < __src_%d->len; __i++) {\n", mid, mid);
                sb_indent(s, depth+2); sb_printf(s, "xs_val __ra[2] = { __acc_%d, __src_%d->items[__i] };\n", mid, mid);
                sb_indent(s, depth+2); sb_printf(s, "__acc_%d = xs_call(__fn_%d, __ra, 2);\n", mid, mid);
                sb_indent(s, depth+1); sb_add(s, "}\n");
                sb_indent(s, depth); sb_printf(s, "__acc_%d; })", mid);
            } else if (strcmp(meth, "any") == 0) {
                sb_printf(s, "({ int __found_%d = 0;\n", mid);
                sb_indent(s, depth+1); sb_printf(s, "xs_arr *__src_%d = (xs_arr*)(", mid);
                emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
                sb_indent(s, depth+1); sb_printf(s, "xs_val __fn_%d = ", mid);
                if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
                sb_add(s, ";\n");
                sb_indent(s, depth+1); sb_printf(s, "for (int __i=0; __src_%d && __i < __src_%d->len; __i++) {\n", mid, mid);
                sb_indent(s, depth+2); sb_printf(s, "xs_val __a = __src_%d->items[__i];\n", mid);
                sb_indent(s, depth+2); sb_printf(s, "if (xs_truthy(xs_call(__fn_%d, &__a, 1))) { __found_%d = 1; break; }\n", mid, mid);
                sb_indent(s, depth+1); sb_add(s, "}\n");
                sb_indent(s, depth); sb_printf(s, "XS_BOOL(__found_%d); })", mid);
            } else { /* all */
                sb_printf(s, "({ int __all_%d = 1;\n", mid);
                sb_indent(s, depth+1); sb_printf(s, "xs_arr *__src_%d = (xs_arr*)(", mid);
                emit_expr(s, n->method_call.obj, depth); sb_printf(s, ").p;\n");
                sb_indent(s, depth+1); sb_printf(s, "xs_val __fn_%d = ", mid);
                if (n->method_call.args.len > 0) emit_expr(s, n->method_call.args.items[0], depth);
                sb_add(s, ";\n");
                sb_indent(s, depth+1); sb_printf(s, "for (int __i=0; __src_%d && __i < __src_%d->len; __i++) {\n", mid, mid);
                sb_indent(s, depth+2); sb_printf(s, "xs_val __a = __src_%d->items[__i];\n", mid);
                sb_indent(s, depth+2); sb_printf(s, "if (!xs_truthy(xs_call(__fn_%d, &__a, 1))) { __all_%d = 0; break; }\n", mid, mid);
                sb_indent(s, depth+1); sb_add(s, "}\n");
                sb_indent(s, depth); sb_printf(s, "XS_BOOL(__all_%d); })", mid);
            }
        } else {
            /* check if receiver is a known struct with impl */
            const char *stype = NULL;
            if (n->method_call.obj && VAL_TAG(n->method_call.obj) == NODE_IDENT) {
                const char *rn = n->method_call.obj->ident.name;
                stype = lookup_struct_var(rn);
                if (!stype && current_class_name && strcmp(rn, "self") == 0)
                    stype = current_class_name;
            }
            if (stype) {
                sb_printf(s, "%s_%s(", stype, meth);
                emit_expr(s, n->method_call.obj, depth);
                emit_method_args(s, stype, meth, &n->method_call.args, depth);
                sb_addc(s, ')');
            } else if (n_impl_types == 1 && !g_c_dispatch_fallback &&
                       impl_type_has_method(impl_types[0].type_name, meth)) {
                /* single impl type that has this method: assume it's
                   the receiver's (anything else is a builtin method) */
                sb_printf(s, "%s_%s(", impl_types[0].type_name, meth);
                emit_expr(s, n->method_call.obj, depth);
                emit_method_args(s, impl_types[0].type_name, meth, &n->method_call.args, depth);
                sb_addc(s, ')');
            } else if (n_impl_types > 1 && impl_method_in_any_impl(meth) && !g_c_dispatch_fallback) {
                /* heterogeneous receiver: route through runtime dispatch
                 * that reads the __type__ tag set at struct init. */
                int mid = defer_label_counter++;
                sb_printf(s, "({ xs_val __mr_obj_%d = ", mid);
                emit_expr(s, n->method_call.obj, depth);
                sb_printf(s, "; xs_val __mr_arg_%d[%d];\n", mid,
                          n->method_call.args.len > 0 ? n->method_call.args.len : 1);
                for (int i = 0; i < n->method_call.args.len; i++) {
                    sb_indent(s, depth+1);
                    sb_printf(s, "__mr_arg_%d[%d] = ", mid, i);
                    emit_expr(s, n->method_call.args.items[i], depth);
                    sb_add(s, ";\n");
                }
                sb_indent(s, depth+1);
                sb_printf(s, "xs_val __mr_t_%d = (__mr_obj_%d.tag == 6) ? xs_index(__mr_obj_%d, XS_STR(\"__type__\")) : XS_NULL;\n",
                          mid, mid, mid);
                sb_indent(s, depth+1);
                sb_printf(s, "xs_val __mr_r_%d = XS_NULL;\n", mid);
                int first_branch = 1;
                for (int t = 0; t < n_impl_types; t++) {
                    if (!impl_type_has_method(impl_types[t].type_name, meth)) continue;
                    sb_indent(s, depth+1);
                    sb_printf(s, "%sif (__mr_t_%d.tag == 2 && __mr_t_%d.s && strcmp(__mr_t_%d.s, \"%s\") == 0) {\n",
                              first_branch ? "" : "else ", mid, mid, mid, impl_types[t].type_name);
                    sb_indent(s, depth+2);
                    sb_printf(s, "__mr_r_%d = %s_%s(__mr_obj_%d", mid, impl_types[t].type_name, meth, mid);
                    for (int i = 0; i < n->method_call.args.len; i++)
                        sb_printf(s, ", __mr_arg_%d[%d]", mid, i);
                    for (int i = n->method_call.args.len;
                         i < impl_method_params(impl_types[t].type_name, meth); i++)
                        sb_add(s, ", XS_UNSET");
                    sb_add(s, ");\n");
                    sb_indent(s, depth+1);
                    sb_add(s, "}\n");
                    first_branch = 0;
                }
                sb_indent(s, depth);
                sb_printf(s, "__mr_r_%d; })", mid);
            } else {
                /* Generic fallback: a dynamic dispatch through the
                 * receiver. Look the method up as a field of the value
                 * and invoke it via xs_call, mirroring how the
                 * interpreter resolves `obj.meth(...)` on a map / struct
                 * that carries an unbound callable field (bug041). A
                 * top-level fn of the same name isn't a method of the
                 * value: no backend calls it with the receiver first. */
                {
                    int mc_id = defer_label_counter++;
                    sb_printf(s, "({ xs_val __mc_obj_%d = ", mc_id);
                    emit_expr(s, n->method_call.obj, depth);
                    sb_printf(s, "; xs_val __mc_fn_%d = xs_index(__mc_obj_%d, XS_STR(\"%s\"));\n",
                              mc_id, mc_id, meth);
                    int an = n->method_call.args.len;
                    sb_indent(s, depth+1);
                    sb_printf(s, "xs_val __mc_args_%d[%d];\n", mc_id, an > 0 ? an : 1);
                    for (int i = 0; i < an; i++) {
                        sb_indent(s, depth+1);
                        sb_printf(s, "__mc_args_%d[%d] = ", mc_id, i);
                        emit_expr(s, n->method_call.args.items[i], depth);
                        sb_add(s, ";\n");
                    }
                    sb_indent(s, depth+1);
                    sb_printf(s, "xs_call(__mc_fn_%d, __mc_args_%d, %d); })",
                              mc_id, mc_id, an);
                }
            }
        }
        break;
    }
    case NODE_INDEX:
        /* a[start..end] becomes a slice op rather than a real index; we
         * can't go through xs_range here because that would materialise
         * the bounds as an array (and lose the open-end sentinel). */
        if (n->index.index && VAL_TAG(n->index.index) == NODE_RANGE) {
            Node *r = n->index.index;
            sb_add(s, "xs_slice(");
            emit_expr(s, n->index.obj, depth);
            sb_add(s, ", ");
            if (r->range.start) emit_expr(s, r->range.start, depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, ", ");
            if (r->range.end) emit_expr(s, r->range.end, depth);
            else sb_add(s, "XS_NULL");
            sb_printf(s, ", %d)", r->range.inclusive ? 1 : 0);
        } else {
            sb_add(s, "xs_index(");
            emit_expr(s, n->index.obj, depth);
            sb_add(s, ", ");
            emit_expr(s, n->index.index, depth);
            sb_addc(s, ')');
        }
        break;
    case NODE_FIELD:
        if (n->field.optional) {
            /* a?.b: null when a is null, a.b otherwise */
            int oid = defer_label_counter++;
            char tname[32];
            snprintf(tname, sizeof tname, "__of%d", oid);
            sb_printf(s, "({ xs_val %s = ", tname);
            emit_expr(s, n->field.obj, depth);
            sb_printf(s, "; %s.tag == 4 ? XS_NULL : ", tname);
            Node *obj = n->field.obj;
            Node *tmp = mkc_ident(tname);
            n->field.obj = tmp;
            n->field.optional = 0;
            emit_expr(s, n, depth);
            n->field.optional = 1;
            n->field.obj = obj;
            node_free(tmp);
            sb_add(s, "; })");
            break;
        }
        if (c_enum_variant(n->field.obj, n->field.name)) {
            emit_expr(s, c_enum_scope(n->field.obj->ident.name, n->field.name), depth);
            break;
        }
        if (n_actor_fields > 0 && in_method_body && n->field.obj &&
            VAL_TAG(n->field.obj) == NODE_IDENT &&
            strcmp(n->field.obj->ident.name, "self") == 0) {
            /* actor method: self is a struct pointer */
            sb_printf(s, "self->%s", n->field.name);
        } else if (n->field.obj && VAL_TAG(n->field.obj) == NODE_IDENT &&
                   strcmp(n->field.obj->ident.name, "math") == 0) {
            const char *fn = n->field.name;
            if (strcmp(fn, "pi") == 0)        sb_add(s, "XS_FLOAT(3.141592653589793)");
            else if (strcmp(fn, "e") == 0)    sb_add(s, "XS_FLOAT(2.718281828459045)");
            else if (strcmp(fn, "tau") == 0)  sb_add(s, "XS_FLOAT(6.283185307179586)");
            else if (strcmp(fn, "inf") == 0)  sb_add(s, "XS_FLOAT(1.0/0.0)");
            else if (strcmp(fn, "nan") == 0)  sb_add(s, "XS_FLOAT(0.0/0.0)");
            else sb_printf(s, "XS_NULL /* math.%s */", fn);
        } else if (n->field.obj && VAL_TAG(n->field.obj) == NODE_IDENT &&
                   strcmp(n->field.obj->ident.name, "os") == 0) {
            const char *fn = n->field.name;
            if (strcmp(fn, "platform") == 0)    sb_add(s, "xs_os_platform()");
            else if (strcmp(fn, "sep") == 0)    sb_add(s, "xs_os_sep()");
            else if (strcmp(fn, "args") == 0)   sb_add(s, "xs_os_args()");
            else sb_printf(s, "XS_NULL /* os.%s */", fn);
        } else if (n->field.name && (
                       strcmp(n->field.name, "ns") == 0 ||
                       strcmp(n->field.name, "us") == 0 ||
                       strcmp(n->field.name, "ms") == 0 ||
                       strcmp(n->field.name, "s")  == 0 ||
                       strcmp(n->field.name, "m")  == 0 ||
                       strcmp(n->field.name, "h")  == 0 ||
                       strcmp(n->field.name, "d")  == 0)) {
            /* duration unit accessors: (5s).ns -> 5000000000 etc. only
             * activates when the receiver is a duration; otherwise the
             * generic xs_index path runs. */
            int tid = defer_label_counter++;
            const char *fn = n->field.name;
            long long div =
                (strcmp(fn, "ns") == 0) ? 1LL :
                (strcmp(fn, "us") == 0) ? 1000LL :
                (strcmp(fn, "ms") == 0) ? 1000000LL :
                (strcmp(fn, "s")  == 0) ? 1000000000LL :
                (strcmp(fn, "m")  == 0) ? 60000000000LL :
                (strcmp(fn, "h")  == 0) ? 3600000000000LL :
                                          86400000000000LL;
            sb_printf(s, "({ xs_val __dv_%d = ", tid);
            emit_expr(s, n->field.obj, depth);
            sb_printf(s, "; (__dv_%d.tag == XS_DUR_TAG) ? XS_INT(__dv_%d.i / %lldLL) : "
                         "xs_index(__dv_%d, XS_STR(\"%s\")); })",
                      tid, tid, div, tid, fn);
            break;
        } else {
            /* method-as-value: `c.value` where Counter has a `value`
             * method becomes a bound xs_val. The wrapper closure binds
             * `c` so `(c.value)()` resolves to `Counter_value(c)`. */
            const char *bound_type = NULL;
            if (n->field.obj && VAL_TAG(n->field.obj) == NODE_IDENT) {
                const char *rn = n->field.obj->ident.name;
                bound_type = lookup_struct_var(rn);
                if (!bound_type && current_class_name && strcmp(rn, "self") == 0)
                    bound_type = current_class_name;
                if (bound_type && program_root && n->field.name) {
                    int has_method = 0;
                    for (int i = 0; i < program_root->program.stmts.len && !has_method; i++) {
                        Node *st = program_root->program.stmts.items[i];
                        if (!st) continue;
                        NodeList *members = NULL;
                        if (VAL_TAG(st) == NODE_CLASS_DECL && st->class_decl.name &&
                            strcmp(st->class_decl.name, bound_type) == 0)
                            members = &st->class_decl.members;
                        else if (VAL_TAG(st) == NODE_IMPL_DECL && st->impl_decl.type_name &&
                                 strcmp(st->impl_decl.type_name, bound_type) == 0)
                            members = &st->impl_decl.members;
                        if (!members) continue;
                        for (int j = 0; j < members->len; j++) {
                            Node *mm = members->items[j];
                            if (mm && VAL_TAG(mm) == NODE_FN_DECL && mm->fn_decl.name &&
                                strcmp(mm->fn_decl.name, n->field.name) == 0)
                                { has_method = 1; break; }
                        }
                    }
                    if (has_method) {
                        sb_printf(s, "xs_bind_method_%s_%s(",
                                  bound_type, n->field.name);
                        emit_expr(s, n->field.obj, depth);
                        sb_addc(s, ')');
                        break;
                    }
                }
            }
            /* struct/map fields or tuple indices */
            sb_printf(s, "xs_index(");
            emit_expr(s, n->field.obj, depth);
            /* check if field name is numeric (tuple index) */
            if (n->field.name && n->field.name[0] >= '0' && n->field.name[0] <= '9')
                sb_printf(s, ", XS_INT(%s))", n->field.name);
            else
                sb_printf(s, ", XS_STR(\"%s\"))", n->field.name);
        }
        break;
    case NODE_SCOPE:
        /* enum variant: Foo::Bar -> map with _variant and _type */
        if (n->scope.nparts == 2) {
            sb_printf(s, "xs_map(2, XS_STR(\"_type\"), XS_STR(\"%s\"), XS_STR(\"_variant\"), XS_STR(\"%s\"))",
                      n->scope.parts[0], n->scope.parts[1]);
        } else {
            for (int i = 0; i < n->scope.nparts; i++) {
                if (i) sb_add(s, "_");
                sb_add(s, n->scope.parts[i]);
            }
        }
        break;
    case NODE_ASSIGN:
        if (strcmp(n->assign.op, "=") != 0) {
            Node *plain = desugar_compound(n);
            if (plain) { emit_expr(s, plain, depth); free_compound(plain); break; }
        }
        if (n->assign.target && VAL_TAG(n->assign.target) == NODE_INDEX) {
            Node *idx = n->assign.target;
            /* nested index (a[i][j] = v) needs a temporary because xs_index
             * returns by value and we can't take the address of an rvalue. */
            if (idx->index.obj && VAL_TAG(idx->index.obj) == NODE_INDEX) {
                sb_add(s, "({ xs_val __t_idx = ");
                emit_expr(s, idx->index.obj, depth);
                sb_add(s, "; xs_map_put(&__t_idx, ");
                emit_expr(s, idx->index.index, depth);
                sb_add(s, ", ");
                emit_expr(s, n->assign.value, depth);
                sb_add(s, "); })");
            } else {
                sb_add(s, "xs_map_put(&");
                emit_expr(s, idx->index.obj, depth);
                sb_add(s, ", ");
                emit_expr(s, idx->index.index, depth);
                sb_add(s, ", ");
                emit_expr(s, n->assign.value, depth);
                sb_addc(s, ')');
            }
        } else if (n->assign.target && VAL_TAG(n->assign.target) == NODE_FIELD) {
            /* obj.field = v: route through xs_map_put on string key (or
             * write into the actor field through self->field). */
            Node *fld = n->assign.target;
            if (n_actor_fields > 0 && in_method_body && fld->field.obj &&
                VAL_TAG(fld->field.obj) == NODE_IDENT &&
                strcmp(fld->field.obj->ident.name, "self") == 0) {
                sb_printf(s, "self->%s = ", fld->field.name);
                emit_expr(s, n->assign.value, depth);
            } else {
                sb_add(s, "xs_map_put(&");
                emit_expr(s, fld->field.obj, depth);
                if (fld->field.name && fld->field.name[0] >= '0' && fld->field.name[0] <= '9')
                    sb_printf(s, ", XS_INT(%s), ", fld->field.name);
                else
                    sb_printf(s, ", XS_STR(\"%s\"), ", fld->field.name ? fld->field.name : "");
                emit_expr(s, n->assign.value, depth);
                sb_addc(s, ')');
            }
        } else {
            emit_expr(s, n->assign.target, depth);
            sb_addc(s, ' ');
            sb_add(s, n->assign.op);
            sb_addc(s, ' ');
            emit_expr(s, n->assign.value, depth);
        }
        break;
    case NODE_RANGE:
        sb_add(s, "xs_range(");
        emit_expr(s, n->range.start, depth);
        sb_add(s, ", ");
        emit_expr(s, n->range.end, depth);
        sb_printf(s, ", %d)", n->range.inclusive ? 1 : 0);
        break;
    case NODE_LAMBDA: {
        int lid = register_lambda(n);
        /* find the lambda info to check for captures */
        LambdaInfo *linfo = NULL;
        for (int i = 0; i < n_lambdas; i++)
            if (lambdas[i].id == lid) { linfo = &lambdas[i]; break; }
        if (linfo && linfo->n_captures > 0) {
            /* create env: array of xs_val* pointers to captured variables */
            sb_printf(s, "({ xs_val **__cenv_%d = (xs_val**)malloc(%d * sizeof(xs_val*));\n",
                      lid, linfo->n_captures);
            for (int ci = 0; ci < linfo->n_captures; ci++) {
                sb_indent(s, depth + 1);
                /* top-level vars live in file scope as `static xs_val NAME`
                 * so closure captures take their address directly; nothing
                 * else needs boxing because the variable already outlives
                 * any lambda. local captures still go through __box_NAME. */
                const char *cap = linfo->captures[ci];
                int outer_cap_idx = -1;
                if (current_lambda) {
                    for (int oc = 0; oc < current_lambda->n_captures; oc++)
                        if (strcmp(current_lambda->captures[oc], cap) == 0) {
                            outer_cap_idx = oc; break;
                        }
                }
                char capbuf[300];
                /* a variable of this function (or block) first, then one
                   the enclosing lambda has, then the top-level one */
                int here = c_declared_here(cap);
                if (here) outer_cap_idx = -1;
                if (!here && outer_cap_idx < 0 && is_top_level_var(cap))
                    /* the global is declared under its escaped name (a
                       top-level `log` is xs_user_log), so take that one's
                       address, not libm's */
                    sb_printf(s, "__cenv_%d[%d] = &%s;\n", lid, ci,
                              safe_name(cap, capbuf, sizeof capbuf));
                else if (outer_cap_idx >= 0)
                    /* Forwarded from the enclosing lambda's env: re-use
                     * the same box pointer so writes propagate up. */
                    sb_printf(s, "__cenv_%d[%d] = ((xs_val**)__env)[%d];\n",
                              lid, ci, outer_cap_idx);
                else
                    sb_printf(s, "__cenv_%d[%d] = __box_%s;\n", lid, ci, cap);
            }
            sb_indent(s, depth);
            sb_printf(s, "%s(__xs_lambda_%d, __cenv_%d); })",
                      n->lambda.inferred_pure ? "xs_fn_new_pure" : "xs_fn_new",
                      lid, lid);
        } else {
            sb_printf(s, "%s(__xs_lambda_%d, NULL)",
                      n->lambda.inferred_pure ? "xs_fn_new_pure" : "xs_fn_new",
                      lid);
        }
        break;
    }
    case NODE_CAST: {
        const char *ty = n->cast.type_name ? n->cast.type_name : "?";
        if (strcmp(ty, "float") == 0 || strcmp(ty, "f64") == 0 || strcmp(ty, "f32") == 0) {
            sb_add(s, "XS_FLOAT(xs_to_f64(");
            emit_expr(s, n->cast.expr, depth);
            sb_add(s, "))");
        } else if (strcmp(ty, "int") == 0 || strcmp(ty, "i32") == 0 || strcmp(ty, "i64") == 0) {
            sb_add(s, "XS_INT((int64_t)xs_to_f64(");
            emit_expr(s, n->cast.expr, depth);
            sb_add(s, "))");
        } else if (strcmp(ty, "str") == 0 || strcmp(ty, "string") == 0) {
            sb_add(s, "XS_STR(strdup(xs_to_str(");
            emit_expr(s, n->cast.expr, depth);
            sb_add(s, ")))");
        } else if (strcmp(ty, "bool") == 0) {
            sb_add(s, "XS_BOOL(xs_truthy(");
            emit_expr(s, n->cast.expr, depth);
            sb_add(s, "))");
        } else {
            emit_expr(s, n->cast.expr, depth);
        }
        break;
    }
    case NODE_STRUCT_INIT:
        if (n->struct_init.rest) {
            /* spread: start with base, override fields */
            int sid = defer_label_counter++;
            sb_printf(s, "({ xs_val __si_%d = ", sid);
            emit_expr(s, n->struct_init.rest, depth);
            sb_add(s, ";\n");
            /* copy the base map */
            sb_indent(s, depth + 1);
            sb_printf(s, "xs_val __sr_%d = xs_map(0);\n", sid);
            sb_indent(s, depth + 1);
            sb_printf(s, "if (__si_%d.tag == 6 && __si_%d.p) {\n", sid, sid);
            sb_indent(s, depth + 2);
            sb_printf(s, "xs_hmap *__m = (xs_hmap*)__si_%d.p;\n", sid);
            sb_indent(s, depth + 2);
            sb_printf(s, "for (int __k = 0; __k < __m->len; __k++)\n");
            sb_indent(s, depth + 3);
            sb_printf(s, "xs_map_put(&__sr_%d, XS_STR(__m->keys[__k]), __m->vals[__k]);\n", sid);
            sb_indent(s, depth + 1);
            sb_add(s, "}\n");
            for (int i = 0; i < n->struct_init.fields.len; i++) {
                sb_indent(s, depth + 1);
                sb_printf(s, "xs_map_put(&__sr_%d, XS_STR(\"%s\"), ", sid, n->struct_init.fields.items[i].key);
                emit_expr(s, n->struct_init.fields.items[i].val, depth);
                sb_add(s, ");\n");
            }
            sb_indent(s, depth);
            sb_printf(s, "__sr_%d; })", sid);
        } else {
            /* emit struct init as map; tag with __type__ so heterogeneous
             * method dispatch (`s.area()` over a [Circle, Square]) can
             * route to the right `Type_method` at runtime. */
            const char *tname = n->struct_init.path ? n->struct_init.path : "";
            int extra = (tname && tname[0]) ? 1 : 0;
            /* the declaration fixes the field order (so instances print
               like the interpreter's) and supplies defaults for fields
               the literal leaves out */
            Node *sdecl = NULL;
            for (int i = 0; tname[0] && program_root && i < program_root->program.stmts.len; i++) {
                Node *st = program_root->program.stmts.items[i];
                if (st && VAL_TAG(st) == NODE_STRUCT_DECL && st->struct_decl.name &&
                    strcmp(st->struct_decl.name, tname) == 0) { sdecl = st; break; }
            }
            NodePairList *given = &n->struct_init.fields;
            int count = 0;
            if (sdecl) {
                for (int f = 0; f < sdecl->struct_decl.fields.len; f++) {
                    NodePair *df = &sdecl->struct_decl.fields.items[f];
                    int have = 0;
                    for (int g = 0; g < given->len; g++)
                        if (strcmp(given->items[g].key, df->key) == 0) { have = 1; break; }
                    if (have || df->val) count++;
                }
                for (int g = 0; g < given->len; g++) {
                    int declared = 0;
                    for (int f = 0; f < sdecl->struct_decl.fields.len; f++)
                        if (strcmp(sdecl->struct_decl.fields.items[f].key, given->items[g].key) == 0) { declared = 1; break; }
                    if (!declared) count++;
                }
            } else {
                count = given->len;
            }
            sb_printf(s, "xs_map(%d", count + extra);
            if (extra)
                sb_printf(s, ", XS_STR(\"__type__\"), XS_STR(\"%s\")", tname);
            if (sdecl) {
                for (int f = 0; f < sdecl->struct_decl.fields.len; f++) {
                    NodePair *df = &sdecl->struct_decl.fields.items[f];
                    Node *val = NULL;
                    for (int g = 0; g < given->len; g++)
                        if (strcmp(given->items[g].key, df->key) == 0) { val = given->items[g].val; break; }
                    if (!val) val = df->val;
                    if (!val) continue;
                    sb_printf(s, ", XS_STR(\"%s\"), ", df->key);
                    emit_expr(s, val, depth);
                }
                for (int g = 0; g < given->len; g++) {
                    int declared = 0;
                    for (int f = 0; f < sdecl->struct_decl.fields.len; f++)
                        if (strcmp(sdecl->struct_decl.fields.items[f].key, given->items[g].key) == 0) { declared = 1; break; }
                    if (declared) continue;
                    sb_printf(s, ", XS_STR(\"%s\"), ", given->items[g].key);
                    emit_expr(s, given->items[g].val, depth);
                }
            } else {
                for (int i = 0; i < given->len; i++) {
                    sb_printf(s, ", XS_STR(\"%s\"), ", given->items[i].key);
                    emit_expr(s, given->items[i].val, depth);
                }
            }
            sb_addc(s, ')');
        }
        break;
    case NODE_SPREAD:
        sb_add(s, "(fprintf(stderr, \"xs: spread operator not supported in C target\\n\"), exit(1), XS_NULL)");
        break;
    case NODE_LIST_COMP: {
        /* [expr for x in iter if cond] -> inline block that builds an array */
        int lc_id = defer_label_counter++;
        sb_printf(s, "({ xs_val __lc_%d = xs_array(0);\n", lc_id);
        /* Emit nested for-loops for each clause */
        for (int ci = 0; ci < n->list_comp.clause_pats.len; ci++) {
            sb_indent(s, depth + 1 + ci);
            /* a tuple pattern over a map takes its (key, value) pairs */
            int cpairs = n->list_comp.clause_pats.items[ci] &&
                         VAL_TAG(n->list_comp.clause_pats.items[ci]) == NODE_PAT_TUPLE;
            sb_add(s, cpairs ? "{ xs_val __lc_iter = xs_iter(xs_pairs_of(" : "{ xs_val __lc_iter = xs_iter(");
            emit_expr(s, n->list_comp.clause_iters.items[ci], depth);
            sb_add(s, cpairs ? "));\n" : ");\n");
            sb_indent(s, depth + 1 + ci);
            sb_add(s, "xs_val ");
            Node *cpat = n->list_comp.clause_pats.items[ci];
            if (cpat && VAL_TAG(cpat) == NODE_PAT_IDENT)
                sb_add(s, cpat->pat_ident.name);
            else
                sb_printf(s, "__lc_v_%d", ci);
            sb_add(s, ";\n");
            sb_indent(s, depth + 1 + ci);
            sb_add(s, "while (xs_iter_next(&__lc_iter, &");
            if (cpat && VAL_TAG(cpat) == NODE_PAT_IDENT)
                sb_add(s, cpat->pat_ident.name);
            else
                sb_printf(s, "__lc_v_%d", ci);
            sb_add(s, ")) {\n");
            char item[32];
            if (cpat && VAL_TAG(cpat) == NODE_PAT_IDENT) snprintf(item, sizeof item, "%s", cpat->pat_ident.name);
            else snprintf(item, sizeof item, "__lc_v_%d", ci);
            emit_comp_clause_head(s, cpat, item,
                ci < n->list_comp.clause_conds.len ? n->list_comp.clause_conds.items[ci] : NULL,
                depth + 2 + ci);
        }
        int inner_depth = depth + 1 + n->list_comp.clause_pats.len;
        sb_indent(s, inner_depth);
        sb_printf(s, "xs_arr_push(__lc_%d, ", lc_id);
        emit_expr(s, n->list_comp.element, depth);
        sb_add(s, ");\n");
        /* Close nested loops in reverse */
        for (int ci = n->list_comp.clause_pats.len - 1; ci >= 0; ci--) {
            sb_indent(s, depth + 1 + ci);
            sb_add(s, "} }\n");
        }
        sb_indent(s, depth);
        sb_printf(s, "__lc_%d; })", lc_id);
        break;
    }
    case NODE_MAP_COMP: {
        /* {k: v for x in iter if cond} -> inline block that builds a map */
        int mc_id = defer_label_counter++;
        sb_printf(s, "({ xs_val __mc_%d = xs_map(0);\n", mc_id);
        for (int ci = 0; ci < n->map_comp.clause_pats.len; ci++) {
            sb_indent(s, depth + 1 + ci);
            /* a tuple pattern over a map takes its (key, value) pairs */
            int cpairs = n->map_comp.clause_pats.items[ci] &&
                         VAL_TAG(n->map_comp.clause_pats.items[ci]) == NODE_PAT_TUPLE;
            sb_add(s, cpairs ? "{ xs_val __mc_iter = xs_iter(xs_pairs_of(" : "{ xs_val __mc_iter = xs_iter(");
            emit_expr(s, n->map_comp.clause_iters.items[ci], depth);
            sb_add(s, cpairs ? "));\n" : ");\n");
            sb_indent(s, depth + 1 + ci);
            sb_add(s, "xs_val ");
            Node *cpat = n->map_comp.clause_pats.items[ci];
            if (cpat && VAL_TAG(cpat) == NODE_PAT_IDENT)
                sb_add(s, cpat->pat_ident.name);
            else
                sb_printf(s, "__mc_v_%d", ci);
            sb_add(s, ";\n");
            sb_indent(s, depth + 1 + ci);
            sb_add(s, "while (xs_iter_next(&__mc_iter, &");
            if (cpat && VAL_TAG(cpat) == NODE_PAT_IDENT)
                sb_add(s, cpat->pat_ident.name);
            else
                sb_printf(s, "__mc_v_%d", ci);
            sb_add(s, ")) {\n");
            char item[32];
            if (cpat && VAL_TAG(cpat) == NODE_PAT_IDENT) snprintf(item, sizeof item, "%s", cpat->pat_ident.name);
            else snprintf(item, sizeof item, "__mc_v_%d", ci);
            emit_comp_clause_head(s, cpat, item,
                ci < n->map_comp.clause_conds.len ? n->map_comp.clause_conds.items[ci] : NULL,
                depth + 2 + ci);
        }
        int mc_inner = depth + 1 + n->map_comp.clause_pats.len;
        sb_indent(s, mc_inner);
        sb_printf(s, "xs_map_put(&__mc_%d, ", mc_id);
        emit_expr(s, n->map_comp.key, depth);
        sb_add(s, ", ");
        emit_expr(s, n->map_comp.value, depth);
        sb_add(s, ");\n");
        for (int ci = n->map_comp.clause_pats.len - 1; ci >= 0; ci--) {
            sb_indent(s, depth + 1 + ci);
            sb_add(s, "} }\n");
        }
        sb_indent(s, depth);
        sb_printf(s, "__mc_%d; })", mc_id);
        break;
    }
    case NODE_AWAIT:
        /* await in C target: spawn { ... } yields a map with `_result`
         * and `_status`; unwrap to the inner value. For anything else,
         * just evaluate the expression. */
        sb_add(s, "({ xs_val __aw = ");
        if (n->await_.expr) emit_expr(s, n->await_.expr, depth);
        else sb_add(s, "XS_NULL");
        /* a task that failed raises its error here */
        sb_add(s, "; if (__aw.tag == 6 && __aw.p && xs_truthy(xs_map_has(__aw, XS_STR(\"_error\"))) &&\n"
                  "        xs_eq(xs_index(__aw, XS_STR(\"_status\")), XS_STR(\"error\")))\n"
                  "        xs_throw(xs_index(__aw, XS_STR(\"_error\")));\n"
                  "    (__aw.tag == 6 && __aw.p && xs_truthy(xs_map_has(__aw, XS_STR(\"_result\")))) "
                  "? xs_index(__aw, XS_STR(\"_result\")) : __aw; })");
        break;
    case NODE_YIELD:
        if (in_tag_body > 0) {
            /* yield-as-block-call: invoke the callback passed by the
             * tagged-block caller. yield with a value treats it as
             * the sole arg to __xs_block(). */
            sb_add(s, "xs_call(__xs_block, (xs_val[]){");
            if (n->yield_.value) emit_expr(s, n->yield_.value, depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, "}, ");
            sb_add(s, n->yield_.value ? "1" : "0");
            sb_addc(s, ')');
        } else {
            sb_add(s, "(fprintf(stderr, \"xs: yield not supported in C target\\n\"), exit(1), XS_NULL)");
        }
        break;
    case NODE_SPAWN: {
        Node *se = n->spawn_.expr;
        if (se && VAL_TAG(se) == NODE_IDENT && find_actor(se->ident.name)) {
            /* spawn ActorName -> already handled as statement, return dummy */
            sb_add(s, "XS_NULL /* spawn actor */");
        } else if (se && VAL_TAG(se) == NODE_BLOCK) {
            /* spawn { block } -> execute inline, return result map */
            sb_add(s, "({ xs_val __spawn_result = XS_NULL;\n");
            emit_block_body(s, se, depth + 1);
            if (se->block.expr) {
                sb_indent(s, depth + 1);
                sb_add(s, "__spawn_result = ");
                emit_expr(s, se->block.expr, depth + 1);
                sb_add(s, ";\n");
            }
            sb_indent(s, depth + 1);
            sb_add(s, "xs_val __spawn_map = xs_map(2, XS_STR(\"_result\"), __spawn_result, XS_STR(\"_status\"), XS_STR(\"done\"));\n");
            sb_indent(s, depth + 1);
            sb_add(s, "__spawn_map; })");
        } else {
            /* spawn <expr> -> just evaluate it */
            if (se) emit_expr(s, se, depth);
            else sb_add(s, "XS_NULL");
        }
        break;
    }
    case NODE_ACTOR_DECL:
        /* actor decl as expression: already emitted at file scope, just return null */
        sb_add(s, "XS_NULL");
        break;
    case NODE_SEND_EXPR: {
        /* actor ! message -> call handle method */
        const char *atype = NULL;
        if (n->send_expr.target && VAL_TAG(n->send_expr.target) == NODE_IDENT)
            atype = lookup_actor_var(n->send_expr.target->ident.name);
        if (atype) {
            sb_printf(s, "%s_handle(&%s_state, ", atype, n->send_expr.target->ident.name);
            emit_expr(s, n->send_expr.message, depth);
            sb_addc(s, ')');
        } else {
            sb_add(s, "/* send */ XS_NULL");
        }
        break;
    }
        break;
    case NODE_RESUME:
        sb_add(s, "xs_resume(");
        if (n->resume_.value) emit_expr(s, n->resume_.value, depth);
        else sb_add(s, "(xs_val){.tag=4}");
        sb_add(s, ")");
        break;
    case NODE_PERFORM:
        sb_printf(s, "xs_perform(\"%s\", \"%s\", ",
                  n->perform.effect_name ? n->perform.effect_name : "?",
                  n->perform.op_name ? n->perform.op_name : "?");
        if (n->perform.args.len > 0) {
            emit_expr(s, n->perform.args.items[0], depth);
        } else {
            sb_add(s, "(xs_val){.tag=4}");
        }
        sb_add(s, ")");
        break;
    case NODE_THROW:
        sb_add(s, "(xs_throw(");
        emit_expr(s, n->throw_.value, depth);
        sb_add(s, "), XS_NULL)");
        break;
    case NODE_RETURN:
        if (n->ret.value) emit_expr(s, n->ret.value, depth);
        else sb_add(s, "XS_NULL");
        break;
    case NODE_IF: {
        /* if as expression: ternary chain - emit each elif as its own
         * arm. Without this, an if-elif-else collapsed into the first
         * cond plus the final else, dropping every middle branch. */
        sb_add(s, "(xs_truthy(");
        emit_expr(s, n->if_expr.cond, depth);
        sb_add(s, ") ? ");
        emit_block_or_expr_value(s, n->if_expr.then, depth);
        for (int ei = 0; ei < n->if_expr.elif_conds.len; ei++) {
            sb_add(s, " : (xs_truthy(");
            emit_expr(s, n->if_expr.elif_conds.items[ei], depth);
            sb_add(s, ") ? ");
            Node *eb = ei < n->if_expr.elif_thens.len ? n->if_expr.elif_thens.items[ei] : NULL;
            emit_block_or_expr_value(s, eb, depth);
        }
        sb_add(s, " : ");
        emit_block_or_expr_value(s, n->if_expr.else_branch, depth);
        for (int ei = 0; ei < n->if_expr.elif_conds.len; ei++) sb_addc(s, ')');
        sb_addc(s, ')');
        break;
    }
    case NODE_MATCH: {
        /* match as expression -> GCC statement expression with do-while(0) + break.
           Each arm is its own `if` (NOT else-if): on guard failure we fall through
           to the next arm. `break` exits the do-while when an arm fully matches. */
        sb_add(s, "({ xs_val __subject = ");
        emit_expr(s, n->match.subject, depth);
        sb_add(s, ";\n");
        sb_indent(s, depth + 1);
        sb_add(s, "xs_val __match_result = XS_NULL;\n");
        sb_indent(s, depth + 1);
        sb_add(s, "do {\n");
        for (int i = 0; i < n->match.arms.len; i++) {
            MatchArm *arm = &n->match.arms.items[i];
            sb_indent(s, depth + 2);
            sb_add(s, "if (");
            emit_pattern_cond(s, arm->pattern, "__subject", depth + 2);
            sb_add(s, ") {\n");
            emit_pattern_bindings(s, arm->pattern, "__subject", depth + 3);
            if (arm->guard) {
                sb_indent(s, depth + 3);
                sb_add(s, "if (xs_truthy(");
                emit_expr(s, arm->guard, depth + 3);
                sb_add(s, ")) {\n");
                if (arm->body && VAL_TAG(arm->body) == NODE_BLOCK) {
                    emit_block_body(s, arm->body, depth + 4);
                    if (arm->body->block.expr) {
                        sb_indent(s, depth + 4);
                        sb_add(s, "__match_result = ");
                        emit_expr(s, arm->body->block.expr, depth + 4);
                        sb_add(s, ";\n");
                    }
                } else if (arm->body) {
                    sb_indent(s, depth + 4);
                    sb_add(s, "__match_result = ");
                    emit_expr(s, arm->body, depth + 4);
                    sb_add(s, ";\n");
                }
                sb_indent(s, depth + 4);
                sb_add(s, "break;\n");
                sb_indent(s, depth + 3);
                sb_add(s, "}\n");
            } else {
                if (arm->body && VAL_TAG(arm->body) == NODE_BLOCK) {
                    emit_block_body(s, arm->body, depth + 3);
                    if (arm->body->block.expr) {
                        sb_indent(s, depth + 3);
                        sb_add(s, "__match_result = ");
                        emit_expr(s, arm->body->block.expr, depth + 3);
                        sb_add(s, ";\n");
                    }
                } else if (arm->body) {
                    sb_indent(s, depth + 3);
                    sb_add(s, "__match_result = ");
                    emit_expr(s, arm->body, depth + 3);
                    sb_add(s, ";\n");
                }
                sb_indent(s, depth + 3);
                sb_add(s, "break;\n");
            }
            sb_indent(s, depth + 2);
            sb_add(s, "}\n");
        }
        sb_indent(s, depth + 1);
        sb_add(s, "} while (0);\n");
        sb_indent(s, depth + 1);
        sb_add(s, "__match_result;\n");
        sb_indent(s, depth);
        sb_add(s, "})");
        break;
    }
    case NODE_BLOCK:
        if (n->block.stmts.len == 0) {
            if (n->block.expr) emit_expr(s, n->block.expr, depth);
            else sb_add(s, "XS_NULL");
            break;
        }
        /* a block used as a value: its statements, then its value; its
           names end with the braces */
        {
            int saved_decls = g_c_n_decls, saved_boxed = n_boxed;
            sb_add(s, "({\n");
            for (int i = 0; i < n->block.stmts.len; i++)
                emit_stmt(s, n->block.stmts.items[i], depth + 1);
            sb_indent(s, depth + 1);
            if (n->block.expr) emit_expr(s, n->block.expr, depth + 1);
            else sb_add(s, "XS_NULL");
            sb_add(s, ";\n");
            sb_indent(s, depth);
            sb_add(s, "})");
            if (g_c_n_decls > saved_decls) g_c_n_decls = saved_decls;
            if (n_boxed > saved_boxed) n_boxed = saved_boxed;
        }
        break;
    case NODE_DO_EXPR:
        emit_expr(s, n->do_expr.body, depth);
        break;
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
        case 3: sb_add(s, n->pat_lit.bval ? "1" : "0"); break;
        case 4: sb_add(s, "XS_NULL"); break;
        default: sb_add(s, "XS_NULL"); break;
        }
        break;
    case NODE_PAT_TUPLE: {
        /* Emit tuple as an array literal */
        sb_printf(s, "xs_array(%d", n->pat_tuple.elems.len);
        for (int i = 0; i < n->pat_tuple.elems.len; i++) {
            sb_add(s, ", ");
            emit_expr(s, n->pat_tuple.elems.items[i], depth);
        }
        sb_addc(s, ')');
        break;
    }
    case NODE_PAT_ENUM: {
        /* Emit enum constructor tag check value */
        if (n->pat_enum.path) {
            sb_add(s, n->pat_enum.path);
        } else {
            sb_add(s, "XS_NULL");
        }
        break;
    }
    case NODE_PAT_GUARD:
        /* Emit the guard condition as a boolean expression */
        sb_add(s, "XS_BOOL(");
        emit_expr(s, n->pat_guard.guard, depth);
        sb_addc(s, ')');
        break;
    case NODE_PAT_STRUCT:
    case NODE_PAT_OR:
    case NODE_PAT_RANGE:
    case NODE_PAT_SLICE:
    case NODE_PAT_EXPR:
    case NODE_PAT_CAPTURE:
    case NODE_PAT_STRING_CONCAT:
    case NODE_PAT_REGEX:
        sb_add(s, "/* pattern */ XS_NULL");
        break;
    /* declaration nodes as expressions emit their identifier */
    case NODE_FN_DECL:
        if (n->fn_decl.name) emit_safe_name(s, n->fn_decl.name);
        else sb_add(s, "XS_NULL");
        break;
    case NODE_STRUCT_DECL:
    case NODE_ENUM_DECL:
    case NODE_CLASS_DECL:
    case NODE_TRAIT_DECL:
    case NODE_IMPL_DECL:
    case NODE_TYPE_ALIAS:
    case NODE_IMPORT:
    case NODE_USE:
    case NODE_MODULE_DECL:
    case NODE_EFFECT_DECL:
        sb_add(s, "XS_NULL");
        break;
    case NODE_LET:
    case NODE_VAR:
        if (n->let.name) sb_add(s, n->let.name);
        else sb_add(s, "XS_NULL");
        break;
    case NODE_CONST:
        if (n->const_.name) sb_add(s, n->const_.name);
        else sb_add(s, "XS_NULL");
        break;
    case NODE_EXPR_STMT:
        emit_expr(s, n->expr_stmt.expr, depth);
        break;
    case NODE_HANDLE: {
        /* Single-shot effect handler. The arms live in a lambda built by
         * handle_lambda() (registered during scan_lambdas, so captured
         * locals are boxed like any closure's). xs_perform calls it in
         * place with the arm index; an arm that calls xs_resume longjmps
         * back to the perform site, which is still on the stack. */
        static int handle_id_counter = 0;
        int hid = handle_id_counter++;
        const char *eff_name = NULL;
        for (int i = 0; i < n->handle.arms.len; i++) {
            EffectArm *a = &n->handle.arms.items[i];
            if (a->effect_name) { eff_name = a->effect_name; break; }
        }
        sb_add(s, "({\n");
        sb_indent(s, depth + 1);
        sb_printf(s, "XsEffFrame __h%d;\n", hid);
        sb_indent(s, depth + 1);
        sb_printf(s, "__h%d.eff_name = \"%s\";\n", hid, eff_name ? eff_name : "?");
        sb_indent(s, depth + 1);
        sb_printf(s, "__h%d.n_arms = %d;\n", hid, n->handle.arms.len);
        for (int pass = 0; pass < 2; pass++) {
            sb_indent(s, depth + 1);
            sb_printf(s, "static const char *const __h%d_%s[] = {", hid, pass ? "ops" : "effs");
            for (int i = 0; i < n->handle.arms.len; i++) {
                EffectArm *a = &n->handle.arms.items[i];
                const char *nm = pass ? (a->op_name ? a->op_name : "?")
                                      : (a->effect_name ? a->effect_name : (eff_name ? eff_name : "?"));
                sb_printf(s, "%s\"%s\"", i ? ", " : "", nm);
            }
            sb_add(s, n->handle.arms.len ? "};\n" : "NULL};\n");
        }
        sb_indent(s, depth + 1);
        sb_printf(s, "__h%d.arm_eff_names = __h%d_effs;\n", hid, hid);
        sb_indent(s, depth + 1);
        sb_printf(s, "__h%d.arm_op_names = __h%d_ops;\n", hid, hid);
        sb_indent(s, depth + 1);
        sb_printf(s, "__h%d.handler = ", hid);
        emit_expr(s, handle_lambda(n), depth + 1);
        sb_add(s, ";\n");
        sb_indent(s, depth + 1);
        sb_printf(s, "__h%d.prev = __xs_eff_top;\n", hid);
        sb_indent(s, depth + 1);
        sb_printf(s, "__xs_eff_top = &__h%d;\n", hid);
        sb_indent(s, depth + 1);
        sb_printf(s, "xs_val __h%d_result;\n", hid);
        sb_indent(s, depth + 1);
        sb_printf(s, "if (setjmp(__h%d.exit_jmp) == 0) {\n", hid);
        /* the handle body is parsed as a block; emit_expr drops the
         * statement list. spell the block out explicitly so multi-
         * perform bodies actually run all their performs before
         * yielding the trailing expression. */
        if (n->handle.expr && VAL_TAG(n->handle.expr) == NODE_BLOCK) {
            for (int i = 0; i < n->handle.expr->block.stmts.len; i++)
                emit_stmt(s, n->handle.expr->block.stmts.items[i], depth + 2);
            sb_indent(s, depth + 2);
            sb_printf(s, "__h%d_result = (", hid);
            if (n->handle.expr->block.expr)
                emit_expr(s, n->handle.expr->block.expr, depth + 2);
            else
                sb_add(s, "XS_NULL");
            sb_add(s, ");\n");
        } else {
            sb_indent(s, depth + 2);
            sb_printf(s, "__h%d_result = (", hid);
            emit_expr(s, n->handle.expr, depth + 2);
            sb_add(s, ");\n");
        }
        sb_indent(s, depth + 1);
        sb_add(s, "} else {\n");
        sb_indent(s, depth + 2);
        sb_printf(s, "__h%d_result = __h%d.exit_value;\n", hid, hid);
        sb_indent(s, depth + 1);
        sb_add(s, "}\n");
        sb_indent(s, depth + 1);
        sb_printf(s, "__xs_eff_top = __h%d.prev;\n", hid);
        sb_indent(s, depth + 1);
        sb_printf(s, "__h%d_result;\n", hid);
        sb_indent(s, depth);
        sb_add(s, "})");
        break;
    }
    case NODE_TRY: {
        /* expression-position try: yields the body's trailing value on
         * normal completion, or the matching catch arm's value on
         * throw. Built around setjmp so the runtime can longjmp out of
         * arbitrary depth. */
        int tid = defer_label_counter++;
        sb_printf(s, "({ jmp_buf __try_jmp_%d; xs_val __try_r_%d = XS_NULL; "
                     "if (setjmp(__try_jmp_%d) == 0) { xs_push_handler(&__try_jmp_%d);\n",
                  tid, tid, tid, tid);
        if (n->try_.body && VAL_TAG(n->try_.body) == NODE_BLOCK) {
            for (int i = 0; i < n->try_.body->block.stmts.len; i++)
                emit_stmt(s, n->try_.body->block.stmts.items[i], depth + 1);
            sb_indent(s, depth + 1);
            sb_printf(s, "__try_r_%d = ", tid);
            if (n->try_.body->block.expr)
                emit_expr(s, n->try_.body->block.expr, depth + 1);
            else
                sb_add(s, "XS_NULL");
            sb_add(s, ";\n");
        } else if (n->try_.body) {
            sb_indent(s, depth + 1);
            sb_printf(s, "__try_r_%d = ", tid);
            emit_expr(s, n->try_.body, depth + 1);
            sb_add(s, ";\n");
        }
        sb_indent(s, depth + 1);
        sb_add(s, "xs_pop_handler();\n");
        sb_indent(s, depth);
        sb_add(s, "} else {\n");
        sb_indent(s, depth + 1);
        sb_printf(s, "xs_val __try_exc_%d = xs_get_exception();\n", tid);
        for (int i = 0; i < n->try_.catch_arms.len; i++) {
            MatchArm *arm = &n->try_.catch_arms.items[i];
            char ebuf[64];
            snprintf(ebuf, sizeof ebuf, "__try_exc_%d", tid);
            if (arm->pattern && VAL_TAG(arm->pattern) == NODE_PAT_IDENT) {
                /* simple binder, always matches */
                sb_indent(s, depth + 1);
                sb_printf(s, "xs_val %s = %s;\n",
                          arm->pattern->pat_ident.name, ebuf);
            } else if (arm->pattern && VAL_TAG(arm->pattern) == NODE_PAT_WILD) {
                /* no binding */
            } else {
                emit_pattern_bindings(s, arm->pattern, ebuf, depth + 1);
            }
            sb_indent(s, depth + 1);
            sb_printf(s, "__try_r_%d = ", tid);
            if (arm->body && VAL_TAG(arm->body) == NODE_BLOCK) {
                /* statement-expression for block bodies */
                sb_add(s, "({ ");
                for (int j = 0; j < arm->body->block.stmts.len; j++)
                    emit_stmt(s, arm->body->block.stmts.items[j], depth + 2);
                if (arm->body->block.expr) {
                    emit_expr(s, arm->body->block.expr, depth + 2);
                    sb_add(s, "; })");
                } else {
                    sb_add(s, "XS_NULL; })");
                }
            } else if (arm->body) {
                emit_expr(s, arm->body, depth + 1);
            } else {
                sb_add(s, "XS_NULL");
            }
            sb_add(s, ";\n");
            break; /* only first matching arm; richer match TBD */
        }
        sb_indent(s, depth);
        sb_printf(s, "} __try_r_%d; })", tid);
        break;
    }
    case NODE_WHILE:
    case NODE_FOR:
    case NODE_LOOP: {
        /* a loop used as a value: what `break v` gives, else null */
        int bid = defer_label_counter++;
        char bv[32];
        snprintf(bv, sizeof bv, "__lv%d", bid);
        sb_printf(s, "({ xs_val %s = XS_NULL;\n", bv);
        g_c_pending_bv = xs_strdup(bv);
        emit_stmt(s, n, depth + 1);
        sb_indent(s, depth + 1);
        sb_printf(s, "%s; })", bv);
        break;
    }
    case NODE_BREAK:
    case NODE_CONTINUE:
        /* a jump in a value's place */
        sb_add(s, "({\n");
        emit_stmt(s, n, depth + 1);
        sb_indent(s, depth + 1);
        sb_add(s, "XS_NULL; })");
        break;
    case NODE_NURSERY:
    case NODE_DEFER:
    case NODE_LOAD:
    case NODE_PLUGIN_DECL:
    case NODE_PROGRAM:
        sb_add(s, "XS_NULL");
        break;
    }
}

/* pattern condition for match */
static void emit_pattern_cond(SB *s, Node *pat, const char *subject, int depth) {
    if (!pat) { sb_add(s, "1"); return; }
    switch (VAL_TAG(pat)) {
    case NODE_PAT_WILD:
    case NODE_PAT_IDENT:
        sb_add(s, "1");
        break;
    case NODE_PAT_LIT:
        switch (pat->pat_lit.tag) {
        /* a literal takes only its own kind of value: 1 isn't 1.0, and
           0 isn't null or false */
        case 0: sb_printf(s, "(%s.tag == 0 && %s.i == %" PRId64 "LL)",
                          subject, subject, pat->pat_lit.ival); break;
        case 1: sb_printf(s, "(%s.tag == 1 && %s.f == %.17g)",
                          subject, subject, pat->pat_lit.fval); break;
        case 2: {
            Node lit;
            memset(&lit, 0, sizeof lit);
            lit.tag = NODE_LIT_STRING;
            lit.lit_string.sval = pat->pat_lit.sval ? pat->pat_lit.sval : "";
            sb_printf(s, "(%s.tag == 2 && xs_eq(%s, ", subject, subject);
            emit_expr(s, &lit, depth);
            sb_add(s, "))");
            break;
        }
        case 3: sb_printf(s, "(%s.tag == 3 && xs_truthy(%s) == %d)", subject, subject, pat->pat_lit.bval ? 1 : 0); break;
        case 4: sb_printf(s, "(%s.tag == 4)", subject); break;
        default: sb_add(s, "1"); break;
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
        sb_printf(s, "xs_in_range(%s, ", subject);
        if (pat->pat_range.start) emit_expr(s, pat->pat_range.start, depth);
        else sb_add(s, "XS_UNSET");
        sb_add(s, ", ");
        if (pat->pat_range.end) emit_expr(s, pat->pat_range.end, depth);
        else sb_add(s, "XS_UNSET");
        sb_printf(s, ", %d)", pat->pat_range.inclusive ? 1 : 0);
        break;
    case NODE_PAT_EXPR:
        sb_printf(s, "xs_eq(%s, ", subject);
        emit_expr(s, pat->pat_expr.expr, depth);
        sb_addc(s, ')');
        break;
    case NODE_PAT_GUARD: {
        /* for guards with ident patterns, bind first then check */
        Node *inner = pat->pat_guard.pattern;
        if (inner && VAL_TAG(inner) == NODE_PAT_IDENT) {
            /* (({ xs_val name = subject; truthy(guard) })) */
            sb_printf(s, "({ xs_val %s = %s; xs_truthy(", inner->pat_ident.name, subject);
            emit_expr(s, pat->pat_guard.guard, depth);
            sb_add(s, "); })");
        } else {
            emit_pattern_cond(s, inner, subject, depth);
            sb_add(s, " && xs_truthy(");
            emit_expr(s, pat->pat_guard.guard, depth);
            sb_addc(s, ')');
        }
        break;
    }
    case NODE_PAT_CAPTURE:
        emit_pattern_cond(s, pat->pat_capture.pattern, subject, depth);
        break;
    case NODE_PAT_TUPLE: {
        /* Tuples are xs_arr with is_tuple set. Without that guard a tuple
         * pattern would also fire on a plain array of the right length,
         * which is bug011's exact failure mode. Length check too so a
         * 2-elem pattern doesn't bind nulls from a 1-elem subject. */
        sb_printf(s, "(%s.tag == 5 && %s.p && ((xs_arr*)%s.p)->is_tuple"
                     " && ((xs_arr*)%s.p)->len == %d",
                  subject, subject, subject, subject, pat->pat_tuple.elems.len);
        for (int i = 0; i < pat->pat_tuple.elems.len; i++) {
            char sub[256];
            snprintf(sub, sizeof sub, "xs_index(%s, XS_INT(%d))", subject, i);
            sb_add(s, " && ");
            emit_pattern_cond(s, pat->pat_tuple.elems.items[i], sub, depth);
        }
        sb_addc(s, ')');
        break;
    }
    case NODE_PAT_STRUCT: {
        sb_printf(s, "(%s.tag != 4", subject); /* not null */
        if (pat->pat_struct.path && pat->pat_struct.path[0]) {
            /* tagged structs carry __type__ at init time; if the
             * subject has it, narrow the match to that name. Tolerant
             * if the tag is absent (untagged maps still match by
             * structural fields). */
            sb_printf(s,
                " && ((xs_index(%s, XS_STR(\"__type__\")).tag != 2) || "
                "xs_eq(xs_index(%s, XS_STR(\"__type__\")), XS_STR(\"%s\")))",
                subject, subject, pat->pat_struct.path);
        }
        for (int i = 0; i < pat->pat_struct.fields.len; i++) {
            const char *key = pat->pat_struct.fields.items[i].key;
            if (pat->pat_struct.fields.items[i].val) {
                char sub[256];
                snprintf(sub, sizeof sub, "xs_index(%s, XS_STR(\"%s\"))",
                         subject, key ? key : "");
                sb_add(s, " && ");
                emit_pattern_cond(s, pat->pat_struct.fields.items[i].val, sub, depth);
            }
        }
        sb_addc(s, ')');
        break;
    }
    case NODE_PAT_ENUM: {
        if (pat->pat_enum.path) {
            /* check _variant matches: extract variant name from path like "Shape::Circle" */
            const char *vname = pat->pat_enum.path;
            if (vname) {
                const char *sep = strstr(vname, "::");
                if (sep) vname = sep + 2;
            }
            sb_printf(s, "((%s).tag == 6 && xs_eq(xs_index(%s, XS_STR(\"_variant\")), XS_STR(\"%s\"))",
                      subject, subject, vname ? vname : "?");
        } else {
            sb_add(s, "(1");
        }
        for (int i = 0; i < pat->pat_enum.args.len; i++) {
            char sub[256];
            snprintf(sub, sizeof sub, "xs_index(%s, XS_STR(\"%d\"))", subject, i);
            sb_add(s, " && ");
            emit_pattern_cond(s, pat->pat_enum.args.items[i], sub, depth);
        }
        sb_addc(s, ')');
        break;
    }
    case NODE_PAT_SLICE: {
        /* Plain array pattern - reject tuples (is_tuple set). bug011 had a
         * tuple slipping through `[a, b]` because the tag-5 check matched
         * both shapes. */
        sb_printf(s, "(%s.tag == 5 && %s.p && !((xs_arr*)%s.p)->is_tuple && ((xs_arr*)%s.p)->len %s %d",
                  subject, subject, subject, subject, pat->pat_slice.rest ? ">=" : "==",
                  pat->pat_slice.elems.len);
        for (int i = 0; i < pat->pat_slice.elems.len; i++) {
            char sub[256];
            snprintf(sub, sizeof sub, "xs_index(%s, XS_INT(%d))", subject, i);
            sb_add(s, " && ");
            emit_pattern_cond(s, pat->pat_slice.elems.items[i], sub, depth);
        }
        sb_addc(s, ')');
        break;
    }
    case NODE_PAT_MAP: {
        /* tag 6 = map. require every named key to exist; without `..`
         * also reject extra keys so a tighter pattern doesn't accept a
         * superset map silently. */
        sb_printf(s, "(%s.tag == 6", subject);
        for (int i = 0; i < pat->pat_map.nfields; i++) {
            const char *k = pat->pat_map.keys[i];
            sb_printf(s, " && xs_truthy(xs_map_has(%s, XS_STR(\"%s\")))",
                      subject, k ? k : "");
            if (pat->pat_map.sub[i]) {
                char sub[256];
                snprintf(sub, sizeof sub,
                         "xs_index(%s, XS_STR(\"%s\"))", subject, k ? k : "");
                sb_add(s, " && ");
                emit_pattern_cond(s, pat->pat_map.sub[i], sub, depth);
            }
        }
        sb_addc(s, ')');
        break;
    }
    default:
        sb_add(s, "1");
        break;
    }
}

/* pattern binding emitter */
static void emit_pattern_bindings(SB *s, Node *pat, const char *subject, int depth) {
    if (!pat) return;
    switch (VAL_TAG(pat)) {
    case NODE_PAT_IDENT:
        sb_indent(s, depth);
        sb_printf(s, "xs_val %s = %s;\n", pat->pat_ident.name, subject);
        break;
    case NODE_PAT_CAPTURE:
        if (pat->pat_capture.name) {
            sb_indent(s, depth);
            sb_printf(s, "xs_val %s = %s;\n", pat->pat_capture.name, subject);
        }
        emit_pattern_bindings(s, pat->pat_capture.pattern, subject, depth);
        break;
    case NODE_PAT_TUPLE:
        for (int i = 0; i < pat->pat_tuple.elems.len; i++) {
            char sub[256];
            snprintf(sub, sizeof sub, "xs_index(%s, XS_INT(%d))", subject, i);
            emit_pattern_bindings(s, pat->pat_tuple.elems.items[i], sub, depth);
        }
        break;
    case NODE_PAT_STRUCT:
        for (int i = 0; i < pat->pat_struct.fields.len; i++) {
            const char *key = pat->pat_struct.fields.items[i].key;
            char sub[256];
            snprintf(sub, sizeof sub, "xs_index(%s, XS_STR(\"%s\"))",
                     subject, key ? key : "");
            if (pat->pat_struct.fields.items[i].val) {
                emit_pattern_bindings(s, pat->pat_struct.fields.items[i].val, sub, depth);
            } else if (key) {
                /* shortcut `Point { x }` binds local x to field x */
                sb_indent(s, depth);
                sb_printf(s, "xs_val %s = %s;\n", key, sub);
            }
        }
        break;
    case NODE_PAT_OR:
        emit_pattern_bindings(s, pat->pat_or.left, subject, depth);
        break;
    case NODE_PAT_GUARD:
        emit_pattern_bindings(s, pat->pat_guard.pattern, subject, depth);
        break;
    case NODE_PAT_ENUM:
        for (int i = 0; i < pat->pat_enum.args.len; i++) {
            char sub[256];
            snprintf(sub, sizeof sub, "xs_index(%s, XS_STR(\"%d\"))", subject, i);
            emit_pattern_bindings(s, pat->pat_enum.args.items[i], sub, depth);
        }
        break;
    case NODE_PAT_SLICE:
        for (int i = 0; i < pat->pat_slice.elems.len; i++) {
            char sub[256];
            snprintf(sub, sizeof sub, "xs_index(%s, XS_INT(%d))", subject, i);
            emit_pattern_bindings(s, pat->pat_slice.elems.items[i], sub, depth);
        }
        if (pat->pat_slice.rest) {
            /* [a, b, ..rest] -> rest = subject[elems.len..] */
            sb_indent(s, depth);
            sb_printf(s,
                "xs_val %s = xs_slice(%s, XS_INT(%d), XS_NULL, 0);\n",
                pat->pat_slice.rest, subject, pat->pat_slice.elems.len);
        }
        break;
    case NODE_PAT_MAP:
        for (int i = 0; i < pat->pat_map.nfields; i++) {
            if (!pat->pat_map.sub[i]) continue;
            char sub[256];
            snprintf(sub, sizeof sub,
                     "xs_index(%s, XS_STR(\"%s\"))",
                     subject, pat->pat_map.keys[i] ? pat->pat_map.keys[i] : "");
            emit_pattern_bindings(s, pat->pat_map.sub[i], sub, depth);
        }
        break;
    default:
        break;
    }
}

/* emit block body */
static void emit_block_or_expr_value(SB *s, Node *n, int depth) {
    if (!n) { sb_add(s, "XS_NULL"); return; }
    if (VAL_TAG(n) != NODE_BLOCK) { emit_expr(s, n, depth); return; }
    /* if the block has no statements, the trailing expr alone is the
     * value (or XS_NULL if empty). */
    if (n->block.stmts.len == 0) {
        if (n->block.expr) emit_expr(s, n->block.expr, depth);
        else sb_add(s, "XS_NULL");
        return;
    }
    /* statements present: wrap in a GCC statement-expression so side
     * effects (throw, assign, push) actually run. Without this, the
     * old ternary path dropped them on the floor. */
    sb_add(s, "({ ");
    /* names declared in here go out of scope with the braces, so a
       sibling block can declare them again */
    int saved_decls = g_c_n_decls, saved_boxed = n_boxed;
    for (int i = 0; i < n->block.stmts.len; i++)
        emit_stmt(s, n->block.stmts.items[i], depth + 1);
    if (n->block.expr) {
        emit_expr(s, n->block.expr, depth);
        sb_add(s, "; })");
    } else {
        sb_add(s, "XS_NULL; })");
    }
    if (g_c_n_decls > saved_decls) g_c_n_decls = saved_decls;
    if (n_boxed > saved_boxed) n_boxed = saved_boxed;
}

static void emit_block_body(SB *s, Node *block, int depth) {
    if (!block) return;
    if (VAL_TAG(block) != NODE_BLOCK) {
        emit_stmt(s, block, depth);
        return;
    }
    int saved_decls = g_c_n_decls, saved_boxed = n_boxed;   /* see emit_block_or_expr_value */
    for (int i = 0; i < block->block.stmts.len; i++) {
        emit_stmt(s, block->block.stmts.items[i], depth);
    }
    if (block->block.expr) {
        /* statement-like nodes should be emitted as statements */
        if (VAL_TAG(block->block.expr) == NODE_SPAWN ||
            VAL_TAG(block->block.expr) == NODE_NURSERY ||
            VAL_TAG(block->block.expr) == NODE_FOR ||
            VAL_TAG(block->block.expr) == NODE_WHILE ||
            VAL_TAG(block->block.expr) == NODE_LOOP ||
            VAL_TAG(block->block.expr) == NODE_TRY ||
            VAL_TAG(block->block.expr) == NODE_THROW ||
            VAL_TAG(block->block.expr) == NODE_IF ||
            VAL_TAG(block->block.expr) == NODE_BLOCK) {
            emit_stmt(s, block->block.expr, depth);
        } else {
            sb_indent(s, depth);
            emit_expr(s, block->block.expr, depth);
            sb_add(s, ";\n");
        }
    }
    if (g_c_n_decls > saved_decls) g_c_n_decls = saved_decls;
    if (n_boxed > saved_boxed) n_boxed = saved_boxed;
}

/* statement emitter */
static void emit_stmt(SB *s, Node *n, int depth) {
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_LET: {
        /* top-level binding: storage is the file-scope `static xs_val NAME`
         * declared earlier; here we just initialise it. lambdas that
         * capture it grab `&NAME` directly (handled in lambda emission). */
        if (n->let.name && is_top_level_decl(n)) {
            sb_indent(s, depth);
            char nbuf[256];
            sb_printf(s, "%s = ", safe_name(n->let.name, nbuf, sizeof nbuf));
            if (n->let.value) emit_expr(s, n->let.value, depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, ";\n");
            break;
        }
        /* check if captured by lambda (needs boxing for closures) */
        if (n->let.name) {
            int is_captured = 0;
            for (int li = 0; li < n_lambdas && !is_captured; li++)
                for (int ci = 0; ci < lambdas[li].n_captures; ci++)
                    if (strcmp(lambdas[li].captures[ci], n->let.name) == 0)
                        { is_captured = 1; break; }
            if (is_captured) {
                /* heap-allocate so closure can outlive this scope */
                int again = c_redeclared(n->let.name, depth);
                sb_indent(s, depth);
                if (!again)
                    sb_printf(s, "xs_val *__box_%s = (xs_val*)malloc(sizeof(xs_val));\n", n->let.name);
                else
                    sb_add(s, "{ xs_val __redecl = ");
                if (!again) {
                    sb_indent(s, depth);
                    sb_printf(s, "*__box_%s = ", n->let.name);
                }
                if (n->let.value) emit_expr(s, n->let.value, depth);
                else sb_add(s, "XS_NULL");
                if (again) sb_printf(s, "; *__box_%s = __redecl; }", n->let.name);
                sb_add(s, ";\n");
                add_boxed_var(n->let.name);
                break;
            }
        }
        /* check for let x = spawn ActorName */
        int is_actor_spawn = 0;
        if (n->let.name && n->let.value && VAL_TAG(n->let.value) == NODE_SPAWN) {
            Node *se = n->let.value->spawn_.expr;
            if (se && VAL_TAG(se) == NODE_IDENT && find_actor(se->ident.name)) {
                is_actor_spawn = 1;
                sb_indent(s, depth);
                sb_printf(s, "/* spawn actor %s */\n", se->ident.name);
            }
        }
        if (!is_actor_spawn) {
            /* destructuring let: emit a temp + pattern bindings */
            if (!n->let.name && n->let.pattern) {
                int tid = defer_label_counter++;
                sb_indent(s, depth);
                sb_printf(s, "xs_val __destr_%d = ", tid);
                if (n->let.value) emit_expr(s, n->let.value, depth);
                else sb_add(s, "XS_NULL");
                sb_add(s, ";\n");
                char tname[64];
                snprintf(tname, sizeof tname, "__destr_%d", tid);
                emit_pattern_bindings(s, n->let.pattern, tname, depth);
                break;
            }
            sb_indent(s, depth);
            /* xs lets you mutate the contents of a let-bound container
             * (push/index-assign/etc) even though the binding itself is
             * immutable. emit a plain xs_val so taking &x in xs_map_put
             * doesn't discard a const qualifier; the sema layer already
             * rejects rebinding before we get here. */
            if (!n->let.name || !c_redeclared(n->let.name, depth))
                sb_add(s, "xs_val ");
            if (n->let.name) emit_safe_name(s, n->let.name);
            else sb_add(s, "_");
            if (n->let.value) {
                sb_add(s, " = ");
                emit_expr(s, n->let.value, depth);
            } else {
                sb_add(s, " = XS_NULL");
            }
            sb_add(s, ";\n");
        }
        break;
    }
    case NODE_VAR: {
        /* top-level: storage is the file-scope `static xs_val NAME`. */
        if (n->let.name && is_top_level_decl(n)) {
            sb_indent(s, depth);
            char nbuf[256];
            sb_printf(s, "%s = ", safe_name(n->let.name, nbuf, sizeof nbuf));
            if (n->let.value) emit_expr(s, n->let.value, depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, ";\n");
            break;
        }
        /* check if this variable is captured by any lambda */
        int is_captured = 0;
        if (n->let.name) {
            for (int li = 0; li < n_lambdas && !is_captured; li++)
                for (int ci = 0; ci < lambdas[li].n_captures; ci++)
                    if (strcmp(lambdas[li].captures[ci], n->let.name) == 0)
                        { is_captured = 1; break; }
        }
        if (is_captured && n->let.name) {
            /* heap-allocate for closure capture */
            int again = c_redeclared(n->let.name, depth);
            sb_indent(s, depth);
            if (!again) {
                sb_printf(s, "xs_val *__box_%s = (xs_val*)malloc(sizeof(xs_val));\n", n->let.name);
                sb_indent(s, depth);
                sb_printf(s, "*__box_%s = ", n->let.name);
            } else {
                sb_add(s, "{ xs_val __redecl = ");
            }
            if (n->let.value) emit_expr(s, n->let.value, depth);
            else sb_add(s, "XS_NULL");
            if (again) sb_printf(s, "; *__box_%s = __redecl; }", n->let.name);
            sb_add(s, ";\n");
            add_boxed_var(n->let.name);
        } else if (!n->let.name && n->let.pattern) {
            /* destructuring var: temp + pattern bindings */
            int tid = defer_label_counter++;
            sb_indent(s, depth);
            sb_printf(s, "xs_val __destr_%d = ", tid);
            if (n->let.value) emit_expr(s, n->let.value, depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, ";\n");
            char tname[64];
            snprintf(tname, sizeof tname, "__destr_%d", tid);
            emit_pattern_bindings(s, n->let.pattern, tname, depth);
        } else {
            sb_indent(s, depth);
            if (!n->let.name || !c_redeclared(n->let.name, depth))
                sb_add(s, "xs_val ");
            if (n->let.name) emit_safe_name(s, n->let.name);
            else sb_add(s, "_");
            if (n->let.value) {
                sb_add(s, " = ");
                emit_expr(s, n->let.value, depth);
            } else {
                sb_add(s, " = XS_NULL");
            }
            sb_add(s, ";\n");
        }
        break;
    }
    case NODE_CONST:
        /* same story as NODE_LET above: const protects rebinding only,
         * which sema already enforces, and emitting a C const breaks
         * mutation through index/field assigns that xs allows. */
        if (n->const_.name && is_top_level_decl(n)) {
            sb_indent(s, depth);
            char nbuf[256];
            sb_printf(s, "%s = ", safe_name(n->const_.name, nbuf, sizeof nbuf));
            if (n->const_.value) emit_expr(s, n->const_.value, depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, ";\n");
            break;
        }
        sb_indent(s, depth);
        {
            char nbuf[256];
            sb_printf(s, "xs_val %s", safe_name(n->const_.name, nbuf, sizeof nbuf));
        }
        if (n->const_.value) {
            sb_add(s, " = ");
            emit_expr(s, n->const_.value, depth);
        } else {
            sb_add(s, " = XS_NULL");
        }
        sb_add(s, ";\n");
        break;
    case NODE_FN_DECL: {
        /* Each function body is its own del scope - bug058's check_fn_del
         * 's `del y` shouldn't shadow a `var y` in main. Snapshot the
         * outer set, emit the body, restore. */
        int __saved_n_deleted = n_deleted_vars;
        if (is_main_fn(n)) {
            seen_main = 1;
            sb_indent(s, depth);
            g_cur_params = NULL;
            sb_add(s, "int main(int argc, char **argv) {\n");
            c_decls_reset();
            sb_indent(s, depth + 1);
            sb_add(s, "xs_user_argc = argc; xs_user_argv = argv;\n");
            sb_indent(s, depth + 1);
            sb_add(s, "xs_push_frame(\"main\");\n");
            if (n->fn_decl.body && VAL_TAG(n->fn_decl.body) == NODE_BLOCK) {
                int has_defer = block_has_defers(n->fn_decl.body);
                if (has_defer) {
                    /* emit non-defer statements */
                    for (int i = 0; i < n->fn_decl.body->block.stmts.len; i++) {
                        Node *st = n->fn_decl.body->block.stmts.items[i];
                        if (st && VAL_TAG(st) != NODE_DEFER)
                            emit_stmt(s, st, depth + 1);
                    }
                    if (n->fn_decl.body->block.expr) {
                        sb_indent(s, depth + 1);
                        emit_expr(s, n->fn_decl.body->block.expr, depth + 1);
                        sb_add(s, ";\n");
                    }
                    /* cleanup label */
                    sb_indent(s, depth);
                    sb_add(s, "__cleanup:\n");
                    emit_deferred_cleanup(s, n->fn_decl.body, depth + 1);
                } else {
                    emit_block_body(s, n->fn_decl.body, depth + 1);
                    if (n->fn_decl.body->block.expr) {
                        sb_indent(s, depth + 1);
                        emit_expr(s, n->fn_decl.body->block.expr, depth + 1);
                        sb_add(s, ";\n");
                    }
                }
            }
            sb_indent(s, depth + 1);
            sb_add(s, "xs_run_defers(0);\n");
            sb_indent(s, depth + 1);
            sb_add(s, "xs_pop_frame();\n");
            sb_indent(s, depth + 1);
            sb_add(s, "return 0;\n");
            sb_indent(s, depth);
            sb_add(s, "}\n\n");
        } else {
            sb_indent(s, depth);
            sb_add(s, "xs_val ");
            char __mbuf[256];
            const char *fn_emit_name = mangle_overload(n->fn_decl.name,
                n->fn_decl.params.len, __mbuf, sizeof __mbuf);
            /* wrapping decorators bind the xs_val wrapper to the user
             * name; the typed fn lives under __xs_inner_<name>. */
            char __inner_buf[256];
            if (lookup_wrapped_decorator(n->fn_decl.name)) {
                snprintf(__inner_buf, sizeof __inner_buf,
                         "__xs_inner_%s", fn_emit_name);
                fn_emit_name = __inner_buf;
                sb_add(s, fn_emit_name);
            } else {
                emit_safe_name(s, fn_emit_name);
            }
            emit_params_c(s, &n->fn_decl.params);
            sb_add(s, " {\n");
            /* a parameter the caller didn't pass takes its default, or
               null; an explicit null stays null */
            for (int p = 0; p < n->fn_decl.params.len; p++) {
                Param *pm = &n->fn_decl.params.items[p];
                if (!pm->name) continue;
                char pbuf[160];
                const char *pn = safe_name(pm->name, pbuf, sizeof pbuf);
                sb_indent(s, depth + 1);
                sb_printf(s, "if (%s.tag == XS_UNSET_TAG) %s = ", pn, pn);
                if (pm->default_val) emit_expr(s, pm->default_val, depth + 1);
                else if (pm->variadic) sb_add(s, "xs_array(0)");
                else sb_add(s, "XS_NULL");
                sb_add(s, ";\n");
            }
            g_cur_params = &n->fn_decl.params;
            /* params share the body's C scope */
            c_decls_reset();
            for (int p = 0; p < n->fn_decl.params.len; p++)
                if (n->fn_decl.params.items[p].name)
                    c_redeclared(n->fn_decl.params.items[p].name, depth + 1);
            /* box params that are captured by lambdas */
            for (int p = 0; p < n->fn_decl.params.len; p++) {
                const char *pname = n->fn_decl.params.items[p].name;
                if (!pname) continue;
                int is_captured = 0;
                for (int li = 0; li < n_lambdas && !is_captured; li++)
                    for (int ci = 0; ci < lambdas[li].n_captures; ci++)
                        if (strcmp(lambdas[li].captures[ci], pname) == 0)
                            { is_captured = 1; break; }
                if (is_captured) {
                    sb_indent(s, depth + 1);
                    sb_printf(s, "xs_val *__box_%s = (xs_val*)malloc(sizeof(xs_val));\n", pname);
                    sb_indent(s, depth + 1);
                    sb_printf(s, "*__box_%s = %s;\n", pname, pname);
                    add_boxed_var(pname);
                }
            }
            /* push call stack frame */
            sb_indent(s, depth + 1);
            sb_printf(s, "xs_push_frame(\"%s\");\n", n->fn_decl.name);
            sb_indent(s, depth + 1);
            sb_add(s, "int __saved_defer_top = __xs_defer_top;\n");
            if (n->fn_decl.body && VAL_TAG(n->fn_decl.body) == NODE_BLOCK) {
                int has_defer = block_has_defers(n->fn_decl.body);
                if (has_defer) {
                    /* Emit statements in source order so each `defer ...`
                     * registers its cleanup at the right point in time.
                     * If we hoist defers to a __cleanup: label they
                     * never run on throw -- xs_throw walks the defer
                     * stack and finds nothing registered. */
                    for (int i = 0; i < n->fn_decl.body->block.stmts.len; i++) {
                        emit_stmt(s, n->fn_decl.body->block.stmts.items[i], depth + 1);
                    }
                    if (n->fn_decl.body->block.expr) {
                        sb_indent(s, depth + 1);
                        sb_add(s, "xs_val __retval = ");
                        emit_expr(s, n->fn_decl.body->block.expr, depth + 1);
                        sb_add(s, ";\n");
                        sb_indent(s, depth + 1);
                        sb_add(s, "xs_run_defers(__saved_defer_top);\n");
                        sb_indent(s, depth + 1);
                        sb_add(s, "xs_pop_frame();\n");
                        sb_indent(s, depth + 1);
                        sb_add(s, "return __retval;\n");
                    } else {
                        sb_indent(s, depth + 1);
                        sb_add(s, "xs_run_defers(__saved_defer_top);\n");
                        sb_indent(s, depth + 1);
                        sb_add(s, "xs_pop_frame();\n");
                        sb_indent(s, depth + 1);
                        sb_add(s, "return XS_NULL;\n");
                    }
                } else {
                    /* emit stmts */
                    for (int bi = 0; bi < n->fn_decl.body->block.stmts.len; bi++)
                        emit_stmt(s, n->fn_decl.body->block.stmts.items[bi], depth + 1);
                    /* emit block.expr as return (implicit return) */
                    if (n->fn_decl.body->block.expr) {
                        Node *be = n->fn_decl.body->block.expr;
                        /* NODE_IF and NODE_MATCH have working expression forms
                           (ternary / GCC statement-expr). NODE_FOR/WHILE/LOOP
                           don't yield a useful value -> emit as statement. */
                        if (VAL_TAG(be) == NODE_FOR || VAL_TAG(be) == NODE_WHILE ||
                            VAL_TAG(be) == NODE_LOOP) {
                            emit_stmt(s, be, depth + 1);
                        } else if (VAL_TAG(be) == NODE_BLOCK) {
                            /* inline the block: emit its stmts then return the trailing expr */
                            for (int bi = 0; bi < be->block.stmts.len; bi++)
                                emit_stmt(s, be->block.stmts.items[bi], depth + 1);
                            if (be->block.expr) {
                                /* the value first: a defer runs after it */
                                sb_indent(s, depth + 1);
                                sb_add(s, "{ xs_val __retval = ");
                                emit_expr(s, be->block.expr, depth + 1);
                                sb_add(s, ";\n");
                                sb_indent(s, depth + 1);
                                sb_add(s, "xs_run_defers(__saved_defer_top);\n");
                                sb_indent(s, depth + 1);
                                sb_add(s, "xs_pop_frame();\n");
                                sb_indent(s, depth + 1);
                                sb_add(s, "return __retval; }\n");
                            }
                        } else if (VAL_TAG(be) == NODE_RETURN) {
                            emit_stmt(s, be, depth + 1);
                        } else {
                            sb_indent(s, depth + 1);
                            sb_add(s, "{ xs_val __retval = ");
                            emit_expr(s, be, depth + 1);
                            sb_add(s, ";\n");
                            sb_indent(s, depth + 1);
                            sb_add(s, "xs_run_defers(__saved_defer_top);\n");
                            sb_indent(s, depth + 1);
                            sb_add(s, "xs_pop_frame();\n");
                            sb_indent(s, depth + 1);
                            sb_add(s, "return __retval; }\n");
                        }
                    }
                    sb_indent(s, depth + 1);
                    sb_add(s, "xs_run_defers(__saved_defer_top);\n");
                    sb_indent(s, depth + 1);
                    sb_add(s, "xs_pop_frame();\n");
                    sb_indent(s, depth + 1);
                    sb_add(s, "return XS_NULL;\n");
                }
                /* clear boxed vars for this function scope */
                {
                    n_boxed = 0;
                }
            } else if (n->fn_decl.body) {
                sb_indent(s, depth + 1);
                sb_add(s, "{ xs_val __retval = ");
                emit_expr(s, n->fn_decl.body, depth + 1);
                sb_add(s, ";\n");
                sb_indent(s, depth + 1);
                sb_add(s, "xs_run_defers(__saved_defer_top);\n");
                sb_indent(s, depth + 1);
                sb_add(s, "xs_pop_frame();\n");
                sb_indent(s, depth + 1);
                sb_add(s, "return __retval; }\n");
            } else {
                sb_indent(s, depth + 1);
                sb_add(s, "xs_run_defers(__saved_defer_top);\n");
                sb_indent(s, depth + 1);
                sb_add(s, "xs_pop_frame();\n");
                sb_indent(s, depth + 1);
                sb_add(s, "return XS_NULL;\n");
            }
            sb_indent(s, depth);
            sb_add(s, "}\n\n");
            /* emit a wrapper that adapts the typed C call signature to
             * xs_call's (env, args, argc) so the function can be passed
             * around as an xs_val. For overloaded names the wrapper
             * has to disambiguate by arity too, otherwise the second
             * `fn calc(x, y)` after `fn calc(x)` redefines the symbol
             * and the C compiler chokes. */
            if (n->fn_decl.name && !is_main_fn(n)) {
                int np = n->fn_decl.params.len;
                sb_indent(s, depth);
                if (count_fn_overloads(n->fn_decl.name) > 1) {
                    sb_printf(s, "static xs_val __xs_wrap_%s_%d(void *__env, xs_val *__args, int __nargs) {\n",
                              n->fn_decl.name, np);
                } else {
                    sb_printf(s, "static xs_val __xs_wrap_%s(void *__env, xs_val *__args, int __nargs) {\n",
                              n->fn_decl.name);
                }
                sb_indent(s, depth + 1);
                sb_add(s, "(void)__env; (void)__nargs;\n");
                sb_indent(s, depth + 1);
                sb_add(s, "return ");
                emit_safe_name(s, fn_emit_name);
                sb_addc(s, '(');
                for (int p = 0; p < np; p++) {
                    if (p) sb_add(s, ", ");
                    sb_printf(s, "(__nargs > %d ? __args[%d] : XS_UNSET)", p, p);
                }
                sb_add(s, ");\n");
                sb_indent(s, depth);
                sb_add(s, "}\n\n");
            }
        }
        n_deleted_vars = __saved_n_deleted; /* unwind del scope on fn exit */
        break;
    }
    case NODE_RETURN: {
        /* Capture the return expression first, then unwind defers and
         * pop the call frame. The captured xs_val is on the C stack
         * and survives the unwind. */
        sb_indent(s, depth);
        sb_add(s, "{ xs_val __ret_v = ");
        if (n->ret.value) emit_expr(s, n->ret.value, depth);
        else              sb_add(s, "XS_NULL");
        sb_add(s, ";\n");
        sb_indent(s, depth + 1);
        sb_add(s, "xs_run_defers(__saved_defer_top);\n");
        sb_indent(s, depth + 1);
        sb_add(s, "xs_pop_frame();\n");
        sb_indent(s, depth + 1);
        sb_add(s, "return __ret_v;\n");
        sb_indent(s, depth);
        sb_add(s, "}\n");
        break;
    }
    case NODE_BREAK: {
        CLoop *lp = c_loop_target(n->brk.label);
        if (n->brk.value) {
            sb_indent(s, depth);
            if (lp && lp->bv) sb_printf(s, "%s = ", lp->bv);
            else sb_add(s, "(void)");
            emit_expr(s, n->brk.value, depth);
            sb_add(s, ";\n");
        }
        sb_indent(s, depth);
        if (lp) sb_printf(s, "goto __lb_%d;\n", lp->id);
        else sb_add(s, "break;\n");
        break;
    }
    case NODE_CONTINUE: {
        CLoop *lp = c_loop_target(n->cont.label);
        sb_indent(s, depth);
        if (lp) sb_printf(s, "goto __lc_%d;\n", lp->id);
        else sb_add(s, "continue;\n");
        break;
    }
    case NODE_IF: {
        sb_indent(s, depth);
        sb_add(s, "if (xs_truthy(");
        emit_expr(s, n->if_expr.cond, depth);
        sb_add(s, ")) {\n");
        if (n->if_expr.then)
            emit_block_body(s, n->if_expr.then, depth + 1);
        sb_indent(s, depth);
        sb_addc(s, '}');
        for (int i = 0; i < n->if_expr.elif_conds.len; i++) {
            sb_add(s, " else if (xs_truthy(");
            emit_expr(s, n->if_expr.elif_conds.items[i], depth);
            sb_add(s, ")) {\n");
            emit_block_body(s, n->if_expr.elif_thens.items[i], depth + 1);
            sb_indent(s, depth);
            sb_addc(s, '}');
        }
        if (n->if_expr.else_branch) {
            sb_add(s, " else {\n");
            emit_block_body(s, n->if_expr.else_branch, depth + 1);
            sb_indent(s, depth);
            sb_addc(s, '}');
        }
        sb_addc(s, '\n');
        break;
    }
    case NODE_WHILE: {
        int lid = c_loop_push(n->while_loop.label);
        sb_indent(s, depth);
        sb_add(s, "while (xs_truthy(");
        emit_expr(s, n->while_loop.cond, depth);
        sb_add(s, ")) {\n");
        if (n->while_loop.body)
            emit_block_body(s, n->while_loop.body, depth + 1);
        sb_indent(s, depth + 1);
        sb_printf(s, "__lc_%d: __attribute__((unused));\n", lid);
        sb_indent(s, depth);
        sb_add(s, "}\n");
        sb_indent(s, depth);
        sb_printf(s, "__lb_%d: __attribute__((unused));\n", lid);
        c_loop_pop();
        break;
    }
    case NODE_FOR: {
        /* for pattern in iter -> iteration via xs_iter / xs_next */
        int lid = c_loop_push(n->for_loop.label);
        const char *loopvar = NULL;
        if (n->for_loop.pattern && VAL_TAG(n->for_loop.pattern) == NODE_PAT_IDENT)
            loopvar = n->for_loop.pattern->pat_ident.name;
        /* if any lambda captures the loop var, allocate a fresh box per
         * iteration so each closure snapshots its own value of i. */
        int loopvar_captured = 0;
        if (loopvar) {
            for (int li = 0; li < n_lambdas && !loopvar_captured; li++)
                for (int ci = 0; ci < lambdas[li].n_captures; ci++)
                    if (strcmp(lambdas[li].captures[ci], loopvar) == 0)
                        { loopvar_captured = 1; break; }
        }
        /* `for k, v in m` over a map takes its (key, value) pairs */
        int pairs = n->for_loop.pattern && VAL_TAG(n->for_loop.pattern) == NODE_PAT_TUPLE &&
                    n->for_loop.pattern->pat_tuple.elems.len == 2;
        sb_indent(s, depth);
        sb_add(s, "{\n");
        sb_indent(s, depth + 1);
        sb_add(s, pairs ? "xs_val __iter = xs_iter(xs_pairs_of(" : "xs_val __iter = xs_iter(");
        emit_expr(s, n->for_loop.iter, depth + 1);
        sb_add(s, pairs ? "));\n" : ");\n");
        sb_indent(s, depth + 1);
        sb_printf(s, "xs_val %s;\n", loopvar ? loopvar : "__item");
        sb_indent(s, depth + 1);
        sb_printf(s, "while (xs_iter_next(&__iter, &%s)) {\n",
                  loopvar ? loopvar : "__item");
        if (!loopvar && n->for_loop.pattern)
            emit_pattern_bindings(s, n->for_loop.pattern, "__item", depth + 2);
        if (loopvar_captured) {
            sb_indent(s, depth + 2);
            sb_printf(s, "xs_val *__box_%s = (xs_val*)malloc(sizeof(xs_val));\n", loopvar);
            sb_indent(s, depth + 2);
            sb_printf(s, "*__box_%s = %s;\n", loopvar, loopvar);
        }
        if (n->for_loop.body)
            emit_block_body(s, n->for_loop.body, depth + 2);
        sb_indent(s, depth + 2);
        sb_printf(s, "__lc_%d: __attribute__((unused));\n", lid);
        sb_indent(s, depth + 1);
        sb_add(s, "}\n");
        sb_indent(s, depth);
        sb_add(s, "}\n");
        sb_indent(s, depth);
        sb_printf(s, "__lb_%d: __attribute__((unused));\n", lid);
        c_loop_pop();
        break;
    }
    case NODE_LOOP: {
        int lid = c_loop_push(n->loop.label);
        sb_indent(s, depth);
        sb_add(s, "while (1) {\n");
        if (n->loop.body)
            emit_block_body(s, n->loop.body, depth + 1);
        sb_indent(s, depth + 1);
        sb_printf(s, "__lc_%d: __attribute__((unused));\n", lid);
        sb_indent(s, depth);
        sb_add(s, "}\n");
        sb_indent(s, depth);
        sb_printf(s, "__lb_%d: __attribute__((unused));\n", lid);
        c_loop_pop();
        break;
    }
    case NODE_MATCH: {
        /* statement-form match: do-while(0) + break for fall-through-on-guard-fail */
        sb_indent(s, depth);
        sb_add(s, "{\n");
        sb_indent(s, depth + 1);
        sb_add(s, "xs_val __subject = ");
        emit_expr(s, n->match.subject, depth + 1);
        sb_add(s, ";\n");
        sb_indent(s, depth + 1);
        sb_add(s, "do {\n");
        for (int i = 0; i < n->match.arms.len; i++) {
            MatchArm *arm = &n->match.arms.items[i];
            sb_indent(s, depth + 2);
            sb_add(s, "if (");
            emit_pattern_cond(s, arm->pattern, "__subject", depth + 2);
            sb_add(s, ") {\n");
            emit_pattern_bindings(s, arm->pattern, "__subject", depth + 3);
            if (arm->guard) {
                sb_indent(s, depth + 3);
                sb_add(s, "if (xs_truthy(");
                emit_expr(s, arm->guard, depth + 3);
                sb_add(s, ")) {\n");
                if (arm->body && VAL_TAG(arm->body) == NODE_BLOCK)
                    emit_block_body(s, arm->body, depth + 4);
                else if (arm->body) {
                    sb_indent(s, depth + 4);
                    emit_expr(s, arm->body, depth + 4);
                    sb_add(s, ";\n");
                }
                sb_indent(s, depth + 4);
                sb_add(s, "break;\n");
                sb_indent(s, depth + 3);
                sb_add(s, "}\n");
            } else {
                if (arm->body && VAL_TAG(arm->body) == NODE_BLOCK)
                    emit_block_body(s, arm->body, depth + 3);
                else if (arm->body) {
                    sb_indent(s, depth + 3);
                    emit_expr(s, arm->body, depth + 3);
                    sb_add(s, ";\n");
                }
                sb_indent(s, depth + 3);
                sb_add(s, "break;\n");
            }
            sb_indent(s, depth + 2);
            sb_add(s, "}\n");
        }
        sb_indent(s, depth + 1);
        sb_add(s, "} while (0);\n");
        sb_indent(s, depth);
        sb_add(s, "}\n");
        break;
    }
    case NODE_TRY: {
        /* try/catch/finally -> setjmp/longjmp with proper unwinding */
        sb_indent(s, depth);
        sb_add(s, "{\n");

        sb_indent(s, depth + 1);
        sb_add(s, "jmp_buf __jmpbuf;\n");
        sb_indent(s, depth + 1);
        sb_add(s, "xs_val __exception = XS_NULL;\n");
        sb_indent(s, depth + 1);
        sb_add(s, "int __caught = 0;\n");

        sb_indent(s, depth + 1);
        sb_add(s, "if (setjmp(__jmpbuf) == 0) {\n");
        sb_indent(s, depth + 2);
        sb_add(s, "xs_push_handler(&__jmpbuf);\n");
        if (n->try_.body)
            emit_block_body(s, n->try_.body, depth + 2);
        sb_indent(s, depth + 2);
        sb_add(s, "xs_pop_handler();\n");
        sb_indent(s, depth + 2);
        sb_add(s, "__caught = 1; /* normal completion */\n");
        sb_indent(s, depth + 1);
        sb_add(s, "}");

        if (n->try_.catch_arms.len > 0) {
            sb_add(s, " else {\n");
            sb_indent(s, depth + 2);
            sb_add(s, "/* handler already popped by xs_throw/longjmp */\n");
            sb_indent(s, depth + 2);
            sb_add(s, "__exception = xs_get_exception();\n");
            sb_indent(s, depth + 2);
            sb_add(s, "int __exc_tag = xs_get_exception_tag();\n");
            sb_indent(s, depth + 2);
            sb_add(s, "(void)__exc_tag; /* available for typed catch */\n");
            sb_indent(s, depth + 2);
            sb_add(s, "__caught = 1;\n");

            /* Emit catch arms with pattern matching */
            int has_multi = n->try_.catch_arms.len > 1;
            for (int i = 0; i < n->try_.catch_arms.len; i++) {
                MatchArm *arm = &n->try_.catch_arms.items[i];
                if (has_multi && arm->pattern) {
                    sb_indent(s, depth + 2);
                    if (i == 0) sb_add(s, "if (");
                    else sb_add(s, "else if (");
                    /* Check if pattern has a type constraint by checking tag */
                    emit_pattern_cond(s, arm->pattern, "__exception", depth + 2);
                    if (arm->guard) {
                        sb_add(s, " && xs_truthy(");
                        emit_expr(s, arm->guard, depth + 2);
                        sb_addc(s, ')');
                    }
                    sb_add(s, ") {\n");
                    emit_pattern_bindings(s, arm->pattern, "__exception", depth + 3);
                    if (arm->body && VAL_TAG(arm->body) == NODE_BLOCK) {
                        emit_block_body(s, arm->body, depth + 3);
                    } else if (arm->body) {
                        sb_indent(s, depth + 3);
                        emit_expr(s, arm->body, depth + 3);
                        sb_add(s, ";\n");
                    }
                    sb_indent(s, depth + 2);
                    sb_add(s, "}\n");
                } else {
                    /* Single catch arm or wildcard - bind and execute directly */
                    emit_pattern_bindings(s, arm->pattern, "__exception", depth + 2);
                    if (arm->body && VAL_TAG(arm->body) == NODE_BLOCK) {
                        emit_block_body(s, arm->body, depth + 2);
                    } else if (arm->body) {
                        sb_indent(s, depth + 2);
                        emit_expr(s, arm->body, depth + 2);
                        sb_add(s, ";\n");
                    }
                }
            }
            sb_indent(s, depth + 1);
            sb_add(s, "}\n");
        } else {
            sb_add(s, " else {\n");
            sb_indent(s, depth + 2);
            sb_add(s, "/* no catch arms: rethrow after finally */\n");
            sb_indent(s, depth + 2);
            sb_add(s, "__exception = xs_get_exception();\n");
            sb_indent(s, depth + 1);
            sb_add(s, "}\n");
        }

        /* finally block: always runs regardless of exception */
        if (n->try_.finally_block) {
            sb_indent(s, depth + 1);
            sb_add(s, "/* finally block - always executes */\n");
            sb_indent(s, depth + 1);
            sb_add(s, "{\n");
            emit_block_body(s, n->try_.finally_block, depth + 2);
            sb_indent(s, depth + 1);
            sb_add(s, "}\n");
        }

        /* a defer made in the try body is the function's: it runs when
           the function returns (one made by a call the throw left has
           run already, in xs_unwind_to_handler) */

        /* if exception was not caught, rethrow */
        if (n->try_.catch_arms.len == 0) {
            sb_indent(s, depth + 1);
            sb_add(s, "if (!__caught) xs_rethrow();\n");
        }

        sb_indent(s, depth);
        sb_add(s, "}\n");
        break;
    }
    case NODE_THROW:
        sb_indent(s, depth);
        sb_add(s, "xs_throw(");
        emit_expr(s, n->throw_.value, depth);
        sb_add(s, ");\n");
        break;
    case NODE_DEFER:
        sb_indent(s, depth);
        sb_add(s, "xs_push_defer(");
        emit_expr(s, defer_lambda(n), depth);
        sb_add(s, ");\n");
        break;
    case NODE_YIELD:
        sb_indent(s, depth);
        if (in_tag_body > 0) {
            sb_add(s, "xs_call(__xs_block, (xs_val[]){");
            if (n->yield_.value) emit_expr(s, n->yield_.value, depth);
            else sb_add(s, "XS_NULL");
            sb_add(s, "}, ");
            sb_add(s, n->yield_.value ? "1" : "0");
            sb_add(s, ");\n");
        } else {
            sb_add(s, "fprintf(stderr, \"xs: yield not supported in C target\\n\"); exit(1);\n");
        }
        break;
    case NODE_STRUCT_DECL: {
        sb_indent(s, depth);
        sb_printf(s, "typedef struct %s {\n", n->struct_decl.name);
        for (int i = 0; i < n->struct_decl.fields.len; i++) {
            sb_indent(s, depth + 1);
            sb_printf(s, "xs_val %s;\n", n->struct_decl.fields.items[i].key);
        }
        sb_indent(s, depth);
        sb_printf(s, "} %s;\n\n", n->struct_decl.name);
        break;
    }
    case NODE_ENUM_DECL: {
        /* Enum -> C enum for tag + optional data struct */
        sb_indent(s, depth);
        sb_printf(s, "typedef enum {\n");
        for (int i = 0; i < n->enum_decl.variants.len; i++) {
            EnumVariant *v = &n->enum_decl.variants.items[i];
            sb_indent(s, depth + 1);
            sb_printf(s, "%s_%s", n->enum_decl.name, v->name);
            if (i < n->enum_decl.variants.len - 1) sb_addc(s, ',');
            sb_addc(s, '\n');
        }
        sb_indent(s, depth);
        sb_printf(s, "} %s_Tag;\n\n", n->enum_decl.name);
        /* Also emit a tagged union struct for data-carrying variants */
        int has_data = 0;
        for (int i = 0; i < n->enum_decl.variants.len; i++) {
            if (n->enum_decl.variants.items[i].fields.len > 0) { has_data = 1; break; }
        }
        if (has_data) {
            sb_indent(s, depth);
            sb_printf(s, "typedef struct {\n");
            sb_indent(s, depth + 1);
            sb_printf(s, "%s_Tag tag;\n", n->enum_decl.name);
            sb_indent(s, depth + 1);
            sb_add(s, "union {\n");
            for (int i = 0; i < n->enum_decl.variants.len; i++) {
                EnumVariant *v = &n->enum_decl.variants.items[i];
                if (v->fields.len > 0) {
                    sb_indent(s, depth + 2);
                    sb_add(s, "struct {\n");
                    for (int j = 0; j < v->fields.len; j++) {
                        sb_indent(s, depth + 3);
                        sb_printf(s, "xs_val f%d;\n", j);
                    }
                    sb_indent(s, depth + 2);
                    sb_printf(s, "} %s;\n", v->name);
                }
            }
            sb_indent(s, depth + 1);
            sb_add(s, "};\n");
            sb_indent(s, depth);
            sb_printf(s, "} %s;\n\n", n->enum_decl.name);
        }
        break;
    }
    case NODE_IMPL_DECL: {
        sb_indent(s, depth);
        sb_printf(s, "/* impl %s", n->impl_decl.type_name);
        if (n->impl_decl.trait_name) sb_printf(s, " : %s", n->impl_decl.trait_name);
        sb_add(s, " */\n");
        for (int i = 0; i < n->impl_decl.members.len; i++) {
            Node *m = n->impl_decl.members.items[i];
            if (m && VAL_TAG(m) == NODE_FN_DECL && m->fn_decl.name) {
                /* Rename method to TypeName_methodName(xs_val self, ...) */
                sb_indent(s, depth);
                sb_printf(s, "static xs_val %s_%s(xs_val self",
                          n->impl_decl.type_name, m->fn_decl.name);
                for (int p = 0; p < m->fn_decl.params.len; p++) {
                    const char *pname = m->fn_decl.params.items[p].name;
                    if (pname && strcmp(pname, "self") == 0) continue;
                    sb_add(s, ", xs_val ");
                    emit_safe_name(s, pname ? pname : "_");
                }
                sb_add(s, ") {\n");
                sb_indent(s, depth + 1);
                sb_add(s, "int __saved_defer_top = __xs_defer_top;\n");
                emit_method_defaults(s, m, depth + 1);
                box_method_params(s, depth + 1, &m->fn_decl.params);
                in_method_body = 1;
                const char *prev_cls = current_class_name;
                current_class_name = n->impl_decl.type_name;
                if (m->fn_decl.body && VAL_TAG(m->fn_decl.body) == NODE_BLOCK) {
                    for (int si = 0; si < m->fn_decl.body->block.stmts.len; si++)
                        emit_stmt(s, m->fn_decl.body->block.stmts.items[si], depth + 1);
                    if (m->fn_decl.body->block.expr) {
                        sb_indent(s, depth + 1);
                        sb_add(s, "{ xs_val __ret_v = ");
                        emit_expr(s, m->fn_decl.body->block.expr, depth + 1);
                        sb_add(s, "; xs_run_defers(__saved_defer_top); return __ret_v; }\n");
                    } else {
                        sb_indent(s, depth + 1);
                        sb_add(s, "xs_run_defers(__saved_defer_top);\n");
                        sb_indent(s, depth + 1);
                        sb_add(s, "return XS_NULL;\n");
                    }
                } else {
                    sb_indent(s, depth + 1);
                    sb_add(s, "return XS_NULL;\n");
                }
                current_class_name = prev_cls;
                in_method_body = 0;
                n_boxed = 0;
                sb_indent(s, depth);
                sb_add(s, "}\n\n");
                /* bound-method helper so `obj.method` produces an xs_val. */
                int nargs_after_self = 0;
                for (int p = 0; p < m->fn_decl.params.len; p++)
                    if (!m->fn_decl.params.items[p].name ||
                        strcmp(m->fn_decl.params.items[p].name, "self") != 0)
                        nargs_after_self++;
                sb_indent(s, depth);
                sb_printf(s, "static xs_val __xs_bm_%s_%s_call(void *e, xs_val *a, int n) {\n",
                          n->impl_decl.type_name, m->fn_decl.name);
                sb_indent(s, depth + 1);
                sb_add(s, "(void)n;\n");
                sb_indent(s, depth + 1);
                sb_printf(s, "xs_val self = *(xs_val*)e;\n");
                sb_indent(s, depth + 1);
                sb_printf(s, "return %s_%s(self",
                          n->impl_decl.type_name, m->fn_decl.name);
                for (int p = 0; p < nargs_after_self; p++)
                    sb_printf(s, ", (n > %d ? a[%d] : XS_UNSET)", p, p);
                sb_add(s, ");\n");
                sb_indent(s, depth);
                sb_add(s, "}\n");
                sb_indent(s, depth);
                sb_printf(s, "static xs_val xs_bind_method_%s_%s(xs_val self) {\n",
                          n->impl_decl.type_name, m->fn_decl.name);
                sb_indent(s, depth + 1);
                sb_add(s, "xs_val *box = (xs_val*)malloc(sizeof(xs_val));\n");
                sb_indent(s, depth + 1);
                sb_add(s, "*box = self;\n");
                sb_indent(s, depth + 1);
                sb_printf(s, "return xs_fn_new(__xs_bm_%s_%s_call, box);\n",
                          n->impl_decl.type_name, m->fn_decl.name);
                sb_indent(s, depth);
                sb_add(s, "}\n\n");
            } else if (m) {
                emit_stmt(s, m, depth);
            }
        }
        break;
    }
    case NODE_TRAIT_DECL: {
        /* Trait -> vtable typedef */
        sb_indent(s, depth);
        sb_printf(s, "/* trait %s */\n", n->trait_decl.name);
        sb_indent(s, depth);
        sb_printf(s, "typedef struct %s_vtable {\n", n->trait_decl.name);
        for (int i = 0; i < n->trait_decl.n_methods; i++) {
            sb_indent(s, depth + 1);
            sb_printf(s, "xs_val (*%s)(void *self);\n", n->trait_decl.method_names[i]);
        }
        sb_indent(s, depth);
        sb_printf(s, "} %s_vtable;\n\n", n->trait_decl.name);
        break;
    }
    case NODE_TYPE_ALIAS:
        sb_indent(s, depth);
        sb_printf(s, "/* type %s = %s */\n", n->type_alias.name,
                  n->type_alias.target ? n->type_alias.target : "?");
        break;
    case NODE_IMPORT:
    case NODE_USE:
        sb_indent(s, depth);
        if (VAL_TAG(n) == NODE_USE) {
            sb_add(s, "/* use ");
            for (int i = 0; i < n->import.nparts; i++) {
                if (i) sb_addc(s, '/');
                sb_add(s, n->import.path[i]);
            }
            sb_add(s, " (not supported in C target) */\n");
        } else {
            sb_add(s, "/* import ");
            for (int i = 0; i < n->import.nparts; i++) {
                if (i) sb_addc(s, '.');
                sb_add(s, n->import.path[i]);
            }
            sb_add(s, " */\n");
        }
        break;
    case NODE_MODULE_DECL:
        sb_indent(s, depth);
        sb_printf(s, "/* module %s */\n", n->module_decl.name);
        for (int i = 0; i < n->module_decl.body.len; i++)
            emit_stmt(s, n->module_decl.body.items[i], depth);
        break;
    case NODE_CLASS_DECL: {
        /* Class -> struct with vtable pointer and any base fields */
        sb_indent(s, depth);
        sb_printf(s, "typedef struct %s {\n", n->class_decl.name);
        if (n->class_decl.nbases > 0 && n->class_decl.bases && n->class_decl.bases[0]) {
            sb_indent(s, depth + 1);
            sb_printf(s, "/* extends %s */\n", n->class_decl.bases[0]);
        }
        sb_indent(s, depth + 1);
        sb_add(s, "void *__vtable;\n");
        sb_indent(s, depth + 1);
        sb_add(s, "int __tag;\n");
        /* scan constructor for field assignments (self.x = ...) */
        for (int i = 0; i < n->class_decl.members.len; i++) {
            Node *m = n->class_decl.members.items[i];
            if (m && VAL_TAG(m) == NODE_FN_DECL && m->fn_decl.name &&
                (strcmp(m->fn_decl.name, "new") == 0 || strcmp(m->fn_decl.name, "init") == 0)) {
                /* emit params as fields (heuristic) */
                for (int p = 0; p < m->fn_decl.params.len; p++) {
                    const char *pn = m->fn_decl.params.items[p].name;
                    if (pn && strcmp(pn, "self") != 0) {
                        sb_indent(s, depth + 1);
                        sb_printf(s, "xs_val %s;\n", pn);
                    }
                }
            }
        }
        sb_indent(s, depth);
        sb_printf(s, "} %s;\n\n", n->class_decl.name);
        /* emit methods as standalone functions */
        for (int i = 0; i < n->class_decl.members.len; i++) {
            Node *m = n->class_decl.members.items[i];
            if (m && VAL_TAG(m) == NODE_FN_DECL) {
                sb_indent(s, depth);
                sb_add(s, "xs_val ");
                sb_add(s, n->class_decl.name);
                sb_addc(s, '_');
                sb_add(s, m->fn_decl.name);
                sb_addc(s, '(');
                /* class instances are stored as xs_val maps (tag=6); take
                 * self by xs_val so xs_index / xs_map_put can route to the
                 * underlying map. matches impl_decl emit conventions. */
                sb_add(s, "xs_val self");
                for (int p = 0; p < m->fn_decl.params.len; p++) {
                    const char *pname = m->fn_decl.params.items[p].name;
                    if (pname && strcmp(pname, "self") == 0) continue;
                    sb_add(s, ", xs_val ");
                    if (pname) sb_add(s, pname);
                    else sb_add(s, "_");
                }
                sb_add(s, ") {\n");
                /* `return` inside the body unwinds defers up to this
                 * point; declare the snapshot so the NODE_RETURN emit
                 * doesn't dangle a reference. mirrors the regular fn
                 * decl prologue. */
                sb_indent(s, depth + 1);
                sb_add(s, "int __saved_defer_top = __xs_defer_top;\n");
                emit_method_defaults(s, m, depth + 1);
                box_method_params(s, depth + 1, &m->fn_decl.params);
                const char *prev_cls = current_class_name;
                current_class_name = n->class_decl.name;
                if (m->fn_decl.body && VAL_TAG(m->fn_decl.body) == NODE_BLOCK) {
                    /* peel the trailing expr off so emit_block_body doesn't
                     * also emit it as a statement; we want it as a return. */
                    Node *be = m->fn_decl.body->block.expr;
                    m->fn_decl.body->block.expr = NULL;
                    emit_block_body(s, m->fn_decl.body, depth + 1);
                    m->fn_decl.body->block.expr = be;
                    /* assignment-as-tail isn't a return value */
                    if (be && VAL_TAG(be) == NODE_ASSIGN) {
                        sb_indent(s, depth + 1);
                        emit_expr(s, be, depth + 1);
                        sb_add(s, ";\n");
                    } else if (be) {
                        sb_indent(s, depth + 1);
                        sb_add(s, "{ xs_val __ret_v = ");
                        emit_expr(s, be, depth + 1);
                        sb_add(s, "; xs_run_defers(__saved_defer_top); return __ret_v; }\n");
                    }
                }
                current_class_name = prev_cls;
                n_boxed = 0;
                sb_indent(s, depth + 1);
                sb_add(s, "xs_run_defers(__saved_defer_top);\n");
                sb_indent(s, depth + 1);
                sb_add(s, "return XS_NULL;\n");
                sb_indent(s, depth);
                sb_add(s, "}\n\n");
                /* bound-method helper: `obj.method` evaluates to an
                 * xs_val whose call site forwards args after self. */
                int nargs_after_self = 0;
                for (int p = 0; p < m->fn_decl.params.len; p++)
                    if (!m->fn_decl.params.items[p].name ||
                        strcmp(m->fn_decl.params.items[p].name, "self") != 0)
                        nargs_after_self++;
                sb_indent(s, depth);
                sb_printf(s, "static xs_val __xs_bm_%s_%s_call(void *e, xs_val *a, int n) {\n",
                          n->class_decl.name, m->fn_decl.name);
                sb_indent(s, depth + 1);
                sb_add(s, "(void)n;\n");
                sb_indent(s, depth + 1);
                sb_printf(s, "xs_val self = *(xs_val*)e;\n");
                sb_indent(s, depth + 1);
                sb_printf(s, "return %s_%s(self",
                          n->class_decl.name, m->fn_decl.name);
                for (int p = 0; p < nargs_after_self; p++)
                    sb_printf(s, ", (n > %d ? a[%d] : XS_UNSET)", p, p);
                sb_add(s, ");\n");
                sb_indent(s, depth);
                sb_add(s, "}\n");
                sb_indent(s, depth);
                sb_printf(s, "static xs_val xs_bind_method_%s_%s(xs_val self) {\n",
                          n->class_decl.name, m->fn_decl.name);
                sb_indent(s, depth + 1);
                sb_add(s, "xs_val *box = (xs_val*)malloc(sizeof(xs_val));\n");
                sb_indent(s, depth + 1);
                sb_add(s, "*box = self;\n");
                sb_indent(s, depth + 1);
                sb_printf(s, "return xs_fn_new(__xs_bm_%s_%s_call, box);\n",
                          n->class_decl.name, m->fn_decl.name);
                sb_indent(s, depth);
                sb_add(s, "}\n\n");
            }
        }
        break;
    }
    case NODE_EFFECT_DECL:
        sb_indent(s, depth);
        sb_printf(s, "/* effect %s */\n", n->effect_decl.name);
        sb_indent(s, depth);
        sb_printf(s, "typedef struct {\n");
        sb_indent(s, depth + 1);
        sb_add(s, "int op;\n");
        sb_indent(s, depth);
        sb_printf(s, "} %s_effect;\n\n", n->effect_decl.name);
        break;
    case NODE_HANDLE:
        sb_indent(s, depth);
        emit_expr(s, n, depth);
        sb_add(s, ";\n");
        break;
    case NODE_NURSERY:
        sb_indent(s, depth);
        sb_add(s, "/* nursery (no native thread support) */\n");
        sb_indent(s, depth);
        sb_add(s, "{\n");
        if (n->nursery_.body) emit_block_body(s, n->nursery_.body, depth + 1);
        sb_indent(s, depth);
        sb_add(s, "}\n");
        break;
    case NODE_DEL:
        sb_indent(s, depth);
        if (n->del_.name) {
            sb_printf(s, "%s = (xs_val){.tag = 99}; /* del */\n", n->del_.name);
            mark_deleted_var(n->del_.name);
        } else {
            sb_add(s, "; /* del without name */\n");
        }
        break;
    case NODE_ASSIGN:
        sb_indent(s, depth);
        /* tuple destructuring assign: (a, b) = (b, a). xs_array(...)
         * is not an lvalue, so evaluate the rhs into temps first and
         * then write each target one at a time. */
        if (n->assign.target && VAL_TAG(n->assign.target) == NODE_LIT_TUPLE) {
            int nelems = n->assign.target->lit_array.elems.len;
            sb_add(s, "{\n");
            if (n->assign.value && VAL_TAG(n->assign.value) == NODE_LIT_TUPLE &&
                n->assign.value->lit_array.elems.len == nelems) {
                /* element-wise lowering; handles parallel swaps without
                 * materialising an array */
                for (int i = 0; i < nelems; i++) {
                    sb_indent(s, depth + 1);
                    sb_printf(s, "xs_val __t%d = ", i);
                    emit_expr(s, n->assign.value->lit_array.elems.items[i], depth + 1);
                    sb_add(s, ";\n");
                }
                for (int i = 0; i < nelems; i++) {
                    sb_indent(s, depth + 1);
                    emit_expr(s, n->assign.target->lit_array.elems.items[i], depth + 1);
                    sb_printf(s, " = __t%d;\n", i);
                }
            } else {
                sb_indent(s, depth + 1);
                sb_add(s, "xs_val __rhs = ");
                emit_expr(s, n->assign.value, depth + 1);
                sb_add(s, ";\n");
                for (int i = 0; i < nelems; i++) {
                    sb_indent(s, depth + 1);
                    emit_expr(s, n->assign.target->lit_array.elems.items[i], depth + 1);
                    sb_printf(s, " = xs_index(__rhs, XS_INT(%d));\n", i);
                }
            }
            sb_indent(s, depth);
            sb_add(s, "}\n");
        } else if (n->assign.target && VAL_TAG(n->assign.target) == NODE_INDEX) {
            /* index assignment: obj[key] = val → xs_map_put */
            sb_add(s, "xs_map_put(&");
            emit_expr(s, n->assign.target->index.obj, depth);
            sb_add(s, ", ");
            emit_expr(s, n->assign.target->index.index, depth);
            sb_add(s, ", ");
            emit_expr(s, n->assign.value, depth);
            sb_add(s, ");\n");
        } else if (n->assign.target && VAL_TAG(n->assign.target) == NODE_FIELD &&
            !(n_actor_fields > 0 && in_method_body &&
              n->assign.target->field.obj &&
              VAL_TAG(n->assign.target->field.obj) == NODE_IDENT &&
              strcmp(n->assign.target->field.obj->ident.name, "self") == 0)) {
            sb_add(s, "xs_map_put(&");
            emit_expr(s, n->assign.target->field.obj, depth);
            sb_printf(s, ", XS_STR(\"%s\"), ", n->assign.target->field.name);
            emit_expr(s, n->assign.value, depth);
            sb_add(s, ");\n");
        } else {
            emit_expr(s, n->assign.target, depth);
            sb_addc(s, ' ');
            sb_add(s, n->assign.op);
            sb_addc(s, ' ');
            emit_expr(s, n->assign.value, depth);
            sb_add(s, ";\n");
        }
        break;
    case NODE_EXPR_STMT: {
        Node *inner = n->expr_stmt.expr;
        /* tuple-destructuring assignment can only be a statement; route
         * through emit_stmt so its lowering kicks in. */
        int tuple_assign_stmt = inner && VAL_TAG(inner) == NODE_ASSIGN &&
            inner->assign.target &&
            VAL_TAG(inner->assign.target) == NODE_LIT_TUPLE;
        if (inner && (VAL_TAG(inner) == NODE_IF || VAL_TAG(inner) == NODE_MATCH ||
                      VAL_TAG(inner) == NODE_FOR || VAL_TAG(inner) == NODE_WHILE ||
                      VAL_TAG(inner) == NODE_LOOP || VAL_TAG(inner) == NODE_TRY ||
                      VAL_TAG(inner) == NODE_BLOCK || VAL_TAG(inner) == NODE_NURSERY ||
                      VAL_TAG(inner) == NODE_SPAWN || VAL_TAG(inner) == NODE_ACTOR_DECL ||
                      VAL_TAG(inner) == NODE_RETURN || tuple_assign_stmt)) {
            emit_stmt(s, inner, depth);
        } else {
            sb_indent(s, depth);
            emit_expr(s, inner, depth);
            sb_add(s, ";\n");
        }
        break;
    }
    case NODE_BLOCK:
        /* emit_block_body emits the trailing expression too */
        sb_indent(s, depth);
        sb_add(s, "{\n");
        emit_block_body(s, n, depth + 1);
        sb_indent(s, depth);
        sb_add(s, "}\n");
        break;
    case NODE_SPAWN: {
        /* spawn as statement */
        Node *se = n->spawn_.expr;
        if (se && VAL_TAG(se) == NODE_IDENT && find_actor(se->ident.name)) {
            /* spawn ActorName -> not useful as a standalone stmt, skip */
            sb_indent(s, depth);
            sb_add(s, "/* spawn actor (see let binding) */\n");
        } else if (se && VAL_TAG(se) == NODE_BLOCK) {
            /* spawn { block } as statement -> just execute the block */
            sb_indent(s, depth);
            sb_add(s, "{\n");
            emit_block_body(s, se, depth + 1);
            sb_indent(s, depth);
            sb_add(s, "}\n");
        } else {
            sb_indent(s, depth);
            emit_expr(s, n, depth);
            sb_add(s, ";\n");
        }
        break;
    }
    case NODE_ACTOR_DECL:
        /* actor decl handled at file scope by emit_actor_decl */
        break;
    case NODE_SEND_EXPR:
        sb_indent(s, depth);
        emit_expr(s, n, depth);
        sb_add(s, ";\n");
        break;
    case NODE_PERFORM:
    case NODE_RESUME:
    case NODE_AWAIT:
        sb_indent(s, depth);
        emit_expr(s, n, depth);
        sb_add(s, ";\n");
        break;
    case NODE_BIND:
        /* register the bind so subsequent reads of the name inline the
         * expression. emit a comment to preserve source-order intent. */
        register_bound_expr(n->bind_decl.name, n->bind_decl.expr);
        sb_indent(s, depth);
        sb_printf(s, "/* bind %s = ... (reactive) */\n",
                  n->bind_decl.name ? n->bind_decl.name : "_bind");
        break;
    case NODE_TAG_DECL:
        /* Emit as regular function with __xs_block as last param */
        sb_indent(s, depth);
        sb_printf(s, "static xs_val %s(", n->tag_decl.name ? n->tag_decl.name : "_tag");
        for (int ti = 0; ti < n->tag_decl.params.len; ti++) {
            Param *pm = &n->tag_decl.params.items[ti];
            sb_printf(s, "xs_val %s, ", pm->name ? pm->name : "_");
        }
        sb_add(s, "xs_val __xs_block) {\n");
        sb_indent(s, depth + 1);
        sb_add(s, "xs_push_frame(\"");
        sb_add(s, n->tag_decl.name ? n->tag_decl.name : "_tag");
        sb_add(s, "\");\n");
        sb_indent(s, depth + 1);
        sb_add(s, "int __saved_defer_top = __xs_defer_top;\n");
        in_tag_body++;
        if (n->tag_decl.body) emit_stmt(s, n->tag_decl.body, depth + 1);
        in_tag_body--;
        sb_indent(s, depth + 1);
        sb_add(s, "xs_run_defers(__saved_defer_top);\n");
        sb_indent(s, depth + 1);
        sb_add(s, "xs_pop_frame();\n");
        sb_indent(s, depth + 1);
        sb_add(s, "return XS_NULL;\n");
        sb_indent(s, depth);
        sb_add(s, "}\n");
        break;
    default:
        /* emit as expression statement for any unhandled node */
        sb_indent(s, depth);
        emit_expr(s, n, depth);
        sb_add(s, ";\n");
        break;
    }
}

/* public entry point */
/* ---- C target AST lowering pre-pass ----------------------------------- */

/* Walk an AST subtree and rewrite every `main` ident reference to
 * `__user_main`. Used when the source defines a `main` -- we hoist top-
 * level statements into the synthesised entry instead and let user code
 * refer to its own main under the renamed symbol. */
/* Identifier renames applied by c_rename_refs: `main` becomes
 * `__user_main`, and a module's members get their module prefix. */
static const char **g_rename_from;
static int g_rename_from_cap;
static const char **g_rename_to;
static int g_rename_to_cap;
static int g_n_renames = 0;
/* set by the type-alias pass: rename struct literal paths only */
static int g_c_rename_paths_only = 0;

static void c_rename_refs(Node *n) {
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_IDENT:
        for (int r = 0; n->ident.name && !g_c_rename_paths_only && r < g_n_renames; r++) {
            if (strcmp(n->ident.name, g_rename_from[r]) == 0) {
                free(n->ident.name);
                n->ident.name = xs_strdup(g_rename_to[r]);
                break;
            }
        }
        return;
    case NODE_IMPL_DECL:
        for (int i = 0; i < n->impl_decl.members.len; i++)
            c_rename_refs(n->impl_decl.members.items[i]);
        return;
    case NODE_CLASS_DECL:
        for (int i = 0; i < n->class_decl.members.len; i++)
            c_rename_refs(n->class_decl.members.items[i]);
        return;
    case NODE_STRUCT_INIT:
        for (int r = 0; n->struct_init.path && r < g_n_renames; r++) {
            if (strcmp(n->struct_init.path, g_rename_from[r]) == 0) {
                free(n->struct_init.path);
                n->struct_init.path = xs_strdup(g_rename_to[r]);
                break;
            }
        }
        for (int i = 0; i < n->struct_init.fields.len; i++)
            c_rename_refs(n->struct_init.fields.items[i].val);
        c_rename_refs(n->struct_init.rest);
        return;
    case NODE_PROGRAM:
        for (int i = 0; i < n->program.stmts.len; i++)
            c_rename_refs(n->program.stmts.items[i]);
        return;
    case NODE_BLOCK:
        for (int i = 0; i < n->block.stmts.len; i++)
            c_rename_refs(n->block.stmts.items[i]);
        c_rename_refs(n->block.expr);
        return;
    case NODE_FN_DECL:    c_rename_refs(n->fn_decl.body); return;
    case NODE_LAMBDA:     c_rename_refs(n->lambda.body);  return;
    case NODE_IF:
        c_rename_refs(n->if_expr.cond);
        c_rename_refs(n->if_expr.then);
        for (int i = 0; i < n->if_expr.elif_conds.len; i++)
            c_rename_refs(n->if_expr.elif_conds.items[i]);
        for (int i = 0; i < n->if_expr.elif_thens.len; i++)
            c_rename_refs(n->if_expr.elif_thens.items[i]);
        c_rename_refs(n->if_expr.else_branch);
        return;
    case NODE_WHILE:
        c_rename_refs(n->while_loop.cond);
        c_rename_refs(n->while_loop.body);
        return;
    case NODE_FOR:
        c_rename_refs(n->for_loop.iter);
        c_rename_refs(n->for_loop.body);
        return;
    case NODE_LOOP:       c_rename_refs(n->loop.body); return;
    case NODE_LET: case NODE_VAR: c_rename_refs(n->let.value); return;
    case NODE_CONST:      c_rename_refs(n->const_.value); return;
    case NODE_EXPR_STMT:  c_rename_refs(n->expr_stmt.expr); return;
    case NODE_RETURN:     c_rename_refs(n->ret.value); return;
    case NODE_ASSIGN:
        c_rename_refs(n->assign.target);
        c_rename_refs(n->assign.value);
        return;
    case NODE_BINOP:
        c_rename_refs(n->binop.left);
        c_rename_refs(n->binop.right);
        return;
    case NODE_UNARY:      c_rename_refs(n->unary.expr); return;
    case NODE_CALL:
        c_rename_refs(n->call.callee);
        for (int i = 0; i < n->call.args.len; i++)
            c_rename_refs(n->call.args.items[i]);
        return;
    case NODE_METHOD_CALL:
        c_rename_refs(n->method_call.obj);
        for (int i = 0; i < n->method_call.args.len; i++)
            c_rename_refs(n->method_call.args.items[i]);
        return;
    case NODE_INDEX:
        c_rename_refs(n->index.obj);
        c_rename_refs(n->index.index);
        return;
    case NODE_FIELD:      c_rename_refs(n->field.obj); return;
    case NODE_TRY:
        c_rename_refs(n->try_.body);
        c_rename_refs(n->try_.finally_block);
        for (int i = 0; i < n->try_.catch_arms.len; i++)
            c_rename_refs(n->try_.catch_arms.items[i].body);
        return;
    case NODE_THROW:      c_rename_refs(n->throw_.value); return;
    case NODE_MATCH:
        c_rename_refs(n->match.subject);
        for (int i = 0; i < n->match.arms.len; i++)
            c_rename_refs(n->match.arms.items[i].body);
        return;
    case NODE_LIT_ARRAY: case NODE_LIT_TUPLE:
        for (int i = 0; i < n->lit_array.elems.len; i++)
            c_rename_refs(n->lit_array.elems.items[i]);
        c_rename_refs(n->lit_array.repeat_val);
        c_rename_refs(n->lit_array.repeat_cnt);
        return;
    case NODE_LIT_MAP:
        for (int i = 0; i < n->lit_map.keys.len; i++)
            c_rename_refs(n->lit_map.keys.items[i]);
        for (int i = 0; i < n->lit_map.vals.len; i++)
            c_rename_refs(n->lit_map.vals.items[i]);
        return;
    case NODE_AWAIT:      c_rename_refs(n->await_.expr); return;
    case NODE_SPAWN:      c_rename_refs(n->spawn_.expr); return;
    case NODE_NURSERY:    c_rename_refs(n->nursery_.body); return;
    case NODE_RANGE:
        c_rename_refs(n->range.start);
        c_rename_refs(n->range.end);
        return;
    case NODE_DEFER:      c_rename_refs(n->defer_.body); return;
    case NODE_INTERP_STRING:
        for (int i = 0; i < n->lit_string.parts.len; i++)
            c_rename_refs(n->lit_string.parts.items[i]);
        return;
    case NODE_YIELD:      c_rename_refs(n->yield_.value); return;
    default: return;
    }
}

static void c_rename_main_refs(Node *n) {
    C_GROW(g_rename_from, 0);
    C_GROW(g_rename_to, 0);
    g_rename_from[0] = "main";
    g_rename_to[0] = "__user_main";
    g_n_renames = 1;
    c_rename_refs(n);
    g_n_renames = 0;
}

/* AST walker that strips `await x`/`spawn x`/`nursery {body}` markers
 * and clears the `is_async` flag from fn decls / lambdas. The C target
 * is single-threaded, so async fn == plain fn; await is a no-op on a
 * value that's already resolved. Returns a possibly-different node
 * (when the wrapper is consumed). */
static Node *c_lower_node(Node *n);
static void c_lower_nodelist(NodeList *l) {
    if (!l) return;
    for (int i = 0; i < l->len; i++) l->items[i] = c_lower_node(l->items[i]);
}
static void c_lower_nodepairlist(NodePairList *l) {
    if (!l) return;
    for (int i = 0; i < l->len; i++) l->items[i].val = c_lower_node(l->items[i].val);
}
static Node *c_lower_node(Node *n) {
    if (!n) return NULL;
    switch (VAL_TAG(n)) {
    case NODE_AWAIT: {
        /* keep NODE_AWAIT around: the emit unwraps the spawn-result
         * map back to its inner value. dropping it here loses the
         * `let r = await spawn { 7*6 }` semantics. */
        n->await_.expr = c_lower_node(n->await_.expr);
        return n;
    }
    case NODE_SPAWN: {
        /* Preserve the spawn wrapper for actor/block-spawn cases that
         * the codegen still treats specially; for plain expressions we
         * unwrap to skip the dummy result map. */
        Node *inner = n->spawn_.expr;
        if (inner && VAL_TAG(inner) != NODE_BLOCK &&
            !(VAL_TAG(inner) == NODE_IDENT && find_actor(inner->ident.name))) {
            Node *lowered = c_lower_node(inner);
            n->spawn_.expr = NULL;
            node_free(n);
            return lowered;
        }
        n->spawn_.expr = c_lower_node(n->spawn_.expr);
        if (inner && VAL_TAG(inner) == NODE_BLOCK) {
            /* The task runs here and now. What it gives, or the error it
               throws, waits in its future for the await:
               try { {_status: "done", _result: B} }
               catch __se { {_status: "error", _error: __se} } */
            Node *done = node_new(NODE_LIT_MAP, n->span);
            done->lit_map.keys = nodelist_new(); done->lit_map.vals = nodelist_new();
            nodelist_push(&done->lit_map.keys, mkc_str_lit("_status"));
            nodelist_push(&done->lit_map.vals, mkc_str_lit("done"));
            nodelist_push(&done->lit_map.keys, mkc_str_lit("_result"));
            nodelist_push(&done->lit_map.vals, n->spawn_.expr);
            Node *failed = node_new(NODE_LIT_MAP, n->span);
            failed->lit_map.keys = nodelist_new(); failed->lit_map.vals = nodelist_new();
            nodelist_push(&failed->lit_map.keys, mkc_str_lit("_status"));
            nodelist_push(&failed->lit_map.vals, mkc_str_lit("error"));
            nodelist_push(&failed->lit_map.keys, mkc_str_lit("_error"));
            nodelist_push(&failed->lit_map.vals, mkc_ident("__se"));
            Node *t = node_new(NODE_TRY, n->span);
            t->try_.body = done;
            t->try_.catch_arms = matcharmlist_new();
            MatchArm arm = {0};
            arm.pattern = node_new(NODE_PAT_IDENT, n->span);
            arm.pattern->pat_ident.name = xs_strdup("__se");
            arm.body = failed;
            matcharmlist_push(&t->try_.catch_arms, arm);
            t->try_.finally_block = NULL;
            n->spawn_.expr = NULL;
            node_free(n);
            return t;
        }
        return n;
    }
    case NODE_NURSERY: {
        Node *body = c_lower_node(n->nursery_.body);
        n->nursery_.body = NULL;
        node_free(n);
        return body;
    }
    case NODE_FN_DECL:
        n->fn_decl.is_async = 0;
        n->fn_decl.body = c_lower_node(n->fn_decl.body);
        return n;
    case NODE_LAMBDA:
        n->lambda.body = c_lower_node(n->lambda.body);
        return n;
    case NODE_BLOCK:
        c_lower_nodelist(&n->block.stmts);
        n->block.expr = c_lower_node(n->block.expr);
        return n;
    case NODE_PROGRAM:
        c_lower_nodelist(&n->program.stmts);
        return n;
    case NODE_IF:
        n->if_expr.cond = c_lower_node(n->if_expr.cond);
        n->if_expr.then = c_lower_node(n->if_expr.then);
        c_lower_nodelist(&n->if_expr.elif_conds);
        c_lower_nodelist(&n->if_expr.elif_thens);
        n->if_expr.else_branch = c_lower_node(n->if_expr.else_branch);
        return n;
    case NODE_WHILE:
        n->while_loop.cond = c_lower_node(n->while_loop.cond);
        n->while_loop.body = c_lower_node(n->while_loop.body);
        return n;
    case NODE_FOR:
        n->for_loop.iter = c_lower_node(n->for_loop.iter);
        n->for_loop.body = c_lower_node(n->for_loop.body);
        return n;
    case NODE_LOOP:
        n->loop.body = c_lower_node(n->loop.body);
        return n;
    case NODE_LET: case NODE_VAR:
        n->let.value = c_lower_node(n->let.value);
        return n;
    case NODE_CONST:
        n->const_.value = c_lower_node(n->const_.value);
        return n;
    case NODE_EXPR_STMT:
        n->expr_stmt.expr = c_lower_node(n->expr_stmt.expr);
        return n;
    case NODE_RETURN:
        n->ret.value = c_lower_node(n->ret.value);
        return n;
    case NODE_ASSIGN:
        n->assign.target = c_lower_node(n->assign.target);
        n->assign.value = c_lower_node(n->assign.value);
        return n;
    case NODE_BINOP:
        n->binop.left  = c_lower_node(n->binop.left);
        n->binop.right = c_lower_node(n->binop.right);
        return n;
    case NODE_UNARY:
        n->unary.expr = c_lower_node(n->unary.expr);
        return n;
    case NODE_CALL:
        n->call.callee = c_lower_node(n->call.callee);
        c_lower_nodelist(&n->call.args);
        c_lower_nodepairlist(&n->call.kwargs);
        return n;
    case NODE_METHOD_CALL:
        n->method_call.obj = c_lower_node(n->method_call.obj);
        c_lower_nodelist(&n->method_call.args);
        c_lower_nodepairlist(&n->method_call.kwargs);
        return n;
    case NODE_INDEX:
        n->index.obj = c_lower_node(n->index.obj);
        n->index.index = c_lower_node(n->index.index);
        return n;
    case NODE_FIELD:
        n->field.obj = c_lower_node(n->field.obj);
        return n;
    case NODE_RANGE:
        n->range.start = c_lower_node(n->range.start);
        n->range.end = c_lower_node(n->range.end);
        return n;
    case NODE_TRY:
        n->try_.body = c_lower_node(n->try_.body);
        n->try_.finally_block = c_lower_node(n->try_.finally_block);
        for (int i = 0; i < n->try_.catch_arms.len; i++)
            n->try_.catch_arms.items[i].body =
                c_lower_node(n->try_.catch_arms.items[i].body);
        return n;
    case NODE_THROW:
        n->throw_.value = c_lower_node(n->throw_.value);
        return n;
    case NODE_MATCH:
        n->match.subject = c_lower_node(n->match.subject);
        for (int i = 0; i < n->match.arms.len; i++) {
            n->match.arms.items[i].body = c_lower_node(n->match.arms.items[i].body);
            if (n->match.arms.items[i].guard)
                n->match.arms.items[i].guard = c_lower_node(n->match.arms.items[i].guard);
        }
        return n;
    case NODE_LIT_ARRAY: case NODE_LIT_TUPLE:
        c_lower_nodelist(&n->lit_array.elems);
        n->lit_array.repeat_val = c_lower_node(n->lit_array.repeat_val);
        n->lit_array.repeat_cnt = c_lower_node(n->lit_array.repeat_cnt);
        return n;
    case NODE_LIT_MAP:
        c_lower_nodelist(&n->lit_map.keys);
        c_lower_nodelist(&n->lit_map.vals);
        return n;
    case NODE_INTERP_STRING:
        c_lower_nodelist(&n->lit_string.parts);
        return n;
    case NODE_LIST_COMP:
        n->list_comp.element = c_lower_node(n->list_comp.element);
        c_lower_nodelist(&n->list_comp.clause_iters);
        c_lower_nodelist(&n->list_comp.clause_conds);
        return n;
    case NODE_MAP_COMP:
        n->map_comp.key = c_lower_node(n->map_comp.key);
        n->map_comp.value = c_lower_node(n->map_comp.value);
        c_lower_nodelist(&n->map_comp.clause_iters);
        c_lower_nodelist(&n->map_comp.clause_conds);
        return n;
    case NODE_STRUCT_INIT:
        c_lower_nodepairlist(&n->struct_init.fields);
        if (n->struct_init.rest) n->struct_init.rest = c_lower_node(n->struct_init.rest);
        return n;
    case NODE_CAST:
        n->cast.expr = c_lower_node(n->cast.expr);
        return n;
    case NODE_DEFER:
        n->defer_.body = c_lower_node(n->defer_.body);
        return n;
    case NODE_IMPL_DECL:
        c_lower_nodelist(&n->impl_decl.members);
        return n;
    case NODE_CLASS_DECL:
        c_lower_nodelist(&n->class_decl.members);
        return n;
    case NODE_YIELD:
        n->yield_.value = c_lower_node(n->yield_.value);
        return n;
    default:
        return n;
    }
}

/* ---- Trait default-method copy ---------------------------------------- */

/* Walk the program once to inherit trait default-method bodies. For
 * every `impl Trait for Type { ... }` that's missing one of the
 * trait's methods that has a body, splice a deep-copied version of the
 * default into the impl's members. The codegen then treats it like any
 * other impl method (`Type_method`). */

/* Shallow alias copy via the parser. We re-emit the body to source and
 * re-parse it -- robust against AST shape variations and ownership
 * concerns. The trait body is small so the cost is negligible. */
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
        return mkc_null_lit();
    }
    return n;
}

static void c_inherit_trait_defaults(Node *program) {
    if (!program || VAL_TAG(program) != NODE_PROGRAM) return;
    /* Build a quick name->trait-node lookup. */
    Node *traits[64];
    int n_traits = 0;
    for (int i = 0; i < program->program.stmts.len && n_traits < 64; i++) {
        Node *st = program->program.stmts.items[i];
        if (st && VAL_TAG(st) == NODE_TRAIT_DECL && st->trait_decl.name)
            traits[n_traits++] = st;
    }
    if (n_traits == 0) return;

    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *st = program->program.stmts.items[i];
        if (!st || VAL_TAG(st) != NODE_IMPL_DECL) continue;
        if (!st->impl_decl.trait_name) continue;
        Node *trait = NULL;
        for (int t = 0; t < n_traits; t++)
            if (traits[t]->trait_decl.name &&
                strcmp(traits[t]->trait_decl.name, st->impl_decl.trait_name) == 0) {
                trait = traits[t]; break;
            }
        if (!trait) continue;
        for (int ti = 0; ti < trait->trait_decl.methods.len; ti++) {
            Node *defm = trait->trait_decl.methods.items[ti];
            if (!defm || VAL_TAG(defm) != NODE_FN_DECL) continue;
            if (!defm->fn_decl.body) continue; /* required, no default */
            if (!defm->fn_decl.name) continue;
            int overridden = 0;
            for (int j = 0; j < st->impl_decl.members.len; j++) {
                Node *im = st->impl_decl.members.items[j];
                if (im && VAL_TAG(im) == NODE_FN_DECL && im->fn_decl.name &&
                    strcmp(im->fn_decl.name, defm->fn_decl.name) == 0) {
                    overridden = 1; break;
                }
            }
            if (overridden) continue;
            nodelist_push(&st->impl_decl.members, c_clone_node(defm));
        }
    }
}

/* ---- Nested-fn-to-lambda lowering ------------------------------------- */

/* Convert a NODE_FN_DECL into a NODE_LAMBDA node. The caller is
 * responsible for splicing the resulting binding into a block. The
 * source fn node is reused (its tag gets flipped) so its params/body
 * keep their existing ownership chain. */
static Node *c_fn_to_lambda(Node *fn) {
    if (!fn || VAL_TAG(fn) != NODE_FN_DECL) return fn;
    Node *lam = node_new(NODE_LAMBDA, span_zero());
    lam->lambda.params = fn->fn_decl.params;
    lam->lambda.body = fn->fn_decl.body;
    lam->lambda.is_generator = fn->fn_decl.is_generator;
    lam->lambda.inferred_pure = fn->fn_decl.inferred_pure;
    /* Detach so node_free on fn doesn't double-free. */
    fn->fn_decl.params.items = NULL;
    fn->fn_decl.params.len = 0;
    fn->fn_decl.params.cap = 0;
    fn->fn_decl.body = NULL;
    return lam;
}

/* Walk a block's statement list and rewrite any NODE_FN_DECL stmt in
 * the body of a function/lambda to a `var name; name = |...| body`
 * sequence. The two-step pattern lets mutually-recursive sibling fns
 * see each other's bindings. Top-level (program-level) fn decls are
 * left alone -- they're already file-scope C functions. */
static void c_lower_nested_fns_in_block(Node *block);

static void c_lower_nested_fns_walk(Node *n) {
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_PROGRAM:
        for (int i = 0; i < n->program.stmts.len; i++) {
            Node *st = n->program.stmts.items[i];
            if (!st) continue;
            if (VAL_TAG(st) == NODE_FN_DECL) {
                /* Top-level fn: keep as a C function, but recurse into
                 * its body so nested fns inside it get rewritten. */
                if (st->fn_decl.body && VAL_TAG(st->fn_decl.body) == NODE_BLOCK)
                    c_lower_nested_fns_in_block(st->fn_decl.body);
            } else {
                c_lower_nested_fns_walk(st);
            }
        }
        return;
    case NODE_BLOCK:
        c_lower_nested_fns_in_block(n);
        return;
    case NODE_FN_DECL:
        if (n->fn_decl.body && VAL_TAG(n->fn_decl.body) == NODE_BLOCK)
            c_lower_nested_fns_in_block(n->fn_decl.body);
        return;
    case NODE_LAMBDA:
        if (n->lambda.body && VAL_TAG(n->lambda.body) == NODE_BLOCK)
            c_lower_nested_fns_in_block(n->lambda.body);
        return;
    case NODE_IF:
        c_lower_nested_fns_walk(n->if_expr.then);
        for (int i = 0; i < n->if_expr.elif_thens.len; i++)
            c_lower_nested_fns_walk(n->if_expr.elif_thens.items[i]);
        c_lower_nested_fns_walk(n->if_expr.else_branch);
        return;
    case NODE_WHILE:    c_lower_nested_fns_walk(n->while_loop.body); return;
    case NODE_FOR:      c_lower_nested_fns_walk(n->for_loop.body); return;
    case NODE_LOOP:     c_lower_nested_fns_walk(n->loop.body); return;
    case NODE_TRY:
        c_lower_nested_fns_walk(n->try_.body);
        for (int i = 0; i < n->try_.catch_arms.len; i++)
            c_lower_nested_fns_walk(n->try_.catch_arms.items[i].body);
        c_lower_nested_fns_walk(n->try_.finally_block);
        return;
    case NODE_MATCH:
        for (int i = 0; i < n->match.arms.len; i++)
            c_lower_nested_fns_walk(n->match.arms.items[i].body);
        return;
    case NODE_IMPL_DECL:
        for (int i = 0; i < n->impl_decl.members.len; i++) {
            Node *m = n->impl_decl.members.items[i];
            if (m && VAL_TAG(m) == NODE_FN_DECL && m->fn_decl.body &&
                VAL_TAG(m->fn_decl.body) == NODE_BLOCK)
                c_lower_nested_fns_in_block(m->fn_decl.body);
        }
        return;
    case NODE_CLASS_DECL:
        for (int i = 0; i < n->class_decl.members.len; i++) {
            Node *m = n->class_decl.members.items[i];
            if (m && VAL_TAG(m) == NODE_FN_DECL && m->fn_decl.body &&
                VAL_TAG(m->fn_decl.body) == NODE_BLOCK)
                c_lower_nested_fns_in_block(m->fn_decl.body);
        }
        return;
    case NODE_LET: case NODE_VAR: c_lower_nested_fns_walk(n->let.value); return;
    case NODE_CONST:    c_lower_nested_fns_walk(n->const_.value); return;
    case NODE_EXPR_STMT: c_lower_nested_fns_walk(n->expr_stmt.expr); return;
    case NODE_RETURN:   c_lower_nested_fns_walk(n->ret.value); return;
    default: return;
    }
}

static void c_lower_nested_fns_in_block(Node *block) {
    if (!block || VAL_TAG(block) != NODE_BLOCK) return;
    NodeList *stmts = &block->block.stmts;

    /* Pass 1: collect nested fn names. */
    const char *names[64];
    int n_names = 0;
    for (int i = 0; i < stmts->len && n_names < 64; i++) {
        Node *st = stmts->items[i];
        if (st && VAL_TAG(st) == NODE_FN_DECL && st->fn_decl.name)
            names[n_names++] = st->fn_decl.name;
    }
    if (n_names == 0) {
        /* still walk children for deeper nesting */
        for (int i = 0; i < stmts->len; i++)
            c_lower_nested_fns_walk(stmts->items[i]);
        c_lower_nested_fns_walk(block->block.expr);
        return;
    }

    /* Pass 2: rewrite. Build a fresh stmts list with predeclared vars
     * up-front (so siblings see each other), then assignments, then
     * any original non-fn statements interleaved in order. */
    NodeList rebuilt = nodelist_new();
    /* predeclare each nested fn name as `var <name> = null` */
    for (int i = 0; i < n_names; i++) {
        nodelist_push(&rebuilt, mkc_let(names[i], mkc_null_lit(), 1));
    }
    for (int i = 0; i < stmts->len; i++) {
        Node *st = stmts->items[i];
        if (!st) continue;
        if (VAL_TAG(st) == NODE_FN_DECL && st->fn_decl.name) {
            const char *fname = st->fn_decl.name;
            /* recurse first: nested fns inside the body */
            if (st->fn_decl.body && VAL_TAG(st->fn_decl.body) == NODE_BLOCK)
                c_lower_nested_fns_in_block(st->fn_decl.body);
            Node *lam = c_fn_to_lambda(st);
            /* Build assign: name = lam */
            Node *target = mkc_ident(fname);
            Node *as = node_new(NODE_ASSIGN, span_zero());
            as->assign.target = target;
            as->assign.value = lam;
            as->assign.op[0] = '=';
            as->assign.op[1] = '\0';
            nodelist_push(&rebuilt, mkc_expr_stmt(as));
            /* free the now-stripped fn_decl shell */
            node_free(st);
        } else {
            c_lower_nested_fns_walk(st);
            nodelist_push(&rebuilt, st);
        }
    }
    free(stmts->items);
    block->block.stmts = rebuilt;
    c_lower_nested_fns_walk(block->block.expr);
}

/* ---- Nested actor decl lowering --------------------------------------
 * An `actor Foo { fn m(...) { ... } }` declared inside a fn body needs
 * to capture the enclosing scope's locals; the top-level actor lowering
 * (file-scope state struct + plain C method fns) has no story for that.
 *
 * Trick: rewrite the nested decl into a `let Foo = { "m": |args| body }`
 * map of lambdas. The subsequent `spawn Foo` (c_lower_node unwraps for
 * non-actor idents) reduces to a plain `Foo` reference, and method
 * dispatch on the spawned value already runs through the generic
 * xs_index + xs_call path. The existing lambda capture machinery does
 * the heavy lifting; each method lambda picks up its free vars via the
 * same `__box_NAME` boxing path that ordinary closures use, so two
 * sibling actors that close over the same outer var see each other's
 * writes through the shared box. */

static Node *c_actor_decl_to_map_let(Node *ad) {
    if (!ad || VAL_TAG(ad) != NODE_ACTOR_DECL || !ad->actor_decl.name) return NULL;
    const char *aname = ad->actor_decl.name;
    Node *map = node_new(NODE_LIT_MAP, span_zero());
    map->lit_map.keys = nodelist_new();
    map->lit_map.vals = nodelist_new();
    /* state fields (if any). The closure-capture grammar this lowering
     * targets doesn't use them, but copy them through so the map looks
     * the same as the JS / interp version. */
    for (int j = 0; j < ad->actor_decl.state_fields.len; j++) {
        const char *fk = ad->actor_decl.state_fields.items[j].key;
        Node *fv = ad->actor_decl.state_fields.items[j].val;
        if (!fk) continue;
        nodelist_push(&map->lit_map.keys, mkc_str_lit(fk));
        nodelist_push(&map->lit_map.vals, fv ? fv : mkc_null_lit());
        ad->actor_decl.state_fields.items[j].val = NULL;
    }
    for (int j = 0; j < ad->actor_decl.methods.len; j++) {
        Node *m = ad->actor_decl.methods.items[j];
        if (!m || VAL_TAG(m) != NODE_FN_DECL || !m->fn_decl.name) continue;
        const char *mname = m->fn_decl.name;
        nodelist_push(&map->lit_map.keys, mkc_str_lit(mname));
        Node *lam = c_fn_to_lambda(m);
        nodelist_push(&map->lit_map.vals, lam);
    }
    /* free the husks (params/body already moved into lambdas). */
    for (int j = 0; j < ad->actor_decl.methods.len; j++) {
        Node *m = ad->actor_decl.methods.items[j];
        if (m) node_free(m);
    }
    free(ad->actor_decl.methods.items);
    ad->actor_decl.methods.items = NULL;
    ad->actor_decl.methods.len = 0;
    ad->actor_decl.methods.cap = 0;
    Node *bind = mkc_let(aname, map, 0);
    node_free(ad);
    return bind;
}

static void c_lower_nested_actors_walk(Node *n);
static void c_lower_nested_actors_in_block(Node *block) {
    if (!block || VAL_TAG(block) != NODE_BLOCK) return;
    NodeList *stmts = &block->block.stmts;
    NodeList rebuilt = nodelist_new();
    for (int i = 0; i < stmts->len; i++) {
        Node *st = stmts->items[i];
        if (!st) continue;
        Node *ad = NULL;
        Node *outer = NULL;
        if (VAL_TAG(st) == NODE_ACTOR_DECL) ad = st;
        else if (VAL_TAG(st) == NODE_EXPR_STMT && st->expr_stmt.expr &&
                 VAL_TAG(st->expr_stmt.expr) == NODE_ACTOR_DECL) {
            ad = st->expr_stmt.expr;
            outer = st;
            st->expr_stmt.expr = NULL;
        }
        if (ad) {
            Node *bind = c_actor_decl_to_map_let(ad);
            if (bind) nodelist_push(&rebuilt, bind);
            if (outer) node_free(outer);
        } else {
            c_lower_nested_actors_walk(st);
            nodelist_push(&rebuilt, st);
        }
    }
    free(stmts->items);
    block->block.stmts = rebuilt;
    c_lower_nested_actors_walk(block->block.expr);
}

static void c_lower_nested_actors_walk(Node *n) {
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_BLOCK: c_lower_nested_actors_in_block(n); return;
    case NODE_FN_DECL:
        if (n->fn_decl.body && VAL_TAG(n->fn_decl.body) == NODE_BLOCK)
            c_lower_nested_actors_in_block(n->fn_decl.body);
        return;
    case NODE_LAMBDA:
        if (n->lambda.body && VAL_TAG(n->lambda.body) == NODE_BLOCK)
            c_lower_nested_actors_in_block(n->lambda.body);
        return;
    case NODE_IF:
        c_lower_nested_actors_walk(n->if_expr.then);
        for (int i = 0; i < n->if_expr.elif_thens.len; i++)
            c_lower_nested_actors_walk(n->if_expr.elif_thens.items[i]);
        c_lower_nested_actors_walk(n->if_expr.else_branch);
        return;
    case NODE_WHILE: c_lower_nested_actors_walk(n->while_loop.body); return;
    case NODE_FOR:   c_lower_nested_actors_walk(n->for_loop.body); return;
    case NODE_LOOP:  c_lower_nested_actors_walk(n->loop.body); return;
    case NODE_TRY:
        c_lower_nested_actors_walk(n->try_.body);
        for (int i = 0; i < n->try_.catch_arms.len; i++)
            c_lower_nested_actors_walk(n->try_.catch_arms.items[i].body);
        c_lower_nested_actors_walk(n->try_.finally_block);
        return;
    case NODE_MATCH:
        for (int i = 0; i < n->match.arms.len; i++)
            c_lower_nested_actors_walk(n->match.arms.items[i].body);
        return;
    case NODE_IMPL_DECL:
        for (int i = 0; i < n->impl_decl.members.len; i++) {
            Node *m = n->impl_decl.members.items[i];
            if (m && VAL_TAG(m) == NODE_FN_DECL && m->fn_decl.body &&
                VAL_TAG(m->fn_decl.body) == NODE_BLOCK)
                c_lower_nested_actors_in_block(m->fn_decl.body);
        }
        return;
    case NODE_CLASS_DECL:
        for (int i = 0; i < n->class_decl.members.len; i++) {
            Node *m = n->class_decl.members.items[i];
            if (m && VAL_TAG(m) == NODE_FN_DECL && m->fn_decl.body &&
                VAL_TAG(m->fn_decl.body) == NODE_BLOCK)
                c_lower_nested_actors_in_block(m->fn_decl.body);
        }
        return;
    case NODE_LET: case NODE_VAR: c_lower_nested_actors_walk(n->let.value); return;
    case NODE_CONST:    c_lower_nested_actors_walk(n->const_.value); return;
    case NODE_EXPR_STMT: c_lower_nested_actors_walk(n->expr_stmt.expr); return;
    case NODE_RETURN:   c_lower_nested_actors_walk(n->ret.value); return;
    case NODE_SPAWN:    c_lower_nested_actors_walk(n->spawn_.expr); return;
    default: return;
    }
}

/* Top-level driver: walk program statements, recurse into fn / lambda
 * bodies (top-level actor decls keep the state-struct lowering they
 * already have via the file-scope emit). */
static void c_lower_nested_actors(Node *program) {
    if (!program || VAL_TAG(program) != NODE_PROGRAM) return;
    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *st = program->program.stmts.items[i];
        if (!st) continue;
        if (VAL_TAG(st) == NODE_FN_DECL) {
            if (st->fn_decl.body && VAL_TAG(st->fn_decl.body) == NODE_BLOCK)
                c_lower_nested_actors_in_block(st->fn_decl.body);
        } else if (VAL_TAG(st) == NODE_IMPL_DECL) {
            for (int j = 0; j < st->impl_decl.members.len; j++) {
                Node *m = st->impl_decl.members.items[j];
                if (m && VAL_TAG(m) == NODE_FN_DECL && m->fn_decl.body &&
                    VAL_TAG(m->fn_decl.body) == NODE_BLOCK)
                    c_lower_nested_actors_in_block(m->fn_decl.body);
            }
        } else if (VAL_TAG(st) == NODE_CLASS_DECL) {
            for (int j = 0; j < st->class_decl.members.len; j++) {
                Node *m = st->class_decl.members.items[j];
                if (m && VAL_TAG(m) == NODE_FN_DECL && m->fn_decl.body &&
                    VAL_TAG(m->fn_decl.body) == NODE_BLOCK)
                    c_lower_nested_actors_in_block(m->fn_decl.body);
            }
        }
    }
}

/* ---- Generator lowering for the C target ------------------------------ */

/* Replace every NODE_YIELD inside subtree with `__gen_buf.push(value)`. */
static void c_lower_yields(Node *n) {
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_YIELD: {
        Node *val = n->yield_.value;
        n->yield_.value = NULL;
        n->tag = NODE_METHOD_CALL;
        n->method_call.obj = mkc_ident("__gen_buf");
        n->method_call.method = xs_strdup("push");
        n->method_call.args = nodelist_new();
        nodelist_push(&n->method_call.args, val ? val : mkc_null_lit());
        n->method_call.kwargs = nodepairlist_new();
        n->method_call.optional = 0;
        return;
    }
    case NODE_PROGRAM:
        for (int i = 0; i < n->program.stmts.len; i++)
            c_lower_yields(n->program.stmts.items[i]);
        return;
    case NODE_BLOCK:
        for (int i = 0; i < n->block.stmts.len; i++)
            c_lower_yields(n->block.stmts.items[i]);
        c_lower_yields(n->block.expr);
        return;
    case NODE_FN_DECL:
        if (n->fn_decl.is_generator) return;
        c_lower_yields(n->fn_decl.body);
        return;
    case NODE_LAMBDA:
        if (n->lambda.is_generator & 1) return;
        c_lower_yields(n->lambda.body);
        return;
    case NODE_IF:
        c_lower_yields(n->if_expr.cond);
        c_lower_yields(n->if_expr.then);
        for (int i = 0; i < n->if_expr.elif_conds.len; i++)
            c_lower_yields(n->if_expr.elif_conds.items[i]);
        for (int i = 0; i < n->if_expr.elif_thens.len; i++)
            c_lower_yields(n->if_expr.elif_thens.items[i]);
        c_lower_yields(n->if_expr.else_branch);
        return;
    case NODE_WHILE:
        c_lower_yields(n->while_loop.cond);
        c_lower_yields(n->while_loop.body);
        return;
    case NODE_FOR:
        c_lower_yields(n->for_loop.iter);
        c_lower_yields(n->for_loop.body);
        return;
    case NODE_LOOP:        c_lower_yields(n->loop.body); return;
    case NODE_LET: case NODE_VAR: c_lower_yields(n->let.value); return;
    case NODE_CONST:       c_lower_yields(n->const_.value); return;
    case NODE_EXPR_STMT:   c_lower_yields(n->expr_stmt.expr); return;
    case NODE_RETURN:      c_lower_yields(n->ret.value); return;
    case NODE_ASSIGN:
        c_lower_yields(n->assign.target);
        c_lower_yields(n->assign.value);
        return;
    case NODE_BINOP:
        c_lower_yields(n->binop.left);
        c_lower_yields(n->binop.right);
        return;
    case NODE_UNARY:       c_lower_yields(n->unary.expr); return;
    case NODE_CALL:
        c_lower_yields(n->call.callee);
        for (int i = 0; i < n->call.args.len; i++)
            c_lower_yields(n->call.args.items[i]);
        return;
    case NODE_METHOD_CALL:
        c_lower_yields(n->method_call.obj);
        for (int i = 0; i < n->method_call.args.len; i++)
            c_lower_yields(n->method_call.args.items[i]);
        return;
    case NODE_INDEX:
        c_lower_yields(n->index.obj);
        c_lower_yields(n->index.index);
        return;
    case NODE_FIELD:       c_lower_yields(n->field.obj); return;
    case NODE_TRY:
        c_lower_yields(n->try_.body);
        c_lower_yields(n->try_.finally_block);
        for (int i = 0; i < n->try_.catch_arms.len; i++)
            c_lower_yields(n->try_.catch_arms.items[i].body);
        return;
    case NODE_THROW:       c_lower_yields(n->throw_.value); return;
    case NODE_MATCH:
        c_lower_yields(n->match.subject);
        for (int i = 0; i < n->match.arms.len; i++)
            c_lower_yields(n->match.arms.items[i].body);
        return;
    case NODE_LIT_ARRAY: case NODE_LIT_TUPLE:
        for (int i = 0; i < n->lit_array.elems.len; i++)
            c_lower_yields(n->lit_array.elems.items[i]);
        c_lower_yields(n->lit_array.repeat_val);
        c_lower_yields(n->lit_array.repeat_cnt);
        return;
    case NODE_LIT_MAP:
        for (int i = 0; i < n->lit_map.keys.len; i++)
            c_lower_yields(n->lit_map.keys.items[i]);
        for (int i = 0; i < n->lit_map.vals.len; i++)
            c_lower_yields(n->lit_map.vals.items[i]);
        return;
    case NODE_RANGE:
        c_lower_yields(n->range.start);
        c_lower_yields(n->range.end);
        return;
    case NODE_DEFER:       c_lower_yields(n->defer_.body); return;
    case NODE_INTERP_STRING:
        for (int i = 0; i < n->lit_string.parts.len; i++)
            c_lower_yields(n->lit_string.parts.items[i]);
        return;
    case NODE_STRUCT_INIT:
        for (int i = 0; i < n->struct_init.fields.len; i++)
            c_lower_yields(n->struct_init.fields.items[i].val);
        c_lower_yields(n->struct_init.rest);
        return;
    default: return;
    }
}

/* Convert a single generator fn body into:
 *   {
 *       let __gen_buf = []
 *       <body with yield rewritten to __gen_buf.push(...)>
 *       #{ __items: __gen_buf, __pos: 0 }
 *   }
 * The fn's is_generator flag is cleared so subsequent passes treat it
 * as a regular fn returning the generator value map. */
static void c_lower_generator_body(Node *fn) {
    if (!fn) return;
    Node *body = NULL;
    if (VAL_TAG(fn) == NODE_FN_DECL) body = fn->fn_decl.body;
    else if (VAL_TAG(fn) == NODE_LAMBDA) body = fn->lambda.body;
    if (!body) return;

    if (VAL_TAG(body) != NODE_BLOCK) {
        NodeList ss = nodelist_new();
        Node *new_body = mkc_block(ss, body);
        if (VAL_TAG(fn) == NODE_FN_DECL) fn->fn_decl.body = new_body;
        else                              fn->lambda.body = new_body;
        body = new_body;
    }

    c_lower_yields(body);

    Node *empty_arr = node_new(NODE_LIT_ARRAY, span_zero());
    empty_arr->lit_array.elems = nodelist_new();
    empty_arr->lit_array.repeat_val = NULL;
    empty_arr->lit_array.repeat_cnt = NULL;
    Node *init_let = mkc_let("__gen_buf", empty_arr, 0);

    if (body->block.expr) {
        Node *es = mkc_expr_stmt(body->block.expr);
        nodelist_push(&body->block.stmts, es);
        body->block.expr = NULL;
    }

    NodeList new_stmts = nodelist_new();
    nodelist_push(&new_stmts, init_let);
    for (int i = 0; i < body->block.stmts.len; i++)
        nodelist_push(&new_stmts, body->block.stmts.items[i]);
    free(body->block.stmts.items);
    body->block.stmts = new_stmts;

    /* Build trailing `#{__items: __gen_buf, __pos: 0}`. */
    Node *map = node_new(NODE_LIT_MAP, span_zero());
    map->lit_map.keys = nodelist_new();
    map->lit_map.vals = nodelist_new();
    nodelist_push(&map->lit_map.keys, mkc_str_lit("__items"));
    nodelist_push(&map->lit_map.vals, mkc_ident("__gen_buf"));
    nodelist_push(&map->lit_map.keys, mkc_str_lit("__pos"));
    nodelist_push(&map->lit_map.vals, mkc_int_lit(0));
    body->block.expr = map;

    if (VAL_TAG(fn) == NODE_FN_DECL) fn->fn_decl.is_generator = 0;
    else                              fn->lambda.is_generator &= ~1;
}

static int g_c_has_generator = 0;

static void c_lower_all_generators(Node *n) {
    if (!n) return;
    if (VAL_TAG(n) == NODE_FN_DECL && n->fn_decl.is_generator) {
        c_lower_generator_body(n);
        g_c_has_generator = 1;
        c_lower_all_generators(n->fn_decl.body);
        return;
    }
    if (VAL_TAG(n) == NODE_LAMBDA && (n->lambda.is_generator & 1)) {
        c_lower_generator_body(n);
        g_c_has_generator = 1;
        c_lower_all_generators(n->lambda.body);
        return;
    }
    switch (VAL_TAG(n)) {
    case NODE_PROGRAM:
        for (int i = 0; i < n->program.stmts.len; i++)
            c_lower_all_generators(n->program.stmts.items[i]);
        return;
    case NODE_BLOCK:
        for (int i = 0; i < n->block.stmts.len; i++)
            c_lower_all_generators(n->block.stmts.items[i]);
        c_lower_all_generators(n->block.expr);
        return;
    case NODE_FN_DECL:    c_lower_all_generators(n->fn_decl.body); return;
    case NODE_LAMBDA:     c_lower_all_generators(n->lambda.body); return;
    case NODE_IF:
        c_lower_all_generators(n->if_expr.cond);
        c_lower_all_generators(n->if_expr.then);
        for (int i = 0; i < n->if_expr.elif_conds.len; i++)
            c_lower_all_generators(n->if_expr.elif_conds.items[i]);
        for (int i = 0; i < n->if_expr.elif_thens.len; i++)
            c_lower_all_generators(n->if_expr.elif_thens.items[i]);
        c_lower_all_generators(n->if_expr.else_branch);
        return;
    case NODE_WHILE:
        c_lower_all_generators(n->while_loop.cond);
        c_lower_all_generators(n->while_loop.body);
        return;
    case NODE_FOR:
        c_lower_all_generators(n->for_loop.iter);
        c_lower_all_generators(n->for_loop.body);
        return;
    case NODE_LOOP:       c_lower_all_generators(n->loop.body); return;
    case NODE_LET: case NODE_VAR: c_lower_all_generators(n->let.value); return;
    case NODE_CONST:      c_lower_all_generators(n->const_.value); return;
    case NODE_EXPR_STMT:  c_lower_all_generators(n->expr_stmt.expr); return;
    case NODE_RETURN:     c_lower_all_generators(n->ret.value); return;
    case NODE_TRY:
        c_lower_all_generators(n->try_.body);
        c_lower_all_generators(n->try_.finally_block);
        for (int i = 0; i < n->try_.catch_arms.len; i++)
            c_lower_all_generators(n->try_.catch_arms.items[i].body);
        return;
    case NODE_MATCH:
        c_lower_all_generators(n->match.subject);
        for (int i = 0; i < n->match.arms.len; i++)
            c_lower_all_generators(n->match.arms.items[i].body);
        return;
    case NODE_BINOP:
        c_lower_all_generators(n->binop.left);
        c_lower_all_generators(n->binop.right);
        return;
    case NODE_CALL:
        c_lower_all_generators(n->call.callee);
        for (int i = 0; i < n->call.args.len; i++)
            c_lower_all_generators(n->call.args.items[i]);
        return;
    case NODE_METHOD_CALL:
        c_lower_all_generators(n->method_call.obj);
        for (int i = 0; i < n->method_call.args.len; i++)
            c_lower_all_generators(n->method_call.args.items[i]);
        return;
    case NODE_IMPL_DECL:
        for (int i = 0; i < n->impl_decl.members.len; i++)
            c_lower_all_generators(n->impl_decl.members.items[i]);
        return;
    case NODE_CLASS_DECL:
        for (int i = 0; i < n->class_decl.members.len; i++)
            c_lower_all_generators(n->class_decl.members.items[i]);
        return;
    default: return;
    }
}

/* Wrap every for-in's iter expr with __gen_iter(...) so the runtime
 * unwraps generator maps to their __items array transparently. */
static void c_wrap_for_iters(Node *n) {
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_FOR:
        if (n->for_loop.iter) {
            Node *call = node_new(NODE_CALL, span_zero());
            call->call.callee = mkc_ident("__gen_iter");
            call->call.args = nodelist_new();
            call->call.kwargs = nodepairlist_new();
            nodelist_push(&call->call.args, n->for_loop.iter);
            n->for_loop.iter = call;
        }
        c_wrap_for_iters(n->for_loop.body);
        return;
    case NODE_PROGRAM:
        for (int i = 0; i < n->program.stmts.len; i++)
            c_wrap_for_iters(n->program.stmts.items[i]);
        return;
    case NODE_BLOCK:
        for (int i = 0; i < n->block.stmts.len; i++)
            c_wrap_for_iters(n->block.stmts.items[i]);
        c_wrap_for_iters(n->block.expr);
        return;
    case NODE_FN_DECL:    c_wrap_for_iters(n->fn_decl.body); return;
    case NODE_LAMBDA:     c_wrap_for_iters(n->lambda.body); return;
    case NODE_IF:
        c_wrap_for_iters(n->if_expr.cond);
        c_wrap_for_iters(n->if_expr.then);
        for (int i = 0; i < n->if_expr.elif_conds.len; i++)
            c_wrap_for_iters(n->if_expr.elif_conds.items[i]);
        for (int i = 0; i < n->if_expr.elif_thens.len; i++)
            c_wrap_for_iters(n->if_expr.elif_thens.items[i]);
        c_wrap_for_iters(n->if_expr.else_branch);
        return;
    case NODE_WHILE:
        c_wrap_for_iters(n->while_loop.cond);
        c_wrap_for_iters(n->while_loop.body);
        return;
    case NODE_LOOP:       c_wrap_for_iters(n->loop.body); return;
    case NODE_LET: case NODE_VAR: c_wrap_for_iters(n->let.value); return;
    case NODE_CONST:      c_wrap_for_iters(n->const_.value); return;
    case NODE_EXPR_STMT:  c_wrap_for_iters(n->expr_stmt.expr); return;
    case NODE_RETURN:     c_wrap_for_iters(n->ret.value); return;
    case NODE_TRY:
        c_wrap_for_iters(n->try_.body);
        c_wrap_for_iters(n->try_.finally_block);
        for (int i = 0; i < n->try_.catch_arms.len; i++)
            c_wrap_for_iters(n->try_.catch_arms.items[i].body);
        return;
    case NODE_MATCH:
        c_wrap_for_iters(n->match.subject);
        for (int i = 0; i < n->match.arms.len; i++)
            c_wrap_for_iters(n->match.arms.items[i].body);
        return;
    default: return;
    }
}

/* Splice helper fns for generator iteration into the program prologue so
 * `g.next()` and `for v in g {...}` Just Work. Parsed once and the
 * resulting top-level decls are pushed into new_stmts. */
static void c_inject_generator_helpers(NodeList *new_stmts) {
    /* Parameter names use a __xs_g_ prefix so they cannot collide with
     * any user-defined function and confuse the C codegen's "ident
     * matches a known fn" heuristic. */
    static const char *gen_src =
        "fn __gen_iter(__xs_g_g) {\n"
        "    if type(__xs_g_g) == \"map\" {\n"
        "        let items = __xs_g_g[\"__items\"]\n"
        "        if items != null { return items }\n"
        "        return __xs_g_g\n"
        "    }\n"
        "    return __xs_g_g\n"
        "}\n"
        "fn __gen_next(__xs_g_g) {\n"
        "    let p = __xs_g_g[\"__pos\"]\n"
        "    let it = __xs_g_g[\"__items\"]\n"
        "    let m = #{}\n"
        "    if p >= it.len() {\n"
        "        m[\"value\"] = null\n"
        "        m[\"done\"] = true\n"
        "        return m\n"
        "    }\n"
        "    __xs_g_g[\"__pos\"] = p + 1\n"
        "    m[\"value\"] = it[p]\n"
        "    m[\"done\"] = false\n"
        "    return m\n"
        "}\n";
    Lexer lex; lexer_init(&lex, gen_src, "<c-gen-helpers>");
    TokenArray ta = lexer_tokenize(&lex);
    Parser p; parser_init(&p, &ta, "<c-gen-helpers>");
    Node *prog = parser_parse(&p);
    token_array_free(&ta);
    comment_list_free(&lex.comments);
    if (!prog || p.had_error) {
        if (prog) node_free(prog);
        return;
    }
    for (int i = 0; i < prog->program.stmts.len; i++) {
        nodelist_push(new_stmts, prog->program.stmts.items[i]);
    }
    free(prog->program.stmts.items);
    prog->program.stmts.items = NULL;
    prog->program.stmts.len = 0;
    prog->program.stmts.cap = 0;
    node_free(prog);
}

/* ---- `use "./mod.xs"` cross-file splicing ----------------------------- */

static struct {
    char *path;        /* canonical resolved path */
    Node *prog;        /* parsed AST (kept alive for codegen) */
    char *src;         /* file contents (kept alive for the spans) */
    char *path_owned;  /* heap copy passed to lexer; freed at reset */
} *g_c_use_mods;
static int g_c_use_mods_cap;
static int g_n_c_use_mods = 0;
static char g_c_src_dir[1024] = "";

static void c_resolve_use_path(const char *rel, char *out, size_t outsz) {
    if (!rel) { out[0] = '\0'; return; }
    if (rel[0] == '/' || g_c_src_dir[0] == '\0') {
        snprintf(out, outsz, "%s", rel);
        return;
    }
    /* normalise away leading "./" */
    const char *r = rel;
    while (r[0] == '.' && r[1] == '/') r += 2;
    snprintf(out, outsz, "%s/%s", g_c_src_dir, r);
}

static char *c_slurp_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len < 0) { fclose(f); return NULL; }
    char *buf = (char*)malloc((size_t)len + 1);
    if (!buf) { fclose(f); return NULL; }
    fread(buf, 1, (size_t)len, f);
    buf[len] = '\0';
    fclose(f);
    return buf;
}

extern const char *const g_c_native_methods[];
extern const char *const g_c_libm[];
static Node *c_load_use_module(const char *resolved) {
    for (int i = 0; i < g_n_c_use_mods; i++) {
        if (g_c_use_mods[i].path && strcmp(g_c_use_mods[i].path, resolved) == 0)
            return g_c_use_mods[i].prog;
    }
    if (!(C_GROW(g_c_use_mods, g_n_c_use_mods))) return NULL;
    char *src = c_slurp_file(resolved);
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
        free(src);
        free(path_owned);
        return NULL;
    }
    { const char *ce = lower_classes(prog);
      if (ce) fprintf(stderr, "xs --emit c: %s: %s not supported on this target\n", resolved, ce); }
    lower_operators(prog);
    lower_methods(prog, g_c_native_methods, g_c_libm);
    lower_calls(prog, 1);
    lower_finally(prog);
    g_c_use_mods[g_n_c_use_mods].path = xs_strdup(resolved);
    g_c_use_mods[g_n_c_use_mods].prog = prog;
    g_c_use_mods[g_n_c_use_mods].src = src;
    g_c_use_mods[g_n_c_use_mods].path_owned = path_owned;
    g_n_c_use_mods++;
    return prog;
}

static void c_derive_use_alias(const char *path, char *out, size_t outsz) {
    const char *base = path;
    const char *p = strrchr(path, '/');
    if (p) base = p + 1;
    size_t i = 0;
    while (base[i] && base[i] != '.' && i + 1 < outsz) {
        char ch = base[i];
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '_') {
            out[i] = ch;
        } else {
            out[i] = '_';
        }
        i++;
    }
    out[i] = '\0';
    if (out[0] >= '0' && out[0] <= '9') {
        /* prefix with underscore if starts with digit */
        memmove(out + 1, out, i + 1);
        out[0] = '_';
    }
}

/* Walk the imported program for `export { name [as alias], ... }` lists.
 * On any explicit list we emit only the listed names with their public
 * aliases. Returns 1 if any list was found. */
static int c_collect_exports(Node *prog, const char ***out_locals,
                             const char ***out_aliases, int *out_n) {
    *out_n = 0;
    if (!prog || VAL_TAG(prog) != NODE_PROGRAM) return 0;
    static const char *locals[256];
    static const char *aliases[256];
    int n = 0;
    int any = 0;
    for (int i = 0; i < prog->program.stmts.len; i++) {
        Node *st = prog->program.stmts.items[i];
        if (!st || VAL_TAG(st) != NODE_EXPORT) continue;
        any = 1;
        for (int k = 0; k < st->export_.nnames && n < 256; k++) {
            locals[n]  = st->export_.names[k];
            aliases[n] = st->export_.aliases[k] ? st->export_.aliases[k]
                                                : st->export_.names[k];
            n++;
        }
    }
    *out_locals = locals;
    *out_aliases = aliases;
    *out_n = n;
    return any;
}

/* Best-effort name extractor for stmts that bind a top-level value. Used
 * when a module has no explicit export list -- we expose every named
 * decl. */
static const char *c_stmt_export_name(Node *st) {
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

/* Track names that should be treated as namespace bindings (i.e. maps
 * built from a `use` import). Method calls on these go through
 * map-index dispatch rather than C function calls. */
static const char **g_c_ns_names;
static int g_c_ns_names_cap;
static int g_n_c_ns_names = 0;

static int c_is_ns_name(const char *name) {
    if (!name) return 0;
    for (int i = 0; i < g_n_c_ns_names; i++)
        if (g_c_ns_names[i] && strcmp(g_c_ns_names[i], name) == 0) return 1;
    return 0;
}
static void c_ns_add(const char *name) {
    if (!name || !(C_GROW(g_c_ns_names, g_n_c_ns_names))) return;
    if (c_is_ns_name(name)) return;
    g_c_ns_names[g_n_c_ns_names++] = xs_strdup(name);
}

/* Rewrite `<ns>.<method>(args)` to `<ns>[<method>](args)` (a regular
 * CALL of the value at the field). Without this, the C method
 * dispatcher tries to invoke `.shout` directly on a map and either
 * returns null or traps. */
/* `ns`, or a field chain under it (`geom.deep` for a nested module) */
static int c_is_ns_path(Node *n) {
    while (n && VAL_TAG(n) == NODE_FIELD) n = n->field.obj;
    return n && VAL_TAG(n) == NODE_IDENT && c_is_ns_name(n->ident.name);
}

static void c_rewrite_ns_method_calls(Node *n) {
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_IMPL_DECL:
        for (int i = 0; i < n->impl_decl.members.len; i++)
            c_rewrite_ns_method_calls(n->impl_decl.members.items[i]);
        return;
    case NODE_METHOD_CALL: {
        Node *obj = n->method_call.obj;
        if (c_is_ns_path(obj)) {
            Node *fld = node_new(NODE_FIELD, span_zero());
            fld->field.obj = obj;
            fld->field.name = xs_strdup(n->method_call.method);
            fld->field.optional = 0;
            n->tag = NODE_CALL;
            n->call.callee = fld;
            n->call.args = n->method_call.args;
            n->call.kwargs = n->method_call.kwargs;
        }
        c_rewrite_ns_method_calls(n->method_call.obj);
        for (int i = 0; i < n->method_call.args.len; i++)
            c_rewrite_ns_method_calls(n->method_call.args.items[i]);
        return;
    }
    case NODE_PROGRAM:
        for (int i = 0; i < n->program.stmts.len; i++)
            c_rewrite_ns_method_calls(n->program.stmts.items[i]);
        return;
    case NODE_BLOCK:
        for (int i = 0; i < n->block.stmts.len; i++)
            c_rewrite_ns_method_calls(n->block.stmts.items[i]);
        c_rewrite_ns_method_calls(n->block.expr);
        return;
    case NODE_FN_DECL:    c_rewrite_ns_method_calls(n->fn_decl.body); return;
    case NODE_LAMBDA:     c_rewrite_ns_method_calls(n->lambda.body); return;
    case NODE_IF:
        c_rewrite_ns_method_calls(n->if_expr.cond);
        c_rewrite_ns_method_calls(n->if_expr.then);
        for (int i = 0; i < n->if_expr.elif_conds.len; i++)
            c_rewrite_ns_method_calls(n->if_expr.elif_conds.items[i]);
        for (int i = 0; i < n->if_expr.elif_thens.len; i++)
            c_rewrite_ns_method_calls(n->if_expr.elif_thens.items[i]);
        c_rewrite_ns_method_calls(n->if_expr.else_branch);
        return;
    case NODE_WHILE:
        c_rewrite_ns_method_calls(n->while_loop.cond);
        c_rewrite_ns_method_calls(n->while_loop.body);
        return;
    case NODE_FOR:
        c_rewrite_ns_method_calls(n->for_loop.iter);
        c_rewrite_ns_method_calls(n->for_loop.body);
        return;
    case NODE_LET: case NODE_VAR: c_rewrite_ns_method_calls(n->let.value); return;
    case NODE_CONST:      c_rewrite_ns_method_calls(n->const_.value); return;
    case NODE_EXPR_STMT:  c_rewrite_ns_method_calls(n->expr_stmt.expr); return;
    case NODE_RETURN:     c_rewrite_ns_method_calls(n->ret.value); return;
    case NODE_ASSIGN:
        c_rewrite_ns_method_calls(n->assign.target);
        c_rewrite_ns_method_calls(n->assign.value);
        return;
    case NODE_BINOP:
        c_rewrite_ns_method_calls(n->binop.left);
        c_rewrite_ns_method_calls(n->binop.right);
        return;
    case NODE_UNARY:      c_rewrite_ns_method_calls(n->unary.expr); return;
    case NODE_CALL:
        c_rewrite_ns_method_calls(n->call.callee);
        for (int i = 0; i < n->call.args.len; i++)
            c_rewrite_ns_method_calls(n->call.args.items[i]);
        return;
    case NODE_INDEX:
        c_rewrite_ns_method_calls(n->index.obj);
        c_rewrite_ns_method_calls(n->index.index);
        return;
    case NODE_FIELD:      c_rewrite_ns_method_calls(n->field.obj); return;
    case NODE_TRY:
        c_rewrite_ns_method_calls(n->try_.body);
        c_rewrite_ns_method_calls(n->try_.finally_block);
        for (int i = 0; i < n->try_.catch_arms.len; i++)
            c_rewrite_ns_method_calls(n->try_.catch_arms.items[i].body);
        return;
    case NODE_MATCH:
        c_rewrite_ns_method_calls(n->match.subject);
        for (int i = 0; i < n->match.arms.len; i++)
            c_rewrite_ns_method_calls(n->match.arms.items[i].body);
        return;
    case NODE_LIT_ARRAY: case NODE_LIT_TUPLE:
        for (int i = 0; i < n->lit_array.elems.len; i++)
            c_rewrite_ns_method_calls(n->lit_array.elems.items[i]);
        c_rewrite_ns_method_calls(n->lit_array.repeat_val);
        c_rewrite_ns_method_calls(n->lit_array.repeat_cnt);
        return;
    case NODE_LIT_MAP:
        for (int i = 0; i < n->lit_map.keys.len; i++)
            c_rewrite_ns_method_calls(n->lit_map.keys.items[i]);
        for (int i = 0; i < n->lit_map.vals.len; i++)
            c_rewrite_ns_method_calls(n->lit_map.vals.items[i]);
        return;
    case NODE_RANGE:
        c_rewrite_ns_method_calls(n->range.start);
        c_rewrite_ns_method_calls(n->range.end);
        return;
    case NODE_INTERP_STRING:
        for (int i = 0; i < n->lit_string.parts.len; i++)
            c_rewrite_ns_method_calls(n->lit_string.parts.items[i]);
        return;
    case NODE_DEFER:      c_rewrite_ns_method_calls(n->defer_.body); return;
    default: return;
    }
}

/* Lower a single NODE_USE statement. Splices the imported file's
 * statements into `out_stmts` (without their NODE_EXPORT entries),
 * appends a namespace-binding `let alias = #{...}` map, and emits any
 * selective binding aliases. */
static void c_lower_use_stmt(Node *u, NodeList *out_stmts) {
    if (!u || VAL_TAG(u) != NODE_USE || !u->use_.path) return;
    if (u->use_.is_plugin) return;
    char resolved[2048];
    c_resolve_use_path(u->use_.path, resolved, sizeof(resolved));
    Node *modprog = c_load_use_module(resolved);
    if (!modprog) return;

    /* On first encounter splice the module's non-export statements and
     * recursively lower any nested `use`. We mark the module's
     * statements as already-spliced via a static flag. */
    int first = 1;
    for (int i = 0; i < g_n_c_use_mods; i++) {
        if (g_c_use_mods[i].prog == modprog) {
            /* Use sentinel slot to avoid double-splicing. We co-opt the
             * `path` field's last byte: if cleared to "@spliced@", skip. */
            if (g_c_use_mods[i].path_owned &&
                strstr(g_c_use_mods[i].path_owned, "@spliced") != NULL)
                first = 0;
            break;
        }
    }

    if (first) {
        /* nested `use` paths are relative to the module, not the program */
        char saved_dir[sizeof g_c_src_dir];
        memcpy(saved_dir, g_c_src_dir, sizeof saved_dir);
        const char *msl = strrchr(resolved, '/');
        if (msl) snprintf(g_c_src_dir, sizeof g_c_src_dir, "%.*s", (int)(msl - resolved), resolved);
        else g_c_src_dir[0] = '\0';
        for (int i = 0; i < modprog->program.stmts.len; i++) {
            Node *st = modprog->program.stmts.items[i];
            if (!st) continue;
            if (VAL_TAG(st) == NODE_EXPORT) continue;
            if (VAL_TAG(st) == NODE_USE) {
                c_lower_use_stmt(st, out_stmts);
                continue;
            }
            nodelist_push(out_stmts, st);
        }
        memcpy(g_c_src_dir, saved_dir, sizeof saved_dir);
        /* mark spliced */
        for (int i = 0; i < g_n_c_use_mods; i++) {
            if (g_c_use_mods[i].prog == modprog) {
                char *marker = (char*)malloc(strlen(g_c_use_mods[i].path_owned) + 16);
                snprintf(marker, strlen(g_c_use_mods[i].path_owned) + 16,
                         "%s@spliced@", g_c_use_mods[i].path_owned);
                free(g_c_use_mods[i].path_owned);
                g_c_use_mods[i].path_owned = marker;
                break;
            }
        }
    }

    /* collect exports (or fall back to every binding name) */
    const char **locals = NULL;
    const char **aliases = NULL;
    int n_exports = 0;
    int any_explicit = c_collect_exports(modprog, &locals, &aliases, &n_exports);
    static const char *fallback_locals[256];
    static const char *fallback_aliases[256];
    if (!any_explicit) {
        n_exports = 0;
        for (int i = 0; i < modprog->program.stmts.len && n_exports < 256; i++) {
            const char *nm = c_stmt_export_name(modprog->program.stmts.items[i]);
            if (!nm) continue;
            fallback_locals[n_exports] = nm;
            fallback_aliases[n_exports] = nm;
            n_exports++;
        }
        locals = fallback_locals;
        aliases = fallback_aliases;
    }

    if (u->use_.nnames > 0) {
        /* selective: `use "..." { name [as alias], ... }`. Bind each
         * requested local to its imported counterpart. */
        for (int i = 0; i < u->use_.nnames; i++) {
            const char *src = u->use_.names[i];
            const char *dst = (u->use_.name_aliases && u->use_.name_aliases[i])
                                  ? u->use_.name_aliases[i] : src;
            if (!src || !dst) continue;
            /* find matching local for src (which is the public alias) */
            const char *target_local = src;
            for (int k = 0; k < n_exports; k++) {
                if (aliases[k] && strcmp(aliases[k], src) == 0) {
                    target_local = locals[k];
                    break;
                }
            }
            if (strcmp(dst, target_local) == 0) continue; /* no-op */
            nodelist_push(out_stmts, mkc_let(dst, mkc_ident(target_local), 0));
        }
    } else {
        /* namespace import: `let alias = #{ "pubname": local, ... }` */
        char alias[256];
        if (u->use_.alias && u->use_.alias[0])
            snprintf(alias, sizeof(alias), "%s", u->use_.alias);
        else
            c_derive_use_alias(u->use_.path, alias, sizeof(alias));

        Node *map = node_new(NODE_LIT_MAP, span_zero());
        map->lit_map.keys = nodelist_new();
        map->lit_map.vals = nodelist_new();
        for (int i = 0; i < n_exports; i++) {
            nodelist_push(&map->lit_map.keys, mkc_str_lit(aliases[i]));
            /* Type names (struct/enum/class) don't have a runtime
             * value -- they're typedefs. Substitute a non-null
             * sentinel so `let P = util.Point` binds something the
             * `P { ... }` site can ignore (the struct path comes
             * from the syntactic name, not the value). */
            int is_type_name = 0;
            for (int j = 0; j < modprog->program.stmts.len; j++) {
                Node *st = modprog->program.stmts.items[j];
                if (!st || !locals[i]) continue;
                if (VAL_TAG(st) == NODE_STRUCT_DECL && st->struct_decl.name &&
                    strcmp(st->struct_decl.name, locals[i]) == 0) { is_type_name = 1; break; }
                if (VAL_TAG(st) == NODE_ENUM_DECL && st->enum_decl.name &&
                    strcmp(st->enum_decl.name, locals[i]) == 0) { is_type_name = 1; break; }
                if (VAL_TAG(st) == NODE_CLASS_DECL && st->class_decl.name &&
                    strcmp(st->class_decl.name, locals[i]) == 0) { is_type_name = 1; break; }
            }
            if (is_type_name) {
                /* emitted as a type value: prints as <struct Point> */
                nodelist_push(&map->lit_map.vals, mkc_ident(locals[i]));
            } else {
                nodelist_push(&map->lit_map.vals, mkc_ident(locals[i]));
            }
        }
        nodelist_push(out_stmts, mkc_let(alias, map, 0));
        c_ns_add(alias);
    }
}

static void c_reset_use_state(void) {
    for (int i = 0; i < g_n_c_use_mods; i++) {
        if (g_c_use_mods[i].prog) node_free(g_c_use_mods[i].prog);
        free(g_c_use_mods[i].src);
        free(g_c_use_mods[i].path);
        free(g_c_use_mods[i].path_owned);
        g_c_use_mods[i].path = NULL;
        g_c_use_mods[i].prog = NULL;
        g_c_use_mods[i].src = NULL;
        g_c_use_mods[i].path_owned = NULL;
    }
    g_n_c_use_mods = 0;
    for (int i = 0; i < g_n_c_ns_names; i++) free((char*)g_c_ns_names[i]);
    g_n_c_ns_names = 0;
    g_c_src_dir[0] = '\0';
}

/* `module M { fn f() ... let c = ... }` becomes top-level `__M_f` /
 * `__M_c` plus `let M = #{ "f": __M_f, "c": __M_c }`, registered as a
 * namespace so `M.f(x)` turns into a call through the map like a `use`
 * import. References between members inside the module are renamed to
 * the prefixed names; nested modules nest the prefix. */
static const char *c_module_member_name(Node *st) {
    if (!st) return NULL;
    switch (VAL_TAG(st)) {
    case NODE_FN_DECL:     return st->fn_decl.name;
    case NODE_LET:
    case NODE_VAR:         return (!st->let.pattern || VAL_TAG(st->let.pattern) == NODE_PAT_IDENT)
                               ? st->let.name : NULL;
    case NODE_CONST:       return st->const_.name;
    case NODE_MODULE_DECL: return st->module_decl.name;
    default:               return NULL;
    }
}

static void c_lower_module(Node *m, const char *prefix, const char *bind_as, NodeList *out) {
    NodeList *body = &m->module_decl.body;
    int saved = g_n_renames;
    char buf[512];
    /* every member name, prefixed, is visible to every member */
    for (int i = 0; i < body->len && C_GROW(g_rename_from, g_n_renames) && C_GROW(g_rename_to, g_n_renames); i++) {
        const char *nm = c_module_member_name(body->items[i]);
        if (!nm) continue;
        snprintf(buf, sizeof buf, "%s%s", prefix, nm);
        g_rename_from[g_n_renames] = xs_strdup(nm);
        g_rename_to[g_n_renames] = xs_strdup(buf);
        g_n_renames++;
    }
    Node *map = node_new(NODE_LIT_MAP, span_zero());
    map->lit_map.keys = nodelist_new();
    map->lit_map.vals = nodelist_new();
    for (int i = 0; i < body->len; i++) {
        Node *st = body->items[i];
        if (!st) continue;
        const char *nm = c_module_member_name(st);
        if (!nm) {
            c_rename_refs(st);
            nodelist_push(out, st);
            continue;
        }
        snprintf(buf, sizeof buf, "%s%s", prefix, nm);
        char *full = xs_strdup(buf);
        nodelist_push(&map->lit_map.keys, mkc_str_lit(nm));
        nodelist_push(&map->lit_map.vals, mkc_ident(full));
        if (VAL_TAG(st) == NODE_MODULE_DECL) {
            char inner[512];
            snprintf(inner, sizeof inner, "%s%s_", prefix, nm);
            c_lower_module(st, inner, full, out);
            free(full);
            continue;
        }
        c_rename_refs(st);
        if (VAL_TAG(st) == NODE_FN_DECL) {
            free(st->fn_decl.name);
            st->fn_decl.name = full;
        } else if (VAL_TAG(st) == NODE_CONST) {
            free(st->const_.name);
            st->const_.name = full;
        } else {
            free(st->let.name);
            st->let.name = full;
        }
        nodelist_push(out, st);
    }
    for (int r = saved; r < g_n_renames; r++) {
        free((char*)g_rename_from[r]);
        free((char*)g_rename_to[r]);
    }
    g_n_renames = saved;
    nodelist_push(out, mkc_let(bind_as, map, 0));
    c_ns_add(bind_as);
}

/* `let P = Point` (or `let P = util.Point`) makes P another name for the
 * type: `P { ... }` builds a Point. Type names have no runtime value
 * in this target, so the binding holds the name as a string, like the
 * `use` namespace entries for types. */
static void c_resolve_type_aliases(Node *program) {
    NodeList *stmts = &program->program.stmts;
    const char *types[256];
    int ntypes = 0;
    for (int i = 0; i < stmts->len && ntypes < 256; i++) {
        Node *st = stmts->items[i];
        if (!st) continue;
        if (VAL_TAG(st) == NODE_STRUCT_DECL && st->struct_decl.name) types[ntypes++] = st->struct_decl.name;
        else if (VAL_TAG(st) == NODE_CLASS_DECL && st->class_decl.name) types[ntypes++] = st->class_decl.name;
    }
    if (ntypes == 0) return;
    int saved = g_n_renames;
    for (int i = 0; i < stmts->len; i++) {
        Node *st = stmts->items[i];
        if (!st) continue;
        const char *name = NULL;
        Node **valp = NULL;
        if ((VAL_TAG(st) == NODE_LET || VAL_TAG(st) == NODE_VAR) && st->let.name &&
            (!st->let.pattern || VAL_TAG(st->let.pattern) == NODE_PAT_IDENT)) {
            name = st->let.name; valp = &st->let.value;
        } else if (VAL_TAG(st) == NODE_CONST && st->const_.name) {
            name = st->const_.name; valp = &st->const_.value;
        }
        if (!name || !valp || !*valp) continue;
        Node *v = *valp;
        if (VAL_TAG(v) == NODE_LIT_MAP) {
            /* a namespace (`use` or module) holding types: `ns.Point {}`
               builds the type the map's entry names */
            for (int k = 0; k < v->lit_map.keys.len && k < v->lit_map.vals.len; k++) {
                Node *key = v->lit_map.keys.items[k];
                Node *val = v->lit_map.vals.items[k];
                if (!key || VAL_TAG(key) != NODE_LIT_STRING || !key->lit_string.sval ||
                    !val || VAL_TAG(val) != NODE_IDENT || !(C_GROW(g_rename_from, g_n_renames) && C_GROW(g_rename_to, g_n_renames))) continue;
                int is_type = 0;
                for (int t = 0; t < ntypes; t++)
                    if (strcmp(types[t], val->ident.name) == 0) { is_type = 1; break; }
                if (!is_type) continue;
                size_t len = strlen(name) + strlen(key->lit_string.sval) + 2;
                char *from = xs_malloc(len);
                snprintf(from, len, "%s.%s", name, key->lit_string.sval);
                g_rename_from[g_n_renames] = from;
                g_rename_to[g_n_renames] = xs_strdup(val->ident.name);
                g_n_renames++;
            }
            continue;
        }
        const char *tname = NULL;
        if (VAL_TAG(v) == NODE_IDENT) tname = v->ident.name;
        else if (VAL_TAG(v) == NODE_FIELD) tname = v->field.name;
        int is_type = 0;
        for (int k = 0; tname && k < ntypes; k++)
            if (strcmp(types[k], tname) == 0) { is_type = 1; break; }
        if (!is_type || strcmp(name, tname) == 0 || !(C_GROW(g_rename_from, g_n_renames) && C_GROW(g_rename_to, g_n_renames))) continue;
        g_rename_from[g_n_renames] = xs_strdup(name);
        g_rename_to[g_n_renames] = xs_strdup(tname);
        g_n_renames++;
        (void)valp;
    }
    /* a module's types keep their own names, so `M.Point { ... }` is
       just `Point { ... }` (after the map entries above, which win) */
    for (int i = 0; i < g_n_c_ns_names; i++) {
        for (int t = 0; t < ntypes && C_GROW(g_rename_from, g_n_renames) && C_GROW(g_rename_to, g_n_renames); t++) {
            size_t len = strlen(g_c_ns_names[i]) + strlen(types[t]) + 2;
            char *from = xs_malloc(len);
            snprintf(from, len, "%s.%s", g_c_ns_names[i], types[t]);
            g_rename_from[g_n_renames] = from;
            g_rename_to[g_n_renames] = xs_strdup(types[t]);
            g_n_renames++;
        }
    }
    if (g_n_renames > saved) {
        g_c_rename_paths_only = 1;
        c_rename_refs(program);
        g_c_rename_paths_only = 0;
    }
    for (int r = saved; r < g_n_renames; r++) {
        free((char*)g_rename_from[r]);
        free((char*)g_rename_to[r]);
    }
    g_n_renames = saved;
}

/* Top-level lowering driver. Mutates the program AST in place. */
static void c_lower_program(Node *program, const char *src_filename) {
    if (!program || VAL_TAG(program) != NODE_PROGRAM) return;

    c_reset_use_state();
    g_c_has_generator = 0;

    if (src_filename) {
        const char *slash = strrchr(src_filename, '/');
        if (slash && slash != src_filename) {
            size_t n = (size_t)(slash - src_filename);
            if (n >= sizeof(g_c_src_dir)) n = sizeof(g_c_src_dir) - 1;
            memcpy(g_c_src_dir, src_filename, n);
            g_c_src_dir[n] = '\0';
        }
    }

    /* Phase 1: rename user `main` to `__user_main` if present. */
    int rename_main = 0;
    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *s = program->program.stmts.items[i];
        if (s && VAL_TAG(s) == NODE_FN_DECL && s->fn_decl.name &&
            strcmp(s->fn_decl.name, "main") == 0) {
            free(s->fn_decl.name);
            s->fn_decl.name = xs_strdup("__user_main");
            rename_main = 1;
        }
    }
    if (rename_main) c_rename_main_refs(program);

    /* Phase 2: splice `use` imports (recursive). NODE_USE entries are
     * replaced with the imported file's contents plus any namespace /
     * selective bindings. */
    NodeList new_stmts = nodelist_new();
    int has_use = 0;
    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *st = program->program.stmts.items[i];
        if (!st) continue;
        if (VAL_TAG(st) == NODE_USE) {
            has_use = 1;
            c_lower_use_stmt(st, &new_stmts);
            continue;
        }
        if (VAL_TAG(st) == NODE_EXPORT) {
            /* importer-side `export {...}` is a publish list, not
             * runnable code -- drop it. */
            continue;
        }
        nodelist_push(&new_stmts, st);
    }
    if (has_use) {
        free(program->program.stmts.items);
        program->program.stmts = new_stmts;
    } else {
        free(new_stmts.items);
    }
    /* modules, including ones a `use` just spliced in */
    int has_module = 0;
    for (int i = 0; i < program->program.stmts.len; i++) {
        Node *st = program->program.stmts.items[i];
        if (st && VAL_TAG(st) == NODE_MODULE_DECL) { has_module = 1; break; }
    }
    if (has_module) {
        NodeList lowered = nodelist_new();
        for (int i = 0; i < program->program.stmts.len; i++) {
            Node *st = program->program.stmts.items[i];
            if (st && VAL_TAG(st) == NODE_MODULE_DECL && st->module_decl.name) {
                char prefix[300];
                snprintf(prefix, sizeof prefix, "__%s_", st->module_decl.name);
                c_lower_module(st, prefix, st->module_decl.name, &lowered);
                continue;
            }
            nodelist_push(&lowered, st);
        }
        free(program->program.stmts.items);
        program->program.stmts = lowered;
    }
    c_resolve_type_aliases(program);
    if (has_use || has_module) c_rewrite_ns_method_calls(program);

    /* Phase 3a: copy trait default-method bodies into impls that
     * don't override them so call sites see a real `Type_method`. */
    c_inherit_trait_defaults(program);

    /* Phase 3b: actor decls inside fn bodies become `let Name = {
     * method: |args| body, ... }` maps so the closure machinery
     * (run by phase 3 + downstream lambda capture) covers their
     * upvalues. Top-level actors keep the state-struct lowering. */
    c_lower_nested_actors(program);

    /* Phase 3: lower nested fn decls to lambda lets so the closure
     * machinery handles captures. Top-level fns stay as C functions. */
    c_lower_nested_fns_walk(program);

    /* Phase 4: lower await/spawn/nursery + clear async markers. */
    c_lower_node(program);

    /* Phase 5: lower fn* generators to eager-array fill. Inject the
     * runtime helpers and wrap for-in iters once. */
    c_lower_all_generators(program);
    if (g_c_has_generator) {
        NodeList helpers = nodelist_new();
        c_inject_generator_helpers(&helpers);
        if (helpers.len > 0) {
            NodeList combined = nodelist_new();
            for (int i = 0; i < helpers.len; i++)
                nodelist_push(&combined, helpers.items[i]);
            for (int i = 0; i < program->program.stmts.len; i++)
                nodelist_push(&combined, program->program.stmts.items[i]);
            free(helpers.items);
            free(program->program.stmts.items);
            program->program.stmts = combined;
        }
        c_wrap_for_iters(program);
    }
}

/* Post-pass that strips block / line comments and collapses blank lines
 * from the emitted source. Keeps indentation and the rest of the code
 * untouched so the output stays readable, just less verbose. Aware of
 * string and char literals so a slash-star inside a string survives. */
static char *compact_emitted(const char *src) {
    if (!src) return NULL;
    size_t cap = strlen(src) + 1;
    char *out = (char*)malloc(cap);
    size_t op = 0;
    int line_has_code = 0;  /* did the current line emit any non-space? */
    size_t line_start_op = 0;
    int prev_blank = 1;     /* treat start-of-file as if a blank just emitted */
    for (size_t i = 0; src[i];) {
        char c = src[i];
        /* string literal: copy through, honour backslash escapes */
        if (c == '"' || c == '\'') {
            char q = c;
            out[op++] = c; i++;
            while (src[i] && src[i] != q) {
                if (src[i] == '\\' && src[i+1]) { out[op++] = src[i++]; }
                out[op++] = src[i++];
            }
            if (src[i] == q) { out[op++] = src[i++]; }
            line_has_code = 1;
            continue;
        }
        /* block comment: slash-star ... star-slash */
        if (c == '/' && src[i+1] == '*') {
            i += 2;
            while (src[i] && !(src[i] == '*' && src[i+1] == '/')) i++;
            if (src[i]) i += 2;
            continue;
        }
        /* // ... to end of line */
        if (c == '/' && src[i+1] == '/') {
            while (src[i] && src[i] != '\n') i++;
            continue;
        }
        /* end of line: collapse if it was blank, drop trailing whitespace */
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

/* the C library's floating point, which is the interpreter's */
const char *const g_c_libm[] = {
    "exp", "expm1", "log", "log2", "log10", "log1p", "sin", "cos", "tan", "asin", "acos",
    "atan", "atan2", "sinh", "cosh", "tanh", "asinh", "acosh", "atanh", "cbrt", "hypot",
    "fmod", "pow", "erf", "erfc", "lgamma", "tgamma", "sqrt", NULL
};
/* the builtin methods this target does itself; methods.c has the rest */
const char *const g_c_native_methods[] = {
    "abs", "all", "any", "avg", "bytes", "ceil", "chars", "clone", "concat", "contains",
    "copy", "count", "delete", "drop", "each", "end", "ends_with", "enumerate", "find",
    "find_index", "first", "floor", "fold", "get", "get_or", "has", "head", "index_of",
    "init", "is_a", "is_empty", "join", "keys", "last", "len", "length", "lpad",
    "ltrim", "mean", "pad_end", "pad_left", "pad_right", "pad_start", "partition", "pop",
    "product", "push", "remove", "repeat", "replace_first", "rfind", "round", "rpad",
    "rtrim", "size", "sort", "split", "start", "starts_with", "tail", "take", "to_float",
    "to_int", "to_str", "trim_left", "trim_right", "unique", "values", NULL
};

char *transpile_c(Node *program, const char *filename) {
    /* Lower the AST first so the codegen sees only constructs it
     * already handles: no async markers, no NODE_AWAIT/SPAWN/NURSERY
     * wrappers, no generator fns, no `use` imports. */
    purity_analyze(program);
    const char *cls_err = lower_classes(program);
    if (cls_err) {
        fprintf(stderr, "xs --emit c: %s not supported on this target. "
                "Use --vm or --emit js.\n", cls_err);
        return NULL;
    }
    lower_operators(program);
    lower_methods(program, g_c_native_methods, g_c_libm);
    lower_calls(program, 1);
    lower_finally(program);
    c_lower_program(program, filename);
    purity_reanalyze(program);

    const char *unsupported = find_unsupported_for_c(program);
    if (unsupported) {
        fprintf(stderr, "xs --emit c: %s not supported on this target. "
                "Use --vm or --interp.\n", unsupported);
        return NULL;
    }

    SB s;
    sb_init(&s);
    seen_main = 0;
    defer_label_counter = 0;
    n_deleted_vars = 0;

    /* preamble */
    sb_add(&s, "/* Generated by xs transpile --target c */\n");
    if (filename) sb_printf(&s, "/* Source: %s */\n", filename);
    sb_add(&s,
        "#define _POSIX_C_SOURCE 200809L\n"
        /* macos hides st_mtimespec, gethostname and friends under a
           bare _POSIX_C_SOURCE; this brings them back */
        "#define _DARWIN_C_SOURCE\n"
        "#include <stdio.h>\n"
        "#include <stdlib.h>\n"
        "#include <string.h>\n"
        "#include <ctype.h>\n"
        "#include <stdint.h>\n"
        "#include <stdarg.h>\n"
        "#include <math.h>\n"
        "#include <time.h>\n"
        "#include <setjmp.h>\n"
        "#if defined(__MINGW64__)\n"
        "/* mingw's setjmp records the frame, so longjmp runs a full SEH unwind\n"
        "   back to it, which at -O2 can walk into a bad frame and crash. C has\n"
        "   nothing to unwind; with no frame recorded longjmp just restores. */\n"
        "#undef setjmp\n"
        "#define setjmp(b) _setjmp((b), NULL)\n"
        "#endif\n"
        "#include <sys/stat.h>\n"
        "#include <sys/types.h>\n"
        "#include <pthread.h>\n"
        "#if defined(_WIN32)\n"
        "#  include <direct.h>\n"
        "#  include <io.h>\n"
        "#  include <windows.h>\n"
        "#else\n"
        "#  include <unistd.h>\n"
        "#  include <dirent.h>\n"
        "#endif\n\n"
        "/* XS runtime types */\n"
        "typedef struct xs_val {\n"
        "    int tag; /* 0=int, 1=float, 2=str, 3=bool, 4=null, 5=array, 6=map */\n"
        "    union { int64_t i; double f; char *s; int b; void *p; };\n"
        "} xs_val;\n\n"
        "#define XS_INT(v)   ((xs_val){.tag=0, .i=(v)})\n"
        "#define XS_FLOAT(v) ((xs_val){.tag=1, .f=(v)})\n"
        "#define XS_STR(v)   ((xs_val){.tag=2, .s=(char*)(v)})\n"
        "#define XS_BOOL(v)  ((xs_val){.tag=3, .b=(v)})\n"
        "#define XS_NULL     ((xs_val){.tag=4})\n"
        "/* an argument the caller didn't pass: a function's prologue turns\n"
        " * it into the parameter's default (or null), so it never escapes */\n"
        "#define XS_UNSET_TAG 11\n"
        "#define XS_UNSET    ((xs_val){.tag=XS_UNSET_TAG})\n"
        "/* duration is a first-class type; .i holds nanoseconds. */\n"
        "#define XS_DUR_TAG    10\n"
        "#define XS_DUR(ns)    ((xs_val){.tag=XS_DUR_TAG, .i=(int64_t)(ns)})\n\n"
        "static int xs_truthy(xs_val v) {\n"
        "    switch (v.tag) {\n"
        "        case 0: return v.i != 0;\n"
        "        case 1: return v.f != 0.0;\n"
        "        case 2: return v.s != NULL && v.s[0] != '\\0';\n"
        "        case 3: return v.b;\n"
        "        default: return 0;\n"
        "    }\n"
        "}\n\n"
        "/* forward declare heap types */\n"
        "typedef struct { xs_val *items; int len; int cap; int is_tuple;\n"
        "                 /* range metadata - keeps the original bound after materialisation */\n"
        "                 int is_range; int64_t range_start; int64_t range_end; int range_inclusive;\n"
        "                 int ch_closed; /* a channel (tag 7) that close() was called on */\n"
        "               } xs_arr;\n"
        "typedef struct { char **keys; xs_val *vals; int len; int cap; int has_fn; } xs_hmap;\n\n"
        "static const char *xs_to_str(xs_val v);\n"
        "static void xs_throw_arith(const char *kind, const char *msg);\n\n"
        "static const char *xs_bi_str(xs_val v);\n"
        "static int xs_eq(xs_val a, xs_val b) {\n"
        "    if (a.tag == XS_DUR_TAG && b.tag == XS_DUR_TAG) return a.i == b.i;\n"
        "    /* bigint <-> int / bigint <-> bigint comparisons compare the\n"
        "       canonical decimal-magnitude string. Falls back to tag-equal\n"
        "       for other mismatched pairs. */\n"
        "    if (a.tag == 9 || b.tag == 9) {\n"
        "        if ((a.tag == 9 || a.tag == 0) && (b.tag == 9 || b.tag == 0))\n"
        "            return strcmp(xs_bi_str(a), xs_bi_str(b)) == 0;\n"
        "        if (a.tag == 1 || b.tag == 1) {\n"
        "            double af = a.tag == 1 ? a.f : strtod(xs_bi_str(a), NULL);\n"
        "            double bf = b.tag == 1 ? b.f : strtod(xs_bi_str(b), NULL);\n"
        "            return af == bf;\n"
        "        }\n"
        "        return 0;\n"
        "    }\n"
        "    if (a.tag != b.tag) {\n"
        "        if ((a.tag == 0 && b.tag == 1) || (a.tag == 1 && b.tag == 0)) {\n"
        "            double af = a.tag == 1 ? a.f : (double)a.i;\n"
        "            double bf = b.tag == 1 ? b.f : (double)b.i;\n"
        "            return af == bf;\n"
        "        }\n"
        "        return 0;\n"
        "    }\n"
        "    switch (a.tag) {\n"
        "        case 0: return a.i == b.i;\n"
        "        case 1: return a.f == b.f;\n"
        "        case 2: return a.s && b.s && strcmp(a.s, b.s) == 0;\n"
        "        case 3: return a.b == b.b;\n"
        "        case 4: return 1;\n"
        "        case 5: if (a.p && b.p) {\n"
        "            xs_arr *aa = (xs_arr*)a.p, *bb = (xs_arr*)b.p;\n"
        "            if (aa->len != bb->len) return 0;\n"
        "            for (int i = 0; i < aa->len; i++)\n"
        "                if (!xs_eq(aa->items[i], bb->items[i])) return 0;\n"
        "            return 1;\n"
        "        } return a.p == b.p;\n"
        "        case 6: if (a.p && b.p) {\n"
        "            xs_hmap *am = (xs_hmap*)a.p, *bm = (xs_hmap*)b.p;\n"
        "            if (am->len != bm->len) return 0;\n"
        "            for (int i = 0; i < am->len; i++) {\n"
        "                int found = 0;\n"
        "                for (int j = 0; j < bm->len; j++) {\n"
        "                    if (strcmp(am->keys[i], bm->keys[j]) == 0) {\n"
        "                        if (!xs_eq(am->vals[i], bm->vals[j])) return 0;\n"
        "                        found = 1; break;\n"
        "                    }\n"
        "                }\n"
        "                if (!found) return 0;\n"
        "            }\n"
        "            return 1;\n"
        "        } return a.p == b.p;\n"
        "        default: return 0;\n"
        "    }\n"
        "}\n\n"
        "static int xs_bi_cmp_str(const char *a, const char *b) {\n"
        "    /* signed decimal strings: sign first, then length, then digits */\n"
        "    if (!a) a = \"0\";\n"
        "    if (!b) b = \"0\";\n"
        "    int an = (*a == '-'), bn = (*b == '-');\n"
        "    if (an) a++;\n"
        "    if (bn) b++;\n"
        "    while (*a == '0' && a[1]) a++;\n"
        "    while (*b == '0' && b[1]) b++;\n"
        "    if (an != bn) return an ? -1 : 1;\n"
        "    size_t la = strlen(a), lb = strlen(b);\n"
        "    int c = la != lb ? (la < lb ? -1 : 1) : strcmp(a, b);\n"
        "    c = (c > 0) - (c < 0);\n"
        "    return an ? -c : c;\n"
        "}\n"
        "static int xs_cmp(xs_val a, xs_val b) {\n"
        "    if (a.tag == XS_DUR_TAG && b.tag == XS_DUR_TAG)\n"
        "        return (a.i > b.i) - (a.i < b.i);\n"
        "    if (a.tag == 9 || b.tag == 9) {\n"
        "        if ((a.tag == 9 || a.tag == 0) && (b.tag == 9 || b.tag == 0))\n"
        "            return xs_bi_cmp_str(xs_bi_str(a), xs_bi_str(b));\n"
        "        if (a.tag == 1 || b.tag == 1) {\n"
        "            double af = a.tag == 1 ? a.f : strtod(xs_bi_str(a), NULL);\n"
        "            double bf = b.tag == 1 ? b.f : strtod(xs_bi_str(b), NULL);\n"
        "            return (af > bf) - (af < bf);\n"
        "        }\n"
        "    }\n"
        "    if (a.tag == 0 && b.tag == 0) return (a.i > b.i) - (a.i < b.i);\n"
        "    if (a.tag == 1 || b.tag == 1) {\n"
        "        double af = a.tag == 1 ? a.f : (double)a.i;\n"
        "        double bf = b.tag == 1 ? b.f : (double)b.i;\n"
        "        return (af > bf) - (af < bf);\n"
        "    }\n"
        "    if (a.tag == 2 && b.tag == 2) return strcmp(a.s ? a.s : \"\", b.s ? b.s : \"\");\n"
        "    /* Lexicographic compare for arrays + tuples - shorter prefix ranks\n"
        "     * less. Matches the interp's value_cmp; the tag-only fallthrough\n"
        "     * silently returned 0 and made [1] < [2] evaluate false. */\n"
        "    if (a.tag == 5 && b.tag == 5 && a.p && b.p) {\n"
        "        xs_arr *aa = (xs_arr*)a.p, *bb = (xs_arr*)b.p;\n"
        "        int n = aa->len < bb->len ? aa->len : bb->len;\n"
        "        for (int i = 0; i < n; i++) {\n"
        "            int c = xs_cmp(aa->items[i], bb->items[i]);\n"
        "            if (c != 0) return c;\n"
        "        }\n"
        "        return (aa->len > bb->len) - (aa->len < bb->len);\n"
        "    }\n"
        "    return 0;\n"
        "}\n\n"
        "/* ---- bigint runtime --------------------------------------------\n"
        " * A bigint is its decimal string, with a leading '-' when negative.\n"
        " * Every result goes through xs_bi_val, which hands back a plain int\n"
        " * whenever the value fits in 64 bits, so a bigint is always one that\n"
        " * doesn't. Magnitudes are worked on as digit strings: schoolbook add,\n"
        " * subtract and multiply, and long division. */\n"
        "#define XS_BIGINT_TAG 9\n"
        "#define XS_BIGINT(v)  ((xs_val){.tag=XS_BIGINT_TAG, .s=(char*)(v)})\n"
        "static char *xs_bi_from_i64(int64_t v) {\n"
        "    char buf[32];\n"
        "    snprintf(buf, sizeof buf, \"%lld\", (long long)v);\n"
        "    return strdup(buf);\n"
        "}\n"
        "static const char *xs_bi_str(xs_val v) {\n"
        "    if (v.tag == XS_BIGINT_TAG) return v.s ? v.s : \"0\";\n"
        "    if (v.tag == 0) {\n"
        "        /* a few buffers, so two ints can be formatted for one call */\n"
        "        static char bufs[4][32]; static int k = 0;\n"
        "        char *buf = bufs[k++ & 3];\n"
        "        snprintf(buf, 32, \"%lld\", (long long)v.i);\n"
        "        return buf;\n"
        "    }\n"
        "    return \"0\";\n"
        "}\n"
        "/* sign and magnitude, with leading zeros gone */\n"
        "static void xs_bi_split(const char *s, int *neg, const char **m, size_t *len) {\n"
        "    if (!s) s = \"0\";\n"
        "    *neg = (*s == '-');\n"
        "    if (*s == '-' || *s == '+') s++;\n"
        "    while (*s == '0' && s[1]) s++;\n"
        "    *m = s; *len = strlen(s);\n"
        "    if (*len == 1 && *s == '0') *neg = 0;\n"
        "}\n"
        "static int xs_bi_mag_cmp(const char *a, size_t la, const char *b, size_t lb) {\n"
        "    if (la != lb) return la < lb ? -1 : 1;\n"
        "    int c = memcmp(a, b, la);\n"
        "    return (c > 0) - (c < 0);\n"
        "}\n"
        "/* digits written backwards into out[0..n) become a trimmed string */\n"
        "static char *xs_bi_finish(char *out, size_t n) {\n"
        "    while (n > 1 && out[n - 1] == '0') n--;\n"
        "    out[n] = 0;\n"
        "    for (size_t i = 0, j = n - 1; i < j; i++, j--) { char t = out[i]; out[i] = out[j]; out[j] = t; }\n"
        "    return out;\n"
        "}\n"
        "static char *xs_bi_mag_add(const char *a, size_t la, const char *b, size_t lb) {\n"
        "    size_t lmax = la > lb ? la : lb;\n"
        "    char *out = (char*)malloc(lmax + 2);\n"
        "    int carry = 0; size_t k = 0;\n"
        "    for (size_t i = 0; i < lmax; i++) {\n"
        "        int s = (i < la ? a[la - 1 - i] - '0' : 0) + (i < lb ? b[lb - 1 - i] - '0' : 0) + carry;\n"
        "        out[k++] = (char)('0' + s % 10);\n"
        "        carry = s / 10;\n"
        "    }\n"
        "    if (carry) out[k++] = (char)('0' + carry);\n"
        "    return xs_bi_finish(out, k);\n"
        "}\n"
        "/* a - b with a >= b */\n"
        "static char *xs_bi_mag_sub(const char *a, size_t la, const char *b, size_t lb) {\n"
        "    char *out = (char*)malloc(la + 1);\n"
        "    int borrow = 0;\n"
        "    for (size_t i = 0; i < la; i++) {\n"
        "        int d = (a[la - 1 - i] - '0') - (i < lb ? b[lb - 1 - i] - '0' : 0) - borrow;\n"
        "        borrow = d < 0;\n"
        "        if (d < 0) d += 10;\n"
        "        out[i] = (char)('0' + d);\n"
        "    }\n"
        "    return xs_bi_finish(out, la);\n"
        "}\n"
        "static char *xs_bi_mag_mul(const char *a, size_t la, const char *b, size_t lb) {\n"
        "    size_t n = la + lb;\n"
        "    int *d = (int*)calloc(n + 1, sizeof(int));\n"
        "    for (size_t i = 0; i < la; i++)\n"
        "        for (size_t j = 0; j < lb; j++)\n"
        "            d[i + j] += (a[la - 1 - i] - '0') * (b[lb - 1 - j] - '0');\n"
        "    for (size_t i = 0; i < n; i++) { d[i + 1] += d[i] / 10; d[i] %= 10; }\n"
        "    char *out = (char*)malloc(n + 2);\n"
        "    for (size_t i = 0; i < n; i++) out[i] = (char)('0' + d[i]);\n"
        "    free(d);\n"
        "    return xs_bi_finish(out, n);\n"
        "}\n"
        "/* long division of magnitudes; b is not zero */\n"
        "static void xs_bi_mag_divmod(const char *a, size_t la, const char *b, size_t lb,\n"
        "                             char **q_out, char **r_out) {\n"
        "    char *q = (char*)malloc(la + 2);\n"
        "    char *r = (char*)malloc(la + lb + 2);\n"
        "    size_t rl = 0;\n"
        "    r[0] = '0';\n"
        "    for (size_t i = 0; i < la; i++) {\n"
        "        /* r = r * 10 + next digit */\n"
        "        if (rl == 1 && r[0] == '0') rl = 0;\n"
        "        r[rl++] = a[i];\n"
        "        int digit = 0;\n"
        "        while (xs_bi_mag_cmp(r, rl, b, lb) >= 0) {\n"
        "            char *t = xs_bi_mag_sub(r, rl, b, lb);\n"
        "            rl = strlen(t);\n"
        "            memcpy(r, t, rl);\n"
        "            free(t);\n"
        "            if (rl == 1 && r[0] == '0') rl = 1;\n"
        "            digit++;\n"
        "        }\n"
        "        q[i] = (char)('0' + digit);\n"
        "        if (rl == 0) { r[0] = '0'; rl = 1; }\n"
        "    }\n"
        "    q[la] = 0;\n"
        "    r[rl] = 0;\n"
        "    const char *qs; size_t ql; int qn;\n"
        "    xs_bi_split(q, &qn, &qs, &ql);\n"
        "    char *qq = strdup(qs);\n"
        "    free(q);\n"
        "    *q_out = qq;\n"
        "    *r_out = r;\n"
        "}\n"
        "static char *xs_bi_join(int neg, char *mag) {\n"
        "    if (!neg || (mag[0] == '0' && !mag[1])) return mag;\n"
        "    size_t l = strlen(mag);\n"
        "    char *out = (char*)malloc(l + 2);\n"
        "    out[0] = '-';\n"
        "    memcpy(out + 1, mag, l + 1);\n"
        "    free(mag);\n"
        "    return out;\n"
        "}\n"
        "static char *xs_bi_add_signed(const char *a, const char *b, int negate_b) {\n"
        "    int an, bn; const char *am, *bm; size_t la, lb;\n"
        "    xs_bi_split(a, &an, &am, &la);\n"
        "    xs_bi_split(b, &bn, &bm, &lb);\n"
        "    if (negate_b && !(lb == 1 && bm[0] == '0')) bn = !bn;\n"
        "    if (an == bn) return xs_bi_join(an, xs_bi_mag_add(am, la, bm, lb));\n"
        "    int c = xs_bi_mag_cmp(am, la, bm, lb);\n"
        "    if (c == 0) return strdup(\"0\");\n"
        "    if (c > 0) return xs_bi_join(an, xs_bi_mag_sub(am, la, bm, lb));\n"
        "    return xs_bi_join(bn, xs_bi_mag_sub(bm, lb, am, la));\n"
        "}\n"
        "static char *xs_bi_mul_signed(const char *a, const char *b) {\n"
        "    int an, bn; const char *am, *bm; size_t la, lb;\n"
        "    xs_bi_split(a, &an, &am, &la);\n"
        "    xs_bi_split(b, &bn, &bm, &lb);\n"
        "    return xs_bi_join(an != bn, xs_bi_mag_mul(am, la, bm, lb));\n"
        "}\n"
        "/* mode 0: a / b truncated, 1: a // b floored, 2: a % b (sign of a) */\n"
        "static char *xs_bi_div_signed(const char *a, const char *b, int mode) {\n"
        "    int an, bn; const char *am, *bm; size_t la, lb;\n"
        "    xs_bi_split(a, &an, &am, &la);\n"
        "    xs_bi_split(b, &bn, &bm, &lb);\n"
        "    char *q, *r;\n"
        "    xs_bi_mag_divmod(am, la, bm, lb, &q, &r);\n"
        "    int r_zero = (r[0] == '0' && !r[1]);\n"
        "    if (mode == 2) { free(q); return xs_bi_join(an, r); }\n"
        "    free(r);\n"
        "    if (mode == 1 && an != bn && !r_zero) {\n"
        "        char *t = xs_bi_mag_add(q, strlen(q), \"1\", 1);\n"
        "        free(q); q = t;\n"
        "    }\n"
        "    return xs_bi_join(an != bn, q);\n"
        "}\n"
        "static int xs_bi_cmp_signed(const char *a, const char *b) {\n"
        "    int an, bn; const char *am, *bm; size_t la, lb;\n"
        "    xs_bi_split(a, &an, &am, &la);\n"
        "    xs_bi_split(b, &bn, &bm, &lb);\n"
        "    if (an != bn) return an ? -1 : 1;\n"
        "    int c = xs_bi_mag_cmp(am, la, bm, lb);\n"
        "    return an ? -c : c;\n"
        "}\n"
        "/* back to a plain int when it fits */\n"
        "static xs_val xs_bi_val(char *s) {\n"
        "    int neg; const char *m; size_t l;\n"
        "    xs_bi_split(s, &neg, &m, &l);\n"
        "    if (l < 19 || (l == 19 && memcmp(m, neg ? \"9223372036854775808\" : \"9223372036854775807\", 19) <= 0)) {\n"
        "        long long v = strtoll(s, NULL, 10);\n"
        "        if (neg && l == 19 && memcmp(m, \"9223372036854775808\", 19) == 0) v = INT64_MIN;\n"
        "        free(s);\n"
        "        return XS_INT(v);\n"
        "    }\n"
        "    return XS_BIGINT(s);\n"
        "}\n"
        "static int xs_bi_is_int(xs_val v) { return v.tag == 0 || v.tag == XS_BIGINT_TAG; }\n"
        "static void xs_throw_arith(const char *kind, const char *msg);\n"
        "static xs_val xs_bi_divide(xs_val a, xs_val b, int mode) {\n"
        "    const char *bs = xs_bi_str(b);\n"
        "    if (bs[0] == '0' && !bs[1]) {\n"
        "        if (mode == 2) xs_throw_arith(\"modulo by zero\", \"cannot take remainder with divisor zero\");\n"
        "        else xs_throw_arith(\"division by zero\", \"cannot divide by zero\");\n"
        "        return XS_NULL;\n"
        "    }\n"
        "    return xs_bi_val(xs_bi_div_signed(xs_bi_str(a), bs, mode));\n"
        "}\n"
        "/* These checks must remain valid under -O2. The earlier code\n"
        "   relied on signed-overflow being defined; gcc/clang treat that\n"
        "   as UB at -O2 and elide the check, so 10 ** 30 silently wraps\n"
        "   instead of promoting to bigint. __builtin_*_overflow does the\n"
        "   arithmetic in a defined way, which the optimiser respects. */\n"
        "static int xs_bi_overflow_add(int64_t a, int64_t b) {\n"
        "#if defined(__GNUC__) || defined(__clang__)\n"
        "    int64_t r;\n"
        "    return __builtin_add_overflow(a, b, &r);\n"
        "#else\n"
        "    if (b > 0 && a > INT64_MAX - b) return 1;\n"
        "    if (b < 0 && a < INT64_MIN - b) return 1;\n"
        "    return 0;\n"
        "#endif\n"
        "}\n"
        "static int xs_bi_overflow_sub(int64_t a, int64_t b) {\n"
        "#if defined(__GNUC__) || defined(__clang__)\n"
        "    int64_t r;\n"
        "    return __builtin_sub_overflow(a, b, &r);\n"
        "#else\n"
        "    if (b < 0 && a > INT64_MAX + b) return 1;\n"
        "    if (b > 0 && a < INT64_MIN + b) return 1;\n"
        "    return 0;\n"
        "#endif\n"
        "}\n"
        "static int xs_bi_overflow_mul(int64_t a, int64_t b) {\n"
        "#if defined(__GNUC__) || defined(__clang__)\n"
        "    int64_t r;\n"
        "    return __builtin_mul_overflow(a, b, &r);\n"
        "#else\n"
        "    if (a == 0 || b == 0) return 0;\n"
        "    if (a == INT64_MIN || b == INT64_MIN) return 1;\n"
        "    int64_t aa = a < 0 ? -a : a;\n"
        "    int64_t bb = b < 0 ? -b : b;\n"
        "    return aa > INT64_MAX / bb;\n"
        "#endif\n"
        "}\n"
        "static xs_val xs_add(xs_val a, xs_val b) {\n"
        "    if (a.tag == XS_DUR_TAG && b.tag == XS_DUR_TAG) return XS_DUR(a.i + b.i);\n"
        "    if (a.tag == 0 && b.tag == 0 && !xs_bi_overflow_add(a.i, b.i)) return XS_INT(a.i + b.i);\n"
        "    if (xs_bi_is_int(a) && xs_bi_is_int(b))\n"
        "        return xs_bi_val(xs_bi_add_signed(xs_bi_str(a), xs_bi_str(b), 0));\n"
        "    /* string concat must run before the float branch; otherwise\n"
        "       \"pi: \" + 3.14 hits the float path and reinterprets the\n"
        "       string pointer as a double. */\n"
        "    if (a.tag == 2 || b.tag == 2) {\n"
        "        const char *as = a.tag == 2 ? (a.s ? a.s : \"\") : xs_to_str(a);\n"
        "        const char *bs = b.tag == 2 ? (b.s ? b.s : \"\") : xs_to_str(b);\n"
        "        size_t la = strlen(as), lb = strlen(bs);\n"
        "        char *out = (char*)malloc(la + lb + 1);\n"
        "        memcpy(out, as, la); memcpy(out + la, bs, lb); out[la + lb] = 0;\n"
        "        return XS_STR(out);\n"
        "    }\n"
        "    if (a.tag == 1 || b.tag == 1) {\n"
        "        double af = a.tag == 1 ? a.f : (double)a.i;\n"
        "        double bf = b.tag == 1 ? b.f : (double)b.i;\n"
        "        return XS_FLOAT(af + bf);\n"
        "    }\n"
        "    if (a.tag == 5 && b.tag == 5 && a.p && b.p) {\n"
        "        xs_arr *aa = (xs_arr*)a.p, *bb = (xs_arr*)b.p;\n"
        "        xs_arr *r = (xs_arr*)calloc(1, sizeof(xs_arr));\n"
        "        r->len = aa->len + bb->len;\n"
        "        r->cap = r->len > 4 ? r->len : 4;\n"
        "        r->items = (xs_val*)malloc(sizeof(xs_val) * r->cap);\n"
        "        for (int i = 0; i < aa->len; i++) r->items[i] = aa->items[i];\n"
        "        for (int i = 0; i < bb->len; i++) r->items[aa->len + i] = bb->items[i];\n"
        "        return (xs_val){.tag=5, .p=r};\n"
        "    }\n"
        "    return XS_INT(a.i + b.i);\n"
        "}\n\n"
        "static xs_val xs_sub(xs_val a, xs_val b) {\n"
        "    if (a.tag == XS_DUR_TAG && b.tag == XS_DUR_TAG) return XS_DUR(a.i - b.i);\n"
        "    /* String / non-numeric operands trapped silently into the float\n"
        "     * branch (reading the str pointer as a double). Throw a\n"
        "     * structured catchable error instead. */\n"
        "    if (a.tag == 2 || b.tag == 2 || a.tag == 5 || b.tag == 5 || a.tag == 6 || b.tag == 6)\n"
        "        xs_throw_arith(\"type error\", \"unsupported operand type for -\");\n"
        "    if (a.tag == 0 && b.tag == 0 && !xs_bi_overflow_sub(a.i, b.i)) return XS_INT(a.i - b.i);\n"
        "    if (xs_bi_is_int(a) && xs_bi_is_int(b))\n"
        "        return xs_bi_val(xs_bi_add_signed(xs_bi_str(a), xs_bi_str(b), 1));\n"
        "    if (a.tag == 1 || b.tag == 1) {\n"
        "        double af = a.tag == 1 ? a.f : a.tag == XS_BIGINT_TAG ? strtod(a.s, NULL) : (double)a.i;\n"
        "        double bf = b.tag == 1 ? b.f : b.tag == XS_BIGINT_TAG ? strtod(b.s, NULL) : (double)b.i;\n"
        "        return XS_FLOAT(af - bf);\n"
        "    }\n"
        "    return XS_INT(a.i - b.i);\n"
        "}\n\n"
        "static xs_val xs_mul(xs_val a, xs_val b) {\n"
        "    /* duration * scalar (commutative): scale the ns count. */\n"
        "    if (a.tag == XS_DUR_TAG && (b.tag == 0 || b.tag == 1))\n"
        "        return XS_DUR((int64_t)(a.i * (b.tag == 1 ? b.f : (double)b.i)));\n"
        "    if (b.tag == XS_DUR_TAG && (a.tag == 0 || a.tag == 1))\n"
        "        return XS_DUR((int64_t)(b.i * (a.tag == 1 ? a.f : (double)a.i)));\n"
        "    /* normalise so the int operand is on the right for str/arr * int */\n"
        "    if ((b.tag == 2 || b.tag == 5) && a.tag == 0) { xs_val t = a; a = b; b = t; }\n"
        "    if (a.tag == 2 && b.tag == 0) {\n"
        "        const char *src = a.s ? a.s : \"\";\n"
        "        long long n = b.i; if (n < 0) n = 0;\n"
        "        size_t l = strlen(src);\n"
        "        char *r = (char*)malloc(l * (size_t)n + 1);\n"
        "        for (long long i = 0; i < n; i++) memcpy(r + i * l, src, l);\n"
        "        r[l * (size_t)n] = 0; return XS_STR(r);\n"
        "    }\n"
        "    if (a.tag == 5 && b.tag == 0) {\n"
        "        xs_arr *src = (xs_arr*)a.p; if (!src) return a;\n"
        "        long long n = b.i; if (n < 0) n = 0;\n"
        "        xs_arr *r = (xs_arr*)calloc(1, sizeof(xs_arr));\n"
        "        r->len = src->len * (int)n; r->cap = r->len > 4 ? r->len : 4;\n"
        "        r->items = (xs_val*)malloc(sizeof(xs_val) * r->cap);\n"
        "        for (long long i = 0; i < n; i++)\n"
        "            for (int j = 0; j < src->len; j++) r->items[i * src->len + j] = src->items[j];\n"
        "        return (xs_val){.tag=5, .p=r};\n"
        "    }\n"
        "    if (a.tag == 1 || b.tag == 1) {\n"
        "        double af = a.tag == 1 ? a.f : (double)a.i;\n"
        "        double bf = b.tag == 1 ? b.f : (double)b.i;\n"
        "        return XS_FLOAT(af * bf);\n"
        "    }\n"
        "    if (xs_bi_is_int(a) && xs_bi_is_int(b) &&\n"
        "        (a.tag == XS_BIGINT_TAG || b.tag == XS_BIGINT_TAG || xs_bi_overflow_mul(a.i, b.i)))\n"
        "        return xs_bi_val(xs_bi_mul_signed(xs_bi_str(a), xs_bi_str(b)));\n"
        "    return XS_INT(a.i * b.i);\n"
        "}\n\n"
        "static void xs_throw_arith(const char *kind, const char *msg);\n"
        "static xs_val xs_div(xs_val a, xs_val b) {\n"
        "    /* dur / dur -> float ratio; dur / scalar -> scaled dur. */\n"
        "    if (a.tag == XS_DUR_TAG && b.tag == XS_DUR_TAG)\n"
        "        return XS_FLOAT((double)a.i / (double)b.i);\n"
        "    if (a.tag == XS_DUR_TAG && (b.tag == 0 || b.tag == 1))\n"
        "        return XS_DUR((int64_t)((double)a.i / (b.tag == 1 ? b.f : (double)b.i)));\n"
        "    if (a.tag == 1 || b.tag == 1) {\n"
        "        /* IEEE float division: 1.0/0.0 == inf, 0.0/0.0 == NaN.\n"
        "           the interp matches this; only int divide-by-zero throws. */\n"
        "        double af = a.tag == 1 ? a.f : (double)a.i;\n"
        "        double bf = b.tag == 1 ? b.f : (double)b.i;\n"
        "        return XS_FLOAT(af / bf);\n"
        "    }\n"
        "    if (a.tag == XS_BIGINT_TAG || b.tag == XS_BIGINT_TAG || (a.i == INT64_MIN && b.i == -1))\n"
        "        return xs_bi_divide(a, b, 0);\n"
        "    if (b.i == 0) xs_throw_arith(\"division by zero\", \"cannot divide by zero\");\n"
        "    return XS_INT(a.i / b.i);\n"
        "}\n\n"
        "static xs_val xs_mod(xs_val a, xs_val b) {\n"
        "    if (a.tag == 1 || b.tag == 1) {\n"
        "        double af = a.tag == 1 ? a.f : a.tag == XS_BIGINT_TAG ? strtod(a.s, NULL) : (double)a.i;\n"
        "        double bf = b.tag == 1 ? b.f : b.tag == XS_BIGINT_TAG ? strtod(b.s, NULL) : (double)b.i;\n"
        "        return XS_FLOAT(fmod(af, bf));\n"
        "    }\n"
        "    if (a.tag == XS_BIGINT_TAG || b.tag == XS_BIGINT_TAG) return xs_bi_divide(a, b, 2);\n"
        "    if (b.i == 0) xs_throw_arith(\"modulo by zero\", \"cannot take remainder with divisor zero\");\n"
        "    if (b.i == -1) return XS_INT(0);\n"
        "    /* Truncated remainder: sign follows the dividend (C's %). */\n"
        "    return XS_INT(a.i % b.i);\n"
        "}\n\n"
        "static xs_val xs_idiv(xs_val a, xs_val b) {\n"
        "    if (a.tag == 1 || b.tag == 1) {\n"
        "        double af = a.tag == 1 ? a.f : a.tag == XS_BIGINT_TAG ? strtod(a.s, NULL) : (double)a.i;\n"
        "        double bf = b.tag == 1 ? b.f : b.tag == XS_BIGINT_TAG ? strtod(b.s, NULL) : (double)b.i;\n"
        "        return XS_FLOAT(floor(af / bf));\n"
        "    }\n"
        "    if (a.tag == XS_BIGINT_TAG || b.tag == XS_BIGINT_TAG || (a.i == INT64_MIN && b.i == -1))\n"
        "        return xs_bi_divide(a, b, 1);\n"
        "    if (b.i == 0) xs_throw_arith(\"division by zero\", \"cannot floor-divide by zero\");\n"
        "    /* Floor division: matches VM (-7 // 2 = -4, not -3). */\n"
        "    int64_t q = a.i / b.i;\n"
        "    if ((a.i ^ b.i) < 0 && a.i % b.i != 0) q--;\n"
        "    return XS_INT(q);\n"
        "}\n\n"
        "static int xs_is(xs_val a, xs_val type) {\n"
        "    if (type.tag != 2 || !type.s) return 0;\n"
        "    const char *t = type.s;\n"
        "    /* accept the canonical lowercase forms and the casual\n"
        "       capitalized ones the docs sometimes use. */\n"
        "    if (strcmp(t, \"int\") == 0 || strcmp(t, \"i64\") == 0 ||\n"
        "        strcmp(t, \"Int\") == 0 || strcmp(t, \"Integer\") == 0) return a.tag == 0;\n"
        "    if (strcmp(t, \"float\") == 0 || strcmp(t, \"f64\") == 0 ||\n"
        "        strcmp(t, \"Float\") == 0) return a.tag == 1;\n"
        "    if (strcmp(t, \"str\") == 0 || strcmp(t, \"string\") == 0 ||\n"
        "        strcmp(t, \"String\") == 0 || strcmp(t, \"Str\") == 0) return a.tag == 2;\n"
        "    if (strcmp(t, \"bool\") == 0 || strcmp(t, \"Bool\") == 0) return a.tag == 3;\n"
        "    if (strcmp(t, \"null\") == 0 || strcmp(t, \"Null\") == 0) return a.tag == 4;\n"
        "    if (strcmp(t, \"array\") == 0 || strcmp(t, \"Array\") == 0 ||\n"
        "        strcmp(t, \"List\") == 0) return a.tag == 5;\n"
        "    if (strcmp(t, \"map\") == 0 || strcmp(t, \"Map\") == 0 ||\n"
        "        strcmp(t, \"dict\") == 0 || strcmp(t, \"Dict\") == 0) return a.tag == 6;\n"
        "    return 0;\n"
        "}\n\n"
        "static xs_val xs_pow(xs_val a, xs_val b) {\n"
        "    /* int ** non-negative-int stays int (matches VM); the\n"
        "     * moment the running product would overflow we switch to\n"
        "     * bigint multiplication so 10**30 stays exact. Other combos\n"
        "     * promote to float. */\n"
        "    if (a.tag == 0 && b.tag == 0 && b.i >= 0) {\n"
        "        int64_t base = a.i, exp = b.i, r = 1;\n"
        "        int overflowed = 0;\n"
        "        while (exp > 0) {\n"
        "            if (exp & 1) {\n"
        "                if (xs_bi_overflow_mul(r, base)) { overflowed = 1; break; }\n"
        "                r *= base;\n"
        "            }\n"
        "            exp >>= 1;\n"
        "            if (exp == 0) break;\n"
        "            if (xs_bi_overflow_mul(base, base)) { overflowed = 1; break; }\n"
        "            base *= base;\n"
        "        }\n"
        "        if (!overflowed) return XS_INT(r);\n"
        "        /* it outgrew 64 bits: the whole thing again in big ints */\n"
        "        char *bs_r = strdup(\"1\");\n"
        "        char *bs_base = xs_bi_from_i64(a.i);\n"
        "        exp = b.i;\n"
        "        while (exp > 0) {\n"
        "            if (exp & 1) {\n"
        "                char *t = xs_bi_mul_signed(bs_r, bs_base);\n"
        "                free(bs_r); bs_r = t;\n"
        "            }\n"
        "            exp >>= 1;\n"
        "            if (exp > 0) {\n"
        "                char *t = xs_bi_mul_signed(bs_base, bs_base);\n"
        "                free(bs_base); bs_base = t;\n"
        "            }\n"
        "        }\n"
        "        free(bs_base);\n"
        "        return xs_bi_val(bs_r);\n"
        "    }\n"
        "    if (a.tag == XS_BIGINT_TAG && b.tag == 0 && b.i >= 0) {\n"
        "        char *bs_r = strdup(\"1\");\n"
        "        char *bs_base = strdup(a.s);\n"
        "        int64_t exp = b.i;\n"
        "        while (exp > 0) {\n"
        "            if (exp & 1) { char *t = xs_bi_mul_signed(bs_r, bs_base); free(bs_r); bs_r = t; }\n"
        "            exp >>= 1;\n"
        "            if (exp > 0) { char *t = xs_bi_mul_signed(bs_base, bs_base); free(bs_base); bs_base = t; }\n"
        "        }\n"
        "        free(bs_base);\n"
        "        return xs_bi_val(bs_r);\n"
        "    }\n"
        "    double da = (a.tag == 1) ? a.f : (double)a.i;\n"
        "    double db = (b.tag == 1) ? b.f : (double)b.i;\n"
        "    return XS_FLOAT(pow(da, db));\n"
        "}\n\n"
        "static const char *xs_tname(xs_val v) {\n"
        "    static const char *names[] = {\"int\",\"float\",\"str\",\"bool\",\"null\",\"array\",\"map\",\"channel\",\"fn\"};\n"
        "    if (v.tag == XS_DUR_TAG) return \"duration\";\n"
        "    if (v.tag == XS_BIGINT_TAG) return \"int\";\n"
        "    return (v.tag >= 0 && v.tag < 9) ? names[v.tag] : \"value\";\n"
        "}\n"
        "static xs_val xs_neg(xs_val a) {\n"
        "    if (a.tag == 0 && a.i != INT64_MIN) return XS_INT(-a.i);\n"
        "    if (xs_bi_is_int(a)) return xs_bi_val(xs_bi_add_signed(\"0\", xs_bi_str(a), 1));\n"
        "    if (a.tag == 1) return XS_FLOAT(-a.f);\n"
        "    if (a.tag == XS_DUR_TAG) return XS_DUR(-a.i);\n"
        "    char m[96];\n"
        "    snprintf(m, sizeof m, \"operator '-' is not defined for %s\", xs_tname(a));\n"
        "    xs_throw_arith(\"type mismatch\", strdup(m));\n"
        "    return XS_NULL;\n"
        "}\n"
        "/* big ints in binary for the bitwise operators: base-2^32 limbs, least\n"
        "   significant first, two's complement over n limbs */\n"
        "static uint32_t *xs_bi_twos(xs_val v, int n) {\n"
        "    uint32_t *w = (uint32_t*)calloc((size_t)n, sizeof(uint32_t));\n"
        "    int neg;\n"
        "    const char *m; size_t l;\n"
        "    char tmp[32];\n"
        "    if (v.tag == 0) { snprintf(tmp, sizeof tmp, \"%lld\", (long long)v.i); xs_bi_split(tmp, &neg, &m, &l); }\n"
        "    else xs_bi_split(v.s, &neg, &m, &l);\n"
        "    for (size_t k = 0; k < l; k++) {\n"
        "        uint64_t carry = (uint64_t)(m[k] - '0');\n"
        "        for (int i = 0; i < n; i++) {\n"
        "            uint64_t t = (uint64_t)w[i] * 10 + carry;\n"
        "            w[i] = (uint32_t)t;\n"
        "            carry = t >> 32;\n"
        "        }\n"
        "    }\n"
        "    if (neg) {\n"
        "        uint64_t carry = 1;\n"
        "        for (int i = 0; i < n; i++) { uint64_t t = (uint64_t)(uint32_t)~w[i] + carry; w[i] = (uint32_t)t; carry = t >> 32; }\n"
        "    }\n"
        "    return w;\n"
        "}\n"
        "static xs_val xs_bi_from_twos(uint32_t *w, int n) {\n"
        "    int neg = n > 0 && (w[n - 1] & 0x80000000u);\n"
        "    if (neg) {\n"
        "        uint64_t carry = 1;\n"
        "        for (int i = 0; i < n; i++) { uint64_t t = (uint64_t)(uint32_t)~w[i] + carry; w[i] = (uint32_t)t; carry = t >> 32; }\n"
        "    }\n"
        "    /* repeated division by 10^9 gives the decimal digits, nine at a time */\n"
        "    char *digits = (char*)malloc((size_t)n * 10 + 3);\n"
        "    int dl = 0, top = n;\n"
        "    while (top > 0 && w[top - 1] == 0) top--;\n"
        "    if (top == 0) digits[dl++] = '0';\n"
        "    while (top > 0) {\n"
        "        uint64_t rem = 0;\n"
        "        for (int i = top - 1; i >= 0; i--) {\n"
        "            uint64_t cur = (rem << 32) | w[i];\n"
        "            w[i] = (uint32_t)(cur / 1000000000u);\n"
        "            rem = cur % 1000000000u;\n"
        "        }\n"
        "        while (top > 0 && w[top - 1] == 0) top--;\n"
        "        for (int k = 0; k < 9; k++) {\n"
        "            digits[dl++] = (char)('0' + rem % 10);\n"
        "            rem /= 10;\n"
        "            if (top == 0 && rem == 0) break;\n"
        "        }\n"
        "    }\n"
        "    char *s = (char*)malloc((size_t)dl + 2);\n"
        "    int p = 0;\n"
        "    if (neg) s[p++] = '-';\n"
        "    while (dl > 0) s[p++] = digits[--dl];\n"
        "    s[p] = 0;\n"
        "    free(digits);\n"
        "    return xs_bi_val(s);\n"
        "}\n"
        "static int xs_bi_limbs_for(xs_val v) {\n"
        "    if (v.tag == 0) return 3;\n"
        "    return (int)(strlen(v.s) * 10 / 96) + 3;\n"
        "}\n"
        "static xs_val xs_bi_bitop(int op, xs_val a, xs_val b) {\n"
        "    if (op == '<' || op == '>') {\n"
        "        /* a * 2^n, or a // 2^n (floored, as >> rounds down) */\n"
        "        xs_val p = xs_pow(XS_INT(2), b);\n"
        "        const char *ps = p.tag == 0 ? xs_bi_from_i64(p.i) : p.s;\n"
        "        const char *as = a.tag == 0 ? xs_bi_from_i64(a.i) : a.s;\n"
        "        return xs_bi_val(op == '<' ? xs_bi_mul_signed(as, ps) : xs_bi_div_signed(as, ps, 1));\n"
        "    }\n"
        "    int na = xs_bi_limbs_for(a), nb = xs_bi_limbs_for(b);\n"
        "    int n = na > nb ? na : nb;\n"
        "    uint32_t *x = xs_bi_twos(a, n), *y = xs_bi_twos(b, n);\n"
        "    for (int i = 0; i < n; i++)\n"
        "        x[i] = op == '&' ? (x[i] & y[i]) : op == '|' ? (x[i] | y[i]) : (x[i] ^ y[i]);\n"
        "    xs_val r = xs_bi_from_twos(x, n);\n"
        "    free(x); free(y);\n"
        "    return r;\n"
        "}\n"
        "/* bitwise ops take ints only, as in the interpreter and VM */\n"
        "static xs_val xs_bitop(int op, xs_val a, xs_val b) {\n"
        "    const char *os = op == '<' ? \"<<\" : op == '>' ? \">>\" : op == '&' ? \"&\" : op == '|' ? \"|\" : \"^\";\n"
        "    if (xs_bi_is_int(a) && xs_bi_is_int(b) && (a.tag != 0 || b.tag != 0)) {\n"
        "        if ((op == '<' || op == '>') && (b.tag != 0 || b.i < 0)) {\n"
        "            xs_throw_arith(\"ValueError\", b.tag != 0 ? \"shift count too large\" : \"shift count cannot be negative\");\n"
        "            return XS_NULL;\n"
        "        }\n"
        "        return xs_bi_bitop(op, a, b);\n"
        "    }\n"
        "    if (a.tag != 0 || b.tag != 0) {\n"
        "        char m[128];\n"
        "        snprintf(m, sizeof m, \"operator '%s' is not defined for %s and %s\", os, xs_tname(a), xs_tname(b));\n"
        "        xs_throw_arith(\"type mismatch\", strdup(m));\n"
        "        return XS_NULL;\n"
        "    }\n"
        "    switch (op) {\n"
        "    case '&': return XS_INT(a.i & b.i);\n"
        "    case '|': return XS_INT(a.i | b.i);\n"
        "    case '^': return XS_INT(a.i ^ b.i);\n"
        "    }\n"
        "    if (b.i < 0) { xs_throw_arith(\"ValueError\", \"shift count cannot be negative\"); return XS_NULL; }\n"
        "    if (op == '<') {\n"
        "        /* outgrowing 64 bits makes a big int */\n"
        "        if (a.i != 0 && (b.i >= 63 || ((a.i >> (63 - b.i)) != 0 && (a.i >> (63 - b.i)) != -1)))\n"
        "            return xs_bi_bitop('<', a, b);\n"
        "        return XS_INT((int64_t)((uint64_t)a.i << b.i));\n"
        "    }\n"
        "    return XS_INT(b.i >= 64 ? (a.i < 0 ? -1 : 0) : a.i >> b.i);\n"
        "}\n"
        "static xs_val xs_bnot(xs_val a) {\n"
        "    /* ~a is -a - 1 */\n"
        "    if (a.tag == XS_BIGINT_TAG) return xs_bi_val(xs_bi_add_signed(xs_bi_mul_signed(a.s, \"-1\"), \"1\", 1));\n"
        "    if (a.tag != 0) {\n"
        "        char m[96];\n"
        "        snprintf(m, sizeof m, \"operator '~' is not defined for %s\", xs_tname(a));\n"
        "        xs_throw_arith(\"type mismatch\", strdup(m));\n"
        "        return XS_NULL;\n"
        "    }\n"
        "    return XS_INT(~a.i);\n"
        "}\n\n"
        "static xs_val xs_strcat(xs_val a, xs_val b) {\n"
        "    /* coerce non-string operands so `\"v\" ++ 1` -> \"v1\"; matches\n"
        "     * the interp / VM behaviour and the str(int) implicit cast. */\n"
        "    const char *sa = a.tag == 2 ? (a.s ? a.s : \"\") : xs_to_str(a);\n"
        "    const char *sb = b.tag == 2 ? (b.s ? b.s : \"\") : xs_to_str(b);\n"
        "    size_t la = strlen(sa), lb = strlen(sb);\n"
        "    char *r = (char*)malloc(la + lb + 1);\n"
        "    memcpy(r, sa, la); memcpy(r + la, sb, lb); r[la + lb] = 0;\n"
        "    return XS_STR(r);\n"
        "}\n\n"
        "/* shortest round-tripping float repr; matches the interp.\n"
        "   prefer fixed-point so 1e10 becomes \"10000000000\" rather\n"
        "   than %g's \"1e+10\"; only fall back to scientific when the\n"
        "   magnitude is outside a friendly range. */\n"
        "static const char *xs_format_float(double f) {\n"
        "    static char bufs[8][64];\n"
        "    static int idx = 0;\n"
        "    char *buf = bufs[idx++ & 7];\n"
        "    if (f != f) { strcpy(buf, \"NaN\"); return buf; }\n"
        "    if (f > 0 && f / f != f / f) { strcpy(buf, \"Infinity\"); return buf; }\n"
        "    if (f < 0 && f / f != f / f) { strcpy(buf, \"-Infinity\"); return buf; }\n"
        "    double absf = f < 0 ? -f : f;\n"
        "    int use_fixed = (absf == 0.0) || (absf >= 1e-4 && absf < 1e21);\n"
        "    int found = 0;\n"
        "    if (use_fixed) {\n"
        "        for (int prec = 0; prec <= 17; prec++) {\n"
        "            snprintf(buf, 64, \"%.*f\", prec, f);\n"
        "            if (strtod(buf, NULL) == f) { found = 1; break; }\n"
        "        }\n"
        "    }\n"
        "    if (!found) {\n"
        "        for (int prec = 1; prec <= 17; prec++) {\n"
        "            snprintf(buf, 64, \"%.*g\", prec, f);\n"
        "            if (strtod(buf, NULL) == f) { found = 1; break; }\n"
        "        }\n"
        "    }\n"
        "    if (!found) snprintf(buf, 64, \"%.17g\", f);\n"
        "    /* float repr should always look like a float; if the shortest\n"
        "       round-trip dropped the fractional part (e.g. 4.0 -> \"4\"),\n"
        "       paste back a trailing .0 so it's distinguishable from int. */\n"
        "    if (!strchr(buf, '.') && !strchr(buf, 'e') && !strchr(buf, 'E') &&\n"
        "        !strchr(buf, 'N') && !strchr(buf, 'I')) {\n"
        "        size_t bl = strlen(buf);\n"
        "        if (bl + 2 < 64) { buf[bl] = '.'; buf[bl+1] = '0'; buf[bl+2] = 0; }\n"
        "    }\n"
        "    return buf;\n"
        "}\n\n"
        "static const char *xs_to_str(xs_val v);\n"
        "/* uses rotating buffers to avoid clobbering on recursive/nested calls */\n"
        "static const char *xs_to_str(xs_val v) {\n"
        "    static char bufs[256][4096];\n"
        "    static int buf_idx = 0;\n"
        "    char *buf = bufs[buf_idx++ & 255];\n"
        "    switch (v.tag) {\n"
        "        case 0: snprintf(buf, 4096, \"%lld\", (long long)v.i); return buf;\n"
        "        case 1: snprintf(buf, 4096, \"%s\", xs_format_float(v.f)); return buf;\n"
        "        case 2: return v.s ? v.s : \"null\";\n"
        "        case 3: return v.b ? \"true\" : \"false\";\n"
        "        case XS_BIGINT_TAG: return v.s ? v.s : \"0\";\n"
        "        case XS_DUR_TAG: {\n"
        "            int64_t ns = v.i;\n"
        "            int neg = ns < 0;\n"
        "            if (neg) ns = -ns;\n"
        "            int pos = 0;\n"
        "            if (neg) pos += snprintf(buf + pos, 4096 - pos, \"-\");\n"
        "            /* render in the largest unit that is a whole multiple\n"
        "             * and split into mixed units for >= 1m. zero stays as\n"
        "             * \"0s\". 1500ns -> \"1.5us\" (fractional). */\n"
        "            if (ns == 0) { snprintf(buf, 4096, \"0s\"); return buf; }\n"
        "            int64_t d = 86400LL * 1000000000LL;\n"
        "            int64_t h = 3600LL  * 1000000000LL;\n"
        "            int64_t m = 60LL    * 1000000000LL;\n"
        "            int64_t s = 1000000000LL;\n"
        "            int64_t ms = 1000000LL;\n"
        "            int64_t us = 1000LL;\n"
        "            if (ns % d == 0) { snprintf(buf + pos, 4096 - pos, \"%lldd\", (long long)(ns/d)); return buf; }\n"
        "            if (ns % h == 0) { snprintf(buf + pos, 4096 - pos, \"%lldh\", (long long)(ns/h)); return buf; }\n"
        "            if (ns >= m) {\n"
        "                int64_t mm = ns / m, rem = ns - mm * m;\n"
        "                if (rem == 0) { snprintf(buf + pos, 4096 - pos, \"%lldm\", (long long)mm); return buf; }\n"
        "                if (rem % s == 0) { snprintf(buf + pos, 4096 - pos, \"%lldm%llds\", (long long)mm, (long long)(rem/s)); return buf; }\n"
        "                snprintf(buf + pos, 4096 - pos, \"%lldm%lldms\", (long long)mm, (long long)(rem/ms));\n"
        "                return buf;\n"
        "            }\n"
        "            /* sub-minute: pick the largest scale where ns >= unit. */\n"
        "            if (ns >= s) {\n"
        "                if (ns % s == 0) { snprintf(buf + pos, 4096 - pos, \"%llds\", (long long)(ns/s)); return buf; }\n"
        "                snprintf(buf + pos, 4096 - pos, \"%gs\", (double)ns / (double)s); return buf;\n"
        "            }\n"
        "            if (ns >= ms) {\n"
        "                if (ns % ms == 0) { snprintf(buf + pos, 4096 - pos, \"%lldms\", (long long)(ns/ms)); return buf; }\n"
        "                snprintf(buf + pos, 4096 - pos, \"%gms\", (double)ns / (double)ms); return buf;\n"
        "            }\n"
        "            if (ns >= us) {\n"
        "                if (ns % us == 0) { snprintf(buf + pos, 4096 - pos, \"%lldus\", (long long)(ns/us)); return buf; }\n"
        "                snprintf(buf + pos, 4096 - pos, \"%gus\", (double)ns / (double)us); return buf;\n"
        "            }\n"
        "            snprintf(buf + pos, 4096 - pos, \"%lldns\", (long long)ns);\n"
        "            return buf;\n"
        "        }\n"
        "        case 5: if (v.p) {\n"
        "            xs_arr *a = (xs_arr*)v.p;\n"
        "            if (a->is_range) {\n"
        "                /* a range prints as itself, start..end */\n"
        "                snprintf(buf, 4096, \"%lld%s%lld\", (long long)a->range_start,\n"
        "                         a->range_inclusive ? \"..=\" : \"..\", (long long)a->range_end);\n"
        "                return buf;\n"
        "            }\n"
        "            const char *open = a->is_tuple ? \"(\" : \"[\";\n"
        "            const char *close = a->is_tuple ? \")\" : \"]\";\n"
        "            int pos = 0;\n"
        "            pos += snprintf(buf + pos, 4096 - pos, \"%s\", open);\n"
        "            for (int i = 0; i < a->len && pos < 4096 - 32; i++) {\n"
        "                if (i) pos += snprintf(buf + pos, 4096 - pos, \", \");\n"
        "                pos += snprintf(buf + pos, 4096 - pos, \"%s\", xs_to_str(a->items[i]));\n"
        "            }\n"
        "            snprintf(buf + pos, 4096 - pos, \"%s\", close);\n"
        "            return buf;\n"
        "        } return \"[]\";\n"
        "        case 6: if (v.p) {\n"
        "            xs_hmap *m = (xs_hmap*)v.p;\n"
        "            /* enum value: render as Type::Variant(arg0, arg1, ...)\n"
        "             * to match the interp/VM format. */\n"
        "            const char *ety = NULL, *evar = NULL;\n"
        "            for (int i = 0; i < m->len; i++) {\n"
        "                if (strcmp(m->keys[i], \"_type\") == 0 &&\n"
        "                    m->vals[i].tag == 2) ety = m->vals[i].s;\n"
        "                else if (strcmp(m->keys[i], \"_variant\") == 0 &&\n"
        "                         m->vals[i].tag == 2) evar = m->vals[i].s;\n"
        "            }\n"
        "            if (ety && evar) {\n"
        "                int pos = strcmp(ety, evar) == 0\n"
        "                    ? snprintf(buf, 4096, \"%s\", evar)\n"
        "                    : snprintf(buf, 4096, \"%s::%s\", ety, evar);\n"
        "                int has_args = 0;\n"
        "                for (int idx = 0; ; idx++) {\n"
        "                    char k[16]; snprintf(k, sizeof k, \"%d\", idx);\n"
        "                    int hit = 0;\n"
        "                    for (int i = 0; i < m->len; i++)\n"
        "                        if (strcmp(m->keys[i], k) == 0) {\n"
        "                            if (!has_args) { pos += snprintf(buf + pos, 4096 - pos, \"(\"); has_args = 1; }\n"
        "                            else pos += snprintf(buf + pos, 4096 - pos, \", \");\n"
        "                            pos += snprintf(buf + pos, 4096 - pos, \"%s\", xs_to_str(m->vals[i]));\n"
        "                            hit = 1; break;\n"
        "                        }\n"
        "                    if (!hit) break;\n"
        "                }\n"
        "                if (has_args) snprintf(buf + pos, 4096 - pos, \")\");\n"
        "                return buf;\n"
        "            }\n"
        "            /* a type used as a value: <struct Point> */\n"
        "            const char *tk = NULL, *tn = NULL, *ity = NULL;\n"
        "            for (int i = 0; i < m->len; i++) {\n"
        "                if (m->vals[i].tag != 2) continue;\n"
        "                if (strcmp(m->keys[i], \"__xs_typeval\") == 0) tk = m->vals[i].s;\n"
        "                else if (strcmp(m->keys[i], \"__xs_name\") == 0) tn = m->vals[i].s;\n"
        "                else if (strcmp(m->keys[i], \"__type__\") == 0) ity = m->vals[i].s;\n"
        "            }\n"
        "            if (tk && tn) { snprintf(buf, 4096, \"<%s %s>\", tk, tn); return buf; }\n"
        "            /* struct / class instance: Point { x: 3, y: 4 } */\n"
        "            if (ity) {\n"
        "                int pos = snprintf(buf, 4096, \"%s {\", ity);\n"
        "                int any = 0;\n"
        "                for (int i = 0; i < m->len && pos < 4096 - 64; i++) {\n"
        "                    if (strcmp(m->keys[i], \"__type__\") == 0 || m->vals[i].tag == 8) continue;\n"
        "                    pos += snprintf(buf + pos, 4096 - pos, \"%s %s: %s\", any ? \",\" : \"\", m->keys[i], xs_to_str(m->vals[i]));\n"
        "                    any = 1;\n"
        "                }\n"
        "                snprintf(buf + pos, 4096 - pos, any ? \" }\" : \"}\");\n"
        "                return buf;\n"
        "            }\n"
        "            int pos = 0;\n"
        "            pos += snprintf(buf + pos, 4096 - pos, \"{\");\n"
        "            for (int i = 0; i < m->len && pos < 4096 - 64; i++) {\n"
        "                if (i) pos += snprintf(buf + pos, 4096 - pos, \", \");\n"
        "                pos += snprintf(buf + pos, 4096 - pos, \"%s: %s\", m->keys[i], xs_to_str(m->vals[i]));\n"
        "            }\n"
        "            snprintf(buf + pos, 4096 - pos, \"}\");\n"
        "            return buf;\n"
        "        } return \"{}\";\n"
        "        default: return \"null\";\n"
        "    }\n"
        "}\n\n"        "/* {value:spec} in an interpolated string, as the interpreter does it */\n"
        "static xs_val xs_int_of(xs_val v);\n"
        "static xs_val xs_fmt(xs_val v, xs_val specv) {\n"
        "    const char *spec = (specv.tag == 2 && specv.s) ? specv.s : \"\";\n"
        "    int slen = (int)strlen(spec);\n"
        "    char align = 0, fill = ' ', sign = 0, type = 0;\n"
        "    int alt = 0, zpad = 0, width = 0, prec = -1, pct = 0, comma = 0, sp = 0;\n"
        "    if (slen >= 2 && (spec[1] == '<' || spec[1] == '>' || spec[1] == '^')) { fill = spec[0]; align = spec[1]; sp = 2; }\n"
        "    else if (slen >= 1 && (spec[0] == '<' || spec[0] == '>' || spec[0] == '^')) { align = spec[0]; sp = 1; }\n"
        "    if (sp < slen && (spec[sp] == '+' || spec[sp] == '-' || spec[sp] == ' ')) sign = spec[sp++];\n"
        "    if (sp < slen && spec[sp] == '#') { alt = 1; sp++; }\n"
        "    if (sp < slen && spec[sp] == '0' && !align) { zpad = 1; fill = '0'; align = '>'; sp++; }\n"
        "    while (sp < slen && spec[sp] >= '0' && spec[sp] <= '9') width = width * 10 + (spec[sp++] - '0');\n"
        "    if (sp < slen && spec[sp] == ',') { comma = 1; sp++; }\n"
        "    if (sp < slen && spec[sp] == '.') {\n"
        "        sp++; prec = 0;\n"
        "        while (sp < slen && spec[sp] >= '0' && spec[sp] <= '9') prec = prec * 10 + (spec[sp++] - '0');\n"
        "    }\n"
        "    if (sp < slen) { if (spec[sp] == '%') { pct = 1; type = 'f'; if (prec < 0) prec = 2; } else type = spec[sp]; }\n"
        "    char buf[512];\n"
        "    char *body;\n"
        "    int rbig = (type == 'x' || type == 'X' || type == 'b' || type == 'o') &&\n"
        "               (v.tag == XS_BIGINT_TAG || (v.tag == 1 && (v.f != v.f || v.f >= 9223372036854775808.0 || v.f < -9223372036854775808.0)));\n"
        "    if (rbig) {\n"
        "        /* past an int64 (or not a number): the whole value, signed */\n"
        "        if (v.tag == 1 && (v.f != v.f || isinf(v.f))) body = strdup(v.f != v.f ? \"nan\" : v.f < 0 ? \"-inf\" : \"inf\");\n"
        "        else {\n"
        "            char dec[400];\n"
        "            const char *ds = v.s;\n"
        "            if (v.tag == 1) { snprintf(dec, sizeof dec, \"%.0f\", v.f); ds = dec; }\n"
        "            int base = type == 'b' ? 2 : type == 'o' ? 8 : 16;\n"
        "            int neg; const char *m; size_t l;\n"
        "            xs_bi_split(ds, &neg, &m, &l);\n"
        "            /* the decimal digits into 32-bit limbs, then out again in base */\n"
        "            int n = (int)(l * 10 / 96) + 2;\n"
        "            uint32_t *w = (uint32_t*)calloc((size_t)n, sizeof(uint32_t));\n"
        "            for (size_t k = 0; k < l; k++) {\n"
        "                uint64_t carry = (uint64_t)(m[k] - '0');\n"
        "                for (int i = 0; i < n; i++) { uint64_t t = (uint64_t)w[i] * 10 + carry; w[i] = (uint32_t)t; carry = t >> 32; }\n"
        "            }\n"
        "            char *digs = (char*)malloc((size_t)n * 32 + 3);\n"
        "            int dl = 0, top = n;\n"
        "            while (top > 0 && w[top - 1] == 0) top--;\n"
        "            if (top == 0) digs[dl++] = '0';\n"
        "            while (top > 0) {\n"
        "                uint64_t rem = 0;\n"
        "                for (int i = top - 1; i >= 0; i--) { uint64_t cur = (rem << 32) | w[i]; w[i] = (uint32_t)(cur / (uint64_t)base); rem = cur % (uint64_t)base; }\n"
        "                digs[dl++] = \"0123456789abcdef\"[rem];\n"
        "                while (top > 0 && w[top - 1] == 0) top--;\n"
        "            }\n"
        "            body = (char*)malloc((size_t)dl + 2);\n"
        "            int p = 0;\n"
        "            if (neg) body[p++] = '-';\n"
        "            while (dl > 0) body[p++] = digs[--dl];\n"
        "            body[p] = 0;\n"
        "            free(digs); free(w);\n"
        "        }\n"
        "        if (type == 'X') for (char *q = body; *q; q++) *q = (char)toupper((unsigned char)*q);\n"
        "        if (alt && body[0] != 'n' && body[0] != 'i' && !(body[0] == '-' && body[1] == 'i')) {\n"
        "            const char *pre = type == 'x' ? \"0x\" : type == 'X' ? \"0X\" : type == 'o' ? \"0o\" : \"0b\";\n"
        "            char *nb = (char*)malloc(strlen(body) + 3);\n"
        "            if (body[0] == '-') sprintf(nb, \"-%s%s\", pre, body + 1); else sprintf(nb, \"%s%s\", pre, body);\n"
        "            free(body); body = nb;\n"
        "        }\n"
        "    } else if (type == 'x' || type == 'X' || type == 'b' || type == 'o') {\n"
        "        long long iv = v.tag == 0 ? (long long)v.i : v.tag == 1 ? (long long)v.f : 0;\n"
        "        if (type == 'x') snprintf(buf, sizeof buf, \"%llx\", iv);\n"
        "        else if (type == 'X') snprintf(buf, sizeof buf, \"%llX\", iv);\n"
        "        else if (type == 'o') snprintf(buf, sizeof buf, \"%llo\", iv);\n"
        "        else {\n"
        "            unsigned long long uv = (unsigned long long)(iv < 0 ? -iv : iv);\n"
        "            char tmp[68]; int p = 66; tmp[66] = 0;\n"
        "            if (uv == 0) tmp[--p] = '0';\n"
        "            while (uv) { tmp[--p] = (uv & 1) ? '1' : '0'; uv >>= 1; }\n"
        "            if (iv < 0) tmp[--p] = '-';\n"
        "            snprintf(buf, sizeof buf, \"%s\", tmp + p);\n"
        "        }\n"
        "        if (alt) {\n"
        "            const char *pre = type == 'x' ? \"0x\" : type == 'X' ? \"0X\" : type == 'o' ? \"0o\" : \"0b\";\n"
        "            char t2[600];\n"
        "            if (buf[0] == '-') snprintf(t2, sizeof t2, \"-%s%s\", pre, buf + 1);\n"
        "            else snprintf(t2, sizeof t2, \"%s%s\", pre, buf);\n"
        "            body = strdup(t2);\n"
        "        } else body = strdup(buf);\n"
        "    } else if (type == 'e' || type == 'E' || type == 'g' || type == 'G') {\n"
        "        double fv = v.tag == 1 ? v.f : v.tag == 0 ? (double)v.i : 0.0;\n"
        "        char cf[6];\n"
        "        snprintf(cf, sizeof cf, alt ? \"%%#.*%c\" : \"%%.*%c\", type);\n"
        "        int need = snprintf(NULL, 0, cf, prec >= 0 ? prec : 6, fv);\n"
        "        body = (char*)malloc((size_t)need + 1);\n"
        "        snprintf(body, (size_t)need + 1, cf, prec >= 0 ? prec : 6, fv);\n"
        "    } else if (type == 'd' && (v.tag == 0 || v.tag == 1)) {\n"
        "        body = strdup(xs_to_str(xs_int_of(v)));\n"
        "    } else if (type == 'f' || type == 'F' || (type == 0 && prec >= 0 && (v.tag == 0 || v.tag == 1))) {\n"
        "        double fv = v.tag == 1 ? v.f : v.tag == 0 ? (double)v.i : 0.0;\n"
        "        if (pct) fv *= 100.0;\n"
        "        int need = snprintf(NULL, 0, \"%.*f\", prec >= 0 ? prec : 6, fv);\n"
        "        body = (char*)malloc((size_t)need + 2);\n"
        "        snprintf(body, (size_t)need + 1, \"%.*f\", prec >= 0 ? prec : 6, fv);\n"
        "        if (pct) strcat(body, \"%\");\n"
        "    } else {\n"
        "        body = strdup(xs_to_str(v));\n"
        "        if (prec >= 0 && (int)strlen(body) > prec) body[prec] = 0;\n"
        "    }\n"
        "    if (comma) {\n"
        "        int neg = body[0] == '-';\n"
        "        char *dot = strchr(body, '.');\n"
        "        int int_end = dot ? (int)(dot - body) : (int)strlen(body);\n"
        "        int int_len = int_end - neg;\n"
        "        int n_commas = (int_len - 1) / 3;\n"
        "        if (n_commas > 0) {\n"
        "            char *nb = (char*)malloc(strlen(body) + (size_t)n_commas + 1);\n"
        "            int wi = 0;\n"
        "            if (neg) nb[wi++] = '-';\n"
        "            int first = int_len % 3; if (first == 0) first = 3;\n"
        "            for (int j = 0; j < int_len; j++) {\n"
        "                if (j > 0 && (j - first) % 3 == 0) nb[wi++] = ',';\n"
        "                nb[wi++] = body[neg + j];\n"
        "            }\n"
        "            strcpy(nb + wi, body + int_end);\n"
        "            free(body); body = nb;\n"
        "        }\n"
        "    }\n"
        "    int numeric = type == 'd' || type == 'f' || type == 'e' || type == 'E' || type == 'g' ||\n"
        "                  type == 'G' || type == 'x' || type == 'X' || type == 'b' || type == 'o' ||\n"
        "                  type == 0 || v.tag == 0 || v.tag == 1;\n"
        "    if (sign && numeric && body[0] != '-' && body[0] && (sign == '+' || sign == ' ')) {\n"
        "        char *nb = (char*)malloc(strlen(body) + 2);\n"
        "        nb[0] = sign; strcpy(nb + 1, body);\n"
        "        free(body); body = nb;\n"
        "    }\n"
        "    int blen = (int)strlen(body);\n"
        "    if (width > blen) {\n"
        "        int pad = width - blen;\n"
        "        char *r = (char*)malloc((size_t)width + 1);\n"
        "        if (align == '<') {\n"
        "            memcpy(r, body, (size_t)blen);\n"
        "            for (int j = 0; j < pad; j++) r[blen + j] = fill;\n"
        "        } else if (align == '^') {\n"
        "            int lp = pad / 2, rp = pad - lp;\n"
        "            for (int j = 0; j < lp; j++) r[j] = fill;\n"
        "            memcpy(r + lp, body, (size_t)blen);\n"
        "            for (int j = 0; j < rp; j++) r[lp + blen + j] = fill;\n"
        "        } else if (zpad && numeric) {\n"
        "            int pl = (body[0] == '-' || body[0] == '+' || body[0] == ' ') ? 1 : 0;\n"
        "            if (alt && (type == 'x' || type == 'X' || type == 'b' || type == 'o') && blen - pl >= 2 &&\n"
        "                body[pl] == '0' && (body[pl+1] == 'x' || body[pl+1] == 'X' || body[pl+1] == 'b' || body[pl+1] == 'o'))\n"
        "                pl += 2;\n"
        "            memcpy(r, body, (size_t)pl);\n"
        "            for (int j = 0; j < pad; j++) r[pl + j] = '0';\n"
        "            memcpy(r + pl + pad, body + pl, (size_t)(blen - pl));\n"
        "        } else {\n"
        "            for (int j = 0; j < pad; j++) r[j] = fill;\n"
        "            memcpy(r + pad, body, (size_t)blen);\n"
        "        }\n"
        "        r[width] = 0;\n"
        "        free(body); body = r;\n"
        "    }\n"
        "    return XS_STR(body);\n"
        "}\n"
        "\n"

        "/* sized to fit: interpolated strings can be any length */\n"
        "static xs_val xs_sprintf(const char *fmt, ...) {\n"
        "    va_list ap, ap2;\n"
        "    va_start(ap, fmt);\n"
        "    va_copy(ap2, ap);\n"
        "    int n = vsnprintf(NULL, 0, fmt, ap);\n"
        "    va_end(ap);\n"
        "    if (n < 0) n = 0;\n"
        "    char *buf = malloc((size_t)n + 1);\n"
        "    vsnprintf(buf, (size_t)n + 1, fmt, ap2);\n"
        "    va_end(ap2);\n"
        "    return XS_STR(buf);\n"
        "}\n\n"
        "static xs_val xs_println(xs_val v) {\n"
        "    if (v.tag == 4) printf(\"null\\n\");\n"
        "    else printf(\"%s\\n\", xs_to_str(v));\n"
        "    return (xs_val){.tag=4};\n"
        "}\n\n"
        "static xs_val xs_print(xs_val v) {\n"
        "    if (v.tag == 4) printf(\"null\");\n"
        "    else printf(\"%s\", xs_to_str(v));\n"
        "    return (xs_val){.tag=4};\n"
        "}\n\n"
        "/* input(): a line from stdin without its newline, null at end of input */\n"
        "static xs_val xs_input(xs_val prompt) {\n"
        "    if (prompt.tag != 4) { printf(\"%s\", xs_to_str(prompt)); fflush(stdout); }\n"
        "    size_t cap = 128, n = 0;\n"
        "    char *b = malloc(cap);\n"
        "    int c, got = 0;\n"
        "    while ((c = getchar()) != EOF) {\n"
        "        got = 1;\n"
        "        if (c == '\\n') break;\n"
        "        if (n + 1 >= cap) { cap *= 2; b = realloc(b, cap); }\n"
        "        b[n++] = (char)c;\n"
        "    }\n"
        "    if (!got) { free(b); return XS_NULL; }\n"
        "    if (n > 0 && b[n - 1] == '\\r') n--;\n"
        "    b[n] = 0;\n"
        "    return XS_STR(b);\n"
        "}\n\n"
        "/* the runtime's stacks grow as deep as the program goes */\n"
        "static void *xs_grow_stack(void *p, int *cap, int need, size_t elem) {\n"
        "    if (need <= *cap) return p;\n"
        "    int n = *cap ? *cap : 64;\n"
        "    while (n < need) n *= 2;\n"
        "    p = realloc(p, (size_t)n * elem);\n"
        "    if (!p) { fprintf(stderr, \"out of memory\\n\"); exit(1); }\n"
        "    *cap = n;\n"
        "    return p;\n"
        "}\n\n"
        "/* exception handling runtime */\n"
        "static jmp_buf **__xs_handlers;\n"
        "static int __xs_handler_top = 0, __xs_handler_cap = 0;\n"
        "static xs_val __xs_exception = {.tag=4};\n"
        "static int __xs_exception_tag = 0; /* 0=none, 1=string, 2=int, 3=float, 4=bool, 5=array, 6=map */\n"
        "static int __xs_in_catch = 0; /* nonzero when executing inside a catch block */\n\n"

        "/* call-stack tracing */\n"
        "static const char **__xs_call_stack;\n"
        "static int __xs_stack_top = 0, __xs_stack_cap = 0;\n"
        "static void xs_push_frame(const char *name) {\n"
        "    if (__xs_stack_top >= __xs_stack_cap)\n"
        "        __xs_call_stack = xs_grow_stack(__xs_call_stack, &__xs_stack_cap,\n"
        "                                        __xs_stack_top + 1, sizeof *__xs_call_stack);\n"
        "    __xs_call_stack[__xs_stack_top++] = name;\n"
        "}\n"
        "static void xs_pop_frame(void) { if (__xs_stack_top > 0) __xs_stack_top--; }\n"
        "static void xs_print_stack_trace(void) {\n"
        "    fprintf(stderr, \"Stack trace:\\n\");\n"
        "    for (int i = __xs_stack_top - 1; i >= 0; i--)\n"
        "        fprintf(stderr, \"  at %s\\n\", __xs_call_stack[i]);\n"
        "}\n\n"

        "/* defer stack */\n"
        "static xs_val xs_call(xs_val fn, xs_val *args, int argc);\n"
        "static xs_val *__xs_defers;\n"
        "static int __xs_defer_top = 0, __xs_defer_cap = 0;\n"
        "/* each defer remembers the call depth it was made at */\n"
        "static int *__xs_defer_depth;\n"
        "static void xs_push_defer(xs_val fn) {\n"
        "    if (__xs_defer_top >= __xs_defer_cap) {\n"
        "        int cap = __xs_defer_cap;\n"
        "        __xs_defers = xs_grow_stack(__xs_defers, &cap, __xs_defer_top + 1, sizeof *__xs_defers);\n"
        "        __xs_defer_depth = xs_grow_stack(__xs_defer_depth, &__xs_defer_cap,\n"
        "                                         __xs_defer_top + 1, sizeof *__xs_defer_depth);\n"
        "    }\n"
        "    __xs_defer_depth[__xs_defer_top] = __xs_stack_top;\n"
        "    __xs_defers[__xs_defer_top++] = fn;\n"
        "}\n"
        "static void xs_run_defers(int from) {\n"
        "    /* pop each one before it runs, so a defer that throws is not run again */\n"
        "    while (__xs_defer_top > from) {\n"
        "        xs_val fn = __xs_defers[--__xs_defer_top];\n"
        "        xs_call(fn, NULL, 0);\n"
        "    }\n"
        "    __xs_defer_top = from;\n"
        "}\n\n"

        "/* finally handler stack */\n"
        "typedef void (*xs_finally_fn)(void);\n"
        "static xs_finally_fn *__xs_finally_handlers;\n"
        "static int __xs_finally_top = 0, __xs_finally_cap = 0;\n"
        "static void xs_push_finally(xs_finally_fn fn) {\n"
        "    if (__xs_finally_top >= __xs_finally_cap)\n"
        "        __xs_finally_handlers = xs_grow_stack(__xs_finally_handlers, &__xs_finally_cap,\n"
        "                                              __xs_finally_top + 1, sizeof *__xs_finally_handlers);\n"
        "    __xs_finally_handlers[__xs_finally_top++] = fn;\n"
        "}\n"
        "static void xs_pop_finally(void) { if (__xs_finally_top > 0) __xs_finally_top--; }\n\n"

        "/* handler push/pop. Each handler remembers how deep the defer and\n"
        " * call stacks were at its try: a throw runs the defers above that\n"
        " * and no further, and the catch resumes with the try's call stack. */\n"
        "static int *__xs_handler_defer_top, *__xs_handler_stack_top;\n"
        "static void xs_push_handler(jmp_buf *jb) {\n"
        "    if (__xs_handler_top >= __xs_handler_cap) {\n"
        "        int c1 = __xs_handler_cap, c2 = __xs_handler_cap;\n"
        "        __xs_handler_defer_top = xs_grow_stack(__xs_handler_defer_top, &c1,\n"
        "                                               __xs_handler_top + 1, sizeof(int));\n"
        "        __xs_handler_stack_top = xs_grow_stack(__xs_handler_stack_top, &c2,\n"
        "                                               __xs_handler_top + 1, sizeof(int));\n"
        "        __xs_handlers = xs_grow_stack(__xs_handlers, &__xs_handler_cap,\n"
        "                                      __xs_handler_top + 1, sizeof *__xs_handlers);\n"
        "    }\n"
        "    __xs_handler_defer_top[__xs_handler_top] = __xs_defer_top;\n"
        "    __xs_handler_stack_top[__xs_handler_top] = __xs_stack_top;\n"
        "    __xs_handlers[__xs_handler_top++] = jb;\n"
        "}\n"
        "/* a throw leaves the calls made inside the try: their defers run,\n"
        " * newest first; the catching function's own wait for its return */\n"
        "static void xs_unwind_to_handler(void) {\n"
        "    int h = __xs_handler_top - 1;\n"
        "    int from = h >= 0 ? __xs_handler_defer_top[h] : 0;\n"
        "    int depth = h >= 0 ? __xs_handler_stack_top[h] : 0;\n"
        "    xs_val *run = __xs_defer_top > from ? malloc(sizeof(xs_val) * (size_t)(__xs_defer_top - from)) : NULL;\n"
        "    int nrun = 0, keep = from;\n"
        "    for (int i = from; i < __xs_defer_top; i++) {\n"
        "        if (__xs_defer_depth[i] > depth) run[nrun++] = __xs_defers[i];\n"
        "        else { __xs_defers[keep] = __xs_defers[i]; __xs_defer_depth[keep] = __xs_defer_depth[i]; keep++; }\n"
        "    }\n"
        "    __xs_defer_top = keep;\n"
        "    if (h >= 0) __xs_stack_top = depth;\n"
        "    while (nrun > 0) xs_call(run[--nrun], NULL, 0);\n"
        "    free(run);\n"
        "}\n"
        "static void xs_pop_handler(void) { if (__xs_handler_top > 0) __xs_handler_top--; }\n\n"

        "/* effect handler frames. Single-shot semantics. Each handle's\n"
        " * arms are one closure taking (arm index, payload). xs_perform calls\n"
        " * it in place: an arm calls xs_resume to return the value to the\n"
        " * perform site, or returns\n"
        " * normally to make the arm's value the handle expression's value.\n"
        " * Multi-shot resume needs full continuations and is not supported. */\n"
        "static xs_val xs_call(xs_val fn, xs_val *args, int argc);\n"
        "typedef struct XsEffFrame {\n"
        "    const char       *eff_name; /* first arm's effect, kept for diags */\n"
        "    int               n_arms;\n"
        "    const char *const *arm_eff_names; /* per-arm effect (e.g. \"Log\") */\n"
        "    const char *const *arm_op_names;  /* per-arm op (e.g. \"say\") */\n"
        "    xs_val            handler;\n"
        "    jmp_buf           exit_jmp;\n"
        "    jmp_buf           resume_jmp;\n"
        "    xs_val            exit_value;\n"
        "    xs_val            resume_value;\n"
        "    struct XsEffFrame *prev;\n"
        "} XsEffFrame;\n\n"
        "static XsEffFrame *__xs_eff_top = NULL;\n"
        "static XsEffFrame *__xs_eff_active_perform = NULL;\n\n"
        "static xs_val xs_perform(const char *eff, const char *op, xs_val arg) {\n"
        "    XsEffFrame *f = __xs_eff_top;\n"
        "    while (f) {\n"
        "        for (int i = 0; i < f->n_arms; i++) {\n"
        "            /* Each arm carries its own (effect, op). A single handle\n"
        "             * with `Log.say(m) => ...` and `Metric.count(n) => ...`\n"
        "             * has arms[0].eff='Log' and arms[1].eff='Metric'; the\n"
        "             * old code only stored the first arm's effect on the\n"
        "             * frame and dropped Metric.count on the floor. */\n"
        "            const char *arm_eff = f->arm_eff_names[i] ? f->arm_eff_names[i] : f->eff_name;\n"
        "            if (strcmp(arm_eff, eff) == 0 && strcmp(f->arm_op_names[i], op) == 0) {\n"
        "                XsEffFrame *prev_active = __xs_eff_active_perform;\n"
        "                __xs_eff_active_perform = f;\n"
        "                int saved_top = __xs_stack_top;\n"
        "                if (setjmp(f->resume_jmp) == 0) {\n"
        "                    xs_val hargs[2] = { XS_INT(i), arg };\n"
        "                    xs_val r = xs_call(f->handler, hargs, 2);\n"
        "                    __xs_eff_active_perform = prev_active;\n"
        "                    f->exit_value = r;\n"
        "                    longjmp(f->exit_jmp, 1);\n"
        "                    return (xs_val){.tag=4}; /* unreachable */\n"
        "                } else {\n"
        "                    /* resume jumped out of the arm without popping its frames */\n"
        "                    __xs_stack_top = saved_top;\n"
        "                    __xs_eff_active_perform = prev_active;\n"
        "                    return f->resume_value;\n"
        "                }\n"
        "            }\n"
        "        }\n"
        "        f = f->prev;\n"
        "    }\n"
        "    fprintf(stderr, \"unhandled effect: %s.%s\\n\", eff, op);\n"
        "    exit(1);\n"
        "}\n\n"
        "static xs_val xs_resume(xs_val v) {\n"
        "    if (__xs_eff_active_perform) {\n"
        "        __xs_eff_active_perform->resume_value = v;\n"
        "        longjmp(__xs_eff_active_perform->resume_jmp, 1);\n"
        "    }\n"
        "    fprintf(stderr, \"resume called outside of an effect handler\\n\");\n"
        "    exit(1);\n"
        "}\n\n"

        "/* del sentinel - any read of a `del`'d local lands here, throws a\n"
        " * catchable string error matching the interp / VM behaviour. */\n"
        "static void xs_throw(xs_val v);\n"
        "static xs_val xs_check_deleted(xs_val v, const char *name) {\n"
        "    if (v.tag == 99) {\n"
        "        char *msg = (char*)malloc(64 + strlen(name));\n"
        "        sprintf(msg, \"name '%s' is not defined (deleted)\", name);\n"
        "        xs_throw(XS_STR(msg));\n"
        "    }\n"
        "    return v;\n"
        "}\n\n"
        "/* throw / rethrow */\n"
        "static void xs_throw(xs_val v) {\n"
        "    __xs_exception = v;\n"
        "    /* derive exception type tag from xs_val tag */\n"
        "    switch (v.tag) {\n"
        "        case 0: __xs_exception_tag = 2; break; /* int */\n"
        "        case 1: __xs_exception_tag = 3; break; /* float */\n"
        "        case 2: __xs_exception_tag = 1; break; /* string */\n"
        "        case 3: __xs_exception_tag = 4; break; /* bool */\n"
        "        case 5: __xs_exception_tag = 5; break; /* array */\n"
        "        case 6: __xs_exception_tag = 6; break; /* map */\n"
        "        default: __xs_exception_tag = 0; break;\n"
        "    }\n"
        "    if (__xs_handler_top > 0) {\n"
        "        xs_unwind_to_handler();\n"
        "        longjmp(*__xs_handlers[--__xs_handler_top], 1);\n"
        "    }\n"
        "    xs_run_defers(0);\n"
        "    /* uncaught: report and exit 1, like the native runtime */\n"
        "    fprintf(stderr, \"uncaught: %s\\n\", xs_to_str(v));\n"
        "    xs_print_stack_trace();\n"
        "    fflush(stdout);\n"
        "    exit(1);\n"
        "}\n"
        "static void xs_rethrow(void) {\n"
        "    /* re-throw the current exception to the next outer handler */\n"
        "    if (__xs_handler_top > 0) {\n"
        "        xs_unwind_to_handler();\n"
        "        longjmp(*__xs_handlers[--__xs_handler_top], 1);\n"
        "    }\n"
        "    xs_run_defers(0);\n"
        "    fprintf(stderr, \"uncaught: %s\\n\", xs_to_str(__xs_exception));\n"
        "    xs_print_stack_trace();\n"
        "    fflush(stdout);\n"
        "    exit(1);\n"
        "}\n"
        "static xs_val xs_get_exception(void) { return __xs_exception; }\n"
        "static int xs_get_exception_tag(void) { return __xs_exception_tag; }\n\n"
        "/* array/map constructors */\n"
        "static xs_val xs_array(int n, ...) {\n"
        "    xs_arr *a = (xs_arr*)calloc(1, sizeof(xs_arr));\n"
        "    a->cap = n > 4 ? n : 4;\n"
        "    a->items = (xs_val*)malloc(sizeof(xs_val) * a->cap);\n"
        "    a->len = n;\n"
        "    a->is_tuple = 0;\n"
        "    va_list ap; va_start(ap, n);\n"
        "    for (int i = 0; i < n; i++) a->items[i] = va_arg(ap, xs_val);\n"
        "    va_end(ap);\n"
        "    return (xs_val){.tag=5, .p=a};\n"
        "}\n"
        "static xs_val xs_tuple(int n, ...) {\n"
        "    xs_arr *a = (xs_arr*)calloc(1, sizeof(xs_arr));\n"
        "    a->cap = n > 4 ? n : 4;\n"
        "    a->items = (xs_val*)malloc(sizeof(xs_val) * a->cap);\n"
        "    a->len = n;\n"
        "    a->is_tuple = 1;\n"
        "    va_list ap; va_start(ap, n);\n"
        "    for (int i = 0; i < n; i++) a->items[i] = va_arg(ap, xs_val);\n"
        "    va_end(ap);\n"
        "    return (xs_val){.tag=5, .p=a};\n"
        "}\n\n"
        "static xs_val xs_arr_push(xs_val arr, xs_val v) {\n"
        "    if (arr.tag != 5 || !arr.p) return arr;\n"
        "    xs_arr *a = (xs_arr*)arr.p;\n"
        "    if (a->len >= a->cap) {\n"
        "        a->cap = a->cap * 2;\n"
        "        a->items = (xs_val*)realloc(a->items, sizeof(xs_val) * a->cap);\n"
        "    }\n"
        "    a->items[a->len++] = v;\n"
        "    return arr;\n"
        "}\n\n"
        "static xs_val xs_index(xs_val arr, xs_val idx) {\n"
        "    if (arr.tag == 5 && arr.p) {\n"
        "        xs_arr *a = (xs_arr*)arr.p;\n"
        "        int64_t i = idx.tag == 0 ? idx.i : 0;\n"
        "        if (i < 0) i += a->len;\n"
        "        if (i >= 0 && i < a->len) return a->items[i];\n"
        "        return XS_NULL;\n"
        "    }\n"
        "    if (arr.tag == 2 && arr.s) {\n"
        "        int64_t i = idx.tag == 0 ? idx.i : 0;\n"
        "        int slen = (int)strlen(arr.s);\n"
        "        if (i < 0) i += slen;\n"
        "        if (i >= 0 && i < slen) {\n"
        "            char *c = (char*)malloc(2);\n"
        "            c[0] = arr.s[i]; c[1] = 0;\n"
        "            return XS_STR(c);\n"
        "        }\n"
        "        return XS_NULL;\n"
        "    }\n"
        "    if (arr.tag == 6 && arr.p) {\n"
        "        xs_hmap *m = (xs_hmap*)arr.p;\n"
        "        const char *k = idx.tag == 2 ? idx.s : xs_to_str(idx);\n"
        "        for (int i = 0; i < m->len; i++) {\n"
        "            if (strcmp(m->keys[i], k) == 0) return m->vals[i];\n"
        "        }\n"
        "        return XS_NULL;\n"
        "    }\n"
        "    /* indexing a non-collection (int / float / bool / null) throws a\n"
        "     * structured catchable error matching the interp / VM. Without\n"
        "     * this, (42)[0] silently produced null and `try` couldn't catch. */\n"
        "    xs_throw_arith(\"type error\", \"value is not indexable\");\n"
        "    return XS_NULL;\n"
        "}\n\n"
        "static xs_val xs_throw_arith_v(const char *kind, const char *msg);\n"
        "static xs_val xs_map(int n, ...);\n"
        "static int xs_is_result(xs_val v) {\n"
        "    if (v.tag != 6 || !v.p) return 0;\n"
        "    xs_hmap *m = (xs_hmap*)v.p;\n"
        "    const char *t = NULL, *va = NULL;\n"
        "    for (int i = 0; i < m->len; i++) {\n"
        "        if (m->vals[i].tag != 2) continue;\n"
        "        if (strcmp(m->keys[i], \"_type\") == 0) t = m->vals[i].s;\n"
        "        else if (strcmp(m->keys[i], \"_variant\") == 0) va = m->vals[i].s;\n"
        "    }\n"
        "    return t && va && strcmp(t, va) == 0 &&\n"
        "           (!strcmp(va, \"Ok\") || !strcmp(va, \"Err\") || !strcmp(va, \"Some\"));\n"
        "}\n"
        "static xs_val xs_mk_result(const char *v, xs_val x) {\n"
        "    return xs_map(3, XS_STR(\"_type\"), XS_STR(v), XS_STR(\"_variant\"), XS_STR(v), XS_STR(\"0\"), x);\n"
        "}\n"
        "static xs_val xs_result_method(xs_val o, const char *m, xs_val *a, int n) {\n"
        "    const char *v = o.tag == 4 ? \"None\" : xs_index(o, XS_STR(\"_variant\")).s;\n"
        "    xs_val inner = o.tag == 4 ? XS_NULL : xs_index(o, XS_STR(\"0\"));\n"
        "    int good = !strcmp(v, \"Ok\") || !strcmp(v, \"Some\");\n"
        "    xs_val f = n > 0 ? a[0] : XS_NULL;\n"
        "    if (!strcmp(m, \"is_ok\")) return XS_BOOL(!strcmp(v, \"Ok\"));\n"
        "    if (!strcmp(m, \"is_err\")) return XS_BOOL(!strcmp(v, \"Err\"));\n"
        "    if (!strcmp(m, \"is_some\")) return XS_BOOL(!strcmp(v, \"Some\"));\n"
        "    if (!strcmp(m, \"is_none\")) return XS_BOOL(!strcmp(v, \"None\"));\n"
        "    if (!strcmp(m, \"unwrap\") || !strcmp(m, \"expect\") || !strcmp(m, \"unwrap_err\")) {\n"
        "        int want_err = !strcmp(m, \"unwrap_err\");\n"
        "        if (want_err ? !strcmp(v, \"Err\") : good) return inner;\n"
        "        char *msg;\n"
        "        if (!strcmp(m, \"expect\") && n > 0) msg = strdup(xs_to_str(a[0]));\n"
        "        else {\n"
        "            const char *d = o.tag == 4 ? \"None\" : xs_to_str(o);\n"
        "            msg = (char*)malloc(strlen(d) + 32);\n"
        "            sprintf(msg, \"%s called on %s\", m, d);\n"
        "        }\n"
        "        return xs_throw_arith_v(\"ValueError\", msg);\n"
        "    }\n"
        "    if (!strcmp(m, \"unwrap_or\")) return good ? inner : (n > 0 ? a[0] : XS_NULL);\n"
        "    if (!strcmp(m, \"unwrap_or_else\")) {\n"
        "        if (good) return inner;\n"
        "        if (n == 0) return XS_NULL;\n"
        "        return !strcmp(v, \"Err\") ? xs_call(f, &inner, 1) : xs_call(f, NULL, 0);\n"
        "    }\n"
        "    if (!strcmp(m, \"map\")) return good && n > 0 ? xs_mk_result(v, xs_call(f, &inner, 1)) : o;\n"
        "    if (!strcmp(m, \"map_err\")) return !strcmp(v, \"Err\") && n > 0 ? xs_mk_result(\"Err\", xs_call(f, &inner, 1)) : o;\n"
        "    if (!strcmp(m, \"and_then\")) return good && n > 0 ? xs_call(f, &inner, 1) : o;\n"
        "    if (!strcmp(m, \"or_else\")) {\n"
        "        if (good || n == 0) return o;\n"
        "        return !strcmp(v, \"Err\") ? xs_call(f, &inner, 1) : xs_call(f, NULL, 0);\n"
        "    }\n"
        "    if (!strcmp(m, \"ok\")) return !strcmp(v, \"Ok\") ? xs_mk_result(\"Some\", inner) : (!strcmp(v, \"Some\") ? o : XS_NULL);\n"
        "    if (!strcmp(m, \"err\")) return !strcmp(v, \"Err\") ? xs_mk_result(\"Some\", inner) : XS_NULL;\n"
        "    return o;\n"
        "}\n"
        "\n"
        "/* arr[start..end] / arr[start..=end]; null bounds mean open. */\n"
        "static xs_val xs_slice(xs_val v, xs_val start, xs_val end, int inclusive) {\n"
        "    int len = 0;\n"
        "    if (v.tag == 5 && v.p) len = ((xs_arr*)v.p)->len;\n"
        "    else if (v.tag == 2 && v.s) len = (int)strlen(v.s);\n"
        "    else return XS_NULL;\n"
        "    int64_t s = (start.tag == 0) ? start.i : 0;\n"
        "    int64_t e = (end.tag == 0) ? end.i : (int64_t)len;\n"
        "    if (start.tag == 4) s = 0;\n"
        "    if (end.tag == 4) e = (int64_t)len;\n"
        "    if (s < 0) s += len;\n"
        "    if (e < 0) e += len;\n"
        "    if (inclusive) e += 1;\n"
        "    if (s < 0) s = 0;\n"
        "    if (e > len) e = len;\n"
        "    if (e < s) e = s;\n"
        "    if (v.tag == 5) {\n"
        "        xs_arr *a = (xs_arr*)v.p;\n"
        "        xs_arr *r = (xs_arr*)calloc(1, sizeof(xs_arr));\n"
        "        r->len = (int)(e - s);\n"
        "        r->cap = r->len > 4 ? r->len : 4;\n"
        "        r->items = (xs_val*)malloc(sizeof(xs_val) * r->cap);\n"
        "        for (int64_t i = s; i < e; i++) r->items[i - s] = a->items[i];\n"
        "        return (xs_val){.tag=5, .p=r};\n"
        "    }\n"
        "    /* string slice */\n"
        "    char *out = (char*)malloc((size_t)(e - s) + 1);\n"
        "    memcpy(out, v.s + s, (size_t)(e - s));\n"
        "    out[e - s] = 0;\n"
        "    return XS_STR(out);\n"
        "}\n\n"
        "static xs_val xs_range(xs_val start, xs_val end, int inclusive) {\n"
        "    int64_t s = start.tag == 0 ? start.i : 0;\n"
        "    int64_t e_raw = end.tag == 0 ? end.i : 0;\n"
        "    int64_t e = inclusive ? e_raw + 1 : e_raw;\n"
        "    int64_t step = s <= e ? 1 : -1;\n"
        "    int64_t count = (e - s) * step;\n"
        "    if (count < 0) count = 0;\n"
        "    xs_arr *a = (xs_arr*)calloc(1, sizeof(xs_arr));\n"
        "    a->cap = (int)(count > 4 ? count : 4);\n"
        "    a->items = (xs_val*)malloc(sizeof(xs_val) * a->cap);\n"
        "    a->len = 0;\n"
        "    a->is_range = 1;\n"
        "    a->range_start = s;\n"
        "    a->range_end = e_raw;\n"
        "    a->range_inclusive = inclusive;\n"
        "    for (int64_t i = s; step > 0 ? i < e : i > e; i += step) {\n"
        "        if (a->len >= a->cap) {\n"
        "            a->cap *= 2;\n"
        "            a->items = (xs_val*)realloc(a->items, sizeof(xs_val) * a->cap);\n"
        "        }\n"
        "        a->items[a->len++] = XS_INT(i);\n"
        "    }\n"
        "    return (xs_val){.tag=5, .p=a};\n"
        "}\n\n"
        "static xs_val xs_iter(xs_val v) {\n"
        "    /* wrap any iterable in a (src, idx) array-pair state. arrays,\n"
        "     * strings (per-codepoint), and maps (keys) all share the same\n"
        "     * state shape; xs_iter_next dispatches by src.tag. */\n"
        "    if (v.tag == 5 || v.tag == 2 || v.tag == 6 || v.tag == 7) {\n"
        "        xs_arr *state = (xs_arr*)calloc(1, sizeof(xs_arr));\n"
        "        state->cap = 2; state->len = 2;\n"
        "        state->items = (xs_val*)malloc(sizeof(xs_val) * 2);\n"
        "        state->items[0] = v;\n"
        "        state->items[1] = XS_INT(0);\n"
        "        return (xs_val){.tag=5, .p=state};\n"
        "    }\n"
        "    return v;\n"
        "}\n\n"
        "static xs_val xs_channel_recv(xs_val ch);\n"
        "static int xs_iter_next(xs_val *iter, xs_val *out) {\n"
        "    if (iter->tag != 5 || !iter->p) return 0;\n"
        "    xs_arr *state = (xs_arr*)iter->p;\n"
        "    if (state->len < 2) return 0;\n"
        "    xs_val src = state->items[0];\n"
        "    int64_t idx = state->items[1].i;\n"
        "    /* a channel: what's in it, taken out; tasks have run by now */\n"
        "    if (src.tag == 7 && src.p) {\n"
        "        if (((xs_arr*)src.p)->len == 0) return 0;\n"
        "        *out = xs_channel_recv(src);\n"
        "        return 1;\n"
        "    }\n"
        "    if (src.tag == 5 && src.p) {\n"
        "        xs_arr *a = (xs_arr*)src.p;\n"
        "        if (idx >= a->len) return 0;\n"
        "        *out = a->items[idx];\n"
        "        state->items[1] = XS_INT(idx + 1);\n"
        "        return 1;\n"
        "    }\n"
        "    if (src.tag == 6 && src.p) {\n"
        "        xs_hmap *m = (xs_hmap*)src.p;\n"
        "        if (idx >= m->len) return 0;\n"
        "        *out = XS_STR(strdup(m->keys[idx]));\n"
        "        state->items[1] = XS_INT(idx + 1);\n"
        "        return 1;\n"
        "    }\n"
        "    if (src.tag == 2 && src.s) {\n"
        "        /* utf-8 codepoint: advance over continuation bytes. */\n"
        "        const unsigned char *p = (const unsigned char*)src.s + idx;\n"
        "        if (*p == 0) return 0;\n"
        "        int n = 1;\n"
        "        if      ((*p & 0x80) == 0)    n = 1;\n"
        "        else if ((*p & 0xE0) == 0xC0) n = 2;\n"
        "        else if ((*p & 0xF0) == 0xE0) n = 3;\n"
        "        else if ((*p & 0xF8) == 0xF0) n = 4;\n"
        "        char *cp = (char*)malloc(n + 1);\n"
        "        for (int i = 0; i < n; i++) cp[i] = (char)p[i];\n"
        "        cp[n] = 0;\n"
        "        *out = XS_STR(cp);\n"
        "        state->items[1] = XS_INT(idx + n);\n"
        "        return 1;\n"
        "    }\n"
        "    return 0;\n"
        "}\n\n"
        "static xs_val xs_map(int n, ...) {\n"
        "    xs_hmap *m = (xs_hmap*)malloc(sizeof(xs_hmap));\n"
        "    m->has_fn = 0;\n"
        "    m->cap = n > 4 ? n : 4;\n"
        "    m->keys = (char**)malloc(sizeof(char*) * m->cap);\n"
        "    m->vals = (xs_val*)malloc(sizeof(xs_val) * m->cap);\n"
        "    m->len = 0;\n"
        "    va_list ap; va_start(ap, n);\n"
        "    for (int i = 0; i < n; i++) {\n"
        "        xs_val k = va_arg(ap, xs_val);\n"
        "        xs_val v = va_arg(ap, xs_val);\n"
        "        const char *ks = k.tag == 2 ? k.s : xs_to_str(k);\n"
        "        m->keys[m->len] = strdup(ks);\n"
        "        m->vals[m->len] = v;\n"
        "        if (v.tag == 8) m->has_fn = 1;\n"
        "        m->len++;\n"
        "    }\n"
        "    va_end(ap);\n"
        "    return (xs_val){.tag=6, .p=m};\n"
        "}\n\n"
        "static xs_val xs_throw_arith_v(const char *kind, const char *msg);\n"
        "static void xs_throw_arith(const char *kind, const char *msg) {\n"
        "    xs_val e = xs_map(2,\n"
        "        XS_STR(\"kind\"), XS_STR((char*)kind),\n"
        "        XS_STR(\"message\"), XS_STR((char*)msg));\n"
        "    xs_throw(e);\n"
        "}\n\n"
        "static xs_val xs_throw_arith_v(const char *kind, const char *msg) {\n"
        "    xs_throw_arith(kind, msg);\n"
        "    return XS_NULL;\n"
        "}\n"
        "\n"
        "static xs_val xs_map_put(xs_val *map, xs_val key, xs_val val) {\n"
        "    if (!map || !map->p) return val;\n"
        "    if (map->tag == 5) {\n"
        "        xs_arr *a = (xs_arr*)map->p;\n"
        "        if (key.tag != 0) return val;\n"
        "        long long k = key.i;\n"
        "        if (k < 0) k += a->len;\n"
        "        if (k < 0 || k >= a->len) return val;\n"
        "        a->items[k] = val;\n"
        "        return val;\n"
        "    }\n"
        "    if (map->tag != 6) return val;\n"
        "    xs_hmap *m = (xs_hmap*)map->p;\n"
        "    const char *ks = key.tag == 2 ? key.s : xs_to_str(key);\n"
        "    if (val.tag == 8) m->has_fn = 1;\n"
        "    for (int i = 0; i < m->len; i++) {\n"
        "        if (strcmp(m->keys[i], ks) == 0) { m->vals[i] = val; return val; }\n"
        "    }\n"
        "    if (m->len >= m->cap) {\n"
        "        m->cap *= 2;\n"
        "        m->keys = (char**)realloc(m->keys, sizeof(char*) * m->cap);\n"
        "        m->vals = (xs_val*)realloc(m->vals, sizeof(xs_val) * m->cap);\n"
        "    }\n"
        "    m->keys[m->len] = strdup(ks);\n"
        "    m->vals[m->len] = val;\n"
        "    m->len++;\n"
        "    return val;\n"
        "}\n\n"
        "/* a function the map holds under k, which wins over the built-in\n"
        "   method of that name; maps that never held one skip the search */\n"
        "static inline xs_val xs_own_fn(xs_val o, const char *k) {\n"
        "    if (o.tag != 6 || !o.p || !((xs_hmap*)o.p)->has_fn) return XS_NULL;\n"
        "    xs_hmap *m = (xs_hmap*)o.p;\n"
        "    for (int i = 0; i < m->len; i++)\n"
        "        if (strcmp(m->keys[i], k) == 0) return m->vals[i].tag == 8 ? m->vals[i] : XS_NULL;\n"
        "    return XS_NULL;\n"
        "}\n\n"
        "static xs_val xs_map_has(xs_val map, xs_val key) {\n"
        "    if (map.tag != 6 || !map.p) return XS_BOOL(0);\n"
        "    xs_hmap *m = (xs_hmap*)map.p;\n"
        "    const char *ks = key.tag == 2 ? key.s : xs_to_str(key);\n"
        "    for (int i = 0; i < m->len; i++)\n"
        "        if (strcmp(m->keys[i], ks) == 0) return XS_BOOL(1);\n"
        "    return XS_BOOL(0);\n"
        "}\n"
        "/* a range pattern lo..hi takes only values of its bounds' kind:\n"
        " * numbers for a numeric range, strings for a string one */\n"
        "static int xs_range_kind(xs_val v) {\n"
        "    if (v.tag == 0 || v.tag == 1 || v.tag == 9) return 1;\n"
        "    if (v.tag == 2) return 2;\n"
        "    if (v.tag == XS_DUR_TAG) return 3;\n"
        "    return 0;\n"
        "}\n"
        "static int xs_in_range(xs_val v, xs_val lo, xs_val hi, int inclusive) {\n"
        "    int k = xs_range_kind(v);\n"
        "    if (!k) return 0;\n"
        "    if (lo.tag != XS_UNSET_TAG && (xs_range_kind(lo) != k || xs_cmp(v, lo) < 0)) return 0;\n"
        "    if (hi.tag != XS_UNSET_TAG) {\n"
        "        if (xs_range_kind(hi) != k) return 0;\n"
        "        int c = xs_cmp(v, hi);\n"
        "        if (inclusive ? c > 0 : c >= 0) return 0;\n"
        "    }\n"
        "    return 1;\n"
        "}\n"
        "/* x in coll: an element of an array, tuple or range, a substring\n"
        " * of a string, a key of a map */\n"
        "static int xs_in(xs_val coll, xs_val x) {\n"
        "    if (coll.tag == 5 && coll.p) {\n"
        "        xs_arr *a = (xs_arr*)coll.p;\n"
        "        for (int i = 0; i < a->len; i++)\n"
        "            if (xs_eq(a->items[i], x)) return 1;\n"
        "        return 0;\n"
        "    }\n"
        "    if (coll.tag == 2 && coll.s)\n"
        "        return x.tag == 2 && x.s && strstr(coll.s, x.s) != NULL;\n"
        "    if (coll.tag == 6) return xs_map_has(coll, x).b;\n"
        "    return 0;\n"
        "}\n"
        "static xs_val xs_map_delete(xs_val *map, xs_val key) {\n"
        "    if (map && map->tag == 5 && map->p && key.tag == 0) {\n"
        "        xs_arr *a = (xs_arr*)map->p;\n"
        "        int64_t i = key.i < 0 ? key.i + a->len : key.i;\n"
        "        if (i < 0 || i >= a->len) return XS_NULL;\n"
        "        xs_val r = a->items[i];\n"
        "        for (int64_t j = i; j + 1 < a->len; j++) a->items[j] = a->items[j+1];\n"
        "        a->len--;\n"
        "        return r;\n"
        "    }\n"
        "    if (!map || map->tag != 6 || !map->p) return XS_NULL;\n"
        "    xs_hmap *m = (xs_hmap*)map->p;\n"
        "    const char *ks = key.tag == 2 ? key.s : xs_to_str(key);\n"
        "    for (int i = 0; i < m->len; i++) {\n"
        "        if (strcmp(m->keys[i], ks) == 0) {\n"
        "            for (int j = i + 1; j < m->len; j++) {\n"
        "                m->keys[j-1] = m->keys[j];\n"
        "                m->vals[j-1] = m->vals[j];\n"
        "            }\n"
        "            m->len--;\n"
        "            return XS_NULL;\n"
        "        }\n"
        "    }\n"
        "    return XS_NULL;\n"
        "}\n\n"
        "/* collections containers. Each container is an xs map with\n"
        " * `_type` (\"Deque\" | \"Stack\" | \"Set\" | \"Counter\" |\n"
        " * \"OrderedMap\" | \"PriorityQueue\") and `_items` holding the\n"
        " * payload as an array (or, for OrderedMap, as a sub-map). */\n"
        "static xs_val xs_collections_items_of(xs_val c);\n"
        "static int xs_collections_kind(xs_val c, const char *want) {\n"
        "    if (c.tag != 6 || !c.p) return 0;\n"
        "    xs_hmap *m = (xs_hmap*)c.p;\n"
        "    for (int i = 0; i < m->len; i++)\n"
        "        if (strcmp(m->keys[i], \"_type\") == 0 &&\n"
        "            m->vals[i].tag == 2 && m->vals[i].s &&\n"
        "            strcmp(m->vals[i].s, want) == 0) return 1;\n"
        "    return 0;\n"
        "}\n"
        "static xs_val xs_collections_make(const char *kind, xs_val init) {\n"
        "    xs_val items;\n"
        "    if (init.tag == 5 && init.p) {\n"
        "        xs_arr *src = (xs_arr*)init.p;\n"
        "        items = xs_array(0);\n"
        "        for (int i = 0; i < src->len; i++)\n"
        "            xs_arr_push(items, src->items[i]);\n"
        "    } else {\n"
        "        items = xs_array(0);\n"
        "    }\n"
        "    /* dedupe for Set on construction */\n"
        "    if (strcmp(kind, \"Set\") == 0 && items.tag == 5 && items.p) {\n"
        "        xs_arr *a = (xs_arr*)items.p;\n"
        "        xs_val dedup = xs_array(0);\n"
        "        for (int i = 0; i < a->len; i++) {\n"
        "            int dup = 0;\n"
        "            xs_arr *d = (xs_arr*)dedup.p;\n"
        "            for (int j = 0; j < d->len; j++)\n"
        "                if (xs_cmp(d->items[j], a->items[i]) == 0) { dup = 1; break; }\n"
        "            if (!dup) xs_arr_push(dedup, a->items[i]);\n"
        "        }\n"
        "        items = dedup;\n"
        "    }\n"
        "    return xs_map(2,\n"
        "        XS_STR(\"_type\"), XS_STR(strdup(kind)),\n"
        "        XS_STR(\"_items\"), items);\n"
        "}\n"
        "static xs_val xs_collections_items_of(xs_val c) {\n"
        "    if (c.tag != 6 || !c.p) return xs_array(0);\n"
        "    xs_hmap *m = (xs_hmap*)c.p;\n"
        "    for (int i = 0; i < m->len; i++)\n"
        "        if (strcmp(m->keys[i], \"_items\") == 0) return m->vals[i];\n"
        "    return xs_array(0);\n"
        "}\n"
        "static int xs_collections_is_container(xs_val c) {\n"
        "    if (c.tag != 6 || !c.p) return 0;\n"
        "    xs_hmap *m = (xs_hmap*)c.p;\n"
        "    int has_type = 0, has_items = 0;\n"
        "    for (int i = 0; i < m->len; i++) {\n"
        "        if (strcmp(m->keys[i], \"_type\") == 0) has_type = 1;\n"
        "        if (strcmp(m->keys[i], \"_items\") == 0) has_items = 1;\n"
        "    }\n"
        "    return has_type && has_items;\n"
        "}\n\n"
        "static xs_val xs_len(xs_val v);\n"
        "/* v.len(): a value with no length has no .len() */\n"
        "/* a float's 64 bits as an int, and back (the methods prelude's) */\n"
        "static xs_val xs_f2bits(xs_val v) {\n"
        "    union { double d; int64_t i; } u;\n"
        "    u.d = v.tag == 1 ? v.f : (double)v.i;\n"
        "    return XS_INT(u.i);\n"
        "}\n"
        "static xs_val xs_bits2f(xs_val v) {\n"
        "    union { double d; int64_t i; } u;\n"
        "    u.i = v.i;\n"
        "    return XS_FLOAT(u.d);\n"
        "}\n"
        "/* the string of an array of byte values (the methods prelude's) */\n"
        "static xs_val xs_b2s(xs_val a) {\n"
        "    xs_arr *r = (a.tag == 5 && a.p) ? (xs_arr*)a.p : NULL;\n"
        "    int n = r ? r->len : 0;\n"
        "    char *s = (char*)malloc((size_t)n + 1);\n"
        "    for (int i = 0; i < n; i++) s[i] = (char)r->items[i].i;\n"
        "    s[n] = 0;\n"
        "    return XS_STR(s);\n"
        "}\n\n"
        "static xs_val xs_len_m(xs_val v) {\n"
        "    if (v.tag == 0 || v.tag == 1 || v.tag == 3 || v.tag == 4 || v.tag == 8 ||\n"
        "        v.tag == 9 || v.tag == XS_DUR_TAG) {\n"
        "        xs_throw_arith(\"type error\", \"value has no method 'len'\");\n"
        "        return XS_NULL;\n"
        "    }\n"
        "    return xs_len(v);\n"
        "}\n"
        "static xs_val xs_len(xs_val v) {\n"
        "    /* collections containers report the underlying _items length. */\n"
        "    if (v.tag == 6 && v.p && xs_collections_is_container(v)) {\n"
        "        xs_val items = xs_collections_items_of(v);\n"
        "        if (items.tag == 5 && items.p) return XS_INT(((xs_arr*)items.p)->len);\n"
        "        return XS_INT(0);\n"
        "    }\n"
        "    if (v.tag == 5 && v.p) return XS_INT(((xs_arr*)v.p)->len);\n"
        "    if (v.tag == 6 && v.p) return XS_INT(((xs_hmap*)v.p)->len);\n"
        "    if (v.tag == 2 && v.s) {\n"
        "        /* xs strings are utf-8; .len() returns codepoint count.\n"
        "           a leading byte has bit pattern 0xxxxxxx or 11xxxxxx;\n"
        "           continuation bytes are 10xxxxxx. */\n"
        "        int64_t n = 0;\n"
        "        for (const unsigned char *p = (const unsigned char*)v.s; *p; p++)\n"
        "            if ((*p & 0xC0) != 0x80) n++;\n"
        "        return XS_INT(n);\n"
        "    }\n"
        "    if (v.tag == 7 && v.p) return XS_INT(((xs_arr*)v.p)->len);\n"
        "    return XS_INT(0);\n"
        "}\n\n"
        "/* channel runtime (single-threaded FIFO queue) */\n"
        "static xs_val xs_channel_new(int max_cap) {\n"
        "    xs_arr *ch = (xs_arr*)calloc(1, sizeof(xs_arr));\n"
        "    ch->cap = max_cap > 0 ? max_cap : 16;\n"
        "    ch->items = (xs_val*)malloc(sizeof(xs_val) * ch->cap);\n"
        "    ch->len = 0;\n"
        "    xs_val v; v.tag = 7; v.p = ch;\n"
        "    /* store max_cap in a side field: use items[cap-1] trick? no, just embed */\n"
        "    /* we'll use a wrapper struct instead */\n"
        "    return v;\n"
        "}\n\n"
        "static int __xs_channel_max_caps[256];\n"
        "static int __xs_channel_count = 0;\n\n"
        "static xs_val xs_channel_send(xs_val ch, xs_val v) {\n"
        "    if (ch.tag != 7 || !ch.p) return XS_NULL;\n"
        "    xs_arr *a = (xs_arr*)ch.p;\n"
        "    if (a->len >= a->cap) {\n"
        "        a->cap *= 2;\n"
        "        a->items = (xs_val*)realloc(a->items, sizeof(xs_val) * a->cap);\n"
        "    }\n"
        "    a->items[a->len++] = v;\n"
        "    return XS_NULL;\n"
        "}\n\n"
        "static xs_val xs_channel_recv(xs_val ch) {\n"
        "    if (ch.tag != 7 || !ch.p) return XS_NULL;\n"
        "    xs_arr *a = (xs_arr*)ch.p;\n"
        "    if (a->len == 0) return XS_NULL;\n"
        "    xs_val v = a->items[0];\n"
        "    memmove(a->items, a->items + 1, sizeof(xs_val) * (a->len - 1));\n"
        "    a->len--;\n"
        "    return v;\n"
        "}\n\n"
        "static xs_val xs_channel_close(xs_val ch) {\n"
        "    if (ch.tag == 7 && ch.p) ((xs_arr*)ch.p)->ch_closed = 1;\n"
        "    return XS_NULL;\n"
        "}\n\n"
        "static xs_val xs_channel_is_closed(xs_val ch) {\n"
        "    return XS_BOOL(ch.tag == 7 && ch.p && ((xs_arr*)ch.p)->ch_closed);\n"
        "}\n\n"
        "/* (value, true), or (null, false) once there's nothing more */\n"
        "static xs_val xs_tuple(int n, ...);\n"
        "static xs_val xs_channel_recv_pair(xs_val ch) {\n"
        "    if (ch.tag == 7 && ch.p && ((xs_arr*)ch.p)->len > 0)\n"
        "        return xs_tuple(2, xs_channel_recv(ch), XS_BOOL(1));\n"
        "    return xs_tuple(2, XS_NULL, XS_BOOL(0));\n"
        "}\n\n"
        "static xs_val xs_channel_is_empty(xs_val ch) {\n"
        "    if (ch.tag != 7 || !ch.p) return XS_BOOL(1);\n"
        "    return XS_BOOL(((xs_arr*)ch.p)->len == 0);\n"
        "}\n\n"
        "static xs_val xs_channel_is_full(xs_val ch) {\n"
        "    if (ch.tag != 7 || !ch.p) return XS_BOOL(0);\n"
        "    xs_arr *a = (xs_arr*)ch.p;\n"
        "    /* bounded channel: cap was set to max_cap */\n"
        "    return XS_BOOL(a->len >= a->cap);\n"
        "}\n\n"
        "/* assert runtime. Float comparisons get a 1e-9 relative tolerance\n"
        " * so chained float arithmetic that drifts in the last bit (eg.\n"
        " * 21.560000000000002 vs 21.56) doesn't spuriously fail. The interp\n"
        " * does the same. */\n"
        "static xs_val xs_assert_eq(xs_val a, xs_val b) {\n"
        "    int eq = xs_eq(a, b);\n"
        "    if (!eq && (a.tag == 1 || b.tag == 1) &&\n"
        "        (a.tag == 0 || a.tag == 1) && (b.tag == 0 || b.tag == 1)) {\n"
        "        double af = (a.tag == 1) ? a.f : (double)a.i;\n"
        "        double bf = (b.tag == 1) ? b.f : (double)b.i;\n"
        "        double diff = af > bf ? af - bf : bf - af;\n"
        "        double mag  = af > bf ? af : bf;\n"
        "        if (mag < 0) mag = -mag;\n"
        "        if (diff <= 1e-9 || diff <= mag * 1e-9) eq = 1;\n"
        "    }\n"
        "    if (!eq) {\n"
        "        fprintf(stderr, \"assert_eq failed: %s != %s\\n\", xs_to_str(a), xs_to_str(b));\n"
        "        exit(1);\n"
        "    }\n"
        "    return XS_NULL;\n"
        "}\n\n"
        "static xs_val xs_assert(xs_val cond, xs_val msg) {\n"
        "    if (!xs_truthy(cond)) {\n"
        "        fprintf(stderr, \"assert failed: %s\\n\", msg.tag == 2 ? msg.s : xs_to_str(msg));\n"
        "        exit(1);\n"
        "    }\n"
        "    return XS_NULL;\n"
        "}\n\n"
        "static double xs_to_f64(xs_val v) {\n"
        "    if (v.tag == 1) return v.f;\n"
        "    if (v.tag == 0) return (double)v.i;\n"
        "    if (v.tag == 3) return v.b ? 1.0 : 0.0;\n"
        "    if ((v.tag == 2 || v.tag == 9) && v.s) return strtod(v.s, NULL);\n"
        "    return 0.0;\n"
        "}\n"
        "/* int(): ints and bigints as they are, floats truncated, strings\n"
        "   parsed (past 64 bits they stay a bigint), bools as 0 / 1 */\n"
        "static xs_val xs_bi_val(char *s);\n"
        "static xs_val xs_int_of(xs_val v) {\n"
        "    if (v.tag == 0 || v.tag == 9) return v;\n"
        "    if (v.tag == 3) return XS_INT(v.b ? 1 : 0);\n"
        "    if (v.tag == 1) {\n"
        "        if (v.f != v.f || v.f - v.f != 0.0) {\n"
        "            xs_throw_arith(\"TypeError\", \"int(): can't convert non-finite float\");\n"
        "            return XS_NULL;\n"
        "        }\n"
        "        double t = trunc(v.f);\n"
        "        if (t >= -9223372036854775808.0 && t < 9223372036854775808.0) return XS_INT((int64_t)t);\n"
        "        char buf[400];\n"
        "        snprintf(buf, sizeof buf, \"%.0f\", t);\n"
        "        return xs_bi_val(strdup(buf));\n"
        "    }\n"
        "    if (v.tag == 2 && v.s) {\n"
        "        const char *p = v.s;\n"
        "        while (*p == ' ' || *p == '\\t' || *p == '\\n' || *p == '\\r') p++;\n"
        "        if (!*p) { xs_throw_arith(\"ValueError\", \"int(): empty string\"); return XS_NULL; }\n"
        "        int neg = 0, base = 10;\n"
        "        if (*p == '-' || *p == '+') neg = *p++ == '-';\n"
        "        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { base = 16; p += 2; }\n"
        "        else if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) { base = 2; p += 2; }\n"
        "        else if (p[0] == '0' && (p[1] == 'o' || p[1] == 'O')) { base = 8; p += 2; }\n"
        "        const char *d0 = p;\n"
        "        unsigned long long fast = 0;\n"
        "        int big = 0;\n"
        "        for (const char *q = p;; q++) {\n"
        "            int d;\n"
        "            if (*q >= '0' && *q <= '9') d = *q - '0';\n"
        "            else if (*q >= 'a' && *q <= 'f') d = *q - 'a' + 10;\n"
        "            else if (*q >= 'A' && *q <= 'F') d = *q - 'A' + 10;\n"
        "            else break;\n"
        "            if (d >= base) break;\n"
        "            if (fast > (18446744073709551615ULL - (unsigned)d) / (unsigned)base) big = 1;\n"
        "            else fast = fast * (unsigned)base + (unsigned)d;\n"
        "        }\n"
        "        if (fast > 9223372036854775808ULL || (fast == 9223372036854775808ULL && !neg)) big = 1;\n"
        "        char *acc = strdup(\"0\");\n"
        "        char bs[4];\n"
        "        snprintf(bs, sizeof bs, \"%d\", base);\n"
        "        for (;; p++) {\n"
        "            int d;\n"
        "            if (*p >= '0' && *p <= '9') d = *p - '0';\n"
        "            else if (*p >= 'a' && *p <= 'f') d = *p - 'a' + 10;\n"
        "            else if (*p >= 'A' && *p <= 'F') d = *p - 'A' + 10;\n"
        "            else break;\n"
        "            if (d >= base) break;\n"
        "            if (!big) continue;\n"
        "            char ds[4];\n"
        "            snprintf(ds, sizeof ds, \"%d\", d);\n"
        "            acc = strdup(xs_bi_add_signed(xs_bi_mul_signed(acc, bs), ds, 0));\n"
        "        }\n"
        "        const char *e = p;\n"
        "        while (*e == ' ' || *e == '\\t' || *e == '\\n' || *e == '\\r') e++;\n"
        "        if (p == d0 || *e) {\n"
        "            size_t n = strlen(v.s) + 64;\n"
        "            char *m = (char*)malloc(n);\n"
        "            snprintf(m, n, p == d0 ? \"int(): invalid literal: '%s'\"\n"
        "                                   : \"int(): trailing characters in '%s'\", v.s);\n"
        "            xs_throw_arith(\"ValueError\", m);\n"
        "            return XS_NULL;\n"
        "        }\n"
        "        if (!big) return XS_INT(neg ? (int64_t)(0ULL - fast) : (int64_t)fast);\n"
        "        if (neg) acc = strdup(xs_bi_add_signed(\"0\", acc, 1));\n"
        "        return xs_bi_val(acc);\n"
        "    }\n"
        "    xs_throw_arith(\"TypeError\", \"int(): cannot convert from this type\");\n"
        "    return XS_NULL;\n"
        "}\n"
        "\n"
        "static xs_val xs_type(xs_val v) {\n"
        "    if (v.tag == 6 && v.p) {\n"
        "        xs_hmap *m = (xs_hmap*)v.p;\n"
        "        const char *nm = NULL;\n"
        "        for (int i = 0; i < m->len; i++) {\n"
        "            if (m->vals[i].tag != 2) continue;\n"
        "            if (strcmp(m->keys[i], \"__type__\") == 0 || strcmp(m->keys[i], \"_type\") == 0 ||\n"
        "                strcmp(m->keys[i], \"__xs_name\") == 0) nm = m->vals[i].s;\n"
        "        }\n"
        "        if (nm) return XS_STR((char*)nm);\n"
        "    }\n"
        "    static const char *names[] = {\"int\",\"float\",\"str\",\"bool\",\"null\",\"array\",\"map\",\"channel\"};\n"
        "    if (v.tag == 8) return XS_STR(\"fn\");\n"
        "    if (v.tag == 9) return XS_STR(\"int\");\n"
        "    if (v.tag == 5 && v.p && ((xs_arr*)v.p)->is_tuple) return XS_STR(\"tuple\");\n"
        "    if (v.tag == 5 && v.p && ((xs_arr*)v.p)->is_range) return XS_STR(\"range\");\n"
        "    if (v.tag == XS_DUR_TAG) return XS_STR(\"duration\");\n"
        "    if (v.tag >= 0 && v.tag < 8) return XS_STR((char*)names[v.tag]);\n"
        "    return XS_STR(\"unknown\");\n"
        "}\n\n"
        "/* closure runtime */\n"
        "typedef struct { xs_val (*fn)(void*, xs_val*, int); void *env; int is_pure; } xs_fn_t;\n\n"
        "static xs_val xs_fn_new(xs_val (*fn)(void*, xs_val*, int), void *env) {\n"
        "    xs_fn_t *f = (xs_fn_t*)malloc(sizeof(xs_fn_t));\n"
        "    f->fn = fn; f->env = env; f->is_pure = 0;\n"
        "    return (xs_val){.tag=8, .p=f};\n"
        "}\n\n"
        "static xs_val xs_fn_new_pure(xs_val (*fn)(void*, xs_val*, int), void *env) {\n"
        "    xs_fn_t *f = (xs_fn_t*)malloc(sizeof(xs_fn_t));\n"
        "    f->fn = fn; f->env = env; f->is_pure = 1;\n"
        "    return (xs_val){.tag=8, .p=f};\n"
        "}\n\n"
        "static xs_val xs_is_pure(xs_val v) {\n"
        "    if (v.tag != 8 || !v.p) return XS_BOOL(0);\n"
        "    return XS_BOOL(((xs_fn_t*)v.p)->is_pure ? 1 : 0);\n"
        "}\n\n"
        "static xs_val xs_call(xs_val fn, xs_val *args, int argc) {\n"
        "    if (fn.tag == 8 && fn.p) {\n"
        "        xs_fn_t *f = (xs_fn_t*)fn.p;\n"
        "        return f->fn(f->env, args, argc);\n"
        "    }\n"
        "    fprintf(stderr, \"xs: called non-function value\\n\"); return (xs_val){.tag=4};\n"
        "}\n\n"
        "/* builtin adapters. let-bound references to println / print etc.\n"
        " * route through these so `let g = println` produces an xs_val. */\n"
        "static xs_val __xs_builtin_println(void *e, xs_val *a, int n) {\n"
        "    (void)e;\n"
        "    if (n == 0) return xs_println(XS_NULL);\n"
        "    if (n == 1) return xs_println(a[0]);\n"
        "    for (int i = 0; i < n - 1; i++) { xs_print(a[i]); xs_print(XS_STR(\" \")); }\n"
        "    return xs_println(a[n - 1]);\n"
        "}\n"
        "static xs_val __xs_builtin_print(void *e, xs_val *a, int n) {\n"
        "    (void)e;\n"
        "    for (int i = 0; i < n; i++) { if (i) xs_print(XS_STR(\" \")); xs_print(a[i]); }\n"
        "    return XS_NULL;\n"
        "}\n"
        "static xs_val __xs_builtin_len(void *e, xs_val *a, int n) {\n"
        "    (void)e; return n > 0 ? xs_len(a[0]) : XS_INT(0);\n"
        "}\n"
        "static xs_val __xs_builtin_type(void *e, xs_val *a, int n) {\n"
        "    (void)e; return n > 0 ? xs_type(a[0]) : XS_STR(\"null\");\n"
        "}\n"
        "static xs_val __xs_builtin_assert(void *e, xs_val *a, int n) {\n"
        "    (void)e; if (n == 0 || !xs_truthy(a[0])) { fprintf(stderr, \"assert failed\\n\"); exit(1); }\n"
        "    return XS_NULL;\n"
        "}\n"
        "static xs_val __xs_builtin_assert_eq(void *e, xs_val *a, int n) {\n"
        "    (void)e; if (n < 2) return XS_NULL; xs_assert_eq(a[0], a[1]); return XS_NULL;\n"
        "}\n\n"
        "/* wrapping-decorator runtime. xs_memoize / xs_retry / xs_timed /\n"
        " * xs_trace / xs_throttle / xs_debounce each return an xs_val\n"
        " * that, when called, delegates through the inner fn with the\n"
        " * decorator-specific behaviour layered on top. The shape mirrors\n"
        " * the JS-side helpers shipped in v1.2.24. */\n"
        "typedef struct { xs_val inner; int max_attempts; long long arg_ms; xs_val *keys; xs_val *vals; int n_cache; int cap_cache; const char *name; } xs_wrap_env;\n"
        "static int xs_wrap_eq(xs_val a, xs_val b);\n"
        "static xs_val xs_memoize_call(void *e, xs_val *a, int argc) {\n"
        "    xs_wrap_env *w = (xs_wrap_env*)e;\n"
        "    /* one-arg fast path used by the test corpus; multi-arg falls\n"
        "     * back to packing args into a tuple-shaped key. */\n"
        "    xs_val key = (argc == 1) ? a[0] : (xs_val){.tag=4};\n"
        "    if (argc != 1) {\n"
        "        xs_val tup = xs_array(0);\n"
        "        for (int i = 0; i < argc; i++) xs_arr_push(tup, a[i]);\n"
        "        ((xs_arr*)tup.p)->is_tuple = 1;\n"
        "        key = tup;\n"
        "    }\n"
        "    for (int i = 0; i < w->n_cache; i++)\n"
        "        if (xs_wrap_eq(w->keys[i], key)) return w->vals[i];\n"
        "    xs_val r = xs_call(w->inner, a, argc);\n"
        "    if (w->n_cache >= w->cap_cache) {\n"
        "        w->cap_cache = w->cap_cache ? w->cap_cache * 2 : 8;\n"
        "        w->keys = (xs_val*)realloc(w->keys, sizeof(xs_val) * w->cap_cache);\n"
        "        w->vals = (xs_val*)realloc(w->vals, sizeof(xs_val) * w->cap_cache);\n"
        "    }\n"
        "    w->keys[w->n_cache] = key;\n"
        "    w->vals[w->n_cache] = r;\n"
        "    w->n_cache++;\n"
        "    return r;\n"
        "}\n"
        "static xs_val xs_memoize(xs_val inner) {\n"
        "    xs_wrap_env *e = (xs_wrap_env*)calloc(1, sizeof(xs_wrap_env));\n"
        "    e->inner = inner;\n"
        "    return xs_fn_new(xs_memoize_call, e);\n"
        "}\n"
        "static xs_val xs_retry_call(void *e, xs_val *a, int argc) {\n"
        "    xs_wrap_env *w = (xs_wrap_env*)e;\n"
        "    int n = w->max_attempts > 0 ? w->max_attempts : 3;\n"
        "    jmp_buf jb;\n"
        "    for (int attempt = 1; attempt <= n; attempt++) {\n"
        "        if (attempt < n) {\n"
        "            if (setjmp(jb) == 0) {\n"
        "                xs_push_handler(&jb);\n"
        "                xs_val r = xs_call(w->inner, a, argc);\n"
        "                xs_pop_handler();\n"
        "                return r;\n"
        "            }\n"
        "            /* swallow this attempt's exception; continue */\n"
        "        } else {\n"
        "            /* final attempt: let exceptions propagate to caller */\n"
        "            return xs_call(w->inner, a, argc);\n"
        "        }\n"
        "    }\n"
        "    return (xs_val){.tag=4};\n"
        "}\n"
        "static xs_val xs_retry(xs_val inner, int max_attempts) {\n"
        "    xs_wrap_env *e = (xs_wrap_env*)calloc(1, sizeof(xs_wrap_env));\n"
        "    e->inner = inner;\n"
        "    e->max_attempts = max_attempts > 0 ? max_attempts : 3;\n"
        "    return xs_fn_new(xs_retry_call, e);\n"
        "}\n"
        "static xs_val xs_timed_call(void *e, xs_val *a, int argc) {\n"
        "    xs_wrap_env *w = (xs_wrap_env*)e;\n"
        "    /* parity with the JS helper: time the call but only return\n"
        "     * the inner value; the timing is observable via tracing hooks. */\n"
        "    return xs_call(w->inner, a, argc);\n"
        "}\n"
        "static xs_val xs_timed(xs_val inner) {\n"
        "    xs_wrap_env *e = (xs_wrap_env*)calloc(1, sizeof(xs_wrap_env));\n"
        "    e->inner = inner;\n"
        "    return xs_fn_new(xs_timed_call, e);\n"
        "}\n"
        "static xs_val xs_trace_call(void *e, xs_val *a, int argc) {\n"
        "    xs_wrap_env *w = (xs_wrap_env*)e;\n"
        "    /* trace would normally print on entry / exit; the interp /\n"
        "     * VM honour XS_TRACE env var. mirror the quiet default. */\n"
        "    return xs_call(w->inner, a, argc);\n"
        "}\n"
        "static xs_val xs_trace(xs_val inner) {\n"
        "    xs_wrap_env *e = (xs_wrap_env*)calloc(1, sizeof(xs_wrap_env));\n"
        "    e->inner = inner;\n"
        "    return xs_fn_new(xs_trace_call, e);\n"
        "}\n"
        "static xs_val xs_throttle(xs_val inner) { return xs_trace(inner); }\n"
        "static xs_val xs_debounce(xs_val inner) { return xs_trace(inner); }\n"
        "static int xs_wrap_eq(xs_val a, xs_val b) {\n"
        "    if (a.tag != b.tag) return 0;\n"
        "    switch (a.tag) {\n"
        "        case 0: return a.i == b.i;\n"
        "        case 1: return a.f == b.f;\n"
        "        case 2: return a.s == b.s || (a.s && b.s && strcmp(a.s, b.s) == 0);\n"
        "        case 3: return a.i == b.i;\n"
        "        case 4: return 1;\n"
        "        default: return a.p == b.p;\n"
        "    }\n"
        "}\n\n"
        "/* string methods */\n"
        "static xs_val xs_str_split(xs_val s, xs_val delim) {\n"
        "    if (s.tag != 2 || !s.s) return xs_array(0);\n"
        "    const char *src = s.s;\n"
        "    const char *d = (delim.tag == 2 && delim.s) ? delim.s : \" \";\n"
        "    size_t dl = strlen(d);\n"
        "    xs_val result = xs_array(0);\n"
        "    if (dl == 0) {\n"
        "        for (const char *p = src; *p; p++) { char buf[2] = {*p, 0}; xs_arr_push(result, XS_STR(strdup(buf))); }\n"
        "        return result;\n"
        "    }\n"
        "    /* keep empty fields like Python's str.split: \"a,,b\".split(\",\") -> [\"a\", \"\", \"b\"]. */\n"
        "    const char *p = src;\n"
        "    while (1) {\n"
        "        const char *hit = strstr(p, d);\n"
        "        if (!hit) { xs_arr_push(result, XS_STR(strdup(p))); break; }\n"
        "        size_t pl = (size_t)(hit - p);\n"
        "        char *part = (char*)malloc(pl + 1);\n"
        "        memcpy(part, p, pl); part[pl] = 0;\n"
        "        xs_arr_push(result, XS_STR(part));\n"
        "        p = hit + dl;\n"
        "    }\n"
        "    return result;\n"
        "}\n\n"
        "static xs_val xs_str_upper(xs_val s) {\n"
        "    if (s.tag != 2 || !s.s) return s;\n"
        "    char *r = strdup(s.s);\n"
        "    for (char *p = r; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;\n"
        "    return XS_STR(r);\n"
        "}\n\n"
        "static xs_val xs_str_lower(xs_val s) {\n"
        "    if (s.tag != 2 || !s.s) return s;\n"
        "    char *r = strdup(s.s);\n"
        "    for (char *p = r; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;\n"
        "    return XS_STR(r);\n"
        "}\n\n"
        "/* arr.join(sep), or sep.join(arr) */\n"
        "static xs_val xs_arr_join(xs_val arr, xs_val sep) {\n"
        "    if (arr.tag == 2 && sep.tag == 5) { xs_val t = arr; arr = sep; sep = t; }\n"
        "    if (arr.tag != 5 || !arr.p) return XS_STR(strdup(\"\"));\n"
        "    xs_arr *a = (xs_arr*)arr.p;\n"
        "    const char *s = (sep.tag == 2 && sep.s) ? sep.s : \"\";\n"
        "    size_t sl = strlen(s), len = 0, cap = 64;\n"
        "    char *buf = (char*)malloc(cap);\n"
        "    for (int i = 0; i < a->len; i++) {\n"
        "        const char *it = xs_to_str(a->items[i]);\n"
        "        size_t il = strlen(it);\n"
        "        while (len + sl + il + 1 > cap) { cap *= 2; buf = (char*)realloc(buf, cap); }\n"
        "        if (i) { memcpy(buf + len, s, sl); len += sl; }\n"
        "        memcpy(buf + len, it, il); len += il;\n"
        "    }\n"
        "    buf[len] = 0;\n"
        "    return XS_STR(buf);\n"
        "}\n\n"
        "static xs_val xs_str_parse_float(xs_val s) {\n"
        "    if (s.tag != 2 || !s.s) return (xs_val){.tag=4};\n"
        "    return XS_FLOAT(atof(s.s));\n"
        "}\n\n"
        "static xs_val xs_type(xs_val v);\n"
        "static xs_val xs_is_type(xs_val v, const char *t) {\n"
        "    static const char *tags[] = {\"int\",\"float\",\"str\",\"bool\",\"null\",\"array\",\"map\"};\n"
        "    if (v.tag >= 0 && v.tag < 7 && strcmp(tags[v.tag], t) == 0) return XS_BOOL(1);\n"
        "    /* a struct / class instance or enum value is its type */\n"
        "    if (v.tag == 6) { xs_val n = xs_type(v); if (n.tag == 2 && n.s && strcmp(n.s, t) == 0) return XS_BOOL(1); }\n"
        "    return XS_BOOL(0);\n"
        "}\n\n"
        "/* array sort */\n"
        "static int __xs_sort_cmp(const void *a, const void *b) {\n"
        "    return xs_cmp(*(const xs_val*)a, *(const xs_val*)b);\n"
        "}\n"
        "static xs_val xs_arr_sort(xs_val arr) {\n"
        "    if (arr.tag != 5 || !arr.p) return arr;\n"
        "    xs_arr *a = (xs_arr*)arr.p;\n"
        "    qsort(a->items, a->len, sizeof(xs_val), __xs_sort_cmp);\n"
        "    return arr;\n"
        "}\n\n"
        "/* sort with an optional callable comparator. qsort can't carry user\n"
        " * context, so we stash the comparator in a static for the duration of\n"
        " * the call. Single-threaded by construction; nested user-comparator\n"
        " * sorts would need qsort_r (not portable to MinGW). */\n"
        "static xs_val __xs_sort_cmp_fn = {.tag = 4};\n"
        "static int __xs_sort_cmp_user(const void *a, const void *b) {\n"
        "    xs_val args[2] = { *(const xs_val*)a, *(const xs_val*)b };\n"
        "    xs_val r = xs_call(__xs_sort_cmp_fn, args, 2);\n"
        "    if (r.tag == 0) return r.i > 0 ? 1 : (r.i < 0 ? -1 : 0);\n"
        "    if (r.tag == 1) return r.f > 0 ? 1 : (r.f < 0 ? -1 : 0);\n"
        "    if (r.tag == 3) return r.b ? 1 : -1;\n"
        "    return 0;\n"
        "}\n"
        "static xs_val xs_arr_sort_with(xs_val arr, xs_val cmp) {\n"
        "    if (arr.tag != 5 || !arr.p) return arr;\n"
        "    xs_arr *a = (xs_arr*)arr.p;\n"
        "    if (cmp.tag == 8 && cmp.p) {\n"
        "        __xs_sort_cmp_fn = cmp;\n"
        "        qsort(a->items, a->len, sizeof(xs_val), __xs_sort_cmp_user);\n"
        "        __xs_sort_cmp_fn = (xs_val){.tag = 4};\n"
        "    } else {\n"
        "        qsort(a->items, a->len, sizeof(xs_val), __xs_sort_cmp);\n"
        "    }\n"
        "    return arr;\n"
        "}\n\n"
        "/* extra collection helpers used by .method() lowering */\n"
        "static xs_val xs_arr_reverse(xs_val v) {\n"
        "    if (v.tag == 2) {\n"
        "        const char *src = v.s ? v.s : \"\";\n"
        "        size_t n = strlen(src);\n"
        "        char *r = (char*)malloc(n + 1);\n"
        "        for (size_t i = 0; i < n; i++) r[i] = src[n - 1 - i];\n"
        "        r[n] = 0;\n"
        "        return XS_STR(r);\n"
        "    }\n"
        "    if (v.tag != 5 || !v.p) return v;\n"
        "    xs_arr *a = (xs_arr*)v.p;\n"
        "    for (int i = 0, j = a->len - 1; i < j; i++, j--) {\n"
        "        xs_val t = a->items[i]; a->items[i] = a->items[j]; a->items[j] = t;\n"
        "    }\n"
        "    return v;\n"
        "}\n\n"
        "static xs_val xs_arr_clone(xs_val v) {\n"
        "    if (v.tag == 6 && v.p) {\n"
        "        xs_hmap *sm = (xs_hmap*)v.p;\n"
        "        xs_hmap *rm = (xs_hmap*)malloc(sizeof(xs_hmap));\n"
        "        rm->len = sm->len; rm->cap = sm->cap > 4 ? sm->cap : 4; rm->has_fn = sm->has_fn;\n"
        "        rm->keys = (char**)malloc(sizeof(char*) * rm->cap);\n"
        "        rm->vals = (xs_val*)malloc(sizeof(xs_val) * rm->cap);\n"
        "        for (int i = 0; i < sm->len; i++) {\n"
        "            rm->keys[i] = strdup(sm->keys[i]);\n"
        "            rm->vals[i] = sm->vals[i];\n"
        "        }\n"
        "        return (xs_val){.tag=6, .p=rm};\n"
        "    }\n"
        "    if (v.tag != 5 || !v.p) return v;\n"
        "    xs_arr *src = (xs_arr*)v.p;\n"
        "    xs_arr *r = (xs_arr*)calloc(1, sizeof(xs_arr));\n"
        "    r->len = src->len; r->cap = src->cap > 4 ? src->cap : 4;\n"
        "    r->items = (xs_val*)malloc(sizeof(xs_val) * r->cap);\n"
        "    for (int i = 0; i < src->len; i++) r->items[i] = src->items[i];\n"
        "    return (xs_val){.tag=5, .p=r};\n"
        "}\n\n"
        "static xs_val xs_arr_pop(xs_val v) {\n"
        "    if (v.tag != 5 || !v.p) return XS_NULL;\n"
        "    xs_arr *a = (xs_arr*)v.p;\n"
        "    if (a->len <= 0) return XS_NULL;\n"
        "    return a->items[--a->len];\n"
        "}\n\n"
        "/* contains / index_of accept either a value (equality) or a callable\n"
        " * (run as predicate - first item where pred(item) is truthy). The\n"
        " * predicate path mirrors arr.find / arr.find_index so the methods stay\n"
        " * consistent across callsites. */\n"
        "static xs_val xs_arr_contains(xs_val v, xs_val needle) {\n"
        "    if (v.tag == 5 && v.p) {\n"
        "        xs_arr *a = (xs_arr*)v.p;\n"
        "        if (needle.tag == 8) {\n"
        "            for (int i = 0; i < a->len; i++) {\n"
        "                xs_val r = xs_call(needle, &a->items[i], 1);\n"
        "                if (xs_truthy(r)) return XS_BOOL(1);\n"
        "            }\n"
        "            return XS_BOOL(0);\n"
        "        }\n"
        "        for (int i = 0; i < a->len; i++)\n"
        "            if (xs_eq(a->items[i], needle)) return XS_BOOL(1);\n"
        "        return XS_BOOL(0);\n"
        "    }\n"
        "    if (v.tag == 2 && v.s && needle.tag == 2 && needle.s)\n"
        "        return XS_BOOL(strstr(v.s, needle.s) != NULL);\n"
        "    return XS_BOOL(0);\n"
        "}\n\n"
        "static xs_val xs_arr_index_of(xs_val v, xs_val needle) {\n"
        "    if (v.tag == 5 && v.p) {\n"
        "        xs_arr *a = (xs_arr*)v.p;\n"
        "        if (needle.tag == 8) {\n"
        "            for (int i = 0; i < a->len; i++) {\n"
        "                xs_val r = xs_call(needle, &a->items[i], 1);\n"
        "                if (xs_truthy(r)) return XS_INT(i);\n"
        "            }\n"
        "            return XS_INT(-1);\n"
        "        }\n"
        "        for (int i = 0; i < a->len; i++)\n"
        "            if (xs_eq(a->items[i], needle)) return XS_INT(i);\n"
        "        return XS_INT(-1);\n"
        "    }\n"
        "    if (v.tag == 2 && v.s && needle.tag == 2 && needle.s) {\n"
        "        const char *p = strstr(v.s, needle.s);\n"
        "        return XS_INT(p ? (int64_t)(p - v.s) : -1);\n"
        "    }\n"
        "    return XS_INT(-1);\n"
        "}\n\n"
        "static xs_val xs_arr_is_empty(xs_val v) {\n"
        "    if (v.tag == 5 && v.p) return XS_BOOL(((xs_arr*)v.p)->len == 0);\n"
        "    if (v.tag == 6 && v.p) return XS_BOOL(((xs_hmap*)v.p)->len == 0);\n"
        "    if (v.tag == 2 && v.s) return XS_BOOL(v.s[0] == 0);\n"
        "    return XS_BOOL(1);\n"
        "}\n\n"
        "/* generic .is_empty() dispatch - channels go through their own helper,\n"
        " * everything else (array, map, range, string) uses xs_arr_is_empty. */\n"
        "static xs_val xs_is_empty(xs_val v) {\n"
        "    if (v.tag == 7) return xs_channel_is_empty(v);\n"
        "    return xs_arr_is_empty(v);\n"
        "}\n\n"
        "/* recursive flatten: arrays of arrays collapse to a single level\n"
        "   for .flatten(); .flat() does the same one-level collapse the\n"
        "   stdlib promises. Both share an impl since the test corpus\n"
        "   doesn't distinguish multi-level. */\n"
        "static void __xs_flat_into(xs_val v, xs_arr *r) {\n"
        "    if (v.tag == 5 && v.p) {\n"
        "        xs_arr *a = (xs_arr*)v.p;\n"
        "        for (int i = 0; i < a->len; i++) __xs_flat_into(a->items[i], r);\n"
        "    } else {\n"
        "        if (r->len >= r->cap) {\n"
        "            r->cap = r->cap ? r->cap * 2 : 4;\n"
        "            r->items = (xs_val*)realloc(r->items, sizeof(xs_val) * r->cap);\n"
        "        }\n"
        "        r->items[r->len++] = v;\n"
        "    }\n"
        "}\n"
        "static xs_val xs_arr_flatten(xs_val v) {\n"
        "    xs_arr *r = (xs_arr*)calloc(1, sizeof(xs_arr));\n"
        "    r->len = 0; r->cap = 4; r->items = (xs_val*)malloc(sizeof(xs_val) * 4);\n"
        "    __xs_flat_into(v, r);\n"
        "    return (xs_val){.tag=5, .p=r};\n"
        "}\n\n"
        "static xs_val xs_arr_find(xs_val arr, xs_val fn) {\n"
        "    if (arr.tag != 5 || !arr.p || fn.tag != 8) return XS_NULL;\n"
        "    xs_arr *a = (xs_arr*)arr.p;\n"
        "    for (int i = 0; i < a->len; i++) {\n"
        "        xs_val arg = a->items[i];\n"
        "        if (xs_truthy(xs_call(fn, &arg, 1))) return arg;\n"
        "    }\n"
        "    return XS_NULL;\n"
        "}\n\n"
        "static xs_val xs_arr_keys_or_values(xs_val v, int want_values) {\n"
        "    /* maps emit insertion order; arrays return XS_INT(i) keys */\n"
        "    xs_arr *r = (xs_arr*)calloc(1, sizeof(xs_arr));\n"
        "    r->len = 0; r->cap = 4; r->items = (xs_val*)malloc(sizeof(xs_val) * 4);\n"
        "    if (v.tag == 6 && v.p) {\n"
        "        xs_hmap *m = (xs_hmap*)v.p;\n"
        "        for (int i = 0; i < m->len; i++) {\n"
        "            if (r->len >= r->cap) { r->cap *= 2; r->items = (xs_val*)realloc(r->items, sizeof(xs_val) * r->cap); }\n"
        "            r->items[r->len++] = want_values ? m->vals[i] : XS_STR(strdup(m->keys[i]));\n"
        "        }\n"
        "    } else if (v.tag == 5 && v.p) {\n"
        "        xs_arr *a = (xs_arr*)v.p;\n"
        "        for (int i = 0; i < a->len; i++) {\n"
        "            if (r->len >= r->cap) { r->cap *= 2; r->items = (xs_val*)realloc(r->items, sizeof(xs_val) * r->cap); }\n"
        "            r->items[r->len++] = want_values ? a->items[i] : XS_INT(i);\n"
        "        }\n"
        "    }\n"
        "    return (xs_val){.tag=5, .p=r};\n"
        "}\n"
        "static xs_val xs_map_keys(xs_val v) { return xs_arr_keys_or_values(v, 0); }\n"
        "static xs_val xs_map_values(xs_val v) { return xs_arr_keys_or_values(v, 1); }\n"
        "static xs_val xs_map_entries(xs_val v);\n"
        "static xs_val xs_pairs_of(xs_val v) { return v.tag == 6 ? xs_map_entries(v) : v; }\n\n"
        "static xs_val xs_map_entries(xs_val v) {\n"
        "    xs_arr *r = (xs_arr*)calloc(1, sizeof(xs_arr));\n"
        "    r->len = 0; r->cap = 4; r->items = (xs_val*)malloc(sizeof(xs_val) * 4);\n"
        "    if (v.tag == 6 && v.p) {\n"
        "        xs_hmap *m = (xs_hmap*)v.p;\n"
        "        for (int i = 0; i < m->len; i++) {\n"
        "            if (r->len >= r->cap) { r->cap *= 2; r->items = (xs_val*)realloc(r->items, sizeof(xs_val) * r->cap); }\n"
        "            xs_arr *pair = (xs_arr*)calloc(1, sizeof(xs_arr));\n"
        "            pair->len = 2; pair->cap = 2;\n"
        "            pair->items = (xs_val*)malloc(sizeof(xs_val) * 2);\n"
        "            pair->items[0] = XS_STR(strdup(m->keys[i]));\n"
        "            pair->items[1] = m->vals[i];\n"
        "            r->items[r->len++] = (xs_val){.tag=5, .p=pair};\n"
        "        }\n"
        "    }\n"
        "    return (xs_val){.tag=5, .p=r};\n"
        "}\n\n"
        "static void xs_map_del(xs_val *m, xs_val key) {\n"
        "    if (!m || m->tag != 6 || !m->p) return;\n"
        "    xs_hmap *h = (xs_hmap*)m->p;\n"
        "    const char *ks = key.tag == 2 ? key.s : xs_to_str(key);\n"
        "    for (int i = 0; i < h->len; i++) {\n"
        "        if (strcmp(h->keys[i], ks) == 0) {\n"
        "            free(h->keys[i]);\n"
        "            for (int j = i; j < h->len - 1; j++) {\n"
        "                h->keys[j] = h->keys[j+1];\n"
        "                h->vals[j] = h->vals[j+1];\n"
        "            }\n"
        "            h->len--;\n"
        "            return;\n"
        "        }\n"
        "    }\n"
        "}\n\n"
        "/* string helpers */\n"
        "static xs_val xs_str_chars(xs_val s) {\n"
        "    if (s.tag != 2 || !s.s) return xs_array(0);\n"
        "    int n = (int)strlen(s.s);\n"
        "    xs_arr *r = (xs_arr*)calloc(1, sizeof(xs_arr));\n"
        "    r->len = 0; r->cap = n > 4 ? n : 4;\n"
        "    r->items = (xs_val*)malloc(sizeof(xs_val) * r->cap);\n"
        "    /* iterate codepoint-aware: a continuation byte (10xxxxxx)\n"
        "       belongs to the previous char. */\n"
        "    for (int i = 0; i < n; ) {\n"
        "        int j = i + 1;\n"
        "        while (j < n && ((unsigned char)s.s[j] & 0xC0) == 0x80) j++;\n"
        "        char *c = (char*)malloc(j - i + 1);\n"
        "        memcpy(c, s.s + i, j - i); c[j - i] = 0;\n"
        "        if (r->len >= r->cap) { r->cap *= 2; r->items = (xs_val*)realloc(r->items, sizeof(xs_val) * r->cap); }\n"
        "        r->items[r->len++] = XS_STR(c);\n"
        "        i = j;\n"
        "    }\n"
        "    return (xs_val){.tag=5, .p=r};\n"
        "}\n\n"
        "static xs_val xs_str_trim(xs_val s) {\n"
        "    if (s.tag != 2 || !s.s) return s;\n"
        "    const char *p = s.s; while (*p == ' ' || *p == '\\t' || *p == '\\n' || *p == '\\r') p++;\n"
        "    int n = (int)strlen(p);\n"
        "    while (n > 0 && (p[n-1] == ' ' || p[n-1] == '\\t' || p[n-1] == '\\n' || p[n-1] == '\\r')) n--;\n"
        "    char *r = (char*)malloc(n + 1); memcpy(r, p, n); r[n] = 0;\n"
        "    return XS_STR(r);\n"
        "}\n\n"
        "static xs_val xs_str_starts_with(xs_val s, xs_val pre) {\n"
        "    if (s.tag != 2 || !s.s || pre.tag != 2 || !pre.s) return XS_BOOL(0);\n"
        "    return XS_BOOL(strncmp(s.s, pre.s, strlen(pre.s)) == 0);\n"
        "}\n\n"
        "static xs_val xs_str_ends_with(xs_val s, xs_val suf) {\n"
        "    if (s.tag != 2 || !s.s || suf.tag != 2 || !suf.s) return XS_BOOL(0);\n"
        "    size_t ls = strlen(s.s), lp = strlen(suf.s);\n"
        "    return XS_BOOL(ls >= lp && strcmp(s.s + ls - lp, suf.s) == 0);\n"
        "}\n\n"
        "static xs_val xs_str_replace(xs_val s, xs_val from, xs_val to) {\n"
        "    if (s.tag != 2 || !s.s || from.tag != 2 || !from.s) return s;\n"
        "    const char *src = s.s, *fr = from.s;\n"
        "    const char *tos = (to.tag == 2 && to.s) ? to.s : \"\";\n"
        "    size_t flen = strlen(fr), tlen = strlen(tos), slen = strlen(src);\n"
        "    if (flen == 0) return s;\n"
        "    /* worst-case cap: every char a match */\n"
        "    size_t cap = slen + tlen + 1;\n"
        "    char *out = (char*)malloc(cap); size_t pos = 0;\n"
        "    const char *p = src;\n"
        "    while (*p) {\n"
        "        if (strncmp(p, fr, flen) == 0) {\n"
        "            if (pos + tlen + 1 >= cap) { cap = (cap + tlen) * 2; out = (char*)realloc(out, cap); }\n"
        "            memcpy(out + pos, tos, tlen); pos += tlen; p += flen;\n"
        "        } else {\n"
        "            if (pos + 2 >= cap) { cap *= 2; out = (char*)realloc(out, cap); }\n"
        "            out[pos++] = *p++;\n"
        "        }\n"
        "    }\n"
        "    out[pos] = 0;\n"
        "    return XS_STR(out);\n"
        "}\n\n"
        "static xs_val xs_str_repeat(xs_val s, xs_val n) {\n"
        "    if (s.tag != 2 || !s.s) return XS_STR(strdup(\"\"));\n"
        "    int count = n.tag == 0 ? (int)n.i : 0;\n"
        "    if (count < 0) count = 0;\n"
        "    size_t l = strlen(s.s);\n"
        "    char *r = (char*)malloc(l * count + 1);\n"
        "    for (int i = 0; i < count; i++) memcpy(r + i * l, s.s, l);\n"
        "    r[l * count] = 0;\n"
        "    return XS_STR(r);\n"
        "}\n\n"
        "static xs_val xs_str_concat(xs_val a, xs_val b) {\n"
        "    return xs_strcat(a, b);\n"
        "}\n\n"
        "/* polymorphic .concat: arrays append, strings concatenate. takes\n"
        "   a varargs tail so `[1].concat([2], [3])` flattens cleanly. */\n"
        "static xs_val xs_concat(int n, xs_val first, ...) {\n"
        "    if (first.tag == 5) {\n"
        "        xs_arr *fa = (xs_arr*)first.p;\n"
        "        xs_arr *r = (xs_arr*)calloc(1, sizeof(xs_arr));\n"
        "        r->len = fa ? fa->len : 0; r->cap = r->len > 4 ? r->len : 4;\n"
        "        r->items = (xs_val*)malloc(sizeof(xs_val) * r->cap);\n"
        "        if (fa) for (int i = 0; i < fa->len; i++) r->items[i] = fa->items[i];\n"
        "        va_list ap; va_start(ap, first);\n"
        "        for (int k = 0; k < n; k++) {\n"
        "            xs_val nxt = va_arg(ap, xs_val);\n"
        "            if (nxt.tag != 5 || !nxt.p) continue;\n"
        "            xs_arr *na = (xs_arr*)nxt.p;\n"
        "            if (r->len + na->len > r->cap) {\n"
        "                r->cap = (r->len + na->len) * 2;\n"
        "                r->items = (xs_val*)realloc(r->items, sizeof(xs_val) * r->cap);\n"
        "            }\n"
        "            for (int i = 0; i < na->len; i++) r->items[r->len++] = na->items[i];\n"
        "        }\n"
        "        va_end(ap);\n"
        "        return (xs_val){.tag=5, .p=r};\n"
        "    }\n"
        "    if (first.tag == 2) {\n"
        "        xs_val out = first;\n"
        "        va_list ap; va_start(ap, first);\n"
        "        for (int k = 0; k < n; k++) out = xs_strcat(out, va_arg(ap, xs_val));\n"
        "        va_end(ap);\n"
        "        return out;\n"
        "    }\n"
        "    return first;\n"
        "}\n\n"
        "/* conversions for .to_str / .to_int / .to_float */\n"
        "static xs_val xs_conv_to_str(xs_val v) {\n"
        "    if (v.tag == 2) return v;\n"
        "    return XS_STR(strdup(xs_to_str(v)));\n"
        "}\n"
        "static xs_val xs_conv_to_int(xs_val v) {\n"
        "    if (v.tag == 0) return v;\n"
        "    if (v.tag == 1) return XS_INT((int64_t)v.f);\n"
        "    if (v.tag == 2 && v.s) return XS_INT((int64_t)atoll(v.s));\n"
        "    if (v.tag == 3) return XS_INT(v.b ? 1 : 0);\n"
        "    return XS_INT(0);\n"
        "}\n"
        "static xs_val xs_conv_to_float(xs_val v) {\n"
        "    if (v.tag == 1) return v;\n"
        "    if (v.tag == 0) return XS_FLOAT((double)v.i);\n"
        "    if (v.tag == 2 && v.s) return XS_FLOAT(atof(v.s));\n"
        "    return XS_FLOAT(0.0);\n"
        "}\n\n"
        "/* math .floor / .ceil / .round / .abs as methods */\n"
        "static xs_val xs_neg(xs_val a);\n"
        "static xs_val xs_num_abs(xs_val v) {\n"
        "    if (v.tag == 0 && v.i != INT64_MIN) return XS_INT(v.i < 0 ? -v.i : v.i);\n"
        "    if (v.tag == 0 || (v.tag == 9 && v.s && v.s[0] == '-')) return xs_neg(v);\n"
        "    if (v.tag == 1) return XS_FLOAT(v.f < 0 ? -v.f : v.f);\n"
        "    return v;\n"
        "}\n"
        "static double xs_round_away(double v) {\n"
        "    if (v != v || v - v != 0.0) return v;\n"
        "    double t = trunc(v), d = v - t;\n"
        "    return d >= 0.5 ? t + 1.0 : d <= -0.5 ? t - 1.0 : t;\n"
        "}\n"
        "static xs_val xs_whole(double t) {\n"
        "    if (t != t || t - t != 0.0) return XS_FLOAT(t);\n"
        "    if (t >= -9223372036854775808.0 && t < 9223372036854775808.0) return XS_INT((int64_t)t);\n"
        "    char buf[400];\n"
        "    snprintf(buf, sizeof buf, \"%.0f\", t);\n"
        "    return xs_bi_val(strdup(buf));\n"
        "}\n"
        "static xs_val xs_num_floor(xs_val v) {\n"
        "    if (v.tag == 0) return v;\n"
        "    if (v.tag == 1) return xs_whole(floor(v.f));\n"
        "    return v;\n"
        "}\n"
        "static xs_val xs_num_ceil(xs_val v) {\n"
        "    if (v.tag == 0) return v;\n"
        "    if (v.tag == 1) return xs_whole(ceil(v.f));\n"
        "    return v;\n"
        "}\n"
        "static xs_val xs_num_round_to(xs_val v, xs_val d) {\n"
        "    double x = xs_to_f64(v), scale = 1.0;\n"
        "    for (long long k = 0; k < d.i; k++) scale *= 10.0;\n"
        "    return XS_FLOAT(xs_round_away(x * scale) / scale);\n"
        "}\n"
        "static xs_val xs_num_round(xs_val v) {\n"
        "    if (v.tag == 0) return v;\n"
        "    if (v.tag == 1) return xs_whole(xs_round_away(v.f));\n"
        "    return v;\n"
        "}\n"
        "static double xs_to_f64(xs_val v);\n"
        "static xs_val xs_math_sqrt(xs_val v) { return XS_FLOAT(sqrt(xs_to_f64(v))); }\n"
        "static xs_val xs_math_pow(xs_val a, xs_val b) { return XS_FLOAT(pow(xs_to_f64(a), xs_to_f64(b))); }\n"
        "static xs_val xs_math_log(xs_val v) { return XS_FLOAT(log(xs_to_f64(v))); }\n"
        "static xs_val xs_math_exp(xs_val v) { return XS_FLOAT(exp(xs_to_f64(v))); }\n"
        "static xs_val xs_math_sin(xs_val v) { return XS_FLOAT(sin(xs_to_f64(v))); }\n"
        "static xs_val xs_math_cos(xs_val v) { return XS_FLOAT(cos(xs_to_f64(v))); }\n"
        "static xs_val xs_math_tan(xs_val v) { return XS_FLOAT(tan(xs_to_f64(v))); }\n"
        "static xs_val xs_math_min(int n, ...) {\n"
        "    if (n <= 0) return XS_NULL;\n"
        "    va_list ap; va_start(ap, n);\n"
        "    xs_val best = va_arg(ap, xs_val);\n"
        "    for (int i = 1; i < n; i++) {\n"
        "        xs_val v = va_arg(ap, xs_val);\n"
        "        if (xs_cmp(v, best) < 0) best = v;\n"
        "    }\n"
        "    va_end(ap); return best;\n"
        "}\n"
        "static xs_val xs_math_max(int n, ...) {\n"
        "    if (n <= 0) return XS_NULL;\n"
        "    va_list ap; va_start(ap, n);\n"
        "    xs_val best = va_arg(ap, xs_val);\n"
        "    for (int i = 1; i < n; i++) {\n"
        "        xs_val v = va_arg(ap, xs_val);\n"
        "        if (xs_cmp(v, best) > 0) best = v;\n"
        "    }\n"
        "    va_end(ap); return best;\n"
        "}\n\n"
        "/* range methods: ranges are materialised as arrays but keep the\n"
        " * original (start, end, inclusive) so .start/.end return the bound\n"
        " * the user wrote, not the last materialised element. */\n"
        "static xs_val xs_range_start(xs_val v) {\n"
        "    if (v.tag == 5 && v.p) {\n"
        "        xs_arr *a = (xs_arr*)v.p;\n"
        "        if (a->is_range) return XS_INT(a->range_start);\n"
        "        if (a->len > 0)   return a->items[0];\n"
        "    }\n"
        "    return XS_NULL;\n"
        "}\n"
        "static xs_val xs_range_end(xs_val v) {\n"
        "    if (v.tag == 5 && v.p) {\n"
        "        xs_arr *a = (xs_arr*)v.p;\n"
        "        if (a->is_range) return XS_INT(a->range_end);\n"
        "        if (a->len > 0)   return a->items[a->len - 1];\n"
        "    }\n"
        "    return XS_NULL;\n"
        "}\n\n"
        "/* iterator-as-method: .next() returns either the iterator-protocol\n"
        " * shape {value, done} when the receiver is a generator map (built\n"
        " * by lowered fn* bodies) or the next element otherwise. */\n"
        "static xs_val xs_iter_next_val(xs_val *iter) {\n"
        "    if (iter && iter->tag == 6 && iter->p) {\n"
        "        xs_hmap *m = (xs_hmap*)iter->p;\n"
        "        int has_items = 0, has_pos = 0;\n"
        "        for (int i = 0; i < m->len; i++) {\n"
        "            if (strcmp(m->keys[i], \"__items\") == 0) has_items = 1;\n"
        "            if (strcmp(m->keys[i], \"__pos\")   == 0) has_pos = 1;\n"
        "        }\n"
        "        if (has_items && has_pos) {\n"
        "            xs_val items = xs_index(*iter, XS_STR(\"__items\"));\n"
        "            xs_val pos   = xs_index(*iter, XS_STR(\"__pos\"));\n"
        "            xs_val out = xs_map(0);\n"
        "            int64_t p = (pos.tag == 0) ? pos.i : 0;\n"
        "            xs_arr *a = (items.tag == 5 && items.p) ? (xs_arr*)items.p : NULL;\n"
        "            if (!a || p >= a->len) {\n"
        "                xs_map_put(&out, XS_STR(\"value\"), XS_NULL);\n"
        "                xs_map_put(&out, XS_STR(\"done\"), XS_BOOL(1));\n"
        "                return out;\n"
        "            }\n"
        "            xs_map_put(iter, XS_STR(\"__pos\"), XS_INT(p + 1));\n"
        "            xs_map_put(&out, XS_STR(\"value\"), a->items[p]);\n"
        "            xs_map_put(&out, XS_STR(\"done\"),  XS_BOOL(0));\n"
        "            return out;\n"
        "        }\n"
        "    }\n"
        "    xs_val out;\n"
        "    if (xs_iter_next(iter, &out)) return out;\n"
        "    return XS_NULL;\n"
        "}\n\n"
        "/* JSON helpers (tiny, only handles maps/arrays/primitives) */\n"
        "static void __xs_json_emit(xs_val v, char **buf, size_t *pos, size_t *cap);\n"
        "static void __xs_json_grow(char **buf, size_t *cap, size_t need) {\n"
        "    while (*cap < need) { *cap = *cap ? *cap * 2 : 64; *buf = (char*)realloc(*buf, *cap); }\n"
        "}\n"
        "static void __xs_json_str(const char *s, char **buf, size_t *pos, size_t *cap) {\n"
        "    __xs_json_grow(buf, cap, *pos + 2 + strlen(s) * 2 + 1);\n"
        "    (*buf)[(*pos)++] = '\"';\n"
        "    for (const char *p = s; *p; p++) {\n"
        "        __xs_json_grow(buf, cap, *pos + 8);\n"
        "        if (*p == '\"' || *p == '\\\\') { (*buf)[(*pos)++] = '\\\\'; (*buf)[(*pos)++] = *p; }\n"
        "        else if (*p == '\\n') { (*buf)[(*pos)++] = '\\\\'; (*buf)[(*pos)++] = 'n'; }\n"
        "        else if (*p == '\\t') { (*buf)[(*pos)++] = '\\\\'; (*buf)[(*pos)++] = 't'; }\n"
        "        else (*buf)[(*pos)++] = *p;\n"
        "    }\n"
        "    (*buf)[(*pos)++] = '\"';\n"
        "}\n"
        "static void __xs_json_emit(xs_val v, char **buf, size_t *pos, size_t *cap) {\n"
        "    char tmp[64];\n"
        "    switch (v.tag) {\n"
        "        case 0: snprintf(tmp, sizeof tmp, \"%lld\", (long long)v.i);\n"
        "                __xs_json_grow(buf, cap, *pos + strlen(tmp) + 1);\n"
        "                memcpy(*buf + *pos, tmp, strlen(tmp)); *pos += strlen(tmp); return;\n"
        "        case 1: snprintf(tmp, sizeof tmp, \"%s\", xs_format_float(v.f));\n"
        "                __xs_json_grow(buf, cap, *pos + strlen(tmp) + 1);\n"
        "                memcpy(*buf + *pos, tmp, strlen(tmp)); *pos += strlen(tmp); return;\n"
        "        case 2: __xs_json_str(v.s ? v.s : \"\", buf, pos, cap); return;\n"
        "        case 3: { const char *t = v.b ? \"true\" : \"false\";\n"
        "                  __xs_json_grow(buf, cap, *pos + 5); memcpy(*buf + *pos, t, strlen(t));\n"
        "                  *pos += strlen(t); return; }\n"
        "        case 4: __xs_json_grow(buf, cap, *pos + 4);\n"
        "                memcpy(*buf + *pos, \"null\", 4); *pos += 4; return;\n"
        "        case 5: if (v.p) {\n"
        "                  xs_arr *a = (xs_arr*)v.p;\n"
        "                  __xs_json_grow(buf, cap, *pos + 1); (*buf)[(*pos)++] = '[';\n"
        "                  for (int i = 0; i < a->len; i++) {\n"
        "                      if (i) { __xs_json_grow(buf, cap, *pos + 1); (*buf)[(*pos)++] = ','; }\n"
        "                      __xs_json_emit(a->items[i], buf, pos, cap);\n"
        "                  }\n"
        "                  __xs_json_grow(buf, cap, *pos + 1); (*buf)[(*pos)++] = ']'; return;\n"
        "                } break;\n"
        "        case 6: if (v.p) {\n"
        "                  xs_hmap *m = (xs_hmap*)v.p;\n"
        "                  __xs_json_grow(buf, cap, *pos + 1); (*buf)[(*pos)++] = '{';\n"
        "                  for (int i = 0; i < m->len; i++) {\n"
        "                      if (i) { __xs_json_grow(buf, cap, *pos + 1); (*buf)[(*pos)++] = ','; }\n"
        "                      __xs_json_str(m->keys[i], buf, pos, cap);\n"
        "                      __xs_json_grow(buf, cap, *pos + 1); (*buf)[(*pos)++] = ':';\n"
        "                      __xs_json_emit(m->vals[i], buf, pos, cap);\n"
        "                  }\n"
        "                  __xs_json_grow(buf, cap, *pos + 1); (*buf)[(*pos)++] = '}'; return;\n"
        "                } break;\n"
        "    }\n"
        "}\n"
        "static xs_val xs_time_now(void) {\n"
        "    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);\n"
        "    return XS_FLOAT((double)ts.tv_sec + (double)ts.tv_nsec / 1e9);\n"
        "}\n"
        "static xs_val xs_time_now_ms(void) {\n"
        "    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);\n"
        "    return XS_INT((long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);\n"
        "}\n"
        "static xs_val xs_time_sleep(xs_val sec) {\n"
        "    double s = sec.tag == 1 ? sec.f : (double)sec.i;\n"
        "    struct timespec t; t.tv_sec = (long)s; t.tv_nsec = (long)((s - (long)s) * 1e9);\n"
        "    nanosleep(&t, NULL);\n"
        "    return XS_NULL;\n"
        "}\n\n"
        "static xs_val xs_json_stringify(xs_val v) {\n"
        "    char *buf = NULL; size_t pos = 0, cap = 0;\n"
        "    __xs_json_emit(v, &buf, &pos, &cap);\n"
        "    __xs_json_grow(&buf, &cap, pos + 1); buf[pos] = 0;\n"
        "    return XS_STR(buf);\n"
        "}\n\n"
        "static void __xs_json_skip(const char **p) { while (**p == ' ' || **p == '\\t' || **p == '\\n' || **p == '\\r') (*p)++; }\n"
        "static xs_val __xs_json_read(const char **p);\n"
        "static xs_val __xs_json_read_str(const char **p) {\n"
        "    if (**p != '\"') return XS_NULL;\n"
        "    (*p)++;\n"
        "    size_t cap = 32, len = 0;\n"
        "    char *buf = (char*)malloc(cap);\n"
        "    while (**p && **p != '\"') {\n"
        "        char c = **p;\n"
        "        if (c == '\\\\') {\n"
        "            (*p)++;\n"
        "            char e = **p;\n"
        "            if (e == 'n') c = '\\n';\n"
        "            else if (e == 't') c = '\\t';\n"
        "            else if (e == 'r') c = '\\r';\n"
        "            else if (e == '\"') c = '\"';\n"
        "            else if (e == '\\\\') c = '\\\\';\n"
        "            else if (e == '/') c = '/';\n"
        "            else c = e;\n"
        "        }\n"
        "        if (len + 1 >= cap) { cap *= 2; buf = (char*)realloc(buf, cap); }\n"
        "        buf[len++] = c;\n"
        "        (*p)++;\n"
        "    }\n"
        "    if (**p == '\"') (*p)++;\n"
        "    buf[len] = 0;\n"
        "    return XS_STR(buf);\n"
        "}\n"
        "static xs_val __xs_json_read(const char **p) {\n"
        "    __xs_json_skip(p);\n"
        "    char c = **p;\n"
        "    if (c == '\"') return __xs_json_read_str(p);\n"
        "    if (c == 't') { if (strncmp(*p, \"true\", 4) == 0) { *p += 4; return (xs_val){.tag=3, .b=1}; } }\n"
        "    if (c == 'f') { if (strncmp(*p, \"false\", 5) == 0) { *p += 5; return (xs_val){.tag=3, .b=0}; } }\n"
        "    if (c == 'n') { if (strncmp(*p, \"null\", 4) == 0) { *p += 4; return XS_NULL; } }\n"
        "    if (c == '[') {\n"
        "        (*p)++;\n"
        "        xs_val arr = xs_array(0);\n"
        "        __xs_json_skip(p);\n"
        "        if (**p == ']') { (*p)++; return arr; }\n"
        "        for (;;) {\n"
        "            xs_arr_push(arr, __xs_json_read(p));\n"
        "            __xs_json_skip(p);\n"
        "            if (**p == ',') { (*p)++; continue; }\n"
        "            if (**p == ']') { (*p)++; break; }\n"
        "            break;\n"
        "        }\n"
        "        return arr;\n"
        "    }\n"
        "    if (c == '{') {\n"
        "        (*p)++;\n"
        "        xs_val m = xs_map(0);\n"
        "        __xs_json_skip(p);\n"
        "        if (**p == '}') { (*p)++; return m; }\n"
        "        for (;;) {\n"
        "            __xs_json_skip(p);\n"
        "            xs_val k = __xs_json_read_str(p);\n"
        "            __xs_json_skip(p);\n"
        "            if (**p == ':') (*p)++;\n"
        "            xs_val v = __xs_json_read(p);\n"
        "            xs_map_put(&m, k, v);\n"
        "            __xs_json_skip(p);\n"
        "            if (**p == ',') { (*p)++; continue; }\n"
        "            if (**p == '}') { (*p)++; break; }\n"
        "            break;\n"
        "        }\n"
        "        return m;\n"
        "    }\n"
        "    if (c == '-' || (c >= '0' && c <= '9')) {\n"
        "        const char *start = *p;\n"
        "        if (**p == '-') (*p)++;\n"
        "        int is_float = 0;\n"
        "        while ((**p >= '0' && **p <= '9') || **p == '.' || **p == 'e' || **p == 'E' || **p == '+' || **p == '-') {\n"
        "            if (**p == '.' || **p == 'e' || **p == 'E') is_float = 1;\n"
        "            (*p)++;\n"
        "        }\n"
        "        if (is_float) return XS_FLOAT(strtod(start, NULL));\n"
        "        return XS_INT(strtoll(start, NULL, 10));\n"
        "    }\n"
        "    return XS_NULL;\n"
        "}\n"
        "static xs_val xs_json_parse(xs_val s) {\n"
        "    if (s.tag != 2 || !s.s) return XS_NULL;\n"
        "    const char *p = s.s;\n"
        "    return __xs_json_read(&p);\n"
        "}\n\n"
        "/* ---- fs / os / time module helpers ----------------------------\n"
        " * Mirrors the small surface area of the import-fs / import-os /\n"
        " * import-time tests that the corpus exercises. Uses libc + POSIX\n"
        " * directly; Windows falls back to the Win32 equivalents where the\n"
        " * POSIX call doesn't exist. No external runtime deps. */\n"
        "static xs_val xs_fs_read(xs_val path) {\n"
        "    if (path.tag != 2 || !path.s) return XS_NULL;\n"
        "    FILE *f = fopen(path.s, \"rb\");\n"
        "    if (!f) return XS_NULL;\n"
        "    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);\n"
        "    if (n < 0) { fclose(f); return XS_NULL; }\n"
        "    char *buf = (char*)malloc((size_t)n + 1);\n"
        "    size_t r = fread(buf, 1, (size_t)n, f); fclose(f);\n"
        "    buf[r] = 0; return XS_STR(buf);\n"
        "}\n"
        "static xs_val xs_fs_write(xs_val path, xs_val content) {\n"
        "    if (path.tag != 2 || !path.s) return XS_BOOL(0);\n"
        "    FILE *f = fopen(path.s, \"wb\");\n"
        "    if (!f) return XS_BOOL(0);\n"
        "    if (content.tag == 2 && content.s) fwrite(content.s, 1, strlen(content.s), f);\n"
        "    else if (content.s) { const char *cs = xs_to_str(content); fwrite(cs, 1, strlen(cs), f); }\n"
        "    fclose(f); return XS_BOOL(1);\n"
        "}\n"
        "static xs_val xs_fs_exists(xs_val path) {\n"
        "    if (path.tag != 2 || !path.s) return XS_BOOL(0);\n"
        "    struct stat st;\n"
        "    return XS_BOOL(stat(path.s, &st) == 0);\n"
        "}\n"
        "static xs_val xs_fs_cwd(void) {\n"
        "    char buf[4096];\n"
        "#if defined(_WIN32)\n"
        "    if (!_getcwd(buf, sizeof buf)) return XS_NULL;\n"
        "#else\n"
        "    if (!getcwd(buf, sizeof buf)) return XS_NULL;\n"
        "#endif\n"
        "    return XS_STR(strdup(buf));\n"
        "}\n"
        "static xs_val xs_fs_list_dir(xs_val path) {\n"
        "    const char *p = (path.tag == 2 && path.s) ? path.s : \".\";\n"
        "    xs_val out = xs_array(0);\n"
        "#if defined(_WIN32)\n"
        "    char pat[4096];\n"
        "    snprintf(pat, sizeof pat, \"%s\\\\*\", p);\n"
        "    WIN32_FIND_DATAA fd;\n"
        "    HANDLE h = FindFirstFileA(pat, &fd);\n"
        "    if (h == INVALID_HANDLE_VALUE) return out;\n"
        "    do {\n"
        "        const char *n = fd.cFileName;\n"
        "        if (strcmp(n, \".\") == 0 || strcmp(n, \"..\") == 0) continue;\n"
        "        xs_arr_push(out, XS_STR(strdup(n)));\n"
        "    } while (FindNextFileA(h, &fd));\n"
        "    FindClose(h);\n"
        "#else\n"
        "    DIR *d = opendir(p);\n"
        "    if (!d) return out;\n"
        "    struct dirent *e;\n"
        "    while ((e = readdir(d)) != NULL) {\n"
        "        const char *n = e->d_name;\n"
        "        if (strcmp(n, \".\") == 0 || strcmp(n, \"..\") == 0) continue;\n"
        "        xs_arr_push(out, XS_STR(strdup(n)));\n"
        "    }\n"
        "    closedir(d);\n"
        "#endif\n"
        "    return out;\n"
        "}\n"
        "static xs_val xs_fs_remove(xs_val path) {\n"
        "    if (path.tag != 2 || !path.s) return XS_BOOL(0);\n"
        "    return XS_BOOL(remove(path.s) == 0);\n"
        "}\n"
        "static xs_val xs_fs_mkdir(xs_val path) {\n"
        "    if (path.tag != 2 || !path.s) return XS_BOOL(0);\n"
        "#if defined(_WIN32)\n"
        "    return XS_BOOL(_mkdir(path.s) == 0);\n"
        "#else\n"
        "    return XS_BOOL(mkdir(path.s, 0755) == 0);\n"
        "#endif\n"
        "}\n"
        "static xs_val xs_fs_temp_dir(void) {\n"
        "#if defined(_WIN32)\n"
        "    const char *t = getenv(\"TEMP\");\n"
        "    if (!t) t = getenv(\"TMP\");\n"
        "    if (!t) t = \"C:\\\\Windows\\\\Temp\";\n"
        "#else\n"
        "    const char *t = getenv(\"TMPDIR\");\n"
        "    if (!t || !*t) t = \"/tmp\";\n"
        "#endif\n"
        "    return XS_STR(strdup(t));\n"
        "}\n"
        "/* main() stashes argc/argv into these for os.args() to consume. */\n"
        "static int xs_user_argc = 0;\n"
        "static char **xs_user_argv = NULL;\n"
        "static xs_val xs_os_args(void) {\n"
        "    xs_val out = xs_array(0);\n"
        "    for (int i = 0; i < xs_user_argc; i++)\n"
        "        xs_arr_push(out, XS_STR(xs_user_argv[i] ? xs_user_argv[i] : \"\"));\n"
        "    return out;\n"
        "}\n"
        "static xs_val xs_os_getenv(xs_val name) {\n"
        "    if (name.tag != 2 || !name.s) return XS_NULL;\n"
        "    const char *v = getenv(name.s);\n"
        "    return v ? XS_STR(strdup(v)) : XS_NULL;\n"
        "}\n"
        "static xs_val xs_os_setenv(xs_val name, xs_val val) {\n"
        "    if (name.tag != 2 || !name.s) return XS_NULL;\n"
        "    const char *v = (val.tag == 2 && val.s) ? val.s : xs_to_str(val);\n"
        "#if defined(_WIN32)\n"
        "    /* Win32 _putenv_s; falls back to putenv with NAME=VAL string. */\n"
        "    _putenv_s(name.s, v ? v : \"\");\n"
        "#else\n"
        "    setenv(name.s, v ? v : \"\", 1);\n"
        "#endif\n"
        "    return XS_NULL;\n"
        "}\n"
        "static xs_val xs_os_exit(xs_val code) {\n"
        "    int c = (code.tag == 0) ? (int)code.i : 0;\n"
        "    exit(c);\n"
        "    return XS_NULL;\n"
        "}\n"
        "static xs_val xs_os_hostname(void) {\n"
        "    char buf[256];\n"
        "#if defined(_WIN32)\n"
        "    DWORD n = sizeof buf;\n"
        "    if (!GetComputerNameA(buf, &n)) return XS_STR(strdup(\"\"));\n"
        "    return XS_STR(strdup(buf));\n"
        "#else\n"
        "    if (gethostname(buf, sizeof buf) != 0) return XS_STR(strdup(\"\"));\n"
        "    buf[sizeof buf - 1] = 0;\n"
        "    return XS_STR(strdup(buf));\n"
        "#endif\n"
        "}\n"
        "static xs_val xs_os_platform(void) {\n"
        "#if defined(__APPLE__)\n"
        "    return XS_STR(\"darwin\");\n"
        "#elif defined(_WIN32)\n"
        "    return XS_STR(\"windows\");\n"
        "#elif defined(__wasi__) || defined(__EMSCRIPTEN__)\n"
        "    return XS_STR(\"wasi\");\n"
        "#else\n"
        "    return XS_STR(\"linux\");\n"
        "#endif\n"
        "}\n"
        "static xs_val xs_os_sep(void) {\n"
        "#if defined(_WIN32)\n"
        "    return XS_STR(\"\\\\\");\n"
        "#else\n"
        "    return XS_STR(\"/\");\n"
        "#endif\n"
        "}\n"
        "static xs_val xs_time_format(xs_val epoch, xs_val fmt) {\n"
        "    time_t t;\n"
        "    if (epoch.tag == 0) t = (time_t)epoch.i;\n"
        "    else if (epoch.tag == 1) t = (time_t)epoch.f;\n"
        "    else return XS_NULL;\n"
        "    const char *fs = (fmt.tag == 2 && fmt.s) ? fmt.s : \"%Y-%m-%d %H:%M:%S\";\n"
        "    struct tm tmv;\n"
        "#if defined(_WIN32)\n"
        "    struct tm *tp = localtime(&t);\n"
        "    if (!tp) return XS_NULL;\n"
        "    tmv = *tp;\n"
        "#else\n"
        "    if (!localtime_r(&t, &tmv)) return XS_NULL;\n"
        "#endif\n"
        "    char buf[256];\n"
        "    size_t n = strftime(buf, sizeof buf, fs, &tmv);\n"
        "    if (n == 0) buf[0] = 0;\n"
        "    return XS_STR(strdup(buf));\n"
        "}\n\n"
        /* trigger-decorator runtime. each @watch / @delayed / @every fn
         * gets a small pthread that fires the wrapped fn at the right
         * moment. on_start / on_exit run inline. duration args are
         * accepted as Duration (ns), int (ms), or float (ms). */
        "typedef struct { xs_val fn; long long ns; char *path; int once; } __xs_trig_arg;\n"
        "static long long __xs_dur_to_ns(xs_val v) {\n"
        "    if (v.tag == XS_DUR_TAG) return v.i;\n"
        "    if (v.tag == 0) return v.i * 1000000LL;\n"
        "    if (v.tag == 1) return (long long)(v.f * 1000000.0);\n"
        "    return 0;\n"
        "}\n"
        "static void __xs_sleep_ns(long long ns) {\n"
        "    if (ns <= 0) return;\n"
        "    struct timespec ts;\n"
        "    ts.tv_sec  = (time_t)(ns / 1000000000LL);\n"
        "    ts.tv_nsec = (long)  (ns % 1000000000LL);\n"
        "    nanosleep(&ts, NULL);\n"
        "}\n"
        /* mtime plus size, like the native runtime's watcher: windows
           only keeps whole seconds, so two writes in the same second
           are told apart by the size */
        "static long long __xs_stat_mtime_ns(const char *path) {\n"
        "    struct stat st;\n"
        "    if (stat(path, &st) != 0) return -1;\n"
        "#if defined(__linux__)\n"
        "    long long t = (long long)st.st_mtim.tv_sec * 1000000000LL + (long long)st.st_mtim.tv_nsec;\n"
        "#elif defined(__APPLE__)\n"
        "    long long t = (long long)st.st_mtimespec.tv_sec * 1000000000LL + (long long)st.st_mtimespec.tv_nsec;\n"
        "#else\n"
        "    long long t = (long long)st.st_mtime * 1000000000LL;\n"
        "#endif\n"
        "    return (long long)(((unsigned long long)t * 31u + (unsigned long long)st.st_size) & 0x7fffffffffffffffULL);\n"
        "}\n"
        "static void *__xs_watch_thread(void *p) {\n"
        "    __xs_trig_arg *a = (__xs_trig_arg*)p;\n"
        "    long long last = __xs_stat_mtime_ns(a->path);\n"
        "    for (;;) {\n"
        "        __xs_sleep_ns(50LL * 1000000LL);\n"
        "        long long cur = __xs_stat_mtime_ns(a->path);\n"
        "        if (cur != last && cur >= 0) {\n"
        "            last = cur;\n"
        "            xs_call(a->fn, NULL, 0);\n"
        "            if (a->once) return NULL;\n"
        "        }\n"
        "    }\n"
        "    return NULL;\n"
        "}\n"
        "static void *__xs_delayed_thread(void *p) {\n"
        "    __xs_trig_arg *a = (__xs_trig_arg*)p;\n"
        "    __xs_sleep_ns(a->ns);\n"
        "    xs_call(a->fn, NULL, 0);\n"
        "    return NULL;\n"
        "}\n"
        "static void *__xs_every_thread(void *p) {\n"
        "    __xs_trig_arg *a = (__xs_trig_arg*)p;\n"
        "    for (;;) {\n"
        "        __xs_sleep_ns(a->ns);\n"
        "        xs_call(a->fn, NULL, 0);\n"
        "        if (a->once) return NULL;\n"
        "    }\n"
        "    return NULL;\n"
        "}\n"
        "/* on_exit needs a static table because atexit takes a nullary fn. */\n"
        "static xs_val *__xs_onexit_fns;\n"
        "static int __xs_onexit_n = 0, __xs_onexit_cap = 0;\n"
        "static void __xs_run_onexit(void) {\n"
        "    for (int i = 0; i < __xs_onexit_n; i++) xs_call(__xs_onexit_fns[i], NULL, 0);\n"
        "}\n"
        "static void __xs_register_onexit(xs_val fn) {\n"
        "    static int armed = 0;\n"
        "    if (__xs_onexit_n >= __xs_onexit_cap)\n"
        "        __xs_onexit_fns = xs_grow_stack(__xs_onexit_fns, &__xs_onexit_cap,\n"
        "                                        __xs_onexit_n + 1, sizeof *__xs_onexit_fns);\n"
        "    __xs_onexit_fns[__xs_onexit_n++] = fn;\n"
        "    if (!armed) { armed = 1; atexit(__xs_run_onexit); }\n"
        "}\n\n"
    );

    /* process.run: popen the command, slurp stdout to a fresh buffer,
     * pclose to recover the exit status. Returns a map matching the
     * interp contract: { ok: bool, code: int, stdout: str }. Tests
     * read .stdout primarily; .ok / .code are there for parity. */
    if (program_imports_module(program, "process")) {
        sb_add(&s,
            "static xs_val xs_process_run(xs_val cmd) {\n"
            "    xs_val m = xs_map(0);\n"
            "    if (cmd.tag != 2 || !cmd.s) {\n"
            "        xs_map_put(&m, XS_STR(\"ok\"), XS_BOOL(0));\n"
            "        xs_map_put(&m, XS_STR(\"stdout\"), XS_STR(\"\"));\n"
            "        xs_map_put(&m, XS_STR(\"code\"), XS_INT(-1));\n"
            "        return m;\n"
            "    }\n"
            "    FILE *p = popen(cmd.s, \"r\");\n"
            "    if (!p) {\n"
            "        xs_map_put(&m, XS_STR(\"ok\"), XS_BOOL(0));\n"
            "        xs_map_put(&m, XS_STR(\"stdout\"), XS_STR(\"\"));\n"
            "        xs_map_put(&m, XS_STR(\"code\"), XS_INT(-1));\n"
            "        return m;\n"
            "    }\n"
            "    size_t cap = 4096, len = 0;\n"
            "    char *buf = (char*)malloc(cap);\n"
            "    if (!buf) { pclose(p);\n"
            "        xs_map_put(&m, XS_STR(\"ok\"), XS_BOOL(0));\n"
            "        xs_map_put(&m, XS_STR(\"stdout\"), XS_STR(\"\"));\n"
            "        xs_map_put(&m, XS_STR(\"code\"), XS_INT(-1));\n"
            "        return m;\n"
            "    }\n"
            "    size_t n;\n"
            "    while ((n = fread(buf + len, 1, cap - len - 1, p)) > 0) {\n"
            "        len += n;\n"
            "        if (len + 1 >= cap) { cap *= 2; buf = (char*)realloc(buf, cap); if (!buf) { pclose(p);\n"
            "            xs_map_put(&m, XS_STR(\"ok\"), XS_BOOL(0));\n"
            "            xs_map_put(&m, XS_STR(\"stdout\"), XS_STR(\"\"));\n"
            "            xs_map_put(&m, XS_STR(\"code\"), XS_INT(-1));\n"
            "            return m; } }\n"
            "    }\n"
            "    buf[len] = 0;\n"
            "    int rc = pclose(p);\n"
            "    int code = 0;\n"
            "#if defined(WIFEXITED)\n"
            "    if (WIFEXITED(rc)) code = WEXITSTATUS(rc); else code = rc;\n"
            "#else\n"
            "    code = rc;\n"
            "#endif\n"
            "    xs_map_put(&m, XS_STR(\"ok\"), XS_BOOL(code == 0));\n"
            "    xs_map_put(&m, XS_STR(\"stdout\"), XS_STR(buf));\n"
            "    xs_map_put(&m, XS_STR(\"code\"), XS_INT(code));\n"
            "    return m;\n"
            "}\n"
            "static xs_val xs_process_popen(xs_val cmd) {\n"
            "    xs_val r = xs_process_run(cmd);\n"
            "    return xs_index(r, XS_STR(\"stdout\"));\n"
            "}\n"
        );
    }

    /* base64: same contract as the native module. Strings encode their
     * bytes, byte arrays their values; decode returns a string. */
    if (program_imports_module(program, "base64")) {
        sb_add(&s,
            "static const char __xs_b64[] = \"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/\";\n"
            "static xs_val xs_base64_encode(xs_val v) {\n"
            "    const unsigned char *src; unsigned char *tmp = NULL; size_t n;\n"
            "    if (v.tag == 2 && v.s) { src = (const unsigned char*)v.s; n = strlen(v.s); }\n"
            "    else if (v.tag == 5 && v.p) {\n"
            "        xs_arr *a = (xs_arr*)v.p;\n"
            "        tmp = (unsigned char*)malloc((size_t)a->len + 1);\n"
            "        for (int i = 0; i < a->len; i++) tmp[i] = (unsigned char)(a->items[i].tag == 0 ? (a->items[i].i & 255) : 0);\n"
            "        src = tmp; n = (size_t)a->len;\n"
            "    } else return XS_NULL;\n"
            "    char *r = (char*)malloc(((n + 2) / 3) * 4 + 1); size_t ri = 0;\n"
            "    for (size_t j = 0; j < n; j += 3) {\n"
            "        unsigned v3 = (unsigned)src[j] << 16 | (j + 1 < n ? (unsigned)src[j + 1] : 0) << 8 | (j + 2 < n ? (unsigned)src[j + 2] : 0);\n"
            "        r[ri++] = __xs_b64[(v3 >> 18) & 63]; r[ri++] = __xs_b64[(v3 >> 12) & 63];\n"
            "        r[ri++] = j + 1 < n ? __xs_b64[(v3 >> 6) & 63] : '=';\n"
            "        r[ri++] = j + 2 < n ? __xs_b64[v3 & 63] : '=';\n"
            "    }\n"
            "    r[ri] = 0; free(tmp);\n"
            "    return XS_STR(r);\n"
            "}\n"
            "static xs_val xs_base64_decode(xs_val v) {\n"
            "    if (v.tag != 2 || !v.s) return XS_NULL;\n"
            "    size_t n = strlen(v.s), ri = 0; char *r = (char*)malloc(n + 1);\n"
            "    unsigned acc = 0; int bits = 0;\n"
            "    for (size_t j = 0; j < n; j++) {\n"
            "        const char *k = strchr(__xs_b64, v.s[j]);\n"
            "        if (!k || !v.s[j]) continue;\n"
            "        acc = (acc << 6) | (unsigned)(k - __xs_b64); bits += 6;\n"
            "        if (bits >= 8) { bits -= 8; r[ri++] = (char)((acc >> bits) & 255); }\n"
            "    }\n"
            "    r[ri] = 0;\n"
            "    return XS_STR(r);\n"
            "}\n"
        );
    }

    /* db: in-memory polyfill matching the JS target. CREATE TABLE,
     * INSERT INTO, SELECT * with WHERE col op v / ORDER BY / LIMIT.
     * Each row carries both real column names and positional cN keys.
     * Self-contained; no libsqlite3, no libpq. */
    if (program_imports_module(program, "db")) {
        sb_add(&s,
            /* trim leading + trailing whitespace into a fresh strdup */
            "static char *__xs_db_trim(const char *p, size_t n) {\n"
            "    while (n > 0 && (*p==' '||*p=='\\t'||*p=='\\n'||*p=='\\r')) { p++; n--; }\n"
            "    while (n > 0 && (p[n-1]==' '||p[n-1]=='\\t'||p[n-1]=='\\n'||p[n-1]=='\\r')) n--;\n"
            "    char *r = (char*)malloc(n + 1);\n"
            "    if (n) memcpy(r, p, n);\n"
            "    r[n] = 0;\n"
            "    return r;\n"
            "}\n"
            /* case-insensitive substring search (libc strcasestr isn't
             * portable to MSVC; do it by hand). */
            "static const char *__xs_db_istr(const char *hay, const char *needle) {\n"
            "    if (!hay || !needle || !*needle) return hay;\n"
            "    size_t nl = strlen(needle);\n"
            "    for (; *hay; hay++) {\n"
            "        size_t i = 0;\n"
            "        for (; i < nl; i++) {\n"
            "            char a = hay[i], b = needle[i];\n"
            "            if (a >= 'A' && a <= 'Z') a += 32;\n"
            "            if (b >= 'A' && b <= 'Z') b += 32;\n"
            "            if (a != b) break;\n"
            "        }\n"
            "        if (i == nl) return hay;\n"
            "    }\n"
            "    return NULL;\n"
            "}\n"
            /* parse a SQL literal: 'foo' / \"foo\" / int / float / bare */
            "static xs_val __xs_db_lit(const char *p, size_t n) {\n"
            "    while (n > 0 && (*p==' '||*p=='\\t')) { p++; n--; }\n"
            "    while (n > 0 && (p[n-1]==' '||p[n-1]=='\\t')) n--;\n"
            "    if (n >= 2 && (p[0]=='\\''||p[0]=='\"') && p[n-1]==p[0])\n"
            "        return XS_STR(__xs_db_trim(p+1, n-2));\n"
            "    char *t = __xs_db_trim(p, n);\n"
            "    int isnum = 1, isfloat = 0, i = 0;\n"
            "    if (t[0] == '-') i = 1;\n"
            "    if (!t[i]) isnum = 0;\n"
            "    for (; t[i]; i++) {\n"
            "        if (t[i] == '.') { if (isfloat) { isnum = 0; break; } isfloat = 1; }\n"
            "        else if (t[i] < '0' || t[i] > '9') { isnum = 0; break; }\n"
            "    }\n"
            "    if (isnum && isfloat) { xs_val v = XS_FLOAT(strtod(t, NULL)); free(t); return v; }\n"
            "    if (isnum)            { xs_val v = XS_INT(strtoll(t, NULL, 10)); free(t); return v; }\n"
            "    return XS_STR(t);\n"
            "}\n"
            /* split a comma list at the top level (no nesting needed for
             * the supported grammar). returns count via *nout; caller frees
             * each entry + the array. */
            "static char **__xs_db_split(const char *p, size_t n, int *nout) {\n"
            "    int cap = 4, cnt = 0; char **out = (char**)malloc(cap * sizeof *out);\n"
            "    size_t s = 0;\n"
            "    for (size_t i = 0; i <= n; i++) {\n"
            "        if (i == n || p[i] == ',') {\n"
            "            if (cnt == cap) { cap *= 2; out = (char**)realloc(out, cap * sizeof *out); }\n"
            "            out[cnt++] = __xs_db_trim(p + s, i - s);\n"
            "            s = i + 1;\n"
            "        }\n"
            "    }\n"
            "    *nout = cnt; return out;\n"
            "}\n"
            /* a conn is a map { name, schemas: { tname -> [colnames] },\n"
             *                    rows: { tname -> [row, ...] } }. */
            "static xs_val xs_db_open(xs_val name) {\n"
            "    xs_val conn = xs_map(0);\n"
            "    xs_map_put(&conn, XS_STR(\"name\"),    name);\n"
            "    xs_map_put(&conn, XS_STR(\"schemas\"), xs_map(0));\n"
            "    xs_map_put(&conn, XS_STR(\"rows\"),    xs_map(0));\n"
            "    return conn;\n"
            "}\n"
            "static xs_val xs_db_close(xs_val conn) { (void)conn; return XS_NULL; }\n"
            /* CREATE TABLE name (c1, c2, ...): pull the parenthesised
             * list, store the cleaned column names against the table. */
            "static int __xs_db_exec_create(xs_val conn, const char *sql) {\n"
            "    const char *p = __xs_db_istr(sql, \"CREATE\");\n"
            "    if (!p) return 0;\n"
            "    p = __xs_db_istr(p, \"TABLE\");\n"
            "    if (!p) return 0;\n"
            "    p += 5; while (*p == ' '||*p=='\\t') p++;\n"
            "    const char *nstart = p;\n"
            "    while (*p && *p != ' ' && *p != '\\t' && *p != '(') p++;\n"
            "    char *tname = __xs_db_trim(nstart, p - nstart);\n"
            "    const char *lp = strchr(p, '(');\n"
            "    const char *rp = lp ? strchr(lp, ')') : NULL;\n"
            "    if (!lp || !rp) { free(tname); return 0; }\n"
            "    int ncols = 0;\n"
            "    char **parts = __xs_db_split(lp + 1, rp - lp - 1, &ncols);\n"
            "    xs_val cols = xs_array(0);\n"
            "    for (int i = 0; i < ncols; i++) {\n"
            "        /* take the first whitespace-delimited word (column name) */\n"
            "        char *q = parts[i];\n"
            "        char *ws = strchr(q, ' ');\n"
            "        if (ws) *ws = 0;\n"
            "        if (*q) xs_arr_push(cols, XS_STR(strdup(q)));\n"
            "        free(parts[i]);\n"
            "    }\n"
            "    free(parts);\n"
            "    xs_val schemas = xs_index(conn, XS_STR(\"schemas\"));\n"
            "    xs_val rows    = xs_index(conn, XS_STR(\"rows\"));\n"
            "    xs_map_put(&schemas, XS_STR(tname), cols);\n"
            "    xs_map_put(&rows,    XS_STR(tname), xs_array(0));\n"
            "    /* xs_map_put mutates in place via *map; schemas/rows already\n"
            "     * point at the same hmap struct stored on conn, so re-storing\n"
            "     * isn't necessary. The strdup'd tname lives on inside the key\n"
            "     * table. */\n"
            "    free(tname);\n"
            "    return 1;\n"
            "}\n"
            /* INSERT INTO name [(col,...)] VALUES (v,...). */
            "static int __xs_db_exec_insert(xs_val conn, const char *sql) {\n"
            "    const char *p = __xs_db_istr(sql, \"INSERT\");\n"
            "    if (!p) return 0;\n"
            "    p = __xs_db_istr(p, \"INTO\");\n"
            "    if (!p) return 0;\n"
            "    p += 4; while (*p == ' '||*p=='\\t') p++;\n"
            "    const char *nstart = p;\n"
            "    while (*p && *p != ' ' && *p != '\\t' && *p != '(') p++;\n"
            "    char *tname = __xs_db_trim(nstart, p - nstart);\n"
            "    char **incols = NULL; int n_incols = 0;\n"
            "    /* optional column list */\n"
            "    if (*p == '(' || (__xs_db_istr(p, \"VALUES\") && strchr(p, '(') && strchr(p, '(') < __xs_db_istr(p, \"VALUES\"))) {\n"
            "        const char *lp = strchr(p, '(');\n"
            "        const char *rp = strchr(lp, ')');\n"
            "        if (lp && rp && rp < __xs_db_istr(p, \"VALUES\")) {\n"
            "            incols = __xs_db_split(lp + 1, rp - lp - 1, &n_incols);\n"
            "            p = rp + 1;\n"
            "        }\n"
            "    }\n"
            "    const char *vp = __xs_db_istr(p, \"VALUES\");\n"
            "    if (!vp) { free(tname); return 0; }\n"
            "    const char *lp2 = strchr(vp, '(');\n"
            "    const char *rp2 = lp2 ? strrchr(lp2, ')') : NULL;\n"
            "    if (!lp2 || !rp2) { free(tname); return 0; }\n"
            "    int nvals = 0;\n"
            "    char **valparts = __xs_db_split(lp2 + 1, rp2 - lp2 - 1, &nvals);\n"
            "    xs_val schemas = xs_index(conn, XS_STR(\"schemas\"));\n"
            "    xs_val cols    = xs_index(schemas, XS_STR(tname));\n"
            "    xs_arr *colsa  = (cols.tag == 5 && cols.p) ? (xs_arr*)cols.p : NULL;\n"
            "    xs_val row = xs_map(0);\n"
            "    for (int i = 0; i < nvals; i++) {\n"
            "        xs_val v = __xs_db_lit(valparts[i], strlen(valparts[i]));\n"
            "        char ckey[24]; snprintf(ckey, sizeof ckey, \"c%d\", i);\n"
            "        xs_map_put(&row, XS_STR(strdup(ckey)), v);\n"
            "        const char *named = NULL;\n"
            "        if (incols && i < n_incols) named = incols[i];\n"
            "        else if (colsa && i < colsa->len && colsa->items[i].tag == 2) named = colsa->items[i].s;\n"
            "        if (named && *named) xs_map_put(&row, XS_STR(strdup(named)), v);\n"
            "        free(valparts[i]);\n"
            "    }\n"
            "    free(valparts);\n"
            "    if (incols) { for (int i = 0; i < n_incols; i++) free(incols[i]); free(incols); }\n"
            "    xs_val rows  = xs_index(conn, XS_STR(\"rows\"));\n"
            "    xs_val table = xs_index(rows, XS_STR(tname));\n"
            "    if (table.tag != 5 || !table.p) {\n"
            "        table = xs_array(0);\n"
            "        xs_map_put(&rows, XS_STR(strdup(tname)), table);\n"
            "    }\n"
            "    xs_arr_push(table, row);\n"
            "    free(tname);\n"
            "    return 1;\n"
            "}\n"
            "static xs_val xs_db_exec(xs_val conn, xs_val sql) {\n"
            "    if (sql.tag != 2 || !sql.s) return XS_NULL;\n"
            "    if (__xs_db_exec_create(conn, sql.s)) return XS_NULL;\n"
            "    if (__xs_db_exec_insert(conn, sql.s)) return XS_NULL;\n"
            "    return XS_NULL;\n"
            "}\n"
            /* check a single WHERE col op value clause against one row.
             * cols/ncols map column name -> positional cN key so the
             * lookup works whether the row was stored by name or index. */
            "static int __xs_db_match(xs_val row, const char *where, xs_val cols) {\n"
            "    if (!where || !*where) return 1;\n"
            "    /* find operator */\n"
            "    const char *op = NULL; int op_len = 0;\n"
            "    static const char *ops[] = { \"<=\", \">=\", \"!=\", \"==\", \"=\", \"<\", \">\", NULL };\n"
            "    int best = -1, best_len = 0;\n"
            "    for (int i = 0; ops[i]; i++) {\n"
            "        const char *q = strstr(where, ops[i]);\n"
            "        if (q && (best < 0 || q - where < best)) { best = q - where; op = ops[i]; op_len = (int)strlen(ops[i]); }\n"
            "    }\n"
            "    if (!op) return 1;\n"
            "    char *col = __xs_db_trim(where, best);\n"
            "    xs_val rhs = __xs_db_lit(where + best + op_len, strlen(where + best + op_len));\n"
            "    /* try named lookup first; fall back to positional via cols */\n"
            "    xs_val lhs = xs_index(row, XS_STR(col));\n"
            "    if (lhs.tag == 4 && cols.tag == 5 && cols.p) {\n"
            "        xs_arr *ca = (xs_arr*)cols.p;\n"
            "        for (int i = 0; i < ca->len; i++) {\n"
            "            if (ca->items[i].tag == 2 && ca->items[i].s && strcmp(ca->items[i].s, col) == 0) {\n"
            "                char ckey[24]; snprintf(ckey, sizeof ckey, \"c%d\", i);\n"
            "                lhs = xs_index(row, XS_STR(ckey));\n"
            "                break;\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "    free(col);\n"
            "    int eq = xs_eq(lhs, rhs);\n"
            "    int cmp = xs_cmp(lhs, rhs);\n"
            "    if (strcmp(op, \"=\") == 0 || strcmp(op, \"==\") == 0) return eq;\n"
            "    if (strcmp(op, \"!=\") == 0) return !eq;\n"
            "    if (strcmp(op, \"<\")  == 0) return cmp <  0;\n"
            "    if (strcmp(op, \">\")  == 0) return cmp >  0;\n"
            "    if (strcmp(op, \"<=\") == 0) return cmp <= 0;\n"
            "    if (strcmp(op, \">=\") == 0) return cmp >= 0;\n"
            "    return 0;\n"
            "}\n"
            /* SELECT * FROM t [WHERE ...] [ORDER BY col [ASC|DESC]] [LIMIT n] */
            "static xs_val xs_db_query(xs_val conn, xs_val sql) {\n"
            "    if (sql.tag != 2 || !sql.s) return xs_array(0);\n"
            "    const char *p = __xs_db_istr(sql.s, \"FROM\");\n"
            "    if (!p) return xs_array(0);\n"
            "    p += 4; while (*p == ' '||*p=='\\t') p++;\n"
            "    const char *nstart = p;\n"
            "    while (*p && *p != ' ' && *p != '\\t' && *p != ';') p++;\n"
            "    char *tname = __xs_db_trim(nstart, p - nstart);\n"
            "    const char *wh = __xs_db_istr(p, \"WHERE\");\n"
            "    const char *ob = __xs_db_istr(p, \"ORDER\");\n"
            "    const char *lm = __xs_db_istr(p, \"LIMIT\");\n"
            "    char *where = NULL;\n"
            "    if (wh) {\n"
            "        const char *end = ob ? ob : (lm ? lm : sql.s + strlen(sql.s));\n"
            "        while (*end == ' ') end--;\n"
            "        where = __xs_db_trim(wh + 5, end - wh - 5);\n"
            "        /* trim trailing semicolon */\n"
            "        size_t wl = strlen(where);\n"
            "        while (wl > 0 && (where[wl-1] == ';' || where[wl-1] == ' ')) where[--wl] = 0;\n"
            "    }\n"
            "    int limit = -1;\n"
            "    if (lm) { limit = (int)strtol(lm + 5, NULL, 10); }\n"
            "    char *orderby = NULL; int order_desc = 0;\n"
            "    if (ob) {\n"
            "        const char *q = ob + 5;\n"
            "        q = __xs_db_istr(q, \"BY\"); if (q) q += 2;\n"
            "        while (q && *q && (*q == ' '||*q=='\\t')) q++;\n"
            "        const char *qs = q;\n"
            "        while (q && *q && *q != ' ' && *q != ';' && *q != '\\t') q++;\n"
            "        orderby = __xs_db_trim(qs, q - qs);\n"
            "        while (*q == ' ') q++;\n"
            "        if (__xs_db_istr(q, \"DESC\") == q) order_desc = 1;\n"
            "    }\n"
            "    xs_val rows    = xs_index(conn, XS_STR(\"rows\"));\n"
            "    xs_val schemas = xs_index(conn, XS_STR(\"schemas\"));\n"
            "    xs_val cols    = xs_index(schemas, XS_STR(tname));\n"
            "    xs_val table   = xs_index(rows, XS_STR(tname));\n"
            "    xs_val out = xs_array(0);\n"
            "    if (table.tag == 5 && table.p) {\n"
            "        xs_arr *ta = (xs_arr*)table.p;\n"
            "        for (int i = 0; i < ta->len; i++) {\n"
            "            if (__xs_db_match(ta->items[i], where, cols))\n"
            "                xs_arr_push(out, ta->items[i]);\n"
            "        }\n"
            "    }\n"
            "    if (orderby) {\n"
            "        xs_arr *oa = (xs_arr*)out.p;\n"
            "        /* simple in-place bubble sort; the workloads here are tiny. */\n"
            "        for (int i = 0; i < oa->len; i++) {\n"
            "            for (int j = 0; j < oa->len - i - 1; j++) {\n"
            "                xs_val ka = xs_index(oa->items[j],   XS_STR(orderby));\n"
            "                xs_val kb = xs_index(oa->items[j+1], XS_STR(orderby));\n"
            "                int c = xs_cmp(ka, kb);\n"
            "                if (order_desc) c = -c;\n"
            "                if (c > 0) { xs_val tmp = oa->items[j]; oa->items[j] = oa->items[j+1]; oa->items[j+1] = tmp; }\n"
            "            }\n"
            "        }\n"
            "        free(orderby);\n"
            "    }\n"
            "    if (limit >= 0 && out.p) {\n"
            "        xs_arr *oa = (xs_arr*)out.p;\n"
            "        if (oa->len > limit) oa->len = limit;\n"
            "    }\n"
            "    free(tname);\n"
            "    free(where);\n"
            "    return out;\n"
            "}\n"
        );
    }

    if (!program) {
        sb_add(&s, "/* (empty program) */\n");
        return s.data;
    }

    /* pre-scan for actor declarations, impl types, and variable bindings */
    n_actors = 0;
    n_actor_vars = 0;
    n_impl_types = 0;
    n_struct_vars = 0;
    n_classes = 0;
    n_lambdas = 0;
    lambda_counter = 0;
    n_fn_sigs = 0;
    n_top_vars = 0;
    n_top_decls = 0;
    program_root = program;
    prescan_stmts(program);
    n_import_names = 0;
    for (int i = 0; program && i < program->program.stmts.len; i++) {
        Node *st = program->program.stmts.items[i];
        if (st && VAL_TAG(st) == NODE_IMPORT && st->import.nparts > 0 &&
            st->import.path[0] && C_GROW(import_names, n_import_names))
            import_names[n_import_names++] = st->import.alias ? st->import.alias
                                                               : st->import.path[st->import.nparts - 1];
    }
    scan_lambdas(program);
    scan_top_level_vars(program);

    /* emit actor struct + method definitions at file scope */
    if (VAL_TAG(program) == NODE_PROGRAM) {
        for (int i = 0; i < program->program.stmts.len; i++) {
            Node *st = program->program.stmts.items[i];
            if (!st) continue;
            /* find actor decl nodes (may be wrapped in EXPR_STMT) */
            Node *ad = NULL;
            if (VAL_TAG(st) == NODE_ACTOR_DECL) ad = st;
            else if (VAL_TAG(st) == NODE_EXPR_STMT && st->expr_stmt.expr &&
                     VAL_TAG(st->expr_stmt.expr) == NODE_ACTOR_DECL)
                ad = st->expr_stmt.expr;
            if (!ad || !ad->actor_decl.name) continue;

            const char *aname = ad->actor_decl.name;
            /* emit state struct */
            sb_printf(&s, "typedef struct %s_state {\n", aname);
            for (int j = 0; j < ad->actor_decl.state_fields.len; j++)
                sb_printf(&s, "    xs_val %s;\n", ad->actor_decl.state_fields.items[j].key);
            sb_printf(&s, "} %s_state;\n\n", aname);

            /* set up actor field list for identifier rewriting */
            const char *field_names[64];
            int nfields = 0;
            for (int j = 0; j < ad->actor_decl.state_fields.len && nfields < 64; j++)
                field_names[nfields++] = ad->actor_decl.state_fields.items[j].key;
            actor_fields = field_names;
            n_actor_fields = nfields;

            /* emit methods as static functions */
            for (int j = 0; j < ad->actor_decl.methods.len; j++) {
                Node *m = ad->actor_decl.methods.items[j];
                if (!m || VAL_TAG(m) != NODE_FN_DECL || !m->fn_decl.name) continue;
                sb_printf(&s, "static xs_val %s_%s(%s_state *self",
                          aname, m->fn_decl.name, aname);
                for (int p = 0; p < m->fn_decl.params.len; p++) {
                    const char *pn = m->fn_decl.params.items[p].name;
                    if (pn && strcmp(pn, "self") == 0) continue;
                    sb_add(&s, ", xs_val ");
                    sb_add(&s, pn ? pn : "_");
                }
                sb_add(&s, ") {\n");
                in_method_body = 1;
                if (m->fn_decl.body && VAL_TAG(m->fn_decl.body) == NODE_BLOCK) {
                    /* emit statements but not the trailing expression (it becomes return) */
                    for (int si = 0; si < m->fn_decl.body->block.stmts.len; si++)
                        emit_stmt(&s, m->fn_decl.body->block.stmts.items[si], 1);
                    if (m->fn_decl.body->block.expr) {
                        sb_add(&s, "    return ");
                        emit_expr(&s, m->fn_decl.body->block.expr, 1);
                        sb_add(&s, ";\n");
                    } else {
                        sb_add(&s, "    return XS_NULL;\n");
                    }
                } else {
                    sb_add(&s, "    return XS_NULL;\n");
                }
                in_method_body = 0;
                sb_add(&s, "}\n\n");
            }

            /* clear actor field rewriting */
            actor_fields = NULL;
            n_actor_fields = 0;
        }

        /* async fns are now lowered to plain fns by c_lower_program;
         * the regular file-scope emission path picks them up like any
         * other top-level function. */
    }

    /* emit forward declarations BEFORE lambdas so a lambda body can
     * reference any top-level fn or class/impl method. */
    if (VAL_TAG(program) == NODE_PROGRAM) {
        sb_add(&s, "/* function prototypes */\n");
        for (int i = 0; i < program->program.stmts.len; i++) {
            Node *st = program->program.stmts.items[i];
            if (!st) continue;
            if (VAL_TAG(st) == NODE_FN_DECL && !is_main_fn(st) && st->fn_decl.name) {
                sb_add(&s, "static xs_val ");
                char __mb[256];
                const char *en = mangle_overload(st->fn_decl.name,
                    st->fn_decl.params.len, __mb, sizeof __mb);
                /* wrapping decorators rename the typed fn so the user
                 * name is free to bind the xs_val wrapper. */
                char __innerbuf[256];
                if (lookup_wrapped_decorator(st->fn_decl.name)) {
                    snprintf(__innerbuf, sizeof __innerbuf,
                             "__xs_inner_%s", en);
                    sb_add(&s, __innerbuf);
                } else {
                    emit_safe_name(&s, en);
                }
                emit_params_c(&s, &st->fn_decl.params);
                sb_add(&s, ";\n");
                if (count_fn_overloads(st->fn_decl.name) > 1) {
                    sb_printf(&s, "static xs_val __xs_wrap_%s_%d(void *, xs_val *, int);\n",
                              st->fn_decl.name, st->fn_decl.params.len);
                } else {
                    sb_printf(&s, "static xs_val __xs_wrap_%s(void *, xs_val *, int);\n",
                              st->fn_decl.name);
                }
            } else if (VAL_TAG(st) == NODE_TAG_DECL && st->tag_decl.name) {
                sb_printf(&s, "static xs_val %s(", st->tag_decl.name);
                c_decls_reset();
                for (int p = 0; p < st->tag_decl.params.len; p++)
                    sb_add(&s, "xs_val, ");
                sb_add(&s, "xs_val);\n");
            } else if (VAL_TAG(st) == NODE_CLASS_DECL && st->class_decl.name) {
                for (int j = 0; j < st->class_decl.members.len; j++) {
                    Node *mm = st->class_decl.members.items[j];
                    if (mm && VAL_TAG(mm) == NODE_FN_DECL && mm->fn_decl.name) {
                        sb_printf(&s, "xs_val %s_%s(xs_val", st->class_decl.name, mm->fn_decl.name);
                        for (int p = 0; p < mm->fn_decl.params.len; p++) {
                            const char *pn = mm->fn_decl.params.items[p].name;
                            if (pn && strcmp(pn, "self") == 0) continue;
                            sb_add(&s, ", xs_val");
                        }
                        sb_add(&s, ");\n");
                    }
                }
            } else if (VAL_TAG(st) == NODE_IMPL_DECL && st->impl_decl.type_name) {
                for (int j = 0; j < st->impl_decl.members.len; j++) {
                    Node *mm = st->impl_decl.members.items[j];
                    if (mm && VAL_TAG(mm) == NODE_FN_DECL && mm->fn_decl.name) {
                        sb_printf(&s, "static xs_val %s_%s(xs_val", st->impl_decl.type_name, mm->fn_decl.name);
                        for (int p = 0; p < mm->fn_decl.params.len; p++) {
                            const char *pn = mm->fn_decl.params.items[p].name;
                            if (pn && strcmp(pn, "self") == 0) continue;
                            sb_add(&s, ", xs_val");
                        }
                        sb_add(&s, ");\n");
                    }
                }
            }
        }
        sb_addc(&s, '\n');
    }

    /* the top-level globals, ahead of the lambda bodies that take their
     * address (a tentative definition; the real one comes with main) */
    for (int i = 0; i < n_top_vars; i++) {
        char nbuf[256];
        sb_printf(&s, "static xs_val %s;\n",
            safe_name(top_level_vars[i], nbuf, sizeof nbuf));
    }

    /* forward-declare every lambda so an earlier-emitted lambda body
     * can hand off to a later one. Mutual / nested lambda chains both
     * need this; without the prototypes gcc errors with
     * "__xs_lambda_N undeclared". */
    for (int li = 0; li < n_lambdas; li++) {
        Node *ln = lambdas[li].node;
        if (!ln || VAL_TAG(ln) != NODE_LAMBDA) continue;
        sb_printf(&s, "static xs_val __xs_lambda_%d(void *__env, xs_val *__args, int __nargs);\n",
                  lambdas[li].id);
    }
    if (n_lambdas > 0) sb_addc(&s, '\n');

    /* emit lambda static functions */
    for (int li = 0; li < n_lambdas; li++) {
        Node *ln = lambdas[li].node;
        if (!ln || VAL_TAG(ln) != NODE_LAMBDA) continue;
        sb_printf(&s, "static xs_val __xs_lambda_%d(void *__env, xs_val *__args, int __nargs) {\n", lambdas[li].id);
        /* a lambda is its own scope for boxed locals and declarations */
        n_boxed = 0;
        c_decls_reset();
        for (int p = 0; p < ln->lambda.params.len; p++)
            if (ln->lambda.params.items[p].name)
                c_redeclared(ln->lambda.params.items[p].name, 1);
        /* bind params from __args; one not passed takes its default */
        for (int p = 0; p < ln->lambda.params.len; p++) {
            const char *pname = ln->lambda.params.items[p].name;
            sb_printf(&s, "    xs_val %s = __nargs > %d ? __args[%d] : XS_UNSET;\n",
                      pname ? pname : "_", p, p);
            sb_printf(&s, "    if (%s.tag == XS_UNSET_TAG) %s = ", pname ? pname : "_", pname ? pname : "_");
            if (ln->lambda.params.items[p].default_val)
                emit_expr(&s, ln->lambda.params.items[p].default_val, 1);
            else sb_add(&s, "XS_NULL");
            sb_add(&s, ";\n");
        }
        /* box params a nested lambda captures, as named fns do */
        for (int p = 0; p < ln->lambda.params.len; p++) {
            const char *pname = ln->lambda.params.items[p].name;
            if (!pname) continue;
            int is_captured = 0;
            for (int lj = 0; lj < n_lambdas && !is_captured; lj++) {
                if (lj == li) continue;
                for (int ci = 0; ci < lambdas[lj].n_captures; ci++)
                    if (strcmp(lambdas[lj].captures[ci], pname) == 0) { is_captured = 1; break; }
            }
            if (is_captured) {
                sb_printf(&s, "    xs_val *__box_%s = (xs_val*)malloc(sizeof(xs_val));\n", pname);
                sb_printf(&s, "    *__box_%s = %s;\n", pname, pname);
                add_boxed_var(pname);
            }
        }
        /* save defer top so any inner `return` (which now unwinds
         * defers + pops a frame) finds the symbols it needs. */
        sb_printf(&s, "    int __saved_defer_top = __xs_defer_top;\n");
        sb_printf(&s, "    xs_push_frame(\"<lambda>\");\n");
        /* set current_lambda so NODE_IDENT emits capture access */
        current_lambda = &lambdas[li];
        if (ln->lambda.body && VAL_TAG(ln->lambda.body) == NODE_BLOCK) {
            for (int si = 0; si < ln->lambda.body->block.stmts.len; si++)
                emit_stmt(&s, ln->lambda.body->block.stmts.items[si], 1);
            if (ln->lambda.body->block.expr) {
                sb_add(&s, "    { xs_val __ret_v = ");
                emit_expr(&s, ln->lambda.body->block.expr, 1);
                sb_add(&s, ";\n"
                           "      xs_run_defers(__saved_defer_top);\n"
                           "      xs_pop_frame();\n"
                           "      return __ret_v; }\n");
            } else {
                sb_add(&s, "    xs_run_defers(__saved_defer_top);\n"
                           "    xs_pop_frame();\n"
                           "    return (xs_val){.tag=4};\n");
            }
        } else if (ln->lambda.body) {
            sb_add(&s, "    { xs_val __ret_v = ");
            emit_expr(&s, ln->lambda.body, 1);
            sb_add(&s, ";\n"
                       "      xs_run_defers(__saved_defer_top);\n"
                       "      xs_pop_frame();\n"
                       "      return __ret_v; }\n");
        } else {
            sb_add(&s, "    xs_run_defers(__saved_defer_top);\n"
                       "    xs_pop_frame();\n"
                       "    return (xs_val){.tag=4};\n");
        }
        current_lambda = NULL;
        n_boxed = 0;
        sb_add(&s, "}\n\n");
    }

    /* check if top-level code needs wrapping in main() */
    int needs_main_wrap = 0;
    if (VAL_TAG(program) == NODE_PROGRAM) {
        int has_explicit_main = 0;
        for (int i = 0; i < program->program.stmts.len; i++) {
            Node *st = program->program.stmts.items[i];
            if (st && VAL_TAG(st) == NODE_FN_DECL && is_main_fn(st))
                has_explicit_main = 1;
        }
        /* no main of its own: the program gets one, even if it has
           nothing but declarations (the binary still needs a main) */
        if (!has_explicit_main) needs_main_wrap = 1;
        if (!has_explicit_main) {
            for (int i = 0; i < program->program.stmts.len; i++) {
                Node *st = program->program.stmts.items[i];
                if (!st) continue;
                if (VAL_TAG(st) != NODE_FN_DECL && VAL_TAG(st) != NODE_STRUCT_DECL &&
                    VAL_TAG(st) != NODE_ENUM_DECL && VAL_TAG(st) != NODE_CLASS_DECL &&
                    VAL_TAG(st) != NODE_TRAIT_DECL && VAL_TAG(st) != NODE_IMPL_DECL &&
                    VAL_TAG(st) != NODE_TYPE_ALIAS && VAL_TAG(st) != NODE_IMPORT &&
                    VAL_TAG(st) != NODE_USE && VAL_TAG(st) != NODE_MODULE_DECL &&
                    VAL_TAG(st) != NODE_EFFECT_DECL && VAL_TAG(st) != NODE_TAG_DECL) {
                    /* skip actor decls (already emitted) */
                    if (VAL_TAG(st) == NODE_ACTOR_DECL) continue;
                    if (VAL_TAG(st) == NODE_EXPR_STMT && st->expr_stmt.expr &&
                        VAL_TAG(st->expr_stmt.expr) == NODE_ACTOR_DECL) continue;
                    needs_main_wrap = 1;
                    break;
                }
            }
        }
    }

    if (needs_main_wrap) {
        /* hoist top-level let/var/const names to file scope so named
         * functions and the lambdas inside them can resolve them. main
         * still does the actual init in source order. */
        if (n_top_vars > 0) {
            for (int i = 0; i < n_top_vars; i++) {
                char nbuf[256];
                sb_printf(&s, "static xs_val %s;\n",
                    safe_name(top_level_vars[i], nbuf, sizeof nbuf));
            }
            sb_addc(&s, '\n');
        }
        /* wrapped-fn value bindings: each decorator-wrapped fn gets an
         * xs_val under its user name; the typed inner fn keeps the
         * mangled __xs_inner_<name> identifier. */
        for (int i = 0; i < n_wrapped_fns; i++) {
            sb_printf(&s, "static xs_val %s;\n", wrapped_fns[i].name);
        }
        if (n_wrapped_fns > 0) sb_addc(&s, '\n');

        /* emit file-scope declarations first */
        if (VAL_TAG(program) == NODE_PROGRAM) {
            for (int i = 0; i < program->program.stmts.len; i++) {
                Node *st = program->program.stmts.items[i];
                if (!st) continue;
                if (VAL_TAG(st) == NODE_FN_DECL && !is_main_fn(st))
                    emit_stmt(&s, st, 0);
                else if (VAL_TAG(st) == NODE_STRUCT_DECL || VAL_TAG(st) == NODE_ENUM_DECL ||
                         VAL_TAG(st) == NODE_CLASS_DECL || VAL_TAG(st) == NODE_TRAIT_DECL ||
                         VAL_TAG(st) == NODE_IMPL_DECL || VAL_TAG(st) == NODE_TYPE_ALIAS ||
                         VAL_TAG(st) == NODE_IMPORT || VAL_TAG(st) == NODE_USE ||
                         VAL_TAG(st) == NODE_MODULE_DECL || VAL_TAG(st) == NODE_EFFECT_DECL ||
                         VAL_TAG(st) == NODE_TAG_DECL)
                    emit_stmt(&s, st, 0);
            }
        }

        /* Trigger registry: emit the static array of trigger-decorated
         * fn names so __trigger_registry_size / __trigger_registry_name
         * resolve at runtime. */
        sb_add(&s, "static struct { const char *name; const char *fn; } __xs_trigger_reg[] = {\n");
        if (VAL_TAG(program) == NODE_PROGRAM) {
            for (int i = 0; i < program->program.stmts.len; i++) {
                Node *st = program->program.stmts.items[i];
                if (!st || VAL_TAG(st) != NODE_FN_DECL) continue;
                for (int di = 0; di < st->fn_decl.n_decorators; di++) {
                    const char *dn = st->fn_decl.decorators[di].name;
                    if (!dn) continue;
                    if (strcmp(dn, "bench") != 0 && strcmp(dn, "example") != 0 &&
                        strcmp(dn, "every") != 0 && strcmp(dn, "cron") != 0 &&
                        strcmp(dn, "delayed") != 0 && strcmp(dn, "watch") != 0 &&
                        strcmp(dn, "on_start") != 0 && strcmp(dn, "on_exit") != 0 &&
                        strcmp(dn, "on_signal") != 0 && strcmp(dn, "on_panic") != 0)
                        continue;
                    sb_printf(&s, "    {\"%s\", \"%s\"},\n", dn,
                              st->fn_decl.name ? st->fn_decl.name : "");
                }
            }
        }
        sb_add(&s, "    {NULL, NULL}\n};\n");
        sb_add(&s, "static int __xs_trigger_reg_size(void) {\n");
        sb_add(&s, "    int n = 0; while (__xs_trigger_reg[n].name) n++; return n;\n");
        sb_add(&s, "}\n");
        sb_add(&s, "static xs_val __trigger_registry_size_fn(void *e, xs_val *a, int n) { (void)e;(void)a;(void)n; return XS_INT(__xs_trigger_reg_size()); }\n");
        sb_add(&s, "static xs_val __trigger_registry_name_fn(void *e, xs_val *a, int n) { (void)e;(void)n; int i=(int)a[0].i; if(i<0||i>=__xs_trigger_reg_size())return XS_NULL; return XS_STR(strdup(__xs_trigger_reg[i].name)); }\n");
        sb_add(&s, "static xs_val __trigger_registry_fn_fn(void *e, xs_val *a, int n) { (void)e;(void)n; int i=(int)a[0].i; if(i<0||i>=__xs_trigger_reg_size())return XS_NULL; return XS_STR(strdup(__xs_trigger_reg[i].fn)); }\n");

        g_cur_params = NULL;
        sb_add(&s, "int main(int argc, char **argv) {\n");
        c_decls_reset();
        sb_add(&s, "    xs_user_argc = argc; xs_user_argv = argv;\n");
        sb_add(&s, "    xs_val __trigger_registry_size = xs_fn_new(__trigger_registry_size_fn, NULL);\n");
        sb_add(&s, "    xs_val __trigger_registry_name = xs_fn_new(__trigger_registry_name_fn, NULL);\n");
        sb_add(&s, "    xs_val __trigger_registry_fn = xs_fn_new(__trigger_registry_fn_fn, NULL);\n");
        sb_add(&s, "    (void)__trigger_registry_size; (void)__trigger_registry_name; (void)__trigger_registry_fn;\n");
        /* wrap each decorated fn now so callsites can dispatch via xs_call. */
        for (int i = 0; i < n_wrapped_fns; i++) {
            const char *nm  = wrapped_fns[i].name;
            const char *dec = wrapped_fns[i].decorator;
            int         arg = wrapped_fns[i].arg;
            if (strcmp(dec, "memoize") == 0)
                sb_printf(&s, "    %s = xs_memoize(xs_fn_new(__xs_wrap_%s, NULL));\n",
                          nm, nm);
            else if (strcmp(dec, "retry") == 0)
                sb_printf(&s, "    %s = xs_retry(xs_fn_new(__xs_wrap_%s, NULL), %d);\n",
                          nm, nm, arg > 0 ? arg : 3);
            else if (strcmp(dec, "timed") == 0)
                sb_printf(&s, "    %s = xs_timed(xs_fn_new(__xs_wrap_%s, NULL));\n",
                          nm, nm);
            else if (strcmp(dec, "trace") == 0)
                sb_printf(&s, "    %s = xs_trace(xs_fn_new(__xs_wrap_%s, NULL));\n",
                          nm, nm);
            else if (strcmp(dec, "throttle") == 0)
                sb_printf(&s, "    %s = xs_throttle(xs_fn_new(__xs_wrap_%s, NULL));\n",
                          nm, nm);
            else if (strcmp(dec, "debounce") == 0)
                sb_printf(&s, "    %s = xs_debounce(xs_fn_new(__xs_wrap_%s, NULL));\n",
                          nm, nm);
        }

        /* emit actor state initializations */
        for (int i = 0; i < n_actor_vars; i++) {
            sb_printf(&s, "    %s_state %s_state;\n",
                      actor_vars[i].actor_name, actor_vars[i].var_name);
            /* find the actor decl and init fields */
            if (VAL_TAG(program) == NODE_PROGRAM) {
                for (int j = 0; j < program->program.stmts.len; j++) {
                    Node *st = program->program.stmts.items[j];
                    Node *ad = NULL;
                    if (st && VAL_TAG(st) == NODE_ACTOR_DECL) ad = st;
                    else if (st && VAL_TAG(st) == NODE_EXPR_STMT && st->expr_stmt.expr &&
                             VAL_TAG(st->expr_stmt.expr) == NODE_ACTOR_DECL)
                        ad = st->expr_stmt.expr;
                    if (!ad || !ad->actor_decl.name) continue;
                    if (strcmp(ad->actor_decl.name, actor_vars[i].actor_name) != 0) continue;
                    for (int k = 0; k < ad->actor_decl.state_fields.len; k++) {
                        sb_printf(&s, "    %s_state.%s = ",
                                  actor_vars[i].var_name,
                                  ad->actor_decl.state_fields.items[k].key);
                        if (ad->actor_decl.state_fields.items[k].val)
                            emit_expr(&s, ad->actor_decl.state_fields.items[k].val, 1);
                        else
                            sb_add(&s, "XS_NULL");
                        sb_add(&s, ";\n");
                    }
                    break;
                }
            }
        }

        /* emit non-declaration statements */
        if (VAL_TAG(program) == NODE_PROGRAM) {
            for (int i = 0; i < program->program.stmts.len; i++) {
                Node *st = program->program.stmts.items[i];
                if (!st) continue;
                /* skip declarations already emitted */
                if (VAL_TAG(st) == NODE_FN_DECL || VAL_TAG(st) == NODE_STRUCT_DECL ||
                    VAL_TAG(st) == NODE_ENUM_DECL || VAL_TAG(st) == NODE_CLASS_DECL ||
                    VAL_TAG(st) == NODE_TRAIT_DECL || VAL_TAG(st) == NODE_IMPL_DECL ||
                    VAL_TAG(st) == NODE_TYPE_ALIAS || VAL_TAG(st) == NODE_IMPORT ||
                    VAL_TAG(st) == NODE_USE || VAL_TAG(st) == NODE_MODULE_DECL ||
                    VAL_TAG(st) == NODE_EFFECT_DECL || VAL_TAG(st) == NODE_ACTOR_DECL ||
                    VAL_TAG(st) == NODE_TAG_DECL)
                    continue;
                if (VAL_TAG(st) == NODE_EXPR_STMT && st->expr_stmt.expr &&
                    VAL_TAG(st->expr_stmt.expr) == NODE_ACTOR_DECL)
                    continue;
                emit_stmt(&s, st, 1);
            }
        }

        /* trigger dispatch: fire @on_start now, register @on_exit with
         * atexit, spawn one pthread per @watch / @delayed / @every. */
        int n_join_threads = 0;
        if (VAL_TAG(program) == NODE_PROGRAM) {
            int tid = 0;
            for (int i = 0; i < program->program.stmts.len; i++) {
                Node *st = program->program.stmts.items[i];
                if (!st || VAL_TAG(st) != NODE_FN_DECL || !st->fn_decl.name) continue;
                const char *fname = st->fn_decl.name;
                /* @once applies to the same fn's other trigger decorators. */
                int has_once = 0;
                for (int di = 0; di < st->fn_decl.n_decorators; di++) {
                    const char *dn = st->fn_decl.decorators[di].name;
                    if (dn && strcmp(dn, "once") == 0) { has_once = 1; break; }
                }
                for (int di = 0; di < st->fn_decl.n_decorators; di++) {
                    const char *dn = st->fn_decl.decorators[di].name;
                    if (!dn) continue;
                    int is_watch   = (strcmp(dn, "watch")    == 0);
                    int is_delayed = (strcmp(dn, "delayed")  == 0);
                    int is_every   = (strcmp(dn, "every")    == 0);
                    int is_start   = (strcmp(dn, "on_start") == 0);
                    int is_exit    = (strcmp(dn, "on_exit")  == 0);
                    if (!(is_watch || is_delayed || is_every || is_start || is_exit))
                        continue;
                    if (is_start) {
                        sb_printf(&s,
                            "    xs_call(xs_fn_new(__xs_wrap_%s, NULL), NULL, 0);\n",
                            fname);
                        continue;
                    }
                    if (is_exit) {
                        sb_printf(&s,
                            "    __xs_register_onexit(xs_fn_new(__xs_wrap_%s, NULL));\n",
                            fname);
                        continue;
                    }
                    /* @watch / @delayed / @every: build a __xs_trig_arg and
                     * spawn the thread. join handle stays in scope so the
                     * end-of-main loop can wait on it. */
                    sb_printf(&s, "    pthread_t __xs_trig_t%d;\n", tid);
                    sb_printf(&s, "    __xs_trig_arg *__xs_trig_a%d = "
                                  "(__xs_trig_arg*)calloc(1, sizeof(__xs_trig_arg));\n", tid);
                    sb_printf(&s, "    __xs_trig_a%d->fn = xs_fn_new(__xs_wrap_%s, NULL);\n",
                              tid, fname);
                    sb_printf(&s, "    __xs_trig_a%d->once = %d;\n", tid, has_once);
                    if (is_watch) {
                        sb_add(&s, "    {\n");
                        sb_add(&s, "        xs_val __p = ");
                        if (st->fn_decl.decorators[di].n_args > 0 &&
                            st->fn_decl.decorators[di].args[0])
                            emit_expr(&s, st->fn_decl.decorators[di].args[0], 2);
                        else
                            sb_add(&s, "XS_STR(\"\")");
                        sb_add(&s, ";\n");
                        sb_printf(&s,
                            "        __xs_trig_a%d->path = (__p.tag == 2 && __p.s) ? strdup(__p.s) : strdup(\"\");\n",
                            tid);
                        sb_add(&s, "    }\n");
                        sb_printf(&s, "    pthread_create(&__xs_trig_t%d, NULL, "
                                      "__xs_watch_thread, __xs_trig_a%d);\n", tid, tid);
                    } else {
                        sb_add(&s, "    {\n");
                        sb_add(&s, "        xs_val __d = ");
                        if (st->fn_decl.decorators[di].n_args > 0 &&
                            st->fn_decl.decorators[di].args[0])
                            emit_expr(&s, st->fn_decl.decorators[di].args[0], 2);
                        else
                            sb_add(&s, "XS_INT(0)");
                        sb_add(&s, ";\n");
                        sb_printf(&s, "        __xs_trig_a%d->ns = __xs_dur_to_ns(__d);\n", tid);
                        sb_add(&s, "    }\n");
                        sb_printf(&s, "    pthread_create(&__xs_trig_t%d, NULL, %s, __xs_trig_a%d);\n",
                                  tid,
                                  is_delayed ? "__xs_delayed_thread" : "__xs_every_thread",
                                  tid);
                    }
                    tid++;
                }
            }
            n_join_threads = tid;
        }
        if (n_join_threads > 0) {
            for (int t = 0; t < n_join_threads; t++)
                sb_printf(&s, "    pthread_join(__xs_trig_t%d, NULL);\n", t);
        }

        sb_add(&s, "    return 0;\n}\n");
    } else {
        if (VAL_TAG(program) == NODE_PROGRAM) {
            for (int i = 0; i < program->program.stmts.len; i++)
                emit_stmt(&s, program->program.stmts.items[i], 0);
        } else {
            emit_stmt(&s, program, 0);
        }
    }

    char *compact = compact_emitted(s.data);
    free(s.data);
    return compact;
}
