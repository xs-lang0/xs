-- skip-emit: all (the transpilers don't lower all of this yet, see STATUS.md)
-- type aliases, break with a name, map keys, spread into methods, traits,
-- with, loops over collections

type Id = int
type Point = (int, int)
type Names = [str]
let a: Id = 7
fn total(p: Point, names: Names) -> Id { p[0] + p[1] + names.len() }
assert_eq(total((1, 2), ["x"]), 4)
assert(a is Id)
assert_eq("5" as Id, 5)
fn early(x: Later) -> Later { x }
type Later = str
assert_eq(early("ok"), "ok")

let k = 5
assert_eq(loop { break k }, 5)
var seen = []
outer: for x in 0..3 {
    for y in 0..3 {
        if y == 2 { break outer }
        seen.push([x, y])
    }
}
assert_eq(seen, [[0, 0], [0, 1]])

let keys = {1: "one", true: "yes", 2.5: "half", plain: 0}
assert_eq([keys[1], keys[true], keys[2.5], keys.plain], ["one", "yes", "half", 0])
assert(1 in keys)
assert(not (2 in keys))
assert_eq({..keys, 3: 4}[3], 4)

struct Box { n }
impl Box { fn sum(self, ...parts) { self.n + parts.sum() } }
let nums = [1, 2, 3]
assert_eq(Box { n: 10 }.sum(...nums), 16)
assert_eq(Box { n: 10 }.sum(1, ...nums, ...nums), 23)
let grown = [0]
grown.push(...[9])
assert_eq(grown, [0, 9])

trait Loud { fn shout(self) }
trait Quiet { fn hush(self) }
impl Loud for Box { fn shout(self) { "BOX" } }
class Animal { }
impl Loud for Animal { fn shout(self) { "ROAR" } }
class Cat : Animal { }
assert(Box { n: 1 } is Loud)
assert(not (Box { n: 1 } is Quiet))
assert(Cat() is Loud and Cat() is Animal and Cat() is Cat)
assert(Cat().is_a("Loud") and Cat().is_a("Animal") and not Cat().is_a("Quiet"))
assert(not (5 is Loud))

-- `with` closes on every way out
var log = []
struct File { name }
impl File { fn close(self) { log.push("close {self.name}") } }
with File { name: "a" } as f { log.push("use {f.name}") }
fn leave() { with File { name: "b" } as f { return f.name } }
assert_eq(leave(), "b")
try { with File { name: "c" } as f { throw "no" } } catch e { log.push(e) }
for i in 0..2 { with File { name: "d{i}" } as f { if i == 0 { continue } } }
with {plain: 1} as m { log.push(m.plain) }
assert_eq(log, ["use a", "close a", "close b", "close c", "no", "close d0", "close d1", 1])

import collections
let set = collections.Set(["b", "a", "b"])
assert_eq([x for x in set], ["b", "a"])
assert_eq([...set], ["b", "a"])
assert("a" in set)
assert(not ("_data" in set))

-- a handle in the middle of an expression
effect Ask { fn n() }
fn pair(a, b) { [a, b] }
assert_eq(pair(1, handle { 1 + perform Ask.n() } { Ask.n() => resume(5) }), [1, 6])
assert_eq(pair(handle { [x + perform Ask.n() for x in [1, 2]] } { Ask.n() => resume(5) }, 2), [[6, 7], 2])
assert_eq(pair(1, handle { [1, 2].map((x) => x + perform Ask.n()) } { Ask.n() => 9 }), [1, 9])
assert_eq(pair(0, handle { [perform Ask.n(), perform Ask.n()] } { Ask.n() => [resume(1), resume(2)] }),
          [0, [[[1, 1], [1, 2]], [[2, 1], [2, 2]]]])

println("calls and types: ok")
