-- bug074: `lib.Lib { field: value }` builds a struct from a `use`d file
-- (or a module) on every backend. It used to parse as `lib.Lib` followed
-- by a separate block, then as a parse error; `M::P { ... }` built a
-- different thing on each backend. The rest came up on the
-- way, mostly in the transpilers: a method declared without `self` made
-- --emit wasm write an invalid module, a variable that shadows the `use`
-- name (`let lib = lib.Lib { ... }`) was still taken for the namespace,
-- and `let a = a + 1` next to an earlier `let a` was a redeclaration
-- error in the JS and C output.
use "./bug074_lib/lib.xs"

let l = lib.Lib { options: #{ "x": "app l" } }
assert_eq(typeof(l), "Lib")
assert_eq(l.foo(), "foo")
assert_eq(l.start(), "utilized")

let l2 = lib.new_lib(#{ "x": "app l2" })
assert_eq(l2.foo(), "foo")
assert_eq(l2.options["x"], "app l2")

module M {
    struct P { x }
}
let p = M.P { x: 3 }
assert_eq(p.x, 3)
let q = M::P { x: 4 }
assert_eq(q.x, 4)
assert_eq(typeof(q), typeof(p))

let a = 1
let a = a + 1
assert_eq(a, 2)

fn twice() {
    let b = 2
    let b = b * 5
    b
}
assert_eq(twice(), 10)

let lib = lib.Lib { options: #{} }
assert_eq(lib.foo(), "foo")
assert_eq(lib.start(), "utilized")

println("bug074: ok")
