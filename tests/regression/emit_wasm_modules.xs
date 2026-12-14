-- --emit wasm: a module as a value, with a map's methods, and fs streams
import fs

module Geo {
    fn area(a) { a * a }
    let unit = "cm"
    var n = 2
    fn bump() { n += 1
        n }
    module In { let z = 3 }
}
assert_eq(Geo.keys(), ["area", "unit", "n", "bump", "In"])
assert_eq(Geo.len(), 5)
assert_eq([k for k in Geo].len(), 5)
assert_eq("area" in Geo, true)
assert_eq(type(Geo), "module")
assert_eq("{Geo}", "<module>")
assert_eq(Geo.In.keys(), ["z"])
assert_eq(Geo.missing, null)
-- a var's value there is the one it had when the module was made
assert_eq([Geo.n, Geo.bump(), Geo.n], [2, 3, 2])
Geo.extra = 4
assert_eq(Geo.extra, 4)
let why = try { Geo.nope() } catch e { e.message }
assert_eq(why, "value of type 'module' has no method 'nope'")
let g = Geo
assert_eq(g.area(3), 9)

let path = fs.temp_file()
let w = fs.write_stream(path)
assert_eq(type(w), "module")
w.write(w, "one\ntwo\n")
w.write(w, [0, 255, 10])
w.close(w)
let s = fs.read_stream(path)
assert_eq(s.read_line(s), "one")
assert_eq(fs.stream_read(s, 2), "tw")
assert_eq(s.read_bytes(s, 100), [111, 10, 0, 255, 10])
assert_eq(s.read_all(s), "")
s.close(s)
assert_eq(s.read_line(s), null)
assert_eq(s.read_line(), null)
fs.remove(path)
println("emit_wasm_modules: ok")
