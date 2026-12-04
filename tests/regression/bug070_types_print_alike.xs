-- bug070: printing types and instances differed on every backend. The
-- vm dumped a struct type's internal maps and printed `<class P>` style
-- names nowhere; js printed a class's source and leaked __type__ into
-- instances; c didn't compile a type used as a value or `Color.Red`
-- and printed instances as plain maps; wasm printed structs as a
-- number, crashed on `Color.Red` and dropped class field defaults.
-- The vm also built `P { ... }` after `let P = Point` as a bare map of
-- type "P", and copied fields in hash order instead of declaration
-- order.

struct Point { x: int, y: int }
impl Point {
    fn sum(self) { return self.x + self.y }
}

class Pet {
    name = "rex"
    age = 3
    fn speak(self) { return "woof" }
}

enum Color { Red, Green }
enum Shape { Circle(r), Dot }

let p = Point { x: 3, y: 4 }
assert_eq("{p}", "Point \{ x: 3, y: 4 }")
assert_eq(type(p), "Point")
assert(p is Point, "p is Point")
assert_eq("{[p]}", "[Point \{ x: 3, y: 4 }]")

let pet = Pet()
assert_eq("{pet}", "Pet \{ name: rex, age: 3 }")
assert_eq(type(pet), "Pet")
assert_eq(pet.speak(), "woof")

assert_eq("{Color.Red}", "Color::Red")
assert_eq(type(Color.Red), "Color")
assert(Color.Green == Color::Green, "dot and :: name the same variant")
let c = Shape.Circle(2)
assert_eq("{c}", "Shape::Circle(2)")
let r = match c {
    Shape::Circle(rad) => rad
    _ => 0
}
assert_eq(r, 2)

-- types as values
assert_eq("{Point}", "<struct Point>")
assert_eq("{Pet}", "<class Pet>")
assert_eq("{Color}", "<enum Color>")

-- another name for a type builds the same type
let P = Point
let q = P { x: 1, y: 2 }
assert_eq("{q}", "Point \{ x: 1, y: 2 }")
assert_eq(q.sum(), 3)
assert(q is Point, "q is Point")

-- fields print in declaration order
struct Order { b: int, a: int, c: int }
let o = Order { a: 1, b: 2, c: 3 }
assert_eq("{o}", "Order \{ b: 2, a: 1, c: 3 }")

println("bug070: ok")
