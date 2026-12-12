[English](README.md) | [**中文**](README_CN.md)

# 锐语言（Xray）

Xray 的正式中文名为「锐」，中文行文中称为「锐语言」。

> 一门轻量级静态类型语言，提供显式并发、字节码 VM 与原生 AOT 两种执行路径。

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

Xray 面向脚本、服务和命令行程序，适合需要静态类型、语言内置并发，以及从源码直接构建独立可执行文件的场景。实现使用 C 编写，仓库包含编译器、VM、运行时、标准库、原生 AOT 后端和开发工具。

## 主要特性

- **静态类型**：支持类型推断、可空类型（`T?`）、Union、泛型、Tuple、名义 struct 和控制流类型收窄，不提供通用 `any` 类型。
- **显式并发**：`go`、`await`、`Channel<T>`、`select`、`scope` 和所有权感知的跨边界传递规则都是语言组成部分。
- **语言级数据建模**：支持 `class`、`struct`、`interface`、代数数据类型风格的 `enum`、模式匹配、集合字面量和模块。
- **结构化错误处理**：类型化 enum 错误通过值返回 `throw` / `try` / `catch` 通道传播；运行时故障使用 `PanicInfo`；`defer` 用于确定性清理。
- **两种执行路径**：脚本在字节码 VM 上运行；`xray build --native` 将 Xi IR 降低为 C，再调用 host、Clang 或 Zig C 工具链。
- **集成开发工具**：仓库提供格式化器、测试运行器、REPL、字节码编译器、LSP 服务、DAP 适配器、MCP 服务和 AOT 工具链诊断。
- **C 嵌入 API**：[`include/xray_vm.h`](include/xray_vm.h) 提供宿主应用使用的 VM 接口。

## 安装与快速体验

### 1. 安装 Xray 命令行

macOS 或 Linux：

```bash
curl -fsSL https://xray-lang.org/install.sh | sh
xray --version
```

安装脚本会根据当前操作系统和处理器架构选择发行包，并把 `xray` 安装到 `~/.xray/bin`。Windows 用户可以从 [GitHub Releases](https://github.com/xray-lang/xray/releases/latest) 下载 `xray-windows-x64.zip`。PATH 配置、升级和 Windows 详细步骤见[安装教程](https://xray-lang.org/docs/getting-started/install)。

### 2. 安装 VS Code 扩展

推荐安装 **Xray Language**，获得语法高亮、补全、诊断、格式化、跳转、重命名、运行和调试支持：

```bash
code --install-extension xray-lang.xray-lang
```

也可以在扩展面板中搜索 `Xray Language`，或从 [Visual Studio Marketplace](https://marketplace.visualstudio.com/items?itemName=xray-lang.xray-lang) / [Open VSX Registry](https://open-vsx.org/extension/xray-lang/xray-lang) 安装。各平台扩展包已经内置供 LSP 和 DAP 使用的 `xray`；独立安装的命令行仍用于终端运行、构建、测试和 MCP。

### 3. 让 AI 编程客户端连接 Xray MCP

Xray 命令行内置 stdio MCP 服务。在 VS Code 项目中创建 `.vscode/mcp.json`：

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

在命令面板中运行 **MCP: List Servers** 并启动 `xray`。AI 客户端随后可以查询真实的 Xray 语法和标准库，并使用 analyzer 与 formatter 检查生成代码。默认不开放代码执行；需要运行受限短代码片段时才显式加入 `--enable-runner`。其它客户端格式、能力清单和排错方法见 [MCP 与 AI 编程指南](https://xray-lang.org/docs/getting-started/mcp)。

### 从源码构建

构建需要 C11 编译器、CMake 3.21 或更高版本，以及 Python 3.11 或更高版本。
Python 是构建期依赖而不只是测试依赖：Xi 算子表、内嵌标准库和 VM fastpath 都在
构建过程中生成。CMake 会报告选中的解释器，若系统上没有满足下限的版本则直接以
明确的信息中止。

```bash
git clone https://github.com/xray-lang/xray.git
cd xray
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8
./build/xray --version
```

## 命令行

安装发行版后使用 `xray`；从源码构建时也可以使用 `./build/xray`：

```bash
xray app.xr                             # 在字节码 VM 上运行源码
xray -e 'print("hello")'               # 执行一段源码
xray check app.xr                       # 解析并进行类型检查
xray fmt app.xr                         # 原地格式化
xray fmt --check app.xr                 # 仅检查格式，不写入文件
xray test                               # 发现并运行 @test 函数
xray repl                               # 启动交互式 REPL
xray compile app.xr -f c -o app-bytecode.c # 生成离线 C 字节码容器
xray build app.xr -o app                # 构建由 VM 执行字节码的独立程序
xray build --native app.xr -o app-native # 构建原生 AOT 程序
xray toolchain doctor                   # 检查 AOT 工具链
```

`xray run` 和简写形式 `xray file.xr` 都会在 VM 中执行字节码。默认 `xray build` 将字节码与运行时打包为独立可执行文件；只有显式使用 `xray build --native` 才会选择原生编译，管线为 Xi IR → 优化后的 C → 所选 C 工具链。Xray 不使用 JIT。

## 语言一瞥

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

区间运算符 `a..b` 不包含右端点 `b`，`a..=b` 包含右端点。数组使用 `[value]`，Map 使用 `{ key: value }`，Set 使用 `Set([value])` 构造。固定的具名字段使用名义 `struct` 声明，以及 `User{ name: "alice", score: 95 }` 这样的具名初始化式。

### 并发与数据传递

协程实参与 Channel 载荷必须满足各自的所有权和 Sendable 合同。可复制且 Sendable 的值按拥有式逻辑副本传递；Array 通过 COW 保持值语义，合格的身份引用保持共享。`copy value` 显式形成逻辑副本并保留源值；`move value` 遵守各自已准入的消费规则。复制或 `const` 本身均不授予 Sendable。

```xray
fn sendAnswer(tx: Sender<i64>) {
    tx.send(42)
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

在 `select` 中，`value from rx` 表示接收，`value to tx` 表示发送，`after milliseconds` 表示超时，`_ =>` 表示立即执行的默认分支。`scope` 会在退出作用域前等待其中启动的协程结束。

### 内存管理

Xray 不使用任何形式的垃圾回收——既没有并发 tracing GC，也没有环收集器。普通 execution-local 引用值使用编译器插入的、按协程归属的引用计数；已发布的 const 根与受审计同步/运行时句柄使用其验证后的共享存储计划。引用计数就是全部机制，回收点因此是精确的：对象在丢掉最后一个引用的那条指令上销毁，不存在需要等待的延后扫描。代价是引用环不会被回收。环在它产生的地方处理，而不是事后清扫：编译器静态证明大多数对象图无环，证不了的用 `weak` 字段断边，剩下的那些以所属协程堆为上界、随协程结束整块释放。开发构建带一个检测器，会报出残留的环并点名该标注哪个字段。资源清理由 `defer` 显式表达。

## 标准库

可导入的标准库模块包括：

`base64`、`cluster`、`compress`、`crypto`、`csv`、`datetime`、`encoding`、`http`、`io`、`log`、`math`、`mem`、`net`、`os`、`parallel`、`path`、`regex`、`runtime`、`sync`、`sys`、`text`、`time`、`toml`、`url`、`ws`、`xml`、`yaml`。

Prelude 提供以下无需显式导入的类型：

`Array`、`Atomic`、`BigInt`、`Channel`、`Map`、`NetConn`、`NetListener`、`OsBarrier`、`OsCondvar`、`OsMutex`、`OsOnce`、`OsRwLock`、`PanicInfo`、`Path`、`Range`、`Regex`、`Set`、`StringBuilder`、`Thread`，以及 JSON 边界类型 `JSON.Value` / `JSON.Object`。`JSON` 是 prelude 命名空间，不是值类型，也不需要导入。

由模块导出的类型需要显式导入。例如，`DateTime` 来自 `datetime`，`Mutex` 等协程同步原语来自 `sync`，用于 CPU 并行的 `Plan` 来自 `parallel`。

## 项目状态

Xray 仍处于 1.0 之前的活跃开发阶段。仓库包含可工作的 parser、analyzer、字节码编译器和 VM、运行时、标准库、原生 AOT 管线、回归测试，以及编辑器和调试服务。语言与标准库 API 在 1.0 前仍可能调整。

## 文档

- [语言教程](https://xray-lang.org/docs/getting-started/quickstart) —— 安装、入门教程和标准库指南
- [MCP 与 AI 编程](https://xray-lang.org/docs/getting-started/mcp) —— 为 AI 客户端接入 Xray 语法、API、分析和格式化能力
- [`LANGUAGE_SPEC_CN.md`](LANGUAGE_SPEC_CN.md) —— 中文语言参考
- [`LANGUAGE_SPEC.md`](LANGUAGE_SPEC.md) —— English language reference
- [`demos/`](demos/) —— 按主题组织的可运行示例
- [`tests/`](tests/) —— VM、AOT、差分、回归和单元测试

## 许可证

MIT —— 见 [LICENSE](LICENSE)。
