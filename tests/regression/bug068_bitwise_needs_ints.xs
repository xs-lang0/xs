-- bug068: bitwise operators took anything. The interpreter quietly
-- returned null for `0xFF & (4 < 2)`, the VM read a bool as 0/1 and a
-- float through its raw bits (`1 | 2.5` was a 19-digit number), and
-- unary minus on a string or bool gave null or garbage. These all
-- raise a catchable type mismatch now, like `1 + true` already did.

fn fails(f) {
    try {
        f()
    } catch e {
        return true
    }
    return false
}

assert(fails(fn() { 0xFF & (4 < 2) }), "int & bool")
assert(fails(fn() { true & false }), "bool & bool")
assert(fails(fn() { 1 | 2.5 }), "int | float")
assert(fails(fn() { "a" & 1 }), "str & int")
assert(fails(fn() { 5 ^ null }), "int ^ null")
assert(fails(fn() { 1 << true }), "int << bool")
assert(fails(fn() { 8 >> "x" }), "int >> str")
assert(fails(fn() { ~true }), "~bool")
assert(fails(fn() { -"a" }), "-str")
assert(fails(fn() { -true }), "-bool")

-- ints keep working
assert_eq(0xF0 | 0x0F, 255)
assert_eq(0xFF & 0x0F, 15)
assert_eq(0x0F ^ 0xFF, 240)
assert_eq(~5, -6)
assert_eq(1 << 3, 8)
assert_eq(-8 >> 1, -4)
assert_eq(-5, 0 - 5)
assert_eq(-2.5, 0.0 - 2.5)

println("bug068: ok")
