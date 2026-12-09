-- bug098: awaiting a spawned task that threw gave null (the error was
-- lost), and a runtime error inside a task was printed from the task
-- instead of reaching the awaiter. partition() also gave an array on
-- the VM where the interpreter gives a tuple.

let e = spawn { throw "boom" }
var got = null
try { await e } catch x { got = x }
assert_eq(got, "boom")

let f = spawn { 1 / 0 }
got = null
try { await f } catch x { got = x.kind }
assert_eq(got != null, true)

let ok = spawn { 42 }
assert_eq(await ok, 42)

async fn bad() { throw "nope" }
got = null
try { await bad() } catch x { got = x }
assert_eq(got, "nope")

assert_eq([1, 2, 3].partition(|v| v > 1), ([2, 3], [1]))
println("ok")
