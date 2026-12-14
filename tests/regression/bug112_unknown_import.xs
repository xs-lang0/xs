-- skip-emit: c, js, wasm (what's importable there is settled when compiling)
-- bug112: importing a module that doesn't exist bound null on the VM and
-- said nothing, and so did a name the module doesn't have; the program
-- failed later, somewhere else. The interpreter skipped the import and
-- stopped at the first use. Both are errors at the import now.

try {
    import nosuchmodule
    println("imported", nosuchmodule)
} catch e {
    println(e.kind, e.message)
}

try {
    import maht
} catch e {
    println(e.message)
}

try {
    from math import { sqrt, nosuchfn }
    println("got", nosuchfn)
} catch e {
    println(e.kind, e.message)
}

try {
    use "nosuchfile.xs"
    println("loaded")
} catch e {
    println(e.kind, e.message)
}

-- what's there still comes in, under any form
import math
import math as m
from math import { floor }
println(math.sqrt(16.0), m.PI > 3.0, floor(2.5))

module geo {
    fn area(w, h) { return w * h }
}
import geo
println(geo.area(2, 3))
