-- skip-emit: c (no io module)
-- read_lines used to cut long lines in pieces, and a file written on
-- Windows had more bytes in it than it was given

import fs
import io

-- a sandbox may have no temp dir
let dir = if fs.exists(fs.temp_dir()) { fs.temp_dir() } else { "." }
let path = fs.join(dir, "xs_bug124.txt")
let long = "x".repeat(20000)
let edge = "y".repeat(8191)
fs.write(path, long ++ "\n" ++ edge ++ "\n\nend")
assert_eq(fs.size(path), 28197)
assert_eq(fs.read_lines(path).map((l) => l.len()), [20000, 8191, 0, 3])
assert_eq(io.read_lines(path).map((l) => l.len()), [20000, 8191, 0, 3])
fs.write(path, edge)
assert_eq(fs.read_lines(path), [edge])
fs.remove(path)

println("bug124: ok")
