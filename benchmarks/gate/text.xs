import crypto

fn build(n) {
    var buf = ""
    for i in 0..n { buf = buf + "line {i}: the quick brown fox\n" }
    return buf
}
fn rejoin(s) {
    let lines = s.split("\n")
    return lines.join(" | ")
}
let big = build(600)
println(big.len())
let flat = rejoin(big)
println(flat.len())
println(crypto.sha256(flat).len())
println(("ab" * 500).len())
