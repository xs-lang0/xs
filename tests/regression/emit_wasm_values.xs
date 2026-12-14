-- --emit wasm: operators on operands that don't go together, what counts as
-- true, chars, casts, fields put on a struct, runaway recursion
fn kind(f) { try { f() } catch e { e.kind } }
let n = 7
let vs = [true, null, "ab", [1, 2], (1, 2), {a: 1}]
assert_eq([kind(fn() { n - v }) for v in vs], ["type mismatch"; 6])
assert_eq([kind(fn() { v < n }) for v in vs if type(v) != "str"], ["type mismatch"; 5])
assert_eq([kind(fn() { -v }) for v in vs], ["type mismatch"; 6])
assert_eq(kind(fn() { n / 0 }), "division by zero")
assert_eq(2 * [1, 2], [1, 2, 1, 2])
assert_eq([1] ++ [2], [1, 2])
assert_eq({a: 1} ++ {b: 2}, {a: 1, b: 2})
assert_eq([2.5 * 2s, 5s / 2, 5s % 1500ms, 5s / 2s], [5s, 2500ms, 500ms, 2.5])

assert_eq([if v { 1 } else { 0 } for v in ["", [], {}, 0, 0.0, 0s, null, "a", [0], 'c', 1..1]],
          [0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1])
assert_eq("" or 5, 5)

assert_eq([type('a'), type("a"), 'a' == "a"], ["char", "str", true])
type Id = int
assert_eq("5" as Id, 5)
assert_eq(5 as str, "5")
assert_eq([str(0.1 + 0.2), str(1.0 / 3), str(1e15), str(0.00015)],
          ["0.30000000000000004", "0.3333333333333333", "1000000000000000.0", "0.00015"])
assert_eq(1.5 ** -3, 0.2962962962962963)

struct P { x, y = 2 }
impl P { fn m(self) { self.x } }
let p = P(1)
p.z = 5
assert_eq(str(p), "P \{ x: 1, y: 2, z: 5 \}")
assert_eq(p.z + p.m(), 6)
let m = p.m
assert_eq(m(p), 1)

fn deep(k) { 1 + deep(k + 1) }
assert_eq(try { deep(0) } catch e { e.kind }, "StackOverflow")
println("emit_wasm_values: ok")
