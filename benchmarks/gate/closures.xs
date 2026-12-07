fn make_adder(k) {
    return fn(x) { x + k }
}
fn run(n) {
    let add3 = make_adder(3)
    var s = 0
    for i in 0..n { s = s + add3(i) }
    return s
}
println(run(50000))
var xs = []
for i in 0..5000 { xs.push(i) }
let r = xs.map(fn(x) { x * 2 }).filter(fn(x) { x % 3 == 0 }).reduce(fn(a, b) { a + b }, 0)
println(r)
var counter = 0
let bump = fn() { counter = counter + 1 }
for i in 0..20000 { bump() }
println(counter)
