-- bug071: ints are 64-bit everywhere. `--emit wasm` kept 32-bit ints
-- that turned into decimal-string bigints on overflow, and those only
-- knew + and *, so `10000000000 - 1` printed 9 and `b / 3` gave 0;
-- shifts ran in 32 bits (`1 << 40` was 256) and float() did nothing.

let b = 10000000000
assert_eq(b + 1, 10000000001)
assert_eq(b - 1, 9999999999)
assert_eq(b * 3, 30000000000)
assert_eq(b / 3, 3333333333)
assert_eq(b % 7, 4)
assert_eq(b // 3, 3333333333)
assert_eq(-b // 3, -3333333334)
assert(b < 20000000000, "ordering past 32 bits")
assert(b > 5, "ordering past 32 bits")
assert_eq(-b, 0 - 10000000000)
assert(b != 1410065408, "equality looks at all 64 bits")

assert_eq(1 << 40, 1099511627776)
assert_eq((1 << 40) | 5, 1099511627781)
assert_eq((1 << 40) >> 38, 4)
assert_eq(-(1 << 40) >> 3, -137438953472)
assert_eq(-1 >> 70, -1)
assert_eq(1 << 62, 4611686018427387904)

assert_eq(2147483647 + 1, 2147483648)
assert_eq(3000000000 * 3000000000, 9000000000000000000)
assert_eq(float(b), 10000000000.0)
assert_eq(b / 0.5, 20000000000.0)

var total = 0
for i in 0..100000 { total += i * i }
assert_eq(total, 333328333350000)

assert_eq(-7 // 2, -4)
assert_eq(7 % -3, 1)

println("bug071: ok")
