#include "transpiler/classes.h"
#include "core/xs.h"
#include "core/lexer.h"
#include "core/parser.h"
#include "core/strbuf.h"
#include "core/utf8.h"
#include <stdio.h>
#include <string.h>

/* The builtin methods of strings, arrays, maps and numbers, in XS, for
   the targets that don't have them all: lower_methods sends a call to one
   the target doesn't do itself here, when the receiver is one of those.
   __xs_b2s (bytes to a string) and the methods named in each target's
   native list are what the targets give it. */
static const char *g_methods_prelude =
    "fn __xs_p_kind(o) {\n"
    "    let t = type(o)\n"
    "    if t == \"str\" { return \"s\" }\n"
    "    if t == \"array\" or t == \"tuple\" or t == \"range\" { return \"a\" }\n"
    "    if t == \"map\" { return \"m\" }\n"
    "    if t == \"int\" or t == \"float\" { return \"n\" }\n"
    "    return \"\"\n"
    "}\n"
    "-- a value the prelude's methods are for: not a map with its own fn\n"
    "-- under the name\n"
    "fn __xs_p_use(o, name) {\n"
    "    let k = __xs_p_kind(o)\n"
    "    if k == \"\" { return false }\n"
    "    if k == \"m\" and o.has(name) and type(o[name]) == \"fn\" { return false }\n"
    "    return true\n"
    "}\n"
    "fn __xs_p_arr(o) {\n"
    "    if type(o) == \"range\" {\n"
    "        var r = []\n"
    "        for x in o { r.push(x) }\n"
    "        return r\n"
    "    }\n"
    "    return o\n"
    "}\n"
    "fn __xs_p_fn(x) { return type(x) == \"fn\" }\n"
    "-- what `for k, v in x` walks: a map's (key, value) pairs\n"
    "fn __xs_p_pairs(v) {\n"
    "    if type(v) == \"map\" {\n"
    "        var r = []\n"
    "        for k in v.keys() { r.push((k, v[k])) }\n"
    "        return r\n"
    "    }\n"
    "    return v\n"
    "}\n"
    "fn __xs_p_items(v) {\n"
    "    if type(v) == \"array\" { return v }\n"
    "    var r = []\n"
    "    for x in v { r.push(x) }\n"
    "    return r\n"
    "}\n"
    "fn __xs_p_int(x, d) {\n"
    "    if type(x) == \"int\" { return x }\n"
    "    if type(x) == \"float\" { return int(x) }\n"
    "    return d\n"
    "}\n"
    "fn __xs_p_ws(c) { return c == 32 or (c >= 9 and c <= 13) }\n"
    "fn __xs_p_bsub(b, i, j) {\n"
    "    var r = []\n"
    "    var k = i\n"
    "    while k < j {\n"
    "        r.push(b[k])\n"
    "        k = k + 1\n"
    "    }\n"
    "    return __xs_b2s(r)\n"
    "}\n"
    "fn __xs_p_at(b, nb, i) {\n"
    "    let n = len(nb)\n"
    "    if i + n > len(b) { return false }\n"
    "    var k = 0\n"
    "    while k < n {\n"
    "        if b[i + k] != nb[k] { return false }\n"
    "        k = k + 1\n"
    "    }\n"
    "    return true\n"
    "}\n"
    "fn __xs_p_find(b, nb, from) {\n"
    "    var i = from\n"
    "    let last = len(b) - len(nb)\n"
    "    while i <= last {\n"
    "        if __xs_p_at(b, nb, i) { return i }\n"
    "        i = i + 1\n"
    "    }\n"
    "    return -1\n"
    "}\n"
    "fn __xs_p_has(set, c) {\n"
    "    if set == null { return __xs_p_ws(c) }\n"
    "    for x in set { if x == c { return true } }\n"
    "    return false\n"
    "}\n"
    "fn __xs_p_trim(s, cs, lo, hi) {\n"
    "    let b = s.bytes()\n"
    "    let set = if type(cs) == \"str\" { cs.bytes() } else { null }\n"
    "    var i = 0\n"
    "    var j = len(b)\n"
    "    if lo { while i < j and __xs_p_has(set, b[i]) { i = i + 1 } }\n"
    "    if hi { while j > i and __xs_p_has(set, b[j - 1]) { j = j - 1 } }\n"
    "    return __xs_p_bsub(b, i, j)\n"
    "}\n"
    "fn __xs_p_pad(s, w, ch, left, right) {\n"
    "    let n = len(s.bytes())\n"
    "    let width = __xs_p_int(w, n)\n"
    "    if width <= n { return s }\n"
    "    var c = \" \"\n"
    "    if type(ch) == \"str\" and len(ch.bytes()) > 0 { c = __xs_b2s([ch.bytes()[0]]) }\n"
    "    let total = width - n\n"
    "    var l = 0\n"
    "    if left and right { l = total / 2 } else if left { l = total }\n"
    "    var out = \"\"\n"
    "    var k = 0\n"
    "    while k < l { out = out + c; k = k + 1 }\n"
    "    out = out + s\n"
    "    k = 0\n"
    "    while k < total - l { out = out + c; k = k + 1 }\n"
    "    return out\n"
    "}\n"
    "fn __xs_p_case(s, mode) {\n"
    "    -- mode 0: upper, 1: lower, 2: swap, 3: title, 4: capitalize (ASCII)\n"
    "    let b = s.bytes()\n"
    "    var r = []\n"
    "    var after_space = true\n"
    "    var k = 0\n"
    "    for c in b {\n"
    "        let up = c >= 65 and c <= 90\n"
    "        let lo = c >= 97 and c <= 122\n"
    "        var d = c\n"
    "        if mode == 0 and lo { d = c - 32 }\n"
    "        if mode == 1 and up { d = c + 32 }\n"
    "        if mode == 2 { if up { d = c + 32 } else if lo { d = c - 32 } }\n"
    "        if mode == 3 {\n"
    "            if __xs_p_ws(c) { after_space = true }\n"
    "            else if after_space { if lo { d = c - 32 }; after_space = false }\n"
    "            else if up { d = c + 32 }\n"
    "        }\n"
    "        if mode == 4 { if k == 0 { if lo { d = c - 32 } } else if up { d = c + 32 } }\n"
    "        r.push(d)\n"
    "        k = k + 1\n"
    "    }\n"
    "    return __xs_b2s(r)\n"
    "}\n"
    "fn __xs_p_all_bytes(s, pred) {\n"
    "    let b = s.bytes()\n"
    "    if len(b) == 0 { return false }\n"
    "    for c in b { if !pred(c) { return false } }\n"
    "    return true\n"
    "}\n"
    "fn __xs_p_digit(c) { return c >= 48 and c <= 57 }\n"
    "fn __xs_p_alpha(c) { return (c >= 65 and c <= 90) or (c >= 97 and c <= 122) }\n"
    "fn __xs_p_cased(s, upper) {\n"
    "    var seen = false\n"
    "    for c in s.bytes() {\n"
    "        if __xs_p_alpha(c) {\n"
    "            seen = true\n"
    "            if upper and c >= 97 { return false }\n"
    "            if !upper and c <= 90 { return false }\n"
    "        }\n"
    "    }\n"
    "    return seen\n"
    "}\n"
    "fn __xs_p_digval(c) {\n"
    "    if c >= 48 and c <= 57 { return c - 48 }\n"
    "    if c >= 97 and c <= 122 { return c - 87 }\n"
    "    if c >= 65 and c <= 90 { return c - 55 }\n"
    "    return 99\n"
    "}\n"
    "-- strtoll: blanks, a sign, the digits there are; null when there are none\n"
    "fn __xs_p_parse_int(s, base, none) {\n"
    "    let b = s.bytes()\n"
    "    var i = 0\n"
    "    while i < len(b) and __xs_p_ws(b[i]) { i = i + 1 }\n"
    "    var neg = false\n"
    "    if i < len(b) and (b[i] == 43 or b[i] == 45) { neg = b[i] == 45; i = i + 1 }\n"
    "    var bs = base\n"
    "    if (bs == 16 or bs == 0) and i + 1 < len(b) and b[i] == 48 and (b[i + 1] == 120 or b[i + 1] == 88) {\n"
    "        i = i + 2\n"
    "        bs = 16\n"
    "    }\n"
    "    if bs == 0 { bs = 10 }\n"
    "    var v = 0\n"
    "    var any = false\n"
    "    while i < len(b) and __xs_p_digval(b[i]) < bs {\n"
    "        v = v * bs + __xs_p_digval(b[i])\n"
    "        any = true\n"
    "        i = i + 1\n"
    "    }\n"
    "    if !any { return none }\n"
    "    if neg { return -v }\n"
    "    return v\n"
    "}\n"
    "-- strtod: the longest number at the front; null when there is none\n"
    "fn __xs_p_parse_float(s, none) {\n"
    "    let b = s.bytes()\n"
    "    var i = 0\n"
    "    while i < len(b) and __xs_p_ws(b[i]) { i = i + 1 }\n"
    "    let r = __xs_p_strtod(b, i)\n"
    "    if r == null { return none }\n"
    "    return r[0]\n"
    "}\n"
    "fn __xs_p_split(s, sep) {\n"
    "    let b = s.bytes()\n"
    "    var r = []\n"
    "    if type(sep) != \"str\" { return __xs_p_split(s, \" \") }\n"
    "    let nb = sep.bytes()\n"
    "    if len(nb) == 0 {\n"
    "        for c in b { r.push(__xs_b2s([c])) }\n"
    "        return r\n"
    "    }\n"
    "    var i = 0\n"
    "    while true {\n"
    "        let p = __xs_p_find(b, nb, i)\n"
    "        if p < 0 {\n"
    "            r.push(__xs_p_bsub(b, i, len(b)))\n"
    "            return r\n"
    "        }\n"
    "        r.push(__xs_p_bsub(b, i, p))\n"
    "        i = p + len(nb)\n"
    "    }\n"
    "}\n"
    "fn __xs_p_replace(s, from, to, max) {\n"
    "    if type(from) != \"str\" or type(to) != \"str\" { return s }\n"
    "    let b = s.bytes()\n"
    "    let nb = from.bytes()\n"
    "    if len(nb) == 0 { return s }\n"
    "    var out = \"\"\n"
    "    var i = 0\n"
    "    var n = 0\n"
    "    while max < 0 or n < max {\n"
    "        let p = __xs_p_find(b, nb, i)\n"
    "        if p < 0 { break }\n"
    "        out = out + __xs_p_bsub(b, i, p) + to\n"
    "        i = p + len(nb)\n"
    "        n = n + 1\n"
    "    }\n"
    "    return out + __xs_p_bsub(b, i, len(b))\n"
    "}\n"
    "fn __xs_p_count(s, sub) {\n"
    "    if type(sub) != \"str\" { return 0 }\n"
    "    let b = s.bytes()\n"
    "    let nb = sub.bytes()\n"
    "    if len(nb) == 0 { return 0 }\n"
    "    var n = 0\n"
    "    var i = __xs_p_find(b, nb, 0)\n"
    "    while i >= 0 {\n"
    "        n = n + 1\n"
    "        i = __xs_p_find(b, nb, i + len(nb))\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "fn __xs_p_rfind(s, sub) {\n"
    "    if type(sub) != \"str\" { return -1 }\n"
    "    let b = s.bytes()\n"
    "    let nb = sub.bytes()\n"
    "    var i = len(b) - len(nb)\n"
    "    while i >= 0 {\n"
    "        if __xs_p_at(b, nb, i) { return i }\n"
    "        i = i - 1\n"
    "    }\n"
    "    return -1\n"
    "}\n"
    "fn __xs_p_slice_bounds(n, a, b) {\n"
    "    var i = __xs_p_int(a, 0)\n"
    "    var j = __xs_p_int(b, n)\n"
    "    if i < 0 { i = n + i }\n"
    "    if j < 0 { j = n + j }\n"
    "    if i < 0 { i = 0 }\n"
    "    if j > n { j = n }\n"
    "    return [i, j]\n"
    "}\n"
    "fn __xs_p_slice(o, a, b) {\n"
    "    if type(o) == \"str\" {\n"
    "        let by = o.bytes()\n"
    "        let bs = __xs_p_slice_bounds(len(by), a, b)\n"
    "        if bs[0] >= bs[1] { return \"\" }\n"
    "        return __xs_p_bsub(by, bs[0], bs[1])\n"
    "    }\n"
    "    let arr = __xs_p_arr(o)\n"
    "    let bs = __xs_p_slice_bounds(len(arr), a, b)\n"
    "    var r = []\n"
    "    var k = bs[0]\n"
    "    while k < bs[1] { r.push(arr[k]); k = k + 1 }\n"
    "    return r\n"
    "}\n"
    "fn __xs_p_num_sum(arr, start) {\n"
    "    var t = start\n"
    "    for x in arr {\n"
    "        if type(x) == \"int\" or type(x) == \"float\" { t = t + x }\n"
    "    }\n"
    "    return t\n"
    "}\n"
    "fn __xs_p_cmp(a, b) {\n"
    "    if a < b { return -1 }\n"
    "    if a > b { return 1 }\n"
    "    return 0\n"
    "}\n"
    "-- stable merge sort; cmp gives a number, less than 0 for a before b\n"
    "fn __xs_p_msort(arr, cmp) {\n"
    "    let n = len(arr)\n"
    "    if n < 2 {\n"
    "        var r = []\n"
    "        for x in arr { r.push(x) }\n"
    "        return r\n"
    "    }\n"
    "    let h = n / 2\n"
    "    let l = __xs_p_msort(__xs_p_slice(arr, 0, h), cmp)\n"
    "    let r = __xs_p_msort(__xs_p_slice(arr, h, n), cmp)\n"
    "    var out = []\n"
    "    var i = 0\n"
    "    var j = 0\n"
    "    while i < len(l) and j < len(r) {\n"
    "        let c = if cmp == null { __xs_p_cmp(l[i], r[j]) } else { cmp(l[i], r[j]) }\n"
    "        if c <= 0 { out.push(l[i]); i = i + 1 } else { out.push(r[j]); j = j + 1 }\n"
    "    }\n"
    "    while i < len(l) { out.push(l[i]); i = i + 1 }\n"
    "    while j < len(r) { out.push(r[j]); j = j + 1 }\n"
    "    return out\n"
    "}\n"
    "fn __xs_p_set_all(arr, items) {\n"
    "    while len(arr) > 0 { arr.pop() }\n"
    "    for x in items { arr.push(x) }\n"
    "}\n"
    "fn __xs_p_key(k) { return str(k) }\n"
    "\n"
    "-- strings\n"
    "fn __xs_m_length(o) { return len(o) }\n"
    "fn __xs_m_size(o) { return len(o) }\n"
    "fn __xs_m_len(o) { return len(o) }\n"
    "fn __xs_m_byte_len(o) { return len(o.bytes()) }\n"
    "fn __xs_m_bytes_len(o) { return len(o.bytes()) }\n"
    "fn __xs_m_char_len(o) { return len(o) }\n"
    "fn __xs_m_upper(o) { if __xs_p_ascii(o) { return o.upper() }; return __xs_p_ucase(o, true) }\n"
    "fn __xs_m_to_upper(o) { return __xs_m_upper(o) }\n"
    "fn __xs_m_lower(o) { if __xs_p_ascii(o) { return o.lower() }; return __xs_p_ucase(o, false) }\n"
    "fn __xs_m_to_lower(o) { return __xs_m_lower(o) }\n"
    "fn __xs_m_swap_case(o) { return __xs_p_case(o, 2) }\n"
    "fn __xs_m_title(o) { return __xs_p_case(o, 3) }\n"
    "fn __xs_m_capitalize(o) { return __xs_p_case(o, 4) }\n"
    "fn __xs_m_trim(o, cs = null) { return __xs_p_trim(o, cs, true, true) }\n"
    "fn __xs_m_trim_start(o, cs = null) { return __xs_p_trim(o, cs, true, false) }\n"
    "fn __xs_m_ltrim(o, cs = null) { return __xs_p_trim(o, cs, true, false) }\n"
    "fn __xs_m_trim_left(o, cs = null) { return __xs_p_trim(o, cs, true, false) }\n"
    "fn __xs_m_trim_end(o, cs = null) { return __xs_p_trim(o, cs, false, true) }\n"
    "fn __xs_m_rtrim(o, cs = null) { return __xs_p_trim(o, cs, false, true) }\n"
    "fn __xs_m_trim_right(o, cs = null) { return __xs_p_trim(o, cs, false, true) }\n"
    "fn __xs_m_starts_with(o, p = null) {\n"
    "    if type(p) != \"str\" { return false }\n"
    "    return __xs_p_at(o.bytes(), p.bytes(), 0)\n"
    "}\n"
    "fn __xs_m_startswith(o, p = null) { return __xs_m_starts_with(o, p) }\n"
    "fn __xs_m_ends_with(o, p = null) {\n"
    "    if type(p) != \"str\" { return false }\n"
    "    let b = o.bytes()\n"
    "    let nb = p.bytes()\n"
    "    if len(nb) > len(b) { return false }\n"
    "    return __xs_p_at(b, nb, len(b) - len(nb))\n"
    "}\n"
    "fn __xs_m_endswith(o, p = null) { return __xs_m_ends_with(o, p) }\n"
    "fn __xs_m_split(o, sep = null) { return __xs_p_split(o, sep) }\n"
    "fn __xs_m_replace(o, a = null, b = null, n = null) { return __xs_p_replace(o, a, b, __xs_p_int(n, -1)) }\n"
    "fn __xs_m_replace_all(o, a = null, b = null, n = null) { return __xs_p_replace(o, a, b, __xs_p_int(n, -1)) }\n"
    "fn __xs_m_replace_first(o, a = null, b = null) { return __xs_p_replace(o, a, b, 1) }\n"
    "fn __xs_m_replace_one(o, a = null, b = null) { return __xs_p_replace(o, a, b, 1) }\n"
    "fn __xs_m_graphemes(o) { return o.chars() }\n"
    "fn __xs_m_to_bytes(o) { return o.bytes() }\n"
    "fn __xs_m_to_chars(o) {\n"
    "    var r = []\n"
    "    for c in o.bytes() { r.push(__xs_b2s([c])) }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_parse_int(o, base = null) { return __xs_p_parse_int(o, __xs_p_int(base, 10), null) }\n"
    "fn __xs_m_parse(o, base = null) { return __xs_p_parse_int(o, __xs_p_int(base, 10), null) }\n"
    "fn __xs_m_parse_float(o) { return __xs_p_parse_float(o, null) }\n"
    "fn __xs_m_repeat(o, n = null) {\n"
    "    var out = \"\"\n"
    "    var k = 0\n"
    "    let m = __xs_p_int(n, 0)\n"
    "    while k < m { out = out + o; k = k + 1 }\n"
    "    return out\n"
    "}\n"
    "fn __xs_m_join(o, a = null) {\n"
    "    if __xs_p_kind(o) == \"s\" {\n"
    "        if __xs_p_kind(a) != \"a\" { return o }\n"
    "        return __xs_m_join(a, o)\n"
    "    }\n"
    "    let sep = if type(a) == \"str\" { a } else { \"\" }\n"
    "    var out = \"\"\n"
    "    var first = true\n"
    "    for x in __xs_p_arr(o) {\n"
    "        if !first { out = out + sep }\n"
    "        out = out + str(x)\n"
    "        first = false\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "fn __xs_m_substr(o, a = null, b = null) { return __xs_p_slice(o, a, b) }\n"
    "fn __xs_m_substring(o, a = null, b = null) { return __xs_p_slice(o, a, b) }\n"
    "fn __xs_m_find(o, x = null) {\n"
    "    if __xs_p_kind(o) == \"s\" {\n"
    "        if type(x) != \"str\" { return -1 }\n"
    "        return __xs_p_find(o.bytes(), x.bytes(), 0)\n"
    "    }\n"
    "    for v in __xs_p_arr(o) { if x(v) { return v } }\n"
    "    return null\n"
    "}\n"
    "fn __xs_m_rfind(o, x = null) { return __xs_p_rfind(o, x) }\n"
    "fn __xs_m_last_index_of(o, x = null) {\n"
    "    if __xs_p_kind(o) == \"s\" {\n"
    "        if type(x) != \"str\" or len(x) == 0 { return -1 }\n"
    "        return __xs_p_rfind(o, x)\n"
    "    }\n"
    "    var i = len(o) - 1\n"
    "    while i >= 0 { if o[i] == x { return i }; i = i - 1 }\n"
    "    return -1\n"
    "}\n"
    "fn __xs_m_to_str(o) {\n"
    "    if type(o) == \"str\" { return o }\n"
    "    return str(o)\n"
    "}\n"
    "fn __xs_m_to_string(o) { return __xs_m_to_str(o) }\n"
    "fn __xs_m_as_str(o) { return __xs_m_to_str(o) }\n"
    "fn __xs_m_lines(o) { return __xs_p_split(o, \"\\n\") }\n"
    "fn __xs_m_center(o, w = null, ch = null) { return __xs_p_pad(o, w, ch, true, true) }\n"
    "fn __xs_m_pad_left(o, w = null, ch = null) { return __xs_p_pad(o, w, ch, true, false) }\n"
    "fn __xs_m_lpad(o, w = null, ch = null) { return __xs_p_pad(o, w, ch, true, false) }\n"
    "fn __xs_m_pad_start(o, w = null, ch = null) { return __xs_p_pad(o, w, ch, true, false) }\n"
    "fn __xs_m_pad_right(o, w = null, ch = null) { return __xs_p_pad(o, w, ch, false, true) }\n"
    "fn __xs_m_rpad(o, w = null, ch = null) { return __xs_p_pad(o, w, ch, false, true) }\n"
    "fn __xs_m_pad_end(o, w = null, ch = null) { return __xs_p_pad(o, w, ch, false, true) }\n"
    "fn __xs_m_remove_prefix(o, p = null) {\n"
    "    if type(p) != \"str\" or !__xs_m_starts_with(o, p) { return o }\n"
    "    let b = o.bytes()\n"
    "    return __xs_p_bsub(b, len(p.bytes()), len(b))\n"
    "}\n"
    "fn __xs_m_remove_suffix(o, p = null) {\n"
    "    if type(p) != \"str\" or !__xs_m_ends_with(o, p) { return o }\n"
    "    let b = o.bytes()\n"
    "    return __xs_p_bsub(b, 0, len(b) - len(p.bytes()))\n"
    "}\n"
    "fn __xs_m_is_ascii(o) {\n"
    "    for c in o.bytes() { if c >= 128 { return false } }\n"
    "    return true\n"
    "}\n"
    "fn __xs_m_is_digit(o) { return __xs_p_all_bytes(o, __xs_p_digit) }\n"
    "fn __xs_m_is_numeric(o) { return __xs_p_all_bytes(o, __xs_p_digit) }\n"
    "fn __xs_m_is_alpha(o) { return __xs_p_all_bytes(o, __xs_p_alpha) }\n"
    "fn __xs_m_is_alnum(o) { return __xs_p_all_bytes(o, |c| __xs_p_alpha(c) or __xs_p_digit(c)) }\n"
    "fn __xs_m_is_space(o) { return __xs_p_all_bytes(o, __xs_p_ws) }\n"
    "fn __xs_m_is_whitespace(o) { return __xs_p_all_bytes(o, __xs_p_ws) }\n"
    "fn __xs_m_is_upper(o) { return __xs_p_cased(o, true) }\n"
    "fn __xs_m_is_lower(o) { return __xs_p_cased(o, false) }\n"
    "fn __xs_m_to_int(o) {\n"
    "    if type(o) == \"str\" { return __xs_p_parse_int(o, 10, 0) }\n"
    "    return int(o)\n"
    "}\n"
    "fn __xs_m_as_int(o) { return __xs_m_to_int(o) }\n"
    "fn __xs_m_to_float(o) {\n"
    "    if type(o) == \"str\" { return __xs_p_parse_float(o, 0.0) }\n"
    "    return float(o)\n"
    "}\n"
    "fn __xs_m_as_float(o) { return __xs_m_to_float(o) }\n"
    "fn __xs_m_char_at(o, i = null) {\n"
    "    let cs = o.chars()\n"
    "    var k = __xs_p_int(i, 0)\n"
    "    if k < 0 { k = len(cs) + k }\n"
    "    if k < 0 or k >= len(cs) { return null }\n"
    "    return cs[k]\n"
    "}\n"
    "fn __xs_m_truncate(o, n = null, suf = null) {\n"
    "    let b = o.bytes()\n"
    "    var m = __xs_p_int(n, len(b))\n"
    "    if m < 0 { m = 0 }\n"
    "    if len(b) <= m { return o }\n"
    "    let sb = if type(suf) == \"str\" { suf.bytes() } else { \"...\".bytes() }\n"
    "    var cut = m - len(sb)\n"
    "    if cut < 0 { cut = 0 }\n"
    "    var r = []\n"
    "    var k = 0\n"
    "    while k < cut { r.push(b[k]); k = k + 1 }\n"
    "    k = 0\n"
    "    while len(r) < m { r.push(sb[k]); k = k + 1 }\n"
    "    return __xs_b2s(r)\n"
    "}\n"
    "fn __xs_m_split_at(o, i = null) {\n"
    "    let b = o.bytes()\n"
    "    var k = __xs_p_int(i, 0)\n"
    "    if k < 0 { k = len(b) + k }\n"
    "    if k < 0 { k = 0 }\n"
    "    if k > len(b) { k = len(b) }\n"
    "    return (__xs_p_bsub(b, 0, k), __xs_p_bsub(b, k, len(b)))\n"
    "}\n"
    "fn __xs_m_format(o, ...args) {\n"
    "    let b = o.bytes()\n"
    "    var out = []\n"
    "    var ai = 0\n"
    "    var j = 0\n"
    "    let n = len(b)\n"
    "    while j < n {\n"
    "        let c = b[j]\n"
    "        if c == 123 and j + 1 < n and b[j + 1] == 123 { out.push(123); j = j + 2; continue }\n"
    "        if c == 125 and j + 1 < n and b[j + 1] == 125 { out.push(125); j = j + 2; continue }\n"
    "        if c == 123 and j + 1 < n {\n"
    "            var k = j + 1\n"
    "            while k < n and b[k] != 125 { k = k + 1 }\n"
    "            if k >= n { out.push(c); j = j + 1; continue }\n"
    "            var idx = -1\n"
    "            if k > j + 1 {\n"
    "                var v = 0\n"
    "                var ok = true\n"
    "                var q = j + 1\n"
    "                while q < k { if __xs_p_digit(b[q]) { v = v * 10 + b[q] - 48 } else { ok = false }; q = q + 1 }\n"
    "                if ok { idx = v }\n"
    "            }\n"
    "            if idx < 0 { idx = ai; ai = ai + 1 }\n"
    "            if idx < len(args) { for x in str(args[idx]).bytes() { out.push(x) } }\n"
    "            j = k + 1\n"
    "            continue\n"
    "        }\n"
    "        out.push(c)\n"
    "        j = j + 1\n"
    "    }\n"
    "    return __xs_b2s(out)\n"
    "}\n"
    "fn __xs_m_from_chars(o, a = null) {\n"
    "    let src = if __xs_p_kind(o) == \"s\" { a } else { o }\n"
    "    if __xs_p_kind(src) != \"a\" { return \"\" }\n"
    "    var r = []\n"
    "    for x in src {\n"
    "        if type(x) == \"str\" { for c in x.bytes() { r.push(c) } }\n"
    "        else if type(x) == \"int\" { r.push(x % 256) }\n"
    "    }\n"
    "    return __xs_b2s(r)\n"
    "}\n"
    "\n"
    "-- arrays (and strings / maps where the name is shared)\n"
    "fn __xs_m_to_array(o) {\n"
    "    if __xs_p_kind(o) == \"m\" { return __xs_m_entries(o) }\n"
    "    return __xs_p_arr(o)\n"
    "}\n"
    "fn __xs_m_append(o, x = null) { o.push(x) }\n"
    "fn __xs_m_add(o, x = null) { o.push(x) }\n"
    "fn __xs_m_prepend(o, x = null) { __xs_m_insert(o, 0, x) }\n"
    "fn __xs_m_total(o) {\n"
    "    if __xs_p_kind(o) == \"m\" { return __xs_p_num_sum(o.values(), 0) }\n"
    "    return __xs_p_num_sum(o, 0)\n"
    "}\n"
    "fn __xs_m_extend(o, other = null) {\n"
    "    if __xs_p_kind(other) == \"a\" { for x in __xs_p_arr(other) { o.push(x) } }\n"
    "}\n"
    "fn __xs_m_dedup(o) {\n"
    "    var r = []\n"
    "    for x in o { if len(r) == 0 or r[len(r) - 1] != x { r.push(x) } }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_unique(o) {\n"
    "    var r = []\n"
    "    for x in o {\n"
    "        var seen = false\n"
    "        for y in r { if y == x { seen = true; break } }\n"
    "        if !seen { r.push(x) }\n"
    "    }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_first(o) {\n"
    "    let a = __xs_p_arr(o)\n"
    "    if len(a) == 0 { return null }\n"
    "    return a[0]\n"
    "}\n"
    "fn __xs_m_head(o) { return __xs_m_first(o) }\n"
    "fn __xs_m_last(o) {\n"
    "    let a = __xs_p_arr(o)\n"
    "    if len(a) == 0 { return null }\n"
    "    return a[len(a) - 1]\n"
    "}\n"
    "fn __xs_m_tail(o) { return __xs_p_slice(o, 1, null) }\n"
    "fn __xs_m_init(o) {\n"
    "    let a = __xs_p_arr(o)\n"
    "    if len(a) == 0 { return [] }\n"
    "    return __xs_p_slice(a, 0, len(a) - 1)\n"
    "}\n"
    "fn __xs_m_is_empty(o) { return len(o) == 0 }\n"
    "fn __xs_m_contains(o, x = null) {\n"
    "    let k = __xs_p_kind(o)\n"
    "    if k == \"s\" {\n"
    "        if type(x) != \"str\" { return false }\n"
    "        return __xs_p_find(o.bytes(), x.bytes(), 0) >= 0\n"
    "    }\n"
    "    if k == \"m\" { return o.has(x) }\n"
    "    if type(o) == \"range\" {\n"
    "        if type(x) != \"int\" { return false }\n"
    "    }\n"
    "    for v in __xs_p_arr(o) {\n"
    "        if __xs_p_fn(x) { if x(v) { return true } }\n"
    "        else if v == x { return true }\n"
    "    }\n"
    "    return false\n"
    "}\n"
    "fn __xs_m_includes(o, x = null) { return __xs_m_contains(o, x) }\n"
    "fn __xs_m_index_of(o, x = null) {\n"
    "    if __xs_p_kind(o) == \"s\" { return __xs_m_find(o, x) }\n"
    "    var i = 0\n"
    "    for v in __xs_p_arr(o) {\n"
    "        if __xs_p_fn(x) { if x(v) { return i } }\n"
    "        else if v == x { return i }\n"
    "        i = i + 1\n"
    "    }\n"
    "    return -1\n"
    "}\n"
    "fn __xs_m_find_index(o, x = null) { return __xs_m_index_of(o, x) }\n"
    "fn __xs_m_map(o, f = null) {\n"
    "    if __xs_p_kind(o) == \"m\" {\n"
    "        var r = #{}\n"
    "        for k in o.keys() { r[k] = f(k, o[k]) }\n"
    "        return r\n"
    "    }\n"
    "    var r = []\n"
    "    for v in __xs_p_arr(o) { r.push(f(v)) }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_filter(o, f = null) {\n"
    "    if __xs_p_kind(o) == \"m\" {\n"
    "        var r = #{}\n"
    "        for k in o.keys() { if f(k, o[k]) { r[k] = o[k] } }\n"
    "        return r\n"
    "    }\n"
    "    var r = []\n"
    "    for v in __xs_p_arr(o) { if f(v) { r.push(v) } }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_reduce(o, a = null, b = null) {\n"
    "    let arr = __xs_p_arr(o)\n"
    "    var f = a\n"
    "    var acc = b\n"
    "    var i = 0\n"
    "    if b == null {\n"
    "        if len(arr) == 0 { return null }\n"
    "        acc = arr[0]\n"
    "        i = 1\n"
    "    } else if __xs_p_fn(b) and !__xs_p_fn(a) {\n"
    "        f = b\n"
    "        acc = a\n"
    "    }\n"
    "    while i < len(arr) { acc = f(acc, arr[i]); i = i + 1 }\n"
    "    return acc\n"
    "}\n"
    "fn __xs_m_fold(o, a = null, b = null) {\n"
    "    if b == null { return __xs_m_reduce(o, a, null) }\n"
    "    var acc = a\n"
    "    for v in __xs_p_arr(o) { acc = b(acc, v) }\n"
    "    return acc\n"
    "}\n"
    "fn __xs_m_any(o, f = null) {\n"
    "    for v in __xs_p_arr(o) { if f(v) { return true } }\n"
    "    return false\n"
    "}\n"
    "fn __xs_m_all(o, f = null) {\n"
    "    for v in __xs_p_arr(o) { if !f(v) { return false } }\n"
    "    return true\n"
    "}\n"
    "fn __xs_m_each(o, f = null) {\n"
    "    if __xs_p_kind(o) == \"m\" { for k in o.keys() { f(k, o[k]) }; return null }\n"
    "    for v in __xs_p_arr(o) { f(v) }\n"
    "    return null\n"
    "}\n"
    "fn __xs_m_for_each(o, f = null) { return __xs_m_each(o, f) }\n"
    "fn __xs_m_sort(o, f = null) {\n"
    "    __xs_p_set_all(o, __xs_p_msort(o, f))\n"
    "    return o\n"
    "}\n"
    "fn __xs_m_sorted(o, f = null) { return __xs_p_msort(__xs_p_arr(o), f) }\n"
    "fn __xs_m_sort_by(o, f = null) {\n"
    "    var pairs = []\n"
    "    for v in __xs_p_arr(o) { pairs.push([f(v), v]) }\n"
    "    var r = []\n"
    "    for p in __xs_p_msort(pairs, |x, y| __xs_p_cmp(x[0], y[0])) { r.push(p[1]) }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_reverse(o) {\n"
    "    if __xs_p_kind(o) == \"s\" { return __xs_m_reversed(o) }\n"
    "    let r = __xs_m_reversed(o)\n"
    "    __xs_p_set_all(o, r)\n"
    "    return o\n"
    "}\n"
    "fn __xs_m_reversed(o) {\n"
    "    if __xs_p_kind(o) == \"s\" {\n"
    "        let cs = o.chars()\n"
    "        var out = \"\"\n"
    "        var i = len(cs) - 1\n"
    "        while i >= 0 { out = out + cs[i]; i = i - 1 }\n"
    "        return out\n"
    "    }\n"
    "    let a = __xs_p_arr(o)\n"
    "    var r = []\n"
    "    var i = len(a) - 1\n"
    "    while i >= 0 { r.push(a[i]); i = i - 1 }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_slice(o, a = null, b = null) { return __xs_p_slice(o, a, b) }\n"
    "fn __xs_m_flatten(o) {\n"
    "    var r = []\n"
    "    for v in __xs_p_arr(o) {\n"
    "        if type(v) == \"array\" { for w in v { r.push(w) } } else { r.push(v) }\n"
    "    }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_flat(o) { return __xs_m_flatten(o) }\n"
    "fn __xs_m_step(o, n = null) {\n"
    "    let k = __xs_p_int(n, 1)\n"
    "    if k <= 0 { throw \"step() requires a positive integer\" }\n"
    "    let a = __xs_p_arr(o)\n"
    "    var r = []\n"
    "    var i = 0\n"
    "    while i < len(a) { r.push(a[i]); i = i + k }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_stride(o, n = null) { return __xs_m_step(o, n) }\n"
    "fn __xs_m_chunks(o, n = null) {\n"
    "    let k = __xs_p_int(n, 0)\n"
    "    if k <= 0 { throw \"chunks() requires a positive integer size\" }\n"
    "    return __xs_m_chunk(o, k)\n"
    "}\n"
    "fn __xs_m_chunk(o, n = null) {\n"
    "    var k = __xs_p_int(n, 1)\n"
    "    if k < 1 { k = 1 }\n"
    "    let a = __xs_p_arr(o)\n"
    "    var r = []\n"
    "    var i = 0\n"
    "    while i < len(a) {\n"
    "        r.push(__xs_p_slice(a, i, i + k))\n"
    "        i = i + k\n"
    "    }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_zip(o, other = null) {\n"
    "    if __xs_p_kind(other) != \"a\" { return o }\n"
    "    let a = __xs_p_arr(o)\n"
    "    let b = __xs_p_arr(other)\n"
    "    var r = []\n"
    "    var i = 0\n"
    "    while i < len(a) and i < len(b) { r.push((a[i], b[i])); i = i + 1 }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_zip_with(o, other = null, f = null) {\n"
    "    let a = __xs_p_arr(o)\n"
    "    let b = __xs_p_arr(other)\n"
    "    var r = []\n"
    "    var i = 0\n"
    "    while i < len(a) and i < len(b) { r.push(f(a[i], b[i])); i = i + 1 }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_enumerate(o, start = null) {\n"
    "    var i = __xs_p_int(start, 0)\n"
    "    var r = []\n"
    "    for v in __xs_p_arr(o) { r.push((i, v)); i = i + 1 }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_sum(o) { return __xs_p_num_sum(__xs_p_arr(o), 0) }\n"
    "fn __xs_m_product(o) {\n"
    "    var t = 1\n"
    "    for x in __xs_p_arr(o) { if type(x) == \"int\" or type(x) == \"float\" { t = t * x } }\n"
    "    return t\n"
    "}\n"
    "fn __xs_m_avg(o) {\n"
    "    let a = __xs_p_arr(o)\n"
    "    if len(a) == 0 { return 0.0 }\n"
    "    return float(__xs_p_num_sum(a, 0)) / len(a)\n"
    "}\n"
    "fn __xs_m_mean(o) { return __xs_m_avg(o) }\n"
    "fn __xs_m_to_map(o) {\n"
    "    if __xs_p_kind(o) == \"m\" { return o }\n"
    "    var r = #{}\n"
    "    for p in o {\n"
    "        if (type(p) == \"array\" or type(p) == \"tuple\") and len(p) >= 2 { r[__xs_p_key(p[0])] = p[1] }\n"
    "    }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_windows(o, n = null) {\n"
    "    var k = __xs_p_int(n, 2)\n"
    "    if k < 1 { k = 1 }\n"
    "    let a = __xs_p_arr(o)\n"
    "    var r = []\n"
    "    var i = 0\n"
    "    while i + k <= len(a) { r.push(__xs_p_slice(a, i, i + k)); i = i + 1 }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_window(o, n = null) { return __xs_m_windows(o, __xs_p_int(n, 1)) }\n"
    "fn __xs_m_pairwise(o) {\n"
    "    let a = __xs_p_arr(o)\n"
    "    var r = []\n"
    "    var i = 0\n"
    "    while i + 1 < len(a) { r.push((a[i], a[i + 1])); i = i + 1 }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_cycle(o, n = null) {\n"
    "    var k = __xs_p_int(n, 1)\n"
    "    var r = []\n"
    "    while k > 0 { for v in __xs_p_arr(o) { r.push(v) }; k = k - 1 }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_count_by(o, f = null) {\n"
    "    var r = #{}\n"
    "    for v in __xs_p_arr(o) {\n"
    "        let k = __xs_p_key(f(v))\n"
    "        r[k] = if r.has(k) { r[k] + 1 } else { 1 }\n"
    "    }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_frequencies(o) {\n"
    "    var r = #{}\n"
    "    for v in __xs_p_arr(o) {\n"
    "        let k = __xs_p_key(v)\n"
    "        r[k] = if r.has(k) { r[k] + 1 } else { 1 }\n"
    "    }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_group_by(o, f = null) {\n"
    "    var r = #{}\n"
    "    for v in __xs_p_arr(o) {\n"
    "        let k = __xs_p_key(f(v))\n"
    "        if !r.has(k) { r[k] = [] }\n"
    "        r[k].push(v)\n"
    "    }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_partition(o, f = null) {\n"
    "    var t = []\n"
    "    var e = []\n"
    "    for v in __xs_p_arr(o) { if f(v) { t.push(v) } else { e.push(v) } }\n"
    "    return (t, e)\n"
    "}\n"
    "fn __xs_m_min(o, x = null) {\n"
    "    if __xs_p_kind(o) == \"n\" {\n"
    "        if x == null { return o }\n"
    "        return if o <= x { o } else { x }\n"
    "    }\n"
    "    let a = __xs_p_arr(o)\n"
    "    if len(a) == 0 { return null }\n"
    "    var m = a[0]\n"
    "    for v in a { if v < m { m = v } }\n"
    "    return m\n"
    "}\n"
    "fn __xs_m_max(o, x = null) {\n"
    "    if __xs_p_kind(o) == \"n\" {\n"
    "        if x == null { return o }\n"
    "        return if o >= x { o } else { x }\n"
    "    }\n"
    "    let a = __xs_p_arr(o)\n"
    "    if len(a) == 0 { return null }\n"
    "    var m = a[0]\n"
    "    for v in a { if v > m { m = v } }\n"
    "    return m\n"
    "}\n"
    "fn __xs_m_min_by(o, f = null) {\n"
    "    let a = __xs_p_arr(o)\n"
    "    if len(a) == 0 { return null }\n"
    "    var best = a[0]\n"
    "    var bk = f(best)\n"
    "    for v in a { let k = f(v); if k < bk { best = v; bk = k } }\n"
    "    return best\n"
    "}\n"
    "fn __xs_m_max_by(o, f = null) {\n"
    "    let a = __xs_p_arr(o)\n"
    "    if len(a) == 0 { return null }\n"
    "    var best = a[0]\n"
    "    var bk = f(best)\n"
    "    for v in a { let k = f(v); if k > bk { best = v; bk = k } }\n"
    "    return best\n"
    "}\n"
    "fn __xs_m_sum_by(o, f = null) {\n"
    "    var t = 0\n"
    "    for v in __xs_p_arr(o) {\n"
    "        let x = f(v)\n"
    "        if type(x) == \"int\" or type(x) == \"float\" { t = t + x }\n"
    "    }\n"
    "    return t\n"
    "}\n"
    "fn __xs_m_count(o, x = null) {\n"
    "    let k = __xs_p_kind(o)\n"
    "    if k == \"s\" { return __xs_p_count(o, x) }\n"
    "    if k == \"m\" { return len(o) }\n"
    "    let a = __xs_p_arr(o)\n"
    "    if x == null { return len(a) }\n"
    "    var n = 0\n"
    "    for v in a {\n"
    "        if __xs_p_fn(x) { if x(v) { n = n + 1 } }\n"
    "        else if v == x { n = n + 1 }\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "fn __xs_m_take(o, n = null) {\n"
    "    var k = __xs_p_int(n, 0)\n"
    "    if k < 0 { k = 0 }\n"
    "    return __xs_p_slice(__xs_p_arr(o), 0, k)\n"
    "}\n"
    "fn __xs_m_drop(o, n = null) {\n"
    "    var k = __xs_p_int(n, 0)\n"
    "    if k < 0 { k = 0 }\n"
    "    let a = __xs_p_arr(o)\n"
    "    if k > len(a) { k = len(a) }\n"
    "    return __xs_p_slice(a, k, len(a))\n"
    "}\n"
    "fn __xs_m_skip(o, n = null) { return __xs_m_drop(o, n) }\n"
    "fn __xs_m_take_while(o, f = null) {\n"
    "    var r = []\n"
    "    for v in __xs_p_arr(o) { if !f(v) { break }; r.push(v) }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_drop_while(o, f = null) {\n"
    "    var r = []\n"
    "    var dropping = true\n"
    "    for v in __xs_p_arr(o) {\n"
    "        if dropping and f(v) { continue }\n"
    "        dropping = false\n"
    "        r.push(v)\n"
    "    }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_scan(o, init = null, f = null) {\n"
    "    var acc = init\n"
    "    var r = [acc]\n"
    "    for v in __xs_p_arr(o) { acc = f(acc, v); r.push(acc) }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_intersperse(o, x = null) {\n"
    "    var r = []\n"
    "    var first = true\n"
    "    for v in __xs_p_arr(o) {\n"
    "        if !first { r.push(x) }\n"
    "        r.push(v)\n"
    "        first = false\n"
    "    }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_rotate(o, n = null) {\n"
    "    let a = __xs_p_arr(o)\n"
    "    if len(a) == 0 { return [] }\n"
    "    let m = len(a)\n"
    "    let k = ((__xs_p_int(n, 0) % m) + m) % m\n"
    "    var r = __xs_p_slice(a, k, m)\n"
    "    for v in __xs_p_slice(a, 0, k) { r.push(v) }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_flat_map(o, f = null) {\n"
    "    var r = []\n"
    "    for v in __xs_p_arr(o) {\n"
    "        let x = f(v)\n"
    "        if type(x) == \"array\" { for w in x { r.push(w) } } else { r.push(x) }\n"
    "    }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_clear(o) {\n"
    "    if __xs_p_kind(o) == \"m\" { for k in o.keys() { o.delete(k) }; return null }\n"
    "    while len(o) > 0 { o.pop() }\n"
    "    return null\n"
    "}\n"
    "fn __xs_m_clone(o) {\n"
    "    if __xs_p_kind(o) == \"m\" {\n"
    "        var r = #{}\n"
    "        for k in o.keys() { r[k] = o[k] }\n"
    "        return r\n"
    "    }\n"
    "    if __xs_p_kind(o) == \"a\" {\n"
    "        var r = []\n"
    "        for v in __xs_p_arr(o) { r.push(v) }\n"
    "        return r\n"
    "    }\n"
    "    return o\n"
    "}\n"
    "fn __xs_m_copy(o) { return __xs_m_clone(o) }\n"
    "fn __xs_m_concat(o, ...others) {\n"
    "    var r = []\n"
    "    for v in __xs_p_arr(o) { r.push(v) }\n"
    "    for x in others { if type(x) == \"array\" { for v in x { r.push(v) } } }\n"
    "    return r\n"
    "}\n"
    "\n"
    "-- maps\n"
    "fn __xs_m_entries(o) {\n"
    "    var r = []\n"
    "    for k in o.keys() { r.push((k, o[k])) }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_items(o) { return __xs_m_entries(o) }\n"
    "fn __xs_m_to_pairs(o) { return __xs_m_entries(o) }\n"
    "fn __xs_m_has(o, k = null) { return o.has(k) }\n"
    "fn __xs_m_contains_key(o, k = null) { return o.has(k) }\n"
    "fn __xs_m_has_key(o, k = null) { return o.has(k) }\n"
    "fn __xs_m_get_or(o, k = null, d = null) { if o.has(k) { return o[k] }; return d }\n"
    "fn __xs_m_get(o, k = null, d = null) {\n"
    "    let kind = __xs_p_kind(o)\n"
    "    if kind == \"m\" { if o.has(k) { return o[k] }; return d }\n"
    "    if kind != \"a\" { throw \"no method 'get'\" }\n"
    "    let a = __xs_p_arr(o)\n"
    "    if type(k) != \"int\" { return d }\n"
    "    var i = k\n"
    "    if i < 0 { i = len(a) + i }\n"
    "    if i < 0 or i >= len(a) { return d }\n"
    "    return a[i]\n"
    "}\n"
    "fn __xs_m_set(o, k = null, v = null) {\n"
    "    if __xs_p_kind(o) != \"m\" { throw \"no method 'set'\" }\n"
    "    o[k] = v\n"
    "    return null\n"
    "}\n"
    "fn __xs_m_insert(o, a = null, b = null) {\n"
    "    if __xs_p_kind(o) == \"m\" { o[a] = b; return null }\n"
    "    let arr = o\n"
    "    var i = __xs_p_int(a, 0)\n"
    "    if i < 0 { i = len(arr) + i }\n"
    "    if i < 0 { i = 0 }\n"
    "    if i > len(arr) { i = len(arr) }\n"
    "    let rest = __xs_p_slice(arr, i, len(arr))\n"
    "    while len(arr) > i { arr.pop() }\n"
    "    arr.push(b)\n"
    "    for v in rest { arr.push(v) }\n"
    "    return null\n"
    "}\n"
    "fn __xs_m_merge(o, other = null) {\n"
    "    var r = #{}\n"
    "    for k in o.keys() { r[k] = o[k] }\n"
    "    if __xs_p_kind(other) == \"m\" { for k in other.keys() { r[k] = other[k] } }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_union(o, other = null) {\n"
    "    var r = #{}\n"
    "    for k in o.keys() { r[k] = o[k] }\n"
    "    for k in other.keys() { if !r.has(k) { r[k] = other[k] } }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_intersection(o, other = null) {\n"
    "    var r = #{}\n"
    "    for k in o.keys() { if other.has(k) { r[k] = o[k] } }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_difference(o, other = null) {\n"
    "    var r = #{}\n"
    "    for k in o.keys() { if !other.has(k) { r[k] = o[k] } }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_most_common(o, n = null) {\n"
    "    var pairs = []\n"
    "    for k in o.keys() { if k != \"_type\" { pairs.push((k, o[k])) } }\n"
    "    let s = __xs_p_msort(pairs, |x, y| __xs_p_cmp(y[1], x[1]))\n"
    "    return __xs_p_slice(s, 0, __xs_p_int(n, len(s)))\n"
    "}\n"
    "fn __xs_m_remove(o, x = null) {\n"
    "    if __xs_p_kind(o) == \"m\" { o.delete(x); return null }\n"
    "    var i = __xs_p_int(x, -1)\n"
    "    if type(x) != \"int\" { return null }\n"
    "    if i < 0 { i = len(o) + i }\n"
    "    if i < 0 or i >= len(o) { return null }\n"
    "    let v = o[i]\n"
    "    let rest = __xs_p_slice(o, i + 1, len(o))\n"
    "    while len(o) > i { o.pop() }\n"
    "    for w in rest { o.push(w) }\n"
    "    return v\n"
    "}\n"
    "\n"
    "-- numbers\n"
    "fn __xs_m_abs(o) { if o < 0 { return -o }; return o }\n"
    "fn __xs_m_clamp(o, lo = null, hi = null) {\n"
    "    if o < lo { return lo }\n"
    "    if o > hi { return hi }\n"
    "    return o\n"
    "}\n"
    "fn __xs_m_digits(o) {\n"
    "    var n = int(o)\n"
    "    if n < 0 { n = -n }\n"
    "    var r = []\n"
    "    for c in str(n).bytes() { r.push(c - 48) }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_is_even(o) { return o % 2 == 0 }\n"
    "fn __xs_m_is_odd(o) { return o % 2 != 0 }\n"
    "fn __xs_m_is_nan(o) { return type(o) == \"float\" and o != o }\n"
    "fn __xs_m_is_inf(o) { return type(o) == \"float\" and o == o and (o - o) != (o - o) }\n"
    "fn __xs_m_pow(o, e = null) { return __xs_p_pow(o, e) }\n"
    "fn __xs_m_sqrt(o) { return __xs_libm(\"sqrt\", float(o)) }\n"
    "fn __xs_m_sign(o) {\n"
    "    if o > 0 { return 1 }\n"
    "    if o < 0 { return -1 }\n"
    "    return 0\n"
    "}\n"
    "fn __xs_p_radix(o, base, pre) {\n"
    "    var n = int(o)\n"
    "    var neg = n < 0\n"
    "    if neg { n = -n }\n"
    "    var ds = []\n"
    "    if n == 0 { ds.push(48) }\n"
    "    while n > 0 {\n"
    "        let d = n % base\n"
    "        ds.push(if d < 10 { 48 + d } else { 87 + d })\n"
    "        n = n / base\n"
    "    }\n"
    "    var r = if neg { \"-\" + pre } else { pre }\n"
    "    var i = len(ds) - 1\n"
    "    while i >= 0 { r = r + __xs_b2s([ds[i]]); i = i - 1 }\n"
    "    return r\n"
    "}\n"
    "fn __xs_m_to_hex(o) { return __xs_p_radix(o, 16, \"0x\") }\n"
    "fn __xs_m_to_oct(o) { return __xs_p_radix(o, 8, \"0o\") }\n"
    "fn __xs_m_to_bin(o) { return __xs_p_radix(o, 2, \"0b\") }\n"
    "fn __xs_m_to_char(o) { return __xs_b2s([int(o) % 256]) }\n"
    "fn __xs_m_chr(o) { return __xs_b2s([int(o) % 256]) }\n"
    "fn __xs_m_trunc(o) { return int(o) }\n"
    "fn __xs_m_is_a(o, t = null) {\n"
    "    let ty = type(o)\n"
    "    if ty == \"str\" { return t == \"str\" or t == \"String\" }\n"
    "    if ty == \"array\" { return t == \"array\" or t == \"Array\" or t == \"List\" }\n"
    "    if ty == \"int\" { return t == \"int\" or t == \"Int\" }\n"
    "    if ty == \"float\" { return t == \"float\" or t == \"Float\" }\n"
    "    return ty == t\n"
    "}\n"
    "\n"
    "-- floats from text, rounded to nearest as strtod does: the number is\n"
    "-- worked out exactly (big ints) and its 53 bits taken from that\n"
    "fn __xs_p_bitlen(x) {\n"
    "    var n = 0\n"
    "    while (1 << (n + 64)) <= x { n = n + 64 }\n"
    "    while (1 << n) <= x { n = n + 1 }\n"
    "    return n\n"
    "}\n"
    "-- the double nearest num / den (both > 0), as its bits\n"
    "fn __xs_p_ratio_bits(num, den) {\n"
    "    var k = 53 - (__xs_p_bitlen(num) - __xs_p_bitlen(den))\n"
    "    var q = 0\n"
    "    var r = 0\n"
    "    var d = den\n"
    "    while true {\n"
    "        let a = if k >= 0 { num << k } else { num }\n"
    "        d = if k >= 0 { den } else { den << (0 - k) }\n"
    "        q = a / d\n"
    "        r = a % d\n"
    "        if q >= (1 << 53) { k = k - 1 } else if q < (1 << 52) { k = k + 1 } else { break }\n"
    "    }\n"
    "    -- q * 2^-k with q in [2^52, 2^53): the exponent of its top bit\n"
    "    var e = 52 - k\n"
    "    if e < -1022 {\n"
    "        -- subnormal: round(num / den * 2^1074), in 2^-1074 steps\n"
    "        let a = num << 1074\n"
    "        d = den\n"
    "        q = a / d\n"
    "        r = a % d\n"
    "        if 2 * r > d or (2 * r == d and q % 2 == 1) { q = q + 1 }\n"
    "        return q\n"
    "    }\n"
    "    if 2 * r > d or (2 * r == d and q % 2 == 1) { q = q + 1 }\n"
    "    if q == (1 << 53) { q = 1 << 52; e = e + 1 }\n"
    "    if e > 1023 { return 2047 << 52 }\n"
    "    return ((e + 1023) << 52) + (q - (1 << 52))\n"
    "}\n"
    "fn __xs_p_lower(c) { if c >= 65 and c <= 90 { return c + 32 }; return c }\n"
    "fn __xs_p_word_at(b, i, w) {\n"
    "    let wb = w.bytes()\n"
    "    if i + len(wb) > len(b) { return false }\n"
    "    var k = 0\n"
    "    while k < len(wb) { if __xs_p_lower(b[i + k]) != wb[k] { return false }; k = k + 1 }\n"
    "    return true\n"
    "}\n"
    "fn __xs_p_signed(neg, bits) {\n"
    "    let f = __xs_bits2f(bits)\n"
    "    if neg { return -f }\n"
    "    return f\n"
    "}\n"
    "-- strtod from byte i of b: [value, the byte after it], or null\n"
    "fn __xs_p_strtod(b, i0) {\n"
    "    var i = i0\n"
    "    let n = len(b)\n"
    "    var neg = false\n"
    "    if i < n and (b[i] == 43 or b[i] == 45) { neg = b[i] == 45; i = i + 1 }\n"
    "    if __xs_p_word_at(b, i, \"infinity\") { return [__xs_p_signed(neg, 2047 << 52), i + 8] }\n"
    "    if __xs_p_word_at(b, i, \"inf\") { return [__xs_p_signed(neg, 2047 << 52), i + 3] }\n"
    "    if __xs_p_word_at(b, i, \"nan\") { return [__xs_p_signed(neg, (2047 << 52) + (1 << 51)), i + 3] }\n"
    "    var hex = false\n"
    "    if i + 1 < n and b[i] == 48 and (b[i + 1] == 120 or b[i + 1] == 88) {\n"
    "        let d = if i + 2 < n { __xs_p_digval(b[i + 2]) } else { 99 }\n"
    "        let dot = i + 3 < n and b[i + 2] == 46 and __xs_p_digval(b[i + 3]) < 16\n"
    "        if d < 16 or dot { hex = true; i = i + 2 }\n"
    "    }\n"
    "    let base = if hex { 16 } else { 10 }\n"
    "    var m = 0\n"
    "    var exp = 0\n"
    "    var any = false\n"
    "    while i < n and __xs_p_digval(b[i]) < base { m = m * base + __xs_p_digval(b[i]); any = true; i = i + 1 }\n"
    "    if i < n and b[i] == 46 {\n"
    "        i = i + 1\n"
    "        while i < n and __xs_p_digval(b[i]) < base {\n"
    "            m = m * base + __xs_p_digval(b[i])\n"
    "            exp = exp - 1\n"
    "            any = true\n"
    "            i = i + 1\n"
    "        }\n"
    "    }\n"
    "    if !any { return null }\n"
    "    let emark = if hex { 112 } else { 101 }\n"
    "    if i < n and __xs_p_lower(b[i]) == emark {\n"
    "        var j = i + 1\n"
    "        var eneg = false\n"
    "        if j < n and (b[j] == 43 or b[j] == 45) { eneg = b[j] == 45; j = j + 1 }\n"
    "        if j < n and __xs_p_digit(b[j]) {\n"
    "            var e = 0\n"
    "            while j < n and __xs_p_digit(b[j]) { if e < 100000 { e = e * 10 + b[j] - 48 }; j = j + 1 }\n"
    "            -- a hex mantissa's digits are 4 bits each; its exponent is in bits\n"
    "            if hex { exp = exp * 4 }\n"
    "            exp = if eneg { exp - e } else { exp + e }\n"
    "            i = j\n"
    "        } else if hex { exp = exp * 4 }\n"
    "    } else if hex { exp = exp * 4 }\n"
    "    if m == 0 { return [__xs_p_signed(neg, 0), i] }\n"
    "    if exp > 400 and !hex { return [__xs_p_signed(neg, 2047 << 52), i] }\n"
    "    if exp < -400 - len(str(m)) and !hex { return [__xs_p_signed(neg, 0), i] }\n"
    "    let bits = if hex {\n"
    "        if exp >= 0 { __xs_p_ratio_bits(m << exp, 1) } else { __xs_p_ratio_bits(m, 1 << (0 - exp)) }\n"
    "    } else {\n"
    "        if exp >= 0 { __xs_p_ratio_bits(m * 10 ** exp, 1) } else { __xs_p_ratio_bits(m, 10 ** (0 - exp)) }\n"
    "    }\n"
    "    return [__xs_p_signed(neg, bits), i]\n"
    "}\n"
    "-- float(x): a string is all number (blanks around it allowed)\n"
    "fn __xs_p_float(v) {\n"
    "    if type(v) != \"str\" { return float(v) }\n"
    "    let b = v.bytes()\n"
    "    var i = 0\n"
    "    var j = len(b)\n"
    "    while i < j and __xs_p_ws(b[i]) { i = i + 1 }\n"
    "    while j > i and __xs_p_ws(b[j - 1]) { j = j - 1 }\n"
    "    if i == j { throw \"float(): empty string\" }\n"
    "    let r = __xs_p_strtod(b, i)\n"
    "    if r == null or r[1] != j { throw \"float(): trailing characters in '\" + v + \"'\" }\n"
    "    return r[0]\n"
    "}\n"
    "\n"
    "-- ---- floats to the last bit, without a C library ----\n"
    "-- double-double numbers [hi, lo] (about 106 bits) and the functions of\n"
    "-- the math module on them, for the targets that have no libm (wasm),\n"
    "-- or whose own isn't the C one (erf / gamma for js)\n"
    "let __xs_p_PI = [3.141592653589793, 1.2246467991473532e-16]\n"
    "let __xs_p_PIO2 = [1.5707963267948966, 6.123233995736766e-17]\n"
    "let __xs_p_PIO4 = [0.7853981633974483, 3.061616997868383e-17]\n"
    "let __xs_p_LN2 = [0.6931471805599453, 2.3190468138462996e-17]\n"
    "let __xs_p_LN10 = [2.302585092994046, -2.1707562233822494e-16]\n"
    "let __xs_p_TWO_OVER_SQRTPI = [1.1283791670955126, 1.533545961316588e-17]\n"
    "let __xs_p_HALF_LN_2PI = [0.9189385332046728, -3.8782941580672414e-17]\n"
    "let __xs_p_EULER = [0.5772156649015329, -4.942915152430645e-18]\n"
    "let __xs_p_PIO2_PARTS = [1.5707963267341256, 6.077100506303966e-11, 2.0222662487111665e-21, 8.478427660348229e-32]\n"
    "let __xs_p_INV_FACT = [[1.0, 0.0], [1.0, 0.0], [0.5, 0.0], [0.16666666666666666, 9.25185853854297e-18], [0.041666666666666664, 2.3129646346357427e-18], [0.008333333333333333, 1.1564823173178714e-19], [0.001388888888888889, -5.300543954373577e-20], [0.0001984126984126984, 1.7209558293420705e-22], [2.48015873015873e-05, 2.1511947866775882e-23], [2.7557319223985893e-06, -1.858393274046472e-22], [2.755731922398589e-07, 2.3767714622250297e-23], [2.505210838544172e-08, -1.448814070935912e-24], [2.08767569878681e-09, -1.20734505911326e-25], [1.6059043836821613e-10, 1.2585294588752098e-26], [1.1470745597729725e-11, 2.0655512752830745e-28], [7.647163731819816e-13, 7.03872877733453e-30], [4.779477332387385e-14, 4.399205485834081e-31], [2.8114572543455206e-15, 1.6508842730861433e-31], [1.5619206968586225e-16, 1.1910679660273754e-32], [8.22063524662433e-18, 2.2141894119604265e-34], [4.110317623312165e-19, 1.4412973378659527e-36], [1.9572941063391263e-20, -1.3643503830087908e-36], [8.896791392450574e-22, -7.911402614872376e-38], [3.868170170630684e-23, -8.843177655482344e-40], [1.6117375710961184e-24, -3.6846573564509766e-41], [6.446950284384474e-26, -1.9330404233703465e-42], [2.4795962632247976e-27, -1.2953730964765229e-43], [9.183689863795546e-29, 1.4303150396787322e-45], [3.279889237069838e-30, 1.5117542744029879e-46], [1.1309962886447716e-31, 1.0498015412959506e-47], [3.7699876288159054e-33, 2.5870347832750324e-49], [1.216125041553518e-34, 5.586290567888806e-51], [3.8003907548547434e-36, 1.7457158024652518e-52], [1.151633562077195e-37, -6.09957445788454e-54]]\n"
    "let __xs_p_INV_ODD = [[1.0, 0.0], [0.3333333333333333, 1.850371707708594e-17], [0.2, -1.1102230246251566e-17], [0.14285714285714285, 7.93016446160826e-18], [0.1111111111111111, 6.1679056923619804e-18], [0.09090909090909091, -2.523234146875356e-18], [0.07692307692307693, -4.270088556250602e-18], [0.06666666666666667, 9.251858538542971e-19], [0.058823529411764705, 8.163404592832033e-19], [0.05263157894736842, 2.921639538487254e-18], [0.047619047619047616, 2.64338815386942e-18], [0.043478260869565216, 1.206764157201257e-18], [0.04, -8.326672684688674e-19], [0.037037037037037035, 2.05596856412066e-18], [0.034482758620689655, 4.785444071660157e-19], [0.03225806451612903, 8.953411488912552e-19], [0.030303030303030304, -8.410780489584519e-19], [0.02857142857142857, 8.921435019309293e-19], [0.02702702702702703, -1.50030138462859e-18], [0.02564102564102564, 8.896017825522087e-19], [0.024390243902439025, -8.46206573647223e-19], [0.023255813953488372, 3.2273925134452225e-19], [0.022222222222222223, -8.480870326997723e-19], [0.02127659574468085, 5.167261417803255e-19], [0.02040816326530612, 1.6285159162231251e-18], [0.0196078431372549, 2.7211348642773444e-19], [0.018867924528301886, 7.20073895688486e-19], [0.01818181818181818, 8.831319514063744e-19], [0.017543859649122806, 9.73879846162418e-19], [0.01694915254237288, 5.880418562633244e-20], [0.01639344262295082, -8.531426931033477e-19], [0.015873015873015872, 8.8112938462314e-19], [0.015384615384615385, -8.540177112501205e-19], [0.014925373134328358, 2.8480534680216236e-19], [0.014492753623188406, -1.7598643959185e-19], [0.014084507042253521, -3.17625425178852e-19], [0.0136986301369863, 7.604267291953127e-19], [0.013333333333333334, -8.557969148152249e-19], [0.012987012987012988, -8.5609729983271e-19], [0.012658227848101266, 1.9762672511128181e-19]]\n"
    "let __xs_p_ZETA = [[1.6449340668482264, 3.040672350398476e-17], [1.2020569031595942, 4.875891010379532e-17], [1.0823232337111381, 4.748512042855365e-17], [1.03692775514337, -6.276789020377768e-17], [1.0173430619844492, -9.758599166441531e-17], [1.008349277381923, -9.91714730971456e-17], [1.0040773561979444, -2.0171748307737844e-17], [1.0020083928260821, 9.730706638450415e-17], [1.000994575127818, 1.0936913170647002e-16], [1.0004941886041194, 3.6892951619089984e-17], [1.000246086553308, 3.556599124383171e-18], [1.0001227133475785, -2.8892675017121097e-17], [1.0000612481350588, -1.0638574497072141e-16], [1.000030588236307, 4.844379113994946e-17], [1.0000152822594086, 4.081759142430904e-17], [1.0000076371976379, 4.445368846945116e-17], [1.000003817293265, -4.059356892188128e-17], [1.0000019082127165, 4.7953030346953085e-17], [1.0000009539620338, 6.109003488414959e-17], [1.0000004769329869, -9.364445234503575e-17], [1.0000002384505027, 5.127581332745354e-17], [1.000000119219926, 3.3864704218068844e-17], [1.000000059608189, -1.1495873729944047e-19], [1.0000000298035034, 7.1703371444536e-17], [1.0000000149015549, -5.056714709585073e-17], [1.0000000074507118, -3.5449909326522075e-17], [1.000000003725334, -1.646062723884849e-17], [1.0000000018626598, -8.066183307691242e-17], [1.0000000009313275, -2.7177118683442012e-17], [1.0000000004656628, 6.488340467426726e-17], [1.000000000232831, 9.562457107023127e-17], [1.0000000001164155, -4.214453454172514e-17], [1.0000000000582077, 5.996555960166587e-17], [1.0000000000291038, 1.9988237293256014e-17], [1.000000000014552, 6.662675132429289e-18], [1.000000000007276, 2.2208740551112005e-18], [1.000000000003638, 7.40286938238577e-19], [1.000000000001819, 2.4676120947175475e-19], [1.0000000000009095, 8.225346069033828e-20]]\n"
    "let __xs_p_STIRLING = [[0.08333333333333333, 4.625929269271485e-18], [-0.002777777777777778, 1.0601087908747154e-19], [0.0007936507936507937, 6.883823317368282e-22], [-0.0005952380952380953, 5.36938218754726e-20], [0.0008417508417508417, 3.6870174889237694e-20], [-0.0019175269175269176, 1.0675702776872475e-19], [0.00641025641025641, 2.2240044563805217e-19], [-0.029550653594771242, 4.861760957508855e-19], [0.17964437236883057, -6.401600482710946e-19], [-1.3924322169059011, 1.5837056989230303e-17], [13.402864044168393, -6.154114101993966e-16], [-156.84828462600203, 9.391823141715389e-15], [2193.1033333333335, -1.3339255626002948e-13], [-36108.77125372499, 5.897583353514365e-13], [691472.268851313, 2.5585296305158e-11], [-15238221.539407415, -8.76774522490625e-10], [382900751.39141417, -2.4082684757733585e-08], [-10882266035.784391, 3.141830930219749e-07], [347320283765.00226, -6.048528997747748e-06]]\n"
    "let __xs_p_PIO2_BIG = 43462410223071345360909576011862240337982196919972617725808644399562904102239273517578431681847085380324905883968853743801721844822585858628453729139401219834094436172907261889487894685393189879098654819333670189519427476600812378128389168297087684577129571113225988153270280344960501598032399824768795362958854053418727191985460074724208317441095666048889150212401553313025929382668610426099060008365829698051235393056834\n"
    "fn __xs_p_inf() { return __xs_bits2f(2047 << 52) }\n"
    "fn __xs_p_nan() { return __xs_bits2f((2047 << 52) + (1 << 51)) }\n"
    "fn __xs_p_isnan(x) { return x != x }\n"
    "fn __xs_p_isinf(x) { return x == __xs_p_inf() or x == -__xs_p_inf() }\n"
    "fn __xs_p_fabs(x) { if x < 0.0 or (x == 0.0 and __xs_f2bits(x) < 0) { return -x }; return x }\n"
    "fn __xs_p_signbit(x) { return __xs_f2bits(x) < 0 }\n"
    "fn __xs_p_copysign(x, y) { if __xs_p_signbit(x) != __xs_p_signbit(y) { return -x }; return x }\n"
    "fn __xs_p_pow2(n) { return __xs_bits2f((n + 1023) << 52) }\n"
    "fn __xs_p_ldexp(x, n) {\n"
    "    var y = x\n"
    "    var k = n\n"
    "    while k > 1023 { y = y * __xs_p_pow2(1023); k = k - 1023 }\n"
    "    while k < -1022 { y = y * __xs_p_pow2(-1022); k = k + 1022 }\n"
    "    return y * __xs_p_pow2(k)\n"
    "}\n"
    "-- [m, e]: x = m * 2^e, 0.5 <= |m| < 1 (x finite, not 0)\n"
    "fn __xs_p_frexp(x) {\n"
    "    var ax = __xs_p_fabs(x)\n"
    "    var b = __xs_f2bits(ax)\n"
    "    var e = b >> 52\n"
    "    if e == 0 {\n"
    "        ax = ax * __xs_p_pow2(54)\n"
    "        b = __xs_f2bits(ax)\n"
    "        e = (b >> 52) - 54\n"
    "    }\n"
    "    let m = __xs_bits2f((b & 4503599627370495) + (1022 << 52))\n"
    "    return [if x < 0.0 { -m } else { m }, e - 1022]\n"
    "}\n"
    "-- [n, e]: x = n * 2^e exactly, n an int\n"
    "fn __xs_p_exact(x) {\n"
    "    if x == 0.0 { return [0, 0] }\n"
    "    let fe = __xs_p_frexp(x)\n"
    "    return [int(fe[0] * 9007199254740992.0), fe[1] - 53]\n"
    "}\n"
    "\n"
    "-- double-double arithmetic\n"
    "fn __xs_p_ts(a, b) {\n"
    "    let s = a + b\n"
    "    let v = s - a\n"
    "    return [s, (a - (s - v)) + (b - v)]\n"
    "}\n"
    "fn __xs_p_qts(a, b) {\n"
    "    let s = a + b\n"
    "    return [s, b - (s - a)]\n"
    "}\n"
    "fn __xs_p_sp(a) {\n"
    "    let t = 134217729.0 * a\n"
    "    let h = t - (t - a)\n"
    "    return [h, a - h]\n"
    "}\n"
    "fn __xs_p_tp(a, b) {\n"
    "    let p = a * b\n"
    "    let x = __xs_p_sp(a)\n"
    "    let y = __xs_p_sp(b)\n"
    "    return [p, ((x[0] * y[0] - p) + x[0] * y[1] + x[1] * y[0]) + x[1] * y[1]]\n"
    "}\n"
    "fn __xs_p_add(x, y) {\n"
    "    let s = __xs_p_ts(x[0], y[0])\n"
    "    let t = __xs_p_ts(x[1], y[1])\n"
    "    let u = __xs_p_qts(s[0], s[1] + t[0])\n"
    "    return __xs_p_qts(u[0], u[1] + t[1])\n"
    "}\n"
    "fn __xs_p_neg(x) { return [-x[0], -x[1]] }\n"
    "fn __xs_p_sub(x, y) { return __xs_p_add(x, [-y[0], -y[1]]) }\n"
    "fn __xs_p_mul(x, y) {\n"
    "    let p = __xs_p_tp(x[0], y[0])\n"
    "    return __xs_p_qts(p[0], p[1] + (x[0] * y[1] + x[1] * y[0]))\n"
    "}\n"
    "fn __xs_p_mulf(x, f) {\n"
    "    let p = __xs_p_tp(x[0], f)\n"
    "    return __xs_p_qts(p[0], p[1] + x[1] * f)\n"
    "}\n"
    "fn __xs_p_div(x, y) {\n"
    "    let q1 = x[0] / y[0]\n"
    "    var r = __xs_p_sub(x, __xs_p_mulf(y, q1))\n"
    "    let q2 = r[0] / y[0]\n"
    "    r = __xs_p_sub(r, __xs_p_mulf(y, q2))\n"
    "    let q3 = r[0] / y[0]\n"
    "    return __xs_p_add(__xs_p_qts(q1, q2), [q3, 0.0])\n"
    "}\n"
    "fn __xs_p_scale(x, f) { return [x[0] * f, x[1] * f] }\n"
    "fn __xs_p_ddsqrt(x) {\n"
    "    if x[0] <= 0.0 { return [0.0, 0.0] }\n"
    "    let a = __xs_libm(\"sqrt\", x[0])\n"
    "    let r = __xs_p_sub(x, __xs_p_tp(a, a))\n"
    "    return __xs_p_qts(a, r[0] / (2.0 * a))\n"
    "}\n"
    "-- (v.hi + v.lo) * 2^k, rounded once\n"
    "fn __xs_p_round_dd(v, k) {\n"
    "    let h = v[0]\n"
    "    if h == 0.0 { return __xs_p_ldexp(h, k) }\n"
    "    let e = __xs_p_frexp(h)[1] + k\n"
    "    if e > 1024 { return __xs_p_copysign(__xs_p_inf(), h) }\n"
    "    if e >= -1020 { return __xs_p_ldexp(h, k) + __xs_p_ldexp(v[1], k) }\n"
    "    if e < -1080 { return __xs_p_copysign(0.0, h) }\n"
    "    let a = __xs_p_exact(h)\n"
    "    let b = __xs_p_exact(v[1])\n"
    "    var lo = a[1]\n"
    "    if v[1] != 0.0 and b[1] < lo { lo = b[1] }\n"
    "    var num = a[0] << (a[1] - lo)\n"
    "    if v[1] != 0.0 { num = num + (b[0] << (b[1] - lo)) }\n"
    "    let neg = num < 0\n"
    "    if neg { num = -num }\n"
    "    let ex = lo + k\n"
    "    let bits = if ex >= 0 { __xs_p_ratio_bits(num << ex, 1) } else { __xs_p_ratio_bits(num, 1 << (0 - ex)) }\n"
    "    let f = __xs_bits2f(bits)\n"
    "    if neg { return -f }\n"
    "    return f\n"
    "}\n"
    "\n"
    "-- exp: x = k ln2 + r, r / 2^10 into the series, squared back ten times\n"
    "-- ([s, k]: e^x = (1 + s) 2^k)\n"
    "fn __xs_p_exp_core(x) {\n"
    "    let k = (x[0] / __xs_p_LN2[0] + 0.5).floor()\n"
    "    var r = __xs_p_sub(x, __xs_p_mulf(__xs_p_LN2, float(k)))\n"
    "    r = __xs_p_scale(r, 0.0009765625)\n"
    "    var t = __xs_p_INV_FACT[12]\n"
    "    var n = 11\n"
    "    while n >= 1 { t = __xs_p_add(__xs_p_INV_FACT[n], __xs_p_mul(t, r)); n = n - 1 }\n"
    "    var s = __xs_p_mul(t, r)\n"
    "    var i = 0\n"
    "    while i < 10 { s = __xs_p_add(__xs_p_mul(s, s), __xs_p_scale(s, 2.0)); i = i + 1 }\n"
    "    return [s, k]\n"
    "}\n"
    "fn __xs_p_exp_ddv(x) {\n"
    "    let c = __xs_p_exp_core(x)\n"
    "    return __xs_p_round_dd(__xs_p_add([1.0, 0.0], c[0]), c[1])\n"
    "}\n"
    "fn __xs_p_dd_exp(x) {\n"
    "    if x != x { return x }\n"
    "    if x > 709.7827128933841 { return __xs_p_inf() }\n"
    "    if x < -745.1332191019412 { return 0.0 }\n"
    "    return __xs_p_exp_ddv([x, 0.0])\n"
    "}\n"
    "fn __xs_p_dd_expm1(x) {\n"
    "    if x != x { return x }\n"
    "    if x > 709.7827128933841 { return __xs_p_inf() }\n"
    "    if x < -40.0 { return -1.0 }\n"
    "    if __xs_p_fabs(x) < 1e-300 { return x }\n"
    "    let c = __xs_p_exp_core([x, 0.0])\n"
    "    -- (1 + s) 2^k - 1\n"
    "    let p = __xs_p_ldexp(1.0, c[1])\n"
    "    let v = __xs_p_sub(__xs_p_add(__xs_p_scale(c[0], p), [p, 0.0]), [1.0, 0.0])\n"
    "    return v[0] + v[1]\n"
    "}\n"
    "\n"
    "-- log: x = m 2^e, m near 1; log m = 2 atanh((m - 1) / (m + 1))\n"
    "fn __xs_p_log_dd(x) {\n"
    "    let fe = __xs_p_frexp(x)\n"
    "    var m = fe[0] * 2.0\n"
    "    var e = fe[1] - 1\n"
    "    if m > 1.4142135623730951 { m = m * 0.5; e = e + 1 }\n"
    "    let z = __xs_p_div([m - 1.0, 0.0], __xs_p_ts(m, 1.0))\n"
    "    let z2 = __xs_p_mul(z, z)\n"
    "    var t = __xs_p_INV_ODD[24]\n"
    "    var k = 23\n"
    "    while k >= 0 { t = __xs_p_add(__xs_p_INV_ODD[k], __xs_p_mul(t, z2)); k = k - 1 }\n"
    "    let lm = __xs_p_scale(__xs_p_mul(t, z), 2.0)\n"
    "    return __xs_p_add(__xs_p_mulf(__xs_p_LN2, float(e)), lm)\n"
    "}\n"
    "fn __xs_p_log_ddv(v) { return __xs_p_add(__xs_p_log_dd(v[0]), [v[1] / v[0], 0.0]) }\n"
    "fn __xs_p_log_edge(x) {\n"
    "    if x != x { return x }\n"
    "    if x < 0.0 { return __xs_p_nan() }\n"
    "    if x == 0.0 { return -__xs_p_inf() }\n"
    "    if x == __xs_p_inf() { return x }\n"
    "    return null\n"
    "}\n"
    "fn __xs_p_dd_log(x) {\n"
    "    let s = __xs_p_log_edge(x)\n"
    "    if s != null { return s }\n"
    "    let v = __xs_p_log_dd(x)\n"
    "    return v[0] + v[1]\n"
    "}\n"
    "fn __xs_p_dd_log2(x) {\n"
    "    let s = __xs_p_log_edge(x)\n"
    "    if s != null { return s }\n"
    "    let v = __xs_p_div(__xs_p_log_dd(x), __xs_p_LN2)\n"
    "    return v[0] + v[1]\n"
    "}\n"
    "fn __xs_p_dd_log10(x) {\n"
    "    let s = __xs_p_log_edge(x)\n"
    "    if s != null { return s }\n"
    "    let v = __xs_p_div(__xs_p_log_dd(x), __xs_p_LN10)\n"
    "    return v[0] + v[1]\n"
    "}\n"
    "fn __xs_p_dd_log1p(x) {\n"
    "    if x != x { return x }\n"
    "    if x < -1.0 { return __xs_p_nan() }\n"
    "    if x == -1.0 { return -__xs_p_inf() }\n"
    "    if x == __xs_p_inf() { return x }\n"
    "    if __xs_p_fabs(x) < 1e-300 { return x }\n"
    "    let v = __xs_p_log_ddv(__xs_p_ts(1.0, x))\n"
    "    return v[0] + v[1]\n"
    "}\n"
    "\n"
    "-- x ** y as C's pow does it\n"
    "fn __xs_p_is_int_float(y) { return y == y and !__xs_p_isinf(y) and y.floor() == y }\n"
    "fn __xs_p_is_odd_float(y) {\n"
    "    if !__xs_p_is_int_float(y) or __xs_p_fabs(y) >= 9007199254740992.0 { return false }\n"
    "    return y.floor() % 2 != 0\n"
    "}\n"
    "fn __xs_p_dd_pow(x, y) {\n"
    "    if y == 0.0 or x == 1.0 { return 1.0 }\n"
    "    if x != x or y != y { return __xs_p_nan() }\n"
    "    let inf = __xs_p_inf()\n"
    "    let yodd = __xs_p_is_odd_float(y)\n"
    "    if x == 0.0 {\n"
    "        if y < 0.0 { return if yodd { __xs_p_copysign(inf, x) } else { inf } }\n"
    "        return if yodd { x } else { 0.0 }\n"
    "    }\n"
    "    if __xs_p_isinf(y) {\n"
    "        if x == -1.0 { return 1.0 }\n"
    "        let big = __xs_p_fabs(x) > 1.0\n"
    "        if (y > 0.0) == big { return inf }\n"
    "        return 0.0\n"
    "    }\n"
    "    if __xs_p_isinf(x) {\n"
    "        let neg = x < 0.0 and yodd\n"
    "        if y < 0.0 { return if neg { -0.0 } else { 0.0 } }\n"
    "        return if neg { -inf } else { inf }\n"
    "    }\n"
    "    if x < 0.0 and !__xs_p_is_int_float(y) { return __xs_p_nan() }\n"
    "    let neg = x < 0.0 and yodd\n"
    "    let ax = __xs_p_fabs(x)\n"
    "    if y == 0.5 { return __xs_libm(\"sqrt\", ax) }\n"
    "    var r = 0.0\n"
    "    if __xs_p_is_int_float(y) and __xs_p_fabs(y) <= 64.0 {\n"
    "        -- exactly: (n 2^e)^k, rounded once\n"
    "        let ex = __xs_p_exact(ax)\n"
    "        let k = int(__xs_p_fabs(y))\n"
    "        let lg = float(ex[1] + __xs_p_bitlen(ex[0])) * float(k)\n"
    "        if y > 0.0 and lg > 1100.0 { r = inf }\n"
    "        else if y < 0.0 and lg > 1200.0 { r = 0.0 }\n"
    "        else if y > 0.0 and lg < -1200.0 { r = 0.0 }\n"
    "        else if y < 0.0 and lg < -1100.0 { r = inf }\n"
    "        else {\n"
    "            let num = ex[0] ** k\n"
    "            let e2 = ex[1] * k\n"
    "            var bits = 0\n"
    "            if y > 0.0 {\n"
    "                bits = if e2 >= 0 { __xs_p_ratio_bits(num << e2, 1) } else { __xs_p_ratio_bits(num, 1 << (0 - e2)) }\n"
    "            } else {\n"
    "                bits = if e2 >= 0 { __xs_p_ratio_bits(1, num << e2) } else { __xs_p_ratio_bits(1 << (0 - e2), num) }\n"
    "            }\n"
    "            r = __xs_bits2f(bits)\n"
    "        }\n"
    "    } else {\n"
    "        let l = __xs_p_mulf(__xs_p_log_dd(ax), y)\n"
    "        if l[0] > 709.79 { r = inf }\n"
    "        else if l[0] < -745.2 { r = 0.0 }\n"
    "        else {\n"
    "            let c = __xs_p_exp_core(l)\n"
    "            r = __xs_p_round_dd(__xs_p_add([1.0, 0.0], c[0]), c[1])\n"
    "        }\n"
    "    }\n"
    "    if neg { return -r }\n"
    "    return r\n"
    "}\n"
    "-- a ** b on every kind of number, as the interpreter does it\n"
    "fn __xs_p_pow(a, b) {\n"
    "    let ta = type(a)\n"
    "    let tb = type(b)\n"
    "    if ta == \"int\" and tb == \"int\" and b >= 0 { return a ** b }\n"
    "    if (ta != \"int\" and ta != \"float\") or (tb != \"int\" and tb != \"float\") { return a ** b }\n"
    "    return __xs_p_dd_pow(float(a), float(b))\n"
    "}\n"
    "\n"
    "-- sin / cos: x = n pi/2 + r, |r| <= pi/4 (pi in four 33-bit pieces, or\n"
    "-- to 1400 bits past 2^20)\n"
    "fn __xs_p_trig_reduce(x) {\n"
    "    let ax = __xs_p_fabs(x)\n"
    "    if ax <= 0.7853981633974483 { return [[x, 0.0], 0] }\n"
    "    if ax < 1048576.0 {\n"
    "        let k = (x * 0.6366197723675814 + 0.5).floor()\n"
    "        var r = [x, 0.0]\n"
    "        for p in __xs_p_PIO2_PARTS { r = __xs_p_sub(r, __xs_p_tp(float(k), p)) }\n"
    "        return [r, ((k % 4) + 4) % 4]\n"
    "    }\n"
    "    let ex = __xs_p_exact(ax)\n"
    "    let big = __xs_p_PIO2_BIG\n"
    "    let X = ex[0] << (ex[1] + 1400)\n"
    "    let q = (X + big / 2) / big\n"
    "    let rem = X - q * big\n"
    "    let rneg = rem < 0\n"
    "    let ar = if rneg { -rem } else { rem }\n"
    "    var hi = __xs_bits2f(__xs_p_ratio_bits(ar, 1 << 1400))\n"
    "    let hx = __xs_p_exact(hi)\n"
    "    let rest = ar - (hx[0] << (hx[1] + 1400))\n"
    "    var lo = 0.0\n"
    "    if rest != 0 {\n"
    "        let rn = rest < 0\n"
    "        let lb = __xs_bits2f(__xs_p_ratio_bits(if rn { -rest } else { rest }, 1 << 1400))\n"
    "        lo = if rn { -lb } else { lb }\n"
    "    }\n"
    "    var r = [hi, lo]\n"
    "    if rneg { r = __xs_p_neg(r) }\n"
    "    var n = q % 4\n"
    "    if x < 0.0 { r = __xs_p_neg(r); n = (4 - n) % 4 }\n"
    "    return [r, n]\n"
    "}\n"
    "fn __xs_p_sin_dd(r) {\n"
    "    let r2 = __xs_p_mul(r, r)\n"
    "    var t = __xs_p_neg(__xs_p_INV_FACT[27])\n"
    "    var n = 25\n"
    "    while n >= 1 {\n"
    "        let c = if (n / 2) % 2 == 0 { __xs_p_INV_FACT[n] } else { __xs_p_neg(__xs_p_INV_FACT[n]) }\n"
    "        t = __xs_p_add(c, __xs_p_mul(t, r2))\n"
    "        n = n - 2\n"
    "    }\n"
    "    return __xs_p_mul(t, r)\n"
    "}\n"
    "fn __xs_p_cos_dd(r) {\n"
    "    let r2 = __xs_p_mul(r, r)\n"
    "    var t = __xs_p_INV_FACT[28]\n"
    "    var n = 26\n"
    "    while n >= 0 {\n"
    "        let c = if (n / 2) % 2 == 0 { __xs_p_INV_FACT[n] } else { __xs_p_neg(__xs_p_INV_FACT[n]) }\n"
    "        t = __xs_p_add(c, __xs_p_mul(t, r2))\n"
    "        n = n - 2\n"
    "    }\n"
    "    return t\n"
    "}\n"
    "fn __xs_p_sincos(x, want_cos) {\n"
    "    if x != x or __xs_p_isinf(x) { return __xs_p_nan() }\n"
    "    if !want_cos and __xs_p_fabs(x) < 1e-150 { return x }\n"
    "    let red = __xs_p_trig_reduce(x)\n"
    "    let n = (red[1] + (if want_cos { 1 } else { 0 })) % 4\n"
    "    var v = if n % 2 == 0 { __xs_p_sin_dd(red[0]) } else { __xs_p_cos_dd(red[0]) }\n"
    "    if n >= 2 { v = __xs_p_neg(v) }\n"
    "    return v[0] + v[1]\n"
    "}\n"
    "fn __xs_p_dd_sin(x) { return __xs_p_sincos(x, false) }\n"
    "fn __xs_p_dd_cos(x) { return __xs_p_sincos(x, true) }\n"
    "fn __xs_p_dd_tan(x) {\n"
    "    if x != x or __xs_p_isinf(x) { return __xs_p_nan() }\n"
    "    if __xs_p_fabs(x) < 1e-150 { return x }\n"
    "    let red = __xs_p_trig_reduce(x)\n"
    "    let s = __xs_p_sin_dd(red[0])\n"
    "    let c = __xs_p_cos_dd(red[0])\n"
    "    let v = if red[1] % 2 == 0 { __xs_p_div(s, c) } else { __xs_p_neg(__xs_p_div(c, s)) }\n"
    "    return v[0] + v[1]\n"
    "}\n"
    "\n"
    "-- atan: past 1 by pi/2 - atan(1/x), then halved three times, then the series\n"
    "fn __xs_p_atan_dd(x) {\n"
    "    var a = x\n"
    "    var flip = false\n"
    "    if __xs_p_fabs(a[0]) > 1.0 { a = __xs_p_div([1.0, 0.0], a); flip = true }\n"
    "    var i = 0\n"
    "    while i < 3 {\n"
    "        let d = __xs_p_add([1.0, 0.0], __xs_p_ddsqrt(__xs_p_add([1.0, 0.0], __xs_p_mul(a, a))))\n"
    "        a = __xs_p_div(a, d)\n"
    "        i = i + 1\n"
    "    }\n"
    "    let a2 = __xs_p_mul(a, a)\n"
    "    var t = __xs_p_INV_ODD[18]\n"
    "    var k = 17\n"
    "    while k >= 0 {\n"
    "        let c = if k % 2 == 0 { __xs_p_INV_ODD[k] } else { __xs_p_neg(__xs_p_INV_ODD[k]) }\n"
    "        t = __xs_p_add(c, __xs_p_mul(t, a2))\n"
    "        k = k - 1\n"
    "    }\n"
    "    var v = __xs_p_scale(__xs_p_mul(t, a), 8.0)\n"
    "    if flip {\n"
    "        let h = if x[0] > 0.0 { __xs_p_PIO2 } else { __xs_p_neg(__xs_p_PIO2) }\n"
    "        v = __xs_p_sub(h, v)\n"
    "    }\n"
    "    return v\n"
    "}\n"
    "fn __xs_p_dd_atan(x) {\n"
    "    if x != x { return x }\n"
    "    if __xs_p_isinf(x) { return __xs_p_copysign(__xs_p_PIO2[0], x) }\n"
    "    if __xs_p_fabs(x) < 1e-150 { return x }\n"
    "    let v = __xs_p_atan_dd([x, 0.0])\n"
    "    return v[0] + v[1]\n"
    "}\n"
    "fn __xs_p_atan2_dd(y, x) {\n"
    "    -- y and x dd, x != 0 or y != 0\n"
    "    if __xs_p_fabs(y[0]) <= __xs_p_fabs(x[0]) {\n"
    "        let a = __xs_p_atan_dd(__xs_p_div(y, x))\n"
    "        if x[0] > 0.0 { return a }\n"
    "        let p = if y[0] < 0.0 or (y[0] == 0.0 and __xs_p_signbit(y[0])) { __xs_p_neg(__xs_p_PI) } else { __xs_p_PI }\n"
    "        return __xs_p_add(a, p)\n"
    "    }\n"
    "    let a = __xs_p_atan_dd(__xs_p_div(x, y))\n"
    "    let h = if y[0] > 0.0 { __xs_p_PIO2 } else { __xs_p_neg(__xs_p_PIO2) }\n"
    "    return __xs_p_sub(h, a)\n"
    "}\n"
    "fn __xs_p_dd_atan2(y, x) {\n"
    "    if x != x or y != y { return __xs_p_nan() }\n"
    "    let pi = __xs_p_PI[0]\n"
    "    if y == 0.0 {\n"
    "        if __xs_p_signbit(x) { return __xs_p_copysign(pi, y) }\n"
    "        return y\n"
    "    }\n"
    "    if x == 0.0 { return __xs_p_copysign(__xs_p_PIO2[0], y) }\n"
    "    if __xs_p_isinf(x) {\n"
    "        if __xs_p_isinf(y) {\n"
    "            let q = if x > 0.0 { __xs_p_PIO4[0] } else { 2.356194490192345 }\n"
    "            return __xs_p_copysign(q, y)\n"
    "        }\n"
    "        if x > 0.0 { return __xs_p_copysign(0.0, y) }\n"
    "        return __xs_p_copysign(pi, y)\n"
    "    }\n"
    "    if __xs_p_isinf(y) { return __xs_p_copysign(__xs_p_PIO2[0], y) }\n"
    "    -- scale both alike so the quotient has room\n"
    "    let ey = __xs_p_frexp(y)[1]\n"
    "    let ex = __xs_p_frexp(x)[1]\n"
    "    var sy = y\n"
    "    var sx = x\n"
    "    if ey > 900 or ex > 900 { sy = __xs_p_ldexp(y, -600); sx = __xs_p_ldexp(x, -600) }\n"
    "    if ey < -900 and ex < -900 { sy = __xs_p_ldexp(y, 600); sx = __xs_p_ldexp(x, 600) }\n"
    "    let v = __xs_p_atan2_dd([sy, 0.0], [sx, 0.0])\n"
    "    return v[0] + v[1]\n"
    "}\n"
    "fn __xs_p_dd_asin(x) {\n"
    "    if x != x or __xs_p_fabs(x) > 1.0 { return __xs_p_nan() }\n"
    "    if __xs_p_fabs(x) < 1e-150 { return x }\n"
    "    let c = __xs_p_ddsqrt(__xs_p_mul(__xs_p_ts(1.0, -x), __xs_p_ts(1.0, x)))\n"
    "    if c[0] == 0.0 { return __xs_p_copysign(__xs_p_PIO2[0], x) }\n"
    "    let v = __xs_p_atan2_dd([x, 0.0], c)\n"
    "    return v[0] + v[1]\n"
    "}\n"
    "fn __xs_p_dd_acos(x) {\n"
    "    if x != x or __xs_p_fabs(x) > 1.0 { return __xs_p_nan() }\n"
    "    if x == 1.0 { return 0.0 }\n"
    "    let s = __xs_p_ddsqrt(__xs_p_mul(__xs_p_ts(1.0, -x), __xs_p_ts(1.0, x)))\n"
    "    if x == 0.0 { return __xs_p_PIO2[0] }\n"
    "    let v = __xs_p_atan2_dd(s, [x, 0.0])\n"
    "    return v[0] + v[1]\n"
    "}\n"
    "\n"
    "-- hyperbolic functions, on exp / expm1 / log1p\n"
    "fn __xs_p_dd_sinh(x) {\n"
    "    if x != x or __xs_p_isinf(x) { return x }\n"
    "    let ax = __xs_p_fabs(x)\n"
    "    if ax < 1e-150 { return x }\n"
    "    if ax > 710.5 { return __xs_p_copysign(__xs_p_inf(), x) }\n"
    "    var v = [0.0, 0.0]\n"
    "    if ax < 1.0 {\n"
    "        -- (em1 + em1 / (em1 + 1)) / 2, em1 = e^|x| - 1\n"
    "        let c = __xs_p_exp_core([ax, 0.0])\n"
    "        let p = __xs_p_ldexp(1.0, c[1])\n"
    "        let em1 = __xs_p_sub(__xs_p_add(__xs_p_scale(c[0], p), [p, 0.0]), [1.0, 0.0])\n"
    "        v = __xs_p_scale(__xs_p_add(em1, __xs_p_div(em1, __xs_p_add(em1, [1.0, 0.0]))), 0.5)\n"
    "        let r = v[0] + v[1]\n"
    "        return __xs_p_copysign(r, x)\n"
    "    }\n"
    "    -- (e^|x| - e^-|x|) / 2, worked out as e^(|x| - ln 2)\n"
    "    let c = __xs_p_exp_core(__xs_p_sub([ax, 0.0], __xs_p_LN2))\n"
    "    let e = __xs_p_add([1.0, 0.0], c[0])\n"
    "    let k = c[1]\n"
    "    -- minus e^-|x| / 2 = 1 / (4 (e 2^k))\n"
    "    let inv = __xs_p_div([__xs_p_ldexp(0.25, 0 - 2 * k), 0.0], e)\n"
    "    let r = __xs_p_round_dd(__xs_p_sub(e, inv), k)\n"
    "    return __xs_p_copysign(r, x)\n"
    "}\n"
    "fn __xs_p_dd_cosh(x) {\n"
    "    if x != x { return x }\n"
    "    let ax = __xs_p_fabs(x)\n"
    "    if __xs_p_isinf(x) { return ax }\n"
    "    if ax > 710.5 { return __xs_p_inf() }\n"
    "    let c = __xs_p_exp_core(__xs_p_sub([ax, 0.0], __xs_p_LN2))\n"
    "    let e = __xs_p_add([1.0, 0.0], c[0])\n"
    "    let k = c[1]\n"
    "    let inv = __xs_p_div([__xs_p_ldexp(0.25, 0 - 2 * k), 0.0], e)\n"
    "    return __xs_p_round_dd(__xs_p_add(e, inv), k)\n"
    "}\n"
    "fn __xs_p_dd_tanh(x) {\n"
    "    if x != x { return x }\n"
    "    let ax = __xs_p_fabs(x)\n"
    "    if ax < 1e-150 { return x }\n"
    "    if ax > 40.0 { return __xs_p_copysign(1.0, x) }\n"
    "    -- em1(2|x|) / (em1(2|x|) + 2)\n"
    "    let c = __xs_p_exp_core([2.0 * ax, 0.0])\n"
    "    let p = __xs_p_ldexp(1.0, c[1])\n"
    "    let em1 = __xs_p_sub(__xs_p_add(__xs_p_scale(c[0], p), [p, 0.0]), [1.0, 0.0])\n"
    "    let v = __xs_p_div(em1, __xs_p_add(em1, [2.0, 0.0]))\n"
    "    return __xs_p_copysign(v[0] + v[1], x)\n"
    "}\n"
    "fn __xs_p_dd_asinh(x) {\n"
    "    if x != x or __xs_p_isinf(x) { return x }\n"
    "    let ax = __xs_p_fabs(x)\n"
    "    if ax < 1e-150 { return x }\n"
    "    var v = [0.0, 0.0]\n"
    "    if ax > 1e150 {\n"
    "        v = __xs_p_add(__xs_p_log_dd(ax), __xs_p_LN2)\n"
    "    } else {\n"
    "        -- log1p(|x| + x^2 / (1 + sqrt(1 + x^2)))\n"
    "        let x2 = __xs_p_tp(ax, ax)\n"
    "        let q = __xs_p_div(x2, __xs_p_add([1.0, 0.0], __xs_p_ddsqrt(__xs_p_add([1.0, 0.0], x2))))\n"
    "        let w = __xs_p_add(__xs_p_add([1.0, 0.0], [ax, 0.0]), q)\n"
    "        v = __xs_p_log_ddv(w)\n"
    "        if ax < 0.5 {\n"
    "            -- near 0, log1p of the small part keeps its bits\n"
    "            let small = __xs_p_add([ax, 0.0], q)\n"
    "            v = __xs_p_log1p_dd(small)\n"
    "        }\n"
    "    }\n"
    "    return __xs_p_copysign(v[0] + v[1], x)\n"
    "}\n"
    "-- log(1 + y) for a small dd y\n"
    "fn __xs_p_log1p_dd(y) {\n"
    "    -- 2 atanh(y / (2 + y))\n"
    "    let z = __xs_p_div(y, __xs_p_add([2.0, 0.0], y))\n"
    "    let z2 = __xs_p_mul(z, z)\n"
    "    var t = __xs_p_INV_ODD[30]\n"
    "    var k = 29\n"
    "    while k >= 0 { t = __xs_p_add(__xs_p_INV_ODD[k], __xs_p_mul(t, z2)); k = k - 1 }\n"
    "    return __xs_p_scale(__xs_p_mul(t, z), 2.0)\n"
    "}\n"
    "fn __xs_p_dd_acosh(x) {\n"
    "    if x != x { return x }\n"
    "    if x < 1.0 { return __xs_p_nan() }\n"
    "    if x == 1.0 { return 0.0 }\n"
    "    if __xs_p_isinf(x) { return x }\n"
    "    if x > 1e150 {\n"
    "        let v = __xs_p_add(__xs_p_log_dd(x), __xs_p_LN2)\n"
    "        return v[0] + v[1]\n"
    "    }\n"
    "    -- log(x + sqrt(x^2 - 1)); x^2 - 1 = (x - 1)(x + 1)\n"
    "    let xm1 = __xs_p_ts(x, -1.0)\n"
    "    let s = __xs_p_ddsqrt(__xs_p_mul(xm1, __xs_p_ts(x, 1.0)))\n"
    "    if x < 1.1 {\n"
    "        let v = __xs_p_log1p_dd(__xs_p_add(xm1, s))\n"
    "        return v[0] + v[1]\n"
    "    }\n"
    "    let v = __xs_p_log_ddv(__xs_p_add([x, 0.0], s))\n"
    "    return v[0] + v[1]\n"
    "}\n"
    "fn __xs_p_dd_atanh(x) {\n"
    "    if x != x { return x }\n"
    "    let ax = __xs_p_fabs(x)\n"
    "    if ax > 1.0 { return __xs_p_nan() }\n"
    "    if ax == 1.0 { return __xs_p_copysign(__xs_p_inf(), x) }\n"
    "    if ax < 1e-150 { return x }\n"
    "    -- log1p(2|x| / (1 - |x|)) / 2 (whose series is atanh's own)\n"
    "    let q = __xs_p_div([2.0 * ax, 0.0], __xs_p_ts(1.0, -ax))\n"
    "    let v = __xs_p_scale(__xs_p_log1p_dd(q), 0.5)\n"
    "    if ax >= 0.25 {\n"
    "        let w = __xs_p_scale(__xs_p_log_ddv(__xs_p_div(__xs_p_ts(1.0, ax), __xs_p_ts(1.0, -ax))), 0.5)\n"
    "        return __xs_p_copysign(w[0] + w[1], x)\n"
    "    }\n"
    "    return __xs_p_copysign(v[0] + v[1], x)\n"
    "}\n"
    "\n"
    "-- the rest of the C library's floating point\n"
    "fn __xs_p_dd_cbrt(x) {\n"
    "    if x != x or __xs_p_isinf(x) or x == 0.0 { return x }\n"
    "    let ax = __xs_p_fabs(x)\n"
    "    -- exp(log |x| / 3), then a Newton step in dd\n"
    "    let l = __xs_p_div(__xs_p_log_dd(ax), [3.0, 0.0])\n"
    "    let c = __xs_p_exp_core(l)\n"
    "    var y = __xs_p_add([1.0, 0.0], c[0])\n"
    "    y = [__xs_p_ldexp(y[0], c[1]), __xs_p_ldexp(y[1], c[1])]\n"
    "    let y2 = __xs_p_mul(y, y)\n"
    "    let d = __xs_p_div(__xs_p_sub(__xs_p_mul(y2, y), [ax, 0.0]), __xs_p_scale(y2, 3.0))\n"
    "    y = __xs_p_sub(y, d)\n"
    "    return __xs_p_copysign(y[0] + y[1], x)\n"
    "}\n"
    "fn __xs_p_dd_hypot(x, y) {\n"
    "    if __xs_p_isinf(x) or __xs_p_isinf(y) { return __xs_p_inf() }\n"
    "    if x != x or y != y { return __xs_p_nan() }\n"
    "    var ax = __xs_p_fabs(x)\n"
    "    var ay = __xs_p_fabs(y)\n"
    "    if ax == 0.0 { return ay }\n"
    "    if ay == 0.0 { return ax }\n"
    "    var k = 0\n"
    "    let e = if ax > ay { __xs_p_frexp(ax)[1] } else { __xs_p_frexp(ay)[1] }\n"
    "    if e > 500 or e < -500 {\n"
    "        k = e\n"
    "        ax = __xs_p_ldexp(ax, 0 - k)\n"
    "        ay = __xs_p_ldexp(ay, 0 - k)\n"
    "    }\n"
    "    let s = __xs_p_ddsqrt(__xs_p_add(__xs_p_tp(ax, ax), __xs_p_tp(ay, ay)))\n"
    "    return __xs_p_round_dd(s, k)\n"
    "}\n"
    "fn __xs_p_dd_fmod(x, y) {\n"
    "    if x != x or y != y or __xs_p_isinf(x) or y == 0.0 { return __xs_p_nan() }\n"
    "    if __xs_p_isinf(y) or x == 0.0 { return x }\n"
    "    let a = __xs_p_exact(__xs_p_fabs(x))\n"
    "    let b = __xs_p_exact(__xs_p_fabs(y))\n"
    "    if __xs_p_fabs(x) < __xs_p_fabs(y) { return x }\n"
    "    -- the remainder of a.n 2^a.e over b.n 2^b.e, exactly\n"
    "    let lo = if a[1] < b[1] { a[1] } else { b[1] }\n"
    "    let na = a[0] << (a[1] - lo)\n"
    "    let nb = b[0] << (b[1] - lo)\n"
    "    let r = na % nb\n"
    "    if r == 0 { return __xs_p_copysign(0.0, x) }\n"
    "    let v = if lo >= 0 { __xs_bits2f(__xs_p_ratio_bits(r << lo, 1)) } else { __xs_bits2f(__xs_p_ratio_bits(r, 1 << (0 - lo))) }\n"
    "    return __xs_p_copysign(v, x)\n"
    "}\n"
    "\n"
    "-- erf: the Taylor series below 2, erfc's continued fraction past it\n"
    "fn __xs_p_erfc_cf(x) {\n"
    "    -- erfc(x) = e^-x^2 / sqrt(pi) * 1 / (x + 1/2 / (x + 1 / (x + 3/2 / (x + ...))))\n"
    "    var t = [x, 0.0]\n"
    "    var k = 160\n"
    "    while k >= 1 {\n"
    "        t = __xs_p_add([x, 0.0], __xs_p_div([float(k) * 0.5, 0.0], t))\n"
    "        k = k - 1\n"
    "    }\n"
    "    let x2 = __xs_p_tp(x, x)\n"
    "    let c = __xs_p_exp_core(__xs_p_neg(x2))\n"
    "    let e = __xs_p_add([1.0, 0.0], c[0])\n"
    "    let q = __xs_p_div(__xs_p_scale(e, 0.5), t)\n"
    "    return [__xs_p_mul(q, __xs_p_TWO_OVER_SQRTPI), c[1]]\n"
    "}\n"
    "fn __xs_p_erf_series(x) {\n"
    "    -- 2/sqrt(pi) sum (-1)^n x^(2n+1) / (n! (2n+1))\n"
    "    let x2 = __xs_p_tp(x, x)\n"
    "    var term = [x, 0.0]\n"
    "    var sum = [x, 0.0]\n"
    "    var n = 1\n"
    "    while n < 120 {\n"
    "        term = __xs_p_div(__xs_p_neg(__xs_p_mul(term, x2)), [float(n), 0.0])\n"
    "        let piece = __xs_p_div(term, [float(2 * n + 1), 0.0])\n"
    "        sum = __xs_p_add(sum, piece)\n"
    "        if __xs_p_fabs(piece[0]) < 1e-40 * __xs_p_fabs(sum[0]) { break }\n"
    "        n = n + 1\n"
    "    }\n"
    "    return __xs_p_mul(sum, __xs_p_TWO_OVER_SQRTPI)\n"
    "}\n"
    "fn __xs_p_dd_erf(x) {\n"
    "    if x != x { return x }\n"
    "    if __xs_p_isinf(x) { return __xs_p_copysign(1.0, x) }\n"
    "    let ax = __xs_p_fabs(x)\n"
    "    if ax < 1e-150 { return __xs_p_mul([x, 0.0], __xs_p_TWO_OVER_SQRTPI)[0] }\n"
    "    if ax < 2.0 {\n"
    "        let v = __xs_p_erf_series(ax)\n"
    "        return __xs_p_copysign(v[0] + v[1], x)\n"
    "    }\n"
    "    if ax > 6.0 { return __xs_p_copysign(1.0, x) }\n"
    "    let c = __xs_p_erfc_cf(ax)\n"
    "    let v = __xs_p_sub([1.0, 0.0], [__xs_p_ldexp(c[0][0], c[1]), __xs_p_ldexp(c[0][1], c[1])])\n"
    "    return __xs_p_copysign(v[0] + v[1], x)\n"
    "}\n"
    "fn __xs_p_dd_erfc(x) {\n"
    "    if x != x { return x }\n"
    "    if x == __xs_p_inf() { return 0.0 }\n"
    "    if x == -__xs_p_inf() { return 2.0 }\n"
    "    if x < 2.0 {\n"
    "        if x < -6.0 { return 2.0 }\n"
    "        let v = if x < 0.0 { __xs_p_add([1.0, 0.0], __xs_p_erf_series(-x)) } else { __xs_p_sub([1.0, 0.0], __xs_p_erf_series(x)) }\n"
    "        if x > -2.0 { return v[0] + v[1] }\n"
    "        let c = __xs_p_erfc_cf(-x)\n"
    "        let w = __xs_p_sub([2.0, 0.0], [__xs_p_ldexp(c[0][0], c[1]), __xs_p_ldexp(c[0][1], c[1])])\n"
    "        return w[0] + w[1]\n"
    "    }\n"
    "    if x > 27.3 { return 0.0 }\n"
    "    let c = __xs_p_erfc_cf(x)\n"
    "    return __xs_p_round_dd(c[0], c[1])\n"
    "}\n"
    "\n"
    "-- gamma: Stirling's series past 20, the recurrence below it, the\n"
    "-- reflection formula below 1/2\n"
    "fn __xs_p_lgamma_big(z) {\n"
    "    -- z >= 20, a dd: (z - 1/2) log z - z + log(2 pi) / 2 + sum B2k / (2k (2k-1) z^(2k-1))\n"
    "    let lz = __xs_p_log_ddv(z)\n"
    "    var v = __xs_p_sub(__xs_p_mul(lz, __xs_p_sub(z, [0.5, 0.0])), z)\n"
    "    v = __xs_p_add(v, __xs_p_HALF_LN_2PI)\n"
    "    let iz = __xs_p_div([1.0, 0.0], z)\n"
    "    let iz2 = __xs_p_mul(iz, iz)\n"
    "    var p = iz\n"
    "    for c in __xs_p_STIRLING {\n"
    "        v = __xs_p_add(v, __xs_p_mul(c, p))\n"
    "        p = __xs_p_mul(p, iz2)\n"
    "    }\n"
    "    return v\n"
    "}\n"
    "-- log Gamma(z) for a dd z > 0\n"
    "fn __xs_p_lgamma_pos(z) {\n"
    "    if z[0] >= 20.0 { return __xs_p_lgamma_big(z) }\n"
    "    -- log Gamma(z) = log Gamma(z + n) - log(z (z+1) ... (z+n-1))\n"
    "    var prod = z\n"
    "    var n = 1\n"
    "    while z[0] + float(n) < 20.0 {\n"
    "        prod = __xs_p_mul(prod, __xs_p_add(z, [float(n), 0.0]))\n"
    "        n = n + 1\n"
    "    }\n"
    "    return __xs_p_sub(__xs_p_lgamma_big(__xs_p_add(z, [float(n), 0.0])), __xs_p_log_ddv(prod))\n"
    "}\n"
    "-- log Gamma(1 + e) for small e: -euler e + sum zeta(k) (-e)^k / k\n"
    "fn __xs_p_lgamma_near1(e) {\n"
    "    var v = __xs_p_mulf(__xs_p_neg(__xs_p_EULER), e)\n"
    "    var p = [-e, 0.0]\n"
    "    var k = 2\n"
    "    for zk in __xs_p_ZETA {\n"
    "        p = __xs_p_mulf(p, -e)\n"
    "        v = __xs_p_add(v, __xs_p_div(__xs_p_mul(zk, p), [float(k), 0.0]))\n"
    "        k = k + 1\n"
    "    }\n"
    "    return v\n"
    "}\n"
    "-- sin(pi x), exactly reduced\n"
    "fn __xs_p_sinpi_dd(x) {\n"
    "    var r = __xs_p_dd_fmod(x, 2.0)\n"
    "    if r < 0.0 { r = r + 2.0 }\n"
    "    var neg = false\n"
    "    if r >= 1.0 { r = r - 1.0; neg = true }\n"
    "    if r > 0.5 { r = 1.0 - r }\n"
    "    var v = [0.0, 0.0]\n"
    "    if r <= 0.25 { v = __xs_p_sin_dd(__xs_p_mulf(__xs_p_PI, r)) } else { v = __xs_p_cos_dd(__xs_p_mulf(__xs_p_PI, 0.5 - r)) }\n"
    "    if neg { v = __xs_p_neg(v) }\n"
    "    return v\n"
    "}\n"
    "fn __xs_p_dd_lgamma(x) {\n"
    "    if x != x { return x }\n"
    "    if __xs_p_isinf(x) { return __xs_p_inf() }\n"
    "    if x == 1.0 or x == 2.0 { return 0.0 }\n"
    "    if x <= 0.0 and __xs_p_is_int_float(x) { return __xs_p_inf() }\n"
    "    if __xs_p_fabs(x - 1.0) < 0.2 {\n"
    "        let v = __xs_p_lgamma_near1(x - 1.0)\n"
    "        return v[0] + v[1]\n"
    "    }\n"
    "    if __xs_p_fabs(x - 2.0) < 0.2 {\n"
    "        -- log Gamma(x) = log Gamma(x - 1) + log(x - 1)\n"
    "        let v = __xs_p_add(__xs_p_lgamma_near1(x - 2.0), __xs_p_log1p_dd(__xs_p_ts(x, -2.0)))\n"
    "        return v[0] + v[1]\n"
    "    }\n"
    "    if x > 0.0 {\n"
    "        let v = __xs_p_lgamma_pos([x, 0.0])\n"
    "        return v[0] + v[1]\n"
    "    }\n"
    "    -- log |Gamma(x)| = log(pi / |sin(pi x)|) - log Gamma(1 - x)\n"
    "    let s = __xs_p_sinpi_dd(x)\n"
    "    let sa = if s[0] < 0.0 { __xs_p_neg(s) } else { s }\n"
    "    let v = __xs_p_sub(__xs_p_sub(__xs_p_log_ddv(__xs_p_PI), __xs_p_log_ddv(sa)), __xs_p_lgamma_pos(__xs_p_ts(1.0, -x)))\n"
    "    return v[0] + v[1]\n"
    "}\n"
    "fn __xs_p_dd_tgamma(x) {\n"
    "    if x != x { return x }\n"
    "    if x == __xs_p_inf() { return x }\n"
    "    if x == -__xs_p_inf() { return __xs_p_nan() }\n"
    "    if x == 0.0 { return __xs_p_copysign(__xs_p_inf(), x) }\n"
    "    if x < 0.0 and __xs_p_is_int_float(x) { return __xs_p_nan() }\n"
    "    if x > 171.7 { return __xs_p_inf() }\n"
    "    if x > 0.0 and __xs_p_is_int_float(x) and x <= 23.0 {\n"
    "        var f = 1\n"
    "        var k = 2\n"
    "        while float(k) < x { f = f * k; k = k + 1 }\n"
    "        return float(f)\n"
    "    }\n"
    "    if x > 0.0 {\n"
    "        let l = __xs_p_lgamma_pos([x, 0.0])\n"
    "        let c = __xs_p_exp_core(l)\n"
    "        return __xs_p_round_dd(__xs_p_add([1.0, 0.0], c[0]), c[1])\n"
    "    }\n"
    "    -- Gamma(x) = pi / (sin(pi x) Gamma(1 - x))\n"
    "    if x < -184.0 { return __xs_p_copysign(0.0, __xs_p_sinpi_dd(x)[0]) }\n"
    "    let s = __xs_p_sinpi_dd(x)\n"
    "    let l = __xs_p_lgamma_pos(__xs_p_ts(1.0, -x))\n"
    "    let c = __xs_p_exp_core(__xs_p_sub(__xs_p_log_ddv(__xs_p_PI), l))\n"
    "    let g = __xs_p_div(__xs_p_add([1.0, 0.0], c[0]), s)\n"
    "    return __xs_p_round_dd(g, c[1])\n"
    "}\n"
    "\n"
    "-- the math module (and the math builtins), as the interpreter has them\n"
    "let __xs_p_math_pi = 3.141592653589793\n"
    "let __xs_p_math_PI = 3.141592653589793\n"
    "let __xs_p_math_e = 2.718281828459045\n"
    "let __xs_p_math_E = 2.718281828459045\n"
    "let __xs_p_math_tau = 6.283185307179586\n"
    "let __xs_p_math_TAU = 6.283185307179586\n"
    "let __xs_p_math_inf = __xs_bits2f(2047 << 52)\n"
    "let __xs_p_math_INF = __xs_bits2f(2047 << 52)\n"
    "let __xs_p_math_nan = __xs_bits2f((2047 << 52) + (1 << 51))\n"
    "let __xs_p_math_NAN = __xs_bits2f((2047 << 52) + (1 << 51))\n"
    "fn __xs_p_f(x) {\n"
    "    let t = type(x)\n"
    "    if t == \"float\" { return x }\n"
    "    if t == \"int\" { return float(x) }\n"
    "    throw {kind: \"TypeError\", message: \"math: expected a number, got \" + t}\n"
    "}\n"

    "fn __xs_p_math_sin(x = 0.0) { return __xs_p_dd_sin(__xs_p_f(x)) }\n"
    "fn __xs_p_math_cos(x = 0.0) { return __xs_p_dd_cos(__xs_p_f(x)) }\n"
    "fn __xs_p_math_tan(x = 0.0) { return __xs_p_dd_tan(__xs_p_f(x)) }\n"
    "fn __xs_p_math_asin(x = 0.0) { return __xs_p_dd_asin(__xs_p_f(x)) }\n"
    "fn __xs_p_math_acos(x = 0.0) { return __xs_p_dd_acos(__xs_p_f(x)) }\n"
    "fn __xs_p_math_atan(x = 0.0) { return __xs_p_dd_atan(__xs_p_f(x)) }\n"
    "fn __xs_p_math_sinh(x = 0.0) { return __xs_p_dd_sinh(__xs_p_f(x)) }\n"
    "fn __xs_p_math_cosh(x = 0.0) { return __xs_p_dd_cosh(__xs_p_f(x)) }\n"
    "fn __xs_p_math_tanh(x = 0.0) { return __xs_p_dd_tanh(__xs_p_f(x)) }\n"
    "fn __xs_p_math_asinh(x = 0.0) { return __xs_p_dd_asinh(__xs_p_f(x)) }\n"
    "fn __xs_p_math_acosh(x = 0.0) { return __xs_p_dd_acosh(__xs_p_f(x)) }\n"
    "fn __xs_p_math_atanh(x = 0.0) { return __xs_p_dd_atanh(__xs_p_f(x)) }\n"
    "fn __xs_p_math_cbrt(x = 0.0) { return __xs_p_dd_cbrt(__xs_p_f(x)) }\n"
    "fn __xs_p_math_exp(x = 0.0) { return __xs_p_dd_exp(__xs_p_f(x)) }\n"
    "fn __xs_p_math_expm1(x = 0.0) { return __xs_p_dd_expm1(__xs_p_f(x)) }\n"
    "fn __xs_p_math_log2(x = 0.0) { return __xs_p_dd_log2(__xs_p_f(x)) }\n"
    "fn __xs_p_math_log10(x = 0.0) { return __xs_p_dd_log10(__xs_p_f(x)) }\n"
    "fn __xs_p_math_log1p(x = 0.0) { return __xs_p_dd_log1p(__xs_p_f(x)) }\n"
    "fn __xs_p_math_erf(x = 0.0) { return __xs_p_dd_erf(__xs_p_f(x)) }\n"
    "fn __xs_p_math_erfc(x = 0.0) { return __xs_p_dd_erfc(__xs_p_f(x)) }\n"
    "fn __xs_p_math_gamma(x = 0.0) { return __xs_p_dd_tgamma(__xs_p_f(x)) }\n"
    "fn __xs_p_math_lgamma(x = 0.0) { return __xs_p_dd_lgamma(__xs_p_f(x)) }\n"
    "fn __xs_p_math_sqrt(x = 0.0) { return __xs_libm(\"sqrt\", __xs_p_f(x)) }\n"
    "fn __xs_p_math_log(x = 0.0, base = null) {\n"
    "    if base == null { return __xs_p_dd_log(__xs_p_f(x)) }\n"
    "    return __xs_p_dd_log(__xs_p_f(x)) / __xs_p_dd_log(__xs_p_f(base))\n"
    "}\n"
    "fn __xs_p_math_pow(x = 0.0, y = 0.0) {\n"
    "    return __xs_p_dd_pow(__xs_p_f(x), __xs_p_f(y))\n"
    "}\n"
    "fn __xs_p_math_atan2(y = 0.0, x = 0.0) { return __xs_p_dd_atan2(__xs_p_f(y), __xs_p_f(x)) }\n"
    "fn __xs_p_math_hypot(x = 0.0, y = 0.0) { return __xs_p_dd_hypot(__xs_p_f(x), __xs_p_f(y)) }\n"
    "fn __xs_p_math_fmod(x = 0.0, y = 0.0) { return __xs_p_dd_fmod(__xs_p_f(x), __xs_p_f(y)) }\n"
    "fn __xs_p_math_copysign(x = 0.0, y = 0.0) { return __xs_p_copysign(__xs_p_f(x), __xs_p_f(y)) }\n"
    "fn __xs_p_math_floor(x = 0) { return x.floor() }\n"
    "fn __xs_p_math_ceil(x = 0) { return x.ceil() }\n"
    "fn __xs_p_math_round(x = 0, n = null) { if n == null { return x.round() }; return x.round(n) }\n"
    "fn __xs_p_math_trunc(x = 0.0) {\n"
    "    let v = __xs_p_f(x)\n"
    "    if v != v or __xs_p_isinf(v) { return v }\n"
    "    let t = float(int(v))\n"
    "    if t == 0.0 and __xs_p_signbit(v) { return -0.0 }\n"
    "    return t\n"
    "}\n"
    "fn __xs_p_math_abs(x = 0) { return abs(x) }\n"
    "fn __xs_p_toint(x) {\n"
    "    let t = type(x)\n"
    "    if t == \"int\" { return x }\n"
    "    if t == \"float\" { return int(x) }\n"
    "    throw {kind: \"TypeError\", message: \"math: expected a number, got \" + t}\n"
    "}\n"
    "fn __xs_p_math_gcd(a = 0, b = 0) {\n"
    "    var x = __xs_p_toint(a)\n"
    "    var y = __xs_p_toint(b)\n"
    "    if x < 0 { x = -x }\n"
    "    if y < 0 { y = -y }\n"
    "    while y != 0 { let t = y; y = x % y; x = t }\n"
    "    return x\n"
    "}\n"
    "fn __xs_p_math_lcm(a = 0, b = 0) {\n"
    "    var x = __xs_p_toint(a)\n"
    "    var y = __xs_p_toint(b)\n"
    "    if x < 0 { x = -x }\n"
    "    if y < 0 { y = -y }\n"
    "    if x == 0 or y == 0 { return 0 }\n"
    "    return x / __xs_p_math_gcd(x, y) * y\n"
    "}\n"
    "fn __xs_p_math_factorial(n = 0) {\n"
    "    let k = __xs_p_toint(n)\n"
    "    if k < 0 { return 0 }\n"
    "    var r = 1\n"
    "    var j = 2\n"
    "    while j <= k { r = r * j; j = j + 1 }\n"
    "    return r\n"
    "}\n"
    "fn __xs_p_math_is_nan(x = 0.0) { let v = __xs_p_f(x); return v != v }\n"
    "fn __xs_p_math_isnan(x = 0.0) { let v = __xs_p_f(x); return v != v }\n"
    "fn __xs_p_math_is_inf(x = 0.0) { return __xs_p_isinf(__xs_p_f(x)) }\n"
    "fn __xs_p_math_isinf(x = 0.0) { return __xs_p_isinf(__xs_p_f(x)) }\n"
    "fn __xs_p_math_clamp(v = 0.0, lo = 0.0, hi = 0.0) {\n"
    "    let a = __xs_p_f(v)\n"
    "    let l = __xs_p_f(lo)\n"
    "    let h = __xs_p_f(hi)\n"
    "    if a < l { return l }\n"
    "    if a > h { return h }\n"
    "    return a\n"
    "}\n"
    "fn __xs_p_math_lerp(a = 0.0, b = 0.0, t = 0.0) {\n"
    "    let x = __xs_p_f(a)\n"
    "    return x + (__xs_p_f(b) - x) * __xs_p_f(t)\n"
    "}\n"
    "fn __xs_p_math_sign(x = 0) {\n"
    "    if x > 0 { return 1 }\n"
    "    if x < 0 { return -1 }\n"
    "    return 0\n"
    "}\n"
    "fn __xs_p_math_degrees(x = 0.0) { return __xs_p_f(x) * 180.0 / 3.141592653589793 }\n"
    "fn __xs_p_math_radians(x = 0.0) { return __xs_p_f(x) * 3.141592653589793 / 180.0 }\n"
    "fn __xs_p_math_modf(x = 0.0) {\n"
    "    let v = __xs_p_f(x)\n"
    "    if __xs_p_isinf(v) { return [v, __xs_p_copysign(0.0, v)] }\n"
    "    let i = __xs_p_math_trunc(v)\n"
    "    if v != v { return [v, v] }\n"
    "    return [i, __xs_p_copysign(v - i, v)]\n"
    "}\n"
    "fn __xs_p_math_isclose(x = 0.0, y = 0.0, rel = 1e-9, ab = 0.0) {\n"
    "    let a = __xs_p_f(x)\n"
    "    let b = __xs_p_f(y)\n"
    "    let d = __xs_p_fabs(a - b)\n"
    "    if d <= __xs_p_f(ab) { return true }\n"
    "    let m = if __xs_p_fabs(a) > __xs_p_fabs(b) { __xs_p_fabs(a) } else { __xs_p_fabs(b) }\n"
    "    return d <= __xs_p_f(rel) * m\n"
    "}\n"
    "fn __xs_p_math_frexp(x = 0.0) {\n"
    "    let v = __xs_p_f(x)\n"
    "    if v == 0.0 or v != v or __xs_p_isinf(v) { return [v, 0] }\n"
    "    return __xs_p_frexp(v)\n"
    "}\n"
    "fn __xs_p_math_ldexp(x = 0.0, e = 0) { return __xs_p_ldexp(__xs_p_f(x), __xs_p_toint(e)) }\n"
    "fn __xs_p_math_comb(n = 0, k = 0) {\n"
    "    let nn = __xs_p_toint(n)\n"
    "    var kk = __xs_p_toint(k)\n"
    "    if kk < 0 or kk > nn or nn < 0 { return 0 }\n"
    "    if kk > nn - kk { kk = nn - kk }\n"
    "    var r = 1\n"
    "    var j = 0\n"
    "    while j < kk { r = r * (nn - j) / (j + 1); j = j + 1 }\n"
    "    return r\n"
    "}\n"
    "fn __xs_p_math_perm(n = 0, k = null) {\n"
    "    let nn = __xs_p_toint(n)\n"
    "    let kk = if k == null { nn } else { __xs_p_toint(k) }\n"
    "    if kk < 0 or kk > nn or nn < 0 { return 0 }\n"
    "    var r = 1\n"
    "    var j = 0\n"
    "    while j < kk { r = r * (nn - j); j = j + 1 }\n"
    "    return r\n"
    "}\n"
    "-- an array (or tuple) of numbers, or the numbers themselves\n"
    "fn __xs_p_nums(a) {\n"
    "    if len(a) == 1 and (type(a[0]) == \"array\" or type(a[0]) == \"tuple\") { return a[0] }\n"
    "    return a\n"
    "}\n"
    "fn __xs_p_math_prod(...a) { return __xs_p_nums(a).product() }\n"
    "fn __xs_p_math_sum(...a) { return __xs_p_nums(a).sum() }\n"
    "fn __xs_p_math_mean(a = null) {\n"
    "    if type(a) != \"array\" or len(a) == 0 { return 0.0 }\n"
    "    var r = 0.0\n"
    "    for v in a { r = r + __xs_p_f(v) }\n"
    "    return r / float(len(a))\n"
    "}\n"
    "fn __xs_p_minmax(args, want_max) {\n"
    "    var vals = args\n"
    "    if len(args) == 1 and type(args[0]) == \"array\" { vals = args[0] }\n"
    "    if len(vals) == 0 { return null }\n"
    "    var all_int = true\n"
    "    var r = __xs_p_f(vals[0])\n"
    "    for v in vals {\n"
    "        if type(v) != \"int\" { all_int = false }\n"
    "        let f = __xs_p_f(v)\n"
    "        if want_max { if f > r { r = f } } else { if f < r { r = f } }\n"
    "    }\n"
    "    if all_int { return int(r) }\n"
    "    return r\n"
    "}\n"
    "fn __xs_p_math_min(...args) { return __xs_p_minmax(args, false) }\n"
    "fn __xs_p_math_max(...args) { return __xs_p_minmax(args, true) }\n"
    "\n"
    "-- {value:spec} formatting (methods.c's __xs_fmt, for targets with no\n"
    "-- printf): %f and %e worked out on the float's exact value\n"
    "fn __xs_p_round_half_even(num, den) {\n"
    "    let q = num / den\n"
    "    let r = num % den\n"
    "    if 2 * r > den or (2 * r == den and q % 2 == 1) { return q + 1 }\n"
    "    return q\n"
    "}\n"
    "fn __xs_p_zeros(n) {\n"
    "    var s = \"\"\n"
    "    var k = 0\n"
    "    while k < n { s = s + \"0\"; k = k + 1 }\n"
    "    return s\n"
    "}\n"
    "-- printf's %.{p}f\n"
    "fn __xs_p_fixed(v, p) {\n"
    "    if v != v { return \"nan\" }\n"
    "    if __xs_p_isinf(v) { return if v < 0.0 { \"-inf\" } else { \"inf\" } }\n"
    "    let neg = __xs_p_signbit(v)\n"
    "    let ex = __xs_p_exact(__xs_p_fabs(v))\n"
    "    let scale = 10 ** p\n"
    "    let q = if ex[1] >= 0 { (ex[0] << ex[1]) * scale } else { __xs_p_round_half_even(ex[0] * scale, 1 << (0 - ex[1])) }\n"
    "    var ds = str(q)\n"
    "    if p > 0 {\n"
    "        if len(ds) <= p { ds = __xs_p_zeros(p + 1 - len(ds)) + ds }\n"
    "        let b = ds.bytes()\n"
    "        ds = __xs_p_bsub(b, 0, len(b) - p) + \".\" + __xs_p_bsub(b, len(b) - p, len(b))\n"
    "    }\n"
    "    if neg { return \"-\" + ds }\n"
    "    return ds\n"
    "}\n"
    "-- printf's %.{p}g: %e's form for an exponent below -4 or from p on, else\n"
    "-- %f's, then without trailing zeros (kept with #)\n"
    "fn __xs_p_gen(v, p, upper, alt) {\n"
    "    let pp = if p == 0 { 1 } else { p }\n"
    "    if v != v or __xs_p_isinf(v) { return __xs_p_sci(v, pp - 1, upper) }\n"
    "    let sci = __xs_p_sci(v, pp - 1, upper)\n"
    "    let b = sci.bytes()\n"
    "    var ei = 0\n"
    "    while ei < len(b) and b[ei] != 101 and b[ei] != 69 { ei = ei + 1 }\n"
    "    var x = 0\n"
    "    var k = ei + 2\n"
    "    while k < len(b) { x = x * 10 + b[k] - 48; k = k + 1 }\n"
    "    if b[ei + 1] == 45 { x = -x }\n"
    "    var mant = \"\"\n"
    "    var tail = \"\"\n"
    "    if x >= -4 and x < pp {\n"
    "        mant = __xs_p_fixed(v, pp - 1 - x)\n"
    "    } else {\n"
    "        mant = __xs_p_bsub(b, 0, ei)\n"
    "        tail = __xs_p_bsub(b, ei, len(b))\n"
    "    }\n"
    "    if !alt {\n"
    "        let m = mant.bytes()\n"
    "        var has_dot = false\n"
    "        for c in m { if c == 46 { has_dot = true } }\n"
    "        if has_dot {\n"
    "            var end = len(m)\n"
    "            while end > 0 and m[end - 1] == 48 { end = end - 1 }\n"
    "            if end > 0 and m[end - 1] == 46 { end = end - 1 }\n"
    "            mant = __xs_p_bsub(m, 0, end)\n"
    "        }\n"
    "    }\n"
    "    return mant + tail\n"
    "}\n"
    "-- printf's %.{p}e\n"
    "fn __xs_p_sci(v, p, upper) {\n"
    "    if v != v { return if upper { \"NAN\" } else { \"nan\" } }\n"
    "    if __xs_p_isinf(v) { let s = if upper { \"INF\" } else { \"inf\" }; return if v < 0.0 { \"-\" + s } else { s } }\n"
    "    let neg = __xs_p_signbit(v)\n"
    "    var digits = \"\"\n"
    "    var e10 = 0\n"
    "    if v == 0.0 {\n"
    "        digits = \"0\" + __xs_p_zeros(p)\n"
    "    } else {\n"
    "        let ex = __xs_p_exact(__xs_p_fabs(v))\n"
    "        var num = if ex[1] >= 0 { ex[0] << ex[1] } else { ex[0] }\n"
    "        var den = if ex[1] >= 0 { 1 } else { 1 << (0 - ex[1]) }\n"
    "        -- the decimal exponent: 10^e10 <= value < 10^(e10 + 1)\n"
    "        e10 = len(str(num / den)) - 1\n"
    "        if num < den {\n"
    "            e10 = -1\n"
    "            while num * (10 ** (0 - e10)) < den { e10 = e10 - 1 }\n"
    "        }\n"
    "        -- p + 1 digits: value / 10^(e10 - p)\n"
    "        let sh = e10 - p\n"
    "        var q = if sh >= 0 { __xs_p_round_half_even(num, den * 10 ** sh) } else { __xs_p_round_half_even(num * 10 ** (0 - sh), den) }\n"
    "        if q >= 10 ** (p + 1) { q = q / 10; e10 = e10 + 1 }\n"
    "        digits = str(q)\n"
    "    }\n"
    "    let b = digits.bytes()\n"
    "    var m = __xs_p_bsub(b, 0, 1)\n"
    "    if p > 0 { m = m + \".\" + __xs_p_bsub(b, 1, len(b)) }\n"
    "    let es = if e10 < 0 { \"-\" } else { \"+\" }\n"
    "    var ed = str(if e10 < 0 { -e10 } else { e10 })\n"
    "    if len(ed) < 2 { ed = \"0\" + ed }\n"
    "    let r = m + (if upper { \"E\" } else { \"e\" }) + es + ed\n"
    "    if neg { return \"-\" + r }\n"
    "    return r\n"
    "}\n"
    "fn __xs_p_fmt(v, spec) {\n"
    "    let sb = if type(spec) == \"str\" { spec.bytes() } else { [] }\n"
    "    let n = len(sb)\n"
    "    var align = 0\n"
    "    var fill = 32\n"
    "    var sign = 0\n"
    "    var alt = false\n"
    "    var zpad = false\n"
    "    var width = 0\n"
    "    var prec = -1\n"
    "    var ty = 0\n"
    "    var pct = false\n"
    "    var comma = false\n"
    "    var sp = 0\n"
    "    if n >= 2 and (sb[1] == 60 or sb[1] == 62 or sb[1] == 94) { fill = sb[0]; align = sb[1]; sp = 2 }\n"
    "    else if n >= 1 and (sb[0] == 60 or sb[0] == 62 or sb[0] == 94) { align = sb[0]; sp = 1 }\n"
    "    if sp < n and (sb[sp] == 43 or sb[sp] == 45 or sb[sp] == 32) { sign = sb[sp]; sp = sp + 1 }\n"
    "    if sp < n and sb[sp] == 35 { alt = true; sp = sp + 1 }\n"
    "    if sp < n and sb[sp] == 48 and align == 0 { zpad = true; fill = 48; align = 62; sp = sp + 1 }\n"
    "    while sp < n and __xs_p_digit(sb[sp]) { width = width * 10 + sb[sp] - 48; sp = sp + 1 }\n"
    "    if sp < n and sb[sp] == 44 { comma = true; sp = sp + 1 }\n"
    "    if sp < n and sb[sp] == 46 {\n"
    "        sp = sp + 1\n"
    "        prec = 0\n"
    "        while sp < n and __xs_p_digit(sb[sp]) { prec = prec * 10 + sb[sp] - 48; sp = sp + 1 }\n"
    "    }\n"
    "    if sp < n {\n"
    "        if sb[sp] == 37 { pct = true; ty = 102; if prec < 0 { prec = 2 } } else { ty = sb[sp] }\n"
    "    }\n"
    "    let tv = type(v)\n"
    "    let isnum = tv == \"int\" or tv == \"float\"\n"
    "    var body = \"\"\n"
    "    if (ty == 120 or ty == 88 or ty == 98 or ty == 111) and tv == \"float\" and (v != v or __xs_p_isinf(v)) {\n"
    "        body = if v != v { \"nan\" } else if v < 0.0 { \"-inf\" } else { \"inf\" }\n"
    "    } else if ty == 120 or ty == 88 or ty == 98 or ty == 111 {\n"
    "        var iv = if tv == \"int\" { v } else if tv == \"float\" { int(v) } else { 0 }\n"
    "        let base = if ty == 98 { 2 } else if ty == 111 { 8 } else { 16 }\n"
    "        if ty == 98 or iv < -9223372036854775808 or iv > 9223372036854775807 {\n"
    "            -- past an int64: the whole value, signed\n"
    "            body = __xs_p_radix(iv, base, \"\")\n"
    "        } else {\n"
    "            -- printf's %llx / %llo: the 64-bit pattern of a negative\n"
    "            if iv < 0 { iv = iv + 18446744073709551616 }\n"
    "            body = __xs_p_radix(iv, base, \"\")\n"
    "        }\n"
    "        if ty == 88 { body = __xs_m_upper(body) }\n"
    "        if alt {\n"
    "            let pre = if ty == 120 { \"0x\" } else if ty == 88 { \"0X\" } else if ty == 111 { \"0o\" } else { \"0b\" }\n"
    "            if body.bytes()[0] == 45 { body = \"-\" + pre + __xs_p_bsub(body.bytes(), 1, len(body.bytes())) }\n"
    "            else { body = pre + body }\n"
    "        }\n"
    "    } else if ty == 101 or ty == 69 {\n"
    "        body = __xs_p_sci(__xs_p_f(v), if prec >= 0 { prec } else { 6 }, ty == 69)\n"
    "        if alt and prec == 0 {\n"
    "            -- printf's # keeps the point: 1.e+00\n"
    "            let bb = body.bytes()\n"
    "            var at = 0\n"
    "            while at < len(bb) and (bb[at] < 48 or bb[at] > 57) { at = at + 1 }\n"
    "            if at < len(bb) { body = __xs_p_bsub(bb, 0, at + 1) + \".\" + __xs_p_bsub(bb, at + 1, len(bb)) }\n"
    "        }\n"
    "    } else if ty == 103 or ty == 71 {\n"
    "        body = __xs_p_gen(__xs_p_f(v), if prec >= 0 { prec } else { 6 }, ty == 71, alt)\n"
    "    } else if ty == 100 and isnum {\n"
    "        body = str(if type(v) == \"float\" { int(v) } else { v })\n"
    "    } else if ty == 102 or ty == 70 or (ty == 0 and prec >= 0 and isnum) {\n"
    "        var fv = __xs_p_f(v)\n"
    "        if pct { fv = fv * 100.0 }\n"
    "        body = __xs_p_fixed(fv, if prec >= 0 { prec } else { 6 })\n"
    "        if pct { body = body + \"%\" }\n"
    "    } else {\n"
    "        body = str(v)\n"
    "        if prec >= 0 and len(body.bytes()) > prec { body = __xs_p_bsub(body.bytes(), 0, prec) }\n"
    "    }\n"
    "    if comma {\n"
    "        let b = body.bytes()\n"
    "        let neg = len(b) > 0 and b[0] == 45\n"
    "        var int_end = len(b)\n"
    "        var k = 0\n"
    "        while k < len(b) { if b[k] == 46 { int_end = k; break }; k = k + 1 }\n"
    "        let st = if neg { 1 } else { 0 }\n"
    "        let il = int_end - st\n"
    "        if (il - 1) / 3 > 0 {\n"
    "            var out = if neg { \"-\" } else { \"\" }\n"
    "            var first = il % 3\n"
    "            if first == 0 { first = 3 }\n"
    "            var j = 0\n"
    "            while j < il {\n"
    "                if j > 0 and (j - first) % 3 == 0 { out = out + \",\" }\n"
    "                out = out + __xs_b2s([b[st + j]])\n"
    "                j = j + 1\n"
    "            }\n"
    "            body = out + __xs_p_bsub(b, int_end, len(b))\n"
    "        }\n"
    "    }\n"
    "    let numeric = ty == 100 or ty == 102 or ty == 101 or ty == 69 or ty == 103 or ty == 71 or ty == 120 or ty == 88 or ty == 98 or ty == 111 or ty == 0 or isnum\n"
    "    if sign != 0 and numeric and len(body) > 0 and body.bytes()[0] != 45 and (sign == 43 or sign == 32) {\n"
    "        body = __xs_b2s([sign]) + body\n"
    "    }\n"
    "    let bl = len(body.bytes())\n"
    "    if width > bl {\n"
    "        let pad = width - bl\n"
    "        let f = __xs_b2s([fill])\n"
    "        if align == 60 { return body + __xs_m_repeat(f, pad) }\n"
    "        if align == 94 { return __xs_m_repeat(f, pad / 2) + body + __xs_m_repeat(f, pad - pad / 2) }\n"
    "        if zpad and numeric {\n"
    "            let b = body.bytes()\n"
    "            var pl = if b[0] == 45 or b[0] == 43 or b[0] == 32 { 1 } else { 0 }\n"
    "            if alt and (ty == 120 or ty == 88 or ty == 98 or ty == 111) and bl - pl >= 2 and b[pl] == 48 and (b[pl + 1] == 120 or b[pl + 1] == 88 or b[pl + 1] == 98 or b[pl + 1] == 111) { pl = pl + 2 }\n"
    "            return __xs_p_bsub(b, 0, pl) + __xs_m_repeat(\"0\", pad) + __xs_p_bsub(b, pl, bl)\n"
    "        }\n"
    "        return __xs_m_repeat(f, pad) + body\n"
    "    }\n"
    "    return body\n"
    "}\n"
    "\n"
    "-- ~x past 64 bits (for targets whose ~ is 64-bit only): -x - 1\n"
    "fn __xs_p_bnot(x) {\n"
    "    if type(x) != \"int\" { return ~x }\n"
    "    return -x - 1\n"
    "}\n"
    "\n"
    "-- upper / lower past ASCII, by the interpreter's case tables: each\n"
    "-- codepoint mapped (an invalid byte stays as it is)\n"
    "fn __xs_p_ucase(s, up) {\n"
    "    let table = if up { __xs_p_UPCASE } else { __xs_p_LOWCASE }\n"
    "    let b = s.bytes()\n"
    "    let n = len(b)\n"
    "    var out = []\n"
    "    var i = 0\n"
    "    while i < n {\n"
    "        let c = b[i]\n"
    "        var cp = -1\n"
    "        var w = 1\n"
    "        if c < 128 { cp = c }\n"
    "        else if c >= 192 and c < 224 and i + 1 < n and b[i + 1] >= 128 and b[i + 1] < 192 {\n"
    "            cp = (c - 192) * 64 + (b[i + 1] - 128)\n"
    "            w = 2\n"
    "            if cp < 128 { cp = -1 }\n"
    "        } else if c >= 224 and c < 240 and i + 2 < n and b[i + 1] >= 128 and b[i + 1] < 192 and b[i + 2] >= 128 and b[i + 2] < 192 {\n"
    "            cp = (c - 224) * 4096 + (b[i + 1] - 128) * 64 + (b[i + 2] - 128)\n"
    "            w = 3\n"
    "            if cp < 2048 or (cp >= 55296 and cp <= 57343) { cp = -1 }\n"
    "        } else if c >= 240 and c < 248 and i + 3 < n and b[i + 1] >= 128 and b[i + 1] < 192 and b[i + 2] >= 128 and b[i + 2] < 192 and b[i + 3] >= 128 and b[i + 3] < 192 {\n"
    "            cp = (c - 240) * 262144 + (b[i + 1] - 128) * 4096 + (b[i + 2] - 128) * 64 + (b[i + 3] - 128)\n"
    "            w = 4\n"
    "            if cp < 65536 or cp > 1114111 { cp = -1 }\n"
    "        }\n"
    "        if cp < 0 {\n"
    "            out.push(c)\n"
    "            i = i + 1\n"
    "            continue\n"
    "        }\n"
    "        let k = str(cp)\n"
    "        if table.has(k) { cp = table[k] }\n"
    "        if cp < 128 { out.push(cp) }\n"
    "        else if cp < 2048 { out.push(192 + cp / 64); out.push(128 + cp % 64) }\n"
    "        else if cp < 65536 { out.push(224 + cp / 4096); out.push(128 + (cp / 64) % 64); out.push(128 + cp % 64) }\n"
    "        else { out.push(240 + cp / 262144); out.push(128 + (cp / 4096) % 64); out.push(128 + (cp / 64) % 64); out.push(128 + cp % 64) }\n"
    "        i = i + w\n"
    "    }\n"
    "    return __xs_b2s(out)\n"
    "}\n"
    "fn __xs_p_ascii(s) {\n"
    "    for c in s.bytes() { if c >= 128 { return false } }\n"
    "    return true\n"
    "}\n";

/* what a program declares as methods of its own types: a call to one of
   those names is left to the target, whatever the receiver */
typedef struct { char **v; int n, cap; } MNames;

static void mn_add(MNames *s, const char *name) {
    if (!name) return;
    for (int i = 0; i < s->n; i++) if (strcmp(s->v[i], name) == 0) return;
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 32;
        s->v = xs_realloc(s->v, sizeof(char *) * (size_t)s->cap);
    }
    s->v[s->n++] = xs_strdup(name);
}

static int mn_has(MNames *s, const char *name) {
    for (int i = 0; i < s->n; i++) if (strcmp(s->v[i], name) == 0) return 1;
    return 0;
}

static void mn_free(MNames *s) {
    for (int i = 0; i < s->n; i++) free(s->v[i]);
    free(s->v);
    memset(s, 0, sizeof *s);
}

static void mn_members(NodeList *l, MNames *s) {
    for (int i = 0; i < l->len; i++) {
        Node *m = l->items[i];
        if (m && VAL_TAG(m) == NODE_FN_DECL) mn_add(s, m->fn_decl.name);
    }
}

typedef struct { MNames *methods; MNames *spaces; } MScan;

static void mn_scan(Node **slot, void *ud) {
    Node *n = *slot;
    MScan *sc = ud;
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_CLASS_DECL:
        mn_members(&n->class_decl.members, sc->methods);
        mn_add(sc->spaces, n->class_decl.name);
        break;
    case NODE_IMPL_DECL:
        mn_members(&n->impl_decl.members, sc->methods);
        mn_add(sc->spaces, n->impl_decl.type_name);
        break;
    case NODE_TRAIT_DECL:
        mn_members(&n->trait_decl.methods, sc->methods);
        for (int i = 0; i < n->trait_decl.n_methods; i++)
            mn_add(sc->methods, n->trait_decl.method_names[i]);
        mn_add(sc->spaces, n->trait_decl.name);
        break;
    case NODE_ACTOR_DECL:
        mn_members(&n->actor_decl.methods, sc->methods);
        break;
    case NODE_STRUCT_DECL: mn_add(sc->spaces, n->struct_decl.name); break;
    case NODE_ENUM_DECL: mn_add(sc->spaces, n->enum_decl.name); break;
    case NODE_IMPORT:
        if (n->import.alias) mn_add(sc->spaces, n->import.alias);
        else if (n->import.nparts > 0) mn_add(sc->spaces, n->import.path[n->import.nparts - 1]);
        break;
    case NODE_USE:
        if (n->use_.alias) mn_add(sc->spaces, n->use_.alias);
        break;
    case NODE_MODULE_DECL: mn_add(sc->spaces, n->module_decl.name); break;
    default: break;
    }
    wv_children(n, mn_scan, ud);
}

/* The prelude's own names (parameters, locals, loop and lambda names)
   get a prefix no program uses, so none of them can meet a name of the
   program's (a target that makes top-level names global would otherwise
   read the program's `r` for a local `r`). */
static void hy_collect(Node **slot, void *ud);
static void hy_pat(Node *p, MNames *s) {
    if (!p) return;
    if (VAL_TAG(p) == NODE_PAT_IDENT && p->pat_ident.name) mn_add(s, p->pat_ident.name);
    if (VAL_TAG(p) == NODE_PAT_TUPLE)
        for (int i = 0; i < p->pat_tuple.elems.len; i++) hy_pat(p->pat_tuple.elems.items[i], s);
}
static void hy_params(ParamList *pl, MNames *s) {
    for (int i = 0; i < pl->len; i++) {
        if (pl->items[i].name) mn_add(s, pl->items[i].name);
        hy_pat(pl->items[i].pattern, s);
    }
}
static void hy_collect(Node **slot, void *ud) {
    Node *n = *slot;
    MNames *s = ud;
    if (!n) return;
    if ((VAL_TAG(n) == NODE_LET || VAL_TAG(n) == NODE_VAR) && n->let.name) mn_add(s, n->let.name);
    if (VAL_TAG(n) == NODE_LET || VAL_TAG(n) == NODE_VAR) hy_pat(n->let.pattern, s);
    if (VAL_TAG(n) == NODE_FOR) hy_pat(n->for_loop.pattern, s);
    if (VAL_TAG(n) == NODE_LAMBDA) hy_params(&n->lambda.params, s);
    wv_children(n, hy_collect, ud);
}
static char *hy_name(const char *n) {
    char buf[128];
    snprintf(buf, sizeof buf, "__pl_%s", n);
    return xs_strdup(buf);
}
static void hy_rename_pat(Node *p, MNames *s) {
    if (!p) return;
    if (VAL_TAG(p) == NODE_PAT_IDENT && p->pat_ident.name && mn_has(s, p->pat_ident.name)) {
        char *nn = hy_name(p->pat_ident.name);
        free(p->pat_ident.name);
        p->pat_ident.name = nn;
    }
    if (VAL_TAG(p) == NODE_PAT_TUPLE)
        for (int i = 0; i < p->pat_tuple.elems.len; i++) hy_rename_pat(p->pat_tuple.elems.items[i], s);
}
static void hy_rename_params(ParamList *pl, MNames *s) {
    for (int i = 0; i < pl->len; i++) {
        if (pl->items[i].name && mn_has(s, pl->items[i].name)) {
            char *nn = hy_name(pl->items[i].name);
            free(pl->items[i].name);
            pl->items[i].name = nn;
        }
        hy_rename_pat(pl->items[i].pattern, s);
    }
}
static void hy_rename(Node **slot, void *ud) {
    Node *n = *slot;
    MNames *s = ud;
    if (!n) return;
    switch (VAL_TAG(n)) {
    case NODE_IDENT:
        if (n->ident.name && mn_has(s, n->ident.name)) {
            char *nn = hy_name(n->ident.name);
            free(n->ident.name);
            n->ident.name = nn;
        }
        break;
    case NODE_LET: case NODE_VAR:
        if (n->let.name && mn_has(s, n->let.name)) {
            char *nn = hy_name(n->let.name);
            free(n->let.name);
            n->let.name = nn;
        }
        hy_rename_pat(n->let.pattern, s);
        break;
    case NODE_FOR: hy_rename_pat(n->for_loop.pattern, s); break;
    case NODE_LAMBDA: hy_rename_params(&n->lambda.params, s); break;
    default: break;
    }
    wv_children(n, hy_rename, ud);
}
static void prelude_hygiene(Node *prog) {
    for (int i = 0; i < prog->program.stmts.len; i++) {
        Node *fd = prog->program.stmts.items[i];
        if (!fd || VAL_TAG(fd) != NODE_FN_DECL) continue;
        MNames names = {0};
        hy_params(&fd->fn_decl.params, &names);
        wv_children(fd->fn_decl.body, hy_collect, &names);
        if (fd->fn_decl.body) hy_collect(&fd->fn_decl.body, &names);
        hy_rename_params(&fd->fn_decl.params, &names);
        if (fd->fn_decl.body) hy_rename(&fd->fn_decl.body, &names);
        mn_free(&names);
    }
}

static Node *prelude_parse(void) {
    Lexer lex;
    lexer_init(&lex, g_methods_prelude, "<methods>");
    TokenArray ta = lexer_tokenize(&lex);
    Parser p;
    parser_init(&p, &ta, "<methods>");
    Node *prog = parser_parse(&p);
    token_array_free(&ta);
    comment_list_free(&lex.comments);
    if (!prog || p.had_error) {
        if (prog) node_free(prog);
        return NULL;
    }
    prelude_hygiene(prog);
    /* the interpreter's case tables: __xs_p_UPCASE / __xs_p_LOWCASE map a
       codepoint (as a decimal string) to its other case */
    for (int up = 1; up >= 0; up--) {
        const int *pairs;
        int n = utf8_case_table(up, &pairs);
        Node *m = node_new(NODE_LIT_MAP, span_zero());
        m->lit_map.keys = nodelist_new();
        m->lit_map.vals = nodelist_new();
        for (int i = 0; i < n; i++) {
            char kb[16];
            snprintf(kb, sizeof kb, "%d", pairs[2 * i]);
            Node *k = node_new(NODE_LIT_STRING, span_zero());
            k->lit_string.sval = xs_strdup(kb);
            k->lit_string.parts = nodelist_new();
            Node *v = node_new(NODE_LIT_INT, span_zero());
            v->lit_int.ival = pairs[2 * i + 1];
            nodelist_push(&m->lit_map.keys, k);
            nodelist_push(&m->lit_map.vals, v);
        }
        Node *let = node_new(NODE_LET, span_zero());
        let->let.name = xs_strdup(up ? "__xs_p_UPCASE" : "__xs_p_LOWCASE");
        let->let.value = m;
        nodelist_push(&prog->program.stmts, let);
    }
    return prog;
}

/* a function of the prelude, or one of its constants (a top-level let) */
static int prelude_index(Node *prog, const char *name) {
    for (int i = 0; i < prog->program.stmts.len; i++) {
        Node *st = prog->program.stmts.items[i];
        if (!st) continue;
        if (VAL_TAG(st) == NODE_FN_DECL && strcmp(st->fn_decl.name, name) == 0) return i;
        if (VAL_TAG(st) == NODE_LET && st->let.name && strcmp(st->let.name, name) == 0) return i;
    }
    return -1;
}

typedef struct {
    Node *prelude;
    char *used;
    const char *const *native;
    const char *const *libm;   /* __xs_p_dd_X the target's own C library does */
    MNames *methods, *spaces;
    MNames math;               /* the names `import math` binds */
    MNames fns;                /* functions the program declares */
    int seq;
} MCtx;

static void mark_used(MCtx *c, const char *name);

static int in_list(const char *const *l, const char *name) {
    for (int i = 0; l && l[i]; i++) if (strcmp(l[i], name) == 0) return 1;
    return 0;
}

static void mark_refs(Node **slot, void *ud) {
    MCtx *c = ud;
    Node *n = *slot;
    if (!n) return;
    /* __xs_p_dd_X(args) is __xs_libm("X", args) where the target has X */
    if (VAL_TAG(n) == NODE_CALL && n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT &&
        n->call.callee->ident.name && strncmp(n->call.callee->ident.name, "__xs_p_dd_", 10) == 0 &&
        in_list(c->libm, n->call.callee->ident.name + 10)) {
        Node *nm = node_new(NODE_LIT_STRING, n->span);
        nm->lit_string.sval = xs_strdup(n->call.callee->ident.name + 10);
        nm->lit_string.parts = nodelist_new();
        NodeList args = nodelist_new();
        nodelist_push(&args, nm);
        for (int i = 0; i < n->call.args.len; i++) nodelist_push(&args, n->call.args.items[i]);
        free(n->call.args.items);
        n->call.args = args;
        free(n->call.callee->ident.name);
        n->call.callee->ident.name = xs_strdup("__xs_libm");
    }
    if (VAL_TAG(n) == NODE_IDENT && n->ident.name &&
        (strncmp(n->ident.name, "__xs_m_", 7) == 0 || strncmp(n->ident.name, "__xs_p_", 7) == 0))
        mark_used(ud, n->ident.name);
    wv_children(n, mark_refs, ud);
}

static void mark_used(MCtx *c, const char *name) {
    int i = prelude_index(c->prelude, name);
    if (i < 0 || c->used[i]) return;
    c->used[i] = 1;
    wv_children(c->prelude->program.stmts.items[i], mark_refs, c);
}

static int is_native(MCtx *c, const char *name) {
    for (int i = 0; c->native && c->native[i]; i++)
        if (strcmp(c->native[i], name) == 0) return 1;
    return 0;
}

/* a receiver whose kind is plain from the syntax */
static int lit_receiver(Node *r) {
    switch (VAL_TAG(r)) {
    case NODE_LIT_STRING: case NODE_INTERP_STRING: case NODE_LIT_ARRAY:
    case NODE_LIT_TUPLE: case NODE_LIT_MAP: case NODE_LIT_INT: case NODE_LIT_FLOAT:
    case NODE_LIST_COMP: case NODE_MAP_COMP: case NODE_RANGE:
        return 1;
    default:
        return 0;
    }
}

static Node *m_ident(const char *name, Span sp) {
    Node *id = node_new(NODE_IDENT, sp);
    id->ident.name = xs_strdup(name);
    return id;
}

static Node *m_block_of(Node *expr, Span sp) {
    Node *b = node_new(NODE_BLOCK, sp);
    b->block.stmts = nodelist_new();
    b->block.has_decls = -1;
    b->block.expr = expr;
    return b;
}

/* __xs_m_<name>(recv, args...), the args copied. Args past the ones the
   function takes are still worked out, in order, and dropped (as a
   builtin method ignores them). */
static Node *prelude_call(MCtx *c, const char *fname, Node *recv, Node *mc) {
    Span sp = mc->span;
    Node *call = node_new(NODE_CALL, sp);
    call->call.callee = m_ident(fname, sp);
    call->call.args = nodelist_new();
    call->call.kwargs = nodepairlist_new();
    nodelist_push(&call->call.args, recv);
    int k = prelude_index(c->prelude, fname);
    Node *fd = k >= 0 ? c->prelude->program.stmts.items[k] : NULL;
    int takes = -1;
    if (fd && VAL_TAG(fd) == NODE_FN_DECL) {
        ParamList *pl = &fd->fn_decl.params;
        takes = pl->len - 1;
        for (int i = 0; i < pl->len; i++) if (pl->items[i].variadic) takes = -1;
    }
    Node *blk = NULL;
    for (int i = 0; i < mc->method_call.args.len; i++) {
        int before = c_clone_failures;
        Node *a = c_clone_node(mc->method_call.args.items[i]);
        if (c_clone_failures != before) { node_free(call); if (blk) node_free(blk); return NULL; }
        if (takes < 0 || i < takes) { nodelist_push(&call->call.args, a); continue; }
        if (!blk) blk = m_block_of(NULL, sp);
        Node *es = node_new(NODE_EXPR_STMT, sp);
        es->expr_stmt.expr = a;
        nodelist_push(&blk->block.stmts, es);
    }
    if (blk) {
        /* the args it takes go first, as the call would have them */
        if (call->call.args.len > 1) {
            NodeList pre = nodelist_new();
            for (int i = 1; i < call->call.args.len; i++) {
                char nm[32];
                snprintf(nm, sizeof nm, "__ma%d", c->seq++);
                Node *let = node_new(NODE_LET, sp);
                let->let.name = xs_strdup(nm);
                let->let.value = call->call.args.items[i];
                nodelist_push(&pre, let);
                call->call.args.items[i] = m_ident(nm, sp);
            }
            for (int i = 0; i < blk->block.stmts.len; i++) nodelist_push(&pre, blk->block.stmts.items[i]);
            free(blk->block.stmts.items);
            blk->block.stmts = pre;
        }
        blk->block.expr = call;
        return blk;
    }
    return call;
}

/* math.f(args) / math.pi, and the math builtins (sqrt(x) ...) a
   program doesn't declare itself: the prelude's */
static int math_rewrite(MCtx *c, Node **slot) {
    Node *n = *slot;
    char fname[96];
    if (VAL_TAG(n) == NODE_METHOD_CALL && n->method_call.obj &&
        VAL_TAG(n->method_call.obj) == NODE_IDENT && mn_has(&c->math, n->method_call.obj->ident.name) &&
        !n->method_call.kwargs.len) {
        snprintf(fname, sizeof fname, "__xs_p_math_%s", n->method_call.method);
        if (prelude_index(c->prelude, fname) < 0) return 0;
        Node *call = node_new(NODE_CALL, n->span);
        call->call.callee = m_ident(fname, n->span);
        call->call.args = n->method_call.args;
        call->call.kwargs = nodepairlist_new();
        n->method_call.args = nodelist_new();
        node_free(n);
        *slot = call;
        mark_used(c, fname);
        return 1;
    }
    if (VAL_TAG(n) == NODE_FIELD && n->field.obj && VAL_TAG(n->field.obj) == NODE_IDENT &&
        mn_has(&c->math, n->field.obj->ident.name)) {
        snprintf(fname, sizeof fname, "__xs_p_math_%s", n->field.name);
        int k = prelude_index(c->prelude, fname);
        if (k < 0 || VAL_TAG(c->prelude->program.stmts.items[k]) != NODE_LET) return 0;
        node_free(n);
        *slot = m_ident(fname, span_zero());
        mark_used(c, fname);
        return 1;
    }
    if (VAL_TAG(n) == NODE_CALL && n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT &&
        !n->call.kwargs.len) {
        static const char *const globals[] = { "pow", "sqrt", "log", "sin", "cos", "tan", NULL };
        const char *g = n->call.callee->ident.name;
        /* repr(v) prints the way str(v) does */
        if (g && strcmp(g, "repr") == 0 && !mn_has(&c->fns, g)) {
            free(n->call.callee->ident.name);
            n->call.callee->ident.name = xs_strdup("str");
            return 1;
        }
        if (!g || !in_list(globals, g) || mn_has(&c->fns, g)) return 0;
        snprintf(fname, sizeof fname, "__xs_p_math_%s", g);
        free(n->call.callee->ident.name);
        n->call.callee->ident.name = xs_strdup(fname);
        mark_used(c, fname);
        return 1;
    }
    return 0;
}

static void rewrite_methods(Node **slot, void *ud) {
    MCtx *c = ud;
    Node *n = *slot;
    if (!n) return;
    wv_children(n, rewrite_methods, ud);
    if (math_rewrite(c, slot)) return;
    if (VAL_TAG(n) != NODE_METHOD_CALL) return;
    const char *name = n->method_call.method;
    Node *recv = n->method_call.obj;
    if (!name || !recv || n->method_call.optional || n->method_call.kwargs.len) return;
    for (int i = 0; i < n->method_call.args.len; i++)
        if (n->method_call.args.items[i] && VAL_TAG(n->method_call.args.items[i]) == NODE_SPREAD)
            return;
    if (is_native(c, name) || mn_has(c->methods, name)) return;
    char fname[96];
    snprintf(fname, sizeof fname, "__xs_m_%s", name);
    if (prelude_index(c->prelude, fname) < 0) return;
    if (VAL_TAG(recv) == NODE_IDENT && recv->ident.name && mn_has(c->spaces, recv->ident.name))
        return;
    Span sp = n->span;
    if (lit_receiver(recv)) {
        Node *call = prelude_call(c, fname, recv, n);
        if (!call) return;
        n->method_call.obj = NULL;
        node_free(n);
        *slot = call;
        mark_used(c, fname);
        return;
    }
    /* if __xs_p_use(o, "name") { __xs_m_name(o, args) } else { o.name(args) },
       with o in a temporary unless it's a plain name */
    Node *call = prelude_call(c, fname, NULL, n);
    if (!call) return;
    Node *blk = NULL;
    Node *o = recv;
    if (VAL_TAG(recv) != NODE_IDENT) {
        char tmp[32];
        snprintf(tmp, sizeof tmp, "__mo%d", c->seq++);
        blk = m_block_of(NULL, sp);
        Node *let = node_new(NODE_LET, sp);
        let->let.name = xs_strdup(tmp);
        let->let.value = recv;
        nodelist_push(&blk->block.stmts, let);
        o = m_ident(tmp, sp);
        n->method_call.obj = m_ident(tmp, sp);
    }
    Node *the_call = VAL_TAG(call) == NODE_BLOCK ? call->block.expr : call;
    the_call->call.args.items[0] = VAL_TAG(o) == NODE_IDENT ? m_ident(o->ident.name, sp) : o;
    Node *test = node_new(NODE_CALL, sp);
    test->call.callee = m_ident("__xs_p_use", sp);
    test->call.args = nodelist_new();
    test->call.kwargs = nodepairlist_new();
    nodelist_push(&test->call.args, o == recv ? m_ident(o->ident.name, sp) : o);
    Node *nm = node_new(NODE_LIT_STRING, sp);
    nm->lit_string.sval = xs_strdup(name);
    nm->lit_string.parts = nodelist_new();
    nodelist_push(&test->call.args, nm);
    Node *ife = node_new(NODE_IF, sp);
    ife->if_expr.cond = test;
    ife->if_expr.then = m_block_of(call, sp);
    ife->if_expr.elif_conds = nodelist_new();
    ife->if_expr.elif_thens = nodelist_new();
    ife->if_expr.else_branch = m_block_of(n, sp);
    if (blk) { blk->block.expr = ife; *slot = blk; }
    else *slot = ife;
    mark_used(c, fname);
    mark_used(c, "__xs_p_use");
}

static void mn_fns(Node **slot, void *ud) {
    Node *n = *slot;
    MCtx *c = ud;
    if (VAL_TAG(n) == NODE_FN_DECL && n->fn_decl.name) mn_add(&c->fns, n->fn_decl.name);
    if (VAL_TAG(n) == NODE_IMPORT && n->import.nparts == 1 && strcmp(n->import.path[0], "math") == 0)
        mn_add(&c->math, n->import.alias ? n->import.alias : "math");
    wv_children(n, mn_fns, ud);
}

void lower_methods(Node *program, const char *const *native, const char *const *libm) {
    if (!program || VAL_TAG(program) != NODE_PROGRAM) return;
    Node *prelude = prelude_parse();
    if (!prelude) return;
    MNames methods = {0}, spaces = {0};
    MScan sc = { &methods, &spaces };
    wv_children(program, mn_scan, &sc);
    MCtx c = { .prelude = prelude, .native = native, .libm = libm, .methods = &methods, .spaces = &spaces };
    wv_children(program, mn_fns, &c);
    c.used = xs_calloc((size_t)prelude->program.stmts.len + 1, 1);
    for (int i = 0; i < program->program.stmts.len; i++)
        rewrite_methods(&program->program.stmts.items[i], &c);
    /* and what earlier passes of the target call by name */
    for (int i = 0; i < program->program.stmts.len; i++)
        mark_refs(&program->program.stmts.items[i], &c);
    /* the prelude functions that are used go in first */
    NodeList out = nodelist_new();
    for (int i = 0; i < prelude->program.stmts.len; i++) {
        if (c.used[i]) {
            nodelist_push(&out, prelude->program.stmts.items[i]);
            prelude->program.stmts.items[i] = NULL;
        }
    }
    if (out.len) {
        for (int i = 0; i < program->program.stmts.len; i++)
            nodelist_push(&out, program->program.stmts.items[i]);
        free(program->program.stmts.items);
        program->program.stmts = out;
    } else {
        free(out.items);
    }
    free(c.used);
    node_free(prelude);
    mn_free(&methods);
    mn_free(&spaces);
    mn_free(&c.math);
    mn_free(&c.fns);
}

/* ---- operator methods ----
   impl P { fn +(self, o) { ... } } gives P a method __op_add, and each
   `a + b` in the program (once some type has one) becomes
   { let l = a; if __xs_opt_add(l) { l.__op_add(b) } else { l + b } },
   __xs_opt_add saying whether l's type has it. b is evaluated where the
   operator would evaluate it, so `and` / `or` keep short-circuiting. */
static const struct { const char *op; const char *name; } g_ops[] = {
    {"+", "add"}, {"-", "sub"}, {"*", "mul"}, {"/", "div"}, {"%", "mod"},
    {"==", "eq"}, {"!=", "ne"}, {"<", "lt"}, {">", "gt"}, {"<=", "le"},
    {">=", "ge"}, {"++", "concat"}, {"&&", "and"}, {"||", "or"},
};
#define N_OPS ((int)(sizeof g_ops / sizeof g_ops[0]))

typedef struct {
    MNames types[N_OPS];     /* the types with a method for each op */
    MNames eq_classes;       /* types with ==: their != is its opposite */
    char  *bases[256][2];    /* (class, one of its bases) */
    int    n_bases;
    int    seq;
} OpCtx;

static int op_index(const char *op) {
    for (int i = 0; i < N_OPS; i++) if (strcmp(g_ops[i].op, op) == 0) return i;
    return -1;
}

static void op_members(NodeList *l, const char *type, OpCtx *c) {
    for (int i = 0; i < l->len; i++) {
        Node *m = l->items[i];
        if (!m || VAL_TAG(m) != NODE_FN_DECL || !m->fn_decl.name) continue;
        int k = op_index(m->fn_decl.name);
        if (k < 0) continue;
        mn_add(&c->types[k], type);
        char nm[32];
        snprintf(nm, sizeof nm, "__op_%s", g_ops[k].name);
        free(m->fn_decl.name);
        m->fn_decl.name = xs_strdup(nm);
    }
}

static void op_scan(Node **slot, void *ud) {
    Node *n = *slot;
    OpCtx *c = ud;
    if (!n) return;
    if (VAL_TAG(n) == NODE_IMPL_DECL && n->impl_decl.type_name) {
        op_members(&n->impl_decl.members, n->impl_decl.type_name, c);
        if (mn_has(&c->types[op_index("==")], n->impl_decl.type_name) &&
            !mn_has(&c->eq_classes, n->impl_decl.type_name))
            mn_add(&c->eq_classes, n->impl_decl.type_name);
    }
    if (VAL_TAG(n) == NODE_CLASS_DECL && n->class_decl.name) {
        op_members(&n->class_decl.members, n->class_decl.name, c);
        if (mn_has(&c->types[op_index("==")], n->class_decl.name))
            mn_add(&c->eq_classes, n->class_decl.name);
        for (int b = 0; b < n->class_decl.nbases && c->n_bases < 256; b++) {
            c->bases[c->n_bases][0] = n->class_decl.name;
            c->bases[c->n_bases][1] = n->class_decl.bases[b];
            c->n_bases++;
        }
    }
    wv_children(n, op_scan, ud);
}

static Node *op_assign_value(Node *n, const char *op);

static Node *op_rewrite_binop(OpCtx *c, Node *n, int k) {
    Span sp = n->span;
    char tmp[32], pred[48], meth[32];
    snprintf(tmp, sizeof tmp, "__opl%d", c->seq++);
    snprintf(pred, sizeof pred, "__xs_opt_%s", g_ops[k].name);
    snprintf(meth, sizeof meth, "__op_%s", g_ops[k].name);
    Node *left = n->binop.left;
    Node *right = n->binop.right;
    int failed_before = c_clone_failures;
    Node *right2 = c_clone_node(right);
    if (c_clone_failures != failed_before) { node_free(right2); return n; }
    Node *blk = m_block_of(NULL, sp);
    Node *let = node_new(NODE_LET, sp);
    let->let.name = xs_strdup(tmp);
    let->let.value = left;
    nodelist_push(&blk->block.stmts, let);
    /* the method's branch */
    Node *mc = node_new(NODE_METHOD_CALL, sp);
    mc->method_call.obj = m_ident(tmp, sp);
    mc->method_call.method = xs_strdup(meth);
    mc->method_call.args = nodelist_new();
    mc->method_call.kwargs = nodepairlist_new();
    nodelist_push(&mc->method_call.args, right2);
    Node *test = node_new(NODE_CALL, sp);
    test->call.callee = m_ident(pred, sp);
    test->call.args = nodelist_new();
    test->call.kwargs = nodepairlist_new();
    nodelist_push(&test->call.args, m_ident(tmp, sp));
    n->binop.left = m_ident(tmp, sp);
    Node *ife = node_new(NODE_IF, sp);
    ife->if_expr.cond = test;
    ife->if_expr.then = m_block_of(mc, sp);
    ife->if_expr.elif_conds = nodelist_new();
    ife->if_expr.elif_thens = nodelist_new();
    ife->if_expr.else_branch = m_block_of(n, sp);
    /* != on a type with only ==: the opposite of it */
    if (strcmp(g_ops[k].op, "!=") == 0) {
        if (c->eq_classes.n) {
            Node *right3 = c_clone_node(right);
            Node *mc2 = node_new(NODE_METHOD_CALL, sp);
            mc2->method_call.obj = m_ident(tmp, sp);
            mc2->method_call.method = xs_strdup("__op_eq");
            mc2->method_call.args = nodelist_new();
            mc2->method_call.kwargs = nodepairlist_new();
            nodelist_push(&mc2->method_call.args, right3);
            Node *neg = node_new(NODE_UNARY, sp);
            memcpy(neg->unary.op, "!", 2);
            neg->unary.expr = mc2;
            neg->unary.prefix = 1;
            Node *t2 = node_new(NODE_CALL, sp);
            t2->call.callee = m_ident("__xs_opt_eqc", sp);
            t2->call.args = nodelist_new();
            t2->call.kwargs = nodepairlist_new();
            nodelist_push(&t2->call.args, m_ident(tmp, sp));
            nodelist_push(&ife->if_expr.elif_conds, t2);
            nodelist_push(&ife->if_expr.elif_thens, m_block_of(neg, sp));
        }
    }
    blk->block.expr = ife;
    return blk;
}

static int op_wanted(OpCtx *c, const char *op) {
    int k = op_index(op);
    if (k < 0) return -1;
    if (c->types[k].n) return k;
    if (strcmp(op, "!=") == 0 && c->eq_classes.n) return k;
    return -1;
}

static void op_rewrite(Node **slot, void *ud) {
    OpCtx *c = ud;
    Node *n = *slot;
    if (!n) return;
    wv_children(n, op_rewrite, ud);
    if (VAL_TAG(n) == NODE_BINOP) {
        int k = op_wanted(c, n->binop.op);
        if (k >= 0) *slot = op_rewrite_binop(c, n, k);
        return;
    }
    /* x op= v is x = x op v */
    if (VAL_TAG(n) == NODE_ASSIGN && n->assign.op[0] && strcmp(n->assign.op, "=") != 0) {
        char op[8];
        snprintf(op, sizeof op, "%s", n->assign.op);
        size_t L = strlen(op);
        if (L < 2 || op[L - 1] != '=') return;
        op[L - 1] = 0;
        int k = op_wanted(c, op);
        if (k < 0) return;
        Node *v = op_assign_value(n, op);
        if (!v) return;
        n->assign.value = op_rewrite_binop(c, v, k);
        memcpy(n->assign.op, "=", 2);
    }
}

static Node *op_assign_value(Node *n, const char *op) {
    int failed_before = c_clone_failures;
    Node *lhs = c_clone_node(n->assign.target);
    if (c_clone_failures != failed_before) { node_free(lhs); return NULL; }
    Node *b = node_new(NODE_BINOP, n->span);
    snprintf(b->binop.op, sizeof b->binop.op, "%s", op);
    b->binop.left = lhs;
    b->binop.right = n->assign.value;
    return b;
}

/* a class is in each list one of its bases is in */
static void op_inherit_into(OpCtx *c, MNames *l) {
    for (int changed = 1; changed; ) {
        changed = 0;
        for (int b = 0; b < c->n_bases; b++)
            if (mn_has(l, c->bases[b][1]) && !mn_has(l, c->bases[b][0])) {
                mn_add(l, c->bases[b][0]);
                changed = 1;
            }
    }
}

static void op_inherit(OpCtx *c) {
    for (int k = 0; k < N_OPS; k++) op_inherit_into(c, &c->types[k]);
    op_inherit_into(c, &c->eq_classes);
}

void lower_operators(Node *program) {
    if (!program || VAL_TAG(program) != NODE_PROGRAM) return;
    OpCtx c;
    memset(&c, 0, sizeof c);
    wv_children(program, op_scan, &c);
    op_inherit(&c);
    int any = 0;
    for (int k = 0; k < N_OPS; k++) if (c.types[k].n) any = 1;
    if (!any) { mn_free(&c.eq_classes); return; }
    for (int i = 0; i < program->program.stmts.len; i++)
        op_rewrite(&program->program.stmts.items[i], &c);
    /* the type tests, first in the program */
    SB src;
    sb_init(&src);
    for (int k = 0; k < N_OPS; k++) {
        sb_printf(&src, "fn __xs_opt_%s(v) {\n    let t = type(v)\n    return false", g_ops[k].name);
        for (int j = 0; j < c.types[k].n; j++)
            sb_printf(&src, " or t == \"%s\"", c.types[k].v[j]);
        sb_add(&src, "\n}\n");
    }
    sb_add(&src, "fn __xs_opt_eqc(v) {\n    let t = type(v)\n    return false");
    for (int j = 0; j < c.eq_classes.n; j++)
        sb_printf(&src, " or t == \"%s\"", c.eq_classes.v[j]);
    sb_add(&src, "\n}\n");
    Lexer lex;
    lexer_init(&lex, src.data, "<operators>");
    TokenArray ta = lexer_tokenize(&lex);
    Parser p;
    parser_init(&p, &ta, "<operators>");
    Node *defs = parser_parse(&p);
    token_array_free(&ta);
    comment_list_free(&lex.comments);
    if (defs && !p.had_error) {
        NodeList out = nodelist_new();
        for (int i = 0; i < defs->program.stmts.len; i++) {
            nodelist_push(&out, defs->program.stmts.items[i]);
            defs->program.stmts.items[i] = NULL;
        }
        for (int i = 0; i < program->program.stmts.len; i++)
            nodelist_push(&out, program->program.stmts.items[i]);
        free(program->program.stmts.items);
        program->program.stmts = out;
    }
    if (defs) node_free(defs);
    free(src.data);
    for (int k = 0; k < N_OPS; k++) mn_free(&c.types[k]);
    mn_free(&c.eq_classes);
}

typedef struct { const char *from, *to; } Rename;

static void rename_walk(Node **slot, void *ud) {
    Rename *r = ud;
    Node *n = *slot;
    if (!n) return;
    if (VAL_TAG(n) == NODE_CALL && n->call.callee && VAL_TAG(n->call.callee) == NODE_IDENT &&
        n->call.callee->ident.name && strcmp(n->call.callee->ident.name, r->from) == 0) {
        free(n->call.callee->ident.name);
        n->call.callee->ident.name = xs_strdup(r->to);
    }
    wv_children(n, rename_walk, ud);
}

void rename_calls(Node *program, const char *from, const char *to) {
    Rename r = { from, to };
    wv_children(program, rename_walk, &r);
}
