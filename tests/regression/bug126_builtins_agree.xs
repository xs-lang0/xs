-- builtins and methods that gave a made-up answer, or a different one on
-- each engine: math on what isn't a number, sums past 64 bits, ord and
-- chr past ASCII, sorted, map keys that are numbers, ++ and in

import math

fn kind_of(f) { try { f() } catch e { e.kind } }

assert_eq([kind_of(fn() { sqrt("4") }), kind_of(fn() { sin([1]) }), kind_of(fn() { pow(2, "a") })],
          ["TypeError", "TypeError", "TypeError"])
assert_eq([sqrt(16), pow(2, 10), log(1)], [4.0, 1024.0, 0.0])

let m = 9223372036854775807
let big = 10 ** 20
assert_eq([[m, 1].sum(), [big, 1].sum(), sum([m, m])], [9223372036854775808, 100000000000000000001, 18446744073709551614])
assert_eq([[m, 2].product(), [m, 1].sum_by((x) => x), math.sum([m, 1]), math.prod([m, 2])],
          [18446744073709551614, 9223372036854775808, 9223372036854775808, 18446744073709551614])
assert_eq([[big, big].avg(), [1, 2].avg(), [].sum(), [].product(), sum([1.5, 2])], [100000000000000000000.0, 1.5, 0, 1, 3.5])
assert_eq([kind_of(fn() { ["a"].sum() }), kind_of(fn() { sum(7) })], ["TypeError", "TypeError"])
assert_eq([big.to_bin(), (-big).to_hex(), 255.to_hex()],
          ["0b1010110101111000111010111100010110101100011000100000000000000000000", "-0x56bc75e2d63100000", "0xff"])

assert_eq([ord("a"), ord('c'), ord("é"), chr(233), chr(65), char("héllo")], [97, 99, 233, "é", "A", "h"])
assert_eq([kind_of(fn() { ord(7) }), kind_of(fn() { chr("a") }), kind_of(fn() { chr(-1) })],
          ["TypeError", "TypeError", "ValueError"])

assert_eq([sorted([3, 1, 2]), sorted((2, 1)), sorted("cab"), sorted([[2], [1]])], [[1, 2, 3], [1, 2], ["a", "b", "c"], [[1], [2]]])
assert_eq(kind_of(fn() { sorted(5) }), "TypeError")
assert_eq([type_of(1), type_of("a"), type_of([1])], ["Int", "Str", "Array"])
assert_eq([contains([1, 2], 2), contains("abc", "b"), contains({a: 1}, "a"), is_array((1, 2))], [true, true, true, false])
assert_eq([enumerate([5], 1), sum((2, 1)), format(7), Ok(1, 2), map([1, 2], (x) => x * 2)], [[(1, 5)], 3, "7", Ok(1), [2, 4]])
assert_eq([kind_of(fn() { filter([1], 2) }), kind_of(fn() { range(2.5) }), kind_of(fn() { range(0, 5, 0) })],
          ["TypeError", "TypeError", "ValueError"])
assert_eq(kind_of(fn() { ["b", "a"].find(1) }), "not a function: cannot call this")
assert_eq([x for x in range(0, 6, 2)], [0, 2, 4])

let d = {a: 1, "1": 2, "true": 3}
assert_eq([d.get(1), d.has(1), d.get(true), d.get(2, 9), d[1]], [2, true, 3, 9, 2])
assert_eq(["-".join("ab"), {}.unwrap_or(0), {}.is_some(), 5.unwrap_or(0)], ["a-b", {}, true, 5])

assert_eq([true ++ "c", 1 ++ "a", [1] ++ [2], {a: 1} ++ {b: 2}, "took " + 5s], ["truec", "1a", [1, 2], {a: 1, b: 2}, "took 5s"])
assert_eq([kind_of(fn() { 1 ++ 2 }), kind_of(fn() { [1] ++ 2 }), kind_of(fn() { "3" << "3" })],
          ["type mismatch", "type mismatch", "type mismatch"])
assert_eq([kind_of(fn() { 1 in 5 }), kind_of(fn() { 1 in 5s }), 1 in null, "b" in "abc"], ["type mismatch", "type mismatch", false, true])
assert_eq([kind_of(fn() { [x for x in 7] }), kind_of(fn() { [x for x in true] })], ["TypeError", "TypeError"])
assert_eq([reversed([1, 2]), "abc".count("b")], [[2, 1], 1])

println("bug126: ok")
