-- skip-emit: all (the transpilers don't lower all of this yet, see STATUS.md)
-- errors and effects that leave a function handed to a built-in: the
-- built-in is still running underneath, and has to be unwound with it

fn boom(x) { if x == 2 { throw "boom {x}" } else { x } }

fn caught(f) { try { f() } catch e { "caught {e}" } }
assert_eq(caught(fn() { [1, 2, 3].map(boom) }), "caught boom 2")
assert_eq(caught(fn() { [1, 2, 3].filter(fn(x) { throw "f" }) }), "caught f")
assert_eq(caught(fn() { [3, 1, 2].sort_by(fn(x) { throw "s" }) }), "caught s")
assert_eq(caught(fn() { [1, 2].reduce(fn(a, b) { throw "r" }, 0) }), "caught r")
assert_eq(caught(fn() { {a: 1}.map(fn(k, v) { throw "m" }) }), "caught m")
assert_eq(caught(fn() { map([1], fn(x) { throw "g" }) }), "caught g")

-- in the same function as the try, and in the middle of an expression
var log = []
let direct = try { [1, 2, 3].each(fn(x) { log.push(x)
    if x == 2 { throw "stop" } }) } catch e { [e, 1 + 1] }
assert_eq(direct, ["stop", 2])
assert_eq(log, [1, 2])
assert_eq([caught(fn() { [2].map(boom) }) for i in 0..3], ["caught boom 2", "caught boom 2", "caught boom 2"])

-- caught and handled inside, several deep, and thrown again on the way
fn inner() { [1].map(fn(x) { try { [2].map(boom) } catch e { throw "{e} again" } }) }
assert_eq(caught(inner), "caught boom 2 again")
assert_eq([1, 2, 3].map(fn(x) { try { boom(x) } catch e { 0 } }), [1, 0, 3])

-- defer and finally still run
var steps = []
fn careful() {
    defer steps.push("defer")
    try { [1].map(fn(x) {
        defer steps.push("inner defer")
        throw "x"
    }) } finally { steps.push("finally") }
}
assert_eq(caught(careful), "caught x")
assert_eq(steps, ["inner defer", "finally", "defer"])

-- errors from xs itself
fn kind_of(f) { try { f() } catch e { e.kind } }
assert_eq(kind_of(fn() { [1].map(fn(x) { [][x] }) }), "IndexError")
fn deep(n) { 1 + [n].map(fn(x) { deep(x + 1) })[0] }
assert(kind_of(fn() { deep(0) }) != null)

-- an arm that doesn't resume ends its handle from in there too
effect Ask { fn n() }
effect Other { fn o() }
assert_eq(handle { [1, 2].map((x) => x + perform Ask.n()) } { Ask.n() => 9 }, 9)
fn two(a, b) { [a, b] }
assert_eq(two(1, handle { [1, 2].map((x) => x + perform Ask.n()) } { Ask.n() => 9 }), [1, 9])
assert_eq(two(1, handle { 1 + perform Ask.n() } { Ask.n() => 9 }), [1, 9])
fn far() { [1].map(fn(x) { [2].map(fn(y) { perform Ask.n() }) }) }
assert_eq(handle { let _v = far()
    "not reached" } { Ask.n() => "left" }, "left")
assert_eq(handle { two(handle { far() } { Other.o() => 1 }, 2) } { Ask.n() => "outer" }, "outer")
assert_eq([handle { far() } { Ask.n() => i } for i in 0..3], [0, 1, 2])
-- and one that does carries on in there
assert_eq(handle { [1, 2].map((x) => x + perform Ask.n()) } { Ask.n() => resume(5) }, [6, 7])

-- a throw out of a handle, and out of an arm
assert_eq(caught(fn() { handle { throw "body" } { Ask.n() => 1 } }), "caught body")
assert_eq(caught(fn() { handle { perform Ask.n() } { Ask.n() => { throw "arm" } } }), "caught arm")
-- a try between a perform and its handler is no handler
assert_eq(handle { try { 1 + perform Ask.n() } catch e { "wrong" } } { Ask.n() => resume(2) }, 3)

fn risky() { try { perform Ask.n() } catch e { e.kind } }
assert_eq(risky(), "UnhandledEffect")

println("errors through callbacks: ok")
