# Learn XS

All of XS on one page: the basics first, then everything else. Read the
first half in order and you can write real programs; the second half is
there for when you need it.

Reviewed for xs 1.3.4. Every example here is run on every backend before a
release, and has to print what its comments say.

**What XS is.** One language for scripts, servers, command-line tools, games
and web pages. Types are optional. The `xs` binary is the whole toolchain:
it runs, checks, formats, tests, debugs and packages programs, and needs
nothing else installed. Files end in `.xs`.

**If you know other languages**, these are the things that will trip you up:

- Comments start with `--`. Strings join with `++`, and `"{name}"` puts a
  value in one. There is no `f` prefix: every ordinary string does it, so a
  literal brace is `\{`.
- `let` can't be reassigned, `var` can. Neither stops you changing what's
  *inside* an array, map or instance.
- Braces are always required and parentheses around conditions never are.
  It's `elif`, not `else if`.
- `0..5` stops at 4; `0..=5` includes 5.
- `/` on two ints gives an int, rounded toward zero: `7 / 2` is `3`.
- The only "nothing" is `null`. Reading a missing map key,
  or a missing field, gives `null`. Reading past the end of an array is an
  error.
- `0`, `0.0`, `""`, `[]`, `{}`, `null` and `false` count as false.
- Modules must be imported before use: `import math`, then `math.sqrt(2)`.
- The last expression in a function is its value; `return` is for leaving
  early.

## Contents

Basics: [running](#running-xs) · [values and variables](#values-and-variables) ·
[numbers](#numbers) · [strings](#strings) · [arrays](#arrays) ·
[maps](#maps) · [tuples and ranges](#tuples-and-ranges) ·
[control flow](#control-flow) · [functions](#functions) ·
[match](#match) · [structs](#structs) · [enums](#enums) ·
[errors](#errors) · [files and modules](#files-and-modules)

Going further: [traits](#traits) · [classes](#classes) · [types](#types) ·
[generators](#generators) · [concurrency](#concurrency) ·
[effects](#effects) · [reactive values](#reactive-values) ·
[durations and schedules](#durations-and-schedules) ·
[decorators](#decorators) · [tags, macros and plugins](#tags-macros-and-plugins)

Building things: [testing](#testing) · [common jobs](#common-jobs) ·
[windows and games](#windows-and-games) · [the `xs` command](#the-xs-command) ·
[where programs run](#where-programs-run)

Looking up: [operators](#operators) · [builtins](#builtins) ·
[methods](#methods) · [modules](#modules) · [keywords](#keywords) ·
[rough edges](#rough-edges)

# Basics

## Running XS

Install with `curl -fsSL https://xslang.org/install | sh` on Linux and macOS,
or `irm https://xslang.org/install.ps1 | iex` in an admin PowerShell. Or use
the [playground](https://xslang.org/playground) and install nothing.

```bash
xs hello.xs            # run a file
xs                     # an interactive prompt
xs -e 'println(6 * 7)' # run a line
xs check hello.xs      # find mistakes without running it
```

```xs
println("hello, world")          -- hello, world
```

A file runs from top to bottom. If it defines `fn main()`, that is called
at the end. Newlines end statements; a line that ends in an operator, or one
followed by a line starting with `.`, carries on.

```xs
-- a comment to the end of the line
{- a block comment -}
let total = 1 +
    2
println(total)                   -- 3
```

## Values and variables

```xs
let name = "Ada"                 -- can't be reassigned
var count = 0                    -- can
const LIMIT = 10                 -- a let, spelled to say "constant"
count = count + 1
count += 1
println(name, count, LIMIT)      -- Ada 2 10
```

`println` takes any number of values and puts spaces between them; `print`
leaves off the newline.

| Type | Looks like | `type()` says |
|------|-----------|------|
| Integer, any size | `42` `-7` `0xFF` `0b101` `0o17` `1_000_000` | `int` |
| Float | `3.14` `1e9` | `float` |
| String | `"hi"` `'hi'` | `str` |
| Boolean | `true` `false` | `bool` |
| Nothing | `null` | `null` |
| Array | `[1, 2, 3]` | `array` |
| Map | `{name: "Ada", "any key": 1}` | `map` |
| Tuple | `(1, "a")` | `tuple` |
| Range | `0..10` | `range` |
| Function | `fn(x) { x + 1 }` or `(x) => x + 1` | `fn` |
| Duration | `5s` `90m` | `duration` |
| Regex | `/[0-9]+/` | `re` |

Assigning never copies. Two names for one array, map or instance see the
same thing change; `.copy()` gives a separate one.

```xs
let a = [1, 2]
let b = a
b.push(3)
println(a)                       -- [1, 2, 3]
let c = a.copy()
c.push(4)
println(a.len(), c.len())        -- 3 4
println(a == [1, 2, 3])          -- true
```

`==` compares contents. A block has its own scope, and declaring a name again
makes a new variable instead of changing the old one:

```xs
let x = 1
{
    let x = 2
    println(x)                   -- 2
}
println(x)                       -- 1
```

Take values apart as you name them:

```xs
let [first, ..rest] = [1, 2, 3]
let (lat, lon) = (51.5, -0.1)
let {host, port} = {host: "localhost", port: 80}
println(first, rest, lat, port)  -- 1 [2, 3] 51.5 80
```

## Numbers

```xs
println(7 / 2, 7 // 2, 7 % 2)    -- 3 3 1
println(-7 / 2, -7 // 2, -7 % 2) -- -3 -4 -1
println(7.0 / 2, 2 ** 10)        -- 3.5 1024
println(2 ** 100)                -- 1267650600228229401496703205376
println(int(3.9), float(3), round(2.5), floor(-2.5)) -- 3 3.0 3 -3
println(int("0x1F"), int("42"))  -- 31 42
println(1 == 1.0)                -- true
```

`/` rounds toward zero and `//` rounds down; they differ only for negative
numbers. One float makes the result a float. Integers never overflow: past 64
bits they keep going. Dividing an int by zero is an error you can catch;
dividing a float gives `Infinity` or `NaN`.

## Strings

```xs
let name = "Ada"
println("hi {name}, {1 + 2} new") -- hi Ada, 3 new
println("a" ++ "b", "ab" * 3)    -- ab ababab
println("a literal \{brace}")    -- a literal {brace}
println(r"raw: \n {x}")          -- raw: \n {x}
println("héy".len(), "héy".upper()) -- 3 HÉY
for c in "héy" { print(c, "") }
println()
-- > h é y
```

After a colon in the braces comes a format, as in Python:

```xs
let pi = 3.14159
println("{pi:.2}")               -- 3.14
println("[{pi:8.2}] [{pi:<8.2}] [{42:05}]") -- [    3.14] [3.14    ] [00042]
println("{1234567:,} {0.256:.1%} {255:x} {255:#b}") -- 1,234,567 25.6% ff 0b11111111
```

The full form is `[fill][align][sign][#][0][width][,][.precision][type]`,
with types `f` `e` `g` `%` `d` `x` `b` `o`. `format(s, args...)`, or
`s.format(args...)`, fills `{}` and `{:spec}` in order; those two stay as
text in a string literal for it.

Triple quotes hold several lines and drop the shared indentation and the first
newline, but keep the last one, so `.trim()` before `.lines()`. `c"red;bold;text"`
colours text for a terminal. Escapes: `\n` `\t` `\\` `\"` `\'` `\{` `\0` `\r` `\e`.

The methods you'll use most ([all of them](#methods)):

```xs
let s = "  The quick fox  ".trim()
println(s.split(" "))            -- [The, quick, fox]
println(s.lower().replace("quick", "slow")) -- the slow fox
println(s.contains("fox"), s.starts_with("The"), s.find("quick")) -- true true 4
println(s.slice(4, 9), s[0], ", ".join(["a", "b"])) -- quick T a, b
println("42".parse_int() + 1)    -- 43
println("7".pad_left(3, "0"))    -- 007
```

`s[i]` is a *byte*; use `.char_at(i)` when the text may not be plain ASCII.

## Arrays

```xs
var nums = [3, 1, 2]
nums.push(4)
println(nums, nums.len())        -- [3, 1, 2, 4] 4
println(nums[0], nums[-1], nums[1..3], nums[2..]) -- 3 4 [1, 2] [2, 4]
println(nums.get(99), nums.get(99, 0)) -- null 0
println(nums.pop(), nums.sorted(), nums) -- 4 [1, 2, 3] [3, 1, 2]
nums.sort()
println(nums, 2 in nums)         -- [1, 2, 3] true
println([...nums, 9], [0; 3])    -- [1, 2, 3, 9] [0, 0, 0]
```

`.sort()` and `.reverse()` change the array; `.sorted()` and `.reversed()`
return a new one. `nums[99]` is an `IndexError`, `nums.get(99)` is `null`.

Work on whole arrays with functions, or with a comprehension:

```xs
let n = [1, 2, 3, 4]
println(n.map((x) => x * x))     -- [1, 4, 9, 16]
println(n.filter((x) => x % 2 == 0)) -- [2, 4]
println(n.reduce((sum, x) => sum + x, 0), n.sum()) -- 10 10
println(n.any((x) => x > 3), n.all((x) => x > 3), n.find((x) => x > 2)) -- true false 3
println([x * 10 for x in n if x > 2]) -- [30, 40]
println(["bb", "a"].sort_by((w) => w.len())) -- [a, bb]
for (i, x) in ["a", "b"].enumerate() { println(i, x) }
-- > 0 a
-- > 1 b
```

`[[]; 3]` is one array three times. Build nested ones in a comprehension:
`[[0; 3] for _ in 0..3]`.

## Maps

```xs
var user = {name: "Ada", age: 36}
user.email = "ada@example.com"   -- the same as user["email"] = ...
user["age"] += 1
println(user.name, user["age"])  -- Ada 37
println(user.phone, user.get("phone", "none")) -- null none
println(user.has("email"), user.keys()) -- true [name, age, email]
user.delete("email")
for (key, value) in user { println(key, value) }
-- > name Ada
-- > age 37
println({...user, age: 40})      -- {name: Ada, age: 40}
println({w: w.len() for w in ["a", "bb"]}) -- {a: 1, bb: 2}
```

Keys keep the order they were added in. They are always strings: `{1: "x"}` and
`m[1] = "x"` both make the key `"1"`, and `m[1]` finds it. `#{...}` means the
same as `{...}`; you only need the `#` where a brace would start a block.
A variable as a key goes in afterwards: `m[key] = value`. Every entry needs its
value spelled out when you build a map or struct, `{host: host}`; the short
`{host}` only works for taking one apart.

## Tuples and ranges

```xs
let point = (3, "x")
println(point.0, point[1], point.len()) -- 3 x 2
println((1, 2) == (1, 2))        -- true
println([...0..5], 3 in 0..5, (1..=3).len()) -- [0, 1, 2, 3, 4] true 3
```

A tuple can't change. A range is lazy: spread it or loop over it to get
its numbers.

## Control flow

```xs
let n = 7
if n > 5 { println("big") } elif n > 2 { println("mid") } else { println("small") }
-- > big
let size = if n > 5 { "big" } else { "small" }  -- if is an expression
println(size, n > 5 and n < 10, not (n == 7)) -- big true false

for i in 0..3 { print(i, "") }
println()
-- > 0 1 2
var k = 3
while k > 0 { k -= 1 }
let found = loop {               -- forever, until break
    k += 1
    if k * k > 50 { break k * k }  -- and break can carry a value
}
println(found)                   -- 64

outer: for a in 0..9 {           -- a label names a loop
    for b in 0..9 {
        if a * b == 42 { println(a, b)
            break outer }
        if b > a { continue outer }
    }
}
-- > 6 7
```

`break` and `continue` go to the nearest loop, or to the one whose label they
name. `and` and `or` stop as soon as they know, and give back the last thing they
looked at. `a ?? b` is `a` unless it's `null`. `a?.b` is `null` when `a` is.

```xs
let conf = {server: {port: 80}}
println(conf?.server?.port, conf?.client?.port ?? "none") -- 80 none
```

## Functions

```xs
fn area(w, h = 1) { w * h }      -- the last expression is the result
fn shout(s) = s.upper() ++ "!"   -- one-expression form
fn sum_all(...nums) { nums.sum() }
println(area(3), area(3, h: 4), shout("hi"), sum_all(1, 2, 3)) -- 3 12 HI! 6

let double = (x) => x * 2        -- functions are values
let add = fn(a, b) { a + b }
println([1, 2].map(double), add(1, 2)) -- [2, 4] 3
println(5 |> double |> str)      -- 10
```

Any argument can be given by name, in methods and constructors too. `=>` is
for functions that take something and have no defaults or types; otherwise
write `fn() { ... }`. An argument you leave out is `null`, and extra ones are
ignored. `x |> f` is `f(x)`, and `f(...list)` passes a list's items one by
one. Functions at the top level can be called before the line that defines
them, and can call each other. Two with the same name and different numbers of
parameters are both kept, and the call picks.

A function remembers the variables around it, and shares them:

```xs
fn counter() {
    var n = 0
    return fn() {
        n += 1
        return n
    }
}
let next = counter()
next()
println(next(), next())          -- 2 3
```

`defer` runs something when the function ends, however it ends. The last one
deferred runs first.

```xs
fn work() {
    defer println("closed")
    println("working")
    return "result"
}
println(work())
-- > working
-- > closed
-- > result
```

A plain function can't be named after a [keyword](#keywords) (`fn spawn()` is
an error); a method can.

## Match

`match` picks the first arm whose pattern fits, and is an expression.

```xs
fn describe(v) {
    match v {
        0            => "zero"
        1 | 2 | 3    => "small"
        4..=9        => "medium"
        n if n is int => "int {n}"
        "hi"         => "a greeting"
        "http://" ++ host => "a link to {host}"
        /[0-9]+/     => "digits"
        [] | [null]  => "empty"
        [x, ..rest]  => "{x} then {rest.len()} more"
        (x, y)       => "a pair"
        {kind: "circle", r} => "circle of {r}"
        null         => "nothing"
        _            => "something else"
    }
}
println(describe(2), "/", describe(7), "/", describe(50)) -- small / medium / int 50
println(describe("http://xs"), "/", describe("123")) -- a link to xs / digits
println(describe([1, 2, 3]), "/", describe({kind: "circle", r: 2})) -- 1 then 2 more / circle of 2
println(describe(null), "/", describe(1.5)) -- nothing / something else
```

- `name @ pattern` keeps the value as well as testing it: `n @ 1..=10`.
- A literal only matches its own type: `1` doesn't match `1.0`.
- `/regex/` has to fit the whole string.
- Patterns nest, and `|` works at any depth: `Some([x, "a" | "b"])`. The
  alternatives have to name the same variables.
- `..` in an array pattern comes last, with or without a name.
- `match` has to cover everything. `xs` tells you when it doesn't; `_` covers
  the rest.

## Structs

```xs
struct Point { x, y = 0 }        -- y has a default

impl Point {
    fn length(self) { sqrt(self.x ** 2 + self.y ** 2) }
    fn moved(self, dx) { Point { ...self, x: self.x + dx } }
    fn +(self, o) { Point { x: self.x + o.x, y: self.y + o.y } }
    static fn origin() { Point { x: 0, y: 0 } }
}

let p = Point { x: 3, y: 4 }
println(p, p.length())           -- Point { x: 3, y: 4 } 5.0
println(p.moved(1), p + p)       -- Point { x: 4, y: 4 } Point { x: 6, y: 8 }
println(Point::origin() == Point { x: 0 }) -- true
p.x = 10
println(p.x, p is Point)         -- 10 true
```

Fields are always named when you build one. Methods take `self` explicitly;
one without it is called on the type. Operators you can define: `+` `-` `*`
`/` `%` `==` `!=` `<` `>` `<=` `>=` `++` `&&` `||`. Without an `==`, two are equal when their fields
are.

## Enums

```xs
enum Shape { Dot, Circle(r), Rect(w, h) }

fn area(s) {
    match s {
        Shape::Dot        => 0
        Shape::Circle(r)  => 3 * r * r
        Shape::Rect(w, h) => w * h
    }
}
println(area(Shape::Rect(2, 3)), area(Shape::Dot), Shape::Circle(1)) -- 6 0 Shape::Circle(1)
```

Leave out a variant and the program is refused before it runs:

```xs fails S0001
enum Light { Red, Green }
fn go(l) { match l { Light::Green => true } }
println(go(Light::Red))
```

## Errors

Throw anything; catch it with `try`. Errors from xs itself are maps with a
`kind` and a `message`.

```xs
fn withdraw(balance, amount) {
    if amount > balance { throw {kind: "Funds", message: "need {amount - balance} more"} }
    return balance - amount
}
try {
    withdraw(10, 25)
} catch e {
    println(e.kind, "-", e.message) -- Funds - need 15 more
} finally {
    println("always runs")       -- always runs
}
try { [1, 2][5] } catch e { println(e.kind) } -- IndexError
try { int("abc") } catch e { println(e.kind) } -- ValueError
```

When failing is an ordinary outcome, return a result instead. `Ok(v)` and
`Err(e)` carry one, and `?` unwraps an `Ok` or returns the `Err` from the
function it's in:

```xs
fn parse_age(s) {
    let n = int(s)
    if n < 0 { return Err("negative") }
    return Ok(n)
}
fn next_age(s) {
    let n = parse_age(s)?
    return Ok(n + 1)
}
println(next_age("41"), next_age("-3")) -- Ok(42) Err(negative)
println(next_age("-3").unwrap_or(0)) -- 0
match next_age("41") {
    Ok(n)  => println("next year", n) -- next year 42
    Err(e) => println("bad:", e)
}
```

`Some(v)` is the same idea for "maybe a value"; its empty case is `null`.
`panic("...")` stops the program and can't be caught. `todo()` and
`unreachable()` are panics that say what they mean. A failed `assert` is an
ordinary error, with the kind `AssertionError`.

Reading and writing files doesn't throw: `fs.read` gives `null` when it can't,
and `fs.write` gives `false`.

## Files and modules

Put this in `shapes.xs`:

```xs file shapes.xs
fn square(x) { x * x }
fn helper(x) { x }
let UNIT = 1
export { square, UNIT as ONE }
```

and use it from a file next to it:

```xs
use "shapes.xs"
use "shapes.xs" as sh
use "shapes.xs" { square }
println(shapes.square(3), sh.ONE, square(4)) -- 9 1 16
```

Only what `export` lists is visible; anything else reads as `null`. A file with
no `export` shares all its top-level names.

`import` is for the [standard modules](#modules) and installed packages:

```xs
import math
import json as j
from random import { seed }
println(math.sqrt(16), j.stringify([1])) -- 4.0 [1]
```

```xs fails S0044
import maths
```

`module Name { ... }` groups things inside one file; reach in with
`Name.thing`.

# Going further

## Traits

A trait names what a type can do, and can supply part of it.

```xs
trait Greets {
    fn name(self) -> str
    fn greet(self) { "I'm {self.name()}" }
}
struct Robot { id }
impl Greets for Robot {
    fn name(self) -> str { "unit {self.id}" }
}
let robot = Robot { id: 7 }
println(robot.greet(), robot is Greets) -- I'm unit 7 true
```

Leaving out a required method, or giving it the wrong parameters, is an error
before the program runs. `trait B: A` requires `A` as well, and a trait can
declare an associated `type Item`. `struct P { x } derives Eq, Hash` (or
`#[derive(Eq, Hash)]` above it) writes the obvious ones for you.

## Classes

Classes are there when you want inheritance. `init` is the constructor, and
calling the class makes an instance.

```xs
class Animal {
    sound = "..."
    fn init(self, name, legs = 4) {
        self.name = name
        self.legs = legs
    }
    fn speak(self) { "{self.name}: {self.sound}" }
}
class Dog : Animal {
    fn init(self, name) {
        super.init(name)
        self.sound = "woof"
    }
    fn speak(self) { super.speak() ++ "!" }
}
println(Dog("Rex").speak(), Animal("Bird", legs: 2).legs) -- Rex: woof! 2
```

Use a struct for data and a class for things that inherit. Traits work on
both. `.clone()` copies an instance.

## Types

Annotations are optional. They're checked before the program starts, as far as
`xs` can tell what a value is; what it can't work out is let through, and not
looked at again while the program runs.

```xs
fn repeat(s: str, times: int = 2) -> str { s * times }
let ids: [int] = [1, 2]
let maybe: str? = null
let lookup: map<str, int> = {a: 1}
let apply: fn(int) -> int = (x) => x + 1
type UserId = int                -- another name for a type
let me: UserId = 7
println(repeat("ab"), apply(me), ids.len(), maybe, lookup) -- abab 8 2 null {a: 1}
```

```xs fails T0001
fn twice(n: int) -> int { n * 2 }
println(twice("four"))
```

| Write | Meaning |
|---|---|
| `int` `float` `str` `bool` `re` | the basic types; `i8` to `u64`, `f32`, `f64`, `byte` and `char` also exist |
| `any` or `dyn` | don't check |
| `void`, `never` | gives nothing; never returns |
| `[int]`, `(int, str)`, `map<str, int>` | containers |
| `str?` | or null |
| `fn(int) -> str` | a function |
| `Point` | your own struct, class, enum or trait |
| `_` | work it out |

Functions and types can take type parameters, with a trait as a bound:
`fn first<T>(xs: [T]) -> T`, `fn show<T: Greets>(x: T)`.

`where` adds a condition that is checked while the program runs:

```xs
fn pick(i: int where i >= 0) { i }
try { pick(-1) } catch e { println("refused") } -- refused
```

`xs --strict` insists on annotations everywhere; `xs --lenient` turns these
errors into warnings. `x is int` tests a type, and `x as str` converts.

## Generators

`fn*` makes a function that hands out values one at a time, and waits in
between.

```xs
fn* fib() {
    var (a, b) = (0, 1)
    loop {
        yield a
        (a, b) = (b, a + b)
    }
}
for n in fib() {
    if n > 20 { break }
    print(n, "")
}
println()
-- > 0 1 1 2 3 5 8 13
let g = fib()
g.next()
println(g.next())                -- {value: 1, done: false}
```

They work in `for`, spreads and comprehensions. Don't spread an endless one.
One you stop reading stays where it was, so a `defer` or `with` in it never
gets to finish.

## Concurrency

`spawn` starts a block on its own thread and gives you a task. `await` waits
for the value, and raises the error if it failed.

```xs
import time
let slow = spawn {
    time.sleep(0.01)
    21 * 2
}
println("meanwhile")             -- meanwhile
println(await slow)              -- 42
let bad = spawn { throw "oops" }
try { await bad } catch e { println("caught", e) } -- caught oops
let tasks = [spawn { i * i } for i in 0..4]
println([await t for t in tasks]) -- [0, 1, 4, 9]
```

Threads take turns running XS code, so spawning speeds up *waiting* (network,
files, sleeping), not arithmetic. A turn lasts until something waits, so a loop
that only watches a variable for another thread's change needs a
`time.sleep` in it. `spawn` is all most programs need. The `async`,
`thread` and `Promise` modules are there for other styles, and `await` takes
what they give you; only `async.spawn` isn't a thread, and runs its function
to the end first.

Pass data between threads through a channel. A `nursery` waits for everything
spawned inside it, and cancels the rest if one fails.

```xs
let jobs = channel(2)            -- holds 2, then send waits
var done = []
nursery {
    spawn {
        for i in 1..=3 { jobs.send(i) }
        jobs.close()
    }
    spawn {
        loop {
            let (job, ok) = jobs.recv_pair()
            if not ok { break }  -- closed and empty
            done.push(job * 10)
        }
    }
}
println(done)                    -- [10, 20, 30]
```

`ch.recv()` waits for a value, and gives `null` once the channel is closed and
empty. `select([a, b])` gives `{index, value}` for the first with something
ready, or `null`.

An actor keeps state to itself and handles one call at a time:

```xs
actor Account {
    var balance = 0
    fn deposit(n) { balance += n }
    fn total() { balance }
    fn handle(msg) { if msg == "reset" { balance = 0 } }
}
let acc = spawn Account
acc.deposit(50)
println(acc.total())             -- 50
acc ! "reset"                    -- a message, for handle()
println(acc.total())             -- 0
```

`async.all(tasks)` and `async.race(tasks)` wait for every one, or for the first.
`async fn` is a function whose call you `await`; it runs like any other, without
a thread.

```xs
async fn find_user(id) { "user {id}" }
println(await find_user(1))      -- user 1
```

## Effects

An effect is a question a function asks without knowing who answers. The
nearest `handle` answers, and `resume` carries on from where it was asked.

```xs
effect Ask { fn name(prompt) -> str }

fn greet() {
    let who = perform Ask.name("who?")
    return "hello {who}"
}
let said = handle greet() {
    Ask.name(prompt) => resume("Ada")
}
println(said)                    -- hello Ada
```

Use them to swap out input, logging or randomness in a test without passing
things through every function. Effects can take several arguments, and the
nearest `handle` that has an arm for one answers it. An arm that doesn't
`resume` ends the whole `handle` with its own value, like a `catch`, and runs
every `defer` and `finally` on the way out. One that resumes twice runs the rest
twice:

```xs
effect Flip { fn coin() }
let all = handle {
    let a = perform Flip.coin()
    let b = perform Flip.coin()
    "{a}{b}"
} {
    Flip.coin() => [resume("H"), resume("T")]
}
println(all)                     -- [[HH, HT], [TH, TT]]
```

## Reactive values

`bind` keeps a name up to date with an expression.

```xs
var price = 10
var qty = 2
bind total = price * qty
price = 25
println(total)                   -- 50
```

## Durations and schedules

A number with a unit is a duration: `ns` `us` `ms` `s` `m` `h` `d`.

```xs
let t = 1h + 30m                 -- one unit per number
println(t, t.m, 10s / 4s, 90s > 1m) -- 1h30m 90.0 2.5 true
pause 5ms                        -- wait
```

A function can be put on a schedule; the program stays up while one is live.

```xs
var n = 0
@every(5ms)
fn tick() {
    n += 1
    if n == 3 {
        println("three ticks")   -- three ticks
        exit(0)
    }
}
```

`@delayed(1s)` runs once, later. `@cron("0 * * * *")` follows a cron line.
`@watch("file")` runs on changes, `@on_signal("INT")` on a signal, and
`@on_start`, `@on_exit` and `@on_panic` at those moments. `@once` in front
makes a repeating one fire a single time.

## Decorators

These wrap every call to a function:

```xs
@memoize
fn fib(n) { if n < 2 { n } else { fib(n - 1) + fib(n - 2) } }
println(fib(80))                 -- 23416728348467685
```

| | |
|---|---|
| `@memoize` | remember results |
| `@retry(3)` | try again when it throws |
| `@timed` `@trace` | report each call on stderr |
| `@pure` | have the checker refuse side effects |
| `@deprecated("use x")` | warn callers |
| `@test` | mark a test |
| `@scoped let x = ...` | refuse to let a value out of its block |

`@memoize` and `@retry` only accept a pure function, one with no side effects,
because they skip or repeat calls.

## Tags, macros and plugins

A `tag` is a function that takes the block after it. `yield` runs the block.
Use one as a statement or straight after `let x =`.

```xs
tag attempt(times) {
    var left = times
    loop {
        try {
            let r = yield;
            return r
        } catch e {
            left -= 1
            if left == 0 { throw e }
        }
    }
}
var calls = 0
let got = attempt(3) {
    calls += 1
    if calls < 3 { throw "not yet" }
    "worked on try {calls}"
}
println(got)                     -- worked on try 3
```

`macro sq(x) { x * x }` is expanded where it's used, so prefer a function
until you need one.

A plugin changes the language itself for the files that `load` it. It's an xs
file that is handed a `plugin` object:

```xs file polite.xs
plugin.meta = {name: "polite", version: "1.0"}
plugin.runtime.global.set("greet", fn(who) { "good day, {who}" })
plugin.runtime.add_method("str", "softly", fn(self) { self.lower() ++ "..." })
```

```xs
load "polite.xs"
println(greet("Ada"), "HELLO".softly()) -- good day, Ada hello...
```

Plugins can also add syntax, rewrite source and intercept imports:
[PLUGINS.md](https://github.com/xs-lang0/xs/blob/main/PLUGINS.md).

# Building things

## Testing

`xs test` runs every `test_*.xs` and `*_test.xs` file. A file fails if an
assertion does, so a test is just a program:

```xs
fn slug(s) { s.lower().replace(" ", "-") }

@test
fn makes_slugs() {
    assert_eq(slug("Hello World"), "hello-world")
    assert(slug("").is_empty(), "empty stays empty")
}
makes_slugs()
```

`test.assert_throws(fn() { ... })` checks that something fails, and
`test.run({name: fn() { ... }})` runs several, printing how each went.

`dbg(x)` prints `x` to stderr and gives it back, so it fits inside any
expression.

## Common jobs

Files, JSON and the command line:

```xs
import fs
import json
import os

let path = fs.join(fs.temp_dir(), "learn_xs.json")
fs.write(path, json.pretty({name: "Ada", langs: ["xs"]}))
let data = json.parse(fs.read(path))
data.langs.push("sql")
println(data)                    -- {name: Ada, langs: [xs, sql]}
println(fs.exists(path), json.stringify(data)) -- true {"name":"Ada","langs":["xs","sql"]}
fs.remove(path)
println(os.args)                 -- []
```

For a command line with options, say what they are and let `cli` sort them out:

```xs
import cli
cli.option("port", 8080)         -- a default, whose type the value gets too
cli.flag("fast")
cli.positional("file")
let opts = cli.parse(["--port", "90", "a.txt"]) -- normally os.args
println(opts.port, opts.fast, opts.file, opts.args) -- 90 false a.txt [a.txt]
```

An option whose text doesn't fit the default's type stays text, and one you
didn't declare is kept too, so check what matters. `os.args` is what came
after the file name, `os.env("HOME")` reads a variable, `exit(1)` ends
the program with that code, and `input("name? ")` reads a line, or `null` at the end of input.
Run another program with `process.run`:

```xs
import process
let r = process.run("echo hi")
println(r.ok, r.code, r.stdout.trim()) -- true 0 hi
```

Text:

```xs
import re
println(re.find_all("\\d+", "3 cats, 12 dogs")) -- [3, 12]
println(re.groups("(\\w+)@(\\w+)", "ada@home")) -- [ada, home]
println(re.replace_all("\\s+", "a  b   c", " ")) -- a b c
println(/^[a-z]+$/.test("abc"))  -- true
```

Counting and grouping:

```xs
let words = "a b a c a b".split(" ")
var counts = {}
for w in words { counts[w] = (counts[w] ?? 0) + 1 }
println(counts)                  -- {a: 3, b: 2, c: 1}
let top = counts.entries().sort_by((e) => -e.1)
println(top[0])                  -- (a, 3)
println([1, 2, 3, 4].group_by((x) => if x % 2 == 0 { "even" } else { "odd" })) -- {odd: [1, 3], even: [2, 4]}
```

Web requests and servers. A request that fails throws `HttpError`. Over
`https://` the server's certificate has to check out against the system's
trusted roots; `{ca: pem_text}` trusts your own authority instead, and
`{verify: false}` checks nothing. `http.serve` doesn't return, so `spawn` it
to do something else as well; a handler that throws answers 500. It listens
on every interface; a third argument, such as `"127.0.0.1"`, keeps it to this
machine.

```xs check
import http
import json

let page = http.get("https://example.com", {headers: {"Accept": "text/html"}})
println(page.status, page.body.len())
http.post("https://example.com/api", json.stringify({a: 1}))

http.serve(8080, {
    routes: [
        {method: "GET", pattern: "/", handler: fn(req) { {status: 200, body: "home"} }},
        {method: "GET", pattern: "/users/:id", handler: fn(req) {
            return {status: 200, body: "user {req.params.id}"}
        }},
    ],
})
```

## Windows and games

`gfx` opens a window, natively on Windows, Linux and macOS and as a canvas in
the browser.

```xs quiet
import gfx

let win = gfx.window(160, 120, "dot", 4)      -- 160x120, each pixel 4x4
var x = 80.0
while win.open() {
    for ev in win.events() {
        if ev.kind == "key_down" and ev.key == "escape" { win.close() }
    }
    if win.key_down("left")  { x -= 60 * win.delta() }
    if win.key_down("right") { x += 60 * win.delta() }
    win.clear(gfx.rgb(20, 20, 40))
    win.circle(int(x), 60, 8, gfx.ORANGE)
    win.text(4, 4, "score 0", gfx.WHITE)
    win.present()                              -- show it, wait for the next frame
}
```

Draw with `clear` `pixel` `line` `rect` `frame` `circle` `ring` `ellipse`
`triangle` `text` and `draw(image, x, y)`. `gfx.canvas(w, h)` and
`gfx.load("ship.png")` make images, which have `copy` `scaled` `flipped` and
`save`. Read input with `key_down(name)`, `mouse()`, `mouse_down(button)` and
`events()`, whose `kind` is `key_down`, `key_up`, `text`, `mouse_move`,
`mouse_down`, `mouse_up`, `wheel` or `quit`. Set `XS_GFX=headless` to run one
without a screen.

## The `xs` command

| Command | What it does |
|---|---|
| `xs FILE [args]` | run it; `xs run` does the same |
| `xs -e CODE`, `xs repl` | run a line; an interactive prompt |
| `xs check FILE` | report mistakes without running |
| `xs explain S0044` | what an error code means, with examples |
| `xs test [pattern]`, `xs bench [pattern]` | run `test_*.xs`; time `bench_*.xs` |
| `xs fmt [path]`, `xs lint [path]` | format; find style problems. `--check` and `--fix` |
| `xs doc [dir]` | Markdown docs from source |
| `xs new NAME` | start a project: `xs.toml` and `src/main.xs` |
| `xs install [pkg]`, `xs remove PKG`, `xs search WORD`, `xs publish` | packages, from reg.xslang.org |
| `xs build FILE` | compile to bytecode, for `xs run` |
| `xs build --everywhere FILE` | one file that runs on Windows, Linux, macOS and as a web page; `--include` adds data files |
| `xs upgrade`, `xs uninstall` | replace or remove xs itself |
| `xs lsp`, `xs dap` | for editors: language server and debugger |

Flags: `--watch` re-runs on every save. `--strict` and `--lenient` change how
hard types are checked, `--check` only checks, `--optimize` folds constants
first. `--profile` and `--coverage` report where time went and what ran.
`--record FILE` saves a run so that `xs replay FILE` can step through it both
ways, and `--trace` follows where values came from. `--plugin PATH` loads a
native plugin. `--no-color`, `--version`, `--help` and `--eval` are what they
sound like.

## Where programs run

`xs FILE` uses a bytecode VM. `--jit` compiles hot code for x86-64 and ARM
(same results, faster arithmetic), and `--interp` is a slower tree-walker,
used for debugging plugins. `--vm` names the default.

`xs --emit js|c|wasm FILE` turns a program into source or a module that
doesn't need xs. It checks the program first, and stops with one line when it
needs something the target hasn't got: `gfx` and plugins anywhere, an effect
that resumes twice in C, sockets in C and WebAssembly.

In a browser there are no threads or raw sockets, so `spawn` runs its block
to the end before carrying on.

# Looking up

## Operators

From loosest to tightest:

| | |
|---|---|
| `=` `+=` `-=` `*=` `/=` `%=` `**=` `&=` `\|=` `^=` `<<=` `>>=` | assign |
| `\|>` | pipe |
| `??` `..` `..=` | null fallback, ranges |
| `or` `\|\|` | |
| `and` `&&` | |
| `==` `!=` | |
| `<` `>` `<=` `>=` `is` `in` `not in` | |
| `\|` then `^` then `&` then `<<` `>>` | bits; ints only |
| `+` `-` `++` | `++` joins strings and arrays |
| `*` `/` `%` `//` | |
| `**` | power |
| `as` | convert |
| `-` `!` `not` `~` | in front |
| `.` `?.` `[]` `()` `?` | after |

`a <=> b` is -1, 0 or 1. A range right after `in` needs no parentheses.

## Builtins

Always there, no import.

| | |
|---|---|
| Print and read | `println` `print` `eprintln` `eprint` `print_no_nl` `input` `pprint` `dbg` `clear` |
| Convert | `int` `float` `str` `bool` `char` `chr` `ord` `repr` `format` `sprintf` |
| Types | `type` `typeof` `type_of` `is_int` `is_float` `is_str` `is_bool` `is_array` `is_fn` `is_null` |
| Numbers | `abs` `min` `max` `pow` `sqrt` `floor` `ceil` `round` `sum` `log` `sin` `cos` `tan`, and `PI` `E` `INF` `NAN` |
| Collections | `len` `range` `sorted` `reversed` `enumerate` `zip` `map` `filter` `reduce` `flatten` `keys` `values` `entries` `contains` `chars` `bytes` `array` `vec` `copy` `clone` |
| Results | `Ok` `Err` `Some` `None` |
| Concurrency | `channel` `select` |
| Stop or check | `assert` `assert_eq` `panic` `todo` `unreachable` `exit` |

## Methods

| On | |
|---|---|
| Strings | `len` `upper` `lower` `title` `capitalize` `swap_case` `trim` `trim_start` `trim_end` `trim_left` `trim_right` `ltrim` `rtrim` `split` `split_at` `lines` `chars` `to_chars` `graphemes` `char_len` `bytes` `to_bytes` `byte_len` `bytes_len` `contains` `starts_with` `startswith` `ends_with` `endswith` `find` `rfind` `index_of` `last_index_of` `count` `replace` `replace_all` `replace_first` `replace_one` `slice` `substring` `substr` `char_at` `repeat` `reverse` `center` `pad_left` `pad_start` `lpad` `pad_right` `pad_end` `rpad` `remove_prefix` `remove_suffix` `truncate` `join` (on the separator) `to_upper` `to_lower` `parse_int` `to_int` `as_int` `parse_float` `to_float` `as_float` `is_empty` `is_digit` `is_alpha` `is_alnum` `is_numeric` `is_upper` `is_lower` `is_space` `is_whitespace` `is_ascii` |
| Arrays, changing them | `push` `push_back` `push_front` `prepend` `pop` `pop_back` `pop_front` `insert` `remove` `extend` `sort` `reverse` |
| Arrays, one answer | `len` `size` `first` `head` `last` `get` `sum` `sum_by` `avg` `product` `min` `min_by` `max` `max_by` `count` `count_by` `frequencies` `contains` `index_of` `find` `find_index` `any` `all` `is_empty` `join` `reduce` `fold` (start value first) |
| Arrays, a new one | `map` `filter` `flat_map` `sorted` `sort_by` `reversed` `slice` `take` `take_while` `drop` `drop_while` `skip` `tail` `init` `concat` `flatten` `flat` `unique` `dedup` `zip` `zip_with` `pairwise` `enumerate` `chunk` `chunks` `windows` `cycle` `rotate` `partition` `group_by` `scan` `step` `stride` `intersperse` `copy` `clone`; `to_map` from pairs, `from_chars` to a string |
| Arrays, just looping | `each` `for_each` |
| Maps | `get` `get_or` `set` `has` `has_key` `contains_key` `delete` `remove` `keys` `values` `entries` `items` `to_pairs` `len` `merge` `map` `filter` `is_empty` `clear` |
| Numbers | `abs` `floor` `ceil` `round` `clamp` `is_even` `is_odd` `to_str` `as_str` `to_char` `to_bin` `to_oct` |
| Ranges | `start` `end` `len` `contains` |
| `Ok` `Err` `Some` | `is_ok` `is_err` `is_some` `is_none` `unwrap` `unwrap_or` `unwrap_or_else` `unwrap_err` `expect` `map` `map_err` `and_then` `or_else` `ok` `err` |
| Regexes | `test` `match` `replace` `source` |
| Channels | `send` `recv` `try_recv` `recv_pair` `len` `cap` `is_empty` `is_full` `is_closed` `close` |
| `collections.Set` | `add` `remove` `has` `union` `intersection` `difference` `len` `is_empty` `to_array` `clear` |
| `Stack` `Deque` `PriorityQueue` | `push` `pop` `peek` `len`; a deque has both ends: `push_back` `push_front` `pop_back` `pop_front` `front` `back` |
| `Counter` | `get` `most_common` `total` `keys` `values` |
| Generators | `next` `to_list` |
| Anything | `to_string` `is_a` |

## Modules

Everything in each one. `import` the name first.

| Module | |
|---|---|
| `math` | `sqrt` `cbrt` `pow` `exp` `expm1` `log` `log2` `log10` `log1p` `sin` `cos` `tan` `asin` `acos` `atan` `atan2` `sinh` `cosh` `tanh` `asinh` `acosh` `atanh` `hypot` `floor` `ceil` `round` `trunc` `abs` `sign` `copysign` `min` `max` `clamp` `lerp` `sum` `prod` `mean` `gcd` `lcm` `factorial` `comb` `perm` `fmod` `modf` `frexp` `ldexp` `degrees` `radians` `isclose` `is_nan` `isnan` `is_inf` `isinf` `erf` `erfc` `gamma` `lgamma`, and `PI` `E` `TAU` `INF` `NAN` (or `pi` `e` `tau` `inf` `nan`) |
| `string` | `words` `camel_to_snake` `snake_to_camel` `escape_html` `is_numeric` `levenshtein` `similarity` `truncate` `pad_left` `pad_right` `center` `repeat` `chars` `bytes` |
| `re` | patterns are strings: `test` `is_match` `match` `search` `find_all` `findall` `groups` `replace` `replace_all` `split` |
| `fmt` | `comma` `filesize` `ordinal` `pluralize` `number` `hex` `bin` `oct` `pad` `pad_left` `pad_right` `center` `sprintf` |
| `random` | `int(lo, hi)` includes both ends; `float` `bool` `choice` `choices` `sample` `shuffle` `shuffled` `uniform` `gauss` `bytes` `hex_str`; `seed(n)` makes the same numbers come out every run |
| `time` | seconds: `now` `sleep` `clock` `monotonic` `stopwatch` (then `.elapsed()`); finer: `now_ms` `millis` `now_ns` `sleep_ms`; dates: `date` `format` `parse` `to_iso` `from_iso` `year` `month` `day` `hour` `minute` `second` |
| `fs` | `read` `read_lines` `read_bytes` `write` `write_bytes` `append` `exists` `is_file` `is_dir` `size` `stat` `copy` `rename` `remove` `mkdir` `mkdir_p` `rmdir` `list` `ls` `walk` `glob` `join` `basename` `dirname` `ext` `abs` `realpath` `readlink` `symlink` `chmod` `temp_dir` `temp_file` `watch`; big files: `read_stream` `write_stream` then `stream_read` `stream_read_bytes` `stream_read_line` `stream_read_all` `stream_write` `stream_flush` `stream_close` |
| `io` | standard input: `read_line` `stdin_read` `stdin_lines` `stdin_readline` `stdin_read_n` `wait_for_key` `get_key_nowait`; output: `stdout` `stderr` (each with `write` and `flush`); and older names for what `fs` does: `read_file` `write_file` `append_file` `read_lines` `write_lines` `read_bytes` `write_bytes` `read_json` `write_json` `exists` `file_exists` `size` `file_size` `file_info` `is_file` `is_dir` `delete_file` `copy_file` `move_file` `rename_file` `symlink` `make_dir` `list_dir` `glob` `temp_file` `temp_dir` |
| `os` | `args` `env` `getenv` `setenv` `hasenv` `environ` `platform` `sep` `cwd` `chdir` `home` `tempdir` `cpu_count` `pid` `ppid` `exit`, and `mkdir` `rmdir` `remove` `rename` `exists` `is_file` `is_dir` `list_dir` `glob` |
| `path` | `join` `basename` `dirname` `ext` `stem` `sep` |
| `process` | `run` `spawn` `exec` `exit` `pid` `cwd` `env` `on_signal` |
| `cli` | `parse` `flag` `option` `positional` |
| `json` | `parse` `stringify` `pretty` `valid` `parse_safe` (null when it's bad), and `decode` `encode` `loads` `dumps` |
| `csv` | `parse` `stringify` `parse_with_headers` `stringify_with_headers` |
| `toml` | `parse` |
| `msgpack` | `encode` `decode` `encode_stream` `decode_stream` `pack_int` `pack_float` `pack_str` `size` `roundtrip` `benchmark` |
| `url` | `parse` `encode` `decode` `encode_query` `parse_query` |
| `base64` | `encode` `decode` |
| `encode` | `base64_encode` `base64_decode` `hex_encode` `hex_decode` `url_encode` `url_decode` |
| `hash` | `sha256` `md5` |
| `crypto` | `sha256` `sha1` `md5` `hash` `hmac_sha256` `hkdf` `pbkdf2` `aes_encrypt` `aes_decrypt` `random_bytes` `random_int` `uuid4` `constant_time_eq` `hex_encode` `hex_decode` `base64_encode` `base64_decode` |
| `uuid` | `v4` `is_valid` |
| `http` | `get` `post` `put` `patch` `delete` `request` `serve` |
| `net` | `tcp_connect` `tcp_listen` `send` `recv` `close` `udp_bind` `udp_send` `udp_recv` `resolve` `set_timeout` `set_nodelay` `http` `http_get` `http_post` `url_parse` |
| `collections` | `Set` `Stack` `Deque` `PriorityQueue` (highest number first) `OrderedMap` `Counter`; plain arrays and maps from `set` `deque` `counter` |
| `db` | tables in memory, with a little SQL: `open`, `exec(db, sql)` for `CREATE TABLE` `INSERT` `DELETE` `DROP TABLE`, `query(db, sql)` for `SELECT cols FROM t WHERE col = x`, `close` |
| `gfx` | `window` `canvas` `load` `rgb` `rgba` `hex` `text_size` `backend`, and the colours `BLACK` `WHITE` `GRAY` `RED` `GREEN` `BLUE` `YELLOW` `CYAN` `MAGENTA` `ORANGE` `CLEAR` |
| `log` | to stderr: `debug` `info` `warn` `error` `fatal` `set_level` |
| `tracing` | `debug` `info` `warn` `error` `trace` `event` `with_span` `start_span` `end_span` `set_level` `get_level` `add_sink` `console_sink` `json_sink` `json_sink_path` `remove_sinks` |
| `test` | `assert` `assert_eq` `assert_ne` `assert_gt` `assert_lt` `assert_close` `assert_throws` `run` `summary` |
| `async` | `channel` `select` `sleep` `spawn` `all` `race` `resolve` `reject` |
| `Promise` | `resolve` `reject` `all` `all_settled` `any` `race` `state` `value` `new` `then` `catch_err` `finally_do` `sleep` `timeout` `drain` |
| `thread` | `spawn` `join` `mutex` `sleep` `id` `cpu_count` |
| `buf` | `new` `len` `to_hex` `to_str` `write_str` `write_u8` `write_u16` `write_u32` `write_u64` `read_u8` `read_u16` `read_u32` `read_u64` |
| `reflect` | `type_of` `fields` `methods` `is_instance` |
| `ffi` | call C libraries: `load` `sym` `call` `close` `typeof` |
| `gc` | `collect` `stats` `enable` `disable` `freeze` `tracked` `set_threshold` |

```xs
import collections
let seen = collections.Set([1, 2, 2])
seen.add(3)
println(seen.has(3), seen.len(), seen.to_array()) -- true 3 [1, 2, 3]
let q = collections.PriorityQueue()
q.push("later", 1)
q.push("now", 9)
println(q.pop(), q.len())        -- now 1
```

## Keywords

Taught above: `let` `var` `const` `fn` `return` `if` `else` `elif` `for` `in`
`while` `loop` `break` `continue` `match` `struct` `impl` `static` `self`
`enum` `trait` `class` `super` `type` `is` `as` `and` `or` `not` `true`
`false` `null` `try` `catch` `finally` `throw` `defer` `panic` `assert`
`import` `from` `use` `export` `module` `yield` `spawn` `async` `await`
`nursery` `actor` `effect` `perform` `handle` `resume` `bind` `pause` `tag`
`macro` `load`.

The rest: `do { ... }` is a block used as a value. `with x as y { ... }` gives
`x` a name for a block and calls its `close()`, if it has one, however the block
ends. `del x` forgets a
variable. `unsafe { ... }` is a note to the reader. `pub`, `mut` and `when`
are reserved and do nothing useful; use `export` and `var`, and an `if` guard
in a `match`.

## Rough edges

Things that don't work as you'd expect in this version. What's fixed leaves
the list.

With `--interp`, an arm stops at its first `resume` unless it resumes more than
once, so `resume(x) + 1` gives what `resume(x)` does. The default is right.

What `--emit` writes does what `xs` does, or `--emit` stops with a line saying
what it can't take. Very deep recursion runs out of stack sooner there, and
programs from `--emit c` and `--emit wasm` free no memory until they end.
