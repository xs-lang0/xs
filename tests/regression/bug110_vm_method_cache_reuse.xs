-- bug110: the VM cached a map's methods by the map's address and held
-- no reference to what it cached. A method kept on the map itself died
-- with the map, and the next map of the same type to land at that
-- address got the dead function back: a use after free that called
-- whatever had been allocated there since (gfx canvases ran `draw` for
-- `width`). Methods on the map itself are now looked up each call, and
-- the cache holds the ones it keeps.

fn plain(n) {
    return {__type: "Shape", name: fn() { return "plain {n}" }}
}

fn padded(n) {
    let pad = [n, n * 2, n * 3, "x" * (n % 5 + 1)]
    return {__type: "Shape", name: fn() { return "padded {n} {len(pad)}" }}
}

var seen = []
for i in 0..40 {
    let s = if i % 3 == 0 { plain(i) } else { padded(i) }
    seen.push(s.name())
}
println(seen[0])
println(seen[1])
println(seen[39])
println(len(seen))

-- a method swapped on the same map is the new one
let o = {__type: "Box", get: fn() { return 1 }}
var got = []
for i in 0..3 {
    got.push(o.get())
    o.get = fn() { return 2 }
}
println(got)
