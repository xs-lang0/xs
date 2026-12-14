/* for Microsoft's compiler; struct timeval itself is winsock's */
#ifndef XS_MSVC_SYS_TIME_H
#define XS_MSVC_SYS_TIME_H
#include <winsock2.h>
#include <windows.h>
#include <time.h>
static inline int gettimeofday(struct timeval *tv, void *zone) {
    FILETIME ft;
    (void)zone;
    GetSystemTimeAsFileTime(&ft);
    unsigned long long t = ((unsigned long long)ft.dwHighDateTime << 32 | ft.dwLowDateTime)
                         - 116444736000000000ULL;
    tv->tv_sec  = (long)(t / 10000000);
    tv->tv_usec = (long)(t % 10000000 / 10);
    return 0;
}
#endif
