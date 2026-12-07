fn sum_to(n) {
    var s = 0
    var i = 0
    while i < n {
        s = s + i * 3 - (i % 7)
        i = i + 1
    }
    return s
}
fn for_range(n) {
    var s = 0
    for i in 0..n { s += i & 255 }
    return s
}
println(sum_to(200000))
println(for_range(200000))
