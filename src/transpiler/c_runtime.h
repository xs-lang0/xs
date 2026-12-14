#ifndef XS_C_RUNTIME_H
#define XS_C_RUNTIME_H

/* the C that --emit c puts in front of a program (c_runtime.c) */
typedef struct { const char *part, *defs, *text; } CRuntimePart;
const CRuntimePart *c_runtime_parts(void);   /* ends with a NULL part */

extern const char g_c_methods[];              /* names, with blanks between */
const char *const *c_names(const char *list);

/* parts: what a function needs, or a value's initializer */
typedef struct { const char *name, *fn, *parts; } CBuiltin;
const CBuiltin *c_builtins(void);

typedef struct { const char *name, *part, *list; const char *const *names; } CModuleDef;
const CModuleDef *c_module_def(const char *name);

#endif /* XS_C_RUNTIME_H */
