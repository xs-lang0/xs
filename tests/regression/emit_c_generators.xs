-- skip-backend: xs.wasm (its --interp works out an endless generator in full)
-- generators on --emit c run as far as they're asked to, not to the end

fn* nat() {
    var i = 0
    while true { yield i
        i += 1 }
}
let g = nat()
assert_eq([g.next().value, g.next().value, g.next().value], [0, 1, 2])
var some = []
for x in nat() { if x > 3 { break }
    some.push(x) }
assert_eq(some, [0, 1, 2, 3])

fn* fibs() {
    var a = 0
    var b = 1
    while true { yield a
        (a, b) = (b, a + b) }
}
var last = 0
for f in fibs() { if f > 1000 { break }
    last = f }
assert_eq(last, 987)

fn* walk(t) {
    if t == null { return }
    for x in walk(t.l) { yield x }
    yield t.v
    for x in walk(t.r) { yield x }
}
let t = #{"v": 5, "l": #{"v": 2, "l": null, "r": null}, "r": #{"v": 9, "l": null, "r": null}}
assert_eq(walk(t).to_array(), [2, 5, 9])
assert_eq([x * 2 for x in walk(t) if x > 2], [10, 18])

fn* steps() {
    try { yield 1
        throw "x" } catch e { yield e } finally { yield "f" }
}
assert_eq(steps().to_array(), [1, "x", "f"])

-- each turn of a loop has its own variable, in a generator too
let fns = []
fn* made() { for i in 0..3 { fns.push(|| i)
    yield i } }
for _ in made() { }
assert_eq(fns.map(|f| f()), [0, 1, 2])

println("emit_c_generators: ok")
