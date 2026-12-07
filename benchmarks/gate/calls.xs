fn fib(n) {
    if n <= 1 { return n }
    return fib(n - 1) + fib(n - 2)
}
fn count_down(n, acc) {
    if n == 0 { return acc }
    return count_down(n - 1, acc + 1)
}
println(fib(20))
println(count_down(20000, 0))
