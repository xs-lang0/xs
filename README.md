# XS

A programming language. Anywhere, anytime, by anyone.

One binary holds the whole toolchain: compiler, bytecode VM, JIT, REPL, language server, debugger, formatter, linter, test runner, profiler and package manager. Programs run unchanged on Linux, macOS and Windows, compile to C, JavaScript or WebAssembly, and can ship as a single file that runs everywhere, including the browser. No dependencies, nothing else to install.

```xs
fn fib(n) {
    if n <= 1 { return n }
    return fib(n - 1) + fib(n - 2)
}

println("fib(30) = {fib(30)}")
```

## Install

```bash
curl -fsSL https://xslang.org/install | sh        # linux / macos
irm https://xslang.org/install.ps1 | iex          # windows (powershell)
```

The installer checks the release against its published SHA-256 sums before installing. Standalone binaries for Windows, Linux and macOS (x86-64 and arm64) are on [xslang.org/downloads](https://xslang.org/downloads). `xs upgrade` updates in place.

## Usage

```bash
xs app.xs               # run (bytecode VM)
xs                      # REPL
xs -e 'println(42)'     # one-liner
xs check app.xs         # type-check without running
xs test                 # run the tests in this project
xs fmt . / xs lint .    # format / lint
xs new myapp            # start a project
xs install <pkg>        # add a package from reg.xslang.org
xs program.exe          # start any program (Windows ones via wine elsewhere)
```

Every command and flag is in [COMMANDS.md](COMMANDS.md).

## Backends

| flag         | what it does                                                                 |
| ------------ | ---------------------------------------------------------------------------- |
| (default)    | bytecode VM                                                                  |
| `--jit`      | native JIT for x86-64 and arm64; anything it can't compile runs on the VM    |
| `--interp`   | tree-walking interpreter, for the REPL and plugin debugging                  |
| `--emit c`   | standalone C source                                                          |
| `--emit js`  | JavaScript for Node or the browser                                           |
| `--emit wasm`| WebAssembly module                                                           |

The interpreter, VM and JIT run the same test suite on every commit and their output is compared; a backend that disagrees fails the build even if its own tests pass.

## One file, every platform

```bash
xs build --everywhere app.xs --include assets -o app.exe
```

`app.exe` is one file that runs as a Windows program, as `./app.exe` on Linux and macOS, and as a web page when renamed to `.html` and opened in a browser. The program, the files it reads and an XS runtime for each platform are all inside it. See [COMMANDS.md](COMMANDS.md#xs-build---everywhere-filexs--o-appexe---include-path).

## Benchmarks

Linux x86-64 (i7-13700F), release build, best of five runs. Times in milliseconds.

| program      | `--interp` | `--vm` | `--jit` | python 3.12 | node 18 |
| ------------ | ---------: | -----: | ------: | ----------: | ------: |
| startup      |          2 |      1 |       1 |          12 |      76 |
| `fib(30)`    |        740 |    137 |      32 |          82 |      83 |
| mandelbrot   |       1694 |    721 |     261 |         237 |      90 |
| nbody        |         29 |     12 |       9 |          18 |      77 |
| sort         |          9 |      4 |       3 |          15 |      82 |
| json parse   |          4 |      3 |       3 |          21 |      78 |

Run them yourself with `make bench`; the programs are in [benchmarks/](benchmarks). Wall times move around from run to run, so they're for getting a feel. What keeps xs from getting slower is `make perf-gate`, which counts instructions instead and runs in CI on every change.

## Build from source

```bash
make            # ./xs (xs.exe on Windows)
make release    # -O3, LTO, stripped
make test       # full test suite
make wasm       # xs.wasm via wasi-sdk (set WASI_SDK)
make install    # release build into /usr/local/bin
```

Needs a C compiler and GNU make, nothing else; TLS comes from the bundled BearSSL. There are also `make ios`, `make android` and `make esp32` targets.

## Docs

- [LANGUAGE.md](LANGUAGE.md): the language reference
- [COMMANDS.md](COMMANDS.md): every command and flag
- [STATUS.md](STATUS.md): what works on which backend and platform
- [PLUGINS.md](PLUGINS.md): extending the compiler from XS
- [CONTRIBUTING.md](CONTRIBUTING.md): working on XS itself
- [xslang.org](https://xslang.org): guides and a browser playground

## License

Apache 2.0.
