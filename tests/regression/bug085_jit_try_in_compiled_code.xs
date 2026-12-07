-- bug085: functions containing try/catch now compile under --jit. An
-- error raised by something compiled code calls directly (a native, an
-- arithmetic or bitwise helper) has to reach the handler before anything
-- else in the try runs, and a throw caught in a compiled caller must not
-- be read back as the callee's return value. (A stack overflow caught in
-- a compiled function is in tests/adversarial/test_deep_recursion.xs:
-- the transpilers have no depth limit to hit.)

fn kinds() {
    var out = []
    try { let _x = 1 / 0
          out.push("kept going") } catch e { out.push("div") }
    try { let _x = [0; -1]
          out.push("kept going") } catch e { out.push("rep") }
    try { let _x = 1 & true
          out.push("kept going") } catch e { out.push("band") }
    try { throw "x" } catch e { out.push("throw") }
    return out
}
assert_eq(kinds(), ["div", "rep", "band", "throw"])

fn thrower(n) {
    defer { n = n + 1 }
    if n > 0 { throw "t{n}" }
    return n
}
fn calls_thrower(n) {
    try {
        let r = thrower(n)
        return "returned {r}"
    } catch e {
        return "caught {e}"
    }
}
var results = []
for i in 0..4 { results.push(calls_thrower(i % 2)) }
assert_eq(results, ["returned 0", "caught t1", "returned 0", "caught t1"])

var total = 0
for i in 0..200 {
    try {
        total = total + 10 / (i % 5)
    } catch e {
        total = total - 1
    }
}
assert_eq(total, 760)

println("bug085: ok")
