-- bug105: strings and iteration. A for loop over a string walked its
-- bytes in the interpreter and the VM, a comprehension over a string
-- gave nothing, a map comprehension ran its `for` clauses one after the
-- other instead of nesting them, comprehensions in C, JS and wasm took
-- a map's entries apart wrongly, and upper/lower were ASCII only in C.
-- `println("{}")` printed an empty line in the interpreter, which read
-- `{}` as a placeholder.

var seen = []
for c in "héy" { seen.push(c) }
assert_eq(repr(seen), "[h, é, y]")
assert_eq(repr([c for c in "héy"]), "[h, é, y]")
assert_eq(repr([..."héy"]), "[h, é, y]")
assert_eq(repr("héy".chars()), "[h, é, y]")
assert_eq(repr(#{c: 1 for c in "ab"}), "\{a: 1, b: 1}")

let m = #{"a": 1, "b": 2}
assert_eq(repr([k for k in m]), "[a, b]")
assert_eq(repr([(k, v) for k, v in m]), "[(a, 1), (b, 2)]")
assert_eq(repr(#{k: v * 10 for k, v in m}), "\{a: 10, b: 20}")
assert_eq(repr(#{"{k}{x}": v * x for k, v in m for x in 1..3}), "\{a1: 1, a2: 2, b1: 2, b2: 4}")
assert_eq(repr([(a, b) for a in 0..2 for b in "xy"]), "[(0, x), (0, y), (1, x), (1, y)]")
assert_eq(repr([x for x in 0..10 if x % 3 == 0]), "[0, 3, 6, 9]")
let r = 1..4
assert_eq(repr([x * x for x in r]), "[1, 4, 9]")
assert_eq(repr(#{"{x}": x for x in r}), "\{1: 1, 2: 2, 3: 3}")

assert_eq(repr("héllo wörld".upper()), "HÉLLO WÖRLD")
assert_eq(repr("ÀÉÎ ΣΑΣ Привет".lower()), "àéî σασ привет")
assert_eq(repr("straße".upper()), "STRAßE")
assert_eq(repr("ÄbÇ".to_lower()), "äbç")
assert_eq(repr("abc".upper()), "ABC")

assert_eq(repr("{}"), "\{}")
assert_eq(repr(str(#{})), "\{}")
assert_eq(repr("a{}b".len()), "4")
println("{}")
println("{} {}", 1, 2)

assert_eq(repr(1..5), "1..5")
assert_eq(repr(0..=3), "0..=3")
assert_eq(repr([1..5]), "[1..5]")
assert_eq(repr(str(1..5)), "1..5")
assert_eq(repr(2..2), "2..2")
