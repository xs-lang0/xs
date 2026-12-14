-- skip-emit: all (the transpilers don't lower all of this yet, see STATUS.md)
-- skip-backend: xs.wasm (no threads: a task runs to its end where it's spawned)
-- tasks that have to run at the same time

import async
import time

-- the one that's done first wins, wherever it is in the list
assert_eq(async.race([spawn { time.sleep(0.2)
    "slow" }, spawn { "fast" }]), "fast")

-- a bounded channel between two tasks of a nursery
let jobs = channel(2)
var got = []
nursery {
    spawn {
        for i in 0..50 { jobs.send(i) }
        jobs.close()
    }
    spawn {
        loop {
            let (v, ok) = jobs.recv_pair()
            if not ok { break }
            got.push(v)
        }
    }
}
assert_eq([got.len(), got.sum()], [50, 1225])

println("tasks together: ok")
