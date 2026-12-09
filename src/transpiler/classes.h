#ifndef XS_TRANSPILER_CLASSES_H
#define XS_TRANSPILER_CLASSES_H

#include "core/ast.h"

/* Rewrites classes and types into what the C and WASM targets can emit:
   types declared inside functions move to the top level, and a class with
   a base gets the base's fields and methods as its own, with super.m(...)
   calling a copy of the base's m. Returns NULL, or what it found that it
   can't rewrite. */
const char *lower_classes(Node *program);

/* Rewrites calls to a fn declared once in the program so they pass
   exactly its parameters. Named arguments go to their positions (all
   the arguments evaluated into temporaries first, in source order); a
   parameter nothing gives gets the identifier XS_MISSING_ARG, which a
   target emits as its "not passed" value so the fn's default applies
   to it. With pack_rest, what goes to a rest parameter is passed as one
   array, for targets whose functions take a fixed number of values. */
#define XS_MISSING_ARG "__xs_missing"
void lower_calls(Node *program, int pack_rest);

/* Makes a try's finally run on every way out of it: a copy goes in
   front of each return, and each break / continue that leaves the try
   (the target's own finally handles the rest: falling through, and a
   throw). For targets that run a finally only on those. */
void lower_finally(Node *program);
/* what lower_finally calls before a jump out of a try's body: a
   target that keeps a handler per try pops it there */
#define XS_LEAVE_TRY "__xs_leave_try"

/* Sends a call to a builtin method of strings, arrays, maps or numbers
   that the target doesn't do itself (it isn't in native, a NULL-ended
   list) to the XS version in methods.c, when the receiver is one of
   those values; the versions used go in at the top of the program. */
void lower_methods(Node *program, const char *const *native, const char *const *libm);

/* calls to the function from become calls to to */
void rename_calls(Node *program, const char *from, const char *to);

/* Operator methods (impl P { fn +(self, o) }) become methods named
   __op_add and so on, and the operators they overload call them when
   the left operand's type has one. */
void lower_operators(Node *program);

/* calls f on the slot of every child of n (wasm.c) */
typedef void (*WvFn)(Node **slot, void *ud);
void wv_children(Node *n, WvFn f, void *ud);

/* deep copy without type annotations (c_gen.c). A node it has no copy for
   comes back as a null literal and counts in *c_clone_failures. */
Node *c_clone_node(Node *src);
extern int c_clone_failures;

#endif
