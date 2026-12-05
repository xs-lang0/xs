-- bug073: a closure and the function that made it share their variables,
-- on every backend. --emit wasm copied captures into the closure when it
-- was made, so a write on either side never reached the other, counted a
-- lambda's own locals as captures (calling a closure held in one trapped),
-- and never collected lambdas inside methods. --emit c read a lambda's own
-- boxed locals unboxed, didn't box lambda params a nested lambda captured,
-- took a variable named `fs` for the fs module, had no `.each`, and sent
-- every unknown method to the program's only impl.

fn counter(start) {
    var n = start
    let inc = fn() { n += 1; n }
    let get = fn() { n }
    [inc, get]
}
let c = counter(10)
c[0]()
c[0]()
assert_eq(c[1](), 12)

fn outer_write() {
    var count = 0
    let inc = fn() { count += 1 }
    inc()
    inc()
    assert_eq(count, 2)
    count = 10
    inc()
    count
}
assert_eq(outer_write(), 11)

fn sees_later() {
    var x = 1
    let show = fn() { "x={x}" }
    x = 8
    show()
}
assert_eq(sees_later(), "x=8")

fn per_iteration() {
    var fs = []
    var i = 0
    while i < 3 {
        var j = i * 10
        fs.push(fn() { j += 1; j })
        i += 1
    }
    [fs.map(fn(f) { f() }), fs.map(fn(f) { f() })]
}
assert_eq(per_iteration(), [[1, 11, 21], [2, 12, 22]])

fn shadowing() {
    var v = 1
    let f = fn(v) { v + 100 }
    let g = fn() { let v = 7; v }
    let h = fn() { v }
    v = 2
    [f(5), g(), h()]
}
assert_eq(shadowing(), [105, 7, 2])

fn nested() {
    var total = 0
    let outer = fn(k) {
        let inner = fn() { total += k }
        inner()
        inner()
    }
    outer(3)
    outer(4)
    total
}
assert_eq(nested(), 14)

struct Acc { total }
impl Acc {
    fn run(self, xs) {
        var sum = 0
        xs.each(fn(x) { sum += x })
        sum + self.total
    }
}
assert_eq(Acc { total: 1 }.run([1, 2, 3]), 7)

fn popped() {
    let fs = [fn() { 1 }, fn() { 2 }]
    fs.pop()() * 10 + fs.pop()()
}
assert_eq(popped(), 21)

println("bug073: ok")
