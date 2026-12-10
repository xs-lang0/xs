-- skip-backend: xs.wasm-interp (recurses deeper than the tree-walker can in a wasm engine)
-- bug108: defer and try. A defer made inside a try body ran when the
-- try ended in C and wasm instead of when the function returned; a
-- throw from a call inside a try left that call's defers waiting; C's
-- runtime kept only 64 try handlers and 256 defers and call frames, so
-- deeper recursion with a try in it jumped to the wrong handler; and
-- the VM kept 64 defers a frame and dropped the rest.

var log = []
fn inner() {
    defer { log.push("inner") }
    throw "boom"
}
fn outer() {
    defer { log.push("outer") }
    try {
        defer { log.push("in try") }
        inner()
    } catch e {
        log.push("caught {e}")
    }
    log.push("after")
}
outer()
assert_eq(repr(log), "[inner, caught boom, after, in try, outer]")

fn b() {
    var out = []
    for i in 0..3 {
        defer { out.push("d {i}") }
        try { throw i } catch e { if e == 1 { return out } }
    }
    out
}
assert_eq(repr(b()), "[d 1, d 0]")

fn down(n) {
    if n == 0 { throw "bottom" }
    try {
        return down(n - 1)
    } catch e {
        if n % 100 == 0 { throw "{e} {n}" }
        throw e
    }
}
var got = null
try { down(300) } catch e { got = e }
assert_eq(repr(got), "bottom 100 200 300")

var trail = []
fn rec(n) {
    defer { trail.push(n) }
    if n > 0 { rec(n - 1) }
}
rec(400)
assert_eq(repr(trail.len()), "401")
assert_eq(repr(trail[0]), "0")
assert_eq(repr(trail[400]), "400")

var n = 0
fn many() {
    for i in 0..1500 { defer { n += 1 } }
}
many()
assert_eq(repr(n), "1500")

fn tail_value() {
    var x = 1
    defer { x = 99 }
    x + 1
}
assert_eq(repr(tail_value()), "2")
