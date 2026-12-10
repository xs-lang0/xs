#ifndef XS_BACKEND_PICK_H
#define XS_BACKEND_PICK_H

#include "core/ast.h"

/* the program loads a plugin (`use plugin`, `load`) */
int program_has_plugin_use(Node *program);
/* the program, or a plugin it loads, hooks the evaluator or the parser,
   which only the tree-walker supports */
int program_uses_plugin_runtime_hook(Node *program);

#endif
