-- skip-backend: xs.wasm (no threads: a task runs to its end where it's spawned)
-- tasks, channels and generators that wait for one another
import time

let ch = channel(1)
let prod = spawn { for i in 0..4 { ch.send(i) }
    ch.close() }
var total = 0
for v in ch { total += v }
await prod
assert_eq(total, 6)

fn worker(inp, out) { for x in inp { out.send(x * x) } }
let inp = channel()
let out = channel()
let ws = [spawn worker(inp, out) for i in 0..3]
for i in 1..=5 { inp.send(i) }
inp.close()
for w in ws { await w }
out.close()
assert_eq([r for r in out].sorted(), [1, 4, 9, 16, 25])

let late = [spawn { time.sleep(0.02 * (3 - i))
    i * 10 } for i in 0..3]
assert_eq([await t for t in late], [0, 10, 20])
assert_eq(await spawn { await spawn { 7 } }, 7)

fn boom() { throw "boom" }
let t = spawn boom()
assert_eq(try { await t } catch e { e }, "boom")
assert_eq(try { nursery { spawn { time.sleep(0.01) }
    spawn { throw "first" } }
    "ok" } catch e { e }, "first")

actor Bank {
    var bal = 10
    fn put(n) { bal += n
        bal }
    fn fail() { throw "no" }
}
let b = spawn Bank
assert_eq([b.put(5), b.put(1)], [15, 16])
assert_eq(try { b.fail() } catch e { e }, "no")

var steps = []
let d = spawn { defer steps.push("deferred")
    try { time.sleep(0.001)
        throw "z" } catch e { steps.push(e) } finally { steps.push("fin") }
    "done" }
assert_eq(await d, "done")
assert_eq(steps, ["z", "fin", "deferred"])
println("ok")
