#include "net/sock_compat.h"

#if defined(_WIN32)
#include <stdatomic.h>
#include <stdio.h>
#include <stdint.h>

static atomic_int g_init = 0;

void xs_sock_init(void) {
    int prev = atomic_exchange(&g_init, 1);
    if (prev) return;
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
}

const char *xs_sock_error(void) { return xs_sock_strerror(WSAGetLastError()); }

const char *xs_sock_strerror(int err) {
    static _Thread_local char buf[256];
    DWORD code = (DWORD)err;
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
const char *xs_sock_strerror(int code) { return strerror(code); }
#endif

#ifdef XS_HAS_SOCKETS
int sock_listen_addr(struct sockaddr_in *addr, const char *host, int port) {
    memset(addr, 0, sizeof *addr);
    addr->sin_family = AF_INET;
    addr->sin_port = htons((uint16_t)port);
    if (!host || !*host || strcmp(host, "0.0.0.0") == 0) { addr->sin_addr.s_addr = htonl(INADDR_ANY); return 0; }
    if (strcmp(host, "localhost") == 0) host = "127.0.0.1";
    return inet_pton(AF_INET, host, &addr->sin_addr) == 1 ? 0 : -1;
}
#endif
