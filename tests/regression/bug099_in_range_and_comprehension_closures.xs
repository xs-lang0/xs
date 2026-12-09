-- bug099: `2 in 0..3` parsed as `(2 in 0)..3`, and a closure made in a
-- comprehension saw the comprehension variable's last value instead of
-- the item it was made for.

assert_eq(2 in 0..3, true)
assert_eq(3 in 0..3, false)
assert_eq(3 in 0..=3, true)
assert_eq(5 not in 0..3, true)
assert_eq([x for x in 0..5 if x in 1..3], [1, 2])

assert_eq([f() for f in [|| i for i in 0..3]], [0, 1, 2])
let fs = #{"k{i}": || i * 10 for i in 0..3}
assert_eq(fs["k2"](), 20)
assert_eq([f() for f in [|| (a, b) for a in 0..2 for b in 0..2 if a != b]], [(0, 1), (1, 0)])
println("ok")
