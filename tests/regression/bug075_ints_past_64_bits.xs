-- bug075: ints past 64 bits behave the same on every backend. The C and
-- wasm targets only knew +, * and == on bigints (`a - b` came out as a
-- garbage string, `/` and `%` as 0), wasm turned 9223372036854775807 + 1
-- into a bigint it couldn't print, and MIN / -1, -MIN and abs(MIN)
-- overflowed back to MIN in the VM, C and wasm.

let big = 10 ** 30
let min = -9223372036854775807 - 1
let max = 9223372036854775807

assert_eq(str(big), "1000000000000000000000000000000")
assert_eq(str(big + 1), "1000000000000000000000000000001")
assert_eq(str(big - 1), "999999999999999999999999999999")
assert_eq(str(0 - big), "-1000000000000000000000000000000")
assert_eq(str(big * big), "1000000000000000000000000000000000000000000000000000000000000")
assert_eq(str(big / 7), "142857142857142857142857142857")
assert_eq(str(-big / 7), "-142857142857142857142857142857")
assert_eq(str(-big // 7), "-142857142857142857142857142858")
assert_eq(big % 7, 1)
assert_eq(-big % 7, -1)
assert_eq(big / big, 1)
assert_eq(big - big, 0)
assert_eq(type(big - big), "int")
assert_eq(type(big), "int")
assert(big > max, "bigint ordering")
assert(-big < min, "bigint ordering")
assert(big == 10 ** 30, "bigint equality")
assert(big != big + 1, "bigint inequality")

assert_eq(str(max + 1), "9223372036854775808")
assert_eq(str(min - 1), "-9223372036854775809")
assert_eq(str(-min), "9223372036854775808")
assert_eq(str(min / -1), "9223372036854775808")
assert_eq(str(min // -1), "9223372036854775808")
assert_eq(min % -1, 0)
assert_eq(str(abs(min)), "9223372036854775808")
assert_eq(str(min.abs()), "9223372036854775808")
assert_eq((max + 1) - 1, max)
assert_eq(type((max + 1) - 1), "int")
assert_eq(str(min), "-9223372036854775808")
assert_eq(str(max * 2), "18446744073709551614")
assert_eq(str(3 ** 50), "717897987691852588770249")

var f = 1
for i in 1..26 { f = f * i }
assert_eq(str(f), "15511210043330985984000000")
assert_eq(f / 15511210043330985984000000, 1)

assert(float(big) == 1e30, "float of a bigint")
assert_eq(str(abs(0 - big)), "1000000000000000000000000000000")

println("bug075: ok")
