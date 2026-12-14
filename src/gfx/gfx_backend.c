#include "gfx/gfx_platform.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__wasi__)
const GfxBackend *gfx_web_backend(void);
#elif defined(_WIN32)
const GfxBackend *gfx_win32_backend(void);
#elif defined(__APPLE__) && TARGET_OS_OSX
const GfxBackend *gfx_cocoa_backend(void);
#elif !defined(__APPLE__) && !defined(__EMSCRIPTEN__) && !defined(__ANDROID__)
const GfxBackend *gfx_x11_backend(void);
#endif

/* the backend for windows on this platform, or NULL if it has none */
const GfxBackend *gfx_native_backend(void) {
#if defined(__wasi__)
    return gfx_web_backend();
#elif defined(_WIN32)
    return gfx_win32_backend();
#elif defined(__APPLE__) && TARGET_OS_OSX
    return gfx_cocoa_backend();
#elif !defined(__APPLE__) && !defined(__EMSCRIPTEN__) && !defined(__ANDROID__)
    return gfx_x11_backend();
#else
    return NULL;
#endif
}
