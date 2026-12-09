-- bug102: the transpilers ignored operator methods (`fn +(self, o)`),
-- struct field defaults, `..base` spread in struct literals and
-- `Type::f()` calls on functions declared without self. JS and C also
-- treated `!=` on a class with `==` as plain inequality.

struct V { x, y = 10 }
impl V {
    fn +(self, o) { return V { x: self.x + o.x, y: self.y + o.y } }
    fn -(self, o) { return V { x: self.x - o.x, y: self.y - o.y } }
    fn *(self, k) { return V { x: self.x * k, y: self.y * k } }
    fn ==(self, o) { return self.x == o.x }
    fn <(self, o) { return self.x < o.x }
    fn origin() { return V { x: 0, y: 0 } }
    fn sum(self) { return self.x + self.y }
}

let a = V { x: 1 }
let b = V { x: 2, y: 3 }
assert_eq(repr(a), "V \{ x: 1, y: 10 }")
assert_eq(repr(a + b), "V \{ x: 3, y: 13 }")
assert_eq(repr(b - a), "V \{ x: 1, y: -7 }")
assert_eq(repr(a * 3), "V \{ x: 3, y: 30 }")
assert_eq(repr(a == V { x: 1, y: 99 }), "true")
assert_eq(repr(a != V { x: 1, y: 99 }), "false")
assert_eq(repr(a != b), "true")
assert_eq(repr(a < b), "true")
assert_eq(repr(b < a), "false")
assert_eq(repr(V::origin()), "V \{ x: 0, y: 0 }")
assert_eq(repr(V.origin().sum()), "0")
assert_eq(repr((a + b + b).sum()), "21")

var acc = V { x: 0, y: 0 }
for i in 1..4 { acc += V { x: i, y: i * 2 } }
assert_eq(repr(acc), "V \{ x: 6, y: 12 }")

let base = V { x: 5, y: 6 }
assert_eq(repr(V { ..base, x: 7 }), "V \{ x: 7, y: 6 }")
assert_eq(repr(V { ..base }), "V \{ x: 5, y: 6 }")

class Money {
    amount = 0
    fn init(self, amount) { self.amount = amount }
    fn +(self, o) { return Money(self.amount + o.amount) }
    fn ==(self, o) { return self.amount == o.amount }
}
assert_eq(repr((Money(3) + Money(4)).amount), "7")
assert_eq(repr(Money(2) == Money(2)), "true")
assert_eq(repr(Money(2) != Money(2)), "false")
assert_eq(repr(Money(2) != Money(5)), "true")

-- the plain operators still work on everything else
assert_eq(repr(1 + 2), "3")
assert_eq(repr("a" + "b"), "ab")
assert_eq(repr([1] + [2]), "[1, 2]")
assert_eq(repr(7 - 2.5), "4.5")
assert_eq(repr("ab" < "b"), "true")
