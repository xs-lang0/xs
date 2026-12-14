/* the part of pthreads the source uses, for Microsoft's compiler */
#ifndef XS_MSVC_PTHREAD_H
#define XS_MSVC_PTHREAD_H
#include <windows.h>
#include <process.h>
#include <stdlib.h>
#include <errno.h>
#include <time.h>

typedef SRWLOCK            pthread_mutex_t;
typedef CONDITION_VARIABLE pthread_cond_t;
typedef HANDLE             pthread_t;
typedef int                pthread_attr_t;
#define PTHREAD_MUTEX_INITIALIZER SRWLOCK_INIT
#define PTHREAD_COND_INITIALIZER  CONDITION_VARIABLE_INIT

#define pthread_mutex_init(m, a)    (InitializeSRWLock(m), 0)
#define pthread_mutex_destroy(m)    ((void)(m), 0)
#define pthread_mutex_lock(m)       (AcquireSRWLockExclusive(m), 0)
#define pthread_mutex_unlock(m)     (ReleaseSRWLockExclusive(m), 0)
#define pthread_cond_init(c, a)     (InitializeConditionVariable(c), 0)
#define pthread_cond_destroy(c)     ((void)(c), 0)
#define pthread_cond_signal(c)      (WakeConditionVariable(c), 0)
#define pthread_cond_broadcast(c)   (WakeAllConditionVariable(c), 0)
#define pthread_cond_wait(c, m)     (SleepConditionVariableSRW(c, m, INFINITE, 0) ? 0 : EINVAL)

struct xs_pthread_start { void *(*fn)(void *); void *arg; };
static unsigned __stdcall xs_pthread_run(void *p) {
    struct xs_pthread_start s = *(struct xs_pthread_start *)p;
    free(p);
    s.fn(s.arg);
    return 0;
}
static inline int pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg) {
    struct xs_pthread_start *s = (struct xs_pthread_start *)malloc(sizeof *s);
    (void)a;
    if (!s) return ENOMEM;
    s->fn = fn;
    s->arg = arg;
    *t = (HANDLE)_beginthreadex(NULL, 0, xs_pthread_run, s, 0, NULL);
    if (!*t) { free(s); return EAGAIN; }
    return 0;
}
static inline int pthread_join(pthread_t t, void **ret) {
    if (ret) *ret = NULL;
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    return 0;
}
static inline int pthread_detach(pthread_t t) { CloseHandle(t); return 0; }
#endif
