#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "core/xs_compat.h"
#include "runtime/interp.h"
#include "runtime/builtins.h"
#include "runtime/async.h"
#include "runtime/concurrent.h"
#include "runtime/error.h"
#include "core/value.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* async module */

static Value *task_value(const char *status, const char *key, Value *v) {
    Value *task = xs_map_new();
    map_take(task->map, "_status", xs_str(status));
    map_set(task->map, key, v);
    return task;
}

/* Cooperative: the function runs right away, and the task holds what it
   returned or threw for `await`, async.all and the rest. */
static Value *native_async_spawn(Interp *ig, Value **a, int n) {
    Value *err = NULL, *r;
    if (n < 1 || !value_is_callable(a[0])) {
        r = value_incref(XS_NULL_VAL);
        err = xs_str("spawn requires a callable");
    } else {
        r = call_value_catching(ig, a[0], a + 1, n - 1, "async.spawn", &err);
    }
    Value *task = err ? task_value("rejected", "_error", err)
                      : task_value("resolved", "_result", r);
    value_decref(r);
    if (err) value_decref(err);
    return task;
}

static Value *native_async_sleep(Interp *ig, Value **a, int n) {
    (void)ig;
    if (n < 1) return value_incref(XS_NULL_VAL);
    double secs = 0.0;
    if (VAL_TAG(a[0]) == XS_FLOAT) secs = a[0]->f;
    else if (VAL_TAG(a[0]) == XS_INT) secs = (double)VAL_INT(a[0]);
#if defined(__wasi__)
    (void)secs; /* no sleep in WASI */
#elif !defined(__MINGW32__)
    struct timespec ts;
    ts.tv_sec  = (time_t)secs;
    ts.tv_nsec = (long)((secs - (double)ts.tv_sec) * 1e9);
    nanosleep(&ts, NULL);
#else
    /* Windows: Sleep() takes milliseconds */
    DWORD ms = (DWORD)(secs * 1000.0);
    if (ms > 0) Sleep(ms);
#endif
    return value_incref(XS_NULL_VAL);
}

Value *native_channel_send(Interp *ig, Value **a, int n) {
    if (n < 2) return value_incref(XS_NULL_VAL);
    if (!xs_chan_send(a[0], a[1])) {
        Value *err = xs_error_new("ChannelClosed",
            "send on closed channel", NULL);
        if (ig) {
            if (ig->cf.value) value_decref(ig->cf.value);
            ig->cf.signal = CF_THROW;
            ig->cf.value  = err;
        } else {
            value_decref(err);
        }
        return value_incref(XS_NULL_VAL);
    }
    return value_incref(XS_NULL_VAL);
}

Value *native_channel_recv(Interp *ig, Value **a, int n) {
    if (n < 1) return value_incref(XS_NULL_VAL);
    return xs_chan_recv(a[0], ig);
}

/* recv_pair: Go-style (value, ok) tuple. ok=false signals the channel
 * was closed and drained, removing the ambiguity between "received
 * null" and "channel done". A null value is considered a real send
 * if the channel still has buffered items or is still open. */
Value *native_channel_recv_pair(Interp *ig, Value **a, int n) {
    if (n < 1) return value_incref(XS_NULL_VAL);
    Value *v = xs_chan_recv(a[0], ig);
    int ok = 1;
    if (VAL_TAG(v) == XS_NULL
        && xs_chan_is_closed(a[0])
        && xs_chan_len(a[0]) == 0) {
        ok = 0;
    }
    Value *t = xs_tuple_new();
    array_push(t->arr, v);
    array_push(t->arr, ok ? XS_TRUE_VAL : XS_FALSE_VAL);
    return t;
}

Value *native_channel_try_recv(Interp *ig, Value **a, int n) {
    (void)ig;
    if (n < 1) return value_incref(XS_NULL_VAL);
    return xs_chan_try_recv(a[0]);
}

Value *native_channel_close(Interp *ig, Value **a, int n) {
    (void)ig;
    if (n < 1) return value_incref(XS_NULL_VAL);
    xs_chan_close(a[0]);
    return value_incref(XS_NULL_VAL);
}

Value *native_channel_is_closed(Interp *ig, Value **a, int n) {
    (void)ig;
    if (n < 1) return value_incref(XS_FALSE_VAL);
    return xs_chan_is_closed(a[0]) ? value_incref(XS_TRUE_VAL) : value_incref(XS_FALSE_VAL);
}

Value *native_channel_len(Interp *ig, Value **a, int n) {
    (void)ig;
    if (n < 1) return xs_int(0);
    return xs_int(xs_chan_len(a[0]));
}

Value *native_channel_cap(Interp *ig, Value **a, int n) {
    (void)ig;
    if (n < 1) return xs_int(0);
    return xs_int(xs_chan_cap(a[0]));
}

Value *native_channel_is_empty(Interp *ig, Value **a, int n) {
    (void)ig;
    if (n < 1) return value_incref(XS_TRUE_VAL);
    return xs_chan_len(a[0]) == 0 ? value_incref(XS_TRUE_VAL) : value_incref(XS_FALSE_VAL);
}

Value *native_channel_is_full(Interp *ig, Value **a, int n) {
    (void)ig;
    if (n < 1) return value_incref(XS_FALSE_VAL);
    return xs_chan_is_full(a[0]) ? value_incref(XS_TRUE_VAL) : value_incref(XS_FALSE_VAL);
}

static Value *native_async_channel(Interp *ig, Value **a, int n) {
    (void)ig;
    /* Concurrent channel: FIFO buffer + mutex/condvar slot allocated
       in a global table so the sync state survives across send/recv
       calls. recv blocks until data is available; sends wake all
       waiters. With a positive cap arg, send blocks while the buffer
       is full. */
    int cap = 0;
    if (n > 0 && a[0]) {
        if (VAL_TAG(a[0]) == XS_INT) cap = (int)VAL_INT(a[0]);
        else if (VAL_TAG(a[0]) == XS_FLOAT) cap = (int)a[0]->f;
    }
    int chid = xs_chan_alloc(cap);
    XSMap *ch = map_new();
    Value *buf = xs_array_new();
    map_set(ch, "_buf", buf);
    value_decref(buf);
    Value *idv = xs_int(chid);
    map_set(ch, "_chan_id", idv);
    value_decref(idv);
    Value *capv = xs_int(cap);
    map_set(ch, "_cap", capv);
    value_decref(capv);
    map_take(ch, "send", xs_native(native_channel_send));
    map_take(ch, "recv", xs_native(native_channel_recv));
    map_take(ch, "recv_pair", xs_native(native_channel_recv_pair));
    map_take(ch, "try_recv", xs_native(native_channel_try_recv));
    map_take(ch, "close", xs_native(native_channel_close));
    map_take(ch, "is_closed", xs_native(native_channel_is_closed));
    map_take(ch, "len", xs_native(native_channel_len));
    map_take(ch, "cap", xs_native(native_channel_cap));
    map_take(ch, "is_empty", xs_native(native_channel_is_empty));
    map_take(ch, "is_full", xs_native(native_channel_is_full));
    return xs_module(ch);
}

Value *native_async_select(Interp *ig, Value **a, int n) {
    (void)ig;
    /* select(channels_or_tasks): poll an array of channel/task-like
       values and return a map { index: <idx>, value: <result> } for the
       first one that has a ready result. Channel readiness goes through
       the channel mutex (so no lost wake-ups racing with a sender);
       task readiness still keys on the "_result" map field used by
       cooperative spawn/await. Returns null if nothing is ready. */
    if (n < 1 || VAL_TAG(a[0]) != XS_ARRAY) return value_incref(XS_NULL_VAL);
    XSArray *arr = a[0]->arr;
    for (int i = 0; i < arr->len; i++) {
        Value *item = arr->items[i];
        if (!item || (VAL_TAG(item) != XS_MAP && VAL_TAG(item) != XS_MODULE) || !item->map)
            continue;
        Value *cid = map_get(item->map, "_chan_id");
        if (cid && VAL_TAG(cid) == XS_INT) {
            Value *got = NULL;
            int idx = xs_chan_select(&item, 1, &got);
            if (idx >= 0 && got) {
                Value *result = xs_map_new();
                Value *iv = xs_int(i);
                map_set(result->map, "index", iv); value_decref(iv);
                map_set(result->map, "value", got); value_decref(got);
                return result;
            }
            continue;
        }
        Value *res = map_get(item->map, "_result");
        if (res) {
            Value *result = xs_map_new();
            Value *iv = xs_int(i);
            map_set(result->map, "index", iv); value_decref(iv);
            map_set(result->map, "value", res);
            return result;
        }
    }
    return value_incref(XS_NULL_VAL);
}

static Value *rethrow(Interp *ig, Value *err) {
    if (ig) {
        if (ig->cf.value) value_decref(ig->cf.value);
        ig->cf.signal = CF_THROW;
        ig->cf.value  = err;
    } else {
        if (g_xs_pending_throw) value_decref(g_xs_pending_throw);
        g_xs_pending_throw = err;
    }
    return value_incref(XS_NULL_VAL);
}

static int task_id_of(Value *v) {
    Value *id = VAL_TAG(v) == XS_MAP ? map_get_lit(v->map, "_task_id") : NULL;
    return id && VAL_TAG(id) == XS_INT ? (int)VAL_INT(id) : 0;
}

/* What `await v` comes to, for a native: a spawned task, a Promise, an
   async.spawn task, or v itself when it's none of them. */
Value *async_await_value(Interp *ig, Value *v, Value **err) {
    *err = NULL;
    Value *out = NULL;
    int id = task_id_of(v), errored = 0;
    if (id) {
#ifdef XSC_ENABLE_VM
        if (!ig) {
            Value *vm_await_task(int task_id, int *errored_out, Value **err_out);
            return vm_await_task(id, &errored, err);
        }
#endif
        return xs_await_task_ex(id, &errored, err);
    }
    if (async_settle(v, &out, err)) return out ? out : value_incref(XS_NULL_VAL);
    return value_incref(v);
}

static int async_ready(Interp *ig, Value *v) {
    int id = task_id_of(v);
#ifdef XSC_ENABLE_VM
    if (id && !ig) { int vm_task_done(int id); return vm_task_done(id); }
#endif
    if (id) return xs_task_done(id);
    if (value_is_promise(v)) {
        XSPromise *p = value_to_promise(v);
        return !p || p->state != PROMISE_PENDING;
    }
    return 1;
}

/* every result, in order; the first failure is this call's failure */
static Value *native_async_all(Interp *ig, Value **a, int n) {
    if (n < 1 || VAL_TAG(a[0]) != XS_ARRAY) return xs_array_new();
    Value *results = xs_array_new(), *first = NULL;
    for (int i = 0; i < a[0]->arr->len; i++) {
        Value *err;
        Value *r = async_await_value(ig, a[0]->arr->items[i], &err);
        array_push(results->arr, r);
        value_decref(r);
        if (err && first) value_decref(err);
        else if (err) first = err;
    }
    if (!first) return results;
    value_decref(results);
    return rethrow(ig, first);
}

/* the result of whichever is done first */
static Value *native_async_race(Interp *ig, Value **a, int n) {
    if (n < 1 || VAL_TAG(a[0]) != XS_ARRAY || a[0]->arr->len == 0)
        return value_incref(XS_NULL_VAL);
    XSArray *ts = a[0]->arr;
    for (;;) {
        for (int i = 0; i < ts->len; i++) {
            if (!async_ready(ig, ts->items[i])) continue;
            Value *err;
            Value *r = async_await_value(ig, ts->items[i], &err);
            if (!err) return r;
            value_decref(r);
            return rethrow(ig, err);
        }
        async_poll();
        xs_sleep_seconds(0.001);
    }
}

static Value *native_async_resolve(Interp *ig, Value **a, int n) {
    (void)ig;
    return task_value("resolved", "_result", n > 0 ? a[0] : XS_NULL_VAL);
}

static Value *native_async_reject(Interp *ig, Value **a, int n) {
    (void)ig;
    if (n > 0) return task_value("rejected", "_error", a[0]);
    Value *why = xs_str("rejected");
    Value *t = task_value("rejected", "_error", why);
    value_decref(why);
    return t;
}

Value *make_async_module(void) {
    XSMap *m = map_new();
    map_take(m, "spawn",   xs_native(native_async_spawn));
    map_take(m, "sleep",   xs_native(native_async_sleep));
    map_take(m, "channel", xs_native(native_async_channel));
    map_take(m, "select",  xs_native(native_async_select));
    map_take(m, "all",     xs_native(native_async_all));
    map_take(m, "race",    xs_native(native_async_race));
    map_take(m, "resolve", xs_native(native_async_resolve));
    map_take(m, "reject",  xs_native(native_async_reject));
    return xs_module(m);
}
