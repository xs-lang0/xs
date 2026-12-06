-- bug079: Ok / Err / Some and `?` work the same on every backend. The vm
-- built them as {_tag, _val} maps (they printed as maps and type() said
-- "map"), the interpreter's unwrap_or handed back an Err and its map left
-- Ok alone, js and wasm had no Ok at all and c no Some, and the vm's `?`
-- left the function without running its defers. A bare `None` in a
-- pattern was a binding, so it matched anything. Along the way: a wasm
-- call `f()` went to a top-level fn f instead of the parameter f, and a
-- float literal pattern compared as an int there.

var log = []

fn half(n) {
    if n % 2 == 1 { return Err("odd {n}") }
    return Ok(n / 2)
}

fn quarter(n) {
    defer { log.push("quarter {n}") }
    let q = half(half(n)?)?
    return Ok(q)
}

assert_eq(str(quarter(8)), "Ok(2)")
assert_eq(str(quarter(6)), "Err(odd 3)")
assert_eq(log, ["quarter 8", "quarter 6"])

assert_eq(str(Ok(42)), "Ok(42)")
assert_eq(str(Some(3)), "Some(3)")
assert_eq(type(Ok(1)), "Ok")
assert_eq(type(Err(1)), "Err")
assert_eq(None(), null)
assert(Ok(1) == Ok(1), "equal results")
assert(Ok(1) != Err(1), "Ok is not Err")

assert_eq(Ok(42).unwrap(), 42)
assert_eq(Err("bad").unwrap_or(0), 0)
assert_eq(str(Ok(42).map(fn(x) { x + 1 })), "Ok(43)")
assert_eq(str(Err("e").map(fn(x) { x + 1 })), "Err(e)")
assert_eq(str(Err("e").map_err(fn(e) { "wrapped {e}" })), "Err(wrapped e)")
assert_eq(str(Ok(1).and_then(fn(x) { Ok(x + 10) })), "Ok(11)")
assert_eq(str(Err("e").or_else(fn(e) { Ok(0) })), "Ok(0)")
assert_eq(str(Ok(5).ok()), "Some(5)")
assert_eq(Err(5).ok(), null)
assert_eq(str(Err(5).err()), "Some(5)")
assert_eq(str(Some(2).map(fn(x) { x * 3 })), "Some(6)")
assert_eq(Err("x").unwrap_or_else(fn(e) { "default for {e}" }), "default for x")
assert(Ok(1).is_ok() and Err(1).is_err() and Some(1).is_some(), "is_*")
assert(None().is_none(), "null is None")
assert_eq(None().unwrap_or(9), 9)

fn unwrap_kind(r) {
    try {
        r.unwrap()
        return "ok"
    } catch e {
        return "{e.kind}: {e.message}"
    }
}
assert_eq(unwrap_kind(Err("boom")), "ValueError: unwrap called on Err(boom)")
assert_eq(unwrap_kind(Ok(1)), "ok")

fn describe(x) {
    match x {
        None => "none",
        Some(v) => "some {v}",
        Ok(v) => "ok {v}",
        Err(e) => "err {e}",
        _ => "other",
    }
}
assert_eq(describe(null), "none")
assert_eq(describe(Some(1)), "some 1")
assert_eq(describe(Ok(2)), "ok 2")
assert_eq(describe(Err(3)), "err 3")
assert_eq(describe(5), "other")

enum Maybe { Just(v), None }
fn show(m) {
    match m {
        Just(v) => "just {v}",
        None => "nothing",
        _ => "other",
    }
}
assert_eq(show(Maybe::Just(1)), "just 1")
assert_eq(show(Maybe::None), "nothing")
assert_eq(show(null), "nothing")
assert_eq(show(3), "other")

let pair = Ok((1, 2))
let got = match pair {
    Ok((a, b)) => a + b,
    _ => -1,
}
assert_eq(got, 3)

fn f(x) { x }
fn call_it(f) { f() }
assert_eq(call_it(fn() { 7 }), 7)

fn which(x) {
    match x {
        2.5 => "two and a half",
        2 => "two",
        _ => "other",
    }
}
assert_eq(which(2.5), "two and a half")
assert_eq(which(2), "two")

println("bug079: ok")
