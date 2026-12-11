---
id: spec.12_testing
order: 013
---

<!-- xr-spec:cn -->
---

## 12. 测试系统 (Testing)

> 声明真值源：`src/frontend/parser/xparse_decl.c`、`src/xir/xxir_source.c`、`src/xir/xxir_declarations.h`、`src/program/xr_xir_source_product.c` 与 `src/xir/xxir_instance.c`。下述公共 runner 调度、超时及异步行为仍是完整测试系统的要求；仅声明目录与受限启动实现不代表公共 runner 已完成。

### 12.1 测试声明：`@test` 注解

xray 用 **`@test` 注解**标注测试函数，**不**通过 `test("...")` 函数调用形式。

<!-- xr-source:grammar 013-12-testing-grammar-01 -->
```ebnf
TestDecl ::= '@test' FnDecl
```
<!-- /xr-source -->

<!-- xr-source:example testing-basic -->
```xray @id=testing-basic
@test
fn test_addition() {
    assertEqual(1 + 1, 2)
}

@test
fn test_with_assertions() {
    var result = compute()
    assertEqual(result, 42)
    assert(result > 0)
}
```
<!-- /xr-source -->

**语义**：
- `@test` 标注的函数会被 `xray test` 自动发现并运行；普通函数不会。
- 测试函数命名约定：`test_xxx`（snake_case），描述性命名。
- 测试函数无参数无返回值；通过 assert 系列函数表达预期。
- 测试与 hook 必须是有函数体的非泛型顶层函数，不能是成员、嵌套函数或 closure；只抛出错误而不正常返回的函数合法。角色不改变原有 export 权限或 effect，不隐含 `no_suspend`。
- 测试目录只选择本次入口模块的声明；导入模块中的测试不自动运行。每个测试文件作为自己的入口时可以拥有模块状态，不能因此放宽被导入模块的状态规则。
- 同一文件可包含**任意数量**的 `@test` 函数；单文件内按声明顺序运行。多个文件可用 `-j N` 并行，每个文件使用独立 isolate。

### 12.2 测试入口

`xray test` 不强制测试目录或文件名；目录输入会递归收集所有 `.xr` 文件，并按路径排序。仓库自己的 regression suite 使用 `tests/regression/XXXX_topic.xr` 只是项目约定。

运行：

```bash
xray test tests/                           # 必须显式给出至少一个文件或目录
xray test tests/regression/01_literals/    # 整个分组
xray test tests/regression/01_literals/0100_int_basic.xr   # 单文件
xray test -j 4 tests/                      # 文件级并行
```

### 12.3 断言 API

xray 把断言函数作为**全局内置**（不需 `import test`）。完整签名见 [§13.5](#135-断言测试用)。

| 函数 | 语义 |
|--|--|
| `assert(cond, msg?)` | `cond` 为 false 时抛异常 |
| `assertEqual(a, b, msg?)` | 同一静态类型的两个值深相等，否则输出两值 |
| `assertThrows(action, msg?)` | 仅当 `action()` 返回 typed error 时通过 |
| `assertPanics(action, msg?)` | 仅当 `action()` 触发 panic 时通过 |

`assert` 只接受 `bool`；用 `assert(!cond)` 表达反向布尔条件。typed error 与 panic
是互斥失败通道，错误通道的断言不能互换。

### 12.4 异步测试

`@test` 函数体内可使用 `go`、`await` 及 `Task.all` / `Task.first` 等聚合等待（§10.3）：

<!-- xr-source:example testing-async -->
```xray @id=testing-async
@test
fn test_async_fetch() {
    var task = go fetch_data("http://...")
    var result = await task
    assertEqual(result.status, 200)
}
```
<!-- /xr-source -->

### 12.5 注解（Attributes）总览

xray 的公开注解来自唯一 attribute registry；可用 `xray language attributes` 查看。测试 runner 识别以下测试注解：

| 注解 | 说明 |
|---|---|
| `@test` / `@test(skip)` / `@test(timeout: N)` | 测试、跳过测试、单测试超时毫秒数 |
| `@before_all` / `@after_all` | 单文件 suite 前后各执行一次 |
| `@before_each` / `@after_each` | 每个未跳过测试前后执行 |

`N` 是 `0..2147483647` 的整数字面量；0 不覆盖文件级 deadline。空括号、未知参数、重复或冲突角色均非法。`@test(skip)` 只禁止测试入口自动执行，函数体仍进行完整类型检查，语言中合法的普通调用不受影响。测试角色不构成普通函数的额外调用权限。

每次调用测试函数与 hook 都是恢复边界（§8.2.1）：断言失败等 panic 只结束这一次调用，其中的 `defer` 照常执行，运行器把该项记为失败并继续下一项。

同一文件中的 hook/test 复用同一 Instance：第一次选中的调用执行正常模块初始化一次，后续调用保留该 Instance 的状态。初始化失败保持失败状态，不能通过启动下一项重试或绕过。Source 拥有的测试目录记录特化后的真实函数身份；目录本身不授予运行权限，受限测试入口仍校验 sealed Program 的角色与入口模块身份。

其它公开注解包括 `@deprecated("...")`、`@derive(Inspect, JSON, Eq, Hash, Clone)`（其中 `Hash` 要求同时 `Eq`），以及稳定但仅面向低层代码的 AOT code-shape directive：`@inline` / `@noinline`。公开表面是 7 个普通/test/metadata 注解加 2 个 code-shape directive；数量不是兼容目标，类别与语义正交性才是约束。后两者只能标注函数或方法、不能带参数，也不能同时标注同一声明；它们不改变语言语义、effect 或 ABI，VM 会忽略它们，AOT 则分别优先请求展开或保留原生调用边界。它们只应用于有真实基准与生成代码形态门禁的低层热路径，不会解锁普通优化，也不保证所有调用边均可兑现。

`codegen.opaque(value)` 与 `codegen.compilerFence()` 属于同一专家控制层，但它们是标准库 intrinsic，不是注解。前者在保持整数或指针的静态类型、值、ownership 与 provenance 不变的同时阻断原生常量传播；后者只阻止有内存效果的操作跨越该编译器调度点。`compilerFence` 不是 CPU memory fence，不建立 happens-before，也不能用于修复 data race。普通代码无需使用这些控制；硬形状要求由 `xray verify --contract` 验证，而不是由源码请求自行宣称成功。

effect、native identity、C export、link symbol 和 freestanding entry 都由推导结果或 typed manifest plan 表示，不是源码注解。外部 C 函数声明使用 `extern "C" ... {}` 块。

<!-- xr-source:example testing-attributes -->
```xray @id=testing-attributes
import codegen

@test                                 // 标记测试
fn test_basic() { return }

@test(skip)                           // 跳过此测试
fn test_wip() { return }

@before_each
fn reset_fixture() { resetState() }

@deprecated("use newAPI() instead")
fn oldAPI() { return }

@inline
fn smallHotHelper(value: u64) -> u64 { return value ^ (value >> 33) }

@noinline
fn measuredDispatchBoundary(value: u64) -> u64 { return smallHotHelper(value) }

fn measuredKernel(value: u64) -> u64 {
    var hidden = codegen.opaque(value)
    codegen.compilerFence()
    return measuredDispatchBoundary(hidden)
}
```
<!-- /xr-source -->

> `@async`、`@override`、`@beforeEach` 等不在当前表中，会触发 `unknown attribute name`。异步能力直接在测试体内使用 `go` / `await`。

### 12.6 `xray run` / `xray test` / `xray repl`

| 命令 | 用途 |
|--|--|
| `xray run main.xr` | 执行主程序 |
| `xray test` | 运行测试套件 |
| `xray repl` | 启动 REPL |
| `xray build --native main.xr` | AOT native 编译 |
| `xray fmt` | 格式化 |
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 12. Testing

> Declaration sources of truth: `src/frontend/parser/xparse_decl.c`, `src/xir/xxir_source.c`, `src/xir/xxir_declarations.h`, `src/program/xr_xir_source_product.c`, and `src/xir/xxir_instance.c`. Public runner scheduling, timeouts, and asynchronous behavior below remain requirements of the complete test system; declaration discovery and restricted starts alone do not complete the public runner.

### 12.1 Declaring Tests: the `@test` Attribute

Xray marks test functions with the **`@test` attribute**, **not** with a `test("...")` function call.

<!-- xr-source:grammar 013-12-testing-grammar-01 -->
```ebnf
TestDecl ::= '@test' FnDecl
```
<!-- /xr-source -->

<!-- xr-source:example testing-basic -->
```xray @id=testing-basic
@test
fn test_addition() {
    assertEqual(1 + 1, 2)
}

@test
fn test_with_assertions() {
    var result = compute()
    assertEqual(result, 42)
    assert(result > 0)
}
```
<!-- /xr-source -->

**Semantics**:
- Functions annotated with `@test` are auto-discovered and run by `xray test`; ordinary functions are not.
- Test naming convention: `test_xxx` (snake_case), descriptive.
- Test functions take no parameters and return nothing; expectations are expressed via the `assert*` family.
- Tests and hooks must be non-generic top-level functions with bodies, not methods, nested functions, or closures. A function that only throws is valid. A role does not change export permissions or effects and does not imply `no_suspend`.
- Discovery selects declarations in the current entry module only. Imported tests do not run automatically. Each test file may own module state when used as an entry; this does not relax the state restrictions on imported modules.
- A file may contain **any number** of `@test` functions; they run in declaration order within that file. Multiple files may run in parallel with `-j N`, each in its own isolate.

### 12.2 Test Entry Points

`xray test` enforces no directory or filename convention. A directory argument is scanned recursively for every `.xr` file, sorted by path. This repository's `tests/regression/XXXX_topic.xr` form is only a project convention.

Run:

```bash
xray test tests/                           # at least one file or directory is required
xray test tests/regression/01_literals/    # run a whole group
xray test tests/regression/01_literals/0100_int_basic.xr   # single file
xray test -j 4 tests/                      # file-level parallelism
```

### 12.3 Assertion API

Xray provides assertion functions as **global builtins** (no `import test` needed). Full signatures are in [§13.5](#135-assertions-for-testing).

| Function | Semantics |
|--|--|
| `assert(cond, msg?)` | throws when `cond` is false |
| `assertEqual(a, b, msg?)` | deep-equal values of the same static type; renders both on failure |
| `assertThrows(action, msg?)` | passes only when `action()` returns a typed error |
| `assertPanics(action, msg?)` | passes only when `action()` panics |

`assert` accepts only `bool`; use `assert(!cond)` for a negative boolean condition. Typed
errors and panics are distinct failure channels and their assertions are not interchangeable.

### 12.4 Async Tests

A `@test` function body may use `go`, `await`, and aggregate waits such as `Task.all` / `Task.first` (§10.3):

<!-- xr-source:example testing-async -->
```xray @id=testing-async
@test
fn test_async_fetch() {
    var task = go fetch_data("http://...")
    var result = await task
    assertEqual(result.status, 200)
}
```
<!-- /xr-source -->

### 12.5 Attribute Overview

Public Xray attributes come from one registry, exposed by `xray language attributes`. The test runner recognizes:

| Attribute | Description |
|---|---|
| `@test` / `@test(skip)` / `@test(timeout: N)` | test, skipped test, or per-test timeout in milliseconds |
| `@before_all` / `@after_all` | run once before/after the file's suite |
| `@before_each` / `@after_each` | run before/after every non-skipped test |

`N` is an integer literal in `0..2147483647`; zero leaves the file deadline unchanged. Empty parentheses, unknown parameters, and repeated or conflicting roles are invalid. `@test(skip)` prevents automatic test-entry execution, but its body is still fully type checked and otherwise valid ordinary calls remain legal. Test roles grant no additional ordinary function-call permission.

Each call of a test function or hook is a recovery boundary (§8.2.1): a panic such as a failed assertion ends only that call, its `defer` blocks run as usual, and the runner records the item as failed and continues with the next one.

Hooks and tests within a file share one Instance. The first selected call runs normal module initialization once; later calls retain that Instance's state. Failed initialization remains sticky and cannot be retried or bypassed by starting the next item. The Source-owned directory records actual specialized function identities. The directory grants no authority: restricted starts still validate the sealed Program's role and root-module identity.

Other public attributes include `@deprecated("...")`, `@derive(Inspect, JSON, Eq, Hash, Clone)` (`Hash` requires `Eq`), plus the stable, low-level AOT code-shape directives `@inline` / `@noinline`. The public surface is seven ordinary/test/metadata attributes plus two code-shape directives; the count is not a compatibility goal, while category and semantic orthogonality are constraints. The latter two apply only to functions or methods, take no arguments, and cannot annotate the same declaration together. They do not change language semantics, effects, or ABI: the VM ignores them, while AOT respectively prefers expansion or preservation of a native call boundary. They are only for low-level hot paths backed by real benchmarks and generated-code shape gates; they neither unlock ordinary optimization nor guarantee that every call edge is eligible.

`codegen.opaque(value)` and `codegen.compilerFence()` belong to the same expert-control layer but are standard-library intrinsics, not attributes. The former blocks native constant propagation while preserving an integer or pointer's exact static type, value, ownership, and provenance. The latter only prevents memory-effecting operations from moving across that compiler scheduling point. `compilerFence` is not a CPU memory fence, establishes no happens-before relation, and cannot repair a data race. Ordinary code does not need these controls; hard shape requirements are checked by `xray verify --contract`, not self-certified by the source request.

Effects, native identity, C exports, link symbols, and freestanding entries are inferred facts or typed manifest plans, not source attributes. External C functions use an `extern "C" ... {}` declaration block.

<!-- xr-source:example testing-attributes -->
```xray @id=testing-attributes
import codegen

@test                                 // mark as a test
fn test_basic() { return }

@test(skip)                           // skip this test
fn test_wip() { return }

@before_each
fn reset_fixture() { resetState() }

@deprecated("use newAPI() instead")
fn oldAPI() { return }

@inline
fn smallHotHelper(value: u64) -> u64 { return value ^ (value >> 33) }

@noinline
fn measuredDispatchBoundary(value: u64) -> u64 { return smallHotHelper(value) }

fn measuredKernel(value: u64) -> u64 {
    var hidden = codegen.opaque(value)
    codegen.compilerFence()
    return measuredDispatchBoundary(hidden)
}
```
<!-- /xr-source -->

> `@async`, `@override`, and camel-case spellings such as `@beforeEach` are not in the current table and trigger `unknown attribute name`. Use `go` / `await` directly in an async test body.

### 12.6 `xray run` / `xray test` / `xray repl`

| Command | Purpose |
|--|--|
| `xray run main.xr` | run the main program |
| `xray test` | run the test suite |
| `xray repl` | start the REPL |
| `xray build --native main.xr` | AOT native compile |
| `xray fmt` | format code |
<!-- /xr-spec:en -->
