#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "core/xs_compat.h"
#include "runtime/interp.h"
#include "runtime/builtins.h"
#include "runtime/concurrent.h"
#include "runtime/error.h"
#include "core/value.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

/* threads */
#include "core/xs_thread.h"

/* The same tasks `spawn` makes, so `await` takes them too. The VM passes
   no interpreter, and has its own table of them. */
static Value *native_thread_spawn(Interp *ig, Value **a, int n) {
    if (n < 1 || !value_is_callable(a[0])) {
        xs_runtime_error(span_zero(), "TypeError", NULL, "thread.spawn needs a function");
        return value_incref(XS_NULL_VAL);
    }
    Value *task;
#ifdef XSC_ENABLE_VM
    if (!ig) {
        extern _Thread_local struct VM *g_vm_for_invoke;
        Value *vm_spawn_real(struct VM *parent, Value *closure);
        task = vm_spawn_real(g_vm_for_invoke, a[0]);
    } else
#endif
    task = xs_spawn_thread(ig, a[0]);
    if (VAL_TAG(task) == XS_MAP) map_take(task->map, "status", xs_str("running"));
    return task;
}

static Value *native_thread_join(Interp *ig, Value **a, int n) {
    Value *id = n > 0 && VAL_TAG(a[0]) == XS_MAP ? map_get_lit(a[0]->map, "_task_id") : NULL;
    if (!id || VAL_TAG(id) != XS_INT) {
        xs_runtime_error(span_zero(), "TypeError", NULL, "thread.join needs what thread.spawn returned");
        return value_incref(XS_NULL_VAL);
    }
    int errored = 0;
    Value *err = NULL, *r;
#ifdef XSC_ENABLE_VM
    if (!ig) {
        Value *vm_await_task(int task_id, int *errored_out, Value **err_out);
        r = vm_await_task((int)VAL_INT(id), &errored, &err);
    } else
#endif
    r = xs_await_task_ex((int)VAL_INT(id), &errored, &err);
    map_take(a[0]->map, "status", xs_str("joined"));
    if (err) {
        /* it threw: so does the join */
        if (ig) {
            if (ig->cf.value) value_decref(ig->cf.value);
            ig->cf.signal = CF_THROW;
            ig->cf.value  = err;
        } else {
            if (g_xs_pending_throw) value_decref(g_xs_pending_throw);
            g_xs_pending_throw = err;
        }
    }
    return r;
}

static Value *native_thread_id(Interp *ig, Value **a, int n) {
    (void)ig; (void)a; (void)n;
    return xs_int((int64_t)xs_thread_self_id());
}

static Value *native_thread_cpu_count(Interp *ig, Value **a, int n) {
    (void)ig; (void)a; (void)n;
#if defined(_SC_NPROCESSORS_ONLN)
    return xs_int(sysconf(_SC_NPROCESSORS_ONLN));
#else
    return xs_int(1);
#endif
}

static Value *native_thread_sleep(Interp *ig, Value **a, int n) {
    (void)ig;
    if (n < 1) return value_incref(XS_NULL_VAL);
    double secs = 0.0;
    if (VAL_TAG(a[0]) == XS_FLOAT) secs = a[0]->f;
    else if (VAL_TAG(a[0]) == XS_INT) secs = (double)VAL_INT(a[0]);
    xs_thread_sleep_ns(secs);
    return value_incref(XS_NULL_VAL);
}

/* cross-platform mutex implementation */

static xs_mutex_t *mutex_from_map(XSMap *m) {
    Value *pv = map_get(m, "_ptr");
    if (!pv || VAL_TAG(pv) != XS_INT) return NULL;
    return (xs_mutex_t *)(uintptr_t)VAL_INT(pv);
}

static Value *native_mutex_lock_fn(Interp *ig, Value **a, int n) {
    (void)ig; (void)a; (void)n;
    /* 'self' is passed as the first argument by the method-call dispatch */
    if (n < 1 || (VAL_TAG(a[0]) != XS_MAP && VAL_TAG(a[0]) != XS_MODULE))
        return value_incref(XS_FALSE_VAL);
    xs_mutex_t *mtx = mutex_from_map(a[0]->map);
    if (!mtx) return value_incref(XS_FALSE_VAL);
    int err = xs_mutex_lock(mtx);
    if (err == 0) map_set(a[0]->map, "locked", XS_TRUE_VAL);
    return err == 0 ? value_incref(XS_TRUE_VAL) : value_incref(XS_FALSE_VAL);
}

static Value *native_mutex_unlock_fn(Interp *ig, Value **a, int n) {
    (void)ig; (void)a; (void)n;
    if (n < 1 || (VAL_TAG(a[0]) != XS_MAP && VAL_TAG(a[0]) != XS_MODULE))
        return value_incref(XS_FALSE_VAL);
    xs_mutex_t *mtx = mutex_from_map(a[0]->map);
    if (!mtx) return value_incref(XS_FALSE_VAL);
    int err = xs_mutex_unlock(mtx);
    if (err == 0) map_set(a[0]->map, "locked", XS_FALSE_VAL);
    return err == 0 ? value_incref(XS_TRUE_VAL) : value_incref(XS_FALSE_VAL);
}

static Value *native_mutex_try_lock_fn(Interp *ig, Value **a, int n) {
    (void)ig; (void)a; (void)n;
    if (n < 1 || (VAL_TAG(a[0]) != XS_MAP && VAL_TAG(a[0]) != XS_MODULE))
        return value_incref(XS_FALSE_VAL);
    xs_mutex_t *mtx = mutex_from_map(a[0]->map);
    if (!mtx) return value_incref(XS_FALSE_VAL);
    int err = xs_mutex_trylock(mtx);
    if (err == 0) {
        map_set(a[0]->map, "locked", XS_TRUE_VAL);
        return value_incref(XS_TRUE_VAL);
    }
    return value_incref(XS_FALSE_VAL);
}

static Value *native_mutex_destroy_fn(Interp *ig, Value **a, int n) {
    (void)ig; (void)a; (void)n;
    if (n < 1 || (VAL_TAG(a[0]) != XS_MAP && VAL_TAG(a[0]) != XS_MODULE))
        return value_incref(XS_NULL_VAL);
    xs_mutex_t *mtx = mutex_from_map(a[0]->map);
    if (mtx) {
        xs_mutex_destroy(mtx);
        free(mtx);
        /* Clear the pointer so double-destroy is harmless */
        map_take(a[0]->map, "_ptr", xs_int(0));
    }
    return value_incref(XS_NULL_VAL);
}

static Value *native_thread_mutex(Interp *ig, Value **a, int n) {
    (void)ig; (void)a; (void)n;
    xs_mutex_t *mtx = xs_malloc(sizeof(xs_mutex_t));
    if (xs_mutex_init(mtx) != 0) {
        free(mtx);
        return value_incref(XS_NULL_VAL);
    }
    XSMap *m = map_new();
    /* Store the mutex pointer as an opaque int (same pattern as XSBuf) */
    map_take(m, "_ptr", xs_int((int64_t)(uintptr_t)mtx));
    map_set(m, "locked", XS_FALSE_VAL);
    map_take(m, "lock",    xs_native(native_mutex_lock_fn));
    map_take(m, "unlock",  xs_native(native_mutex_unlock_fn));
    map_take(m, "try_lock", xs_native(native_mutex_try_lock_fn));
    map_take(m, "destroy", xs_native(native_mutex_destroy_fn));
    return xs_module(m);
}

Value *make_thread_module(void) {
    XSMap *m = map_new();
    map_take(m, "spawn",     xs_native(native_thread_spawn));
    map_take(m, "join",      xs_native(native_thread_join));
    map_take(m, "id",        xs_native(native_thread_id));
    map_take(m, "cpu_count", xs_native(native_thread_cpu_count));
    map_take(m, "sleep",     xs_native(native_thread_sleep));
    map_take(m, "mutex",     xs_native(native_thread_mutex));
    return xs_module(m);
}
