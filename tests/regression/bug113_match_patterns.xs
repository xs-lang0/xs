-- skip-emit: all (the transpilers don't lower all of this yet, see STATUS.md)
-- patterns inside patterns, and patterns on values of another type

fn kind(v) {
    match v {
        ["list"] | []          => "list"
        [1, 2] | [3, 4]        => "pair"
        (1, _) | (_, 1)        => "has a one"
        [(a, b), [c]]          => "nested {a} {b} {c}"
        "http://" ++ host      => "link {host}"
        /^(yes|no)$/           => "answer"
        /on|off/               => "switch"
        {at: [x, y]}           => "at {x} {y}"
        {name: "z" ++ rest}    => "z {rest}"
        n @ 10..=20            => "teen {n}"
        _                      => "other"
    }
}

assert_eq(kind(["list"]), "list")
assert_eq(kind([]), "list")
assert_eq(kind([1, 2]), "pair")
assert_eq(kind([3, 4]), "pair")
assert_eq(kind([3, 2]), "other")
assert_eq(kind([9, 2]), "other")
assert_eq(kind((1, 5)), "has a one")
assert_eq(kind((5, 1)), "has a one")
assert_eq(kind((5, 5)), "other")
assert_eq(kind([(1, 2), [3]]), "nested 1 2 3")
assert_eq(kind([2, "z"]), "other")
assert_eq(kind([2, "z"]), "other")
assert_eq(kind("http://xs"), "link xs")
assert_eq(kind("yes"), "answer")
assert_eq(kind("off"), "switch")
assert_eq(kind("offer"), "other")
assert_eq(kind({at: [1, 2]}), "at 1 2")
assert_eq(kind({at: 3}), "other")
assert_eq(kind({name: "zed"}), "z ed")
assert_eq(kind(15), "teen 15")
assert_eq(kind(25), "other")
assert_eq(kind(null), "other")
assert_eq(kind(2.5), "other")

-- the alternatives bind the same names
enum Shape { Circle(r), Square(s), Rect(w, h), Dot }
fn size(s) {
    match s {
        Shape::Circle(n) | Shape::Square(n) => n
        Shape::Rect(n, 1) | Shape::Rect(1, n) => n
        Shape::Rect(w, h) if w == h => w * 100
        Shape::Rect(w, h) => w * h
        Shape::Dot => 0
    }
}
assert_eq([size(Shape::Circle(3)), size(Shape::Square(4))], [3, 4])
assert_eq([size(Shape::Rect(7, 1)), size(Shape::Rect(1, 8))], [7, 8])
assert_eq([size(Shape::Rect(2, 2)), size(Shape::Rect(2, 3)), size(Shape::Dot)], [200, 6, 0])

-- a name bound by one arm isn't seen by the next
let x = 1
let got = match 5 {
    [x] => x
    _   => x + 1
}
assert_eq(got, 2)

-- Ok and Err are all a Result can be, Some and None all an option can be
fn name(r) {
    match r {
        Ok(v)  => "ok {v}"
        Err(e) => "err {e}"
    }
}
assert_eq([name(Ok(1)), name(Err("no"))], ["ok 1", "err no"])

println("match patterns: ok")
