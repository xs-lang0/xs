-- bug087: `super` was the base of the instance's class instead of the base
-- of the class the method is written in, so with three levels of classes
-- super.m() called itself until the stack ran out. --emit c didn't
-- compile super at all, and --emit wasm had no inheritance.

class Base {
    count = 0
    tags = []
    fn init(self, n) { self.count = n }
    fn bump(self) { self.count = self.count + 1 }
    fn name(self) { "base" }
    fn add(self, a, b) { a + b }
    fn twice(self) { self.helper() * 2 }
    fn helper(self) { 1 }
}
class Mid : Base {
    fn bump(self) {
        super.bump()
        self.count = self.count + 10
    }
    fn name(self) { "mid/" + super.name() }
}
class Leaf : Mid {
    extra = 7
    fn init(self, n) { super.init(n * 2) }
    fn bump(self) {
        super.bump()
        self.count = self.count + 100
    }
    fn name(self) { "leaf/" + super.name() }
    fn add(self, a, b) { super.add(a, b) * 2 }
    fn helper(self) { 50 }
    fn later(self) {
        let f = fn() { super.name() }
        return f()
    }
}

let m = Mid(1)
m.bump()
assert_eq(m.count, 12)
assert_eq(m.name(), "mid/base")

let l = Leaf(3)
l.bump()
assert_eq(l.count, 117)
assert_eq(l.name(), "leaf/mid/base")
assert_eq(l.add(1, 2), 6)
assert_eq(l.extra, 7)
assert_eq(l.later(), "mid/base")

-- a base's method calls the instance's version of another
assert_eq(m.twice(), 2)
assert_eq(l.twice(), 100)

-- through a variable whose class isn't known
var names = []
for o in [m, l, Base(0)] { names.push(o.name()) }
assert_eq(names, ["mid/base", "leaf/mid/base", "base"])

-- a method named like a built-in one, and same names with other arguments
class Pile {
    data = []
    fn push(self, x) { self.data.push(x) }
    fn len(self) { self.data.len() }
    fn add(self, x) { x }
}
let p = Pile()
p.push(4)
p.push(5)
var xs = [1]
xs.push(2)
assert_eq(p.len(), 2)
assert_eq(xs, [1, 2])
assert_eq("abc".len(), 3)
assert_eq(p.add(9), 9)

println("bug087: ok")
