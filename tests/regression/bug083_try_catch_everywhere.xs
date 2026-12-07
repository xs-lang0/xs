-- bug083: a function-local `var log` (any name that clashes with a C
-- library function) came out of --emit c declared as `log` but used as
-- `xs_user_log`, so the C didn't compile. The rest pins down try/catch
-- results that every backend has to agree on: throws from arithmetic, from
-- `throw`, nested handlers that rethrow, and try used as a value.

fn safe_div(a, b) {
    try {
        return a / b
    } catch e {
        return -1
    }
}
var s = 0
for i in 0..400 { s = s + safe_div(i, i % 4) }
assert_eq(s, 36467)

fn parse_all(xs) {
    var good = 0
    var bad = []
    for x in xs {
        try {
            if x < 0 { throw "negative {x}" }
            good = good + x
        } catch e {
            bad.push(e)
        }
    }
    return [good, bad]
}
let r = parse_all([1, -2, 3, -4, 5])
assert_eq(r[0], 9)
assert_eq(r[1], ["negative -2", "negative -4"])

fn nested(n) {
    var log = []
    try {
        try {
            if n > 1 { throw "inner" }
            log.push("ok")
        } catch e {
            log.push(e)
            throw "outer"
        }
    } catch e2 {
        log.push(e2)
    }
    log.push("after")
    return log
}
assert_eq(nested(0), ["ok", "after"])
assert_eq(nested(5), ["inner", "outer", "after"])

fn value_of_try(x) {
    let v = try { 10 / x } catch e { 0 }
    return v
}
assert_eq(value_of_try(2), 5)
assert_eq(value_of_try(0), 0)

println("bug083: ok")
