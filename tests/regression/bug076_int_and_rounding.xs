-- bug076: int(), floor, ceil and round follow one rule on every backend.
-- int(s) takes what an int literal takes (sign, 0x / 0b / 0o, blanks
-- around it) and goes past 64 bits instead of failing; a leading 0 used
-- to read as octal on the VM. A float past 2^63 truncates exactly, where
-- it used to come out as MIN. floor / ceil / round give ints in every
-- form (the bare function gave a float in the interpreter and was missing
-- in C, JS and wasm), round goes half away from zero, and round(x, n)
-- keeps n decimals.

assert_eq(int("42"), 42)
assert_eq(int("  -17  "), -17)
assert_eq(int("+5"), 5)
assert_eq(int("0x1F"), 31)
assert_eq(int("-0b101"), -5)
assert_eq(int("0o17"), 15)
assert_eq(int("010"), 10)
assert_eq(int("9223372036854775807"), 9223372036854775807)
assert_eq(str(int("9223372036854775808")), "9223372036854775808")
assert_eq(str(int("-9223372036854775808")), "-9223372036854775808")
assert_eq(str(int("123456789012345678901234567890")), "123456789012345678901234567890")
assert_eq(str(int("0xFFFFFFFFFFFFFFFFFF")), "4722366482869645213695")

fn kind_of(s) {
    try {
        int(s)
        return "ok"
    } catch e {
        return e.kind
    }
}
assert_eq(kind_of(""), "ValueError")
assert_eq(kind_of("abc"), "ValueError")
assert_eq(kind_of("12abc"), "ValueError")
assert_eq(kind_of("0x"), "ValueError")
assert_eq(kind_of("1_000"), "ValueError")
assert_eq(kind_of([1]), "TypeError")

assert_eq(int(3.9), 3)
assert_eq(int(-3.9), -3)
assert_eq(int(true), 1)
assert_eq(str(int(1.0e30)), "1000000000000000019884624838656")
assert_eq(str(int(-1.0e19)), "-10000000000000000000")
assert_eq(int(4503599627370497.0), 4503599627370497)

assert_eq(floor(2.5), 2)
assert_eq(ceil(2.5), 3)
assert_eq(round(2.5), 3)
assert_eq(round(-2.5), -3)
assert_eq(round(2.4), 2)
assert_eq(round(0.49999999999999994), 0)
assert_eq(floor(-2.5), -3)
assert_eq(ceil(-2.5), -2)
assert_eq(type(floor(2.5)), "int")
assert_eq(type(round(2.5)), "int")
assert_eq((2.5).floor(), 2)
assert_eq((-2.6).round(), -3)
assert_eq(floor(7), 7)
assert_eq(str(floor(1.0e20)), "100000000000000000000")
assert_eq(str((-1.5e19).ceil()), "-15000000000000000000")
assert_eq(str(round(10 ** 30)), "1000000000000000000000000000000")
assert_eq(round(2.567, 2), 2.57)
assert_eq((2.567).round(1), 2.6)
assert_eq(round(-2.565, 2), -2.57)

import math
assert_eq(math.floor(2.5), 2)
assert_eq(math.ceil(2.5), 3)
assert_eq(math.round(-2.5), -3)

println("bug076: ok")
