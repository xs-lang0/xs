-- string, fmt, path and time functions that counted bytes, dropped
-- digits, misread dotfiles or ignored the time they were given

import string
import fmt
import path
import time
import math

assert_eq([string.levenshtein("é", "e"), string.levenshtein("kitten", "sitting"), string.similarity("日本", "日本")], [1, 3, 1.0])
assert_eq([string.pad_left("é", 3), string.pad_right("日", 3, "*"), string.center("ab", 5, "*"), string.chars("日本")],
          ["  é", "日**", "*ab**", ["日", "本"]])
assert_eq(string.truncate("héllo wörld", 8), "héllo...")
assert_eq([fmt.comma(1234567), fmt.comma(-1234.5), fmt.comma(10 ** 20), fmt.comma(999)],
          ["1,234,567", "-1,234.5", "100,000,000,000,000,000,000", "999"])
assert_eq([path.ext(".bashrc"), path.stem(".bashrc"), path.ext("a.tar.gz"), path.stem("a/b.txt")], ["", ".bashrc", ".gz", "b"])
let t = time.from_iso("2024-03-05T12:00:00Z")
let d = time.date(t)
assert_eq([time.year(t), time.month(t), time.day(t), time.hour(t)], [d.year, d.month, d.day, d.hour])
assert_eq(time.year(t) == 2024 || time.year(t) == 2023, true)

fn kind_of(f) { try { f() } catch e { e.kind } }
assert_eq([abs(-3), abs(-2.5), abs(-5s), kind_of(fn() { abs("x") })], [3, 2.5, 5s, "TypeError"])
assert_eq([kind_of(fn() { math.hypot("a", 1) }), kind_of(fn() { math.gcd("a", 2) }), kind_of(fn() { math.sqrt("4") })], ["TypeError"; 3])
assert_eq([math.hypot(3, 4), math.gcd(12, 18), math.factorial(5), math.lerp(0, 10, 0.5)], [5.0, 6, 120, 5.0])

println("bug130: ok")
