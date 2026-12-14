-- contextual keywords: type, from, as, etc. usable as identifiers

fn check(type) { return type == "int" }
assert_eq(check("int"), true)
assert_eq(check("str"), false)

let type = "admin"
assert_eq(type, "admin")

struct User { type, name }
let u = User { type: "admin", name: "a" }
assert_eq(u.type, "admin")

let from = "sender"
let as = "alias"
assert_eq(from, "sender")
assert_eq(as, "alias")

let m = #{"type": "x", "value": 42}
assert_eq(m["type"], "x")

-- methods can take any keyword for a name, since `obj.` comes first;
-- a plain function only the ones that still read as names
struct Pool { n }
impl Pool {
    fn spawn(self) { return self.n }
    fn match(self, x) { return x == self.n }
}
let pool = Pool { n: 3 }
assert_eq(pool.spawn(), 3)
assert_eq(pool.match(3), true)
fn export() { return "export" }
assert_eq(export(), "export")

println("test_contextual_kw: all passed")
