-- skip-emit: c, wasm
-- standard modules, with the values the native ones give
import math as m
import json
import csv
import toml
import url
import encode
import hash
import path
import string
import fmt
import fs
import re
from random import { seed, int }

assert_eq([m.gcd(12, 18), m.factorial(25), m.comb(5, 2), m.clamp(5, 1, 3)], [6, 15511210043330985984000000, 10, 3.0])
assert_eq(json.stringify({a: [1, 1.5, "x\ty", null], b: {}}), "\{\"a\":[1,1.5,\"x\\ty\",null],\"b\":\{}}")
assert_eq(json.parse("[1, 2.5, \"a\", null]"), [1, 2.5, "a", null])
assert_eq(try { json.parse("[1,]") } catch e { e.kind }, "JsonError")
assert_eq(json.parse_safe("nope"), null)
assert_eq(csv.parse("a,b\n1,\"x,y\"\n"), [["a", "b"], ["1", "x,y"]])
assert_eq(csv.stringify([["a", "b,c"]]), "a,\"b,c\"")
assert_eq(toml.parse("[a.b]\nn = 1_000\nl = [1, 2]\n"), {a: {b: {n: 1000, l: [1, 2]}}})
assert_eq([url.encode("a b&c"), url.decode("a%20b+c")], ["a%20b%26c", "a b c"])
assert_eq(url.parse("https://ex.com/p?a=1#f").query, "a=1")
assert_eq([encode.hex_encode("hi"), encode.hex_decode("6869")], ["6869", "hi"])
assert_eq(hash.md5("a"), "0cc175b9c0f1b6a831c399e269772661")
assert_eq([path.join("a", "b/", "c"), path.ext("a.b.c"), path.stem("q/a.b.c")], ["a/b/c", ".c", "a.b"])
assert_eq([string.camel_to_snake("fooBarBaz"), string.levenshtein("kitten", "sitting")], ["foo_bar_baz", 3])
assert_eq([fmt.comma(1234567), fmt.filesize(1536), fmt.ordinal(113)], ["1,234,567", "1.5 KB", "113th"])
assert_eq(re.replace_all("(\\w+)@(\\w+)", "x@y z@w", "$2@$1"), "y@x w@z")
assert_eq(re.match("a|ab", "abc"), "ab")
seed(5)
let first = [int(1, 1000000), int(1, 6)]
seed(5)
assert_eq([int(1, 1000000), int(1, 6)], first)

let f = fs.temp_file()
assert_eq([fs.write(f, "l1\nl2\n"), fs.append(f, "l3"), fs.read_lines(f), fs.size(f)], [true, true, ["l1", "l2", "l3"], 8])
let r = fs.read_stream(f)
assert_eq([fs.stream_read_line(r), fs.stream_read_all(r), fs.stream_read_line(r)], ["l1", "l2\nl3", null])
fs.stream_close(r)
assert_eq([fs.remove(f), fs.exists(f), fs.read(f)], [true, false, null])
println("ok")
