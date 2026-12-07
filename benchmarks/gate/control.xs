enum Shape { Circle(r), Rect(w, h), Dot }
fn area(s) {
    match s {
        Circle(r) => 3 * r * r,
        Rect(w, h) => w * h,
        _ => 0,
    }
}
fn shapes(n) {
    var total = 0
    for i in 0..n {
        let s = if i % 3 == 0 { Shape::Circle(i % 10) } else if i % 3 == 1 { Shape::Rect(i % 5, 2) } else { Shape::Dot }
        total = total + area(s)
    }
    return total
}
fn safe_div(a, b) {
    try {
        return a / b
    } catch e {
        return -1
    }
}
fn checked(n) {
    if n % 2 == 1 { return Err("odd") }
    return Ok(n / 2)
}
fn halves(n) {
    let h = checked(n)?
    return Ok(h)
}
println(shapes(10000))
var s = 0
for i in 0..3000 { s = s + safe_div(i, i % 4) }
println(s)
var oks = 0
for i in 0..5000 {
    if halves(i).is_ok() { oks += 1 }
}
println(oks)
