-- EXPECT_ERROR: P0001
-- A plain function named after a keyword could never be called: here
-- `spawn()` would start a task instead of running the function, so the
-- name is refused where it's declared.

fn spawn() {
    println("never runs")
}

spawn()
