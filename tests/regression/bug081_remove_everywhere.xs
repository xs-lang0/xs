-- bug081: remove() disagreed between backends. The VM ignored negative
-- array indexes, the wasm build had no map or array remove at all, and the
-- JS and C output returned true/false for map remove where the runtime
-- returns null (or threw / did nothing for arrays).

var a = [1, 2, 3]
assert_eq(a.remove(0), 1)
assert_eq(a.remove(-1), 3)
assert_eq(a, [2])
assert_eq([1].remove(5), null)

fn take_first(x) { return x.remove(0) }
var c = [7, 8]
assert_eq(take_first(c), 7)
assert_eq(c, [8])

var m = #{"q": 1, "r": 2}
assert_eq(m.remove("q"), null)
assert_eq(m.remove("nope"), null)
assert_eq(m.keys(), ["r"])
m.delete("r")
assert_eq(m.len(), 0)

println("bug081: ok")
