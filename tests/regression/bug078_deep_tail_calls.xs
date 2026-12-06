-- skip-emit: c, js, wasm (the transpilers don't eliminate tail calls)
-- bug078: `return f(...)` reuses the frame on the VM and the JIT, as it
-- does in the interpreter, so tail recursion doesn't run out of frames.
-- The VM had a TAIL_CALL instruction that nothing ever emitted, and the
-- JIT handed it back to the VM.

fn count_down(n, acc) {
    if n == 0 { return acc }
    return count_down(n - 1, acc + 1)
}
assert_eq(count_down(200000, 0), 200000)

fn even(n) {
    if n == 0 { return true }
    return odd(n - 1)
}
fn odd(n) {
    if n == 0 { return false }
    return even(n - 1)
}
assert(even(100000), "mutual tail recursion")

fn with_default(n, step = 1) {
    if n <= 0 { return "done" }
    return with_default(n - step)
}
assert_eq(with_default(50000), "done")

println("bug078: ok")
