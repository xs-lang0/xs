-- bug080: deleting a key from a map could hide other keys. The table
-- probes linearly, and a delete left an empty slot in the middle of a run
-- of colliding keys, so a key placed after it was no longer found (and a
-- later insert of it made a duplicate). Keys also keep insertion order
-- through deletes and growth.

var m = #{}
for i in 0..600 { m["k{i}"] = i }
for i in 0..600 {
    if i % 3 == 0 { m.remove("k{i}") }
}
assert_eq(m.len(), 400)
var missing = 0
var wrong = 0
for i in 0..600 {
    let v = m["k{i}"]
    if i % 3 == 0 {
        if v != null { wrong += 1 }
    } else {
        if v == null { missing += 1 } else if v != i { wrong += 1 }
    }
}
assert_eq(missing, 0)
assert_eq(wrong, 0)

for i in 0..600 {
    if i % 3 == 0 { m["k{i}"] = -i }
}
assert_eq(m.len(), 600)
assert_eq(m["k3"], -3)
assert_eq(m["k4"], 4)

let ks = m.keys()
assert_eq(ks[0], "k1")
assert_eq(ks[399], "k599")
assert_eq(ks[400], "k0")

var small = #{"a": 1, "b": 2, "c": 3}
small.remove("b")
small["d"] = 4
assert_eq(small.keys(), ["a", "c", "d"])

println("bug080: ok")
