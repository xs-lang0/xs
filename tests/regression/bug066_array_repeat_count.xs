-- bug066: `[value; count]` only took a plain number for the count. Any
-- other expression (a variable, len(row), n + 1) quietly made an empty
-- array on every backend, and the js / c / wasm output dropped the
-- repeat even for literal counts (as did `xs fmt`). The count is now an
-- expression like any other; value and count are evaluated once.

let n = 3
assert_eq([false; n], [false, false, false])
assert_eq([0; 4], [0, 0, 0, 0])

let rows = [[1, 2, 3], [4, 5]]
assert_eq(["x"; len(rows[0]) + 1], ["x", "x", "x", "x"])
var lens = []
for r in rows { lens.push(len(["-"; len(r)])) }
assert_eq(lens, [3, 2])

-- inside a closure, both parts come from the enclosing scope
let k = 2
let twice = fn(v) { [v; k] }
assert_eq(twice("ab"), ["ab", "ab"])

assert_eq(len([1; 0]), 0)

-- the value is evaluated once, not once per element
var calls = 0
fn tick() {
    calls = calls + 1
    return calls
}
assert_eq([tick(); 3], [1, 1, 1])
assert_eq(calls, 1)

assert_eq([[0; 2]; 2], [[0, 0], [0, 0]])

var caught = false
try {
    let _ = [1; -1]
} catch e {
    caught = true
}
assert(caught, "a negative count should throw")

println("bug066: ok")
