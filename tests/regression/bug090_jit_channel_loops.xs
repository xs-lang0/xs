-- bug090: under --jit a `for` loop over a channel polled it without
-- waiting and never left the loop once the channel closed, so it hung
-- or saw nulls. Compiled code now waits like the VM and leaves through
-- the loop's exit.

let q = channel()
q.send(1); q.send(2); q.send(3)
q.close()
var got = []
for v in q { got.push(v) }
assert_eq(got, [1, 2, 3])

fn total(ch) {
    var n = 0
    for v in ch { n += v }
    return n
}
let c = channel()
c.send(4); c.send(5)
c.close()
assert_eq(total(c), 9)

let w = channel(1)
let t = spawn { for i in 0..5 { w.send(i) }; w.close() }
assert_eq([v * 10 for v in w], [0, 10, 20, 30, 40])
await t
println("ok")
