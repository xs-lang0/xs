-- standard modules on --emit c, under any of the names import gives them
import json
import time as tm
import random
import re
import collections
import path
import string
import db
import csv
from math import { sqrt }

assert_eq(json.stringify(#{"a": [1, 2.5, null, true, "q\"\n"]}), "\{\"a\":[1,2.5,null,true,\"q\\\"\\n\"]\}")
assert_eq(json.parse("[1, -2000.0, \"\\u00e9\"]"), [1, -2000.0, "é"])
let bad = try { json.parse("[1,]") } catch e { e.kind }
assert_eq(bad, "JsonError")

assert_eq(tm.from_iso("2024-03-01T12:30:00Z"), 1709296200)
assert_eq(tm.to_iso(1709296200), "2024-03-01T12:30:00Z")
assert_eq(tm.from_iso("2024-03-01T12:30:00+02:00"), 1709289000)

random.seed(7)
let one = [random.int(1, 1000) for _ in 0..5]
random.seed(7)
assert_eq([random.int(1, 1000) for _ in 0..5], one)

assert_eq(re.find_all("[a-z]+", "ab 12 cd"), ["ab", "cd"])
assert_eq(re.replace_all("(\\w)(\\d)", "a1 b2", "$2$1"), "1a 2b")
assert_eq(re.split("\\s*,\\s*", "a , b,c"), ["a", "b", "c"])
assert_eq(re.match("(a|ab)(c|bcd)", "abcd"), "abcd")

let s = collections.Set([3, 1, 3])
s.add(2)
assert_eq(s.to_array(), ["3", "1", "2"])
assert(2 in s)
let q = collections.PriorityQueue()
q.push("lo", 1)
q.push("hi", 5)
assert_eq(q.pop(), "hi")

assert_eq(path.join("a", "b/", "c.txt"), "a/b/c.txt")
assert_eq(string.camel_to_snake("helloWorld"), "hello_world")
assert_eq(sqrt(16.0), 4.0)
assert_eq(csv.parse("a,b\n1,\"x,y\""), [["a", "b"], ["1", "x,y"]])

let d = db.open("x")
db.exec(d, "CREATE TABLE t (id INT, name TEXT)")
db.exec(d, "INSERT INTO t VALUES (1, 'ann')")
db.exec(d, "INSERT INTO t VALUES (2, 'bob')")
assert_eq(db.query(d, "SELECT name FROM t WHERE id = 2"), [#{"name": "bob"}])

println("emit_c_modules: ok")
