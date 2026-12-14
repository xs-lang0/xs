-- skip-backend: xs.wasm (no threads: a task runs to its end where it's spawned)
-- tasks and channels on --emit wasm: a loop over a channel waits for what
-- the others send, and a task starts once whoever made it has to wait
import time

let ch = channel(1)
var log = []
let sender = spawn {
    for i in 0..4 { ch.send(i)
        log.push("sent {i}") }
    ch.close()
    "done"
}
log.push("main")
var got = []
for v in ch { got.push(v) }
assert_eq(got, [0, 1, 2, 3])
assert_eq(log[0], "main")
assert_eq(await sender, "done")

-- a pipeline whose every stage is a task, through channels it's handed
fn pipeline(stages, src) {
    var cur = src
    for s in stages {
        let next = channel(1)
        let inp = cur
        spawn { for v in inp { next.send(s(v)) }
            next.close() }
        cur = next
    }
    cur
}
let src = channel()
for i in 1..=3 { src.send(i) }
src.close()
assert_eq([x for x in pipeline([fn(x) { x + 1 }, fn(x) { x * 10 }, (x) => "<{x}>"], src)],
          ["<20>", "<30>", "<40>"])

-- the workers share one channel, and say when it's over
let jobs = channel()
fn worker(id) {
    var sum = 0
    loop {
        let (job, ok) = jobs.recv_pair()
        if !ok { return sum }
        sum += job
    }
}
let ws = [spawn worker(i) for i in 0..3]
for i in 1..=10 { jobs.send(i) }
jobs.close()
assert_eq([await w for w in ws].sum(), 55)

-- an answer on a channel that came with the question
struct Job { id, out }
let asks = channel(2)
let srv = spawn {
    for j in asks { match j {
        Job { id, out } if id > 1 => out.send(id * 100),
        Job { id, out } => out.send(0)
    } }
    "stopped"
}
var answers = []
for i in 1..=3 {
    let o = channel(1)
    asks.send(Job { id: i, out: o })
    answers.push(o.recv())
}
asks.close()
assert_eq(answers, [0, 200, 300])
assert_eq(await srv, "stopped")

-- errors come out where the task is waited for
let bad = spawn { time.sleep(0.001)
    throw #{"kind": "Boom", "message": "m"} }
assert_eq(try { await bad } catch e { e.kind }, "Boom")
let outer = spawn { try { await spawn { throw "in" } } catch e { "caught " + e } }
assert_eq(await outer, "caught in")
fn inner() { nursery { spawn { throw "deep" } } }
assert_eq(try { inner() } catch e { "got " + e }, "got deep")

-- generators, destructuring and labels over a channel
let g = channel(1)
fn* count(n) { for i in 0..n { yield i } }
spawn { for x in count(3) { g.send([x, x * x]) }
    g.close() }
var pairs = []
for [a, b] in g { pairs.push(a + b) }
assert_eq(pairs, [0, 2, 6])
var seen = []
label: for x in 0..2 {
    let c = channel()
    c.send(x)
    c.send(9)
    for y in c { if y == 9 { continue label }
        seen.push(y) }
}
assert_eq(seen, [0, 1])

-- select takes whichever has something
let one = channel(1)
let two = channel(1)
assert_eq(select([one, two]), null)
two.send("x")
let r = select([one, two])
assert_eq([r.index, r.value], [1, "x"])
println("emit_wasm_tasks: ok")
