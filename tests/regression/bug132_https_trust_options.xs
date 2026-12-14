-- skip-emit: all (no sockets in emitted programs)
-- skip-backend: xs.wasm (no sockets under wasi)
-- https options: ca and verify are checked before anything is sent, and
-- a map with neither is still a post's headers. No network needed.

import http

fn http_error(f) {
    try { f() } catch e { return "{e.kind}: {e.message}" }
    "no error"
}

assert_eq(http_error(|| http.get("https://127.0.0.1:1/", {ca: "not a certificate"})),
          "HttpError: http: the ca option has no certificates in it")
assert_eq(http_error(|| http.get("https://127.0.0.1:1/", {ca: 5})),
          "TypeError: http: ca must be a string of PEM certificates")
assert_eq(http_error(|| http.get("https://127.0.0.1:1/", {verify: "no"})),
          "TypeError: http: verify must be true or false")
assert_eq(http_error(|| http.request("GET", "https://127.0.0.1:1/", {verify: 0})),
          "TypeError: http: verify must be true or false")
assert_eq(http_error(|| http.post("https://127.0.0.1:1/", "x", {ca: ""})),
          "HttpError: http: the ca option has no certificates in it")

-- good options get as far as connecting (port 1 has nothing on it)
let e = http_error(|| http.get("https://127.0.0.1:1/", {verify: false}))
assert(e.starts_with("HttpError: could not connect to 127.0.0.1:1"), e)
assert(!e.contains("completed successfully"), e)

println("bug132: ok")
