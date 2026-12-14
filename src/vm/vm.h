#ifndef VM_H
#define VM_H
#include "vm/bytecode.h"
#include "core/value.h"

#ifdef XSC_ENABLE_TRACER
#include "tracer/tracer.h"
#endif

#define VM_STACK_INIT    4096
#define VM_FRAMES_INIT    256
#define VM_TRY_STACK_MAX 64
#define VM_DEFER_MAX     64
#define VM_YIELD_MAX     1024
#define VM_MAX_TASKS     64

typedef struct {
    Value *fn;
    Value *result;
    int    done;
} VMTask;

typedef struct {
    Instruction *catch_ip;
    Value      **stack_top;  /* sp at TRY_BEGIN (for unwinding) */
    /* For handle/effect tries: number of locals declared in the
     * enclosing function BEFORE this handle. Used to scope the
     * arm-state snapshot in OP_EFFECT_RESUME so multi-shot replay
     * preserves outer-frame locals (e.g. `var r = []` declared
     * outside the handle) but still captures arm-locals (e.g.
     * loop counter `var i = 0`) that nested arms would otherwise
     * stomp. -1 for non-handle try frames. */
    int          handle_local_base;
} TryEntry;

/* open upvalue points to stack slot; closed holds its own copy */
typedef struct Upvalue {
    Value          **ptr;
    Value           *closed_val;
    int              is_open;
    int              refcount;
    struct Upvalue  *next;
} Upvalue;

typedef struct {
    Instruction *defer_ip;
    Value       *fn;   /* the defer body as a closure, called by the stub at defer_ip */
} DeferEntry;

/* call frame */
typedef struct {
    Value       *closure_val;
    Instruction *ip;
    Value      **base;
    TryEntry     try_stack[VM_TRY_STACK_MAX];
    int          try_depth;
    DeferEntry   defer_stack[VM_DEFER_MAX];
    int          defer_depth;
    /* defers past the first VM_DEFER_MAX; one frame slot owns it, and
       it goes away once the frame is back down to VM_DEFER_MAX */
    DeferEntry  *defer_extra;
    int          defer_extra_cap;
    Instruction *defer_return_ip;
    /* which parameters the caller passed (OP_ARG_GIVEN): the first n
       for a plain call, which stores n; a call with named arguments
       stores a bitmask with the top bit set instead. A left-out
       parameter is null in its slot until its default fills it, which
       an explicit null argument doesn't get. */
    uint64_t     args_given;
    int          is_generator;
    Value       *yield_arr;
    int          yield_index;
    /* Set when this frame is the constructor-init call invoked by
       OP_MAKE_INST. Only this frame's OP_RETURN consumes vm->init_inst,
       so a nested super.init(...) returning while init_inst is still
       held doesn't strip values from the outer init's operand stack. */
    int          owns_init_inst;
} CallFrame;

typedef struct {
    CallFrame  *frames;
    int         frames_cap;
    int         frame_count;
    int         sp_off;          /* offset from stack base */
    int         stack_top_off;   /* handler frame's sp at TRY_BEGIN */
    int         valid;
    /* Multi-shot snapshot: stack values for the suspended-body range
     * [stack_top_off .. sp_off) at perform time, each ref-counted.
     * Capturing only that slice (rather than the whole stack) leaves
     * the handler's own frame state untouched so a closure-mutated
     * outer var in the arm body persists across resume; the second
     * resume still sees the captured suspended-frames slots. */
    Value     **stack_snapshot;
    int         snapshot_len;
    int         snapshot_cap;
    /* Arm-body snapshot for multi-shot resume. When the handler arm
     * calls resume, we snapshot the arm's frames + stack here, then
     * restore the body. Once the body completes, OP_HANDLE_BODY_END
     * swaps in the saved arm state and the second resume can replay
     * the body snapshot above as many times as it likes. */
    int         in_resume;
    CallFrame  *arm_frames;
    int         arm_frames_cap;
    int         arm_frame_count;
    int         arm_sp_off;
    Value     **arm_stack_snapshot;
    int         arm_snapshot_len;
    int         arm_snapshot_cap;
    /* First slot index belonging to the handle's body+arms. Locals at
     * lower indices are outer-frame state (e.g. `var r = []` declared
     * before the handle) and stay live across resume; arm-state and
     * body-inside-handle locals are in [arm_local_base, max). The
     * snapshot covers only the in-handle slice so an outer-arm
     * restore doesn't undo modifications inner arms made to outer
     * locals. */
    int         arm_local_base;
    /* frames[handler_frame+1 .. frame_count) left the live stack when
       the effect was performed: while owns_frames is set the snapshot
       holds a reference to each one's closure (and defers), and every
       resume gives the live copy references of its own */
    int         handler_frame;
    int          handler_try;     /* its entry on that frame's try stack */
    int          tries;           /* try entries the arm runs outside of */
    int          resumed;         /* the arm has called resume */
    int         owns_frames;
} EffectCont;

typedef struct VM {
    Value     **stack;
    int         stack_cap;
    Value     **sp;
    CallFrame  *frames;
    int         frames_cap;
    int         frame_count;
    Upvalue    *open_upvalues;
    XSMap      *globals;
    int         main_called;
    Value      *init_inst;
    Value      *spawn_task;
    VMTask      tasks[VM_MAX_TASKS];
    int         n_tasks;
    EffectCont  eff_cont;
    /* LIFO stack of suspended continuations. Nested perform/handle
     * pairs each push a fresh snapshot so the inner handler's resume
     * lands on the inner body, and the outer handler's resume still
     * has its own captured frames + stack to rewind to. Heap-allocated
     * to keep the VM struct small (the JIT hardcodes a few VM offsets;
     * a fixed inline array would shift the rest of the struct). */
    EffectCont *eff_stack;
    int         eff_stack_count;
    int         eff_stack_cap;
#ifdef XSC_ENABLE_TRACER
    XSTracer   *tracer;
#endif
    /* When non-zero, vm_dispatch returns to its caller after each
       opcode instead of looping. The JIT relies on this to drive a
       single instruction per emitted call. */
    int         single_step;
    /* Sentinel set by vm_dispatch to signal it returned because of
       single_step rather than because the program finished. The JIT
       checks this to know whether to dispatch the next instruction. */
    int         step_yielded;
    /* the last single step unwound a throw to a handler (catch or defer)
       and stopped there, before the handler's first op */
    int         step_unwound;
    /* Cached &stack[stack_cap - 16]. Recomputed by vm_grow_stack and
       in vm_new. Lets the JIT loop-top headroom check be a single
       cmp+jl instead of an arithmetic recompute every iteration. */
    Value     **stack_soft_limit;
    /* Monotonic counter bumped on every OP_STORE_GLOBAL. OP_LOAD_GLOBAL
       inline caches stash the version they observed; a mismatch forces
       a fresh map lookup. Lets hot code (fib calling itself) skip the
       repeated hashmap lookup without losing correctness when a program
       actually reassigns a global. */
    uint64_t    global_version;
    /* Exception unwinding state. When OP_THROW encounters a frame with
       pending defers but no try, it has to run those defers before the
       frame is popped; pending_throw_exc parks the in-flight value
       across the defer run so OP_RETURN's defer-drain completion can
       pick it up and continue unwinding. Lives on the VM rather than
       on CallFrame so the JIT's hardcoded FRAME_SIZE stays stable. */
    int         pending_throw_frame;
    /* errors don't unwind past this many frames: they're another
       vm_dispatch's, see vm_unwind_pending */
    int          unwind_stop;
    /* handles on their way out: an arm finished without resuming, and
       the body is being left like an error would leave it. The last is
       the one being unwound (a finally on the way can start another). */
    struct HandleExit {
        Value       *value;
        Instruction *ip;
        int          frame, try_at, top;
    }           *exits;
    int          n_exits, cap_exits;
    Value      *pending_throw_exc;
    /* When non-zero, an unhandled OP_THROW captures the exception value
       on this VM (uncaught_thread_exc) instead of printing it to stderr.
       Used by spawn workers so a throw can be surfaced via the future. */
    int         is_thread_worker;
    Value      *uncaught_thread_exc;
    /* A generator's VM: the value its frame just yielded (vm_dispatch
       returns to the resumer with it), and the flag that lets the
       generator's own frame be pushed instead of making a generator. */
    Value      *gen_yield_val;
    int         gen_building;
    /* Stack of in-flight nurseries. Each entry collects the spawn task
       ids registered while its body was executing; OP_NURSERY_END awaits
       every id then drops the entry. Lets `nursery { spawn x; spawn y; }`
       run children in parallel and still join before the block exits. */
    int       **nursery_stack;
    int        *nursery_lens;
    int        *nursery_caps;
    int        *nursery_ids;       /* per-depth: this nursery's instance id */
    int        *nursery_prev_ids;  /* per-depth: tls_nursery_id at BEGIN */
    int         nursery_depth;
    int         nursery_stack_cap;
} VM;

VM  *vm_new(void);
void vm_free(VM *vm);
int  vm_run(VM *vm, XSProto *proto);
/* Run exactly one bytecode instruction from the current frame's ip.
   Returns 0 to continue, 1 if the program finished (frame_count==0),
   negative on error. Used by the JIT-generated machine code. */
int  vm_step(VM *vm);
int  vm_step_jit(VM *vm);  /* faster variant for JIT (assumes single_step=1) */
int  vm_jit_pending_throw(void);  /* compiled code in a try asks after a helper call */
void vm_grow_stack(VM *vm); /* exposed for JIT's loop-top capacity check */
int  vm_call_closure_fast(VM *vm, int argc);  /* JIT OP_CALL fast path */
int  vm_tail_call_jit(VM *vm, int argc);      /* JIT OP_TAIL_CALL */
int  vm_method_call_fast(VM *vm, int argc);   /* JIT OP_METHOD_CALL fast path */
int  vm_return_fast(VM *vm);                  /* JIT OP_RETURN fast path */
Value *vm_load_global_ic(VM *vm, int ip_idx, uint16_t const_idx);  /* JIT IC */
/* Direct helpers for hot dispatched ops. The JIT calls them in place
   of going through vm_step_jit so the per-instruction dispatch tax
   (limits tick + instr fetch + switch) is avoided on the hot path.
   Both consume their operands (the +1 references transfer in) and
   return a fresh +1 result. */
Value *vm_concat_fast(Value *a, Value *b);
Value *vm_iter_get_fast(Value *iter, Value *idx, int want_pairs);
Value *vm_float_neg(Value *v);
Value *vm_index_get_fast(Value *col, Value *idx);
Value *vm_str_eq_fast(Value *a, Value *b, int invert);
int    vm_str_eq_branch(Value *a, Value *b, int take_when_equal);
Value *vm_make_array_fast(VM *vm, int n, int is_tuple);
Value *vm_make_map_fast(VM *vm, int npairs);
/* Set up the top frame for `proto` then hand control to `entry` (which
   must be a function pointer to JIT-emitted machine code that takes
   the VM and returns an exit code). vm_run_with sweeps the same global
   state as vm_run on entry/exit so the two backends stay swappable. */
int  vm_run_with(VM *vm, XSProto *proto, int (*entry)(VM *));
/* Invoke a callable Value (XS_CLOSURE / XS_FUNC / XS_NATIVE) on a fresh
   VM frame and return the result. Used by interp-side native callbacks
   that receive a closure produced by the bytecode compiler. */
Value *vm_invoke_public(VM *vm, Value *fn, Value **args, int argc);
/* Most-recently-active VM, set by vm_run/vm_run_with so interp-side
   helpers can dispatch into the bytecode backend without plumbing a
   VM* through every native. NULL outside vm_run. Thread-local because
   spawn-workers each run their own VM. */
extern _Thread_local VM *g_vm_for_invoke;
void upvalue_close_all(Upvalue **list, Value **cutoff);

#endif /* VM_H */
