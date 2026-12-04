-- bug067: top-level fns are hoisted, so code above a declaration can
-- call it. The interpreter always did this; the VM (and the JIT on top
-- of it) bound each fn only when execution reached it, so calling one
-- early failed with "call on non-callable".

fn first() {
    return second() + 1
}

let early = first()
assert_eq(early, 3)

-- used in an initializer before its declaration
let doubled = double(21)
assert_eq(doubled, 42)

-- mutual recursion where the second fn comes later
assert(is_even(10), "10 is even")
assert(!is_even(7), "7 is odd")

-- overloads by arity, all declared below their first use
assert_eq(area(2), 12)
assert_eq(area(2, 3), 6)

-- a later `let` with the same name still wins once it runs
assert_eq(shadowed(), "fn")
let shadowed_after = "let"
assert_eq(shadowed_after, "let")

-- hoisted fns see top-level variables declared above them...
var counter = 0
bump()
bump()
assert_eq(counter, 2)

-- ...and below them, once the declaration has run
let limit = 5
assert_eq(under_limit(3), true)

-- a match arm binding a name before the top-level `let` of the same
-- name doesn't take over the variable
let resp = #{"code": 404}
let msg = match resp {
    #{"code": code} => "got {code}"
}
let code = 7
assert_eq(code, 7)
assert_eq(msg, "got 404")
assert_eq(read_code(), 7)

fn second() { return 2 }
fn double(x) { return x * 2 }
fn is_even(n) { if n == 0 { return true } return is_odd(n - 1) }
fn is_odd(n) { if n == 0 { return false } return is_even(n - 1) }
fn area(r) { return 3 * r * r }
fn area(w, h) { return w * h }
fn shadowed() { return "fn" }
fn bump() { counter = counter + 1 }
fn under_limit(n) { return n < limit }
fn read_code() { return code }

println("bug067: ok")
