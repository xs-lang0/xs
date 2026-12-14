-- EXPECT_ERROR: S0044
-- Nothing is called `maht`: caught before the program runs.

println("never runs")
import maht
println(maht.sqrt(4.0))
