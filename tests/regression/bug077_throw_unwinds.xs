-- bug077: a throw leaves everything after it unrun, and the frames it
-- passes through run their defers on the way out. --emit wasm carried
-- on after a throw (the statements after it ran, the function returned
-- normally); a runtime error caught one frame up skipped the callee's
-- defers on the VM; the interpreter let `try { return f() }` escape its
-- catch, because f ran after the function had already left the try, and
-- ran a function's defers before f instead of after; and when the right
-- side of `x = f()` threw, the interpreter still set x to null.

var log = []

fn boom(n) {
    log.push("before {n}")
    if n > 1 { throw "boom {n}" }
    log.push("after {n}")
    return n
}

fn guarded(n) {
    try {
        return boom(n)
    } catch e {
        log.push("caught {e}")
        return -1
    }
}
assert_eq(guarded(1), 1)
assert_eq(guarded(2), -1)
assert_eq(log, ["before 1", "after 1", "before 2", "caught boom 2"])

fn inner(n) {
    defer { log.push("inner defer") }
    return 10 / n
}
fn outer(n) {
    try {
        return inner(n)
    } catch e {
        log.push("caught {e.kind}")
        return -1
    }
}
log = []
assert_eq(outer(0), -1)
assert_eq(outer(5), 2)
assert_eq(log, ["inner defer", "caught division by zero", "inner defer"])

fn g() {
    log.push("g runs")
    return 1
}
fn with_defer() {
    defer { log.push("defer") }
    return g()
}
log = []
assert_eq(with_defer(), 1)
assert_eq(log, ["g runs", "defer"])

var total = 10
try { total = total + boom(3) } catch e { }
assert_eq(total, 10)

fn nested(n) {
    var steps = []
    try {
        steps.push("outer")
        try {
            steps.push("inner")
            throw "x"
            steps.push("unreachable")
        } catch e {
            steps.push("inner catch")
            if n > 0 { throw "y" }
        }
        steps.push("after inner")
    } catch e {
        steps.push("outer catch {e}")
    }
    return steps
}
assert_eq(nested(0), ["outer", "inner", "inner catch", "after inner"])
assert_eq(nested(1), ["outer", "inner", "inner catch", "outer catch y"])

fn finally_value(n) {
    var r = 0
    try {
        r = n * 10
        if n == 2 { throw "x" }
    } catch e {
        r = -1
    } finally {
        log.push("finally {n}")
    }
    return r + 1
}
log = []
assert_eq(finally_value(1), 11)
assert_eq(finally_value(2), 0)
assert_eq(log, ["finally 1", "finally 2"])

println("bug077: ok")
