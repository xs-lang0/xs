-- json kept 6 digits of a float and lost ints past 64 bits, a regex .
-- took half a character, base64 skipped what it couldn't read, and
-- .format() ignored most of a spec

import json
import re
import base64

let data = [0.1 + 0.2, 10 ** 20, -98765432109876543210, 1.5e-10, 1.0]
assert_eq(json.parse(json.stringify(data)), data)
assert_eq(json.stringify([0.1 + 0.2, 10 ** 20, 1.0]), "[0.30000000000000004,100000000000000000000,1.0]")
assert_eq(json.parse("12345678901234567890"), 12345678901234567890)

assert_eq([re.find_all(".", "日本"), re.find_all("[^a]", "aéb"), re.find_all("\\W", "a日 b")], [["日", "本"], ["é", "b"], ["日", " "]])
assert_eq([re.test("^.$", "é"), re.find_all("a.c", "abc a日c")], [true, ["abc", "a日c"]])

assert_eq([base64.decode("aGk"), base64.decode("aGk="), base64.decode("aG k=\n")], ["hi", "hi", "hi"])
fn kind_of(f) { try { f() } catch e { e.kind } }
assert_eq([kind_of(fn() { base64.decode("!!!") }), kind_of(fn() { base64.decode("a") })], ["ValueError", "ValueError"])

assert_eq(["{:>5}".format(42), "{:.2f}".format(3.14159), "{:,}".format(1234567), "{:08.3f}".format(-3.5), "{:x}".format(255)],
          ["   42", "3.14", "1,234,567", "-003.500", "ff"])
assert_eq(["{} and {}".format(1, 2), "{:>4}|".format("ab"), "{ }", "{}"], ["1 and 2", "  ab|", "{ }", "{}"])

println("bug129: ok")
