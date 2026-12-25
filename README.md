[**English**](README.md) | [中文](README_CN.md)

# Xray

> A lightweight, statically typed language with explicit concurrency and both bytecode VM and native AOT execution.

```xray
fn count(xs: Array<i64>) -> i64 {
    var total = 0
    for (x in xs) {
        total += x
    }
    return total
}

var first = [1, 2, 3]
var second = [4, 5, 6]
var left = go count(copy first)
var right = go count(copy second)
var leftTotal = await left
var rightTotal = await right
print(leftTotal + rightTotal)  // 21
```

Xray is designed for scripts, services, and command-line programs that benefit from static types, built-in concurrency, and a direct path from source code to standalone executables. The implementation is written in C and includes the compiler, VM, runtime, standard library, native AOT backend, and development tools.

## Highlights

- **Static typing** — type inference, nullable types (`T?`), unions, generics, tuples, nominal structs, and control-flow narrowing, without a universal `any` type.
- **Explicit concurrency** — `go`, `await`, `Channel<T>`, `select`, `scope`, and ownership-aware transfer rules are part of the language.
- **Language-level data modeling** — `class`, `struct`, `interface`, algebraic `enum`, pattern matching, collection literals, and modules.
- **Structured error handling** — typed enum errors use the value-return `throw` / `try` / `catch` channel; runtime faults are fatal panics that report their code and end the process; `defer` provides deterministic cleanup.
- **Two execution paths** — scripts run on the bytecode VM, while `xray build --native` lowers Xi IR to C and invokes a host, Clang, or Zig C toolchain.
- **Integrated tooling** — formatter, test runner, REPL, bytecode compiler, LSP server, DAP adapter, MCP server, and AOT toolchain diagnostics ship in the repository.
- **C embedding API** — [`include/xray_vm.h`](include/xray_vm.h) exposes the VM API for host applications.

## Install and Try Xray

### 1. Install the Xray CLI

On macOS or Linux:

```bash
curl -fsSL https://xray-lang.org/install.sh | sh
xray --version
```

The installer selects the release archive for the current operating system and architecture and installs `xray` into `~/.xray/bin`. Windows users can download `xray-windows-x64.zip` from [GitHub Releases](https://github.com/xray-lang/xray/releases/latest). See the [installation guide](https://xray-lang.org/docs/getting-started/install) for PATH setup, upgrades, and detailed Windows steps.

### 2. Install the VS Code Extension

Install **Xray Language** for syntax highlighting, completion, diagnostics, formatting, navigation, rename, run, and debugging support:

```bash
code --install-extension xray-lang.xray-lang
```

You can also search for `Xray Language` in the Extensions view or install it from the [Visual Studio Marketplace](https://marketplace.visualstudio.com/items?itemName=xray-lang.xray-lang) / [Open VSX Registry](https://open-vsx.org/extension/xray-lang/xray-lang). Each platform package bundles the `xray` binary used by its LSP and DAP; the separately installed CLI is still used for terminal commands, builds, tests, and MCP.

### 3. Connect an AI Coding Client through Xray MCP

The Xray CLI includes a stdio MCP server. For VS Code, create `.vscode/mcp.json` in your project:

```json
{
  "servers": {
    "xray": {
      "type": "stdio",
      "command": "xray",
      "args": ["mcp-server"]
    }
  }
}
```

Run **MCP: List Servers** from the Command Palette and start `xray`. The AI client can then query real Xray syntax and standard-library APIs and check generated code with the analyzer and formatter. Code execution is disabled by default; add `--enable-runner` only when you explicitly want to run restricted snippets. See the [MCP and AI-assisted development guide](https://xray-lang.org/docs/getting-started/mcp) for other client formats, the capability list, and troubleshooting.

### Build from Source

Building needs a C11 compiler, CMake 3.21 or newer, and Python 3.11 or newer.
Python is a build dependency, not only a test one: the Xi opcode tables, the
embedded standard library and the VM fastpaths are generated during the build.
CMake reports the interpreter it selected and stops with a clear message if
none on the system meets the minimum.

```bash
git clone https://github.com/xray-lang/xray.git
cd xray
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8
./build/xray --version
```

## Command line

Use `xray` after installing a release, or `./build/xray` from a source build:

```bash
xray app.xr                             # run source on the bytecode VM
xray -e 'print("hello")'               # evaluate source text
xray check app.xr                       # parse and type-check
xray fmt app.xr                         # format in place
xray fmt --check app.xr                 # check formatting without writing
xray test                               # discover and run @test functions
xray repl                               # start the interactive REPL
xray compile app.xr -f c -o app-bytecode.c # emit an offline C bytecode container
xray build app.xr -o app                # standalone VM-backed executable
xray build --native app.xr -o app-native # native AOT executable
xray toolchain doctor                   # validate AOT toolchains
```

`xray run` and the shorthand `xray file.xr` execute bytecode in the VM. The default `xray build` packages bytecode with the runtime as a standalone executable. Native compilation is selected explicitly with `xray build --native`; the native pipeline is Xi IR → optimized C → the selected C toolchain. Xray does not use a JIT.

Native library projects declare their C ABI with `[[export.c]]` entries in
`xray.toml`. `--c-export-prefix PREFIX` prefixes every public manifest export
while leaving hidden support symbols unchanged, and
`--c-export-exclude A,B,...` removes selected manifest exports from the AOT
root set. Both options validate identifiers and symbol names fail-closed and
participate in the native-plan fingerprint, so package systems can implement
namespaced or feature-sliced libraries without source rewriting. `--c-only`
emits one compilable amalgamated translation unit even for multi-module
programs.

## Language at a glance

```xray
struct User {
    name: string
    score: i64
}

fn greet(name: string?) -> string {
    if (name == null) {
        return "hello, guest"
    }
    return "hello, ${name!}"
}

fn main() {
    var scores = { "alice": 95, "bob": 88 }
    var user = User{ name: "alice", score: scores["alice"] }
    for (i in 1..=3) {
        print(i)
    }
    print(greet(user.name))
}
main()
```

The range operator `a..b` excludes `b`; `a..=b` includes it. Arrays use `[value]`, Maps use `{ key: value }`, and Sets are constructed with `Set([value])`. Fixed named fields use a nominal `struct` declaration and a named literal such as `User{ name: "alice", score: 95 }`.

Quoted literals use one quote for single-line inline text, two quotes for an empty payload, and three or more quotes for blocks whose opener is followed immediately by a newline and whose exact-count closer occupies its own line. Use no prefix / `r` for strings, `b/br` for fixed bytes, and `c/cr` for fixed C bytes with an appended NUL; `r/br/cr` preserve backslashes.

### Concurrency and data transfer

Coroutine arguments and channel payloads must satisfy their ownership and Sendable contracts. Copyable, Sendable values cross as owned logical copies; arrays preserve value semantics through COW, while admitted identity references remain shared. `copy value` makes a logical copy explicit and leaves the source usable; `move value` follows the separately admitted consumption rules. Neither copying nor `const` grants Sendable.

```xray
fn sendAnswer(tx: Sender<i64>) {
    _ = tx.send(42)
}
const (tx, rx) = Channel<i64>(2)
go sendAnswer(tx)
select {
    value from rx => {
        print("received ${value}")
    }
    after 1000    => {
        print("timeout")
    }
}
tx.close()
```

In a `select`, `value from rx` receives, `value to tx` sends, `after milliseconds` adds a timeout, and `_ =>` adds an immediate default branch. A `scope` waits for the coroutines started inside it before the scope exits.

### Memory management

Xray does not use a garbage collector of any kind — not a concurrent tracing one, and not a cycle collector either. Ordinary execution-local reference values use compiler-inserted, per-coroutine reference counting; published const roots and audited synchronization/runtime handles use their verified shared storage plan. Reference counting is the whole mechanism, which is what makes the reclamation point exact: an object is destroyed at the instruction that drops its last reference, with no deferred pass to wait for. The cost of that exactness is that a reference cycle is not reclaimed. Cycles are handled where they are created rather than swept up afterwards: the compiler proves most object graphs acyclic, a `weak` field breaks the ones it cannot, and whatever remains is bounded by the coroutine heap it lives on and freed when that coroutine ends. A development build carries a detector that reports any cycle left over, naming the field to annotate. Resource cleanup is expressed explicitly with `defer`.

## Standard library

Importable standard-library modules include:

`base64`, `cluster`, `compress`, `crypto`, `csv`, `datetime`, `encoding`, `http`, `io`, `log`, `math`, `mem`, `net`, `os`, `parallel`, `path`, `regex`, `runtime`, `sync`, `sys`, `text`, `time`, `toml`, `url`, `ws`, `xml`, and `yaml`.

The prelude makes these types available without an explicit import:

`Array`, `Atomic`, `BigInt`, `Channel`, `Map`, `NetConn`, `NetListener`, `OsBarrier`, `OsCondvar`, `OsMutex`, `OsOnce`, `OsRwLock`, `Path`, `Range`, `Regex`, `Set`, `Thread`, and the JSON boundary types `JSON.Value` / `JSON.Object`. `JSON` is a prelude namespace rather than a value type and needs no import.

Module-owned types are imported explicitly. For example, `DateTime` comes from `datetime`, synchronization primitives such as `Mutex` come from `sync`, and CPU-parallel `Plan` comes from `parallel`.

## Project status

Xray is a pre-1.0 language under active development. The repository contains the working parser, analyzer, bytecode compiler and VM, runtime, standard library, native AOT pipeline, regression suites, and editor/debugging services. Language and library APIs may change before 1.0.

## Documentation

- [Language guide](https://xray-lang.org/docs/getting-started/quickstart) — installation, tutorials, and standard-library guides
- [MCP and AI-assisted development](https://xray-lang.org/docs/getting-started/mcp) — connect AI clients to Xray syntax, APIs, analysis, and formatting
- [`LANGUAGE_SPEC.md`](LANGUAGE_SPEC.md) — English language reference
- [`LANGUAGE_SPEC_CN.md`](LANGUAGE_SPEC_CN.md) — Chinese language reference
- [`demos/`](demos/) — runnable examples organized by topic
- [`tests/`](tests/) — VM, AOT, differential, regression, and unit tests

## License

MIT — see [LICENSE](LICENSE).
