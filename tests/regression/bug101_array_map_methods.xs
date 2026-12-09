-- bug101: array and map methods disagreed between backends: dedup,
-- extend and most_common differed, VM map loops did not follow
-- insertion order, and the transpilers lacked most of the aliases.
-- Every call here is pinned to the interpreter's result.

fn case1() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.all(|x| x > 0)), "true")
}
case1()
fn case2() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.any(|x| x > 8)), "true")
}
case2()
assert_eq(repr([].all(|x| false)), "true")
assert_eq(repr([].any(|x| true)), "false")
fn case5() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.avg()), "4.5")
}
case5()
fn case6() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.mean()), "4.5")
}
case6()
assert_eq(repr([].avg()), "0.0")
fn case8() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.sum()), "18")
}
case8()
assert_eq(repr([1.5, 2].sum()), "3.5")
fn case10() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.product()), "135")
}
case10()
assert_eq(repr([].sum()), "0")
assert_eq(repr([].product()), "1")
fn case13() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.chunk(3)), "[[5, 3, 9], [1]]")
}
case13()
fn case14() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.chunks(2)), "[[5, 3], [9, 1]]")
}
case14()
assert_eq(repr([].chunks(2)), "[]")
assert_eq(repr(({ var b = [1, 2]; b.clear(); b })), "[]")
fn case17() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.clone()), "[5, 3, 9, 1]")
}
case17()
fn case18() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.copy()), "[5, 3, 9, 1]")
}
case18()
fn case19() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.concat([7])), "[5, 3, 9, 1, 7]")
}
case19()
fn case20() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.extend([8]) ?? "x"), "x")
}
case20()
fn case21() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a), "[5, 3, 9, 1]")
}
case21()
fn case22() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.contains(9)), "true")
}
case22()
fn case23() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.contains(4)), "false")
}
case23()
fn case24() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.includes(3)), "true")
}
case24()
fn case25() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.count(9)), "1")
}
case25()
fn case26() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.count(|x| x > 2)), "3")
}
case26()
assert_eq(repr([1, 1, 2].count(1)), "2")
assert_eq(repr(["a", "bb", "cc"].count_by(|s| s.len())), "\{1: 1, 2: 2}")
assert_eq(repr([1, 2].cycle(3)), "[1, 2, 1, 2, 1, 2]")
assert_eq(repr([1, 2].cycle(0)), "[]")
assert_eq(repr([1, 1, 2, 2, 1].dedup()), "[1, 2, 1]")
assert_eq(repr([1, 2, 1, 3].unique()), "[1, 2, 3]")
fn case33() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.drop(2)), "[9, 1]")
}
case33()
fn case34() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.skip(1)), "[3, 9, 1]")
}
case34()
assert_eq(repr([].first()), "null")
assert_eq(repr([].last()), "null")
fn case37() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.drop(9)), "[]")
}
case37()
fn case38() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.take(2)), "[5, 3]")
}
case38()
fn case39() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.take(9)), "[5, 3, 9, 1]")
}
case39()
fn case40() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.head()), "5")
}
case40()
fn case41() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.tail()), "[3, 9, 1]")
}
case41()
fn case42() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.init()), "[5, 3, 9]")
}
case42()
fn case43() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.first()), "5")
}
case43()
fn case44() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.last()), "1")
}
case44()
fn case45() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.drop_while(|x| x > 2)), "[1]")
}
case45()
fn case46() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.take_while(|x| x > 2)), "[5, 3, 9]")
}
case46()
fn case47() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(({ var t = 0; a.each(|x| t = t + x); t })), "18")
}
case47()
fn case48() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(({ var t = 0; a.for_each(|x| t = t + x); t })), "18")
}
case48()
assert_eq(repr(["a", "b"].enumerate()), "[(0, a), (1, b)]")
fn case50() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.filter(|x| x > 2)), "[5, 3, 9]")
}
case50()
fn case51() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.map(|x| x * 2)), "[10, 6, 18, 2]")
}
case51()
fn case52() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.find(|x| x > 4)), "5")
}
case52()
fn case53() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.find(|x| x > 100)), "null")
}
case53()
fn case54() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.find_index(|x| x == 9)), "2")
}
case54()
fn case55() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.find_index(|x| x == 7)), "-1")
}
case55()
assert_eq(repr([1, [2, [3]]].flatten()), "[1, 2, [3]]")
assert_eq(repr([1, [2, [3]]].flat()), "[1, 2, [3]]")
assert_eq(repr([1, 2].flat_map(|x| [x, x])), "[1, 1, 2, 2]")
fn case59() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.fold(0, |p, x| p + x)), "18")
}
case59()
fn case60() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.reduce(|p, x| p + x)), "18")
}
case60()
fn case61() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.reduce(|p, x| p + x, 100)), "118")
}
case61()
assert_eq(repr([].reduce(|p, x| p + x, 5)), "5")
assert_eq(repr([1, 2, 1, 3, 1].frequencies()), "\{1: 3, 2: 1, 3: 1}")
fn case64() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.get(1)), "3")
}
case64()
fn case65() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.get(10)), "null")
}
case65()
fn case66() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.get(-1)), "1")
}
case66()
fn case67() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.group_by(|x| x % 2)), "\{1: [5, 3, 9, 1]}")
}
case67()
assert_eq(repr(["ab", "c", "de"].group_by(|s| s.len())), "\{2: [ab, de], 1: [c]}")
fn case69() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.index_of(9)), "2")
}
case69()
fn case70() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.index_of(4)), "-1")
}
case70()
assert_eq(repr(({ var b = [1, 3]; b.insert(1, 2); b })), "[1, 2, 3]")
assert_eq(repr(({ var b = [1]; b.insert(5, 2); b })), "[1, 2]")
assert_eq(repr([1, 2, 3].intersperse(0)), "[1, 0, 2, 0, 3]")
assert_eq(repr([].intersperse(0)), "[]")
fn case75() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.join(", ")), "5, 3, 9, 1")
}
case75()
fn case76() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.join()), "5391")
}
case76()
assert_eq(repr(["a"].join("-")), "a")
fn case78() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.len()), "4")
}
case78()
fn case79() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.length()), "4")
}
case79()
fn case80() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.size()), "4")
}
case80()
assert_eq(repr([].is_empty()), "true")
fn case82() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.is_empty()), "false")
}
case82()
fn case83() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.max()), "9")
}
case83()
fn case84() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.min()), "1")
}
case84()
assert_eq(repr([].max()), "null")
assert_eq(repr(["b", "a"].min()), "a")
fn case87() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.max_by(|x| -x)), "1")
}
case87()
fn case88() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.min_by(|x| -x)), "9")
}
case88()
assert_eq(repr([1.5, 2].max()), "2")
fn case90() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.pairwise()), "[(5, 3), (3, 9), (9, 1)]")
}
case90()
fn case91() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.windows(2)), "[[5, 3], [3, 9], [9, 1]]")
}
case91()
fn case92() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.window(3)), "[[5, 3, 9], [3, 9, 1]]")
}
case92()
fn case93() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.partition(|x| x > 4)), "([5, 9], [3, 1])")
}
case93()
assert_eq(repr(({ var b = [1, 2]; let x = b.pop(); [x, b] })), "[2, [1]]")
assert_eq(repr(({ var b = []; b.pop() })), "null")
assert_eq(repr(({ var b = [1]; b.push(2); b.append(3); b })), "[1, 2, 3]")
assert_eq(repr(({ var b = [1]; b.prepend(0); b })), "[0, 1]")
assert_eq(repr(({ var b = [1, 2, 3]; let r = b.remove(1); [r, b] })), "[2, [1, 3]]")
fn case99() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.reverse()), "[1, 9, 3, 5]")
}
case99()
fn case100() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.reversed()), "[1, 9, 3, 5]")
}
case100()
fn case101() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a), "[5, 3, 9, 1]")
}
case101()
fn case102() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.rotate(1)), "[3, 9, 1, 5]")
}
case102()
fn case103() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.rotate(-1)), "[1, 5, 3, 9]")
}
case103()
fn case104() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.rotate(5)), "[3, 9, 1, 5]")
}
case104()
fn case105() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.scan(0, |p, x| p + x)), "[0, 5, 8, 17, 18]")
}
case105()
fn case106() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.slice(1, 3)), "[3, 9]")
}
case106()
fn case107() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.slice(-2)), "[9, 1]")
}
case107()
fn case108() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.slice(2)), "[9, 1]")
}
case108()
assert_eq(repr(({ var b = [3, 1, 2]; b.sort(); b })), "[1, 2, 3]")
fn case110() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.sorted()), "[1, 3, 5, 9]")
}
case110()
fn case111() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.sort_by(|x| -x)), "[9, 5, 3, 1]")
}
case111()
fn case112() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.sorted(|x, y| y - x)), "[9, 5, 3, 1]")
}
case112()
assert_eq(repr(["b", "a"].sort()), "[a, b]")
assert_eq(repr([1, 2, 3, 4, 5].step(2)), "[1, 3, 5]")
assert_eq(repr([1, 2, 3, 4, 5].stride(3)), "[1, 4]")
fn case116() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.sum_by(|x| x * 2)), "36")
}
case116()
assert_eq(repr([("a", 1), ("b", 2)].to_map()), "\{a: 1, b: 2}")
fn case118() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.to_str()), "[5, 3, 9, 1]")
}
case118()
fn case119() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.to_string()), "[5, 3, 9, 1]")
}
case119()
assert_eq(repr((1, 2).len()), "2")
assert_eq(repr((1, 2).contains(2)), "true")
assert_eq(repr((3, 1).sorted() ?? "x"), "[1, 3]")
fn case123() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.zip([1, 2])), "[(5, 1), (3, 2)]")
}
case123()
fn case124() {
    let a = [5, 3, 9, 1]
    assert_eq(repr(a.zip_with([1, 2], |x, y| x + y)), "[6, 5]")
}
case124()

assert_eq(repr(({ var n = #{"a": 1}; n.clear(); n })), "\{}")
fn mcase2() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.clone()), "\{b: 1, a: 2}")
}
mcase2()
fn case3() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.copy()), "\{b: 1, a: 2}")
}
case3()
assert_eq(repr(({ var n = #{"a": 1, "b": 2}; n.delete("a"); n })), "\{b: 2}")
assert_eq(repr(({ var n = #{"a": 1, "b": 2}; let r = n.remove("b"); [r, n] })), "[null, \{a: 1}]")
fn mcase6() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.filter(|k, v| v > 1)), "\{a: 2}")
}
mcase6()
fn case7() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.map(|k, v| v * 10)), "\{b: 10, a: 20}")
}
case7()
fn mcase8() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.get("a")), "2")
}
mcase8()
fn case9() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.get("z")), "null")
}
case9()
fn mcase10() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.get("z", 0)), "0")
}
mcase10()
fn case11() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.get_or("z", 5)), "5")
}
case11()
fn case12() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.has("a")), "true")
}
case12()
fn mcase13() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.contains("z")), "false")
}
mcase13()
fn mcase14() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.contains_key("b")), "true")
}
mcase14()
fn case15() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.has_key("q")), "false")
}
case15()
fn case16() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.includes("a")), "true")
}
case16()
fn mcase17() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.keys()), "[b, a]")
}
mcase17()
fn mcase18() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.values()), "[1, 2]")
}
mcase18()
fn mcase19() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.entries()), "[(b, 1), (a, 2)]")
}
mcase19()
fn mcase20() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.items()), "[(b, 1), (a, 2)]")
}
mcase20()
fn mcase21() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.to_pairs()), "[(b, 1), (a, 2)]")
}
mcase21()
fn mcase22() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.to_array()), "[(b, 1), (a, 2)]")
}
mcase22()
fn mcase23() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.len()), "2")
}
mcase23()
fn mcase24() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.size()), "2")
}
mcase24()
fn mcase25() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.length()), "2")
}
mcase25()
fn mcase26() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.count()), "2")
}
mcase26()
assert_eq(repr(#{}.is_empty()), "true")
fn case28() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.is_empty()), "false")
}
case28()
fn case29() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.merge(#{"c": 3, "a": 9})), "\{b: 1, a: 9, c: 3}")
}
case29()
fn case30() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.union(#{"z": 0})), "\{b: 1, a: 2, z: 0}")
}
case30()
fn case31() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.intersection(#{"a": 0})), "\{a: 2}")
}
case31()
fn case32() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.difference(#{"a": 0})), "\{b: 1}")
}
case32()
assert_eq(repr(({ var n = #{}; n.set("x", 1); n.insert("y", 2); n })), "\{x: 1, y: 2}")
fn mcase34() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.to_map()), "\{b: 1, a: 2}")
}
mcase34()
fn case35() {
    let m = #{"b": 1, "a": 2}
    assert_eq(repr(m.to_str()), "\{b: 1, a: 2}")
}
case35()
assert_eq(repr(#{"x": 5, "y": 1}.most_common(1)), "[(x, 5)]")
