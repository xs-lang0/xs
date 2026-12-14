#include "net/sock_compat.h"

#if defined(_WIN32)
#include <stdatomic.h>
#include <stdio.h>

static atomic_int g_init = 0;

void xs_sock_init(void) {
    int prev = atomic_exchange(&g_init, 1);
    if (prev) return;
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
}

const char *xs_sock_error(void) {
    static _Thread_local char buf[256];
    DWORD code = (DWORD)WSAGetLastError();
    DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, code, MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US),
                             buf, sizeof buf, NULL);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == '.')) buf[--n] = 0;
    if (n == 0) snprintf(buf, sizeof buf, "socket error %lu", (unsigned long)code);
    return buf;
}
#elif defined(XS_HAS_SOCKETS)
#include <string.h>
const char *xs_sock_error(void) { return strerror(errno); }
#endif
