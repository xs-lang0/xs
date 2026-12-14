-- skip-emit: all (the transpilers don't lower all of this yet, see STATUS.md)
-- functions handed to modules, and what modules hand back

import Promise
import async
import buf
import cli
import db
import random
import reflect
import test
import thread
import time
use "./bug116_lib/decorated.xs" as deco
use "./bug116_lib/decorated.xs" { twice }

assert_eq([deco.twice(4), deco.twice(n: 5), twice(6)], [8, 10, 12])
assert_eq([deco.Pair(1).b, deco.Pair(1, b: 5).b], [2, 5])

let p = Promise.new(fn(ok, no) { ok(5) })
assert_eq(await p, 5)
assert_eq(await Promise.then(p, fn(v) { v + 1 }), 6)
let q = Promise.new(fn(ok, no) { no("why") })
assert_eq([Promise.state(q), Promise.value(q)], ["rejected", "why"])
var caught = null
try { await q } catch e { caught = e }
assert_eq(caught, "why")
assert_eq(await Promise.catch_err(q, fn(e) { "saved {e}" }), "saved why")
assert_eq(await Promise.all([Promise.sleep(5), 2, p]), [null, 2, 5])
var calls = 0
let done = Promise.resolve(1)
await Promise.then(done, fn(v) { calls += 1 })
await Promise.then(done, fn(v) { calls += 10 })
assert_eq(calls, 11)

async.sleep(0.001)
assert_eq(await async.spawn(fn(x) { x * 2 }, 4), 8)
assert_eq(async.all([async.spawn(fn() { 3 })]), [3])
try { await async.spawn(fn() { throw "late" }) } catch e { caught = e }
assert_eq(caught, "late")

assert_eq(thread.join(thread.spawn(fn() { 41 + 1 })), 42)
try { thread.join(thread.spawn(fn() { throw "in thread" })) } catch e { caught = e }
assert_eq(caught, "in thread")

test.assert_throws(fn() { throw "x" })
assert_eq(test.run({good: fn() { test.assert(true, "fine") }, bad: fn() { throw "boom" }}), 1)

let b = buf.new()
buf.write_u8(b, 1)
buf.write_u16(b, 515)
buf.write_str(b, "hi")
assert_eq([buf.to_hex(b), buf.len(b), buf.read_u8(b), buf.read_u16(b)], ["0103026869", 5, 1, 515])

cli.flag("fast")
cli.option("port", 8080)
cli.positional("file")
let opts = cli.parse(["--port", "90", "a.txt", "-v", "--x=1", "--", "--raw"])
assert_eq([opts.port, opts.fast, opts.v, opts.x, opts.file], [90, false, true, "1", "a.txt"])
assert_eq(opts.args, ["a.txt", "--raw"])
assert_eq(cli.parse(["--fast"]).port, 8080)

let d = db.open(":memory:")
db.exec(d, "CREATE TABLE people (id INT, name TEXT)")
db.exec(d, "INSERT INTO people VALUES (1, 'ann')")
db.exec(d, "INSERT INTO people VALUES (2, 'bo')")
let row = db.query(d, "SELECT * FROM people WHERE name = 'bo'")[0]
assert_eq([row.id, row.name, row.c1], [2, "bo", "bo"])
assert_eq(db.query(d, "SELECT name FROM people"), [{name: "ann"}, {name: "bo"}])

class Base { fn one(self) { 1 } }
class Derived : Base {
    x = 1
    fn two(self) { 2 }
}
assert_eq(reflect.methods(Derived()), ["one", "two"])
assert_eq(reflect.fields(Derived()), [{name: "x", value: 1}])
assert(reflect.is_instance(Derived(), "Base"))

assert_eq(time.from_iso("1970-01-02T00:00:00Z"), 86400)
assert_eq(time.from_iso("1970-01-01T02:30:00+02:30"), 0)
assert_eq(time.from_iso(time.to_iso(1700000000)), 1700000000)

random.seed(5)
let first = [random.int(1, 1000000), random.float()]
random.seed(5)
assert_eq([random.int(1, 1000000), random.float()], first)

println("module functions: ok")
