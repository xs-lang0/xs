-- --emit wasm: bind made from another bind, inside a function, from a closure
var a = 1
bind b = a * 2
bind c = "{b}!"
a = 5
assert_eq([a, b, c], [5, 10, "10!"])
fn set(v) { a = v }
set(7)
assert_eq(c, "14!")

fn doubled(start) {
    var v = start
    bind twice = v * 2
    bind more = twice + 1
    v = 10
    more
}
assert_eq(doubled(1), 21)

fn counter() {
    var n = 1
    bind shown = "n={n}"
    fn bump() { n += 1
        shown }
    bump
}
let bump = counter()
assert_eq([bump(), bump()], ["n=2", "n=3"])
println("emit_wasm_bind: ok")
