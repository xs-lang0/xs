-- bug097: a range pattern compared any value with its bounds, so on
-- the VM a string (or null, or an array) in front of `2..=5` stopped
-- the program with "operator '<=' is not defined". A range only takes
-- values of its bounds' kind.

fn d(x) {
    match x {
        2..=5 => "small"
        v @ 10..20 => "teen {v}"
        1.5..2.0 => "fl"
        _ => "other"
    }
}
assert_eq(d(3), "small")
assert_eq(d(5), "small")
assert_eq(d("hi"), "other")
assert_eq(d(null), "other")
assert_eq(d([1]), "other")
assert_eq(d(true), "other")
assert_eq(d(15), "teen 15")
assert_eq(d(20), "other")
assert_eq(d(1.7), "fl")
println("ok")
