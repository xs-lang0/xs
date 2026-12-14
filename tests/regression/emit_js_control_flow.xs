-- return, break, continue, throw and ? in the middle of an expression:
-- what came before them has happened, in order, and what's after hasn't
var order = []
fn p(x) { order.push(x)
    x }

fn inside(x) { [p(1), match x { 1 => { return "left" }, _ => p(2) }, p(3)] }
assert_eq(inside(1), "left")
assert_eq(order, [1])
order = []
assert_eq(inside(2), [1, 2, 3])

fn early(a) { let v = 1 + (if a > 3 { return "big" } else { a }) * 2
    "v {v}" }
assert_eq([early(1), early(9)], ["v 3", "big"])

var odd = []
for i in 0..10 {
    let k = if i == 6 { break } else if i % 2 == 0 { continue } else { i }
    odd.push(k)
}
assert_eq(odd, [1, 3, 5])

order = []
fn tried(x) { [p("a"), try { if x { throw "t" }
    p("b") } catch e { p("c {e}") }, p("d")] }
assert_eq([tried(true), tried(false)], [["a", "c t", "d"], ["a", "b", "d"]])

let mixed = [if i % 2 == 0 { let h = i * 2
    h + 1 } else { match i { 1 => "one", n if n > 2 => { let z = n
    z - 1 } _ => "?" } } for i in 0..5]
assert_eq(mixed, [1, "one", 5, 2, 9])

-- and / or give back a value, and only look as far as they have to
order = []
fn pick(a, b) { (a and p(b)) or p("z") }
assert_eq([pick(0, 1), pick(1, 5), pick(1, 0)], ["z", 5, "z"])
assert_eq(order, ["z", 5, 0, "z"])

let arr = [0, 0, 0]
arr[p(1)] = if p(2) > 1 { p(3) } else { 0 }
assert_eq(arr, [0, 3, 0])

fn counted() { var i = 0
    while { i += 1
        i < 4 } { p(i) }
    i }
assert_eq(counted(), 4)

var pairs = []
outer: for i in 0..4 {
    for j in 0..4 {
        let z = match j { 2 => { continue outer } 3 => 1, _ => j }
        if i == 2 { break outer }
        pairs.push([i, z])
    }
}
assert_eq(pairs, [[0, 0], [0, 1], [1, 0], [1, 1]])
assert_eq(loop { let y = loop { break 4 }
    break y * 2 }, 8)

var fins = []
fn fin(x) { for i in 0..3 { try { if i == x { return "ret {i}" } } finally { fins.push(i) } }
    "none" }
assert_eq([fin(1), fin(9)], ["ret 1", "none"])
assert_eq(fins, [0, 1, 0, 1, 2])

fn q(x) { let v = Ok(x)?
    let w = (if v > 1 { Err("bad {v}") } else { Ok(v + 1) })?
    Ok([v, w]) }
assert_eq(str(q(1)), "Ok([1, 2])")
assert_eq(str(q(2)), "Err(bad 2)")

-- a name declared again is a new one, whatever still holds the old
let x = 1
let old = fn() { x }
fn shadow(x) { let x = x + 1
    { let x = x * 2
        assert_eq(x, 4) }
    x }
assert_eq([shadow(1), old()], [2, 1])
println("ok")
