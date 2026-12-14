-- strings count by character everywhere but s[i] and .bytes(): slicing,
-- searching, padding and splitting used to work in bytes, so they cut
-- multi-byte characters in half and their positions didn't fit together

let s = "héllo wörld"
assert_eq([s.find("l"), s.index_of("w"), s.rfind("l"), s.last_index_of("o"), s.find("zz")], [2, 6, 9, 4, -1])
assert_eq([s.slice(1, 4), s.substr(1, 3), s.substring(7), s.slice(-3)], ["éll", "él", "örld", "rld"])
assert_eq([s.split_at(2), s[1..4], s[0..=-1], s[-5..], s[..2]], [("hé", "llo wörld"), "éll", s, "wörld", "hé"])
let at = s.find("w")
assert_eq(s.slice(at, at + 5), "wörld")

assert_eq(["日本語".split(""), "日本語".to_chars(), "日本語".chars(), "日本語"[1..2]], [["日", "本", "語"]; 3] ++ ["本"])
assert_eq(["日本語".pad_left(6, "*"), "日本語".center(7, "-"), "x日".rpad(4) ++ "|", "ab".pad_left(4, "é")],
          ["***日本語", "--日本語--", "x日  |", "ééab"])
assert_eq(["héllo".reversed(), "héllo".reverse(), "日本語".truncate(2, ""), "hello".truncate(4)], ["olléh", "olléh", "日本", "h..."])
assert_eq(["7".pad_left(3, "0"), "ab".center(6, "="), "hello world".truncate(8, "~")], ["007", "==ab==", "hello w~"])
assert_eq([s[1], s.bytes().len(), s.len()], ["\xc3", 13, 11])

println("bug127: ok")
