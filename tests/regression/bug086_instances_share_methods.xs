-- bug086: on the VM and JIT every struct / class instance carried its own
-- copy of the type's methods, as if they were fields. Instances now look
-- methods up on the type. And --emit wasm compared structs by identity.
-- (tests/test_instance_methods.xs has the parts
-- that need super and types declared inside a function.)

struct V { x, y }
impl V {
    fn sum(self) { self.x + self.y }
    fn scaled(self, k) { V { x: self.x * k, y: self.y * k } }
}
let v = V { x: 1, y: 2 }
assert_eq(v.sum(), 3)
assert_eq(v.scaled(3).sum(), 9)
assert_eq(str(v).len(), 16)   -- just the two fields
assert(v == V { x: 1, y: 2 }, "equal fields, equal instances")
assert(V { x: 1, y: [1] } == V { x: 1, y: [1] }, "by value all the way down")
assert(V { x: 1, y: 2 } != V { x: 1, y: 3 }, "one field differs")

-- methods added later reach instances that already exist
impl V { fn late(self) { self.x * 100 } }
assert_eq(v.late(), 100)
assert_eq(v.sum(), 3)

-- field writes through one site, on instances and on plain maps
fn set_x(o, n) { o.x = n }
let m = #{"a": 0, "x": 0}
set_x(v, 7)
set_x(m, 8)
set_x(v, 9)
assert_eq(v.x, 9)
assert_eq(m["x"], 8)
let fresh = #{}
set_x(fresh, 1)
assert_eq(fresh["x"], 1)

println("bug086: ok")
