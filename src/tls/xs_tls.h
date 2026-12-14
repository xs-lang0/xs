#ifndef XS_TLS_H
#define XS_TLS_H

#include <stddef.h>

typedef struct xs_tls_conn xs_tls_conn;

/* What a connection trusts. All zero: the system's root certificates
   plus the bundled Mozilla ones. */
typedef struct {
    int insecure;         /* don't check the server's certificate at all */
    const char *ca_pem;   /* trust only the certificates in this PEM text */
    size_t ca_len;
} xs_tls_opts;

/* TLS over a connected socket. NULL on failure, with the reason in err
   (if err isn't NULL). The connection owns fd from then on. */
xs_tls_conn *xs_tls_connect_opts(int fd, const char *hostname,
                                 const xs_tls_opts *opts,
                                 char *err, size_t errlen);

/* the default trust; prints why to stderr when it fails */
xs_tls_conn *xs_tls_connect(int fd, const char *hostname);

/* read/write through TLS. returns bytes transferred or -1 */
int xs_tls_read(xs_tls_conn *conn, void *buf, int len);
int xs_tls_write(xs_tls_conn *conn, const void *buf, int len);

/* close the connection and its socket, and free it */
void xs_tls_close(xs_tls_conn *conn);

/* XS_TLS_INSECURE=1 in the environment, or this, turns checking off
   for every connection */
void xs_tls_set_insecure(int on);
int  xs_tls_is_insecure(void);

/* root certificates the default trust uses (-1 if there are none), and
   how many of them came from the system */
int  xs_tls_anchor_count(void);
int  xs_tls_system_anchor_count(void);

/* certificates in PEM text that can be trusted */
int  xs_tls_pem_cert_count(const char *pem, size_t len);

#endif
