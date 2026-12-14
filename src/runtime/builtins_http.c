#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "core/xs_compat.h"
#include "runtime/interp.h"
#include "runtime/builtins.h"
#include "net/http_server.h"
#include "runtime/concurrent.h"
#include "runtime/triggers.h"
#include "core/value.h"
#include "runtime/error.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdint.h>
#include <errno.h>
#include "net/sock_compat.h"

extern Value *http_do_request(const char *method, const char *url,
                              XSMap *extra_headers, const char *body,
                              size_t body_len);

/* http high-level module */
static Value *native_http_get(Interp *ig, Value **a, int n) {
    (void)ig;
#ifdef XS_HAS_SOCKETS
    if (n<1||VAL_TAG(a[0])!=XS_STR) return value_incref(XS_NULL_VAL);
    XSMap *hdrs=NULL;
    if (n>=2&&VAL_TAG(a[1])==XS_MAP) {
        Value *hv=map_get(a[1]->map,"headers");
        if (hv&&VAL_TAG(hv)==XS_MAP) hdrs=hv->map;
    }
    return http_do_request("GET",a[0]->s,hdrs,NULL,0);
#else
    (void)a;(void)n;
    xs_runtime_error(span_zero(), "HttpError", NULL,
        "http client not available on this platform");
    return value_incref(XS_NULL_VAL);
#endif
}
static Value *native_http_post(Interp *ig, Value **a, int n) {
    (void)ig;
#ifdef XS_HAS_SOCKETS
    if (n<1||VAL_TAG(a[0])!=XS_STR) return value_incref(XS_NULL_VAL);
    const char *body=NULL; size_t body_len=0;
    if (n>=2&&VAL_TAG(a[1])==XS_STR) { body=a[1]->s; body_len=strlen(a[1]->s); }
    XSMap *hdrs=NULL;
    if (n>=3&&VAL_TAG(a[2])==XS_MAP) {
        Value *hv=map_get(a[2]->map,"headers");
        if (hv&&VAL_TAG(hv)==XS_MAP) hdrs=hv->map; else hdrs=a[2]->map;
    }
    return http_do_request("POST",a[0]->s,hdrs,body,body_len);
#else
    (void)a;(void)n;
    xs_runtime_error(span_zero(), "HttpError", NULL,
        "http client not available on this platform");
    return value_incref(XS_NULL_VAL);
#endif
}
static Value *native_http_put(Interp *ig, Value **a, int n) {
    (void)ig;
#ifdef XS_HAS_SOCKETS
    if (n<1||VAL_TAG(a[0])!=XS_STR) return value_incref(XS_NULL_VAL);
    const char *body=NULL; size_t body_len=0;
    if (n>=2&&VAL_TAG(a[1])==XS_STR) { body=a[1]->s; body_len=strlen(a[1]->s); }
    XSMap *hdrs=NULL;
    if (n>=3&&VAL_TAG(a[2])==XS_MAP) {
        Value *hv=map_get(a[2]->map,"headers");
        if (hv&&VAL_TAG(hv)==XS_MAP) hdrs=hv->map; else hdrs=a[2]->map;
    }
    return http_do_request("PUT",a[0]->s,hdrs,body,body_len);
#else
    (void)a;(void)n;
    xs_runtime_error(span_zero(), "HttpError", NULL,
        "http client not available on this platform");
    return value_incref(XS_NULL_VAL);
#endif
}
static Value *native_http_delete(Interp *ig, Value **a, int n) {
    (void)ig;
#ifdef XS_HAS_SOCKETS
    if (n<1||VAL_TAG(a[0])!=XS_STR) return value_incref(XS_NULL_VAL);
    XSMap *hdrs=NULL;
    if (n>=2&&VAL_TAG(a[1])==XS_MAP) {
        Value *hv=map_get(a[1]->map,"headers");
        if (hv&&VAL_TAG(hv)==XS_MAP) hdrs=hv->map;
    }
    return http_do_request("DELETE",a[0]->s,hdrs,NULL,0);
#else
    (void)a;(void)n;
    xs_runtime_error(span_zero(), "HttpError", NULL,
        "http client not available on this platform");
    return value_incref(XS_NULL_VAL);
#endif
}
static Value *native_http_patch(Interp *ig, Value **a, int n) {
    (void)ig;
#ifdef XS_HAS_SOCKETS
    if (n<1||VAL_TAG(a[0])!=XS_STR) return value_incref(XS_NULL_VAL);
    const char *body=NULL; size_t body_len=0;
    if (n>=2&&VAL_TAG(a[1])==XS_STR) { body=a[1]->s; body_len=strlen(a[1]->s); }
    XSMap *hdrs=NULL;
    if (n>=3&&VAL_TAG(a[2])==XS_MAP) {
        Value *hv=map_get(a[2]->map,"headers");
        if (hv&&VAL_TAG(hv)==XS_MAP) hdrs=hv->map; else hdrs=a[2]->map;
    }
    return http_do_request("PATCH",a[0]->s,hdrs,body,body_len);
#else
    (void)a;(void)n;
    xs_runtime_error(span_zero(), "HttpError", NULL,
        "http client not available on this platform");
    return value_incref(XS_NULL_VAL);
#endif
}

/* http.request(method, url, opts) - full request with options map */
static Value *native_http_request(Interp *ig, Value **a, int n) {
    (void)ig;
#ifdef XS_HAS_SOCKETS
    if (n<2||VAL_TAG(a[0])!=XS_STR||VAL_TAG(a[1])!=XS_STR) return value_incref(XS_NULL_VAL);
    const char *method = a[0]->s;
    const char *url = a[1]->s;
    XSMap *hdrs = NULL;
    const char *body = NULL;
    size_t body_len = 0;
    if (n >= 3 && VAL_TAG(a[2]) == XS_MAP) {
        Value *hv = map_get(a[2]->map, "headers");
        if (hv && VAL_TAG(hv) == XS_MAP) hdrs = hv->map;
        Value *bv = map_get(a[2]->map, "body");
        if (bv && VAL_TAG(bv) == XS_STR) { body = bv->s; body_len = strlen(bv->s); }
    }
    Value *result = http_do_request(method, url, hdrs, body, body_len);
    /* add 'ok' field for convenience */
    if (result && VAL_TAG(result) == XS_MAP) {
        Value *sv = map_get(result->map, "status");
        if (sv && VAL_TAG(sv) == XS_INT) {
            int ok = (VAL_INT(sv) >= 200 && VAL_INT(sv) < 300) ? 1 : 0;
            map_take(result->map, "ok", ok ? value_incref(XS_TRUE_VAL) : value_incref(XS_FALSE_VAL));
        }
    }
    return result;
#else
    (void)a;(void)n;
    xs_runtime_error(span_zero(), "HttpError", NULL,
        "http client not available on this platform");
    return value_incref(XS_NULL_VAL);
#endif
}

/* Match `pattern` against `path` and populate params. Pattern segments
 * starting with ':' capture the corresponding path segment by name.
 * Returns 1 on match, 0 on miss. params is allocated even on miss so
 * the caller's only job is to value_decref it.
 * Only native_http_serve uses it. */
#ifdef XS_HAS_SOCKETS
static int route_match(const char *pattern, const char *path, Value **params_out) {
    Value *params = xs_map_new();
    *params_out = params;
    const char *pp = pattern, *qp = path;
    while (*pp || *qp) {
        if (*pp == '/') pp++;
        if (*qp == '/') qp++;
        if (!*pp && !*qp) return 1;
        if (!*pp || !*qp) return 0;
        const char *pe = strchr(pp, '/'); if (!pe) pe = pp + strlen(pp);
        const char *qe = strchr(qp, '/'); if (!qe) qe = qp + strlen(qp);
        size_t plen = (size_t)(pe - pp);
        size_t qlen = (size_t)(qe - qp);
        if (plen > 0 && pp[0] == ':') {
            char name[128]; size_t nlen = plen - 1;
            if (nlen >= sizeof name) nlen = sizeof name - 1;
            memcpy(name, pp + 1, nlen); name[nlen] = 0;
            char val[1024]; size_t vlen = qlen;
            if (vlen >= sizeof val) vlen = sizeof val - 1;
            memcpy(val, qp, vlen); val[vlen] = 0;
            Value *vv = xs_str(val);
            map_set(params->map, name, vv);
            value_decref(vv);
        } else if (plen == 1 && pp[0] == '*') {
            /* trailing wildcard */
            return 1;
        } else if (plen != qlen || memcmp(pp, qp, plen) != 0) {
            return 0;
        }
        pp = pe; qp = qe;
    }
    return 1;
}
#endif /* XS_HAS_SOCKETS */

/* http.serve(port, handler)
   HTTP/1.1 server. `handler` is either:
     - an XS function taking a request map {method, path, query, headers,
       body} and returning a response map {status?, headers?, body}; or
     - a router map {routes: [...], middleware?: [...], not_found?: fn}
       where each route is {method, pattern, handler}. Patterns may
       include `:name` captures (populating req.params) and `*` as a
       trailing wildcard. Method matches case-insensitively; "ANY" or
       "*" matches every method.
   Each accepted connection blocks the GIL during handler execution but
   releases it during socket I/O. Blocks the calling thread until killed. */

#ifdef XS_HAS_SOCKETS
static Value *serve_failed(int fd, int port) {
    xs_runtime_error(span_zero(), "HttpError", NULL,
        "http.serve can't use port %d: %s", port, xs_sock_error());
    if (fd >= 0) close(fd);
    return value_incref(XS_NULL_VAL);
}

#define MAX_REQUEST_HEAD (64 * 1024)
#define MAX_REQUEST_BODY (64 * 1024 * 1024)

/* A whole request, NUL-terminated: the head, then as much body as it says
   there is. NULL if the client went away, or with *refuse set to a status
   when it asks for too much. */
static char *read_request(int fd, int *refuse) {
    size_t cap = 16384, len = 0, want = 0;
    char *buf = xs_malloc(cap);
    while (!want || len < want) {
        if (len + 1 >= cap) { cap *= 2; buf = xs_realloc(buf, cap); }
        ssize_t got = sock_recv(fd, buf + len, cap - len - 1);
        if (got <= 0) { free(buf); return NULL; }
        len += (size_t)got;
        buf[len] = 0;
        if (want) continue;
        char *end = strstr(buf, "\r\n\r\n");
        if (!end) {
            if (len > MAX_REQUEST_HEAD) { *refuse = 431; free(buf); return NULL; }
            continue;
        }
        size_t head = (size_t)(end - buf) + 4;
        unsigned long long body = 0;
        for (char *l = strstr(buf, "\r\n"); l && l < end; l = strstr(l + 2, "\r\n")) {
            if (strncasecmp(l + 2, "content-length:", 15) == 0) body = strtoull(l + 17, NULL, 10);
            /* it wants to hear that the body is welcome first */
            if (strncasecmp(l + 2, "expect: 100", 11) == 0)
                sock_send(fd, "HTTP/1.1 100 Continue\r\n\r\n", 25);
        }
        if (body > MAX_REQUEST_BODY) { *refuse = 413; free(buf); return NULL; }
        want = head + (size_t)body;
    }
    buf[want] = 0;
    return buf;
}

static void send_all(int fd, const char *p, size_t n) {
    while (n > 0) {
        ssize_t w = sock_send(fd, p, n);
        if (w <= 0) return;
        p += w;
        n -= (size_t)w;
    }
}

/* called with the GIL held, and lets go of it to write */
static void send_response(int fd, int status, XSMap *headers, const char *body) {
    size_t blen = strlen(body), cap = 256, len;
    char *head = xs_malloc(cap);
    len = (size_t)snprintf(head, cap, "HTTP/1.1 %d %s\r\nContent-Length: %zu\r\nConnection: close\r\n",
                           status, http_status_text(status), blen);
    for (int i = 0; headers && i < headers->len; i++) {
        int at = headers->order[i];
        Value *v = headers->vals[at];
        if (!v || VAL_TAG(v) == XS_NULL || strcasecmp(headers->keys[at], "content-length") == 0) continue;
        char *text = value_str(v);
        /* a line break would let the value write headers of its own */
        for (char *c = text; *c; c++) if (*c == '\r' || *c == '\n') *c = ' ';
        size_t need = len + strlen(headers->keys[at]) + strlen(text) + 8;
        if (need > cap) { cap = need * 2; head = xs_realloc(head, cap); }
        len += (size_t)snprintf(head + len, cap - len, "%s: %s\r\n", headers->keys[at], text);
        free(text);
    }
    memcpy(head + len, "\r\n", 2);
    len += 2;
    xs_gil_release();
    send_all(fd, head, len);
    send_all(fd, body, blen);
    xs_gil_acquire();
    free(head);
}
#endif

static Value *native_http_serve(Interp *ig, Value **a, int n) {
#ifndef XS_HAS_SOCKETS
    (void)ig; (void)a; (void)n;
    fprintf(stderr, "http.serve: not available on this platform\n");
    return value_incref(XS_NULL_VAL);
#else
    if (n < 2 || VAL_TAG(a[0]) != XS_INT) {
        fprintf(stderr, "http.serve: expected (port: int, handler|router)\n");
        return value_incref(XS_NULL_VAL);
    }
    int port = (int)VAL_INT(a[0]);
    Value *handler = a[1];
    Value *router = NULL;
    int htag = VAL_TAG(handler);
    if (htag == XS_MAP || htag == XS_MODULE) {
        /* router-shaped second arg */
        if (handler->map && map_get(handler->map, "routes")) {
            router = handler;
            handler = NULL;
        } else {
            fprintf(stderr, "http.serve: map argument missing 'routes'\n");
            return value_incref(XS_NULL_VAL);
        }
    } else if (!value_is_callable(handler)) {
        fprintf(stderr, "http.serve: expected (port: int, handler|router)\n");
        return value_incref(XS_NULL_VAL);
    }

    xs_sock_init();
    int lfd = (int)socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) return serve_failed(lfd, port);
    sock_server_port(lfd);

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (bind(lfd, (struct sockaddr *)&addr, sizeof addr) < 0 || listen(lfd, 64) < 0)
        return serve_failed(lfd, port);
    fprintf(stderr, "http.serve: listening on :%d\n", port);

    for (;;) {
        struct sockaddr_in cli = {0};
        socklen_t clen = sizeof cli;
        /* Wait for a connection with a short timeout so the periodic
           trigger machinery (@every / @cron / @watch / @on_signal)
           keeps ticking. The GIL is released for the wait so any
           spawned XS tasks can run; trigger callbacks fire under
           the GIL once select returns. */
        fd_set rset; FD_ZERO(&rset); FD_SET(lfd, &rset);
        struct timeval tv = { 0, 100 * 1000 };
        xs_gil_release();
        int sel = select(lfd + 1, &rset, NULL, NULL, &tv);
        xs_gil_acquire();
        if (sel == 0) { trigger_pump_due(ig); continue; }
        if (sel < 0)  { if (EINTR_LIKE(errno)) { trigger_pump_due(ig); continue; }
                        break; }
        trigger_pump_due(ig);
        xs_gil_release();
        int cfd = (int)accept(lfd, (struct sockaddr *)&cli, &clen);
        xs_gil_acquire();
        if (cfd < 0) continue;   /* it hung up before we got to it */

        /* One client at a time, so one that connects and says nothing (as
           browsers do, to be ready) can't be waited on for long. */
        sock_timeout(cfd, 5000);
        xs_gil_release();
        int refuse = 0;
        char *buf = read_request(cfd, &refuse);
        xs_gil_acquire();
        if (!buf) {
            if (refuse) send_response(cfd, refuse, NULL, http_status_text(refuse));
            close(cfd);
            continue;
        }

        /* Parse request line: METHOD PATH VERSION\r\n */
        char method[16] = "GET", url[2048] = "/", version[16] = "HTTP/1.1";
        sscanf(buf, "%15s %2047s %15s", method, url, version);

        /* Split path/query */
        char path[2048] = {0}, query[2048] = {0};
        const char *qmark = strchr(url, '?');
        if (qmark) {
            size_t plen = (size_t)(qmark - url);
            if (plen >= sizeof path) plen = sizeof path - 1;
            memcpy(path, url, plen); path[plen] = 0;
            snprintf(query, sizeof query, "%s", qmark + 1);
        } else {
            snprintf(path, sizeof path, "%s", url);
        }

        /* Collect headers until blank line */
        Value *hmap = xs_map_new();
        char *p = strstr(buf, "\r\n");
        if (p) p += 2;
        while (p && *p && !(p[0] == '\r' && p[1] == '\n')) {
            char *eol = strstr(p, "\r\n");
            if (!eol) break;
            char *colon = memchr(p, ':', (size_t)(eol - p));
            if (colon) {
                size_t nlen = (size_t)(colon - p);
                char name[256]; if (nlen >= sizeof name) nlen = sizeof name - 1;
                memcpy(name, p, nlen); name[nlen] = 0;
                for (size_t k = 0; k < nlen; k++)
                    if (name[k] >= 'A' && name[k] <= 'Z') name[k] = (char)(name[k] + 32);
                char *v = colon + 1;
                while (v < eol && (*v == ' ' || *v == '\t')) v++;
                size_t vlen = (size_t)(eol - v);
                char val[4096]; if (vlen >= sizeof val) vlen = sizeof val - 1;
                memcpy(val, v, vlen); val[vlen] = 0;
                Value *sv = xs_str(val);
                map_set(hmap->map, name, sv);
                value_decref(sv);
            }
            p = eol + 2;
        }

        /* Body starts after \r\n\r\n */
        const char *body = "";
        char *body_start = strstr(buf, "\r\n\r\n");
        if (body_start) body = body_start + 4;

        /* Build request map */
        Value *req = xs_map_new();
        Value *mv = xs_str(method); map_set(req->map, "method", mv); value_decref(mv);
        Value *pv = xs_str(path);   map_set(req->map, "path",   pv); value_decref(pv);
        Value *qv = xs_str(query);  map_set(req->map, "query",  qv); value_decref(qv);
        map_set(req->map, "headers", hmap); value_decref(hmap);
        Value *bv = xs_str(body);   map_set(req->map, "body",   bv); value_decref(bv);

        Value *res = NULL, *err = NULL;
        Value *chosen_handler = handler;
        if (router) {
            /* Run middleware first; if any returns a non-null map it
             * short-circuits the router. */
            Value *mws = map_get(router->map, "middleware");
            if (mws && VAL_TAG(mws) == XS_ARRAY && mws->arr) {
                for (int mi = 0; mi < mws->arr->len && !res && !err; mi++) {
                    Value *mw = mws->arr->items[mi];
                    if (!mw) continue;
                    if (!value_is_callable(mw)) continue;
                    Value *margs[1] = { req };
                    Value *mres = call_value_catching(ig, mw, margs, 1, "http.serve middleware", &err);
                    if (mres && (VAL_TAG(mres) == XS_MAP || VAL_TAG(mres) == XS_MODULE) && mres->map) {
                        res = mres;
                    } else if (mres) {
                        value_decref(mres);
                    }
                }
            }
            if (!res && !err) {
                Value *routes = map_get(router->map, "routes");
                if (routes && VAL_TAG(routes) == XS_ARRAY && routes->arr) {
                    for (int ri = 0; ri < routes->arr->len; ri++) {
                        Value *route = routes->arr->items[ri];
                        if (!route || (VAL_TAG(route) != XS_MAP && VAL_TAG(route) != XS_MODULE) || !route->map) continue;
                        Value *rmv = map_get(route->map, "method");
                        Value *rpv = map_get(route->map, "pattern");
                        Value *rhv = map_get(route->map, "handler");
                        if (!rpv || VAL_TAG(rpv) != XS_STR) continue;
                        if (!rhv) continue;
                        const char *rm = (rmv && VAL_TAG(rmv) == XS_STR) ? rmv->s : "GET";
                        if (strcmp(rm, "*") != 0 && strcasecmp(rm, "ANY") != 0 &&
                            strcasecmp(rm, method) != 0) continue;
                        Value *params = NULL;
                        if (route_match(rpv->s, path, &params)) {
                            map_set(req->map, "params", params);
                            value_decref(params);
                            chosen_handler = rhv;
                            Value *args[1] = { req };
                            res = call_value_catching(ig, chosen_handler, args, 1, "http.serve route", &err);
                            break;
                        }
                        value_decref(params);
                    }
                }
                if (!res && !err) {
                    Value *nf = map_get(router->map, "not_found");
                    if (value_is_callable(nf)) {
                        Value *args[1] = { req };
                        res = call_value_catching(ig, nf, args, 1, "http.serve not_found", &err);
                    } else {
                        res = xs_map_new();
                        Value *sv = xs_int(404); map_set(res->map, "status", sv); value_decref(sv);
                        Value *bvv = xs_str("not found"); map_set(res->map, "body", bvv); value_decref(bvv);
                    }
                }
            }
        } else {
            Value *args[1] = { req };
            res = call_value_catching(ig, chosen_handler, args, 1, "http.serve handler", &err);
        }
        value_decref(req);
        free(buf);

        if (err) {
            /* one bad request mustn't take the server down */
            Value *m = VAL_TAG(err) == XS_MAP ? map_get_lit(err->map, "message") : NULL;
            char *what = value_str(m ? m : err);
            fprintf(stderr, "http.serve: %s %s: %s\n", method, path, what);
            free(what);
            value_decref(err);
            if (res) value_decref(res);
            send_response(cfd, 500, NULL, "internal server error");
            close(cfd);
            continue;
        }

        int status = 200;
        const char *rbody = "";
        XSMap *rheaders = NULL;
        if (res && (VAL_TAG(res) == XS_MAP || VAL_TAG(res) == XS_MODULE) && res->map) {
            Value *sv = map_get(res->map, "status");
            if (sv && VAL_TAG(sv) == XS_INT) status = (int)VAL_INT(sv);
            Value *bv2 = map_get(res->map, "body");
            if (bv2 && VAL_TAG(bv2) == XS_STR) rbody = bv2->s;
            Value *hv = map_get(res->map, "headers");
            if (hv && VAL_TAG(hv) == XS_MAP && hv->map) rheaders = hv->map;
        } else if (res && VAL_TAG(res) == XS_STR) {
            rbody = res->s;
        }

        send_response(cfd, status, rheaders, rbody);
        close(cfd);
        if (res) value_decref(res);
    }
    close(lfd);
    return value_incref(XS_NULL_VAL);
#endif
}

Value *make_http_module(void) {
    XSMap *m=map_new();
    map_take(m,"get",     xs_native(native_http_get));
    map_take(m,"post",    xs_native(native_http_post));
    map_take(m,"put",     xs_native(native_http_put));
    map_take(m,"delete",  xs_native(native_http_delete));
    map_take(m,"patch",   xs_native(native_http_patch));
    map_take(m,"request", xs_native(native_http_request));
    map_take(m,"serve",   xs_native(native_http_serve));
    return xs_module(m);
}
