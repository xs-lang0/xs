-- Library file for c17_use_imports.xs. The trailing `export { ... }`
-- list declares the public surface; everything else stays file-local.

fn shout(s) { return "HI " + s }
fn whisper(s) { return "psst " + s }

let public_const = 99
let private_const = 7

const TAU = 6.2831
const SECRET = 42

struct Point { x: int, y: int }

fn rgb_to_hex(r, g, b) { return r + g + b }

-- A module declared at file scope. It stays private, but methods of
-- structs defined here must still reach it after the file is imported
-- somewhere else.
module geom {
    fn origin_tag() { return "origin" }
}

struct Vec { x: int, y: int }
impl Vec {
    fn sum(self) { return self.x + self.y }
    fn tag(self) { return geom.origin_tag() }
}

-- Builds and returns an instance. The caller in another file has to be
-- able to dispatch Vec's methods on the value it gets back.
fn make_vec(a, b) { return Vec { x: a, y: b } }

export { shout, public_const, TAU, Point, rgb_to_hex as rgbToHex, Vec, make_vec }
