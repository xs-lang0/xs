-- Types built from the importing file with `lib.Name { ... }`.
module Utils {
    fn utilize() { return "utilized" }
}

struct Lib {
    options: map
}

impl Lib {
    -- no `self`: still called on an instance
    fn foo() { return "foo" }
    fn start(self) { return Utils.utilize() }
}

fn new_lib(opts: map) -> Lib {
    return Lib { options: opts }
}
