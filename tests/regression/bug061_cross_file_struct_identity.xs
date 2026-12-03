-- skip-emit: c, wasm (TODO: the c and wasm transpilers don't lower a
-- module reference made from inside an imported struct's method yet;
-- `fmt.label()` in Vec.kind comes out mangled. interp/vm/jit are fixed.)
-- A struct returned from an imported file used to come back as a bare
-- map under the bytecode VM: its methods were gone, and any module the
-- method reached resolved to null. The interpreter got it right because
-- a closure carries its defining scope; the VM now does too.
use "./bug061_lib/lib.xs"

-- Built by a factory inside the library, handed back across the boundary.
let v = lib.make(3, 4)
assert_eq(typeof(v), "Vec")
assert_eq(v.sum(), 7)

-- The method reaches a module declared in the library file; it must
-- resolve against that file, not this one.
assert_eq(v.kind(), "vec")

-- A second instance is independent.
let w = lib.make(100, 1)
assert_eq(w.sum(), 101)
assert_eq(v.sum(), 7)

println("bug061 ok")
