-- skip-emit: js, wasm
-- calls on --emit c: what a call passes is lined up with the parameters
-- wherever the function comes from, and defaults are worked out per call

fn three(a, b = a + 1, c = b * 2) { [a, b, c] }
assert_eq(three(1), [1, 2, 4])
assert_eq(three(1, c: 0), [1, 2, 0])
assert_eq(three(b: 5, a: 2), [2, 5, 10])
assert_eq(three(...[7, 8]), [7, 8, 16])

class Box {
    let items = []
    fn init(self, a, b = 2, c = 3) { self.sum = a + b + c }
    fn m(self, q, r = self.sum, ...rest) { [q, r, rest] }
    static fn make(v, w = 5) { Box(v, c: w) }
}
assert_eq(Box(1, c: 9).sum, 12)
assert_eq(Box.make(1).sum, 8)
assert_eq(Box(1).m(r: 4, q: 3), [3, 4, []])
assert_eq(Box(1).m(1, 2, 3, 4), [1, 2, [3, 4]])
let first = Box(1)
first.items.push("x")
assert_eq(Box(1).items, [])

-- the receiver's kind only known while running
fn ask(o) { o.m(8, r: 1) }
assert_eq(ask(Box(1)), [8, 1, []])
assert_eq(ask(#{"m": fn(q, r) { q - r }}), 7)

class A { fn hi(self, n = "a") { "A" ++ n } }
class B : A { fn hi(self, n = "b") { super.hi(n) ++ "B" } }
class C : B { fn hi(self, n = "c") { super.hi(n: n ++ "!") } }
assert_eq(C().hi(), "Ac!B")
assert_eq(C().hi("z"), "Az!B")
assert(C() is A and not (B() is C))

-- tail calls don't pile up
fn even(n) { if n == 0 { return true }
    return odd(n - 1) }
fn odd(n) { if n == 0 { return false }
    return even(n - 1) }
assert_eq(even(50001), false)

fn over(n) { over(n + 1) + 1 }
let kind = try { over(0) } catch e { e.kind }
assert_eq(kind, "StackOverflow")

println("emit_c_calls: ok")
