-- bug093: method parameters with defaults were null in the interpreter,
-- and on the VM a method called with a default left out lost its self
-- (the receiver went by argument count), so super.m() inside it failed.

struct S { x }
impl S {
    fn f(self, k = 5) { return k }
    fn g(self, a, k = a + 1) { return [self.x, a, k] }
    fn h(k = 9) { return k }
}
let s = S { x: 1 }
assert_eq(s.f(), 5)
assert_eq(s.f(2), 2)
assert_eq(s.g(2), [1, 2, 3])
assert_eq(s.g(2, 7), [1, 2, 7])
assert_eq(S.g(s, 2), [1, 2, 3])
assert_eq(S.h(), 9)

class A {
    n = 1
    fn add(self, k) { self.n += k; return self }
}
class B : A {
    tags = []
    fn add(self, k = 5) { super.add(k * 2); self.tags.push(k); return self }
}
let b = B()
assert_eq(b.add().add(1).n, 13)
assert_eq(b.tags, [5, 1])

class C { fn f(self, k = 5) { return k } }
assert_eq(C().f(), 5)
println("ok")
