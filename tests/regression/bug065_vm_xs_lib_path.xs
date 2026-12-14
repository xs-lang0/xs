-- skip-emit: c, js, wasm (the transpilers don't resolve bare package names)
-- bug065: `use "pkg"` under the VM only searched ./.xs_lib and ./xs_lib,
-- while the interpreter also looks in ~/.xs/lib and $XS_LIB_PATH and
-- accepts src/lib.xs / src/main.xs entry files. A package reachable only
-- through XS_LIB_PATH loaded under --interp and came back null under the
-- VM and JIT. Both now search the same places in the same order.
import os

os.setenv("XS_LIB_PATH", "tests/regression/bug065_lib")
use "shoutpkg"

assert_eq(shoutpkg.shout("hi"), "HI!")
println("bug065: ok")
