-- skip-emit: c, wasm
-- (--emit c and wasm still fill a generator's values up front, so the
-- endless ones here can't run there; see STATUS.md)
-- skip-backend: xs.wasm-interp (no threads under wasi, so the tree-walker fills generators up front)
-- bug095: the VM ran a generator's whole body before handing out the
-- first value, so an endless generator died with "yielded > 1M values"
-- and a finally in one ran too early. Generators now stop at each
-- yield. The interpreter's comprehensions, spreads and .collect() also
-- didn't take generators.

fn* naturals() { var i = 0; while true { yield i; i += 1 } }
var sum = 0
for x in naturals() { if x > 100 { break }; sum += x }
assert_eq(sum, 5050)

let it = naturals()
assert_eq(it.next().value, 0)
assert_eq(it.next().value, 1)
assert_eq(it.next(), #{"value": 2, "done": false})

fn* squares(n) { for i in 0..n { yield i * i } }
assert_eq([x for x in squares(4)], [0, 1, 4, 9])
assert_eq(squares(3).collect(), [0, 1, 4])
assert_eq(squares(3).to_array(), [0, 1, 4])
assert_eq([...squares(3)], [0, 1, 4])
assert_eq([0, ...squares(2), 9], [0, 0, 1, 9])
let g = squares(1)
assert_eq(g.next(), #{"value": 0, "done": false})
assert_eq(g.next(), #{"value": null, "done": true})
assert_eq(g.next(), #{"value": null, "done": true})

var log = []
fn* guarded() { try { yield 1; yield 2 } finally { log.push("fin") } }
for x in guarded() { log.push(x) }
assert_eq(log, [1, 2, "fin"])

fn* failing() { yield 1; throw "bad" }
log = []
try { for x in failing() { log.push(x) } } catch e { log.push("caught {e}") }
assert_eq(log, [1, "caught bad"])

fn* inner() { yield "a"; yield "b" }
fn* outer() { for x in inner() { yield x.upper() }; yield "end" }
assert_eq([x for x in outer()], ["A", "B", "end"])

fn* counter() { var n = 0; let peek = || n; n = 5; yield peek(); n = 7; yield peek() }
assert_eq([x for x in counter()], [5, 7])

fn take(gen, n) {
    var out = []
    for x in gen { if out.len() >= n { break }; out.push(x) }
    return out
}
assert_eq(take(naturals(), 5), [0, 1, 2, 3, 4])
println("ok")
