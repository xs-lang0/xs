#ifndef XS_TRANSPILER_CLASSES_H
#define XS_TRANSPILER_CLASSES_H

#include "core/ast.h"

/* Rewrites classes and types into what the C and WASM targets can emit:
   types declared inside functions move to the top level, and a class with
   a base gets the base's fields and methods as its own, with super.m(...)
   calling a copy of the base's m. Returns NULL, or what it found that it
   can't rewrite. */
const char *lower_classes(Node *program);

/* calls f on the slot of every child of n (wasm.c) */
typedef void (*WvFn)(Node **slot, void *ud);
void wv_children(Node *n, WvFn f, void *ud);

/* deep copy without type annotations (c_gen.c). A node it has no copy for
   comes back as a null literal and counts in *c_clone_failures. */
Node *c_clone_node(Node *src);
extern int c_clone_failures;

#endif
