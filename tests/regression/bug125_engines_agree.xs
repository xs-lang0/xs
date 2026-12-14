-- things the VM and the interpreter had different answers for, or both wrong

fn kind_of(f) { try { f() } catch e { e.kind } }

assert_eq(['a' < 'b', 'b' <= 'a', 'b' > 'a', 'a' >= 'a'], [true, false, true, true])

-- operators on what they aren't for are errors, not numbers
assert_eq(kind_of(fn() { 7 / true }), "type mismatch")
assert_eq(kind_of(fn() { 7 % "a" }), "type mismatch")
assert_eq(kind_of(fn() { 7 ** "a" }), "type mismatch")
assert_eq(kind_of(fn() { null / 2 }), "type mismatch")
assert_eq(kind_of(fn() { "ab" < 7 }), "type mismatch")
assert_eq([7.5 % 2, 2 ** -1, 9 ** 0.5], [1.5, 0.5, 3.0])

-- a failed task fails every time it's awaited, a finished one keeps its value
let bad = spawn { throw "x" }
assert_eq([try { await bad } catch e { e }, try { await bad } catch e { e }], ["x", "x"])
let good = spawn { 5 }
assert_eq([await good, await good], [5, 5])

-- the target of += is worked out once
var calls = 0
fn at(i) {
    calls += 1
    i
}
let xs = [1, 2, 3]
xs[at(1)] += 10
assert_eq([xs, calls], [[1, 12, 3], 1])
struct Box { n }
let box = Box { n: 1 }
fn get_box() {
    calls += 1
    box
}
get_box().n += 4
assert_eq([box.n, calls], [5, 2])
var total = { let m = {a: [1]}
    m.a[at(0)] += 1
    m.a[0] }
assert_eq(total, 2)

module Geo { let k = 3 }
assert_eq([len(Geo), Geo["k"]], [1, 3])

-- an empty block after a name
var done = true
while !done {}
if done {} else { panic("no") }
for x in xs {}
struct pt { v = 1 }
assert_eq((pt {}).v, 1)

println("bug125: ok")
