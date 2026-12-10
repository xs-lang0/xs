/* Which programs the bytecode VM can't run, shared by the native and
   wasm entry points: they go to the tree-walker instead. */
#include "runtime/backend_pick.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int program_has_plugin_use(Node *program) {
    if (!program || VAL_TAG(program) != NODE_PROGRAM) return 0;
    for (int j = 0; j < program->program.stmts.len; j++) {
        Node *s = program->program.stmts.items[j];
        if (s && VAL_TAG(s) == NODE_USE && s->use_.is_plugin) return 1;
        if (s && VAL_TAG(s) == NODE_LOAD) return 1;
    }
    return 0;
}

/* Detect whether a program registers AST-level runtime hooks
   (plugin.runtime.after_eval, before_eval, ast_hook, etc.). These require
   the tree-walk interpreter because the VM compiles AST nodes away before
   execution. Returns 1 if any such call is present. */
static int node_uses_plugin_runtime_hook(Node *n) {
    if (!n) return 0;
    /* bind requires interp-side reactive tracking; VM compiles it as a
       plain let so subsequent mutations of dependencies do not propagate. */
    if (VAL_TAG(n) == NODE_BIND) return 1;
    if (VAL_TAG(n) == NODE_METHOD_CALL) {
        const char *m = n->method_call.method;
        if (m && (strcmp(m, "after_eval") == 0 ||
                  strcmp(m, "before_eval") == 0 ||
                  strcmp(m, "ast_hook") == 0)) {
            Node *obj = n->method_call.obj;
            if (obj && VAL_TAG(obj) == NODE_FIELD && obj->field.name &&
                strcmp(obj->field.name, "runtime") == 0) {
                Node *inner = obj->field.obj;
                if (inner && VAL_TAG(inner) == NODE_IDENT && inner->ident.name &&
                    strcmp(inner->ident.name, "plugin") == 0)
                    return 1;
            }
        }
    }
    /* recurse into common children */
    switch (VAL_TAG(n)) {
    case NODE_PROGRAM:
        for (int j = 0; j < n->program.stmts.len; j++)
            if (node_uses_plugin_runtime_hook(n->program.stmts.items[j])) return 1;
        break;
    case NODE_BLOCK:
        for (int j = 0; j < n->block.stmts.len; j++)
            if (node_uses_plugin_runtime_hook(n->block.stmts.items[j])) return 1;
        break;
    case NODE_EXPR_STMT:
        return node_uses_plugin_runtime_hook(n->expr_stmt.expr);
    case NODE_IF:
        if (node_uses_plugin_runtime_hook(n->if_expr.cond)) return 1;
        if (node_uses_plugin_runtime_hook(n->if_expr.then)) return 1;
        for (int j = 0; j < n->if_expr.elif_conds.len; j++)
            if (node_uses_plugin_runtime_hook(n->if_expr.elif_conds.items[j])) return 1;
        for (int j = 0; j < n->if_expr.elif_thens.len; j++)
            if (node_uses_plugin_runtime_hook(n->if_expr.elif_thens.items[j])) return 1;
        if (node_uses_plugin_runtime_hook(n->if_expr.else_branch)) return 1;
        break;
    case NODE_LET: case NODE_VAR:
        return node_uses_plugin_runtime_hook(n->let.value);
    case NODE_CONST:
        return node_uses_plugin_runtime_hook(n->const_.value);
    case NODE_METHOD_CALL:
        if (node_uses_plugin_runtime_hook(n->method_call.obj)) return 1;
        for (int j = 0; j < n->method_call.args.len; j++)
            if (node_uses_plugin_runtime_hook(n->method_call.args.items[j])) return 1;
        break;
    case NODE_CALL:
        if (node_uses_plugin_runtime_hook(n->call.callee)) return 1;
        for (int j = 0; j < n->call.args.len; j++)
            if (node_uses_plugin_runtime_hook(n->call.args.items[j])) return 1;
        break;
    case NODE_FN_DECL:
        return node_uses_plugin_runtime_hook(n->fn_decl.body);
    default: break;
    }
    return 0;
}

/* Look for a plugin file on disk and grep it for AST-level runtime hook
   registrations. Returns 1 if any hook API call is present. */
static int file_uses_runtime_hooks(const char *path) {
    if (!path) return 0;
    const char *candidates[6] = { path, NULL, NULL, NULL, NULL, NULL };
    char buf_a[1024], buf_b[1024], buf_c[1024], buf_d[1024], buf_e[1024];
    const char *base = path;
    const char *slash = strrchr(path, '/');
    if (slash) base = slash + 1;
    snprintf(buf_a, sizeof buf_a, "tests/%s", path);
    snprintf(buf_b, sizeof buf_b, "examples/%s", path);
    snprintf(buf_c, sizeof buf_c, "plugins/%s", base);
    snprintf(buf_d, sizeof buf_d, "tests/plugins/%s", base);
    snprintf(buf_e, sizeof buf_e, "%s.xs", path);
    candidates[1] = buf_a;
    candidates[2] = buf_b;
    candidates[3] = buf_c;
    candidates[4] = buf_d;
    candidates[5] = buf_e;
    for (int k = 0; k < 6; k++) {
        FILE *f = fopen(candidates[k], "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz <= 0 || sz > 20 * 1024 * 1024) { fclose(f); continue; }
        char *data = malloc((size_t)sz + 1);
        if (!data) { fclose(f); continue; }
        size_t got = fread(data, 1, (size_t)sz, f);
        data[got] = '\0';
        fclose(f);
        /* Lexer / parser registrations also need the interp re-parse
           loop -- the bytecode VM has no equivalent path, so a plugin
           that calls add_keyword / on_unknown / on_postfix / parser.override
           gets registered but the main program was already parsed
           without those rules. Falling back to interp keeps the
           syntax extension working. */
        int hit = strstr(data, "plugin.runtime.after_eval")  != NULL ||
                  strstr(data, "plugin.runtime.before_eval") != NULL ||
                  strstr(data, "plugin.runtime.ast_hook")    != NULL ||
                  strstr(data, "plugin.lexer.add_keyword")   != NULL ||
                  strstr(data, "plugin.lexer.transform")     != NULL ||
                  strstr(data, "plugin.parser.on_unknown")   != NULL ||
                  strstr(data, "plugin.parser.on_postfix")   != NULL ||
                  strstr(data, "plugin.parser.override")     != NULL;
        free(data);
        if (hit) return 1;
    }
    return 0;
}

int program_uses_plugin_runtime_hook(Node *program) {
    if (node_uses_plugin_runtime_hook(program)) return 1;
    if (!program || VAL_TAG(program) != NODE_PROGRAM) return 0;
    for (int j = 0; j < program->program.stmts.len; j++) {
        Node *s = program->program.stmts.items[j];
        if (s && VAL_TAG(s) == NODE_LOAD && s->load_.path &&
            file_uses_runtime_hooks(s->load_.path))
            return 1;
    }
    return 0;
}
