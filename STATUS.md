# XS Status

What works, what's partial, and what's planned. For the current
release number, check `git tag` or `xs --version`.

## Bytecode VM

The bytecode VM is the default backend. Bare `xs file.xs` runs on the
VM; pass `--interp` to force the tree-walker, `--jit` to use the
tier-2 JIT. The VM passes the full test suite and is ~4-5x faster
than the tree-walk interpreter on compute-heavy code. Programs that
register `plugin.runtime.after_eval` hooks auto-fall back to the
interpreter.

## Tree-Walk Interpreter

Reserved for debugging and for the handful of plugins that rely on
AST-level runtime hooks. Pass `--interp` to force it.

| Feature | Status |
|---------|--------|
| Variables (let, var, const) | works |
| All data types (int, float, str, bool, null, array, map, tuple, range, re) | works |
| Arithmetic, bitwise, logical operators | works |
| String interpolation, escapes, methods | works |
| Control flow (if/elif/else, for, while, loop, match, break, continue) | works |
| Pattern matching with destructuring, guards, nested patterns | works |
| Functions, closures, default params, variadic, arrow lambdas | works |
| Function overloading (dispatch by arity) | works |
| Tagged blocks (user-defined control structures) | works |
| Reactive bindings (bind) | works |
| Gradual contracts (where clauses) | works |
| Generators (fn*/yield) | works |
| Structs, impl, traits | works |
| Enums with associated data | works |
| Classes with inheritance | works |
| Variance markers (`<+T>`, `<-T>`) on fn / struct / enum | works |
| Higher-rank `forall<T>` types | works |
| `@scoped` annotations + escape analysis | works |
| `@[macro]` procedural-macro markers | works |
| Static purity inference + `__pure?(f)` introspection | works |
| Decorators (`@on_start`/`@every`/`@cron`/`@watch`/`@once`/`@bench`/...) | works |
| Algebraic effects: effect/perform/handle/resume | works |
| Multi-shot effects (resume called more than once, nested performs) | works: the tree-walker re-runs the handle body for each resume, the VM and JIT replay a stack snapshot |
| Concurrency (spawn, async/await, channels, actors, nurseries) | works |
| Error handling (try/catch/finally, throw, defer) | works |
| Result / Option (`Ok` / `Err` / `Some`, their methods, postfix `?`) | works |
| Tail calls (`return f(...)` reuses the frame) | works |
| Modules and imports | works |
| List/map comprehensions | works |
| Pipe operator | works |
| Gradual typing (--check, --strict) | works |
| Plugin system | works |
| Standard library (36 modules) | works |
| HTTPS client via embedded BearSSL, certificates checked against the system's roots and Mozilla's | works |
| Generational refcount GC + concurrent cycle collector | works |
| First-class `Duration` type (`5s`, `100ms`, `1ns`, `2m30s`) | works |
| Temporal primitives (every, after, timeout, debounce) | works |
| Multi-line strings (triple-quote) | works |
| `do` expressions | works |
| `with` resource management | works |
| Named arguments | works |
| Enum methods via impl | works |

Full test run: `tests/test_*.xs` + adversarial suite + examples + CLI drivers all pass on Linux, macOS, and MinGW Windows.

## Bytecode VM (feature matrix)

Use `--vm` flag. Full feature parity with the interpreter (except reactive bindings, which evaluate once).

| Feature | Status |
|---------|--------|
| Arithmetic, variables, functions | works |
| Closures and upvalues | works |
| Control flow (if, while, for, loop, match) | works |
| Labeled break/continue | works |
| Arrays, maps, tuples, ranges | works |
| String interpolation | works |
| Pattern matching (literals, guards, tuples, enums, structs) | works |
| Functions with default params, variadic | works |
| Structs with impl methods, spread | works |
| Classes with inheritance and super | works |
| Traits | works |
| Enums with data and matching | works |
| Concurrency (spawn, channels, actors, async/await, nursery) | works |
| Algebraic effects (perform/handle/resume) | works |
| Error handling (try/catch/finally, throw, defer) | works |
| Result / Option (`Ok` / `Err` / `Some`, their methods, postfix `?`) | works |
| Tail calls (`return f(...)` reuses the frame) | works |
| Modules and imports | works |
| List/map comprehensions | works |
| Pipe operator | works |
| Plugin system (`load`, global.set, add_method) | works |
| All string methods (80+) | works |
| All array methods (50+) | works |
| All map methods (20+) | works |
| Number methods (is_even, digits, to_hex, etc.) | works |
| Result/Option methods (unwrap, is_ok, etc.) | works |
| Optional chaining (?.) | works |
| Range indexing (arr[1..3]) | works |
| All builtins matching interpreter | works |
| Growable stack, frames, locals, upvalues and defers (no fixed limits) | works |

The VM test (`test_vm.xs`) runs through `--vm` automatically from `tests/run.sh`. Every other test also runs under both backends and the two outputs are diffed; a divergence fails the test even if each backend passes on its own. Use `xs build file.xs` to compile, `xs run file.xsc` to execute.

## JIT Compiler

Opt-in via `--jit`. Single register-allocating tier, x86-64 and
aarch64. Bytecode is lowered to a small linear IR (`src/jit/ra_ir.h`),
basic blocks are split, per-block liveness is computed
(`src/jit/ra_live.c`), a linear-scan allocator (`src/jit/ra_alloc.c`)
maps virtual registers onto three callee-saved regs, and a per-arch
code generator emits native code with SMI fast paths for arithmetic
and compares, an XMM fast path for boxed `XS_FLOAT` binops, an inlined
monomorphic IC for `LOAD_GLOBAL`, inline closure-upvalue access, a
fused compare-and-branch peephole, and a refcount-pair elimination
pass that drops redundant incref/decref around dead produced values.
Recursive calls stay in native code through a small dispatcher
(`tier2_run_until`) that re-enters compiled protos via the
`XSProto.jit_entry` cache.

Supported opcodes (from `op_supported` in `src/jit/ra_lower.c`):
the full bytecode set. Locals live in registers, except the ones an
inner closure captures: those stay in the frame and their loads and
stores go through `vm_step_jit`, so the closure and the compiled code
always see the same value. Functions with `try`/`catch` compile too:
compiled code in them checks for a pending error after each operation
that can raise one, and when there is one it hands the frame back to
the VM, which unwinds to the handler and runs it. Control-flow ops
(`OP_YIELD`, `OP_THROW`, `OP_AWAIT`, `OP_SPAWN`, the `OP_EFFECT_*`
family, a `try`'s `finally`) and the actor / module / kwarg / import
set lower through the `vm_step_jit` deopt trampoline rather than full
native code, so calling code stays in tier-2 across `actor.method()`,
`import math`, generators, etc. Functions with `defer` compile: the
defer is registered by a VM step and the code jumps over the deferred
block, which the VM runs when the function returns or unwinds. A tail
call hands the locals back and lets the VM put the callee's frame in
place of the caller's, so deep `return f(...)` recursion runs in
constant stack here too. No template-JIT middle tier.

| Feature | Status |
|---------|--------|
| Register-allocating JIT (x86-64) | works |
| Register-allocating JIT (aarch64) | works |
| SMI fast paths for arithmetic and compares | works |
| XMM fast path for boxed floats | works |
| Inlined monomorphic IC for LOAD_GLOBAL | works |
| Closure upvalue ops in native | works |
| Recursive call re-entry via `jit_entry` | works |
| Refcount-pair peephole | works |
| Functions with `defer` | works |
| Functions with `try`/`catch` (the handler runs on the VM) | works |
| Tail calls (frame reuse) | works |
| Control-flow ops (THROW, AWAIT, YIELD, SPAWN, EFFECT_*, a try's finally) | deopt trampoline |

Observed numbers on a Linux x86-64 box:

| Workload              | `--vm`  | `--jit` | gcc -O2 | node  |
|-----------------------|---------|---------|---------|-------|
| fib(30)               |  133 ms |   33 ms |    2 ms |  77 ms |
| fib(35)               | 1489 ms |  358 ms |   14 ms | 139 ms |
| 10M-iter `while` sum  |  293 ms |   74 ms |    4 ms |  79 ms |
| 1M-iter `while` sum   |   32 ms |   10 ms |    1 ms |  72 ms |

Wall time, best of five, process startup included. The JIT is 3-4x
faster than `--vm`, edges out Node on loops and short recursion, and
falls behind on deep recursion, where V8's cross-call inlining pays
off. `bash tests/run.sh`
runs every test through `--jit` alongside `--interp` and `--vm` and
diffs the three outputs.

## Performance tracking

`make perf-gate` counts the instructions (valgrind's cachegrind) that a
fixed set of workloads in `benchmarks/gate/` takes on `--interp`, `--vm`
and `--jit`, for the working tree and for a base commit, and fails if
anything needs more than 1% more or the backends print different
things. CI runs it against the previous commit on every push and pull
request, so a slowdown on any backend blocks the change the same way a
failing test does. `benchmarks/README.md` has the details.

## C Transpiler

`xs --emit c file.xs` generates standalone C that compiles with gcc, clang (MinGW included) or Microsoft's compiler. It's written from the VM's bytecode, so what the compiler settles (scoping, patterns, defaults, what runs on the way out) means the same there, with only the parts of a small C runtime that the program uses in front.

What it can't take it refuses: no output, a non-zero exit and one line saying what and where, as in `error: --emit c can't take the http module (app.xs:3); run the program with xs`.

| Feature | Status |
|---------|--------|
| Variables, arithmetic, control flow | works |
| Functions, named arguments, defaults, rest params and spread, in any kind of call | works |
| Strings, interpolation, string methods | works |
| Arrays, maps, higher-order array methods | works |
| Structs with impl methods, trait default methods | works |
| Classes with inheritance and super, `is` with classes, traits and built-in types | works |
| Types declared inside functions | works |
| Enums with constructors and matching | works |
| Pattern matching, every pattern | works |
| Closures, nested fn decls, mutable capture | works |
| Operator methods (`fn +(self, o)`, `==` with its `!=`), struct field defaults, `..base` | works |
| String / array / map / number / range methods | works: the interpreter's whole set, from a shared library of xs code |
| Generators (`fn*`, `yield`, `g.next()`) | works, endless ones too; not a `yield` inside a `handle` |
| Async / await / spawn / nursery, channels, actors | works: tasks take turns on one thread, changing over where one waits |
| Tail calls | constant stack, as on the VM |
| `try` / `catch` / `finally`, `defer`, `with` | works |
| Ints past 64 bits | works (every operator; results that fit become ints again) |
| Result / Option (`Ok` / `Err` / `Some`, methods, postfix `?`) | works |
| Cross-file `use "./mod.xs"` (alias + selective destructure) | works |
| Stdlib `import` | `async`, `base64`, `cli`, `collections`, `csv`, `db`, `fmt`, `fs` (not `watch`), `json`, `log`, `math`, `os`, `path`, `process` (not `on_signal`), `random`, `re`, `reflect`, `string`, `test`, `time`; anything else is refused |
| Triggers (`@every`, `@delayed`, `@cron`, `@watch`, `@on_start`, `@on_exit`, `@on_signal`) and `@memoize`, `@retry`, `@timed`, `@trace` | works |
| Algebraic effects | works: the body of a handle has a stack of its own, so it can be anywhere when it performs |
| An arm that can resume twice | refused |
| Large programs (functions, lambdas, captures, try depth, defers, recursion) | works: no fixed tables in the transpiler or the runtime it emits |
| Plugins, `gfx` | refused (they need the xs runtime) |

Conformance suite: **18 / 18 PASS** under `gcc -O2`, matching interp / VM / JIT byte-for-byte. So does the regression corpus, less the files that need something refused above.

## JavaScript Transpiler

`xs --emit js file.xs` generates JavaScript for Node (18 and up) and browsers,
in one file with no packages. What it can't do it says, with the line, and
writes nothing.

| Feature | Status |
|---------|--------|
| Control flow, as statements or in the middle of an expression (`return`, `break`, `?` included) | works |
| Functions, closures, named arguments everywhere (methods, constructors, values only known when run), rest, spread, overloads, `where` | works |
| Structs, classes (several bases, `super`, positional fields), enums, traits, operator methods, modules, `use` | works |
| Match patterns, all of them, nested | works |
| Errors, with the kinds and messages of the VM; `defer`, `with`, `finally` on every way out | works |
| Effects: from callbacks, constructors, generators and defaults; arms that end the `handle`; resuming any number of times, without doing again what came before the perform | works |
| Tasks, `await`, channels, `select`, nurseries, actors, `async` / `thread` / `Promise` | works, as tasks that take turns: one runs until it waits for something |
| Generators, lazy, also where their body waits or performs | works |
| Reactive `bind`, `@memoize` / `@retry` / `@timed` / `@trace`, schedules (`@every`, `@delayed`, `@cron`, `@watch`, `@on_signal`, `@on_start`, `@on_exit`, `@once`) | works |
| Ints past 2^53 (BigInt, back to a number when they fit), whole floats, strings indexed by byte | works |
| String / array / map / number / range / regex methods, format specs | works: the native set, and the same longest match for regexes |
| Modules `math string re fmt random time fs io os path process cli json csv toml url base64 encode hash crypto uuid http collections db log test async Promise thread buf reflect` | works; files, processes, hashing and `http.serve` need Node |
| Modules `gfx net ffi gc tracing msgpack`, and `fs.watch`, `io.get_key_nowait`, `process.spawn`, `process.on_signal`, `crypto.aes_encrypt` / `aes_decrypt` | refused |
| Plugins, `@throttle`, `@debounce`, imports of installed packages, the provenance builtins, `argv` | refused |
| Tail calls | ordinary calls, so very deep ones run out of stack |

Conformance suite: **18 / 18 PASS** under Node, and the regression corpus matches the interpreter.

## WebAssembly

The path to running xs in a browser is the runtime build, not the
AOT transpiler.

| Build | What it gives you | Where |
|-------|-------------------|-------|
| `make wasm` | full runtime as `xs.wasm` (~1.4 MB), wasi target: the VM, the tree-walker and the transpilers. The native binary's feature set, less the JIT and what needs threads or a deep stack (below). | release artefact |
| `make wasm-browser` | stripped runtime as `xs-browser.wasm` (~600 kB after wasm-opt). TLS / x509 / RSA / EC / http_server / pkg / lint / doc / coverage are dropped, hashes / mac / kdf / symcipher kept. | release artefact, hosted at `static.xslang.org/xs.wasm` |

Both builds run programs on the VM, as the native binary does, after
the same checks; `--interp` picks the tree-walker, and a program that
hooks the evaluator or the parser gets it anyway. WASI has no threads
and a wasm engine gives the code it runs well under a megabyte of call
stack, so they differ from the native binary in a few ways: `spawn`
runs its block to the end before going on (an error in it still waits
for `await`), and code nested more than 1000 levels deep is a parse
error. Under `--interp` the call-depth cap is 200 and a generator works
out all its values when it's made; the VM pauses generators as usual
and recurses as deep as it does natively. Going past a limit is a
catchable `StackOverflow` or a parse error, not a crash.

The browser SDK at `static.xslang.org/xs.js` wraps `xs-browser.wasm`
with a virtual filesystem, captured stdout/stderr, and a `loadXS()` /
`xs.run()` / `xs.exec()` API. Releases publish both artefacts, and the
static repo's daily sync workflow picks up the browser build.

`xs --emit wasm file.xs` writes one module that needs only WASI preview 1.
What it can't do it says, with the line, and writes nothing.

| Feature | Status |
|---------|--------|
| Control flow, as statements or in the middle of an expression | works |
| Functions, closures, named arguments everywhere, rest, spread, overloads | works |
| Structs, classes (`super`, positional fields), enums, traits, operator methods, modules (also as values), `use` | works |
| Match patterns, all of them, nested | works |
| Errors, with the kinds and messages of the VM; `defer`, `with`, `finally` on every way out; runaway recursion is a StackOverflow | works |
| Effects: from callbacks and generators; arms that end the `handle`; resuming any number of times | works |
| Tasks, `await`, channels, `select`, nurseries, actors, `async` / `thread` / `Promise` | works, as tasks that take turns: one runs until it waits for something |
| Generators, lazy, also where their body waits or performs | works |
| Reactive `bind`, `@memoize` / `@retry` / `@timed` / `@trace`, `@every`, `@delayed`, `@watch`, `@on_start`, `@on_exit`, `@once` | works |
| Ints of any size, floats printed to the last digit, chars, durations | works |
| String / array / map / number / range / regex methods, format specs | works |
| Modules `math string re fmt random time fs io os path cli json csv url base64 encode uuid collections db log test async Promise thread buf reflect gc` | works; the few functions they lack here (`fs.abs`, `Promise.any`, `gc.stats`) are refused by name, and files are those in the directories the engine opens for it |
| Modules `gfx net http process hash crypto toml msgpack ffi tracing` | refused |
| Plugins, `@cron`, `@on_signal`, imports of installed packages, the provenance builtins, `argv` | refused |
| Tail calls | ordinary calls: 2048 deep, 700 where there are tasks, effects or generators |
| Memory | not freed until the program ends |

Conformance suite: **18 / 18 PASS**, matching interpreter / VM / JIT output
byte-for-byte, and the regression corpus does too. For a browser the `make
wasm-browser` runtime build remains the usual path; `--emit wasm` is the AOT
one.

## Tooling

| Tool | Status |
|------|--------|
| REPL with syntax highlighting | works |
| LSP server (hover, completion, diagnostics, definition, references, rename, formatting, signature help) | works |
| DAP debugger (breakpoints, stepping, variable inspection, evaluate) | works |
| VSCode extension | works: available on marketplace |
| Formatter (`xs fmt`) | works |
| Linter (`xs lint`) | works |
| Test runner (`xs test`) | works |
| Benchmarks (`xs bench`) | works |
| Execution tracer (`xs --record`, `xs replay`) | works |
| Profiler (`xs profile`) | works |
| Coverage (`xs coverage`) | works |
| Doc generator (`xs doc`) | works |
| One-file apps (`xs build --everywhere`) | works: tested on Windows x86-64, Linux x86-64 and aarch64, Chromium, Firefox and WebKit; macOS arm64 runs in the macOS CI job; macOS x86-64 untested |
| Running programs (`xs game.exe`, `xs run game.exe`) | works: started directly on Windows; on Linux/macOS Windows executables go through `wine` if installed, native ones run as-is |
| Package manager (`xs install/remove/update`) | works: git + local + reg.xslang.org via `xs install <name>`, `xs search`, `xs publish` (with `XS_REGISTRY_TOKEN`) |

## Platform Support

CI runs the full 8-layer suite on every commit across each of these.
libFuzzer runs the parser fuzz harness on a short budget, and the
WASM job cross-compiles with wasi-sdk and runs the conformance and
regression layers under wasmtime.

| Platform | Status |
|----------|--------|
| Linux (x86-64) | builds and tests pass; ASan + UBSan also clean |
| macOS (aarch64) | builds and tests pass |
| Windows (MinGW, x86-64) | builds and tests pass, statically linked (`-static` in Makefile); this is the released binary |
| Windows (Microsoft's compiler, x86-64) | `build.bat`; builds, and the test programs pass on all three backends |
| WASM (wasi-sdk 25) | conformance + regression layers pass under wasmtime 25 on both the VM and `--interp`; the few regression files that need threads or a native-sized stack are skipped there |
| iOS (arm64 device + x86_64 sim) | `make ios` produces `xs-ios.a` static archive (no JIT, App Store policy) |
| Android (arm64-v8a, armeabi-v7a, x86_64) | `make android` via NDK r25+ produces `libxs.so` per ABI |
| ESP32 (xtensa) | `make esp32` produces `libxs.a` for an ESP-IDF component (VM-only build) |
| Raspberry Pi (aarch64 Linux) | `make release CC=aarch64-linux-gnu-gcc` full feature set including JIT |

## Standard Library

37 modules are lazy-loaded on first `import` (`stdlib_load_module` in
`src/runtime/builtins.c`):
`math`, `time`, `io`, `string`, `path`, `base64`, `hash`, `uuid`, `collections`, `process`,
`random`, `os`, `json`, `log`, `fmt`, `test`, `csv`, `url`, `re`, `msgpack`, `Promise`,
`async`, `net`, `crypto`, `thread`, `buf`, `encode`, `db`, `cli`, `ffi`, `reflect`, `gc`,
`toml`, `http`, `fs`, `tracing`, `gfx`.

### Graphics (`gfx`)

Drawing (shapes, the built-in font, alpha blending, PNG and BMP in,
PNG out) is plain C over a pixel buffer, the same on every platform
and every backend; `tests/test_gfx.xs` checks it pixel by pixel on the
interpreter, the VM and the JIT, including a PNG of every colour type
and bit depth, interlaced ones, and BMPs of each kind it reads.

Windows go through whatever the platform already has, with nothing
linked in that isn't on every machine:

| Where | How | Tested |
|-------|-----|--------|
| Windows | Win32 (user32 / gdi32) | drawing and input, locally and in the Windows CI job |
| Linux | the X11 protocol over the server's socket, no Xlib; Xauthority cookies, local or TCP displays | drawing, keyboard, text, mouse and wheel under Xvfb in the Linux CI job; a server or window that goes away ends the loop with `quit` |
| macOS | AppKit through the Objective-C runtime, loaded when the first window opens | in the macOS CI job only |
| Playground (`xs.js`) | a `<canvas>` fed by the worker through a shared event ring | Chromium, Firefox and WebKit |
| `--everywhere` pages | a `<canvas>` on the page, frames paced by `requestAnimationFrame` | Chromium, Firefox and WebKit; needs JSPI |

`tests/test_gfx_window.sh` opens real windows: on Linux in an Xvfb it
starts itself, on Windows and macOS only under CI.

## Known Footguns

- Interpreter has a 500-frame call-depth cap (200 in `xs.wasm`'s
  `--interp`; `XS_MAX_DEPTH` overrides).
  Hitting it throws `StackOverflow`; switch to the VM if you're
  recursing deep. Tail calls (`return f(...)` outside a `try`, in a
  function without `defer`) don't count against it on the interpreter,
  VM or JIT. The transpilers make them ordinary calls.
- On the interpreter, a closure that outlives the call that made it and
  is then dropped keeps that call's scope until the program ends: the
  two hold each other, and only scopes nothing outside them holds are
  freed as the program runs. The VM doesn't have this.
- `{` inside `"..."` is interpolation. For literal braces use a
  backtick raw string: `` `{"a": 1}` ``. `{{` collapses to one `{`
  but the contents are still parsed as an expression.
- Regex (Thompson NFA, `src/core/regex.c`) covers POSIX extended plus
  the common shortcuts (`\d`, `\D`, `\s`, `\S`, `\w`, `\W`, `\b`),
  non-greedy quantifiers, non-capturing groups, and `(?=...)` /
  `(?!...)` lookaheads. No backrefs.
- `s[i]` and `.bytes()` index a string by byte; `.len()`, `.chars()`,
  `for c in s` and everything else go by character.
- Code nested more than 30000 levels deep (1000 in `xs.wasm`) is a
  parse error. Below that the parser, compiler and interpreter run on a
  large stack, so deep nesting doesn't overflow.
- On the JS target, the functions of a program that may wait (for a task,
  a channel, time, or an effect's answer) are JS generators; the rest are
  plain functions. A program where nothing waits has none.
- `math` functions on `--emit wasm` that the target lacks come from XS's
  own correctly rounded versions, and `--emit js` uses JavaScript's, so a
  last digit can differ from the native backends, which use the C
  library's.
- Effects on the C target run the body of a `handle` on a stack of its
  own (ucontext on glibc, fibers on Windows, a thread that takes turns
  elsewhere). A stack can't be copied, so an arm that could resume twice
  is refused.
- C from `--emit c` frees nothing until it ends: fine for scripts and
  tools, not for a program that makes garbage for days.
- `XS_GC_CONCURRENT=1` moves GC sweep onto a worker thread; off by
  default.
- JIT covers actor protos via the deopt trampoline (1.2.0+). x86-64
  and aarch64 only.
- JIT and VM disagree on a few `--jit` corner cases listed in the
  test suite as documented carryovers; pass `--vm` if you hit a
  silent miscompile.

## Known Limitations

- `gfx` has no sound, no fonts beyond the built-in 5x7 one, and draws on
  the CPU. Programs that import it can't go through `--emit`.
- On the interpreter, an arm that does something with what `resume` gives
  back, and resumes only once, stops at the `resume`.
- VM effects: multi-shot resume captures the live stack at perform
  time. Mutable heap state (arrays, maps, closures) is shared by
  reference between resumes, not deep-cloned. Matches the "values
  capture, references share" rule in `LANGUAGE.md`.
- `http.serve` speaks plain HTTP. TLS for a server is there only from
  C, for programs embedding xs: `http_server_use_tls(server, cert_pem,
  key_pem)` before `http_server_start`, which SSE and WebSocket go
  through too.
- `http.serve(port, ...)` takes either a single handler or a
  router map with `routes`, `middleware`, `not_found`. Patterns
  support `:name` captures and trailing `*`.
- Registry CLI (`xs install`, `publish`, `search`, `whoami`,
  `login`, `logout`) talks to `https://reg.xslang.org`. Windows
  goes through a raw-socket + BearSSL client to avoid MinGW pulling
  in the full async stack.
- The HTTPS client speaks TLS 1.0 to 1.2; BearSSL has no 1.3. It
  checks a certificate's chain, dates and host name, but doesn't ask
  whether it was revoked (no CRL or OCSP).
