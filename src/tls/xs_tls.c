#define _POSIX_C_SOURCE 200809L
#include "xs_tls.h"
#include "bearssl/bearssl.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <pthread.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
#define close closesocket
#define ssize_t int
#define read(fd, buf, len) recv(fd, (char*)(buf), len, 0)
#define write(fd, buf, len) send(fd, (const char*)(buf), len, 0)
#else
#include <unistd.h>
#include <sys/socket.h>
#include <dirent.h>
#endif
#ifdef __APPLE__
#include <TargetConditionals.h>
#include <dlfcn.h>
#endif

extern const unsigned char xs_ca_pem[];
extern const size_t        xs_ca_pem_len;

/* ---- sets of trust anchors ---- */

typedef struct {
    br_x509_trust_anchor *v;
    size_t n, cap;
} Anchors;

static void anchor_free(br_x509_trust_anchor *ta) {
    free(ta->dn.data);
    if (ta->pkey.key_type == BR_KEYTYPE_RSA) {
        free(ta->pkey.key.rsa.n);
        free(ta->pkey.key.rsa.e);
    } else {
        free(ta->pkey.key.ec.q);
    }
}

static void anchors_free(Anchors *a) {
    for (size_t i = 0; i < a->n; i++) anchor_free(&a->v[i]);
    free(a->v);
    memset(a, 0, sizeof *a);
}

static int same_anchor(const br_x509_trust_anchor *x, const br_x509_trust_anchor *y) {
    if (x->dn.len != y->dn.len || memcmp(x->dn.data, y->dn.data, x->dn.len) != 0)
        return 0;
    if (x->pkey.key_type != y->pkey.key_type) return 0;
    if (x->pkey.key_type == BR_KEYTYPE_RSA)
        return x->pkey.key.rsa.nlen == y->pkey.key.rsa.nlen &&
               memcmp(x->pkey.key.rsa.n, y->pkey.key.rsa.n, x->pkey.key.rsa.nlen) == 0;
    return x->pkey.key.ec.qlen == y->pkey.key.ec.qlen &&
           memcmp(x->pkey.key.ec.q, y->pkey.key.ec.q, x->pkey.key.ec.qlen) == 0;
}

typedef struct {
    unsigned char *buf;
    size_t len, cap;
    int failed;
} Grow;

static void grow_append(void *ctx, const void *data, size_t len) {
    Grow *g = (Grow *)ctx;
    if (g->failed) return;
    if (g->len + len > g->cap) {
        size_t nc = g->cap ? g->cap * 2 : 256;
        while (nc < g->len + len) nc *= 2;
        unsigned char *nb = (unsigned char *)realloc(g->buf, nc);
        if (!nb) { g->failed = 1; return; }
        g->buf = nb; g->cap = nc;
    }
    memcpy(g->buf + g->len, data, len);
    g->len += len;
}

static unsigned char *dup_bytes(const unsigned char *p, size_t n) {
    unsigned char *d = (unsigned char *)malloc(n ? n : 1);
    if (d) memcpy(d, p, n);
    return d;
}

/* Adds one DER certificate. A CA certificate vouches for what it signs;
   any other one is trusted as the server's own certificate. */
static int add_der(Anchors *a, const unsigned char *der, size_t len) {
    br_x509_decoder_context dc;
    Grow dn = {0};
    br_x509_decoder_init(&dc, grow_append, &dn);
    br_x509_decoder_push(&dc, der, len);
    br_x509_pkey *pk = br_x509_decoder_get_pkey(&dc);
    if (!pk || dn.failed || br_x509_decoder_last_error(&dc) != 0) {
        free(dn.buf);
        return 0;
    }

    br_x509_trust_anchor ta;
    memset(&ta, 0, sizeof ta);
    ta.dn.data = dn.buf;
    ta.dn.len = dn.len;
    ta.flags = br_x509_decoder_isCA(&dc) ? BR_X509_TA_CA : 0;
    ta.pkey.key_type = pk->key_type;
    if (pk->key_type == BR_KEYTYPE_RSA) {
        ta.pkey.key.rsa.n = dup_bytes(pk->key.rsa.n, pk->key.rsa.nlen);
        ta.pkey.key.rsa.nlen = pk->key.rsa.nlen;
        ta.pkey.key.rsa.e = dup_bytes(pk->key.rsa.e, pk->key.rsa.elen);
        ta.pkey.key.rsa.elen = pk->key.rsa.elen;
        if (!ta.pkey.key.rsa.n || !ta.pkey.key.rsa.e) { anchor_free(&ta); return 0; }
    } else if (pk->key_type == BR_KEYTYPE_EC) {
        ta.pkey.key.ec.curve = pk->key.ec.curve;
        ta.pkey.key.ec.q = dup_bytes(pk->key.ec.q, pk->key.ec.qlen);
        ta.pkey.key.ec.qlen = pk->key.ec.qlen;
        if (!ta.pkey.key.ec.q) { anchor_free(&ta); return 0; }
    } else {
        free(dn.buf);
        return 0;
    }

    for (size_t i = 0; i < a->n; i++)
        if (same_anchor(&a->v[i], &ta)) { anchor_free(&ta); return 0; }
    if (a->n == a->cap) {
        size_t nc = a->cap ? a->cap * 2 : 64;
        br_x509_trust_anchor *nv = (br_x509_trust_anchor *)realloc(a->v, nc * sizeof *nv);
        if (!nv) { anchor_free(&ta); return 0; }
        a->v = nv; a->cap = nc;
    }
    a->v[a->n++] = ta;
    return 1;
}

/* Adds every certificate in PEM text; returns how many were new. */
static int add_pem(Anchors *a, const unsigned char *pem, size_t len) {
    br_pem_decoder_context pd;
    br_pem_decoder_init(&pd);
    Grow der = {0};
    int in_cert = 0, added = 0;
    size_t off = 0;
    while (off < len) {
        off += br_pem_decoder_push(&pd, pem + off, len - off);
        switch (br_pem_decoder_event(&pd)) {
        case BR_PEM_BEGIN_OBJ: {
            const char *name = br_pem_decoder_name(&pd);
            in_cert = name && (strcmp(name, "CERTIFICATE") == 0 ||
                               strcmp(name, "TRUSTED CERTIFICATE") == 0 ||
                               strcmp(name, "X509 CERTIFICATE") == 0);
            der.len = 0;
            der.failed = 0;
            br_pem_decoder_setdest(&pd, in_cert ? grow_append : NULL, in_cert ? &der : NULL);
            break;
        }
        case BR_PEM_END_OBJ:
            if (in_cert && !der.failed && der.len > 0)
                added += add_der(a, der.buf, der.len);
            in_cert = 0;
            break;
        case BR_PEM_ERROR:
            br_pem_decoder_init(&pd);
            in_cert = 0;
            break;
        default:
            break;
        }
    }
    free(der.buf);
    return added;
}

static int add_file(Anchors *a, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    Grow g = {0};
    char chunk[16384];
    size_t r;
    while ((r = fread(chunk, 1, sizeof chunk, f)) > 0 && g.len < (64u << 20))
        grow_append(&g, chunk, r);
    fclose(f);
    int added = g.failed ? 0 : add_pem(a, g.buf, g.len);
    free(g.buf);
    return added;
}

/* every file in a directory of PEM files (OpenSSL's hashed layout,
   Android's cacerts) */
static int add_dir(Anchors *a, const char *dir) {
#ifdef _WIN32
    char pat[1024];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int added = 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        char p[1024];
        snprintf(p, sizeof p, "%s\\%s", dir, fd.cFileName);
        int r = add_file(a, p);
        if (r > 0) added += r;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return added;
#else
    DIR *d = opendir(dir);
    if (!d) return 0;
    int added = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char p[4096];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        int r = add_file(a, p);
        if (r > 0) added += r;
    }
    closedir(d);
    return added;
#endif
}

/* SSL_CERT_DIR is a list like PATH */
static int add_dir_list(Anchors *a, const char *list) {
#ifdef _WIN32
    const char sep = ';';
#else
    const char sep = ':';
#endif
    int added = 0;
    while (list && *list) {
        const char *end = strchr(list, sep);
        size_t n = end ? (size_t)(end - list) : strlen(list);
        if (n > 0 && n < 1024) {
            char dir[1024];
            memcpy(dir, list, n);
            dir[n] = 0;
            added += add_dir(a, dir);
        }
        list = end ? end + 1 : NULL;
    }
    return added;
}

/* ---- the system's own root certificates ---- */

#ifdef _WIN32
/* crypt32 is part of every Windows; loaded here so nothing links it */
typedef HCERTSTORE (WINAPI *open_store_fn)(HCRYPTPROV_LEGACY, LPCWSTR);
typedef PCCERT_CONTEXT (WINAPI *enum_certs_fn)(HCERTSTORE, PCCERT_CONTEXT);
typedef BOOL (WINAPI *close_store_fn)(HCERTSTORE, DWORD);

static int add_system(Anchors *a) {
    HMODULE m = LoadLibraryA("crypt32.dll");
    if (!m) return 0;
    open_store_fn open_store = (open_store_fn)(void (*)(void))GetProcAddress(m, "CertOpenSystemStoreW");
    enum_certs_fn enum_certs = (enum_certs_fn)(void (*)(void))GetProcAddress(m, "CertEnumCertificatesInStore");
    close_store_fn close_store = (close_store_fn)(void (*)(void))GetProcAddress(m, "CertCloseStore");
    int added = 0;
    if (open_store && enum_certs && close_store) {
        HCERTSTORE st = open_store(0, L"ROOT");
        if (st) {
            PCCERT_CONTEXT c = NULL;
            while ((c = enum_certs(st, c)) != NULL)
                if (c->dwCertEncodingType & X509_ASN_ENCODING)
                    added += add_der(a, c->pbCertEncoded, c->cbCertEncoded);
            close_store(st, 0);
        }
    }
    return added;
}

#elif defined(__APPLE__) && TARGET_OS_OSX
/* Security.framework through dlopen, the way gfx reaches AppKit. Roots
   the system ships, plus ones an admin or the user added and marked as
   trusted. */
typedef const void *CFRef;
typedef long CFIndex;

static struct {
    int (*copy_anchors)(CFRef *);
    int (*copy_certs)(int, CFRef *);
    int (*copy_settings)(CFRef, int, CFRef *);
    CFRef (*copy_data)(CFRef);
    CFIndex (*count)(CFRef);
    CFRef (*at)(CFRef, CFIndex);
    const unsigned char *(*bytes)(CFRef);
    CFIndex (*length)(CFRef);
    CFRef (*dict_get)(CFRef, CFRef);
    unsigned char (*num_get)(CFRef, CFIndex, void *);
    void (*release)(CFRef);
    const CFRef *result_key;
} sec;

static int add_cert_ref(Anchors *a, CFRef cert) {
    CFRef data = sec.copy_data(cert);
    if (!data) return 0;
    int r = add_der(a, sec.bytes(data), (size_t)sec.length(data));
    sec.release(data);
    return r;
}

/* an empty list of settings means "always trust as a root"; a setting
   without a result means the same */
static int user_trusts(CFRef cert, int domain) {
    CFRef settings = NULL;
    if (sec.copy_settings(cert, domain, &settings) != 0 || !settings) return 0;
    CFIndex n = sec.count(settings);
    int trust = n == 0, deny = 0;
    for (CFIndex i = 0; i < n; i++) {
        CFRef d = sec.at(settings, i);
        int result = 1;
        CFRef v = sec.result_key ? sec.dict_get(d, *sec.result_key) : NULL;
        if (v) sec.num_get(v, 3 /* kCFNumberSInt32Type */, &result);
        if (result == 1 || result == 2) trust = 1;
        if (result == 3) deny = 1;
    }
    sec.release(settings);
    return trust && !deny;
}

static int add_system(Anchors *a) {
    void *s = dlopen("/System/Library/Frameworks/Security.framework/Security", RTLD_LAZY);
    void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_LAZY);
    if (!s || !cf) return add_file(a, "/etc/ssl/cert.pem");
#define SYM(field, lib, name) *(void **)&sec.field = dlsym(lib, name)
    SYM(copy_anchors, s, "SecTrustCopyAnchorCertificates");
    SYM(copy_certs, s, "SecTrustSettingsCopyCertificates");
    SYM(copy_settings, s, "SecTrustSettingsCopyTrustSettings");
    SYM(copy_data, s, "SecCertificateCopyData");
    SYM(count, cf, "CFArrayGetCount");
    SYM(at, cf, "CFArrayGetValueAtIndex");
    SYM(bytes, cf, "CFDataGetBytePtr");
    SYM(length, cf, "CFDataGetLength");
    SYM(dict_get, cf, "CFDictionaryGetValue");
    SYM(num_get, cf, "CFNumberGetValue");
    SYM(release, cf, "CFRelease");
    SYM(result_key, s, "kSecTrustSettingsResult");
#undef SYM
    if (!sec.copy_anchors || !sec.copy_data || !sec.count || !sec.at ||
        !sec.bytes || !sec.length || !sec.release)
        return add_file(a, "/etc/ssl/cert.pem");

    int added = 0;
    CFRef arr = NULL;
    if (sec.copy_anchors(&arr) == 0 && arr) {
        for (CFIndex i = 0, n = sec.count(arr); i < n; i++)
            added += add_cert_ref(a, sec.at(arr, i));
        sec.release(arr);
    }
    if (sec.copy_certs && sec.copy_settings && sec.dict_get && sec.num_get) {
        for (int domain = 0; domain <= 1; domain++) { /* user, admin */
            arr = NULL;
            if (sec.copy_certs(domain, &arr) != 0 || !arr) continue;
            for (CFIndex i = 0, n = sec.count(arr); i < n; i++) {
                CFRef cert = sec.at(arr, i);
                if (user_trusts(cert, domain)) added += add_cert_ref(a, cert);
            }
            sec.release(arr);
        }
    }
    return added;
}

#else
/* the first bundle file a distribution keeps, or failing that the
   directories */
static int add_system(Anchors *a) {
    static const char *const files[] = {
        "/etc/ssl/certs/ca-certificates.crt",                /* Debian, Ubuntu, Arch, Gentoo */
        "/etc/pki/tls/certs/ca-bundle.crt",                  /* Fedora, RHEL */
        "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem", /* RHEL 7+ */
        "/etc/ssl/ca-bundle.pem",                            /* openSUSE */
        "/etc/pki/tls/cacert.pem",                           /* OpenELEC */
        "/etc/ssl/cert.pem",                                 /* Alpine, the BSDs */
        "/usr/local/share/certs/ca-root-nss.crt",            /* FreeBSD */
        "/usr/local/etc/ssl/cert.pem",
    };
    static const char *const dirs[] = {
        "/etc/ssl/certs",
        "/etc/pki/tls/certs",
        "/system/etc/security/cacerts",                      /* Android */
        "/apex/com.android.conscrypt/cacerts",
    };
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) {
        int r = add_file(a, files[i]);
        if (r > 0) return r;
    }
    int added = 0;
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs && added == 0; i++)
        added = add_dir(a, dirs[i]);
#ifdef __ANDROID__
    added += add_dir(a, "/data/misc/user/0/cacerts-added");
#endif
    return added;
}
#endif

/* ---- the default trust, loaded on the first connection ---- */

static Anchors g_default;
static int g_system_n;
static int g_loaded;
static pthread_mutex_t g_load_mu = PTHREAD_MUTEX_INITIALIZER;

static void load_default(void) {
    pthread_mutex_lock(&g_load_mu);
    if (!g_loaded) {
        const char *file = getenv("SSL_CERT_FILE");
        const char *dirs = getenv("SSL_CERT_DIR");
        int n = 0;
        if (file && *file) {
            int r = add_file(&g_default, file);
            if (r > 0) n += r;
        } else {
            n += add_system(&g_default);
        }
        if (dirs && *dirs) n += add_dir_list(&g_default, dirs);
        g_system_n = n;
        add_pem(&g_default, xs_ca_pem, xs_ca_pem_len);
        g_loaded = 1;
    }
    pthread_mutex_unlock(&g_load_mu);
}

int xs_tls_anchor_count(void) {
    load_default();
    return g_default.n ? (int)g_default.n : -1;
}

int xs_tls_system_anchor_count(void) {
    load_default();
    return g_system_n;
}

int xs_tls_pem_cert_count(const char *pem, size_t len) {
    Anchors a = {0};
    int n = add_pem(&a, (const unsigned char *)pem, len);
    anchors_free(&a);
    return n;
}

static int g_insecure_mode = -1; /* -1 = not read from the environment yet */

static int insecure_global(void) {
    if (g_insecure_mode == -1) {
        const char *e = getenv("XS_TLS_INSECURE");
        g_insecure_mode = (e && *e && *e != '0') ? 1 : 0;
    }
    return g_insecure_mode;
}

void xs_tls_set_insecure(int on) { g_insecure_mode = on ? 1 : 0; }
int  xs_tls_is_insecure(void)    { return insecure_global(); }

/* ---- checking nothing: take the key from the server's certificate ---- */

typedef struct {
    const br_x509_class *vtable;
    br_x509_decoder_context dc;
    int index;
} NoCheck;

static void nc_dn(void *ctx, const void *data, size_t len) { (void)ctx; (void)data; (void)len; }
static void nc_start_chain(const br_x509_class **ctx, const char *name) {
    (void)name;
    ((NoCheck *)(void *)ctx)->index = -1;
}
static void nc_start_cert(const br_x509_class **ctx, uint32_t length) {
    NoCheck *x = (NoCheck *)(void *)ctx;
    (void)length;
    if (++x->index == 0) br_x509_decoder_init(&x->dc, nc_dn, NULL);
}
static void nc_append(const br_x509_class **ctx, const unsigned char *buf, size_t len) {
    NoCheck *x = (NoCheck *)(void *)ctx;
    if (x->index == 0) br_x509_decoder_push(&x->dc, buf, len);
}
static void nc_end_cert(const br_x509_class **ctx) { (void)ctx; }
static unsigned nc_end_chain(const br_x509_class **ctx) {
    NoCheck *x = (NoCheck *)(void *)ctx;
    return x->index >= 0 && br_x509_decoder_get_pkey(&x->dc) ? 0 : BR_ERR_X509_EMPTY_CHAIN;
}
static const br_x509_pkey *nc_get_pkey(const br_x509_class *const *ctx, unsigned *usages) {
    NoCheck *x = (NoCheck *)(void *)ctx;
    if (usages) *usages = BR_KEYTYPE_KEYX | BR_KEYTYPE_SIGN;
    return br_x509_decoder_get_pkey(&x->dc);
}
static const br_x509_class nocheck_vtable = {
    sizeof(NoCheck),
    nc_start_chain, nc_start_cert, nc_append, nc_end_cert, nc_end_chain, nc_get_pkey
};

/* ---- connections ---- */

struct xs_tls_conn {
    br_ssl_client_context sc;
    br_x509_minimal_context xc;
    NoCheck nc;
    Anchors own;
    br_sslio_context ioc;
    int fd;
    unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
};

static int sock_read(void *ctx, unsigned char *buf, size_t len) {
    int fd = *(int *)ctx;
    ssize_t n = read(fd, buf, len);
    if (n <= 0) return -1;
    return (int)n;
}

static int sock_write(void *ctx, const unsigned char *buf, size_t len) {
    int fd = *(int *)ctx;
    ssize_t n = write(fd, buf, len);
    if (n <= 0) return -1;
    return (int)n;
}

static const char *alert_text(int alert) {
    switch (alert) {
    case 40:  return "it found nothing it can agree on with this client";
    case 42: case 43: case 44: case 45: case 46: case 48:
              return "it refused the certificate this client sent";
    case 70:  return "it doesn't speak a TLS version this client does (1.0 to 1.2)";
    case 71:  return "it wants stronger security than this client offers";
    case 112: return "it doesn't serve that host name";
    default:  return NULL;
    }
}

static void error_text(int err, const char *host, char *buf, size_t n) {
    const char *why = NULL;
    switch (err) {
    case BR_ERR_X509_NOT_TRUSTED:
        why = "its certificate isn't signed by an authority this system trusts"; break;
    case BR_ERR_X509_EXPIRED:
        why = "its certificate has expired or isn't valid yet (or this clock is wrong)"; break;
    case BR_ERR_X509_BAD_SERVER_NAME:
        snprintf(buf, n, "TLS with %s failed: its certificate is for a different host name", host);
        return;
    case BR_ERR_X509_BAD_SIGNATURE:
        why = "a signature in its certificate chain is wrong"; break;
    case BR_ERR_X509_NOT_CA:
        why = "its certificate was signed by a certificate that isn't an authority"; break;
    case BR_ERR_X509_FORBIDDEN_KEY_USAGE:
        why = "its certificate isn't allowed for TLS servers"; break;
    case BR_ERR_X509_WEAK_PUBLIC_KEY:
        why = "its certificate's key is too weak"; break;
    case BR_ERR_X509_EMPTY_CHAIN:
        why = "it sent no certificate"; break;
    case BR_ERR_X509_UNSUPPORTED: case BR_ERR_X509_WRONG_KEY_TYPE:
    case BR_ERR_X509_CRITICAL_EXTENSION:
        why = "its certificate uses something this client doesn't support"; break;
    case BR_ERR_X509_TIME_UNKNOWN:
        why = "this system's clock can't be read to check its certificate"; break;
    case BR_ERR_BAD_VERSION: case BR_ERR_UNSUPPORTED_VERSION:
        why = "it doesn't speak a TLS version this client does (1.0 to 1.2)"; break;
    case BR_ERR_IO:
        why = "the connection closed during the handshake"; break;
    case 0:
        why = "the connection closed during the handshake"; break;
    default:
        if (err >= BR_ERR_RECV_FATAL_ALERT && err < BR_ERR_SEND_FATAL_ALERT) {
            int alert = err - BR_ERR_RECV_FATAL_ALERT;
            const char *t = alert_text(alert);
            if (t) snprintf(buf, n, "TLS with %s failed: the server ended it because %s", host, t);
            else snprintf(buf, n, "TLS with %s failed: the server ended it (alert %d)", host, alert);
            return;
        }
        if (err >= 32 && err < 64) {
            why = "its certificate couldn't be read"; break;
        }
        snprintf(buf, n, "TLS with %s failed (BearSSL error %d)", host, err);
        return;
    }
    snprintf(buf, n, "TLS with %s failed: %s", host, why);
}

static void set_err(char *err, size_t errlen, const char *msg, const char *host) {
    if (err && errlen) snprintf(err, errlen, "TLS with %s failed: %s", host, msg);
}

xs_tls_conn *xs_tls_connect_opts(int fd, const char *hostname,
                                 const xs_tls_opts *opts,
                                 char *err, size_t errlen) {
    const char *host = hostname ? hostname : "(no host)";
    xs_tls_conn *c = (xs_tls_conn *)calloc(1, sizeof(xs_tls_conn));
    if (!c) { set_err(err, errlen, "out of memory", host); return NULL; }
    c->fd = fd;

    int insecure = insecure_global() || (opts && opts->insecure);
    const br_x509_trust_anchor *ta = NULL;
    size_t nta = 0;
    if (opts && opts->ca_pem) {
        add_pem(&c->own, (const unsigned char *)opts->ca_pem, opts->ca_len);
        if (c->own.n == 0 && !insecure) {
            set_err(err, errlen, "the ca option has no certificates in it", host);
            free(c);
            return NULL;
        }
        ta = c->own.v; nta = c->own.n;
    } else if (!insecure) {
        load_default();
        if (g_default.n == 0) {
            set_err(err, errlen, "there are no root certificates to check it against", host);
            free(c);
            return NULL;
        }
        ta = g_default.v; nta = g_default.n;
    }

    br_ssl_client_init_full(&c->sc, &c->xc, ta, nta);
    if (insecure) {
        c->nc.vtable = &nocheck_vtable;
        br_ssl_engine_set_x509(&c->sc.eng, &c->nc.vtable);
    }

    br_ssl_engine_set_buffer(&c->sc.eng, c->iobuf, sizeof(c->iobuf), 1);
    br_ssl_client_reset(&c->sc, hostname, 0);
    br_sslio_init(&c->ioc, &c->sc.eng, sock_read, &c->fd, sock_write, &c->fd);

    br_sslio_flush(&c->ioc);
    if (br_ssl_engine_current_state(&c->sc.eng) == BR_SSL_CLOSED) {
        if (err && errlen) error_text(br_ssl_engine_last_error(&c->sc.eng), host, err, errlen);
        anchors_free(&c->own);
        free(c);
        return NULL;
    }
    return c;
}

xs_tls_conn *xs_tls_connect(int fd, const char *hostname) {
    char err[256];
    xs_tls_conn *c = xs_tls_connect_opts(fd, hostname, NULL, err, sizeof err);
    if (!c) fprintf(stderr, "xs: %s\n", err);
    return c;
}

int xs_tls_read(xs_tls_conn *conn, void *buf, int len) {
    return br_sslio_read(&conn->ioc, buf, len);
}

int xs_tls_write(xs_tls_conn *conn, const void *buf, int len) {
    int r = br_sslio_write_all(&conn->ioc, buf, len);
    if (r < 0) return -1;
    br_sslio_flush(&conn->ioc);
    return len;
}

void xs_tls_close(xs_tls_conn *conn) {
    if (!conn) return;
    br_sslio_close(&conn->ioc);
    close(conn->fd);
    anchors_free(&conn->own);
    free(conn);
}
