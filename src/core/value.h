#ifndef VALUE_H
#define VALUE_H

#include "core/xs.h"

Value *xs_null(void);
Value *xs_bool(int b);
Value *xs_int(int64_t i);
Value *xs_int_boxed(int64_t i);   /* for ints too wide to tag */
static inline Value *xs_int_inl(int64_t i) {
    return xs_fits_smi(i) ? xs_int_to_smi(i) : xs_int_boxed(i);
}
#define xs_int(i) xs_int_inl(i)
Value *xs_float(double f);
Value *xs_str(const char *s);
Value *xs_str_n(const char *s, size_t n);
Value *xs_str_cat(Value *a, Value *b);
Value *xs_str_take(char *buf);   /* owns buf (malloc'd, NUL-terminated) */
Value *xs_char(char c);
Value *xs_array_new(void);
Value *xs_tuple_new(void);
Value *xs_map_new(void);
Value *xs_func_new(XSFunc *fn);
Value *xs_func_take(XSFunc *fn);
Value *xs_native(NativeFn fn);
Value *xs_range(int64_t start, int64_t end, int inclusive);
Value *xs_range_step(int64_t start, int64_t end, int inclusive, int64_t step);
Value *xs_module(XSMap *m);
Value *xs_regex(const char *pattern);
Value *xs_bigint_val(XSBigInt *b);
Value *xs_overload_new(void);
Value *xs_duration(int64_t ns);

extern Value *XS_NULL_VAL;
extern Value *XS_TRUE_VAL;
extern Value *XS_FALSE_VAL;
extern Value *XS_DELETED_VAL; /* tombstone for del'd local slots; pointer identity only */
extern Value *XS_UNSET_VAL;   /* top-level slot whose declaration hasn't run yet; pointer identity only */

Value *value_incref(Value *v);
void   value_decref(Value *v);
void   value_free_slow(Value *v);   /* the refcount reached zero */

/* Small ints are tagged pointers with no refcount, and they are most of
   what gets counted, so the check happens inline and only real objects
   pay for a call. The functions above still exist for anything built
   against an older header. */
static inline Value *value_incref_inl(Value *v) {
    if (v && !xs_is_smi(v)) v->refcount++;
    return v;
}
static inline void value_decref_inl(Value *v) {
    if (!v || xs_is_smi(v)) return;
    if (--v->refcount <= 0) value_free_slow(v);
}
#define value_incref(v) value_incref_inl(v)
#define value_decref(v) value_decref_inl(v)

int     value_truthy(Value *v);
int     value_is_callable(Value *v);
int     value_is_type(Value *v, const char *name);
Value  *collection_items(Value *v);   /* borrowed */
char   *value_repr(Value *v);
char   *value_str(Value *v);
int     value_equal(Value *a, Value *b);
int     value_cmp(Value *a, Value *b);
int     value_in_range(Value *v, Value *lo, Value *hi, int inclusive);
/* method helpers the interpreter and the VM share */
Value  *xs_str_char_at(const char *s, int slen, int64_t idx);
Value  *xs_str_truncate(const char *s, int slen, int64_t maxlen, const char *suffix);
Value  *xs_str_pad(const char *s, int64_t width, Value *fill, int where);   /* where: 0 left, 1 right, 2 both */
Value  *xs_str_from_chars(XSArray *a);
Value *xs_num_radix_str(Value *v, int radix);
Value *xs_str_chars(Value *v);   /* of a string: its characters */
int64_t xs_str_char_pos(const char *s, const char *at);   /* -1 for NULL */
Value *xs_str_slice_chars(const char *s, int64_t start, int64_t end, int has_end);
Value *xs_str_range_chars(const char *s, XSRange *r);
Value *xs_map_key_arg(Value *m, const char *method, Value *k);
int    value_in_nothing(Value *v);   /* `x in v` is an error */   /* of an int, a big one too */
Value  *xs_int_radix_str(int64_t v, int radix);
Value  *range_to_array(XSRange *r);
int64_t range_count(XSRange *r);
int     range_has(XSRange *r, int64_t v);
int     value_in(Value *coll, Value *x);
Value  *value_copy(Value *v);

XSArray *array_new(void);
void     array_push(XSArray *a, Value *v);
/* like array_push, but takes the caller's reference to v */
void     array_take(XSArray *a, Value *v);
Value   *array_get(XSArray *a, int i);
void     array_free(XSArray *a);

XSMap  *map_new(void);
uint32_t map_hash_key(const char *k);
Value  *map_get_hashed(XSMap *m, const char *k, uint32_t h);
/* map_get for a string literal key: the hash is worked out once per call
   site instead of on every lookup (the runtime's own "__type"-style keys
   are looked up constantly) */
#if defined(_MSC_VER)
#define map_get_lit(m, lit) map_get((m), (lit))
#else
#define map_get_lit(m, lit) __extension__ ({                    \
        static uint32_t _xs_lit_h; static int _xs_lit_ok;        \
        if (!_xs_lit_ok) { _xs_lit_h = map_hash_key(lit); _xs_lit_ok = 1; } \
        map_get_hashed((m), (lit), _xs_lit_h); })
#endif
void    map_set(XSMap *m, const char *k, Value *v);
/* Convenience for freshly-allocated values: stores into the map (which
 * bumps its own ref) and then drops the caller's +1. Lets stdlib
 * registration sites like `map_take(m, "sin", xs_native(f))` avoid
 * leaking the unowned temporary. */
void    map_take(XSMap *m, const char *k, Value *v);
Value  *map_get(XSMap *m, const char *k);
int     map_has(XSMap *m, const char *k);
void    map_del(XSMap *m, const char *k);
char  **map_keys(XSMap *m, int *len_out);
void    map_free(XSMap *m);
/* frees the map and its tables but not the keys/values in them (the GC
   uses it once it has dealt with those itself) */
void    map_free_storage(XSMap *m);
void    map_set_proto(XSMap *m, Value *proto);
/* an interpreter instance's method: its own if it has any, else its class's */
Value  *inst_method(XSInst *inst, const char *name);
Value  *map_get_at(XSMap *m, const char *k, int *bucket_out);

XSFunc *func_new(const char *name, Node **params, int nparams, Node *body, Env *closure);
XSFunc *func_new_ex(const char *name, Node **params, int nparams, Node *body, Env *closure,
                     Node **default_vals, int *variadic_flags);
void    func_free(XSFunc *fn);

void value_init_singletons(void);
void value_free_singletons(void);

#endif /* VALUE_H */
