-- bug107: closures and scope. A closure made at the top level in C
-- and wasm did not share the variable it captured, a lambda passed in
-- a for loop's iterable got the wrong function index in wasm, and in
-- JS a parameter took the name of an outer variable that had been
-- declared twice (`let x = 1; let x = x + 1; |x| x * 10` read the outer
-- x). A function's own variable named like a top-level one wrote the
-- top-level one in C; in wasm a block's variable did, a loop variable
-- stayed visible after its loop, and a closure read the top-level
-- variable instead of the one it captured. `!=` on a struct with only
-- `==` compared the fields instead of being the opposite of `==`.

var count = 0
let inc = || { count += 1; count }
inc()
inc()
assert_eq(repr(count), "2")
assert_eq(repr(inc()), "3")

var fs = []
for i in 0..3 { fs.push(|| i * 10) }
assert_eq(repr([f() for f in fs]), "[0, 10, 20]")

assert_eq(repr([x for x in [3, 1, 2].sorted().map(|v| v + 1)]), "[2, 3, 4]")
var acc = []
for y in [1, 2, 3].map(|v| v * 2) { acc.push(y) }
assert_eq(repr(acc), "[2, 4, 6]")

fn shadow() {
    let x = 1
    let x = x + 1
    let g = |x| x * 10
    fn h(x) { return x + 100 }
    return [x, g(5), h(7)]
}
assert_eq(repr(shadow()), "[2, 50, 107]")
fn redeclare(x) {
    let x = x * 3
    x
}
assert_eq(repr(redeclare(4)), "12")
assert_eq(repr([[-1, -2], [-3]]), "[[-1, -2], [-3]]")
assert_eq(repr([[-1.5], []]), "[[-1.5], []]")

struct V { x, y }
impl V { fn ==(self, o) { return self.x == o.x } }
struct C { x, y }
let a = V { x: 1, y: 2 }
let b = V { x: 1, y: 3 }
assert_eq(repr(a == b), "true")
assert_eq(repr(a != b), "false")
assert_eq(repr(C { x: 1, y: 2 } == C { x: 1, y: 3 }), "false")
assert_eq(repr(C { x: 1, y: 2 } != C { x: 1, y: 3 }), "true")
struct N { x }
impl N {
    fn ==(self, o) { return self.x == o.x }
    fn !=(self, o) { return "own" }
}
assert_eq(repr(N { x: 1 } != N { x: 1 }), "own")

var x = 100
let ytop = 7
fn plain() {
    var x = 5
    x = x + 1
    return x
}
fn param(x) { return x + 2 }
fn closure() {
    var x = 1
    let bump = || { x += 10; x }
    bump()
    return x
}
fn reads_global() { return x + ytop }
fn writes_global() { x = x + 1 }
assert_eq(repr([plain(), param(3), closure(), reads_global()]), "[6, 5, 11, 107]")
writes_global()
assert_eq(repr(x), "101")
var inner_seen = null
if true {
    let x = "inner"
    let show = || x
    inner_seen = show()
}
assert_eq(repr(inner_seen), "inner")
assert_eq(repr(x), "101")
var loop_seen = []
for x in 0..2 { loop_seen.push(x) }
assert_eq(repr(loop_seen), "[0, 1]")
assert_eq(repr(x), "101")
let twice = || x * 2
assert_eq(repr(twice()), "202")
fn trail_after(n) {
    var out = []
    for n in 0..2 { out.push(n) }
    out.push(n)
    out
}
assert_eq(repr(trail_after(9)), "[0, 1, 9]")
