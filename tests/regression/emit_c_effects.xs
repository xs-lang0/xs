-- effects on --emit c: the body of a handle keeps its place while an arm
-- runs, however deep it was when it performed

effect Ask { fn n(x) }
effect Log { fn say(s) }

fn work(k) {
    let a = perform Ask.n(k)
    let b = perform Ask.n(k + 1)
    a * 100 + b
}
assert_eq(handle { work(1) } { Ask.n(x) => resume(x * 2) }, 204)

-- from a builtin's callback, and past a handle for something else
let squares = handle { [1, 2, 3].map(|x| perform Ask.n(x)) } { Ask.n(x) => resume(x * x) }
assert_eq(squares, [1, 4, 9])
var said = []
let through = handle {
    handle { perform Log.say("in")
        perform Ask.n(5) } {
        Log.say(s) => { said.push(s)
            resume(null) }
    }
} { Ask.n(x) => resume(x + 1) }
assert_eq(through, 6)
assert_eq(said, ["in"])

-- an arm that never resumes leaves the body through what it has to run
var left = []
fn inner() {
    defer { left.push("defer") }
    try { perform Ask.n(1) } finally { left.push("finally") }
    left.push("not here")
}
let stopped = handle { inner()
    "body" } { Ask.n(x) => "stopped {x}" }
assert_eq(stopped, "stopped 1")
assert_eq(left, ["finally", "defer"])

-- return and break out of a body or an arm
fn early() {
    let z = handle { perform Ask.n(3) } { Ask.n(x) => { return "early" } }
    "late {z}"
}
assert_eq(early(), "early")
fn until(k) {
    var got = []
    for i in 0..9 {
        let q = handle { if i == k { break }
            perform Ask.n(i) } { Ask.n(x) => resume(x * 10) }
        got.push(q)
    }
    got
}
assert_eq(until(3), [0, 10, 20])

-- many of them, and an error on the way
var n = 0
handle { while n < 20000 { n = perform Ask.n(n) } } { Ask.n(x) => resume(x + 1) }
assert_eq(n, 20000)
let caught = try { handle { perform Ask.n(1)
    throw "boom" } { Ask.n(x) => resume(1) } } catch e { e }
assert_eq(caught, "boom")
let missing = try { perform Ask.n(1) } catch e { e.kind }
assert_eq(missing, "UnhandledEffect")

println("emit_c_effects: ok")
