#define _POSIX_C_SOURCE 200809L
/* xs_tls against a BearSSL server on 127.0.0.1, with a test root that
   signed a certificate for localhost and one that expired in 2021. */
#include "test.h"
#include "tls/xs_tls.h"
#include "bearssl.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef HANDLE thread_t;
#define sock_close closesocket
#else
#include <pthread.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
typedef pthread_t thread_t;
#define sock_close close
#endif

static const char ROOT_PEM[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIBlTCCATugAwIBAgIUTY8AKs/dBS3X0Yt7y2RUGpZntiAwCgYIKoZIzj0EAwIw\n"
    "FzEVMBMGA1UEAwwMeHMgdGVzdCByb290MCAXDTI1MDEwMTAwMDAwMFoYDzIxMjUw\n"
    "MTAxMDAwMDAwWjAXMRUwEwYDVQQDDAx4cyB0ZXN0IHJvb3QwWTATBgcqhkjOPQIB\n"
    "BggqhkjOPQMBBwNCAARgQYY+jaykl2jk7VOxZtIw6GInG9UZudusMvpjRltASqWt\n"
    "dDek/1q4KKMzcMoxfvQGstA2le0d2LUQaSzj8ckYo2MwYTAdBgNVHQ4EFgQUR2Nu\n"
    "b1ySzexGtOtzhBjnIRB4e8cwHwYDVR0jBBgwFoAUR2Nub1ySzexGtOtzhBjnIRB4\n"
    "e8cwDwYDVR0TAQH/BAUwAwEB/zAOBgNVHQ8BAf8EBAMCAQYwCgYIKoZIzj0EAwID\n"
    "SAAwRQIgQNXSdEc1wSxBOe29WMtRrJq4zn6j9q7iRLnvv78TJDgCIQCoB6VH1EMU\n"
    "79Ht+/RzTuQH7kycpqvL/gzWo5zGLl4OVg==\n"
    "-----END CERTIFICATE-----\n";
static const char LEAF_PEM[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIBpzCCAUygAwIBAgIBAjAKBggqhkjOPQQDAjAXMRUwEwYDVQQDDAx4cyB0ZXN0\n"
    "IHJvb3QwIBcNMjUwMTAxMDAwMDAwWhgPMjEyNTAxMDEwMDAwMDBaMBQxEjAQBgNV\n"
    "BAMMCWxvY2FsaG9zdDBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABDFscQ+FLAg8\n"
    "jmVI92hiuaFBZFooHvUpxYB9rNcXqHlYJq/+mCHtQCoF+B0BTYglYwHiCF1MjTe+\n"
    "+ElUyOwjqVejgYkwgYYwCQYDVR0TBAIwADAOBgNVHQ8BAf8EBAMCB4AwEwYDVR0l\n"
    "BAwwCgYIKwYBBQUHAwEwFAYDVR0RBA0wC4IJbG9jYWxob3N0MB0GA1UdDgQWBBQW\n"
    "GNVGYd4dwEkvznpS2ThB9gEFnzAfBgNVHSMEGDAWgBRHY25vXJLN7Ea063OEGOch\n"
    "EHh7xzAKBggqhkjOPQQDAgNJADBGAiEAlbO1yfyIV/EcaNvvaDwTfKQAH9vFVlBh\n"
    "F0Zmrkdu2SkCIQD1XnJEgmc/nyD/dm6XJfHQZ3FjkbzPC3d3a4UTcw9UDg==\n"
    "-----END CERTIFICATE-----\n";
static const char OLD_PEM[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIBpDCCAUqgAwIBAgIBAzAKBggqhkjOPQQDAjAXMRUwEwYDVQQDDAx4cyB0ZXN0\n"
    "IHJvb3QwHhcNMjAwMTAxMDAwMDAwWhcNMjEwMTAxMDAwMDAwWjAUMRIwEAYDVQQD\n"
    "DAlsb2NhbGhvc3QwWTATBgcqhkjOPQIBBggqhkjOPQMBBwNCAAQxbHEPhSwIPI5l\n"
    "SPdoYrmhQWRaKB71KcWAfazXF6h5WCav/pgh7UAqBfgdAU2IJWMB4ghdTI03vvhJ\n"
    "VMjsI6lXo4GJMIGGMAkGA1UdEwQCMAAwDgYDVR0PAQH/BAQDAgeAMBMGA1UdJQQM\n"
    "MAoGCCsGAQUFBwMBMBQGA1UdEQQNMAuCCWxvY2FsaG9zdDAdBgNVHQ4EFgQUFhjV\n"
    "RmHeHcBJL856Utk4QfYBBZ8wHwYDVR0jBBgwFoAUR2Nub1ySzexGtOtzhBjnIRB4\n"
    "e8cwCgYIKoZIzj0EAwIDSAAwRQIgHN8l3g09Oh1gxNS41sR73XE4SfxjTXu6U1N3\n"
    "IPwF6YwCIQCF27RI8shttf4boQ/0ar6Iz4qFaHJA1Oks8mtRw0Io1Q==\n"
    "-----END CERTIFICATE-----\n";
static const char KEY_PEM[] =
    "-----BEGIN EC PRIVATE KEY-----\n"
    "MHcCAQEEIDNvXRKBOjy90dJEkhosw6Slv/THt74BaJKHhXnG8HX5oAoGCCqGSM49\n"
    "AwEHoUQDQgAEMWxxD4UsCDyOZUj3aGK5oUFkWige9SnFgH2s1xeoeVgmr/6YIe1A\n"
    "KgX4HQFNiCVjAeIIXUyNN774SVTI7COpVw==\n"
    "-----END EC PRIVATE KEY-----\n";

typedef struct { unsigned char *p; size_t n; } Blob;

static void blob_add(void *ctx, const void *d, size_t n) {
    Blob *b = (Blob *)ctx;
    b->p = (unsigned char *)realloc(b->p, b->n + n);
    memcpy(b->p + b->n, d, n);
    b->n += n;
}

/* the DER of the first object in PEM text */
static Blob pem_der(const char *pem) {
    Blob b = {0};
    br_pem_decoder_context pd;
    br_pem_decoder_init(&pd);
    size_t len = strlen(pem), off = 0;
    int done = 0;
    while (off < len && !done) {
        off += br_pem_decoder_push(&pd, pem + off, len - off);
        switch (br_pem_decoder_event(&pd)) {
        case BR_PEM_BEGIN_OBJ: br_pem_decoder_setdest(&pd, blob_add, &b); break;
        case BR_PEM_END_OBJ: done = 1; break;
        default: break;
        }
    }
    return b;
}

typedef struct {
    int listen_fd;
    const char *cert_pem;
} Server;

static int sock_rd(void *ctx, unsigned char *buf, size_t len) {
    int n = (int)recv(*(int *)ctx, (char *)buf, (int)len, 0);
    return n <= 0 ? -1 : n;
}
static int sock_wr(void *ctx, const unsigned char *buf, size_t len) {
    int n = (int)send(*(int *)ctx, (const char *)buf, (int)len, 0);
    return n <= 0 ? -1 : n;
}

/* answers one connection: reads "ping", writes "pong" */
#ifdef _WIN32
static DWORD WINAPI serve_one(void *arg)
#else
static void *serve_one(void *arg)
#endif
{
    Server *s = (Server *)arg;
    int fd = (int)accept(s->listen_fd, NULL, NULL);
    if (fd >= 0) {
        Blob cert = pem_der(s->cert_pem), key = pem_der(KEY_PEM);
        br_skey_decoder_context kd;
        br_skey_decoder_init(&kd);
        br_skey_decoder_push(&kd, key.p, key.n);
        const br_ec_private_key *sk = br_skey_decoder_get_ec(&kd);
        br_x509_certificate chain = { cert.p, cert.n };
        static br_ssl_server_context sc;
        static unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
        br_sslio_context io;
        br_ssl_server_init_full_ec(&sc, &chain, 1, BR_KEYTYPE_EC, sk);
        br_ssl_engine_set_buffer(&sc.eng, iobuf, sizeof iobuf, 1);
        br_ssl_server_reset(&sc);
        br_sslio_init(&io, &sc.eng, sock_rd, &fd, sock_wr, &fd);
        char req[4];
        if (br_sslio_read_all(&io, req, 4) == 0 && memcmp(req, "ping", 4) == 0) {
            br_sslio_write_all(&io, "pong", 4);
            br_sslio_close(&io);
        }
        sock_close(fd);
        free(cert.p);
        free(key.p);
    }
    return 0;
}

static Server g_srv;
static int g_port;
static thread_t g_thread;

static void start_server(const char *cert_pem) {
    g_srv.cert_pem = cert_pem;
#ifdef _WIN32
    g_thread = CreateThread(NULL, 0, serve_one, &g_srv, 0, NULL);
#else
    pthread_create(&g_thread, NULL, serve_one, &g_srv);
#endif
}

static void join_server(void) {
#ifdef _WIN32
    WaitForSingleObject(g_thread, INFINITE);
    CloseHandle(g_thread);
#else
    pthread_join(g_thread, NULL);
#endif
}

static int dial(void) {
    int fd = (int)socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)g_port);
    a.sin_addr.s_addr = htonl(0x7f000001UL); /* 127.0.0.1 */
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) { sock_close(fd); return -1; }
    return fd;
}

/* connects to a server showing cert_pem; returns 1 if "pong" came back */
static int try_connect(const char *cert_pem, const char *host,
                       const xs_tls_opts *o, char *err, size_t errlen) {
    err[0] = 0;
    start_server(cert_pem);
    int fd = dial();
    int ok = 0;
    if (fd >= 0) {
        xs_tls_conn *c = xs_tls_connect_opts(fd, host, o, err, errlen);
        if (c) {
            char buf[4];
            int n = 0;
            if (xs_tls_write(c, "ping", 4) == 4)
                while (n < 4) {
                    int r = xs_tls_read(c, buf + n, 4 - n);
                    if (r <= 0) break;
                    n += r;
                }
            ok = n == 4 && memcmp(buf, "pong", 4) == 0;
            xs_tls_close(c);
        } else {
            sock_close(fd);
        }
    }
    join_server();
    return ok;
}

static xs_tls_opts trust_root(void) {
    xs_tls_opts o = {0, ROOT_PEM, sizeof ROOT_PEM - 1};
    return o;
}

TEST(trusted_root) {
    char err[256];
    xs_tls_opts o = trust_root();
    if (!try_connect(LEAF_PEM, "localhost", &o, err, sizeof err)) FAIL("%s", err);
}

TEST(trusted_certificate_itself) {
    char err[256];
    xs_tls_opts o = {0, LEAF_PEM, sizeof LEAF_PEM - 1};
    if (!try_connect(LEAF_PEM, "localhost", &o, err, sizeof err)) FAIL("%s", err);
}

TEST(unknown_root) {
    char err[256];
    ASSERT(!try_connect(LEAF_PEM, "localhost", NULL, err, sizeof err));
    ASSERT(strstr(err, "isn't signed by an authority this system trusts") != NULL);
}

TEST(wrong_host) {
    char err[256];
    xs_tls_opts o = trust_root();
    ASSERT(!try_connect(LEAF_PEM, "example.com", &o, err, sizeof err));
    ASSERT(strstr(err, "for a different host name") != NULL);
}

TEST(expired) {
    char err[256];
    xs_tls_opts o = trust_root();
    ASSERT(!try_connect(OLD_PEM, "localhost", &o, err, sizeof err));
    ASSERT(strstr(err, "has expired") != NULL);
}

TEST(no_check) {
    char err[256];
    xs_tls_opts o = {1, NULL, 0};
    if (!try_connect(OLD_PEM, "example.com", &o, err, sizeof err)) FAIL("%s", err);
}

TEST(ca_without_certificates) {
    char err[256];
    xs_tls_opts o = {0, "nothing here", 12};
    ASSERT(!try_connect(LEAF_PEM, "localhost", &o, err, sizeof err));
    ASSERT(strstr(err, "no certificates") != NULL);
    ASSERT_EQ_INT(xs_tls_pem_cert_count("nothing here", 12), 0);
    ASSERT_EQ_INT(xs_tls_pem_cert_count(ROOT_PEM, sizeof ROOT_PEM - 1), 1);
}

#ifdef _WIN32
static DWORD WINAPI count_anchors(void *out) { *(int *)out = xs_tls_anchor_count(); return 0; }
#else
static void *count_anchors(void *out) { *(int *)out = xs_tls_anchor_count(); return NULL; }
#endif

/* several threads asking first must all see the whole set */
TEST(default_trust) {
    int counts[4];
    thread_t t[4];
    for (int i = 0; i < 4; i++) {
#ifdef _WIN32
        t[i] = CreateThread(NULL, 0, count_anchors, &counts[i], 0, NULL);
#else
        pthread_create(&t[i], NULL, count_anchors, &counts[i]);
#endif
    }
    for (int i = 0; i < 4; i++) {
#ifdef _WIN32
        WaitForSingleObject(t[i], INFINITE);
        CloseHandle(t[i]);
#else
        pthread_join(t[i], NULL);
#endif
    }
    for (int i = 0; i < 4; i++) ASSERT_EQ_INT(counts[i], counts[0]);
    ASSERT(counts[0] > 100);
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
    /* the CI machines all have their own roots */
    ASSERT(xs_tls_system_anchor_count() > 0);
#endif
}

int main(void) {
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    g_srv.listen_fd = (int)socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7f000001UL); /* 127.0.0.1 */
    socklen_t alen = sizeof a;
    if (bind(g_srv.listen_fd, (struct sockaddr *)&a, sizeof a) < 0 ||
        listen(g_srv.listen_fd, 4) < 0 ||
        getsockname(g_srv.listen_fd, (struct sockaddr *)&a, &alen) < 0) {
        fprintf(stderr, "tls_test: can't listen on 127.0.0.1\n");
        return 1;
    }
    g_port = ntohs(a.sin_port);

    RUN_TEST(default_trust);
    RUN_TEST(trusted_root);
    RUN_TEST(trusted_certificate_itself);
    RUN_TEST(unknown_root);
    RUN_TEST(wrong_host);
    RUN_TEST(expired);
    RUN_TEST(no_check);
    RUN_TEST(ca_without_certificates);
    sock_close(g_srv.listen_fd);
    REPORT_AND_EXIT("tls");
}
