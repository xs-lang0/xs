-- skip-backend: xs.wasm (no threads: a task runs to its end where it's spawned)
-- tasks and channels on --emit c: one waits while the others run
import time

let ch = channel(1)
let sender = spawn {
    for i in 0..4 { ch.send(i) }
    ch.close()
    "sent"
}
var got = []
for v in ch { got.push(v) }
assert_eq(got, [0, 1, 2, 3])
assert_eq(await sender, "sent")

var order = []
nursery {
    spawn { time.sleep(0.05)
        order.push("slow") }
    spawn { order.push("fast") }
}
assert_eq(order, ["fast", "slow"])

let failing = spawn { throw "oops" }
let why = try { await failing } catch e { e }
assert_eq(why, "oops")

fn sum_of(n) {
    let c = channel()
    for i in 0..n { spawn { c.send(i) } }
    var t = 0
    for i in 0..n { t += c.recv() }
    t
}
assert_eq(sum_of(50), 1225)

actor Account {
    var balance = 0
    fn add(n) { balance += n
        balance }
}
let acc = spawn Account
acc.add(5)
assert_eq(acc.add(6), 11)

println("emit_c_tasks: ok")
