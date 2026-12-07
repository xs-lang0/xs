-- bug084: with --jit, a compiled function that threw, where the throw was
-- caught by a function further down that was itself running on the VM
-- under compiled code, ended the whole program silently: the compiled
-- frame reported itself gone and that was taken as a fatal error, even
-- though the catch was already running. Hidden until top-level code that
-- calls such things started compiling.

tag retry(n) {
    var attempts = 0
    loop {
        try {
            let result = yield;
            return result
        } catch e {
            attempts = attempts + 1
            if attempts >= n { throw "failed" }
        }
    }
}

let box = #{"c": 0}
retry(3) {
    box["c"] = box["c"] + 1
    if box["c"] < 3 { throw "not yet" }
}
assert_eq(box["c"], 3)

fn guard(g) {
    try {
        return g()
    } catch e {
        return "caught {e}"
    }
}
fn boom() { throw "x" }
var out = []
for i in 0..3 { out.push(guard(boom)) }
assert_eq(out, ["caught x", "caught x", "caught x"])

println("bug084: ok")
