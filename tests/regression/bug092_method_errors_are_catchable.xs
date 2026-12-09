-- bug092: in the interpreter a method call on null quietly gave null,
-- an error raised while dispatching a method couldn't be caught, and a
-- method nothing defines fell back to a global function of that name,
-- called without the receiver (so null.len() was 0).

fn kind(f) {
    try { f(); return "none" } catch e { return "caught" }
}
assert_eq(kind(|| null.foo()), "caught")
assert_eq(kind(|| null.len()), "caught")
assert_eq(kind(|| 5.nope()), "caught")
fn double(x) { return x * 2 }
assert_eq(kind(|| 3.double()), "caught")

let x = null
assert_eq(x.is_none(), true)
assert_eq(x.unwrap_or(4), 4)
assert_eq(x?.foo, null)
println("ok")
