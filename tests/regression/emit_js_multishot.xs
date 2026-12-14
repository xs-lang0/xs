-- skip-emit: c
-- an arm that resumes more than once: each run has its own variables
effect C { fn pick(a, b) }
fn all(f) { handle { [f()] } { C.pick(a, b) => resume(a) ++ resume(b) } }

assert_eq(all(fn() { let a = perform C.pick(1, 2)
    let b = perform C.pick(3, 4)
    [a, b] }), [[1, 3], [1, 4], [2, 3], [2, 4]])

assert_eq(all(fn() { var t = 0
    for i in 0..3 { t += perform C.pick(0, 1) }
    t }), [0, 1, 1, 2, 1, 2, 2, 3])
assert_eq(all(fn() { try { let x = perform C.pick(1, 2)
    if x == 2 { throw "two" }
    x } catch e { e } }), [1, "two"])
fn deep(d) { if d == 0 { perform C.pick("x", "y") } else { deep(d - 1) ++ str(d) } }
assert_eq(all(fn() { deep(2) }), ["x12", "y12"])
println("ok")
