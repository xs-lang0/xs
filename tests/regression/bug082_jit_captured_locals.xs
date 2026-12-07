-- bug082: a function whose locals are captured by a closure that writes
-- them used to stay off the JIT entirely; compiled code now keeps those
-- locals in the frame, where the closure sees them. Also covers a
-- parameter that only the closure writes, which compiled code would
-- otherwise read back stale.

var counter = 0
let bump = fn() { counter = counter + 1 }
for i in 0..2000 { bump() }
assert_eq(counter, 2000)

fn grow(n) {
    let add = fn(k) { n = n + k }
    add(5)
    add(7)
    return n
}
assert_eq(grow(1), 13)

fn tally(xs) {
    var total = 0
    var seen = 0
    let take = fn(x) {
        total = total + x
        seen += 1
    }
    for x in xs { take(x) }
    total = total * 2
    take(1)
    return [total, seen]
}
assert_eq(tally([1, 2, 3]), [13, 4])

fn make_counter() {
    var c = 0
    return fn() {
        c += 1
        return c
    }
}
let next = make_counter()
next()
next()
assert_eq(next(), 3)

println("bug082: ok")
