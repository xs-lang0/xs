-- bug111: calling a function a map holds. The C output ran the built-in
-- method instead when the function was kept under one's name (`get`,
-- `push`, `len`), and so did wasm, where any such function called
-- without arguments trapped and one with three or more was refused.

let o = {
    name: fn() { return "plain" },
    get: fn() { return "own get" },
    push: fn(x) { return x + 1 },
    len: fn() { return 42 },
    add3: fn(a, b, c) { return a + b + c },
}
println(o.name())
println(o.get())
println(o.push(4))
println(o.len())
println(o.add3(1, 2, 3))

-- one that captures, and one put there later
fn counter(start) {
    var n = start
    return {get: fn() {
        n = n + 1
        return n
    }}
}
let c = counter(5)
c.get()
println(c.get())
o.get = fn() { return "new get" }
println(o.get())

-- arguments are worked out once
var calls = 0
fn arg() {
    calls = calls + 1
    return 10
}
println(o.push(arg()), calls)

-- built-ins and user methods of the same names are still there
struct Box { v }
impl Box {
    fn get(self) { return self.v }
}
println(Box { v: 7 }.get())
let data = {a: 1, b: 2}
println(data.get("a"), data.len())
let list = [1, 2]
list.push(3)
println(list.len(), list)
