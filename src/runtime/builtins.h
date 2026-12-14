#ifndef BUILTINS_H
#define BUILTINS_H

#include "core/value.h"
#include <stdio.h>

struct Interp;

void stdlib_register(struct Interp *i);

/* One line from f, without its \n or \r\n, however long; NULL at end of
   input. The caller frees it. input(), io.read_line and friends use it. */
char *xs_read_line(FILE *f);
/* stdin, or the file --stdin pointed it at */
FILE *xs_stdin(void);

/* Lazy stdlib lookup. Returns a fresh module Value (caller owns the
   ref), or NULL if the name isn't a stdlib module. Called by
   NODE_IMPORT and OP_IMPORT after env / globals lookup misses. */
Value *stdlib_load_module(struct Interp *i, const char *name);
int stdlib_has_module(const char *name);
const char *stdlib_closest_module(const char *name);
/* the entry file of an installed package, in any of the places packages
   live; 0 if there is none by that name */
int xs_package_path(const char *name, char *out, size_t cap);
/* raise the catchable error for an import that found nothing */
void xs_import_error(const char *name);
void xs_import_item_error(const char *item);

/* call_value for natives that deal with the callback's errors themselves:
   what it threw comes back in *err (owned), else *err is NULL. */
Value *call_value_catching(struct Interp *i, Value *callee, Value **args, int argc,
                           const char *label, Value **err);
Value *call_value(struct Interp *i, Value *callee, Value **args, int argc,
                  const char *call_site);

/* True when v is a callable whose body has been proven pure by the
   static analyzer. False for non-functions, native builtins (purity
   not tracked at the C level), and impure user functions. */
int    rt_is_pure(Value *v);

/* type(v): what every backend reports for a value */
Value *builtin_type(struct Interp *i, Value **args, int argc);
/* the math globals, shared with the VM */
Value *builtin_abs(struct Interp *i, Value **args, int argc);
Value *builtin_min(struct Interp *i, Value **args, int argc);
Value *builtin_max(struct Interp *i, Value **args, int argc);
Value *builtin_pow(struct Interp *i, Value **args, int argc);
Value *builtin_sqrt(struct Interp *i, Value **args, int argc);
Value *builtin_floor(struct Interp *i, Value **args, int argc);
Value *builtin_ceil(struct Interp *i, Value **args, int argc);
Value *builtin_round(struct Interp *i, Value **args, int argc);
Value *builtin_log(struct Interp *i, Value **args, int argc);
Value *builtin_sin(struct Interp *i, Value **args, int argc);
Value *builtin_cos(struct Interp *i, Value **args, int argc);
Value *builtin_tan(struct Interp *i, Value **args, int argc);

// module factories (tree-walker + VM)
Value *make_math_module(void);
Value *make_time_module(void);
Value *make_string_module(void);
Value *make_path_module(void);
Value *make_base64_module(void);
Value *make_hash_module(void);
Value *make_uuid_module(void);
Value *make_collections_module(void);
Value *make_random_module(void);
Value *make_json_module(void);
Value *make_log_module(void);
Value *make_fmt_module(void);
Value *make_csv_module(void);
Value *make_url_module(void);
Value *make_re_module(void);
Value *make_process_module(void);
Value *make_io_module(void);
Value *make_os_module(struct Interp *ig);

/* shared stdlib helpers exposed across the split builtins files */
int   xs_io_mkdirs(const char *path);
extern int    g_xs_argc;
extern char **g_xs_argv;
extern int    g_xs_user_argc;
extern char **g_xs_user_argv;
void xs_set_user_args(int argc, char **argv);
Value *make_async_module(void);
Value *make_net_module(void);
Value *make_crypto_module(void);
Value *make_thread_module(void);
Value *make_buf_module(void);
Value *make_encode_module(void);
Value *make_db_module(void);
Value *make_cli_module(void);
Value *make_ffi_module(void);
Value *make_reflect_module(void);
Value *make_gc_module(void);
Value *make_toml_module(void);
Value *make_http_module(void);
Value *make_fs_module(void);
Value *make_test_module(void);
Value *make_tracing_module(void);

/* Result / Option. Ok(v), Err(e) and Some(v) are enum values whose type
   is their variant (so they print as Ok(42)); None is null. The methods
   below are the same in the interpreter and the VM, which pass their own
   way of calling a function value. */
typedef Value *(*XSCallFn)(void *ctx, Value *fn, Value **args, int argc);
Value *xs_make_result(const char *variant, Value *payload);
int    xs_is_result(Value *v);
int    xs_is_result_method(const char *name);
Value *xs_result_method(Value *obj, const char *name, Value **args, int argc,
                        XSCallFn call, void *ctx);
int    xs_result_is_err(Value *v);
Value *xs_result_unwrap_ok(Value *v);

/* sum / product / mean of numbers, past 64 bits; an error names who */
Value *builtin_format(Interp *i, Value **args, int argc);
Value *xs_fold_numbers(Value **items, int n, int mul, const char *who);
Value *xs_mean_numbers(Value **items, int n, const char *who);
int    xs_num_arg(Value **args, int argc, int k, const char *fn, double *out);

#endif
