-- A struct whose factory lives in the same file, plus a file-scoped
-- module a method reaches into. Both have to survive being imported.
module fmt {
    fn label() { return "vec" }
}

struct Vec { x: int, y: int }
impl Vec {
    fn sum(self) { return self.x + self.y }
    fn kind(self) { return fmt.label() }
}

fn make(a, b) { return Vec { x: a, y: b } }

export { Vec, make }
