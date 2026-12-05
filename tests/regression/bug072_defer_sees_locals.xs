-- bug072: a defer body reads the function's locals as they are when it
-- runs, like a closure, and a defer in a loop keeps its own iteration.
-- The interpreter ran deferred bodies outside the function's scope (its
-- locals were "not defined"), the VM ran them against slots the loop had
-- moved past, JS hoisted them into a finally that couldn't see the body's
-- lets, wasm compiled one static copy per function, and C used GCC nested
-- functions, which clang (so every macOS build) refuses. A throw in C also
-- ran every pending defer, even those of functions outside the catching try.

var log = []

fn f() {
    var x = 1
    defer { log.push("a sees {x}") }
    defer log.push("b")
    x = 5
    for i in 0..3 { defer log.push("loop {i}") }
    return x
}
assert_eq(f(), 5)
assert_eq(log, ["loop 2", "loop 1", "loop 0", "b", "a sees 5"])

fn early(flag) {
    defer log.push("cleanup")
    if flag { return "early" }
    log.push("body")
    "late"
}
log = []
assert_eq(early(true), "early")
assert_eq(early(false), "late")
assert_eq(log, ["cleanup", "body", "cleanup"])

fn g() {
    defer log.push("g cleanup")
    throw "boom"
}
log = []
var r = ""
try { g() } catch e { r = "caught {e}" }
assert_eq(r, "caught boom")
assert_eq(log, ["g cleanup"])

-- a throw caught inside a function leaves that function's own defers
-- for its return
fn outer() {
    defer log.push("outer cleanup")
    try { g() } catch e { log.push("caught in outer") }
    log.push("outer body")
}
log = []
outer()
assert_eq(log, ["g cleanup", "caught in outer", "outer body", "outer cleanup"])

struct Holder { v }
impl Holder {
    fn get(self) {
        defer log.push("method {self.v}")
        self.v
    }
}
log = []
assert_eq(Holder { v: 3 }.get(), 3)
assert_eq(log, ["method 3"])

let lam = fn(n) {
    defer log.push("lambda {n}")
    n * 2
}
log = []
assert_eq(lam(4), 8)
assert_eq(log, ["lambda 4"])

println("bug072: ok")
