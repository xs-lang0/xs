-- bug091: on the VM a `finally` was a deferred block of the whole
-- function: break and continue skipped it (it ran later, at the wrong
-- time), and an error rethrown from a catch reached the outer handler
-- before it ran. It now runs on every way out of its try.

var log = []
for i in 0..4 {
    try {
        if i == 1 { continue }
        if i == 3 { break }
        log.push("i{i}")
    } finally {
        log.push("f{i}")
    }
}
assert_eq(log, ["i0", "f0", "f1", "i2", "f2", "f3"])

log = []
try {
    try { throw 1 } catch e { throw e + 1 } finally { log.push("inner") }
} catch e {
    log.push("outer {e}")
}
assert_eq(log, ["inner", "outer 2"])

log = []
outer: for i in 0..2 {
    for j in 0..2 {
        try { if j == 1 { continue outer } } finally { log.push("{i}{j}") }
    }
}
assert_eq(log, ["00", "01", "10", "11"])

fn first_hit() {
    for i in 0..3 {
        try {
            try { if i == 1 { return "r{i}" } } finally { log.push("in{i}") }
        } finally {
            log.push("out{i}")
        }
    }
    return "none"
}
log = []
assert_eq(first_hit(), "r1")
assert_eq(log, ["in0", "out0", "in1", "out1"])

fn wins() { try { return 1 } finally { return 2 } }
assert_eq(wins(), 2)

let r = loop { try { break 5 } finally { log.push("brk") } }
assert_eq(r, 5)

fn parse(s) {
    let n = int(s)
    return if n < 0 { Err("neg") } else { Ok(n) }
}
fn use_it(s) {
    try {
        let v = parse(s)?
        return Ok(v * 2)
    } finally {
        log.push("cleanup {s}")
    }
}
log = []
assert_eq(use_it("4"), Ok(8))
assert_eq(use_it("-1"), Err("neg"))
assert_eq(log, ["cleanup 4", "cleanup -1"])
println("ok")
