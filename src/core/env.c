#include "core/env.h"
#include "runtime/interp.h"
#include <string.h>
#include <stdlib.h>

/* reactive binding support */
static Interp *g_reactive_interp = NULL;
static int g_reactive_depth = 0;
#define MAX_REACTIVE_DEPTH 16

void env_set_reactive_interp(Interp *interp) {
    g_reactive_interp = interp;
}

/* Scopes come and go on every block, loop iteration and call, so freed
   ones (with their binding arrays) are kept for reuse instead of going
   back to malloc. Per thread, since spawned interpreters run on their own. */
#define ENV_POOL_MAX 64
static __thread Env *g_env_pool[ENV_POOL_MAX];
static __thread int  g_env_pool_len = 0;

/* A thread's pool goes when the thread does; one that ends drains it
   first (the main thread's is still reachable at exit). */
void env_pool_drain(void) {
    while (g_env_pool_len > 0) {
        Env *e = g_env_pool[--g_env_pool_len];
        free(e->bindings);
        free(e);
    }
}

Env *env_new(Env *parent) {
    Env *e;
    if (g_env_pool_len > 0) {
        e = g_env_pool[--g_env_pool_len];
        Binding *b = e->bindings;
        int cap = e->cap;
        memset(e, 0, sizeof(Env));
        e->bindings = b;
        e->cap = cap;
    } else {
        e = xs_calloc(1, sizeof(Env));
    }
    e->parent   = parent ? env_incref(parent) : NULL;
    e->refcount = 1;
    return e;
}

/* A scope that defines a function holds it, and the function holds the
   scope: a cycle plain refcounting never frees. When the scope's owner
   lets go and every reference left is from functions defined right here
   that nothing but this scope holds, the scope is garbage, so its
   bindings are dropped to break the cycle. Anything that escaped (a
   returned closure, one stored in a list or a global) holds an extra
   reference and keeps the scope as it is. */
static int env_only_held_by_own_fns(Env *e) {
    int internal = 0;
    for (int j = 0; j < e->len; j++) {
        Value *v = e->bindings[j].value;
        if (!v || VAL_TAG(v) != XS_FUNC || !v->fn || v->fn->closure != e) continue;
        int seen = 0, occ = 0;
        for (int k = 0; k < e->len; k++)
            if (e->bindings[k].value == v) { occ++; if (k < j) seen = 1; }
        if (seen) continue;
        if (v->refcount != occ || v->fn->refcount != 1) return 0;
        internal++;
    }
    return internal > 0 && e->refcount - 1 == internal;
}

void env_clear_bindings(Env *e) {
    if (!e) return;
    /* the values dropped here can hold this scope; keep it alive meanwhile */
    e->refcount++;
    int n = e->len;
    Binding *b = e->bindings;
    e->len = 0;
    for (int j = 0; j < n; j++) {
        free(b[j].name);
        b[j].name = NULL;
        value_decref(b[j].value);
        b[j].value = NULL;
    }
    e->refcount--;
}

void env_release_shared(Env *e) {
    if (env_only_held_by_own_fns(e)) env_clear_bindings(e);
}

Env *env_incref(Env *e) {
    if (e) e->refcount++;
    return e;
}

void env_decref(Env *e) {
    if (!e) return;
    if (--e->refcount > 0) return;
    for (int i = 0; i < e->len; i++) {
        free(e->bindings[i].name);
        value_decref(e->bindings[i].value);
    }
    /* free reactive bindings */
    for (int i = 0; i < e->reactive_len; i++) {
        free(e->reactive_bindings[i].name);
        for (int j = 0; j < e->reactive_bindings[i].ndeps; j++)
            free(e->reactive_bindings[i].deps[j]);
        free(e->reactive_bindings[i].deps);
    }
    free(e->reactive_bindings);
    Env *parent = e->parent;
    if (g_env_pool_len < ENV_POOL_MAX && e->cap <= 32) {
        e->len = 0;
        g_env_pool[g_env_pool_len++] = e;
    } else {
        free(e->bindings);
        free(e);
    }
    if (parent) env_decref(parent);
}

static inline uint32_t name_hash(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}

/* Names are short and the hash has already matched, so a plain loop
   beats a call to libc's strcmp (whose cost also swings with where the
   two strings happen to sit in memory). */
static inline int name_eq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
#define SAME_NAME(b, h, name) ((b).hash == (h) && name_eq((b).name, (name)))

void env_define(Env *e, const char *name, Value *val, int mutable) {
    uint32_t h = name_hash(name);
    for (int i = 0; i < e->len; i++) {
        if (SAME_NAME(e->bindings[i], h, name)) {
            Value *old = e->bindings[i].value;
            e->bindings[i].value   = value_incref(val); /* incref first */
            e->bindings[i].mutable = mutable;
            value_decref(old); /* then decref old (handles old==val case) */
            return;
        }
    }
    if (e->len >= e->cap) {
        e->cap = e->cap ? e->cap * 2 : 8;
        e->bindings = xs_realloc(e->bindings, e->cap * sizeof(Binding));
    }
    e->bindings[e->len].name    = xs_strdup(name);
    e->bindings[e->len].value   = value_incref(val);
    e->bindings[e->len].mutable = mutable;
    e->bindings[e->len].hash    = h;
    e->len++;
}

Value *env_get(Env *e, const char *name) {
    uint32_t h = name_hash(name);
    for (Env *cur = e; cur; cur = cur->parent) {
        for (int i = 0; i < cur->len; i++) {
            if (SAME_NAME(cur->bindings[i], h, name))
                return cur->bindings[i].value;
        }
    }
    return NULL;
}

int env_set(Env *e, const char *name, Value *val) {
    uint32_t h = name_hash(name);
    for (Env *cur = e; cur; cur = cur->parent) {
        for (int i = 0; i < cur->len; i++) {
            if (SAME_NAME(cur->bindings[i], h, name)) {
                if (!cur->bindings[i].mutable) return -2; /* immutable */
                value_decref(cur->bindings[i].value);
                cur->bindings[i].value = value_incref(val);
                env_notify_reactive(e, name);
                return 0;
            }
        }
    }
    return -1; /* not found */
}

int env_has_local(Env *e, const char *name) {
    uint32_t h = name_hash(name);
    for (int i = 0; i < e->len; i++)
        if (SAME_NAME(e->bindings[i], h, name)) return 1;
    return 0;
}

int env_delete(Env *e, const char *name) {
    for (Env *cur = e; cur; cur = cur->parent) {
        for (int i = 0; i < cur->len; i++) {
            if (strcmp(cur->bindings[i].name, name) == 0) {
                /* Tombstone the slot so later reads throw rather than
                   silently returning null. The VM uses XS_DELETED_VAL in
                   local slots for the same reason; mirror it here. */
                value_decref(cur->bindings[i].value);
                cur->bindings[i].value = value_incref(XS_DELETED_VAL);
                return 1;
            }
        }
    }
    return 0;
}

/* find root env (walk up parents) */
static Env *env_root(Env *e) {
    while (e->parent) e = e->parent;
    return e;
}

void env_add_reactive(Env *e, const char *name, Node *expr, Env *eval_env,
                      char **deps, int ndeps) {
    Env *root = env_root(e);
    if (root->reactive_len >= root->reactive_cap) {
        root->reactive_cap = root->reactive_cap ? root->reactive_cap * 2 : 8;
        root->reactive_bindings = xs_realloc(root->reactive_bindings,
            root->reactive_cap * sizeof(ReactiveBinding));
    }
    ReactiveBinding *rb = &root->reactive_bindings[root->reactive_len++];
    rb->name = xs_strdup(name);
    rb->expr = expr;  /* shared, don't free */
    rb->env  = eval_env;
    rb->deps = deps;
    rb->ndeps = ndeps;
}

void env_notify_reactive(Env *e, const char *changed_name) {
    if (g_reactive_depth >= MAX_REACTIVE_DEPTH || !g_reactive_interp) return;
    Env *root = env_root(e);
    if (root->reactive_len == 0) return;

    g_reactive_depth++;
    for (int i = 0; i < root->reactive_len; i++) {
        ReactiveBinding *rb = &root->reactive_bindings[i];
        int found = 0;
        for (int j = 0; j < rb->ndeps; j++) {
            if (strcmp(rb->deps[j], changed_name) == 0) { found = 1; break; }
        }
        if (!found) continue;

        /* save and restore interp env */
        Interp *interp = g_reactive_interp;
        Env *saved_env = interp->env;
        interp->env = rb->env;
        Value *new_val = interp_eval(interp, rb->expr);
        interp->env = saved_env;

        /* update the bound variable directly (bypass env_set to avoid
           re-triggering for this same binding, then manually notify
           downstream dependents) */
        for (Env *cur = rb->env; cur; cur = cur->parent) {
            for (int k = 0; k < cur->len; k++) {
                if (strcmp(cur->bindings[k].name, rb->name) == 0) {
                    value_decref(cur->bindings[k].value);
                    cur->bindings[k].value = value_incref(new_val);
                    value_decref(new_val);
                    /* cascade: notify dependents of this binding */
                    env_notify_reactive(e, rb->name);
                    goto next_binding;
                }
            }
        }
        value_decref(new_val);
        next_binding:;
    }
    g_reactive_depth--;
}
