#ifndef XS_SOCK_COMPAT_H
#define XS_SOCK_COMPAT_H

/* Tiny shim so the BSD-socket calls in pkg.c, builtins_net.c and
 * builtins_http.c compile and run under mingw / MSVC. Posix targets
 * keep their normal headers; on Windows we map close()->closesocket()
 * etc. and ensure WSAStartup ran once before any socket call. */

#if defined(_WIN32)
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  ifdef errno
#    undef errno
#  endif
#  define errno          (WSAGetLastError())
#  ifdef EWOULDBLOCK  /* mingw's errno.h supplies a value for posix code */
#    undef EWOULDBLOCK
#  endif
#  define EWOULDBLOCK    WSAEWOULDBLOCK
#  define EINTR_LIKE(e)  ((e) == WSAEINTR)
#  ifndef ssize_t
typedef long long ssize_t;
#  endif
static inline int sock_close(int fd) { return closesocket((SOCKET)fd); }
#  define close          sock_close
void xs_sock_init(void);
#elif !defined(__wasi__)
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <netdb.h>
#  include <arpa/inet.h>
#  include <fcntl.h>
#  include <unistd.h>
#  include <sys/select.h>
#  include <sys/time.h>
#  include <netinet/tcp.h>
#  include <errno.h>
#  define EINTR_LIKE(e)  ((e) == EINTR)
static inline void xs_sock_init(void) { }
#endif

/* Sockets are there everywhere but under wasi. */
#if !defined(__wasi__)
#  define XS_HAS_SOCKETS 1

#  ifndef MSG_NOSIGNAL
#    define MSG_NOSIGNAL 0
#  endif

/* a message for the last socket call that failed, or for an error code
   saved from one (closing a socket or taking a lock can clear it) */
const char *xs_sock_error(void);
const char *xs_sock_strerror(int code);

static inline ssize_t sock_recv(int fd, void *buf, size_t n) {
#  if defined(_WIN32)
    return recv((SOCKET)fd, (char *)buf, n > 0x40000000 ? 0x40000000 : (int)n, 0);
#  else
    return recv(fd, buf, n, 0);
#  endif
}

/* the other end having gone is an error to return, not a SIGPIPE */
static inline ssize_t sock_send(int fd, const void *buf, size_t n) {
#  if defined(_WIN32)
    return send((SOCKET)fd, (const char *)buf, n > 0x40000000 ? 0x40000000 : (int)n, 0);
#  else
#    ifdef SO_NOSIGPIPE   /* macOS has no flag for it */
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#    endif
    return send(fd, buf, n, MSG_NOSIGNAL);
#  endif
}

static inline int sock_option(int fd, int level, int name, int value) {
    return setsockopt(fd, level, name, (const char *)&value, sizeof value);
}

/* for both directions; 0 waits for as long as it takes */
static inline void sock_timeout(int fd, int ms) {
#  if defined(_WIN32)
    sock_option(fd, SOL_SOCKET, SO_RCVTIMEO, ms);
    sock_option(fd, SOL_SOCKET, SO_SNDTIMEO, ms);
#  else
    struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#  endif
}

/* Lets a server take its port again right after it stopped. On Windows
   that's already so, and SO_REUSEADDR would let two programs share it. */
static inline void sock_server_port(int fd) {
#  if defined(_WIN32)
    sock_option(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#  else
    sock_option(fd, SOL_SOCKET, SO_REUSEADDR, 1);
#  endif
}
#endif

/* the address a server listens on: every interface, or only the one
   named ("127.0.0.1", "localhost"); 0, or -1 for a name that isn't one */
#ifdef XS_HAS_SOCKETS
struct sockaddr_in;
int sock_listen_addr(struct sockaddr_in *addr, const char *host, int port);
#endif

#endif /* XS_SOCK_COMPAT_H */
