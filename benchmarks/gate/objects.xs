struct Vec { x, y }
impl Vec {
    fn add(self, o) { Vec { x: self.x + o.x, y: self.y + o.y } }
    fn dot(self, o) { self.x * o.x + self.y * o.y }
}
class Counter {
    count = 0
    fn bump(self) { self.count = self.count + 1 }
}
fn walk(n) {
    var p = Vec { x: 0, y: 0 }
    let d = Vec { x: 1, y: 2 }
    var acc = 0
    for i in 0..n {
        p = p.add(d)
        acc = acc + p.dot(d) % 7
    }
    return acc
}
println(walk(10000))
let c = Counter()
for i in 0..10000 { c.bump() }
println(c.count)
