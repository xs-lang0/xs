-- type(...) as the first thing in a statement, and what a module is

import math
module Geo {
    fn area(a) { a * a }
}

fn kind(x) { type(x) }
type Size = int
let n: Size = 3

assert_eq(kind(n), "int")
assert_eq(kind({a: 1}), "map")
assert_eq([kind(math), kind(Geo), type({m: math}.m)], ["module", "module", "module"])
let m = math
assert_eq([type(m), m.floor(2.5)], ["module", 2])
assert_eq(Geo.area(3), 9)

println("bug123: ok")
