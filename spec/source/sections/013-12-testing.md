---
id: spec.12_testing
order: 013
---

<!-- xr-spec:cn -->
---

## 12. 测试系统 (Testing)

> 实现参考：`src/frontend/parser/xattribute_registry.def`（公开注解）、`src/xir/xxir_source.c`（检查测试声明）、`src/app/cli/xcmd_test.c`（运行器）。

### 12.1 测试声明：`@test` 注解

xray 用 **`@test` 注解**标注测试函数，**不**通过 `test("...")` 函数调用形式。

<!-- xr-source:grammar 013-12-testing-grammar-01 -->
```ebnf
TestDecl ::= '@test' ('(' ('skip' | 'timeout' ':' IntegerLiteral | 'panics' ':' StringLiteral) ')')? FnDecl
```
<!-- /xr-source -->

<!-- xr-source:example testing-basic -->
```xray @id=testing-basic @check
fn compute() -> i64 { return 42 }

@test
fn test_addition() {
    expectEqual(1 + 1, 2)
}

@test
fn test_with_assertions() {
    var result = compute()
    expectEqual(result, 42)
    expect(result > 0)
}
```
<!-- /xr-source -->

**语义**：
- `@test` 标注的函数会被 `xray test` 自动发现并运行；普通函数不会。
- 测试函数命名约定：`test_xxx`（snake_case），描述性命名。
- 测试函数无参数、无返回值。测试与 hook 隐含 `throws(TestFailure)`。调用 `expect` 族默认传播该错误，其余 `throws(E)` 调用仍按 §8.1 检查。
- 测试与 hook 必须是有函数体的非泛型顶层函数。不能将成员、嵌套函数或闭包用作测试或 hook。函数可以只抛出错误。角色不改变导出权限，不要求函数从不挂起；需要时在 `@test` 旁边写 `@strict(suspend)`。
- 测试目录只选择本次入口模块的声明；导入模块中的测试不自动运行。每个测试文件作为自己的入口时可以拥有模块状态，不能因此放宽被导入模块的状态规则。
- 同一文件可包含**任意数量**的 `@test` 函数；单文件内按声明顺序运行。每个文件在自己的子进程中运行，多个文件可用 `-j N` 并行。

### 12.2 测试入口

`xray test` 不强制测试目录或文件名；目录输入会递归收集所有 `.xr` 文件，并按路径排序。仓库自己的测试在 `tests/` 下如何分目录和命名，只是项目约定。

运行：

```bash
xray test tests/                           # 必须显式给出至少一个文件或目录
xray test tests/regression/01_literals/    # 整个分组
xray test tests/regression/01_literals/0100_int_basic.xr   # 单文件
xray test -j 4 tests/                      # 文件级并行
```

### 12.3 断言 API

测试断言在 prelude 中可见，每个函数都声明 `throws(TestFailure)`。`TestFailure` 是携带消息和源码位置的错误 enum。运行器收到该错误后将当前项记为失败，继续下一项。错误传播时按 §8.3 执行 `defer`。

| 函数 | 通过条件 |
|---|---|
| `expect(cond, msg?)` | `cond` 是值为 true 的 bool |
| `expectEqual(a, b, msg?)` | 两个同一静态类型的值按 `Equal` 约束和 `==` 的关系相等（§9.2） |
| `expectThrows(action, msg?)` | 调用无参数的 `action` 时抛出声明的业务错误 |

`msg` 为可省略的非空类型 `string`，默认值为 `""`。实参按源序各求值一次，成功时也求值消息。`expectEqual` 在定义处检查 `Equal`，比较失败时报告两值。数组逐元素比较，共享存储不改变 NaN 的相等结果。`expectThrows` 只观察调用本身，实参求值中的错误照常传播。正常返回时先销毁返回值一次，再报告期望落空。取消、panic 和资源失败均不能使测试断言通过。`assert` 在测试内仍是致命的不变式检查（§13.5）。

### 12.4 异步测试

`@test` 函数体内可使用 `go`、`await` 及 `Task.all` / `Task.first` 等聚合等待（§10.3）：

<!-- xr-source:example testing-async -->
```xray @id=testing-async @check
struct Response { status: i64 }
fn fetch_data(url: string) -> Response { return Response{status: 200} }

@test
fn test_async_fetch() {
    var task = go fetch_data("http://...")
    var result = await task
    expectEqual(result.status, 200)
}
```
<!-- /xr-source -->

### 12.5 注解（Attributes）总览

本节列出全部公开注解，写其他名字是编译错误。测试 runner 识别以下测试注解：

| 注解 | 说明 |
|---|---|
| `@test` / `@test(skip)` / `@test(timeout: N)` / `@test(panics: "E0430")` | 测试、跳过、超时毫秒数或预期致命诊断 |
| `@before_all` / `@after_all` | 单文件 suite 前后各执行一次 |
| `@before_each` / `@after_each` | 每个未跳过测试前后执行 |

`N` 是 `0..2147483647` 的整数字面量；0 不覆盖文件级 deadline。空括号、未知参数、重复或冲突角色均非法。`@test(skip)` 只禁止测试入口自动执行，函数体仍进行完整类型检查，语言中合法的普通调用不受影响。测试角色不构成普通函数的额外调用权限。测试和 hook 可以写成 `main fn` 或 `pinned fn`，运行器在相应的线程上运行它们（§5.2.11）。

`@entry(main)` 不是声明上的注解。它单独占一行，写在入口文件的首个导入或声明之前，让顶层语句在主线程上运行（§5.2.11）。

`@test(panics: "E0430")` 在子进程中运行该项。只有子进程退出码为 1 且 stderr 包含指定诊断码时才通过。正常返回、其它退出码或诊断码不符均记为失败。无法启动子进程的平台在静态检查阶段拒绝此注解。

运行器在进入每项时登记测试名。普通测试或 hook 中的 panic 只终止该文件的测试进程，致命诊断前一行显示当前测试名，退出规则见 §8.2。运行器将当前项记为失败，列出该文件尚未开始的测试数，继续运行其余文件并输出汇总。进程以其它方式提前结束时，当前项记为错误。只有 `--fail-fast` 会停止安排后续文件。

同一进程、同一文件中的 hook/test 复用同一 Instance：第一次选中的调用执行正常模块初始化一次，后续调用保留该 Instance 的状态。初始化失败保持失败状态，不能通过启动下一项重试或绕过。Source 拥有的测试目录记录特化后的真实函数身份；目录本身不授予运行权限，受限测试入口仍校验 sealed Program 的角色与入口模块身份。

其它公开注解是 `@strict(suspend)`（§5.2.11）、`@derive`（比较目标 `Eq`、`Ord` 见 §5.9。`JSON` 属于其他能力。`Inspect`、`Clone`，以及要求同时派生 `Eq` 的 `Hash` 尚未实现）、`@deprecated("...")`，以及稳定但仅面向低层代码的 AOT code-shape directive：`@inline` / `@noinline`。公开表面是 8 个普通/test/metadata 注解加 2 个 code-shape directive；数量不是兼容目标，类别与语义正交性才是约束。

**`@deprecated`、`@inline` 和 `@noinline` 的状态：未实现。** 编译器认识这三个名字，但拒绝带有它们的声明，所以目前不能使用。

以下是 `@inline` / `@noinline` 的规则。它们只能标注函数或方法、不能带参数，也不能同时标注同一声明；它们不改变语言语义、effect 或 ABI，VM 会忽略它们，AOT 则分别优先请求展开或保留原生调用边界。它们只应用于有真实基准与生成代码形态门禁的低层热路径，不会解锁普通优化，也不保证所有调用边均可兑现。

effect、native identity、C export、link symbol 和 freestanding entry 都由推导结果或 typed manifest plan 表示，不是源码注解。外部 C 函数声明使用 `unsafe extern "C" { ... }` 块（§5.2.9）。

<!-- xr-source:example testing-attributes -->
```xray @id=testing-attributes @check
fn resetState() { }

@test                                 // 标记测试
fn test_basic() { return }

@test(skip)                           // 跳过此测试
fn test_wip() { return }

@before_each
fn reset_fixture() { resetState() }
```
<!-- /xr-source -->

<!-- xr-source:example other-public-attributes -->
```xray @pending
@deprecated("use newAPI() instead")
fn oldAPI() { return }

@inline
fn smallHotHelper(value: u64) -> u64 { return value ^ (value >> 33) }

@noinline
fn measuredDispatchBoundary(value: u64) -> u64 { return smallHotHelper(value) }
```
<!-- /xr-source -->

> `@async`、`@override`、`@beforeEach` 等不在当前表中，会触发 `unknown attribute name`。异步能力直接在测试体内使用 `go` / `await`。

### 12.6 `xray run` / `xray test`

| 命令 | 用途 |
|--|--|
| `xray run main.xr` | 在 VM 中执行程序 |
| `xray test tests/` | 运行文件或目录中的测试 |
| `xray check` | 检查当前目录下的所有文件，不运行 |
| `xray build main.xr -o main` | 编译成原生可执行文件 |
| `xray fmt` | 格式化当前目录下的所有文件 |
| `xray lsp` | 供编辑器启动的语言服务器 |

`xray --help` 列出全部命令，`xray help build` 列出一个命令的选项。交互式命令行（REPL）在计划中，目前不可用。

`xray lsp` 按 LSP 3.17 经标准输入输出与编辑器通信，不监听网络端口，也不写日志文件；环境变量 `XRAY_LSP_LOG` 给出一个路径时，才把日志写到那里。目前提供诊断、悬停、跳转到定义、查找引用、文档内高亮、重命名、大纲、工作区符号、签名、调用与类型层次、语义着色、折叠、选区扩展、文档链接、引用计数、格式化、补全、内联提示和代码操作。程序里有错误时，没有受影响的部分仍然可以查询和补全；改法唯一的错误带有一键修复。
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 12. Testing

> Implementation reference: `src/frontend/parser/xattribute_registry.def` (public attributes), `src/xir/xxir_source.c` (checks of test declarations), `src/app/cli/xcmd_test.c` (the runner).

### 12.1 Declaring Tests: the `@test` Attribute

Xray marks test functions with the **`@test` attribute**, **not** with a `test("...")` function call.

<!-- xr-source:grammar 013-12-testing-grammar-01 -->
```ebnf
TestDecl ::= '@test' ('(' ('skip' | 'timeout' ':' IntegerLiteral | 'panics' ':' StringLiteral) ')')? FnDecl
```
<!-- /xr-source -->

<!-- xr-source:example testing-basic -->
```xray @id=testing-basic @check
fn compute() -> i64 { return 42 }

@test
fn test_addition() {
    expectEqual(1 + 1, 2)
}

@test
fn test_with_assertions() {
    var result = compute()
    expectEqual(result, 42)
    expect(result > 0)
}
```
<!-- /xr-source -->

**Semantics**:
- Functions annotated with `@test` are auto-discovered and run by `xray test`; ordinary functions are not.
- Test naming convention: `test_xxx` (snake_case), descriptive.
- Tests take no arguments and return no value. Tests and hooks implicitly declare `throws(TestFailure)`. Calls to the `expect` family propagate this error by default. Other `throws(E)` calls follow §8.1.
- Tests and hooks must be non-generic top-level functions with bodies. Members, nested functions and closures are ineligible. A function that only throws is valid. The role preserves export permissions and does not require that the function never suspends; write `@strict(suspend)` next to `@test` when it must not.
- Discovery selects declarations in the current entry module only. Imported tests do not run automatically. Each test file may own module state when used as an entry; this does not relax the state restrictions on imported modules.
- A file may contain **any number** of `@test` functions; they run in declaration order within that file. Each file runs in its own child process. Multiple files may run in parallel with `-j N`.

### 12.2 Test Entry Points

`xray test` enforces no directory or filename convention. A directory argument is scanned recursively for every `.xr` file, sorted by path. The folders and file names of this repository's own tests below `tests/` are only a project convention.

Run:

```bash
xray test tests/                           # at least one file or directory is required
xray test tests/regression/01_literals/    # run a whole group
xray test tests/regression/01_literals/0100_int_basic.xr   # single file
xray test -j 4 tests/                      # file-level parallelism
```

### 12.3 Assertion API

Each test assertion is available in the prelude and declares `throws(TestFailure)`. The `TestFailure` error enum carries a message and source location. The runner records a failed item and proceeds to the next one. Propagating the error runs `defer` as specified in §8.3.

| Function | Condition for success |
|---|---|
| `expect(cond, msg?)` | The boolean `cond` is true |
| `expectEqual(a, b, msg?)` | The two values have the same static type and compare equal using the `Equal` constraint and the relation of `==` (§9.2) |
| `expectThrows(action, msg?)` | Invoking the zero-argument `action` throws a declared business error |

The optional argument `msg` has non-nullable type `string` and defaults to `""`. Evaluate arguments once in source order, including the message on success. `expectEqual` checks `Equal` at the definition site and reports both values on mismatch. Arrays compare element by element. Shared storage does not change NaN equality. `expectThrows` observes only the invocation. Errors evaluating arguments propagate normally. A normal return destroys the result exactly once before reporting the missing error. Cancellation, panic and resource failure cannot satisfy an expectation. An `assert` failure remains fatal even in tests (§13.5).

### 12.4 Async Tests

A `@test` function body may use `go`, `await`, and aggregate waits such as `Task.all` / `Task.first` (§10.3):

<!-- xr-source:example testing-async -->
```xray @id=testing-async @check
struct Response { status: i64 }
fn fetch_data(url: string) -> Response { return Response{status: 200} }

@test
fn test_async_fetch() {
    var task = go fetch_data("http://...")
    var result = await task
    expectEqual(result.status, 200)
}
```
<!-- /xr-source -->

### 12.5 Attribute Overview

This section names all public attributes; any other name is a compile error. The test runner recognizes:

| Attribute | Description |
|---|---|
| `@test` / `@test(skip)` / `@test(timeout: N)` / `@test(panics: "E0430")` | Test, skip, timeout in milliseconds or expected fatal diagnostic |
| `@before_all` / `@after_all` | run once before/after the file's suite |
| `@before_each` / `@after_each` | run before/after every non-skipped test |

`N` is an integer literal in `0..2147483647`; zero leaves the file deadline unchanged. Empty parentheses, unknown parameters, and repeated or conflicting roles are invalid. `@test(skip)` prevents automatic test-entry execution, but its body is still fully type checked and otherwise valid ordinary calls remain legal. Test roles grant no additional ordinary function-call permission. A test or hook may be a `main fn` or a `pinned fn`, and the runner runs it on such a thread (§5.2.11).

`@entry(main)` is not an attribute of a declaration. It stands on a line of its own before the first import or declaration of the entry file and makes the top-level statements run on the main thread (§5.2.11).

`@test(panics: "E0430")` runs the item in a child process. The item passes only if the child exits with code 1 and stderr contains the specified diagnostic code. A normal return, a different exit code or a mismatched diagnostic fails the item. Static checking rejects the attribute on platforms without child processes.

The runner records the test name on entry to each item. A panic in an ordinary test or hook ends only that file's test process. The line before its diagnostic names the current test. See §8.2 for exit rules. The runner records the current item as failed, counts the tests of that file that never started, runs the remaining files and prints the summary. The current item is an error when the process ends early in any other way. Only `--fail-fast` stops scheduling further files.

Hooks and tests within a file share one Instance in each process. The first selected call runs normal module initialization once; later calls retain that Instance's state. Failed initialization remains sticky and cannot be retried or bypassed by starting the next item. The Source-owned directory records actual specialized function identities. The directory grants no authority: restricted starts still validate the sealed Program's role and root-module identity.

The other public attributes are `@strict(suspend)` (§5.2.11), `@derive` (see §5.9 for `Eq` and `Ord`. `JSON` concerns another capability. `Inspect`, `Clone`, and `Hash`, which requires deriving `Eq`, are not implemented yet), `@deprecated("...")`, plus the stable, low-level AOT code-shape directives `@inline` / `@noinline`. The public surface is eight ordinary/test/metadata attributes plus two code-shape directives; the count is not a compatibility goal, while category and semantic orthogonality are constraints.

**Status of `@deprecated`, `@inline`, and `@noinline`: Unimplemented.** The compiler knows these three names but refuses declarations that carry them, so they cannot be used yet.

The following are the rules of `@inline` / `@noinline`. They apply only to functions or methods, take no arguments, and cannot annotate the same declaration together. They do not change language semantics, effects, or ABI: the VM ignores them, while AOT respectively prefers expansion or preservation of a native call boundary. They are only for low-level hot paths backed by real benchmarks and generated-code shape gates; they neither unlock ordinary optimization nor guarantee that every call edge is eligible.

Effects, native identity, C exports, link symbols, and freestanding entries are inferred facts or typed manifest plans, not source attributes. External C functions use an `unsafe extern "C" { ... }` declaration block (§5.2.9).

<!-- xr-source:example testing-attributes -->
```xray @id=testing-attributes @check
fn resetState() { }

@test                                 // mark as a test
fn test_basic() { return }

@test(skip)                           // skip this test
fn test_wip() { return }

@before_each
fn reset_fixture() { resetState() }
```
<!-- /xr-source -->

<!-- xr-source:example other-public-attributes -->
```xray @pending
@deprecated("use newAPI() instead")
fn oldAPI() { return }

@inline
fn smallHotHelper(value: u64) -> u64 { return value ^ (value >> 33) }

@noinline
fn measuredDispatchBoundary(value: u64) -> u64 { return smallHotHelper(value) }
```
<!-- /xr-source -->

> `@async`, `@override`, and camel-case spellings such as `@beforeEach` are not in the current table and trigger `unknown attribute name`. Use `go` / `await` directly in an async test body.

### 12.6 `xray run` / `xray test`

| Command | Purpose |
|--|--|
| `xray run main.xr` | run a program in the VM |
| `xray test tests/` | run the tests in files or folders |
| `xray check` | check all files below the current folder without running them |
| `xray build main.xr -o main` | compile to a native executable |
| `xray fmt` | format all files below the current folder |
| `xray lsp` | the language server that an editor starts |

`xray --help` lists all commands, and `xray help build` the options of one command. An interactive prompt (REPL) is planned and not available yet.

`xray lsp` speaks LSP 3.17 with an editor over the standard streams. It opens no network port and writes no log file, unless the environment variable `XRAY_LSP_LOG` names a path for one. It provides diagnostics, hover, go to definition, references, highlights, rename, outline, workspace symbols, signatures, call and type hierarchies, semantic tokens, folding, selection ranges, document links, reference counts, formatting, completion, inlay hints and code actions. While a program has a mistake, the parts that it does not touch still answer requests and completion. A mistake with one certain correction comes with a fix for the editor to apply.
<!-- /xr-spec:en -->
