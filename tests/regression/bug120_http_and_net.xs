-- skip-emit: all (no sockets in emitted programs)
-- skip-backend: xs.wasm (no sockets under wasi)
-- http and net talking to themselves, on every platform

import http
import json
import net
import time

let PORT = 20000 + time.now_ns() // 1000 % 10000
let HOST = "127.0.0.1"    -- only this machine: no firewall question
let base = "http://127.0.0.1:{PORT}"

spawn {
    http.serve(PORT, {
        routes: [
            {method: "GET", pattern: "/", handler: fn(req) { {status: 200, body: "home"} }},
            {method: "GET", pattern: "/users/:id", handler: fn(req) {
                {status: 200, body: json.stringify({id: req.params.id, query: req.query})}
            }},
            {method: "POST", pattern: "/echo", handler: fn(req) {
                {status: 201, body: req.body, headers: {"X-Len": req.body.len()}}
            }},
            {method: "GET", pattern: "/boom", handler: fn(req) { throw "handler broke" }},
            {method: "GET", pattern: "/headers", handler: fn(req) {
                {status: 200, body: req.headers["x-test"], headers: {
                    "X-Long": "v" * 5000,
                    "X-Split": "a\r\nX-Evil: 1",
                }}
            }},
        ],
    }, HOST)
}

fn wait_for_server() {
    for i in 0..100 {
        try { return http.get(base) } catch e { time.sleep(0.02) }
    }
    panic("the server never came up")
}
let home = wait_for_server()
assert_eq([home.status, home.body], [200, "home"])
assert_eq(json.parse(http.get("{base}/users/7?a=b").body), {id: "7", query: "a=b"})
assert_eq(http.get("{base}/nope").status, 404)

-- a body too big for one read, both ways
let big = "0123456789" * 30000
let echo = http.post("{base}/echo", big)
assert_eq([echo.status, echo.body.len(), echo.body == big], [201, 300000, true])
assert_eq(echo.headers["X-Len"], "300000")

-- a handler that throws is a 500, and the server carries on
assert_eq(http.get("{base}/boom").status, 500)
assert_eq(http.get(base).body, "home")

-- headers: sent, long ones, and no way to smuggle one in
let h = http.request("GET", "{base}/headers", {headers: {"X-Test": "yes"}})
assert_eq([h.body, h.headers["X-Long"].len(), h.headers["X-Evil"]], ["yes", 5000, null])

-- several at once
let many = [spawn { http.get("{base}/users/{i}").status } for i in 0..5]
assert_eq([await t for t in many], [200, 200, 200, 200, 200])

-- failures say so
fn kind(f) { try { f() } catch e { e.kind } }
assert_eq(kind(fn() { http.serve(PORT, fn(req) { "x" }, HOST) }), "HttpError")
assert_eq(kind(fn() { http.get("http://127.0.0.1:1/") }), "HttpError")
assert_eq(kind(fn() { http.get("http://no.such.host.invalid/") }), "HttpError")

-- a raw connection
let conn = net.tcp_connect("127.0.0.1", PORT)
net.send(conn, "GET / HTTP/1.1\r\nHost: x\r\n\r\n")
assert(net.recv(conn, 4096).starts_with("HTTP/1.1 200 OK"))
assert(net.close(conn))
assert("127.0.0.1" in net.resolve("127.0.0.1"))

-- datagrams
fn free_udp(from) {
    for p in from..from + 500 {
        let sock = net.udp_bind(p, HOST)
        if sock != null { return (sock, p) }
    }
}
let (a, from) = free_udp(PORT + 1)
let (b, to) = free_udp(from + 1)
assert(net.udp_send(a, "127.0.0.1", to, "ping"))
let got = net.udp_recv(b, 100)
assert_eq([got.data, got.host, got.port], ["ping", "127.0.0.1", from])
net.set_timeout(b, 50)
assert_eq(net.udp_recv(b, 100), null)

println("http and net: ok")
exit(0)
