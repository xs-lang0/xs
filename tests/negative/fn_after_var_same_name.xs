-- EXPECT_ERROR: S0043
-- Functions are hoisted, so `score` below is replaced by the variable
-- before its line runs: `score()` would call 0. The interpreter used to
-- call the function anyway while the VM called the variable.

let score = 0
fn score() { return 10 }
println(score())
