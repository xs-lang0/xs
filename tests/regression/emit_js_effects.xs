-- effects from everywhere a value can come from, and ways out of a handle
effect Ask { fn n() }
effect St { fn get()
    fn set(v) }

fn with_state(init, f) { var s = init
    handle { let r = f()
        [r, s] } { St.get() => resume(s), St.set(v) => { s = v
        resume(null) } } }
assert_eq(with_state(1, fn() { perform St.set(perform St.get() + 10)
    for i in 0..3 { perform St.set(perform St.get() * 2) }
    perform St.get() }), [88, 88])

class K { fn init(self, v) { self.v = v + perform Ask.n() }
    fn get(self) { self.v } }
assert_eq(handle { [K(i).get() for i in 0..3] } { Ask.n() => resume(1) }, [1, 2, 3])
let m = {go: fn() { perform Ask.n() }}
assert_eq(handle { m.go() } { Ask.n() => resume("map") }, "map")
assert_eq(handle { [3, 1, 2].filter((x) => perform Ask.n() < x) } { Ask.n() => resume(1) }, [3, 2])
assert_eq(handle { [3, 1, 2].sort_by((x) => -x * perform Ask.n()) } { Ask.n() => resume(1) }, [3, 2, 1])
assert_eq(handle { "{perform Ask.n()} and {perform Ask.n() + 1}" } { Ask.n() => resume(1) }, "1 and 2")
assert_eq(handle { if perform Ask.n() > 0 and perform Ask.n() > 0 { "both" } else { "no" } } { Ask.n() => resume(1) }, "both")
assert_eq(handle { null ?? perform Ask.n() } { Ask.n() => resume(7) }, 7)
fn f(a, b = perform Ask.n()) { [a, b] }
assert_eq([handle f(1) { Ask.n() => resume(7) }, handle f(1, 2) { Ask.n() => resume(7) }], [[1, 7], [1, 2]])
var k = 0
assert_eq(handle { f(b: perform Ask.n(), a: perform Ask.n()) } { Ask.n() => { k += 1
    resume(k) } }, [2, 1])

-- return, break and continue leave the handle they're in
fn looped() {
    var got = []
    for i in 0..5 {
        let v = handle { if i == 2 { continue }
            if i == 4 { break }
            perform Ask.n() } { Ask.n() => { if i == 1 { resume("one") } else { "arm {i}" } } }
        got.push(v)
    }
    got
}
assert_eq(looped(), ["arm 0", "one", "arm 3"])
fn left() { handle { for i in 0..5 { if i == 3 { return "ret" }
    perform Ask.n() }
    "not" } { Ask.n() => resume(null) } }
assert_eq(left(), "ret")
println("ok")
