fn build(n) {
    var out = ""
    for i in 0..n { out = out + str(i) + "," }
    return out
}
fn words(n) {
    var parts = []
    for i in 0..n { parts.push("w{i}") }
    return parts.join(" ")
}
let s = build(2000)
println(s.len())
let w = words(2000).split(" ")
var up = 0
for x in w {
    if x.upper().starts_with("W1") { up += 1 }
}
println(up, w.len())
println("abc-def-ghi".replace("-", "+").upper())
