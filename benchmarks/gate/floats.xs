fn mandel(cx, cy, max) {
    var zx = 0.0
    var zy = 0.0
    var i = 0
    while i < max {
        if zx * zx + zy * zy > 4.0 { return i }
        let tx = zx * zx - zy * zy + cx
        zy = 2.0 * zx * zy + cy
        zx = tx
        i = i + 1
    }
    return max
}
fn grid(size) {
    var total = 0
    var y = 0
    while y < size {
        var x = 0
        while x < size {
            total = total + mandel(-2.0 + 3.0 * float(x) / float(size), -1.5 + 3.0 * float(y) / float(size), 60)
            x = x + 1
        }
        y = y + 1
    }
    return total
}
println(grid(40))
