-- bug064: under the interpreter, a `use` inside a used file resolved
-- against the main script's directory instead of its own, so
-- bug064_lib/outer.xs couldn't find its neighbour inner.xs. The VM and
-- JIT got it right because each module runs in its own interpreter.
use "./bug064_lib/outer.xs"

assert_eq(outer.greet("x"), "inner says x")
assert_eq(outer.depth(), 2)
println("bug064: ok")
