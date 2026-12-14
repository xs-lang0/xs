/* async.c - promise-based async runtime for XS.
 *
 * Provides JavaScript-style Promises with then/catch/finally chaining,
 * combinators (all, race, any, allSettled), and event loop integration
 * via timers for sleep and timeout.
 *
 * The microtask queue ensures promise callbacks run in FIFO order
 * after the current synchronous code completes, matching the semantics
 * programmers expect from async/await.
 */

#include "runtime/async.h"
#include "runtime/builtins.h"
#include "runtime/interp.h"
#include "core/value.h"
#include "core/xs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PROMISE_INITIAL_CAP 64
#define CALLBACK_INITIAL_CAP 4

/* global runtime pointer for native functions that need it */
static AsyncRuntime *g_async_rt = NULL;
static Interp *g_async_interp = NULL;

/* ----------------------------------------------------------------
 * Microtask queue
 * ---------------------------------------------------------------- */

void async_enqueue_microtask(AsyncRuntime *rt, void (*fn)(void *), void *ctx) {
    MicroTask *task = xs_calloc(1, sizeof(MicroTask));
    task->fn = fn;
    task->ctx = ctx;
    task->next = NULL;
    if (rt->microtask_tail) {
        rt->microtask_tail->next = task;
    } else {
        rt->microtask_head = task;
    }
    rt->microtask_tail = task;
}

void async_drain_microtasks(AsyncRuntime *rt) {
    int safety = 0;
    while (rt->microtask_head && safety < 100000) {
        MicroTask *task = rt->microtask_head;
        rt->microtask_head = task->next;
        if (!rt->microtask_head)
            rt->microtask_tail = NULL;
        task->fn(task->ctx);
        free(task);
        safety++;
    }
}

/* ----------------------------------------------------------------
 * Runtime lifecycle
 * ---------------------------------------------------------------- */

AsyncRuntime *async_runtime_new(void) {
    AsyncRuntime *rt = xs_calloc(1, sizeof(AsyncRuntime));
    rt->promise_cap = PROMISE_INITIAL_CAP;
    rt->promises = xs_calloc(rt->promise_cap, sizeof(XSPromise *));
    rt->npromises = 0;
    rt->next_id = 1;
    rt->microtask_head = NULL;
    rt->microtask_tail = NULL;
    rt->evloop = NULL;
    rt->running = 0;
    rt->settled_count = 0;
    g_async_rt = rt;
    return rt;
}

void async_runtime_free(AsyncRuntime *rt) {
    if (!rt) return;
    /* free all remaining promises */
    for (int i = 0; i < rt->npromises; i++) {
        if (rt->promises[i])
            promise_free(rt->promises[i]);
    }
    free(rt->promises);
    /* drain remaining microtasks */
    while (rt->microtask_head) {
        MicroTask *next = rt->microtask_head->next;
        free(rt->microtask_head);
        rt->microtask_head = next;
    }
    if (g_async_rt == rt) g_async_rt = NULL;
    free(rt);
}

void async_shutdown(void) {
    if (g_async_rt) async_runtime_free(g_async_rt);
    g_async_rt = NULL;
    g_async_interp = NULL;
}

void async_runtime_tick(AsyncRuntime *rt) {
    async_drain_microtasks(rt);
    if (rt->evloop)
        evloop_run_once(rt->evloop, 10);
}

void async_runtime_drain(AsyncRuntime *rt) {
    int iters = 0;
    while (rt->microtask_head && iters < 100000) {
        async_drain_microtasks(rt);
        iters++;
    }
}

void async_runtime_run_until_done(AsyncRuntime *rt) {
    rt->running = 1;
    int idle_count = 0;
    while (rt->running && idle_count < 1000) {
        int had_work = (rt->microtask_head != NULL);
        async_drain_microtasks(rt);

        if (rt->evloop) {
            evloop_run_once(rt->evloop, had_work ? 0 : 10);
        }

        /* check if all promises are settled */
        int all_done = 1;
        for (int i = 0; i < rt->npromises; i++) {
            if (rt->promises[i] && rt->promises[i]->state == PROMISE_PENDING) {
                all_done = 0;
                break;
            }
        }
        if (all_done && !rt->microtask_head) {
            idle_count++;
        } else {
            idle_count = 0;
        }
    }
    rt->running = 0;
}

/* ----------------------------------------------------------------
 * Promise lifecycle
 * ---------------------------------------------------------------- */

static void rt_track_promise(AsyncRuntime *rt, XSPromise *p) {
    if (rt->npromises >= rt->promise_cap) {
        rt->promise_cap *= 2;
        rt->promises = xs_realloc(rt->promises,
                                  sizeof(XSPromise *) * rt->promise_cap);
    }
    rt->promises[rt->npromises++] = p;
}

XSPromise *promise_new(AsyncRuntime *rt) {
    XSPromise *p = xs_calloc(1, sizeof(XSPromise));
    p->state = PROMISE_PENDING;
    p->result = NULL;
    p->error = NULL;
    p->callbacks = NULL;
    p->ncallbacks = 0;
    p->cb_cap = 0;
    p->id = rt->next_id++;
    p->refcount = 1;
    p->handled = 0;
    p->chain_parent = NULL;
    rt_track_promise(rt, p);
    return p;
}

void promise_free(XSPromise *p) {
    if (!p) return;
    p->refcount--;
    if (p->refcount > 0) return;
    /* Result and error were handed in by the resolver with their own
       reference (native_promise_resolve / _reject incref at the
       boundary); balance that here so the promise lifetime owns
       exactly one. */
    if (p->result) { value_decref(p->result); p->result = NULL; }
    if (p->error)  { value_decref(p->error);  p->error = NULL; }
    free(p->callbacks);
    free(p);
}

/* callback data for async resolution */
typedef struct {
    AsyncRuntime *rt;
    XSPromise *promise;
    Value *value;
    int is_reject;
} ResolveCtx;

static void run_callbacks(void *ctx_ptr);

/* on_resolve and on_reject are the caller's; the promise keeps its own
   reference until they have run */
static void add_callback(XSPromise *p, Value *on_resolve, Value *on_reject,
                         XSPromise *child, int is_finally) {
    if (p->ncallbacks >= p->cb_cap) {
        p->cb_cap = p->cb_cap ? p->cb_cap * 2 : CALLBACK_INITIAL_CAP;
        p->callbacks = xs_realloc(p->callbacks,
                                  sizeof(PromiseCallback) * p->cb_cap);
    }
    PromiseCallback *cb = &p->callbacks[p->ncallbacks++];
    cb->on_resolve = on_resolve ? value_incref(on_resolve) : NULL;
    cb->on_reject  = on_reject  ? value_incref(on_reject)  : NULL;
    cb->child      = child;
    cb->is_finally = is_finally;
    if (child) child->refcount++;
}

static void schedule_callbacks(AsyncRuntime *rt, XSPromise *p) {
    ResolveCtx *ctx = xs_calloc(1, sizeof(ResolveCtx));
    ctx->rt = rt;
    ctx->promise = p;
    ctx->value = (p->state == PROMISE_RESOLVED) ? p->result : p->error;
    ctx->is_reject = (p->state == PROMISE_REJECTED);
    p->refcount++;
    async_enqueue_microtask(rt, run_callbacks, ctx);
}

/* give child the outcome of a handler: what it returned, what a promise
   it returned came to, or what it threw */
static void settle_child(AsyncRuntime *rt, XSPromise *child, Value *result, Value *err) {
    if (!child) return;
    if (err) { promise_reject(rt, child, err); return; }
    XSPromise *inner = value_to_promise(result);
    if (!inner) promise_resolve(rt, child, result);
    else if (inner->state == PROMISE_RESOLVED) promise_resolve(rt, child, inner->result);
    else if (inner->state == PROMISE_REJECTED) promise_reject(rt, child, inner->error);
    else { add_callback(inner, NULL, NULL, child, 0); }
}

static void run_callbacks(void *ctx_ptr) {
    ResolveCtx *ctx = ctx_ptr;
    XSPromise *p = ctx->promise;
    AsyncRuntime *rt = ctx->rt;
    int is_reject = p->state == PROMISE_REJECTED;
    Value *val = is_reject ? p->error : p->result;
    if (!val) val = XS_NULL_VAL;

    /* each callback runs once, whatever is added later */
    PromiseCallback *cbs = p->callbacks;
    int n = p->ncallbacks;
    p->callbacks = NULL;
    p->ncallbacks = p->cb_cap = 0;

    for (int i = 0; i < n; i++) {
        PromiseCallback *cb = &cbs[i];
        Value *handler = is_reject && !cb->is_finally ? cb->on_reject : cb->on_resolve;
        XSPromise *child = cb->child;

        if (handler && VAL_TAG(handler) != XS_NULL) {
            Value *err = NULL;
            Value *args[1] = { val };
            Value *result = call_value_catching(g_async_interp, handler, args,
                                                cb->is_finally ? 0 : 1,
                                                "promise_handler", &err);
            if (err || !cb->is_finally) settle_child(rt, child, result, err);
            else if (is_reject) promise_reject(rt, child, val);
            else promise_resolve(rt, child, val);
            value_decref(result);
            if (err) value_decref(err);
        } else if (child) {
            /* no handler, propagate value/error */
            if (is_reject) promise_reject(rt, child, val);
            else promise_resolve(rt, child, val);
        }
        if (cb->on_resolve) value_decref(cb->on_resolve);
        if (cb->on_reject)  value_decref(cb->on_reject);
        if (child) promise_free(child);
    }
    free(cbs);

    promise_free(p);
    free(ctx);
}

/* promise_resolve / promise_reject take a non-owning reference: they
   incref the value themselves so the promise can outlive the caller's
   stack frame without the caller worrying about ownership. promise_free
   pairs with this by decref'ing on destruction. */
void promise_resolve(AsyncRuntime *rt, XSPromise *p, Value *result) {
    if (!p || p->state != PROMISE_PENDING) return;
    p->state = PROMISE_RESOLVED;
    p->result = result ? value_incref(result) : value_incref(XS_NULL_VAL);
    rt->settled_count++;

    if (p->ncallbacks > 0)
        schedule_callbacks(rt, p);
}

void promise_reject(AsyncRuntime *rt, XSPromise *p, Value *error) {
    if (!p || p->state != PROMISE_PENDING) return;
    p->state = PROMISE_REJECTED;
    p->error = error ? value_incref(error) : value_incref(XS_NULL_VAL);
    rt->settled_count++;

    if (p->ncallbacks > 0)
        schedule_callbacks(rt, p);
}

/* ----------------------------------------------------------------
 * Promise chaining
 * ---------------------------------------------------------------- */

XSPromise *promise_then(AsyncRuntime *rt, XSPromise *p,
                        Value *on_resolve, Value *on_reject) {
    XSPromise *child = promise_new(rt);
    child->chain_parent = p;
    p->handled = 1;

    add_callback(p, on_resolve, on_reject, child, 0);
    if (p->state != PROMISE_PENDING) schedule_callbacks(rt, p);

    return child;
}

XSPromise *promise_catch(AsyncRuntime *rt, XSPromise *p, Value *on_reject) {
    return promise_then(rt, p, NULL, on_reject);
}

XSPromise *promise_finally(AsyncRuntime *rt, XSPromise *p, Value *callback) {
    XSPromise *child = promise_new(rt);
    child->chain_parent = p;
    p->handled = 1;

    /* the callback runs either way, then the original outcome goes on */
    add_callback(p, callback, NULL, child, 1);

    if (p->state != PROMISE_PENDING)
        schedule_callbacks(rt, p);

    return child;
}

/* ----------------------------------------------------------------
 * Combinators
 * ---------------------------------------------------------------- */

typedef struct {
    AsyncRuntime *rt;
    XSPromise *combined;
    Value **results;
    int *settled;
    int count;
    int resolved_count;
    int rejected_count;
    int done;
} CombinatorCtx;

XSPromise *promise_all(AsyncRuntime *rt, XSPromise **promises, int count) {
    XSPromise *combined = promise_new(rt);

    if (count == 0) {
        Value *empty = xs_array_new();
        promise_resolve(rt, combined, empty);
        value_decref(empty);
        return combined;
    }

    CombinatorCtx *ctx = xs_calloc(1, sizeof(CombinatorCtx));
    ctx->rt = rt;
    ctx->combined = combined;
    ctx->results = xs_calloc(count, sizeof(Value *));
    ctx->settled = xs_calloc(count, sizeof(int));
    ctx->count = count;
    ctx->resolved_count = 0;
    ctx->rejected_count = 0;
    ctx->done = 0;

    for (int i = 0; i < count; i++) {
        XSPromise *p = promises[i];
        if (!p) {
            ctx->results[i] = xs_null();
            ctx->settled[i] = PROMISE_RESOLVED;
            ctx->resolved_count++;
            continue;
        }

        if (p->state == PROMISE_RESOLVED) {
            ctx->results[i] = p->result;
            ctx->settled[i] = PROMISE_RESOLVED;
            ctx->resolved_count++;
        } else if (p->state == PROMISE_REJECTED) {
            ctx->results[i] = p->error;
            ctx->settled[i] = PROMISE_REJECTED;
            ctx->rejected_count++;
            if (!ctx->done) {
                ctx->done = 1;
                promise_reject(rt, combined, p->error);
            }
        } else {
            /* pending: attach callback */
            const int idx = i;
            /* simplified: poll-based resolution for pending promises */
            ctx->settled[idx] = PROMISE_PENDING;
        }
    }

    if (!ctx->done && ctx->resolved_count == count) {
        Value *arr = xs_array_new();
        for (int i = 0; i < count; i++)
            array_push(arr->arr, ctx->results[i] ? ctx->results[i] : xs_null());
        promise_resolve(rt, combined, arr);
        value_decref(arr);
    }

    free(ctx->results);
    free(ctx->settled);
    free(ctx);
    return combined;
}

XSPromise *promise_race(AsyncRuntime *rt, XSPromise **promises, int count) {
    XSPromise *combined = promise_new(rt);

    for (int i = 0; i < count; i++) {
        XSPromise *p = promises[i];
        if (!p) continue;

        if (p->state == PROMISE_RESOLVED) {
            promise_resolve(rt, combined, p->result);
            return combined;
        }
        if (p->state == PROMISE_REJECTED) {
            promise_reject(rt, combined, p->error);
            return combined;
        }
    }

    /* all pending; first to settle wins */
    for (int i = 0; i < count; i++) {
        XSPromise *p = promises[i];
        if (!p || p->state != PROMISE_PENDING) continue;
        /* link: when p settles, combined settles */
        promise_then(rt, p, NULL, NULL);
    }

    return combined;
}

XSPromise *promise_any(AsyncRuntime *rt, XSPromise **promises, int count) {
    XSPromise *combined = promise_new(rt);

    if (count <= 0) {
        Value *msg = xs_str("All promises were rejected");
        promise_reject(rt, combined, msg);
        value_decref(msg);
        return combined;
    }

    int rejected_count = 0;
    Value **errors = xs_calloc((size_t)count, sizeof(Value *));

    for (int i = 0; i < count; i++) {
        XSPromise *p = promises[i];
        if (!p) {
            errors[i] = xs_str("null promise");
            rejected_count++;
            continue;
        }

        if (p->state == PROMISE_RESOLVED) {
            promise_resolve(rt, combined, p->result);
            free(errors);
            return combined;
        }
        if (p->state == PROMISE_REJECTED) {
            errors[i] = p->error;
            rejected_count++;
        }
    }

    if (rejected_count == count) {
        Value *err_arr = xs_array_new();
        for (int i = 0; i < count; i++)
            array_push(err_arr->arr, errors[i] ? errors[i] : xs_null());
        promise_reject(rt, combined, err_arr);
        value_decref(err_arr);
    }

    free(errors);
    return combined;
}

XSPromise *promise_all_settled(AsyncRuntime *rt, XSPromise **promises, int count) {
    XSPromise *combined = promise_new(rt);

    Value *results = xs_array_new();

    for (int i = 0; i < count; i++) {
        XSPromise *p = promises[i];
        Value *entry = xs_map_new();

        if (!p) {
            map_take(entry->map, "status", xs_str("fulfilled"));
            map_set(entry->map, "value", xs_null());
        } else if (p->state == PROMISE_RESOLVED) {
            map_take(entry->map, "status", xs_str("fulfilled"));
            map_set(entry->map, "value", p->result ? p->result : xs_null());
        } else if (p->state == PROMISE_REJECTED) {
            map_take(entry->map, "status", xs_str("rejected"));
            map_set(entry->map, "reason", p->error ? p->error : xs_null());
        } else {
            map_take(entry->map, "status", xs_str("pending"));
            map_set(entry->map, "value", xs_null());
        }

        array_take(results->arr, entry);
    }

    promise_resolve(rt, combined, results);
    value_decref(results);
    return combined;
}

/* ----------------------------------------------------------------
 * Utility promises
 * ---------------------------------------------------------------- */

XSPromise *promise_resolve_value(AsyncRuntime *rt, Value *v) {
    XSPromise *p = promise_new(rt);
    promise_resolve(rt, p, v);
    return p;
}

XSPromise *promise_reject_value(AsyncRuntime *rt, Value *err) {
    XSPromise *p = promise_new(rt);
    promise_reject(rt, p, err);
    return p;
}

/* timer callback for async_sleep */
typedef struct {
    AsyncRuntime *rt;
    XSPromise *promise;
} SleepCtx;

static void sleep_timer_cb(void *ctx_ptr) {
    SleepCtx *ctx = ctx_ptr;
    promise_resolve(ctx->rt, ctx->promise, XS_NULL_VAL);
    free(ctx);
}

XSPromise *async_sleep(AsyncRuntime *rt, int ms) {
    XSPromise *p = promise_new(rt);

    if (!rt->evloop) {
        rt->evloop = evloop_new();
    }

    SleepCtx *ctx = xs_calloc(1, sizeof(SleepCtx));
    ctx->rt = rt;
    ctx->promise = p;
    p->refcount++;

    evloop_add_timer(rt->evloop, ms, 0, sleep_timer_cb, ctx);
    return p;
}

/* timeout: reject if promise doesn't settle in time */
typedef struct {
    AsyncRuntime *rt;
    XSPromise *wrapped;
    XSPromise *original;
    int timer_id;
} TimeoutCtx;

static void timeout_timer_cb(void *ctx_ptr) {
    TimeoutCtx *ctx = ctx_ptr;
    if (ctx->wrapped->state == PROMISE_PENDING) {
        Value *msg = xs_str("Timeout exceeded");
        promise_reject(ctx->rt, ctx->wrapped, msg);
        value_decref(msg);
    }
    free(ctx);
}

XSPromise *async_timeout(AsyncRuntime *rt, XSPromise *p, int ms) {
    XSPromise *wrapped = promise_new(rt);

    if (!rt->evloop) {
        rt->evloop = evloop_new();
    }

    TimeoutCtx *ctx = xs_calloc(1, sizeof(TimeoutCtx));
    ctx->rt = rt;
    ctx->wrapped = wrapped;
    ctx->original = p;
    wrapped->refcount++;

    ctx->timer_id = evloop_add_timer(rt->evloop, ms, 0, timeout_timer_cb, ctx);

    /* if original already settled, resolve immediately */
    if (p->state == PROMISE_RESOLVED) {
        promise_resolve(rt, wrapped, p->result);
    } else if (p->state == PROMISE_REJECTED) {
        promise_reject(rt, wrapped, p->error);
    }

    return wrapped;
}

/* ----------------------------------------------------------------
 * Value wrapping for promises
 * ---------------------------------------------------------------- */

Value *promise_to_value(XSPromise *p) {
    if (!p) return xs_null();
    Value *v = xs_map_new();
    map_take(v->map, "__promise_id", xs_int(p->id));

    const char *state_str = "pending";
    if (p->state == PROMISE_RESOLVED) state_str = "resolved";
    else if (p->state == PROMISE_REJECTED) state_str = "rejected";
    map_take(v->map, "state", xs_str(state_str));

    if (p->state == PROMISE_RESOLVED && p->result)
        map_set(v->map, "value", p->result);
    if (p->state == PROMISE_REJECTED && p->error)
        map_set(v->map, "error", p->error);

    return v;
}

XSPromise *value_to_promise(Value *v) {
    if (!v || VAL_TAG(v) != XS_MAP || !v->map) return NULL;
    Value *id = map_get(v->map, "__promise_id");
    if (!id || VAL_TAG(id) != XS_INT) return NULL;

    if (!g_async_rt) return NULL;
    int pid = (int)VAL_INT(id);
    for (int i = 0; i < g_async_rt->npromises; i++) {
        if (g_async_rt->promises[i] && g_async_rt->promises[i]->id == pid)
            return g_async_rt->promises[i];
    }
    return NULL;
}

int value_is_promise(Value *v) {
    if (!v || VAL_TAG(v) != XS_MAP || !v->map) return 0;
    return map_has(v->map, "__promise_id");
}

/* ----------------------------------------------------------------
 * Native bindings
 * ---------------------------------------------------------------- */

static AsyncRuntime *ensure_runtime(void) {
    if (!g_async_rt)
        g_async_rt = async_runtime_new();
    return g_async_rt;
}

/* a value that isn't a Promise, as one: a task becomes what it comes to */
static XSPromise *promise_of(Interp *interp, AsyncRuntime *rt, Value *v) {
    Value *err;
    Value *r = async_await_value(interp, v, &err);
    XSPromise *p = promise_new(rt);
    if (err) promise_reject(rt, p, err);
    else     promise_resolve(rt, p, r);
    value_decref(r);
    if (err) value_decref(err);
    return p;
}

/* Let timers and callbacks run until one of the promises has settled, or
   all of them have. Stops early when nothing is left that could. */
static void settle_wait(AsyncRuntime *rt, XSPromise **ps, int count, int all) {
    for (;;) {
        async_drain_microtasks(rt);
        int pending = 0;
        for (int i = 0; i < count; i++)
            if (ps[i] && ps[i]->state == PROMISE_PENDING) pending++;
        if (pending == 0 || (!all && pending < count)) return;
        if (rt->microtask_head) continue;
        int timers = 0;
        if (rt->evloop)
            for (int i = 0; i < rt->evloop->ntimers; i++)
                if (rt->evloop->timers[i].active) timers++;
        if (!timers) return;
        evloop_run_once(rt->evloop, 10);
    }
}

void async_poll(void) {
    if (!g_async_rt) return;
    async_drain_microtasks(g_async_rt);
    if (g_async_rt->evloop) evloop_run_once(g_async_rt->evloop, 0);
}

int async_settle(Value *v, Value **out, Value **err) {
    *out = *err = NULL;
    if (VAL_TAG(v) != XS_MAP || !v->map) return 0;
    if (value_is_promise(v)) {
        XSPromise *p = value_to_promise(v);
        if (!p) return 0;
        settle_wait(g_async_rt, &p, 1, 1);
        if (p->state == PROMISE_REJECTED)
            *err = p->error ? value_incref(p->error) : value_incref(XS_NULL_VAL);
        else
            *out = p->result ? value_incref(p->result) : value_incref(XS_NULL_VAL);
        return 1;
    }
    Value *status = map_get_lit(v->map, "_status");
    if (!status || VAL_TAG(status) != XS_STR || map_get_lit(v->map, "_task_id")) return 0;
    if (strcmp(status->s, "resolved") == 0 || strcmp(status->s, "done") == 0) {
        Value *r = map_get_lit(v->map, "_result");
        *out = value_incref(r ? r : XS_NULL_VAL);
        return 1;
    }
    if (strcmp(status->s, "rejected") == 0 || strcmp(status->s, "error") == 0) {
        Value *e = map_get_lit(v->map, "_error");
        *err = value_incref(e ? e : XS_NULL_VAL);
        return 1;
    }
    return 0;
}

/* what `resolve` and `reject` do when an executor calls them */
void promise_settle_by_id(int id, int reject, Value *v) {
    if (!g_async_rt) return;
    for (int i = 0; i < g_async_rt->npromises; i++) {
        XSPromise *p = g_async_rt->promises[i];
        if (!p || p->id != id) continue;
        if (reject) promise_reject(g_async_rt, p, v);
        else if (p->state == PROMISE_PENDING) settle_child(g_async_rt, p, v, NULL);
        return;
    }
}

static Value *settle_fn(int id, const char *kind) {
    Value *m = xs_map_new();
    map_take(m->map, "_wrap_kind", xs_str(kind));
    map_take(m->map, "_wrap_fn", value_incref(XS_NULL_VAL));
    map_take(m->map, "_promise", xs_int(id));
    return m;
}

/* Promise.new(fn(resolve, reject) { ... }) */
static Value *native_promise_new(Interp *interp, Value **args, int argc) {
    g_async_interp = interp;
    AsyncRuntime *rt = ensure_runtime();
    XSPromise *p = promise_new(rt);

    if (argc >= 1 && value_is_callable(args[0])) {
        Value *exec_args[2] = { settle_fn(p->id, "promise_resolve"),
                                settle_fn(p->id, "promise_reject") };
        Value *err = NULL;
        Value *r = call_value_catching(interp, args[0], exec_args, 2,
                                       "promise_executor", &err);
        value_decref(r);
        value_decref(exec_args[0]);
        value_decref(exec_args[1]);
        if (err) { promise_reject(rt, p, err); value_decref(err); }
        async_drain_microtasks(rt);
    }

    return promise_to_value(p);
}

static Value *native_promise_resolve(Interp *interp, Value **args, int argc) {
    (void)interp;
    AsyncRuntime *rt = ensure_runtime();
    XSPromise *p = promise_resolve_value(rt, argc > 0 ? args[0] : XS_NULL_VAL);
    return promise_to_value(p);
}

static Value *native_promise_reject(Interp *interp, Value **args, int argc) {
    (void)interp;
    AsyncRuntime *rt = ensure_runtime();
    XSPromise *p = promise_reject_value(rt, argc > 0 ? args[0] : XS_NULL_VAL);
    return promise_to_value(p);
}

static Value *native_promise_all(Interp *interp, Value **args, int argc) {
    g_async_interp = interp;
    AsyncRuntime *rt = ensure_runtime();
    if (argc < 1 || VAL_TAG(args[0]) != XS_ARRAY) return xs_null();

    int count = args[0]->arr->len;
    XSPromise **promises = xs_calloc(count > 0 ? count : 1, sizeof(XSPromise *));

    for (int i = 0; i < count; i++) {
        promises[i] = value_to_promise(args[0]->arr->items[i]);
        if (!promises[i]) {
            /* not a promise, wrap it */
            promises[i] = promise_of(interp, rt, args[0]->arr->items[i]);
        }
    }

    settle_wait(rt, promises, count, 1);
    XSPromise *result = promise_all(rt, promises, count);
    async_drain_microtasks(rt);
    free(promises);
    return promise_to_value(result);
}

static Value *native_promise_race(Interp *interp, Value **args, int argc) {
    g_async_interp = interp;
    AsyncRuntime *rt = ensure_runtime();
    if (argc < 1 || VAL_TAG(args[0]) != XS_ARRAY) return xs_null();

    int count = args[0]->arr->len;
    XSPromise **promises = xs_calloc(count > 0 ? count : 1, sizeof(XSPromise *));

    for (int i = 0; i < count; i++) {
        promises[i] = value_to_promise(args[0]->arr->items[i]);
        if (!promises[i])
            promises[i] = promise_of(interp, rt, args[0]->arr->items[i]);
    }

    settle_wait(rt, promises, count, 0);
    XSPromise *result = promise_race(rt, promises, count);
    async_drain_microtasks(rt);
    free(promises);
    return promise_to_value(result);
}

static Value *native_promise_any(Interp *interp, Value **args, int argc) {
    g_async_interp = interp;
    AsyncRuntime *rt = ensure_runtime();
    if (argc < 1 || VAL_TAG(args[0]) != XS_ARRAY) return xs_null();

    int count = args[0]->arr->len;
    XSPromise **promises = xs_calloc(count > 0 ? count : 1, sizeof(XSPromise *));

    for (int i = 0; i < count; i++) {
        promises[i] = value_to_promise(args[0]->arr->items[i]);
        if (!promises[i])
            promises[i] = promise_of(interp, rt, args[0]->arr->items[i]);
    }

    settle_wait(rt, promises, count, 1);
    XSPromise *result = promise_any(rt, promises, count);
    async_drain_microtasks(rt);
    free(promises);
    return promise_to_value(result);
}

static Value *native_promise_all_settled(Interp *interp, Value **args, int argc) {
    g_async_interp = interp;
    AsyncRuntime *rt = ensure_runtime();
    if (argc < 1 || VAL_TAG(args[0]) != XS_ARRAY) return xs_null();

    int count = args[0]->arr->len;
    XSPromise **promises = xs_calloc(count > 0 ? count : 1, sizeof(XSPromise *));

    for (int i = 0; i < count; i++) {
        promises[i] = value_to_promise(args[0]->arr->items[i]);
        if (!promises[i])
            promises[i] = promise_of(interp, rt, args[0]->arr->items[i]);
    }

    settle_wait(rt, promises, count, 1);
    XSPromise *result = promise_all_settled(rt, promises, count);
    async_drain_microtasks(rt);
    free(promises);
    return promise_to_value(result);
}

static Value *native_async_sleep(Interp *interp, Value **args, int argc) {
    (void)interp;
    AsyncRuntime *rt = ensure_runtime();
    int ms = (argc > 0 && VAL_TAG(args[0]) == XS_INT) ? (int)VAL_INT(args[0]) : 0;
    XSPromise *p = async_sleep(rt, ms);
    return promise_to_value(p);
}

static Value *native_async_timeout(Interp *interp, Value **args, int argc) {
    (void)interp;
    AsyncRuntime *rt = ensure_runtime();
    if (argc < 2) return xs_null();

    XSPromise *p = value_to_promise(args[0]);
    if (!p) p = promise_resolve_value(rt, args[0]);
    int ms = (VAL_TAG(args[1]) == XS_INT) ? (int)VAL_INT(args[1]) : 1000;

    XSPromise *result = async_timeout(rt, p, ms);
    XSPromise *both[2] = { p, result };
    settle_wait(rt, both, 2, 0);
    if (p->state == PROMISE_RESOLVED) promise_resolve(rt, result, p->result);
    else if (p->state == PROMISE_REJECTED) promise_reject(rt, result, p->error);
    return promise_to_value(result);
}

static Value *native_promise_then(Interp *interp, Value **args, int argc) {
    g_async_interp = interp;
    AsyncRuntime *rt = ensure_runtime();
    if (argc < 2) return xs_null();

    XSPromise *p = value_to_promise(args[0]);
    if (!p) return xs_null();

    Value *on_resolve = (argc >= 2) ? args[1] : NULL;
    Value *on_reject = (argc >= 3) ? args[2] : NULL;

    XSPromise *child = promise_then(rt, p, on_resolve, on_reject);
    async_drain_microtasks(rt);
    return promise_to_value(child);
}

static Value *native_promise_catch(Interp *interp, Value **args, int argc) {
    g_async_interp = interp;
    AsyncRuntime *rt = ensure_runtime();
    if (argc < 2) return xs_null();

    XSPromise *p = value_to_promise(args[0]);
    if (!p) return xs_null();

    XSPromise *child = promise_catch(rt, p, args[1]);
    async_drain_microtasks(rt);
    return promise_to_value(child);
}

static Value *native_promise_finally(Interp *interp, Value **args, int argc) {
    g_async_interp = interp;
    AsyncRuntime *rt = ensure_runtime();
    if (argc < 2) return xs_null();

    XSPromise *p = value_to_promise(args[0]);
    if (!p) return xs_null();

    XSPromise *child = promise_finally(rt, p, args[1]);
    async_drain_microtasks(rt);
    return promise_to_value(child);
}

static Value *native_promise_state(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) return xs_str("invalid");
    XSPromise *p = value_to_promise(args[0]);
    if (!p) return xs_str("not_a_promise");
    switch (p->state) {
    case PROMISE_PENDING:  return xs_str("pending");
    case PROMISE_RESOLVED: return xs_str("resolved");
    case PROMISE_REJECTED: return xs_str("rejected");
    default: return xs_str("unknown");
    }
}

static Value *native_promise_value(Interp *interp, Value **args, int argc) {
    (void)interp;
    if (argc < 1) return xs_null();
    XSPromise *p = value_to_promise(args[0]);
    if (!p) return xs_null();
    /* Natives return a fresh-owned reference; the caller will decref.
       p->result / p->error belong to the promise so hand back an incref
       rather than the raw pointer. */
    if (p->state == PROMISE_RESOLVED)
        return p->result ? value_incref(p->result) : xs_null();
    if (p->state == PROMISE_REJECTED)
        return p->error ? value_incref(p->error) : xs_null();
    return xs_null();
}

static Value *native_async_drain(Interp *interp, Value **args, int argc) {
    (void)interp; (void)args; (void)argc;
    AsyncRuntime *rt = ensure_runtime();
    async_runtime_drain(rt);
    return xs_null();
}

Value *make_promise_module(void) {
    XSMap *m = map_new();
    map_take(m, "new", xs_native(native_promise_new));
    map_take(m, "resolve", xs_native(native_promise_resolve));
    map_take(m, "reject", xs_native(native_promise_reject));
    map_take(m, "all", xs_native(native_promise_all));
    map_take(m, "race", xs_native(native_promise_race));
    map_take(m, "any", xs_native(native_promise_any));
    map_take(m, "all_settled", xs_native(native_promise_all_settled));
    map_take(m, "sleep", xs_native(native_async_sleep));
    map_take(m, "timeout", xs_native(native_async_timeout));
    map_take(m, "then", xs_native(native_promise_then));
    map_take(m, "catch_err", xs_native(native_promise_catch));
    map_take(m, "finally_do", xs_native(native_promise_finally));
    map_take(m, "state", xs_native(native_promise_state));
    map_take(m, "value", xs_native(native_promise_value));
    map_take(m, "drain", xs_native(native_async_drain));
    return xs_module(m);
}
