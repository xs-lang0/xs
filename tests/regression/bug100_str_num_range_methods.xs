-- bug100: string, number and range methods disagreed between backends:
-- the VM lacked aliases the interpreter had (length, bytes_len, pow,
-- as_str ...), char_at counted bytes, is_upper passed "123", and the
-- transpilers each had their own partial copies. Every call here is
-- pinned to the interpreter's result.

assert_eq(repr("héllo".byte_len()), "6")
assert_eq(repr("ab".bytes_len()), "2")
assert_eq(repr("héllo".char_len()), "5")
assert_eq(repr("hé".bytes()), "[104, 195, 169]")
assert_eq(repr("a".to_bytes()), "[97]")
assert_eq(repr("ab".center(6)), "  ab  ")
assert_eq(repr("ab".center(5, "*")), "*ab**")
assert_eq(repr("abc".center(2)), "abc")
assert_eq(repr("hello".char_at(1)), "e")
assert_eq(repr("hello".char_at(-1)), "o")
assert_eq(repr("hello".char_at(9)), "null")
assert_eq(repr("héy".chars()), "[h, é, y]")
assert_eq(repr("ab".graphemes()), "[a, b]")
assert_eq(repr("ab".to_chars()), "[a, b]")
assert_eq(repr("hello".contains("ell")), "true")
assert_eq(repr("hello".includes("z")), "false")
assert_eq(repr("hello".contains("")), "true")
assert_eq(repr("aXbXX".count("X")), "3")
assert_eq(repr("aaa".count("aa")), "1")
assert_eq(repr("a".count("")), "0")
assert_eq(repr("".is_empty()), "true")
assert_eq(repr("a".is_empty()), "false")
assert_eq(repr("hello".find("l")), "2")
assert_eq(repr("hello".index_of("lo")), "3")
assert_eq(repr("hello".rfind("l")), "3")
assert_eq(repr("hello".find("z")), "-1")
assert_eq(repr("hello".rfind("z")), "-1")
assert_eq(repr(r"{} and {}".format(1, "b")), "1 and b")
assert_eq(repr(r"{1}{0}{1}".format("a", "b")), "bab")
assert_eq(repr(r"{{x}} {}".format(3)), "\{x} 3")
assert_eq(repr("".from_chars(["a", "b", 99])), "abc")
assert_eq(repr("abc".is_ascii()), "true")
assert_eq(repr("é".is_ascii()), "false")
assert_eq(repr("123".is_digit()), "true")
assert_eq(repr("12a".is_numeric()), "false")
assert_eq(repr("".is_digit()), "false")
assert_eq(repr("abC".is_alpha()), "true")
assert_eq(repr("ab1".is_alnum()), "true")
assert_eq(repr("a-1".is_alnum()), "false")
assert_eq(repr("ABC1".is_upper()), "true")
assert_eq(repr("AbC".is_upper()), "false")
assert_eq(repr("abc".is_lower()), "true")
assert_eq(repr("123".is_lower()), "false")
assert_eq(repr(" \t".is_space()), "true")
assert_eq(repr(" a".is_whitespace()), "false")
assert_eq(repr("".is_space()), "false")
assert_eq(repr("x".is_a("str")), "true")
assert_eq(repr("x".is_a("int")), "false")
assert_eq(repr(",".join(["a", 1, 2.5])), "a,1,2.5")
assert_eq(repr("".join([])), "")
assert_eq(repr("héllo".len()), "5")
assert_eq(repr("".len()), "0")
assert_eq(repr("abc".length()), "3")
assert_eq(repr("abc".size()), "3")
assert_eq(repr("a\nb\n".lines()), "[a, b, ]")
assert_eq(repr("x".lines()), "[x]")
assert_eq(repr("ab".pad_left(5)), "   ab")
assert_eq(repr("ab".pad_left(5, "0")), "000ab")
assert_eq(repr("ab".lpad(4, "*")), "**ab")
assert_eq(repr("ab".pad_start(3, "-")), "-ab")
assert_eq(repr("ab".pad_right(5) + "|"), "ab   |")
assert_eq(repr("ab".rpad(4, "*")), "ab**")
assert_eq(repr("ab".pad_end(3, "-")), "ab-")
assert_eq(repr("abc".pad_left(2)), "abc")
assert_eq(repr("42".parse_int()), "42")
assert_eq(repr("ff".parse_int(16)), "255")
assert_eq(repr("x".parse_int()), "null")
assert_eq(repr("2.5".parse_float()), "2.5")
assert_eq(repr("z".parse_float()), "null")
assert_eq(repr("7".parse()), "7")
assert_eq(repr("12abc".parse_int()), "12")
assert_eq(repr("foobar".remove_prefix("foo")), "bar")
assert_eq(repr("foobar".remove_prefix("x")), "foobar")
assert_eq(repr("foobar".remove_suffix("bar")), "foo")
assert_eq(repr("foobar".remove_suffix("x")), "foobar")
assert_eq(repr("ab".repeat(3)), "ababab")
assert_eq(repr("ab".repeat(0)), "")
assert_eq(repr("ab".repeat(-1)), "")
assert_eq(repr("aXbXc".replace("X", "-")), "a-b-c")
assert_eq(repr("aXbXc".replace_all("X", "")), "abc")
assert_eq(repr("aXbXc".replace_first("X", "_")), "a_bXc")
assert_eq(repr("aXbXc".replace_one("X", "_")), "a_bXc")
assert_eq(repr("aaa".replace("a", "b", 2)), "bba")
assert_eq(repr("héllo".reverse()), "olléh")
assert_eq(repr("ab".reversed()), "ba")
assert_eq(repr("hello".slice(1, 3)), "el")
assert_eq(repr("hello".slice(-3)), "llo")
assert_eq(repr("hello".slice(2)), "llo")
assert_eq(repr("hello".substr(1, 4)), "ell")
assert_eq(repr("hello".substring(0, 2)), "he")
assert_eq(repr("hello".slice(4, 1)), "")
assert_eq(repr("a,b,,c".split(",")), "[a, b, , c]")
assert_eq(repr("a b c".split()), "[a, b, c]")
assert_eq(repr("abc".split("")), "[a, b, c]")
assert_eq(repr("a--b".split("--")), "[a, b]")
assert_eq(repr("".split(",")), "[]")
assert_eq(repr("hello".split_at(2)), "(he, llo)")
assert_eq(repr("hello".split_at(-1)), "(hell, o)")
assert_eq(repr("hi".split_at(9)), "(hi, )")
assert_eq(repr("hello".starts_with("he")), "true")
assert_eq(repr("hello".startswith("lo")), "false")
assert_eq(repr("hello".ends_with("lo")), "true")
assert_eq(repr("hello".endswith("he")), "false")
assert_eq(repr("hi".ends_with("hello")), "false")
assert_eq(repr("aBc1".swap_case()), "AbC1")
assert_eq(repr("12".to_int()), "12")
assert_eq(repr("3.5".to_float()), "3.5")
assert_eq(repr("7".as_int()), "7")
assert_eq(repr("x".to_int()), "0")
assert_eq(repr("2".as_float()), "2.0")
assert_eq(repr("hello wORLD x".title()), "Hello World X")
assert_eq(repr("hELLO world".capitalize()), "Hello world")
assert_eq(repr("a".to_str()), "a")
assert_eq(repr("a".to_string()), "a")
assert_eq(repr("  a ".ltrim() + "|"), "a |")
assert_eq(repr("  a ".rtrim() + "|"), "  a|")
assert_eq(repr("  a ".trim_left() + "|"), "a |")
assert_eq(repr("  a ".trim_right() + "|"), "  a|")
assert_eq(repr("xxaxx".trim_start("x")), "axx")
assert_eq(repr("xxaxx".trim_end("x")), "xxa")
assert_eq(repr("  a b  ".trim() + "|"), "a b|")
assert_eq(repr("xxaxx".trim("x")), "a")
assert_eq(repr("  a ".trim_start() + "|"), "a |")
assert_eq(repr("  a ".trim_end() + "|"), "  a|")
assert_eq(repr("hello world".truncate(8)), "hello...")
assert_eq(repr("hello".truncate(10)), "hello")
assert_eq(repr("hello world".truncate(6, "~")), "hello~")
assert_eq(repr("aBc1".upper()), "ABC1")
assert_eq(repr("aBc".to_upper()), "ABC")
assert_eq(repr("aBc".lower()), "abc")
assert_eq(repr("aBc".to_lower()), "abc")

assert_eq(repr((-3).abs()), "3")
assert_eq(repr((-2.5).abs()), "2.5")
assert_eq(repr(3.abs()), "3")
assert_eq(repr(2.1.ceil()), "3")
assert_eq(repr((-2.1).ceil()), "-2")
assert_eq(repr(2.9.floor()), "2")
assert_eq(repr((-2.1).floor()), "-3")
assert_eq(repr(2.5.round()), "3")
assert_eq(repr(3.5.round()), "4")
assert_eq(repr((-2.5).round()), "-3")
assert_eq(repr(2.345.round(2)), "2.35")
assert_eq(repr(7.floor()), "7")
assert_eq(repr(10.clamp(0, 5)), "5")
assert_eq(repr((-1).clamp(0, 5)), "0")
assert_eq(repr(3.clamp(0, 5)), "3")
assert_eq(repr(2.5.clamp(0, 2)), "2")
assert_eq(repr(1234.digits()), "[1, 2, 3, 4]")
assert_eq(repr(0.digits()), "[0]")
assert_eq(repr(4.is_even()), "true")
assert_eq(repr(3.is_odd()), "true")
assert_eq(repr(3.is_even()), "false")
assert_eq(repr(1.5.is_nan()), "false")
assert_eq(repr(1.5.is_inf()), "false")
assert_eq(repr(3.max(5)), "5")
assert_eq(repr(3.min(5)), "3")
assert_eq(repr(2.pow(10)), "1024")
assert_eq(repr(2.pow(0.5)), "1.4142135623730951")
assert_eq(repr(9.sqrt()), "3.0")
assert_eq(repr(2.sqrt()), "1.4142135623730951")
assert_eq(repr((-5).sign()), "-1")
assert_eq(repr(0.sign()), "0")
assert_eq(repr(2.5.sign()), "1")
assert_eq(repr(255.to_hex()), "0xff")
assert_eq(repr(5.to_bin()), "0b101")
assert_eq(repr(3.7.as_int()), "3")
assert_eq(repr(3.as_str()), "3")
assert_eq(repr(8.to_oct()), "0o10")
assert_eq(repr(65.to_char()), "A")
assert_eq(repr(65.chr()), "A")
assert_eq(repr(3.to_float()), "3.0")
assert_eq(repr(3.9.to_int()), "3")
assert_eq(repr(3.to_str()), "3")
assert_eq(repr(2.5.to_string()), "2.5")
assert_eq(repr(3.as_float()), "3.0")

fn case1() {
    let r = 1..5
    assert_eq(repr(r.fold(0, |p, x| p + x)), "10")
}
case1()
fn case2() {
    let r = 1..5
    assert_eq(repr(r.reduce(|p, x| p + x)), "10")
}
case2()
fn case3() {
    let r = 1..5
    assert_eq(repr(({ var t = 0; r.for_each(|x| t = t + x); t })), "10")
}
case3()
fn case4() {
    let r = 1..5
    assert_eq(repr(r.len()), "4")
}
case4()
assert_eq(repr((1..=5).len()), "5")
fn case6() {
    let r = 1..5
    assert_eq(repr(r.is_empty()), "false")
}
case6()
assert_eq(repr((3..3).is_empty()), "true")
fn case8() {
    let r = 1..5
    assert_eq(repr(r.map(|x| x * 2)), "[2, 4, 6, 8]")
}
case8()
fn case9() {
    let r = 1..5
    assert_eq(repr(r.filter(|x| x % 2 == 0)), "[2, 4]")
}
case9()
fn case10() {
    let r = 1..5
    assert_eq(repr(r.find(|x| x > 2)), "3")
}
case10()
fn case11() {
    let r = 1..5
    assert_eq(repr(r.all(|x| x > 0)), "true")
}
case11()
fn case12() {
    let r = 1..5
    assert_eq(repr(r.any(|x| x > 3)), "true")
}
case12()
fn case13() {
    let r = 1..5
    assert_eq(repr(r.start()), "1")
}
case13()
fn case14() {
    let r = 1..5
    assert_eq(repr(r.end()), "5")
}
case14()
fn case15() {
    let r = 1..5
    assert_eq(repr(r.contains(3)), "true")
}
case15()
fn case16() {
    let r = 1..5
    assert_eq(repr(r.contains(5)), "false")
}
case16()
assert_eq(repr((1..=5).contains(5)), "true")
fn case18() {
    let r = 1..5
    assert_eq(repr(r.step(2).to_array()), "[1, 3]")
}
case18()
assert_eq(repr((0..10).step(3).to_array()), "[0, 3, 6, 9]")
assert_eq(repr([x for x in (0..10).step(4)]), "[0, 4, 8]")
fn case21() {
    let r = 1..5
    assert_eq(repr(r.sum()), "10")
}
case21()
fn case22() {
    let r = 1..5
    assert_eq(repr(r.min()), "1")
}
case22()
fn case23() {
    let r = 1..5
    assert_eq(repr(r.max()), "4")
}
case23()
fn case24() {
    let r = 1..5
    assert_eq(repr(r.count()), "4")
}
case24()
fn case25() {
    let r = 1..5
    assert_eq(repr(r.to_array()), "[1, 2, 3, 4]")
}
case25()
