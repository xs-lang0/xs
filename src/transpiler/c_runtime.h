#ifndef XS_C_RUNTIME_H
#define XS_C_RUNTIME_H

/* the C that --emit c puts in front of a program (c_runtime.c) */
typedef struct { const char *part, *defs, *text; } CRuntimePart;
extern const CRuntimePart g_c_runtime[];

extern const char *const g_c_methods[];

/* parts: what a function needs, or a value's initializer */
typedef struct { const char *name, *fn, *parts; } CBuiltin;
extern const CBuiltin g_c_builtins[];

typedef struct { const char *name, *part; const char *const *names; } CModuleDef;
const CModuleDef *c_module_def(const char *name);

#endif /* XS_C_RUNTIME_H */
