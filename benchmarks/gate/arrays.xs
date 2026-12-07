fn build(n) {
    var a = []
    for i in 0..n { a.push((i * 7919) % 1000) }
    return a
}
fn bubble(a) {
    var n = a.len()
    var i = 0
    while i < n {
        var j = 0
        while j < n - 1 - i {
            if a[j] > a[j + 1] {
                let t = a[j]
                a[j] = a[j + 1]
                a[j + 1] = t
            }
            j = j + 1
        }
        i = i + 1
    }
    return a
}
let a = build(300)
let s = bubble(a)
println(s[0], s[299])
println(build(5000).sort()[2500])
var total = 0
for v in build(5000) { total += v }
println(total)
