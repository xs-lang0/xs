-- skip-emit: c, wasm
-- (--emit c and wasm resume a continuation once; see STATUS.md)
-- bug096: resuming a continuation more than once on the VM restored
-- the same copies of the suspended frames each time without giving
-- them references of their own, so a function the effect was performed
-- in was released once per extra resume; restoring the stack also
-- released slots that were already popped.

effect Choose { fn pick() }

fn run() {
    let x = perform Choose.pick()
    return x
}

var leaves = []
for round in 0..50 {
    handle {
        leaves.push(run())
    } {
        Choose.pick() => {
            resume(1)
            resume(2)
        }
    }
}
assert_eq(leaves.len(), 100)
assert_eq(leaves[0..4], [1, 2, 1, 2])
println("ok")
