-- a method named like a builtin stays the type's own; sorted takes a
-- comparator; { } on its own in a string is text

struct Bag { items }
impl Bag {
    fn sum(self) { 99 }
    fn len(self) { 7 }
    fn contains(self, x) { true }
}
fn area(w) { w * w }
struct Sq { w }
impl Sq {
    fn area(self) { self.w }
}

let b = Bag { items: [1] }
assert_eq([sum([1, 2]), len([1, 2, 3]), contains([1, 2], 5)], [3, 3, false])
assert_eq([b.sum(), b.len(), b.contains(0)], [99, 7, true])
assert_eq([area(3), Sq { w: 3 }.area()], [9, 3])

assert_eq([sorted([3, 1, 2], (a, b) => b - a), sorted([3, 1, 2]), sorted(["b", "a"], (x, y) => x < y)], [[3, 2, 1], [1, 2, 3], ["a", "b"]])
assert_eq(["{}", "{ }", "a\{b"].join("|"), "{}|{ }|a" ++ "\{b")

-- operator methods named ++ and / (the first got no name, the second
-- read as the start of a regex)
struct V { x }
impl V {
    fn /(self, o) { V { x: self.x / o.x } }
    fn ++(self, o) { V { x: self.x * 10 + o.x } }
}
fn join(p, q) { p ++ q }
for i in 0..300 { join(V { x: 6 }, V { x: 4 }) }
assert_eq([V { x: 6 } / V { x: 2 }, join(V { x: 6 }, V { x: 4 }), 10 / 2], [V { x: 3 }, V { x: 64 }, 5])

println("bug128: ok")
