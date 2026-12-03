-- skip-emit: c, js, wasm (fs streams, stat and byte arrays are not in the transpiled runtimes yet)
-- bug063: fs streams couldn't carry binary data. The handle's entries
-- were documented as r.read(n), but natives on a map don't receive the
-- map, so that form always returned null; only r.read(r, n) worked.
-- Reads also came back as strings (cut at the first zero byte),
-- write used fputs (same), and files opened in text mode, so windows
-- rewrote line endings inside binary data.
--
-- Fix: fs.stream_read / stream_read_bytes / stream_read_line /
-- stream_read_all / stream_write / stream_flush / stream_close take
-- the handle like net and db functions do, read_bytes returns a byte
-- array, write accepts byte arrays, and files open in binary mode.

import fs

let path = fs.temp_file()
let data = [0, 1, 2, 0, 255, 128, 0, 7, 13, 10, 26]
fs.write_bytes(path, data)

let r = fs.read_stream(path)
let a = fs.stream_read_bytes(r, 4)
let b = fs.stream_read_bytes(r, 100)
assert_eq(a, [0, 1, 2, 0])
assert_eq(b, [255, 128, 0, 7, 13, 10, 26])
assert_eq(fs.stream_read_bytes(r, 100), null)
fs.stream_close(r)

let out = fs.temp_file()
let w = fs.write_stream(out)
fs.stream_write(w, a)
fs.stream_write(w, b)
fs.stream_close(w)
assert_eq(fs.read_bytes(out), data)

-- text through the same functions
let w2 = fs.write_stream(out)
fs.stream_write(w2, "one\ntwo\n")
fs.stream_close(w2)
let r2 = fs.read_stream(out)
assert_eq(fs.stream_read_line(r2), "one")
assert_eq(fs.stream_read_line(r2), "two")
assert_eq(fs.stream_read_line(r2), null)
fs.stream_close(r2)

-- the explicit-handle entry form keeps working
let r3 = fs.read_stream(out)
assert_eq(r3.read_all(r3), "one\ntwo\n")
r3.close(r3)

-- stat is a map, as documented: both access forms work
let info = fs.stat(path)
assert_eq(info.size, len(data))
assert_eq(info["size"], len(data))
assert_eq(info["is_file"], true)

fs.remove(path)
fs.remove(out)
println("ok")
