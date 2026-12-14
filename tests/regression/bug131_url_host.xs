-- skip-emit: c (no url module there)
-- url.parse: the host ends at the first of / ? #, so a fragment right
-- after it isn't taken for part of the name

import url

assert_eq(url.parse("https://ex.com#frag").host, "ex.com")
assert_eq(url.parse("https://ex.com#frag").fragment, "frag")
assert_eq(url.parse("http://h?q=1").host, "h")
assert_eq(url.parse("http://h/p").path, "/p")

println("bug131: ok")
