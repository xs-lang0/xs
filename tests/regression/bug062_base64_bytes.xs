-- skip-emit: wasm (base64 is not in the wasm emitter's stdlib yet)
-- bug062: base64.encode only took strings, so the byte array that
-- fs.read_bytes returns came back as null. Encoding a binary file
-- (images, wasm) was impossible. Strings also stopped at the first
-- zero byte, which a byte array doesn't.
--
-- Fix: encode accepts byte arrays too, each element taken as one byte.

import base64

assert_eq(base64.encode([104, 101, 108, 108, 111]), "aGVsbG8=")
assert_eq(base64.encode([]), "")
assert_eq(base64.encode([0, 0, 0]), "AAAA")
assert_eq(base64.encode([255, 254, 0, 1]), "//4AAQ==")
assert_eq(base64.encode([0, 97, 0]), "AGEA")

-- strings still encode as before
assert_eq(base64.encode("hello"), "aGVsbG8=")
assert_eq(base64.decode(base64.encode("round trip")), "round trip")

println("ok")
