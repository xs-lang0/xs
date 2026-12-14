@memoize
fn twice(n) { n * 2 }

class Pair {
    fn init(self, a, b = 2) {
        self.a = a
        self.b = b
    }
}

export { twice, Pair }
