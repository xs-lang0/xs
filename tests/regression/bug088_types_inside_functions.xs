-- bug088: a struct, class or enum declared inside a function or a block
-- didn't compile under --emit c and lost its methods under --emit wasm.

fn with_struct(n) {
    struct P { v }
    impl P { fn twice(self) { self.v * 2 } }
    let p = P { v: n }
    return p.twice()
}
assert_eq(with_struct(21), 42)
assert_eq(with_struct(1), 2)

fn with_class() {
    class Q {
        v = 1
        fn get(self) { self.v + 4 }
    }
    return Q().get()
}
assert_eq(with_class(), 5)

fn with_enum(n) {
    enum E { A, B(x) }
    let e = if n > 0 { E::B(n) } else { E::A }
    match e {
        E::B(x) => x,
        _ => 0,
    }
}
assert_eq(with_enum(3), 3)
assert_eq(with_enum(0), 0)

if true {
    struct Z { a }
    impl Z { fn get(self) { self.a } }
    assert_eq(Z { a: 5 }.get(), 5)
}

println("bug088: ok")
