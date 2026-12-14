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

That includes graphical programs. The `gfx` module opens a window, draws into it and reads the keyboard and mouse, pygame style; the same game gets a native window on Windows, Linux and macOS and a canvas when it's opened as a page or run in the playground:

```xs
import gfx

let win = gfx.window(160, 120, "hello", 4)
while win.open() {
    win.clear(gfx.rgb(20, 20, 40))
    let (mx, my) = win.mouse()
    win.circle(mx, my, 6, gfx.ORANGE)
    win.present()
}
```

## Benchmarks

Linux x86-64 (i7-13700F), release build, best of five runs. Times in milliseconds.

| program      | `--interp` | `--vm` | `--jit` | python 3.12 | node 18 |
| ------------ | ---------: | -----: | ------: | ----------: | ------: |
| startup      |          2 |      1 |       1 |          10 |      54 |
| `fib(30)`    |        549 |    101 |      25 |          65 |      63 |
| mandelbrot   |       1227 |    452 |     195 |         187 |      67 |
| nbody        |         23 |      9 |       8 |          14 |      56 |
| sort         |          7 |      3 |       2 |          11 |      58 |
| json parse   |          3 |      2 |       2 |          14 |      54 |

Run them yourself with `make bench`; the programs are in [benchmarks/](benchmarks). Wall times move around from run to run, so they're for getting a feel. What keeps xs from getting slower is `make perf-gate`, which counts instructions instead and runs in CI on every change.

## Build from source

```bash
make            # ./xs
build           # xs.exe, on Windows with Visual Studio or its Build Tools
make release    # -O3, LTO, stripped
make test       # full test suite
make wasm       # xs.wasm via wasi-sdk (set WASI_SDK)
make install    # release build into /usr/local/bin
```

Needs a C compiler and GNU make, nothing else; TLS comes from the bundled BearSSL. On Windows `build.bat` finds Microsoft's compiler by itself and needs no make; with MinGW, use `make` there too. There are also `make ios`, `make android` and `make esp32` targets.

## Docs

- [LEARN.md](LEARN.md): the whole language on one page, basics first ([online](https://xslang.org/learn))
- [LANGUAGE.md](LANGUAGE.md): the language reference
- [COMMANDS.md](COMMANDS.md): every command and flag
- [STATUS.md](STATUS.md): what works on which backend and platform
- [PLUGINS.md](PLUGINS.md): extending the compiler from XS
- [CONTRIBUTING.md](CONTRIBUTING.md): working on XS itself
- [xslang.org](https://xslang.org): guides and a browser playground

## License

Apache 2.0.
