fn fill(n) {
    var m = #{}
    for i in 0..n { m["k" + str(i % 500)] = i }
    return m
}
fn sum_keys(m, n) {
    var s = 0
    for i in 0..n {
        let v = m["k" + str(i % 500)]
        if v != null { s += v }
    }
    return s
}
let m = fill(5000)
println(m.len(), sum_keys(m, 5000))
var counts = #{}
for w in "a b c a b a d e a c".split(" ") {
    counts[w] = (counts[w] ?? 0) + 1
}
println(counts["a"], counts["b"])
