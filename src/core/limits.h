#ifndef XS_LIMITS_H
#define XS_LIMITS_H

#include <stdint.h>
#include <stddef.h>

/* Runtime resource limits for the VM / interpreter / JIT.
   Limits are thread-local; each context running on its own thread
   gets independent counters. A value of 0 means "no limit". */

typedef enum {
    XS_LIMIT_NONE       = 0,
    XS_LIMIT_INSTRUCTIONS,
    XS_LIMIT_WALL_TIME,
    XS_LIMIT_MEMORY
} XSLimitKind;

/* Reset all counters and clear any pending exceeded flag. Does not
   clear the configured caps. Call at the start of every top-level
   eval / vm_run so budgets are per-invocation, not per-process. */
void    xs_limits_reset(void);

/* Clear both counters and configured caps. Returns to "no limits". */
void    xs_limits_clear(void);

/* Configure caps. 0 disables that particular limit. */
void    xs_limits_set_instructions(uint64_t budget);
void    xs_limits_set_wall_time_ms(uint64_t ms);
void    xs_limits_set_memory_bytes(size_t bytes);

/* Query current configuration and usage. */
uint64_t xs_limits_get_instructions_budget(void);
uint64_t xs_limits_get_instructions_used(void);
uint64_t xs_limits_get_wall_time_budget_ms(void);
size_t   xs_limits_get_memory_budget(void);
size_t   xs_limits_get_memory_rss(void);

/* Returns non-zero (the XSLimitKind) if any limit has been exceeded.
   Once tripped, stays tripped until xs_limits_reset(). */
int     xs_limits_exceeded(void);

/* Hot-path tick. Increments the instruction counter and, every N
   ticks, checks wall-time and memory caps. Returns non-zero if a
   limit was just exceeded; the caller should raise a catchable
   runtime error (see xs_limits_throw). */
int     xs_limits_tick(void);

/* Non-zero while any cap is configured. The interpreter and the VM tick
   only then, so a program without limits pays one predictable branch
   per instruction instead of a call (instructions are only counted while
   a cap is set). */
extern __thread int g_xs_limits_on;
#define XS_LIMITS_TICK() (__builtin_expect(g_xs_limits_on, 0) && xs_limits_tick())

/* Slow-path check. Verifies all configured limits. Use this at
   coarse boundaries (statement head in the interpreter, every few
   hundred VM opcodes). Returns non-zero if exceeded. */
int     xs_limits_check(void);

/* Human-readable name of the tripped limit, or "none". Callers that
   want to raise a catchable runtime error should inline the
   xs_runtime_error call themselves -- limits.c intentionally does not
   depend on runtime/error.c so unit tests and the WASM build can link
   it without pulling in the whole runtime. */
const char *xs_limits_exceeded_name(void);

/* Non-zero once less than a quarter of the calling thread's C stack is
   left (0 where the bounds can't be read). Deep recursion in the
   parser, compiler and interpreter checks it to stop with an error
   instead of running off the end of the stack. */
int     xs_stack_nearly_full(void);

#endif
