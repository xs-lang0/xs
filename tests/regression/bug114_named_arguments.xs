-- skip-emit: all (the transpilers don't lower all of this yet, see STATUS.md)
-- named arguments and defaults on methods, constructors and modules

struct P { x }
impl P {
    fn pick(self, k = 3, j = 4) { [self.x, k, j] }
    fn make(a, b = 2) { [a, b] }
}
let p = P { x: 1 }
assert_eq(p.pick(), [1, 3, 4])
assert_eq(p.pick(j: 9), [1, 3, 9])
assert_eq(p.pick(5, j: 9), [1, 5, 9])
assert_eq(p.pick(j: 1, k: 2), [1, 2, 1])
assert_eq(P::make(7, b: 8), [7, 8])
let none = null
assert_eq(none?.pick(j: 1), null)

class Account {
    fn init(self, owner, balance = 0, limit = 100) {
        self.owner = owner
        self.balance = balance
        self.limit = limit
    }
    fn show(self, sep = " ") { "{self.owner}{sep}{self.balance}{sep}{self.limit}" }
}
class Saver : Account {
    fn init(self, owner, rate = 5) {
        super.init(owner, limit: 1)
        self.rate = rate
    }
}
assert_eq(Account("a").show(), "a 0 100")
assert_eq(Account("a", 7).show(), "a 7 100")
assert_eq(Account("a", limit: 3).show(sep: "-"), "a-0-3")
assert_eq(Account(balance: 2, owner: "b").show(), "b 2 100")
let s = Saver("c", rate: 6)
assert_eq([s.show(), s.rate], ["c 0 1", 6])

var said = null
try { Account() } catch e { said = e.message }
assert_eq(said, "init for 'Account' expected 3 args, got 0")

-- a rest parameter after a name is empty when nothing is left for it
fn log(level, prefix = ">", ...parts) { [level, prefix, parts] }
assert_eq(log("i", prefix: "!"), ["i", "!", []])
assert_eq(log("i", "!", 1, 2), ["i", "!", [1, 2]])
assert_eq(log(level: "w"), ["w", ">", []])

-- typed parameters that are skipped take their defaults
fn area(w: int = 2, h: int = 3) -> int { w * h }
assert_eq(area(h: 10), 20)

@memoize
fn power(base, exp = 2) { base ** exp }
assert_eq([power(3), power(3, exp: 3), power(exp: 1, base: 5)], [9, 27, 5])

println("named arguments: ok")
