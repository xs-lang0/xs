-- bug106: numbers. JS printed whole floats like ints, treated a float
-- literal past 9e18 as an int and raised on 1.0 / 0; C and wasm
-- formatted some specs differently; `{x:.3e}` came out as `{x:.3}`
-- everywhere, `g` and `d` weren't there at all; float % and // by zero
-- raised in JS and wasm instead of giving NaN and infinities, and wasm
-- had no float % or // at all. A literal pattern matched a value of
-- another kind in the VM, C and wasm (1 took 1.0).

assert_eq(repr(1.0), "1.0")
assert_eq(repr(2.5 * 2), "5.0")
assert_eq(repr(10 / 4), "2")
assert_eq(repr(10 / 5), "2")
assert_eq(repr(7 // 2), "3")
assert_eq(repr(-7 // 2), "-4")
assert_eq(repr(7 % 3), "1")
assert_eq(repr(-7 % 3), "-1")
assert_eq(repr(1e21), "1e+21")
assert_eq(repr(1e-7), "1e-07")
assert_eq(repr(0.1 + 0.2), "0.30000000000000004")
assert_eq(repr(3.0 == 3), "true")
assert_eq(repr(float("2.5e3")), "2500.0")
assert_eq(repr(float("  -0.0 ")), "-0.0")
assert_eq(repr(int(3.9)), "3")
assert_eq(repr(int(-3.9)), "-3")
assert_eq(repr(int("42")), "42")
assert_eq(repr(round(2.5)), "3")
assert_eq(repr(round(-2.5)), "-3")
assert_eq(repr(round(3.14159, 2)), "3.14")
assert_eq(repr(floor(-1.5)), "-2")
assert_eq(repr(ceil(-1.5)), "-1")
assert_eq(repr(abs(-4.5)), "4.5")
assert_eq(repr(type(1.0)), "float")
assert_eq(repr(type(1)), "int")
assert_eq(repr(9007199254740993), "9007199254740993")
assert_eq(repr(9007199254740993 + 1), "9007199254740994")
assert_eq(repr(2 ** 53 + 1), "9007199254740993")

let pi = 3.14159
let big = 1234567
assert_eq(repr("{pi:.3f}"), "3.142")
assert_eq(repr("{pi:.2}"), "3.14")
assert_eq(repr("{pi:8.2}|"), "    3.14|")
assert_eq(repr("{pi:<8.2}|"), "3.14    |")
assert_eq(repr("{pi:^8.2}|"), "  3.14  |")
assert_eq(repr("{pi:.2%}"), "314.16%")
assert_eq(repr("{12345.678:e}"), "1.234568e+04")
assert_eq(repr("{-3.5:08.2f}"), "-0003.50")
assert_eq(repr("{big:,}"), "1,234,567")
assert_eq(repr("{255:x}"), "ff")
assert_eq(repr("{255:X}"), "FF")
assert_eq(repr("{8:b}"), "1000")
assert_eq(repr("{8:o}"), "10")
assert_eq(repr("{42:0>5}"), "00042")
assert_eq(repr("{1e300 * 10}"), "1e+301")
assert_eq(repr("{0.1:.20f}"), "0.10000000000000000555")
let third = 1 / 3.0
assert_eq(repr("{third:.15e}"), "3.333333333333333e-01")
assert_eq(repr("{third:g}"), "0.333333")
assert_eq(repr("{123456789.0:g}"), "1.23457e+08")
assert_eq(repr("{0.0000123:G}"), "1.23E-05")
assert_eq(repr("{100.0:#g}"), "100.000")
assert_eq(repr("{42:d}"), "42")
assert_eq(repr("{-3.9:d}"), "-3")
assert_eq(repr("{} and {}".format(1, "two")), "1 and two")
assert_eq(repr(255.to_hex()), "0xff")
assert_eq(repr(8.to_oct()), "0o10")
assert_eq(repr(5.to_bin()), "0b101")
assert_eq(repr(7.clamp(0, 5)), "5")
assert_eq(repr(2.pow(10)), "1024")
assert_eq(repr(16.sqrt()), "4.0")

fn t(f) { try { return f() } catch e { return "err: {e.kind}" } }
let z = 0
let zf = 0.0
assert_eq(repr(t(|| 1.0 / z)), "Infinity")
assert_eq(repr(t(|| -1.0 / z)), "-Infinity")
assert_eq(repr(t(|| 0.0 / zf)), "NaN")
assert_eq(repr(t(|| 5.0 % z)), "NaN")
assert_eq(repr(t(|| 5.0 // z)), "Infinity")
assert_eq(repr(t(|| -5 // zf)), "-Infinity")
assert_eq(repr(t(|| 1 / z)), "err: division by zero")
assert_eq(repr(t(|| 5 % z)), "err: modulo by zero")
assert_eq(repr(t(|| 5 // z)), "err: division by zero")
assert_eq(repr(7.5 // 2), "3.0")
assert_eq(repr(7.5 % 2), "1.5")
assert_eq(repr(-7.5 % 2), "-1.5")
assert_eq(repr(7 % 2.5), "2.0")
assert_eq(repr(1e20 % 3.0), "1.0")
assert_eq(repr(0.1 % 0.03), "0.010000000000000009")

import math
assert_eq(repr(math.sqrt(2)), "1.4142135623730951")
assert_eq(repr(math.floor(2.7)), "2")
assert_eq(repr(math.pi), "3.141592653589793")
assert_eq(repr(math.e), "2.718281828459045")
assert_eq(repr(math.abs(-3)), "3")

fn kind(x) {
    match x {
        1 => "int one"
        1.0 => "float one"
        "1" => "str one"
        _ => "other"
    }
}
assert_eq(repr(kind(1)), "int one")
assert_eq(repr(kind(1.0)), "float one")
assert_eq(repr(kind("1")), "str one")
assert_eq(repr(kind(true)), "other")

-- a format width past the old 256-byte buffers
let s300 = "ab"
assert_eq("{s300:>300}".len(), 300)
assert_eq("{3.5:300.2f}".len(), 300)
assert_eq("{1e300:.2f}".len(), 304)
