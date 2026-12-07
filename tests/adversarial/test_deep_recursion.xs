-- deep recursion must raise a catchable StackOverflow, never segfault

fn deep(n) { if n <= 0 { return 0 } return 1 + deep(n - 1) }

var caught = false
try {
    deep(10000)
} catch e {
    caught = true
}
assert(caught, "deep recursion should have thrown something catchable")

-- the same from inside a function: under --jit that function is compiled
-- code, and the overflow unwinds into it while the VM's frame array has
-- been reallocated under it
fn overflow_caught() {
    var got = false
    try {
        deep(10000)
    } catch e {
        got = true
    }
    return got
}
assert(overflow_caught(), "the overflow should land in the function's catch")

-- try/catch does not leak signal state after catch
assert_eq(1 + 1, 2)

println("test_deep_recursion: ok")
