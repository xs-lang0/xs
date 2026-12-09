-- bug094: a left-out argument and an explicit null were the same thing
-- on the VM (both took the default), while named arguments that skipped
-- a parameter left it null in the interpreter. A parameter takes its
-- default only when it isn't passed. A rest parameter after defaulted
-- ones also failed on the VM when the defaults were left out.

fn f(a = 5) { return a }
assert_eq(f(), 5)
assert_eq(f(null), null)

fn g(a, b = 2, c = 3) { return [a, b, c] }
assert_eq(g(1, c: 9), [1, 2, 9])
assert_eq(g(1, b: null), [1, null, 3])
assert_eq(g(1, null, 4), [1, null, 4])

fn h(a, b = a + 1, c = b * 2) { return [a, b, c] }
assert_eq(h(1), [1, 2, 4])
assert_eq(h(1, c: 9), [1, 2, 9])

fn rest(a, b = 10, ...more) { return [a, b, more] }
assert_eq(rest(1), [1, 10, []])
assert_eq(rest(1, 2, 3, 4), [1, 2, [3, 4]])
println("ok")
