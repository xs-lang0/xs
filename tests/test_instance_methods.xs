-- Instances find their methods on the type: inheritance, super, per
-- instance defaults, types that aren't globals, and one call site seeing
-- several types.

class Base {
    count = 0
    items = []
    fn init(self, n) { self.count = n }
    fn bump(self) { self.count = self.count + 1 }
    fn add(self, x) { self.items.push(x) }
    fn name(self) { "base" }
}
class Derived : Base {
    extra = 1
    fn bump(self) {
        super.bump()
        self.count = self.count + 10
    }
    fn name(self) { "derived" }
}
let b = Base(5)
let d = Derived(1)
b.bump()
d.bump()
d.bump()
assert_eq(b.count, 6)
assert_eq(d.count, 23)
assert_eq([b.name(), d.name()], ["base", "derived"])
b.add(1)
d.add(2)
d.add(3)
assert_eq(b.items, [1])
assert_eq(d.items, [2, 3])

-- a type that isn't a global
fn local_type(n) {
    struct P { v }
    impl P { fn twice(self) { self.v * 2 } }
    let p = P { v: n }
    return p
}
assert_eq(local_type(21).twice(), 42)

-- the same call site, different types
fn greet(o) { o.name() }
var names = []
for o in [b, d, b, d] { names.push(greet(o)) }
assert_eq(names, ["base", "derived", "base", "derived"])

println("test_instance_methods: ok")
