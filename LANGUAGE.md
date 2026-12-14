# XS Language Reference

Reference for the XS programming language. Covers syntax, semantics, the standard library, and the corners. The implementation is the source of truth; if a detail here disagrees with the running compiler, the compiler wins.

> **Notation:** Examples use `-- output` comments to show what a line prints.

---

## Comments

```xs
-- line comment (everything after -- is ignored)

{- block comment (nestable: {- inner -} works fine) -}

#!/usr/bin/env xs   -- shebang line, silently ignored by the interpreter
```

Block comments nest properly, so you can comment out code that already has block comments in it.

---

## Statement Separators

Newlines and semicolons both separate statements.

```xs
let a = 1
let b = 2

let x = 10; let y = 20; let z = x + y

-- semicolons inside blocks
if true { let p = 1; let q = 2 }

-- extra semicolons are fine
let val = 42;;;
```

---

## Variables

```xs
let x = 42          -- immutable binding
var y = "hello"     -- mutable binding (can reassign)
const MAX = 100     -- constant (same as let at runtime, signals intent)

-- with type annotations
let count: int = 42
var name: str = "XS"
```

`let` bindings cannot be reassigned: that's a runtime error. `var` bindings can be reassigned with `=`.

`const` is identical to `let` at runtime.

### Reactive Bindings

`bind` creates a variable that automatically recomputes when its dependencies change.

```xs
var price = 10
var qty = 3
bind total = price * qty
println(total)                   -- 30

price = 20
println(total)                   -- 60 (auto-updated)

qty = 5
println(total)                   -- 100

-- bindings can depend on other bindings (cascading)
bind doubled = total * 2
println(doubled)                 -- 200

price = 1
println(total)                   -- 5
println(doubled)                 -- 10

-- works with strings too
var name = "world"
bind greeting = "hello " ++ name
println(greeting)                -- hello world
name = "xs"
println(greeting)                -- hello xs
```

`bind` tracks which variables are read when the expression is first evaluated. When any of those variables are reassigned, the binding automatically recomputes. Cascading works: if binding A depends on binding B, and B's dependency changes, both B and A update in order.

It works the same on the interpreter, the VM and the JIT, and in what
`--emit` writes.

### Contracts (where clauses)

Add `where` after a type annotation to enforce a condition on the value. The condition is checked at runtime.

```xs
let age: int where age > 0 and age < 150 = 25
let name: str where name.len() > 0 = "xs"
let score: int where score >= 0 and score <= 100 = 85
```

If the condition fails, a catchable error is thrown:

```xs
try {
    let bad: int where bad > 100 = 5
} catch e {
    println(e)                   -- contract violation
}
```

Contracts work on function parameters too:

```xs
fn divide(a: int, b: int where b != 0) {
    return a / b
}

println(divide(10, 2))           -- 5
divide(10, 0)                    -- throws: contract violation
```

Contracts are gradual: no `where` clause means no checking. Add them where you want enforcement. They're checked at runtime in the interpreter. In the VM and transpilers, contracts on function params are not yet enforced (variables are).

### Destructuring

```xs
-- array destructuring
let [a, b, c] = [1, 2, 3]
println(a)               -- 1

-- tuple destructuring
let (x, y) = (10, 20)
println(x)               -- 10

-- nested tuple destructuring
let (a, (b, c)) = (1, (2, 3))
println(c)               -- 3

-- struct destructuring
struct Point { x, y }
let Point { x: px, y: py } = Point { x: 100, y: 200 }
println(px)              -- 100
```

Array destructuring requires an exact length match.

---

## Data Types

| Type | Literal | Example |
|------|---------|---------|
| Integer (i64) | decimal, hex, binary, octal | `42`, `0xFF`, `0b1010`, `0o77` |
| Float (f64) | decimal, scientific | `3.14`, `1e10`, `2.5e-3` |
| Boolean | `true`, `false` | `true` |
| String | double/single quoted | `"hello"`, `'world'` |
| Null | `null` | `null` |
| Array | brackets | `[1, 2, 3]` |
| Tuple | parentheses | `(1, "a", true)` |
| Map | hash-braces | `#{"key": "value"}` |
| Range | dots | `0..10`, `1..=5` |
| Regex | forward slashes | `/[0-9]+/` |
| Function | `fn` keyword | `fn(x) { x + 1 }` |

```xs
println(type(42))        -- int
println(type(3.14))      -- float
println(type("hi"))      -- str
println(type(true))      -- bool
println(type(null))      -- null
println(type([]))        -- array
println(type(#{}))       -- map
println(type((1, 2)))    -- tuple
println(type(0..5))      -- range
println(type(/abc/))     -- re
```

---

## Numeric Literals

```xs
42                  -- decimal integer
0xFF                -- hexadecimal (255)
0b1010              -- binary (10)
0o17                -- octal (15)
1_000_000           -- underscores as separators (1000000)

3.14                -- float
1e3                 -- scientific notation (1000.0)
2.5e-3              -- 0.0025
```

Integers are signed 64-bit (`int64_t`). On overflow, they automatically promote to arbitrary-precision bigints:

```xs
let max = 9223372036854775807   -- 2^63 - 1
println(max + 1)                -- 9223372036854775808 (bigint)
println(2 ** 100)               -- 1267650600228229401496703205376
```

Floats are IEEE 754 double-precision. Bigints support all arithmetic operators and mix freely with regular ints.

---

## Strings

Both single and double quotes create strings. They're identical: both support interpolation and escape sequences.

```xs
let s = "hello world"
let s2 = 'also a string'
```

### Interpolation

Expressions inside `{braces}` are evaluated and embedded.

```xs
let name = "XS"
println("Hello, {name}!")         -- Hello, XS!
println("{1 + 2} is three")       -- 3 is three
println("{name} has {len(name)} chars")  -- XS has 2 chars

-- escape the brace to get a literal {
println("\{not interpolated}")    -- {not interpolated}
```

### Format Specs

After the expression, an optional `:spec` controls how the value
is rendered. Spec syntax follows Python's mini-language:
`{value:[fill][align][sign][#][0][width][,][.prec][type]}`.

```xs
let pi = 3.14159
println("{pi:.2}")                -- 3.14
println("{pi:8.2}")               -- "    3.14"
println("{pi:<8.2}")              -- "3.14    "
println("{pi:^8.2}")              -- "  3.14  "
println("{pi:.2%}")               -- 314.16%
println("{pi:+.1f}")              -- +3.1

let n = 1234567
println("{n:,}")                  -- 1,234,567
println("{255:x}")                -- ff
println("{255:#X}")               -- 0XFF
println("{8:b}")                  -- 1000
println("{8:o}")                  -- 10
println("{3.9:d}")                -- 3

-- scientific and general notation, as C's printf
println("{n:.2e}")                -- 1.23e+06
println("{n:g}")                  -- 1.23457e+06
println("{0.5:g}")                -- 0.5

-- Fill char before the alignment marker
println("{42:0>5}")               -- 00042
```

The types are `f` (fixed), `e` / `E` (scientific), `g` / `G` (the shorter
of the two, without trailing zeros), `%`, `d`, `x` / `X`, `b` and `o`. A
precision with no type means fixed for a number and a maximum length for
anything else. Float output is exact on every backend, past any width.

### Escape Sequences

| Escape | Character |
|--------|-----------|
| `\n` | Newline |
| `\t` | Tab |
| `\r` | Carriage return |
| `\\` | Backslash |
| `\"` | Double quote |
| `\'` | Single quote |
| `\0` | Null byte |
| `\a` | Bell |
| `\b` | Backspace |
| `\f` | Form feed |
| `\v` | Vertical tab |
| `\e` | ESC (0x1B) |
| `\{` | Literal `{` (suppresses interpolation) |

Any other `\x` passes through unchanged.

### Triple-Quoted Strings

Multi-line strings with automatic indentation handling.

```xs
let text = """
    line one
    line two
"""
println(text.contains("\n"))     -- true
```

Triple-quoted strings still support interpolation. Use `r"""..."""` for raw triple-quoted.

### Raw Strings

No escape processing, no interpolation.

```xs
let pattern = r"\d+\.\d+"
println(pattern)                 -- \d+\.\d+

let x = 42
let raw = r"no {x} here \n raw"
println(raw)                     -- no {x} here \n raw
```

### Color Strings

Embed ANSI terminal colors at parse time. Format: `c"style;style;...;text"`: the last segment is the text, everything before it is styling.

```xs
let err = c"bold;red;Error!"
let ok  = c"green;Success"
println(err)                     -- prints "Error!" in bold red
```

A reset sequence is appended automatically.

**Available styles:**

| Category | Values |
|----------|--------|
| Attributes | `bold`, `dim`, `italic`, `underline`, `blink`, `reverse`, `hidden`, `strikethrough` |
| Foreground | `black`, `red`, `green`, `yellow`, `blue`, `magenta`, `cyan`, `white` |
| Bright FG | `bright_black`, `bright_red`, `bright_green`, `bright_yellow`, `bright_blue`, `bright_magenta`, `bright_cyan`, `bright_white` |
| Background | `bg_black`, `bg_red`, `bg_green`, `bg_yellow`, `bg_blue`, `bg_magenta`, `bg_cyan`, `bg_white` |
| Bright BG | `bg_bright_black`, `bg_bright_red`, etc. |
| 256-color | `fg256,N`, `bg256,N` (N = 0-255) |
| Truecolor | `rgb,R,G,B`, `bgrgb,R,G,B` |

Color strings support interpolation in the text part: `c"bold;x = {x}"`.

### String Concatenation

```xs
"hello" ++ " world"              -- "hello world"
"a" ++ "b" ++ "c"               -- "abc"
```

Strings concatenate with either `++` or `+`; `++` is the canonical
form so it's clear at the call site that the operands are strings.
With a string (or a char) on one side, `++` turns the other side into
text; it also joins two arrays or two maps. Anything else, such as
`1 ++ 2` or `[1] ++ 2`, is a type mismatch error.

---

## String Methods

```xs
-- case conversion (Unicode letters too: "été".upper() is "ÉTÉ")
"hello".upper()                  -- "HELLO"
"HELLO".lower()                  -- "hello"
"hello world".title()            -- "Hello World"
"hello".capitalize()             -- "Hello"

-- trimming
"  hi  ".trim()                  -- "hi"
"  hi".trim_start()              -- "hi"
"hi  ".trim_end()                -- "hi"

-- searching
"hello world".contains("world")  -- true
"hello".starts_with("hel")       -- true
"hello".ends_with("llo")         -- true
"hello".find("ll")               -- 2  (index, or -1)
"hello".rfind("l")               -- 3  (last occurrence)
"hi hi hi".count("hi")           -- 3
"hello".index_of("ll")           -- 2  (alias for find)

-- transformations
"a,b,c".split(",")               -- ["a", "b", "c"]
"hello".replace("l", "r")        -- "herro"
"hello".chars()                  -- ["h", "e", "l", "l", "o"]
"hello".len()                    -- 5
"ha".repeat(3)                   -- "hahaha"
"hello".slice(1, 3)              -- "el"
"hello".reverse()                -- "olleh"
"ab".bytes()                     -- [97, 98]
"one\ntwo".lines()               -- ["one", "two"]

-- padding
"hi".pad_left(5, ".")            -- "...hi"
"hi".pad_right(5, ".")           -- "hi..."
"hi".center(6, ".")              -- "..hi.."

-- prefix/suffix removal
"hello".remove_prefix("hel")     -- "lo"
"hello".remove_suffix("llo")     -- "he"

-- classification
"42".is_digit()                  -- true
"abc".is_alpha()                 -- true
"abc123".is_alnum()              -- true
"ABC".is_upper()                 -- true
"abc".is_lower()                 -- true
"   ".is_space()                 -- true (alias: is_whitespace)
"".is_empty()                    -- true

-- case-flipping
"Hello".swap_case()              -- "hELLO"

-- parsing
"42".parse_int()                 -- 42
"3.14".parse_float()             -- 3.14
"FF".parse_int(16)               -- 255

-- splitting
"hello".split_at(2)              -- ("he", "llo")
"hello".char_at(1)               -- "e"

-- truncation (total length including suffix)
"long text".truncate(7, "...")   -- "long..."
"long text".truncate(4)          -- "l..."

-- joining (called on the separator)
",".join(["a", "b", "c"])        -- "a,b,c"
```

**`.len()` counts codepoints.** For raw byte length use `.bytes().len()`; for ASCII the two are equal.

**String indexing (`s[i]`)** returns a one-byte string. `.bytes()` and `s[i]` work in bytes; `.len()`, `.chars()`, `.char_at()`, a `for` loop over a string, `[...s]` and a comprehension over one all work in codepoints, so `for c in "héy"` gives `"h"`, `"é"`, `"y"`. Negative indices count from the end. Out-of-bounds returns `null`.

`.upper()` and `.lower()` map every character with a simple one-to-one case mapping; a letter whose uppercase is two letters (`ß`) stays as it is.

**Method aliases:**
- `.find()` / `.index_of()`
- `.trim_start()` / `.ltrim()`
- `.trim_end()` / `.rtrim()`
- `.pad_left()` / `.lpad()` / `.pad_start()`
- `.pad_right()` / `.rpad()` / `.pad_end()`
- `.parse_int()` / `.to_int()` / `.as_int()`

---

## Arrays

```xs
var arr = [1, 2, 3, 4, 5]

-- access
arr[0]                           -- 1
arr[-1]                          -- 5 (negative indexing)
arr[100]                         -- IndexError: out of bounds
arr.get(100)                     -- null (explicit nullable lookup)
arr.get(100, "missing")          -- "missing" (default fallback)

-- mutating methods (change the array itself)
arr.push(6)                      -- append element (returns null)
arr.pop()                        -- remove and return last element
arr.extend([7, 8])               -- append every element of another array (returns null)
arr.reverse()                    -- reverse in place, and return the array
arr.sort()                       -- sort in place (ascending), and return the array
arr.sort(fn(a, b) { a - b })    -- sort with comparator

-- non-mutating methods (return new values)
arr.len()                        -- length
arr.first()                      -- first element or null
arr.last()                       -- last element or null
arr.is_empty()                   -- true if length is 0
arr.contains(3)                  -- true
arr.index_of(3)                  -- index or -1
arr.join(", ")                   -- "1, 2, 3, 4, 5"
arr.slice(1, 3)                  -- [2, 3]
arr.reversed()                   -- new reversed array
arr.sorted()                     -- new sorted array
arr.sort_by(fn(x) { -x })       -- new array sorted by key function
arr.flatten()                    -- flatten one level
arr.zip([10, 20, 30])            -- [(1, 10), (2, 20), (3, 30)]
arr.enumerate()                  -- [(0, 1), (1, 2), (2, 3), ...]
arr.step(2)                      -- every n-th element (alias: stride)
[1, 1, 2, 1].dedup()             -- [1, 2, 1] (drops repeats that follow each other)
arr.partition(fn(x) { x > 2 })   -- ([3, 4, 5], [1, 2]): a tuple, matches first

-- higher-order methods
arr.map(fn(x) { x * 2 })
arr.filter(fn(x) { x > 2 })
arr.reduce(fn(acc, x) { acc + x }, 0)   -- reduce(fn, init)
arr.fold(0, fn(acc, x) { acc + x })     -- fold(init, fn)
arr.find(fn(x) { x > 3 })       -- first match or null
arr.any(fn(x) { x > 4 })        -- true if any element matches
arr.all(fn(x) { x > 0 })        -- true if all elements match

-- aggregates
arr.sum()                        -- sum of numbers
arr.min()                        -- minimum value
arr.max()                        -- maximum value

-- repeat syntax
let zeros = [0; 10]              -- [0, 0, 0, 0, 0, 0, 0, 0, 0, 0]
let row = [false; len(grid[0])]  -- the count can be any int expression
-- the value is evaluated once and every slot holds it, so [[]; 3] is
-- three references to one array; build nested rows in a loop instead

-- spread
let combined = [...arr, 6, 7, 8]
```

**`reduce` vs `fold`:** Same operation, different argument order. `reduce(fn, init)` puts the function first; `fold(init, fn)` puts the initial value first.

**Mutating vs non-mutating:** `.reverse()` and `.sort()` change the array and also return it, so `arr.sort().first()` reads naturally; `.reversed()` and `.sorted()` leave it alone and return a new array.

---

## Tuples

```xs
let t = (1, "hello", true)
t.0                              -- 1
t.1                              -- "hello"
t.2                              -- true
len(t)                           -- 3
```

Tuples are immutable fixed-size sequences. Access elements with `.0`, `.1`, etc.

---

## Maps

```xs
var m = #{"name": "Alice", "age": 30}

-- access
m["name"]                        -- "Alice"
m["new_key"] = 42                -- set new key

-- methods
m.keys()                         -- ["name", "age"]
m.values()                       -- ["Alice", 30]
m.entries()                      -- [("name", "Alice"), ("age", 30)]
m.len()                          -- 2
m.has("name")                    -- true
m.get("name", "default")         -- "Alice" (with fallback)
m.set("key", "val")              -- set entry, returns null
m.delete("key")                  -- remove entry
m.merge(other_map)               -- merge (right side wins on key conflict)

-- spread
let m2 = #{...m, "extra": true}
```

Map literals use `#{}`: the `#` distinguishes them from blocks, and can be left out where a block couldn't be meant, as in `{name: "Alice"}`. Keys are strings: `{1: "a"}` and `m[1] = "a"` both make the key `"1"`, which `m[1]` finds.

---

## Ranges

```xs
0..10                            -- exclusive range (0 through 9)
1..=5                            -- inclusive range (1 through 5)

let r = 0..5
println(type(r))                 -- range
println(len(r))                  -- 5

-- iteration
for i in 0..5 { print("{i} ") }  -- 0 1 2 3 4
for i in 1..=3 { print("{i} ") } -- 1 2 3

-- membership test
println(3 in 1..5)               -- true
```

`0..10` does **not** include 10. Use `0..=10` for inclusive.

---

## Regex

Regex is a first-class type (`re`) with literal syntax using forward slashes.

```xs
let pat = /[0-9]+/
println(type(pat))               -- re

-- with type annotation
let digits: re = /[0-9]+/
```

The engine is a Thompson NFA. Beyond POSIX extended syntax it
recognises the common shortcuts `\d`, `\D`, `\s`, `\S`, `\w`, `\W`,
`\b`; non-greedy quantifiers `*?` / `+?` / `??`; non-capturing groups
`(?:...)`; and positive `(?=...)` / negative `(?!...)` lookaheads.

### Regex Methods

```xs
let pat = /[0-9]+/

pat.test("abc123")               -- true (matches anywhere in string)
pat.match("abc123")              -- "123" (first match, or null)
pat.replace("abc123def", "NUM")  -- "abcNUMdef"
pat.source()                     -- "[0-9]+"
```

### Regex in Pattern Matching

Regex literals work as match patterns, testing the value against the pattern:

```xs
fn classify(s) {
    match s {
        /^[0-9]+$/ => "number"
        /^[a-z]+$/ => "lowercase"
        /^[A-Z]+$/ => "uppercase"
        _ => "mixed"
    }
}
```

---

## Operators

### Arithmetic

| Operator | Description | Example |
|----------|-------------|---------|
| `+` | Addition | `3 + 4` → `7` |
| `-` | Subtraction / unary negation | `10 - 3` → `7` |
| `*` | Multiplication | `4 * 5` → `20` |
| `/` | Division (truncates toward zero for ints) | `10 / 3` → `3` |
| `%` | Modulo (sign follows dividend) | `10 % 3` → `1` |
| `**` | Power | `2 ** 10` → `1024` |
| `//` | Floor division (rounds toward negative infinity) | `-7 // 2` → `-4` |

### Comparison

| Operator | Description |
|----------|-------------|
| `==` | Equal |
| `!=` | Not equal |
| `<` | Less than |
| `>` | Greater than |
| `<=` | Less or equal |
| `>=` | Greater or equal |
| `<=>` | Spaceship (three-way: returns -1, 0, or 1) |

```xs
println(5 <=> 3)                 -- 1
println(3 <=> 5)                 -- -1
println(5 <=> 5)                 -- 0
```

### Logical

| Operator | Description |
|----------|-------------|
| `and` / `&&` | Logical AND (short-circuit) |
| `or` / `\|\|` | Logical OR (short-circuit) |
| `not` / `!` | Logical NOT |

Short-circuit: `and` stops if the left side is falsy; `or` stops if the left side is truthy. The result is the last evaluated operand, not necessarily `true`/`false`.

### Bitwise

| Operator | Description | Example |
|----------|-------------|---------|
| `&` | Bitwise AND | `0xFF & 0x0F` → `15` |
| `\|` | Bitwise OR | `0x0F \| 0xF0` → `255` |
| `^` | Bitwise XOR | `0x0F ^ 0xFF` → `240` |
| `~` | Bitwise NOT | `~0xFF` → `-256` |
| `<<` | Left shift | `1 << 3` → `8` |
| `>>` | Right shift | `8 >> 2` → `2` |

Bitwise operators work on ints only. A float, bool, string or `null` operand is a type mismatch rather than a guess, so `0xFF & (4 < 2)` raises instead of quietly treating `false` as `0`; use `and` / `or` for booleans. Shifting by a negative count raises, and a left shift that outgrows 64 bits becomes a big int, the same as overflowing `*`.

### String

| Operator | Description |
|----------|-------------|
| `++` | Concatenation |

### Null Coalesce

```xs
let val = null ?? 42             -- 42
let val2 = 10 ?? 99             -- 10
```

Returns the left side if it's not null, otherwise the right side.

### Pipe

```xs
fn double(x) { x * 2 }
let r = 5 |> double              -- 10
let n = [1, 2, 3] |> len        -- 3

-- chain multiple
let result = 5 |> double |> double  -- 20
```

`x |> f` passes `x` as the first argument to `f`.

### Membership

```xs
println(2 in [1, 2, 3])         -- true
println("a" in #{"a": 1})       -- true (checks keys)
println("ell" in "hello")       -- true (substring check)
println(3 in 1..5)              -- true

println(5 not in [1, 2, 3])     -- true
```

### Type Operators

```xs
-- is: runtime type check
println(42 is int)               -- true
println("hi" is str)             -- true
println(3.14 is float)           -- true
println(42 is float)             -- false

-- as: type cast
println(42 as float)             -- 42.0
println(42 as str)               -- "42"
println("42" as int)             -- 42
```

### Optional Chaining

```xs
let obj = #{"a": #{"b": 42}}
println(obj?.a?.b)               -- 42
println(obj?.x?.y)               -- null (no error)

let x = null
println(x?.foo)                  -- null
```

### Compound Assignment

`x op= v` means exactly `x = x op v`, for every operator: `+=`, `-=`, `*=`, `/=`, `%=`, `**=`, `&=`, `|=`, `^=`, `<<=` and `>>=`. The left side must be a `var` binding, an index or a field.

```xs
var x = 10
x += 5                           -- 15
x -= 3                           -- 12
x *= 2                           -- 24
x /= 4                           -- 6
x %= 4                           -- 2
x **= 3                          -- 8

var items = [1]
items += [2, 3]                  -- [1, 2, 3]
var wait = 2s
wait += 500ms                    -- 2.5s
counts["hits"] += 1
player.score *= 2
```

### Operator Precedence (lowest to highest)

1. `=` `+=` `-=` `*=` `/=` `%=` etc. (assignment)
2. `|>` (pipe)
3. `??` `..` `..=` (null coalesce, range)
4. `||` `or` (logical or)
5. `&&` `and` (logical and)
6. `==` `!=` (equality)
7. `<` `>` `<=` `>=` `is` `in` `not in` (comparison, membership)
8. `|` (bitwise or)
9. `^` (bitwise xor)
10. `&` (bitwise and)
11. `<<` `>>` (bit shift)
12. `+` `-` `++` (add, subtract, string concat)
13. `*` `/` `%` `//` (multiply, divide, modulo, floor div)
14. `**` (power, right-associative)
15. `as` (cast)
16. Unary: `-` `!` `not` `~` (prefix)
17. Postfix: `?.` `.` `[]` `()` (access, call)

`x in v` looks in an array, tuple, string, map (its keys), range or
set; `x in null` is false, and a number, bool or duration on the right
is a type mismatch error.

One exception: a range right after `in` or `not in` is its operand, so
`x in 0..10` tests the range, as it reads.

Code nested deeper than 30000 levels (parentheses, blocks, a run of one
operator) is a parse error rather than a crash. A wasm engine gives
`xs.wasm` far less stack, so there the limit is 1000 levels.

---

## Numeric Behavior

### Integer Division: Truncation Toward Zero

```xs
println(7 / 3)                   -- 2
println((-7) / 3)                -- -2  (toward zero, NOT -3)
println(7 / (-3))                -- -2
```

### Floor Division: Toward Negative Infinity

```xs
println(5 // 2)                  -- 2
println(-7 // 2)                 -- -4
println(7 // -2)                 -- -4
```

### Modulo: Sign Follows Dividend

```xs
println(7 % 3)                   -- 1
println((-7) % 3)                -- -1  (sign follows -7)
println(7 % (-3))                -- 1   (sign follows 7)
```

### Division by Zero

Dividing an int by zero raises a catchable runtime error:

```xs
try { let d = 10 / 0 } catch e { println(e.kind) }   -- "division by zero"
try { let m = 10 % 0 } catch e { println(e.kind) }   -- "modulo by zero"
try { let q = 10 // 0 } catch e { println(e.kind) }  -- "division by zero"
```

Guard the divisor or wrap the operation in `try`/`catch`. Once a float is
involved the arithmetic is IEEE 754's instead, and nothing is raised:

```xs
println(1.0 / 0)                 -- Infinity
println(-1 // 0.0)               -- -Infinity
println(5.0 % 0)                 -- NaN
println(7.5 % 2)                 -- 1.5  (float % is exact, like C's fmod)
```

### Float-to-Integer Conversion

`int(x)` truncates toward zero (not rounding). `floor`, `ceil` and `round` also give ints; `round` goes half away from zero. All four are exact past 64 bits, and NaN or infinity stays a float for the rounding functions (`int()` raises a `TypeError` on them).

```xs
println(int(3.9))                -- 3
println(int(-3.9))               -- -3
println(round(2.5))              -- 3
println(round(-2.5))             -- -3
println(floor(-2.5))             -- -3
println(int(1e20))               -- 100000000000000000000
println(round(2.567, 2))         -- 2.57  (with a digit count it stays a float)
```

### Integer Overflow

Ints are 64-bit, and a result that doesn't fit becomes an arbitrary-precision integer instead of wrapping. It is still an `int` (`type()` says so), every operator works on it, and it turns back into a plain int once it fits again. This holds on every backend, the transpilers included.

```xs
let max = 9223372036854775807    -- 2^63 - 1
println(max + 1)                 -- 9223372036854775808
println(2 ** 100)                -- 1267650600228229401496703205376
println(-(-max - 1))             -- 9223372036854775808
println((2 ** 100) // 3 % 7)     -- 4
println(type(2 ** 100))          -- int
```

---

## Control Flow

### If / Elif / Else

```xs
if x > 0 {
    println("positive")
} elif x < 0 {
    println("negative")
} else {
    println("zero")
}
```

Braces are always required.

`if` works as an expression: it returns the value of the taken branch:

```xs
let sign = if x > 0 { "+" } else { "-" }
```

### While Loop

```xs
var i = 0
while i < 10 {
    println(i)
    i = i + 1
}
```

### For Loop

```xs
-- over array
for x in [1, 2, 3] {
    println(x)
}

-- over range (exclusive)
for i in 0..5 {
    println(i)                   -- 0, 1, 2, 3, 4
}

-- over range (inclusive)
for i in 1..=3 {
    println(i)                   -- 1, 2, 3
}

-- over string characters
for ch in "hello".chars() {
    print(ch)
}

-- over map (iterates keys)
let m = #{"a": 1, "b": 2}
for k in m {
    println("{k}: {m[k]}")
}

-- over map key-value pairs (direct destructuring)
for (k, v) in m {
    println("{k} = {v}")
}

-- .entries() also works
for (k, v) in m.entries() {
    println("{k} = {v}")
}
```

### Loop (Infinite)

```xs
var n = 0
loop {
    n = n + 1
    if n >= 10 { break }
}
```

### Break and Continue

```xs
for i in 0..100 {
    if i % 2 == 0 { continue }  -- skip even numbers
    if i > 20 { break }         -- stop at 20
    println(i)
}
```

### Break with Value

`loop` can return a value via `break`:

```xs
let result = loop {
    break 42
}
println(result)                  -- 42
```

The value can be anything. A bare name after `break` is a label if a loop
around it has that label, and a value otherwise.

### Labeled Loops

Break or continue an outer loop from an inner one.

```xs
outer: for i in range(5) {
    for j in range(5) {
        if i * j == 6 {
            break outer          -- breaks the outer loop
        }
    }
}

outer2: for i in range(3) {
    for j in range(3) {
        if j == 1 { continue outer2 }  -- skips to next i
    }
}
```

---

## Pattern Matching

`match` is an expression: it returns the value of the matched arm.

```xs
let result = match value {
    0 => "zero"
    1 => "one"
    n if n > 100 => "big: {n}"  -- guard clause
    _ => "other"                 -- wildcard
}
```

### Pattern Types

```xs
-- literals
match data {
    42       => "exact int"
    "hello"  => "exact string"
    true     => "boolean"
    null     => "null"
    _        => "wildcard"
}

-- variable binding (captures the value)
match data {
    x => "bound: {x}"
}

-- tuple destructuring
match point {
    (0, 0) => "origin"
    (x, 0) => "on x-axis at {x}"
    (0, y) => "on y-axis at {y}"
    (x, y) => "({x}, {y})"
}

-- struct destructuring
match shape {
    Circle { radius } => "circle r={radius}"
    Rect { w, h }     => "rect {w}x{h}"
}

-- enum destructuring
match result {
    Ok(val)   => "success: {val}"
    Err(msg)  => "error: {msg}"
}

-- or patterns
match ch {
    "a" | "e" | "i" | "o" | "u" => "vowel"
    _ => "consonant"
}

-- range patterns
match age {
    0..18   => "minor"
    18..=65 => "adult"
    _       => "senior"
}

-- slice patterns (arrays)
match arr {
    [first, ..rest] => "head: {first}, rest: {rest}"
    []              => "empty"
}

-- @ capture (bind and test simultaneously)
match value {
    n @ 1..=10 => "small: {n}"
    n          => "other: {n}"
}

-- regex patterns
match input {
    /^[0-9]+$/ => "number"
    /^[a-z]+$/ => "word"
    _          => "other"
}

-- string prefix patterns
match url {
    "https://" ++ rest => "secure: {rest}"
    "http://" ++ rest  => "insecure: {rest}"
    _                  => "unknown protocol"
}
```

A literal or range pattern only takes a value of its own kind. `1` matches
the int `1` but not the float `1.0`, though `1 == 1.0` is true; `0` doesn't
match `null` or `false`; and `2..=5` skips a string or an array instead of
comparing it with the bounds. Write `1.0` (or `1 | 1.0`) to take the float.

The semantic analyzer checks that `match` covers all cases. A wildcard `_` or variable pattern makes a match exhaustive. For enum matches, the checker verifies all variants are covered.

---

## Functions

```xs
-- basic function
fn hello(name) {
    println("Hello, {name}!")
}

-- with return value
fn add(a, b) {
    return a + b
}

-- expression-body shorthand
fn double(x) = x * 2

-- implicit return (last expression in body)
fn square(x) { x * x }

-- with type annotations
fn factorial(n: int) -> int {
    if n <= 1 { return 1 }
    return n * factorial(n - 1)
}

-- lambda / anonymous function
let sq = fn(x) { x * x }

-- arrow lambda
let inc = (x) => x + 1

-- default parameters
fn greet(name, greeting = "hello") {
    return "{greeting}, {name}"
}
println(greet("world"))          -- hello, world
println(greet("world", "hi"))    -- hi, world
println(greet("world", null))    -- null, world: passing null is passing a value
fn span(a, b = a + 1) { [a, b] } -- a default can use the parameters before it
println(span(4))                 -- [4, 5]

-- arguments by name, after any given by position; the ones left out take
-- their defaults. Methods, constructors and functions in modules take them too
println(greet("world", greeting: "hey")) -- hey, world

-- variadic
fn sum(...args) {
    var total = 0
    for a in args { total = total + a }
    return total
}
println(sum(1, 2, 3))           -- 6
println(sum())                   -- 0

-- functions as values
fn apply(f, x) { return f(x) }
println(apply(fn(x) { x * 3 }, 5))  -- 15

-- fn main() is auto-called if defined
fn main() {
    println("entry point")
}
```

**Implicit return** applies to the last expression in the block. For early returns, use `return` explicitly.

A function can't be named after a keyword, since a call like `spawn()`
or `match(x)` would read as the keyword: declaring one is a parse error
that says so. The few keywords that also work as plain names (`type`,
`from`, `as`, `export`, `async`, `pub`, `static`, `self`, `super`) are
fine, and methods can take any keyword, since `obj.spawn()` can't be
mistaken for anything else.

### Function Attributes

Decorate functions with `@` or `#[...]` attributes before the `fn` keyword.

```xs
-- @pure: checked by sema: cannot call println, read_file, sleep, etc.
@pure
fn add(a, b) { return a + b }

-- @test: marks a function as a test case (used by xs test)
@test
fn test_math() {
    assert_eq(1 + 1, 2)
}

-- @deprecated: warns callers at check time
@deprecated("use new_api() instead")
fn old_api() { return 42 }

-- #[...] attribute syntax (equivalent)
#[test]
fn test_strings() {
    assert("hello".len() == 5)
}

#[deprecated("moved to v2")]
fn legacy() { }

-- export: list the names a file exposes to importers (see "Exporting Names")
export { helper }
fn helper() { return 42 }

-- static: in impl blocks, a method that doesn't take self
impl Point {
    static fn origin() {
        return Point { x: 0, y: 0 }
    }
}

-- @[macro]: marks a fn as a procedural macro. the body runs at
-- the call site and returns a transformed value. examples in
-- examples/macros/ (derive_eq, derive_show, sql).
@[macro]
fn show_for(name) {
    return fn(v) { return name + " " + str(v) }
}
```

`@pure` is enforced by the semantic analyzer: calling impure functions (I/O, sleep, exit) inside a `@pure` function is an error.

### Purity inference

Independent of the `@pure` annotation, every function and lambda
also gets a static purity bit inferred during sema. A function is
"pure" when, given the same arguments and immutable free vars, it
always produces the same value with no observable side effects.

```xs
__pure?(fn(x) { x + 1 })            -- true
__pure?(fn() { print("x") })        -- false
__pure?(fn() {                      -- true: local-only mutation
    let arr = []
    arr.push(1); arr.push(2)
    arr
})
__pure?(fn(arr) { arr.push(1) })    -- false: mutates a parameter
__pure?(fn() { time.now() })        -- false: nondeterministic stdlib
```

The analyzer is conservative. It knows the standard library (math,
json, string ops, ... are pure; fs / net / time / random / io are
impure). It tracks transitive calls through a fixpoint, so a fn
that calls only pure fns stays pure, mutual recursion converges,
and a single impure call anywhere in the call tree flips the whole
chain. Anything it can't prove pure is treated as impure.

The bit is exposed at runtime via the `__pure?(f)` builtin. It also
gates the wrapping decorators that depend on referential
transparency: `@memoize` would silently skip side effects on cache
hits, and `@retry` would replay them per attempt, so both refuse an
impure body at decoration time with a `PurityError`.

### `@scoped` bindings

`@scoped` annotates a `let` or `var` whose value must not outlive
the lexical block that introduced it. Run with `--check` or `--strict`
and the semantic analyzer rejects the obvious escape patterns
(returning the binding, storing it in a non-scoped container, capturing
it in a closure that survives the scope). The runtime opts the value
out of cycle detection because refcounting alone suffices once escape
is statically forbidden.

```xs
fn process() {
    @scoped let buf = make_buffer(64 * 1024)
    return buf.checksum()  -- ok: only the scalar checksum escapes
}

fn leak() {
    @scoped let buf = make_buffer(64 * 1024)
    return buf            -- xs --check: error S0042: scoped binding escapes
}
```

### Generic type parameters

Function, struct, and enum declarations take optional `<T, U>` type
parameter lists. Each parameter can carry a variance marker (`+T`
covariant, `-T` contravariant, default invariant) and an optional
trait bound (`T: Show`). `forall<T> body` is also legal as a type
expression for a higher-rank polymorphic value.

```xs
struct Box<+T>  { inner }            -- covariant
struct Sink<-T> { accept }            -- contravariant

fn first<+T>(xs) {
    if len(xs) > 0 { return xs[0] }
    return null
}

fn run(f: forall<T> fn(T) -> T, x) {
    return f(x)
}
```

### Closures

Closures capture variables by reference through an environment chain: a write on either side, inside the closure or in the function that made it, is visible to the other. A closure made inside a loop captures that iteration's variables.

```xs
fn make_counter() {
    var count = 0
    return fn() {
        count = count + 1
        return count
    }
}
let c = make_counter()
println(c())                     -- 1
println(c())                     -- 2
println(c())                     -- 3
```

Nested closures work: each level captures its parent's environment:

```xs
fn outer() {
    var x = 10
    fn middle() {
        var y = 20
        fn inner() { return x + y }
        return inner()
    }
    return middle()
}
println(outer())                 -- 30
```

### Hoisting and Mutual Recursion

Top-level functions are hoisted: they exist before any other code in the file runs, so a call can come above the declaration, and functions can call each other in any order.

```xs
println(is_even(10))             -- true, declared further down

fn is_even(n) {
    if n == 0 { return true }
    return is_odd(n - 1)
}
fn is_odd(n) {
    if n == 0 { return false }
    return is_even(n - 1)
}
```

Variables aren't hoisted. A function can use a top-level variable declared anywhere in the file, but calling it before that declaration has run is an error ("name is not defined").

Because a function is there from the start, a variable declared above it with the same name would replace it before its own line is even reached, so that's an error too (S0043). A variable declared *after* a function of the same name simply shadows it from that point on, as one `let` shadows another.

### Tail Calls

`return f(...)` reuses the current frame when nothing in the function is left to run after the call: it isn't inside a `try`, and the function has no `defer`. Recursion written that way runs in constant stack on the interpreter, the VM and the JIT, and in what `--emit c` writes, so `is_even(1000000)` above is fine. The `--emit js` / `wasm` output makes it an ordinary call, bounded by the target's stack.

### Function Overloading

Multiple functions with the same name are dispatched by argument count at call time.

```xs
fn greet() {
    println("hello, world!")
}

fn greet(name) {
    println("hello, {name}!")
}

fn greet(name, greeting) {
    println("{greeting}, {name}!")
}

greet()                          -- hello, world!
greet("Alice")                   -- hello, Alice!
greet("Bob", "hey")             -- hey, Bob!
```

Overloading works with default parameters and variadic functions. When multiple overloads could match, the first one with an exact arity match wins. If no overload matches the argument count, it's a runtime error.

```xs
fn calc(x) = x * 2
fn calc(x, y) = x + y
fn calc(x, y, z) = x + y + z

println(calc(5))                 -- 10
println(calc(3, 4))              -- 7
println(calc(1, 2, 3))           -- 6
```

---

## Generators

Generator functions use `fn*` and `yield` to produce values lazily.

```xs
fn* count_up(n) {
    var i = 0
    while i < n {
        yield i
        i = i + 1
    }
}

for x in count_up(5) {
    print("{x} ")                -- 0 1 2 3 4
}
```

Generators pause at each `yield` and resume when the next value is requested, so one can be endless: take what you need with `.next()` or `break` out of the loop. They work with `for..in` loops, spreads (`[...g]`), comprehensions and `.collect()`, which run them to the end. A `finally` or `defer` inside a generator runs when the generator does, not when it's made.

Under `xs.wasm --interp` (a tree-walker with no threads to pause one on) a generator's values are worked out in full when it's created, so an endless one doesn't finish there.

---

## Tagged Blocks

Tags are user-defined control structures. Define a tag with `tag name(params) { body }`, then call it with a trailing block: `name(args) { block }`. Inside the tag body, `yield` executes the caller's block and returns its result.

```xs
-- define a tag that runs a block twice
tag twice() {
    yield;
    yield;
}

twice() {
    println("hello!")             -- prints twice
}
```

Tags are useful for wrapping common patterns like retry logic, timing, error suppression, and resource management.

```xs
-- retry a block up to n times

import http

tag retry(n) {
    var attempts = 0
    loop {
        try {
            let result = yield;
            return result
        } catch e {
            attempts = attempts + 1
            if attempts >= n {
                throw "failed after {n} attempts: {e}"
            }
        }
    }
}

retry(3) {
    let resp = http.get("https://flaky-api.com")
    resp["body"]
}
```

```xs
-- measure how long a block takes
tag timed() {
    import time
    let start = time.clock()
    let result = yield;
    println("took {time.clock() - start}s")
    return result
}

timed() {
    heavy_computation()
}
```

```xs
-- provide a fallback if block returns null
tag with_default(fallback) {
    let val = yield;
    if val == null { return fallback }
    return val
}

let config = with_default(#{}) {
    load_config("app.toml")
}
```

Trailing blocks work at both statement level and inside `let`/`var` assignments:

```xs
let result = suppress() {
    might_throw()
}
```

Tags desugar to regular functions with an implicit `__block` parameter. The trailing block `{ ... }` is passed as a zero-argument lambda. `yield` inside the tag body calls that lambda.

---

## Structs

```xs
struct Point { x, y }

-- create an instance
let p = Point { x: 10, y: 20 }
println(p.x)                    -- 10
println(p.y)                    -- 20

-- with type annotations on fields
struct Config {
    host: str,
    port: int,
    debug: bool
}

-- field defaults
struct Options {
    verbose = false,
    retries: int = 3,
    timeout: f64 = 30.0
}
let opts = Options {}               -- all defaults
let opts2 = Options { verbose: true } -- override one

-- derives: auto-implement traits
struct Vec2 { x, y } derives Eq, Hash

-- #[derive(...)] attribute syntax (equivalent)
#[derive(Eq, Hash)]
struct Vec3 { x, y, z }
```

Fields are always named when building a struct. `Point { 10, 20 }` is a parse error, as is `let p = Point { 10 }`, which says so rather than quietly binding `p` to the type and leaving `{ 10 }` as a separate block.

An instance prints with its type and fields in declaration order, and a type itself is a value that prints as `<struct Point>` (`<class Pet>`, `<enum Color>` for the others). Binding a type to another name gives another way to build it:

```xs
let p = Point { y: 2, x: 1 }
println(p)                      -- Point { x: 1, y: 2 }
println(type(p))                -- Point
println(Point)                  -- <struct Point>

let P = Point
println(P { x: 5, y: 6 })       -- Point { x: 5, y: 6 }
```

### Impl Blocks

Add methods to structs with `impl`:

```xs
impl Point {
    fn distance(self) {
        return sqrt(self.x * self.x + self.y * self.y)
    }

    fn translate(self, dx, dy) {
        return Point { x: self.x + dx, y: self.y + dy }
    }
}

let p = Point { x: 3, y: 4 }
println(p.distance())           -- 5
let moved = p.translate(1, 0)
println(moved.x)                -- 4
```

Methods that access instance data take `self` as the first parameter. `self` is not implicit.

### Operator Overloading

Define operators as methods in impl blocks by using the operator as the function name:

```xs
struct Vec2 { x, y }
impl Vec2 {
    fn +(self, other) {
        return Vec2 { x: self.x + other.x, y: self.y + other.y }
    }
    fn *(self, scalar) {
        return Vec2 { x: self.x * scalar, y: self.y * scalar }
    }
}

let a = Vec2 { x: 1, y: 2 }
let b = Vec2 { x: 3, y: 4 }
let c = a + b
println(c.x)                    -- 4
println(c.y)                    -- 6
```

Overloadable operators: `+`, `-`, `*`, `/`, `%`, `==`, `!=`, `<`, `>`, `<=`, `>=`, `++`, `&&`, `||`.
Compound assignment uses them too: `a += b` is `a = a + b`. A type that
defines `==` but not `!=` gets the opposite of its `==` for `!=`; without
either, two values compare field by field. Classes overload the same way,
with the methods in the class body.

### Spread / Update Syntax

Create a new struct based on an existing one, overriding specific fields:

```xs
let p = Point { x: 10, y: 20 }
let p2 = Point { ...p, y: 30 }
println(p2.x)                   -- 10
println(p2.y)                   -- 30
```

### Struct Destructuring

```xs
let Point { x: a, y: b } = Point { x: 100, y: 200 }
println(a)                       -- 100
println(b)                       -- 200
```

---

## Enums

```xs
-- simple enum
enum Color { Red, Green, Blue }
let c = Color::Red
println(c)                       -- Color::Red

-- enum with associated data
enum Shape {
    Circle(radius),
    Rect(w, h),
    Triangle(a, b, c)
}

let s = Shape::Circle(5)
let r = Shape::Rect(3, 4)
```

### Pattern Matching on Enums

```xs
fn describe(shape) {
    return match shape {
        Shape::Circle(r) => "circle r={r}"
        Shape::Rect(w, h) => "rect {w}x{h}"
        Shape::Triangle(a, b, c) => "triangle {a},{b},{c}"
        _ => "unknown"
    }
}

println(describe(Shape::Circle(5)))    -- circle r=5
println(describe(Shape::Rect(3, 4)))   -- rect 3x4
```

---

## Traits

Traits define shared behavior across types.

```xs
trait Describe {
    fn describe(self) -> str
}

struct Dog { name, breed }
struct Car { make, year }

impl Describe for Dog {
    fn describe(self) -> str {
        return "{self.name} the {self.breed}"
    }
}

impl Describe for Car {
    fn describe(self) -> str {
        return "{self.year} {self.make}"
    }
}

let d = Dog { name: "Rex", breed: "Shepherd" }
println(d.describe())           -- Rex the Shepherd
let car = Car { make: "Volvo", year: 2024 }
println(car.describe())         -- 2024 Volvo
```

A type can implement multiple traits:

```xs
trait Area {
    fn area(self) -> f64
}

struct Circle { radius }

impl Describe for Circle {
    fn describe(self) -> str { return "circle r={self.radius}" }
}

impl Area for Circle {
    fn area(self) -> f64 { return 3.14159 * self.radius * self.radius }
}
```

### Default Methods

Traits can provide default implementations. Types only need to override them if they want different behavior.

```xs
trait Greet {
    fn hello(self) -> str {
        return "hello from {self.name}"
    }
    fn goodbye(self) -> str   -- no default, must implement
}

struct Person { name }
impl Greet for Person {
    -- hello() uses the default, only goodbye() is required
    fn goodbye(self) -> str { return "bye from {self.name}" }
}
```

### Super Traits

A trait can require another trait as a prerequisite:

```xs
trait Display {
    fn display(self) -> str
}

trait PrettyPrint: Display {
    fn pretty(self) -> str
}

-- implementing PrettyPrint for a type requires Display to also be implemented
```

### Associated Types

Traits can declare associated type names:

```xs
trait Iterator {
    type Item
    fn next(self) -> Item
}
```

### Trait Checking

The semantic analyzer enforces trait implementations:

- **Missing methods**: if an impl block is missing a required method (one without a default body), that's an error.
- **Parameter count mismatch**: if the impl's method has a different number of params than the trait declares, that's an error.
- **Return type mismatch**: if the trait declares `-> str` and the impl returns `-> int`, that's an error.
- **Orphan rule**: you can only implement a trait if either the trait or the type is defined in the same file. Implementing a foreign trait for a foreign type is an error.

---

## Classes

Classes support constructors, methods, fields with defaults, and single inheritance.

```xs
class Animal {
    name = ""
    sound = "..."

    fn init(self, name) {
        self.name = name
    }

    fn speak(self) {
        return "{self.name} says {self.sound}"
    }
}

let cat = Animal("Cat")
cat.sound = "meow"
println(cat.speak())             -- Cat says meow
```

The constructor method is `init`. Instantiate with `ClassName(args)`; like any
function, `init` can have defaults and take arguments by name. A class without
one takes its fields, in the order they're declared.

### Inheritance

```xs
class Dog : Animal {
    fn init(self, name) {
        super.init(name)
        self.sound = "woof"
    }

    fn fetch(self) {
        return "{self.name} fetches the ball"
    }
}

let d = Dog("Rex")
println(d.speak())               -- Rex says woof
println(d.fetch())               -- Rex fetches the ball
```

Subclasses call `super.init(...)` to initialize parent fields. Methods can be overridden, and an override reaches the one it replaces with `super.method(...)`: `super` is the parent of the class the method is written in, so each level of a longer chain can pass a call on to the next. `.clone()` copies an instance: a new object of the same class whose fields start out with the same values.

### Fields with Defaults

```xs
class Config {
    host = "localhost"
    port = 8080
    debug = false

    fn init(self, host, port) {
        self.host = host
        self.port = port
    }

    fn url(self) { return "{self.host}:{self.port}" }
}

let c = Config("example.com", 443)
println(c.url())                 -- example.com:443
println(c.debug)                 -- false
```

---

## Type System

XS has gradual typing. Code runs fine without any annotations. Add them where you want enforcement: the type checker only kicks in on annotated code and passes through everything else silently.

### Type Annotations

Annotations go after a colon on variables, after parameter names, after `->` for return types, and after struct field names.

```xs
-- variables
let count: int = 42
var name: str = "XS"
const MAX: i64 = 100

-- function parameters and return type
fn add(a: int, b: int) -> int {
    return a + b
}

-- struct fields
struct Config {
    host: str,
    port: int,
    debug: bool
}

-- const with annotation
const PI: f64 = 3.14159
```

### Primitive Types

| Annotation | Description |
|------------|-------------|
| `int` / `i64` | 64-bit signed integer (default integer type) |
| `i8`, `i16`, `i32` | Smaller signed integers |
| `u8`, `u16`, `u32`, `u64` | Unsigned integers |
| `float` / `f64` | 64-bit float (default float type) |
| `f32` | 32-bit float |
| `str` / `string` | String |
| `bool` | Boolean |
| `char` | Character |
| `byte` | Alias for `u8` |
| `re` | Regex |
| `any` / `dyn` | Any type (disables checking) |
| `void` / `unit` | No value |
| `never` | Function that never returns |

Integer annotations are interchangeable for checking purposes: `int`, `i32`, and `i64` all accept integer literals. Same for `float`, `f32`, `f64`.

### Composite Types

```xs
-- array of ints
let nums: [int] = [1, 2, 3]

-- tuple
let pair: (int, str) = (42, "hello")

-- optional (nullable)
let maybe: int? = null
let found: str? = "yes"

-- function type
let transform: fn(int) -> int = fn(x) { x * 2 }

-- generic types
let items: array<int> = [1, 2, 3]
let lookup: map<str, int> = #{"a": 1}

-- nested
let grid: [[int]] = [[1, 2], [3, 4]]
let handlers: [fn(str) -> bool] = []
```

### What Gets Checked

The type checker runs as part of semantic analysis (before execution). It catches:

**Variable assignment mismatches:**
```xs
let x: int = "hello"
-- error[T0001]: type mismatch: expected 'int', got 'str'
--   hint: use int() or float() to convert a string to a number
```

**Function argument types:**
```xs
fn greet(name: str) { println("hi {name}") }
greet(42)
-- error[T0001]: type mismatch: expected 'str', got 'i64'
--   hint: use to_str() to convert a number to a string
```

**Return type mismatches:**
```xs
fn double(x: int) -> int {
    return "oops"
-- error[T0001]: type mismatch: expected 'int', got 'str'
}
```

**Struct field types:**
```xs
struct Point { x: int, y: int }
let p = Point { x: "bad", y: 0 }
-- error[T0001]: type mismatch: expected 'int', got 'str'
```

**Match arm consistency:**
```xs
let r = match x {
    1 => "one"
    2 => 42        -- error: match arm type mismatch
}
```

**Unknown type names:**
```xs
let x: Foo = 42
-- error[T0011]: unknown type 'Foo'
--   hint: check spelling or define a struct/enum named 'Foo'
```

**User-defined types work too**: if you define a struct or enum, it becomes a valid type name:
```xs
struct Point { x: int, y: int }
let p: Point = Point { x: 1, y: 2 }  -- valid
```

### What Doesn't Get Checked

Unannotated code passes through silently. The checker infers types where it can (literals, operators, function calls with known signatures) but never forces you to annotate.

```xs
-- no annotations, no errors, runs fine
let x = 42
let y = x + 1
fn foo(a, b) { return a + b }
```

### Type Checking Modes

```bash
xs script.xs            -- normal: type check annotated code, then run
xs --check script.xs    -- check only, don't execute
xs --strict script.xs   -- require annotations on all variables, params, and return types
xs --lenient script.xs  -- downgrade type errors to warnings
```

**Strict mode** enforces annotations everywhere:
```xs
-- with --strict, this is an error:
let x = 42
-- error[S0010]: missing type annotation for 'x' in strict mode
--   hint: use 'let x: <type> = ...'

-- fix:
let x: int = 42
```

In strict mode, every `let`/`var`/`const`, every function parameter, and every function return type must have an annotation.

### Type Aliases

```xs
type UserId = i64
type Handler = fn(str) -> bool

let id: UserId = 7
println(id is UserId)            -- true
```

An alias is another name for the type, not a new one: a `UserId` is an `i64`
and takes any. It can be used above the line that declares it.

### Generic Type Parameters

Functions can declare type parameters with optional bounds:

```xs
fn identity<T>(x: T) -> T {
    return x
}

fn first<T>(arr: [T]) -> T {
    return arr[0]
}

-- with trait bounds
fn display<T: Describe>(item: T) -> str {
    return item.describe()
}
```

Structs and enums can also have type parameters (parsed but currently erased at runtime: the syntax is accepted for forward compatibility):

```xs
struct Pair<A, B> { first: A, second: B }
enum Option<T> { Some(T), None }
```

### Inferred Placeholder

Use `_` to let the checker infer a type in a position where you'd normally write one:

```xs
let x: _ = 42    -- inferred as int
```

---

## Error Handling

### Try / Catch / Finally

```xs
try {
    throw "something went wrong"
} catch e {
    println("Error: {e}")        -- Error: something went wrong
}

-- throw any value (string, int, map, whatever)
try {
    throw #{"kind": "NotFound", "msg": "missing"}
} catch e {
    println(e["msg"])            -- missing
}

-- finally always runs
try {
    throw "err"
} catch e {
    println("caught")
} finally {
    println("cleanup")           -- always executes
}
```

`finally` runs on every way out of its `try`: falling off the end, `return`,
`break` and `continue` out of a loop around it, and an error the `catch`
throws again (the `finally` runs first, then the error goes on).

### Nested Try/Catch

```xs
try {
    try {
        throw "inner"
    } catch e {
        throw "rethrown: {e}"
    }
} catch e {
    println(e)                   -- rethrown: inner
}
```

### Throw from Functions

Exceptions propagate up the call stack:

```xs
fn divide(a, b) {
    if b == 0 { throw "division by zero" }
    return a / b
}

try {
    divide(10, 0)
} catch e {
    println(e)                   -- division by zero
}
```

### Panic

`panic(msg)` terminates immediately. It is **not catchable** by try/catch.

```xs
panic("fatal: out of memory")
-- prints to stderr: xs: panic: fatal: out of memory
-- exits with code 1
```

### Defer

`defer` schedules a block to run when the enclosing function returns, whether it returns normally, early, or because an exception was thrown. Multiple defers execute in LIFO (last-in, first-out) order.

```xs
fn example() {
    defer { println("third") }
    defer { println("second") }
    defer { println("first") }
    println("body")
}
example()
-- body
-- first
-- second
-- third
```

A deferred block works like a closure: it sees the function's variables as they are when it runs, and a `defer` inside a loop keeps that iteration's values.

```xs
fn example() {
    var status = "starting"
    defer println("finished: {status}")
    for i in 0..2 { defer println("undo step {i}") }
    status = "done"
}
example()
-- undo step 1
-- undo step 0
-- finished: done
```

A `defer` belongs to its function, not to the block it's in: one made inside a `try`, a loop or an `if` still waits for the function to return. When an error leaves a function that a `try` further up catches, that function's defers run on the way out, before the `catch`.

A function's defers run after a `return f(...)` call has finished, and before an error (a `throw` or a runtime error such as dividing by zero) leaves the function, whether something further up catches it or not. A `try` only catches what happens inside it: `try { return f() } catch e { ... }` catches errors from `f`. If the right side of `x = f()` throws, `x` keeps its old value.

### When to Use What

| Mechanism | Catchable? | Use case |
|-----------|------------|----------|
| `throw expr` | Yes | Recoverable errors: bad input, validation, missing data |
| `panic(msg)` | No | Unrecoverable: invariant violations, impossible states |
| `todo(msg?)` | No | Placeholder for unimplemented code |
| `unreachable()` | No | Code that should never execute |

---

## Unsafe Blocks

`unsafe { }` marks a block as unchecked. Currently a parsing/AST annotation: the runtime doesn't restrict anything inside unsafe blocks, but it signals intent to the reader and to future tooling.

```xs
unsafe {
    -- code that does something risky
    let ptr = some_ffi_call()
}
```

---

## Reactive bindings

`bind` declares a name whose value tracks an expression: when any
referenced var changes, the bound name re-evaluates.

```xs
var price = 100
var qty   = 2
bind total = price * qty
println(total)                  -- 200
price = 150
println(total)                  -- 300
```

XS used to ship a separate `signal()` / `derived()` / `subscribe()`
library for the same job; it was cut in 1.2 because `bind` covers
the same use cases with less surface and works on every backend.

---

## Algebraic Effects

Effects let you perform an operation without knowing how it will be handled: the handler decides. Think of it as exceptions you can resume from.

```xs
-- declare an effect
effect Ask {
    fn prompt(msg) -> str
}

-- perform an effect
fn greet() {
    let name = perform Ask.prompt("name?")
    return "Hello, {name}!"
}

-- handle the effect
let result = handle greet() {
    Ask.prompt(msg) => resume("World")
}
println(result)                  -- Hello, World!
```

`resume` returns a value to the `perform` site: execution continues from where it left off. An arm that finishes without resuming ends the whole `handle`, with the arm's value. The functions in between are left as an error would leave them, through their `defer`s, `finally`s and `with`s. Both work from inside a function handed to a method like `map`. The nearest `handle` with an arm for the effect answers it; with none, `perform` raises an `UnhandledEffect` error.

### Effect with Accumulator

```xs
effect Log {
    fn log(msg)
}

var logs = []
handle {
    perform Log.log("first")
    perform Log.log("second")
    perform Log.log("third")
} {
    Log.log(msg) => {
        logs.push(msg)
        resume(null)
    }
}
println(logs)                    -- ["first", "second", "third"]
```

The `handle` form can take a block as the computation (not just a function call).

### Multi-Shot Resume

An arm can call `resume` more than once. Each call runs the rest of the
handle's body with that value and returns what the body ends with; the
arm's own value is what the whole `handle` gives. A `perform` met while
resuming goes to the same handler again, so two choices make four runs:

```xs
effect Choose { fn pick() }

let all = handle {
    let a = perform Choose.pick()
    let b = perform Choose.pick()
    "{a}{b}"
} {
    Choose.pick() => [resume("x"), resume("y")]
}
println(all)                     -- [[xx, xy], [yx, yy]]
```

`resume(v)` reads like a call, so `resume(1) + resume(2)` adds the two
results; `resume v` without parentheses takes the whole expression after it.

A continuation can be resumed any number of times, except in C: `--emit
c` refuses an arm that could do it twice.

An effect the arms don't take goes on to the handles around this one, and
the body gets that handler's answer.

---

## Concurrency

### Spawn

`spawn` runs a block on a real OS thread. The body returns a future
the parent can `await` for the value or hand to a `nursery` for
structured-concurrency cleanup. Bytecode execution is GIL-serialized
so two pure-compute spawns trade off rather than running on different
cores at once, but blocking calls (`time.sleep`, channel `send` / `recv`,
`io` reads) release the GIL so a sibling actually runs while one is
waiting. `xs.wasm` has no threads, so there the block runs to the end
before `spawn` returns; `await` still gives its value or raises its
error.

```xs
var done = false
let t = spawn { done = true }
println(done)                    -- false (spawn runs concurrently)
await t
println(done)                    -- true (worker has finished)

-- await returns the body's value
let result = spawn { 1 + 2 }
println(await result)            -- 3
```

### Async / Await

```xs
async fn compute(x) {
    return x * 2
}

let r = await compute(21)
println(r)                       -- 42

async fn fetch_user(id) {
    return #{"id": id, "name": "User {id}"}
}

let user = await fetch_user(42)
println(user["name"])            -- User 42
```

### Channels

Channels are FIFO message queues. Unbounded by default, or bounded with a capacity. A bounded channel's `send` blocks while the buffer is full.

```xs
-- unbounded channel
let ch = channel()
ch.send("ping")
ch.send("pong")
println(ch.recv())               -- ping
println(ch.recv())               -- pong
println(ch.len())                -- 0
println(ch.is_empty())           -- true

-- bounded channel: send blocks once cap is reached
let bch = channel(2)
bch.send("a")
bch.send("b")
println(bch.is_full())           -- true
println(bch.recv())              -- a
println(bch.is_full())           -- false
```

`close()` marks a channel done. Subsequent `send` raises `ChannelClosed`; `recv` on a drained closed channel returns `null` instead of blocking forever. When the channel itself can carry `null` values, use `recv_pair()` for a Go-style `(value, ok)` tuple where `ok=false` distinguishes "closed" from "received null":

```xs
let ch = channel(2)
ch.send(null)
ch.send("hi")
ch.close()
ch.recv_pair()                    -- (null, true)   -- a real null was sent
ch.recv_pair()                    -- (hi, true)
ch.recv_pair()                    -- (null, false)  -- closed and drained
```

Iterating with `for v in ch` drains the currently-buffered values:

```xs
let q = channel()
q.send(1); q.send(2); q.send(3)
q.close()
var got = []
for v in q { got.push(v) }
println(got)                     -- [1, 2, 3]
println(q.is_closed())           -- true
```

`select([ch1, ch2, ...])` returns `{index, value}` for the first channel with a buffered value (also accepts task futures, returning their `_result`). Returns `null` when nothing is ready -- for blocking semantics, loop until you get a hit:

```xs
let a = channel()
let b = channel()
a.send("hi")
let r = select([a, b])
println(r.index, r.value)        -- 0 hi
```

### Actors

Actors encapsulate state and respond to method calls or raw messages.

```xs
actor BankAccount {
    var balance = 0

    fn deposit(amount) {
        balance = balance + amount
    }

    fn withdraw(amount) {
        if amount > balance { return Err("insufficient funds") }
        balance = balance - amount
        return Ok(balance)
    }

    fn get_balance() { return balance }

    -- handle() processes raw messages sent with !
    fn handle(msg) {
        if msg == "reset" { balance = 0 }
    }
}

let acct = spawn BankAccount
acct.deposit(100)
acct.deposit(50)
println(acct.get_balance())      -- 150

-- send raw message with !
acct ! "reset"
println(acct.get_balance())      -- 0
```

### Nursery (Structured Concurrency)

Nursery blocks wait for all spawned tasks to finish before continuing. No tasks leak out.

```xs
var results = []
nursery {
    spawn { results.push("a") }
    spawn { results.push("b") }
    spawn { results.push("c") }
}
-- all tasks complete before we get here
println(results.sort())          -- ["a", "b", "c"]
```

Nurseries compose with channels for producer/consumer patterns:

```xs
let pipe = channel()
var output = []

nursery {
    spawn {
        for i in 1..=3 { pipe.send(i * 10) }
    }
    spawn {
        for i in 0..3 { output.push(pipe.recv()) }
    }
}
println(output)                  -- [10, 20, 30]
```

When one task in a nursery throws, the surviving siblings get a cooperative cancellation flag. Blocking primitives (`time.sleep`, channel `recv`) check it on resume and raise `Cancelled`, so a sleeping sibling unwinds cleanly instead of finishing its body. The nursery surfaces the original throw, suppressing the cleanup-noise `Cancelled` errors.

---

## Modules and Imports

### Importing Standard Library Modules

```xs
import math
println(math.sqrt(16))           -- 4.0
println(math.PI)                 -- 3.141592653589793

-- with alias
import math as m
println(m.sqrt(16))              -- 4.0

-- selective import
from math import { sqrt, PI }
println(sqrt(25))                -- 5.0
println(PI)                      -- 3.141592653589793
```

`import` takes a standard module, a module declared in the same file or an installed package. A name that is none of these is an error before the program runs (S0044), and so is picking something a module doesn't have once the import is reached. To manage without a module that may be missing, import it inside `try`; the `ImportError` can be caught there.

```xs
var fancy = true
try { import sparkline } catch e { fancy = false }
```

### Importing Files

```xs
-- use "path" imports a file as a module (namespace derived from filename)
use "utils.xs"
println(utils.helper())

-- with alias
use "utils.xs" as u
println(u.helper())

-- selective import
use "utils.xs" { helper, VERSION }
println(helper())
```

For directories, `use "dir/"` imports all `.xs` files in the directory.

### Exporting Names

A file's public surface is whatever its `export { ... }` list names.
Everything else stays file-local. The list goes wherever you want at
the top level of the file (typically last); names can be aliased with
`as` to publish under a different spelling.

```xs
-- math_utils.xs
fn double(x) { return x * 2 }
fn triple(x) { return x * 3 }
fn helper(x) { return x + 1 }          -- not exported
let TAU = 6.2831
let seed = 42                          -- not exported
struct Point { x: int, y: int }

fn rgb_to_hex(r, g, b) { ... }

export { double, triple, TAU, Point, rgb_to_hex as rgbToHex }
```

```xs
use "math_utils.xs"

println(math_utils.double(5))          -- 10
println(math_utils.TAU)                -- 6.2831
println(math_utils.helper)             -- null (not exported)
println(math_utils.rgbToHex(255, 0, 0))-- callable under the alias
println(math_utils.rgb_to_hex)         -- null (alias is the only public name)

let p = math_utils.Point { x: 1, y: 2 } -- an exported struct, built here
println(p.x + p.y)                     -- 3
```

A file with no `export { ... }` list at all falls back to exposing
every top-level binding -- scripts and quick experiments work without
ceremony. Add an export list and strict filtering kicks in.

There is no `pub` modifier and no `@export` decorator. The `export { }`
list is the one and only mechanism for marking a public surface.

### Declaring Modules Inline

```xs
module Utils {
    let factor = 3
    fn triple(x) { return x * factor }
    fn sextuple(x) { return double(triple(x)) }   -- members see each other
    fn double(x) { return x * 2 }
    module text {
        fn shout(s) { return s.upper() }
    }
    struct Pair { a, b }
}
println(Utils.triple(4))         -- 12
println(Utils.sextuple(1))       -- 6
println(Utils.factor)            -- 3
println(Utils.text.shout("hi"))  -- HI
println(Utils.Pair { a: 1, b: 2 }.a)  -- 1
```

Functions inside a module can call each other in any order, like
top-level functions; a module's `let`s are used after they're declared.

---

## List Comprehensions

```xs
let squares = [x * x for x in 0..5]
println(squares)                 -- [0, 1, 4, 9, 16]

let evens = [x for x in 0..10 if x % 2 == 0]
println(evens)                   -- [0, 2, 4, 6, 8]
```

---

## Map Comprehensions

```xs
let sq = #{x: x * x for x in [1, 2, 3]}
println(sq)                      -- {1: 1, 2: 4, 3: 9}

-- with tuple destructuring
let m = #{k: v for (k, v) in #{"a": 1, "b": 2}.entries()}

-- with filter
let even_sq = #{x: x * x for x in [1, 2, 3, 4] if x % 2 == 0}
println(even_sq)                 -- {2: 4, 4: 16}
```

---

## Spread Operator

```xs
-- array spread
let a = [1, 2, 3]
let b = [...a, 4, 5]            -- [1, 2, 3, 4, 5]

-- map spread
let m = #{"a": 1}
let m2 = #{...m, "b": 2}        -- {"a": 1, "b": 2}

-- struct spread (update syntax)
let p = Point { x: 10, y: 20 }
let p2 = Point { ...p, y: 30 }
```

---

## Built-in Functions

### I/O

| Function | Description |
|----------|-------------|
| `println(args...)` | Print the arguments separated by spaces, then a newline |
| `print(args...)` | Print without trailing newline |
| `eprint(args...)` | Print to stderr without newline |
| `eprintln(args...)` | Print to stderr with newline |
| `input(prompt?)` | Read a line from stdin, without its line ending; `null` once input has run out |
| `clear()` | Clear terminal screen |

```xs
let x = 42
println("x = {x}")              -- x = 42
println("hi", "there", x)       -- hi there 42

-- read stdin until it runs out
loop {
    let line = input()
    if line == null { break }
    println(line.upper())
}
```

### Type Checking

| Function | Description |
|----------|-------------|
| `type(val)` | Type name: `"int"`, `"str"`, `"array"`, etc., or the struct, class or enum name (`"Point"`) |
| `typeof(val)` | Alias for `type()` |
| `type_of(val)` | Type name capitalized: `"Int"`, `"Str"`, `"Array"`, etc. |
| `is_null(val)` | Check if null |
| `is_int(val)` | Check if integer |
| `is_float(val)` | Check if float |
| `is_str(val)` | Check if string |
| `is_bool(val)` | Check if boolean |
| `is_array(val)` | Check if array |
| `is_fn(val)` | Check if function |

### Conversion

| Function | Description |
|----------|-------------|
| `int(val)` / `i64(val)` | Convert to integer: floats truncate toward zero, `true`/`false` give 1/0, and strings take what an int literal takes (a sign, `0x` / `0b` / `0o`, blanks around it), growing past 64 bits as needed. Anything else is a `ValueError` (bad string) or `TypeError` |
| `float(val)` / `f64(val)` | Convert to float |
| `str(val)` | Convert to string |
| `bool(val)` | Convert to boolean |
| `chr(n)` | The character with Unicode code point `n`, as a string; not an int is a `TypeError`, outside 0..0x10FFFF a `ValueError` |
| `char(x)` | `chr(x)` for an int; for a string, its first character |
| `ord(ch)` | The code point of a string's (or char's) first character: `ord("é")` is 233 |

```xs
println(int(3.9))                -- 3  (toward zero)
println(int(-3.9))               -- -3
println(int(" 0x1F "))           -- 31
println(int("010"))              -- 10  (decimal; octal is 0o10)
println(chr(65))                 -- A
println(ord("A"))                -- 65
println(str(42))                 -- "42"
println(float(10))               -- 10.0
```

### Math

| Function | Description |
|----------|-------------|
| `abs(x)` | Absolute value |
| `min(a, b)` | Minimum of two values |
| `max(a, b)` | Maximum of two values |
| `pow(base, exp)` | Power |
| `sqrt(x)` | Square root |
| `floor(x)` | Largest int not above `x` |
| `ceil(x)` | Smallest int not below `x` |
| `round(x)` / `round(x, n)` | Nearest int, halves away from zero; with `n`, a float rounded to `n` decimals |
| `log(x)` | Natural logarithm |
| `sin(x)` `cos(x)` `tan(x)` | Trig functions (radians) |

### Collections

| Function | Description |
|----------|-------------|
| `len(val)` | Length of array, string, map, tuple, or range |
| `range(n)` | Create range `0..n` |
| `array()` | Empty array |
| `map()` | Empty map |
| `sorted(x)` / `sorted(x, cmp)` | Sorted copy of an array or tuple, or a string's characters; stable. With `cmp(a, b)`, a negative number (or `true`) puts `a` first |
| `sum(arr)` | Sum of numeric array |
| `enumerate(arr)` | Array of `(index, value)` tuples |
| `zip(a, b)` | Zip two arrays into tuples |
| `flatten(arr)` | Flatten one level |
| `keys(map)` | Map keys as array |
| `values(map)` | Map values as array |
| `entries(map)` | Map entries as `(key, value)` tuples |
| `chars(str)` | String to array of characters |
| `bytes(str)` | String to array of byte values |
| `contains(str, sub)` | Check if string contains substring |

```xs
println(enumerate([10, 20, 30]))  -- [(0, 10), (1, 20), (2, 30)]
println(zip([1, 2], [3, 4]))     -- [(1, 3), (2, 4)]
println(range(5))                -- 0..5
```

### Functional

| Function | Description |
|----------|-------------|
| `map(arr, fn)` | Apply fn to each element |
| `filter(arr, fn)` | Keep elements where fn returns truthy |
| `reduce(arr, fn, init)` | Reduce array to single value |

```xs
println(map([1, 2, 3], fn(x) { x * 2 }))      -- [2, 4, 6]
println(filter([1, 2, 3, 4], fn(x) { x > 2 })) -- [3, 4]
println(reduce([1, 2, 3], fn(a, b) { a + b }, 0))  -- 6
```

### Debugging and Testing

| Function | Description |
|----------|-------------|
| `assert(cond, msg?)` | Assert truthy; panics on failure |
| `assert_eq(a, b)` | Assert `a == b`; shows both values on failure |
| `dbg(val)` | Print `[dbg] <repr>` to stderr, returns `val` |
| `pprint(val)` | Pretty-print with indentation |
| `repr(val)` | Debug string representation |
| `panic(msg)` | Print to stderr and exit (not catchable) |
| `todo(msg?)` | Mark unimplemented; panics |
| `unreachable()` | Mark unreachable; panics if reached |
| `exit(code)` | Exit with given code |

### Copying

| Function | Description |
|----------|-------------|
| `copy(val)` / `clone(val)` | Shallow copy of a value |

### Result / Option

`Ok(v)` and `Err(e)` make results, `Some(v)` an option that holds a value; `None()` is `null`, and a `None` pattern matches `null`.

```xs
println(Ok(42))                  -- Ok(42)
println(Err("bad"))              -- Err(bad)
println(Some(10))                -- Some(10)
println(None())                  -- null
println(type(Ok(1)))             -- Ok

match find(users, id) {
    Some(u) => println(u.name)
    None    => println("no such user")
}
```

Methods (on `null` they treat it as `None`):

| Method | Result |
|--------|--------|
| `is_ok()` `is_err()` `is_some()` `is_none()` | which kind it is |
| `unwrap()` | the value inside `Ok` / `Some`; on `Err` / `None` a `ValueError` |
| `expect(msg)` | like `unwrap`, with `msg` as the error message |
| `unwrap_err()` | the error inside `Err` |
| `unwrap_or(d)` / `unwrap_or_else(f)` | the value, or `d` / `f(err)` |
| `map(f)` / `map_err(f)` | applies `f` to the value / the error, keeps the wrapper |
| `and_then(f)` | `f(value)`, which returns a new result; errors pass through |
| `or_else(f)` | `f(err)` for an `Err`, `f()` for `None`; values pass through |
| `ok()` / `err()` | `Some(value)` / `Some(err)`, or `null` |

The postfix `?` operator unwraps an `Ok`, and on an `Err` returns it from the enclosing function right away (defers still run). It works on any enum with `Ok` / `Err` variants.

```xs
fn parse_port(s) {
    let n = int(s)
    if n < 1 or n > 65535 { return Err("bad port {s}") }
    return Ok(n)
}

fn address(host, port) {
    let p = parse_port(port)?
    return Ok("{host}:{p}")
}

println(address("localhost", "8080"))   -- Ok(localhost:8080)
println(address("localhost", "99999"))  -- Err(bad port 99999)
```

### String Formatting

```xs
-- positional placeholders, with or without a format after the colon
println(format("hello {} you are {}", "world", 42))   -- hello world you are 42
println("{:>6}|{:.2f}".format("ab", 3.14159))         -- "    ab|3.14"
println(r"{1} {0}".format("a", "b"))                  -- b a
```

`s.format(args)` is `format(s, args)`, and `sprintf` is another name for
it. The part after a colon is the same format language as in `"{x:spec}"`.
In a string literal, braces with nothing before the colon (`"{:>6}"`)
and empty ones (`"{}"`) are kept as text for `format` to fill; `"{1}"`
is the number 1, so write those in a raw string.

### Constants

| Name | Value |
|------|-------|
| `PI` | 3.14159265358979... |
| `E` | 2.71828182845904... |
| `INF` | Infinity (float) |
| `NAN` | Not a Number (float) |

### Command-line Arguments

Read positional args via `os.args`. The list excludes the interpreter
path and the script filename:

```xs
import os
-- Run: xs script.xs hello world
println(os.args)                 -- ["hello", "world"]
```

---

## Number Methods

```xs
println((-5).abs())              -- 5
println((7).clamp(0, 5))         -- 5
println((42).to_str())           -- "42"
println((4).is_even())           -- true
println((3).is_odd())            -- true
```

---

## Standard Library Modules

Import with `import <module>` and access via `module.member`.

---

### `math`

**Constants:** `PI` / `pi`, `E` / `e`, `TAU` / `tau`, `INF` / `inf`, `NAN` / `nan`

**Functions:**

| Category | Functions |
|----------|-----------|
| Trig | `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `sinh`, `cosh`, `tanh`, `asinh`, `acosh`, `atanh` |
| Exponents/logs | `sqrt`, `cbrt`, `exp`, `expm1`, `log`, `log2`, `log10`, `log1p` |
| Rounding | `floor`, `ceil`, `round`, `trunc` |
| Utility | `abs`, `pow`, `hypot`, `gcd`, `lcm`, `factorial`, `clamp`, `lerp`, `sign`, `degrees`, `radians`, `fmod`, `modf`, `copysign`, `isclose`, `frexp`, `ldexp` |
| Combinatorial | `comb`, `perm` |
| Predicates | `is_nan`, `is_inf` |
| Aggregate | `prod`, `sum`, `min`, `max`, `mean` |
| Special | `erf`, `erfc`, `gamma`, `lgamma` |

```xs
import math
println(math.sqrt(16))           -- 4.0
println(math.gcd(12, 8))         -- 4
println(math.factorial(5))       -- 120
println(math.clamp(15, 0, 10))   -- 10.0
println(math.sign(-5))           -- -1
println(math.degrees(math.PI))   -- 180.0
println(math.radians(180))       -- 3.141592653589793
println(math.lerp(0, 100, 0.5))  -- 50.0
println(math.hypot(3, 4))        -- 5.0
```

---

### `time`

| Function | Description |
|----------|-------------|
| `now()` | Current Unix time as float (seconds since epoch) |
| `now_ms()` | Current time in milliseconds |
| `clock()` / `monotonic()` | Monotonic clock (for timing) |
| `sleep(secs)` | Sleep for seconds (float OK) |
| `sleep_ms(ms)` | Sleep for milliseconds |
| `millis()` | Current time in milliseconds |
| `stopwatch()` | Returns a stopwatch map with `elapsed()` method |
| `format(t, fmt)` | Format a timestamp as a string |
| `parse(s, fmt)` | Parse a string into a timestamp |
| `year(t)` | Year component of timestamp |
| `month(t)` | Month component |
| `day(t)` | Day component |
| `hour(t)` | Hour component |
| `minute(t)` | Minute component |
| `second(t)` | Second component |

```xs
import time
let t = time.now()
println("epoch: {t}")
time.sleep(0.01)
let sw = time.stopwatch()
-- sw.elapsed() returns seconds since creation
```

---

### `io`

**File operations:**

| Function | Description |
|----------|-------------|
| `read_file(path)` | Read entire file as string |
| `write_file(path, data)` | Write string to file (overwrites) |
| `append_file(path, data)` | Append string to file |
| `read_lines(path)` | Read file as array of lines |
| `write_lines(path, lines)` | Write array of lines to file |
| `read_bytes(path)` | Read file as byte array |
| `write_bytes(path, bytes)` | Write byte array to file |
| `read_json(path)` | Read and parse JSON file |
| `write_json(path, val)` | Serialize and write JSON file |

**File info:**

| Function | Description |
|----------|-------------|
| `exists(path)` / `file_exists(path)` | Check if path exists |
| `size(path)` / `file_size(path)` | File size in bytes |
| `file_info(path)` | Map with file metadata |
| `is_file(path)` | True if path is a regular file |
| `is_dir(path)` | True if path is a directory |

**File manipulation:**

| Function | Description |
|----------|-------------|
| `delete_file(path)` | Delete a file |
| `copy_file(src, dst)` | Copy a file |
| `move_file(src, dst)` | Move a file |
| `rename_file(old, new)` | Rename a file |
| `symlink(target, link)` | Create a symlink |

**Directories:**

| Function | Description |
|----------|-------------|
| `make_dir(path)` | Create directory (recursive) |
| `list_dir(path)` | List directory entries as array |
| `glob(pattern)` | Glob matching |

**Temp files:**

| Function | Description |
|----------|-------------|
| `temp_file()` | Create a temporary file, return path |
| `temp_dir()` | Create a temporary directory, return path |

**Stdin:**

| Function | Description |
|----------|-------------|
| `read_line(prompt?)` | Read a line from stdin (`null` at end of input) |
| `wait_for_key(prompt?)` | Wait for user to press enter |
| `stdin_read()` | Read all of stdin |
| `stdin_readline()` | Read one line from stdin (`null` at end of input) |
| `stdin_read_n(n)` | Read n bytes from stdin |
| `stdin_lines()` | Read all stdin lines as array |

**Sub-modules:** `io.stdout.write(s)`, `io.stdout.writeln(s)`, `io.stdout.flush()`, `io.stderr.write(s)`, `io.stderr.writeln(s)`, `io.stderr.flush()`

```xs
import io
let text = io.read_file("hello.txt")
io.write_file("out.txt", "hello\n")
let lines = io.read_lines("data.txt")
println(io.exists("out.txt"))    -- true
println(io.is_file("out.txt"))   -- true
```

---

### `os`

| Member | Description |
|--------|-------------|
| `platform` | `"linux"`, `"darwin"`, or `"windows"` |
| `sep` | Path separator (`"/"` or `"\\"`) |
| `args` | Command-line arguments array |
| `pid()` | Current process ID |
| `ppid()` | Parent process ID |
| `cwd()` | Current working directory |
| `chdir(path)` | Change working directory |
| `home()` | Home directory path |
| `tempdir()` | Temp directory path |
| `cpu_count()` | Number of CPU cores |
| `exit(code)` | Exit process |
| `mkdir(path)` | Create directory |
| `rmdir(path)` | Remove directory |
| `remove(path)` | Remove file or directory |
| `rename(old, new)` | Rename/move file |
| `exists(path)` | Check if path exists |
| `is_file(path)` | True if regular file |
| `is_dir(path)` | True if directory |
| `list_dir(path)` | List directory contents |
| `glob(pattern)` | Glob matching |
| `env(key)` / `getenv(key)` | Get environment variable |
| `setenv(key, val)` | Set environment variable |
| `hasenv(key)` | Check if env var exists |
| `environ()` | All environment variables as map |

```xs
import os
println(os.platform)             -- linux
println(os.cwd())                -- /home/user
println(os.env("HOME"))          -- /home/user
```

---

### `json`

| Function | Description |
|----------|-------------|
| `parse(str)` | Parse JSON string into XS value (raises `JsonError` on bad input) |
| `parse_safe(str)` | Same as `parse` but returns `null` on bad input instead of raising |
| `stringify(val)` | Serialize XS value to JSON string |
| `pretty(val)` | Serialize with indentation |
| `valid(str)` | Check if string is valid JSON |

```xs
import json
let s = json.stringify(#{"a": 1, "b": [1, 2, 3]})
println(s)                       -- {"a":1,"b":[1,2,3]}
let m = json.parse(s)
println(m["a"])                  -- 1
println(json.valid("[1,2,3]"))   -- true
println(json.parse_safe("xxx"))  -- null (no throw)
```

Numbers go through exactly: a float is written with every digit it
needs to read back the same (`0.30000000000000004`), and ints past 64
bits are written and read as ints.

---

### `string`

| Function | Description |
|----------|-------------|
| `pad_left(s, n, ch?)` | Left-pad string to width n |
| `pad_right(s, n, ch?)` | Right-pad string to width n |
| `center(s, n, ch?)` | Center string to width n |
| `truncate(s, n, suffix?)` | Truncate string to total length n |
| `camel_to_snake(s)` | Convert `helloWorld` to `hello_world` |
| `snake_to_camel(s)` | Convert `hello_world` to `helloWorld` |
| `escape_html(s)` | Escape HTML special characters |
| `is_numeric(s)` | True if string is a valid number |
| `words(s)` | Split string into words |
| `levenshtein(a, b)` | Edit distance between two strings |
| `similarity(a, b)` | Similarity score (0.0 to 1.0) |
| `repeat(s, n)` | Repeat string n times |
| `chars(s)` | String to array of characters |
| `bytes(s)` | String to array of byte values |

```xs
import string
println(string.words("hello world foo"))     -- ["hello", "world", "foo"]
println(string.camel_to_snake("helloWorld")) -- hello_world
println(string.snake_to_camel("hello_world"))-- helloWorld
println(string.levenshtein("kitten", "sitting")) -- 3
println(string.escape_html("<b>hi</b>"))     -- &lt;b&gt;hi&lt;/b&gt;
println(string.is_numeric("3.14"))           -- true
```

---

### `path`

| Member | Description |
|--------|-------------|
| `join(parts...)` | Join path components |
| `basename(p)` | Filename component |
| `dirname(p)` | Directory component |
| `ext(p)` | File extension (e.g. `".txt"`) |
| `stem(p)` | Filename without extension |
| `sep` | Path separator |

```xs
import path
println(path.basename("/foo/bar/baz.txt"))  -- baz.txt
println(path.dirname("/foo/bar/baz.txt"))   -- /foo/bar
println(path.ext("/foo/bar/baz.txt"))       -- .txt
println(path.stem("/foo/bar/baz.txt"))      -- baz
println(path.join("/foo", "bar", "baz"))    -- /foo/bar/baz
```

---

### `re`

| Function | Description |
|----------|-------------|
| `test(pattern, str)` / `is_match(pattern, str)` | True if pattern matches |
| `match(pattern, str)` | Return first match string, or null |
| `find_all(pattern, str)` | Return array of all matches |
| `replace(pattern, str, repl)` | Replace first match |
| `replace_all(pattern, str, repl)` | Replace all matches |
| `split(pattern, str)` | Split string by pattern |
| `groups(pattern, str)` | Return capture groups as array |

```xs
import re
println(re.match("\\d+", "abc 123 def"))      -- 123
println(re.find_all("\\d+", "1 2 3"))          -- ["1", "2", "3"]
println(re.replace("\\d+", "abc 123", "N"))    -- abc N
println(re.replace_all("\\d+", "1 2 3", "N")) -- N N N
println(re.split("\\s+", "a b c"))             -- ["a", "b", "c"]
println(re.test("^\\d+$", "123"))              -- true
```

---

### `random`

| Function | Description |
|----------|-------------|
| `int(min, max)` | Random integer in [min, max] |
| `float()` | Random float in [0.0, 1.0) |
| `bool()` | Random boolean |
| `choice(arr)` | Random element from array |
| `shuffle(arr)` | Shuffled copy of the array |
| `sample(arr, n)` | n random elements without replacement |
| `seed(n)` | Make the numbers that follow the same on every run and every platform |

```xs
import random
println(random.int(1, 10))       -- random int in [1, 10], inclusive on both ends
println(random.float())          -- random float 0.0-1.0 (half-open)
println(random.bool())           -- random boolean
println(random.choice(["a", "b", "c"]))  -- random element
```

Without `seed` the numbers are different each time the program runs.
`random.int(lo, hi)` is **inclusive** on both ends, like `lua` and
`ruby`. Coming from Python's exclusive `randrange`? Pass
`random.int(lo, hi - 1)`.

---

### `hash`

| Function | Description |
|----------|-------------|
| `md5(data)` | MD5 hex digest |
| `sha256(data)` | SHA-256 hex digest |

```xs
import hash
println(hash.sha256("hello"))    -- 2cf24dba5fb0a30e...
println(hash.md5("hello"))       -- 5d41402abc4b2a76...
```

For SHA-1, HMAC-SHA256, HKDF, PBKDF2, and AES, see the `crypto` module below.

---

### `crypto`

| Function | Description |
|----------|-------------|
| `sha256(data)` | SHA-256 hex digest |
| `sha1(data)` | SHA-1 hex digest |
| `md5(data)` | MD5 hex digest |
| `hash(algo, data)` | Generic hash by algorithm name |
| `hmac_sha256(key, data)` | HMAC-SHA256 hex digest |
| `hkdf(key, salt, info, len)` | HKDF key derivation |
| `pbkdf2(pw, salt, iters, len)` | PBKDF2 key derivation |
| `aes_encrypt(key, iv, data)` | AES encryption |
| `aes_decrypt(key, iv, data)` | AES decryption |
| `hex_encode(data)` / `hex_decode(s)` | Hex codec |
| `base64_encode(data)` / `base64_decode(s)` | Base64 codec |
| `random_bytes(n)` | n random bytes |
| `random_int(min, max)` | Random integer |
| `uuid4()` | Generate UUID v4 |
| `constant_time_eq(a, b)` | Timing-safe string comparison |

```xs
import crypto
println(crypto.uuid4())          -- e.g. 8cbe806c-cd27-4d93-afd1-dbfa3f1b4f93
println(crypto.sha256("hi"))
```

---

### `encode`

| Function | Description |
|----------|-------------|
| `base64_encode(data)` | Base64 encode string |
| `base64_decode(data)` | Base64 decode string |
| `hex_encode(data)` | Hex encode string |
| `hex_decode(data)` | Hex decode string |
| `url_encode(s)` | URL-encode a string |
| `url_decode(s)` | URL-decode a string |

```xs
import encode
println(encode.base64_encode("hello"))  -- aGVsbG8=
println(encode.base64_decode("aGVsbG8="))  -- hello
println(encode.hex_encode("AB"))        -- 4142
println(encode.url_encode("a b+c"))     -- a+b%2Bc
```

Note: there's also a standalone `base64` module with `encode()` and `decode()`, and a `uuid` module with `v4()`.

---

### `collections`

| Function | Description |
|----------|-------------|
| `Counter(arr)` | Map of element counts |
| `Stack()` | Stack with `push`, `pop`, `peek`, `is_empty`, `len` |
| `PriorityQueue()` | `push(item, priority)`; `pop` gives the highest priority first |
| `Deque()` | Double-ended queue |
| `Set(arr)` | Set (unique elements) |
| `OrderedMap()` | Map that preserves insertion order |

```xs
import collections

let s = collections.Set([1, 2, 3, 2, 1])
println(s)                       -- set with unique values

let c = collections.Counter(["a", "b", "a", "c", "a"])
println(c["a"])                  -- 3

let stack = collections.Stack()
stack.push(10)
stack.push(20)
println(stack.pop())             -- 20
```

---

### `fmt`

| Function | Description |
|----------|-------------|
| `number(n, decimals)` | Format number with fixed decimal places |
| `hex(n)` | Format integer as hex string (e.g. `"0xff"`) |
| `bin(n)` | Format integer as binary string (e.g. `"0b1010"`) |
| `pad(s, n)` | Pad string to width |
| `comma(n)` | Format number with comma separators |
| `filesize(n)` | Human-readable file size (e.g. `"1.2 MB"`) |
| `ordinal(n)` | Ordinal string (e.g. `"1st"`, `"2nd"`, `"3rd"`) |
| `pluralize(word, n)` | Pluralize word based on count |

```xs
import fmt
println(fmt.hex(255))            -- 0xff
println(fmt.bin(10))             -- 0b1010
println(fmt.comma(1000000))      -- 1,000,000
println(fmt.filesize(1536))      -- 1.5 KB
println(fmt.ordinal(1))          -- 1st
println(fmt.ordinal(11))         -- 11th
println(fmt.number(3.14159, 2))  -- 3.14
```

---

### `log`

| Function | Description |
|----------|-------------|
| `debug(msg)` | Log debug message |
| `info(msg)` | Log info message |
| `warn(msg)` | Log warning message |
| `error(msg)` | Log error message |
| `set_level(level)` | Set minimum log level |

```xs
import log
log.info("server started")
log.warn("disk space low")
log.error("connection failed")
log.set_level("warn")           -- only warn and above
```

---

### `test`

| Function | Description |
|----------|-------------|
| `assert(cond)` | Assert truthy |
| `assert_eq(a, b)` | Assert equal |
| `assert_ne(a, b)` | Assert not equal |
| `assert_throws(fn)` | Assert that calling it throws |
| `run(name, fn)` | Run a named test, true if it passed. A throw fails it |
| `run(map)` | Run each function in a map as a test; returns how many failed |
| `summary()` | Print test results summary |

```xs
import test
test.run("adds correctly", fn() {
    test.assert_eq(1 + 1, 2)
})
test.summary()
```

---

### `csv`

| Function | Description |
|----------|-------------|
| `parse(str)` | Parse CSV string into array of arrays |
| `stringify(rows)` | Serialize array of arrays to CSV string |

```xs
import csv
let rows = csv.parse("a,b,c\n1,2,3")
println(rows[0])                 -- ["a", "b", "c"]
```

---

### `url`

| Function | Description |
|----------|-------------|
| `parse(str)` | Parse URL string into component map |
| `encode(s)` | URL-encode a string |
| `decode(s)` | URL-decode a string |

---

### `reflect`

| Function | Description |
|----------|-------------|
| `type_of(val)` | Type name string |
| `fields(val)` | `{name, value}` for each field of a struct or class instance |
| `methods(val)` | Method names of an instance or a class, inherited ones included |
| `is_instance(val, type)` | Whether a value is of a type, through inheritance and traits too |

---

### `http`

| Function | Description |
|----------|-------------|
| `get(url, opts?)` | GET; the answer is `{status, headers, body}` |
| `post(url, body?, opts?)` | POST a string body; also `put` and `patch` |
| `delete(url, opts?)` | DELETE |
| `request(method, url, opts?)` | Any method, the body in `opts.body`; the answer also has `ok` (a 2xx status) |
| `serve(port, handler, host?)` | Answer requests; see below |

`opts` is a map: `headers` (a map), and for `https://` what to trust. By
default that's the system's root certificates (the Windows store, the
macOS keychain, the distribution's bundle on Linux) plus a copy of
Mozilla's that comes with xs, and a server whose certificate doesn't
check out, or is for another host or has expired, isn't talked to. `ca`
trusts only the PEM certificates in a string instead: a private
authority, or a self-signed server's own certificate. `verify: false`
checks nothing, for testing. For `post`, `put` and `patch`, a map with
none of these keys is taken as the headers themselves.

```xs
import http
import fs

let r = http.get("https://example.com", {headers: {"Accept": "text/html"}})
println(r.status, r.body.len())
http.post("https://example.com/api", "{}", {"Content-Type": "application/json"})
http.get("https://build.internal", {ca: fs.read("internal-ca.pem")})
```

A connection that fails, a certificate that doesn't check out or a URL
that doesn't parse throws `HttpError`, with the reason in its message.
xs speaks TLS 1.0 to 1.2 (BearSSL has no 1.3), which nearly every server
still accepts. `SSL_CERT_FILE` names a PEM file to use in place of the
system's roots, and `SSL_CERT_DIR` adds folders of them;
`XS_TLS_INSECURE=1` turns checking off for the whole program.

`serve(port, handler)` doesn't return. `handler` is a function from a
request `{method, path, query, headers, body}` to a response
`{status?, headers?, body}`, or a router
`{routes: [{method, pattern, handler}], middleware?, not_found?}` where
a pattern can capture `:name` segments into `req.params` and end in `*`.
A handler that throws answers 500. It listens on every interface; `host`,
such as `"127.0.0.1"`, keeps it to this machine.

---

### `net`

| Function | Description |
|----------|-------------|
| `tcp_connect(host, port)` | Open a TCP connection |
| `tcp_listen(port, host?)` | Listen on a TCP port; on every interface, or only `host` ("127.0.0.1" for this machine) |
| `udp_bind(port, host?)` | A UDP socket on a port, with the same `host` |
| `resolve(host)` | DNS lookup |

---

### `async`

| Function | Description |
|----------|-------------|
| `spawn(fn, ...args)` | Run a function now and keep what it returned or threw as a task, for `await` |
| `sleep(secs)` | Sleep |
| `channel()` | Create a channel |
| `select(channels)` | Poll multiple channels, return first ready |
| `all(tasks)` | Wait for all tasks, return results array |
| `race(tasks)` | Return result of first completed task |
| `resolve(val)` | Create already-resolved task |
| `reject(err)` | Create already-rejected task |

---

### `process`

| Function | Description |
|----------|-------------|
| `pid()` | Current process ID |
| `run(cmd)` | Run shell command; returns map with `ok`, `stdout`, `code` |

```xs
import process
let r = process.run("echo hello")
println(r["stdout"])             -- hello
println(r["ok"])                 -- true
println(r["code"])               -- 0
```

---

### `thread`

| Function | Description |
|----------|-------------|
| `spawn(fn)` | Run a function on a thread. `await` takes what this returns, as does `join` |
| `join(task)` | Wait for it: gives what the function returned, or throws what it threw |
| `id()` | Current thread ID |
| `cpu_count()` | Number of CPU cores |
| `sleep(secs)` | Sleep current thread |

---

### `buf`

Growable byte buffer for binary protocols and low-level I/O. Width
suffixes follow the integer size: `u8` is one byte, `u32` four,
`u64` eight. All multi-byte writes are little-endian.

| Function | Description |
|----------|-------------|
| `new(cap)` | Create buffer with initial capacity |
| `write_u8(v)` / `write_u16(v)` / `write_u32(v)` / `write_u64(v)` | Append integer at the configured width |
| `read_u8()` / `read_u16()` / `read_u32()` / `read_u64()` | Read at current cursor |
| `write_str(s)` | Append a string's bytes |
| `to_str()` | Convert buffer to string |
| `to_hex()` | Hex dump of buffer bytes |
| `len()` | Bytes written so far |

---

### `db`

Tables in memory, with a little SQL: `CREATE TABLE`, `INSERT INTO`,
`SELECT` (`*` or columns), `DELETE FROM` and `DROP TABLE`, with
`WHERE column = value` on the two that take one. Rows are maps by column
name; `SELECT *` also has them by position, as `c0`, `c1` and so on. What goes
wrong comes back as a string starting with `error:`.

| Function | Description |
|----------|-------------|
| `open(name)` | A new, empty database |
| `exec(db, sql)` | Run a statement |
| `query(db, sql)` | Run a `SELECT`, return an array of rows |
| `close(db)` | Let go of its tables |

---

### `gc`

Manual control of the garbage collector. Day-to-day code shouldn't
need this; it's here for benchmarks and tight-loop tuning.

| Function | Description |
|----------|-------------|
| `collect()` | Trigger collection |
| `disable()` | Disable automatic collection |
| `enable()` | Re-enable automatic collection |
| `stats()` | Map of collection counters and tracked-object counts |
| `set_threshold(n)` | Allocation threshold that triggers a young-gen collect |

---


### `fs`

Filesystem and path operations. Reads return strings (text mode), `read_bytes` returns a byte array.

| Function | Description |
|----------|-------------|
| `read(path)` | Read whole file as a string |
| `read_bytes(path)` | Read whole file as a byte array |
| `read_lines(path)` | Read file split on `\n` |
| `read_stream(path)` | Open a file for streaming reads; returns a handle for the `stream_*` functions |
| `write(path, str)` | Write string, replacing the file |
| `write_bytes(path, arr)` | Write a byte array |
| `write_stream(path)` | Open (and truncate) a file for streaming writes; returns a handle |
| `stream_read(h, n)` / `stream_read_bytes(h, n)` | Next `n` bytes as a string / byte array, `null` at end of file |
| `stream_read_line(h)` / `stream_read_all(h)` | Next line (no newline) / the rest of the file |
| `stream_write(h, data)` | Write a string or a byte array |
| `stream_flush(h)` / `stream_close(h)` | Flush / close a stream |
| `append(path, str)` | Append to a file |
| `exists(path)` | Whether the path exists |
| `is_file(path)` / `is_dir(path)` | Type checks |
| `size(path)` | File size in bytes |
| `stat(path)` | Map of `size`, `mtime`, `is_dir`, `is_file`, `mode` |
| `remove(path)` | Delete a file |
| `rename(from, to)` | Move / rename |
| `copy(from, to)` | Copy a file |
| `mkdir(path)` / `mkdir_p(path)` | Create directory (the `_p` form creates parents) |
| `rmdir(path)` | Remove an empty directory |
| `list(path)` / `ls(path)` | Direct children of a directory |
| `walk(path)` | Recursive iterator yielding `{path, is_dir, ...}` |
| `glob(pat)` | Expand a glob pattern relative to cwd |
| `chmod(path, mode)` | POSIX mode bits |
| `symlink(target, link)` | Create a symbolic link |
| `readlink(path)` / `realpath(path)` | Resolve symlinks / canonicalise |
| `join(a, b, ...)` | Path join with the platform separator |
| `basename(path)` / `dirname(path)` / `ext(path)` | Path components |
| `abs(path)` | Absolute path |
| `temp_dir()` / `temp_file(prefix?)` | Platform temp locations |
| `watch(path, fn)` | Run `fn(event)` on changes |

```xs
fs.write("/tmp/hi.txt", "hello")
let s = fs.read("/tmp/hi.txt")     -- read; not read_string
let bytes = fs.read_bytes("/tmp/hi.txt")
for line in fs.read_lines("/etc/hosts") { println(line) }
```

---

### `cli`

Command-line argument parsing: say what the program takes, then `parse(args)`
gives a map with a key for each, and `args` for everything that isn't an
option.

| Function | Description |
|----------|-------------|
| `flag(name, help?)` | `--verbose`: true when given, else false |
| `option(name, default?, help?)` | `--port 8080` or `--port=8080`. The value gets the type of the default |
| `positional(name, help?)` | The next argument that isn't an option, or null |
| `parse(args)` | Options that weren't declared are kept too, as `true` or the text after `=`. `--` ends them |

```xs
import cli
cli.flag("verbose")
cli.option("port", 8080)
cli.positional("file")
let opts = cli.parse(argv)
println(opts.port, opts.verbose, opts.file)
```

---

### `ffi`

Foreign function interface for calling functions in shared libraries.
Use sparingly: most needs are covered by stdlib modules already.

| Function | Description |
|----------|-------------|
| `load(path)` | Open a shared library (`.so`/`.dylib`/`.dll`) |
| `sym(lib, name)` | Resolve a symbol from a loaded library |
| `call(sym, ret_type, arg_types, args)` | Invoke a resolved symbol |
| `close(lib)` | Release the library handle |
| `typeof(value)` | FFI type tag for a value |

```xs
import ffi
let lib = ffi.load("libm.so.6")
let cos = ffi.sym(lib, "cos")
println(ffi.call(cos, "double", ["double"], [0.0]))
ffi.close(lib)
```

---

### `gfx`

Windows, drawing and input, in the spirit of pygame. A window is a
canvas you draw on and then `present()`; a loop reads input once a
frame. The same program runs in a native window on Windows (Win32),
Linux (X11) and macOS (Cocoa), in a `<canvas>` in the playground and
in `xs build --everywhere` pages, and with no screen at all. Nothing
is installed or linked for any of them.

```xs
import gfx

let win = gfx.window(160, 120, "dodge", 4)   -- 160x120 pixels, each 4x4 on screen
var x = 80
while win.open() {
    for ev in win.events() {
        if ev.kind == "key_down" and ev.key == "escape" { win.close() }
    }
    if win.key_down("left")  { x -= 2 }
    if win.key_down("right") { x += 2 }
    win.clear(gfx.rgb(20, 20, 40))
    win.rect(x - 8, 100, 16, 8, gfx.ORANGE)
    win.text(4, 4, "fps {win.fps()}")
    win.present()                             -- shows the frame, then waits for the next one (60 a second)
}
```

| Function | Description |
|----------|-------------|
| `window(w, h, title="xs", scale=1)` | Open a window `w` by `h` pixels, each shown `scale` times as big |
| `canvas(w, h)` | An off-screen canvas, see-through to start with |
| `load(path)` | A canvas from a PNG (any kind) or BMP (8, 16, 24 or 32 bit) |
| `rgb(r, g, b)` / `rgba(r, g, b, a)` | A colour from 0-255 channels |
| `hex(s)` | A colour from `"#rgb"`, `"#rrggbb"` or `"#rrggbbaa"` |
| `text_size(s, size=1)` | `(width, height)` that `text` would cover |
| `backend()` | Where windows go: `"win32"`, `"x11"`, `"cocoa"`, `"web"`, `"headless"` or `"none"` |

Colours are plain ints, `0xAARRGGBB`. The module has `BLACK`, `WHITE`,
`GRAY`, `RED`, `GREEN`, `BLUE`, `YELLOW`, `CYAN`, `MAGENTA`, `ORANGE`
and `CLEAR` (fully see-through).

Canvases and windows draw the same way. Shapes blend what they draw
over what's there, so a colour with alpha below 255 lets the pixels
under it show through; `pixel` sets a pixel outright, alpha and all,
so it can also rub one out. Anything off the edge is clipped, and
`get` outside the canvas gives `CLEAR`.

| Method | Description |
|--------|-------------|
| `width()` / `height()` | Size in pixels |
| `clear(color)` | Fill the whole canvas, replacing what's there |
| `pixel(x, y, color)` / `get(x, y)` | Set / read one pixel |
| `line(x0, y0, x1, y1, color)` | A line, both ends included |
| `rect(x, y, w, h, color)` / `frame(x, y, w, h, color)` | A filled / outlined rectangle |
| `circle(x, y, r, color)` / `ring(x, y, r, color)` | A filled / outlined circle |
| `ellipse(x, y, rx, ry, color)` | A filled ellipse |
| `triangle(x0, y0, x1, y1, x2, y2, color)` | A filled triangle; two that share an edge don't overlap |
| `text(x, y, s, color=WHITE, size=1)` | Text in the built-in 5x7 font, `size` times as big |
| `draw(img, x, y)` | Draw another canvas at `x, y`, blending its alpha |
| `draw(img, x, y, sx, sy, sw, sh)` | Draw just the `sw` by `sh` part of `img` at `sx, sy`, for sprite sheets |
| `copy()` | A separate copy |
| `scaled(w, h)` | A copy resized to `w` by `h`, pixels kept square-edged |
| `flipped(horizontal=true)` | A mirrored copy; `false` flips top to bottom |
| `save(path)` | Write a PNG |

Windows add:

| Method | Description |
|--------|-------------|
| `open()` | `false` once the window is closed (by the program or by its close button) |
| `present()` | Show what's been drawn, then wait out the rest of the frame |
| `events()` | Input since the last call, as maps (below) |
| `key_down(name)` | Whether a key is held now |
| `mouse()` | `(x, y)` in canvas pixels |
| `mouse_down(button=1)` | Whether a button is held: 1 left, 2 right, 3 middle |
| `limit(fps=60)` | Frames a second `present` keeps to; 0 for no wait |
| `fps()` / `delta()` / `frames()` / `time()` | Frames last second / seconds since the last frame / frames so far / seconds since opening |
| `title(s)` | Rename the window |
| `close()` | Close it |

Each event has a `kind`: `"key_down"` / `"key_up"` with `key`, `"text"`
with `text` (what a key typed, shift and layout applied),
`"mouse_move"` / `"mouse_down"` / `"mouse_up"` with `x`, `y` and
`button`, `"wheel"` with `dx` and `dy`, and `"quit"` when the window is
asked to close. Keys are named by where they are on the keyboard, the
same everywhere: `"a"` to `"z"`, `"0"` to `"9"`, `"f1"` to `"f12"`,
`"left"`, `"right"`, `"up"`, `"down"`, `"space"`, `"enter"`,
`"escape"`, `"tab"`, `"backspace"`, `"delete"`, `"insert"`, `"home"`,
`"end"`, `"pageup"`, `"pagedown"`, `"shift"`, `"ctrl"`, `"alt"`,
`"meta"`, `"capslock"`, and punctuation as itself (`"-"`, `"="`, `"["`,
`"]"`, `";"`, `"'"`, `","`, `"."`, `"/"`, `"\\"`, `` "`" ``).

A window that can't open (no display, say) throws a `GfxError` that
says why. Set `XS_GFX=headless` to run without a screen instead: the
window works as a canvas, `present` doesn't wait, and no input comes
in. `XS_GFX_FRAMES=n` closes it after `n` frames and `XS_GFX_SHOT=out.png`
saves the last frame, which together make a graphical program
testable from a script. On macOS, windows open from the main thread.

---

## Duration

XS has a first-class `Duration` type. Any number written with a time suffix is a duration; no pragma or import is required:

```xs
let timeout = 5s
let frame   = 200ms
let warmup  = 2m30s
let tick    = 100ns
let micro   = 50us

println(timeout)         -- 5s
println(warmup + 1s)     -- 2m31s
println((1500ms).s)      -- 1.5
```

Supported suffixes: `ns`, `us`, `ms`, `s`, `m`, `h`, `d`. The suffix has to sit immediately after the number (no whitespace) so a bare identifier on the next line stays an identifier. Compound forms like `2m30s` or `1h15m` are also supported.

Internally, every duration is an `int64_t` count of nanoseconds, so the range is around plus or minus 292 years and there's no float drift on arithmetic. Arithmetic mirrors what you'd expect:

| operation               | result        |
|-------------------------|---------------|
| `dur + dur`, `dur - dur`| `Duration`    |
| `dur * scalar`, `scalar * dur`, `dur / scalar` | `Duration` |
| `dur / dur`             | `float` (ratio) |
| `dur < dur`, `dur == dur` | `bool`      |

Comparisons against non-durations are a type error rather than a silent coercion.

The repr picks the largest readable unit and trims trailing zeros, so `1500ns` prints as `1.5us`, `2500ms` prints as `2.5s`, and `90s` prints as `1m30s`. Component accessors (`.ns`, `.us`, `.ms`, `.s`, `.m`, `.h`, `.d`) read the duration in that unit, returning an int for `.ns` and a float for the rest.

```xs
let dt = 750ms
println(dt.ns)            -- 750000000
println(dt.s)             -- 0.75
```

The transpilers carry durations as raw nanosecond counts (numbers in the JS backend, `int64_t` in the C and WASM backends); a richer Duration runtime in those targets is a follow-up.

---

## Decorators

A function declaration can carry one or more decorators. They split
into two categories. Trigger decorators answer "what schedules this
function?" -- the runtime fires the body without a direct caller.
Wrapping decorators answer "what happens around every call?" -- the
bound name resolves to a dispatcher that intercepts the call and
delegates to the original.

### Trigger decorators

```xs
@on_start fn boot() { setup_things() }
@on_exit  fn cleanup() { close_handles() }

@every(1s) fn tick() { metrics.flush() }
@cron("0 * * * *") fn hourly() { rotate_logs() }
@delayed(500ms) fn warmup() { prefetch() }

@watch("./config.toml") fn config_changed() { config.reload() }

@on_signal("INT") fn graceful() { state = "shutting_down" }
@on_panic        fn record() { telemetry.flush() }

@bench   fn bench_sort() { ... }
@example fn example_basic_use() { ... }

@once @every(5s) fn one_shot() { ... }
```

Lifecycle (`@on_start`, `@on_exit`, `@on_panic`) and signal
(`@on_signal`) decorators don't take parameters on the decorated fn.
Schedule decorators (`@every`, `@cron`, `@delayed`, `@watch`) don't
either; they fire without a caller. `@bench` and `@example` are
allowed to take parameters since the runner passes a harness.

`@once` only composes with a repeating trigger (`@every`, `@cron`,
`@on_signal`, `@watch`); attaching it to a one-shot decorator is a
parse error.

The runtime stays alive while any persistent trigger is registered
(`@every`, `@cron`, `@on_signal`, `@watch`). Once all of them have
fired or been quiesced by `@once`, the process exits naturally.
`xs.exit(n)` forces an immediate shutdown and still fires `@on_exit`
handlers.

### Wrapping decorators

```xs
@memoize fn fib(n) {
    if n < 2 { return n }
    return fib(n-1) + fib(n-2)
}

@retry(5) fn fetch(url) { http.get(url) }

@trace fn handle(req) { ... }
@timed fn build_index() { ... }
```

`@memoize` caches results by a string-key derived from the call's
argument values; subsequent calls with equal arguments return the
cached value without re-running the body. Recursive calls hit the
same cache, so `fib(10)` only invokes the body 11 times. The body
must be statically pure (the analyzer described under "Purity
inference" decides), since a memoized impure body would silently
skip its side effects on cache hits. Decorating an impure function
throws `PurityError` at decoration time.

`@retry(n)` runs the body up to `n` attempts, swallowing each thrown
exception and retrying. The first attempt that returns normally
becomes the call's result. If every attempt throws, the final
exception is re-raised so the caller's surrounding `try` (or the
top-level handler) can see it. The default is 3 attempts when the
argument is omitted. The body must also be pure, for the same
replay reason: a non-deterministic body would fire its side effects
once per attempt.

`@trace` prints the call name and arguments before the body runs and
the return value after, both to stderr. `@timed` measures monotonic
wall-clock around the call and prints the elapsed milliseconds.
Both pass arguments through unchanged and return the body's result.
Neither requires purity, since both delegate the call exactly once
and never repeat the body or skip it.

Wrapping decorators compose with each other in declaration order
(outermost first):

```xs
@timed @memoize fn expensive(x) { ... }
```

Here `@memoize` wraps the original fn first, then `@timed` wraps the
memoized dispatcher; the timer measures the cache hit when one
exists. The purity gate applies to the underlying function, not the
intermediate wrapper, so `@trace @memoize fn ...` works as long as
the wrapped fn itself is pure.

---

## Execution Backends

```bash
xs script.xs                     -- bytecode VM (default)
xs --interp script.xs            -- tree-walker (use for plugin debugging)
xs --jit script.xs               -- JIT (x86-64 and aarch64)
xs build script.xs               -- compile to bytecode (.xsc)
xs run script.xsc                -- run compiled bytecode
```

The VM and interpreter produce identical results for correct programs.
The VM is the default because it's a few times faster on every workload
the interpreter handles; the interpreter exists for AST-level
plugin hooks and for debugging the interpreter itself.

The JIT is a single register-allocating tier. Bytecode is lowered to a
small linear IR, per-block liveness is computed, three callee-saved
registers hold vregs via linear-scan allocation, and a per-arch code
generator emits native code with SMI fast paths for integer
arithmetic/compares, an XMM fast path for boxed floats, an inlined
monomorphic `LOAD_GLOBAL` cache, inline closure upvalue access, and a
refcount-pair elimination peephole. Protos that step outside the
supported opcode set drop to the bytecode VM -- there is no
template-JIT middle tier. See STATUS.md for the supported opcodes and
measured numbers.

The `build` command compiles to a `.xsc` file that can be distributed and run without the source.

### WebAssembly (WASM)

XS can be compiled to WebAssembly using wasi-sdk, so the whole runtime runs in the browser or any WASM runtime.

```bash
make wasm    # produces xs.wasm
```

The WASM build includes the VM (the default, as natively), the tree-walker (`--interp`), semantic analysis, type checking, effects, pattern matching, generators, closures, enums, structs, classes, duration literals, temporal primitives, and the JS/C transpiler. Output matches the native binary on the suites that don't require networking, real filesystem access, signals, or native plugins.

Not available in WASM:
- Networking (HTTP, sockets, TLS) - no raw sockets in browser
- File system - uses a custom virtual FS in the browser, not real disk
- Native plugins (.so/.dll) - no dlopen in WASM
- JIT compilation - can't map executable memory (`--jit` runs on the VM)
- Threads - `spawn` runs its block to the end before going on
- REPL - needs terminal stdin
- LSP/DAP - needs stdio/socket communication
- Profiler sampling (SIGPROF) - no signals in WASM
- `input()` - no stdin in browser context

`gfx` windows work there: the playground and `xs build --everywhere`
pages show each one as a `<canvas>` and feed it the page's keyboard and
mouse. An `--everywhere` page needs a browser with WebAssembly JSPI
for it, since the program runs on the page's own thread and has to
let the page paint between frames.

The WASM binary is ~650KB and loads in under a second. It powers the playground at xslang.org/playground.

### Transpilation

```bash
xs --emit js script.xs     # transpile to JavaScript
xs --emit c script.xs      # transpile to C
xs --emit wasm script.xs   # transpile to a standalone WebAssembly module
```

The JS transpiler writes one file with a small runtime in front: functions stay functions, pattern matching becomes if/else chains, and the functions of a program that wait for tasks, channels or effects become generators. The output runs in any browser or Node.js; files, processes and servers need Node. The C output builds with gcc, clang and Microsoft's compiler, and the WebAssembly module runs under any WASI runtime.

All three pass the conformance suite with the interpreter's output. The differences that remain: tail calls are ordinary calls there (see Tail Calls), tasks under `--emit js` take turns, each running until it waits for something, and `gfx` draws through the xs runtime, so a program that imports it is refused with an error saying so; `xs build` packages one with the runtime instead.

---

## CLI Commands

```bash
xs <file.xs>                     -- run a script
xs run <file.xs|file.xsc>        -- run source or compiled bytecode
xs repl                          -- interactive REPL
xs test [pattern]                -- run test files matching pattern
xs check <file.xs>               -- type-check only, no execution
xs build <file.xs> [-o out.xsc]  -- compile to bytecode
xs lint [file|dir] [--fix]       -- lint source files
xs fmt [file|dir] [--check]      -- format source (--check to just verify)
xs doc [dir]                     -- generate documentation
xs transpile --target <js|c|wasm32|wasi> <file.xs>
xs new <name>                    -- scaffold a new project
xs lsp [-s <lsp.xs>]             -- start LSP server
xs dap                           -- start DAP debug server
xs replay <trace.xst>            -- replay a recorded execution trace
```

**Flags:**

| Flag | Description |
|------|-------------|
| `--vm` | Use bytecode VM backend |
| `--jit` | Use JIT backend |
| `--check` | Type-check without running |
| `--strict` | Require type annotations everywhere |
| `--lenient` | Skip some static checks |
| `--optimize` | Enable optimizations |
| `--watch` | Re-run on file changes |
| `--no-color` | Disable colored output |
| `-e <code>` | Evaluate code inline |
| `--emit <bytecode\|ast\|ir\|js\|c\|wasm>` | Print intermediate form |
| `--record <file.xst>` | Record execution trace |
| `--trace-deep` | Serialize complex values as JSON in traces |
| `--plugin <path>` | Load a plugin |
| `--sandbox` | Run in sandboxed mode |

```bash
# quick inline eval
xs -e 'println("hello")'

# check types without running
xs --check mycode.xs

# compile and run
xs build mycode.xs -o mycode.xsc
xs run mycode.xsc

# transpile to JS
xs transpile --target js mycode.xs

# watch mode
xs --watch script.xs
```
