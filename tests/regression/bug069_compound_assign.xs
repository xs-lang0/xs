-- bug069: `x op= v` didn't mean `x = x op v` everywhere. The
-- interpreter had its own small arithmetic table for compound ops, so
-- `**=`, `<<=` and `>>=` assigned the right-hand side unchanged and
-- `a += [2]` replaced the array. `--emit c` passed `x += 2` straight to
-- C, which doesn't compile on a struct, `--emit js` used JS's `+=`
-- (`[1] + [2]` is the string "12") and its 32-bit shifts, and
-- `--emit wasm` produced an invalid module for the bitwise forms.

var y = 5
y += 2
y -= 1
y *= 3
y /= 2
y %= 5
y **= 3
assert_eq(y, 64)

var b = 0xFF
b &= 0x0F
b <<= 4
b |= 1
b ^= 3
b >>= 1
assert_eq(b, 121)

var f = 1.5
f *= 2
f += 0.25
assert_eq(f, 3.25)

var a = [1]
a += [2, 3]
assert_eq(a, [1, 2, 3])

var s = "ab"
s += "cd"
assert_eq(s, "abcd")

var d = 2s
d += 500ms
assert_eq(d, 2500ms)

-- through an index and a field
var m = #{"n": 1}
m["n"] += 10
assert_eq(m["n"], 11)

var xs = [1, 2, 3]
xs[1] *= 10
assert_eq(xs, [1, 20, 3])

struct Counter { hits: int }
var c = Counter { hits: 1 }
c.hits += 4
assert_eq(c.hits, 5)

println("bug069: ok")
