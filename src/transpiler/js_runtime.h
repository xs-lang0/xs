#ifndef XS_JS_RUNTIME_H
#define XS_JS_RUNTIME_H

/* the pieces of JS a transpiled program starts with; see js_runtime.c */
extern const char js_rt_core[], js_rt_plain[], js_rt_waits[], js_rt_handle[], js_rt_multi[],
                  js_rt_triggers[], js_rt_no_triggers[];

/* names are space separated; * marks one that may wait */
typedef struct {
    const char *name;
    const char *src;
    const char *uses[2];   /* what it shares with other modules, to go first */
    const char *names;
    const char *missing;   /* what the module has elsewhere, but not here */
    int waits;             /* only makes sense where tasks do */
} JsModule;
extern const JsModule js_rt_modules[];

extern const char js_rt_methods[], js_rt_builtins[], js_rt_unsupported[], js_rt_no_modules[];

#endif
