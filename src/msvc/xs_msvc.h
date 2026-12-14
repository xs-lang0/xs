/* Included ahead of every file when building with Microsoft's compiler
   (build.bat passes /FI): what the source takes from gcc and clang. */
#ifndef XS_MSVC_H
#define XS_MSVC_H

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#define _USE_MATH_DEFINES   /* M_PI */
#include <intrin.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <BaseTsd.h>

typedef SSIZE_T ssize_t;
#define ssize_t ssize_t

#define __thread        __declspec(thread)
#define _Thread_local   __declspec(thread)
#define __attribute__(x)
#define __extension__

#define __builtin_expect(x, v)      (x)
#define __builtin_frame_address(n)  _AddressOfReturnAddress()
#define __builtin_unreachable()     __assume(0)
#define __builtin_trap()            __debugbreak()

/* 64-bit only, which is all the runtime asks of them */
static __forceinline int xs_add_overflow(int64_t a, int64_t b, int64_t *r) {
    *r = (int64_t)((uint64_t)a + (uint64_t)b);
    return ((a ^ *r) & (b ^ *r)) < 0;
}
static __forceinline int xs_sub_overflow(int64_t a, int64_t b, int64_t *r) {
    *r = (int64_t)((uint64_t)a - (uint64_t)b);
    return ((a ^ b) & (a ^ *r)) < 0;
}
static __forceinline int xs_mul_overflow(int64_t a, int64_t b, int64_t *r) {
#if defined(_M_X64)
    int64_t hi, lo = _mul128(a, b, &hi);
#else
    int64_t hi = __mulh(a, b), lo = (int64_t)((uint64_t)a * (uint64_t)b);
#endif
    *r = lo;
    return hi != (lo >> 63);
}
#define __builtin_add_overflow(a, b, r) xs_add_overflow((a), (b), (int64_t *)(r))
#define __builtin_sub_overflow(a, b, r) xs_sub_overflow((a), (b), (int64_t *)(r))
#define __builtin_mul_overflow(a, b, r) xs_mul_overflow((a), (b), (int64_t *)(r))

#define strtok_r strtok_s
#define popen    _popen
#define pclose   _pclose

#include <sys/stat.h>
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)

#include <time.h>
static inline struct tm *gmtime_r(const time_t *t, struct tm *out) {
    return gmtime_s(out, t) == 0 ? out : NULL;
}
static inline struct tm *localtime_r(const time_t *t, struct tm *out) {
    return localtime_s(out, t) == 0 ? out : NULL;
}

#include <io.h>
#include <fcntl.h>
static inline int mkstemp(char *path) {
    if (_mktemp_s(path, strlen(path) + 1) != 0) return -1;
    return _open(path, _O_CREAT | _O_EXCL | _O_RDWR | _O_BINARY, _S_IREAD | _S_IWRITE);
}

/* clock_gettime and the other shims shared with MinGW, whose own headers
   have them where the source includes just <time.h> */
#include <winsock2.h>
#include <ws2tcpip.h>
#include "core/xs_compat.h"

/* a keyword there, an ordinary name here */
#undef  cdecl
#define cdecl xs_cdecl

#endif
