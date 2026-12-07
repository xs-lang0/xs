# XS benchmarks

Two different things live here.

## The perf gate

`make perf-gate` is what keeps xs from getting slower. It runs every
workload in `gate/` on `--interp`, `--vm` and `--jit` under valgrind's
cachegrind and counts the instructions each one takes, once with `./xs`
and once with a binary built from a base commit. It fails if:

- any workload on any backend takes more than 1% more instructions
  than on the base, or
- the three backends print different things for the same workload.

Instruction counts are exact and come out the same on every run, so the
gate can be strict where wall-clock timing can't (shared CI runners
easily vary by 20%). CI runs it on every push and pull request against
the commit before, and puts the table in the run summary.

```sh
make perf-gate                    # this tree vs HEAD (your uncommitted work)
make perf-gate BASE=origin/main   # vs any commit
TOLERANCE=0.005 make perf-gate    # stricter
GATE_ONLY=maps make perf-gate     # one workload
BASE_XS=../old/xs bash benchmarks/gate.sh   # vs a binary you already have
```

The base is built in `build/perf-base` (a throwaway git worktree). When
the base prints something else for a workload, say because it had a bug
that has since been fixed, that row is shown but not compared, since the
two binaries did different work.

| workload    | leans on                                           |
|-------------|----------------------------------------------------|
| `calls`     | recursion, deep tail-ish recursion                 |
| `loops`     | while / for-range integer loops                    |
| `floats`    | float arithmetic                                   |
| `arrays`    | push, index, nested loops over arrays              |
| `strings`   | concatenation, interpolation, split, join          |
| `text`      | one long string grown by `+`, split/join, sha256   |
| `maps`      | insert, lookup, update, delete, iteration          |
| `closures`  | captured variables, higher-order calls             |
| `objects`   | structs, impl methods, field access                |
| `control`   | match, try/catch, break/continue                   |
| `startup`   | an almost empty program                            |

If a change has to cost instructions (a correctness fix, say), the gate
will flag it; say why in the PR. If you speed something up, the next
change is measured against the faster number, so gains stick.

When adding a workload, keep it small (it runs six times under
valgrind), put the work inside functions, and make sure it prints the
same thing on all three backends.

## Cross-runtime timings

`make bench` times the `bench_*` programs under xs (interp, vm, jit),
CPython, Node.js and Go (any runtime missing from PATH is skipped) and
writes a markdown table plus `results.json`. It's for seeing where xs
stands, not for gating.

- `REPS=N`    wall time is best-of-N (default 5)
- `WARMUP=N`  warmup runs per bench (default 1)

| file                  | what                                    |
|-----------------------|-----------------------------------------|
| `bench_fib.*`         | recursive fibonacci(30)                 |
| `bench_sort.*`        | quicksort of 1000 ints                  |
| `bench_mandelbrot.*`  | 200x200 mandelbrot, 500 iter cap        |
| `bench_nbody.*`       | 5-body solar system, 1000 steps         |
| `bench_json.*`        | 500-record json encode/parse round-trip |
| `bench_strings.*`     | build, split, and upper-case 500 words  |
| `bench_hash.*`        | sha-256 a 55 KB buffer 50 times         |
| `bench_startup.*`     | process spawn + `println "hi"`          |
