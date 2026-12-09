-- bug103: slice, enum and literal patterns disagreed between the
-- transpilers and the interpreter: `[a, b, ...rest]` matched enum values
-- in C and wasm, a literal pattern matched a value of another type, and
-- spreads in array and map literals were dropped.

enum S { A(v), U }
fn d(x) {
    match x {
        S::U => "unit"
        S::A(v) => "a {v}"
        [] => "empty"
        [a] => "one {a}"
        [a, b, ...r] => "many {a} {b} {r}"
        "1" => "string one"
        1 => "int one"
        true => "true"
        _ => "other"
    }
}
assert_eq(repr(d([1, 2, 3, 4])), "many 1 2 [3, 4]")
assert_eq(repr(d([7])), "one 7")
assert_eq(repr(d([])), "empty")
assert_eq(repr(d(S::U)), "unit")
assert_eq(repr(d(S::A(5))), "a 5")
assert_eq(repr(d(1)), "int one")
assert_eq(repr(d("1")), "string one")
assert_eq(repr(d(1.0)), "other")
assert_eq(repr(d(true)), "true")
assert_eq(repr(d(null)), "other")

fn head_rest(xs) {
    match xs {
        [f, ...rest] => (f, rest.len())
        _ => null
    }
}
assert_eq(repr(head_rest([1, 2, 3, 4])), "(1, 3)")
assert_eq(repr(head_rest([9])), "(9, 0)")
assert_eq(repr(head_rest([])), "null")
assert_eq(repr(head_rest("abc")), "null")

let m = #{"a": 1, "b": 2}
assert_eq(repr(#{...m, "x": 3}), "\{a: 1, b: 2, x: 3}")
assert_eq(repr(#{"a": 0, ...m}), "\{a: 1, b: 2}")
assert_eq(repr([0, ...[1, 2], 3, ...[]]), "[0, 1, 2, 3]")
assert_eq(repr([..."héy"]), "[h, é, y]")

let xs = [10, 20, 30, 40, 50]
assert_eq(repr(xs[1..3]), "[20, 30]")
assert_eq(repr(xs[..2]), "[10, 20]")
assert_eq(repr(xs[3..]), "[40, 50]")
assert_eq(repr(xs[-2..]), "[40, 50]")
assert_eq(repr("hello"[1..4]), "ell")
assert_eq(repr("hello"[..-1]), "hell")

let (p, q) = (1, 2)
assert_eq(repr(p + q), "3")
let [h, ...t] = [1, 2, 3]
assert_eq(repr(h), "1")
assert_eq(repr(t), "[2, 3]")
