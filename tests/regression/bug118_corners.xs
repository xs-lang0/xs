-- skip-emit: all (the transpilers don't lower all of this yet, see STATUS.md)
-- things that only went wrong in combination

effect Log { fn line(level, text) }
effect Ask { fn n() }
effect Stop { fn now(why) }

-- every argument of an effect arrives
var lines = []
let sum = handle {
    perform Log.line("info", "a")
    perform Log.line("warn", "b")
    1
} {
    Log.line(level, text) => { lines.push("{level} {text}")
        resume(null) }
}
assert_eq([sum, lines], [1, ["info a", "warn b"]])
assert_eq(handle { perform Log.line(1, 2) } { Log.line(only) => only }, 1)

-- a handle inside the body of one whose arm is waiting
assert_eq(handle {
    let a = perform Ask.n()
    let b = handle { perform Stop.now(5) } { Stop.now(w) => w }
    let c = handle { 7 } { Stop.now(w) => 0 }
    [a, b, c]
} { Ask.n() => resume(1) }, [1, 5, 7])

-- leaving a handle early cleans up on the way, as an error does
var steps = []
struct Res { name }
impl Res { fn close(self) { steps.push("close {self.name}") } }
fn deep() {
    defer steps.push("defer")
    with Res { name: "r" } as r {
        try { [1].map(fn(x) { perform Stop.now("early") }) }
        catch e { steps.push("wrong") }
        finally { steps.push("finally") }
    }
    steps.push("not here")
}
assert_eq(handle { deep() } { Stop.now(w) => w }, "early")
assert_eq(steps, ["finally", "close r", "defer"])
steps = []
assert_eq(handle { deep()
    perform Ask.n() } { Ask.n() => resume(1), Stop.now(w) => "out" }, "out")
assert_eq(steps, ["finally", "close r", "defer"])

-- an error that leaves an arm forgets the handle
for i in 0..3 {
    let got = try {
        handle { perform Ask.n() + 1 } { Ask.n() => { if i == 1 { throw "arm" }
            resume(i) } }
    } catch e { e }
    assert_eq(got, if i == 1 { "arm" } else { i + 1 })
}
assert_eq(handle { [perform Ask.n(), 2] } { Ask.n() => 9 }, 9)

-- errors where they used to be fatal, or silent
fn kind(f) { try { f() } catch e { e.kind } }
fn typed() -> int { throw {kind: "Mine"} }
assert_eq(kind(typed), "Mine")
assert_eq(kind(fn() { let f = 5
    f(1, 2) }), "not a function: cannot call this")
assert_eq(kind(fn() { assert(false, "m") }), "AssertionError")
assert_eq(kind(fn() { assert_eq(1, 2) }), "AssertionError")
assert_eq(kind(fn() { for x in 5 { } }), "TypeError")
fn bad() { throw "x" }
fn three(a, b, c) { [a, b, c] }
fn inline() { three(1, try { bad() } catch e { "caught {e}" }, 3) }
assert_eq([inline(), inline()], [[1, "caught x", 3], [1, "caught x", 3]])

-- panic and assert as expressions
let check = (v) => assert(v, "no")
check(true)
assert_eq(kind(fn() { check(false) }), "AssertionError")
assert_eq(match 1 { 1 => "one", _ => panic("never") }, "one")

-- is, for every built-in type
assert(5s is duration and not (5s is str) and /a/ is re and (0..2) is range)
assert(1 is int and 2 ** 80 is int and kind is fn and (1, 2) is tuple)

-- patterns: a choice in parentheses, and a nameless rest
fn pat(v) {
    match v {
        [("a" | "b"), x] => "ab {x}"
        [1, ..]          => "one"
        Some(1 | 2)      => "few"
        {k: 3 | 4}       => "k"
        (5 | 6)          => "56"
        _                => "other"
    }
}
assert_eq([pat(["b", 2]), pat([1]), pat([1, 2, 3]), pat(Some(2)), pat({k: 4}), pat(6), pat([2])],
          ["ab 2", "one", "one", "few", "k", "56", "other"])

-- regexes: counts, long patterns, and loops over nothing
import re
for (p, yes, no) in [(/^a{2}$/, "aa", "aaa"), (/^a{2,}$/, "aaaa", "a"), (/^a{1,3}$/, "aaa", "aaaa"),
                     (/^(ab){2}$/, "abab", "ab"), (/^x{0}y$/, "y", "xy"), (/^(a*)*b$/, "aab", "aac"),
                     (/^[0-9]{4}-[0-9]{2}$/, "2024-05", "2024-5"), (/^a{x}$/, "a\{x}", "aa")] {
    assert(p.test(yes), "{p} should take {yes}")
    assert(not p.test(no), "{p} shouldn't take {no}")
}
assert(re.test(r"^(ab){2}$", "abab") and not re.test(r"^(ab){2}$", "ab"))
let long = /^(one|two|three|four|five|six|seven|eight|nine|ten|eleven|twelve|thirteen|fourteen)+$/
assert(long.test("onetwelvefourteen") and not long.test("onetwelvefifteen"))

-- async.all and async.race look at the tasks
import async
import Promise
assert_eq(async.all([spawn { 1 }, async.resolve(2), 3]), [1, 2, 3])
assert_eq(kind(fn() { async.all([async.resolve(1), async.reject({kind: "No"})]) }), "No")
assert_eq(await Promise.all([async.resolve(1), spawn { 2 }]), [1, 2])

println("corners: ok")
