-- bug089: clone() on a struct or class instance was null in the
-- interpreter and an error under --emit js and c; under --emit wasm
-- clone() trapped on everything.

struct P { x, y }
impl P { fn sum(self) { self.x + self.y } }
let p = P { x: 1, y: 2 }
let q = p.clone()
q.x = 9
assert_eq(p.x, 1)
assert_eq(q.x, 9)
assert_eq(q.sum(), 11)

class C {
    n = 1
    fn get(self) { self.n }
}
let c = C()
let d = c.clone()
d.n = 5
assert_eq(c.get(), 1)
assert_eq(d.get(), 5)
assert_eq(c.copy().get(), 1)

let m = #{"a": 1}
let k = m.clone()
k["a"] = 2
k["b"] = 3
assert_eq(m, #{"a": 1})
assert_eq(k["a"], 2)

let xs = [1, [2]]
let ys = xs.clone()
ys.push(3)
assert_eq(xs.len(), 2)
assert_eq(ys, [1, [2], 3])

println("bug089: ok")
