# Xray 语言参考手册

> 版本：`xray` v0.10.0
> 性质：语言规范与参考手册。已接受的目标规则与当前实现支持程度分别表述。
> 规则权威：`spec/source` 组织已接受的语言定义；中文条文为裁决文本，英文为翻译。当前代码不能自动覆盖规范。
> 受众：xray 编写者、IDE / AI 工具实现者、编译器内部贡献者。

## 目录

- [0. 前言](#0-前言)
- [1. 词法结构 (Lexical Structure)](#1-词法结构-lexical-structure)
- [2. 类型系统 (Type System)](#2-类型系统-type-system)
- [3. 表达式 (Expressions)](#3-表达式-expressions)
- [4. 语句 (Statements)](#4-语句-statements)
- [5. 声明 (Declarations)](#5-声明-declarations)
- [6. 模式 (Patterns)](#6-模式-patterns)
- [7. 作用域与名字解析 (Scoping)](#7-作用域与名字解析-scoping)
- [8. 错误处理 (Error Handling)](#8-错误处理-error-handling)
- [9. 泛型 (Generics)](#9-泛型-generics)
- [10. 并发与协程 (Concurrency)](#10-并发与协程-concurrency)
- [11. 模块系统 (Modules)](#11-模块系统-modules)
- [12. 测试 (Testing)](#12-测试-testing)
- [13. 内置函数 (Built-in Functions)](#13-内置函数-built-in-functions)
- [14. 内置类型方法 (Built-in Type Methods)](#14-内置类型方法-built-in-type-methods)
- [15. 标准库概览 (Standard Library)](#15-标准库概览-standard-library)
- [16. 运行时模型 (Runtime Model)](#16-运行时模型-runtime-model)
- [17. 编译流水线 (Compilation Pipeline)](#17-编译流水线-compilation-pipeline)
- [18. 错误码 (Error Codes)](#18-错误码-error-codes)
- [附录 A. EBNF 语法](#附录-a-ebnf-语法)
- [附录 B. 关键字索引](#附录-b-关键字索引)
- [附录 C. 操作符索引](#附录-c-操作符索引)
- [附录 D. 标准库模块索引](#附录-d-标准库模块索引)
- [附录 E. 与其他语言的差异](#附录-e-与其他语言的差异)
- [附录 F. 词汇表](#附录-f-词汇表)

---

## 0. 前言

### 0.1 关于本规范

本文档是 Xray 编程语言的**参考手册**（reference manual），描述语言的词法、语法、类型系统、语义、并发模型、运行时与标准库的接口。它的目标是：

1. 让人类阅读后能写出合法且行为可预测的 xray 代码；
2. 作为编译器、分析器、IDE、AI 助手、文档生成器等工具的**结构化真值源**；
3. 明确区分已接受目标与实测支持：不一致须记录为规范错误、实现缺陷或已登记的实现缺口。

**本手册不是教程**。完整的入门材料见 xray 官网与 `demos/` 目录。

### 0.2 版本约定

本手册版本号与 `xray` 主仓 (`CMakeLists.txt` 的 `project(Xray VERSION x.y.z)`) 严格一致。重大破坏性改动以章节内的"自 vX.Y.Z 起"标注。

xray 当前处于 v0.x 阶段。**不承诺任何向后兼容**。规范每次发版可能引入破坏性改动。

### 0.3 语言设计哲学

Xray 是一个**轻量级静态类型脚本语言，原生支持并发**。设计目标：

| 维度 | 取舍 |
|--|--|
| **类型** | 静态类型 + 类型推断；变量声明几乎不需要写类型标注，但类型系统在编译期完全可见 |
| **并发** | 内置无着色协程（go / await / Channel / scope / select），普通函数不需要 async 标注，可在多个线程上并行；并发安全在编译期由"显式共享"规则保证 |
| **运行模式** | `xray run` 在字节码 VM 中运行，`xray build` 编译成原生可执行文件；当前没有 JIT，两条路径的语义一致由差分测试守门 |
| **错误处理** | 值返回错误通道（throw / try / catch + enum 错误）+ 致命 panic+ 可空类型（T?）+ defer 资源管理 |
| **元编程** | 注解（`@test` / `@deprecated` / `@derive`）+ 编译期元数据 + 泛型单态化 |
| **互操作** | 内置 C ABI：`extern "C"` 块声明并调用 C 函数（§5.2.9） |

设计参考来源：TypeScript（类型推断 + nullable）、Go（结构化并发 + Channel）、Rust（所有权语义的轻量版 move）、Swift（协议 + 可空链）。**Xray 不是其中任何一者的克隆**。

### 0.4 阅读约定

#### 0.4.1 语法记法

本文档使用一种轻量化的 EBNF 风格描述语法：

| 符号 | 含义 |
|--|--|
| `Term` | 非终结符（capitalised） |
| `'literal'` | 字面 token |
| `A B` | 序列 |
| `A \| B` | 选择 |
| `A?` | 可选 |
| `A*` | 零次或多次 |
| `A+` | 一次或多次 |
| `(A)` | 分组 |

完整 EBNF 见 [附录 A](#附录-a-ebnf-语法)。

#### 0.4.2 源码引用

本文档引用主仓源码以定位实现和声明输入；引用不授予实现覆盖规范的权力。引用格式：

```
路径:行号
```

例：`src/frontend/lexer/xkeywords.def`、`src/frontend/parser/xast_types.h:42-58`。

#### 0.4.3 状态标记

| 标记 | 含义 |
|--|--|
| **稳定** | 默认状态；行为不会无预警变化 |
| **实验性** | 实现存在但可能改变 |
| **保留** | 关键字/语法已识别但当前禁用 |
| **未实现** | spec 中描述但代码暂未支持，应显式标注实现状态 |

#### 0.4.4 错误码引用

错误码使用 `E0xxx` 格式（如 `E0352`），完整列表见 [第 18 章](#18-错误码-error-codes)。源码定义在 `src/shared/xerror_codes.h`。

---

## 1. 词法结构 (Lexical Structure)

> 实现参考：`src/frontend/lexer/xlex.h`（token 枚举）、`src/frontend/lexer/xkeywords.def`（通用关键字声明）、`src/shared/xr_exact_scalar_registry.def`（exact 标量关键字声明）、`src/frontend/lexer/xlex.c`（扫描器实现）。

### 1.1 字符编码

xray 源文件**必须**是合法 UTF-8。scanner 在产生首个 token 前对整个输入做严格 UTF-8 校验；字符串、注释和标识符都可包含非 ASCII 字符（标识符规则见 §1.4）。

文件可选 UTF-8 BOM（`EF BB BF`）；扫描器跳过开头的 BOM。

### 1.2 行结尾与空白

行结尾以 `\n` 计数；Windows `\r\n` 因 `\r` 被当作横向空白而正常工作。单独的 `\r` 也会被跳过，但**不会**增加行号或触发语句结束，因此不应当作源码换行使用。

**空白字符**：空格 (`U+0020`)、水平制表符 (`U+0009`)、行结尾。空白用于分隔 token，不传递语义。

**唯一的空白敏感规则**：`<` 是否引入泛型实参列表，取决于它**前面**是否有空白。`f<T>(x)` 是带显式类型实参的调用，`f < T` 是比较。连续 `>` 的拆分**不**依赖空白：`Array<Array<i64>>` 与 `Array<Array<i64> >` 完全等价，由语法位置而非空白决定。

#### 1.2.1 语句边界

xray 不要求语句末尾的 `;`：**行结尾结束语句**。当一个表达式尚未结束而遇到行结尾时，编译器按下列规则判定下一行是续行还是新语句。

行结尾**结束**当前表达式，当且仅当同时满足：

1. 已消耗的最后一个 token 可以**结束**一个表达式（标识符、字面量、`)`、`]`、`}`、后缀 `!`、`++`、`--`、`?`、标量类型名）；且
2. 新行的首个 token 可以**开始**一个表达式；且
3. 当前不在 `(` 或 `[` 之内——括号组内不可能开始新语句，因此行结尾在其中完全透明。

条件 1 与 2 只对**同时具有前缀与中缀两种角色**的 token 同时成立，即 `!`（逻辑非 / 强制解包）、`-`（取负 / 减法）、`++`、`--`、`(`、`[`。因此：

<!-- xr-source:example 002-1-lexical-structure-example-001 -->
```xray @error=E0208
const a = true
const b = false
var x = a
!b            // error: 另一条语句，没有效果；不是 var x = a!
```
<!-- /xr-source -->

行首为**无前缀角色**的 token（`.`、`?`、`:`、`&&`、`||`、`+`、`*`、`/`、`as`、`is` 等）时不存在歧义，续行照常工作：

<!-- xr-source:example 002-1-lexical-structure-example-002 -->
```xray @check
fn check(n: i64) -> bool { return n > 0 }

var ok = check(1)
    && check(2)      // 续行

var total = 10 +
            20       // 运算符置于行尾，续行

var quotient = total
    / 2              // 除法只有中缀角色，续行
```
<!-- /xr-source -->

若需要以 `-` 续行，把运算符移到上一行末尾，或用 `( )` 括住整个表达式：

<!-- xr-source:example 002-1-lexical-structure-example-003 -->
```xray @check
var total = 10
var used = 3
var d = (total
    - used)          // 括号组内行结尾透明
```
<!-- /xr-source -->

> 表达式语句的值会被丢弃，因此**没有任何效果的表达式语句是错误**（`E0208`）。这条规则与上面的语句边界规则配套：被正确断开的续行不会变成静默的空操作，而是立刻报错并提示改写方式。计划中的交互式命令行（REPL，§12.6）例外：它会打印末尾裸表达式的值，该值属于被观察的结果。

### 1.3 注释

xray 支持两种注释：行注释不嵌套，块注释支持嵌套：

<!-- xr-source:example 002-1-lexical-structure-example-004 -->
```xray @check
// 行注释，从 // 到行尾
/* 块注释，
   可跨行；
   支持 /* 嵌套 */ 到任意合理深度 */
```
<!-- /xr-source -->

注释可出现在任何空白能出现的地方。formatter 与 LSP 可以读取注释 trivia；trivia 不参与语法分析。

文档注释（与普通注释无语法差异）：约定以 `///` 或 `/** */` 开头，用于工具识别。当前编译器不强制此约定。

### 1.4 标识符

<!-- xr-source:grammar 002-1-lexical-structure-grammar-01 -->
```ebnf
Identifier ::= IdStart IdContinue*
IdStart    ::= 'a'..'z' | 'A'..'Z' | '_' | NonAsciiUtf8Byte
IdContinue ::= IdStart | '0'..'9'
// The source is first validated as UTF-8. The lexer accepts every non-ASCII UTF-8 byte in identifiers; it does not currently apply XID/NFC normalization.
```
<!-- /xr-source -->

输入先经过严格 UTF-8 校验。标识符可以使用各种文字的字母，因此 `中文`、`café` 都是合法标识符。scanner 不做 Unicode XID 分类或 NFC 规范化，视觉等价但编码不同的名字仍是不同标识符。

下面这些字符只能出现在字符串、rune 字面量和注释里。它们容易被当成语言自己的标点，或者根本看不见，所以写在别处就是错误。报错会给出该写的 ASCII 字符（有唯一对应时）：

| 范围 | 内容 |
|---|---|
| U+FF01–U+FF64、U+FFE0–U+FFEE | 全角 ASCII（`，`、`（`、`；`、`＋`，也包括全角数字和字母）、半角中日标点、全角货币等符号 |
| U+3000–U+3004、U+3008–U+3020 | 中日标点：`、`、`。`、`《》`、`【】`、全角空格等；`々`、`〆`、`〇` 是字母，不在内 |
| U+2000–U+206F | 弯引号、各种破折号、省略号、不同宽度的空格、零宽字符、书写方向控制符 |
| U+2190–U+22FF、U+00D7、U+00F7 | 箭头和数学符号，如 `→`、`≤`、`≠`、`×`、`÷` |
| U+FE10–U+FE19、U+FE30–U+FE6F | 中日标点的竖排形式和小写形式 |
| U+0080–U+00A0、U+00AD、U+FEFF、U+FFF9–U+FFFD | 控制字符、不换行空格、软连字符、不在文件开头的字节顺序标记、替换字符 |

**保留约束**：标识符不能与保留关键字相同（见 §1.5）；可与**上下文敏感关键字**相同（如 `from`、`to`、`ref`、`move`、`isolated`、`after` 可作为普通标识符）。

字符 `_` 是**专用通配符 token**，不是普通标识符：

- 在 `match` 模式中表示**通配符**（见 §6.7）。
- 在 `for-in` 中可用于忽略键或值：`for (_, v in m) { ... }`。
- 在解构绑定中可用于忽略位置：`var (a, _) = (1, 2)`。
- **不能**作为 `var _ = expr`、函数参数名或被引用的变量名；编译器会报"expected variable name"。
- 多下划线名（如 `__tmp`）是普通标识符。

### 1.5 关键字

<!-- xr-source:keywords count -->
当前词法实现保留 **62 个关键字**。完整名单由词法声明生成，见附录 B；目标分类的变更不代表已实现。
<!-- /xr-source -->

#### 1.5.1 声明与流程控制

<!-- xr-source:keywords group-1 -->
| 关键字 | 用途 |
|--|--|
| `break` | 循环控制 |
| `comptime` | 强制编译期求值的表达式前缀 |
| `const` | 固定绑定及其值语义部分 |
| `continue` | 循环控制 |
| `else` | 条件分支 |
| `fn` | 函数声明 |
| `for` | 循环（C 风格 + for-in） |
| `if` | 条件分支 |
| `in` | 循环（C 风格 + for-in） |
| `match` | 模式匹配 |
| `return` | 函数返回 |
| `var` | 可变变量声明 |
| `while` | 循环 |
| `yield` | 生成器产值语句 |
<!-- /xr-source -->


#### 1.5.2 面向对象与类型

<!-- xr-source:keywords group-2 -->
| 关键字 | 用途 |
|--|--|
| `as` | 运行时类型检查 / 转换 |
| `class` | 类/结构体声明 |
| `enum` | 枚举声明 |
| `extends` | 类继承 |
| `implements` | 接口声明/实现 |
| `interface` | 接口声明/实现 |
| `is` | 运行时类型检查 / 转换 |
| `new` | 保留字；对象构造统一写 `T(...)`（见 §3.14） |
| `operator` | 在类型内声明 `==` 或 `<` |
| `packed` | FFI 布局声明 |
| `private` | 类/成员修饰符；公开是默认语义，没有 `public` 关键字 |
| `protected` | 类/成员修饰符；公开是默认语义，没有 `public` 关键字 |
| `static` | 类/成员修饰符；公开是默认语义，没有 `public` 关键字 |
| `struct` | 类/结构体声明 |
| `super` | 自我/父类引用 |
| `this` | 自我/父类引用 |
| `type` | 类型别名 |
| `union` | FFI 布局声明 |
| `where` | 类型与泛型规则 |
<!-- /xr-source -->


`abstract` 与 `override` 不是关键字；它们在普通表达式位置可作为标识符。`override` 在类实例方法声明中作为上下文修饰符，实际覆写必须显式标记；类的抽象约束通过接口表达。

#### 1.5.3 错误处理

<!-- xr-source:keywords group-3 -->
| 关键字 | 用途 |
|--|--|
| `catch` | 错误处理 |
| `defer` | 错误处理 |
| `throw` | 错误处理 |
| `try` | 错误处理 |
<!-- /xr-source -->


`throws` 是签名位置的上下文关键字（§1.5.8），不是全局保留字。

#### 1.5.4 模块系统

<!-- xr-source:keywords group-4 -->
| 关键字 | 用途 |
|--|--|
| `export` | 模块导入与导出 |
| `import` | 模块导入与导出 |
<!-- /xr-source -->


#### 1.5.5 协程与并发

<!-- xr-source:keywords group-5 -->
| 关键字 | 用途 |
|--|--|
| `await` | 并发与底层能力 |
| `go` | 并发与底层能力 |
| `scope` | 并发与底层能力 |
| `select` | 并发与底层能力 |
| `unsafe` | 并发与底层能力 |
<!-- /xr-source -->


`parallel` 是需要显式 import 的标准库模块名，不是词法关键字。

#### 1.5.6 类型名（保留）

<!-- xr-source:keywords group-6 -->
| 关键字 | 用途 |
|--|--|
| `bool` | 内建标量类型 |
| `f32` | 内建标量类型 |
| `f64` | 内建标量类型 |
| `i16` | 内建标量类型 |
| `i32` | 内建标量类型 |
| `i64` | 内建标量类型 |
| `i8` | 内建标量类型 |
| `isize` | 内建标量类型 |
| `rune` | 内建标量类型 |
| `string` | 内建标量类型 |
| `u16` | 内建标量类型 |
| `u32` | 内建标量类型 |
| `u64` | 内建标量类型 |
| `u8` | 内建标量类型 |
| `usize` | 内建标量类型 |
<!-- /xr-source -->


`Never` 是预置的无值底类型名，不是词法关键字；它可用于 `throws(Never)`（§2.2.2）。

类型注解中写 `unknown` 会被解析器拒绝；它不是词法关键字，表达式位置仍可作为普通标识符使用。

> **注意**：以下名字**不是**词法关键字，而是 `stdlib/prelude/builtin_symbols.def` 自动引入的类型符号：
> `Array` · `Atomic` · `JSON` · `Map` · `OsBarrier` · `OsCondvar` · `OsMutex` · `OsOnce` · `OsRwLock` · `TestFailure` · `Path` · `Range` · `Receiver` · `Sender` · `Set` · `Slice` · `Thread`。
> `Channel` 是构造端点对的 prelude 函数。
> `DateTime`、`Logger` 等模块类型必须从对应模块显式 import。
> 这些名字**不可被重新声明**：`class Array {}`、`enum TaskResult {}`、`interface Stringable {}` 一律是编译错误。
> 完整的保留集是该注册表的全部条目（类型、枚举、约束接口），不止上面列出的 prelude 类型；
> 标准库自身对它们的声明是这些名字的**定义**，不受此限制。

#### 1.5.7 字面量关键字

<!-- xr-source:keywords group-7 -->
| 关键字 | 用途 |
|--|--|
| `false` | 字面量 |
| `null` | 字面量 |
| `true` | 字面量 |
<!-- /xr-source -->


#### 1.5.8 上下文敏感关键字

<!-- xr-source:keywords contextual -->
| 关键字 | 用途 |
|--|--|
| `init` | class/struct 的初始化成员声明；在其它位置仍为普通标识符 |
| `from` | `select` 的接收分支 (`x from ch`)；也用于命名 import / re-export (`import { x } from "module"`) |
| `to` | `select` 的发送分支 (`value to ch`) |
| `ref` | 参数模式与调用授权 (`fn f(p: ref T)` / `f(ref p)`) |
| `move` | 所有权转移 (`move x`) |
| `isolated` | `scope(isolated)` 选项（§10.7） |
| `after` | `select` 的超时分支 (`after 1000 => ...`) |
| `panic` | 保留字。运行时故障不可捕获（§8.2） |
| `throws` | 函数、方法、构造器、fn lambda 与函数类型的参数列表之后，声明错误类型 |
| `escaping` | 参数类型中 `fn` 或 `suspend fn` 前，声明函数值可跨调用保存 |
| `copy` | 位置的显式复制表达式（§2.14） |
| `main` | 函数声明与函数类型上表示只在主线程上运行的前缀（§5.2.11）、`go(main)` 选项（§10.2），以及入口文件的 `@entry(main)` |
| `open` | 在 `export open class` 中允许跨文件继承（§5.3），其他位置是普通名字 |
| `override` | 类实例方法的显式覆写标记 |
| `pinned` | 函数声明与函数类型上表示线程不能改变的前缀（§5.2.11），以及 `go(pinned)` 选项（§10.2） |
| `suspend` | 函数类型、接口方法与可覆写方法的前缀，表示调用可能挂起（§2.8、§5.2.11）；也是 `@strict(suspend)` 的实参 |
| `provide` | 语句开头为 `ContextKey` 提供值的 `provide (k: v) { ... }`（§10.13） |
<!-- /xr-source -->

不在 lexer 关键字表中，由 parser 按位置识别。**可以**作为普通标识符使用：


### 1.6 字面量

#### 1.6.1 整数字面量

<!-- xr-source:grammar 002-1-lexical-structure-grammar-02 -->
```ebnf
IntLiteral   ::= DecimalInt | HexInt | BinInt | OctInt
DecimalInt   ::= DecimalDigit ('_'? DecimalDigit)*
HexInt       ::= '0x' HexDigit ('_'? HexDigit)*
OctInt       ::= '0o' ('0'..'7') ('_'? ('0'..'7'))*
BinInt       ::= '0b' ('0' | '1') ('_'? ('0' | '1'))*
```
<!-- /xr-source -->

- 千位分隔符 `_` 仅用于可读性，可出现在数字之间任意位置。
- 无唯一数值上下文的整数字面量默认类型为 `i64`。
- 范围：默认 `i64` 上下文为 `[-(2^63), 2^63 - 1]`；溢出在编译期检测。
- 当整数字面量直接出现在唯一数值上下文（变量初始化、赋值、参数、返回值、集合元素或另一已定型数值操作数）时，字面量直接取得目标类型，而不是先构造 `i64` 再转换。整数目标必须能表示该值；浮点目标必须能精确表示该值。否则编译器拒绝，并要求用显式 `as` 表达截断、符号变化或舍入意图。

<!-- xr-source:example 002-1-lexical-structure-example-005 -->
```xray @check
var decimal = 42
var hex = 0xFF
var binary = 0b1010
var octal = 0o77
var million = 1_000_000      // 一百万
```
<!-- /xr-source -->

#### 1.6.2 浮点字面量

<!-- xr-source:grammar 002-1-lexical-structure-grammar-03 -->
```ebnf
FloatLiteral ::= DecimalInt '.' DecimalInt? Exponent?
              |  DecimalInt Exponent
              |  '.' DecimalInt Exponent?
Exponent     ::= ('e' | 'E') ('+' | '-')? DecimalDigit+
```
<!-- /xr-source -->

无唯一浮点上下文时，字面量类型为 `f64`（IEEE-754 双精度）；唯一的 `f32`/`f64` 上下文直接选择舍入精度，完整拼写和舍入合同见 §17.25。词法目标包含前导/尾随点号形式；当前 XIR 源码子集尚未准入这些形式，不能将转换核心的支持计为完整词法实现。

<!-- xr-source:example 002-1-lexical-structure-example-006 -->
```xray @check
var ratio = 3.14
var large = 1.0e10
var small = 2.5E-3
```
<!-- /xr-source -->

<!-- xr-source:example 002-1-lexical-structure-example-006-leading-dot -->
```xray @pending
var half = .5             // 等价 0.5
```
<!-- /xr-source -->

#### 1.6.3 时长字面量

<!-- xr-source:grammar 002-1-lexical-structure-grammar-04 -->
```ebnf
DurationLiteral ::= DecimalInt ('.' DecimalInt)? DurationUnit
DurationUnit    ::= 'ns' | 'us' | 'ms' | 's' | 'min' | 'h'
```
<!-- /xr-source -->

十进制数紧接单位，二者组成一个记号。单位依次表示纳秒、微秒、毫秒、秒、分钟和小时。下划线只能放在两个数字之间。允许小数，例如 `1.50s` 和 `0.00000000005min`。不允许指数或其他进制。多个单位相加要写出运算符，例如 `1h + 30min`。

字面量的类型始终是 `Duration`（§15.6）。值必须恰好是整数个纳秒，带符号范围是 `-9223372036854775808ns` 到 `9223372036854775807ns`。超出范围或需要舍入时编译报错。常量和参数默认值可以使用时长字面量，模式不能使用。

#### 1.6.4 布尔与 null 字面量

<!-- xr-source:example 002-1-lexical-structure-example-008 -->
```xray @check
var yes = true
var no = false
var nothing: string? = null
```
<!-- /xr-source -->

- `true` / `false`：类型 `bool`。
- `null`：类型 `null`（语义上是所有可空类型 `T?` 的零值）。

#### 1.6.5 字符串字面量

Xray 的 quoted literal 只使用双引号；单引号专用于 `rune`，反引号字符串不存在。literal prefix、escape mode 与 delimiter form 是正交维度；完整的统一规则见下文。

##### Inline escaped string（Q = 1）

<!-- xr-source:grammar 002-1-lexical-structure-grammar-05 -->
```ebnf
InlineEscapedString ::= '"' StrChar* '"'
StrChar ::= any character that is not a double quote, backslash, or newline
          | EscapeSeq
          | Interpolation
EscapeSeq ::= '\' ('"' | "'" | '\\' | 'n' | 't' | 'r' | '0'
                  | 'x' HexDigit{2}
                  | 'u' HexDigit{4}
                  | 'u{' HexDigit{1,6} '}')
Interpolation ::= '${' Expression '}'
```
<!-- /xr-source -->

- inline literal 不能跨物理行；需要换行时使用 escape 或 block form。
- 包含插值的字面量在 lexer 内部产出 `TK_TEMPLATE_STRING`；不含插值的产出 `TK_LITERAL_STRING`。
- `${...}` 内按表达式模式扫描：大括号按深度配对，内部字符串 / raw string / rune 字面量会被整体跳过，因此允许同种引号嵌套，例如 `"${m["k"]}"` 与 `"${"a}b"}"`。

<!-- xr-source:example 002-1-lexical-structure-example-009 -->
```xray @check
var name = "Ada"
var plain = "hello"
var greeting = "Hello, ${name}! ${1 + 2}"
var escaped = "tab\there\nnewline"
var chinese = "\u4F60\u597D"        // "你好"
var emoji = "\u{1F600}"
```
<!-- /xr-source -->

插值表达式可以继续包含嵌套插值；内层字符串中的 `}` 不会结束外层 `${...}`。

##### Inline raw string（`r` prefix，Q = 1）

<!-- xr-source:grammar 002-1-lexical-structure-grammar-06 -->
```ebnf
InlineRawString ::= 'r' '"' RawChar* '"'
RawChar ::= any character except double quote (including `\`, which is not processed)
```
<!-- /xr-source -->

- **不**处理任何转义（`\n`、`\t` 等保持原样）。
- 仍然支持 `${...}` 插值。
- 标识符 `r` 单独使用时仍为普通标识符（`TK_NAME`），仅当后紧接双引号才识别为原始字符串前缀。
- raw string 使用 `r"..."`；单引号只解析为 `rune`。

<!-- xr-source:example 002-1-lexical-structure-example-010 -->
```xray @check
var USER = "ada"
var file = r"C:\path\to\file"       // 字面量包含三个反斜杠
var home = r"C:\Users\${USER}"      // 反斜杠不转义，但 ${USER} 仍插值
```
<!-- /xr-source -->

##### 统一 prefix 与可变 quote delimiter

<!-- xr-source:grammar 002-1-lexical-structure-grammar-07 -->
```ebnf
QuotedLiteral ::= StringLiteral | FixedByteLiteral
LiteralPrefix ::= '' | 'r' | 'b' | 'br' | 'c' | 'cr'
InlineQuoted ::= '"' InlinePayload* '"' | '""'
BlockQuoted ::= QuoteRun ImmediateLineEnding BlockBody BlockClose
QuoteRun ::= '"'{Q}                         // Q >= 3
BlockClose ::= LineStart Indent SameQuoteRun (LineEnding | EOF)
```
<!-- /xr-source -->

- 无 prefix / `r` 产生合法 UTF-8 `string`；无 prefix 处理 escape，`r` 保留反斜杠原文。
- 已解码字符串在 AST 与后续值边界保存显式字节长度；末尾存储终止符不是内容边界，复制、相等、签名与格式化不得在内嵌 NUL 处截断。字段标识符和 C literal 仍遵守各自的无 NUL 限制。
- `b/br` 产生 `[u8; L]`；`c/cr` 产生 `[u8; L+1]` 并自动追加 NUL。`b/c` 处理 escape，`br/cr` 保留原始 bytes。
- `${...}` 只在无 prefix / `r` 中插值；在 `b/br/c/cr` 中永远是普通 payload bytes。
- 只接受无 prefix、`r`、`b`、`br`、`c`、`cr`；`rb/rc` 不是 alias。prefix 必须无空格紧接 quote run。
- `c/cr` 在 escape、换行规范化与 margin 移除后拒绝任何 interior NUL。

<!-- xr-source:example 002-1-lexical-structure-example-011 -->
```xray @check
var name = "Ada"
var greeting = "Hello, ${name}!"
var path = r"C:\path\${name}"       // 反斜杠原样，仍插值
var magic = b"\x89PNG"              // [u8; 4]，处理转义
var bin = br"${HOME}\bin"           // 原样字节；`${HOME}` 不插值
var symbol = c"puts"                // [u8; 5]，最后一项是追加的 NUL
var assets = cr"C:\assets"          // 原样的 C 字节，追加 NUL
```
<!-- /xr-source -->

一个双引号是 inline delimiter；两个连续双引号只表示当前 prefix family 的空 payload，不是 block opener：

<!-- xr-source:example 002-1-lexical-structure-example-012 -->
```xray @pending
var text = ""
var rawText = r""
var bytes = b""
var rawBytes = br""
var cText = c""
var rawCText = cr""
```
<!-- /xr-source -->

三个及以上连续双引号形成 block delimiter。opener 后必须立即是 LF 或 CRLF；closer 必须从自己的行开始，形状只能是“margin + 与 opener 完全相同数量的双引号 + 换行或 EOF”。closer 行不能有尾随空白、注释、逗号、分号或括号；后续 token 从下一行开始。

<!-- xr-source:example 002-1-lexical-structure-example-013 -->
```xray @check
const title = "Xray"
const HTML = r"""
<div class="card">
  ${title}
</div>
"""

const SCRIPT = br""""
echo ${HOME}
"""
""""
```
<!-- /xr-source -->

opener 后与 closer 前的结构性换行不进入结果值。正文 CRLF 统一为 LF。closer 前的 spaces/tabs 是 margin；每个非空正文行必须以完全相同的 byte prefix 开头，移除后才形成 payload。tabs 与 spaces 不按可视列等价。

只有形状完整匹配的独立 quote-only 行才结束 block；正文内普通 quote run 都是内容。若正文需要一条与当前 closer 冲突的行，作者或 formatter 增加 `Q`。formatter 保留 prefix 与 inline/block form，但会选择最小安全 `Q >= 3`。

插值表达式按表达式模式扫描并配对大括号；内部 quoted literal 与 rune literal 会被整体跳过，因此允许同种引号嵌套。fixed-byte family 不进入插值扫描器。

#### 1.6.6 `rune` 字面量

<!-- xr-source:grammar 002-1-lexical-structure-grammar-08 -->
```ebnf
CharLiteral ::= "'" CharBody "'"
CharBody ::= UnicodeScalar | EscapeSeq | '\u{' HexDigit{1,6} '}'
```
<!-- /xr-source -->

- `'a'` 的类型是 `rune`，表示一个 Unicode scalar value。
- 合法范围为 `U+0000..U+10FFFF`，排除 surrogate `U+D800..U+DFFF`。
- 字面量必须恰好包含一个 scalar；`''`、`'ab'`、`'🇨🇳'`、`'é'` 均编译失败。
- 支持 `'\n'`、`'\t'`、`'\r'`、`'\0'`、`'\''`、`'\\'`、`'\u{1F600}'` 等转义。
- rune 字面量不支持 `${...}` 插值。

<!-- xr-source:example 002-1-lexical-structure-example-014 -->
```xray @check
var a: rune = 'a'
var zh: rune = '中'
var smile: rune = '\u{1F600}'
```
<!-- /xr-source -->

##### 字符串插值

字符串模板使用普通双引号和 `${...}` 插值。

#### 1.6.7 正则字面量

<!-- xr-source:grammar 002-1-lexical-structure-grammar-09 -->
```ebnf
RegexLiteral ::= 're' (InlineQuoted | BlockQuoted)
```
<!-- /xr-source -->

<!-- xr-source:example 002-1-lexical-structure-example-015 -->
```xray @check
var letters = re"(?i)[a-z]+"
var decimal = re"\d+\.\d+"
```
<!-- /xr-source -->

- `re` 后面紧跟双引号时识别为正则字面量；其他位置的 `re` 是普通标识符。
- 内容是合法 UTF-8，按 raw 规则保留反斜杠，不解释字符串转义，也不进行 `${...}` 插值。inline / block 引号、物理换行及缩进裁剪规则与 §1.6.5 的 raw 引号形式相同。
- 标志写在正则内容内部：`(?i)` 忽略大小写、`(?m)` 多行、`(?s)` 允许点号匹配换行。字面量没有后缀标志；`g` 不是正则标志。全局匹配使用 `findAll` / `replaceAll`，首个匹配使用 `find` / `replace`。
- 字面量在编译期解析并编译，值是 `Regex`；无效模式产生编译错误，位置指向字面量内部出错的地方。只在运行时才知道的模式写 `Regex(text)`，见 §14.14。
- `/` 只有除法和 `/=` 复合赋值的操作符含义；注释仍使用 `//` 与 `/* ... */`。

### 1.7 操作符与 Token

完整 token 表（按类别）：

#### 1.7.1 标点

| Token | 用途 |
|--|--|
| `(` `)` | 分组、调用、参数列表 |
| `{` `}` | 块、Map 与带类型名的 struct 字面量 |
| `[` `]` | 数组字面量、索引 |
| `,` | 分隔符 |
| `.` | 成员访问 |
| `:` | 类型注解、map kv、ternary |
| `;` | for 循环分隔（其他位置可选） |
| `?` | 可空类型、ternary |
| `@` | 注解标记 (`@test`) |

#### 1.7.2 算术

`+` `-` `*` `/` `%`

#### 1.7.3 位运算

`&` `|` `^` `~` `<<` `>>`

#### 1.7.4 比较

`==` `!=` `<` `<=` `>` `>=`

- `==` `!=`：值相等；数值操作数必须具有相同类型，或仅需同符号整数加宽 / `f32 → f64`。整数字面量可直接取得另一操作数的数值类型。
- `<` 等：数字、字符串支持；其他类型不支持

#### 1.7.5 逻辑

`&&` `||` `!`

短路求值。

#### 1.7.6 赋值

`=` `+=` `-=` `*=` `/=` `%=` `&=` `|=` `^=` `<<=` `>>=`

#### 1.7.7 自增自减

`++` `--`

仅支持**语句级后缀**形式 `x++` / `x--`；前缀 `++x` / `--x`、以及表达式位置的 `x++` / `x--` 均编译报错。详见 §4.1。

#### 1.7.8 类型相关

| Token | 用途 |
|--|--|
| `?` | 可空类型 (`T?`)、ternary、可选链前缀 |
| `?.` | 可选链属性/方法 (`obj?.prop`, `obj?.method()`) |
| `?[` | 可选链索引 (`arr?[0]`) |
| `??` | 空值合并 (`a ?? b`) |
| `!` | 强制解包（后缀，`expr!`）/ 逻辑非（前缀） |
| `\|` | union 类型 (`i64 \| string`) / 位或 |
| `->` | 类型箭头：函数、方法及 fn lambda 的返回类型；函数类型写 `fn(T) -> R`，返回 unit 时省略箭头（`fn(T)`） |
| `=>` | 值箭头：箭头 lambda、`match` 与 `select` 分支；按最长匹配识别为一个 token |
| `...` | rest / spread |
| `..` | 半开范围 (`0..10`) |
| `..=` | 闭区间范围 (`0..=10`) |
| `is` | 运行时类型检查 |
| `as` | 类型转换 |

`!` 的歧义在 parser 阶段消解，由**行**而非空白决定：跟在同一行的表达式之后识别为强制解包；位于前缀位置（含行首）识别为逻辑非。空白不参与判定，`a !b` 与 `a! b` 都是"同一行两条语句"，一律要求 `;` 分隔。跨行的判定规则见 §1.2.1。

#### 1.7.9 集合字面量边界

Array 使用 `[` 与 `]`；Map 使用普通 `{` 与 `}`，不添加前缀 token；Set 使用普通具名构造。语句位置及值箭头后的 `{` 是块，Map 表达式的上下文规则见 §3.10。

<!-- xr-source:example 002-1-lexical-structure-example-016 -->
```xray @check
var empty_map: Map<string, i64> = {}
var primes = Set([2, 3, 5, 7])
```
<!-- /xr-source -->

#### 1.7.10 模式

| Token | 用途 |
|--|--|
| `_` | `match` 通配符 |

#### 1.7.11 操作符优先级

完整优先级表见 [§3.1](#31-优先级与结合性)。

---

## 2. 类型系统 (Type System)

> 类型语法与内置身份锚点：`src/frontend/parser/xparse_type.c`、`stdlib/prelude/builtin_symbols.def`。本章定义语言合同；既有运行时或 analyzer 的表示不是值语义合法性的来源。当前新 XIR 实现资格见 §17。

### 2.1 概述

Xray 是静态类型语言；每个表达式在编译期有确定类型。类型系统的核心特性：

1. **类型推断**：变量声明几乎不用写类型；分析器从初始值/上下文推导。
2. **Optional 层独立**：`T?` 是语言项 `Optional<T>` 的写法；每层保留独立的存在标签，不拆成含 null 的 union。
3. **Union 类型**：`A | B | ...`（最多 6 个成员）。
4. **泛型单态化**：泛型定义在构建期按具体类型特化，同时保留名义类型身份。
5. **名义类型与动态数据**：`class` / `struct` / `interface` 按名义身份兼容，interface 必须显式 implements；固定字段使用 struct，多字段返回也可使用无标签 tuple。动态键使用 Map，`JSON.Value` 是 schema-less 递归数据交换值域；JSON 标量按既有规则 widening，复合 typed value 通过 `JSON.value` 显式编码。
6. **最小类型身份**：`typeOf` / `typeName` / `is` / `as`；默认没有运行时 `Reflect` 模块。

### 2.2 类型分类

| 类别 | 示例 |
|--|--|
| Primitive | `i64`、`f64`、`bool`、`string`、`rune`、`()`（Unit，无返回值） |
| 精确整数 | `i8`、`i16`、`i32`、`i64`、`u8`..`u64` |
| 精确浮点 | `f32`、`f64` |
| 容器 | `Array<T>`、`Map<K,V>`、`Set<T>`、`Sender<T>` / `Receiver<T>` |
| 定长布局 | `[T; N]` |
| 借用视图 | `Slice<T>` / `MutSlice<T>`（共享只读 / 独占可写，不拥有元素，见 §2.4.2） |
| Prelude 特殊类型/命名空间 | `JSON`（含 `JSON.Value` / `JSON.Object`）、`Range`、`Regex`、`Atomic<T>`、`Path`、`Thread<T>`、`Os*` 同步类型 |
| 模块导出类型 | `DateTime`、`Logger`、`NetConn`、`NetListener`、`Plan`、`Mutex<T>` 等；必须从定义它们的模块显式 import |
| 错误处理 prelude | `TestFailure`（见 §12）、`TaskFailure<E>` / `TaskFailures<E>`（见 §10.7） |
| Nullable | `T?` |
| Union | `A \| B \| ...` |
| Tuple | `(T1, T2, ...)` |
| Function | `fn(T1, T2) -> R` / `fn(T1, T2) throws(E) -> R` |
| FFI / C ABI | `Ptr<T>`、`MutPtr<T>`、`CFn<fn(T) -> R>`、`usize`、`isize` |
| Class / Struct / Interface | 用户定义（nominal） |
| Enum | 用户定义（含 ADT enum，见 §5.6） |
| Type alias | `type Name = SomeType`、`type Name<T> = SomeType` |

内置登记表是实现投影，不是新 XIR 声明族的准入清单。`TaskResult<T, E>` 已按 native19 登记为下表四种终态。§2.2.2 的 `Never`、`Task<T, E>` 在本表中的完整投影仍待同步；下表中的既有 Task 参数不能覆盖这些语言规则。§2.4.2 规定的 `MutSlice` 尚未列入该表；完整视图注册与准入仍待对应声明族实现，不能把规范中的类型说明计作当前实现覆盖。

标准库声明的预声明类型名（例如 `Path`、`OsMutex`）只在类型位置免导入，并绑定到声明模块中那个真实导出的普通 class。同名用户声明仍按词法规则优先。构造、字段、方法及模块值的访问仍须具备对应模块权限；例如 `import path` 后通过 `path.Path(...)` 构造。只在签名或容器类型中使用 `Path` 不会导入或初始化 `path` 模块。登记名字不代表该声明族在当前执行载体上已完整实现，具体实现范围见 §17。

<!-- xr-builtin-registry:begin -->

#### 2.2.1 内置符号登记表

下表根据 `stdlib/prelude/builtin_symbols.def`、`stdlib/prelude/test_failure.xr` 和 `stdlib/prelude/task_failures.xr` 生成，列出无需 import 即可命名的符号。表外的大写名字必须来自 import 或用户声明。

**内置类型**

| 符号 | 构造 |
|--|--|
| `Array<T>` | prelude |
| `Atomic<T>` | prelude |
| `CFn<T>` | 解析器内建 |
| `Context` | prelude |
| `ContextKey<T>` | prelude |
| `CoroLocal<T>` | 解析器内建 |
| `Duration` | prelude |
| `EnumPayloadField<T>` | 解析器内建 |
| `EnumPayloads<T>` | 解析器内建 |
| `EnumVariant<T>` | 解析器内建 |
| `EnumVariants<T>` | 解析器内建 |
| `Iterator<T, E>` | prelude |
| `JSON.Decodable` | 解析器内建 |
| `JSON.Encodable` | 解析器内建 |
| `JSON.EncodeError` | 解析器内建 |
| `JSON.Object` | 解析器内建 |
| `JSON.ParseError` | 解析器内建 |
| `JSON.Path` | 解析器内建 |
| `JSON.UnknownFields` | 解析器内建 |
| `JSON.Value` | 解析器内建 |
| `JSON.WithRest<T>` | 解析器内建 |
| `Map<K, V>` | prelude |
| `MutPtr<T>` | 解析器内建 |
| `OsBarrier` | prelude |
| `OsCondvar` | prelude |
| `OsMutex` | prelude |
| `OsOnce` | prelude |
| `OsRwLock` | prelude |
| `Path` | prelude |
| `Ptr<T>` | 解析器内建 |
| `Range<T>` | prelude |
| `Receiver<T>` | 解析器内建 |
| `Sender<T>` | 解析器内建 |
| `Set<T>` | prelude |
| `Slice<T>` | prelude |
| `Task<T, E>` | 解析器内建 |
| `TaskFailure<E>` | prelude |
| `Thread<T>` | prelude |
| `Weak<T>` | prelude |

**内置 enum**

| 符号 | 变体 |
|--|--|
| `Ordering` | `Relaxed` \| `Acquire` \| `Release` \| `AcquireRelease` \| `SeqCst` |
| `Utf8Error` | `InvalidUtf8` |
| `Cancelled` | `Cancelled` |
| `Timeout` | `Timeout` |
| `NumberParseError` | `InvalidSyntax` \| `OutOfRange` |
| `StringSliceError` | `InvalidByteRange` |
| `CryptoError` | `InvalidLength` |
| `Recv<T>` | `Value` \| `Empty` \| `Timeout` \| `Closed` |
| `SendResult<T>` | `Sent` \| `Closed` |
| `TrySendResult<T>` | `Sent` \| `Closed` \| `Full` |
| `TaskResult<T, E>` | `Success` \| `Error` \| `Cancelled` |
| `TestFailure` | `Failed` |
| `TaskFailures<E>` | `Failed` |

**内置约束接口**

| 符号 |
|--|
| `Callable<T>` |
| `Closeable` |
| `Error` |
| `Hashable` |
| `Indexable<K, V>` |
| `Iterable<T>` |
| `Lengthable` |
| `Stringable` |

**内置约束谓词**

| 符号 |
|--|
| `AtomicBoolean` |
| `AtomicNumber` |
| `AtomicValue` |
| `Class` |
| `Comparable` |
| `Copyable` |
| `Equal` |
| `Integer` |

**故意不提供的名字**

| 符号 | 诊断提示（编译器原文） |
|--|--|
| `Self` | Xray has no 'Self' type; write the declaring type's own name, e.g. combine(other: Token) -> Token |
| `Box` | 'Box' is not a built-in type; indirect recursive data through a class node or a container slot such as Array<T> |

<!-- xr-builtin-registry:end -->

`Equal` 和 `Comparable` 是内置约束谓词。`Comparable` 包含 `Equal`。比较能力由操作数类型及其条件决定，详见 §3.3.3、§5.9 和 §9.2。

#### 2.2.2 `Never`、错误类型与 Task

`Never` 是没有值的底类型，也是流收窄中不可达类型的公开名字。它不是 `()`：Unit 有一个值，`Never` 没有任何值。`Never` 满足错误类型约束，`throws(Never)` 与不写 `throws` 等价；`Never | E` 等价于 `E`。不可达路径对类型合流不贡献可到达值。

`throws(E)` 中的 `E` 只能是错误枚举、受 `Error` 约束的泛型参数、擦除后的 `Error`、`Never` 或这些错误类型组成的 union；泛型参数可以参与 `E | IoErr` 这样的 union。`throws` 后面必须写出错误类型，`throws(Error)` 允许任意错误。错误类型随函数签名跨模块传递，不从被调用函数的实现体重新推导。

`go f(...)` 的类型是 `Task<T, E>`，其中 `T` 是返回类型，`E` 来自 `f` 的错误签名；第二个类型参数默认为 `Never`，因此 `Task<T>` 等价于 `Task<T, Never>`。Task 的结果仍须满足可复制与 Sendable 约束。`await task` 只传播 `E`；被等待的任务以取消结束时，等待方自身进入取消展开（§10.3）。取消展开不进入任何函数的错误签名。`TaskResult<T, E>` 有 `Success(T)`、`Error(E)`、`Cancelled` 三种结果；`poll()` 的未完成状态用 `TaskResult<T, E>?` 的 `null` 表示（§10.3）。上面的自动生成登记表反映现有实现登记，不能覆盖本节的语言类型合同。

### 2.3 基本类型

#### 2.3.1 整数类型

| 类型 | 范围 | 默认角色 |
|--|--|--|
| `i8` | `[-128, 127]` | — |
| `i16` | `[-32768, 32767]` | — |
| `i32` | `[-2³¹, 2³¹-1]` | — |
| `i64` | `[-2⁶³, 2⁶³-1]` | 默认整数类型 |
| `u8`..`u64` | 无符号对应 | — |

- 无唯一数值上下文的整数字面量默认 `i64`；有唯一整数上下文时直接取得该类型且必须落在其范围内（`var x: i8 = 200` 编译拒绝）。有唯一浮点上下文时也直接取得该浮点类型，但整数值必须能被它精确表示。
- 算术：二补码环绕语义（wrap on overflow），不区分 debug / release 构建。同类型整数运算保留该类型并按其宽度环绕（`u8 + u8 -> u8`）；同符号异宽整数使用唯一的较宽类型。不同符号、固定宽度与 `isize`/`usize`、整数与浮点之间不做隐式提升；移位结果取左操作数类型。
- 静态类型为 `u8`..`u64` 的值在 `print`、`string(x)`、模板字符串、字符串拼接和顺序比较中按无符号解释；例如静态 `u64` 的位型 `0xffff_ffff_ffff_ffff` 显示为 `18446744073709551615`，且大于 `0`。
- 整数除法向零截断，非零余数与被除数同号；除数为零报错。任一有符号整数类型的 `MIN / -1` 按其位宽环绕为 `MIN`，`MIN % -1` 为零。
- 全部定宽整数类型都有四组显式方法，参数与接收者同型：`wrapping*` 显式执行默认二补码环绕；`checked*` 在溢出时返回 `null`；`saturating*` 饱和到该类型的边界；`overflowing*` 返回环绕后的值和是否溢出。签名见 §14.1。
- **溢出检查**是构建设置，默认 `off`，不改变上面的语义。命令行 `--overflow-checks=off|report|panic` 用于 `xray run`、`xray build` 与 `xray test`，并优先于 `xray.toml` 顶层的 `overflow-checks`。`report` 在每个源码位置第一次溢出时向标准错误写一行，包括位置、运算、操作数和实际采用的结果，不改变计算结果、标准输出和退出码；`panic` 在第一处溢出以 `E0422` 结束，并报告同样的内容。标准库代码按同一设置检查。
- 溢出检查的范围是源码写出的运算及对应的复合赋值：`+`、`-`、`*`、取负和 `MIN / -1` 的数学结果超出结果类型；目标位宽小于源位宽的整数 `as` 放不下原值；`<<`、`>>` 的位数为负或不小于左操作数的位宽。左移把高位移出类型、同宽或加宽的 `as`，以及显式溢出方法不在检查范围内。模块级常量初始化式中的溢出在该模块初始化时报告。
- 已定型表达式不能通过赋值隐式窄化、改变符号或改变目标相关宽度；这些转换必须显式写 `as`。显式整数转换按目标位宽取模并以目标类型的二补码位型解释。
- 值的机器表示属于实现。精确整数静态类型保留位宽及有符号性，动态容器与各类型族的当前实现资格见 §17。

#### 2.3.2 浮点类型

| 类型 | 标准 |
|--|--|
| `f32` | IEEE-754 单精度 |
| `f64` | IEEE-754 双精度；默认浮点类型 |

字面量默认 `f64`。

浮点 `+ - * /` 每次在操作数的共同精度按 round-to-nearest, ties-to-even 舍入；`f32` 与 `f64` 混合时先无损加宽到 `f64`。保留次正规数并渐进下溢，溢出为带符号无穷大。除零遵循 IEEE 规则，不触发整数除零错误；算术 NaN 结果的符号和载荷不保证；转成位串、打印、哈希和原子比较等可观察边界统一 NaN。禁止隐式融合或重排操作。程序在默认浮点环境（round-to-nearest, ties-to-even，保留次正规数）下运行；嵌入入口负责保证该前提。执行器不主动改变舍入和 FTZ/DAZ 控制，硬件自然产生的 sticky 异常标志不保证保持；非默认舍入或 flush 模式不属于合法执行前提。浮点 `%` 与位运算不成立，已定型整数与浮点混合仍须显式转换。

运行 `f64` 值允许全部 binary64 payload，包括带符号/载荷的 quiet 和 signaling NaN；合法值的复制、保存、参数、返回及已准入容器保留精确位型。这个载体合同不把 NaN 改成普通相等值，也不改变 `f32` 高32位为零且只准正 canonical quiet NaN 的运行值规则。CONST_FLOAT 的 wire 编码仍只准 canonical NaN；四则、浮点转换和负号产生的 NaN 不保证符号或载荷，只在上述可观察边界统一为正 canonical quiet NaN；复制、参数、返回和 spill 的内部位型不得为此逐次改写。§17.24/§17.27 规定同一 VM/native/typed output 边界；不新增 raw-bit 字面量或编译器反射后门。

#### 2.3.3 `bool`

`true` / `false`，独立类型，与数值类型**不可隐式互转**（不能 `var x: i64 = true`，也不能 `var b: bool = 1`）。

**条件表达式规则**（`if` / `while` / `for` 条件 / 三元 `?:` / `match` 守卫）：

| 条件类型 | 是否允许 | 语义 |
|---|---|---|
| `bool` | 允许 | 直接布尔判断 |
| `T?` 且 `T != bool` | 编译错误 | 显式写 `value != null` 检查存在性 |
| `bool?` | 编译错误 | 三态歧义；写 `flag == true` / `flag != null` / `flag ?? false` |
| `i64` / `f64` / `string` / `rune` / 集合 / 对象 | 编译错误 | 必须写显式比较，如 `n != 0`、`len(s) != 0` |

`&&` / `||` / `!` 的操作数必须是 `bool`；不要把 `T?` 直接放进 `&&` / `||`。

<!-- xr-source:example types-explicit-conditions -->
```xray @check
struct User { name: string }

fn show(user: User?, flag: bool?, s: string) {
    var ok = true
    if (ok) { }

    if (user != null) {      // 显式存在性检查
        print(user.name)     // 此分支 user 窄化为 User
    }

    if (flag == true) { }    // OK
    if (flag != null) { }    // OK
    // if (flag) { }         // 编译错误：裸 bool? 不能作条件

    if (len(s) != 0) { }     // OK
    // if (s) { }            // 编译错误
}
```
<!-- /xr-source -->

#### 2.3.4 `string`

不可变且始终合法的 UTF-8 字符串。`len(s)` 以 O(1) 返回 Unicode scalar 数量，`len(s.bytes())` 以 O(1) 返回 UTF-8 byte 数量。默认迭代元素是 `rune`；整数下标与 slice operator 均不适用于 string，显式访问见 §14.5。

字符串跨任务保留逻辑值副本，遵循 §16.2 和 §16.3.1 的 Sendable 与发布规则。当前实现资格见 §17。

#### 2.3.5 `rune`

`rune` 表示一个 Unicode scalar value（有效范围 `U+0000..U+10FFFF`，排除 surrogate 区间 `U+D800..U+DFFF`）。它是独立的原始类型，**不是**数值类型，也**不是** `u32` 的别名。

<!-- xr-source:example 003-2-type-system-example-002 -->
```xray @run
var a: rune = 'a'
var zh = '中'
var smile = '\u{1F600}'
print(typeName(a))        // rune
print(smile.toUInt32())   // 128512
```
```output
rune
128512
```
<!-- /xr-source -->

- rune 字面量必须恰好包含一个 Unicode scalar；空字面量、多 scalar 字面量和 surrogate 字面量都是编译错误。
- `rune` 不参与算术、位运算或窄整数赋值：`'a' + 1`、`var n: u32 = 'a'` 都会在分析期拒绝。
- 显式转换：`i64(c)` 得到 scalar code point；`rune(n)` 接受一个 i64 并验证 scalar 合法性；`string(c)` / `c.toString()` 得到拥有式单 scalar 字符串，U+0000 保留为一个 NUL 字节。
- `rune(n)` 的实参只求值一次；负数、超过 0x10FFFF 或 surrogate 触发范围 panic E0422，在故障点终止进程。转换不引入普通 Error 效果或挂起；失败不发布结果、不改变目标 place，已完成的实参副作用不回滚。非法字面量在编译期拒绝。
- rune 默认值为 U+0000。码点排序使用显式 `i64(c)` 或 `c.toUInt32()` 后的数值比较；不定义 rune 直接关系运算。
- 常用方法见 §14.4.1。

#### 2.3.6 Unit `()`（无返回值）

xray 用 **0-元组 `()`** 表示"无返回值"（Unit 类型）：

<!-- xr-source:example 003-2-type-system-example-003 -->
```xray @check
fn log(msg: string) -> () { print(msg) }   // 显式 Unit 返回
fn ping() { print("pong") }                  // 省略返回类型 = ()
var r: () = log("hi")                        // 允许；r 是 Unit 值
```
<!-- /xr-source -->

- 一个函数省略返回类型等同于 `-> ()`。
- `void` 不是类型名：写 `fn f() -> void` 会被拒绝（`E0804`）；无返回值使用 `-> ()` 或省略返回类型。

#### 2.3.7 FFI 标量与 C ABI 边界类型

xray 的 C FFI 使用一组显式边界类型，避免把普通 xray 对象隐式解释成 C 数据。

**状态：部分实现。** 编译器还会拒绝 `usize`、`isize`，以及 `T` 不是 `u8` 的 `Ptr<T>` 和 `MutPtr<T>`。外部函数目前只接受 `i64`，所以下列类型都还不能传给 C（§5.2.9）。

| 类型 | C ABI 含义 | 备注 |
|--|--|--|
| `usize` | `size_t` | 宽度由编译目标决定；不得按宿主机 `u64` 代用 |
| `isize` | `ptrdiff_t` / 平台有符号宽度 | 宽度由编译目标决定；不得按宿主机 `i64` 代用 |
| `Ptr<T>` | `const void *` 边界值 | 只读裸指针；`T` 用于 xray 端解引用/索引宽度 |
| `MutPtr<T>` | `void *` 边界值 | 可写裸指针；可传给需要 `Ptr<T>` 的位置 |
| `CFn<fn(A, B) -> R>` | C ABI 函数指针 | 用于把 xray 函数作为 C 回调传入 `extern "C"` 函数 |

裸指针值可以安全地保存、传递、比较和用 `offset(i)` 做按元素宽度缩放的指针偏移；真正读写外部内存必须写在 `unsafe { }` 内：

<!-- xr-source:example 003-2-type-system-example-004 -->
```xray @fragment
unsafe extern "C" {
    fn malloc(n: usize) -> MutPtr<u8>
    fn free(p: MutPtr<u8>)
}

var p = unsafe { malloc(4) }
unsafe {
    p[0] = 42
    print(p.deref())
    free(p)
}
```
<!-- /xr-source -->

`Ptr<T>` 只能读取，写入必须使用 `MutPtr<T>`；`unsafe` 不会绕过这个类型规则。裸指针访问不做空指针或边界检查，调用方必须保证地址、生命周期、对齐和别名规则正确。按地址读写内存的函数用 `unsafe fn` 声明（§5.2），把这份责任写在调用处，例如 `unsafe { mem.copy(dst, src, count) }`。

`usize` / `isize` 在 FFI 调用、指针读写、manifest 绑定的 C layout 和生成 C 中使用同一份目标 ABI 标量描述。VM、AOT 与布局 introspection 必须采用编译目标的宽度和对齐；交叉编译时不得读取构建宿主机的 `sizeof(size_t)` 作为语义。

`CFn<fn(...) -> ...>` 不是普通 xray 闭包类型。它的值只能是模块级、非捕获、签名精确匹配的 xray 函数；捕获闭包、匿名函数和 extern 函数本身不能作为 `CFn` 实参。

### 2.4 复合类型

#### 2.4.1 `Array<T>`

`Array<T>` 是有序、可增长的值类型。赋值、保存参数和返回值保留独立的逻辑副本；实现可以共享元素存储，但经一个可写绑定修改或追加元素不得改变其他逻辑副本。复制沿值语义部分递归，在 class 或同步身份处只复制引用，不复制或冻结所引用的对象。方法见 §14.7，所有权规则见 §2.14。

<!-- xr-source:example types-array -->
```xray @check
var a: Array<i64> = [1, 2, 3]
var b = a                        // b 是逻辑副本
b[0] = 9                         // a[0] 仍为 1
var c: Array<string> = []         // 显式空数组
```
<!-- /xr-source -->

`T` 必须在编译期确定，且可复制、可保存；借用视图和不可复制资源不能作为普通 Array 元素。空 `[]` 需要类型上下文，无上下文时是编译错误：`Empty array '[]' requires a type annotation`。没有初值的 Array 变量从空数组开始（§5.1.1）。

读出元素产生类型为 `T` 的逻辑副本；写入按 `T` 检查，只采用该类型已允许的赋值转换。`Array<T>` 不变：元素可转换不意味着整个数组可隐式转换，例如 `Array<i8>` 不能整体隐式转换为 `Array<i64>`。`Array<rune>` 保留 `rune` 身份，读写均按 `rune` 检查。

容器本身只要求存储所需能力，不要求所有 `T` 都可比较、排序、哈希或字符串化。条件方法的约束必须由相应声明明确给出；具体实例恰好提供某成员不能补足普通泛型定义处的约束。

本节规定语言合同，不表示所有 Array 方法、聚合元素或借用视图已获新 XIR 源入口准入；当前实现资格见 §17。未准入的声明族必须明确拒绝。

#### 2.4.1.1 定长数组 `[T; N]`

`[T; N]` 是定长布局数组类型，表示 `N` 个 `T` 元素。`N` 是类型的一部分，必须能在分析期求值为正的编译期整数表达式；当前支持整数字面量、`const` 整数标识符、括号、一元 `-`/`~`，整数算术/位运算，以及显式 `comptime` 产生的封闭整数。当前后端编码上限为 65535 个元素。

定长数组的语言合同允许 inline struct 字段、局部变量及递归组合的元素类型。

完整类型及操作族的当前实现资格见 §17。

有目标类型的数组字面量初始化 `[T; N]` 时必须 exact-length；重复初始化 `[value; N]` 的 `N` 同样是正的编译期整数表达式，并且必须和目标类型长度一致。无上下文的普通数组字面量仍推断为动态 `Array<T>`；无上下文的 `[value; N]` 推断为 `[T; N]`。

定长数组支持 `len(array)`、索引读取、可写 place 上的索引写入和 `ref` 参数传递。借用视图按 §2.4.2 区分共享 `Slice<T>` 与独占 `MutSlice<T>`。

完整类型及操作族的当前实现资格见 §17。

`[T; N]` 与 `Array<T>` 语义不同：

- `[T; N]`：定长、值语义、固定布局，适合 struct inline 字段、局部小缓冲、FFI/freestanding 数据。
- `Array<T>`：动态长度、可增长的值类型；元素存储可在堆上共享并按需分离。
- `Slice<T>` / `MutSlice<T>`：借用连续存储的共享 / 独占视图，不拥有元素（见 §2.4.2）。

旧的 `[N]T` 语法不属于 Xray 语言。

#### 2.4.2 `Slice<T>` / `MutSlice<T>`

`Slice<T>` 是共享只读借用，`MutSlice<T>` 是独占可写借用。它们描述另一个值拥有的连续元素存储，自身不拥有元素；借用始终依附可证明的 owner 和访问权限。以下规则定义视图合同，不表示新 XIR 源入口已经支持视图声明族；其完整准入与验证见 §17。

##### 构造与访问

切片使用显式目标视图类型。`array[start:end]` 或 `fixedArray[start:end]` 可形成共享视图；形成 `MutSlice<T>` 还要求 owner 是独占可写 place，并在视图产生前完成必要的 COW 分离。字符串字节视图 `str.bytes()` 是 `Slice<u8>`，不能用于修改字符串。

`len(view)` 读取长度，`view[i]` 读取元素；只有 `MutSlice<T>` 允许 `view[i] = value`，写入对应 owner 的逻辑值。除字节视图的整数读写方法（§14.6.1）外，视图不提供成员方法，也没有 `.length`。从 `const` owner 派生的视图只能只读；类型位置不接受 `const T`；只读视图使用 `Slice<T>`，可写视图使用 `MutSlice<T>`。

owner 必须是可证明存活的具名局部 place、参数或 receiver 字段路径，以及由它们经字段、下标或 `!` 到达的位置，不能借用临时值。嵌套投影保护所属根及必要路径。两个下标或键不证明两个元素不同，因此一个元素被借用时，同一数组的其他元素也不能修改。

路径经过 class 对象时，借用从离数组最近的对象起算，并在存活期间保活该对象；读取该对象所经过的绑定、元素或字段此后可以改变。冲突在编译期判断：当前函数经任何可能是同一对象的路径访问被借用的字段都被拒绝（`E0382`），访问不同字段互不冲突。被调用的代码按类型判断：它收到的值、使用的模块变量或函数值持有的对象，类型上能到达该字段所属 class 的对象，就算可能改动它。`open` class 可能在别的文件里扩展，总算能到达；发布后不变的字段和由锁保护的字段不会冲突。运行时不比较两个对象是否相同。

`MutSlice<T>` 赋值转移借用，普通调用暂时重借用。`MutSlice<T>` 到 `Slice<T>` 是共享重借用；派生的只读视图存活期间，原可写视图不能写入。子切片也必须遵守同一借用权限。

<!-- xr-source:example types-slice -->
```xray @run
fn main() {
    var arr: Array<i64> = [10, 20, 30, 40]
    var view: Slice<i64> = arr[1:3]
    print(view[0])                         // 20；view 的最后一次使用
    var writable: MutSlice<i64> = arr[1:3]
    writable[1] = 31                       // writable 的最后一次使用
    print(arr[2])                          // 31
    var owned: Array<i64> = copy arr[1:3] // 物化拥有式副本
    arr.push(50)                           // 没有存活借用
    print(len(owned))                      // 2
}

main()
```
```output
20
31
2
```
<!-- /xr-source -->

##### 借用规则

设视图 `v` 借用 owner `o`。借用存活期按最后一次使用而非词法块末尾判定：

1. `Slice<T>` 存活期间不得修改 `o`，包括元素写入；不能因为一次写入可能不改变物理地址就放行。
2. `MutSlice<T>` 存活期间不得经 owner 或其他路径读取、写入或复制 `o`。只有当前独占视图及合法重借用可访问该存储。
3. 重新绑定、销毁、消费或其他使借用失效的操作被拒绝（`E0382`）。操作效应必须反映 COW 分离与重定位；不得把 Array 元素替换一概标为地址稳定。
4. 视图仅可用于局部、参数、返回及 tuple / Optional 包装；包装继承全部借用限制。视图不得进入普通集合、用户聚合、模块存储或 `go` 等跨执行边界，不得借 `as` 擦除限制（`E0383`）。
5. 被普通闭包以共享 cell 捕获的变量可以产生视图；视图存活期间不得运行会改动该变量的闭包（`E0382`）。捕获视图的闭包可以立即调用；跨参数传递要求显式、已冻结的借用调用合同，保证不保存、不返回且调用结束前完成。被调方实现推断不能代替该公开合同，也不因闭包字面量写在实参位置就认定不逃逸。
6. 根在当前帧内的借用可以跨挂起，但须始终保活 owner 并维持访问权限；帧地址稳定不能代替这些证明。根不在当前帧时（class 字段、模块变量、被闭包以共享 cell 捕获的变量，以及经它们到达的元素与字段），借用存活期间不得经过可能挂起的调用或 `await`，也不得把这类位置的 `ref` 或视图传给可能挂起的函数。生成器首版不得保存借用参数。

完整类型及操作族的当前实现资格见 §17。

##### 跨函数：返回来源合同

返回视图的来源首版只由签名确定。先看参数：视图参数与 `ref` 参数是候选，恰有一个时它就是来源，多于一个时拒绝（`E0384`）。没有参数候选时，receiver 是来源：只读 receiver 可作 `Slice` 的来源，`ref` receiver 可作 `Slice` 与 `MutSlice` 的来源；也没有 receiver 时拒绝（`E0384`）。即使函数体始终返回某一个参数，也不从函数体推导来源；不得从函数体或静态存储特例推导跨模块来源。返回局部值的视图同样非法。

<!-- xr-source:example types-returned-view -->
```xray @run
class Log {
    lines: Array<i64> = [4, 5, 6]
    recent() -> Slice<i64> { return this.lines[1:] }   // 借自接收者
}

fn head(xs: Slice<i64>, count: i64) -> Slice<i64> { return xs[0:count] }   // 借自 xs
fn grown(xs: ref Array<i64>) -> Slice<i64> {                                // 借自 xs
    xs.push(9)
    return xs[1:]
}

fn main() {
    var values = [1, 2, 3]
    const log = Log()
    print(head(log.recent(), 1)[0])
    const view = grown(ref values)
    print(view[0], len(view))      // view 的最后一次使用
    values.push(10)                // 此后 values 可以改变
    print(len(values))
}

main()
```
```output
5
2 3
5
```
<!-- /xr-source -->

tuple / Optional 中的每个返回视图都依附该唯一候选，并单独验证可写性；可写返回不能来自只读候选。返回两个 `MutSlice` 还要求显式的不重叠构造合同，普通用户函数不能只凭下标算式建立该保证。

完整类型及操作族的当前实现资格见 §17。

##### 物化拥有式副本

`copy view` 将借用数据物化为 `Array<T>`，其元素遵循 §2.14 的逻辑复制与身份边界；class 元素仍引用同一个对象。结果不再借用原 owner。`copy` 是前缀表达式，不是函数调用；对稳定 Array 位置的范围投影可直接物化。物化先取得独立数据，再结束临时借用，不使显式复制成为普通 Array 赋值的前置条件。

`ref` 参数和 `Ptr<T>` / `MutPtr<T>` 同样必须满足来源、权限、存活与不逃逸要求。相关诊断为 `E0382`（存活借用冲突）、`E0383`（借用逃逸）、`E0384`（来源不稳定或不唯一）；`unsafe` 不放宽这些要求。

#### 2.4.3 `Map<K, V>`

保持插入顺序的哈希字典。字面量写 `{key: value}`，键是任意表达式；裸标识符取其绑定的值。字符串键必须加引号。空 `{}` 需要 `Map<K, V>` 或 `JSON.Object` 上下文；语句开头及 `=>` 后的 `{` 是块（§3.10）。

<!-- xr-source:example types-map -->
```xray @check
var m: Map<string, i64> = {"a": 1, "b": 2}
var m2 = {"a": 1, "b": 2}
var empty: Map<string, i64> = {}
m["c"] = 3
var v = m["a"]
var maybe = m.get("missing")
```
<!-- /xr-source -->

没有类型上下文时，全部键须取得同一类型 K，全部值须取得同一类型 V；不自动推为联合类型。两个显式项的键不得在键等价关系下相同；静态可确定的重复报 E0325，其余重复在构造时 panic E0434。Map 展开按书写顺序覆盖，只有两个显式项之间做重复检查（§3.10）。

| 写法 | 类型 |
|---|---|
| `{"a": 1}` | `Map<string, i64>` |
| `{}`（带上下文） | 上下文中的 Map 类型 |
| `[1, 2]` | `Array<i64>` |
| `Set([1, 2])` | `Set<i64>` |
| `Point{x: 1, y: 2}` | 名义 struct `Point` |

键必须满足现行 `Hashable` 与键等价关系（§9.2）；本任务不改变这些能力、数值转换或用户类型的显式实现规则。字面量键和值按书写顺序、先键后值各求值一次。

#### 2.4.4 `Set<T>`

去重集合，使用 `Set([...])` 构造；空集合写 `Set<T>()`，或在类型上下文中写 `Set()`。元素沿用既有键等价关系。`#[]` 不属于语言语法。

<!-- xr-source:example types-set -->
```xray @check
var s: Set<i64> = Set([1, 2, 3])
var empty = Set<i64>()
```
<!-- /xr-source -->

#### 2.4.5 `Sender<T>` / `Receiver<T>`

协程间通信的发送端和接收端见 §10.5。端点使用稳定 `const` 绑定；其同步内部可变能力来自受审计 registry（见 §10.5）。

<!-- xr-source:example types-channel -->
```xray @check
const (tx, rx) = Channel<i64>(10)
```
<!-- /xr-source -->

#### 2.4.6 `Array<u8>`

类型化字节缓冲。语义等价 `Array<u8>`，但底层是连续内存。

<!-- xr-source:example 003-2-type-system-example-010 -->
```xray @check
var buf = Array<u8>(1024)
var init = Array<u8>([72, 101, 108, 108, 111])
```
<!-- /xr-source -->

#### 2.4.7 固定字段数据与 JSON 值域

固定字段数据声明为名义 `struct` 或 `class`；多字段返回值也可以使用无标签 tuple。语言没有匿名结构对象、对象形状类型、结构化身份或宽度约束。`type X = {...}` 与 `T: { field: Type }` 不属于类型语法。interface 必须显式 `implements`。

`JSON.Object` 是 `Map<string, JSON.Value>` 的纯别名，使用相同的 `{key: value}` 字面量；`JSON` 是 prelude 命名空间。固定字段的类型化 JSON 解码目标使用 struct。`JSON.value` / `JSON.stringify` 仍要求 `JSON.Encodable`，不是任意值的隐式编码。

<!-- xr-source:example types-json-object -->
```xray @check
struct User {
    name: string
    age: i64
}
var user = User{name: "Alice", age: 30}
var data: JSON.Object = {"name": "Alice", "age": 30}
data["traceId"] = "req-1"
```
<!-- /xr-source -->

| 类型 | 身份与字段 | 用途 |
|---|---|---|
| `struct` | 名义身份、声明的字段、值语义，可声明方法 | 固定字段、数学数据、FFI 聚合 |
| `class` | 名义身份、声明的字段、引用语义，可继承 | 身份、封装与引用关系 |
| tuple | 无标签、按位置访问 | 小型多值返回 |
| `Map` / `JSON.Object` | 运行期键、Map API，不提供字段访问 | 动态数据与 JSON object |

Map 的裸标识符键是变量值，不能把 `{name: value}` 当作命名字段构造。Map 不支持 `.name` 字段访问。需要固定字段时写 `User{name: value, age: 30}`；需要命名调用参数时写 `request(url: value)`（§5.2.2）。

#### 2.4.9 `Range<T>`

`Range<T>` 表示整数区间，由 `a..b` 或 `a..=b` 产生。`T` 是八种定宽整数之一，由两端决定（§3.9）：

- `a..b` 是半开区间 `[a, b)`，不包含终点 `b`。
- `a..=b` 是闭区间 `[a, b]`，包含终点 `b`。

<!-- xr-source:example types-range -->
```xray @run
var halfOpen = 1..4       // 1, 2, 3
var inclusive = 1..=4     // 1, 2, 3, 4

print(len(halfOpen))              // 3
print(inclusive.contains(4))      // true
print(inclusive.toArray())        // [1, 2, 3, 4]

for (i in 3..=5) {
    print(i)
}
```
```output
3
true
[1, 2, 3, 4]
3
4
5
```
<!-- /xr-source -->

范围可用于 `for-in`、`match` 范围模式以及集合查询。完整表达式语义见 §3.9，成员见 §14.12。

#### 2.4.10 `DateTime` / `Regex`

`Regex` 是 prelude 类型。`DateTime` 不是 prelude 名字，必须通过 `import { DateTime } from datetime`（或其它显式 import）进入当前作用域。成员索引见 §14。

### 2.5 可空类型

`T?` 是语言项 `Optional<T>` 的写法，具有“缺席”和“有值且载荷为准确 T”两个状态。这里的 None / Some(T) 是语义状态名称；显式构造和匹配这些状态的具体源码拼写尚未冻结，本节不新增 `Some(...)` / `None` 内建名字或调用语法。

`T??` 保留两层 `Optional<Optional<T>>`，不规范化为 `T?`。外层 None、外层 Some(inner None) 和外层 Some(inner Some(value)) 是三个不同状态；泛型代换必须保留每一层。`T | null` 只在语法层改写为 `T?`，`A | B | null` 改写为 `(A | B)?`；`null` 不进入 union 成员集合。已有 Optional 成员不被拆开或展平。

赋值和普通调用先尝试准确类型匹配；准确匹配不增加包装层。只有源类型准确为目标 `T?` 的元素类型 T 时，才允许一次 T→T? widening。即使 T 本身是 Optional，该转换也只增加外层一层并保留内层状态。裸 `null` 在准确的 Optional 期望类型下构造最外层 None，不从嵌套层数猜测内层状态；无期望类型的 `null` 不自动发明一个 Optional 类型。

`x == null` / `x != null` 只检查本次 Optional 操作数的最外层存在标签，元素不需要 Equal；`x!` 只解包一层，外层 None 产生 null-unwrap panic；`x ?? d` 只处理外层，只有该层缺席才求值 d。可选访问为本次结果增加一层 Optional，不隐式展平结果已有的 Optional。流敏感收窄的主体与传播仍由 §2.13 负责；同 binding 的嵌套读取 provenance 与显式认领遵守下方规则。

#### 嵌套 Optional 的读取与显式消费

绑定的声明存储类型 D 不变。对 §2.13 N-1 允许的同一 binding，流事实记录已经证明为 Some 的连续外层前缀 p；本次正常读取消费这 p 层，产生准确读取类型 R，并为本表达式记录尚可由显式消费认领的层数 q=p。每层取得准确的拥有式载荷，不把 inner None 当作 outer None。

`!` 先认领一层 q：q>0 时只令 q减一并返回已经读取的值，不再解包，也不反向重新包装为声明中间类型。q=0 时，当前值仍为 Optional 才实际解包一层；None 产生原 null-unwrap panic，当前非 Optional 保持恒等行为。`??` 同样先认领一层 q：q>0 时不执行 default，结果类型保持 R；q=0 时才检查当前值最外层并按缺席分支处理。合法的外部 expected 转换是独立转换合同，不能拿包装伪造收窄的显式认领。

| 声明 D／已知 p | 裸读取 R | 第一个 `!` 后 | 第二个 `!` 后 |
|---|---|---|---|
| i64??／0 | i64?? | i64? | i64 |
| i64??／1 | i64? | i64? | i64 |
| i64??／2 | i64 | i64 | i64 |
| i64???／2 | i64? | i64? | i64? |

因此，已知 outer Some 的 Some(None) 在 `x!` 后仍为 inner None，`x!!` 才 panic；最后一行的第三个 `!` 才实际消费第三层。括号透传同一读取计划，`(x!)!` 接续 child 已减的 q，不重新恢复额度。另一个独立的 `x!` 有自己的正常读取与 q。赋给新 binding、实参传递、函数返回/call 结果、算术、构造、类型转换与 phi 不传播原 binding 的 q；接收 binding 只能建立自己的声明/流事实。工厂结果不获 binding 事实，`factory()!!` 求值工厂恰一次，再逐层消费。

null 测试始终观察本次 R 的最外层；同一 binding 的第一次测试证明 D 的第一层，进入 Some 分支后第二次测试才证明下一层。事实携带 binding、D、被检查层及 binding mutation generation，不是单个“非空”布尔值。ref/赋值改变generation后，较早Some证据不能在短路true分支重新加入，必须以当前generation检查。短路右侧在左侧事实下检查；join 只保两路径共有的连续前缀 min，赋值/ref/闭包/loop 失效仍遵守 N-11。字段、索引、call 不因此取得简单绑定事实，None 方向不升级被检查层为 Some。读取类型、查询及发射共用同一次检查的计划，不能从最后 IR opcode 猜事实、再次推断或再次执行 operand。

对未认领的 Optional<E>，`??` 无 expected 时首先选择准确 E；default 为 null 且 E 已是 Optional 时仍选择 E，E 非 Optional 时才选择 Optional<E>。显式 expected 准确为 Optional<E> 时，按原准确转换允许一次包装；Some 分支保留/包装 E 一次，None 分支形成准确 expected 的 outer None。例如 Some(None):i64?? 的无 expected `x ?? null` 得 i64? 的 None，准确 expected i64?? 时得 Some(None)。对 q>0 的 `??`，检查对应已认领声明层的 default 合同而结果仍 R；不恢复 D 的中间层。

惰性只限制运行时求值。default 即使在已证明不可达的分支也必须由同一 Built→Checked→特化复验管线完整检查类型、可见性、构造权限、泛型约束和效应；不得以收窄早返回或 discarded 标记跳过非法 body。default 的实际副作用只在需要的缺席分支发生。本规则不新增 Some/None 源码拼写，不改变 N-4 的原形态表/例子，也不代表本 Source 切片已有执行资格。

这是语言合同；各 Source／VM／native 声明族的实际执行资格与未完成表面见 §17，具体测试与剩余门由同批实现记录说明。

<!-- xr-source:example types-nullable -->
```xray @error=E0352
var x: i64? = null      // OK
var y: i64? = 42        // OK
var z: i64 = null       // error: null 不是 i64
```
<!-- /xr-source -->

`JSON.Value` 的值域本身包含 JSON null，但 `JSON.Value?` 是另一个独立的外层 Optional，因此是合法类型。它区分外层缺席和有值且载荷为 JSON null；`JSON.Value | null` 只在语法层改写为同一个外层 Optional，不因 JSON 值域已有 null 而拒绝。解析失败使用 typed error enum 通过 `throw`/`catch` 值返回通道传播；若失败必须作为普通数据保存或返回，则使用领域 ADT 或含显式状态字段的 struct。不要引入全局 `Result<T,E>`。

**可空原始类型一等公民**：`i64?` / `f64?` / `bool?` 与其它 `T?` 一样是合法类型，泛型与容器会自然产生它们（如 `Map<string, bool>.get(k) -> bool?`、`fn find<T>(...) -> T?` 在 `T = bool` 时）。它们以 tagged 表示承载 `null`，因此 `null` 值在 `print` / `string()` / 字符串拼接中统一显示为 `"null"`（不是底层数值 `0`），VM 与 AOT 一致。

> `bool?` 是三态（`true` / `false` / `null`）。它合法，但**不能直接作条件**（裸 `if (b)` where `b: bool?` 是编译错误，见 §5 / 任务 128）；需显式写 `b == true` / `b != null` / `b ?? false`。

#### 解包

<!-- xr-source:example 003-2-type-system-example-014 -->
```xray @check
struct Address { city: string }
struct User { address: Address }

fn unwrap(x: i64?, user: User?) {
    // 1. 空合并
    var v = x ?? 0

    // 2. 可选链（整链短路，结果可空）
    var city = user?.address.city

    // 3. 强制解包
    var w: i64 = x!           // 若 x 为 null，运行时 panic NullError

    // 4. 流敏感收窄（完整规则见 §2.13）
    if (x != null) {
        print(x + 1)          // 此分支内 x 已收窄为 i64
    }
}
```
<!-- /xr-source -->

<!-- xr-source:example 003-2-type-system-example-014-is -->
```xray @pending
fn show(x: i64?) {
    if (x is i64) {
        print(x + 1)          // `is` 同样把 x 收窄为 i64
    }
}
```
<!-- /xr-source -->

### 2.6 Union 类型

<!-- xr-source:example types-union-basic -->
```xray @check
var v: i64 | string = 42
v = "hello"             // OK
```
<!-- /xr-source -->

匿名 union `A | B` 是编译器生成的 enum：类型本身没有名字，每个成员对应一个单字段变体，底层与具名 enum 共用同一种带 tag 的和类型表示。

**类型身份与显示**
- 成员按类型身份排成规范顺序，与书写顺序无关；成员集合相同即同一类型，跨模块与预编译标准库一致。诊断、`typeName`、IDE 与文档中显示为 `A | B`，成员按规范顺序列出。
- `T | T` 规范化为 `T`；`T | null` 规范化为 `T?`，`A | B | null` 规范化为 `(A | B)?`；`null` 不进入成员集合，已有 Optional 成员不被拆开或展平。

**成员**
- 成员数不设上限；同一数值族可以有多个成员，`i16 | i32`、`f32 | f64` 合法，tag 区分同族成员。
- 成员可以是任意值类型；可保存性沿用普通值的规则，借用视图不能作为成员。成员不得含类型参数：泛型函数、泛型类型的字段与签名中写 `T | U` 是编译错误，泛型代码改用具名 enum（E0399）。
- 互为子类型的成员一律拒绝，包括 Class 与它实现的接口；报错提示改写为父类型（E0352）。Optional 作为成员时保持为一个成员：`i64? | string` 的成员是 `Optional<i64>` 与 `string`，不拆成 `i64 | string | null`，也不规范化为 `(i64 | string)?`。

实现状态（不是语言规则）：标量、`string`、Class 身份、struct、tuple、enum、`Array`、`Map`、`Set` 与 Optional 成员在寄存器 VM 和原生上都能执行。可调用值、Cell、Atomic、Task、Channel、迭代器、指针与定长数组成员仍按 E0352 拒绝。非 Class 联合还不能作为模块级变量保存。

处理 union 值需用 `match` 或 `is` 窄化：

<!-- xr-source:example 003-2-type-system-example-016 -->
```xray @check
fn show(v: i64 | string) {
    match (v) {
        is i64    => print("i64: ${v}"),
        is string => print("str: ${v}"),
    }
}
```
<!-- /xr-source -->

**自动包装**只发生在目标类型是 union 的位置（变量声明、赋值、实参、返回值、字段初始化），规则是确定的，与成员书写顺序无关：

- 值的静态类型与某个成员**完全一致** → 包装为该成员。
- 数值字面量没有固定类型：整数字面量在整数族成员中定型，恰有一个整数族成员时选中；没有整数族成员时按普通字面量规则定型进唯一的浮点族成员。浮点字面量同理只看浮点族成员。同族候选多于一个时报“不明确”（E0328）。
- 其余情况报类型不匹配（E0352）：不做隐式数值转换，也不做子类上转。

<!-- xr-source:example 003-2-type-system-example-017 -->
```xray @check
var a: i64 | f64 = 1        // 整数字面量在整数族中选中 i64
var b: i64 | f64 = 1.0      // 浮点字面量在浮点族中选中 f64
var c: i32 | string = 7       // 唯一的整数族成员：i32
var d: f32 | string = 1.5     // 唯一的浮点族成员：f32
```
<!-- /xr-source -->

**union 之间不做隐式转换**，包括子集到超集（E0329）；需要转换时用 `match` 重建，每个成员一个分支。union 也不隐式转换为某个成员类型，须先窄化。当前不为 union 提供 `as` 写法。

**窄化与匹配**
- `v is T`：`T` 是 `v` 的成员时为变体判别（比较 tag）；`T` 不是成员时是编译错误。
- `match (v) { is A => …, is B => … }` 按变体分派；缺少成员时报 `E0371`（见 §6.10）。窄化后的绑定类型就是该成员类型。

具名 enum 保留显式构造；自动包装规则不扩展到具名 enum。

### 2.7 元组类型

xray 的元组**是头等公民**——可以作为任意值出现、作为字段保存、嵌套。

<!-- xr-source:example types-tuple -->
```xray @check
// 字面量
var t = (1, 2, 3)                 // 类型推断为 (i64, i64, i64)
var h = (10, "hi", true)          // 异构元组
var single = (99,)                // 单元素元组：注意尾逗号

// 类型注解
var p: (i64, string) = (7, "ok")

// 字段下标从 0 开始，可以是编译期整数表达式
var first = t[0]                   // 1
const FIRST = 0
var mid   = t[FIRST + 1]                   // 2
var nest  = ((1, 2), (3, 4))
var a     = nest[0][0]              // 1
var b     = nest[1][1]              // 4

// 函数返回与解构
fn divmod(a: i64, b: i64) -> (i64, i64) { return (a / b, a % b) }
var (q, r) = divmod(17, 5)        // tuple destructure

// 泛型
fn pair<A, B>(a: move A, b: move B) -> (A, B) { return (move a, move b) }
var p2 = pair(1, "x")             // (i64, string)
```
<!-- /xr-source -->

**注意事项**：

- **单元素元组**必须用尾逗号 `(x,)`——不带逗号的 `(x)` 是分组括号（普通表达式）。
- `t[I]` 按从零开始的位置读取字段，结果类型就是该位置声明的类型。下标须为编译期可确定的整数，支持整数字面量、已知整数的 `const` 绑定及其整数运算。显式 `comptime` 得到的封闭整数也可用作下标，例如 `t[comptime chooseSlot()]` 或 `const i = comptime chooseSlot()` 后的 `t[i]`。泛型函数体中的字段编号须能在检查该函数定义时确定。负数、超出元组长度和运行时下标均为编译错误，同构元组也遵守此规则。
- 元组**不可变**：`t[0] = v` 是编译错误。修改必须重新构造。

**拥有与求值合同（2026-10-05 冻结，完整新 XIR 实施待完成）**：字段按源码从左到右各求值一次，类型保留有序字段向量；`()` 沿用 Unit，`(x,)` 与 `x` 不同。复制、保存参数、返回、字段投影取得符合字段合同的独立拥有式值，复制在 class/Atomic 同步身份边界停止；普通可复制元组不能因物理共享而允许修改字段。解构的 RHS 只求值一次，所有字段结果先准备，准备失败释放已取得的部分且不发布任何新绑定；准备完成后才发布整组绑定。调用参数和返回经过同一 Checked 类型/权限/布局与值准入，不能用无类型双返回或伪名义声明代替元组。

当前平坦解构的准入与绑定初始化见 §5.1.3/§17.35；嵌套元组值合法不等于嵌套 pattern 已准入。Unit 字段零 payload 不扩大普通 Unit 形参或泛型实参域。

元组的 `Sendable`、`Equal` 和 `Comparable` 分别要求每个成员满足相应条件（§9.2）。包含视图或不可复制字段时继承字段的借用、复制和逃逸限制，不能借 Tuple 包装扩大普通泛型或跨执行权限。首个拥有式实现须支持当前准入的可保存字段、string/Array/Atomic 和嵌套元组；尚未接通的视图/资源组合明确拒绝并继续承接 §2.4/§2.14，不删除这些语言目标。当前 parser 类型字段计数有 255 的实现边界，必须对 256 给出明确有界拒绝，不能截断、接受不同类型或把该临时边界写成永久语言限制。

#### 完整可运行示例

<!-- xr-source:example 003-2-type-system-example-019 -->
```xray @run
fn main() {
    var pair = (1, "hello")
    print(pair[0])   // 输出：1
    print(pair[1])   // 输出：hello
    var (a, b) = pair    // 解构
    print(a)        // 输出：1
    print(b)        // 输出：hello
}

main()
```
```output
1
hello
1
hello
```
<!-- /xr-source -->

### 2.8 类型别名

<!-- xr-source:example types-alias -->
```xray @check
type Result = i64 | string
type Mapper = fn(i64) -> i64
struct Point { x: f64; y: f64 }
type Position = Point
type Pair<T> = (T, T)
type Mapper2<T, U> = fn(T) -> U
```
<!-- /xr-source -->

别名是**纯语法**等价，不产生新类型，也不产生运行时元数据或 AOT 分支。泛型别名在使用处按类型实参做语法代入：

<!-- xr-source:example 003-2-type-system-example-021 -->
```xray @check
type Pair<T> = (T, T)
type Mapper2<T, U> = fn(T) -> U

var p: Pair<i64> = (1, 2)                 // 等价于 (i64, i64)
var f: Mapper2<i64, string> = (n) => string(n)
```
<!-- /xr-source -->

泛型别名形参只允许名字列表（`<T, U>`）；不带约束。需要约束时应放在使用该别名的泛型函数、class / struct / enum / interface 声明上。别名可前向引用，但循环别名（包括递归 tuple 别名）是编译错误。

**函数类型语法**：函数类型以 `fn` 引导，写作 `fn(T1, T2) -> R`；参数可带 `ref` / `move` mode（如 `fn(ref i64) -> i64`）。返回 `unit` 时省略箭头段，写作 `fn(T)` / `fn()`——类型位置**不允许**显式写 `-> ()`。这与函数声明位有意不对称：声明位 `fn f() -> ()` 与 `fn f()` 都合法（§5.2），而类型出现在参数、泛型实参、容器元素等密集内联位置，只保留一种拼写。类型位置的裸 `(` 只表示元组或分组括号，与表达式侧和 §2.7 一致——出现逗号才是元组，`(T)` 是分组；因此可空函数类型直接写作 `(fn() -> i64)?`。`CFn<...>` 内同样使用 `fn` 拼写（`CFn<fn(A, B) -> R>`，见 §3.12）。

普通 Xray 函数值 `sendable fn` 可以传给其他 Task。构造时须证明捕获不可变且满足 Sendable，它也不能是 `main fn` 或 `pinned fn`。它的调用可能等待时写作 `suspend sendable fn`，服务器保存的连接回调写作 `escaping suspend sendable fn`。外部 C 函数指针仍须遵守 §3.12 的同步调用约束。

**函数类型里的等待**

函数类型默认同步：调用一个 `fn(T1, T2) throws(E) -> R` 类型的值从不挂起。调用可能挂起时写作 `suspend fn(T1, T2) throws(E) -> R`。`suspend` 写在 `escaping` 之后，`sendable`、`main`、`pinned` 和 `fn` 之前；它是上下文关键字，只在函数类型和方法声明（§5.2.11）的 `fn` 之前识别，其它位置是普通名字，也不越过未分组的语句换行。它是函数类型身份的一部分，与 `throws(E)` 无关，经别名、可空和嵌套类型后都保留。

- `fn` 的值可以放在 `suspend fn` 的位置，反过来不行（`E0352`）。函数引用和匿名函数放在 `fn` 的位置时，编译器检查它从不挂起；做不到就报 `E0385`，诊断从这个函数一直列到挂起的原因。
- 字段、元素、返回值、`escaping` 参数、类型实参、模块变量、写了类型的局部变量，以及接口方法和没有函数体的函数的参数，都按写出的类型。没有写类型的模块变量、元组成员、数组和 Map 字面量的元素，以及被 `ref` 引用的局部变量，按同步的 `fn` 处理。其它没有写类型的局部变量跟随它保存的函数。
- 函数、方法和匿名函数的不逃逸参数，如果类型就是一个不带 `sendable` 的函数类型，不写 `suspend`（写了报 `E0374`），由函数体决定：调用它的函数是否挂起跟随实参；把它放到同步位置的函数要求实参从不挂起，违反时在调用处报 `E0385`；没有用到它时没有要求。推导结果是函数摘要和模块接口的一部分。经别名写入的 `suspend` 在这种参数上不起作用。
- 函数引用作为值时，它自己的函数参数按上面第二条处理：除非所在位置的类型写了 `suspend fn`，否则都是同步的。
- `CFn` 从不挂起。

函数类型还可带上下文前缀 `pinned` 或 `main`，如 `pinned fn() -> T`、`main fn()`，表示函数值要求的线程，规则见 §5.2.11。二者至多写一个，写在 `suspend` 之后。`pinned` 函数值只能转换为 `pinned` 或 `main` 函数类型，`main` 函数值只能转换为 `main` 函数类型；`CFn` 回调不能要求线程。

**函数参数的调用期限**

函数类型参数默认不逃逸，可空的函数参数 `callback: (fn(...))?` 也一样。函数类型内部的参数位置采用相同规则。需要跨调用保存的参数写作 `callback: escaping fn(...)`，可空时写作 `callback: (escaping fn(...))?`。`escaping` 位于函数类型及其限定词前，只用于参数自身就是这个函数的位置。变量、字段、元素、返回值、`ref` 参数和 rest 参数里的函数总能保存，在这些位置写 `escaping` 会报错。不在函数类型前面时，它是普通名字。

- 不逃逸参数可被调用、转交给不逃逸参数、绑定到局部常量或变量、参与条件值选择，并被不逃逸的局部闭包捕获；可空的参数还可以与 `null` 比较、收窄和解包。别名、条件值、解包得到的函数和捕获闭包保留同一不逃逸限制。
- 不逃逸值不能进入字段、数组、Map、Set、聚合或模块存储，不能从函数返回，不能被逃逸闭包捕获，不能传给 `escaping` 参数，不能写入 `ref` 所指变量。局部变量自身的保存与赋值保留不逃逸限制。
- 不逃逸值不能作为普通泛型 `T` 的值，也不能作为 `go`、Task 或生成器的实参或捕获。即使一次结构化调用会等待任务结束，这个边界仍成立。单态化保留原 `T` 值的可保存合同。
- 字段、普通局部存储、集合元素和返回值上的函数类型保持可逃逸规则。`ref fn(...)` 所指变量里的函数值保持原有可保存规则。
- 函数的挂起摘要由函数体得出：自身是否挂起，以及它调用了哪些不逃逸函数参数。每个调用点代入实参，递归转交保留对参数的依赖。是否分配内存的摘要用同一种形式得出。`@strict(suspend)` 与 `@strict(alloc)`（§5.2.11）的承诺须对签名允许的全部实参成立。
- 不逃逸闭包可以捕获 Slice、`ref` 等借用。捕获借用的闭包不能逃逸，违反时报告 `E0383`。其它借用来源、存活和独占访问要求继续适用。
- 覆写方法、接口实现和函数类型比较要求每个函数参数的 `escaping` 标志精确相等。
- 不逃逸参数越过期限时在违规使用处报告 `E0398`，指出参数名和去向，并提示相应参数改为 `escaping fn(...)` 或 `(escaping fn(...))?`。`throws` 继续由签名陈述，错误类型不按 callback 实参推导。

<!-- xr-source:example types-nonescaping-parameters -->
```xray @check
fn apply(callback: fn() -> i64) -> i64 {
    const thunk = fn() -> i64 { return callback() + 1 }
    return thunk()
}
fn compose(f: escaping fn(i64) -> i64, g: escaping fn(i64) -> i64) -> fn(i64) -> i64 {
    return fn(x: i64) -> i64 { return f(g(x)) }
}
```
<!-- /xr-source -->

<!-- xr-source:example types-nullable-callback -->
```xray @run
fn each(xs: Array<i64>, f: (fn(i64))?) -> i64 {
    if (f != null) { for (x in xs) { f(x) } }
    return len(xs)
}

var sum = 0
print(each([1, 2, 3], (x) => { sum += x }), sum)
print(each([4, 5], null), sum)
```
```output
3 6
2 6
```
<!-- /xr-source -->

末尾 READ rest 在函数类型中写作 `fn(...T) -> R`，带固定前缀时为 `fn(P, ...T) -> R`。rest 是真实 callable 类型事实；体内物理 Array 不使它与 `fn(Array<T>) -> R` 或固定元数类型相等，也不隐式适配。取值、泛型替换、嵌套类型、格式化及冷库接收均保留该事实。`throws`、线程要求与 `suspend` 仍按各自既有规则匹配；这不增加 C 可变参数 ABI。

#### 2.8.1 函数的错误类型与闭包

抛错函数类型在参数列表与返回类型之间写 `throws(E)`，例如 `fn(string) throws(ParseErr) -> i64`；返回 Unit 时写 `fn(string) throws(ParseErr)`。无子句的函数类型保证不抛业务错误。`throws` 是类型身份的一部分，参与函数值赋值、重载判定和接口匹配；panic 不进入错误类型。

在参数类型、参数模式与返回类型均满足原有匹配规则的前提下，错误类型按子集协变：不抛错的函数可赋给任意抛错函数类型，`throws(A)` 可赋给 `throws(A | B)` 或 `throws(Error)`，反向赋值拒绝。这不引入普通参数或返回类型的新协变、逆变规则，也不隐式转换错误载荷。

fn lambda 显式写 `throws(E)` 时，先按该子句检查自身函数体，再按错误子集规则匹配期望类型；期望类型不能放宽显式声明。无显式子句的闭包有期望函数类型时按该类型检查，没有期望类型时才从自身函数体局部推导错误类型。箭头 lambda 不书写该子句。外层 `try` 区域不会延伸到嵌套闭包体。泛型错误参数 `E: Error` 由调用实参推导：传入不抛错函数时可推出 `E = Never`；调用按完整实例化后的错误签名传播。例如 `throws(E | IoErr)` 在 `E = Never` 时仍可能抛出 `IoErr`。

<!-- xr-source:example 003-2-type-system-example-023 -->
```xray @check
fn map<T, U, E: Error>(xs: Array<T>, f: fn(T) throws(E) -> U) throws(E) -> Array<U> {
    var out: Array<U> = []
    for (x in xs) { out.push(f(x)) }
    return out
}
```
<!-- /xr-source -->

### 2.9 类型推断

详见 §7.4。简述：

<!-- xr-source:example types-inference -->
```xray @check
var x = 1               // x: i64
var y = 1.5             // y: f64
var z = "hello"         // z: string
var a = [1, 2, 3]       // a: Array<i64>
var m = {"a": 1}    // m: Map<string, i64>
struct Named { name: string }
var p = Named{name: "A"} // p: Named
var f = (x: i64) => x   // f: fn(i64) -> i64 —— 箭头参数显式、返回类型推断
```
<!-- /xr-source -->

### 2.10 类型兼容性与转换

#### 2.10.1 隐式转换

| 源 | 目标 | 允许与条件 |
|--|--|--|
| `T` | `T` | ✅ identity |
| `i8 → i16 → i32 → i64` | 链上更宽的类型 | ✅ 无损加宽 |
| `u8 → u16 → u32 → u64` | 链上更宽的类型 | ✅ 无损加宽 |
| `f32` | `f64` | ✅ 无损加宽 |
| 整数字面量 | 唯一整数 / 浮点上下文 | ✅ 直接定型；目标整数可表示，或目标浮点精确可表示 |
| 已定型整数 | 不同符号、较窄或 `isize`/`usize` 与固定宽度之间 | ❌ 必须显式 `as` |
| 已定型整数 | 任意浮点类型 | ❌ 必须显式 `as` |
| 已定型浮点 | 任意整数类型或 `f64 → f32` | ❌ 必须显式 `as` |
| `T` | `T?` | ✅ |
| `i64` / `f64` / `string` / `bool` / `null` | `JSON.Value` | ✅ JSON 标量零物化 widening |
| 复合类型 | `JSON.Value` | ❌ 必须写 `JSON.value(value)`，并满足 `JSON.Encodable` |
| `Map<string, JSON.Value>` | `JSON.Object` | ✅ 纯别名 identity |
| `null` | `T?` | ✅ |
| Subtype | Supertype（class）| ✅ |

固定字段类型按名义身份转换；字段集合相同不产生隐式转换或 interface 实现。JSON 的类型化边界显式使用 struct 与 `JSON.parse<T>` / `JSON.decodeObject<T>`；schema-less 数据使用 `JSON.Object`。

#### 2.10.2 显式 `as`

<!-- xr-source:example types-cast -->
```xray @pending
fn cast(x: JSON.Value) {
    var n = x as i64        // 失败抛 TypeError
    var m = x as i64?       // 失败返回 null（安全转换）
}
```
<!-- /xr-source -->

适用于：
- 数值之间，以及数值、`bool`、`rune` 到 `string`：写 `expr as T`。
- `JSON.Value` 到标量类型的运行期检查：写 `expr as T?`；复合 typed 解码使用 `JSON.decode<T>` / `JSON.decodeObject<T>`。

union 到成员不用 `as`，见 §2.10.3。父类的值不能转成子类。

数值 `as` 的结果与主机 C 编译器、优化级别和 VM/AOT 后端无关：整数到整数按目标位宽取模，并按目标有符号性解释同一位型；整数到浮点以及 `f64 → f32` 使用 IEEE-754 round-to-nearest, ties-to-even，溢出产生带原符号的无穷大，NaN 的符号或载荷不保证，可观察边界按 §2.3.2 统一；浮点到整数向零截断，NaN、无穷大或超出目标范围时 panic `E0422`，消息为 `numeric conversion is out of range`。

整数as操作数独立于目标定型；直接正字面量（允许括号）超过i64最大值但不超过u64最大值时，保留u64源幅度后再按目标取模。`18446744073709551615 as i8`为-1；`200 as i8`仍按显式转换环绕，不要求字面量先满足i8范围。

`expr as T?` 只用于 `JSON.Value`；它不是数值 checked-cast 语法。数值转换必须写 `expr as T`，并遵循上面的确定性规则。

#### 2.10.3 `is` 检查

<!-- xr-source:example 003-2-type-system-example-026 -->
```xray @check
struct User { name: string }

fn show(v: User | string) {
    if (v is User) {
        print(v.name)       // 编译器在此分支窄化 v 的类型为 User
    }
}
```
<!-- /xr-source -->

仅作类型守卫；不改变值。

### 2.11 typeOf / typeName / Type 枚举

<!-- xr-source:example 003-2-type-system-example-027 -->
```xray @pending
var value = 42
var kind = typeOf(value)     // 返回 Type 枚举值（i64 表示）
var name = typeName(value)   // 返回类型名字符串
```
<!-- /xr-source -->

`Type` 枚举成员：

`Type.i64`、`Type.f64`、`Type.string`、`Type.bool`、`Type.null`、
`Type.Array`、`Type.Map`、`Type.Set`、`Type.Channel`、
`Type.function`、`Type.class`、`Type.struct`、`Type.enum`、`Type.module`、...

使用 `typeName(value)` 可以取得具体值的调试类型名。

### 2.12 元数据与类型身份边界

Xray 默认只保留最小类型身份层：

- `typeOf(x)` 返回稳定的 `Type` / `TypeId`，适合分支、`match` 和 analyzer narrowing。
- `typeName(x)` 返回调试/日志用的类型名字符串，是冷路径能力。
- 当前 XIR 已闭合值的有限准入、Unit/null 区别及泛型/Error/静态查询的未实现边界见 §13.3；调试名字不授予额外类型能力。
- 名义类型判断使用 `x is T`，不要通过字符串比较类型名。
- 字段/方法/构造器遍历不属于默认运行时能力；序列化、inspect、RPC schema 等结构化元数据由 `@derive(...)` 或编译期工具显式生成。

运行时类型查询使用 `typeOf(value)`、`typeName(value)` 和 `TypeId`。反射元数据不会暴露为可遍历、可调用的对象图。

### 2.13 流敏感类型收窄

> 实现参考：`src/hir/xhir_tree_infer_flow.inc.c`（事实与控制流传播）、`src/xir/xxir_source_flow.inc.c`（按收窄后的类型读取）。

**收窄（narrowing）**指在特定控制流位置上把一个绑定的**静态类型**收紧为其声明类型的子类型。收窄结果参与成员查找、重载解析、`match` 穷尽性判定与**代码生成**，因此收窄是**语义**而非诊断优化：对同一程序，VM 与 AOT 两条后端必须得到相同的收窄结果。

本节规则编号 `N-1` … `N-13` 是规范性条文，每条在 `tests/compile_errors/narrowing/` 或 `tests/regression/16_narrowing/` 下有对应的一致性用例。

#### 2.13.1 可收窄主体

**N-1** 只有**简单绑定**可被收窄，且须以裸标识符书写：局部 `var` / `const` 绑定、函数参数，以及当前模块的顶层 `const`。顶层 `var` 不可收窄，因为任何被调用的函数都可能给它赋值。从其他模块导入的 `const` 不可收窄，需要时按 N-3 先提取局部绑定。

**N-2** 以下位置**不可收窄**，即使对其做了空检查或 `is` 检查：字段访问 `p.f`、`this.f`、索引 `a[i]`、元组分量 `t[0]`、调用结果 `f()`，以及任何其它非标识符表达式。对这些位置的检查只决定该检查表达式自身的类型，不影响后续对同一写法的访问。

> 理由：只有简单绑定的全部写入点可被静态枚举；顶层 `const` 初始化之后没有写入点。字段与元素可经别名、其它协程或方法调用改变；收窄它们需要引入位置（place）等价与别名失效分析，其代价与不确定性超过收益。

**N-3** 需要对不可收窄位置做流敏感处理时，先提取一个局部绑定：

<!-- xr-source:example narrowing-extract-binding -->
```xray @check
class Address { city: string
    init(city: string) { this.city = city } }
class User { address: Address?
    init(address: Address?) { this.address = address } }

fn show(u: User) {
    var addr = u.address          // 提取为简单绑定
    if (addr != null) {
        print(addr.city)          // OK：addr 已收窄为 Address
    }
}
```
<!-- /xr-source -->

#### 2.13.2 事实与算子

**N-4** 条件表达式在两个方向上产生**事实**：true 事实与 false 事实。下表是完整清单，未列出的形态两个方向都不产生事实。表中 `x` 表示可收窄主体（N-1），`e` 表示任意条件表达式。

| 条件形态 | true 分支 | false 分支 |
|--|--|--|
| `x: bool` | 无类型窄化事实 | 无类型窄化事实 |
| `!e` | `e` 的 false 事实 | `e` 的 true 事实 |
| `(e)` | `e` 的 true 事实 | `e` 的 false 事实 |
| `x == null` / `null == x` | 只保留 `null` | 去掉 `null` |
| `x != null` / `null != x` | 去掉 `null` | 只保留 `null` |
| `x is T` | 与 `T` 相交 | 去掉与 `T` 相交的部分 |
| `typeOf(x) == Type.K` | 保留 kind 为 `K` 的成员 | 去掉 kind 为 `K` 的成员 |
| `typeOf(x) != Type.K` | 去掉 kind 为 `K` 的成员 | 保留 kind 为 `K` 的成员 |
| `e1 && e2` | `e1` 与 `e2` 的 true 事实依次施加 | 无事实 |
| `e1 \|\| e2` | 无事实 | `e1` 与 `e2` 的 false 事实依次施加 |

**N-5（短路继承）** `e1 && e2` 的 `e2` 在 `e1` 的 true 事实下分析；`e1 \|\| e2` 的 `e2` 在 `e1` 的 false 事实下分析。由于 `T?` 不能直接作条件（§2.5），这条规则使下面两种写法成为处理可空值的标准形式：

<!-- xr-source:example narrowing-short-circuit -->
```xray @check
fn check(a: string?) -> bool {
    if (a != null && len(a) > 0) { return true }     // e2 在 a: string 下分析
    if (a == null || len(a) == 0) { return false }   // e2 在 a: string 下分析
    return true
}
```
<!-- /xr-source -->

**N-6（相交语义）** `x is T` 的 true 方向：声明类型为 union 时保留与 `T` 相交的成员（无成员相交 → `Never`）；非 union 时若可交则为 `T`，否则为 `Never`。false 方向对称地移除相交部分。`x is T` 对基元类型、命名类型、泛型实例一视同仁。

#### 2.13.3 传播

**N-7** 事实在以下位置生效：`if` 的 then / else 体、条件表达式 `c ? a : b` 的两支、`while` / `for` 的循环体入口与循环之后（false 事实）、`&&` / `||` 的右操作数、`assert(c)` 之后的后继代码。

**N-8（早返回）** 当分支必然终止（`return` / `throw` / `break` / `continue`），其后的代码继承该条件的相反方向事实：

<!-- xr-source:example narrowing-early-return -->
```xray @check
fn nameLen(s: string?) -> i64 {
    if (s == null) { return 0 }
    return len(s)                 // 此处 s 已收窄为 string
}
```
<!-- /xr-source -->

**N-9（合流）** 合流点的类型是各前驱路径类型的并集；不可达前驱贡献 `Never` 并被并集吸收。

**N-10（循环）** 循环头的类型是入口边与所有回边的并集。回边上若存在对该绑定的赋值，则该回边贡献被赋值表达式的类型；若一条回边回到循环头时**没有**经过任何赋值，则绑定的值未变，该回边不向并集贡献任何类型。因此循环体内对该绑定的赋值会使下一轮迭代的条件收窄按合流后的类型重新计算，而循环前建立的收窄在循环体不写该绑定时保持有效：

<!-- xr-source:example narrowing-loop -->
```xray @check
fn drain(first: string?) {
    var cur = first
    while (cur != null) {         // 循环体入口 cur: string
        print(cur)
        cur = null                // 回边贡献 null，循环头重新合流
    }
}
```
<!-- /xr-source -->

#### 2.13.4 失效

**N-11** 收窄在以下事件失效：

1. **赋值** / 复合赋值 / `++` / `--`：绑定的静态类型重置为被赋值表达式的静态类型；
2. 绑定本身作为 `ref` 实参传出：重置为声明类型。`ref x!`、`ref x.f`、`ref x[i]` 只借出其中一部分，不使 `x` 的收窄失效；
3. 成功消费 `x` 之后：绑定不可用（见 §2.14.5）；
4. **在任意闭包体内被赋值**的绑定：在声明它的整个函数体内不可收窄（闭包何时运行不可知）。该规则与闭包在源码中的位置无关——写在收窄点之后同样生效。诊断会指出该原因，修法是改用不被写入的新绑定。在**捕获**该绑定的闭包内，取决于闭包运行期间谁能写它（`defer` 块属于它所在的函数）：
   - 声明它的函数与当前闭包**以外**的函数体有赋值：不可收窄，任何一次调用都可能运行那个函数体；
   - 声明它的函数自己的赋值：不影响收窄，闭包返回之前该函数停在调用处。两者之一是生成器时例外，不可收窄，因为生成器在每个 `yield` 处停下，让另一方继续；
   - 只有当前闭包自己赋值：可以收窄，但只保持到下一个可能运行程序函数的操作，因为该操作可能再次进入这个闭包。这些操作是：调用（包括内建类型的方法和 `Set` 构造；不运行程序函数的内建函数如 `print`、`len`、`assert`，以及其余内建类型的构造除外）、`await`、`yield`、`select`、任务 `scope`、会运行字段初始值的 struct 字面量、对迭代器或接收端的 `for-in`、键为用户类型的 Map 字面量与读写，以及 `defer` 块含有这类操作时它所在的块退出；
5. 除第 4 条所述的捕获绑定外，普通函数调用**不**使收窄失效——N-1 / N-2 保证其余可收窄主体不可能被被调用方改写。

**N-11.1（函数体边界）** 每个函数体（具名函数、方法、闭包）拥有独立的流图：外层的收窄事实**不**进入闭包体，闭包体内的事实也不流出。闭包内需要收窄时在闭包内重新检查。

**N-11.2（`defer` 体）** `defer` 体在作用域结束时才运行，所以只沿用登记处已知、到那时仍成立的事实：`const` 绑定和整个函数里都没有被改写的参数保留收窄，`var` 不保留。体内的事实不流出。

<!-- xr-source:example narrowing-invalidation -->
```xray @check
fn f(input: string?) {
    var a = input
    if (a != null) {
        print(len(a))             // OK
        a = null                  // 赋值使收窄失效
        print(a ?? "")            // 必须重新解包
    }
}
```
<!-- /xr-source -->

#### 2.13.5 收窄与 null 诊断

**N-12** 当接收者的静态类型仍可能为 `null`（含恒为 `null` 的类型）时，成员访问、索引、调用、算术、`len()` 与迭代都报 `E0379`（`XR_ERR_ANALYZE_POSSIBLY_NULL`），见 §18.2。三个例外：`==` / `!=`（与 `null` 比较正是收窄的入口）、`&&` / `||`（其操作数按条件检查），以及**字符串拼接**——`s + x` 中任一侧为 `string` 时，`null` 按 §2.5 渲染为 `"null"`。

**N-13** 解包途径共三条，均在 N-4 之外独立生效：

- `x!`：对 Optional 操作数只取最外层的准确元素类型和值；外层缺席时产生 null-unwrap panic，**不是未定义行为**，不递归解包元素的 Optional；
- `x ?? d`：只检查最外层；有值时取该层载荷，缺席时才求值 d，结果按期望上下文与普通类型规则合流，不展平载荷中的 Optional；
- `x?.f`：可选链，**整链短路**；本次可选访问为结果包装一层 Optional，结果原有 Optional 层仍保留（见 §3.6）。
### 2.14 值、身份与借用

本节定义声明类型、参数模式及函数内数据流共同决定的语言合同。存储布局、引用计数和 COW 是实现机制，不能反向改变源程序合法性。Built→Checked 检查这些规则；特化在 Checked 上完成并复验，Lowered 才选择具体复制、分离和释放操作。完整声明族的实现资格见 §17，规格冻结不等于实现完成。

#### 2.14.1 逻辑值与身份边界

Array / Map / Set / string、可复制 struct、enum、tuple 和匿名记录按值复制。复制获得独立的逻辑值；实现允许共享不可变存储或采用 COW，但经一个副本修改值语义部分不得污染其他副本。调用返回的 Array 也遵守同一合同，不要求调用方分析被调方函数体以证明其存储唯一。

`copy x` 在求值处立即给出一份：结果里的每个 Array / Map / Set 都有自己的存储，嵌套再深也一样。它的耗时和内存随数据量增长，之后第一次写入不再复制。字符串不可变，仍可共享；class 实例、通道等有身份的值仍是同一个。用 `=` 取得的快照相反：建立它不随数据量增长，到第一次写入时两份才分开。

class 实例和同步对象具有身份。复制其引用仍指向同一个对象；递归复制聚合时在这个身份边界停止。因而复制含 class 元素的 Array 不复制 class 对象，修改对象状态可经其他引用观察到；替换某个 Array 元素则仅影响该数组的逻辑值。

`const` 固定绑定及其值语义部分，不冻结整个可达图。`const xs = [Counter()]` 禁止经 `xs` 改写或追加数组元素，但不冻结 Counter 的身份状态。写入或 `ref` 的路径经过对象时，是否可写从该对象的字段开始判断，因此 `xs[0].log.push(x)` 合法。对象方法与同步 API 仍受各自合同控制。是否能跨执行共享由完整类型的 Sendable 性质决定，不能由 `const` 或底层原子引用计数推导。

#### 2.14.2 初始化、权限与借用事实

每个程序点都必须分别证明：

| 事实 | 必须证明的条件 |
|--|--|
| 初始化和消费状态 | 读取前已完整初始化；需要持有权的操作不得使用已消费或可能已消费的值 |
| place 权限 | 写入目标可写；只读参数和 `const` 的值语义部分不能直接写入 |
| 值与声明合同 | 类型、复制或消费能力、参数模式、保存与返回权限符合声明 |
| 活动借用 | 访问不与仍存活的共享或独占借用冲突，借用来源和存活期有效 |

初始化与消费状态是控制流事实，权限来自绑定和声明，借用保护具体 place 及必要路径；这些证明不能互相代替。缺少真实所需证明必须拒绝，但 Array backing 是否唯一不是普通赋值、保存副本、返回或修改的语言准入条件。没有初值的 Array 变量从空数组开始（§5.1.1）。

#### 2.14.3 普通复制与存储共享

拥有一个值的绑定不写任何词就可以给出逻辑副本（超过 128 字节的值除外，见下文；声明为 `move` 的类型没有副本，见 §5.4.3）：`var b = a`、返回本函数自己的 Array、把它存入另一个合法容器或聚合，均不建立对源数组可变存储的语言级别名。它们不会把源绑定标为永久 `ESCAPED`，也不要求其他副本先结束存活期才能修改源值。底层存储的唯一性只可用于省略分离或复制的优化。

<!-- xr-source:example 003-2-type-system-example-033 -->
```xray @run
var a = [1, 2, 3]
var b = a
const snapshot = a
b[0] = 9
a.push(a[0])                 // 先求值实参，再建立 ref receiver 的独占访问
print(snapshot[0])          // 1
print(len(snapshot))        // 3
print(b[0])                 // 9
print(len(a))               // 4
```
```output
1
3
9
4
```
<!-- /xr-source -->

保留条件表达式、`match` 或 `??` 的结果时，每条可能给出结果的分支都按自己的来源和类型检查。即使结果是联合类型，也要逐一检查借用、独占值和大值的复制规则。

**借来的容器要写明怎么保存。** 函数经普通参数、`ref` 参数、receiver 和 `ref` 名字读到的值属于别人，它的字段、元素、循环变量、模式绑定、视图元素和 `map.get(key)` 的结果也是。值里有 Array / Map / Set / `JSON.Value` 时（包括在 struct、enum、tuple、可空值里，也包括类型参数的值），给它起新名字、返回、存入变量、字段、元素或新建的值，交给任务、线程或 `provide`，以及由逃逸的函数值（闭包或方法值）使用，都要写明意图，否则报 `E0383`：

| 写法 | 含义 |
|--|--|
| `const name = ref x` | 就地使用，不复制（§5.1.4） |
| `copy x` | 得到自己的一份 |
| 参数声明为 `move` | 由调用方交出自己的值，函数拥有它（§5.2.4） |

数、bool、string、函数值、class 引用，以及只含这些、不超过 128 字节的聚合可以直接保存。对象拥有自己的字段，读 `store.items` 得到快照，不用写。函数、方法和计算属性返回的值归调用方。数组模式的 `..rest` 是新数组，只有元素是借来的。

<!-- xr-source:example types-lent-container -->
```xray @error=E0383
fn sorted(xs: Array<i64>) -> Array<i64> {
    var result = xs             // error: xs 是借来的，写 copy xs
    result.sort()
    return result
}

print(sorted([2, 1]))
```
<!-- /xr-source -->

<!-- xr-source:example types-lent-container-kept -->
```xray @run
class Store {
    items: Array<i64>
    init(items: move Array<i64>) { this.items = items }   // 接过调用方的数组
}

fn sorted(xs: Array<i64>) -> Array<i64> {
    var result = copy xs        // 自己的一份
    result.sort()
    return result
}

fn total(rows: Array<Array<i64>>) -> i64 {
    var sum = 0
    for (row in rows) {
        const cells = ref row   // 就地使用，不复制
        for (cell in cells) { sum += cell }
    }
    return sum
}

fn main() {
    const xs = [2, 1]
    const same = xs             // xs 归本函数，不用写
    print(sorted(xs), same, total([xs, [3]]), Store(copy xs).items)
}

main()
```
```output
[1, 2] [2, 1] 6 [2, 1]
```
<!-- /xr-source -->

**大的值要写明怎么保存。** 每次复制都要把值本身占的字节全部搬一遍，所以超过 **128 字节**的值不会不写任何词就多出一份。名字、字段、元素、模式绑定或 `map.get(key)` 里已有的这种值，再给它起一个名字，存入变量、字段、元素或新建的值，解构，交给 `move` 参数、任务、`provide` 或 `yield`，都要写明意图；借来的这种值也不能直接返回，或由逃逸闭包使用。否则报 `E0330`：

| 写法 | 含义 |
|--|--|
| `const name = ref x` | 就地使用，不复制（§5.1.4） |
| `move x` | 交出本函数的变量 |
| `copy x` | 得到自己的一份 |
| `Grid{...x}` | 逐个字段得到一份，可以同时改几个字段。容器字段是快照 |

读字段和元素、原地修改、传给普通参数或 `ref` 参数、返回本函数自己的变量，以及直接使用字面量、构造和调用的结果，都不受这条规则限制。值里有容器又是借来的，仍先按上一条报 `E0383`。

字节数按下表计算。它是语言规则，在所有目标平台上相同，与编译器实际怎样存放无关：

| 类型 | 字节数 |
|--|--|
| `bool`、`i8`、`u8` | 1 |
| `i16`、`u16` | 2 |
| `i32`、`u32`、`f32`、`rune` | 4 |
| `i64`、`u64`、`isize`、`usize`、`f64` | 8 |
| `[T; n]` | `n` 个 `T` |
| struct、tuple | 全部字段之和，包括私有字段，不计对齐留下的空隙。写了 `align(n)` 的 struct 向上取到 `n` 的倍数 |
| enum、union、`T?` | 最大的一种情况加 1 |
| 其他类型，如 string、容器、class、接口、函数值、通道、任务 | 8，不计它所指的内容 |

<!-- xr-source:example types-large-value -->
```xray @error=E0330
struct Grid { cells: [i64; 17] }

fn main() {
    var a = Grid{cells: [1; 17]}
    const b = a                 // error: 136 字节，写 ref a、move a 或 copy a
    a.cells[0] = 5
    print(b.cells[0])
}

main()
```
<!-- /xr-source -->

<!-- xr-source:example types-large-value-kept -->
```xray @run
struct Grid { cells: [i64; 17] }

fn sum(grid: Grid) -> i64 {    // 普通参数只是借用
    var total = 0
    for (i in 0..len(grid.cells)) { total += grid.cells[i] }
    return total
}

fn main() {
    var a = Grid{cells: [1; 17]}
    const view = ref a          // 就地使用
    print(sum(view), view.cells[3])
    const b = copy a            // 另一份
    a.cells[0] = 5
    const c = Grid{...a}        // 也是另一份
    const d = move a            // a 从这里起不能再用
    print(b.cells[0], c.cells[0], sum(d))
}

main()
```
```output
17 1
1 5 21
```
<!-- /xr-source -->

复制必须取得可独立释放的结果责任；失败不得发布部分初始化的结果。自赋值、读取自身元素后写回或追加均须维持这一责任，不能因物理共享造成重复释放或使用已释放存储。求值顺序遵循 §3.0 E2/E5；复制或自动移动优化不能改变既定错误、析构或外部副作用顺序。

#### 2.14.4 place 借用与捕获

`ref` 参数和 `var` 名字的 `ref` 初值（§5.1.4）是独占可写 place 借用；`const` 名字的 `ref` 初值是只读共享借用。调用先按 E2 求值 receiver 和全部实参，再在进入被调方前建立 `ref` 借用；存活期间不得通过其他路径冲突访问借出的 place。只读形参借用容器的规则相同，只是从求值该实参起就算。借出模块级 `var`、被闭包捕获的变量或其一部分时，被调方以及它会调用、创建、派发或迭代的函数，和它收到并可能调用的函数值，都不得按名字读写该绑定；无法确定调用会执行的全部代码时同样拒绝。停在 `yield` 处的生成器被放弃时会运行已登记的清理（§3.16.3）；函数结束迭代器的每一处，包括覆盖它、作用域结束和从容器移除，都算运行这些清理。经 `ref` 形参写入时，新内容先到位，旧内容后结束；函数此后不再使用这个形参时，旧内容的清理可以使用同一个 place。赋值仍按 E5 求值位置子表达式、索引、右值，再存储，不因 COW 实现更改顺序。

借出 class 字段期间可以运行收到的函数值，或把它交给会运行它的函数。这样的函数对传入的函数有一项要求：不访问该 class 的这个字段。要求由编译器从函数体推出，是函数公开约定的一部分；每个调用处都按它检查传入的函数，可能访问该字段的，以及无法确定是哪个函数的，都拒绝（`E0382`）。是不是同一个对象不作区分，默认实参算作无法确定。只有写明被调函数的调用才能检查，所以有这项要求的函数不能用作函数值，不能实现接口的方法，也不能覆盖没有同样要求的方法。借出模块变量期间不得运行收到的函数值。§2.4.2 第 6 条同样适用，所以下例的 `each` 标了 `@strict(suspend)`。

<!-- xr-source:example types-field-lent-to-callback -->
```xray @error=E0382
class Bag {
    private items: Array<i64> = [1, 2]
    @strict(suspend)
    each(f: fn(ref i64)) {
        for (var i = 0; i < len(this.items); i++) { f(ref this.items[i]) }
    }
    clear() { this.items = [] }
}

const bag = Bag()
bag.each(fn(x: ref i64) { x += 1 })
bag.each(fn(x: ref i64) { bag.clear() })   // error: E0382
```
<!-- /xr-source -->

同一次调用的全部 `ref` 实参与 `ref` receiver 必须两两不重叠。同根路径在同一层分叉到不同 struct 或 class 字段时不相交，路径相等或一条是另一条前缀时重叠。下标不能证明不相交，包括不同的常量下标：只在下标处不同的同根路径视为重叠，数组交换使用 `swap(i, j)`；下标之后又分叉到不同字段的路径不相交，例如 `items[0].a` 与 `items[1].b`。不同根经 class 字段到达同一个 class 的同一个字段时，编译期不能证明它们是不同对象，按重叠拒绝；不同字段不相交。其余不同根视为不相交。同一次调用里，只读形参从原位置借用的值也不得与 `ref` 实参重叠，例如 `f(box, ref box)`、`JSON.set(root, path, root)`；先把要读的值存进 `const`。

`for (ref …)` 在整个循环期间独占借用容器，循环体不得经其他路径访问容器或改变其长度。普通 `for-in` 保持快照语义。重叠及冲突访问使用 `E0382`，引用迭代的实现资格见 §17。

`Slice` 共享借用与 `MutSlice` 独占借用遵循 §2.4.2；class 字段借用还须保活对象，并在编译期判断冲突。底层 backing 共享不能成为取消这些规则的理由。反过来，普通 Array 逻辑副本不因共享 backing 自动成为借用。

普通闭包的外层 `var` 捕获共享 cell，`const` 与可复制非视图的普通 READ 参数按值捕获；逃逸闭包不能使用借来的容器和借来的大值（§2.14.3）。共享 cell 的身份不能伪装成不可逃逸的临时 loan；其存储和释放责任必须显式保留。被共享 cell 捕获的变量可以借出，但借用存活期间不得运行会使用它的闭包，也不得经过可能挂起的操作（§2.4.2）。视图捕获与借用回调的准入遵循 §2.4.2 的显式合同，不能从被调方实现或实参语法形状猜测。

#### 2.14.5 消费与尚未准入的表面

消费参数转移持有权和最终析构责任，适用于可复制类型（包括 Array）与不可复制资源；方法不能接管它的接收者（§5.4）。调用是否取得持有权由声明模式决定，不由具体 ABI 决定。把已有的容器交给消费参数时必须写 `move` 或 `copy`（§5.2.4），不含容器的可复制值直接传，调用后仍可使用；`move x` 保证转移而不复制，源绑定失效，重新初始化前不可再用。未被所有相关路径重新初始化的循环再次消费也必须拒绝。READ 与 `ref` 参数本身是借用，不能被消费。被拒绝的操作不能把有效源状态错误地标为已消费。

独立的 `move x` 仅接受当前函数的已初始化局部变量、局部常量或消费参数绑定，顶层语句还可以移动入口文件自己的绑定（§5.2.8）；不接受字段、索引、调用结果、库模块的绑定或 READ/ref 参数，也不能穿过活动借用。非平凡值均可显式移动，平凡标量也允许，编译器可提示其没有收益。`copy array` 使用前缀表达式拼写，普通 Array 复制仍保留逻辑副本。通用 type-position `const T` 已删除，不产生类型身份或转换。当前声明族的实现资格见 §17；这些语言规则不授予尚未完成的消费、视图或资源入口。

编译器可在每条路径的最后一次拥有式使用处隐式移动。隐式移动与显式 `move` 的可观察结果相同，绑定与临时值的释放时机见 §16.8。当前实现资格见 §17。

#### 2.14.6 struct 字段的复制与初始化

可复制 struct 按字段的声明类型复制：Array / Map / Set 等容器字段保留逻辑副本，string 保持不可变值语义，class 和同步字段只复制身份引用。不得仅因字段是 Array、其他拥有式容器或 class 引用而拒绝该 struct；也不能把带 class 字段的 struct 描述成整个可达图都独立。

字段仍须满足普通存储、初始化和可复制性要求。视图不能进入普通用户聚合；不可复制字段或载荷要求所属 struct / enum 也不可复制，其声明族另行准入。没有写初值的字段取什么值，见 §5.1.1。

### 2.15 完整可运行示例

以下为自包含、可运行并通过 `xray check` 验证的完整程序（注释标注真实输出）。

数组：

<!-- xr-source:example 003-2-type-system-example-034 -->
```xray @run
fn main() {
    var nums = [1, 2, 3]
    nums.push(4)
    print(nums)          // 输出：[1, 2, 3, 4]
    print(len(nums))     // 输出：4
    var doubled = nums.map(fn(x: i64) -> i64 { return x * 2 })
    print(doubled)       // 输出：[2, 4, 6, 8]
    var evens = nums.filter(fn(x: i64) -> bool { return x % 2 == 0 })
    print(evens)         // 输出：[2, 4]
}

main()
```
```output
[1, 2, 3, 4]
4
[2, 4, 6, 8]
[2, 4]
```
<!-- /xr-source -->

Map 与 Set：

<!-- xr-source:example types-map-set-usage -->
```xray @run
fn main() {
    var scores = {"alice": 95, "bob": 88}
    scores.set("carol", 77)
    print(scores.get("alice") ?? 0)   // 输出：95
    print(len(scores))                 // 输出：3

    var seen = Set<i64>()
    seen.add(1)
    seen.add(2)
    seen.add(2)
    print(len(seen))          // 输出：2
    print(seen.contains(1))   // 输出：true
}

main()
```
```output
95
3
2
true
```
<!-- /xr-source -->



可空类型与 `??`：

<!-- xr-source:example 003-2-type-system-example-036 -->
```xray @run
fn main() {
    var name: string? = null
    print(name ?? "anonymous")   // 输出：anonymous
    var city: string? = "NYC"
    print(city ?? "unknown")     // 输出：NYC
}

main()
```
```output
anonymous
NYC
```
<!-- /xr-source -->

---

## 3. 表达式 (Expressions)

> 实现参考：`src/frontend/parser/xparse_expr.c`、`src/frontend/parser/xast_types.h` 的 `AST_BINARY_*` / `AST_UNARY_*` / `AST_TERNARY` / `AST_*` 等节点。

### 3.0 求值顺序

> 实现参考：`src/hir/xhir_tree_expression.inc.c`、`src/xir/xxir_source_expression.inc.c`。本节定义 §16.9 内存模型中 sequenced-before 关系的来源；优先级（§3.1）只决定表达式的**结构**，本节决定其**求值时序**，两者是独立的规则。

xray 的求值顺序**完全确定**：语言不存在未指定（unspecified）或未定义（undefined）的求值顺序，VM 与 AOT 后端必须产生完全相同的副作用序列。

这不是保守取舍而是必要条件：差分测试以"同一程序在两条后端上逐字节相同"为正确性判据，一旦承认某处顺序未指定，该处的后端分歧就不再算缺陷，判据本身随之失效。该一致性由 `tests/diff/cases/semantics/evaluation_order/` 门禁强制。

**E1（总则）**：表达式按**从左到右、深度优先**求值。子表达式在其父表达式使用其值之前完成求值，包含全部副作用。

**E2（函数调用）**：`callee(a1, …, an)` 依次求值被调表达式 `callee`（成员调用时为 receiver）→ `a1` → … → `an`，随后进入调用。缺省参数在调用点按声明顺序求值，且排在全部显式实参之后。

数字、字符串、函数值和 class 引用在轮到它们时取出。只读形参从原位置借用容器、独占值和含有它们的值。类型参数也按借用处理，除非约束保证可以直接取出，例如 `Integer`、`AtomicValue` 和 `Class`。`Copyable` 仍允许容器。

借用从求值实参或只读 receiver 起，持续到调用返回。期间后面的实参、被调函数及其运行的代码都不得改动该位置（`E0382`）。把收到的 `ref` 再传给另一个 `ref` 形参也算借出原位置供改写。先用完独占值再交出或改写。可复制的值若需保留旧内容，可以预先把副本存入 `const`。`ref` 实参的位置在轮到它时求出，借用在全部实参求值完成之后、进入被调函数之前建立（§2.14.4）。

其他只读容器的运算同样借用它们：比较的两个操作数，下标和 `copy` 切片的来源，展开 `...` 的来源，都借用到该运算得出结果为止。存进变量、字段或新容器的值自成一份，之后的改动不影响它。

**E3（二元运算符）**：左操作数完全求值（含副作用）先于右操作数开始求值。唯一例外是短路运算符（E4）。

**E4（短路点）**：`&&`、`||`、`??`、`?:`、`?.`、`?[` 是语言中**全部**的短路点。除此之外没有任何操作数会被条件性跳过求值。

**E5（赋值）**：`place = rhs` 依次求值 place 的位置子表达式（receiver 或数组表达式 → 索引表达式）→ `rhs` → 执行存储。位置子表达式先于右值，与 C# / Java 一致，与 Rust 相反。赋值是语句，不产生值（§3.4）。

**容器的只读 receiver 与可写 receiver**：`a[index]`、`a.get(index)` 和其他只读方法按 E2 借用 `a`，所以 index、其余实参和回调都不得改动 `a`。`ref` 方法和下标赋值先绑定根 place 一次，不提前读取容器的值，也不建立独占访问；全部实参或 index、RHS 求值完成后，才对该 binding 的**当前值**建立独占访问。若实参或 RHS 改绑同一根变量，修改作用于新值，并按新长度检查边界。因此 `a[i] = f()` 和 `a.push(f())` 里的 `f` 可以改动 `a`；`a.push(a[0])` 也合法，元素在修改之前已经取出。

<!-- xr-source:example eval-order-lent-argument -->
```xray @error=E0382
fn total(list: Array<i64>, extra: i64) -> i64 {
    return list[0] + extra
}

fn grow(list: ref Array<i64>) -> i64 {
    list.push(1)
    return len(list)
}

fn main() {
    var list = [1, 2]
    const before = list
    print(total(before, grow(ref list)))    // 可以：读的是 before
    print(total(list, grow(ref list)))      // error: list 正借给 total
}

main()
```
<!-- /xr-source -->

**E6（复合赋值）**：`place op= rhs` 等价于 `place = place op rhs`，**但 place 的每个子表达式只求值一次**。求值顺序为：place 子表达式 → 读取 place → `rhs` → 计算 → 写回 place。`x++` / `x--` 等价于 `x += 1` / `x -= 1`，遵循同一规则。复合赋值的目标可以是变量、成员或元素（见 §3.4）；`++` / `--` 只作用于变量。

**E7（字面量）**：Array / Set / tuple 元素按源码顺序求值；Map 与对象字面量按源码顺序逐项求值，每项内 key 先于 value；展开 `...` 在其出现位置按序求值。

**E8（字符串插值）**：插值片段按源码从左到右求值。

**E9（match）**：scrutinee 先于任何 arm 求值，且只求值一次。arm 按源码顺序尝试；`if` 守卫只在其所属模式已匹配时求值。

**E10（切片与范围）**：`a[lo:hi]` 依次求值 a → lo → hi；`lo..hi` 与 `lo..=hi` 依次求值 lo → hi。

**E11（语句）**：语句按源码顺序求值。`defer` 在注册处建立静态 cleanup 边，块内外部绑定在 cleanup 执行时读取；执行时机见 §4.9。

<!-- xr-source:example eval-order-rules -->
```xray @run
fn t(tag: string, v: i64) -> i64 { print(tag); return v }
fn add(a: i64, b: i64) -> i64 { return a + b }
fn pick(tag: string) -> fn(i64, i64) -> i64 { print(tag); return add }

class Counter {
    hits: i64 = 0
}

fn mk(tag: string) -> Counter { print(tag); return Counter() }

// E2：被调表达式先于实参
var sum = pick("callee")(t("arg1", 1), t("arg2", 2))   // callee, arg1, arg2

// E5：place 子表达式先于右值
var arr = [0, 0, 0]
arr[t("index", 0)] = t("value", 5)                     // index, value

// E6：复杂 receiver 只求值一次
mk("receiver").hits += t("delta", 1)                   // receiver, delta
```
```output
callee
arg1
arg2
index
value
receiver
delta
```
<!-- /xr-source -->

### 3.1 优先级与结合性

完整优先级表（自**高至低**；同级运算符按结合性分组）：

| 级 | 运算符 | 结合性 | 说明 |
|--|--|--|--|
| 17 | `(...)` `[...]` `.x` `?.x` `?[...]` `f()` `e!` | 左 | 后缀：分组、索引、成员、可选链、调用、强制解包 |
| 16 | 前缀 `-` `+` `!` `~` `move` `await` `go` `unsafe` `comptime` | 右 | 一元前缀 + 协程/FFI/编译期边界操作 |
| 15 | `as` `is` | 左 | 类型转换 / 检查（`as T?` 安全形式靠目标类型可空，非独立 `as?` 运算符） |
| 14 | `*` `/` `%` | 左 | 乘除取模 |
| 13 | `+` `-` | 左 | 加减 |
| 12 | `<<` `>>` | 左 | 移位 |
| 11 | `..` `..=` | 无 | 范围：端点是算术表达式，故 `0..n+1` = `0..(n+1)`；非结合，`a..b..c` 是语法错误 |
| 10 | `<` `<=` `>` `>=` | 左 | 关系比较 |
| 9 | `==` `!=` | 左 | 相等比较 |
| 8 | `&` | 左 | 位与 |
| 7 | `^` | 左 | 位异或 |
| 6 | `\|` | 左 | 位或（亦用于 union 类型） |
| 5 | `&&` | 左 | 逻辑与（短路） |
| 4 | `\|\|` | 左 | 逻辑或（短路） |
| 3 | `??` | 左 | 空值合并 |
| 2 | `? :` | 右 | 三元 |
| 0 | `,`（仅 `match` 多值、参数列表等特定位置）| — | 不是真正运算符 |


### 3.2 一元表达式

<!-- xr-source:grammar 004-3-expressions-grammar-01 -->
```ebnf
UnaryExpr ::= ('-' | '+' | '!' | '~') UnaryExpr
           |  TryExpr
           |  'copy' UnaryExpr
           |  'move' UnaryExpr
           |  'await' UnaryExpr
           |  GoExpr
           |  'unsafe' Block
           |  PostfixExpr
```
<!-- /xr-source -->

| 运算符 | 适用类型 | 结果类型 | 备注 |
|--|--|--|--|
| `-x` | 数值 | 同 | 负号；浮点 NaN 保留 |
| `+x` | 数值 | 同 | 标识，几乎无用 |
| `!x` | `bool` | `bool` | 逻辑非；**不接受非 bool**（不像 JS） |
| `~x` | 整数 | 同 | 按位取反 |
`++` / `--` **不是表达式**：`var y = x++`、`f(x++)`、`a[i++]`、`return x++` 等表达式位置均编译报错。语句级自增/自减见 §4.1。

#### `unsafe { }`

`unsafe { ... }` 是显式 FFI/裸指针边界表达式。块内允许调用 `extern "C"` 函数和 `unsafe fn`（§5.2）、读取/写入 `Ptr<T>` / `MutPtr<T>` 指向的外部内存，以及调用需要裸指针解引用的 `deref()`。

<!-- xr-source:example 004-3-expressions-example-002 -->
```xray @fragment
unsafe extern "C" {
    fn malloc(n: usize) -> MutPtr<u8>
    fn free(p: MutPtr<u8>)
}

var p = unsafe { malloc(1) }      // 块的最后一个表达式作为结果
unsafe {
    p[0] = 7                      // MutPtr 写入必须在 unsafe 内
    print(p.deref())              // 解引用必须在 unsafe 内
    free(p)                       // extern 调用必须在 unsafe 内
}
```
<!-- /xr-source -->

`unsafe` 不改变表达式的结果类型；多语句块的最后一个表达式语句产生块值，否则结果为 `()`。`unsafe` 也不关闭普通类型检查：`Ptr<T>` 仍不可写，`MutPtr<T>` 才能写入；空指针、越界、生命周期和对齐由调用方负责。

许可只覆盖直接写在块里的代码。块中的闭包和 `defer { }` 有自己的函数体，体内的上述操作要另写 `unsafe { }`；`unsafe fn` 的函数体同样如此。

#### `comptime expr` / `comptime { ... }`

`comptime` 要求一个关闭的表达式或块在编译期间求值。普通Source先构造真实XIR，经完整Built/Checked、特化复验和Lowered后，进入唯一有界CTFE服务；结果再由独立普通Source重放并完整检查。失败是带源位置的编译错误，不退回运行期、AST evaluator或宿主执行。普通函数能否在运行期调用，不由它是否通过CTFE准入决定。

允许的普通函数调用、高阶调用、有限递归与循环使用同一数值/CFG核。完整可达闭包包括实际函数值和cleanup目标；尚未执行的可达body也必须准入，函数类型的承诺不授予确定性。编译期私有局部状态、临时分配、真实ref与cleanup受相同拥有、借用和资源检查。外部可变模块状态、时钟/熵/环境、文件/网络/进程I/O、调度同步、未知extern及任意native调用不准入。

可导出结果是准入的标量、String、Unit、Tuple、Nullable、Array及关闭的struct/enum数据；有限递归nominal数据遵守§17.68。内部Class/Function/Cell等可以按其专属规则参与计算，但其身份或外部资源句柄不能成为常量结果。私有字段的常量重放使用§17.67的真实声明绑定，不给使用方私有构造权。类型描述与派生服务不由此成为任意CTFE值或字段权限。

在函数体中，已知整数局部绑定 `const k = 1` 可直接用于 `pair[k]`。`comptime k` 会建立独立的求值作用域，当前不能读取外围局部绑定。求值器不运行模块的初始化。整数、bool 或 rune 类型的模块 `const`，初值在编译期已知时可以读取；其他模块 `const` 和模块 `var` 目前仍被拒绝。要强制执行计算，可以把所需局部声明放在同一 `comptime { ... }` 块内。

<!-- xr-source:example 004-3-expressions-example-003 -->
```xray @check
fn fact(n:i64)->i64 { return n==0 ? 1 : n*fact(n-1) }
export fn run()->i64 { return comptime fact(6) }
```
<!-- /xr-source -->

块内的普通局部声明、赋值、条件与循环仍按普通Source语义检查。最后一个表达式语句产生块值；空块或以普通语句结束的块产生Unit。`return`不能从comptime块跳回外围函数，且不能以它替代尾表达式。块不隐式捕获外围运行期局部变量或参数。泛型源作用域中的comptime不捕获外围运行期值。外围类型参数保留原lexical含义；依赖它们的Program表达式先进入普通泛型检查，经实际特化和唯一Lowered CTFE逐关闭实例执行，再以完整规范键接回私有literal provider（17.78）。自身完全关闭的thunk仍按17.71执行。Library未来泛型实例仍待完整重定位，不能以一个站点单一Value或运行期fallback代替实际结果。

<!-- xr-source:example 004-3-expressions-example-004 -->
```xray @check
fn noop() {}
export fn run()->i64 { return comptime { comptime noop(); 42 } }
```
<!-- /xr-source -->

步骤、整个调用栈的深度/frame、临时堆、逻辑输出和类型/字段遍历都向原编译作业收费，返回与失败不重置累计费用。无限循环、深递归或巨大输出会确定性地拒绝并保全空结果，墙钟watchdog另记环境失败。准入、target/profile、完整预算、输出policy2、失败清理及独立重放细则见§17的CTFE执行条款。

### 3.3 二元表达式

<!-- xr-source:grammar 004-3-expressions-grammar-02 -->
```ebnf
BinaryExpr ::= UnaryExpr (BinOp UnaryExpr)*
BinOp ::= '+' | '-' | '*' | '/' | '%'
       | '&' | '|' | '^' | '<<' | '>>'
       | '<' | '<=' | '>' | '>='
       | '==' | '!='
       | '&&' | '||'
       | '??'
```
<!-- /xr-source -->

#### 3.3.1 算术运算符

下表列出内置运算。用户类型可以按 §5.9 声明二元 `+`、`-`、`*`、`/`、`%` 和一元 `-`。运算符按操作数的确切类型静态选择，无隐式加宽。先求左操作数，再求右操作数，右边的求值不会改变已经取得的左操作数。

数值字面量没有自己的类型时，按运算符、参数位置和另一个操作数的确切类型，找出该位置可用的数值类型。小数字面量只考虑浮点类型。只有一种就取该类型。有多种时，整数字面量取 `i64`，小数字面量取 `f64`。候选中没有相应的默认类型就报错。已定型的变量必须精确匹配，必要时用 `as` 显式转换。

复合赋值 `a += b` 使用 `a + b` 的结果，结果类型必须与 `a` 相同。赋值目标只定位一次，原值在求 `b` 前读取。`-=`、`*=`、`/=`、`%=` 同理。

| 运算符 | 同类整数 | 同类浮点 | 可无损加宽的数值 | 整数×浮点 | string / 其他 |
|--|--|--|--|--|--|
| `+` | 原整数类型 | 原浮点类型 | 唯一较宽类型 | ❌（需显式 `as`） | `string + string` 拼接；其他 ❌ |
| `-` | 原整数类型 | 原浮点类型 | 唯一较宽类型 | ❌（需显式 `as`） | ❌ |
| `*` | 原整数类型 | 原浮点类型 | 唯一较宽类型 | ❌（需显式 `as`） | ❌ |
| `/` | 原整数类型（整除） | 原浮点类型 | 唯一较宽类型 | ❌（需显式 `as`） | ❌ |
| `%` | 原整数类型 | ❌ | 唯一较宽整数类型 | ❌ | ❌ |

“可无损加宽”仅指同符号整数链和 `f32 → f64`。一个直接数值字面量可由另一已定型操作数取得唯一上下文；两个已定型操作数不存在 C 风格 usual arithmetic conversions。

只由字面量组成的操作数没有自己的类型。这类操作数由数值字面量经括号、一元 `-` 与 `~`、算术与位运算、移位的左操作数，或两个分支都如此的条件表达式构成。另一操作数有自己的类型时，其中每个字面量都取该类型，整个操作数按该类型计算；另一操作数怎样写、外层期望什么类型，都不影响这一点。例如 `a` 为 `i32` 时，`a * (1 + 2)` 与 `-a * (1 + 2)` 都按 `i32` 计算。两个操作数都只由字面量组成时，才采用外层数值上下文，没有上下文则取默认类型。其中的条件和移位次数各自定型，求值仍从左到右。

**特殊语义**：
- `i64 / 0` → 运行时抛 `XR_ERR_DIV_BY_ZERO` (E0420)。
- `i64 % 0` → 运行时抛 `XR_ERR_MOD_BY_ZERO` (E0421)。
- 结果类型为 `f64`/`f32` 的除法遵循 IEEE-754：`1.0 / 0.0` 产生 `+inf`，`-1.0 / 0.0` 产生 `-inf`，`0.0 / 0.0` 产生 `NaN`；用 `math.isNaN(x)` 检测 NaN。
- `%` 仅接受整数操作数；f64 的求模（如 `5.0 % 2.0`）是编译错误 `E0324`。
- 整数溢出：见 §2.3.1。
- `string + string` 拼接的时间复杂度为 O(n)。循环追加和已有片段的拼接见 §14.15。
- `rune` 是独立的 Unicode scalar 类型，不参与算术；需要码点时显式写 `i64(c)`。

#### 3.3.2 位运算

`&` `|` `^` `~` `<<` `>>`

- 仅作用于整数类型。
- 所有定宽整数的移位计数取模 64，包括负数计数。结果保留左操作数类型：窄整数左移后按位宽截断；有效计数达到或超过其位宽时，右移结果为零或有符号负数的 -1。例如 `u8` 值 1 左移 8 位为 0，左移 64 位为 1。
- `>>` 是**算术右移**（保留符号位）。无符号类型使用对应的 exact 类型（`u8` / `u16` / `u32` / `u64`）。
- bool 不参与位运算（用 `&&` `||`）。
- `rune` 不参与位运算；需要码点时显式写 `i64(c)`。

#### 3.3.3 比较运算符

| 运算符 | 语义 |
|--|--|
| `==` | 值相等。数值操作数必须同型或存在唯一无损共同类型；整数与浮点、不同符号整数之间必须先显式转换。字符串按内容比较。用户类型可声明 `operator ==` 或派生 `Eq`（§5.9）。 |
| `!=` | `==` 的反 |
| `<` `<=` `>` `>=` | 数值、字符串和满足 `Comparable` 的类型支持次序比较（§9.2）。 |

**与 JS / C 的区别**：xray 的 `==` 不做 string↔number 转换，也不做整数↔浮点或符号变化的隐式提升。

比较用户类型时，两边的类型及其实参必须完全一致。先求左操作数的值，再求右操作数的值，各一次。即使交换参数，或右边改变了左边读取的变量，比较使用的仍是先前取得的值。`a != b` 将 `a == b` 的结果取反，`a > b` 计算 `b < a`。对手写的 `<`，`a <= b` 等同于 `!(b < a)`，`a >= b` 等同于 `!(a < b)`。

`==` 和 `expectEqual` 对浮点数采用 IEEE 相等关系。NaN 与任何值都不相等，正负零相等。包含 NaN 的浮点次序比较一律为 `false`。容器查找和排序另按同值关系处理 NaN（§9.2、§14.7）。

元组逐项比较。相等要求每项相等。决定次序时，找到第一对不相等的成员就用它们的次序比较结果，后续成员不再参与。若这一对无序，`<`、`>`、`<=`、`>=` 均为 `false`。所有成员都相等时，`<=` 和 `>=` 为 `true`。派生比较也遵循此规则（§5.9）。

两边都是元组字面量时，先从左到右求完左边的全部成员，再同样求完右边的全部成员，最后比较。成员只借用，无须创建元组或复制数组。即使成员不可复制，也可以这样比较。

#### 3.3.4 逻辑运算符

`&&` `||`：

- 两操作数**必须**是 `bool` 类型（编译期检查）。
- 短路求值：`false && X` 不求值 `X`；`true || X` 不求值 `X`。
- 结果类型 `bool`（不像 JS 返回操作数）。
- **收窄继承（§2.13 N-5）**：`e1 && e2` 的 `e2` 在 `e1` 的 true 事实下分析，`e1 || e2` 的 `e2` 在 `e1` 的 false 事实下分析。因为 `T?` 不能直接作条件，`a != null && a.f` 与 `a == null || a.f` 是处理可空值的标准写法。

#### 3.3.5 空值合并 `??`

<!-- xr-source:example expr-null-coalesce -->
```xray @check
var nullable_expr: i64? = null
var default_value = 5
var v = nullable_expr ?? default_value
```
<!-- /xr-source -->

- 当 `nullable_expr` 为 `null` 时返回 `default_value`，否则返回 `nullable_expr` 本身。
- **短路**：`default_value` 只在前者为 null 时求值。
- 类型推导：若 `nullable_expr: T?` 且 `default_value: T`，结果类型 `T`（非空）。
- 仅作用于可空类型；对 `T`（非空）使用 `??` 是编译警告/错误。

### 3.4 赋值与复合赋值

<!-- xr-source:grammar 004-3-expressions-grammar-03 -->
```ebnf
Assignment ::= AssignLValue '=' Expression
            |  AssignLValue CompoundOp Expression
            |  '(' TupleAssignTarget ',' (TupleAssignTarget (',' TupleAssignTarget)* ','?)? ')' '=' Expression
AssignLValue ::= Identifier | MemberAccess | IndexAccess
TupleAssignTarget ::= Identifier | '_'
CompoundOp   ::= '+=' | '-=' | '*=' | '/=' | '%='
               | '&=' | '|=' | '^=' | '<<=' | '>>='
```
<!-- /xr-source -->

**语义**：
- **A1（赋值是语句）** 赋值与复合赋值只执行一次存储，不产生值；加括号不能使它成为表达式。它可以独立成句，可以作 `for` 的初始化或步进项，也可以作 `match` 分支体，条件是该 `match` 的值不被使用。其他位置都是编译错误（`E0207`），包括链式 `a = b = c`、初始值 `var n = (a += 3)`、`return (a = b)`、条件 `if (ok = true)`、实参 `f((n = 1))`、闭包的返回表达式 `(x) => n = x`，以及需要给出值的 `match` 分支。两个名字取同一个值时写两条语句：先 `b = make()`，再 `a = b`。
- **A2（存储顺序）** Array 赋值保存逻辑副本。所有可能失败的持有工作先于存储提交，提交后再释放被替换的旧值。失败不回滚此前完成的右侧副作用。
- `x op= y` 等价于 `x = x op y`，但 `x` 的每个子表达式只求值一次（重要：`obj.f += 1` 不会调用 `f` 的 getter 两次；`mk().f += 1` 只调用 `mk()` 一次）。完整时序见 §3.0 E6。
- **元素作复合赋值的目标**：`a[i] op= v` 与 `m[k] op= v` 的容器表达式和下标各求值一次，然后读取元素，再求值 `v`。下标越界或键不存在时，读取即 panic，不再求值 `v`；`m[k] += 1` 不会补建缺失的键。写回与 `a[i] = r` 相同：作用于该 binding 的**当前值**，并重新检查边界。结果必须恰为元素类型，不隐式收窄；元素可空时须先确认非空。`Array`、`Map`、定长数组和 `MutSlice` 的元素适用同一规则。Tuple 元素不可变（`E0373`），只读 `Slice` 的元素和字符串的字节都不能作目标。
- 不能赋值给 `const`（编译错误 `E0353`）。
- 平坦 Tuple 解构赋值是语句，例如 `(a, b) = (b, a)`。每个非 `_` 目标必须是已初始化、可写且彼此不同的标识符；不声明新名字。右值只求值一次，必须是精确相同元数的 Tuple，每个被保存字段的类型须与目标绑定完全相同。全部字段投影先于任何目标写入，随后按目标源码顺序沿普通赋值路径保存。`_` 取得并丢弃对应字段而不建立绑定。持有和释放遵循普通值语义；不额外承诺多次存储的运行期事务回滚。
- 本解构赋值子集不接受 Array、对象、rest、嵌套或成员/索引目标；普通单目标成员/索引赋值不受影响。singleton 左侧保留逗号，例如 `(a,) = (1,)`。


**特殊**：
- 普通 read 参数允许读取值并保存可复制的值，含容器的值写 `copy` 才能保存（§2.14.3）；不允许通过该参数修改值语义部分；class 引用仍可调用修改对象身份的方法。`ref` 参数授予 place 的独占可写访问；声明为 `move` 的参数转移不可复制资源的持有权。
- 数组/Map 元素：`a[i] = v` 调用内置 setter；用户类型不能定义下标。

### 3.5 三元 `? :`

<!-- xr-source:grammar 004-3-expressions-grammar-04 -->
```ebnf
TernaryExpr ::= NullCoalesceExpr ('?' Expression ':' Expression)?
```
<!-- /xr-source -->

<!-- xr-source:example 004-3-expressions-example-006 -->
```xray @check
var a = 3
var b = 5
var max = a > b ? a : b
```
<!-- /xr-source -->

- **右结合**：`a ? b : c ? d : e` = `a ? b : (c ? d : e)`。
- 条件必须是 `bool`。条件恰好求值一次，只执行被选择的分支；两个分支都参与静态检查，包括常量条件未选中的分支。
- 两分支类型统一：取共同超类型（或 union）。无外部上下文的同符号整数分支先独立定型，再取较宽类型；仅在选中路径转换。直接分支字面量独立默认i64。
- **收窄（§2.13 N-7）**：条件的 true 事实在 `then` 分支生效，false 事实在 `else` 分支生效，与 `if` 一致：`a != null ? len(a) : 0` 合法。

### 3.6 空合并 `??` 与可选链 `?.` / `?[`

详见 §3.3.5（`??`）与下方（`?.` / `?[`）。

#### 可选链 `?.` / `?[`

<!-- xr-source:grammar 004-3-expressions-grammar-05 -->
```ebnf
OptionalChain ::= Primary ('?.' Identifier | '?.' '(' ArgList? ')' | '?[' Expression ']')+
```
<!-- /xr-source -->

<!-- xr-source:example expr-optional-chain -->
```xray @check
struct Address { street: string }
struct User { address: Address }

fn read(user: User?, arr: Array<i64>?, callback: (fn(i64) -> i64)?) {
    var address = user?.address     // 可选属性访问
    var item = arr?[0]              // 可选索引
    var value = callback?.(1)       // 可选函数调用
    var road = user?.address.street // 整链短路：user 为 null 时结果为 null
}
```
<!-- /xr-source -->

**语义**：
- 若 `?.` 或 `?[` 左侧为 `null`，**整条后缀链**短路返回 `null`，链上后续的 `.` / `[` / `(` 一律不求值。
- `?.` 用于属性访问、方法调用和函数调用：`obj?.prop`、`obj?.method()`、`func?.(args)`。
- `?[` 用于索引访问：`arr?[0]`。与普通索引 `arr[0]` 对称，只需在 `[` 前加 `?`。
- `func?.(args)` 在函数值为 `null` 时不求值实参，直接返回 `null`。
- **整链短路**：`a?.b.c.d` 等价于「`a` 为 `null` 时结果为 `null`，否则求值 `a.b.c.d`」。链中每个 `?.` 都是一个短路点；短路点之后的 `.` 不再需要 `?`，也**不会**产生 `E0379`——因为它只在前缀非 null 时求值。
- 若链中某一段自身返回可空值（`a?.b` 中 `b: T?`），则对该值继续用 `.` 访问仍需 `?.`：短路只覆盖 `?.` 左侧为 null 的情形，不覆盖右侧结果为 null 的情形。
- 结果类型：整条链的类型加 `?`（若已经 `?` 则保持）。§2.13 N-13。

### 3.7 强制解包 `!`

> 完整错误处理语义见 §8。本节只列表达式语法与简要语义。

#### 强制解包 `expr!`

<!-- xr-source:example 004-3-expressions-example-008 -->
```xray @check
var nullable_int: i64? = 42
var v: i64 = nullable_int!      // null 时触发强制解包 panic (E0413)
```
<!-- /xr-source -->

仅当编译期可确定 `expr` 是可空类型 (`T?`) 时合法；对非空类型 `T` 使用 `!` 是编译错误。

`expr` 是位置时，`expr!` 也是位置，指可空值里面的那个值。它可以就地改写，也可以作 `ref` 实参；是否为 `null` 在改写时检查，晚于下标和其余实参的求值，与下标越界的检查相同。已收窄的名字不必写 `!`：

<!-- xr-source:example force-unwrap-place -->
```xray @run
fn extend(target: ref Array<i64>) { target.push(3) }

fn edit() {
    var items: Array<i64>? = [1]
    items!.push(2)              // 就地追加
    extend(ref items!)          // 借出数组，而不是可空的绑定
    if (items != null) {
        items[0] = 9            // 收窄之后不需要 `!`
        print(items)            // [9, 2, 3]
    }
}
edit()
```
```output
[9, 2, 3]
```
<!-- /xr-source -->

### 3.8 `as` / `is`

#### `is` 运行时类型检查

<!-- xr-source:grammar 004-3-expressions-grammar-06 -->
```ebnf
IsExpr ::= UnaryExpr 'is' Type
```
<!-- /xr-source -->

<!-- xr-source:example 004-3-expressions-example-009 -->
```xray @check
struct User { name: string }

fn show(v: User | string) {
    if (v is User) {
        // 此分支内 v 窄化为 User
        print(v.name)
    }
}
```
<!-- /xr-source -->

- 结果类型 `bool`。
- **类型守卫**：`v` 是简单绑定时，分析器按 §2.13 N-4 / N-6 在 true 分支把 `v` 收窄为与 `T` 的交，在 false 分支移除该交集。
- 适用于 union、可空、class 层级与 `JSON.Value` 运行期类别检查。
- **定宽数值类型**：动态擦除后的值只保留 i64 / f64 两个族，不保留位宽，因此 `v is i32` 问的是"该值能否被 `i32` 精确表示"——这是擦除后唯一可回答的形式。`is i64` / `is f64` 对整个族恒为真；`v as T?` 用同一个判定，不通过时返回 `null`。

#### `as` 类型转换

<!-- xr-source:grammar 004-3-expressions-grammar-07 -->
```ebnf
AsExpr ::= UnaryExpr 'as' Type
        |  UnaryExpr 'as' Type '?'
```
<!-- /xr-source -->

<!-- xr-source:example 004-3-expressions-example-010 -->
```xray @pending
fn cast(v: JSON.Value) {
    var n = v as i64           // 失败抛 TypeError
    var m = v as i64?          // 失败返回 null（"as nullable" 安全形式）
}
```
<!-- /xr-source -->

| 形式 | 失败行为 | 用途 |
|--|--|--|
| `expr as T` | 浮点到整数越界时 panic `E0422`；其余转换不会失败 | 数值之间，以及数值、`bool`、`rune` 到 `string` |
| `expr as T?` | 返回 `null` | 把 `JSON.Value` 读成数值、`bool` 或 `string` |

**支持的转换**：
- 数值之间：整数到整数按目标位宽取模后按目标有符号性解释；整数到浮点和 `f64 → f32` 使用 IEEE-754 round-to-nearest, ties-to-even；浮点到整数向零截断，NaN、无穷大或越界时 panic `E0422`。数值转换只使用 `expr as T`，不用 nullable 形式。
- `JSON.Value →` 标量类型，只用 `expr as T?`（运行期类别检查）；复合解码使用 `JSON.decode<T>`。

其他转换是编译错误 `E0352`。取出 union 的成员写 `is` 检查或 `match`，它们在成立的分支里收窄类型。父类的值不能转成子类。

### 3.9 范围 `..` / `..=` 与展开 `...`

#### 范围 `a..b` / `a..=b`

<!-- xr-source:grammar 004-3-expressions-grammar-08 -->
```ebnf
RangeExpr   ::= ShiftExpr (('..' | '..=') ShiftExpr)?
```
<!-- /xr-source -->

<!-- xr-source:example expr-range -->
```xray @check
var halfOpen = 0..10   // 左闭右开（包含 0，不包含 10）
var closed = 0..=10    // 闭区间（包含 0 和 10）
var r = 1..100
var n = 10
for (i in 0..n) { print(i) }
for (i in 0..=n) { print(i) }
for (i in 0..n+1) { print(i) }   // 端点先算：0..(n+1)
```
<!-- /xr-source -->

- **类型 `Range<T>`，`T` 由两端决定**，是八种定宽整数之一：
  - 两端类型相同，取这个类型；一端只由字面量组成，取另一端的类型。`n` 为 `u8` 时，`0..n` 是 `Range<u8>`。
  - 两端同为有符号或同为无符号而宽度不同，取较宽的那个。
  - 两端都只由字面量组成，取所在位置要求的 `Range<T>`；没有要求时是 `Range<i64>`。
  - 所在位置要求 `Range<T>` 时，两端各自按 `T` 检查，可以像其他整数那样加宽。
  - 有符号与无符号混用，或有一端是浮点数，报 `E0324`；用 `as` 换算其中一端。
- 已有的区间不会改变类型：`Range<i32>` 的值不能当作 `Range<i64>`。
- `for-in` 的变量、`start`、`end`、`contains` 的参数和 `toArray()` 的元素都是 `T`；`len(range)` 与 `count()` 是 `i64`。
- `range[i]` 是从起点数第 `i` 个值，类型是 `T`；`i` 是 `i64`，有效范围是 `0 <= i < len(range)`，越界是 panic（`E0430`）。
- **优先级（见 §3.1）**：`..` / `..=` 比所有算术运算符（`* / % + - << >>`）都松，故端点先结合——`0..n+1` 是 `0..(n+1)`，`1..2*3` 是 `1..(2*3)`；它比比较与逻辑运算符紧，故 `0..n == 0..m` 是 `(0..n) == (0..m)`。
- **非结合**：范围不能链式书写，`a..b..c` 是语法错误；确需嵌套时给端点加括号。
- `a..b` 是半开区间 `[a, b)`：`a` 包含、`b` 不包含。
- `a..=b` 是闭区间 `[a, b]`：两端都包含。终点可以是 `T` 的最大值，迭代不会越过它：`Range<u8>` 的 `0..=255` 恰好有 256 个数。
- `for-in`、`Range.contains`、`len(range)`、`Range.toArray()`、`match` 中的范围模式全部遵循对应端点语义。
- 主要用途：`for-in` 循环、模式匹配中的范围判定。

#### 展开 `...`

仅在以下位置使用：
- **函数和方法的 rest 参数声明**：`fn f(...args: i64)`，方法写 `f(...args: i64)`
- **函数调用展开**：`f(...args)` 接受静态 arity 已知的 Tuple；真实 rest 调用还允许一个最后的 `Array<T>` 展开，见下。
- 静态 Tuple 调用展开按书写顺序单次求值并保存源 tuple，再将字段放入声明的逻辑参数位置；它不是运行期可变参数调用。展开后的总 arity、普通泛型推导、期望类型转换及尾部默认参数都由原调用声明检查，默认参数在所有显式实参之后执行。空 tuple/Unit 展开贡献零个实参但保留求值效果。展开字段是普通 READ 值，不能替代 `ref` 实参或凭存储实现获得借用权限；同一调用中另写的 `ref` 仍须指向真实具名 place，所有实参求值完成后才开始该调用的借用。挂起和错误沿普通调用规则，不重复求值已保存的展开源，也不撤销此前副作用。
- 动态 Array 展开只填真实 rest 尾部，不能补固定参数，也不能用于普通末尾 Array 参数或固定元数调用。至多一个，且必须是最后一个实参；普通 rest 实参可在它之前。展开源必须为精确 `Array<T>`，不接受 Slice、MutSlice 或整体 `Array<U>` 隐式转换。源从求值起借用到 rest 数组构造完（§3.0 E2）。静态 Tuple 字段仍按对应位置转换，rest 元素按 T 检查，最终只发布完整拥有式 Array。分配、挂起、抛错和失败清理沿普通规则，不重求值或回滚此前副作用。
- 原生 Array 的值参数方法沿同一展开与转换规则；接收者先于参数求值。查询方法从求值接收者起借用它，参数不得改动它（§3.0 E2）；修改方法先绑定真实可写 place，参数完成后再使用该根的当前值，参数可以重绑它。展开不增加方法的可写权限，`concat` 的每个参数仍须满足同一精确 `Array<T>`。
- **tuple 字面量展开**：`(head, ...tail)`，展开源必须是静态 arity 已知的 tuple。
- tuple 展开在其书写位置单次求值，按源 tuple 的静态字段顺序接入结果；普通元素和每个展开字段仍按其结果位置执行既有上下文类型检查与转换。嵌套的 tuple 字面量展开可以消费外层对应位置的上下文，不能靠运行期值决定字段数。`()` 展开零个字段，但其求值副作用保留；一个普通 `()` 元素仍占一个 Unit 字段。展开后的总字段数须与期望 tuple 精确匹配；零字段结果为 Unit，单字段结果仍是单元素 tuple。值复制、class/同步身份、挂起、错误及失败清理沿普通规则，不发布部分结果或撤销此前副作用；无约束泛型不能凭实例化实参假设自己是 tuple。
- **数组字面量展开**：`[...a, x, ...b]`，展开源必须是数组，运行期拼接成新数组（O(n)）。
- 数组展开沿普通 `Array<T>` 拼接的精确元素类型合同；期望 `Array<T>` 时，展开源须为同一 `Array<T>`，普通元素按既有 `T` 上下文检查，不隐式转换整个 `Array<U>`。没有期望类型时沿既有字面量推导规则确定 `T`。所有普通元素与展开源按书写位置各求值一次，再构造结果。普通元素自成一份，后续表达式的重绑或写入不影响它；展开源借用到结果构造完，后续元素不得改动它（`E0382`，§3.0 E2）。挂起、错误和失败清理使用普通调用与所有权规则，失败不发布部分结果且不撤销已完成的副作用。结果与输入可独立修改，嵌套值按值复制，class/同步身份只复制引用；不承诺保留源数组容量。
- **Map 展开**：`{...base, "x": 1}` 按书写顺序覆盖；**struct 展开**：`T{...src, field: value}` 按固定目标字段检查，显式字段优先。具体规则见 §3.10。

<!-- xr-source:example expr-spread-collections -->
```xray @check
var a = [1, 2]
var b = [3, 4]
var nums = [...a, 99, ...b]            // [1, 2, 99, 3, 4]

var base = {"x": 1, "y": 2}
var point = {...base, "y": 20, "z": 3}   // { x: 1, y: 20, z: 3 }
```
<!-- /xr-source -->

### 3.10 字面量构造

表达式位置的 `{` 开始 Map 字面量；语句开头及 `=>` 后紧跟的 `{` 开始块。直接返回 Map 写 `x => ({"key": x})`。struct 字面量必须有类型名前缀，字段名不作变量求值。`#{}`、`#[]`、匿名结构对象及字段简写均不属于语言语法。

<!-- xr-source:grammar 004-3-expressions-grammar-09 -->
```ebnf
ArrayLit ::= '[' (ArrayElem (',' ArrayElem)* ','?)? ']'
ArrayElem ::= '...' Expression | Expression
MapLit   ::= '{' (MapEntry (',' MapEntry)* ','?)? '}'
MapEntry ::= '...' Expression | Expression ':' Expression
StructLit ::= NamedType '{' (StructEntry (',' StructEntry)* ','?)? '}'
StructEntry ::= '...' Expression | Identifier ':' Expression
```
<!-- /xr-source -->

<!-- xr-source:example expr-array-lit -->
```xray @check
var a = [1, 2, 3]
var emptyArray: Array<i64> = []
var mixed: Array<i64 | string> = [1, "hello"]
```
<!-- /xr-source -->

<!-- xr-source:example expr-map-lit -->
```xray @check
const KEY = "name"
var m = {KEY: 1, "age": 2}
var empty: Map<string, i64> = {}
var defaults = {"timeout": 30, "retries": 3}
var config = {...defaults, "retries": 5}
```
<!-- /xr-source -->

<!-- xr-source:example expr-set-lit -->
```xray @check
var s = Set([1, 2, 3])
var emptySet = Set<i64>()
```
<!-- /xr-source -->

<!-- xr-source:example expr-struct-lit -->
```xray @check
struct Point { x: i64; y: i64 }
var p = Point{x: 1, y: 2}
var moved = Point{...p, x: 10}
```
<!-- /xr-source -->

#### 键、上下文与重复

- Map 键是任意表达式，先求键、再求值；条目与展开源按书写顺序各求值一次。裸标识符取其绑定的值。未定义的裸键附提示：若想写字符串键，使用 `"name"`。
- 空 Array、Map 与无类型实参的 Set 构造需要类型上下文。没有上下文时，Array 元素须有同一类型，Map 的键和值分别须有同一类型；不自动生成联合类型。有上下文时沿用该类型的转换规则；`JSON.Object` 中标量值按已有 JSON widening 进入 `JSON.Value`。
- 两个显式键在既有键等价关系下相同就是重复。字符串、整数、rune、bool 字面量、无载荷 enum 变体、`comptime` 表达式，以及持有该键类型的 §5.1.2 编译期常量名（含整数运算或常量字符串拼接的结果），是由语法确定的编译期键；这类键的重复报 `E0325: duplicate key "name" in Map literal`。主位置在后一个键，note `the key first appears here` 指向前一个。
- 其他重复在构造时 panic E0434，消息含键及两个显式项的位置，例如 `duplicate key "name" in Map literal (entries at app.xr:3:12 and 3:24)`。检查复用插入时已有的命中结果，不额外查询；来源位置的存储与失败清理由构造器负责。
- Map 展开按书写顺序覆盖。展开项与显式项相互覆盖不触发重复错误；两个显式项即使被展开隔开也必须互不相同。

#### struct 展开

`T{...src, field: value}` 中来源必须是 struct。来源的每个字段须为 T 中同名、同类型的字段；class、Map、tuple 或含额外字段的来源被拒绝。T 的每个字段来自显式字段或唯一一个提供它的来源；显式字段优先于全部来源，与书写先后无关。两个来源提供同一字段且没有显式字段覆盖时报错；没有显式值或来源的字段按 §5.4 的既有声明默认值与可空字段缺省规则处理，仍未得到值的必需字段报错。所有来源与显式表达式仍按书写顺序各求值一次。

展开不可复制的结构体时，必须把值交给新结构体。即使所有字段都是整数，`Token{...a}` 也不能再造一份 `move struct Token`（`E0397`）。拥有 `a` 时写 `Token{...move a}`，之后不能再使用 `a`。

这只是目标类型写明的逐字段构造，不产生结构化身份、宽度子类型、隐式 interface 实现或 struct 解构，也不改变 struct 已有的字段缺省规则。

#### 类型不一致的诊断

无上下文且无法取得同一类型时，报一个 E0326，主位置为第一个与首值不一致的值；note 指向首值。例如 `Map literal values have different types: string and i64`，附 `the first value is string; without a declared Map type, every value must be string`。

修法按条件依次给出：所有键均为合法标识符的字符串字面量时，建议声明 struct 并使用其字面量（名字取绑定名首字母大写，无绑定名用 Record）；全部值可进入 JSON.Value 时建议标注 JSON.Object；各类型可组成合法 union 时建议显式 Map<K, A | B>。不满足条件的 note 不出现。键类型不一致使用 `Map literal keys have different types: ...`，修法只提示声明 Map<K, V>。数组使用 `Array literal elements have different types: ...`，固定元素数时提示 tuple，可组成合法 union 时提示显式 Array<A | B>。

Array<u8> 与 Channel 构造沿用 §2.4.6、§10.5。

### 3.11 调用 / 成员访问 / 索引 / 切片

#### 函数调用

<!-- xr-source:grammar 004-3-expressions-grammar-10 -->
```ebnf
CallExpr  ::= Primary PostfixOp* '(' ArgList? ')'
ArgList ::= CallArg (',' CallArg)* ','?
CallArg ::= NamedCallArg | PositionalCallArg | '...' Expression | '_'
```
<!-- /xr-source -->

调用可写 `f(a, name: value)`。位置实参在前，命名实参在后；名字取自直接调用的具名函数、方法或构造器声明。未知名字、重复绑定（包括先按位置给出）、命名实参后的普通位置实参，均报 E0327。rest 只能按位置给出。函数值调用没有参数名，即使值来自具名函数的 const 别名，也不能用命名实参。

接收者或被调表达式先求值；所有显式实参按书写顺序各求值一次，再按声明顺序计算省略的默认值。参数映射不重排求值，泛型推导与期望类型按映射后的形参位置取得证据。`ref` / `move` 写在值之前，如 `swap(left: ref a, right: ref b)`；真实 place、借用存活与模式权限沿用原规则。参数名是导出 API 的一部分，跨模块调用使用同一声明参数名。

静态 tuple 展开与真实 rest 的末尾 Array 展开沿 §3.9；展开不能为 rest 参数引入命名形式，也不改变动态 Array 展开必须位于末尾的规则。缺失的必需参数仍是错误，只有声明了默认值的参数可以省略。

#### 成员访问

<!-- xr-source:grammar 004-3-expressions-grammar-11 -->
```ebnf
MemberAccess ::= Primary '.' Identifier
```
<!-- /xr-source -->

<!-- xr-source:example 004-3-expressions-example-017 -->
```xray @check
enum Color { Red, Green }

class Account {
    owner: string = "Ada"
    static bank() -> string { return "Xray" }
    greet(name: string) -> string { return "${name}: ${this.owner}" }
}

var account = Account()
var owner = account.owner             // obj.field
var greeting = account.greet("Hi")    // obj.method(args)
var bank = Account.bank()             // ClassName.staticMethod()
var color = Color.Red                 // EnumName.MemberName
```
<!-- /xr-source -->

- 字段访问：编译期检查类型有此字段。
- 方法调用：解析为 invoke（带 IC 缓存优化）。
- 模块成员：`module.export_name`。
- 枚举成员：`Color.Red`。

#### 索引访问

<!-- xr-source:grammar 004-3-expressions-grammar-12 -->
```ebnf
IndexAccess ::= Primary '[' Expression ']'
```
<!-- /xr-source -->

<!-- xr-source:example expr-index-access -->
```xray @check
fn read(text: string, i: i64) {
    var arr = [1, 2, 3]
    var map = {"key": 1}
    var first = arr[0]
    arr[0] = 10
    var value = map["key"]
    var bytes: Slice<u8> = text.bytes()
    var byte = bytes[i]     // 显式 byte 视图索引
}
```
<!-- /xr-source -->

- `Array<T>` 索引的类型为 `i64`，合法范围为 `0 <= i < len(array)`。读取产生 T 的逻辑副本；写入要求可写 place，右侧按 T 检查及转换。负索引及等于长度的索引均进入 `E0430` panic 通道，不是业务 throw。
- 下标写入遵循 E5：根 place 和下标各求值一次，再完成右侧求值；随后建立独占访问、按该 binding 的当前数组检查边界、分离共享存储并提交。RHS 改绑根变量时，写入新数组；不能提前按旧长度拒绝。不得跨右侧求值保存裸元素地址。失败不修改提交前的数组或其他逻辑副本；已经发生的右侧副作用（包括改绑）保留。读取时从求值 receiver 起借用数组，直到取出元素（§3.0 E2）。
- `Map` 索引：键类型；找不到键 → `E0431`。
- `string` 整数索引：编译错误；使用 `runes().nth(i)` 或 `bytes()[i]` 显式选择单位。
- 用户类型：不能定义下标；以方法提供元素访问。

<!-- xr-source:example array-read-borrows-its-array -->
```xray @error=E0382
var a: Array<string> = ["old"]
fn replaceForIndex() -> i64 {
    a = ["new"]
    return 0
}
const before = a
print(before[replaceForIndex()])  // old
print(a[replaceForIndex()])       // error: E0382
```
<!-- /xr-source -->

<!-- xr-source:example array-write-current-binding -->
```xray @run
var a: Array<string> = ["old"]
fn index() -> i64 { print("index"); return 1 }
fn replacement() -> string {
    print("rhs")
    a = ["new0", "new1"]
    return "stored"
}
a[index()] = replacement()
print(a[1])                 // 依次输出 index、rhs、stored；旧长度不提前拒绝
```
```output
index
rhs
stored
```
<!-- /xr-source -->

<!-- xr-source:example array-write-current-binding-bounds -->
```xray @check
var a: Array<string> = ["old0", "old1"]
fn shrink() -> string { print("rhs"); a = ["new"]; return "stored" }
a[1] = shrink()             // 输出 rhs 后 E0430 panic；改绑为 ["new"] 不回滚
```
<!-- /xr-source -->

<!-- xr-source:example array-read-parameter-mutation-rejected -->
```xray @error=E0353
fn invalid(values: Array<string>) {
    values.push("x")       // error: 普通 read 参数不是可写 receiver
}
```
<!-- /xr-source -->

#### 切片

<!-- xr-source:grammar 004-3-expressions-grammar-13 -->
```ebnf
Slice ::= Primary '[' Expression? ':' Expression? ']'
```
<!-- /xr-source -->

<!-- xr-source:example expr-slice -->
```xray @check
var arr = [10, 20, 30, 40, 50]
var middle: Slice<i64> = arr[1:4]  // 元素 [1,4)
var head: Slice<i64> = arr[:3]     // 前 3 个
var tail: Slice<i64> = arr[2:]     // 从索引 2 到末尾
var whole: Slice<i64> = arr[:]     // 全长视图（不是拷贝）
```
<!-- /xr-source -->

- 半开区间 `[start, end)`。
- Array 切片支持负索引：负数先按 `len(array) + index` 从末尾计数，再夹到合法范围。省略的 start 为 0，省略的 end 为来源长度；两端均夹到 `[0, len]`，若 start 大于 end 则结果为空。普通借用先选定来源位置，再按 start、end 的顺序各求值一次，边界成功后借用该位置的当前值。`copy` 范围从求值来源起借用它，再按同序求边界；边界不得改动来源（`E0382`，§3.0 E2）。此数值归一化规则针对 Array，不推广到既有借用视图的子切片。
- string 不支持 slice operator；使用严格 rune ordinal 的 `s.slice(start, end)`。
- 目标类型为 `Slice<T>` 的切片是**共享只读借用视图**，不复制元素；不能通过它写入，其存活期间 owner 也不能修改。可写视图必须使用 §2.4.2 明确准入的 `MutSlice<T>` 独占借用，不能由 `Slice<T>` 默默获得写权限。包括 `arr[:]` 在内的形式都不是逻辑副本；需要独立数据时写 `copy arr[1:4]`。
- 切片是一次借用：owner 在视图存活期间受 §2.4.2 的借用规则约束，视图本身不得逃逸出 owner 的作用域。完整规则见 §2.4.2。

### 3.12 匿名函数与 Lambda

xray 只有两个匿名函数概念：**arrow lambda** 与 **fn lambda**。单个、无标注的只读参数可省略括号，因此 `x => expr` 与 `(x) => expr` 是同一概念的两种括号拼写，而不是两种函数。两类都编译为相同的 `AST_FUNCTION_EXPR` 节点；差异在源代码可携带的签名信息。

<!-- xr-source:grammar 004-3-expressions-grammar-14 -->
```ebnf
AnonFunction  ::= ArrowLambda | FnExpression
ArrowLambda ::= Identifier '=>' (Expression | Block)
              | '(' ArrowParams? ')' '=>' (Expression | Block)
ArrowBody     ::= Expression | Block
ArrowParams ::= ArrowParam (',' ArrowParam)* ','?
ArrowParam  ::= Identifier (':' ParamType)?
ParamMode ::= 'ref' | 'move'
FnExpression ::= 'fn' TypeParams? '(' ArrowParams? ')' ThrowsClause? ReturnType? Block
// Note: arrow lambdas cannot declare an explicit return type;
// use `fn(p: T) -> R { ... }` or annotate the binding (`var f: fn(T) -> R = ...`) instead.
```
<!-- /xr-source -->

<!-- xr-source:example expr-lambda-forms -->
```xray @check
// ── arrow lambda：每个参数都可独立标注或推断 ──
var doubled = [1, 2, 3].map(x => x * 2)
var add: fn(i64, i64) -> i64 = (x: i64, y) => x + y

// 表达式体隐式返回
var calculate = (x: i64) => x * 2

// ── fn lambda：显式返回类型、泛型或完整参数契约 ──
var inc = fn(x: i64) -> i64 {
    var y = x + 1
    return y
}
```
<!-- /xr-source -->

<!-- xr-source:example expr-lambda-ref -->
```xray @check
// ref 只授予可写借用，不会自动写回
var doubleInPlace = (x: ref i64) => { x = x * 2 }
```
<!-- /xr-source -->

<!-- xr-source:example expr-lambda-generic -->
```xray @pending
var identity = fn<T>(x: move T) -> T { return x }     // 泛型 fn lambda
```
<!-- /xr-source -->

**选择规则**：

| 概念 | 语法 | 能力与选择条件 |
|------|------|----------------|
| arrow lambda | `x => expr` / `(x: T, y) => expr` / `(x: ref T) => { ... }` | 参数可逐个标注；返回类型始终推断；表达式体隐式返回，块体显式返回 |
| fn lambda | `fn(x: T) -> R { ... }` / `fn<T>(...) { ... }` | 需要显式返回类型、泛型或完整声明式签名时选择 |

**关键规则**：
- `->` 只引入类型；`=>` 引入表达式或块，右结合。`x => y => x + y` 表示返回 lambda 的 lambda，函数体延伸到包含它的表达式结束。紧跟 `=>` 的 `{` 一律是块；要返回字面量表达式，须用括号包裹。值位置的 `->` 与类型位置的 `=>` 均拒绝，并在错误箭头处提示替换。
- arrow 参数的类型标注相互独立，可以混写 `(x: i64, y) => ...`；未标注参数综合绑定类型、调用点签名、容器元素类型和函数体约束推断。推断不足时报 `E0365`，可直接标注该参数、标注绑定、补充调用点类型上下文，或改写为显式签名的 `fn`。
- 参数 mode 使用统一的后缀标注：`x: ref T`、`x: move T`。`(ref x) => ...`、默认值和 rest 参数不是 arrow 语法；默认值和 rest 参数属于具名函数和方法的声明。
- arrow 没有返回类型位置。`(x: T): R => ...` 与 `(x: T) => R { ... }` 都是错误；显式返回类型必须写成 `fn(x: T) -> R { ... }`。
- `=> expr` 隐式返回表达式值。`=> { ... }` 支持多条语句，值返回必须写 `return value`；正常落到块尾返回 `()`，块尾表达式没有特殊的隐式返回语义。
- `ref` 表示调用者提供可写借用，不表示自动写回：`(x: ref i64) => x * 2` 只读取并返回乘积，调用者的值不变；`(x: ref i64) => { x = x * 2 }` 原地修改调用者并返回 `()`。需要“修改并返回”时，在块中赋值后显式 `return x`。
- 工具可对“源码显式写了 `ref`、函数体确定未修改该参数”的匿名函数给出非强制 hint。期望函数契约要求 `ref`、mode 来自推断或效果分析不完整时不提示；该提示不改变类型检查或运行时语义。
- 捕获遵循 §7.4。`go` 实参与捕获必须满足 Sendable，闭包不得捕获外层 `var`。可复制值保留逻辑副本，身份类型保持身份。借用与同步规则继续适用，当前实现资格见 §17。

### 3.13 `match` 表达式

<!-- xr-source:grammar 004-3-expressions-grammar-15 -->
```ebnf
MatchExpr ::= 'match' '(' Expression ')' '{' MatchArm (',' MatchArm)* ','? '}'
MatchArm  ::= Pattern ('if' '(' Expression ')')? '=>' (Expression | Block | Assignment)
// An Assignment is an arm only of a match whose value is not used.
```
<!-- /xr-source -->

<!-- xr-source:example expr-match -->
```xray @fragment
var result = match (x) {
    1 => "one",
    2, 3, 4 => "few",                 // 多值
    10..20 => "teen",                 // 范围
    n if (n > 100) => "big",          // 守卫
    Color.Red => "red",               // 枚举
    is User => "a user",              // 类型模式
    _ => "default",                    // 通配符
}
```
<!-- /xr-source -->

**语义**：
- 被匹配值外面的括号属于 `match` 语法本身，与 `if (...)`、`while (...)` 一样。括号里只有一个表达式，tuple 要带上自己的括号：`match ((a, b))`。
- 自上而下匹配第一个成功的分支。
- 所有分支表达式必须返回相同类型（或 union）。`match` 的值不被使用时，分支不给出值，分支体也可以是赋值（§3.4 A1）。
- **穷举性**：被匹配值是 enum、`bool`、union，或元素都是封闭类型的 tuple 时，分支必须覆盖全部取值，否则报 `E0371`。其他类型不检查，运行时没有分支匹配触发致命 panic（`E0442`）。见 §6.10。
- 无守卫模式已覆盖全部可能值后，不得再写分支。唯一例外是对具名枚举，仅用显式变体模式完成覆盖后，可以保留最后一个无守卫的单独 `_` 分支。该分支仍须通过名称解析、类型、所有权和效果检查。若以后新增变体，未被前面分支匹配的值将进入该分支。
- 模式详见 [§6](#6-模式-patterns)。

### 3.14 构造表达式

<!-- xr-source:grammar 004-3-expressions-grammar-16 -->
```ebnf
ConstructExpr ::= Identifier TypeArgs? '(' ArgList? ')'
```
<!-- /xr-source -->

构造与普通函数调用同形：`TypeName(args)`。`new` 是保留字，不构成合法表达式。

<!-- xr-source:example expr-new -->
```xray @check
class Point {
    x: f64
    y: f64
    init(x: f64, y: f64) { this.x = x; this.y = y }
}

var p = Point(1.0, 2.0)
var arr = Array<i64>()
const (tx, rx) = Channel<i64>(10)
var m = Map<string, i64>()
```
<!-- /xr-source -->

**用于**：
- 类与 struct 实例化（`TypeName(args)`）。
- 容器内置类型构造（`Array`/`Map`/`Set`/`Channel`/`Array<u8>` 等，同样是 `TypeName(args)`）。
- 消歧由 analyzer 按符号种类判定：类型名构造，函数名调用（命名约定：类型大写、函数小写）。

**与字面量的关系**：
<!-- xr-source:example expr-literal-constructor-relation -->
```xray @check
struct Point { x: i64; y: i64 }
var a = [1, 2, 3]              // 等价 Array<i64>() + push
var m: Map<string, i64> = {}    // 空 Map 需要类型上下文
var p = Point{x: 1, y: 2}      // struct literal
```
<!-- /xr-source -->

### 3.15 字符串插值

详见 §1.6.5。简要：

<!-- xr-source:example expr-string-interpolation -->
```xray @check
struct User { age: i64 }

var name = "Ada"
var user = User{age: 36}
var greeting = "Hello, ${name}! Age: ${user.age + 1}"
```
<!-- /xr-source -->

- `${...}` 内任意表达式（含函数调用、对象访问、算术）。
- `${...}` 内的字符串字面量可使用与外层模板相同的引号；lexer 按表达式大括号深度匹配，并跳过内层字符串 / raw string / rune 字面量。
- 表达式类型必须支持插值的文本转换。简单名字的 `const` 初始化中，值已确定且每个片段使用内建转换的模板在编译期生成完整字符串（§5.1.2）。

### 3.16 `yield` 语句

<!-- xr-source:example expr-yield -->
```xray @check
fn countTo(n: i64) -> Iterator<i64> {
    for (i in 1..=n) {
        yield i             // 生成器产出一个值并挂起
    }
}
```
<!-- /xr-source -->

`yield expr` 只能出现在声明返回 `Iterator<T>` 的生成器函数体内。第一次调用生成器函数不会立即执行函数体，而是返回一个惰性 `Iterator<T>`（协议见 §5.3.5）；`for-in` 通过 `hasNext()` / `next()` 拉取，每次 `yield expr` 产出一个 `T` 并暂停到下一次拉取。

`Iterator` 保管函数体要用的值，直到它自己结束：每个形参和函数体使用的每个 `const` 都有自己的一份，函数体使用的 `var` 与外层函数共用。外面的名字之后再改或交出自己的值，不影响它。由此有三条限制：

- 不能复制的值，即 `move struct` 的值和没有 `Copyable` 约束的类型参数的值，要经 `move` 形参交给生成器；借用形参、`this` 和捕获都报 `E0383`。
- 外层函数用 `move` 交出某个 `var` 时，生成器不能使用它，报 `E0382`。
- `for (init; cond; step)` 头部声明的变量每轮都会改变，生成器不能使用它，报 `E0341`。

协作让出 CPU 使用 `Task.yieldNow()`（见 §10.10）；裸 `yield` 不是表达式。

#### 3.16.1 产值与调度挂起

yield expr交付一个拥有式元素并停驻producer；yield ()也交付一个真实Unit元素，不表示结束。Task.yieldNow()没有元素，只把当前任务交回调度器队列。两者都不会在宿主C栈上保留待恢复调用。

hasNext()可以推进producer直到下一个产值、终态或真实外部等待；重复hasNext()保留缓存而不重复推进。next()转移一个元素的所有权，耗尽按§5.3.5报告E0432。消费能否挂起跟随到达这里的producer；创建惰性Iterator本身不立即执行producer，也不立即继承其throw。

#### 3.16.2 生成器等待与单消费者

producer拥有独立frame，由原Instance执行器推进；I/O或Timer等真实等待暂停当前消费操作，不能把暂时无值解释为EOS。一个Iterator同一时间只接受一个驱动者。重入、自驱动、第二驱动以及外部取消的仲裁由真实owner、activation、世代和单次wake认证，不允许递归驱动后端。

具体Source类型、操作、借用环境和平台的实现范围及未资格部分见§17.39；这不把尚未准入的await/select/Channel或并行平台路径声明为已实现。

#### 3.16.3 提前放弃与已登记清理

提前离开或丢弃Iterator不再执行producer的普通剩余body，但必须关闭它并执行已经登记而未完成的cleanup恰好一次。消费者取消和producer失败遵守相同退出驱动。最后外部owner释放只发布关闭请求，由原执行器迭代排空；Instance关闭必须在代码退休前完成排空，drop回调不递归执行后端。

被放弃的producer在关闭期间放掉的其他Iterator，不论停在`for`中还是由变量持有，都在它的cleanup全部完成之后关闭，按放手的先后依次进行；每一个后面先接它自己放掉的，再轮到下一个。它们的cleanup读到的Context值是放手处生效的值。producer自己运行到循环出口时，循环驱动的Iterator仍在该处关闭。

<!-- xr-source:example generator-abandoned-order -->
```xray @run
fn lines(name: string) -> Iterator<i64> {
    defer { print("${name} closed") }
    yield 1
    yield 2
}
fn doubled(source: move Iterator<i64>) -> Iterator<i64> {
    defer { print("doubled closed") }
    for (x in source) { yield x * 2 }
}

for (x in doubled(lines("source"))) {
    print(x)
    break
}
```
```output
2
doubled closed
source closed
```
<!-- /xr-source -->

生成器允许defer，并沿用普通函数的登记、退出次序和禁止异步cleanup规则。未启动的producer没有执行登记，因此关闭不能凭空运行defer。物理内存释放不是语言cleanup执行的证据。Iterator不增加Source close()方法；内部关闭由生命周期和取消请求驱动。

---

## 4. 语句 (Statements)

> 实现参考：`src/frontend/parser/xparse_stmt.c`、`src/frontend/parser/xast_nodes_stmt.h`。

Xray 语句以 `\n` 或 `;` 分隔；语句末尾的 `;` 在大多数位置可省略，仅 `for` 循环的初始化/条件/步进三段必须用 `;` 分隔。

### 4.1 表达式语句与块

<!-- xr-source:grammar 005-4-statements-grammar-01 -->
```ebnf
ExprStmt ::= Expression (';' | LineBreak)
AssignStmt ::= Assignment (';' | LineBreak)
DiscardStmt ::= '_' '=' Expression (';' | LineBreak)
IncDecStmt ::= Identifier ('++' | '--') (';' | LineBreak)
Block    ::= '{' Statement* '}'
```
<!-- /xr-source -->

<!-- xr-source:example 005-4-statements-example-001 -->
```xray @check
fn foo() -> i64 { return 1 }

var x = 0
foo()                  // 表达式语句；结果被丢弃
x = 1                  // 赋值语句；不产生值
x++                    // 自增语句；不产生表达式值
{                      // 块
    var y = 2
    print(x + y)
}
```
<!-- /xr-source -->

`++` / `--` 是纯语句或 `for` 步进项，只能写作 `name++` / `name--`。它们等价于 `name = name + 1` / `name = name - 1`，没有返回值；`var y = x++`、`f(x++)`、`a[i++]`、`return x++` 等表达式位置均编译失败。

`_ = expr` 求值 `expr` 并丢弃结果，结果照常释放。它用于写明有意忽略一个必须处理的结果，例如没有送出的 channel 消息（§10.5）。`_` 不是变量，不能读取。

**注**：块**不是表达式**——它没有值。如果需要从块求值，用 `match` 或包装成立即调用函数。

### 4.2 `if` / `else`

<!-- xr-source:grammar 005-4-statements-grammar-02 -->
```ebnf
IfStmt    ::= 'if' '(' Expression ')' Block ('else' 'if' '(' Expression ')' Block)* ('else' Block)?
ElseIfChain ::= ('else' 'if' '(' Expression ')' Block)+
ElseClause  ::= 'else' Block
```
<!-- /xr-source -->

<!-- xr-source:example stmt-if -->
```xray @check
var x = 3
if (x > 0) {
    print("positive")
} else if (x == 0) {
    print("zero")
} else {
    print("negative")
}
```
<!-- /xr-source -->

**约束**：
- 条件**必须**用括号包裹（与 Go/Rust 不同）。
- 条件必须是 `bool`；所有 nullable `T?`、裸 `i64` / `string` / 集合等均为编译错误，存在性须显式比较 `value != null`（见 §2.3.3）。
- 分支体必须是块 `{...}`，**不允许**单语句省略括号。
- `if` 不是表达式；要表达式形式用三元 `? :` 或 `match`。

### 4.3 `while`

<!-- xr-source:grammar 005-4-statements-grammar-03 -->
```ebnf
LoopLabel ::= Identifier ':'
WhileStmt ::= LoopLabel? 'while' '(' Expression ')' Block
```
<!-- /xr-source -->

<!-- xr-source:example stmt-while -->
```xray @check
var i = 0
while (i < 10) {
    print(i)
    i++
}
```
<!-- /xr-source -->

无 `do-while` 形式。

**只能用 `break` 离开的循环。** 条件是 `true` 的 `while` 和不写条件的 `for` 只有 `break` 能离开。循环里没有指向它的 `break` 时，执行不会到达循环之后，所以有返回值的函数可以以这样的循环结尾，不必再写一个用不到的 `return`。

<!-- xr-source:example stmt-endless-loop -->
```xray @run
fn firstPowerAbove(limit: i64) -> i64 {
    var n = 1
    while (true) {
        if (n > limit) { return n }
        n *= 2
    }
}
print(firstPowerAbove(100))
```
```output
128
```
<!-- /xr-source -->

### 4.4 `for`（C 风格）与 `for-in`

#### C 风格 `for`

<!-- xr-source:grammar 005-4-statements-grammar-04 -->
```ebnf
ForStmt ::= LoopLabel? 'for' '(' ForInit? ';' Expression? ';' ForStep? ')' Block
ForInit ::= VarDecl | Assignment | Expression
ForStep ::= Assignment | Expression | Identifier ('++' | '--')
```
<!-- /xr-source -->

<!-- xr-source:example stmt-for-c -->
```xray @check
for (var i = 0; i < 10; i++) {
    print(i)
}
for (var j = 100; j > 90; j--) {
    print(j)
}
```
<!-- /xr-source -->

- `ForInit` 中声明的变量作用域限于循环体。
- 步进项里的 `i++` / `i--` 必须是整个 step；若要多个更新，写在循环体末尾。
- 三个部分都可省略：`for (;;)` 是无限循环。
- `ForInit` 里的 `var` 是各轮共用的一个变量，步进项在每轮之后改变它。可能在本轮之后使用的函数值不能使用这个变量，否则报 `E0341`；保存、返回、交给任务或 `escaping` 参数，以及放进循环外的变量留给下一轮，都算。在循环体里写 `const index = i`，让函数值使用 `index`，或者改用 `for-in`。在本轮之内用完的回调可以直接使用它。

<!-- xr-source:example stmt-for-c-own-constant -->
```xray @run
var jobs: Array<fn() -> i64> = []
for (var i = 0; i < 3; i++) {
    const index = i
    jobs.push(() => index)
}
for (job in jobs) { print(job()) }
```
```output
0
1
2
```
<!-- /xr-source -->

<!-- xr-source:example stmt-for-c-kept-variable -->
```xray @error=E0341
var jobs: Array<fn() -> i64> = []
for (var i = 0; i < 3; i++) { jobs.push(() => i) }    // error: E0341
```
<!-- /xr-source -->

#### `for-in` 单变量

<!-- xr-source:grammar 005-4-statements-grammar-05 -->
```ebnf
ForInStmt ::= LoopLabel? 'for' '(' Identifier 'in' Expression ')' Block
```
<!-- /xr-source -->

`for-in` 迭代变量是每次迭代新建的不可变绑定；闭包捕获的是创建闭包时该轮绑定的值。

内建 `Array<T>` 的集合表达式求值一次，遍历拥有该次逻辑值的快照；循环内修改或重绑原数组不改变当前序列。双变量索引是从零开始的 `i64`，`_` 不建立可引用绑定。元素为 class 时保留对象身份，不作对象深复制（§14.7）。绑定不接受类型注解。

<!-- xr-source:example stmt-for-in -->
```xray @check
const n = 3
var count = 0
var someMap = {"a": 1, "b": 2}
var jsonObject: JSON.Object = {"name": "Alice"}

for (item in [1, 2, 3]) { print(item) }
for (i in 0..n) { print(i) }                  // 范围迭代（半开区间）
for (ch in "hello") { print(ch) }             // 字符串字符（按 Unicode scalar）
for (key in someMap) { print(key) }           // Map 单变量 → key
for (key in jsonObject) { print(key) }        // JSON.Object 即 Map，单变量 → key
for (_ in 0..n) { count++ }                   // 占位符忽略
```
<!-- /xr-source -->

<!-- xr-source:example stmt-for-in-enum -->
```xray @pending
enum Color { Red, Green, Blue }
enum Event { Opened { id: i64 }, Closed }

for (color in Color) { print(color.name) }    // 仅无 payload enum；产出 Color 值
for (variant in Event.variants) {             // 任意具体 enum；产出 EnumVariant<Event>
    print(variant.name)
}
```
<!-- /xr-source -->

#### `for-in` 双变量解构

直接双变量接收来源的 pair 产出；内层 Tuple 模式解构每次迭代的元素本身。两者不是对任意集合都等价的索引写法：

<!-- xr-source:grammar 005-4-statements-grammar-06 -->
```ebnf
ForInPairStmt ::= LoopLabel? 'for' '(' Identifier ',' Identifier 'in' Expression ')' Block
ForInTupleStmt ::= LoopLabel? 'for' '(' '(' Identifier ',' Identifier ')' 'in' Expression ')' Block
```
<!-- /xr-source -->

<!-- xr-source:example stmt-for-pairs -->
```xray @check
var someMap = {"a": 1, "b": 2}
var someArray = ["x", "y"]

// 形式 A：直接两标识符（更常见）
for (k, v in someMap) { print("${k}=${v}") }     // Map → (key, value)
for (i, e in someArray) { print("${i}: ${e}") }  // Array → (index, element)
for (i, c in "hello") { print("${i}:${c}") }     // string → (index, rune)

// 形式 B：元组括号包裹（与 .entries() 配合）
for ((k, v) in someMap.entries()) { print("${k}-${v}") }
for ((i, e) in someArray.entries()) { print("${i}=${e}") }
```
<!-- /xr-source -->

形式 A 的迭代来源与产出对应关系如下。形式 B 对下表的单变量产出应用已有 Tuple 声明解构规则：例如 `Array<(string,i64)>` 的 `for ((k,v) in pairs)` 绑定每个元素的两个字段；不将 `k` 改成数组下标。每轮绑定的作用域、快照和拥有责任与普通迭代及声明解构一致。当前接收平坦的标识符或 `_`，不由此开放 rest 或嵌套循环模式。

迭代来源与产出对应关系：

| 集合类型 | 单变量产出 | 双变量产出 |
|---|---|---|
| `Array<T>` / `T[]` | element | (index, element) |
| `Map<K, V>` | key | (key, value) |
| `JSON.Object` / Map | key | (key, value) |
| `string` | `rune` | (index, rune) |
| `Range<T>`（`a..b`） | T | — |
| 仅含无 payload 变体的具体 enum 类型 `E` | `E` 的实际值（声明顺序） | — |
| 含 payload 变体的 enum 类型 `E` | **编译错误**；使用 `E.variants` | — |
| `EnumVariants<E>` | `EnumVariant<E>` 描述符（声明顺序） | — |
| `EnumPayloads<E>` | `EnumPayloadField<E>` 描述符（声明顺序） | — |
| 自定义 `Iterator<T>` | T | — |

enum 类型域与 descriptor view 由编译器静态识别，不意味着 enum 实现 `Iterable`，也不会隐式构造数组或迭代器对象。`E` 必须是编译期可确定布局的具体 enum；未约束类型参数上的 `E.variants` 会被拒绝。详见 §5.6.5。

#### 自定义迭代器

实现 `iterator()` 方法返回 `Iterator<T>` 协议对象（含 `hasNext()` 和 `next()`）即可在 `for-in` 中使用。详见 §5.3.5。

#### 引用迭代

<!-- xr-source:grammar 005-4-statements-grammar-07 -->
```ebnf
ForRefStmt ::= LoopLabel? 'for' '(' 'ref' Identifier 'in' Expression ')' Block
             | LoopLabel? 'for' '(' Identifier ',' 'ref' Identifier 'in' Expression ')' Block
```
<!-- /xr-source -->

`for (ref x in xs)` 与 `for (i, ref x in xs)` 用于 Array、定长数组和 MutSlice，迭代变量独占引用实际元素。`for (k, ref v in m)` 用于 Map，键保持只读，值引用实际 entry。循环开始时独占借用整个容器并完成必要的 COW 分离，每轮引用直接写入实际元素。

循环期间不能经其他路径访问容器或改变其长度。每轮引用在该轮结束时终止，`continue` 开始下一轮，整个容器借用持续到循环退出。`break`、返回、错误、panic 和取消均终止离开的借用。普通 `for-in` 仍迭代快照。引用迭代及冲突检查的当前实现资格见 §17。

### 4.5 `match` 语句

<!-- xr-source:grammar 005-4-statements-grammar-08 -->
```ebnf
MatchStmt ::= 'match' '(' Expression ')' '{' MatchArm (',' MatchArm)* ','? '}'
MatchArm  ::= Pattern ('if' '(' Expression ')')? '=>' (Expression | Block | Assignment)
// An Assignment is an arm only of a match whose value is not used.
```
<!-- /xr-source -->

**关键语法**：
- 被匹配的表达式**必须**用括号包裹：`match (x) {...}`。
- 分支之间必须写逗号；末尾逗号可写可不写，格式化器统一补齐。分支用 `=>`，其后的 `{` 一律是块。
- 守卫条件 `if` 后的表达式必须用括号：`n if (n > 0)`。

<!-- xr-source:example stmt-match -->
```xray @check
import log

fn start_engine() { print("running") }
fn stop_engine() { print("stopped") }

fn handle(x: i64, action: string) {
    match (x) { 1 => print("one"), _ => print("other"), }

    match (action) {
        "start" => {
            log.info("starting")
            start_engine()
        },
        "stop" => stop_engine(),
        _ => log.warn("unknown"),
    }
}
```
<!-- /xr-source -->

`match` 既可作语句也可作表达式（详见 §3.13）；当作表达式时分支体必须是单一表达式或块的最后一个表达式。作语句时，分支体还可以直接写赋值，例如 `1 => n = 2`（§3.4 A1）。

模式细节见 [§6](#6-模式-patterns)。

### 4.6 `break` / `continue`

<!-- xr-source:example stmt-break-continue -->
```xray @check
outer: for (i in 0..10) {
    for (j in 0..10) {
        if (j == 2) { continue }              // 进入最内层循环的下一次迭代
        if (j == 8) { break }                 // 跳出最内层循环
        if (i * j == 12) { continue outer }   // 进入标签为 outer 的循环的下一次迭代
        if (i * j > 20) { break outer }       // 跳出标签为 outer 的循环
    }
}
```
<!-- /xr-source -->

**约束**：
- 必须在 `while` / `for` 内部；否则编译错误 `E0304` / `E0305`。
- `match` 内部的 `break` / `continue` **不**作用于 `match`，而是跳出包裹 `match` 的循环。
- 循环标签写作 `label: for (...)` 或 `label: while (...)`，只能标在循环上；`label:` 后接非循环语句是编译错误。
- `break label` / `continue label` 必须引用当前活跃的外层循环标签；未知标签或同一活跃循环栈中重复标签是编译错误。
- 无标签 `continue` 作用于最内层循环；带标签 `continue` 作用于目标循环：`while` 重新检查条件，C 风格 `for` 执行 step 后再检查条件，`for-in` 进入下一项。

### 4.7 `return`

<!-- xr-source:grammar 005-4-statements-grammar-09 -->
```ebnf
ReturnStmt   ::= 'return' (Expression | '(' Expression (',' Expression)+ ')')?
ReturnValue ::= Expression | '(' Expression (',' Expression)+ ')'
```
<!-- /xr-source -->

<!-- xr-source:example stmt-return -->
```xray @check
fn done() {
    return                 // 隐式返回 ()（Unit）
}

fn answer() -> i64 {
    return 42
}

fn pair(a: i64, b: i64) -> (i64, i64) {
    return (a, b)          // 多返回值，必须用括号包裹元组
}
```
<!-- /xr-source -->

> **注意**：多返回值必须用元组形式 `return (a, b)`；裸逗号 `return a, b` 是编译错误（`E0801`）。

**约束**：
- 只能在函数体内（含闭包）；顶层 return 是编译错误 `E0306`。
- 返回值类型必须与函数声明的返回类型兼容。

### 4.8 `throw` / `try` / `catch`

<!-- xr-source:grammar 005-4-statements-grammar-10 -->
```ebnf
ThrowStmt ::= 'throw' Expression
TryStmt   ::= 'try' Block CatchClause+
CatchClause ::= 'catch' '(' CatchHeader ')' Block
CatchHeader ::= Identifier (':' Type)?
             |  EnumPattern (',' EnumPattern)*
```
<!-- /xr-source -->

<!-- xr-source:example stmt-try -->
```xray @check
import log

enum AppError { NotFound, Timeout { milliseconds: i64 } }

// 可恢复错误：enum 值经值返回通道传播，由 catch (e) 捕获
try { throw AppError.NotFound } catch (e) {
    match (e) {
        AppError.NotFound => log.error("not found"),
        AppError.Timeout { milliseconds: ms } => log.error("timeout after ${ms}ms"),
    }
}

throw AppError.NotFound
```
<!-- /xr-source -->

**语义**：
- `try` 语句必须至少跟一个 `catch` 子句。
- `catch (e)` 捕获经值返回通道传播的可恢复错误（用户 `throw <enum>`）；用 `match (e)` 解构错误值。
- `catch (e: T)` 按具体 enum 类型过滤，`catch (Enum.Variant { … })` 按同一 enum 的 variant pattern 过滤（见 §8.1.2）；普通 `catch` 的头部必须写在括号内。
- `catch` 只处理业务错误。运行时 panic 结束进程。
- `throw` 的操作数是错误值（通常为 enum），经值返回通道传播：不展开栈；需要传播或捕获错误的调用边界只经过可预测分支。
- 没有 `finally`：用 `defer`（§4.9）做确定性清理。
- 完整错误语义见 [§8](#8-错误处理-error-handling)。

### 4.9 `defer`

<!-- xr-source:grammar 005-4-statements-grammar-11 -->
```ebnf
DeferStmt ::= 'defer' Block

// print is a normal global function call, syntactically an ExprStmt.

// go is an expression returning Task<T, E>. It is not a separate statement category (it appears wrapped in ExprStmt).
```
<!-- /xr-source -->

<!-- xr-source:example stmt-defer -->
```xray @check
import io
import log
import { Path } from path

fn read_first(path: string) throws(Error) -> string? {
    var reader = io.BufReader(io.File.open(Path(path)))
    defer {                          // 函数返回前必执行
        try { reader.close() } catch (e) { log.warn("not closed") }
    }
    return reader.readLine()
}

fn cleanup() { print("clean") }

fn process() {
    defer {
        log.info("done")
        cleanup()
    }
    print("working")
}
```
<!-- /xr-source -->

<!-- xr-source:example stmt-defer-late-binding -->
```xray @run
fn late_binding_and_copy() {
    var n = 1
    defer { print("late", n) }        // 退出时读取 2
    const saved = copy n
    defer { print("saved", saved) }   // 显式副本保持 1
    n = 2
}                                      // 输出 saved 1，再输出 late 2

late_binding_and_copy()
```
```output
saved 1
late 2
```
<!-- /xr-source -->

**语义**：
- `defer` 仅接受块；调用表达式、赋值、裸值及其他非块正文都是语法错误。
- 块体在退出时执行，并读取届时的局部绑定值（late binding）。需要注册时值时，必须先用 `copy value` 或普通值绑定创建显式副本，再在块中读取该副本。
- cleanup 块读取退出时的绑定，所以它读取的变量在每条运行该块的退出路径上都必须有值。变量被 `move` 后，若有任何一条退出路径（包括业务错误和取消）在重新赋值前离开，报 `E0396`；离开前必定重新赋值的写法合法。普通重绑定和修改始终允许。`return` 先求出返回值再运行 cleanup，所以返回该变量合法，cleanup 也不会改变已经求出的返回值。
- `defer` 绑定到包含它的**最近真实块** `{ ... }`。函数体本身也是块，因此写在函数体顶层的 `defer` 仍在函数退出前执行。
- **LIFO**：同一块内多个 `defer` 按声明的逆序执行。
- 所属块正常结束、执行循环转移或返回、传播业务错误或取消展开时执行。panic 不运行 `defer`（§8.2.1）。
- 循环体内的 `defer` 每轮迭代结束时执行，不会堆积到函数尾。
- `defer` 是 Xray 唯一的确定性清理机制（取代其他语言的 `finally`）：它绑定词法块退出边，而不是整个函数的单一栈尾。
- **`defer` 体不得让业务错误逃逸**：cleanup 块的静态错误类型必须为 `Never`，否则报 `E0387`；业务错误须在 `defer` 体内捕获处理，或通过不抛错的 API 完成清理。业务错误没有运行时兜底路径。完整规则见 §8.3.1；清理期间独立的 panic 规则见 §8.2.5。
- cleanup 块不得 `return` 外层函数，也不得 `break` / `continue` 到块外目标（`E0395`）。
- cleanup 块可以挂起，也可以创建任务；它执行期间屏蔽新的取消请求（§10.4）。生成器函数的 cleanup 块例外：不得直接或传递地挂起或创建任务（`E0392`）。
- cleanup 块可包含本地分支、循环、本地 `try` / `catch` 和嵌套 `defer`；嵌套 cleanup 同样按 LIFO 执行。

### 4.10 内置打印函数

`print` / `dump` 是**内置全局函数**（非关键字，详见 §13.1），列于此处便于查阅：

<!-- xr-source:example stmt-print-dump -->
```xray @run
const a = 1
const b = true

print("hello")                 // 追加恰好一个换行
print("a:", a, "b:", b)        // 多参以恰好一个空格分隔
print()                        // 只输出一个换行
```
```output
hello
a: 1 b: true

```
<!-- /xr-source -->

<!-- xr-source:example stmt-dump -->
```xray @pending
dump([1, 2])                   // 调试输出，含类型信息与结构布局
```
<!-- /xr-source -->

**行为说明**：
- 接受任意类型与任意数量参数（变长）；每个参数自动调用其 `toString()` 或内置格式化。
- 参数从左到右求值，各求值一次，全部求值完成后才开始渲染。
- 多参时以恰好一个空格分隔。
- 末尾恰好追加一个换行；`print()` 无参数时只输出这一个换行。
- `print` 写入 stdout。格式化调用的用户代码可能引发 panic。
- 在有操作系统的目标上，`print` 等不返回错误的输出操作一旦写入或刷新失败，VM 和原生运行时都立即以退出码 74 终止进程，包括进程内的嵌入宿主。即使正在执行 `defer`，也不再运行其余清理。已写出的字节不回滚。断管时不打印诊断，其他情况尽力向 stderr 报告失败操作、源位置和系统错误码。
- 需要处理输出失败时，可用 `io.writeStdout` 或 `io.writeStderr`；它们在失败时抛出 `io.IoError`（§15.1.1）。支持进程的目标上，需要存活的宿主可把程序放在子进程中执行。
- `dump` 用于调试，输出格式包含类型标注与对象内部结构。
### 4.11 完整可运行示例

综合 `if` / `match` / `for-in` 的控制流：

<!-- xr-source:example 005-4-statements-example-013 -->
```xray @run
fn classify(n: i64) -> string {
    if (n < 0) { return "negative" }
    return match (n) {
        0 => "zero",
        1..=9 => "small",
        _ => "large",
    }
}

fn main() {
    for (i in [-1, 0, 5, 100]) {
        print(classify(i))
    }
}

main()
```
```output
negative
zero
small
large
```
<!-- /xr-source -->

---

## 5. 声明 (Declarations)

> 声明语法锚点：`src/frontend/parser/xparse_decl.c`、`src/frontend/parser/xast_nodes_decl.h`。本章语言合同由前端统一检查；当前新 XIR 声明族实现资格见 §17。

### 5.1 `var` / `const`

<!-- xr-source:grammar 006-5-declarations-grammar-01 -->
```ebnf
VarDecl ::= 'var' Binding
ConstDecl ::= AttrList? Visibility? 'const' Binding
Binding ::= DeclarationPattern (':' Type)? ('=' Expression)?
         |  Identifier (':' Type)? '=' 'ref' Expression
DeclarationPattern ::= Identifier
                |  '[' DeclarationPattern (',' DeclarationPattern)* ','? ']'
                |  '(' DeclarationPattern (',' DeclarationPattern)+ ','? ')'
```
<!-- /xr-source -->

#### 5.1.1 `var` — 可变绑定

<!-- xr-source:example decl-var -->
```xray @check
var x = 1                         // 类型推断为 i64
var name: string = "Alice"        // 显式类型
var count: i64                    // 没有初值：从默认值 0 开始
var left, right, top: i64         // 三个变量，各自从 0 开始
var maybeName: string?            // 默认 null
var title: string                 // 默认空字符串
var names: Array<string>          // 默认空数组
```
<!-- /xr-source -->

- 可重新赋值。
- 必须有初值**或**类型标注；否则编译错误。
- `var a, b, c: T` 声明多个同类型的变量，等价于每个名字各写一条 `var`：各自从 `T` 的默认值开始，互不相关。这种写法不带初值，`var a, b: i64 = 0` 和 `var a = 1, b = 2` 都是编译错误。要给初值，就为每个名字各写一条 `var`，或者写 `var (a, b) = (1, 2)`。
- 只有类型有默认值时才能省略初值。数值类型的默认值是 `0` / `0.0`，`bool` 是 `false`，`rune` 是 U+0000，`()` 是 unit，`T?` 是 `null`，`string` 是 `""`，`Array` / `Map` / `Set` 是空容器。元组和定长数组 `[T; N]` 的每个元素取自己类型的默认值。没有声明 `init` 的 struct，每个字段取声明处的默认值，没有写的取字段类型的默认值。其中任何一部分没有默认值，整个类型就没有默认值。
- 每次执行到声明都得到一个新的空容器，几个变量之间不共享内容。
- enum、class instance、interface、union、function / closure、`Sender`、`Receiver`、`Task` 和声明了 `init` 的 struct 没有默认值，必须写初值，否则是编译错误 `E0352`。
- class 的字段更严格。没有构造器的 class 只有在每个字段都在声明处写了默认值，或者字段是数值、`bool`、`rune`，或每个字段都满足同样条件的 struct 时，才能写 `C()`。其他字段，包括 `string`、容器、元组和可空类型，要在声明处或 `init` 里给出值。

#### 5.1.2 `const` — 不可变绑定

每个 `const` 都建立只读绑定。对简单名字声明 `const x = E`，下表穷举保证编译期得到值的初始化形式。圆括号分组保留内部表达式的分类。

| 初始化形式 | 编译期保证 |
|---|---|
| 整数、浮点、布尔、rune、无插值的 UTF-8 字符串字面量 | 值来自字面量。普通字符串和 raw 字符串适用同一规则。具有明确类型的 `null`、Unit 字面量 `()` 和无载荷 enum 变体也有固定值。 |
| 已经确定值且在此处可读的常量名 | 复制相应值。例如 `const ROOT = "路"` 后的 `const BASE = ROOT`。模块限定名和选择性导入遵守同一可见性规则。 |
| 整数常量上的一元 `-`、`~` 和二元 `+ - * / % & \| ^ << >>` | 按普通类型规则确定整数宽度与有符号性，在编译期执行运算。例：`const PAGE = 8 * 1024`。除零等求值错误必须在编译时报出，即使该名字未用于元组下标。 |
| 数值常量上的浮点一元 `-`，以及结果为浮点型的二元 `+ - * /` | 使用普通数值类型规则确定操作数转换和结果位宽。每一步按该步的 `f32` 或 `f64` 精度舍入，保留普通运算的负零、无穷和 NaN 语义。声明类型所要求的合法数值拓宽也在编译期完成。 |
| 两个字符串常量之间的 `+` | 编译期拼接 UTF-8 字节，保留内嵌 NUL。可连续拼接。例：`const PATH = BASE + "/api"`。执行初始化时无字符串拼接操作。 |
| 字符串插值的每个片段都是常量，且使用语言内建的文本转换 | 编译期完成格式化与拼接，生成与普通插值逐字节相同的 UTF-8 字符串。例如 `const version = 1 + 1` 时，`const path = "api/v${version}"` 得到 `"api/v2"`。执行初始化时无格式化或拼接操作。 |
| `comptime expr` 或 `comptime { ... }` | 依 §3 的封闭性、效果及资源限制求值。成功即得到常量，包括准入的聚合值；失败即为编译错误。 |

其他初始化形式只提供绑定的只读保证，包括读取参数或 `var`、普通函数调用、显式类型转换、比较、条件表达式以及普通聚合构造或字段读取。数值运算含有运行时操作数，或模板中任一片段依赖运行时值或用户的 `Stringable.toString()` 调用时，整个初始化式按普通规则求值。插值保留从左到右的求值顺序。判断以整条初始化表达式的形式、操作数类型及名字绑定为准。`const x = f()` 沿普通调用路径求值；要求函数在编译期运行时写 `const x = comptime f()`。优化器可以简化普通表达式，优化级别不改变常量资格。

隐式常量运算使用检查当前声明时已确定的常量值。若泛型表达式的值依赖实例的类型实参，要保证整段计算在每个实例的编译期完成，将运算或模板放入同一个 `comptime` 表达式或块（§3）。

上述保证针对初始化表达式的计算。字符串作为运行时值使用时仍遵守字符串字面量的装载和生命周期规则。`var x = comptime f()` 同样在编译期计算右侧，之后读取可变名字 `x` 取其当时的值。解构和实例的 `const` 字段按各自规则建立只读权限。

<!-- xr-source:example decl-const -->
```xray @check
const PI = 3.14159
const MAX_LEN: i64 = 1024
```
<!-- /xr-source -->

- **必须**有初值，不能重新赋值（编译错误 `E0353`）；类型可推断或显式标注。
- 每条声明绑定一个名字或解构模式。多个独立名字使用多条声明；相关值可用 `const (a, b) = pair` 解构。
- `const` 固定绑定及其值语义部分：不得经该绑定改写 Array 元素、追加元素或修改值类型字段。普通 `const snapshot = source` 合法并保留逻辑副本，不要求显式 `move` / `copy` 或源数组 backing 唯一。
- 值语义在 class 和同步身份边界停止。`const xs = [Counter()]` 不冻结 Counter；普通 class 方法仍可修改所引用的对象。经一个可写副本替换数组元素，不影响 `xs` 的元素。
- `Sender`、`Receiver`、`Atomic`、`Mutex` 等受审计同步句柄可用 `const` 固定绑定；其受审计 API 仍可改变同步保护的内部状态。`const` 本身不是 Sendable 或并发安全的证明。
- 从只读可复制值保存到 `var` 时得到可写的逻辑副本；不能借此取得原 place 的可写借用，或解除 class 对象自身的权限限制。

<!-- xr-source:example decl-capability -->
```xray @run
const (tx, rx) = Channel<i64>(16)
const counter = Atomic(0)

var source = [1, 2, 3]
const snapshot = source
source[0] = 9
var current = snapshot
current.push(4)
print(snapshot[0])          // 1
print(len(snapshot))        // 3
```
```output
1
3
```
<!-- /xr-source -->

`const` 只修饰绑定或字段。通用类型形式 `const T` 已删除：参数、返回类型、类型别名、字段类型、函数类型、元组、union 和泛型实参中的旧拼写均为语法错误，不产生类型身份、隐式转换或兼容别名。只读权限沿值语义部分传播，并在 class 或同步身份边界停止。普通值复制不要求显式 `copy value` 或 `move value`；这两种前缀表达式的规则见 §2.14.5。

这些是语言合同；完整声明族的当前新 XIR 实现资格见 §17，不因本节示例而宣称实现完成。跨执行共享还须满足 §10 的类型与边界合同。

#### 5.1.3 解构绑定

<!-- xr-source:example decl-destructuring -->
```xray @check
// 数组解构
var [a, b, c] = [1, 2, 3]
var [first, , third] = [10, 20, 30]         // 跳过元素

// 元组解构（多返回值）
fn divmod(a: i64, b: i64) -> (i64, i64) { return (a / b, a % b) }
var (q, r) = divmod(17, 5)

// 标注写在模式之后，是整个值的类型
var (level, tags): (u8, Array<string>) = (1, [])
```
<!-- /xr-source -->

约束：
- 解构变量数必须匹配（除 rest 模式外）。
- 解构必须有初值。模式之后可以写整个值的类型，初值按这个类型检查，与 `var x: T = …` 相同。

当前新 XIR 准入平坦 Tuple 的 `var` / `const` 解构：名字或 `_` 叶、精确有序 arity、Unit 和必须带逗号的 singleton，适用于局部、模块及闭包捕获。RHS 只求值一次，全部字段取出后才建立第一个绑定，随后按模式中的顺序逐个初始化；两次初始化之间不执行用户代码，程序看不到只初始化了一部分的解构。`_` 不建立名字；泛型定义按原约束检查，不因解构取得额外权限。嵌套 pattern、rest、数组解构、spread 与 match 仍是独立合法未实现责任，当前入口明确拒绝；平坦子片不代表全部解构已完成。类型写在整个模式之后，不写在单个名字上。精确准备、失败及初始化合同见 §17.35。

#### 5.1.4 `ref`：给一个位置起名

`const b = ref place` 与 `var b = ref place` 建立的名字不拥有值，它就是那个位置的另一个名字。普通的 `const b = a`、`var b = a` 仍然得到自己的一份值。

<!-- xr-source:example decl-ref-name -->
```xray @run
struct Row {
    cells: Array<i64>
    label: string
}

fn work() {
    var rows = [Row{cells: [1, 2], label: "a"}, Row{cells: [3], label: "b"}]
    const first = ref rows[0].cells     // 只读，不复制
    print(len(first), first[1])
    var cells = ref rows[1].cells       // 可改写，改的就是原来的数组
    cells.push(4)
    cells[0] = 30
    print(rows[1].cells)
}

work()
```
```output
2 2
[30, 4]
```
<!-- /xr-source -->

- **位置。** `place` 是一个变量，或由变量、参数、`this` 经字段、下标、`!` 到达的位置。函数返回值等临时值没有位置，先存进变量再借（`E0356`）。位置在声明处只求一次：下标越界、键不存在、`!` 遇到 `null` 都在声明处停止程序，之后下标变量再改也不影响这个名字。
- **权限。** `const` 只能读，`var` 可以改。`var` 要求位置本身可写，普通参数、`const` 变量及其部分只能用 `const`（`E0353`）。给可写的名字赋值，写的就是那个位置，与 `ref` 参数相同。
- **不能改指。** `b = ref other` 是错误（`E0207`）；解构声明也不能写 `ref`。名字的类型就是位置的类型。
- **存活期。** 从声明到最后一次使用，不是到块末尾。期间 `const` 名字允许别处读、不许改，同一位置可以有多个；`var` 名字独占，别处既不能读也不能改。冲突报 `E0382`，规则与视图、`ref` 参数相同（§2.4.2、§2.14.4），包括被调用的代码可能访问的 class 字段和模块变量。可以从它再借：`const c = ref b`、`var c = ref b`、`f(ref b)`，内层用完后外层恢复可用。
- **不拥有。** 不能 `move`（`E0397`），借用未结束时拥有者也不能 `move`（`E0382`）。需要自己的一份时写 `const own = copy b`。
- **不保存。** 闭包目前不能使用这种名字，顶层的这种名字不能在函数里使用（`E0363`）；把它作为参数传入。变量被闭包使用时也可以借出，但名字存活期间不得运行会使用该变量的闭包（`E0382`）。
- **跨挂起。** 位置在当前函数自己的变量里时，可以跨过 `await` 等挂起点。位置在 class 字段、模块变量或闭包也使用的变量里时不可以。

<!-- xr-source:example decl-ref-name-conflict -->
```xray @error=E0382
fn work() {
    var data = [1, 2]
    const view = ref data
    data.push(3)            // error: view 之后还要用
    print(view[0])
}

work()
```
<!-- /xr-source -->

`const hit = ref map.get(key)` 借住 `map` 里找到的值，找不到时为 `null`；`hit` 最后一次使用之前不能修改 `map`。它只能读，不插入键。要修改已有的条目，写 `var item = ref map[key]`。

### 5.2 `fn` 函数声明

<!-- xr-source:grammar 006-5-declarations-grammar-02 -->
```ebnf
FnDecl ::= AttrList? Visibility? 'unsafe'? ThreadModifier? 'fn' Identifier TypeParams? '(' ParamList? ')' ThrowsClause? ReturnType? Block
           // The unsafe modifier is allowed on module-level declarations.
ThreadModifier ::= 'main' | 'pinned'
EntryMark ::= '@' 'entry' '(' 'main' ')'
           // On a line of its own, before the first import or declaration of the entry file.
ThrowsClause ::= 'throws' ('(' Type ')')?
ParamList ::= Param (',' Param)* ','?
Param     ::= Identifier ':' ParamType ('=' Expression)?
           |  '...' Identifier ':' Type
ParamType ::= 'escaping'? ParamMode? Type
// escaping is valid only for function-typed parameters; see the parameter rules.
ParamMode ::= 'ref' | 'move'
ReturnType ::= '->' Type | '->' '(' Type (',' Type)+ ')'
TypeParams ::= '<' TypeParam (',' TypeParam)* ','? '>'
AttrList ::= PublicAttribute*
```
<!-- /xr-source -->

#### 5.2.1 基本形式

<!-- xr-source:example decl-fn-basic -->
```xray @check
fn add(a: i64, b: i64) -> i64 {
    return a + b
}

fn greet(name: string) -> () {         // 显式 Unit
    print("Hi ${name}")
}

fn echo(x: i64) {                       // 省略返回类型 = ()
    print(x)
}
```
<!-- /xr-source -->

**关键**：
- 参数**必须**带类型标注（与箭头函数一致）。每个参数各写各的类型，`fn f(a, b: T)` 是编译错误：不写类型的名字不会取后一个名字的类型。
- 返回类型省略 = `()`（Unit）；推荐显式标注以增强可读性。
- 函数体必须是块。

#### 5.2.1.1 错误签名

具名函数不写 `throws` 就保证不抛业务错误。`throws(E)` 放在参数列表之后、返回类型之前；返回 Unit 时也可写 `fn run() throws(E)`。`E` 的合法范围见 §2.2.2。`throws` 必须带类型（否则报 `E0210`）；`throws(Error)` 允许任意错误，`throws(Never)` 等价于不写。错误枚举的 union 表示允许抛出的多个类型。

<!-- xr-source:example 006-5-declarations-example-006 -->
```xray @fragment
fn add(a: i64, b: i64) -> i64 { /* body omitted */ }
fn parse(s: string) throws(ParseErr) -> i64 { /* body omitted */ }
fn load(path: string) throws(IoErr | ParseErr) -> Config { /* body omitted */ }
fn runAll() throws(Error) { /* body omitted */ }
```
<!-- /xr-source -->

上例只展示签名，函数体以注释省略；普通函数定义必须有函数体。编译器按函数体与被调签名做局部检查：未捕获错误必须包含在声明的错误类型内，超出时报错并建议补上或扩大 `throws(...)`；调用默认传播业务错误，也可在 `try { } catch` 区域内处理（§8）。签名是调用方依据，不依赖全程序错误推导。

入口文件的顶层语句和各模块状态的初始化表达式隐式允许任意错误（§5.2.8），但传播点仍须标记。`fn main()` 是普通具名函数，没有这项许可。闭包的期望类型与局部错误推导见 §2.8.1，不能将闭包推导规则用于省略 `throws` 的普通具名函数。

可能抛错的标准库公开 API 必须写带类型的 `throws(E)`，可包含受 `Error` 约束的泛型参数；不抛错 API 不需要额外子句。其他代码可以用 `throws(Error)` 声明不限定错误的边界。freestanding 与 `@strict(alloc)` 范围内禁止擦除后的错误类型 `throws(Error)`；带约束的泛型错误子句仍合法。panic 不进入 `throws`。

#### 5.2.2 默认参数值与命名实参

<!-- xr-source:example decl-fn-default -->
```xray @run
fn connect(host: string, port: i64 = 8080, tls: bool = false) {
    print(host, port, tls)
}

connect("localhost")              // port=8080, tls=false
connect("localhost", 443)         // tls=false
connect("localhost", 443, true)
```
```output
localhost 8080 false
localhost 443 false
localhost 443 true
```
<!-- /xr-source -->

- 默认值在**调用点**求值：省略已声明默认值的参数时，编译器在该调用点补入默认表达式，按实参顺序、每次省略调用各求值一次。
- 显式传 `null` 就是传入 `null`，**不会**触发默认值（默认值只在参数被省略时使用）。
- 有默认值的参数必须在尾部连续出现。
- 默认参数只作用于**具名函数/方法/构造器的直接调用**。通过函数值（函数类型变量）的间接调用不携带默认表达式，必须传入全部实参。
- 覆写方法不能再写默认值，写了报 `E0374`。默认值属于最先声明该方法的类，经任何一个子类调用都取那里的默认值；省略实参的模块要引入声明它的类。
- 默认表达式在声明方模块、类型参数和成员权限作用域内按参数类型检查，包括未使用的声明；不引用调用方局部变量。本次调用的形参（包括前面的形参）及 `this` 不在默认表达式作用域内。普通泛型只使用定义处约束，不因某个具体实例而获得额外能力。
- 接收者或被调用表达式先求值，然后显式实参从左到右求值，最后省略的参数按声明顺序各求值一次。显式实参不执行对应默认表达式。默认表达式可以有普通已准入函数效应；挂起、失败和拥有式结果清理遵循普通调用规则，失败不回滚先前副作用，也不进入尚未开始的被调用函数体。
- 函数的 `throws(E)` 只约束函数体，不包含调用方执行的参数默认表达式。调用的错误包含被调声明的错误，以及本次实际执行的默认表达式逃逸的错误；显式实参不承担被跳过默认表达式的错误。按实际泛型实参替换后再检查这一规则，不把所有默认值的错误无条件并入函数签名。
- 默认表达式在声明处检查。对于 `fn f(x: i64 = read()) {}`，省略实参的 `f()` 承担默认表达式的业务错误，显式 `f(1)` 则不执行默认表达式。调用点按 §8 检查处理后的逃逸错误。
- 默认表达式可以使用声明方可访问的私有名称；导出调用方不因此获得这些名称的直接访问权限。默认表达式先在声明处检查，再通过同一 Checked 特化与复验管线执行；不能依靠调用方重新绑定名称或运行时 AST 展开绕过权限。构造参数默认值在字段默认初始化及构造器体之前执行，不可观察部分构造的 `this`。

- 普通泛型调用先从显式参数和已有结果期待完成实参推导及完整约束验证，再计算缺省参数；被省略的默认表达式不额外提供调用方类型推导证据。默认表达式自身仍在声明处按泛型参数类型及原约束检查。
- 默认表达式的计算效应不继承被调用函数或构造器体的效应承诺。期待一个同步的函数值只约束这个函数值，不约束计算它的表达式；构造器体从不挂起，也不禁止在调用方先计算的默认值挂起。完整求值仍须符合实际调用方的承诺。

##### 命名实参与参数绑定

位置实参必须在命名实参之前；每个形参至多绑定一次，未知名字、重复名字、按位置给出后再命名、命名之后的位置实参均报 E0327。rest 只能按位置传递。直接调用具名函数、方法和构造器使用被调声明的参数名；函数值调用不能使用标签，包括具名函数的 const 别名。

<!-- xr-source:example decl-named-arguments -->
```xray @check
fn request(url: string, method: string = "GET", followRedirects: bool = true) -> string {
    return "${method} ${url} ${followRedirects}"
}
request("https://a")
request(url: "https://a", followRedirects: false)
```
<!-- /xr-source -->

接收者/被调表达式先求值，显式实参按书写顺序求值，省略的默认值按声明顺序求值。按形参顺序排列的是已经求出的值，不得重排表达式。期望类型与泛型证据按绑定后的形参位置取得；默认值不补充新的调用方推导证据。`ref`、`move` 位于标签后的值之前；参数名属于导出 API，跨模块保持同一名字。参见 §3.11。

#### 5.2.3 多返回值

<!-- xr-source:example decl-fn-multi-return -->
```xray @check
fn divmod(a: i64, b: i64) -> (i64, i64) {
    return (a / b, a % b)
}

var (q, r) = divmod(17, 5)
var result = divmod(10, 3)        // result 类型 (i64, i64)
```
<!-- /xr-source -->

**约束**：
- 返回类型用括号包裹元组：`(i64, bool)`。
- 单返回值不写括号：`: i64`。
- `return (a, b)` 必须带括号；裸逗号 `return a, b` 是编译错误（`E0801`）。

#### 5.2.4 参数模式

普通参数默认为 READ；写借用使用 `name: ref T`，取得值的持有权使用 `name: move T`，包括可复制值与不可复制资源。参数模式属于声明合同，不由具体 ABI 是传值、指针还是句柄决定。

<!-- xr-source:example decl-fn-param-modes -->
```xray @check
struct Vec2 { x: f64; y: f64 }

fn length_sq(v: Vec2) -> f64 {
    return v.x * v.x + v.y * v.y
}

fn translate(v: ref Vec2, dx: f64, dy: f64) -> () {
    v.x += dx
    v.y += dy
}

fn appended(xs: Array<string>, value: string) -> Array<string> {
    var result = copy xs
    result.push(value)
    return result
}

var point = Vec2{x: 3.0, y: 4.0}
translate(ref point, 1.0, 2.0)
```
<!-- /xr-source -->

| 参数模式 | 语义 |
|--|--|
| 无（READ） | 参数绑定不可重绑，其值语义部分只读；不含容器、不超过 128 字节的值可以直接保存或返回，其他的写 `copy` 才能保存或返回（§2.14.3） |
| `ref` | 独占可写 place 借用，修改回写调用方；调用点必须写 `ref place` |
| `move` | 接收方取得持有权及最终析构责任，参数绑定可重绑并修改其值语义部分；已有的容器交给它时写 `move` 或 `copy`，见下文 |

**把容器交给 `move` 参数时要写明意图。** 实参已经有自己的位置（变量、参数、字段、元素、`map.get(key)` 的结果，或某个分支是它们的条件表达式），而且值里有 Array / Map / Set / `JSON.Value`（判断同 §2.14.3）时，写出下面三种之一：

| 写法 | 含义 |
|--|--|
| `move x` | 交出本函数的局部变量或 `move` 参数，此后 `x` 在重新赋值前不能再用；`x` 可空时写 `(move x)!` |
| `copy x` | 另给一份，`x` 照常可用。字段、元素、模块变量和闭包外层的变量也可以这样写 |
| `exchange(ref x, next)` | 取走位置里的值，留下 `next`（§13） |

都不写时报 `E0397`；`x` 只是借来的（§2.14.3）时报 `E0383`，用 `copy`。不含容器、但超过 128 字节的值同样要写 `move` 或 `copy`，不写报 `E0330`。字面量、构造和调用的结果还没有位置，直接传。函数、方法（包括 `push`、`set` 和通道的发送）、构造函数、接口方法、函数值和 `go` 都遵守这条规则。

<!-- xr-source:example decl-fn-hand-over -->
```xray @error=E0397
fn total(rows: move Array<i64>) -> i64 {
    var sum = 0
    for (row in rows) { sum += row }
    return sum
}

fn main() {
    const rows = [1, 2]
    print(total(rows))          // error: 写 move rows 或 copy rows
    print(rows)
}

main()
```
<!-- /xr-source -->

<!-- xr-source:example decl-fn-hand-over-words -->
```xray @run
class Batch {
    rows: Array<string> = []
}

fn send(rows: move Array<string>) -> i64 {
    rows.push("end")
    return len(rows)
}

fn main() {
    const rows = ["a"]
    print(send(copy rows), rows)                // rows 照常可用
    print(send(move rows))                      // rows 交出，不复制

    const batch = Batch()
    batch.rows.push("b")
    print(send(exchange(ref batch.rows, [])))   // 取走字段的值，留下空数组
    print(len(batch.rows), send(["c"]))         // 字面量直接传
}

main()
```
```output
2 ["a"]
2
2
0 2
```
<!-- /xr-source -->

READ Array 参数不能直接索引写入、调用 `push` 或重绑参数；写 `var own = copy xs` 得到自己的副本后可以修改，原实参不受影响。保存可复制值不等于允许借用逃逸；视图或不可复制资源不能借此成为普通拥有式副本。READ class 参数同样不能重绑，但可调用修改同一对象的方法，不能把 READ 解释为整个可达图不可变。

`ref` 实参必须是类型精确匹配的可写 place，不能是 `const`、只读参数或临时值；`ref` 类型不变。调用先按 §3.0 E2 完成 receiver 与全部实参求值，再建立独占借用，覆盖检查、必要的 COW 分离、修改及回写。不得提前借用 receiver 而拒绝 `a.push(a[0])`。赋值仍遵循 E5 的位置子表达式、索引、右值、存储顺序。

可复制类型（包括 Array）也可声明 `move` 参数。初始化、显式移动后使用、不可复制资源消费和活动借用均须检查，详见 §2.14.5。参数模式参与函数类型身份，不隐式互换 READ/ref/move。消费、资源声明族和完整 `ref` / 视图调用的当前实现资格见 §17，不能由该语言合同推定已经实现。

消费参数在函数入口取得局部拥有式责任。隐式最后使用移动与显式 `move` 的可观察结果相同，释放顺序见 §16.8，完整实现资格见 §17。

普通输出使用返回值、tuple 或 struct；业务错误按 §8 的类型化 `throw` / `catch` 通道处理，不引入全局 `Result<T,E>`。C ABI 输出位置使用 `MutPtr<T>`，不把输出参数模式引入普通 Xray 函数。

#### 5.2.5 rest 参数

<!-- xr-source:example decl-fn-rest -->
```xray @check
fn sum(...nums: i64) -> i64 {
    var total = 0
    for (n in nums) { total += n }
    return total
}

sum(1, 2, 3)        // total = 6
```
<!-- /xr-source -->

- 普通具名函数和方法允许一个末尾 READ rest：`...name: T`；不能带默认值、`ref` 或 `move`。class、struct 和 enum 的实例方法与静态方法规则相同；匿名函数、构造器、运算符和接口成员不能有 rest。嵌套具名函数沿真实捕获和拥有者规则。
- 重写方法与被重写的方法必须同时有或同时没有 rest；带 rest 的方法不满足写作 `Array<T>` 的接口要求。
- 体内参数是只读绑定的 `Array<T>`；元素须满足既有 Array 保存和复制条件。不要求元素是 Sendable。普通值复制、COW、身份及失败清理规则保持。
- 固定前缀沿普通参数和默认值规则；合法默认参数连续位于固定前缀末尾、rest 之前。动态 Array 不能补固定参数。
- 取值后保留 rest 调用形状：`fn(...T) -> R` 或 `fn(P, ...T) -> R`。它与普通 `fn(Array<T>) -> R`、固定元数函数严格区分，不隐式互转；其它返回、错误与执行承诺的既有匹配规则保持。通过函数值调用不会获得声明的默认表达式。
- 调用可使用静态 Tuple 展开，以及至多一个最后的同元素类型 Array 展开（§3.9）；普通 rest 实参可在最后的 Array 之前。整个尾部保存为拥有式 Array，所有显式实参从左到右各求值一次，随后执行被省略的固定前缀默认表达式。

#### 5.2.6 函数提升

<!-- xr-source:example 006-5-declarations-example-012 -->
```xray @check
main()                       // OK：函数声明被提升

fn main() { print("hi") }
```
<!-- /xr-source -->

- 顶层 `fn` 声明被提升到当前作用域顶部。
- `var f = (x: i64) -> x`（赋值给变量的箭头函数）**不**提升。

#### 5.2.7 尾调用

编译器不把尾调用改写成循环。写在 `return` 后面的调用也是普通调用，自递归和互递归都不例外：每层尚未返回的调用都占用栈，层数受栈容量限制。栈耗尽时，程序打印 `stack overflow` 诊断并以失败状态结束（§16.4）。

`xray run` 和原生程序能到达的深度不同。原生程序由 C 编译器生成最终代码，它可能自行消除尾调用，也可能不消除，程序不得依赖这一点。递归层数随数据增长时，写成循环。

明确要求不保留当前调用帧的语句 `become` 在计划中，目前不可用。

<!-- xr-source:example 006-5-declarations-example-013 -->
```xray @check
fn factorial(n: i64, acc: i64 = 1) -> i64 {
    if (n <= 1) { return acc }
    return factorial(n - 1, acc * n)     // 普通调用，每层占用栈
}
```
<!-- /xr-source -->

#### 5.2.8 程序入口

xray **没有固定的 `main` 入口函数**。程序从**入口文件**的顶层开始顺序执行：遇到 `fn` 声明被提升注册，遇到表达式或语句立即执行。

<!-- xr-source:example 006-5-declarations-example-014 -->
```xray @run
// hello.xr（入口文件）
print("loading")          // 顶层语句，立即执行
fn greet() { print("hi") }
greet()                   // 必须显式调用
```
```output
loading
hi
```
<!-- /xr-source -->

- 入口文件是 `xray run`、`xray build` 等命令直接给出的文件，多文件项目也要给出。`xray.toml` 的 `[project]`（或 package manifest 的 `[package]`）可以用 `main` 字段写明入口文件，例如 `main = "src/main.xr"`；目前没有命令按这个字段选择入口。
- **只有入口文件可以包含可执行的顶层语句。** 被导入的模块，顶层只能包含声明（`import`、`export`、函数、类型与接口声明、`extern "C"` 块）以及模块状态的声明与初始化（`const`、`var` 及其初始化表达式）。被导入的模块中出现独立的表达式语句或控制流语句时，编译报错。模块状态按 §11.6 的拓扑序初始化。
- 入口文件的顶层语句和各模块状态的初始化表达式隐式允许抛任意错误，传播点仍须标记；未捕获时输出 `[Uncaught Error] <值>` 并以退出码 1 结束（§8）。
- 入口文件的顶层绑定属于执行顶层语句的那个任务，在自己的语句执行后才有值，遵守局部变量的规则：可以用 `move` 交出，仍持有的值在顶层语句结束时按声明的逆序释放。还在运行的任务、Iterator 和存起来的函数值各自保管所用的绑定，最后一份离开时才释放。没有函数使用的绑定还可以持有视图。导出的绑定保留到程序结束，不能移出（`E0397`）。
- 编译器按名字追踪哪些函数使用了入口文件的绑定，经由别的具名函数、函数值、闭包和默认实参的使用同样计入；把函数存进元组或数组也算使用它。结论不依赖内联或死代码消除。据此检查：
  - **先有值再使用。** 顶层语句直接使用，或经所用的函数使用一个尚未赋值的绑定，报 `E0372`，诊断写出经过的函数和赋值所在的行。函数声明可以写在绑定之前，只要首次使用该函数的语句在绑定之后。
  - **移出后不再使用。** `move` 交出绑定的值以后，重新赋值之前不得直接使用它（`E0396`），也不得运行使用它的函数（`E0382`）。使用它的函数值不能返回，也不能存进活得更久的位置（`E0382`）。任务和 Iterator 对可复制的 `const` 各有一份副本，不受移出影响；不可复制的 `const` 一旦有 `move` 就不能给它们使用，Iterator 也不能使用会移出的 `var`（`E0382`）。
  - **并行执行的函数。** `go`、`Thread.spawn`、`produce` 和 `sendable fn` 所运行的函数不得使用入口的 `var`（`E0363`），使用的 `const` 须满足 Sendable（`E0358`）。
  - **类型的成员。** 字段默认值、构造器和方法不得使用入口的绑定（`E0363`）。需要的值由参数传入或存成字段。
  - **导出的函数。** 不得使用入口的绑定（`E0363`）。
  - 值在编译期已知的标量、字符串和无载荷枚举 `const` 不算使用绑定：类型成员和导出函数可以用，写在何处都可以。
- 顶层只有声明且至少导出一项的文件是库模块。直接检查或运行它时按库模块对待，不适用以上两条。

把 `buffer` 交出后要先重新赋值：

<!-- xr-source:example decl-script-move -->
```xray @run
var buffer = [1, 2]
fn size() -> i64 { return len(buffer) }
print(size())
const sent = move buffer
buffer = []
print(size(), len(sent))
```
```output
2
0 2
```
<!-- /xr-source -->

诊断写出经过的函数，这里是 `work → increment → count`：

<!-- xr-source:example decl-script-capture -->
```xray @error=E0363
var count = 0
fn increment() { count += 1 }
fn work() { increment() }
go work()                 // error: work → increment → count
```
<!-- /xr-source -->

- `fn main()` 没有任何特殊含义，和其他具名函数遵守同一规则：省略 `throws` 即不抛错。入口文件顶层可直接调用 `main()`：

<!-- xr-source:example 006-5-declarations-example-015 -->
```xray @check
enum ConfigErr { Missing }

fn loadPort(path: string) throws(ConfigErr) -> i64 {
    if (path == "") { throw ConfigErr.Missing }
    return 8080
}

fn main() throws(ConfigErr) {
    var port = loadPort("app.toml")
    print(port)
}

main()
```
<!-- /xr-source -->

- 顶层语句默认不固定线程。需要主线程的程序在入口文件开头写 `@entry(main)`（§5.2.11）。
- 顶层不允许 `return`（编译错误 `E0306`）。

#### 5.2.9 `extern "C"` C FFI 声明块

**状态：部分实现。** 目前只能声明形如 `fn(i64) -> i64` 的外部函数，条件如下：

- 声明写在入口文件里。函数由同一项目 `xray.toml` 中唯一的 C 单元（`[[native.unit]]`）给出：一个 C11 源文件，函数与声明同名，不带头文件目录、宏定义和链接库。
- `safe`、`main`、`pinned` 和 `blocks` 已生效，`reenters` 会被拒绝。
- `xray build` 编译这个源文件并链接进可执行文件。`xray run` 还要求 manifest 写明 `vm = "verified-dynamic"`，并给出由同一源文件构建的动态库和完整的符号契约（contract）。它只支持一个外部函数，平台限于 macOS ARM64 和 Windows x64。

其他参数和返回类型、被导入模块中的声明、多个 C 源文件、系统库、符号改名、结构体布局核对，以及把 `CFn` 传给 C，都尚未实现。以下是完整功能的规则。

`extern "C"` 函数与 `CFn` 回调必须不抛业务错误。导出给 C 的 Xray 函数也必须不抛错；需要跨边界报告失败时，先在 Xray 包装函数中捕获错误并转换为 C 状态码。

在提供阻塞补位的 hosted 执行中，标注 `blocks` 的外部调用在进入时立即请求补位，受运行时的线程上限和背压约束。省略该修饰时，运行时将调用视为可能阻塞，达到 C6 的阻塞阈值时请求补位。调用返回后在原线程继续执行。调用本身的挂起和取消语义见 §16.4。

外部函数可在 `fn` 前写 `pinned`（如 `pinned safe fn glClear(mask: u32)`），表示它把状态存在调用者所在的线程上；写 `main` 表示它只能在主线程上运行。调用规则与 `pinned fn`、`main fn` 相同（§5.2.11）。

`unsafe extern "C"` 块只声明使用 C ABI 的外部**函数**，省略 `unsafe` 是编译错误。外部函数没有 Xray 函数体。标了 `safe` 的函数由声明者担保内存安全，可以直接调用，签名中不得出现 `Ptr<T>`、`MutPtr<T>` 或 `CFn`；其他函数的调用必须写在 `unsafe { }` 内：

<!-- xr-source:example 006-5-declarations-example-016 -->
```xray @fragment
unsafe extern "C" {
    fn malloc(n: usize) -> MutPtr<u8>
    fn free(p: MutPtr<u8>)
    fn cos(x: f64) -> f64
}

var p = unsafe { malloc(4) }
unsafe {
    p[0] = 42
    print(cos(0.0))
    free(p)
}
```
<!-- /xr-source -->

库、目标、symbol rename、原生源码/对象、typed flags、hash 与许可证都属于 `xray.toml` 的 NativePackagePlan，不写在普通源码中。`extern "C"` 不允许 `dylib/link` 子句、函数体、data/global，也不允许在块内声明 struct/union/packed/flex。

C ABI 聚合使用普通 Xray struct，并由 manifest 的 `[[native.layout]]` 绑定 C header/type。构建器生成 `sizeof`、`_Alignof` 与 `offsetof` 静态断言；任何不一致都在链接前失败。**未实现：** 编译器读取 `[[native.layout]]` 并检查写法，但不比较布局，所以与 C 类型不一致的结构体也能构建。下面的 `mem.sizeOf`、`mem.alignOf` 和 `mem.offsetOf` 也还没有：

<!-- xr-source:example 006-5-declarations-example-017 -->
```xray @pending
import mem

struct CHeader {
    tag: u8
    count: u32
}

print(mem.sizeOf<CHeader>())
print(mem.alignOf<CHeader>())
print(mem.offsetOf<CHeader>("count"))
```
<!-- /xr-source -->

规则：
- ABI 字符串必须显式写出；当前唯一支持值是 `"C"`。
- extern 块内函数只能声明签名，不能带 `{ }` 函数体；普通函数必须带块体。
- 函数的类型和修饰符（`safe`、`main`、`pinned`、`reenters`、`blocks`）写在声明里，manifest 只写构建事实；C 函数与声明不同名时才需要符号映射。目前发布包（`audit_mode = "shipping"`）的 manifest 仍须为每个符号写完整的 contract。源文件与 manifest 中的哈希不符时编译失败。
- C 输出指针先写入 raw `Buffer`。成功路径仅可在 `unsafe` 中调用 `mem.assumeInitialized<T>(move buffer)`；编译器要求 exact size/alignment、完整 output validity、success-path dominance 与 header layout evidence。失败/partial write 不能物化为 `T`。`mem.assumeInitialized` 尚未实现。
- 普通 Xray 函数没有 output parameter mode，返回值统一写 `return value`，不写 `return move value`。
- 每个编译目标只有一份数据布局，编译时检查、VM、原生后端、Slice/layout 查询与头文件核对共用它的 size/alignment/field-offset 结果。
- 边界类型是 `bool`、精确整数、`f32` / `f64`、`usize` / `isize`、`Ptr<T>`、`MutPtr<T>`，以及 `()` 返回。
- C 回调参数必须写成 `CFn<fn(A, B) -> R>`，不能使用普通 xray 函数类型 `fn(A, B) -> R`。
- `CFn` 实参必须是模块级、非捕获、签名精确匹配的 xray 函数；匿名函数、捕获闭包和 extern 函数本身会被拒绝。

<!-- xr-source:example 006-5-declarations-example-018 -->
```xray @fragment
unsafe extern "C" {
    fn bsearch(
        key: Ptr<u8>,
        base: Ptr<u8>,
        count: usize,
        size: usize,
        cmp: CFn<fn(Ptr<u8>, Ptr<u8>) -> i32>
    ) -> Ptr<u8>
}

fn zeroCmp(a: Ptr<u8>, b: Ptr<u8>) -> i32 {
    return 0
}

// zeroCmp 是模块级非捕获函数，可作为 CFn 回调。
```
<!-- /xr-source -->

#### 5.2.10 Manifest C ABI 导出

**状态：未实现。** 编译器会读取下面的导出计划，并拒绝格式错误的计划，但不导出任何函数：`xray build` 只生成可执行文件，没有生成共享库或 C 头文件的选项。以下是这项计划中功能的规则。

模块级 Xray 函数在源码中保持普通 `fn`；是否导出 C ABI、导出符号与可见性都由 `xray.toml` 的 typed export plan 指定：

<!-- xr-source:example 006-5-declarations-example-019 -->
```xray @check
fn add(a: i32, b: i32) -> i32 {
    return a + b
}

print(add(19, 23))        // Xray 内部仍是普通函数调用
```
<!-- /xr-source -->

```toml
[[export.c]]
xray = "add"
symbol = "xr_add_i32"
visibility = "default"
header = true
```

规则：
- `xray` 必须唯一解析到模块级、有函数体的普通函数；方法、匿名函数、嵌套函数与 extern 声明不能成为导出目标。
- `symbol` 必须是非空 C identifier；同一 AOT bundle 的 Xray target 与 C symbol 均不得重复。
- 导出边界的类型是 `bool`、精确整数、`f32` / `f64`、`usize` / `isize`、`Ptr<T>`、`MutPtr<T>`，以及 `()` 返回。
- 不直接导出 Xray managed value 或 by-value aggregate；与 C 共享结构体内存时通过 `Ptr<T>` / `MutPtr<T>` 传递地址。
- `header = true` 的 export 在生成的 C 头文件中有一个原型。共享库只能导出无需 runtime 初始化的函数。
- export plan 只选择导出目标，不绕过 ABI verifier，也不改变 VM 语义或普通 Xray 调用。

#### 5.2.11 挂起、调用前提与线程

参数和返回值的类型说不清三件事：调用能否挂起，调用者要保证什么，函数要在哪个线程上运行。下面的声明写明它们。

#### `suspend fn` 与 `@strict(suspend)`：声明调用能否挂起

具名函数、普通方法和匿名函数不写标记，编译器从函数体推导它们能否挂起。只有调用者看不到函数体的地方才声明：函数类型（§2.8）、接口方法，以及子类可以覆写的方法。

<!-- xr-source:example decl-suspend -->
```xray @run @id=decl-suspend
interface Source {
    suspend fn next() -> i64
}

class Ticks implements Source {
    value: i64
    init() { this.value = 0 }
    next() -> i64 {
        Task.yieldNow()
        this.value += 1
        return this.value
    }
}

struct Job {
    name: string
    body: suspend fn() -> i64
}

fn sum<S: Source>(source: S, count: i64) -> i64 {
    var total = 0
    for (i in 0..count) { total += source.next() }
    return total
}

fn apply(value: i64, change: fn(i64) -> i64) -> i64 { return change(value) }

@strict(suspend)
fn twice(n: i64) -> i64 { return apply(n, fn(x: i64) -> i64 { return x * 2 }) }

const ticks = Ticks()
const job = Job{ name: "sum", body: fn() -> i64 { return sum(ticks, 3) } }
print(job.name, twice(job.body()))
```
```output
sum 12
```
<!-- /xr-source -->

- 接口方法默认同步。实现可能挂起时，接口里写 `suspend fn next() -> i64`；没有写而实现会挂起，在实现处报 `E0385`。实现自己不写 `suspend`。接口没有写明的函数类型参数按同步处理。
- 覆写方法不能比父类方法挂起得更多：父类方法的函数体不会挂起时，会挂起的覆写在覆写处报 `E0385`。父类方法自己不挂起、但允许子类挂起时，写 `suspend fn`；经父类引用的调用因此按可能挂起处理。静态方法、私有方法、构造器、运算符、具名函数，以及没有子类能覆写的方法，写 `suspend` 是编译错误（`E0374`）。
- `@strict(suspend)` 写在具名函数或方法上，要求它从不挂起，不论传入什么实参。检查覆盖整条调用链，违反时报 `E0385` 并列出这条链。写在可以覆写的方法上时，所有覆写都要遵守。它不改变函数类型，也不是模块接口的一部分。
- 生成器体内的 `yield` 不是挂起：`@strict(suspend)` 用在生成器上时，检查的是体内的其它操作。
- `CFn` 回调、dedicated thread 的函数体、运算符和生成器的 `defer` 体本来就要求从不挂起，不用再写。

#### `@strict(alloc)`：从不分配内存

`@strict(alloc)` 写在具名函数或方法上，要求它的任何一次调用都不向分配器要内存，不论传入什么实参。两项要求可以写在一起：`@strict(suspend, alloc)`。挂起本身要分配内存，所以 `@strict(alloc)` 的函数也从不挂起。

<!-- xr-source:example decl-never-allocates -->
```xray @run @id=decl-never-allocates
enum Fault { empty }

@strict(alloc)
fn peak(samples: Slice<i64>) throws(Fault) -> i64 {
    if (len(samples) == 0) { throw Fault.empty }
    var best = samples[0]
    for (i in 1..len(samples)) {
        if (samples[i] > best) { best = samples[i] }
    }
    return best
}

@strict(alloc)
fn each(samples: Slice<i64>, visit: fn(i64)) {
    for (i in 0..len(samples)) { visit(samples[i]) }
}

@strict(alloc)
fn total(samples: Slice<i64>) -> i64 {
    var sum = 0
    each(samples, (n) => { sum += n })
    return sum
}

const samples = [3, 9, 4]
print(peak(samples[0:2]), total(samples[0:3]))
```
```output
9 16
```
<!-- /xr-source -->

检查覆盖整条调用链，违反时报 `E0339`，并列出到分配处为止的调用链：

<!-- xr-source:example decl-never-allocates-chain -->
```xray @error=E0339
fn label(n: i64) -> string { return "n = ${n}" }

@strict(alloc)
fn width(n: i64) -> i64 { return len(label(n)) }   // error: width -> label
```
<!-- /xr-source -->

- 算作分配：创建 class 对象、Array、Map、Set 与字符串（包括插值、拼接和 `toString()`），`copy` 一个容器，取固定长度数组的切片，保存一个有捕获的闭包，把编译时不能确定是哪个函数的函数值换成错误更多的类型，创建或推进迭代器，使用 Task，把错误变成 `Error`。写入 Array、Map、Set 的元素也算：存储可能与另一个值共享，写入前要先复制一份。有错误经过 `defer` 时，运行时要先记下这个错误，也算分配。
- 不算分配：struct、元组、enum、可空值与固定长度数组，读取容器，写入视图、字段和变量，调用类的方法，抛出和捕获类型具体的错误，以及只在一次调用期间使用、捕获的是形参、纯字节的值或 `i64` 变量的闭包。
- panic、栈的增长和释放内存不在要求之内。
- 不逃逸的函数参数由调用者负责：函数体会调用它时，每个调用点传入的函数也必须从不分配，否则在调用点报 `E0339`。因此有这种参数的函数只能按名字调用，不能再作为函数值使用。
- 调用保存下来的函数值和接口方法一律报错，因为编译器不知道会运行什么。泛型函数的要求须对所有类型实参成立。
- 签名里的错误类型必须具体：`throws(Error)` 报 `E0333`，带约束的泛型错误子句仍合法。
- 写在可以覆写的方法上时，所有覆写都要遵守。它不改变函数类型。

#### `unsafe fn`：由调用者保证前提的函数

有些函数的前提编译器查不了，例如"这个地址起的 `count` 个字节可读"。用 `unsafe fn` 声明它们，调用处就必须写 `unsafe { }`：

<!-- xr-source:example decl-unsafe-fn -->
```xray @run
import mem

// 调用者保证：从 address 起的 count 个字节有效。
unsafe fn total(address: Ptr<u8>, count: i64) -> i64 {
    var sum = 0
    for (var i = 0; i < count; i++) {
        sum += unsafe { address[i] } as i64
    }
    return sum
}

// buffer 同时给出地址和长度，所以这个函数自己就能保证前提，调用者不用写 unsafe。
fn totalOf(buffer: mem.Buffer) -> i64 {
    return unsafe { total(buffer.borrowPtr(), len(buffer)) }
}

fn main() {
    var buffer = mem.Buffer(4)
    unsafe { mem.set(buffer.borrowPtr(), 2, len(buffer)) }
    print(totalOf(buffer))   // 输出：8
}

main()
```
```output
8
```
<!-- /xr-source -->

规则：

- 模块级函数，以及 class、struct 和 enum 的静态方法与实例方法都可以标记。`unsafe` 写在 `suspend` 之前，其他修饰符写在 `unsafe` 之前，如 `private static unsafe fn`。构造器、运算符、局部函数、匿名函数和测试函数不能标记。
- 调用必须直接写在 `unsafe { }` 内，包括 `go` 调用和其他模块的函数。`for` 循环隐式调用的 `iterator()` 也受同样的检查。
- 标记不会让函数体变成 `unsafe` 块。体内读写裸指针或调用其他 `unsafe fn`，仍要写 `unsafe { }`。
- `unsafe fn` 不是函数值：不能赋给变量、作为实参传递，也不能取成绑定方法值。需要函数值时，写一个自己保证前提的普通函数或闭包来包装它。
- 接口方法不能标记，`unsafe` 方法也不能实现接口要求。重写方法的标记必须与被重写的方法相同。
- 标记是公开签名的一部分，计入模块接口摘要。

标准库中，凡是由调用者保证地址有效的函数都应声明为 `unsafe fn`。能自己检查清楚的函数不标记。

#### `unsafe` 字段：由 class 自己保证独占的字段

多个任务可以同时使用一个 Sendable class 的对象，所以它的字段在构造后不能再赋值（§10.12）。锁是例外：它的方法先保证只有一个任务使用某个字段，再修改这个字段。编译器查不了这个前提，因此这样的字段用 `unsafe` 标出，例如 `sync.Mutex<T>` 里的 `private unsafe _value: T`。

- 只有标准库可以声明 `unsafe` 字段。它必须是 `private`，不能是 `const` 或 `static`，所在的 class 必须实现 `Sendable`，字段的类型也必须是 `Sendable`。
- class 的方法使用它时不写 `unsafe { }`，但要自己保证：修改期间没有别的任务使用它，之后使用它的任务能看到修改后的值。

#### `main fn` 与 `pinned fn`：要求线程的函数

有的函数只能在主线程上运行，例如操作窗口的函数；有的把状态存在调用者所在的线程上，因此线程不能中途改变。这种要求写在声明上，编译器只看声明，不从函数体推断。

| 声明 | 可以在哪里调用 |
|--|--|
| `fn` | 任何地方 |
| `pinned fn` | 线程不会改变的地方：`go(pinned)` 任务、`sys.Thread.spawn` 的线程、主线程，以及其他 `pinned fn` 和 `main fn` 的函数体 |
| `main fn` | 主线程：写了 `@entry(main)` 的入口文件的顶层语句、`go(main)` 任务，以及其他 `main fn` 的函数体 |

<!-- xr-source:example decl-thread-functions -->
```xray @run
@entry(main)

class Label {
    text: string = ""
    main fn show(value: string) {
        this.text = value
        print("label: ${value}")
    }
}

fn load(n: i64) -> string { return "row ${n}" }

main fn refresh(label: Label) {
    label.show(await go load(7))        // 等待之后仍在主线程上
}

const label = Label()
await go(main) refresh(label)           // 对象没有离开主线程，不要求 Sendable
print(Task.isMain(), label.text)
```
```output
label: row 7
true row 7
```
<!-- /xr-source -->

<!-- xr-source:example decl-thread-refused -->
```xray @error=E0338
main fn show() { print("on the main thread") }

fn helper() { show() }                  // error: `helper` 可以在任何线程上运行
helper()
```
<!-- /xr-source -->

- **写法。** `main` 或 `pinned` 紧接在 `fn` 之前，二者只能写一个。`unsafe`、`suspend` 和其他修饰符写在它们前面，如 `export unsafe main fn`。模块级函数、局部函数、class、struct、enum 和接口的方法、`extern "C"` 函数、测试函数和函数类型都可以写；方法带上它们时保留 `fn`，如 `main fn draw() { }`。构造器和字段默认值不能写，它们可以在任何地方运行。
- **入口。** 程序默认不固定线程，顶层语句可能在等待之后换到另一条线程，`Task.isMain()` 为 `false`。在入口文件的首个导入或声明之前单独写一行 `@entry(main)`，顶层语句就在主线程上运行。这一行只能写一次，只能写在入口文件里，库文件中写它报 `E0338`。它不改变文件里各个函数的要求。
- **启动主线程任务。** 只有主线程上的代码可以写 `go(main)`。主线程以外的任务需要主线程做事时，用 Channel 把数据交给主线程上的接收者，或者用 `inbox` 事先登记的处理函数（§10.14）。`go(main)` 的实参留在主线程上，因此可以传入普通的可变对象和任何函数值，不要求 Sendable。`go(main)` 的函数同样不能使用外层的 `var`（§5.2.8）。
- **函数值。** 要求少的函数可以用在允许要求更多的地方：`fn` 可以当作 `pinned fn` 或 `main fn`，`pinned fn` 可以当作 `main fn`；反过来不行。把 `main fn` 存进普通函数类型的变量、字段或容器，或者传给 `escaping fn` 参数，都报 `E0338`。
- **借出的回调。** 不逃逸的参数只在本次调用期间运行，类型上没有写线程要求时，它在调用者的线程上运行。因此主线程上的代码可以把 `main fn` 传给 `items.forEach(...)` 这样的普通函数，写在这个位置的匿名函数也可以调用 `main fn`。`sendable fn` 参数可能在其他线程上运行，不适用这一条。
- **覆写与实现。** 覆写的方法、实现接口的方法不能比原来的声明要求更多，否则报 `E0374`。原来的声明写了 `main fn` 时，实现可以是 `fn`、`pinned fn` 或 `main fn`。
- **库模块的 `var`。** 它属于主线程：只有主线程上的代码和所在文件的初始化表达式可以使用它，否则报 `E0338`。库需要让各个任务共用的状态，写成 `const` 的 `Atomic`、`Mutex` 等同步类型。

#### 完整可运行示例

匿名函数字面量放在同步 `fn` 的位置时，编译器在它的定义处按当前泛型约束检查它从不挂起，特化不得补足缺失的证明。它捕获的函数值仍按各自的类型处理。位置没有写明类型时，匿名函数能否挂起由函数体决定（§2.8）。

默认参数表达式采用参数声明的相同期望类型，并在定义处检查，即使没有调用省略该参数。返回受限 callable 不意味着默认值计算过程也承诺不挂起；省略参数时，默认值计算的效应仍属于调用方。

闭包捕获与高阶函数：

<!-- xr-source:example 006-5-declarations-example-020 -->
```xray @run
fn apply(f: fn(i64) -> i64, x: i64) -> i64 {
    return f(x)
}

fn main() {
    var base = 10
    var addBase = fn(x: i64) -> i64 { return x + base }   // 闭包捕获 base
    print(addBase(5))            // 输出：15
    print(apply(addBase, 7))     // 输出：17（函数作为参数传入）
}

main()
```
```output
15
17
```
<!-- /xr-source -->

多返回值（元组）：

<!-- xr-source:example 006-5-declarations-example-021 -->
```xray @run
fn divmod(a: i64, b: i64) -> (i64, i64) {
    return (a / b, a % b)
}

fn main() {
    var (q, r) = divmod(17, 5)
    print(q)   // 输出：3
    print(r)   // 输出：2
}

main()
```
```output
3
2
```
<!-- /xr-source -->

### 5.3 `class` 声明

class 具有身份，赋值与保存参数只复制引用。class 方法不写 `ref` receiver；经只读参数或 `const` 绑定调用普通方法仍可修改对象，但不能重绑该参数或绑定。class 字段的 `ref` / 视图访问须保活对象；冲突在编译期按字段判断（见 §2.4.2），运行时不比较对象身份。

<!-- xr-source:grammar 006-5-declarations-grammar-03 -->
```ebnf
ClassDecl ::= AttrList? ('export' 'open'?)? 'class' Identifier TypeParams?
              ('extends' NamedType)?
              ('implements' NamedType (',' NamedType)*)?
              '{' ClassMember* '}'
ClassMember ::= FieldDecl | MethodDecl | UnsafeMethodDecl | SuspendMethodDecl | ThreadMethodDecl | InitDecl | StaticBlock | OperatorDecl
StaticBlock ::= 'static' Block
FieldDecl ::= Modifier* 'unsafe'? Identifier ':' Type ('=' Expression)?
MethodDecl ::= Modifier* MethodSignature Block
UnsafeMethodDecl ::= Modifier* 'unsafe' ThreadModifier? 'fn' MethodSignature Block
SuspendMethodDecl ::= Modifier* 'unsafe'? 'suspend' ThreadModifier? 'fn' MethodSignature Block
                      // Only a method that a subclass can override.
ThreadMethodDecl ::= Modifier* ThreadModifier 'fn' MethodSignature Block
MethodSignature ::= Identifier '(' ParamList? ')' ThrowsClause? ReturnType?
InitDecl ::= 'init' '(' ParamList? ')' ThrowsClause? Block
Modifier  ::= 'private' | 'protected' | 'override' | 'ref' | 'static' | 'const'
              // public visibility is the default
```
<!-- /xr-source -->

> **关于默认公开可见性和显式覆写**：
>
> - 公开是**默认可见性**——所有未带 `private` / `protected` 的字段/方法都是公开的；语言没有 `public` 修饰符。
> - 可见性受**编译期强制**：从类外访问 `private` / `protected` 成员、或从非子类访问 `protected` 成员，均报 `E0377`。
> - 实际覆写必须声明 `override`：编译器独立验证父类链中非私有实例方法的名称、签名和 receiver 权限；漏标、无对应目标或合同不匹配均拒绝。
> - 单纯实现接口方法不写 `override`。不支持 `abstract`；同名不同签、字段/方法隐藏、静态方法隐藏均为编译错误。
>
> 标准库和回归测试一致采用"省略默认修饰符"风格。

#### 5.3.1 基本类

<!-- xr-source:example decl-class-basic -->
```xray @check
class Animal {
    name: string                       // 字段
    private _age: i64 = 0              // 私有字段，可有默认值

    init(name: string) {
        this.name = name
    }

    speak() -> string {
        return "..."
    }

    static create(name: string) -> Animal {
        return Animal(name)
    }
}

var a = Animal("Rex")
print(a.speak())
print(Animal.create("Bob").name)
```
<!-- /xr-source -->

#### 5.3.2 继承

<!-- xr-source:example decl-class-inheritance -->
```xray @check
class Animal {
    name: string
    init(name: string) { this.name = name }
    speak() -> string { return "..." }
}

class Dog extends Animal {
    init(name: string) {
        super(name)                    // **必须**首语句（仅限派生类）
    }

    override speak() -> string {         // 显式覆写父方法
        return "woof"
    }
}
```
<!-- /xr-source -->

**约束**：
- 派生类构造器**第一行**必须是 `super(...)`（除非未声明构造器）；否则编译错误。
- 不能在 `super(...)` 之前访问 `this`。
- **覆写父类方法必须写 `override`**；该修饰符只用于类实例方法，不用于字段、构造器、静态方法、struct 或 enum。顺序为可选可见性、`override`；class 方法不声明 `ref` receiver。
- 同名不同签不是重载，也不是隐藏；必须改名或使用默认参数 / 命名工厂。
- 除覆写外，派生类不能声明与继承成员同名的字段或方法，静态方法也一样。父类链上的 `private` 成员虽然不可访问，名称仍被占用。违反报 `E0374`。
- 类默认只能在声明它的文件里被继承。`export class` 允许别的文件使用该类。跨文件继承需要父类显式声明为 `export open class`。直接导入、改名导入、带模块名的引用和重导出都按父类的声明文件判断。标准库和第三方包使用同一规则。一次交互会话算一个文件。
- 子类不会自动开放。同一文件里，开放的类可以继承未开放的类。外部子类仍可覆写继承来的公开和 `protected` 实例方法。方法没有单独的开放标记，实际覆写必须写 `override`。
- 私有构造器、定义了运算符、泛型或实现 `Sendable` 的类不能声明为 `open`。定义了运算符的类在本文件里也不能有子类。当前继承还要求父类能提供不会抛错的构造器。没有显式构造器时，每个字段都要有不会抛错的默认值。违反继承范围或开放条件报 `E0350`。
- `open` 仅在 `class` 前作为上下文修饰符，前面必须有 `export`，注解放在最前面。`final` 是普通名字。单独写 `open class`、使用旧的 `final class` 或在方法前写 `open`、`final` 报 `E0211`。
- `super.method()` 可在重写的方法体内调用被屏蔽的父类方法。

#### 5.3.3 修饰符

| 修饰符 | 适用 | 语义 |
|--|--|--|
| （无） | 字段/方法 | 默认 public——公开可见 |
| `private` | 字段/方法 | 仅声明类内部可访问（含同类其它实例）；子类与外部访问均报 `E0377` |
| `protected` | 字段/方法 | 声明类及其子类内部可访问；外部访问报 `E0377`。只看代码写在哪个类里，不看对象的类型：子类也可以访问参数 `other: Base` 的 `protected` 成员 |
| `override` | 类实例方法 | 必须匹配非私有父方法的签名与 receiver 权限；不可降低可见性：公开方法的覆写仍须公开，`protected` 方法的覆写可以保持 `protected` 或改为公开，违反报 `E0374` |
| `static` | 字段/方法 | 类级别，不属于实例；调用为 `ClassName.method()` |
| `const` | 字段 | 不可变字段——只能在声明类的构造器中经 `this` 赋值一次，之后重写报 `E0378` |
| `open` | 已导出类的声明前缀 | 允许在其他文件里继承 |
| `unsafe` | 方法；标准库类的私有字段 | 方法写 `unsafe fn`，前提由调用者保证。字段见 §5.2 的 `unsafe` 字段 |

**修饰符可组合**：`private const secret: string = "key123"`、`protected static counter: i64 = 0`。

静态方法通过声明类型限定访问，例如 `Box<i64>.make(value)` 或 `module.Box<i64>.make(value)`；实例限定的静态访问和类型限定的实例方法调用/取值均非法。局部同名绑定按正常名称解析遮蔽类型。静态方法没有隐式接收者，体内及默认参数中不提供 `this`。类型实参属于声明类型；方法自身的类型实参属于方法，不能互相代替。普通泛型体按定义处约束检查，实例化不得扩大可见性或构造权限。

静态方法的直接调用沿用尾部默认参数、从左到右求值、效应、挂起和失败清理合同；其函数值不捕获接收者，间接调用必须提供完整签名参数。私有静态方法以及静态工厂中的私有构造操作按声明所有者授权；公开工厂不会使调用方获得私有成员的直接访问权。返回值沿用普通函数的值语义和所有权规则。静态字段、静态初始化及继承规则不由静态方法准入隐式开启。

> 不可变字段使用 `const`。

#### 5.3.4 构造器

构造器可以声明 `init(...) throws(E)`；省略子句表示不抛错。构造调用 `Type(...)` 按该签名传播业务错误；构造失败不发布部分初始化的值。方法（包括 static、enum 与运算符方法）采用同样的 `throws(E)` 位置和局部检查规则。

<!-- xr-source:example 006-5-declarations-example-024 -->
```xray @check
class Point {
    x: f64
    y: f64
    init(x: f64, y: f64) {
        this.x = x
        this.y = y
    }
}

// 参数类型可省（从同名字段推断）
class Vector2 {
    x: f64
    y: f64
    init(x, y) {         // 等价于显式写 (x: f64, y: f64)
        this.x = x
        this.y = y
    }
}
```
<!-- /xr-source -->

- `init` 是类型成员位置的上下文关键字；旧 `constructor` 声明拼写拒绝，不保留别名。其它位置的 `init` 仍是普通标识符。
- 一个类**只有一个构造器**（不支持构造器重载）；要多种创建方式用 `static` 工厂方法。
- 构造器参数**类型可省**——若参数名与字段同名，从字段类型自动推断；其他情况必须显式声明类型，不得从调用位点倒推定义的类型或能力。
- 构造器隐式返回 `this`（编译期注入）。
- struct 显式构造器按字段声明顺序先执行声明处的默认表达式；无声明默认表达式的字段保持未初始化（包括数值字段），由构造体负责初始化。只有没有显式构造器时才生成合法的默认构造器。
- 合法的隐式构造器从字段初始化局部推导错误类型；有业务错误可能逃逸时，构造调用须按 §8 标记或处理。它不从调用方或全程序错误集合推导，不抛错的字段初始化不引入错误。
- 显式 `init` 的 `throws(E)` 必须覆盖字段初始化和构造器体逃逸的错误；省略该子句时两者均不得有业务错误逃逸。构造参数默认值按 §5.2.2 在调用点单独计入，不能与字段初始化混为同一个默认值错误合同。
- 字段读取前必须在每条到达路径上完成初始化；整体 `this` 的返回、方法调用或闭包捕获要求所有字段初始化。正常结束和无值 `return` 都返回完整的 `this`，构造器不能显式返回另一个值。失败不发布部分结构体，已执行的外部副作用不回滚。
- const 字段的声明默认表达式或构造体赋值构成唯一初始化；存在任一路径已初始化时不能再次赋值，循环回边也参与检查。mutable 字段初始化后可继续更新。
- 构造器的自然结束与无值 `return` 都先执行退出清理，再从已初始化字段组装并发布完整的 `this`。清理对 mutable 字段的合法更新进入最终构造结果；失败不发布结果。普通函数显式返回表达式先取值、再清理的值快照规则不因此改变。
- 有显式 `init` 的 struct 只允许在其声明模块内使用字段字面量；外部经 `Type(...)` 或具名工厂构造。无显式 `init` 的 struct 保留正常字段字面量规则。展开字面量不能绕过此权限，任何形式均不扩大私有字段权限。
- 派生类构造器必须首行调 `super(...)`。
- struct 可以**没有**构造器。这时只要每个字段都有默认值（§5.1.1），就能写 `Point()`：数值字段从零开始，`string` 和容器字段从空开始。有字段没有默认值时不能这样写。

#### 5.3.5 `Iterator<T>` 与 `Iterable<T>`

`Iterator<T>` 是 prelude 内建接口，是 `for-in` 的拉取协议，也是生成器函数（§3.16）的返回类型：

<!-- xr-source:example decl-iterator-protocol -->
```xray @fragment
interface Iterator<T> {
    hasNext() -> bool       // 是否还有下一个元素；不消费元素
    next() -> T             // 取下一个元素并前进
    nth(index: i64) -> T    // 从当前位置起前进 index 个元素并返回
}

interface Iterable<T> {
    iterator() -> Iterator<T>
}
```
<!-- /xr-source -->

规则：

- 任何实现 `iterator()` 的类型都可用于 `for-in`；内建集合与 `string`（按 `rune`）已实现。
- `for-in` 只保证按 `hasNext()` / `next()` 拉取，**不保证**调用次数与调用时机之外的任何行为。
- `next()` 返回 `T` 而非 `T?`：**耗尽不由返回值表示**。协议是两步的——每次 `next()` / `nth()` 之前必须先由 `hasNext()` 返回 `true`。在 `hasNext()` 为 `false` 后调用 `next()` 属于契约违规：运行时以 `E0432` panic 报告，不返回零值，也不返回 `T` 所禁止的 `null`（§18.3）。
- `Iterator<T>` 是**一次性**的：耗尽后 `hasNext()` 恒为 `false`，不可重置。需要再次遍历时重新调用 `iterator()` 或重新调用生成器函数。
- 迭代期间修改集合的行为由该集合定义。内建 `Array<T>` 的 for-in 持有拥有式逻辑值快照，修改或重绑源数组不使该快照失效（§14.7）；其它集合与身份 iterator 的失效规则由各自合同定义。
- `Iterator<T>` 没有 Source `close()` 方法。生命周期关闭会排空已经登记的生成器清理；提前放弃不再执行普通剩余 body（§3.16.3）。

生成器函数（体内使用 `yield expr`）由编译器自动实现该接口，无需手写。

#### 5.3.6 完整可运行示例

以下为自包含、可运行并通过 `xray check` 验证的完整程序（注释标注真实输出）。

继承与显式覆写：

<!-- xr-source:example 006-5-declarations-example-027 -->
```xray @run
class Animal {
    name: string
    init(name: string) { this.name = name }
    speak() -> string { return "..." }
}

class Dog extends Animal {
    init(name: string) { super(name) }
    override speak() -> string { return "woof" }
}

fn main() {
    var d = Dog("Rex")
    print(d.name)      // 输出：Rex
    print(d.speak())   // 输出：woof
}

main()
```
```output
Rex
woof
```
<!-- /xr-source -->

具名变量调用遵循上述合同，完整实现资格见 §17。

### 5.4 `struct` 声明

可复制 struct 按字段声明类型保留逻辑副本：Array 等拥有式容器字段保持值语义，class 与同步字段只复制身份引用。字段可以是 Array 或 class；不能将 struct 限制为仅含标量和 string，也不能把 struct 复制误写为复制整个 class 对象图。字段仍须满足初始化、存储及可复制性要求（§2.14.6）。

struct / enum 修改自身值语义部分的方法显式使用 `ref` receiver；只读 receiver 可以保存可复制副本，不能直接修改自身。`ref` 方法里可以写 `this = v`，把调用处那个位置的值整个换掉，规则与给 `ref` 参数赋值相同；enum 没有可写的字段，这是它的 `ref` 方法改变自身的写法，例如 `ref next() { this = Light.Green }`。只读方法和 class 方法里不能给 `this` 赋值。任何方法都不能接管它的接收者，因为调用处看不出值被交出；`move finish()` 是语法错误。需要接管时，声明带 `move` 参数的函数或静态方法，例如 `static finish(builder: move Builder)`，调用写 `Builder.finish(move builder)`。完整聚合、receiver 和借用声明族的实现资格见 §17。

<!-- xr-source:grammar 006-5-declarations-grammar-04 -->
```ebnf
StructDecl ::= AttrList? Visibility? 'move'? 'packed'? 'struct' Identifier TypeParams?
               ('align' '(' IntegerLiteral ')')?
               ('implements' NamedType (',' NamedType)*)?
               '{' StructMember* '}'
StructMember ::= FieldDecl | MethodDecl | UnsafeMethodDecl | ThreadMethodDecl | InitDecl | StaticBlock | OperatorDecl
```
<!-- /xr-source -->

<!-- xr-source:example decl-struct-point -->
```xray @check
struct Point {
    x: f64
    y: f64

    magnitude_sq() -> f64 {
        return this.x * this.x + this.y * this.y
    }
}

// 两种创建方式
var p = Point()                  // 默认构造（字段为零值）后逐个赋值
p.x = 3.0
p.y = 4.0

var q = Point{x: 3.0, y: 4.0}        // struct 字面量：类型名 + { field: value }
var pt = Point{x: 1.0, y: 2.0}

// 值语义：赋值与传参都是拷贝
var b = q                            // b 是 q 的独立拷贝
b.x = 99.0
// q.x 仍为 3.0
```
<!-- /xr-source -->

**聚合字面量的字段规则**（名义 struct 的声明字段）：

- 字面量中出现的每个字段名必须是该类型声明过的字段；未声明的名字是编译错误 `E0380`。
- 每个声明过的字段都必须被设置；只有**声明处带默认值**或**类型可空**的字段允许缺省，其余缺省是编译错误 `E0381`。
- struct 字段默认表达式在声明模块和声明类型参数作用域内检查，包括未使用的声明；不能捕获构造调用方的局部变量。字面量先按书写顺序求值显式字段，再按字段声明顺序求值被省略字段的默认表达式；显式提供的字段不执行其默认表达式。默认表达式允许普通已准入函数效应，失败不撤销之前的副作用，但不发布部分结构体值。
- 需要整体零值时写 `Point()`，不要靠字面量缺省字段来隐式取零值。
- **`union` 例外**：union 的成员共享同一块存储，同时只有一个成员是活的，因此 union 字面量必须**恰好**设置一个成员。设置 0 个（活成员未定义）或多个（写入互相覆盖）都是 `E0381`。

<!-- xr-source:example 006-5-declarations-example-029 -->
```xray @check
struct Config {
    host: string
    port: i64 = 8080        // 声明默认值：字面量中可省
    label: string?          // 可空：字面量中可省
}

var c = Config{host: "localhost"}    // OK
// Config{host: "h", ports: 1}       // 编译错误 E0380：没有字段 'ports'
// Config{port: 1}                   // 编译错误 E0381：缺少字段 'host'
```
<!-- /xr-source -->

**与 `class` 的差异**：

| 维度 | `class` | `struct` |
|--|--|--|
| 内存语义 | 身份引用 | 逻辑值；物理布局不改变复制合同 |
| 赋值/保存参数 | 复制身份引用 | **按字段复制**（`var b = a` 保留逻辑副本） |
| 继承 | 支持 `extends` | **不支持**继承 |
| `implements` | ✅ | ✅ |
| 泛型 | ✅ | ✅ |
| `static` / `private` / `protected` / `const` | ✅ | ✅ |
| 构造器 | `init(...)` | 省略时，每个字段都有默认值才能写 `T()`（§5.1.1） |
| 字面量 | 无 | `TypeName{field: value, ...}` |

**适用场景**：
- 数学类型（Vec2/Vec3/Quat/Color）
- 短生命周期值（迭代器状态、临时元组替代）
- 性能敏感、希望避免堆分配的数据

#### 5.4.1 值语义示例

可复制 `struct` 是值类型，赋值与保存参数按字段保留逻辑副本；普通 READ 参数只读访问该值，允许保存副本，不强制某一种物理 ABI：

<!-- xr-source:example 006-5-declarations-example-030 -->
```xray @run
struct Point {
    x: i64
    y: i64
}

fn main() {
    var p = Point{x: 3, y: 4}
    var q = p            // struct 赋值是拷贝
    q.x = 99
    print(p.x)           // 输出：3（不受影响）
    print(q.x)           // 输出：99
}

main()
```
```output
3
99
```
<!-- /xr-source -->

#### 5.4.2 声明级对齐

`struct` 声明可以在类型参数之后、`implements` 之前写 `align(N)`，为这个类型的每个存储位置规定最小对齐；泛型 struct 同样适用，对齐不随类型实参改变。

- `N` 是整数字面量，必须是 2 的幂，且不小于该 struct 的自然对齐（各字段对齐的最大值）。非 2 的幂与小于自然对齐都是编译错误；零、负数与超出目标平台能力的结果同样是编译错误。
- 对齐是声明身份的一部分：字段表与名字相同、`align(N)` 不同的两个 struct 不是同一个类型，不能互相赋值、不能比较，也不能作为同一个泛型实参。
- 类型大小补齐到 `N` 的整数倍。数组元素间距等于补齐后的大小，因此每个元素都满足 `N` 对齐。
- 该类型的每个存储位置都满足 `N` 对齐：struct 字段、模块变量、栈上值、堆上值以及数组元素。安全代码观察不到地址，`unsafe` 与 FFI 可以观察到，因此这条约束按可观察行为保证，不能只在声明处记录。
- 没有 `align(N)` 时类型按字段的自然对齐布局。

#### 5.4.3 不可复制的值：`move struct` 与 `move enum`

`move struct` 与 `move enum` 声明的类型，每个值只有一份。它可以被读取、就地修改和借出，也可以用 `move` 整个交出，但没有任何写法能得到第二份；即使类型只含一个整数也是如此。连接、句柄、许可证这类代表唯一事物的值适合这样声明。

<!-- xr-source:example decl-move-struct -->
```xray @run
move struct Connection {
    host: string
    sent: i64
}

class Pool {
    private spare: Connection
    init(first: move Connection) { this.spare = move first }
    replace(next: move Connection) -> Connection {
        return exchange(ref this.spare, move next)
    }
}

fn send(connection: ref Connection) { connection.sent += 1 }
fn close(connection: move Connection) -> string {
    return "${connection.host}: ${connection.sent}"
}

fn main() {
    var a = Connection{host: "a", sent: 0}
    send(ref a)
    const pool = Pool(move a)
    const old = pool.replace(Connection{host: "b", sent: 0})
    print(close(move old))

    const maybe: Connection? = Connection{host: "c", sent: 7}
    if (maybe != null) { print(maybe.sent) }
}

main()
```
```output
a: 1
7
```
<!-- /xr-source -->

- **交出一律写 `move`。** 已有名字的值要放进新名字、字段、参数或另一个值时写 `move x`，原名字从此不能再用；不写是 `E0397`。`return x` 返回函数自己的变量时不必写。只是借来的值不能交出，报 `E0383`，此时把形参声明为 `move`，或用 `ref` 就地使用。
- **要让位置继续有值，用 `exchange(ref place, next)`。** 它放入新值并交回旧值。字段、模块变量和仍要使用的变量都靠它取出。
- **`copy x` 不成立**，报 `E0358`；要求 `Copyable` 的类型参数也不接受它（§9.2）。因此它不能作为 `Array`、`Set`、`Map` 的元素，不能作为通道消息、任务结果或错误，也不能进入 `...` 参数。
- **含有它的类型同样不可复制。** `T?`、元组和泛型类型按成分判断，不必另写。泛型 struct 和 enum 的每个类型实参都参与判断，即使字段或载荷没有用到该实参。`struct` 或 `enum` 的字段或载荷含有它时，声明自己也必须写 `move`，否则在该字段处报 `E0358`。class 可以直接持有：复制对象引用不会复制对象里的值。
- **按模式取出。** `match (x)` 与解构只为各部分命名，值仍留在 `x` 里；写 `match (move x)` 才把它拆开，之后各部分可以分别交出。
- **函数值。** 不逃逸的函数值可以使用它；会被保存或返回的函数值不能，报 `E0383`。需要长期使用时，把值放进 class，让函数值使用那个对象。
- `move` 写在可见性之后、`packed` 之前。class 与接口不接受它。

### 5.5 `interface` 与 `implements`

xray 接口实现是**显式声明的**（与 Go 的隐式实现不同）：类 / struct 必须用 `implements` 列出实现的接口。

<!-- xr-source:grammar 006-5-declarations-grammar-05 -->
```ebnf
InterfaceDecl ::= Visibility? 'interface' Identifier TypeParams?
                  ('extends' NamedType (',' NamedType)*)?
                  '{' InterfaceMember* '}'
InterfaceMember ::= ('suspend'? ThreadModifier? 'fn')? Identifier TypeParams? '(' ParamList? ')' ThrowsClause? ReturnType? WhereClause?
```
<!-- /xr-source -->

<!-- xr-source:example decl-interface-shape -->
```xray @check
interface Shape {
    area() -> f64
    perimeter() -> f64
}

// 接口方法返回类型可省略（默认 ()）
interface Greeter {
    greet(name: string)             // 等价于 greet(name: string) -> ()
    log()                           // 无参无返回
}

class Circle implements Shape {
    radius: f64
    init(r: f64) { this.radius = r }
    area() -> f64 { return 3.14 * this.radius * this.radius }
    perimeter() -> f64 { return 6.28 * this.radius }
}

// 实现多个接口
class Logger implements Shape, Greeter {
    radius: f64
    init(r: f64) { this.radius = r }
    area() -> f64 { return 3.14 * this.radius * this.radius }
    perimeter() -> f64 { return 6.28 * this.radius }
    greet(name: string) { print("hello,", name) }
    log() { print("logging") }
}

fn describe<S: Shape>(s: S) -> string {
    return "area=${s.area()}, perimeter=${s.perimeter()}"
}
```
<!-- /xr-source -->

<!-- xr-source:example interface-as-value-type -->
```xray @pending
interface Shape {
    area() -> f64
}

class Square implements Shape {
    side: f64
    init(side: f64) { this.side = side }
    area() -> f64 { return this.side * this.side }
}

fn describe(s: Shape) -> string {     // 接口作为参数的类型
    return "area=${s.area()}"
}

print(describe(Square(2.0)))
```
<!-- /xr-source -->

**约束**：

- 接口可继承其他接口（`extends`）；支持泛型 `interface Container<T>` 与受约束 `interface Stats<T: Integer>`。
- 类 / struct 用 `implements I1, I2, ...` 声明实现一个或多个接口（**显式**，不存在隐式实现）。
- 实现类**必须**提供所有接口成员（方法同名同参同返回；属性同名同类型）。
- 接口方法声明中的**返回类型可省略**（默认 `()`）。
- 接口方法默认 `abstract`（无方法体）。
- 接口方法可声明 `throws(E)`；实现与覆写的错误类型必须是要求的子集，也可以不抛错。参数、模式、receiver 和返回类型仍按原有匹配规则检查。
- 接口可声明**属性签名**（`length: i64`、`const id: i64`）；实现类型可提供同类型的字段或访问器。const 属性要求可读，普通属性要求可读可写；实现的读取/写入权限不能窄于对应接口要求。
- 实现类可以提供额外的方法（接口仅定义最小集）。

#### 方法要求身份与静态泛型见证

接口身份由 canonical module 与声明名确定，接口应用另含有序类型实参。成员身份属于其原始接口声明；继承展开不创建新的身份。类型参数按所属声明和序号绑定。实现关系由名义类型声明中的显式 `implements` 建立，一个类型与一个接口应用至多声明一次；同名方法本身不证明实现关系。

继承必须无环，包括未使用的声明。同源成员经相同类型替换到达时去重；不同来源的同名成员仅在完整合同完全相同时合并查找，同时保留全部实现义务。合同包括成员种类、receiver、参数数目/模式/类型、结果类型与 callable 承诺；不相同则拒绝歧义，不按继承、约束或导入顺序挑选。重新声明继承成员同样须精确匹配。参数名字不参与签名比较，但 manifest 按各声明自己的参数名字绑定。

实现方法必须是该类型的公开实例方法，精确满足参数、结果及 receiver 合同；静态、私有、受保护、构造和 cleanup 函数不能充当见证。除错误类型的子集协变外，不新增一般协变/逆变转换。实现可以在接口写了 `suspend fn` 时从不挂起，但不能比接口挂起得更多，也不能要求接口声明为 `suspend fn` 的参数从不挂起。同名合并要求须绑定该类型的同一个方法身份。

泛型约束为标记与接口应用的合取，相同约束重复幂等；派生接口通过明确的类型替换蕴含祖先要求。定义处成员访问必须绑定到约束所提供的要求身份及完整签名；具体实参的额外方法不能补足证明，未使用的非法泛型也拒绝。证明及其缓存必须包含参数环境。抽象方法没有已检查实现体，错误类型完全由 `throws` 签名给出，省略即 `Never`；其余能力仍按各自公开合同或未承诺时的未知 callable 上界处理。实现须在定义处证明这些义务。

接口要求可有自身类型参数，例如 `I<A>.map<U:C<A>>(value:U)->U`。接口外围与方法自身参数按真实owner及ordinal分别绑定，完整空间为 `[interface parent, method own]`；自身名字不遮蔽外围，条件可引用后续自身参数。自身where仅约束自身参数。调用的显式列表只填own，parent来自定义处约束应用；调用方必须证明全部条件。继承同名方法按own数量、完整签名和alpha对齐后的条件双向蕴含比较，重复与冗余祖先幂等，同时保留全部原要求身份。实现向量为 `[nominal parent, method own]`；其条件只能由名义前提与原要求方法前提蕴含，不能用实现自身条件自证，实现体仍按自身声明检查。Checked特化及独立来源复验保留完整nominal+own实参，即使own未出现在物理签名中也不能省略。

受约束接收者的接口方法取值 `receiver.read` 或 `receiver.map<i64>` 先以原要求应用及完整条件检查；接收者只求值一次并保存当时的值。首个执行族支持没有own参数或完整显式own列表，所得callable无默认参数并保留原签名及承诺，不从未来具体实现增加能力。函数值采用普通typed helper与FUNCTION_REF；helper继承真实调用者参数/条件，内部要求调用保留完整parent+own，外层函数引用保留完整caller参数，两层来源各自复验。捕获、复制、挂起、结果所有权和物理释放遵循普通函数值合同；不增加格式、字典或独立执行路径。

Checked 拥有约束、接口应用、要求身份和显式实现映射。单态化只选择已证明的见证，转换为普通调用并复验后进入 Lowered；不得重新按具体类型的成员名猜选实现。普通实例在不可变 Program 封存前完成，无运行时泛型字典或未解见证 fallback。此规则不取消接口值及可覆写 class 方法的动态分派。若约束的实现是可覆写的类方法，直接调用和先取出方法值再调用都按接收者的实际类型选择实现。取出方法值时保存的接收者决定此后的分派。检查挂起、抛错、分配和线程要求时，按普通类方法调用的规则考虑所有可能的覆写。

当前新 XIR 已接通普通 read receiver 方法、显式 struct/enum 实现与定义处泛型成员调用：Checked 保存原要求身份及实现映射，在 Checked 上选择见证、特化并复验后进入 Lowered。泛型 struct/enum 的实现受其名义声明前提约束，方法额外条件不得补足缺失的类型前提。enum 普通 READ/static 方法复用名义方法机制，载荷先经 match 解构；方法及内建成员碰撞按 §5.6.7 在声明处拒绝。该子集已有 Windows VM/native 独立预期验证，不代表完整声明族或全部安全资格完成。接口方法自身泛型的完整显式列表、内联/where条件及调用值形状推断已取得上述Windows范围验证；晚结果上下文补足和显式方法取值为下一验证族，完整双向和函数值上下文推断仍OPEN。属性、其他 receiver、未接通的 enum name/toString/variants 消费和接口值仍须分别实现和验证，未接通的表面明确拒绝；上述语言目标不因此缩减。

<!-- xr-source:example 006-5-declarations-example-032 -->
```xray @check
// 接口继承
interface HasLength {
    length() -> i64
}
interface SizedCollection<T> extends HasLength {
    first() -> T
}

class Buffer implements SizedCollection<i64> {
    private data: Array<i64>
    init(first: i64) { this.data = [first] }
    length() -> i64 { return len(this.data) }
    first() -> i64 { return this.data[0] }
}
```
<!-- /xr-source -->

#### 实现资格

接口、`implements` 和多态遵循上述合同，完整实现资格见 §17。

### 5.6 `enum` 声明

xray 的 `enum` 是**安全 tagged aggregate**：每个值包含编译器分配的声明顺序 tag，并且只有当前 tag 对应的 payload 可读。无 payload 的简单 enum 只是 payload size 为 0 的 tagged aggregate；带 payload 的 enum 是同一模型下的安全 sum type。

<!-- xr-source:grammar 006-5-declarations-grammar-06 -->
```ebnf
EnumDecl       ::= AttrList? Visibility? 'move'? 'enum' Identifier TypeParams?
                   ('implements' NamedType (',' NamedType)*)?
                   '{' EnumVariant (',' EnumVariant)* ','? (EnumMethod | OperatorDecl)* '}'
EnumVariant    ::= Identifier
                 | Identifier '{' EnumFieldDecl (',' EnumFieldDecl)* ','? '}'
EnumFieldDecl  ::= Identifier ':' Type
EnumMethod     ::= 'ref'? ('unsafe' 'fn')? Identifier TypeParams? '(' ParamList? ')' ThrowsClause? ReturnType? Block
                 | 'static' ('unsafe' 'fn')? Identifier TypeParams? '(' ParamList? ')' ThrowsClause? ReturnType? Block
```
<!-- /xr-source -->

> 变体声明必须排在前面（逗号分隔），方法声明排在所有变体之后（无逗号，靠块边界分隔，与 `class` 内方法一致）。详见 §5.6.7。

枚举类型的身份由所属模块、声明及有序类型实参共同确定；局部类型编号或相同 ordinal 不足以识别枚举类型。非 nullable enum 必须显式初始化，不隐式选择第一个变体。声明至少包含一个变体；变体名在声明内唯一，payload 字段名只须在所属变体内唯一。复制和销毁仅作用于活动变体的载荷；值逃逸不延长 Program 或 Instance 的执行权限。

#### 5.6.1 简单枚举（0-payload enum）

<!-- xr-source:example decl-enum-simple -->
```xray @run
enum Color { Red, Green, Blue }

print(Color.Red.ordinal)     // 0
print(Color.Blue.ordinal)    // 2
print(Color.Red.name)        // Red
print(Color.Red.toString())  // Color.Red

enum HttpStatus {
    OK,
    NotFound,
    InternalError

    code() -> i64 {
        return match (this) {
            HttpStatus.OK => 200,
            HttpStatus.NotFound => 404,
            HttpStatus.InternalError => 500,
        }
    }
}
```
```output
0
2
Red
Color.Red
```
<!-- /xr-source -->

enum variant 使用声明顺序形成稳定的 `ordinal`，不声明额外 backing value。协议数值、字符串符号等外部表示通过 `const`、方法或显式转换函数表达。

#### 5.6.2 Payload enum

payload 变体使用具名记录字段；每个字段必须有非空且唯一的名称：

<!-- xr-source:example decl-enum-payload -->
```xray @check
enum Option<T> {
    Some { value: T },
    None,
}

enum NetEvent {
    Connected,
    Disconnected { reason: string },
    DataReceived { bytes: Array<u8> },
    Error { code: i64, message: string },
}

// 递归 enum 的 payload 必须经 class 节点间接化
class ExprNode {
    expr: Expr
    init(expr: move Expr) { this.expr = move expr }
    get() -> Expr { return copy this.expr }
}

enum Expr {
    Number { value: i64 },
    Binary { op: string, left: ExprNode, right: ExprNode },
    Call { name: string, args: Array<Expr> },
}
```
<!-- /xr-source -->

直接按值递归的 enum payload 会导致无限大小，必须编译拒绝（`E0352`）。递归数据结构必须显式间接化，有两种手段：

- **class 节点**：class 是引用类型，字段只占一个指针宽度，因此 `Binary { op: string, left: ExprNode, right: ExprNode }` 布局有限。
- **容器槽**：`Array<Expr>`、`Map<K, Expr>` 等容器把元素存在自己的存储里，payload 只保存容器句柄。

`T?` 不构成间接化——nullable 不改变 payload 的按值布局，`Binary { op: string, left: Expr?, right: Expr? }` 同样被 `E0352` 拒绝。

#### 5.6.3 构造与解构

构造：

<!-- xr-source:example 006-5-declarations-example-035 -->
```xray @check
enum Color { Red, Green, Blue }
enum Option<T> { Some { value: T }, None }
enum NetEvent {
    Connected,
    DataReceived { bytes: Array<u8> },
    Error { code: i64, message: string },
}

var c = Color.Red
var r1 = Option<i64>.Some { value: 42 }
var e1 = NetEvent.DataReceived { bytes: [1, 2] }
var e2 = NetEvent.Error { code: 404, message: "not found" }
var e3 = NetEvent.Connected                         // unit 变体不写 braces
```
<!-- /xr-source -->

<!-- xr-source:example 006-5-declarations-example-035-inferred -->
```xray @pending
enum Option<T> { Some { value: T }, None }

var r1 = Option.Some { value: 42 }                  // 由载荷推断 T=i64
```
<!-- /xr-source -->

解构（match）：

<!-- xr-source:example decl-enum-match -->
```xray @check
enum NetEvent {
    Connected,
    Disconnected { reason: string },
    DataReceived { bytes: Array<u8> },
    Error { code: i64, message: string },
}

fn handle(event: NetEvent) {
    match (event) {
        NetEvent.Connected                         => print("connected"),
        NetEvent.Disconnected { reason }           => print("by:", reason),
        NetEvent.DataReceived { bytes }            => print(len(bytes)),
        NetEvent.Error { code, message: msg }      => print(code, msg),
    }
}
```
<!-- /xr-source -->

详见 §6.3。

#### 5.6.4 enum 值 API

实例属性（作用在枚举值上）：

<!-- xr-source:example decl-enum-properties -->
```xray @run
enum Color { Red, Green, Blue }

print(Color.Red.name)        // 变体名 (string)
print(Color.Red.ordinal)     // 声明顺序 tag (i64，从 0)
print(Color.Red.toString())  // "<EnumName>.<VariantName>" 格式
```
```output
Red
0
Color.Red
```
<!-- /xr-source -->

enum 值提供 `name`、`ordinal` 与 `toString()`。name只返回活动变体的声明名，toString只返回原enum声明名和活动变体名，不附加泛型实参、不读取或格式化payload、不调用载荷回调。两者按原类型与成员权限检查，不能授予构造权限或隐式Stringable见证；描述查询也不能补足原泛型约束。它们不提供 `value`、`rawValue`、`fromName` 或 `fromOrdinal` 等隐式 backing-value/reflection API。

#### 5.6.5 遍历

仅由无 payload 变体组成的具体 enum 可以直接迭代实际 enum 值；任意具体 enum 都可通过 `.variants` 迭代声明级描述符：

<!-- xr-source:example decl-enum-iteration -->
```xray @pending
enum Color { Red, Green, Blue }
enum NetEvent {
    Connected,
    Error { code: i64, message: string },
}

for (color in Color) {
    print(color.name)                     // color: Color；Red、Green、Blue
}

for (variant in NetEvent.variants) {
    print(variant.ordinal)                // variant: EnumVariant<NetEvent>
    print(variant.name)
    for (field in variant.payloads) {
        print(field.name)                 // field: EnumPayloadField<NetEvent>
        print(field.type)                 // i64：具体字段类型的 canonical TypeId
    }
}
```
<!-- /xr-source -->

两种循环语法相似，但产出类型有意不同：

| 表达式 | 适用范围 | 循环变量类型 | 语义 |
|---|---|---|---|
| `E` | 仅 unit-only 具体 enum | `E` | 按声明顺序产出实际 enum 值 |
| `E.variants` | 任意具体 enum | `EnumVariant<E>` | 按声明顺序产出只读变体描述符 |
| `variant.payloads` | 一个 `EnumVariant<E>` | `EnumPayloadField<E>` | 按声明顺序产出只读 payload 字段描述符 |

若 `E` 含任一 payload 变体，`for (value in E)` 是编译错误，诊断会建议 `E.variants`；编译器不会虚构 payload 值。`for (variant in Color.variants)` 对 unit-only enum 也完全合法，但 `variant` 仍是描述符而不是 `Color` 值。循环本身不打印任何内容；只有循环体显式执行的副作用会产生输出。

descriptor API 是封闭白名单：

| 类型 | 属性 / 操作 |
|---|---|
| `EnumVariants<E>` | `length: i64`、检查边界的 `[index] -> EnumVariant<E>`、`for-in` |
| `EnumVariant<E>` | `ordinal: i64`、`name: string`、`payloadCount: i64`、`isUnit: bool`、`payloads: EnumPayloads<E>` |
| `EnumPayloads<E>` | `length: i64`、检查边界的 `[index] -> EnumPayloadField<E>`、`for-in` |
| `EnumPayloadField<E>` | `index: i64`、`name: string`、`type: i64`（canonical TypeId） |

payload 字段的 `name` 始终是源码声明名；空名称、同一变体内重复名称或名称/类型计数不一致的 metadata 必须拒绝。

这些类型不可由用户构造，描述符不可调用，也不提供从名字/ordinal 构造 enum 值的入口。越界索引按普通 checked index 失败。descriptor 不进入 C ABI，FFI 边界会编译拒绝。

该能力是编译器静态类型域，不是 `Iterable` 协议实现。直接循环和不逃逸 descriptor 可在 Lowered 中以 ordinal/index 标量表示，无需分配数组或 iterator。流入 union、泛型存储、容器、闭包或跨协程通道的描述值必须保留具体声明身份及有效的元数据生命周期；描述查询不得绕过泛型约束、可见性或构造权限。只有证明查询结果及生命周期不受影响时，才可消除描述符引用或裁剪未使用的元数据。

unit-only enum 的实际值与带载荷 enum 具有相同的名义身份规则。保存 ordinal 不能替代所属模块、声明及有序类型实参；值跨越调用、存储或挂起边界后，`.name`、`toString()`、相等性和字符串格式化仍须保持完整语义，且逃逸值不得延长执行权限。物理载体由统一 Lowered 管线决定；仅在证明身份可恢复且元数据生命周期安全时，才可将值缩减为 ordinal。规范不要求保留某个旧载体宽度，也不要求每个值独立分配。

泛型时必须知道具体 enum layout，例如 `Option<i64>.variants` 合法；未约束类型参数 `E.variants` 不合法。别名、导入和跨模块编译保留同一声明顺序与具体类型替换。

#### 5.6.6 反查（从值到成员）

默认不支持 `Enum(value)` 或从 backing value 反查 enum。协议解析应写成显式函数：

<!-- xr-source:example 006-5-declarations-example-039 -->
```xray @check
enum HttpStatus { OK, NotFound, InternalError }

fn statusFromCode(code: i64) -> HttpStatus? {
    if (code == 200) { return HttpStatus.OK }
    if (code == 404) { return HttpStatus.NotFound }
    if (code == 500) { return HttpStatus.InternalError }
    return null
}
```
<!-- /xr-source -->

#### 5.6.7 enum 方法

枚举的类型访问域与值访问域分别解析成员。值访问域的内建 `name`、`ordinal` 属性及 `toString` 方法不能被用户实例方法替换；类型访问域的内建 `variants` 成员不能被变体或用户 static 方法替换。这些标识符不作全局保留：在不违反其他唯一性规则时，允许名为 `name`、`ordinal`、`toString` 的变体或 static 方法，以及名为 `variants` 的实例方法。同一枚举内，所有用户方法名唯一，static 与实例方法不能以同名构成重载；任何用户方法也不能与变体同名。碰撞在声明处拒绝，不因使用方采用属性访问、调用或方法取值而选择不同含义。内建成员名本身不建立接口实现关系，也不自动提供见证。

`enum` 体内可定义实例方法和静态方法，语法与 `class` 内的方法一致（不引入 `impl` 关键字）。实例方法在所有变体上可调用；方法体内通过 `match (this)` 区分变体行为：

<!-- xr-source:example 006-5-declarations-example-040 -->
```xray @run
import math

enum Shape {
    Circle { radius: f64 },
    Rect { width: f64, height: f64 },
    Triangle { a: f64, b: f64, c: f64 }

    area() -> f64 {
        return match (this) {
            Shape.Circle { radius } => 3.14159 * radius * radius,
            Shape.Rect { width, height } => width * height,
            Shape.Triangle { a, b, c } => {
                var s = (a + b + c) / 2.0
                return math.sqrt(s * (s-a) * (s-b) * (s-c))
            },
        }
    }

    isRound() -> bool {
        return match (this) {
            Shape.Circle {} => true,
            _               => false,
        }
    }
}

var s = Shape.Circle { radius: 1.0 }
print(s.area())          // 3.14159
print(s.isRound())       // true
```
```output
3.14159
true
```
<!-- /xr-source -->

静态方法使用 `static name(...)`；实例方法默认 READ receiver，修改值语义部分使用 `ref` receiver；完整声明族的准入见 §17。enum 方法不写 `fn`：

<!-- xr-source:example 006-5-declarations-example-041 -->
```xray @run
enum Color {
    Red, Green, Blue

    static fromInt(v: i64) -> Color {
        if (v == 1) { return Color.Red }
        if (v == 2) { return Color.Green }
        return Color.Blue
    }

    label() -> string {
        return this.name
    }
}

print(Color.fromInt(2).label())     // Green
```
```output
Green
```
<!-- /xr-source -->

> 注意 `Triangle { ... }` 后没有逗号——最后一个变体与方法块之间用空白分隔（trailing comma 允许但不强制）。

**规则**：

- 方法语法与类型体内方法一致：`name(...)`、`ref name(...)` 或 `static name(...)`；不写 `fn`
- 方法体内 `this` 的静态类型是 enum 自身（如 `Option<T>`），需要 `match (this)` 才能取出变体 payload
- 静态方法没有 `this`；调用形式是 `EnumName.method(args...)`
- **不**支持 `init`（变体语法本身就是构造器）
- **不**支持继承（`enum E extends ...` 是非法）；如需共享行为，用接口实现（`enum E implements Iface`）或顶层函数
- 简单枚举（无 payload）也可定义方法，但方法体内 `this` 是该 enum 的值，可用 `==` 直接比较：

<!-- xr-source:example decl-enum-equality -->
```xray @run
enum Color {
    Red, Green, Blue

    isWarm() -> bool { return this == Color.Red }
}

print(Color.Red.isWarm(), Color.Blue.isWarm())
```
```output
true false
```
<!-- /xr-source -->

- 方法**不能**和变体名同名

> 此设计与 Java enum / Swift enum / Kotlin sealed class 一致。Rust 的 `impl` 块在 xray 中**不**引入——xray 的方法定义统一在类型体内。

### 5.7 `type` 别名

<!-- xr-source:grammar 006-5-declarations-grammar-07 -->
```ebnf
TypeAliasDecl ::= Visibility? 'type' Identifier AliasTypeParams? '=' Type
AliasTypeParams ::= '<' Identifier (',' Identifier)* ','? '>'
```
<!-- /xr-source -->

<!-- xr-source:example decl-nominal-type-aliases -->
```xray @check
type Outcome = i64 | string                          // union 别名
type Mapper = fn(i64) -> i64                              // 函数类型别名
struct Point { x: f64; y: f64 }
type Position = Point                              // 同一名义类型的别名
type Pair<T> = (T, T)                               // 无标签 tuple 的泛型别名
```
<!-- /xr-source -->

**语义**：
- 别名是**纯语法**替换，不产生新名义类型。
- 泛型别名在使用处做类型实参代入；代入发生在编译期，不引入运行时表示或 AOT 分支。
- 泛型别名形参只允许名字列表；不支持约束。约束应写在使用该别名的泛型声明上。
- 名义类型的别名保留原声明身份；字段集合相同不会使不同 struct 相等。匿名对象形状不是合法的别名 RHS。
- `type T = JSON.Value` 等于 `JSON.Value`；`type O = JSON.Object` 等于 `Map<string, JSON.Value>`。
- 别名可前向引用，但**禁止循环别名**。

详见 §2.4.7 与 [§2.8](#28-类型别名)。

### 5.8 `import` / `export`

详见 [§11](#11-模块系统-modules)。语法要点：

<!-- xr-source:example 006-5-declarations-example-043 -->
```xray @fragment
// stdlib / 第三方包：裸标识符，可自动生成别名
import time
import http
import "alice/utils" as utils

// 文件路径或目录路径：字符串，可显式 `as`，否则从路径尾段推导别名
import "./modules/mod_a" as a
import "../utils/string_utils" as strings
import "models/user" as user

// 命名 import：支持 quoted path 或裸模块名，成员可用 `as` 重命名
import { readFile, writeFile as write } from io
import { helper } from "./modules/mod_a"

// 导出
export fn publicFn() -> string { return "hi" }
export const VERSION = "1.0"
export { name1, name2 as alias } from "./other"
export * from "./other"
```
<!-- /xr-source -->

**xray 不支持** JavaScript 默认导入 `import name from "module"`。使用 `import "module" as name`、`import module` 或 `import { name } from module`。

完整规则、路径解析、可见性细则见 [§11 模块系统](#11-模块系统-modules)。

### 5.9 运算符声明

在 `struct`、`enum` 或 `class` 中可以声明比较运算符 `==`、`<` 和算术运算符 `+`、`-`、`*`、`/`、`%`、一元 `-`。接口不接受运算符声明。类型也可以用 `@derive` 生成比较。六种比较表达式的含义见 §3.3.3。

<!-- xr-source:grammar 006-5-declarations-grammar-08 -->
```ebnf
OperatorDecl ::= 'operator' ( ('==' | '<') '(' Identifier ':' NamedType ',' Identifier ':' NamedType ')' '->' 'bool'
                             | ('+' | '-' | '*' | '/' | '%') '(' Identifier ':' Type ',' Identifier ':' Type ')' '->' Type
                             | '-' '(' Identifier ':' NamedType ')' '->' Type )
                 WhereClause? Block
```
<!-- /xr-source -->

所有形参都是只读借用。不使用 `this`。不能给形参加 `ref`、`move`、默认值或可变参数标记。运算符与类型具有相同的可见性，不接受修饰符。函数体不能挂起或抛出错误，可以 panic。

算术运算符声明在左操作数的类型中。只有左操作数是内置数值类型时，才声明在右操作数的类型中。一元负号声明在唯一操作数的类型中。表示本类型的形参必须带对应的泛型实参。另一个形参可以是任意类型。运算符必须返回一个值，返回类型可以与操作数不同。相同符号可以有不同的形参类型组合。仅改变返回类型或约束不能构成新重载。选择规则和复合赋值见 §3.3.1。

<!-- xr-source:example decl-arithmetic -->
```xray @run
struct Distance {
    meters: i64

    operator +(a: Distance, b: Distance) -> Distance {
        return Distance{meters: a.meters + b.meters}
    }
    operator -(a: Distance) -> Distance { return Distance{meters: -a.meters} }
    operator *(n: i64, a: Distance) -> Distance { return Distance{meters: n * a.meters} }
}

const step = Distance{meters: 3}
var total = 4 * step
total += -step
print(total.meters)
```
```output
9
```
<!-- /xr-source -->

比较运算符的两个形参都是本类型，泛型实参也必须对应，返回值为 `bool`。每种比较运算符至多声明一次。`<` 要求同一类型具有 `==`，可以手写或派生。`!=`、`>`、`<=`、`>=` 由这两项决定，不能单独声明。手写的 `==` 必须自反、对称、传递。手写的 `<` 必须是严格次序，`a == b` 当且仅当两者都不小于对方。编译器只检查签名和效应，这些性质由作者保证。下面的票据只按编号比较。

<!-- xr-source:example decl-comparison -->
```xray @run
struct Ticket {
    id: i64
    label: string

    operator ==(a: Ticket, b: Ticket) -> bool { return a.id == b.id }
    operator <(a: Ticket, b: Ticket) -> bool { return a.id < b.id }
}

const a = Ticket{id: 1, label: "old"}
const b = Ticket{id: 1, label: "new"}
const c = Ticket{id: 2, label: "old"}
print(a == b, a < c, c >= b)
```
```output
true true true
```
<!-- /xr-source -->

声明运算符或派生比较的类不能写 `open`，也不能被继承，即使子类在同一文件中。继承冲突指向 `extends`。有父类的类可以手写运算符，不能派生比较。

`@derive(Eq)` 要求每个字段都支持 `==`。`@derive(Eq, Ord)` 同时生成相等和次序比较，按字段声明顺序比较。枚举先比较变体的声明顺序，同一变体再比较载荷。`Ord` 要求 `Eq` 也是派生的。直接字段为 `bool` 或 `rune` 时，派生次序使用 `sort()` 的次序。元组字段本身须满足 `Comparable`，它的每个成员都必须支持 `<`。不可比较的固定字段在声明处报错并显示字段名和类型。

`@derive(Eq, Hash)` 为结构体、类或枚举生成同步实例方法 `hash() -> i64`。它按声明顺序组合字段的散列值，枚举还计入变体序号。每个参与的字段都须满足 `Hashable`。固定字段不满足条件时，编译器指出字段名、类型和位置。泛型字段所需的条件在使用该方法或证明类型满足 `Hashable` 时检查。手写 `operator ==` 的类型须自行编写 `hash`，保证同值的两个实例有相同的散列值（§9.2）。

<!-- xr-source:example decl-derived-order -->
```xray @run
@derive(Eq, Ord, Hash)
struct Version {
    major: i64
    minor: i64
}

var all = [Version{major: 2, minor: 1}, Version{major: 1, minor: 9}]
all.sort()
const least = Version{major: 1, minor: 10}
print(all[0] < least, all[0] == least)
print(all.contains(least))
print(all[0].hash() == Version{major: 1, minor: 9}.hash())
```
```output
true false
false
true
```
<!-- /xr-source -->

泛型运算符可用 `where` 对类型形参加条件。派生比较逐字段传递实际用到的条件，保留嵌套类型中的实参顺序。只有需要相应比较时，调用者才须证明这些条件。使用 `<` 时，同时要求 `==` 的条件成立。排序专用的条件不限制单独使用 `==`。见 §9.2。

---

## 6. 模式 (Patterns)

> 实现参考：`src/frontend/parser/xparse_match.c`、`src/xir/xxir_source_pattern.inc.c`（类型检查）、`src/xir/xxir_source_pattern_coverage.inc.c`（穷尽性）。

模式出现在 `match` 表达式/语句、`var` / `const` 解构，以及括号内的 `catch` 头部（仅 enum variant pattern，见 §8.1.2）中。

### 6.1 字面量模式

<!-- xr-source:example 007-6-patterns-example-001 -->
```xray @fragment
match (x) {
    0 => "zero",
    3.14 => "pi",
    "hello" => "greeting",
    true => "yes",
    null => "nothing",
    _ => "other",
}
```
<!-- /xr-source -->

- 匹配使用与 `==` 相同的语义。
- `null` 模式只匹配 `null` 本身。

### 6.2 范围模式 `a..b` / `a..=b`

<!-- xr-source:example 007-6-patterns-example-002 -->
```xray @check
fn stage(age: i64) -> string {
    return match (age) {
        0..13 => "child",
        13..20 => "teen",
        20..=65 => "adult",
        _ => "senior",
    }
}
```
<!-- /xr-source -->

- `a..b` 为半开区间 `[a, b)`；`a..=b` 为闭区间 `[a, b]`。
- 仅整数。

### 6.3 枚举模式

#### 6.3.1 简单变体（无 payload）

<!-- xr-source:example 007-6-patterns-example-003 -->
```xray @check
enum Color { Red, Green, Blue }

fn label(color: Color) -> string {
    return match (color) {
        Color.Red   => "red",
        Color.Green => "green",
        Color.Blue  => "blue",
    }
}
```
<!-- /xr-source -->

- 需完整限定 `EnumName.Variant`。

#### 6.3.2 ADT 变体（带 payload）解构

被匹配值只求值一次。分支绑定为不可变值，作用域仅覆盖该分支的 guard 和分支体；同一模式不能重复绑定同名变量。绑定遵守普通值复制与所有权规则，不获得写回被匹配值的权限，跨挂起和闭包逃逸仍须保留有效载荷。泛型变体模式省略的类型实参来自被匹配值的具体静态类型，不补足声明处缺失的约束。

ADT 变体模式按名称选择需要观察的 payload 字段。未列字段自动忽略，`{}` 只检查 payload variant 的 tag：

<!-- xr-source:example 007-6-patterns-example-004 -->
```xray @check
enum Option<T> { Some { value: T }, None }
enum NetErr { ServerFault { code: i64 } }
enum NetEvent {
    Connected,
    Disconnected { reason: string },
    DataReceived { bytes: Array<u8> },
    Error { code: i64, message: string },
}

fn handle(event: NetEvent, opt: Option<i64>, msg: Option<NetEvent>) throws(NetErr) {
    // `{ reason }` 绑定同名变量，`message: msg` 换名
    match (event) {
        NetEvent.Connected                         => print("connected"),
        NetEvent.Disconnected { reason }           => print("by:", reason),
        NetEvent.DataReceived { bytes }            => print(len(bytes)),
        NetEvent.Error { code, message: msg }      => print(code, msg),
    }

    match (opt) {
        Option.Some { value: v } => print("got:", v),
        Option.None    => print("nothing"),
    }

    // 只列需要观察的字段
    match (event) {
        NetEvent.Error { code } if (code >= 500) => { throw NetErr.ServerFault { code: code } },
        _                                        => print("ignored"),
    }

    // 嵌套解构
    match (msg) {
        Option.Some { value: NetEvent.DataReceived { bytes } } => print(len(bytes)),
        Option.None                                           => print("skipped"),
        _                                                     => print("skipped"),
    }
}
```
<!-- /xr-source -->

#### 6.3.3 穷举性检查

`match` 一个 ADT enum 时，编译器执行**穷举性分析**：

- 若所有变体的全部载荷取值均被无 guard 的模式覆盖（含无 guard 的 `_` 兜底），通过；只列出变体名但对子字段施加可失败模式，不足以覆盖整个变体
- 若漏写某变体，编译报错 `E0371 XR_ERR_ANALYZE_MATCH_NOT_EXHAUSTIVE`，并列出缺失的值（写法见 §6.10）

<!-- xr-source:example 007-6-patterns-example-005 -->
```xray @error=E0371
enum NetEvent {
    Connected,
    Disconnected { reason: string },
    DataReceived { bytes: Array<u8> },
    Error { code: i64, message: string },
}

fn describe(event: NetEvent) -> string {
    return match (event) {      // error: 缺失变体 DataReceived 和 Error；可加 `_ => ...` 兜底
        NetEvent.Connected                     => "ok",
        NetEvent.Disconnected { reason: r }    => "down: ${r}",
    }
}
```
<!-- /xr-source -->

> 简单枚举（无 payload）与 ADT enum 均**强制**穷举；无 guard 的 `_` 兜底分支覆盖所有剩余值；带 guard 的分支不计作无条件覆盖。`bool`、union 和由这些类型组成的 tuple 也要穷举，`i64`、`string` 这样的开放类型不要求（见 §6.10）。

### 6.4 类型模式 `is T`

<!-- xr-source:example 007-6-patterns-example-006 -->
```xray @check
struct User { name: string }

fn describe(value: i64 | string | User | bool) -> string {
    return match (value) {
        is i64 n => "i64: ${n}",       // 绑定窄化值
        is string => "a string",
        is User u => "user: ${u.name}",
        _ => "unknown",
    }
}
```
<!-- /xr-source -->

- 检查动态类型；可选绑定窄化变量。

### 6.5 守卫条件 `if`

<!-- xr-source:example 007-6-patterns-example-007 -->
```xray @check
fn size(x: i64) -> string {
    return match (x) {
        n if (n > 0 && n < 10) => "small positive",
        n if (n < 0) => "negative",
        _ => "other",
    }
}
```
<!-- /xr-source -->

- 守卫表达式必须是 `bool`，nullable 值须显式比较（见 §2.3.3），与 `if` / `while` 条件规则一致。
- 失败时继续尝试下一分支。

### 6.6 多值模式

<!-- xr-source:example 007-6-patterns-example-008 -->
```xray @check
enum Color { Red, Yellow, Blue }

fn size(x: i64) -> string {
    return match (x) {
        1, 2, 3 => "small",
        _ => "other",
    }
}

fn tone(color: Color) -> string {
    return match (color) {
        Color.Red, Color.Yellow => "warm",
        _ => "other",
    }
}
```
<!-- /xr-source -->

- 按源码顺序尝试备选，首次成功后不再尝试该 arm 的其他备选。
- 所有备选必须绑定相同的名称集合，且每个同名绑定的确切静态类型相同；绑定不可变，属于该 arm 的共同作用域。
- 成功备选的绑定合并后，arm 的 guard 只求值一次；guard 失败进入下一 arm，不重试当前 arm 的剩余备选。
- 无 guard 的备选共同贡献穷举覆盖；有 guard 的整个 arm 不贡献无条件覆盖。

### 6.7 通配符 `_`

- 匹配任意值，不绑定变量。
- 通常作为最后的 default 分支。
- 解构中可用于跳过位置：`var [_, b, _] = arr`。

### 6.8 变量绑定模式

<!-- xr-source:example 007-6-patterns-example-009 -->
```xray @check
fn describe(http_status: i64) -> string {
    return match (http_status) {
        200 => "ok",
        code if (code >= 400) => "error: ${code}",
        code => "other: ${code}",
    }
}
```
<!-- /xr-source -->

- 裸 `Identifier` 总匹配并绑定为值。

### 6.9 解构模式

数组与 tuple 绑定沿 §5.1.3；匿名对象解构、对象模式和 struct 解构不属于语言语法。ADT 变体的具名 payload 字段模式仍按 §6.3，不受删除对象族的影响。

<!-- xr-source:example 007-6-patterns-example-010 -->
```xray @check
fn divmod(a: i64, b: i64) -> (i64, i64) { return (a / b, a % b) }

var some_array = [1, 2, 3]
var [a, b, c] = some_array
var (q, r) = divmod(17, 5)

fn show(p: Array<i64>) {
    match (p) {
        [_, mid, _] => print(mid),
        [a, b, ..rest,] => print(a, b, rest),
        _ => print("short"),
    }
}
```
<!-- /xr-source -->

数组模式按长度匹配：没有 `..rest` 时长度必须等于元素数，有 rest 时长度至少为元素数。非 rest 元素只能是绑定或通配；按值判断使用守卫。Map 不提供字段模式；静态字段数据使用名义 struct 并通过普通字段访问取得值。or-pattern `|` 不在本任务引入。

### 6.10 穷举性与匹配失败

**封闭类型**的取值可以全部列出，它们是：

- enum，包括带载荷的 ADT enum；
- `bool`；
- union，不论成员是什么类型，因为 `is T` 覆盖整个成员；
- 每个元素都是封闭类型的 tuple，可以嵌套，例如 `((Req, bool), Code)`。

整数、浮点、`rune`、`string`、数组、struct、class、可空类型和类型形参不是封闭类型，含有这类元素的 tuple 也不是。

被匹配值是封闭类型时，每个可能的值都要有一个无守卫的分支覆盖，否则报 `E0371`：

- 无守卫的 `_` 和绑定名覆盖该位置的全部取值，带守卫的分支不计入覆盖；
- 载荷中的字面量、范围等可失败模式只覆盖它匹配到的取值；
- union 的每个成员都要有 `is T` 分支，或者用 `_` 兜底，放在 tuple 里时也一样。

`E0371` 指向 `match` 关键字，按声明顺序（union 成员按规范顺序）列出至多三个缺失的值，还有更多时以 ` and more` 结尾。整个变体缺失写作 `Enum.Variant`，载荷只覆盖了一部分时写出仍未覆盖的字段，例如 `Ev.Fail { retry: false }`；`bool` 写作 `true` 或 `false`，tuple 写作 `(a, b)`，union 成员写作 `is T`，任意取值写作 `_`。

<!-- xr-source:example 007-6-patterns-example-011 -->
```xray @check
enum Req { A, B, C }
enum Code { BadRequest, Unauthorized, NotFound }

fn message(req: Req, code: Code) -> string {
    return match ((req, code)) {
        (Req.A, Code.BadRequest) => "A: bad request",
        (Req.A, Code.Unauthorized) => "A: unauthorized",
        (Req.A, Code.NotFound) => "A: not found",
        (Req.B, _) => "B: failed",
        (Req.C, Code.NotFound) => "C: not found",
        (Req.C, _) => "C: failed",
    }
}
```
<!-- /xr-source -->

删掉最后一个分支后，有两个组合没有分支：

<!-- xr-source:example 007-6-patterns-example-012 -->
```xray @error=E0371
enum Req { A, B, C }
enum Code { BadRequest, Unauthorized, NotFound }

fn message(req: Req, code: Code) -> string {
    return match ((req, code)) {      // error: missing '(Req.C, Code.BadRequest)', '(Req.C, Code.Unauthorized)'
        (Req.A, Code.BadRequest) => "A: bad request",
        (Req.A, Code.Unauthorized) => "A: unauthorized",
        (Req.A, Code.NotFound) => "A: not found",
        (Req.B, _) => "B: failed",
        (Req.C, Code.NotFound) => "C: not found",
    }
}
```
<!-- /xr-source -->

tuple 里的 union 也按成员检查：

<!-- xr-source:example 007-6-patterns-example-013 -->
```xray @check
type Value = i64 | string

fn show(value: Value, quoted: bool) -> string {
    return match ((value, quoted)) {
        (is i64 n, _) => "${n}",
        (is string text, true) => "'${text}'",
        (is string text, false) => text,
    }
}
```
<!-- /xr-source -->

其他类型不检查，运行时没有分支匹配触发致命 panic，错误码 `E0442`（见 §18.x）。对这些类型建议总是提供 `_` 兜底。

---

## 7. 作用域与名字解析 (Scoping)



### 7.1 词法作用域与提升

Xray 采用**词法作用域**：名字的可见性由源代码结构决定。

**作用域类型**：

| 作用域 | 触发 | 示例 |
|--|--|--|
| 模块 | 每个 `.xr` 文件 | 顶层 `var` `const` `fn` `class` |
| 函数 / 闭包 | `fn` / 箭头函数进入 | 参数 + 函数体 |
| 块 | `{...}` | `if` `while` `for` `match` 分支体 |
| `scope` 块 | `scope { ... }` 关键字 | 显式词法作用域 + 结构化并发（见 §10.7） |
| `for` 头 | `for (var i=0; ...)` | `i` 仅循环体可见 |
| `catch` 参数 | `catch (e)`、`catch (E.V { x })` | `e` 与 pattern 绑定 `x` 仅 catch 体可见 |
| 类体 | `class` 定义 | 字段、方法 |

**提升规则**：

- 顶层 `fn` `class` `struct` `interface` `enum` `type` **提升**至当前作用域顶部——可在定义前引用。
- `var` / `const` **不提升**——必须在定义后使用。
- 同名重复声明：同作用域内 2 个同名变量 → 编译错误（嵌套作用域可 shadow）。

<!-- xr-source:example 008-7-scoping-and-name-resolution-example-001 -->
```xray @error=E0372
main()                    // OK：使用提升后的 fn
fn main() { print("hi") }

var y = x                 // error: x 尚未声明
var x = 10
```
<!-- /xr-source -->

#### Shadow 规则

嵌套块可 shadow 外层同名变量：

<!-- xr-source:example 008-7-scoping-and-name-resolution-example-002 -->
```xray @run
var x = 1
{
    var x = "hello"           // shadow：OK
    print(x)                 // hello
}
print(x)                     // 1
```
```output
hello
1
```
<!-- /xr-source -->

### 7.2 闭包捕获语义

闭包捕获外层作用域的变量为 **upvalue**。

#### 普通同步闭包

可变 `var` 按 **共享 cell 引用捕获**，`const` 按值捕获：

<!-- xr-source:example 008-7-scoping-and-name-resolution-example-003 -->
```xray @run
fn make_counter() -> fn() -> i64 {
    var count = 0
    return fn() -> i64 {
        count += 1                  // 修改外层 count
        return count
    }
}

var c = make_counter()
print(c())      // 1
print(c())      // 2
```
```output
1
2
```
<!-- /xr-source -->

- 闭包与原变量**共享**。
- 外层作用域退出后，被捕获变量由闭包 cell / upvalue 与相应引用计数继续保活。
- 每个被读写捕获的变量只有一个共享 cell。外层赋值与所有闭包读写都访问同一 cell；
  cell 及其中的新值按普通强引用计数转移和释放，不存在额外的隐藏保活规则。
- C 风格 `for` 头里的 `var` 由各轮共用，可能留到本轮之后的闭包不能使用它（`E0341`，§4.4）。
- 用 `move` 交出 `x` 的值之后，使用 `x` 的闭包不能再运行，`var`、`const` 和 `move` 形参都一样：移出之后还会调用它的，在移出处报 `E0382`。所以函数里只要写了 `move x`，使用 `x` 的闭包就不能离开这个函数：返回、保存或交给 `escaping` 形参也报 `E0382`。让闭包使用一份 `copy`，或把 `copy` 交出去。用 `go` 启动的闭包在启动时就有自己的一份值，不受影响。

#### 闭包优化

编译器会分析 upvalue：
- 仅读 → 可能隐式复制（避免闭包转换）。
- 读写 → 提升为闭包 box。
- 详见 §17.5。

#### XIR 源码闭包准入

普通闭包按绑定类别捕获：局部 `const` 与可复制、非视图的普通 read 参数保存逻辑副本；局部 `var` 保持一个共享 cell。仅按实际词法使用收集自由变量，重复使用同一绑定只捕获一次；shadow、初始化前不可见以及for头作用域遵循普通名字解析。嵌套闭包需要的自由变量逐层传递。逃逸闭包不能使用借来的容器（`E0383`）和借来的大值（`E0330`），先用 `copy` 取得自己的一份再使用（§2.14.3）。模块名字仍经原有模块状态与权限规则访问，不作为局部环境快照。

XIR源码入口准入参数显式标注类型的 `fn(...) -> R { ... }` 与箭头闭包。没有返回标注时，在定义处从返回表达式推导唯一精确类型；所有返回必须一致，非unit结果必须覆盖所有路径。不从调用目标或一次实例化推断参数、约束或效应。闭包不能声明自己的一等泛型参数；外围T及其已冻结约束进入私有实现函数，在Checked上与捕获类型一起特化、复验并封存。

此族支持不可变按值捕获与普通var共享cell捕获；未使用的外层绑定不进入环境。共享cell只允许单实例内访问，不授予Sendable或跨worker能力；强环回收仍按§17.19保持OPEN。ref/move/视图捕获、noescape及Sendable/效应承诺仍按尚未准入的合同拒绝，不将它们降成普通复制或静默添加承诺。源码生成的函数和捕获仅进入§17.18的唯一XIR/环境路径。

### 7.3 所有权与 `move`

拥有的可复制值通过赋值、参数和返回保留逻辑副本，借来的容器和大值写 `copy` 才能保存（§2.14.3）。身份类型的副本指向同一身份。`move x` 保证转移时不复制，并使源绑定不可再用。允许的源位置与借用限制见 §2.14.5，参数模式见 §5.2.4。

编译器可在每条路径的最后一次拥有式使用处隐式移动。隐式移动与显式 `move` 的可观察结果相同，释放时机遵循 §16.8。相关优化及完整语法的实现资格见 §17。

实参是其绑定的最后一次使用时，调用把这份所有权交给被调函数，即使形参是默认的读取模式。被调函数对该形参的拥有式使用（初始化绑定、赋值、返回、作为实参再交出）取得这份引用，不产生副本。调用之后仍会读取的实参照常保留逻辑副本，被调函数修改的是它自己的副本。这一转移是保证而不是可选优化：判定只依据调用者的数据流与被调函数对形参的使用，同一数据流的不同写法结果相同。读取模式的约束不变，被调函数仍不能经形参修改调用者的值或重新绑定形参。实现资格见 §17。

### 7.4 跨任务数据传递

跨任务传递要求类型满足 `Sendable`。可复制的 Sendable 值保留独立的逻辑副本，Sendable class 和同步句柄保留同一身份。可复制值无需额外标记即可作为显式参数传入。`move` 可用于保证转移时不复制，不可复制的 Sendable 资源遵循消费参数规则。

`go` 闭包不得捕获外层 `var`，包括只读使用。需要该值时将它作为显式参数传入。共享可变身份经 `Channel`、`Atomic`、`sync.Mutex` 或 `sync.RwLock` 的同步操作访问。模块 `const` 的初始化、发布与可达身份分别遵循 §5.1.2、§16.9 和身份类型的同步规则。

修改值参数时，先建立可变局部绑定。该绑定持有逻辑副本，修改遵循值语义。跨任务入口和同步原语的当前实现资格见 §17。

### 7.5 内存管理与对象生命周期

绑定在离开作用域时按 §16.8 释放所拥有的值，已转移的绑定除外。对象的最后一份强引用释放后进入引用计数销毁路径。借用保持原 owner 的生命周期，不取得一份独立所有权。

对象可以互相引用成环。引用计数不释放环里的对象，任务结束时和程序运行中都没有收集它们的步骤。要让它们释放，须断开一条引用：改用 `Weak<T>`，把字段设为 `null`，从容器里取出，或提供一个关闭用的方法。规则见 §16.3。

READ结构体方法值 `receiver.method` 在绑定时对receiver求值一次，保存其逻辑值快照，不执行方法体。所得函数签名只包含显式参数与返回类型，结构体泛型实参先替换；原绑定后续写入不改变快照，身份句柄仍保持其身份语义。私有/protected访问在绑定处检查，声明内部可显式返回已授权的函数值，调用者不会因此取得直接成员访问权。函数值仍受所属Instance的撤销与清理约束，不隐含Sendable/no_suspend承诺。ref接收者不得退化为READ绑定。逃逸的方法值带走它的receiver，规则与闭包相同：receiver不能是借来的容器（`E0383`）、借来的大值（`E0330`）或不可复制的值（`E0383`）；只在本次调用内使用的方法值不受限制。

---

## 8. 错误处理 (Error Handling)

> 实现参考：`src/xir/xxir_local_errors.inc.c`（错误签名）、`src/xir/xxir_source_catch.inc.c`（`catch`）、`src/xir/xxir_source_cleanup.inc.c`（`defer`）、`src/xir/xxir_error_value.inc.c`（错误值）。

### 8.0 业务错误与致命故障

Xray 的错误处理分为两个严格分离的通道：

| 通道 | 语法 | 用途 |
|--|--|--|
| 值错误 | `throws(E)`、`throw`、`try`、`catch` | 业务错误与可恢复失败 |
| panic | 无捕获语法 | 越界、除零等运行时故障在故障点结束进程（§8.2.1） |

- 错误载荷是 enum 值，传播保留原有类型和负载。
- **签名决定错误类型**：省略 `throws` 表示 `Never`，即保证不抛业务错误；`throws(E)` 声明允许逃逸的错误类型，`throws(Error)` 允许任意错误。签名和函数类型规则见 §2.2、§5.2。
- **检查是局部的**：每个函数按自身正文和被调用签名检查错误子集，不分析被调函数体、不做全程序错误推导。没有错误子句的具名函数不会自动获得抛错签名；闭包规则见 §5.2。
- 调用、等待及 scope 退出点默认传播业务错误。剩余错误必须由函数签名覆盖。没有业务错误来源的 `try?`、`try!` 和 `try` 语句报 `E0336`。
- **panic 不进入签名**：不抛业务错误的函数仍可能 panic；`try?` 不会吞掉 panic。
- 可能 panic 的调用不为 panic 增加成功路径的状态检查。只有签名中声明的业务错误和挂起点送达的取消需要传播状态。
- **`defer` 替代 `finally`**：清理绑定最近的真实 `{}` 块，清理体必须静态证明没有逃逸的业务错误（`E0387`，§8.3.1）。

本章给出 Task329 的目标语言规则；示例的执行资格以冒烟门结果为准。规范生成通过不代表 `throws`、新 Task 形状或新诊断已经实现。

### 8.1 值返回错误通道

#### 8.1.1 `throw` 语句

`throw expr` 抛出一个枚举错误值。其实际值必须是枚举变体；静态类型可以是具体 enum、内置 `Error`，或定义处已证明 `Error` 约束的普通类型参数：

<!-- xr-source:example 009-8-error-handling-example-001 -->
```xray @check
enum AppErr { NotFound, InvalidInput { message: string } }

throw AppErr.NotFound                       // ✅ 简单枚举变体
throw AppErr.InvalidInput { message: "bad format" } // ✅ 带载荷的 ADT 枚举变体
```
<!-- /xr-source -->

抛出后行为：

```
抛出点 → 交付拥有独立所有权的错误值 → 沿调用栈返回 → 执行每条跨域边上的静态 cleanup 区域 → catch 处理 → 否则继续返回 → 顶层诊断
```

- 不展开栈帧（不同于传统异常的 unwind）
- 正常路径不分配对象、不展开栈；在需传播或捕获错误的调用边界只经过可预测的错误标志分支
- 未捕获的顶层错误打印 `[Uncaught Error] <enum value>`，退出码 = 1

调试器对值返回错误的 caught／uncaught 分类以当前逻辑执行流的同步调用链为边界：选中本流中的 catch 为 caught，错误逃出真实 Instance 根入口或当前 Task 根入口为 uncaught。Task 保存的错误随后经另一执行流 await 再抛出时，在该 await 所在流重新分类；这不把 Task 失败等同于整个程序失败。观察点位于实际 throw 交付、handler 和清理效果执行之前。分类要求完整的 Source 路由事实及经过认证的执行边界；缺失事实或未经认证的 native 边界保持未知，不能据此报告 uncaught。

同源混合调试 Program 必须接收生成器发布的现行观察协议描述符，核对所选 native 回调及帧偏移并拥有复制注册元数据；缺失或旧协议在执行前拒绝。协议同时提供 Source 原点的指令前观察及普通 CALL 准备后的已解析 callee、指令序号和 invoke 位。接收方拥有这些原始事实后，仍须以实际 child ENTER、完整 executor binding、frame、thread 和深度证明调用已获准；不得读取祖先执行状态或借出祖先 CallView。完整认证 Source 路由及原点覆盖下，all、caught 和 uncaught 可沿真实 VM/native 同步链分类；递归使用实际 frame 身份，Task 根边界不跨越到未来 await 的接收者。原点覆盖不完整时拒绝 all，handler 路由不完整时拒绝 caught／uncaught，配置失败均保留旧过滤值。已经准入的 all 遇到缺失 handler 路由时仍报告 UNKNOWN，不猜测未捕获。生成 native 的停点位于原始 Source throw 对应指令执行之前，包括降为局部跳转或词法错误退出的 throw；继续执行时该指令只运行一次，传播返回和内部 dispatcher 不被当作新的 Source throw。拥有型异常快照保留真实 native 帧身份、Source 指令和枚举值，不暴露 native locals 或执行状态，也不保证后续 cleanup 或 handler 一定完成。canonical Source launch 可由受信任 host provider 返回同证明的 native ProgramSpec、现行描述符、选择及 code lease；失败关闭且不回退 VM，接收成功后只有最后真实代码 owner 退休才释放 lease。允许全部选择 native，不要求空闲 VM 条目。restart 重新接收，失败保留旧停点；detach 后的目标由独立 owner 与原 code lease 驱动，adapter 销毁不卸载代码。JSON 栈只投影快照已有的认证 Source 位置，不添加 native locals 或机器地址。native 指令断点、具有 native 初始化器或入口的启动暂停和全 native 的手动暂停请求明确不支持；任意 native 源码单步、动态库 CLI 载入及其完整安全资格仍未授予。

#### 8.1.2 `try` / `catch`

<!-- xr-source:example 009-8-error-handling-example-002 -->
```xray @check
enum IOErr { Timeout, Refused { reason: string } }

fn connect(host: string) throws(IOErr) { throw IOErr.Refused { reason: host } }

try {
    connect("example.com")
} catch (e) {
    match (e) {
        IOErr.Timeout => print("timeout"),
        IOErr.Refused { reason } => print("refused: " + reason),
    }
}
```
<!-- /xr-source -->

**执行顺序**：

1. 执行 `try` 块
2. 若有 `throw` 逃出，按声明顺序逐一尝试匹配 `catch` 子句；首个匹配者执行其块体
3. 无 `catch` 匹配时，错误继续沿调用栈向上传播

**类型化 catch 与多 catch 子句**：

`catch` 变量可带类型注解 `catch (e: T)`，运行时用 `is T` 判断枚举类型是否匹配。支持多个 `catch` 子句，按声明顺序匹配：

<!-- xr-source:example 009-8-error-handling-example-003 -->
```xray @check
enum NetErr { Timeout, Refused }
enum DbErr { ConnLost, QueryFailed { query: string } }

fn riskyIO() throws(Error) { throw NetErr.Timeout }

try {
    riskyIO()
} catch (e: NetErr) {
    print("network:", e)
} catch (e: DbErr) {
    print("database")
} catch (e) {
    print("unexpected")
}
```
<!-- /xr-source -->

**规则**：
- 无类型注解的 `catch (e)` 是 catch-all，匹配所有剩余的业务错误。若按声明、类型实参及词法处理规则，扣除内层和本块前序子句完整处理的错误后，只有一种具体错误枚举能到达该子句，绑定的静态类型就是该枚举。部分模式不排除整个枚举，多种类型、未确定的类型参数、开放的 `Error` 或无可达错误时，绑定类型为 `Error`。
- 有类型注解的 `catch (e: SomeErr)` 仅当错误值 `is SomeErr` 为真时匹配，其中 `SomeErr` 是具体 enum 错误类型
- 多个 `catch` 子句按声明顺序匹配，首个匹配者执行
- 若所有类型化子句均不匹配且没有 catch-all，错误继续向上传播
- `try` 语句必须至少有一个 `catch` 子句。

内置 `Error` 是只容纳 enum 的持有值类型。enum 到 Error 的值转换保留实际名义身份、泛型实参、活动变体与载荷；复制、保存、返回和重新抛出均遵守相同值所有权规则。Error 不提供任意字段、构造或可见性权限，也不隐式证明 `Sendable`。读取具体变体载荷前必须完成有权限的类型窄化。普通泛型转换在定义处按约束检查，特化后复验，不能等调用处看到具体 enum 才补充证明。

catch 绑定仅在对应 handler 内可见，绑定及其值语义部分只读；需要重新赋值时先用 `var local = e` 创建局部逻辑副本。所有 handler 都接受完整静态检查，即使 try 块没有错误前驱，名称、类型、泛型约束、可见性、初始化和只读错误仍必须拒绝。不可执行的构造器 handler 从 try 入口的初始化状态开始检查，其内部写入不能成为正常后继已初始化的证据；handler 内部分支和循环遵循通常的必定/可能初始化规则。handler 的 return 仍参与所在函数的返回类型推断。

**enum variant pattern catch**：

普通 `catch` 的头部始终写在括号内。括号内是标识符且后跟 `:` 或 `)` 时为绑定（`catch (e)`、`catch (e: T)`），否则为 enum variant pattern：

<!-- xr-source:example 009-8-error-handling-example-004 -->
```xray @check
enum DbErr { ConnLost, Timeout, QueryFailed { query: string, code: i64 } }

fn runQuery() throws(DbErr) { throw DbErr.Timeout }
fn retry() { print("retry") }

try {
    runQuery()
} catch (DbErr.QueryFailed { query, code: 500..=599 }) {
    print("server rejected:", query)
} catch (DbErr.ConnLost, DbErr.Timeout) {
    retry()
}
```
<!-- /xr-source -->

- 每个备选都是 `Enum.Variant` 或 `Enum.Variant { 字段 }`，可带模块限定；字段子模式遵循 §6（字面量、范围、嵌套 enum、`_` 与绑定）。payload variant 必须写出花括号，`{}` 只测试 tag；unit variant 不能写 `{}`。
- 逗号分隔的备选必须属于同一个 enum 类型。首个备选确定该 handler 的 enum 类型：Error 不携带静态类型实参，所以泛型 enum 必须在首个备选写全类型实参（如 `Event<string>.Failed { message }`）；其余备选须命名同一声明，省略的类型实参取自该类型，显式写出的必须完全相同。
- 先判断错误值是否属于该 enum 类型，再按源码顺序测试备选。类型、变体、字面量或范围任何一项不匹配时，继续尝试下一个 `catch` 子句；全部不匹配时原错误值不变地继续传播。pattern handler 不要求穷举，也不会产生匹配失败（`E0442`）。
- 各备选必须绑定同名、同静态类型的变量。pattern 绑定只读，仅在该 handler 内可见，与 catch 绑定规则相同。
- 括号内单个标识符是 catch-all 绑定，但大写开头标识符与裸 `_` 除外。单个大写开头标识符如 `catch (NetErr)` 报 `E0334`，提示改成 `catch (e: NetErr)`；它既不是类型过滤，也不建立同名绑定。`_`、字面量、范围，以及元组、对象、数组和 `is` 类型模式都不能作为 catch 头部。
- `catch` 必须带有括号包围的头部。
- 泛型 enum 目标在定义处按约束检查。不可执行的 pattern handler 同样完整检查名称、类型、约束、可见性、字段与绑定。

<!-- xr-source:example 009-8-error-handling-example-005 -->
```xray @error=E0334
enum NetErr { Failed }
fn work() throws(NetErr) { throw NetErr.Failed }
fn main() {
    try { work() } catch (NetErr) { print("failed") } // error: use catch (e: NetErr)
}
main()
```
<!-- /xr-source -->

#### 8.1.3 重抛与错误转换

`catch` 块内可重抛原错误或抛出不同枚举的新错误：

<!-- xr-source:example 009-8-error-handling-example-006 -->
```xray @check
enum LowErr { Fail }
enum HighErr { Upstream }

fn lowLevelCall() throws(LowErr) { throw LowErr.Fail }

try {
    lowLevelCall()
} catch (e: LowErr) {
    print("low-level failed")
    throw HighErr.Upstream
}
```
<!-- /xr-source -->

#### 8.1.4 错误枚举设计推荐

定义业务错误推荐使用 ADT enum，载荷携带上下文信息：

<!-- xr-source:example 009-8-error-handling-example-007 -->
```xray @check
enum HttpErr {
    NotFound { message: string },
    ServerError { code: i64, message: string },
    Timeout,
}

enum ParseErr {
    Empty,
    InvalidChar { value: string, offset: i64 },
    Overflow,
}

struct User { id: i64 }

fn fetchUser(id: i64) throws(HttpErr) -> User {
    if (id <= 0) { throw HttpErr.NotFound { message: "user not found" } }
    return User{id: id}
}

try {
    var user = fetchUser(-1)
} catch (e: HttpErr) {
    match (e) {
        HttpErr.NotFound { message: msg } => print("404:", msg),
        HttpErr.ServerError { code, message: msg } => print(string(code) + ":", msg),
        HttpErr.Timeout => print("timeout"),
    }
}
```
<!-- /xr-source -->

ADT enum 可让 `match` 在编译期检查错因穷举性。

#### 8.1.5 错误的协程边界

`go f(...)` 把 `f` 的返回类型与声明错误类型保存在 `Task<T, E>` 中；省略错误参数时 `E = Never`。启动本身不向调用方传播子任务的业务错误，独立子任务失败也不自动取消父任务。

- `await t` 成功时返回 `T`，子任务的业务错误按 `E` 传播，子任务取消使等待方进入取消展开（§10.3）。任一任务 panic 都立即结束整个进程。
- `t.awaitResult()` 返回 `TaskResult<T, E>` 的 `Success`、`Error` 或 `Cancelled`，不重抛业务错误。等待者自身仍可被取消。
- 默认 scope 在子任务失败时取消兄弟。isolated 保留兄弟执行，仅把子任务业务错误汇总为 `TaskFailures<E>`。两者都等待全体结束。主体错误 B 与直接子任务错误 E 分别组成 `B | E` 和 `B | TaskFailures<E>`，由外围签名或 `catch` 覆盖。详见 §10.7。

<!-- xr-source:example 009-8-error-handling-example-008 -->
```xray @check
fn fetch(url: string) -> string { return url }

var task = go fetch("https://a")
var value = await task
var outcome = task.awaitResult()
```
<!-- /xr-source -->

等待一个以 `Cancelled` 结束的子任务时，等待方自身进入取消展开；当前任务自身被取消时同样如此。两种情况都执行 `defer` 后展开，不能被任何 catch 捕获，也不写入当前函数签名（§10.3、§10.4）。只有 `awaitResult()` / `poll()` 把取消作为 `TaskResult.Cancelled` 值返回。

#### 8.1.6 `try` 表达式与局部错误检查

普通调用默认传播业务错误。`try? expr` 将业务错误转成 `null`，`try! expr` 将业务错误升级为携带原值的 panic。两种表达式都只转换业务错误。

`try?` 和 `try!` 覆盖右侧整个表达式。括号、参数分隔符和语句结束限定范围。`try?` 与 `??` 连用须写 `(try? expr) ?? fallback`。

<!-- xr-source:example 009-8-error-handling-example-009 -->
```xray @run
enum ParseErr { Empty }
fn parse(s: string) throws(ParseErr) -> i64 {
    if (len(s) == 0) { throw ParseErr.Empty }
    return 42
}
fn forward(s: string) throws(ParseErr) -> i64 { return parse(s) }
fn main() throws(ParseErr) {
    print(forward("ok"))
    print((try? parse("")) ?? 8080)
    print(try! parse("ok"))
}
main()
```
```output
42
8080
42
```
<!-- /xr-source -->



`try { }` 的 catch 覆盖其主体内相应的业务错误。保护区域不延伸到闭包、嵌套函数或该 try 的 handler。嵌套 handler 可以处于外层 try 的保护区域内。扣除局部处理后仍可逃逸的错误须包含在函数签名中。入口顶层和模块状态初始化按其入口边界传播（§5.2.8）。入口文件可直接调用 `main()`，而 `main` 自身按普通函数检查。

当业务错误未被处理且超出函数签名时，报 `E0331`。

<!-- xr-source:example 009-8-error-handling-example-011 -->
```xray @error=E0331
enum Failure { Bad }
fn fail() throws(Failure) { throw Failure.Bad }
fn caller() { fail() } // error: undeclared escaping error
fn main() { caller() }
main()
```
<!-- /xr-source -->

`try?`、`try!` 和 `try` 语句没有业务错误来源时，报 `E0336`。

业务来源包括直接 `throw`、声明可抛的调用，以及暴露业务错误的 `await` 或 `scope`。判断依据是定义处的声明签名：错误类型为 `Never` 的调用不算；错误类型含未替换类型参数的调用算可能抛错，因此泛型体不会因为某次实例化把错误类型变成 `Never` 而报错。调用方看到完整实例化后的 `Never` 时，其多余标记仍报错。实际求值的实参、默认值和生成初始化器按其真实错误合同贡献来源；嵌套函数或闭包的定义体、本语句自己的 handler 不属于主体来源。内层 `try?`、`try!` 或普通 catch 消费了业务错误，也不抹去外层主体中已存在的来源事实；E0336 不兼作死 handler 分析。等待 `Task<T, Never>` 直接写 `await t`，向 channel 发送也不写 `try`，关闭由返回值报告（§10.5）。

<!-- xr-source:example 009-8-error-handling-example-014 -->
```xray @error=E0336
fn add(a: i64, b: i64) -> i64 { return a + b }
fn main() {
    print(try? add(1, 2))   // error: redundant try
}
main()
```
<!-- /xr-source -->

<!-- xr-source:example 009-8-error-handling-example-014-await -->
```xray @error=E0336
fn worker() -> i64 { return 1 }
fn main() {
    var t = go worker()
    print(try! await t)     // error: redundant try, the task cannot fail
}
main()
```
<!-- /xr-source -->

### 8.2 Panic 通道

#### 8.2.1 什么是 panic

panic 表示**程序 bug 或运行时不变量违背**，不应用于业务逻辑：

- 数组越界访问
- 整数除以零
- 不完整的 match（non-exhaustive）
- 空引用解引用
- 运行时类型断言失败
- 读取本模块尚未初始化的值（`E0505`，§11.6）
- 持有 OS 锁时等待别的线程（`E0445`，§10.9）

panic 在故障点结束整个进程。所有任务、测试代码和嵌入宿主都遵守这一规则。程序不展开栈，不执行尚未运行的 `defer`，不清理活着的所有者。需要隔离时，宿主在子进程中执行程序。`catch panic` 在静态检查时被拒绝（`E0337`）。

分配失败、引用计数溢出等物理故障使用同一致命出口。编译期求值器将求值中的故障报告为 `comptime` 表达式处的编译诊断，释放编译器自己的资源，编译器继续运行。

下标越界会终止进程，调用方无法获得结果。

<!-- xr-source:example fatal-index -->
```xray @check
fn item(a: Array<i64>, i: i64) -> i64 {
    return a[i]
}
print(item([1, 2, 3], 9))
```
<!-- /xr-source -->

任务中的故障终止整个进程，等待方不会拿到一个表示 panic 的结果。

<!-- xr-source:example fatal-task -->
```xray @check
fn worker(n: i64) -> i64 {
    return 42 / n
}
const task = go worker(0)
print(await task)
```
<!-- /xr-source -->

标准输出会保留 `before`，不会打印 `cleanup`。

<!-- xr-source:example fatal-defer -->
```xray @check
fn readAt(i: i64) {
    const values = [1, 2, 3]
    defer { print("cleanup") }
    print("before")
    print(values[i])
}
readAt(9)
```
<!-- /xr-source -->

#### 8.2.4 panic 的诊断

运行时先刷新已写出的标准输出，再向 stderr 打印主诊断，以退出码 1 结束进程。取消展开期间的双重故障见 §8.2.5。

```
[Uncaught Panic] E<code>: <message>
```

panic 发生在业务错误传播途中执行的 `defer` 里时（§8.2.5），紧接主诊断的下一行打印被取代的错误；`<原错误值>` 使用 §8.1.1 的业务错误值格式，没有被取代错误时不打印该行：

```
[Replaced Error] <原错误值>
```

例如除零打印 `[Uncaught Panic] E0420: division by zero`，越界打印
`[Uncaught Panic] E0430: array index out of range: 9 (length 3)`。

**后端契约**：VM（`xray run`）与 AOT（`xray build`）对同一故障产生**逐字节相同**的可观测结果——退出码、stdout（包括哪些 `defer` 执行过）、stderr 主诊断和可选的 `[Replaced Error]` 行（错误码、消息和错误值取自同一套共享格式化器）。契约内容仅限于此。

**不属于契约的呈现细节**：

- **调用栈**是 opt-in 诊断，默认不打印。设 `XRAY_BACKTRACE=1` 时，VM 在报告行后追加 `Stack trace:` 帧列表；AOT 原生路径不携带 unwind 状态，故不追加。让栈保持默认关闭，正是两个后端默认输出得以一致的原因。
- **颜色**按 stderr 是否为 TTY 决定：交互终端下 `[Uncaught Panic]` 标签为粗红色，管道/重定向时为纯文本。

> 对照值返回通道（§8.1.1）：未捕获的顶层 error 打印 `[Uncaught Error] <enum value>`，退出码同为 1。两个通道的前缀风格一致（`[Uncaught Error]` / `[Uncaught Panic]`）。

#### 8.2.5 清理期间的 panic

`defer` 执行中发生 panic 时，立即终止，不继续运行其余清理。正常离开作用域时使用 §8.2.4 的主诊断。另有两种在途背景。

- 业务错误正在传播时，诊断附 `[Replaced Error]` 和原错误值，退出码为 1。
- 取消正在展开时，按双重故障退出，退出码为 70。诊断保留新 panic 的编号、消息、清理上下文及取消背景。

### 8.3 `defer` — 资源清理

`defer` 在所属块正常结束、`break`、`continue`、`return`、业务错误传播或取消展开时执行。panic 不触发清理。语法见 §4.9。

cleanup 块在退出时读取外部绑定。被读取的变量在每条运行该块的退出路径上都必须有值：`move` 之后未重新赋值就离开，报 `E0396`（§4.9）。需要注册时值时必须先创建显式副本。这条规则与下述错误通道规则相互独立。

<!-- xr-source:example 009-8-error-handling-example-019 -->
```xray @check
enum FetchErr { Empty }

class Conn {
    read() -> string { return "" }
    close() { print("closed") }
}

fn fetch() throws(FetchErr) -> string {
    var conn = Conn()
    defer { conn.close() }                   // 无论后续如何，conn 一定关闭

    var data = conn.read()
    if (len(data) == 0) {
        throw FetchErr.Empty                 // defer 仍执行
    }
    return data
}
```
<!-- /xr-source -->

**规则**：
- `defer` 绑定最近的真实 `{}` 块；函数体顶层 `defer` 仍在函数退出时执行
- 同一块可有多个 `defer`，按 **LIFO** 顺序执行
- `defer` 覆盖正常结束、`break`、`continue`、`return`、业务错误传播和取消展开。
- 循环体中的 `defer` 每轮迭代退出时执行
- `defer` 体不得让业务错误逃逸（见 §8.3.1）
- `defer` 体可以挂起，取消展开时也是如此；它执行期间屏蔽新的取消。生成器函数的 `defer` 体例外：不得直接或传递地挂起或创建任务（`E0392`）
- `return` 及跳出 cleanup 边界的 `break` / `continue` 非法（`E0395`）；cleanup 内部循环的本地跳转合法
- 编译器在每个离开所在块的出口就地展开 `defer` 体；不生成闭包、回调对象或动态 defer 栈

#### 8.3.1 `defer` 与错误

`defer` 是资源清理边。业务错误不能逃出清理体，也不能由清理体的新业务错误替换在途错误；panic 遵循规则 D3。

**规则 D1（静态）**：清理体的逃逸错误类型必须是 `Never`，否则报 `E0387`。检查依据清理体和调用签名；间接函数值的 `throws(E)` 同样参与检查，不以运行时兜底接受未知错误。省略 `throws` 的清理 API 本身保证不抛业务错误。

**规则 D2（满足方式）**：调用不抛错的清理 API，或在清理体内完整处理错误。下面的正例与负例分开给出：

<!-- xr-source:example defer-must-not-throw -->
```xray @run
enum CloseErr { Failed }
fn close() throws(CloseErr) { throw CloseErr.Failed }
fn main() {
    defer {
        try { close() } catch (e: CloseErr) { print("close failed") }
    }
    print("body")
}
main()
```
```output
body
close failed
```
<!-- /xr-source -->



<!-- xr-source:example 009-8-error-handling-example-021 -->
```xray @error=E0387
enum CloseErr { Failed }
fn close() throws(CloseErr) { throw CloseErr.Failed }
fn main() {
    defer { close() } // error: error escapes cleanup
}
main()
```
<!-- /xr-source -->

**规则 D3（panic）** 清理体仍可能 panic，此时按 §8.2.5 处理。

### 8.4 Optional 与错误处理

`T?` 表示语言项 `Optional<T>`，每层有独立的存在标签，不拆成含 null 成员的 union。`T | null` 只在语法边界改写成 `T?`；一般的 `Optional<Optional<T>>` 不自动展平（§2.5）。Optional 表达无错因的有值/无值；需要错因时用 `throws(E)` 与 `throw`。

`try?` 有专门的结果类型规则：操作数类型不是 Optional 时得到 `T?`；已经是 `Optional<U>` 时保持原类型，不增加外层，也不递归展平现有层次。业务错误映射为该结果的 `null`，成功值原样返回。它不捕获 panic，也不捕获取消展开。

<!-- xr-source:example 009-8-error-handling-example-022 -->
```xray @run
enum LookupErr { Failed }
fn lookup(ok: bool) throws(LookupErr) -> i64? {
    if (!ok) { throw LookupErr.Failed }
    return 7
}
fn main() {
    var found: i64? = try? lookup(true)
    print(found ?? 0)
    print((try? lookup(false)) ?? 0)
}
main()
```
```output
7
0
```
<!-- /xr-source -->



负数是可恢复的业务错误。传入零会在除法处终止进程。

<!-- xr-source:example fatal-business -->
```xray @check
enum InputError { Negative }
fn checked(n: i64) throws(InputError) -> i64 {
    if (n < 0) { throw InputError.Negative }
    return 12 / n
}
try { print(checked(-1)) } catch (e) { print("negative") }
```
<!-- /xr-source -->

若允许用户输入零，在执行除法前检查输入并返回声明的错误。

<!-- xr-source:example checked-divisor -->
```xray @check
enum ArithmeticError { Zero }
fn divide(a: i64, b: i64) throws(ArithmeticError) -> i64 {
    if (b == 0) { throw ArithmeticError.Zero }
    return a / b
}
print(try? divide(10, 0))
```
<!-- /xr-source -->

若下标超出范围是预期情况，可以返回可空值。

<!-- xr-source:example checked-index -->
```xray @check
fn at(a: Array<i64>, i: i64) -> i64? {
    if (i < 0 || i >= len(a)) { return null }
    return a[i]
}
print(at([1, 2, 3], 10) ?? -1)
```
<!-- /xr-source -->

### 8.5 决策树：选择哪种机制

按"**调用方对失败的处理需求**"选择：

```
失败需要被调用方处理吗？
│
├─ 不需要（致命、不可恢复、运行时 bug）
│   ↓
│   panic（在故障点结束进程）
│
├─ 需要，且失败有结构化错因
│   ↓
│   throw <enum>，catch 处理（低开销值返回通道）
│
├─ 需要，但失败只表示"没值"，无错因意义
│   ↓
│   T? + ?? / ?.
│
├─ 需要，且函数有 ≥3 种正常状态
│   ↓
│   用户 ADT enum 直接作为返回类型
│
└─ 需要返回多个对等值（不是"成功/失败"二元）
    ↓
    tuple (a, b, ...)
```

完整对照：

| 场景 | 推荐 | 例 |
|--|--|--|
| 业务错误、可恢复失败 | `throw <enum>` + `catch` | `throw ParseErr.Empty` |
| 字典查找、可选字段 | `T?` | `map.get(k) -> Value?` |
| 运行时故障 | panic，结束进程 | 数组越界、除零 |
| 多分支结果 | enum | `nextEvent() -> NetEvent` |
| 主结果 + 元数据 | tuple | `parse(s) -> (Ast, i64)` |

### 8.6 常用模式

#### 模式 1：enum 错误 + defer 资源清理

<!-- xr-source:example 009-8-error-handling-example-023 -->
```xray @run
enum ConnErr { Refused, Timeout }

// 用一个极简的 "连接" 替身让示例自成一体。
class Conn {
    alive: bool
    init(alive: bool) { this.alive = alive }
    isAlive() -> bool { return this.alive }
    close() { print("closed") }
}

fn fetchData(alive: bool) throws(ConnErr) -> string {
    var conn = Conn(alive)
    defer { conn.close() }             // 无论成功或抛错都会执行
    if (!conn.isAlive()) { throw ConnErr.Timeout }
    return "payload"
}

fn main() {
    try {
        print(fetchData(true))         // 输出：closed 然后 payload
    } catch (e: ConnErr) {
        print("connection error")
    }
}

main()
```
```output
closed
payload
```
<!-- /xr-source -->



#### 模式 2：throw + catch 用于库 API

完整类型及操作族的当前实现资格见 §17。

#### 模式 3：`??` 提供默认值

<!-- xr-source:example 009-8-error-handling-example-024 -->
```xray @check
struct Config { port: i64 }
struct User { name: string }

fn findUser(id: i64) -> User? { return null }

fn start(config: Config?, guestUser: User) {
    var port = config?.port ?? 8080
    var user = findUser(7) ?? guestUser
}
```
<!-- /xr-source -->

### 8.7 完整可运行示例

以下为自包含的目标语言示例，`output` 给出期望标准输出；是否已支持须由 VM/AOT 冒烟门验证。

#### 示例 1：`throw` / `catch` / `match`

<!-- xr-source:example 009-8-error-handling-example-026 -->
```xray @run
enum ParseErr { Empty, BadChar { value: string } }

fn parseDigit(s: string) throws(ParseErr) -> i64 {
    if (len(s) == 0) { throw ParseErr.Empty }
    if (s == "x") { throw ParseErr.BadChar { value: s } }
    return 42
}

fn main() {
    try {
        print(parseDigit(""))
    } catch (e: ParseErr) {
        match (e) {
            ParseErr.Empty => print("empty input"),        // 输出：empty input
            ParseErr.BadChar { value: c } => print("bad char:", c),
        }
    }
}

main()
```
```output
empty input
```
<!-- /xr-source -->



#### 示例 2：`defer` 的 LIFO 顺序与异常路径

<!-- xr-source:example 009-8-error-handling-example-027 -->
```xray @run
enum E { Boom }

fn work() throws(E) {
    defer { print("defer 1") }
    defer { print("defer 2") }
    print("body")
    throw E.Boom                             // 抛错时 defer 仍会执行
}

fn main() {
    try { work() } catch (e) { print("caught") }
}

main()
```
```output
body
defer 2
defer 1
caught
```
<!-- /xr-source -->

---

## 9. 泛型 (Generics)

> 实现参考：`src/hir/xhir_tree_infer_solve.inc.c`（推断类型实参）、`src/xir/xxir_generic.c` 与 `src/xir/xxir_specialize.c`（特化，见 §17.11）。

### 9.1 类型参数语法 `<T>`

<!-- xr-source:grammar 010-9-generics-grammar-01 -->
```ebnf
TypeParams ::= '<' TypeParam (',' TypeParam)* ','? '>'
TypeParam  ::= Identifier (':' Type ('&' Type)*)?         // constraints use ':', multiple use '&'
ConstraintList ::= Type ('&' Type)*               // intersection constraints joined by '&'
TypeArgs    ::= '<' Type (',' Type)* '>'
AliasTypeParams ::= '<' Identifier (',' Identifier)* ','? '>'
```
<!-- /xr-source -->

<!-- xr-source:example generics-basic -->
```xray @check
// 泛型函数
fn identity<T>(x: move T) -> T {
    return x
}

var a = identity<i64>(42)
var b = identity("hello")               // 推断 T=string

// 泛型类
class Box<T> {
    value: T
    init(v: move T) { this.value = move v }
    get() -> T where T: Copyable { return copy this.value }
}

var b1 = Box<i64>(42)
var b2 = Box<string>("hi")

// 多参数泛型
class Pair<K, V> {
    key: K
    value: V
    init(k: move K, v: move V) {
        this.key = move k; this.value = move v
    }
}

// 泛型接口
interface Ranked<T> {
    rank(item: T) -> i64
}

// 泛型 type alias：透明语法替换，不产生新类型
type PairAlias<T> = (T, T)
```
<!-- /xr-source -->

`type` 别名的泛型形参使用 `AliasTypeParams`：只允许名字列表，不支持约束。别名使用处会把类型实参直接代入别名 RHS，例如 `PairAlias<i64>` 等价于 `(i64, i64)`。这一步发生在编译期，不产生运行时元数据、单态化实例或 AOT 分支；循环别名会被拒绝。

### 9.2 类型约束：`<T: Constraint>` 与交叉约束 `&`

方法可声明自己的类型参数，例如 `struct Box<T>` 中的 `map<U>(value: U)`。外层类型参数与方法参数按声明身份区分；方法参数不得重复或遮蔽外层类型参数。`Box<i64>.make<string>(value)` 的前一组实参属于类型，后一组属于静态方法；实例方法 `box.map<string>(value)` 从接收者类型取得外层实参。显式方法函数值使用同样的分组，例如 `Box<i64>.make<string>` 和 `box.map<string>`。显式列表必须完整，部分显式实参不自动补齐，也不允许把一组用于另一组。整体省略调用列表时按 §9.3 从原签名和类型证据推断；方法函数值的上下文推断属于同一完整目标的后续阶段。

普通泛型方法的签名、体、默认参数和嵌套闭包在定义处按两层已声明约束检查，即使方法未使用；不从未来实参增加能力。默认参数与捕获继承原声明的类型参数身份和权限。特化仅替换已Checked的参数，复验后进入Lowered，普通实例在Program封存前形成。实例方法函数值只求值并保存接收者一次；静态函数值没有接收者。两者沿用完整间接调用签名、值所有权、效应、挂起和失败清理规则。

匿名对象形状不再是泛型约束；需要成员能力时声明具名 interface，并由实参类型显式 implements。既有内置类型谓词及其余约束规则保持不变。

xray 的约束语法统一用冒号 `:`，多个约束用 `&` 连接（读作“同时满足”）。**不使用** Java/TS 的 `extends` / `implements` 作为约束关键字。

<!-- xr-source:example generics-constraints -->
```xray @check
// 单一约束
fn first<T: Comparable>(a: move T, b: T) -> T {
    return a
}

// 多个约束（交叉）——T 必须同时满足 Comparable、Hashable、Stringable
fn passThrough<T: Comparable & Hashable & Stringable>(x: move T) -> T {
    return x
}

// 多个类型参数，每个独立约束
fn pickValue<K: Hashable, V>(k: K, v: move V) -> V {
    return v
}
```
<!-- /xr-source -->

**比较约束**。`Equal`、`Comparable` 是内置谓词，不能通过 `implements` 声明。`<T: Equal>` 和 `where T: Equal` 约束相同，与其他条件取交集。编译器在定义处检查泛型函数体，未调用的函数也必须能证明每次比较需要的条件。

- `T: Equal` 允许对两个 `T` 使用 `==`、`!=` 和 `expectEqual`。数值、`string`、`bool`、`rune`、无载荷枚举以及提供 `==` 的类型满足它。`Array<T>` 和 `T?` 在 `T` 满足 `Equal` 时满足。`x == null` 只检查外层是否缺值，另见 §2。`Equal` 本身不承诺次序或哈希。
- `T: Comparable` 要求有 `<`，并包含 `Equal`。数值、字符串和提供 `<` 的用户类型满足它。`bool` 与 `rune` 只在排序和派生字段次序中有规定的顺序。数组和可空值不支持 `<`。
- 元组的每个成员都满足 `Equal` 时，元组满足 `Equal`。`Comparable` 同理。`Map`、`Set` 和联合类型不因此获得值相等操作。用户类型的条件取决于实际选择的运算符和类型实参（§5.9）。

**Atomic 闭合类型谓词（2026-10-05 冻结，实施待完成）**：prelude 的 canonical `AtomicValue` 恰为 `{i64, f64, bool}`，`AtomicNumber` 恰为 `{i64, f64}`，`AtomicBoolean` 恰为 `{bool}`。Number/Boolean 蕴含 Value，Value 蕴含 Sendable；不额外授予接口、成员、反射、构造权限或隐含 Equal 证明。用户不能 implements 这些 canonical 谓词；用户也不能声明同名的类型。

`Atomic<T: AtomicValue>` 的类型使用、构造及共有方法在定义处要求 Value 证明；add/sub/fetchAdd/fetchSub 的方法 `where T: AtomicNumber`、toggle 的 `where T: AtomicBoolean` 只约束该方法。复用 `<T: C>`、`&` 与方法 where 现有语法，无新增 union 约束语法。未调用的无约束 `T` 定义同样拒绝，不等实例化、不从描述查询补证明；Checked 上特化后复验，普通实例在 Program 封存前完成。

**可复制：`Copyable`**：`Copyable` 是内置谓词，不是用户可 implements 的接口。`T` 本身不承诺它的值可以有第二份：函数体可以移动、交出或丢弃一个 `T`；要留下第二份，须有 `T: Copyable`，并写 `copy`。是否需要只看声明，不看程序用什么类型实例化，所以只用 `i64` 调用时也一样报 `E0358`。具体类型都满足 `Copyable`，只有声明为 `move struct`、`move enum` 的类型和含有它们的类型除外（§5.4.3）；复制 class 值得到同一个对象的引用（§2.14.1）。

<!-- xr-source:example generics-copyable -->
```xray @run
struct Slot<T> {
    value: T
    // 只移动，不需要约束
    ref replace(next: move T) -> T { return exchange(ref this.value, move next) }
    // 这个方法要第二份，约束写在方法上
    peek() -> T where T: Copyable { return copy this.value }
}

// 签名里的 Array<T> 已经承诺 T 可复制
fn doubled<T>(xs: Array<T>) -> Array<T> {
    var all: Array<T> = []
    for (x in xs) {
        all.push(copy x)
        all.push(copy x)
    }
    return all
}

fn twice<T: Copyable>(x: T) -> (T, T) { return (copy x, copy x) }

var slot = Slot<string>{value: "a"}
print(slot.replace("b"))
print(slot.peek())
print(doubled([1, 2]), twice(3))
```
```output
a
b
[1, 1, 2, 2] (3, 3)
```
<!-- /xr-source -->

- **签名里写出的类型已经是承诺。** 函数、方法或接口方法的参数、返回类型里出现 `Array<T>`、`Set<T>`、`Map<K, V>`、通道端点、`Task<T, E>`，或错误类型带有 `T` 时，它的 `T` 就是 `Copyable`，不必再写。类型的参数声明为 `Copyable` 时，`Queue<T>` 这样的写法同样如此。
- **函数体里写出的类型不是承诺。** 签名没有提到时，函数体里的 `Array<T>` 报 `E0358`。
- **类型的参数写在类型声明上。** class、struct、enum 和接口的类型参数不从字段或方法推出。只有某个方法需要时，用 `where T: Copyable` 写在那个方法上。
- `Class`、`Error`、`Integer` 与三个 Atomic 谓词都蕴含 `Copyable`。

名字、字段或元素里已有的 `T` 放进另一处时，原处仍持有它，所以要写明怎么处理：`move x` 交出整个变量，`copy x` 留两份，`exchange(ref place, next)` 换进另一个值。都不写报 `E0397`；值只是借来的（§2.14.3）时报 `E0383`。函数返回自己的局部，或这个局部的一部分时，原处随函数结束，不用写。

<!-- xr-source:example generics-copyable-missing -->
```xray @error=E0358
fn twice<T>(x: T) -> (T, T) {
    return (copy x, copy x)     // error: T 没有声明 Copyable
}

print(twice(1))
```
<!-- /xr-source -->

**整数：`Integer`**：`Integer` 是内置谓词，恰为八种定宽整数 `i8`、`i16`、`i32`、`i64`、`u8`、`u16`、`u32`、`u64`，用户不能 implements 它。`T: Integer` 的值彼此可以用 `+` `-` `*` `/` `%`、`&` `|` `^` `<<` `>>` 和比较运算符，可以取负，可以用 `as` 与任何数值类型互相换算，可以写进字符串插值。它蕴含 `Equal`、`Hashable`、`Sendable` 与 `Copyable`，而且和其他整数一样，放到别处不用写 `copy`。

- 运算只在同一个 `T` 之间成立。`T` 与 `i64`，或者两个不同的类型参数，报 `E0324`；要混用就写 `as`。
- 字面量必须对 `T` 可能是的每个类型都放得下，所以只能是 `0` 到 `127`，超出时报 `E0352`；其他数写 `200 as T`。
- `~` 与 `T` 自己的方法不可用；`T` 的宽度在定义处并不知道。

<!-- xr-source:example generics-integer -->
```xray @run
fn sum<T: Integer>(values: Array<T>) -> T {
    var total: T = 0
    for (value in values) { total += value }
    return total
}

fn below<T: Integer>(end: T) -> Range<T> { return 0..end }

const small: Array<u8> = [1, 2, 3]
print(sum(small), sum([-5, 9]), below(4 as u16).toArray())
```
```output
6 4 [0, 1, 2, 3]
```
<!-- /xr-source -->

**类：`Class`**：`Class` 是内置谓词，恰为 class 类型，用户不能 implements 它；接口、struct、enum、可空类型和其他类型都不满足。它蕴含 `Copyable`，因为复制的是引用；它不蕴含 `Sendable`。`T: Class` 的值和其他对象一样，放到别处不用写 `copy`。`Weak<T>`（§16.3.2）要求它。

<!-- xr-source:example generics-class -->
```xray @run
class Observers<T: Class> {
    items: Array<Weak<T>> = []
    add(item: T) { this.items.push(Weak(item)) }
    each(run: fn(T)) {
        for (weak in this.items) {
            const item = weak.upgrade()
            if (item != null) { run(item!) }
        }
    }
}
class Button {
    label: string
    init(label: string) { this.label = label }
}

const all = Observers<Button>()
const save = Button("save")
all.add(save)
all.add(Button("gone"))
all.each((button) => print(button.label))
```
```output
save
```
<!-- /xr-source -->

**内置约束接口**：

| 接口 | 含义 |
|---|---|
| `Hashable` | 包含 `Equal`，要求可调用 `hash() -> i64`。用作 `Map` 键和 `Set` 元素的要求见下文。 |
| `Stringable` | 可调 `.toString()`；几乎所有内置类型默认实现 |
| `Iterable<T>` | 通过 iterator 协议被 `for-in` 遍历；Array、Slice、Map（含 `JSON.Object`）、Set、string、Range、生成器返回的 `Iterator<T>` 与自定义 `iterator()` 满足此约束。`JSON.Value` 不可直接迭代。`Receiver<T>` 虽可用 `for-in` 接收，但走专用接收循环而非 iterator 协议，不满足此约束。unit-only enum 的 `for (value in E)` 与 concrete enum 的 `E.variants` 是编译期有限域语法，不使 enum 满足 `Iterable<T>`，也不能替代泛型 `Iterable<T>` 约束 |

`Hashable` 的唯一方法是同步的 `hash() -> i64`。用户类型声明 `implements Hashable` 时，必须提供公开、从不挂起的实例方法 `hash` 和有效的 `==`。可以手写 `operator ==` 或使用 `@derive(Eq)`。手写的两个形参都使用声明类型自己的名字。Xray 没有 `Self` 类型，使用它会得到 `E0365`。下例只检查静态契约。

<!-- xr-source:example generics-hashable-contract -->
```xray @check
class Token implements Hashable {
    value: i64

    init(value: i64) { this.value = value }

    // 参数写 Token，不写 Self
    operator ==(a: Token, b: Token) -> bool { return a.value == b.value }

    hash() -> i64 { return this.value }
}

var counts: Map<Token, i64> = {}
counts.set(Token(7), 99)
```
<!-- /xr-source -->

单独提供 `hashCode()`、`hash()` 或 `==` 都不满足契约。泛型键或元素须满足 `Hashable`，例如 `fn f<K: Hashable>(m: Map<K, i64>)`。在 `T: Hashable` 的函数体内，可以直接调用 `value.hash()`，也可以把 `value.hash` 保存为方法值。派生方法（§5.9）与手写方法都能满足该约束。浮点字段遵循下文的键等价关系，同一浮点类型内的 NaN 散列值相同，正负零的散列值也相同。用户类型在 `Map` 和 `Set` 中的实际键操作仍待实现。

#### `where` 子句

约束也可以写在签名之后。`where` 与 `<T: C>` 使用同一约束机制，同一个参数上的要求**取交集**而非互相覆盖。方法的附加要求属于方法声明，不修改外层名义类型的参数合同。

<!-- xr-source:grammar 010-9-generics-grammar-02 -->
```ebnf
WhereClause ::= 'where' WhereItem (',' WhereItem)*
WhereItem   ::= Identifier ':' ConstraintList
```
<!-- /xr-source -->

<!-- xr-source:example generics-where-clause -->
```xray @run
// 约束列表长时，写在后面不会把参数挤出一行
fn maxOf<T>(a: move T, b: move T) -> T where T: Comparable {
    if (a > b) { return a }
    return b
}

// 内联与 where 在同一参数上取交集：T 必须同时满足 Comparable 与 Stringable
fn describe<T: Comparable>(a: T, b: T) -> string where T: Stringable {
    if (a > b) { return a.toString() }
    return b.toString()
}

class Registry<K, V> where K: Hashable {
    key: K
    value: V
    init(k: move K, v: move V) {
        this.key = move k
        this.value = move v
    }
    matches(k: K) -> bool { return this.key == k }
}
struct Holder<T> where T: Comparable { value: T }
interface Seq<T> where T: Comparable { first() -> T }
enum Wrap<T> where T: Comparable { Empty, Item { value: T } }

print(maxOf(9, 3), describe(2, 7))
print(Registry("id", 42).matches("id"))
```
```output
9 7
true
```
<!-- /xr-source -->

比较运算符的 `where` 可以约束所属类型的形参（§5.9）。普通实例方法或静态方法的 `where` 可以约束方法自身及外层名义类型的类型参数；方法不必另有 `<...>`。其有效条件为外层声明条件、自身内联条件与方法 `where` 条件的合取，只作用于该方法，不改变类型本身的构造、保存或其他方法准入。方法体、默认值及嵌套闭包在此定义上下文检查；直接调用和方法取值都必须由调用方证明条件，不能等具体实例补足缺失的泛型证明。名称仍唯一，条件失败不触发另选重载，也不扩大可见性、receiver 权限或效应承诺。

其他声明的 `where` 只约束该声明自身的类型参数。未知约束主体及类型参数遮蔽是编译错误。同一已准入标记条件重复出现等同单次条件，仍计入检查预算；未知标记不能因重复或特化而获准。当前新 XIR 普通名义值类型的 read/static 条件方法支持 Sendable/Error 标记与具名接口应用的合取，保留接口完整有序实参，并按方法外层及自身的整组参数环境证明。普通 read 接口要求、显式 struct/enum 实现及受约束泛型成员调用已接入静态见证；对于没有自身参数的接口要求，实现候选不能额外增加方法类型参数，条件必须由名义声明前提蕴含。对于有Q个自身参数的要求，实现必须有相同own数量并按ordinal重定基；条件由名义前提与原要求方法前提蕴含，实现体仍按自身声明检查。接口方法自身泛型的显式调用和内联约束已有Windows范围验证，完整安全资格未取得；自身where解析与值形状推断已有Windows范围验证；晚结果上下文补足和显式接口方法取值为下一验证族，完整双向推断与函数值上下文指导仍OPEN。已有普通方法泛型能力不代替接口方法验证。条件构造器、accessor、override、接口成员条件和其余见证声明族仍待分别实现，未接通者拒绝；不代表语言目标被删除。

#### 键等价关系

哈希容器按**键等价关系**存取，它与 `==` 运算符是两个关系：

- 键等价必须**自反、对称、传递**。自反性是容器不变量：存进去的键必须能被它自己找回来，否则插入不再覆盖、查找不再命中、删除不再回收。
- `a == b` 蕴含 `a` 与 `b` 键等价（反之不成立）。
- 键等价蕴含 `hash(a) == hash(b)`。

内置 `f64` 的 `==` 是 IEEE 语义，对 NaN 不自反，所以它的键等价额外规定：**所有 NaN 是同一个键**，`-0.0` 与 `+0.0` 是同一个键。于是 `nan == nan` 仍为 `false`，而 `m[nan] = v` 之后 `m[nan]` 一定取得到。

`Map` 的键查找、下标读写和删除，以及 `Set` 的插入、查找和删除，都使用键等价关系。`Array.contains`、`Array.indexOf` 和 `Map.containsValue` 也按同值关系查找，但不要求查找的值满足 `Hashable`。`f32` 和 `f64` 的所有 NaN 在各自类型内视为同一个值，正负零也视为同一个值。

数组先比长度再逐项查找同值，可空值先比是否缺值，两个缺值相同。元组和派生的类型按成员递归判断，同一枚举变体再比较载荷。手写的 `operator ==` 同时用于比较和查找，必须自反、对称、传递。含浮点字段的类型宜派生比较，以免直接沿用 IEEE 相等关系破坏查找。

**当前限制**：
- 不支持**高阶类型**（`F<_>` 作为参数）——见 §9.6.1，这是明确不提供，不是暂缓。
- 不支持默认类型参数（`<T = i64>`）。
- `where` 只接受与内联约束相同的表达力（`T: A & B`）；不支持对关联类型或嵌套类型的约束（`where T.Item: Hashable`），因为关联类型本身不存在。
- 同一个类型参数列表中不得出现重名参数（`<T, T>`）。
- 接口实现仍需**显式 `implements`**（在类声明位置，不是约束位置，详见 §5.4）。

### 9.3 类型推断与显式实例化

#### 类型推断

<!-- xr-source:example generics-inference -->
```xray @check
fn identity<T>(x: move T) -> T { return x }

class Box<T> {
    value: T
    init(v: move T) { this.value = move v }
}

class Pair<K, V> {
    key: K
    value: V
    init(k: move K, v: move V) { this.key = move k; this.value = move v }
}

var n = identity(42)            // T 推断为 i64
var box = Box("hello")          // T 推断为 string
var pair = Pair("key", 100)     // K=string, V=i64
```
<!-- /xr-source -->

推断算法是**双向推断**：
- 从参数推断（调用位置实参类型 → 类型参数）。
- 从返回值推断（上下文期望类型 → 类型参数）。

推断只从原签名与实际值类型、已确定的前序实参上下文和期望结果收集类型证据；约束和具体implements不能凭空选择类型。外层类型或原接口应用的参数先固定，仅求解被调用声明的自身参数；调用者符号保留真实声明身份。实参按语言求值顺序各检查并发射一次，不能试探后重跑。完整实参组形成后，显式与推断调用使用相同约束证明、权限检查、转换、Checked实例身份和来源复验。当前值形状与前序完整上下文已接通；下一增量在显式实参检查后用真实非Unit期望结果补足仍未解的自身参数。结果依赖已确定时不重新绑定，仍执行原结果转换，例如 typed i8 实参的 identity 在 i64 结果上下文中保留 T=i8 再宽化。默认实参在完整组与原约束证明后求值，不为无证据参数提供猜测。首lambda、空数组或裸字面量依赖尚未确定的上下文时仍须后续类型计划实现，完整双向目标不缩减。

#### 显式实例化

在推断失败或需要明确时：

<!-- xr-source:example generics-explicit-instantiation -->
```xray @check
fn identity<T>(x: move T) -> T { return x }

var empty = Array<i64>()              // 无元素可推
var m = Map<string, i64>()
var result = identity<f64>(0)            // 泛型实参提供唯一上下文，0 直接定型为 f64
```
<!-- /xr-source -->

### 9.4 特化与 monomorphization

**实现策略**：构建期 monomorphization（单态化）。**泛型源声明身份与有序具体类型实参元组共同构成实例身份**，函数泛型与 class / struct 泛型适用同一条规则；两个模块中同名、同实参的泛型仍是不同实例。跨模块选择性导入的每个特化绑定到定义模块导出的精确实例，不按本地别名或裸函数名回退。

- **实例身份**：`identity<string>` 与 `identity<MyClass>` 是两个实例，`Box<string>` 与 `Box<MyClass>` 也是两个实例——即使它们的运行时表示同为 PTR。泛型体在定义处按约束检查；成员身份不能等具体类型实参到来后重新寻找。ABI 表示相同不意味着声明、约束见证或所有权语义相同。
- **名义类型实参身份**：声明型 class / struct / interface / enum 实参由其精确声明身份标识，而不是由源码拼写标识。调用模块的 `LocalCounter` 与定义模块中同名的私有类型必须产生不同特化；显式和推断得到的同一调用方类型则必须合并为同一特化。
- **定义上下文与调用上下文**：泛型声明体始终在定义模块的词法上下文分析，调用点解析出的具体类型实参则保留调用模块中的精确语义身份。编译器在语法类型引用之外保存该绑定；缺少或无法完整证明声明身份时必须拒绝构建，不得按裸类型名回退。
- **代码共享是 AOT 决策，不是前端决策**：体积合并发生在解析之后的后端计划里（`generic-body-plan` / `generic-code-size-plan` 证据行，按体积阈值决定 `share_canonical_body`），并且带证据。前端保持精确身份，后端负责体积。
- 名字修饰（name mangling）：`identity<i64>` → `identity$i64`，`Pair<string, i64>` → `Pair$str_i64`。修饰名承载实例身份，因此不得丢失任何类型实参。
- 编译期严格类型检查保证安全；冷路径类型名元数据可在启用 names/debug profile 时保留具体类型参数显示信息。

> 普通特化在 Checked XIR 上执行并复验，见 §17.11。

#### 单态化预算

特化体可以再实例化别的泛型（`Router<i64>` 构造 `RouteMatch<i64>`，后者构造 `Map<string, i64>`），所以展开要反复进行，直到不再出现新的实例。两个上限防的是两类不同的风险，互不可替代：

| 上限 | 值 | 防什么 | 超限 |
|---|:---:|---|---|
| 嵌套深度 | 128 | **没有尽头的展开**。多态递归（`fn f<T>() { f<Box<T>>() }`）的每一轮都需要一个更大的类型；字段类型是 `N<Array<T>>` 的 `class N<T>` 也一样 | `E0389` |
| 实例数量 | 16384 | **编译期内存**。每个实例克隆一份完整声明。取值远高于任何现实程序 | `E0388` |

**超限一律是编译错误，绝不静默降级。** 把调用留在泛型状态会重新引入装箱，而源码里看不出这种去优化。

**状态**：没有尽头的展开已经报 `E0389`。编译器直接找出循环，不需要数到 128，诊断写出形成循环的函数或类型，例如 `first` -> `second` -> `first`。两个数值**未实现**：有限但更深的嵌套和更多的实例目前都被接受，直到程序中的类型多到编译器无法区分，这时也报错。

**性能影响**：
- 单态化让 AOT 在 I64 / F64 / BOOL 等值表示上生成无装箱 fast path。
- 逐类型特化会增加代码和元数据体积（大致按“类型组合数 × 声明体积”增长），换来精确布局、调试类型名保真和按类型特化；体积回收由上述 AOT 共享计划按阈值完成。
- 内置特化容器（`Array<i64>`、`Array<u8>`）进一步避免装箱开销。
- 跨模块泛型在构建期 whole-program / LTO 阶段展开；提供泛型定义的库必须保留可分析的 IR/AST 形态，不能只发布不透明预编译产物。

**高阶函数与回调的错误**：泛型高阶函数用类型参数 `E: Error` 表示回调的错误类型，并用 `throws(E)` 传出它（§8.1）。传入不抛错的回调时 `E` 是 `Never`，这次调用也就不抛错。不允许回调抛错的函数，把参数写成不带 `throws` 的函数类型，编译器在调用处拒绝会抛错的实参。

**特性状态**（使用 §0.4.3 的状态标记）：

| 特性 | 状态 | 说明 |
|---|---|---|
| `where` 子句 | **稳定** | 见 §9.2 |
| 声明点方差（`out T` / `in T`） | **未实现** | 有前置依赖，见 §9.6 |
| 默认类型参数（`<T = i64>`） | **未实现** | 语法当前是错误，不是被忽略 |
| 高阶类型（HKT） | **明确不提供** | 与全程序单态化冲突，见 §9.6.1 |

### 9.5 名义类型与显式 interface 实现

字段或方法集合相同不会产生类型兼容或 interface 实现。具名 interface 由声明显式 `implements`；泛型成员能力按声明的约束取得。对象形状与 `T: { field: Type }` 已删除，不能通过匿名字段集获得成员权限。

<!-- xr-source:example generics-nominal-interface -->
```xray @check
interface Named { name() -> string }
struct User implements Named {
    value: string
    name() -> string { return this.value }
}
fn show<T: Named>(value: T) -> string { return value.name() }
var user = User{value: "A"}
var text = show(user)
```
<!-- /xr-source -->

struct 展开的字段子集检查只用于构造一个写明类型的目标，不建立宽度子类型或隐式 interface 实现。

### 9.6 方差（Variance）

**状态：未实现**（声明点方差标注 `out T` / `in T`）。当前行为是完整且健全的基线，不是占位：

- 容器类型：**不变**（`Array<Dog>` 不是 `Array<Animal>` 的子类型）。
- 函数类型：参数逆变、返回值协变（标准规则）。

声明点方差仍是独立的未实现能力，本任务只删除结构对象，不改变容器不变性或既有函数类型规则；不能通过字段集合相同推导新的子类型关系。

### 9.6.1 高阶类型（HKT）

**状态：明确不提供**（不是"暂缓"）。Xray 不支持类型构造器参数（其它语言里写作 `F<_>` 的那种 functor 抽象）。

**为什么是永久决定**：HKT 与全程序单态化在根本上冲突。对类型构造器抽象意味着实例集合在编译期不再有限可枚举，实现只能退回字典传递或类型擦除——两者都会重新引入 Xray 的整条 AOT 路线（无装箱表示、精确布局）明确要消除的间接层。这与"轻量脚本语言"的定位也不一致。

需要类似抽象能力时，使用 interface + 具体类型参数（`interface Mappable { map(f: fn(T) -> U) -> Self<U> }` 这类签名同样不提供），或在调用点用具体实例化。

### 9.7 泛型与类型身份

由于 monomorphization，每个具体实例化都有独立的类/函数定义。运行时类型判断使用名义身份，调试输出通过 `typeName` 的冷路径名字表提供：

<!-- xr-source:example generics-type-identity -->
```xray @run
class Container<T: Copyable> {
    items: Array<T> = []
}
var c = Container<i64>()
print(typeName(c))             // 启用类型名时为 "Container<i64>"
```
```output
Container<i64>
```
<!-- /xr-source -->

<!-- xr-source:example generics-type-identity-is -->
```xray @pending
class Container<T: Copyable> {
    items: Array<T> = []
}
var c = Container<i64>()
print(c is Container<i64>)     // true
```
<!-- /xr-source -->

结构化字段/方法元数据不会由默认运行时自动提供；需要 inspect/serialization 等能力时应使用显式 derive 或编译期生成。

### 9.8 显式泛型函数取值

`identity<string>`与`module.identity<string>`表示已给出完整类型实参的普通函数值，
不会调用函数。`<`紧邻名字，与显式调用保持同一消歧规则。完整类型列表后为表达式分隔符
（逗号、分号、右圆/方/花括号、冒号、输入结束）、成员点或换行时可解析为取值；后跟左圆括号
继续解析为直接泛型调用。`(identity<string>)(value)`先构造值再间接调用。
不符合这些边界时恢复比较解析，`a<b>c`与`a < b`不改变解释。

取值要求准确数量的显式类型实参，并在外围定义处证明声明约束；可见性与import权限保持不变。
不能特化普通变量或借此构造类型；不引入类型推断或运行时泛型字典。
引用使用同一Checked实例闭包，只有函数值引用到的实例也在Program封存前完成特化和复验。
泛型体中的引用可使用外围T，不能等具体实参到来后补救非法定义。

---

## 10. 并发与协程 (Concurrency)

xray 的并发是**协程 (goroutine 风格) + Channel + 强静态约束**。设计目标：让 `go worker(args)` 与普通调用具有同一套显式参数和所有权边界，同时在语言的安全子集内**编译期保证不发生数据竞争**——这条保证的精确形式、它的边界，以及本节各构造建立的同步边，定义在 §16.9。

### 10.1 协程模型

| 维度 | 语言保证 |
|--|--|
| 函数着色 | 无。具名函数不写 `async` / `suspend`；编译器从函数体推导它能否挂起。只有函数类型、接口方法和可以覆写的方法才声明 `suspend`（§2.8、§5.2.11）。普通调用的合法性不依赖这个推导，只在要求不挂起的位置检查它 |
| 调度 | 协作式：只在挂起点（`await`、Channel、`select`、`Task.yieldNow()`、sleep、IO）切换；不保证抢占，循环后向跳转既不是让出点也不是取消检查点 |
| 并行 | 协程可能在多个 OS 线程上并行运行（M:N），也可能在两个挂起点之间换到另一个线程；程序不得依赖单线程执行顺序 |
| 栈模型 | 无栈：只有可能挂起的函数保存跨挂起点存活的状态，其余函数按普通调用执行；不能跨 C 回调挂起，`CFn` 回调从不挂起（§2.8） |

函数类型默认同步，调用可能挂起时写 `suspend fn`（§2.8）。不含挂起点的长循环不会把 CPU 让给同一线程上的其他协程，也不响应取消；需要时调用 `Task.checkpoint()` 或检查 `Task.isCancelled()`（§10.4、§10.10）。多个 worker 时，一个长计算占住 worker 而其它任务在等待，运行时可以另开线程运行它们（§16.4），程序不得依赖这一点。worker 线程数、帧布局和创建开销属于实现，本规范不作承诺。

经接口的调用按接口方法的声明处理，经父类引用的调用按父类方法处理：接口方法没有写 `suspend`，或者父类方法的函数体不挂起也没有写 `suspend` 时，这次调用从不挂起。实现和覆写在自己的定义处接受检查，因此增加一个实现不会改变别处调用的性质。规则见 [执行模型 §3.2](spec/source/accepted/335-coroutine-execution-and-scheduler-cn.md#32-动态派发的挂起推导c2)。

### 10.2 `go` — 启动协程

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-01 -->
```ebnf
GoExpr    ::= 'go' GoOptions? CallExpr
GoOptions ::= '(' GoOption (',' GoOption)* ')'
GoOption ::= 'name' ':' StringLiteral | 'main' | 'background' | 'pinned'
```
<!-- /xr-source -->

`go` 是**表达式**，返回 `Task<T, E>` 句柄。它只接受调用表达式；内联逻辑必须写成被立即调用的 lambda：

<!-- xr-source:example coro-go-forms -->
```xray @check
fn worker(id: i64, out: Sender<i64>) { _ = out.send(id) }
fn compute() -> i64 { return 42 }

const (channel, results) = Channel<i64>(2)
var payload = [21]

// 形式 1：调用一个已声明的函数
var t1 = go worker(0, channel)

// 内联逻辑：lambda 也必须形成完整调用，并显式传参
var t2 = go fn(d: Array<i64>) -> i64 {
    return d[0] * 2
}(payload)

// 无参数内联逻辑仍写成零参 lambda 调用；不存在 go { ... } 语法
var t3 = go fn() -> i64 {
    return compute()
}()

// 可选调试名称
var named = go(name: "worker-1") worker(1, channel)
```
<!-- /xr-source -->

**按声明传值**：可复制且 Sendable 的实参形成拥有式逻辑副本，无需额外复制标记；形参声明为 `move` 时，已有的容器按 §5.2.4 写 `move` 或 `copy`。不可复制且 Sendable 的资源仅按消费参数接管；可选 `move resource` 标记同一转移，不是 `go` 的选项。Task 结果必须可复制且 Sendable，资源不成为 Task 结果：

<!-- xr-source:example coro-move-argument -->
```xray @check
var data = [10]
var task = go fn(d: Array<i64>) -> i64 {
    return d[0] + 1
}(data)            // 保存逻辑副本，调用方 data 仍可使用
```
<!-- /xr-source -->

`go { ... }` 不是语法。这个单一调用形式保证所有入口都经过同一套参数求值、capture plan 与跨协程 transfer plan；需要内联逻辑时使用 lambda 调用，参数按声明的 READ 或消费模式处理：

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-003 -->
```xray @check
var n = 10
var task = go fn(x: i64) -> i64 {
    return x + 1
}(n)
```
<!-- /xr-source -->

**语义**：
- 每个 `go` 表达式都返回一个 `Task<T, E>`，其中 `T` 是被调函数的返回类型，`E` 是其声明的错误类型，默认 `Never`。返回 Unit 的任务仍保留 Unit 成功值，不把它映射成 `null`。
- 协程由运行时调度，可能与启动它的代码并行运行（§10.1）。
- `go(name: ...)` 只设置调试名称，不影响调度顺序。
- `go(background)` 启动后台任务：根任务与全部非后台任务到达终态后，运行时向仍在运行的后台任务发出取消请求，等它们执行完 `defer` 到达终态，再结束程序（§10.12）。后台任务启动的任务，包括 `go(main)` 任务与 `scope` 成员，都是后台任务。`background` 可以与 `main`、`name:` 组合，决定的是程序结束时是否等待该任务，与在哪条线程上运行无关。`scope` 体中的 `go(background)` 是编译错误：scope 结束前本来就等待全部成员。同一选项写两次是语法错误。
- `go(pinned)` 启动钉住线程的任务：任务独占一条新的 OS 线程，可以挂起，每次都在这条线程上恢复；任务结束后线程销毁、不复用，运行时也不在这条线程上创建新线程。它运行的代码可以调用 `pinned fn`，不能调用 `main fn`，`Task.isMain()` 在其中为 false（§5.2.11）。`pinned` 可以与 `background`、`name:` 组合，可用于 `scope` 成员；与 `main` 同写是编译错误，因为 `go(main)` 已经固定在主线程上。
- `go(main)` 启动主线程上的任务，只能由主线程上的代码写出（§5.2.11）。它的实参和结果不离开主线程，可以是普通的可变对象。
- `go(main)` 任务与 `go(pinned)` 任务只能在各自的线程上运行，因此就绪后不等待普通任务的计算结束或让出：主线程和每条钉住的线程都不占用普通 worker 的名额，反过来也不借给普通任务。
- 协程内**未捕获**异常存在 `Task` 中，由 `await` 时重抛。
- 参数、拥有式捕获和结果均按真实类型检查 Sendable；普通泛型在定义处按约束检查，Checked 特化后复验。可复制值按声明保留逻辑副本，复制在 class 与同步身份边界停止；Array 的资格由全部元素决定，const、COW、引用计数或单 worker 不额外授予 Sendable。借用 ref、Slice/MutSlice、Cell 与非 Sendable 值不能跨此边界。不可复制且 Sendable 的资源仅可按消费参数转移，不进入普通可复制捕获或 Task 结果。
- 普通外层 `var` 禁止被 `go` 运行的闭包或函数使用，读和写都一样，经别的函数间接使用也算（§5.2.8）；这条规则不依赖协程数量或调度时序。多个协程的共享可变状态必须通过 `Channel`、`Atomic` 或 `sync` 的受审计句柄传递，直接捕获修改时报编译错误。

**没有观察者的失败**：作为语句的 `go f()` 丢弃句柄。`E` 不是 `Never` 时这是编译错误 `E0705`，因为业务错误没有观察者；应绑定句柄后等待、在 `scope` 中启动，或写 `_ = go f()` 显式放弃。观察指 `await`、`awaitResult()`，或 `poll()` 返回了终态；取消不是失败，不报告。

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-015 -->
```xray @error=E0705
enum Failure { Bad }
fn fail() throws(Failure) { throw Failure.Bad }
fn main() {
    go fail()    // error: E0705
}
main()
```
<!-- /xr-source -->

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-016 -->
```xray @check
enum Failure { Bad }
fn fail() throws(Failure) { throw Failure.Bad }
fn main() throws(Failure) {
    const task = go fail()
    await task
    scope { go fail() }
    _ = go fail()
}
```
<!-- /xr-source -->

- 句柄已释放、从未被观察的任务以业务错误结束时，运行时在标准错误上报告 `[Unobserved Error]` 与任务的启动位置，程序照常继续。
- 任一任务 panic 都在故障点结束进程，与句柄是否还在使用、任务是否属于 scope 无关（§8.2）。

### 10.3 `await` — 等待结果

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-02 -->
```ebnf
AwaitExpr ::= 'await' UnaryExpr
```
<!-- /xr-source -->

`await` 只作用于 `Task<T, E>`，成功时得到 `T`。等待可能挂起，但不阻塞 OS 线程。非 `Never` 的业务错误 `E` 在等待处传播，由普通 catch 或当前函数签名覆盖。

<!-- xr-source:example coro-await-forms -->
```xray @check
enum FetchErr { Offline }

fn compute(n: i64) -> i64 { return n * 2 }
fn fetch(url: string) throws(FetchErr) -> string { return url }

fn run(a: string, b: string, c: string) throws(Error) {
    var job = go compute(1)            // Task<i64, Never>
    var n = await job                  // 不抛业务错误

    var task = go fetch(a)             // fetch 声明了 throws(FetchErr)
    var result = await task

    var tasks = [go fetch(a), go fetch(b), go fetch(c)]
    var results = Task.all(tasks)
    var first = Task.first(tasks)
    var bounded = Task.timeout(task, 1000)
}
```
<!-- /xr-source -->

<!-- xr-source:example coro-first-success -->
```xray @pending
fn fetch(url: string) -> string { return url }

var tasks = [go fetch("a"), go fetch("b")]
var firstOk = Task.firstSuccess(tasks)
```
<!-- /xr-source -->

- 等待的业务错误类型就是 Task 的 `E`，无需从任务创建点或函数体反推错误集合。取消不是业务错误，不进入这个类型。
- 子任务的 enum 错误按签名传播。成功的 `null` 是真实的 Optional 结果。任务 panic 在故障点结束进程。
- Task 结果必须可复制且 Sendable；重复等待产生独立的逻辑值副本，class 与同步身份保持其身份。某次结果复制失败不消费或修改任务的终态。
- **等待已取消的任务**：被等待的任务以 `Cancelled` 结束时，等待方自身在这个 `await` 处进入取消展开（§10.4）：执行 `defer`，不能被 `catch (e)` 捕获，自身也以 `Cancelled` 结束，并按同一规则继续影响等待它的任务。取消因此沿等待链向上传播，不进入任何函数的错误签名。等待方自身已被请求取消时，同样在这个挂起点按 §10.4 展开。
- 需要观察取消而不传播时，使用 `t.awaitResult()` 或 `t.poll()`，它们以 `TaskResult.Cancelled` 值报告（§10.4）。

多个任务的等待使用挂起库函数，前面不再写 `await`：

| 函数 | 返回 | 业务错误类型 | 其余任务 |
|--|--|--|--|
| `Task.all(ts)` | `Array<T>`，与输入顺序一致 | `E` | 失败时先请求取消其余，再传播；不等待清理 |
| `Task.first(ts)` | 最先结束任务的值，或传播它的失败 | `E` | 先请求取消其余，再返回或传播；不等待清理 |
| `Task.firstSuccess(ts)` | 第一个成功值 | 全部失败时 `TaskFailures<E>` | 先请求取消其余，再返回或传播；不等待清理 |
| `Task.timeout(t, ms)` | `T` | `E \| Timeout` | 超时后取消 `t` |

输入任务以 `Cancelled` 结束、且这次取消不是该聚合调用自己请求的，按上面的等待规则使调用方进入取消展开：`Task.all` 在任一输入被取消时如此，`Task.first` 在最先结束的输入是取消时如此，`Task.timeout` 在 `t` 于超时前被取消时如此。被取消的输入如何参与 `Task.firstSuccess` 的结果，随下述混合结果仲裁一并冻结。

`Task.first`、`Task.firstSuccess` 及 `Task.all` 的失败分支，按各自规则选定结果后，先向其余尚未结束的输入任务发出取消请求，再返回或传播所选结果；余任务终结及其 `defer` 完成不是返回的前置条件。`Task.all` 的成功分支仍等全部输入任务成功，按输入顺序返回结果。

余任务保持原有 scope 与执行器归属，由执行器继续持有并驱动至终态。聚合调用不将 scope 成员脱离所属 scope；scope 退出前仍等待全部成员终结和清理完成。因此，调用返回后的代码可以与余任务的取消和清理重叠，而 scope 出口仍是完整退场边界。合作式取消不保证抢占或固定返回时限，整个程序对宿主报告完成仍遵守执行器的收尾规则。当前等待者自己的取消展开规则不变。

已返回的聚合结果不由余任务的后续结局追溯改写；余任务的后续业务错误和取消仍按原有归属与各自通道处理，不能因聚合调用先返回而丢弃。任一任务 panic 都结束进程。这里规定返回与清理的时机，不补定下述 `Task.firstSuccess` 的混合结果仲裁，也不改变 `Task.timeout` 的规则。

前三者接受同构的 `Array<Task<T, E>>`，不隐式擦除异构结果或错误类型。类型不同的任务用 scope 加逐个等待。`TaskFailures<E>` 只汇总业务失败任务的调试名称、位置以及错误值 E，不包含 `Cancelled`；scope 的位置是实际成员注册序号，库聚合函数的位置是输入位置。类型声明见 §10.7。`Task.firstSuccess` 全部未成功时的混合选择仍须单独规定。

### 10.4 `Task<T, E>` 句柄

`go f(...)` 得到 `Task<T, E>`；`T` 是返回类型，`E` 是声明错误类型，默认 `Never`。句柄 API：

| 方法 | 类型 | 说明 |
|--|--|--|
| `t.cancel()` | `fn()` | 幂等地请求合作式取消 |
| `t.poll()` | `fn() -> TaskResult<T, E>?` | 非阻塞；未完成时返回 `null` |
| `t.awaitResult()` | `fn() -> TaskResult<T, E>` | 挂起等待终态，以值报告而不重抛子任务的错误 |

这三个方法作用于任务，不改变句柄本身，所以 `const`、形参、字段和 `for` 的变量都可以调用。

<!-- xr-source:example coro-task-handle -->
```xray @check
fn fetch(url: string) -> string { return url }

const t = go fetch("https://a")
if (t.poll() == null) { print("running") }
const outcome = t.awaitResult()
```
<!-- /xr-source -->

`TaskResult<T, E>` 只有三种终态，分别为 `Success(T)`、`Error(E)`、`Cancelled`。括号表示载荷类型，不是构造语法或字段名声明；未完成由 `poll()` 的外层 Optional 表达，超时由 `Task.timeout` 的错误表达。`awaitResult()` 返回终态不意味着当前等待者免于取消展开。

跨 Task 发布和重复观察要求 T、E 可复制且 Sendable；仅把绑定设为只读不满足这个要求。任务保留其终态，每个观察者取得独立逻辑快照；值复制与身份引用各遵守其拥有规则，不能借用已退出的执行器帧。

**取消语义**：只在挂起点检查，包括 `await`、Channel、`select`、`Task.yieldNow()`、sleep、IO、`scope` 末尾对成员的等待（§10.7）和 `parallel` 的批次等待（§15.10）。被取消的任务执行 `defer` 并展开，`catch` 不能捕获，也不把这种取消写进任务函数的错误签名。用 `await` 或聚合函数等待它的一方按 §10.3 同样进入取消展开；`awaitResult()` 与 `poll()` 以 `TaskResult.Cancelled` 报告而不传播。取消展开到达逻辑根任务时程序结束：独立程序在 stderr 打印 `[Uncaught Cancellation]` 诊断并以退出码 1 退出（与 §8 的未捕获错误、panic 一致），嵌入宿主只结束本次执行。

`Task.checkpoint()` 是供长计算使用的挂起点，不能在要求从不挂起的函数中调用。有待处理的取消请求时，它从原请求位置开始取消展开，即使这次并未让出；否则，只有当前任务已连续运行较长时间才让出执行权，其余情况立即返回。让出的时机属于实现。

同步调用不会被取消：从不挂起的函数总是返回，请求保留到调用者的下一个挂起点。执行 `defer` 及其调用的函数时屏蔽当前任务的取消请求，即使清理跨越挂起点也如此。

`Task.isCancelled()` 返回当前任务是否已收到取消请求，或宿主是否已撤销本次执行。它不挂起、不送达取消，可以在要求从不挂起的函数中调用；请求被 `defer` 屏蔽时照常返回 `true`。

嵌入宿主可以撤销一次执行。撤销相当于向这次执行的每个任务发出取消请求，主流程和此后启动的任务也在内：任务在下一个取消点或正在进行的等待中开始取消展开，`defer` 照常屏蔽它，清理里的等待照常完成。主流程的取消展开结束后，本次执行以取消告终。`Thread` 的函数体没有取消点，照常运行到结束。

循环后向跳转不是取消检查点。长循环可以通过 `Task.isCancelled()` 主动检查并收尾，或插入 `Task.checkpoint()` 提供调度与取消机会；`Task.yieldNow()` 每次都让出。运行时心跳或看门狗的观测不改变这些语言级检查点；取消请求也不保证能抢占不挂起的 native/FFI 调用。

### 10.5 Channel

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-03 -->
```ebnf
ChannelEndpointType ::= ('Sender' | 'Receiver') '<' Type '>'
ChannelNew ::= 'Channel' ('<' Type '>')? '(' Expression? ')'
```
<!-- /xr-source -->

`Channel<T>(n)` 是构造函数，返回发送端与接收端组成的元组 `(Sender<T>, Receiver<T>)`。两端都可复制，同一端的全部副本共享身份。端点可绑定到 `const`，其同步操作仍可改变受保护的内部状态。

<!-- xr-source:example channel-decl-variants -->
```xray @check
const (tx, rx) = Channel<i64>(10)    // 有缓冲，capacity = 10
const (tx0, rx0) = Channel<i64>(0)     // 无缓冲（同步握手）
const pair: (Sender<i64>, Receiver<i64>) = Channel(3)   // 元素类型由类型上下文给出
```
<!-- /xr-source -->

容量默认为零。构造时必须能确定元素类型：写 `Channel<T>(n)`，或由类型上下文给出；不从后续 `send` 推断。

**API**（注意全部为 **camelCase**）：

| 方法 | 签名 | 行为 |
|--|--|--|
| `send(v)` | `(move T) -> SendResult<T>` | 阻塞发送；满则等待消费者；送出返回 `Sent`，通道已关闭返回 `Closed`，其中带回消息 |
| `recv()` | `() -> Recv<T>` | 阻塞接收；关闭且缓冲为空时返回 `Recv.Closed` |
| `recvOr(default)` | `(T) -> T` | 阻塞接收；收到值时直接返回 `T`，关闭且缓冲为空时返回 `default`，不分配 `Recv<T>` 包装 |
| `trySend(v)` | `(move T) -> TrySendResult<T>` | 非阻塞发送；返回 `Sent` / `Closed` / `Full`，后两者带回消息 |
| `tryRecv()` | `() -> Recv<T>` | 非阻塞接收；空时返回 `Recv.Empty` |
| `sendTimeout(v, ms)` | `(move T, i64) -> TrySendResult<T>` | 带超时发送；到期仍没有空位时返回 `TrySendResult.Full`，带回消息 |
| `recvTimeout(ms)` | `(i64) -> Recv<T>` | 带超时接收；超时返回 `Recv.Timeout` |
| `close()` | `() -> ()` | 关闭本端；同一端的别名可见；幂等 |
| `isClosed()` | `() -> bool` | 两端均支持；结果只作提示 |
| `capacity` | `i64`（属性） | 两端均可读取容量 |

**超时语义**：`ms` 是 `i64` 毫秒。零或负数表示已经到期，只尝试一次队列操作，因此可以直接传入剩余时间。时长没有上限，超出单调时钟范围的按它能表示的最长时长等待。`Task.timeout`、`select` 的 `after` 和 `time.sleep` 对时长采用同一规则；已经到期的 `after` 是一个就绪分支，与其他就绪分支一起随机选择（§10.6）。正毫秒从首次尝试记录单一单调截止时间，反复等待或重新登记不能延长期限；宿主必须提供有效时钟，读数失败、为零或倒退产生 `HostError`，不冒充超时。发送关闭返回 `TrySendResult.Closed`，接收关闭且排空返回 `Recv.Closed`。receiver、消息和毫秒表达式按源码顺序各求值一次，Unit 消息也保留求值副作用；等待期间复用原值。peer 完成与 timeout/cancel 的首个原子终态决定结果，已提交交付不可撤回。两方法保守视为可能挂起，零毫秒不改变这一静态效果。

完整类型及操作族的当前实现资格见 §17。

**载荷所有权**：两端均要求 copyable、storable、Sendable 的 `T`。发送普通值保持逻辑副本，Array 后续修改相互隔离；class 和同步句柄保持其共享身份，不复制对象身份，也不以 `const` 代替 Sendable 证明。`send(move x)`、`trySend(move x)` 和 `sendTimeout(move x, ms)` 交出 `x` 本身，不复制内容，此后 `x` 不可用；没有送出的消息由返回值带回。发送任务在等待中被取消时，撤销这次登记，消息随之释放一次。`select` 的发送分支见 §10.6。

函数参数、字段和返回类型写 `Sender<T>` 或 `Receiver<T>`。发送方法仅属于发送端，接收方法及迭代仅属于接收端。

**发送的结果**：发送要么恰好交接一次，要么把消息还给调用者。`send` 返回 `enum SendResult<T> { Sent, Closed { value: T } }`；`trySend` 和 `sendTimeout` 返回 `enum TrySendResult<T> { Sent, Closed { value: T }, Full { value: T } }`，到期与没有空位都是 `Full`。发送端已关闭、接收端已关闭或全部释放时，返回的都是 `Closed`；通道关闭不引发 panic，不取消发送任务，也不抛业务错误。正在等待的发送遇到关闭时，同样以 `Closed` 带回消息。

这个结果必须处理：检查它，返回它，或者用 `_ =` 写明丢弃（§4.1）。单独一句 `tx.send(v)` 报 `E0706`。

<!-- xr-source:example channel-send-closed -->
```xray @run
fn deliver(tx: Sender<string>, text: string) -> string {
    return match (tx.send(text)) {
        SendResult.Sent => "sent",
        SendResult.Closed { value } => "kept " + value,
    }
}

const (tx, rx) = Channel<string>(1)
print(deliver(tx, "first"))
rx.close()
print(deliver(tx, "second"))
_ = tx.send("third")        // 明确丢弃：不关心是否送达
```
```output
sent
kept second
```
<!-- /xr-source -->

<!-- xr-source:example channel-param-type -->
```xray @check
fn producer(tx: Sender<i64>) {
    _ = tx.send(42)
}
```
<!-- /xr-source -->

**语义**：
- **MPMC**（多生产者多消费者）。
- 有缓冲 ch：满则发送方挂起，空则接收方挂起。
- 无缓冲 ch：发送/接收必须同时握手（rendezvous）。
- 任一端的最后一份副本释放时，等同关闭该端。发送方可用 `tx.close()` 提前宣告结束，消费方可用 `rx.close()` 宣告不再接收。任一端关闭后，三种发送都返回 `Closed` 并带回消息，发送任务继续执行；接收端关闭时，还在缓冲里的消息随即释放。
- 所有发送端释放或关闭后，`recv` 返回剩余 buffered value 的 `Recv.Value { value: v }`，取完后返回 `Recv.Closed`；`recvOr(default)` 返回剩余 buffered value，取完后返回 `default`；`tryRecv` 在空且未关闭时返回 `Recv.Empty`。
- `for (msg in rx)` 等价于阻塞接收直到 channel 关闭且 drained；循环变量类型为 `T`。接收端不支持 key-value 迭代。
- 局部绑定持有引用直到作用域结束，已交出的引用除外（§16.8）。`go producer(tx)` 让任务另外持有一份引用，调用者仍持有自己的一份；形参写成 `out: move Sender<T>`、调用写成 `go producer(move tx)`，才把它交出去。
- 有的接收循环只有通道关闭才能结束：`for (msg in rx)`，收到 `Recv.Closed` 才退出的循环，以及直接调用一个这样使用其接收端形参的函数。这样的循环或调用开始时，当前函数不能还持有同一通道的发送端。到达它的每条路径上，都必须已经交出或释放全部发送端，或者已经关闭其中一个，否则是 `E0340`。别名、结构、容器、闭包和 `var` 里的发送端都算持有。函数接收发送端后，若返回值或写入 `ref` 的值可能带回它，该值也算持有。`defer { tx.close() }` 在循环之后才执行，不算已经关闭。循环另有 `break` 或 `return` 出口时不作此检查，只通向错误或 Panic 的路径不算出口。
- 此检查只看当前函数。对象的字段、模块级绑定和其他函数留下的发送端，以及经函数值、接口或覆写方法的调用，由运行时的死锁诊断 `E0701` 报告。库模块的常量和入口文件中有函数使用的绑定一直持有端点，需要显式 `close()`。

<!-- xr-source:example channel-drain-handed-over -->
```xray @run
fn producer(out: move Sender<i64>) {
    for (i in 1..4) { _ = out.send(i) }
}

const (tx, rx) = Channel<i64>(1)
go producer(move tx)
var sum = 0
for (x in rx) { sum += x }
print(sum)
```
```output
6
```
<!-- /xr-source -->

<!-- xr-source:example channel-drain-own-sender -->
```xray @error=E0340
fn producer(out: Sender<i64>) { _ = out.send(1) }

const (tx, rx) = Channel<i64>(1)
go producer(tx)
for (x in rx) { print(x) }    // error: E0340
```
<!-- /xr-source -->

单生产者、单消费者的按需值流使用生成器（§3.16）：消费者提前退出或丢弃迭代器会关闭生产者，已登记的 `defer` 恰好执行一次。生成器不另开任务，按消费速度推进。需要生产者并发预取时，`produce<T>(capacity: i64, source: Iterator<T>) -> Receiver<T>` 将迭代器移入内部泵任务。迭代器及 `T` 都须 Sendable，迭代器的业务错误类型须是 `Never`。迭代耗尽时自动关闭；所有接收端释放后，泵的发送得到 `Closed`，随即关闭迭代器并结束。泵发生 panic 时，与其他任务一样在故障点结束进程（§8.2），不会传给消费者。创建者只持有接收端。`merge(receivers) -> Receiver<T>` 将多个接收端合流。多对多通信、actor 邮箱和请求应答可以直接使用两端通道。

<!-- xr-source:example coro-produce-worker-pool -->
```xray @check
fn jobs(n: i64) -> Iterator<i64> {
    for (i in 0..n) { yield i }
}
fn worker(id: i64, jobs: Receiver<i64>) {
    for (job in jobs) { print("worker-${id}: ${job}") }
}
const queue = produce(10, jobs(9))
scope {
    for (id in 1..4) { go worker(id, queue) }
}
```
<!-- /xr-source -->

### 10.6 `select`

`select` 在多个 channel 操作中多路复用；非阻塞分支用 `_` 占位。

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-04 -->
```ebnf
SelectStmt ::= 'select' '{' SelectArm+ '}'
SelectArm ::= RecvArm | SendArm | ClosedArm | TimeoutArm | DefaultArm
RecvArm    ::= Identifier 'from' Expression '=>' Block
SendArm    ::= Expression 'to' Expression '=>' Block
ClosedArm  ::= 'closed' Expression '=>' Block
TimeoutArm ::= 'after' Expression '=>' Block
DefaultArm ::= '_' '=>' Block
```
<!-- /xr-source -->

<!-- xr-source:example coro-select -->
```xray @check
const (tx1, rx1) = Channel<i64>(2)
const (tx2, rx2) = Channel<i64>(2)

select {
    msg from rx1 => { print("got from rx1:", msg) }      // 接收分支
    msg from rx2 => { print("got from rx2:", msg) }      // 接收分支
    100  to   tx1 => { print("sent 100 to tx1") }        // 发送分支
    closed rx1 => { print("rx1 closed") }
    closed tx1 => { print("tx1 closed") }
    _ => { print("no channel ready") }                   // 默认分支（非阻塞）
}
```
<!-- /xr-source -->

**语义**：
- 接收分支 `name from rx => body` 要求 `Receiver<T>`，收到数据时将载荷绑定到 `name`。通道关闭且缓冲排空后，此分支不再就绪。
- `closed rx => body` 在通道已关闭且缓冲已排空时就绪；`closed tx => body` 在这个发送端已不能再送出时就绪，即任一端已关闭或接收端全部释放。两者都不绑定载荷。`closed` 在此为上下文标记，可在其他位置用作标识符。
- 发送分支 `value to tx => body` 要求 `Sender<T>`，只在消息能够送出时就绪；通道关闭后不再就绪。
- 每个发送目标都要有 `closed tx => body` 分支，缺少时报 `E0707`；默认分支和 `after` 不能代替它。同一目标的多个发送分支共用一个 `closed` 分支。目标须写成变量或由变量开始的字段路径，使两个分支能指同一个端点；其他表达式先存入 `const`。
- 可复制的 Sendable 值保留逻辑副本，身份类型保持身份。`move data to tx` 只在这个分支被选中时移走 `data`；其他分支里 `data` 仍可使用。
- 默认分支 `_ => body` 在没有其他就绪操作时立即执行。省略默认分支时等待就绪操作；若所有分支永久不可能触发，则 panic。
- 在后台任务（§10.2）里，永久不可能触发的 `select` 只在程序还要继续时 panic：根任务正在等待就立即报，否则等根任务下一次等待时报。根任务结束后，它停着等待任务被取消；因此程序正常结束时，不会因为最后一个发送端先释放而失败。有两种情况仍会 panic：某个非后台任务离开它就永远无法结束；或者它写在清理代码里，因为清理不受取消打断。
- 多个分支同时就绪时随机选择一个。

### 10.7 `scope` — 结构化并发

`scope` 只表示结构化并发；普通词法作用域直接写 `{ ... }`。scope 子任务是在该块中、不含嵌套函数正文的 `go` 所启动的任务。块内没有这样的 `go` 时编译报错并提示改用普通块。

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-05 -->
```ebnf
ScopeStmt ::= 'scope' ('(' 'isolated' ')')? Block
```
<!-- /xr-source -->

两种 scope 都是语句，退出前等待所有成员终结并完成清理。业务错误在退出边界默认传播，由外层普通 catch 或函数签名覆盖。主体调用也按相同规则处理。普通 catch 的保护范围属于其主体，嵌套函数和闭包按自己的签名检查。

任何成员发生 panic 都在故障点结束进程（§8.2）。下表规定业务错误的处理。

| 形式 | 子任务抛出业务错误时 | 结束时 |
|--|--|--|
| 默认 `scope` | 取消其余兄弟任务 | 传播首个成功发布的主体或子任务业务错误 |
| `scope(isolated)` | 兄弟继续执行 | 优先直接传播主体业务错误，没有主体业务错误时才以 `TaskFailures<E>` 汇总子业务错误 |

设 B 为主体经过局部 catch 后仍会逃逸的业务错误集合（包括 handler 自己抛出的错误），E 为直接 go 子任务声明错误类型的 union。默认 scope 的完整业务错误类型为 `B | E`；isolated 为 `B | TaskFailures<E>`，其中 E=Never 时不产生子业务汇总通道。B、E 都为 Never 时，两种 scope 的业务错误类型均为 Never。这个空通道规则不为所有类型位置定义 `TaskFailures<Never> = Never`。`try?` / `try!` 可以消去相应业务逃逸，不能捕获 panic。最终完整逃逸集合仍须属于所在函数声明。

主体正常结束时，先执行主体的 `defer`，再释放所有主体局部绑定，最后等待成员（包括 `defer` 内启动的成员）。因此在 scope 中持有最后一份发送端的 worker 池可以自动关闭并结束。此顺序只规定引用释放时机。主体发生业务错误或向外 return/break/continue 时，两种 scope 都取消并 drain 已接管成员。isolated 的子失败本身不取消兄弟。待履行的正常控制转移必须拥有其值并保活主体帧和有效借用；只有 drain 后没有更高优先级失败才履行。其余失败保留原始载荷用于次级诊断并按唯一拥有责任释放。isolated 主体错误直接传播时，子业务错误仅作次级诊断，不隐式包装主体错误。

`TaskFailures<E>` 是内建类型，声明如下：

<!-- xr-source:example coro-task-failures -->
```xray @fragment
export struct TaskFailure<E: Error> {
    name: string
    position: i64
    error: E
}
export enum TaskFailures<E: Error> { Failed { errors: Array<TaskFailure<E>> } }
```
<!-- /xr-source -->

每个业务失败的成员占一项，按 `position` 升序。`position` 从 0 起计 scope 接管的全部成员，成功和取消的成员也占号。`name` 是 `go(name: ...)` 给出的名称，没有时是函数名。它只有一个变体，`catch` 绑定的值可以直接用 `e.errors` 取列表，不必先写 `match`。

<!-- xr-source:example coro-scope-isolated -->
```xray @run
enum Refused { Missing, Limit { most: i64 } }
fn load(part: i64) throws(Refused) {
    if (part == 1) { throw Refused.Missing }
    if (part == 2) { throw Refused.Limit { most: 8 } }
}
fn loadAll() throws(TaskFailures<Refused>) {
    scope(isolated) {
        go load(0)
        go(name: "second") load(1)
        go load(2)
    }
}
fn main() {
    try { loadAll() } catch (e) {
        for (failure in e.errors) {
            print(failure.position, failure.name)   // 1 second，然后 2 load
        }
    }
}
main()
```
```output
1 second
2 load
```
<!-- /xr-source -->

<!-- xr-source:example coro-scope -->
```xray @check
fn worker(n: i64) -> i64 { return n + 1 }
fn main() {
    var x = 1
    { var x = 10; print(x) }
    print(x)
    scope {
        go worker(1)
        go worker(2)
    }
}
main()
```
<!-- /xr-source -->

完整类型及操作族的当前实现资格见 §17。

scope 自身引起的子任务取消不算失败，独立取消的成员也不被包装成业务错误或汇总项。主体正常结束后对成员的等待是挂起点：开始等待时检查取消请求，等待期间也能被取消唤醒。父任务在这里或在主体内进入取消展开时，scope 取消并等待全部成员，然后继续不可捕获的父取消；此后出现的成员失败仅作次级诊断。单纯取消请求不直接改变帧、恢复位置或终态。

默认 scope 以最先确定的退出原因为准。成员失败先被记录时，之后到达主体或等待处的取消展开止于 scope 边界，不论它来自被 scope 取消的兄弟成员、别的已取消任务（§10.3）还是对父任务的请求：scope 照常取消并 drain 其余成员，再按上表传播首个失败。对父任务的请求仍然有效，在 scope 之后的下一个挂起点生效。

因错误、`return`、`break`、`continue` 或取消离开主体时的等待属于清理，屏蔽取消；`defer` 中的 scope 同样等到成员结束。cleanup 逃逸 panic 始终遵守 §8.2.5 的终止规则。需要结果时保留句柄逐个等待或使用 §10.3 的库函数。scope 外的 `go` 是独立任务。

### 10.8 `move` — 所有权转移

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-06 -->
```ebnf
MoveExpr ::= 'move' Identifier
```
<!-- /xr-source -->

`move x` 保证转移时不复制，并使源绑定失效。允许的源是当前函数已初始化的局部变量、局部常量和消费参数，且不能穿过活动借用。字段、索引、调用结果、模块绑定及 READ/ref 参数不能作为源。被拒绝的移动保持源状态。

可复制 Sendable 值跨任务保留逻辑副本。不可复制 Sendable 资源经消费参数转移。移动不要求对象图只有一份物理引用，接收后的修改仍遵循值语义及 COW。编译器的隐式最后使用移动与显式移动具有相同可观察结果，见 §2.14.5、§7.3 和 §16.8。当前实现资格见 §17。

### 10.9 同步原语

`const` 固定绑定及其值语义部分，可达 class 和同步句柄保持身份。共享可变身份通过其同步操作访问。协程域使用显式导入的 `sync`，OS 线程域使用 `sys.Os*`。

| 原语 | 合同 |
|--|--|
| `Sender<T>`、`Receiver<T>` | 同步发送或接收 Sendable 值 |
| `Atomic<T>` | 经受控原子方法修改内部值 |
| `sync.Mutex<T>` | `lock<U>(body: fn(ref T) -> U) -> U`；`tryLock` 相同，但返回 `U?`；`snapshot() -> T where T: Copyable`；`exchange(next: move T) -> T` |
| `sync.RwLock<T>` | `read<U>(body: fn(T) -> U) -> U`；`write<U>(body: fn(ref T) -> U) -> U`；`tryRead`、`tryWrite` 相同，但返回 `U?`；`snapshot` 和 `exchange` 与 `Mutex` 相同 |
| `sys.OsMutex` | `withLock(body: fn())`，`tryWithLock(body: fn()) -> bool` |
| `sys.OsRwLock` | `read(body: fn())`，`write(body: fn())` |
| `sys.OsCondvar` / `sys.OsBarrier` / `sys.OsOnce` | 阻塞 OS 线程的等待与一次性执行 |

`Mutex<T>` 与 `RwLock<T>` 保护一个 `Sendable` 值，只能用上表的方法使用它：

- 写回调的 `ref T` 就是锁里的值，可以就地修改，也可以整个换掉。读回调只能读。两种借用都在回调返回时结束，不能保存或返回。要带走内容，在回调里写 `copy`，或者用 `snapshot` 取一份副本；`exchange` 放进新值，返回原来的值。
- 回调不能挂起，所以里面不能 `await`、`sleep`、等待 Channel 或再取一把 `sync` 锁，否则编译时报错。需要等待时，先从锁里取出要用的内容，回调返回后再等。锁在回调返回时释放，没有单独的加锁或解锁操作。
- 等锁的任务会挂起，不占用 worker，等待时可以取消；取消不影响锁和其他等待者。锁归先取到的任务，不按到达的先后。有写者在等待时，后来的读者排在它后面。
- `tryLock`、`tryRead`、`tryWrite` 不等待，取不到时不运行回调，返回 null。另一个任务正在取锁或放锁时，它们也可能取不到。

`sys.Os*` 锁的回调同样不能挂起。这些锁不持有数据，等待者占用所在的 OS 线程，锁也在回调返回时释放。具体入口的当前实现资格见 §17。

持有 OS 锁的线程不能再等待别的线程，否则两个线程可能互相等待，都无法继续。`OsMutex`、`OsRwLock` 的回调（包括读回调）和 `OsOnce.call` 的回调都算持锁。这些回调不能挂起，因此里面也不能调用 `parallel`（§15.10），编译时报错。持锁时调用下列操作触发 panic（`E0445`），不论这一次是否真的需要等待：

- 取任何 OS 锁：`withLock`、`read`、`write`，包括已经持有的那一把
- `OsOnce.call`，包括回调已经执行完的情况
- `OsBarrier.wait`
- `Thread<T>.join()`，包括线程已经结束的情况

`tryWithLock` 不等待，任何时候都可以调用。`OsCondvar.wait` 和 `waitFor` 在等待期间放开参数中的 mutex，因此要求它是当前线程持有的唯一一把 OS 锁，否则触发同样的 panic。

`OsBarrier.wait`、`OsCondvar.wait` 和 `waitFor` 要等别的调用者做完一件事才能继续，等待时占住 OS 线程。普通任务共用少数几个 OS 线程，都这样等下去，要做那件事的任务就可能没有线程可用。因此只有独占 OS 线程的代码可以调用它们：主程序、`sys.Thread` 和 `go(pinned)` 任务。在普通 `go` 任务和 `parallel` 的回调里调用时触发 panic（`E0445`）；任务之间的等待使用 `sync.Barrier` 和 `sync.Condvar`。其他 OS 锁只等待已经在运行、又不能挂起的回调，任务可以使用。

#### `Atomic<T>` — 无锁原子类型

`Atomic<T>` 包装 `i64`、`f64` 或 `bool`，在系统堆上分配，底层使用 C11 原子指令，无需锁即可跨协程安全读写。

**声明约束**：`Atomic<T>` 句柄以 `const` 命名；其原子方法来自受审计的同步内部可变能力。

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-010 -->
```xray @check
const counter = Atomic(0)         // Atomic<i64>
const flag = Atomic(false)        // Atomic<bool>
const rate = Atomic(3.14)         // Atomic<f64>
```
<!-- /xr-source -->

**方法一览**（完整签名见 §14.19）：

| 方法 | 说明 |
|---|---|
| `load(ord?)` | 原子读取 |
| `store(val, ord?)` | 原子写入 |
| `add(val, ord?)` / `sub(val, ord?)` | 原子加减（i64/f64） |
| `fetchAdd(val, ord?)` / `fetchSub(val, ord?)` | 原子加减并返回旧值 |
| `swap(val, ord?)` | 原子交换，返回旧值 |
| `compareExchange(expected, desired, ord?)` | CAS，返回 `(old, bool)` |
| `toggle(ord?)` | 原子取反（bool），返回旧值 |
| `toString()` | 返回当前值的字符串表示 |

#### `Ordering` 枚举

所有接受 `ord?` 参数的方法均可传入 `Ordering` 枚举指定内存序，默认 `SeqCst`（最强保证）。

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-011 -->
```xray @fragment
enum Ordering {
    Relaxed,          // 无跨线程排序保证
    Acquire,          // 读屏障
    Release,          // 写屏障
    AcquireRelease,   // 读写屏障
    SeqCst,           // 顺序一致（默认）
}
```
<!-- /xr-source -->

`Ordering` 枚举由编译器自动注入（prelude），无需 import；底层 intrinsic 读取声明顺序 tag，不依赖用户可见 backing value。

复制 `Atomic` 句柄共享同一个原子对象；每次构造产生一个独立对象，同一程序的不同实例不共享模块初始化产生的对象。值原子操作保证无锁（lock-free），不保证 wait-free，也不以互斥锁实现。

| 操作 | 合法内存序 |
|---|---|
| load | Relaxed / Acquire / SeqCst |
| store | Relaxed / Release / SeqCst |
| add/sub/fetchAdd/fetchSub/swap/toggle/compareExchange | 五种 Ordering |

省略 ordering 时使用 `SeqCst`。只接受 prelude 的 `Ordering` 值，同名的用户 enum 是不同类型，不能作为内存序。编译期已知的非法内存序（例如 `load(Ordering.Release)`）是编译错误；运行时传入的非法内存序在接收者和全部实参按原顺序求值后、任何原子读写之前终止本次执行，不修改原子状态，`catch` 不能捕获。

compareExchange 是 strong CAS，公开结果 `(T, bool)` 是真正 Tuple，不可见虚假失败。单个 ordering 决定成功/失败序：

| ordering | 成功 | 失败 |
|---|---|---|
| Relaxed | Relaxed | Relaxed |
| Acquire | Acquire | Acquire |
| Release | Release | Relaxed |
| AcquireRelease | AcquireRelease | Acquire |
| SeqCst | SeqCst | SeqCst |

失败时返回实际观察到的旧值且不写入；成功时返回写入前的旧值。CAS 成功之后才发生的失败或取消不回滚这次写入。

i64 的加减按 §2.3.1 模 2^64 环绕。f64 的构造、load、store、swap 和 compareExchange 保留完整 binary64 位型；compareExchange 在观察比较时先规范化 NaN 再比较位型：正零与负零不同，任意 NaN 符号和载荷按同一正 canonical quiet NaN 匹配。该观察规则不要求普通复制、参数和存储逐次规范化。这不改变普通浮点 `==` 的规则。f64 的加减按 §2.3.2 的舍入规则计算，与其他写入竞争时按最新值重算直到成功。`toString()` 读取一次 `SeqCst` 快照。

目标平台不能为所需宽度提供无锁原子操作时，含 `Atomic` 的程序在构建或加载时被明确拒绝，不退化为加锁实现。

> `Ordering` 只描述**单个原子操作**的内存序，不足以推导程序行为。这些值与 Channel、`go`、`await`、`scope`、`const` 发布等语言级同步边如何共同构成 happens-before，定义在 §16.9；不写 `Ordering` 的普通并发代码同样受 §16.9 约束。

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-012 -->
```xray @check
const counter = Atomic(0)
counter.store(42, Ordering.Release)
var val = counter.load(Ordering.Acquire)
```
<!-- /xr-source -->


### 10.10 `Task.yieldNow()` — 让出 CPU

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-07 -->
```ebnf
TaskYieldCall ::= 'Task' '.' 'yieldNow' '(' ')'
```
<!-- /xr-source -->

<!-- xr-source:example coro-yield-loop -->
```xray @check
fn do_chunk(i: i64) { }

for (i in 0..1000) {
    do_chunk(i)
    Task.yieldNow()                // 主动 safepoint，让其他协程有机会跑
}
```
<!-- /xr-source -->

`Task.yieldNow()` 是协作式调度让出点，等价于显式 safepoint，让调度器有机会运行其他协程并响应取消。`yield expr` 已专用于生成器产值；裸 `yield` 被拒绝。

此调用不接收值参数或类型实参，结果为 unit；普通函数不需要 async 标注。词法绑定若遮蔽 `Task`，仍按该绑定解析，不能偷偷调用调度原语。

两者共用词根但不是同一种挂起：`Task.yieldNow()` 让出给调度器（可换 OS 线程、是取消点、沿调用边向调用方传播），`yield expr` 对称转移回驱动方（以上三条都不成立）。逐条对照见 §3.16.1。生成器的挂起与关闭规则见 §3.16.2–§3.16.3。

### 10.11 并发安全模型

安全子集的数据竞争自由保证与显式逃逸口见 §16.9.5。跨任务数据传递遵循以下语言规则，各入口的当前实现资格见 §17。

| 规则 | 合同 |
|--|--|
| Sendable | 跨任务的完整类型满足 Sendable，可复制值保留逻辑副本，身份类型保持身份 |
| `go` 捕获 | 不得捕获外层 `var`，需要的值作为显式参数传入 |
| 共享可变身份 | 经 Channel、Atomic 或锁等同步操作访问 |

#### 10.11.1 安全边界与 C 回调

裸内存访问、`Ptr<T>` / `MutPtr<T>` 的地址有效性、对齐和别名正确性仍由 `unsafe` 使用者负责。`mem.volatileLoad`、`volatileStore` 和 `pageAlloc` 不授予所有权或同步保证。

`sys.Thread` 体与 `CFn` 回调可能运行在任意 OS 线程。可达 Xray 值遵循相同的 Sendable 与发布规则，在其他线程访问前完成 §16.9.4 的提升。裸指针的外部并发访问仍由调用方负责。外部回调不能假定存在当前协程、worker 或调度器。上述接口的安全边界与实现资格见 §16.9.5 和 §17。

### 10.12 逻辑根任务与可达运行时能力

程序只有一个逻辑根任务，即入口模块的顶层代码。不可挂起的函数始终按普通调用执行，不隐式增加协程上下文、帧、安全点或当前任务查询。

- 普通（非根）函数结束时不等待它用 `go` 启动的任务；`scope` 的结构化等待按 §10.7。
- 丢弃最后一个 `Task` 句柄不取消、不阻塞该任务，任务照常运行到终态。
- 根任务的正文结束后，程序先把所有已经启动的非后台任务运行到终态，然后取消仍在运行的后台任务（§10.2）并等它们到达终态，再对外报告完成；普通子任务的失败不改写根任务的结果。因退出而取消的后台任务不算没有观察的失败。
- 仍有非后台任务未到达终态，而剩余任务全部在等待、且没有任何外部事件能唤醒它们时，程序以错误结束，不会无限挂起。只剩后台任务在等待时按上一条结束，不是错误。
- 根任务结束后程序仍在等待任务时，收到 SIGINT（Ctrl-C）会先列出让程序继续运行的任务（编号、名字、启动处，以及挂起处或正在运行），再按 SIGINT 原有的处置结束；继承了忽略 SIGINT 的进程照旧忽略。环境变量 `XRAY_ALIVE_REPORT_MS` 为正数时，等待达到该毫秒数也列出一次，程序继续运行。
- 跨 Task 边界发布的完整终态都必须满足拥有式与 Sendable 规则，不只检查成功值 `T`：业务错误按其 enum 全部变体的载荷检查，而不是只看实际抛出的变体；泛型错误类型须在定义处同时约束为 `Error` 与 `Sendable`。
- `class` 默认不是 Sendable。显式写 `implements Sendable` 的 class，其全部字段都须是 Sendable，构造后字段不可重新绑定（标准库的 `unsafe` 字段除外，见 §5.2）；复制这样的对象保留其身份。普通的同名接口不能冒充 Sendable。

runtime capability 只从 executable entry、manifest C export 等最终 artifact roots 传播。不可达的 `go` / `await` / Channel helper 不会迫使产物链接 scheduler、timer、netpoll 或 hosted runtime。

Hosted target 按 verified entry plan 选择 NONE / SINGLE / MULTI scheduler。Freestanding target 若可达代码只需要 core，则保持零 coroutine runtime；若需要 task、frame、submit、park/wake、timer、interrupt completion 或 executor pump，target manifest 必须提供版本化 provider ABI 及所需 hooks，缺失能力在生成或链接前硬失败。provider 是 target/build 契约，不引入 `async main`、`static main` 或 freestanding 专用源语言关键字。
### 10.13 任务上下文：`ContextKey` 与 `provide`

请求 ID、追踪 span、日志字段这类值要穿过整条调用链和派生的子任务，又不宜加在每个函数的参数上。这类值放在任务上下文里，跟着任务走：用 `ContextKey<T>` 声明 key，用 `provide` 在一个块内为它提供值，用 `get()` 读取。

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-08 -->
```ebnf
ProvideStmt ::= 'provide' '(' ProvideEntry (',' ProvideEntry)* ','? ')' Block
             // provide is recognized at the start of a statement when '(' follows
             // and the matching ')' is followed by '{' on the same line.
ProvideEntry ::= KeyPath ':' Expression | '...' Expression
KeyPath ::= Identifier ('.' Identifier)?
```
<!-- /xr-source -->

- **声明**：`ContextKey<T>(默认值)` 以 `const` 命名，`T` 须是 Sendable。`ContextKey` 对象本身是身份（key），构造参数是没有提供值时 `get()` 返回的默认值，不是 key 的名字。
- **识别**：`provide` 是上下文关键字，只在语句开头、后跟 `(`、且与之匹配的 `)` 后在同一行紧跟 `{` 时识别；其它位置的 `provide` 是普通标识符。
- **条目**：key 路径必须解析到 `ContextKey<T>` 的 `const` 绑定，可以是本地、本模块、按名字导入或带模块限定的导出常量；参数、`var` 与表达式结果都不行。值的类型为 `T`。`...e` 条目展开一个 `Context` 快照，`e` 的类型须是 `Context`。允许尾逗号，条目可以跨行；空列表是编译错误。
- **重复**：同一语句头中两个显式条目指向同一 key 是编译错误。展开与显式条目、展开与展开之间重叠时，后写的覆盖先写的。
- **求值与生效**：条目从左到右在外层上下文中全部求值（含 `...` 的操作数），任一项失败时照常传播，一个绑定都不生效；全部成功后按书写顺序一起生效，所以 `provide (a: 10, b: a.get())` 中 `b` 得到 `a` 在外层的值。
- **块内与离开**：块内的调用与块内启动的任务读到这些值；块内 `return`、`break`、`continue`、`try`、`defer` 照常，块内的 `go` 仍属于外层 `scope`。离开块（包括展开）时恢复进入前的上下文，嵌套的 `provide` 只影响内层块。
- **读取**：`k.get()`，没有绑定时得到默认值。绑定不可修改，没有 `set`；按请求累计的可变状态，绑定一个可变的 Sendable 对象。`ContextKey` 没有字符串显示，读值须写 `k.get()`。
- **继承**：`go`（含各选项）、`scope` 成员与 `sys.Thread.spawn` 在启动时复制当前绑定；之后父方重新绑定不影响已经启动的子方。
- `sys.ThreadLocal` 跟着线程走，用于 `sys.Thread` 与运行时组件；跟着任务走的上下文用 `ContextKey`。

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-017 -->
```xray @run
const trace = ContextKey<i64>(7)
fn report(out: Sender<i64>) { _ = out.send(trace.get()) }
fn main() {
    const (tx, rx) = Channel<i64>(1)
    provide (trace: 10) {
        go report(tx)
    }
    print(trace.get())
    print(match (rx.recv()) { Recv.Value { value: n } => n, _ => -1 })
}
main()
```
```output
7
10
```
<!-- /xr-source -->
**快照**：把一个任务的上下文交给另一个任务处理时，用 `Context` 快照。

- **`Context`**：prelude 的类，实现 Sendable。不能构造，没有公开成员，也没有字符串显示。
- **`Context.current()`**：捕获当前任务的整条绑定链，耗时为常数。快照只含被 `provide` 过的条目，不含默认值。
- **展开**：`provide (...ctx) { }` 把快照中每个 key 的最内层条目叠加到当前上下文上；快照没有涉及的 key 保持当前值。
- 快照是 Sendable 值，可以交给其他任务或线程，在那里展开。读值只有 `k.get()`，设值只有 `provide`；没有 `ctx.get(k)` 或 `ctx.with(k, v)`。

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-018 -->
```xray @run
const traceId = ContextKey<string>("-")
const region = ContextKey<string>("-")

fn show() {
    print("${region.get()} ${traceId.get()}")
}

fn work(request: Context) {
    provide (traceId: "idle", region: "eu") {
        provide (...request) {
            show()
        }
        show()
    }
}

fn accept() {
    const request = Context.current()
    const handler = go work(request)
    await handler
}

provide (traceId: "req-7") {
    go accept()
}
```
```output
eu req-7
eu idle
```
<!-- /xr-source -->

### 10.14 交给主线程的工作：`inbox`

窗口、对话框或程序本身拥有一个 `Inbox`，在主线程上登记怎样处理送来的值。其他任务只拿到交值的端点，拿不到处理函数，也拿不到它用到的对象。需显式 `import { Inbox } from inbox`。

<!-- xr-source:example coro-inbox -->
```xray @run
@entry(main)
import { AskResult, Inbox } from inbox

class Output { lines: Array<string> = [] }

const inbox = Inbox()
const output = Output()
const lines = inbox.onMessage<string>(64, fn(text) { output.lines.push(text) })
const progress = inbox.onLatest<i64>(fn(percent) { output.lines.push("${percent}%") })
const confirm = inbox.onRequest<string, bool>(8, fn(path) { return path != "keep.txt" })

fn work(lines: Sender<string>) -> i64 {
    _ = lines.send("first")
    _ = lines.send("second")
    return 2
}
print(await go work(lines))

_ = progress.publish(10)
_ = progress.publish(90)
print(match (confirm.ask("keep.txt")) {
    AskResult.Answered { value } => value,
    _ => false,
})

inbox.close()
print(lines.isClosed(), progress.isClosed())
```
```output
2
false
true true
```
<!-- /xr-source -->

| 登记 | 得到 | 登记有效期间 |
|--|--|--|
| `onMessage<T>(capacity, handler)` | `Sender<T>` | 按到达顺序逐个处理；最多 `capacity` 个在等，满了以后发送者等待 |
| `onLatest<T>(handler)` | `Latest<T>` | 只留一个在等的值，新发布的取代旧的，最后一次发布总会送到 |
| `onRequest<Q, R>(capacity, handler)` | `Requests<Q, R>` | 按到达顺序逐个回答，处理函数的返回值就是回答 |

- **谁能做什么。** `onMessage`、`onLatest`、`onRequest` 和 `close` 是 `main fn`；三种端点是 Sendable，可以交给任何任务。`T`、`Q`、`R` 须 Sendable 并可复制。
- **处理函数。** 类型是 `escaping suspend main fn`：在主线程上运行，可以等待，可以改主线程的对象，不能抛出错误。同一个登记同时只运行一个处理函数，它等待时后面的值排队，其他登记照常进行。处理函数不能等待自己所在登记的新请求，那样报 `E0701`。
- **`publish(value)`。** 从不等待，得到 `SendResult<T>`。发送成功只表示值已交出，不表示已经处理，这三种端点都一样。
- **`ask(question)`。** 等待排队和回答，得到 `AskResult<Q, R>`：`Answered { value }` 是处理函数的返回值；`Closed { question }` 表示关闭前没有收下，问题原样退回；`Abandoned` 表示收下后、回答前关闭了，处理函数可能已经开始。提问的任务在处理开始前被取消时，这个问题跳过。
- **关闭。** `close()` 立即生效：不再开始任何处理，还在等的值释放，等位置的发送者拿回自己的值，正在等待的处理函数在那里取消并运行它的 `defer`。处理函数可以关闭运行它的 `Inbox`，自己继续到下一个挂起点。关闭以后再登记，得到的端点一开始就是关闭的。处理函数另外启动的任务不受影响。
- **有效期。** 登记随 `Inbox` 结束，与谁还留着端点无关。最后一个发送端释放后，处理完已经收下的值，那个登记也结束。登记不会让程序继续运行：其他任务都结束后，程序照常退出。

---

## 11. 模块系统 (Modules)

> 实现参考：`src/module/xmodule_resolver.c`、`src/module/xmodule_graph.c`、`src/frontend/parser/xparse_import.c`。

### 11.1 模块定义

- 每个 `.xr` 文件是一个模块。
- 模块名 = 文件名（去除 `.xr` 后缀）。
- 文件模块的规范身份由 resolver 归一化后的路径决定；源码中通常通过相对路径或包路径 import，不应依赖把目录分隔符展示成点号的推导规则。

### 11.2 项目结构

```
my_project/
├── xray.toml              # 项目清单（名字、版本、main）
├── src/
│   ├── main.xr            # 入口
│   ├── utils.xr
│   └── lib/
│       └── helper.xr
├── tests/
│   └── test_utils.xr
└── docs/
```

`xray.toml` 示例：

```toml
[package]
name = "acme/my_project"
version = "0.1.0"
main = "src/main.xr"
```

`[package]` 之前的顶层键 `overflow-checks` 可取 `"off"`、`"report"` 或 `"panic"`，决定这个项目的[溢出检查](#231-整数类型)。

**依赖其他包：未实现。** 编译器会读取 `[dependencies]`，但不使用其中的版本和 `path`；也没有命令下载、添加或发布包。目前只有 `xray.lock` 中写明的包可以导入（§11.3）。要使用另一个项目的代码，把它的一份副本放在本项目的根目录之下，按路径导入。

### 11.3 `import` 语法

`import` 声明**只能出现在模块顶层**。在函数体、方法体或其他嵌套块中使用 `import` 会在该关键字处报错。结构体、枚举和类的方法遵循同一规则。

<!-- xr-source:grammar 012-11-modules-grammar-01 -->
```ebnf
ImportStmt ::= 'import' ImportMembers 'from' ImportModule
            |  'import' ImportModule ('as' Identifier)?
ImportMembers ::= '{' ImportMember (',' ImportMember)* ','? '}'
ImportMember  ::= Identifier ('as' Identifier)?
ImportModule  ::= StringLiteral | Identifier ('/' Identifier)?
ModuleName    ::= Identifier
```
<!-- /xr-source -->

<!-- xr-source:example modules-import -->
```xray @fragment
// 1. stdlib：裸标识符；没有 `as` 时别名等于模块名
import time
import datetime
import http as httpClient

// 2. 第三方包：引号 + owner/name 形式
import "alice/utils"
import "bob/http_client" as client

// 3. 文件路径或目录路径：字符串字面量，可显式 alias，也可从路径尾段推导（不含 .xr 扩展名）
import "./modules/mod_a" as a
import "../utils/string_utils" as utils

// 4. 命名 import：成员可重命名；`from` 后可接字符串路径或裸模块名
import { readFile, writeFile as write } from io
import { publicFn } from "./modules/mod_a"
```
<!-- /xr-source -->

**不支持**：
- JavaScript 默认导入 `import name from "module"`。使用 `import "module" as name`、`import module` 或 `import { name } from module`。
- 动态导入 `import("module")`。所有导入必须是静态声明。

**解析算法**：由 specifier 的**形状**决定，四种形状互不重叠，与是否带引号无关。
1. **具名模块**：不含分隔符的名字，如 `import time` → 标准库模块。
2. **路径**：`"./xxx"` 与 `"../xxx"` 相对当前文件解析（自动补 `.xr` 扩展名或 `index.xr` 目录入口）。
3. **标准库源码子模块**：`"std/path/posix"`由显式标准库源码根解析；路径各段为ASCII标识符，必须精确命中文件，不补index、不允许父路径或顶层模块别名。身份包含标准库namespace与逻辑路径；普通项目或包同名文件没有标准库权限。该入口不代表Checked包或native缓存发布已完成。
4. **第三方包**：`"owner/name"`（`std/` 为标准库保留前缀）由 `xray.toml` 旁边的 `xray.lock` 解析。其中的 `[package.owner/name]` 写明准确的版本和包归档的 SHA-256 校验和；包本身位于用户主目录的 `.xray` 之下。没有对应的条目，或校验和不符，是编译错误。目前没有命令生成这个文件。

引号只是书写非标识符文本的手段，本身不表示任何含义——路径和包需要它，模块名不需要。
解析不到的 import 是编译错误。

**Specifier 校验**（编译错误）：
- 禁止包含 `.xr` 扩展名：`import "./a.xr"` → 错误
- 禁止末尾斜杠：`import "./a/"` → 错误
- 禁止显式 `index`：`import "./a/index"` → 错误
- 禁止绝对路径：`import "/etc/foo"` → 错误

### 11.4 `export` 与可见性

`export class` 允许别的文件使用该类。要让别的文件继承，还要写 `export open class`（§5.3）。重导出不改变继承范围。

`export` 可见性**只能出现在模块顶层声明上**。在方法体或其他嵌套块中使用 `export` 会在该关键字处报错。跨模块重导出仍是独立声明。

<!-- xr-source:grammar 012-11-modules-grammar-02 -->
```ebnf
Declaration ::= Attribute* Visibility? Modifier* DeclarationBody
Visibility ::= 'export'
ReexportDecl ::= 'export' '{' ExportSpec (',' ExportSpec)* '}' 'from' StringLiteral
              | 'export' '*' 'from' StringLiteral
ExportSpec ::= Identifier ('as' Identifier)?
```
<!-- /xr-source -->

<!-- xr-source:example modules-export -->
```xray @fragment
// 1. 声明自身携带 export 可见性
export fn helper() { return }
export class MyClass {
    value: i64
    init() { this.value = 1 }
}
export const VERSION = "1.0"

// 2. 重导出（带可选重命名）
export { getUser, getUserAge as getAge } from "./user"

// 3. 通配重导出（把另一个模块的全部 export 转出）
export * from "./product"
```
<!-- /xr-source -->

**限制**：
- 未标 `export` 的声明仅模块内可见（**私有**）。
- 同模块事后 `export { LocalName }` 已删除；在声明处写 `export`。
- `export var` 不被支持。可变绑定不能跨模块共享，使用 `export const` 代替。
- 模块的内部状态在不同模块中互不冲突，即使同名。
- 重导出与通配重导出常用于 `index.xr` 聚合子模块的公开 API。

### 11.5 命名约定

- 模块名 `snake_case`：`http_client.xr` / `string_utils.xr`。
- 公开符号 `camelCase` 或 `PascalCase`（类/接口）。
- 内部符号约定前缀 `_`：`_internal_helper`。

### 11.6 编译期模块图与循环依赖

xray 在编译期构建完整的**模块依赖图**（DAG）：

1. 从入口文件开始，递归解析所有 `import` 声明，构建依赖图。
2. 对依赖图进行拓扑排序，确定模块初始化顺序。
3. 如果检测到**循环依赖**（SCC 大小 > 1 或自环），产生编译错误。
4. 按拓扑序从叶子模块（无依赖）到入口模块依次初始化。被导入的模块只执行其模块状态的初始化表达式，不含其他可执行的顶层语句（§5.2.8）；入口文件最后执行其全部顶层语句。
5. 模块图只排定模块之间的顺序。同一模块内，初始化表达式按声明顺序执行。入口文件里先用后赋值在编译期报 `E0372`（§5.2.8）；库模块中较早的初始化表达式可以经函数调用读到本模块尚未初始化的值。这样的读取是程序缺陷，在读取处以 `E0505` panic（§8.2.1），不返回零值或旧值。

选择性导入（`import { foo } from "./m"`）在编译期解析为固定的模块索引和导出槽位，运行时为 O(1) 索引访问，不涉及字符串查找。

### 11.7 native 模块

没有用 C 编写的模块，也没有从 C 注册模块的接口。标准库的全部模块，包括 `time`、`http` 和 `os`，都用 Xray 编写。需要操作系统或运行时的地方，它们声明没有函数体的函数，用 `@native` 写明运行时中对应的实现。只有标准库可以写 `@native`；程序通过 `extern "C"` 块调用 C 函数（§5.2.9）。

这些模块和其他模块一样导入和使用：

<!-- xr-source:example modules-use -->
```xray @check
import time
var t = time.now()
time.sleep(100)
```
<!-- /xr-source -->


### 11.8 完整可运行示例

从标准库按需导入与命名空间导入：

<!-- xr-source:example 012-11-modules-example-004 -->
```xray @run
import { sha256 } from crypto
import math

fn main() {
    print(math.sqrt(144.0))   // 输出：12.0
    print(sha256("xray"))     // SHA-256 摘要
}

main()
```
```output
12.0
1a46e6a68c37e8f969bab5d6fe6ce7b4deda2a17d80e1a7142e9c005b108f608
```
<!-- /xr-source -->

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
```xray @check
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
```xray @check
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
```xray @check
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

---

## 13. 内置函数 (Built-in Functions)

> 实现参考：`src/hir/xhir_tree_infer_builtin.inc.c`（签名）、`src/xir/xcore_declarations.xr`（断言）、`stdlib/prelude/`（用 Xray 编写的函数）、`src/runtime/native/`（运行时操作）。

不需要 `import` 即可使用的全局函数和内置构造/静态函数。下列表格中的 `value` 表示“任意运行时值”，只是文档占位符，不是源码中的类型名。

### 13.1 I/O 与调试

| 函数 | 签名 | 说明 |
|--|--|--|
| `print` | `(...values) -> ()` | 输出到 stdout，追加恰好一个换行；多参以恰好一个空格分隔；`print()` 只输出换行。一次调用是一个不可分割的组：所有参数先从左到右各求值一次，再全部渲染，最后一次性写出 |
| `dump` | `(value, indent?) -> ()` | 结构化调试输出 |
| `len` | `(value) -> i64` | 查询实现 `Lengthable` 的 string、容器、Range、Slice 等长度；`JSON.Value` 不实现 `Lengthable` |

实现了 `Stringable` 的结构体和类使用与字符串插值相同的 `toString()`。各实参求值完成后才按顺序转换，转换不会再次求值。

### 13.2 类型转换

| 函数 | 签名 | 说明 |
|--|--|--|
| `x as T` | `numeric -> T` | 在 12 个 exact scalar 类型间做显式数值转换；`T` 必须是 `i8` / `i16` / `i32` / `i64` / `u8` / `u16` / `u32` / `u64` / `f32` / `f64` / `isize` / `usize` |
| `i64.parse(s)` | `(string) throws(NumberParseError) -> i64` | 严格解析十进制整数；失败抛出 `NumberParseError` |
| `i64.tryParse(s)` | `(string) -> i64?` | 严格解析十进制整数；失败返回 `null` |
| `f64.parse(s)` | `(string) throws(NumberParseError) -> f64` | 严格解析十进制浮点数；失败抛出 `NumberParseError` |
| `f64.tryParse(s)` | `(string) -> f64?` | 严格解析十进制浮点数；失败返回 `null` |
| `bool.parse(s)` | `(string) throws(NumberParseError) -> bool` | 严格解析布尔文本；失败抛出 `NumberParseError` |
| `bool.tryParse(s)` | `(string) -> bool?` | 严格解析布尔文本；失败返回 `null` |
| `string(x)` | `(value) -> string` | 转为字符串；`rune` 转为单 scalar 字符串 |
| `rune(n)` | `(i64) -> rune` | 从 i64 构造 Unicode scalar；负数、surrogate 或越界值触发范围 panic E0422 |
| `copy x` | `(position) -> logical copy` | 显式逻辑复制，源位置不变；普通值默认使用 COW，身份值复制引用，不可复制值拒绝。借用视图须按 §2.4 物化独立 owner `Array<T>`，不能复制借用权限 |

`i64.parse` / `i64.tryParse` / `f64.parse` / `f64.tryParse` 都解析整个字符串：允许首尾空白与前导符号，其余必须符合十进制文法；`f64` 额外接受小数部分和指数，整数与小数部分合计有一位数字即可（`.5` 与 `1.` 都能解析）。尾部残留、十六进制、`inf` / `nan` 以及越界整数都解析失败。`parse` 抛出 `NumberParseError`：文本不符合文法时是 `InvalidSyntax`，整数文法正确但超出 `i64` 范围时是 `OutOfRange`；`f64.parse` 只会抛出 `InvalidSyntax`。`tryParse` 对两种情况都返回 `null`。数值之间的转换只能写成显式 `as`，文本解析不经过数值 cast。

`bool.parse` / `bool.tryParse` 同样解析整个字符串：允许首尾的空格、制表符、换行与回车，区分大小写，只接受 `true` 与 `false`；其余文本（包括 `TRUE`、`1` 和空串）解析失败。布尔文本没有数值范围，因此不产生 `OutOfRange`。语言不提供 `bool(x)` 真值转换：判断真假写显式比较（`n != 0`、`len(s) != 0`、`x != null`、`flag ?? false`），文本转布尔只经过这两个解析函数。

`f64` 文本解析复用字面量的同一精确整数转换核，以 nearest / ties-to-even 一次舍入到 binary64；渐进下溢保留负零，合法十进制幅度溢出产生带符号无穷。文法仍拒绝 `inf` / `nan` 拼写，不依赖 libc、locale 或宿主浮点舍入环境。运行时文本的首尾 ASCII 空白与无下划线文法分别验证，字面量的数字间下划线规则不授予文本解析。

当前 XIR 的 `i64.tryParse`、`f64.tryParse` 与 `bool.tryParse` 由各自受治理的静态声明准入；普通 Source、显式 comptime、VM 与生成 C11 共享同一精确转换和 Nullable Value 构造。语法无效构造拥有式 None，成功构造拥有式 Some；两者都可能分配。分配、retain 或有限 work 失败保持真实失败身份，不折叠成 `null`，失败不发布部分输出。声明在词法遮蔽检查后绑定；方法拼写不自行授予 native 权限。`i64.parse`、`f64.parse` 与 `bool.parse` 是建立在对应 `tryParse` 之上的抛错函数，错误按普通调用的规则处理或声明；此项准入不代表其他数值转换或完整 JSON 已实现。

### 13.3 类型检查

| 函数 / 表达式 | 签名 | 说明 |
|---|---|---|
| `typeOf(x)` | `(value) -> Type` | 返回稳定 TypeId / `Type.xxx` 值 |
| `typeName(x)` | `(value) -> string` | 返回调试/日志用类型名字符串 |
| `typeName<T>()` | `() -> string` | 返回静态类型 `T` 的名称 |
| `x is T` | 表达式 | 运行时类型检查，分析器可做类型窄化 |

当前 XIR 值查询子集只准入未被词法或模块绑定遮蔽的 `typeName(value)`，实参是一个普通 READ 值并按普通语义求值一次。已准入标量、Atomic 使用共享类型名；Unit 为 `()`，裸 null 与括号 null 为 `null`。Array/callable 顶层返回 `Array`/`function`，具体名义类型显示声明名与闭合类型参数，参数中的 Array 显示元素类型。Nullable present 返回 element 的家族或名义名，none 返回 `null`。结果字符串进入接收 owner；名称上限 256 字节、递归上限 32 层，超限报告预算失败，不截断。

普通泛型 Array<T>/callable<T> 的家族名在定义处可得；T 自身、含开放参数的名义类型及 T? 的完整查询、Error existential 的具体动态 enum 名、`typeName<T>()` 与完整反射仍未接通。这是当前实现准入边界，保留上述合法语言形式；后续须在 Checked 上保留查询、特化并复验，不回到 AST 补造能力。查询不授予可见性、构造或约束权限。

全局只读环境值不是函数：`__file__`、`__dir__`。它们由真实文件/项目入口初始化。程序参数使用 `os.args()`（§16.5）。

<!-- xr-source:example builtin-typeOf-is -->
```xray @pending
var x = 42
print(typeOf(x) == Type.i64)    // true
print(typeName(x))              // "i64"
print(x is i64)                 // true
// typeOf(x) == "i64"           // compile error: use Type.i64 or typeName(x)
```
<!-- /xr-source -->

### 13.4 协程

协程启动和单任务等待是语法而不是全局函数：`go`、`await`。等待多个任务使用 `Task.all`、`Task.first`、`Task.firstSuccess`、`Task.timeout` 库函数，让出与取消检查使用 `Task.yieldNow()`、`Task.checkpoint()`、`Task.isCancelled()`（§10.3、§10.4、§10.10）。休眠使用 `time.sleep(ms)`。

### 13.5 程序不变式

| 函数 | 签名 | 说明 |
|---|---|---|
| `assert(cond, msg?)` | `(cond: bool, msg: string = "") -> ()` | 条件为 false 时触发致命 panic（`E0445`） |

条件和消息按源序各求值一次，成功时也求值消息。显式 null、可空字符串及非字符串均非法。诊断按已求值的消息字节与长度呈现，不截断内嵌的零字节。错误码、位置与前缀由诊断层提供。测试预期见 §12.3。

### 13.6 容器构造与静态函数

| 函数 | 说明 |
|--|--|
| `Array()` / `Array(n)` / `Array(n, value)` | 创建空数组、指定长度的数组（元素取其类型的默认值，见 §5.1.1）或填充值数组 |
| `Array.from(iterable)` | 从 string / Array / Set / Map 创建数组 |
| `Array.range(start, end)` | 创建闭区间整数数组 `[start, ..., end]` |
| `Array.withCapacity(n)` | 创建 length=0、capacity=n 的数组 |
| `Map()` | 创建空 Map |
| `Map.from(entries)` | 从 `[key, value]` pair 数组创建 Map |
| `Map.from(keys, values)` | 从键数组和值数组创建 Map |
| `Set()` / `Set(array)` | 创建空 Set 或从数组创建 Set |
| `Set.from(iterable)` | 从 string / Array / Set 创建 Set |
| `Set.range(start, end)` | 创建闭区间整数 Set |

JSON 使用 `JSON.parse<T>` / `JSON.parseObject` / `JSON.value` / `JSON.stringify`；DateTime 使用 `datetime` 模块工厂函数。

### 13.7 取出旧值

| 函数 | 签名 | 说明 |
|---|---|---|
| `exchange(ref place, next)` | `<T>(place: ref T, next: move T) -> T` | 把 `next` 放进 `place`，返回原来的值 |

`place` 是 `ref` 参数能接受的任何位置（§5.2.4）：`var`、字段、元素或借来的名字。`place` 始终有合法的值，旧值归调用者。`move` 只能取走整个变量（`E0397`），要取走字段或元素里的值用 `exchange`。它不提供线程同步。程序自己声明的 `exchange` 优先。

<!-- xr-source:example builtin-exchange -->
```xray @run
class Log {
    private lines: Array<string> = []
    add(line: string) { this.lines.push(line) }
    take() -> Array<string> { return exchange(ref this.lines, []) }
}

const log = Log()
log.add("start")
log.add("stop")
print(log.take(), log.take())

var name: string? = "old"
print(exchange(ref name, null), name == null)
```
```output
["start", "stop"] []
old true
```
<!-- /xr-source -->

---

## 14. 内置类型方法 (Built-in Type Methods)

> 实现参考：`stdlib/types/*.xr`（运行时提供的方法）、`stdlib/prelude/*.xr`（用 Xray 编写的方法）。
> MCP knowledge 取自由这些声明生成的 API inventory，不独立维护内置类型方法签名。

本节按主题汇总每种内置类型的方法、签名和行为。

### 14.1 `i64` 方法

| 方法 | 签名 | 说明 |
|--|--|--|
| `abs()` | `() -> i64` | 绝对值 |
| `toString()` | `() -> string` | 十进制字符串 |
| `toHex()` | `() -> string` | 十六进制字符串 |
| `max(other)` / `min(other)` | `(i64) -> i64` | 双值最值 |
| `checkedAdd(other)` / `checkedSub(other)` / `checkedMul(other)` | `(Self) -> Self?` | 溢出返回 `null` |
| `saturatingAdd(other)` / `saturatingSub(other)` / `saturatingMul(other)` | `(Self) -> Self` | 溢出饱和到该类型的边界 |
| `wrappingAdd(other)` / `wrappingSub(other)` / `wrappingMul(other)` | `(Self) -> Self` | 显式二补码环绕 |
| `overflowingAdd(other)` / `overflowingSub(other)` / `overflowingMul(other)` | `(Self) -> (Self, bool)` | 环绕后的值，以及是否溢出 |
| `popcount()` | `() -> i64` | 二补码位表示中置位的个数 |
| `leadingZeros()` / `trailingZeros()` | `() -> i64` | 前导/后缀零比特数（`0` 返回 `64`） |
| `byteswap()` | `() -> Self` | 反转字节序 |
| `rotateLeft(n)` / `rotateRight(n)` | `(i64) -> Self` | 循环移位（`n` 按模 64） |

表中的 `Self` 是接收者的类型。这些方法适用于 `i8`..`i64` 和 `u8`..`u64`，参数必须与接收者同型，需要时先写 `as`。

`abs()` 遵循整数环绕语义：`(-9223372036854775807 - 1).abs()` 返回自身。`toHex()` 对负数使用带符号前缀，例如 `-0x8000000000000000`。位运算与溢出谓词在 VM 与 AOT 中具有相同语义。

### 14.2 `f64` 方法

| 方法 | 签名 | 说明 |
|--|--|--|
| `toString()` | `() -> string` | 字符串化 |
| `toFixed(decimals)` | `(i64) -> string` | 固定小数位数的字符串 |

<!-- xr-source:example float-fixed-decimals -->
```xray @run
const price = 2.5
print(price.toFixed(2), price.toFixed(0))    // 2.50 3
print("${(-0.125).toFixed(2)}")              // -0.13
print(1.005.toFixed(2))                      // 1.00
```
```output
2.50 3
-0.13
1.00
```
<!-- /xr-source -->

`toFixed(decimals)` 写出全部整数位和恰好 `decimals` 位小数，从不使用指数。`decimals` 为 `0` 时不写小数点。舍入按值的精确大小进行：`1.005` 实际存储的值略小于它，所以得到 `1.00`。正好在两个结果中间时远离零取整，与 `math.round` 相同。负数和负零保留负号，即使各位都是零，例如 `(-0.001).toFixed(2)` 是 `-0.00`。NaN 和无穷大的文本与 `toString()` 相同。`decimals` 必须在 `0` 到 `100` 之间，否则以 `E0445` panic。

这些方法也适用于 `f32`。`toFixed` 先把 `f32` 无损转换为 `f64`，再按上面的规则写出。

数值类型之间用 `as` 转换。取整、平方根、乘方和 NaN 判断由 `math` 模块提供（见 §15.7）。

### 14.4 `bool` 方法

| 方法 | 签名 | 说明 |
|--|--|--|
| `toString()` | `() -> string` | 返回 `"true"` 或 `"false"` |

### 14.4.1 `rune` 方法

| 方法 | 签名 | 说明 |
|--|--|--|
| `toString()` | `() -> string` | 返回单 Unicode scalar 字符串 |
| `toUInt32()` | `() -> u32` | 返回 Unicode scalar code point |
| `isLetter()` | `() -> bool` | 是否属于 Unicode 字母类别 `L` |
| `isNumber()` | `() -> bool` | 是否属于 Unicode 数字类别 `N`（`Nd`、`Nl`、`No`） |
| `isAlphanumeric()` | `() -> bool` | 是否属于 `L` 或 `N` |
| `isWhitespace()` | `() -> bool` | 是否为空白字符 |

前三个分类方法按 Unicode 17.0.0 的 `General_Category` 判断单个码点。例如，`'7'`（`Nd`）、`'Ⅰ'`（`Nl`）和 `'²'`（`No`）的 `isNumber()` 和 `isAlphanumeric()` 均为 `true`。组合标记和符号均不属于 `L` 或 `N`。这些方法不改变数值字面量的词法规则，`Ⅰ` 和 `²` 不能用作十进制数位。

`rune` 是独立原始类型，不继承整数方法；需要码点时显式使用 `toUInt32()`。 `toUInt32()`／`i64(c)` 返回完整码点，不失败、不分配、不挂起；`toString()`／`string(c)` 产生拥有式 UTF-8，U+0000 保留长度为 1 的 NUL 字节。

### 14.5 `string` 方法

| 成员 | 类型 / 说明 |
|--|--|
| `len(s)` | O(1) Unicode scalar 数量 |
| `bytes()` / `copyBytes()` | 借用的 `Slice<u8>` / 独立的 `Array<u8>` |
| `runes()` | `Iterator<rune>`；裸 `for (r in s)` 使用相同语义 |
| `string.fromRune(r)` | 从一个 Unicode scalar 构造字符串 |
| `string.fromUtf8(bytes)` | 复制并严格验证 `Slice<u8>`；非法 UTF-8 抛 `Utf8Error.InvalidUtf8` |
| `string.fromUtf8Lossy(bytes)` | 复制 `Slice<u8>`，非法序列替换为 U+FFFD |
| `contains(by)` | 是否包含子串或匹配 |
| `count(by)` | 不重叠的出现次数 |
| `indexOf(s, start?)` / `lastIndexOf(s)` | 返回 rune ordinal，没有时为 `null` |
| `slice(start, end?)` | 按 rune ordinal 取得独立 string；须满足 `0 <= start <= end <= len(receiver)`，省略 end 使用 receiver 的长度；非法范围 panic E0433，消息为 `string slice range is invalid` |
| `sliceBytes(start, end)` | 按 byte offset 切片；边界非法时抛 `StringSliceError.InvalidByteRange` |
| `split(by, limit?)` | 以 `by` 为分隔的各段，类型为 `Array<string>`；保留首尾与连续空项 |
| `replace(by, with)` / `replaceAll(by, with)` | 替换首个 / 全部不重叠出现后的独立 string；没有时内容不变 |
| `find(by, offset?)` / `findAll(by, limit?)` / `matchWhole(by)` | 只接受 `Regex`，见 §14.14 |
| `trim()` / `trimStart()` / `trimEnd()` | 去掉两端 / 开头 / 末尾的空白字符 |
| `toLower()` / `toUpper()` | 按 Unicode 规则转换大小写，不使用 locale |
| `padStart(length, padding?)` / `padEnd(length, padding?)` | 在开头 / 末尾重复 `padding`（默认一个空格），直到有 `length` 个字符；已经够长或 `padding` 为空时返回原内容 |
| `reversed()` | 按 rune 反转 |
| `translate(table)` | 把每个字符换成 `table` 中对应的 string；`table` 的类型是 `Map<rune, string>`，其中没有的字符保持不变 |
| `repeat(n)` | 重复；`n <= 0` 时为空串 |
| `startsWith(s)` / `endsWith(s)` | 前缀/后缀判断 |
| `toString()` | 返回自身 |

`len(s)` 读取已验证 UTF-8 的 Unicode scalar 计数并返回 i64，空串为 0，内嵌 NUL 计为一个 scalar。查询本身不分配；实参按普通表达式只求值一次，仍保留其求值、初始化和持有失败。`==`/`!=` 接受两个 string，按完整字节长度和内容比较，不依赖对象身份，不做大小写折叠或 Unicode 归一化；组合字符与预组合字符可以不相等。左右操作数按从左到右的值快照语义求值。普通无约束泛型不能借此获得字符串或 Lengthable 能力。

`contains`、`startsWith`、`endsWith` 以 string 查询时返回 bool，按完整 UTF-8 字节查询，不做大小写折叠或 Unicode 归一化，NUL 不终止匹配。空模式对任意字符串返回 true，非空模式对空字符串返回 false。接收者先求值并取得值快照，再求值模式，各一次；实参求值期间修改原变量不改变快照。查询本身不分配、不修改或转移输入，不引入挂起或语言异常；操作数求值及持有仍可失败。普通泛型必须在定义处具备相应能力。

`indexOf(search, start?)` 的 start 是 rune 序号，省略为 0，合法范围为 `0..len(receiver)`（含两端）；负数或超界触发 bounds panic，不截断。查询返回从 start 开始的首个匹配的 rune 序号，未命中为 `null`，空模式返回 start。`lastIndexOf(search)` 返回最后匹配的 rune 序号，未命中为 `null`，空模式返回 `len(receiver)`。匹配按完整 UTF-8 字节，不归一化；rune 是 Unicode scalar，不是 grapheme。接收者、模式、start 按该顺序各求值一次并保留值快照。查询自身无分配、不挂起、不改变所有权；实参求值/持有失败照常传播。Unicode 坐标转换可能扫描前缀；连续查询不承诺恒定时间。

`contains`、`count`、`split`、`replace` 和 `replaceAll` 的 `by` 可以是 string，也可以是 `Regex`；是 string 时按文本原样查找。`by` 是 `Regex` 时，`replace` 和 `replaceAll` 的 `with` 还可以是 `fn(Regex.Match) -> string`，对每个匹配调用一次，返回值就是替换内容。`with` 是 string 时原样写入，其中没有特殊字符。实参的静态类型决定做哪一种查找；类型是联合时须先用 `is` 收窄，否则报 `E0352`。

<!-- xr-source:example string-search-by-regex -->
```xray @run
print("a,b;c".split(","))                        // ["a", "b;c"]
print("a,b;c".split(re"[,;]", limit: 2))         // ["a", "b;c"]
print("3 + 4".replaceAll(re"\d", (m) => "<" + m.text() + ">"))  // <3> + <4>
```
```output
["a", "b;c"]
["a", "b;c"]
<3> + <4>
```
<!-- /xr-source -->

`limit` 是段数的上限，最后一段是余下的全部文本；`null` 表示不限，`0` 或负数得到空数组。空的 `by` 是程序错误：`count`、`split`、`replace`、`replaceAll` 以 E0445 panic。拼接已有的各段使用 `Array<string>` 的 `join(separator?)`。

string 的 `<`、`<=`、`>`、`>=` 比较完整显式长度的 UTF-8 无符号字节字典序；嵌入 NUL 参与比较，相同前缀后较短字符串较小。不使用 locale、归一化或 grapheme 排序。

string 不支持整数下标或 slice operator；显式使用 `s.runes().nth(i)`、`s.bytes()[i]` 或 `s.slice(start, end)`。字符串拼接使用 `+`。

### 14.6 `Array<u8>`

`Array<u8>` 是可直接使用的 `Array` 具体化，构造由 `Array<u8>(n)` / `Array<u8>(n, fill)` 等内置路径处理。它的 `toString()` 与所有 Array 一样返回容器格式；文本解码必须显式使用 `string.fromUtf8(bytes[:])` 或 `string.fromUtf8Lossy(bytes[:])`。它没有单独的类型声明；工具不要把它当成另一套与 Array 同构的独立 API。

### 14.6.1 字节中的整数

`Array<u8>`、`Slice<u8>` 和 `MutSlice<u8>` 可以直接读写多字节整数。方法名依次写明动作、符号（`U` 无符号，`I` 有符号）、位宽（16、32、64）和字节序：`LE` 从最低字节开始，`BE` 从最高字节开始。每种动作因此有 12 个方法，下表以 `U32BE` 为例。

| 方法 | 接收者 | 说明 |
|---|---|---|
| `readU32BE(pos: i64) -> u32` | `Array<u8>`、`Slice<u8>`、`MutSlice<u8>` | 读出从 `pos` 开始的整数 |
| `writeU32BE(pos: i64, value: u32)` | `Array<u8>`、`MutSlice<u8>` | 覆盖从 `pos` 开始的字节，长度不变 |
| `pushU32BE(value: u32)` | `Array<u8>` | 在末尾追加整数的各个字节 |

`value` 的类型就是方法名写明的类型，不从其他整数隐式转换：写 `length as u16`。`pos` 不要求对齐，负数也不从末尾计数。整数必须完整落在范围内，即 `0 <= pos` 且 `pos` 加字节数不超过 `len`，否则以 `E0430` panic；写入会在改动任何字节之前 panic。元素不是 `u8` 的数组和视图没有这些方法（`E0380`）。单个字节直接用下标读写。

<!-- xr-source:example integers-in-bytes -->
```xray @run
fn packet(id: u16, body: Array<u8>) -> Array<u8> {
    var out: Array<u8> = []
    out.pushU16BE(id)
    out.pushU32BE(0)                          // 长度稍后填入
    for (byte in body) { out.push(byte) }
    out.writeU32BE(2, len(body) as u32)
    return out
}

const bytes = packet(0x0102, [7, 8, 9])
const header: Slice<u8> = bytes[:6]
print(bytes)                                  // [1, 2, 0, 0, 0, 3, 7, 8, 9]
print(header.readU16BE(0), header.readU32BE(2))  // 258 3
```
```output
[1, 2, 0, 0, 0, 3, 7, 8, 9]
258 3
```
<!-- /xr-source -->

### 14.7 `Array<T>` 方法

`Array<T>` 是可增长值类型，T 必须可复制且可保存。普通赋值、保存参数、索引读和返回遵循逻辑副本语义；共享 backing 不授予修改其他副本的权限。容器存储本身不要求 T 可比较、可哈希或可字符串化，相关方法另按各自合同准入。

首个拥有式数组执行子集冻结以下接口：`len(array: Array<T>) -> i64`、只读 `get(index: i64) -> T`、`ref set(index: i64, value: move T) -> ()`、`ref push(value: move T) -> ()`，以及数组字面量和 §3.4/§3.11 的索引表达式。`set` 方法返回 unit；索引赋值不产生值。len 自身不分配；读取/复制可能遇到持有计数限制；构造和写入可能因预算、分配或持有限制失败。set 和 push 都可能因 COW 分离而迁移元素存储。

只读 get 与索引读取按 §3.0 E2 借用 Array，直到取出元素；index 中的代码不得改动或改绑它（`E0382`）。ref set/push 则先绑定根 place 一次，全部实参求值完成后才对 binding 的当前值建立独占访问，执行边界检查、分离、写入和回写。实参改绑同一 root 时，操作作用于新值；set 按新长度检查。`a.push(a[0])` 合法，元素结果必须在 push 前独立持有。失败不发布部分数组或改变提交前的逻辑值；已经完成的实参副作用和改绑不回滚。

普通 read 参数不能成为这些 ref 方法的可写 receiver；pop 删除元素，不消费整个 Array。下表的 ref 是声明模式，dot-call 仍写 `a.push(x)`。

<!-- xr-source:example array-ref-current-binding -->
```xray @run
var a: Array<string> = ["old"]
fn replaceForPush() -> string {
    print("arg")
    a = ["new"]
    return "tail"
}
a.push(replaceForPush())
print(a[0], a[1])           // 依次输出 arg、new tail
```
```output
arg
new tail
```
<!-- /xr-source -->

<!-- xr-source:example array-push-own-element -->
```xray @run
var a: Array<string> = ["head"]
a.push(a[0])
print(a[0], a[1])           // head head
```
```output
head head
```
<!-- /xr-source -->

把一个值放进容器的方法接管这个值：`push`、`unshift`、`set`，`Map.set` 的键和值，`Set.add`，以及通道的三种发送（§10）。`xs.push(move row)` 交出已有的值，此后 `row` 在重新赋值前不能再用（`E0396`）；`xs.push(copy row)` 存入另一份，`row` 照常可用；直接给出新得到的值，例如字面量或调用结果，不需要写什么。已有的容器两者都不写时报错，规则见 §5.2.4。

<!-- xr-source:example array-push-move -->
```xray @run
fn collect() -> Array<Array<i64>> {
    var rows: Array<Array<i64>> = []
    var row = [1, 2]
    rows.push(copy row)         // rows 得到另一份
    row.push(3)
    rows.push(move row)         // rows 得到这一份，row 不能再用
    row = [4]                   // 重新赋值后可用
    rows.push(move row)
    return rows
}

print(collect())
```
```output
[[1, 2], [1, 2, 3], [4]]
```
<!-- /xr-source -->

同源 Array 清单除 iterator、entriesIterator、ptr 和 mutPtr 外都已准入。无参数的 `sort()` 接受满足 `Comparable` 的元素，也接受 `bool` 和 `rune`。数字按数值升序排列，NaN 排在所有数之后，所有 NaN 同序，正负零同序。`false` 在 `true` 前，字符串按 UTF-8 字节字典序排列，`rune` 按码点排列。元组和派生类型逐成员应用上述次序。手写次序使用 `operator <`。

`sort(compareFn)` 可以为元素指定次序。`compareFn(a, b)` 返回 `bool`，当且仅当 `a` 应排在 `b` 前时为 `true`。两种排序在满足严格次序时都稳定，同序元素保持输入顺序。回调应使用 `<` 或 `>`。使用 `<=` 能通过类型检查，但可能交换同序元素。若有 NaN，直接用浮点 `<` 比较无法建立有效次序，结果不确定，应使用无参数的 `sort()`。

<!-- xr-source:example array-comparison -->
```xray @run
const nan = 0.0 / 0.0
var samples = [nan, -0.0, 1.0]
samples.sort()
print(nan == nan, samples.contains(nan), samples.indexOf(nan))
const readings = {"first": nan, "last": -0.0}
print(readings.containsValue(nan), readings.containsValue(0.0))

var scores = [2, 5, 3]
scores.sort((a, b) => a > b)
print(scores[0], scores[1], scores[2])
```
```output
false true 2
true true
5 3 2
```
<!-- /xr-source -->

toString 复用现役 Array 容器显示。操作身份来自 `stdlib/types/array.xr` 的同源结构化声明，用本语言写成的成员来自 `stdlib/prelude/array.xr`、`stdlib/prelude/array_order.xr` 和 `stdlib/prelude/array_search.xr`，名字只用于查找。准入是编译和执行边界，完整安全、资源与性能资格仍须各批实际证据。

这些 READ 回调/查询从求值 receiver 起借用它，直到调用返回，再按源码顺序各求实参一次；实参和回调都不得改动被借用的 Array（`E0382`），需要边遍历边改时先把它存进 `const`；reduce 的顺序为 receiver、callback、initial。reduce 把累积值交给回调：回调第一个形参声明为 `move U`，就地修改并返回它不产生复制；函数字面量没有写模式时沿用这个约定，具名函数须写出 `move`。map/filter/forEach 按递增索引执行，可接受声明允许的省略尾 index 回调；find/findIndex/every/some 按单元素 bool 回调短路。空 reduce 返回 initial，空 every 为 true，空 some/contains 为 false，无匹配 find 为 none、findIndex/indexOf 为 -1。`contains` 和 `indexOf` 在定义处要求 `T: Equal`，按 §9.2 的同值关系查找；join 本片只支持 string/bool/rune/已准入数值，separator 默认为空字符串并保留 UTF-8/NUL 字节。ref clear 使用既有可写 place 与写回合同，复制值保持独立。回调继续使用普通间接调用的 throw/panic/suspend/取消与所有权管线，不能从未来实例补足约束。本段冻结操作合同，完整回归、安全、OOM 与物理释放资格以实际批次证据为准。

下一声明片冻结 `ref unshift(value: move T)`（接管一个精确的 T，返回 unit）和 `ref reverse() -> Array<T>`（零参数，拥有式结果）；冻结不表示已准入或验证。两者只要求 Array 原有的可复制、可保存能力，不额外要求 Equal、Compare 或 ToString；普通泛型在定义处检查，不从未来实例补权限。receiver 必须是可写逻辑 place，root/path 的选择器只求一次；unshift 实参成功后读取 binding 的当前 Array，实参的已完成副作用不回滚。负整数 T 是普通元素，不是长度参数。

两方法先准备独立拥有式候选，reverse 取反向排列，unshift 将输入置于原元素之前；空 reverse 返回空 Array，空 unshift 得到单元素 Array。元素复制在 class 身份处停止。reverse 的结果拥有关系在最终单次回写前准备完成，发布后结果与 receiver 是独立逻辑副本；方法准备或发布失败、发布前取消不改变提交前的逻辑值，临时拥有关系正常释放。方法发布后的后续语句、整个函数的结果交接失败或取消遵循普通调用规则，不撤销已完成的方法副作用；内部循环不新增语言挂起点或用户回调。私有候选构造可能重选 backing 容量，不能声称保持旧容量；capacity/withCapacity/reserve 的公开增长与分离保证仍在该声明族准入时另冻。

冻结 `ref pop() -> T?` 与 `ref shift() -> T?`：零显式、可选、默认、variadic及方法类型参数，分别移除尾／头元素，receiver不被消费。空数组返回外层None且不发布Array写入；非空取得精确T的独立拥有式逻辑副本，再包一层Some。T本身Nullable时不展平：Array<i64?>删除null得到Some(None):i64??，删除7得到Some(Some(7)):i64??，空数组才得到None:i64??。不增加Some/None源码构造语法或Equal/Compare/ToString/NotNullable要求；普通泛型定义处检查，Checked特化后复验。

receiver须为已有权限的可写逻辑place；root/path选择器只求值一次，路径完成后读取绑定当前Array，已完成路径副作用不回滚。const/read Array值参数、临时Array、不可访问或const字段拒绝；read class handle的可变Array字段沿用既有class身份与字段权限。非空先准备完整拥有式Nullable结果及私有Array候选（pop保前n−1项，shift保后n−1项原序），再只向真实place发布一次。复制在class或同步身份处停止，结果不借backing内部地址。所有可失败的方法结果持有／cell读取在发布前完成；准备／发布失败和发布前取消保全提交前逻辑值、别名及身份，正常释放临时拥有关系。发布后的普通父表达式、函数结果交接失败或取消不撤销方法副作用。内部循环不增加语言挂起点或用户回调；空路径无元素读取／发布，但不承诺零分配或免于准入、持有及预算失败。

pop/shift资格为allocation=may_heap、failures=allocation,retain,limit、ownership=owned，无callback效应。候选可重选backing容量，不保证旧capacity；capacity/withCapacity/reserve的公开增长／分离保证仍属其声明族另冻，与reverse/unshift一致。合同冻结不等于新操作已经通过实施验收。

冻结声明族 `ref resize(length: i64, fill: T) -> Array<T>`，两个必需READ实参按length、fill各一次，无默认／可选／variadic／方法类型参数，length精确i64、fill精确T。只要求原可复制／可保存能力，不加Equal/Compare/ToString/NotNullable；普通泛型定义处检查并在Checked特化后复验。receiver为有权限的可写逻辑place，选择器仅一次，全部实参成功后读binding当前Array，已完成副作用不回滚；const/read Array值参数、临时值及无权字段拒绝，read class handle可变字段沿既有权限。

n≥0保前min(oldLength,n)项，增长项为fill逻辑副本，结果长度n；返回拥有式Array与发布receiver为独立逻辑副本，旧alias保旧值，复制在class／同步身份处停止且保Nullable层。n=0返回拥有空Array，同长度不承诺零分配或backing不变。n<0在两个实参后经现有NUMERIC_RANGE/E0422 panic拒绝且无发布；不可表示尺寸及有限额度沿现有LIMIT／预算拒绝。候选允许重选容量，capacity/withCapacity/reserve观察保证另冻。

完整候选、结果cell读取和可失败持有先于唯一PLACE_WRITE；准备／发布失败及提交前取消保当前root／alias／identity并清临时owner，发布后父表达式／返回交接失败或取消不回滚方法副作用。内部无用户回调／语言挂起／跨挂起loan，外部量子取消按真实提交点；qualification=allocation:may_heap,failures:allocation,retain,limit,ownership:owned。resize现已准入，当前同源准入清单；独立VM/native／两mixed固定预期、所有准入元素类、真实故障／三轴／逃逸结果与两域物理释放均须保留。

只读声明族 `entries() -> Array<(i64, T)>` 现已准入：零显式／可选／默认／variadic／方法类型参数，receiver 表达式仅一次，形成拥有式 Array 逻辑快照 A。结果是独立拥有的 Array，长度 L 与快照一致，按递增 i64 索引产生 [(0,A[0]),...,(L-1,A[L-1])]；空数组返回拥有空 Array。每个 T 字段是普通拥有式逻辑副本，保内联值及 Nullable 层，复制在 class／同步身份处停止。不消费或改写 receiver，无 PLACE_WRITE；结果元素替换不改变源 Array 或旧别名，但同身份对象的修改仍按身份语义可见。只要求 Array 已有可复制／可保存能力，不额外要求 Equal、Compare、ToString、Sendable 或授予反射／构造权限；普通泛型定义处检查，Checked 特化后复验，const/read 参数与临时 Array 按 READ 权限合法。

entries 的 qualification 为 allocation=may_heap、failures=allocation,retain,limit、ownership=owned，没有用户 callback／新增语言挂起／跨挂起 loan；receiver 表达式原有效应不变。完整结果在交接前准备，复制／持有／预算失败或取消清理未完成的 Tuple/元素/Array，不发布部分结果也不修改源值；已完成 receiver 副作用不回滚。空路径不承诺零分配／零retain、原 capacity 或底层地址。外逃结果按普通 owner 寿命保活到最后 drop。entries 已实施并准入，当前同源准入清单；iterator()/entriesIterator()/用户迭代器／generator 须分别取得完整合同与资格，不能由这个物化 Array 结果推断。

冻结容量声明族：只读属性 `capacity: i64`、`static withCapacity(capacity: i64) -> Array<T>`、`ref reserve(capacity: i64) -> Array<T>`。静态构造与reserve各有一个必需精确i64的READ实参，无可选、默认、variadic或方法类型参数；T只须满足既有Array可复制、可保存约束，不要求Default、Equal、Compare、ToString或Sendable。普通泛型定义处检查，Checked特化后复验；只有实际治理Array身份取得这些内建操作，词法影子、同名用户声明和描述查询不能扩大构造、可见性或写权限。

capacity自身只读已认证Array的header、不分配，返回 `0≤len≤capacity≤INT64_MAX` 的容量；receiver求值、地点解析与必要持有按普通规则传播失败并消耗有限work，const/read与临时Array可读。withCapacity(n)在n实参仅一次求值后构造拥有式空Array，len=0且capacity≥n，不构造任何T或默认元素。reserve(n)的n是总容量绝对下界，不是追加数量：选择逻辑root/path仅一次，求n仅一次，再读取实参完成后的当前Array，准备len不变、元素及次序不变、capacity≥max(oldCapacity,n)的完整拥有候选与返回owner，最后仅一次授权PLACE_WRITE。n≤oldCapacity也不承诺零分配、零持有或物理不分离；const/read值receiver、临时值、无权字段不可调用reserve。

普通Array复制保复制当时的容量及全部逻辑值；reserve的返回和发布receiver为独立逻辑副本，旧alias保旧容量/内容。普通set/push、跨域或nested路径的COW分离不得降低操作前的容量；len增长仍保持len≤capacity。reverse/unshift/pop/shift/resize/clear/entries/fill/concat各自已冻结的候选容量选择规则不因此改成保容量。复制仍在class/同步身份边界停止，Nullable、嵌套值及NUL字节保持。闲置容量不是已初始化元素，不遍历、retain或析构未初始化slot；零尺寸的已准入T也使用有限i64逻辑容量，不返回usize最大值，不开放新的普通泛型Unit或资源域。

withCapacity/reserve的n<0在全部实参后以现有NUMERIC_RANGE/E0422拒绝；真实不可表示尺寸与有限live/requested/work不足沿LIMIT/预算失败，不clamp、不溢出相乘或加法。所有实际heap请求包括realloc按完整请求预收费，OOM保累计费用，重试不补额。准备/发布失败及提交前取消保全当前root/alias/元素身份并清临时owner；已完成实参副作用或发布后父表达式失败不回滚。内部无用户callback、新语言挂起或跨挂起loan，真实量子取消及费用照常。capacity内核qualification=allocation:no_heap,failures:limit,ownership:owned；withCapacity/reserve为allocation:may_heap,failures:allocation,retain,limit,ownership:owned，不承诺精确容量、底层地址或复杂度。三个成员已取得结构化操作准入；完整故障、安全及性能资格仍以实际批次证据为准。

冻结只读声明族 `concat(...arrays: Array<T>) -> Array<T>`：一个可为空的尾部variadic参数、无可选/默认参数或方法类型参数，每个显式实参精确为接收者的Array<T>，参数模式READ。receiver表达式先且仅一次求值，然后从左到右每个实参仅一次求值；它们都按 §3.0 E2 借用到调用返回，后面的实参不得改动前面的（`E0382`）。全部实参成功后构造结果，顺序为receiver全部元素，随后各实参数组全部元素；零实参也返回独立拥有的逻辑副本。允许const/read receiver与临时Array，只要求已有Array可复制/可保存能力，不增加Equal、Compare、ToString、Sendable或反射/构造权限。普通泛型定义处检查，Checked特化后复验。

concat不消费或回写receiver/实参，不产生PLACE_WRITE；完整结果构造并持有成功后才交给调用者。结果及输入可独立修改，嵌套值和Nullable各层保持，复制在class/同步身份处停止，String保留NUL与准确字节。更早receiver/实参/持有失败保优先级，已完成的参数副作用不回滚；结果准备失败/取消清理所有临时owner而不发布部分返回值。内部没有用户callback、新增语言挂起或跨挂起loan；参数本身的效应仍走普通管线。有限尺寸/费用沿现有LIMIT/预算失败，不先作可能溢出的长度和。qualification=allocation:may_heap,failures:allocation,retain,limit,ownership:owned，不承诺capacity/地址/零分配或复杂度；完整Source/VM/native/mixed、故障/三轴/取消/逃逸和物理释放资格尚未完成。

冻结声明族 `ref fill(value: T, start: i64 = 0, end: i64? = null) -> Array<T>`，value 是一个必需普通READ实参，start/end 是按声明顺序省略的两个尾部可选实参；没有方法类型参数、variadic或额外隐式约束。显式实参按value、start、end各一次，receiver的可写place选择器先求值且仅一次；全部显式实参成功后读取该binding当前Array及长度L。省略start取0，省略end或给出null取此时L，不能在实参之前抓取长度。const/read Array值、临时Array或无权/const字段拒绝，read class handle的可变字段沿既有身份与字段权限。只要求Array原有可复制/可保存能力；普通泛型在定义处检查，Checked特化后复验，描述查询不授予额外调用、可见性或构造权限。

fill使用严格半开区间 `[start,end)`，必须 `0≤start≤end≤L`；不使用负索引归一化或clamp，不能继承Array切片的范围政策。合法空区间含 `[0,0)` 和 `[L,L)`，保全部元素；L=0时默认区间合法。非法负值、反序或越界在全部显式实参之后、任何填充候选或root发布之前，经真实NUMERIC_RANGE/E0422 panic拒绝。沿现有E0422 detail `{code=422,reserved=0,index=0,length=0}` 与消息，不伪造bounds、ASSERT或故意坏GET；更早已实际发生的选择器、求值、读取、持有或预算失败保持其原优先级，既有副作用不回滚。

合法时保持长度L，区间内各元素为value的普通拥有式逻辑副本，其余元素原序保留。返回拥有式Array<T>与发布receiver为独立逻辑值，旧alias保旧值；复制在class/同步身份边界停止，保所有Nullable层、String NUL和其它已准入元素类别。不承诺底层地址、capacity、零分配、零retain或线性复杂度；容量观察与reserve合同另冻。完整私有候选、拥有返回和可失败持有先于唯一PLACE_WRITE，准备/发布失败及提交前取消保全发布前root/alias/identity并清临时owner；发布后父表达式或结果交接失败/取消不回滚已提交方法副作用。内部无用户callback、语言yield/await或跨挂起loan，原真实量子取消与费用仍生效。qualification为allocation=may_heap、failures=allocation,retain,limit、ownership=owned。

| 成员 | 类型/说明 |
|--|--|
| `len(arr)` | `i64` 全局查询 |
| `capacity` / `arr[i]` / `arr[i] = v` | 只读容量查询、只读索引与可写 place 赋值；get 为只读，set 为 ref |
| `ref push(x)` / `ref pop()` | 尾部增删 |
| `ref shift()` / `ref unshift(x)` | 头部增删 |
| `concat(...arrays)` | 只读 receiver，产生拼接结果 |
| `indexOf(x)` / `contains(x)` | 只读查询 |
| `join(sep?)` | 只读 receiver，拼接为字符串 |
| `ref swap(i, j)` | 交换两个元素 |
| `ref reverse()` / `ref sort(cmp?)` | 修改 receiver 的排列；`sort` 稳定 |
| `map(fn)` / `filter(fn)` / `reduce(fn, init)` | 只读借用；map/filter 的元素回调可带 index，reduce 为 `fn(move U, T) -> U` |
| `forEach(fn)` / `find(fn)` / `findIndex(fn)` / `every(fn)` / `some(fn)` | 只读借用；forEach 可带 index，其余为 `fn(T)->bool` 的短路查询 |
| `ref fill(v, start?, end?)` / `ref clear()` | 填充或清空 |
| `ref reserve(capacity)` / `ref resize(length, fill)` | 容量与长度管理 |
| `ptr()` / `mutPtr()` | 返回借用的合同须另冻；mutPtr 不能以普通只读 receiver 授予可写访问 |
| `toString()` | 只读 receiver，容器字符串表示 |
| `entries()` | 只读快照，独立拥有 Array<(i64,T)>；现已准入 |
| `iterator()` / `entriesIterator()` | 只读 receiver；结果类型、所有权与迭代协议在准入前另冻 |

Array for-in 的集合表达式求值一次并持有拥有式逻辑值快照。源绑定的元素替换、追加或重绑不改变本次序列；获取元素形成拥有式值副本。复制在 class 身份处停止，修改被引用对象仍可被其它同身份引用观察。每轮绑定不可变，空数组执行零次 body，continue 先清理本轮再前进一次；挂起保留快照与索引，取消释放所有拥有关系。普通泛型的 `Array<T>` 可按定义处已知形状遍历，任意 `T` 不因某实例恰为 Array 获得迭代权限。iterator 方法族、其它集合和借用视图的准入分别验证，不能以快照遍历替代它们。

Array 没有 `slice()` / `splice()` / `flat()` / `copyWithin()` 方法。`arr[start:end]` 产生借用的 `Slice<T>`，必须有显式目标类型并遵守 §2.4.2 的借用规则；需要独立数据时使用 `copy arr[start:end]`。

`Array.swap(i, j)` 在同一数组内交换两个实际元素，先完成索引检查，再执行交换。任一索引越界时以 E0430 结束程序，此时数组未变。它不建立两个可能重叠的 `ref` 实参。

### 14.8 `Map<K, V>` 方法

| 成员 | 类型/说明 |
|--|--|
| `len(m)` | `i64` 全局查询 |
| `m[k]` / `m[k] = v` | 下标读写 |
| `get(k)` / `set(k, v)` | `get` 在缺失时返回 `null`；`set` 写入 |
| `containsKey(k)` / `containsValue(v)` / `delete(k)` / `clear()` | 查询与删除 |
| `keys()` / `values()` / `entries()` | 返回键、值、键值对 |
| `forEach(fn)` | 按插入序调用精确 `fn(K,V)->()` |
| `iterator()` / `entriesIterator()` | 迭代协议 |

**Map 字面量**：`{"k1": v1, "k2": v2}`，空 `{}` 需要类型上下文。键为表达式；重复显式键与展开规则见 §3.10。

`m[k]` 要求键存在；缺失键触发运行时错误 `E0431`。需要可选读取时使用 `m.get(k)`。

`containsValue(value)` 是 READ 查询，receiver 后 value 各求值一次；value 按精确 V 检查。本方法单独要求定义处 V: Equal，不要求其他 Map 操作具有该条件。按 §9.2 的同值关系查找，包括递归比较复合值，NaN 与 NaN 相同，正负零相同。空 Map 也不能绕过类型条件。结果为 bool，不消费输入；分配、保留或有限资源失败保留输入且不发布结果。

`forEach(callback)` 是 READ 操作，返回 `()`。从求值 receiver 起借用它到调用返回，再求 callback 一次，callback 不得改动这个 Map（`E0382`）；空 Map 也求 callback，但不调用。回调必须精确接受两个 READ 参数 K、V 并返回 Unit，不接受额外 index 或省略参数，不额外要求 V:Equal/Compare/Sendable。按插入顺序逐项复制参数后进行普通间接调用，不会提前复制整批 entry。class 和同步身份仍按普通身份语义共享。参数复制失败、throw、panic、挂起及取消沿普通 Call 管线处理，已经发生的实参和回调副作用不撤销，后续项不继续执行。泛型定义处的 Hashable 与普通调用效果义务保持。

`keys()`、`values()` 和 `entries()` 是零参数 READ 查询，分别返回独立拥有的 `Array<K>`、`Array<V>` 和 `Array<(K,V)>`，保持插入顺序。覆盖已有键保留位置；删除后重新插入位于末尾。receiver 只求值一次；空 Map 返回拥有式空 Array。修改结果或其 COW 副本不改写 Map，后续 Map 修改也不改写既有结果。每个元素及元组字段按普通拥有式逻辑复制，复制在 class／同步身份处停止；身份对象的修改仍按身份语义共享可见。结果可在源容器、Instance 和 Program 释放后继续存活。查询不消费 receiver、不要求 REF，也不额外要求 V 具有 Equal、Compare 或 Sendable；分配、保留或有限资源失败不发布部分结果。

### 14.9 `Set<T>` 方法

| 成员 | 类型/说明 |
|--|--|
| `len(set)` | `i64` 全局查询 |
| `add(x)` / `contains(x)` / `delete(x)` | 插入、查询、删除 |
| `clear()` | 清空 |
| `values()` | 返回 `Array<T>` |
| `toArray()` | 返回独立拥有的 `Array<T>` |
| `union(other)` / `intersection(other)` | 并集与交集，返回 `Set<T>` |
| `difference(other)` / `symmetricDifference(other)` | 差集与对称差集，返回 `Set<T>` |
| `isSubset(other)` / `isSuperset(other)` | 包含关系，返回 `bool`，相等时也成立 |
| `forEach(fn)` | 按插入序调用精确 `fn(T)->()` |
| `iterator()` | 迭代协议 |

**Set 构造**：`Set([1, 2, 3])`；空集合写 `Set<T>()`，或在类型上下文中写 `Set()`。

`values()` 以同样的零参数 READ 和拥有式快照规则返回 `Array<T>`，按首次插入顺序排列；重复添加不改变位置，删除后重新添加位于末尾。

`forEach(callback)` 采用 Map 的 READ 借用、一次 callback 求值和普通调用失败/挂起规则，按插入顺序调用精确的 `fn(T)->()`。不接受 index 或省略参数；每项在调用前取得普通拥有式副本，空 Set 不调用 callback。T 的定义处 Hashable 义务保持，不新增 Equal/Compare/Sendable 条件。

`toArray()` 使用与 `values()` 相同的拥有式快照规则。四种集合运算和两种包含关系均以零消费的 READ receiver 和普通 `other: Set<T>` 实参执行，要求相同的精确 T，使用 §9.2 键等价关系，按 receiver 后 other 各一次的顺序求值。并集先保留左侧顺序，再追加仅右侧存在的元素；交集和差集保留左侧中符合条件元素的顺序；对称差集先放仅左侧存在的元素，再放仅右侧存在的元素，各自保持原顺序。结果是独立拥有的 Set；两个输入、旧别名和已返回结果的后续修改不相互改写。空集是任意同型集合的子集；子集/超集包含相等情形。失败保留输入且不发布部分结果，不消费或要求 REF，不添加 Equal/Compare/Sendable 约束；T 已有 Hashable 义务保持。

### 14.10 `Sender<T>` 与 `Receiver<T>` 方法

见 §10.5 的完整操作表、超时、断开和显式关闭规则。发送端提供 `send`、`trySend`、`sendTimeout`；接收端提供 `recv`、`recvOr`、`tryRecv`、`recvTimeout`。两端都有幂等的 `close()`、提示性的 `isClosed()` 和 `capacity` 属性。

`Receiver<i64?>` 可以区分实际收到的 `Recv.Value { value: null }` 和 `Recv.Closed`。

### 14.11 `JSON` 命名空间

`JSON` 是 prelude 命名空间，不是可声明变量的值类型，也不需要 `import json`。schema-less JSON 使用 `JSON.Value`；确定为 object 的动态 JSON 使用 `JSON.Object`。`JSON.Object` 是 `Map<string, JSON.Value>` 的纯别名，因此枚举、动态下标、增删字段和 `len` 都直接使用 §14.8 的 Map API。

`JSON.Value` 是 `null | bool | i64 | f64 | string | Array<JSON.Value> | JSON.Object` 的递归边界值。它没有 dot、下标、迭代或 `len` 魔法：先用 typed decode 提交 schema，用 `asObject` / `asArray` 显式解包，或用 path API 访问任意深度。

| 静态函数 | 说明 |
|--|--|
| `JSON.parse<T: JSON.Decodable>(text, unknown?, maxDepth?)` | 直接按 `T` 构造 typed value，失败抛 `JSON.ParseError`。未知字段默认 `Reject`，可显式传 `JSON.UnknownFields.Ignore`。被读取的对象里重复的成员名抛 `DuplicateField`，被忽略的值里不查重名。整份文本验证通过后才运行构造器和字段的缺省值；先读对象给出的字段，再按声明次序求缺省值 |
| `JSON.parseObject(text, maxDepth?)` / `JSON.parseValue(text, maxDepth?)` | 分别直接构造对象根或任意 JSON 根，失败时抛出 `JSON.ParseError` |
| `JSON.parseWithRest<T>(text, nestedUnknownFields?, maxDepth?)` | 构造已知字段 `value: T`，并将顶层未知字段保留在 `rest: JSON.Object`，失败时抛出 `JSON.ParseError` |
| `JSON.decode<T>(value, unknown?)` / `JSON.decodeObject<T>(object, unknown?)` | 从已有 schema-less 值尝试构造 `T`，失败返回 `null` |
| `JSON.value<T>(value)` | 显式把可编码的复合值物化为 `JSON.Value` |
| `JSON.stringify<T: JSON.Encodable>(value, indent?)` | 序列化可编码值，`indent` 必须是非空 `i64`。有限浮点数的文本与 `string(value)` 相同，例如 `10.0`、`1e+16`。任意层的非有限数值抛出 `JSON.EncodeError.NonFiniteNumber` |
| `JSON.isValid(text)` | 严格校验完整 JSON 文档 |
| `JSON.kindOf(value)` / `JSON.isNull/isBool/isInt/isFloat/isString/isArray/isObject(value)` | 查询 JSON arm |
| `JSON.asObject(value)` / `JSON.asArray(value)` | 返回共享底层存储的可空 object/array 视图，不复制 |
| `JSON.get<T>(root, path)` / `JSON.require<T>(root, path)` | 按 `JSON.Path` 读取并解码。`get` 失败时返回 `null`。`require` 在路径无法到达节点时抛 `JSON.PathError.NotFound`，在节点存在但无法解码为 `T` 时抛 `JSON.PathError.TypeMismatch` |
| `JSON.containsPath(root, path)` | 判断完整路径是否存在 |
| `JSON.set(root, path, value, createParents?)` / `JSON.remove(root, path)` | 就地修改或删除 `root` 中的路径。`root` 是类型为 `JSON.Value` 或 `JSON.Object` 的 `var`，或它的字段、元素，实参不写 `ref`。父节点缺失、`set` 的索引越界或路径为空时抛 `JSON.PathError.NotFound`，路径上的节点不是该段所需的对象或数组时抛 `JSON.PathError.TypeMismatch`。末段对象键缺失或数组索引越界时 `remove` 返回 `false` |
| `JSON.merge(parts)` | 将 `JSON.WithRest<T>` 的 typed 部分和顶层 rest 重新组成 `JSON.Object` |

四个读取文本的函数最多允许 `maxDepth` 层数组和对象嵌套，默认 128，标量不占一层。读到第一个超出的 `[` 或 `{` 就停下，抛 `JSON.ParseError.MaxDepthExceeded`；只有它前面的语法错误先报。读 `JSON.Value` 不受栈的限制，`maxDepth` 可以取任意大。目标类型包含自己时，读取按层递归，取很大的 `maxDepth` 需要足够的栈。`JSON.isValid` 只看语法，不限层数。

显式解码为 `i64` 时，有效数字须为整数词形，含小数点或指数时抛 `JSON.ParseError.TypeMismatch`。显式解码为 `f64` 时，所有合法 JSON 数字词形均按 binary64 最近值舍入，中点取偶数，下溢到零时保留符号。超出目标范围时抛 `JSON.ParseError.OutOfRange`。

`JSON.decode`、`JSON.decodeObject`、`JSON.get` 和 `JSON.require` 读的是值，不是文本。按 `f64` 或 `f32` 读时，也接受该类型能精确表示的整数，例如 `17` 和 `9007199254740992` 可读成 `f64`；其他整数，例如 `9007199254740993`，算类型不符。浮点数不会读成整数。数组、映射和字段里的值同样处理。`as` 转换仍然只看值是哪一种。

`JSON.Path` 是 `Array<string | i64>`：string segment 是完整 object key，i64 segment 是 array index。`["user", "profile", "name"]` 表示深层字段；`"user.profile"` 只是一个含点号的 key，不会解析成三段。动态 object key 也可直接使用 `JSON.Object` 的 Map 下标和方法。

<!-- xr-source:example json-boundary-and-path -->
```xray @check
struct Request { action: string; userId: i64 }
var body = "{\"action\":\"create\",\"userId\":7}"

var request = try! JSON.parse<Request>(body)       // 未知字段默认拒绝
var payload = try! JSON.parseObject(body)     // JSON.Object，即 Map
payload["traceId"] = "req-42"               // 标量隐式 widening

var path: JSON.Path = ["user", "profile", "name"]
var name = JSON.get<string>(payload, path)
try! JSON.set(payload, path, "Ada", true)
```
<!-- /xr-source -->

JSON 标量 `null`、`bool`、`i64`、`f64`、`string` 可在有明确 `JSON.Value` 目标时隐式 widening；struct、数组和其他复合值仍通过 `JSON.value(...)` 显式编码。`{"name": "alice"}` 是 Map 字面量；在 `JSON.Object` 上下文中，键为 string，值按现有标量规则进入 JSON.Value。固定字段的类型化解码目标使用 struct。

### 14.12 `Range<T>`

`a..b` 是半开区间 `[a, b)`，`a..=b` 是闭区间 `[a, b]`；两种范围都可用于表达式、`for-in` 和 `match` 范围模式。`T` 是八种定宽整数之一，两端如何决定它见 §3.9。

也可调用 `Range<T>(start: T, end: T, inclusive: bool)`；三个参数都必填，没有默认值或步长参数。`inclusive` 为 `false` 时是半开区间，为 `true` 时是闭区间；步长总是 1。`start`、`end` 公开只读；起点大于终点时仍为空范围。

| 成员 | 说明 |
|--|--|
| `start` / `end` | 起点与声明的终点 |
| `contains(x)` | 按半开或闭区间语义判断 `x` 是否在范围内 |
| `toArray()` | 按迭代顺序生成独立的 `Array<T>` |
| `toString()` | 返回 `a..b` 或 `a..=b` 形式的字符串 |
| `iterator()` | 迭代协议；惰性产出与 `toArray()` 相同的元素序列 |
| `count()` / `len(range)` | 返回范围中的元素数量 |

计数结果为 `i64`；若数学上的元素数量超过 `i64` 上限，返回 `MAX_I64`（`9223372036854775807`），不发生整数回绕。

<!-- xr-source:example range-members -->
```xray @run
var pages = 1..=3
print(pages.start)          // 1
print(pages.end)            // 3
print(pages.contains(3))    // true
print(len(pages))           // 3
print(pages.toArray())      // [1, 2, 3]

var empty = 5..5
print(len(empty))           // 0
```
```output
1
3
true
3
[1, 2, 3]
0
```
<!-- /xr-source -->

### 14.13 `DateTime`

通过 `import datetime` 获得工厂函数：`now`、`utc`、`create`、`createUTC`、`fromTimestamp`、`fromTimestampMs`、`parse`、`offset`。`DateTime` 不是 prelude 类型；需要类型名时使用 `import { DateTime } from datetime`。

| 成员 | 类型/说明 |
|--|--|
| `year` / `month` / `day` | 日期分量属性 |
| `hour` / `minute` / `second` / `millisecond` | 时间分量属性 |
| `weekday` / `yearday` / `timestamp` | 派生属性 |
| `toString()` / `format(pattern?)` / `toISOString()` | 格式化 |
| `add(amount, unit)` / `diff(other, unit?)` | 日期运算 |
| `toUTC()` / `toLocal()` | 时区转换 |
| `isBefore(other)` / `isAfter(other)` / `a == b` | 按时间戳和毫秒比较 |
| `isLeapYear()` / `daysInMonth()` | 日历查询 |

### 14.14 `Regex`

`Regex` 是编译好的模式，不需要导入。模式写在源码里时用字面量 `re"..."`（§1.6.7），由编译器检查；运行时才知道的模式用 `Regex(pattern, flags?)` 构造，模式或标志有错时抛出 `RegexError`。`Regex` 不可变，任务之间可以共享；`pattern`、`flags` 是构造时的文本。`Regex.escape(text)` 返回只匹配 `text` 本身的模式。标志是字母：`i` 忽略大小写，`m` 让 `^`、`$` 匹配每一行，`s` 让点号匹配换行，`U` 交换带 `?` 与不带 `?` 的量词。

匹配用 string 的方法，接收者是被搜索的文本：

| 方法 | 说明 |
|--|--|
| `text.contains(by)` | 是否有匹配 |
| `text.count(by)` | 匹配的个数 |
| `text.find(by, offset?)` | 从字节位置 `offset` 起的首个匹配，类型为 `Regex.Match?` |
| `text.matchWhole(by)` | 覆盖整段文本的匹配，类型为 `Regex.Match?` |
| `text.findAll(by, limit?)` | 从左到右互不重叠的所有匹配，类型为 `Array<Regex.Match>` |
| `text.replace(by, with)` / `text.replaceAll(by, with)` | 替换首个匹配 / 所有匹配 |
| `text.split(by, limit?)` | 以匹配为分隔的各段；空匹配不分隔 |

`limit` 是结果个数的上限，`null` 表示不限。替换内容要用到分组时，`with` 传函数：

<!-- xr-source:example regex-replace-groups -->
```xray @run
const day = re"(\d+)-(\d+)"
print("12-25".replace(day, (m) => m.group(2)! + "/" + m.group(1)!))  // 25/12
```
```output
25/12
```
<!-- /xr-source -->

`Regex.Match` 有字段 `start`、`end`，是被搜索文本中的字节位置；`text()` 返回匹配的文本，`group(index)` 返回分组的文本，没有参与匹配的分组和模式中不存在的分组为 `null`，`groupCount()` 返回分组个数。

`RegexError.Pattern` 有字段 `message` 和 `position`，后者是出错处在模式中的字节位置；`RegexError.Flag` 的字段 `flag` 是不认识的那个标志。

起点最靠左的匹配优先；起点相同时，按书写顺序取第一个能成功的备选分支，因此 `a|ab` 在 `"ab"` 中匹配 `a`。

### 14.15 构建字符串

循环中可用 `result += part` 逐段追加。追加只更新目标变量的值，先前保存的字符串副本保持不变。已有 `Array<string>` 时，可用 `parts.join("")` 直接拼接各段，或用 `parts.join(separator)` 在相邻片段间插入分隔符。

`StringBuilder` 是普通标识符。用户可以声明同名类，其构造和格式化遵循普通类规则。没有可见声明时，`StringBuilder()` 按未解析名称处理。

### 14.17 `Task<T, E>` 与 enum 值

`Task<T, E>` 提供三个 `ref` 方法，调用者须有可变的 Task 绑定：`cancel()` 幂等请求取消；`poll()` 返回 `TaskResult<T, E>?`；`awaitResult()` 返回 `TaskResult<T, E>`。`poll()` 只读取经过认证的终态快照，不驱动调度或执行子任务，未完成时返回 `null`。`awaitResult()` 可挂起等待终态，将子任务的业务错误作为结果值报告而不重抛 E；等待者自身的取消、引擎或协议失败及 fatal 继续走各自独立通道。

`TaskResult<T, E>` 的三种终态为 `Success(T)`、`Error(E)`、`Cancelled`，括号表示载荷类型。逻辑类型参数 T、E 保持真实声明边界；Error 变体的规范执行载体是 `Error`，擦除不扩大 E 的上界，E 为 `Never` 时不能构造该变体，错误 union 也不因此取得普通值布局。

`await task` 成功时返回 T，并按声明传播 `E`；被等待的任务以 `Cancelled` 结束时，等待方自身进入取消展开（§10.3）；panic 保持独立通道。Task 保留完整拥有式终态，重复观察取得独立逻辑快照，值复制在 class 与同步身份边界停止，不使用 `await (move task)`，也不依引用计数选择单次 take。enum 值提供冷路径属性 `name`、`ordinal` 与方法 `toString()`。

### 14.18 线程与同步 handle

`Thread<T>` 是 prelude handle 类型，公开 `done` 属性与 `join()` 方法。导入 `sys` 后，用 `sys.Thread.spawn(body)` 启动 OS 线程；与 `go` 相同，body 是无参数的函数值或一次直接调用，只能捕获任务可以捕获的值。body 在自己的线程上运行到结束：不得挂起，也不得抛出错误；它与任务一样继承启动处的 `ContextKey` 绑定。`join()` 阻塞而不挂起，因此 `defer` 与不得挂起的代码都可以 join；它返回 body 结果的副本，并且可以重复调用。body 里的 panic 结束整个进程（§8.2.1），`join()` 不会返回。Thread 不能被 await，也没有 detach：程序结束时会等待所有线程。`CountdownLatch`、`EventCount`、`Semaphore` 等类型从 `sync` 模块导入；`Logger` 从 `log` 模块导入；连接与监听器类型从 `net` 模块导入。

### 14.19 `Atomic<T>` 方法

`Atomic<T>` 包装 `i64`、`f64` 或 `bool`，提供无锁原子操作。句柄以 `const` 命名；受审计原子方法提供同步内部修改。

| 方法 | 签名 | 说明 |
|--|--|--|
| `load(ord?)` | `(Ordering?) -> T` | 原子读取当前值 |
| `store(val, ord?)` | `(T, Ordering?) -> ()` | 原子写入 |
| `add(val, ord?)` | `(T, Ordering?) -> ()` | 原子加 |
| `sub(val, ord?)` | `(T, Ordering?) -> ()` | 原子减 |
| `fetchAdd(val, ord?)` | `(T, Ordering?) -> T` | 原子加并返回旧值 |
| `fetchSub(val, ord?)` | `(T, Ordering?) -> T` | 原子减并返回旧值 |
| `swap(val, ord?)` | `(T, Ordering?) -> T` | 原子交换，返回旧值 |
| `compareExchange(expected, desired, ord?)` | `(T, T, Ordering?) -> (T, bool)` | CAS，返回 `(旧值, 是否成功)` |
| `toggle(ord?)` | `(Ordering?) -> bool` | 原子取反（仅 bool），返回旧值 |
| `toString()` | `() -> string` | 返回当前值的字符串表示 |

`ord?` 参数接受 `Ordering` 枚举，默认 `Ordering.SeqCst`。详见 §10.9。

整族约束与操作准入按 §9.2/§10.9：类型声明要求 `T: AtomicValue`，数字四方法分别要求方法 `where T: AtomicNumber`，toggle 要求 `where T: AtomicBoolean`，其他方法不因这些附加条件缩小 AtomicValue 域。load/store 不接受非法内存序；compareExchange 返回拥有式真 Tuple，副作用前完成全部结果资源准备；f64 位型/CAS 与软件 RMW、i64 环绕和一次快照 toString 均沿 §10.9。当前 `stdlib/types/atomic.xr` 的无约束声明及固定 i64 指令仍待完整原子迁移，不代表本冻结合同已实现。

---

## 15. 标准库概览 (Standard Library)

> 实现参考：`stdlib/defs/*.def`、纯 Xray `stdlib/<module>/<module>.xr` export、`stdlib/types/*.xr` native type 声明，以及合并这些来源的 `scripts/gen_api_inventory.py`。
> MCP knowledge 和 API inventory 使用 source-derived inventory。
> 详见 [附录 D stdlib 模块索引](#d-stdlib-模块索引)。

> **真实 stdlib 模块清单**（26 个，源码：`stdlib/<module>/*.xr`）：
>
> `base64`、`cluster`、`compress`、`crypto`、`csv`、`datetime`、`encoding`、`http`、`inbox`、`io`、`log`、`math`、`mem`、`net`、`os`、`parallel`、`path`、`runtime`、`sync`、`sys`、`time`、`toml`、`url`、`ws`、`xml`、`yaml`。
>
> 无需显式导入的 prelude 名称包括 `Array`、`Atomic`、`OsBarrier`、`Channel`、`OsCondvar`、`TestFailure`、`JSON`（含 `JSON.Value` / `JSON.Object`）、`Map`、`OsMutex`、`OsOnce`、`Path`、`Range`、`Regex`、`OsRwLock`、`Set`、`Thread`。`Array<u8>` 是 `Array` 的具体化；`DateTime`、`Logger`、`NetConn`、`NetListener` 等模块类型需要从对应模块导入。详见 §1.5.6 / §2.2。

### 15.1 文件 IO 与系统

| 模块 | 主题 | 关键 API |
|--|--|--|
| `io` | 文件 IO + 文件系统 | `readFile` `writeFile` `lines` `readLines` `readFileBytes` `writeFileBytes` `exists` `mkdir` `mkdirp` `remove` `readDir` `stat` `readStdin` `File` `BufReader` `BufWriter` `IoError` |
| `path` | 路径操作 | `Path`（方法 `join` `parent` `name` `stem` `extension` `normalize` `relativeTo` `resolve` `isAbsolute` `hasRoot` `hash` `toString`）；`separator` `isSeparator` `splitList` `joinList` |
| `os` | 操作系统接口、环境与子进程 | `platform()` `arch()` `eol` `args()` `argsBytes()` `env()` `envBytes()` `environment()` `setEnv()` `unsetEnv()` `exit()` `pid()` `parentPid()` `cwd()` `homeDir()` `tempDir()` `hostname()` `username()` `cpuCount()` `run()` `runShell()` `start()` `startDetached()` `pipe()` `kill()` |

> xray **没有**独立的 `fs` 模块，文件系统操作在 `io` 中；进程参数、环境变量和子进程在 `os` 中（见 §16.5）；改变工作目录使用 `io.chdir`。
> `os.platform()` / `os.arch()` 报告程序的目标平台；`os.eol` 和 `path.separator()` 由平台派生。

#### 15.1.1 文件操作的失败

`io` 的操作失败时抛出 `io.IoError`，不用返回值表示失败。`IoError` 的变体有 `NotFound`、`PermissionDenied`、`IsDirectory`、`NotDirectory`、`InvalidUtf8`，以及覆盖其余原因的 `Failed`。每个变体都带被拒绝的路径；`Failed` 另有操作名和可读的原因。`io.describe(e)` 给出一行说明。`os.chdir` 使用同一错误类型。

只有 `exists`、`isFile`、`isDir`、`isSymlink` 以 bool 回答，查询不到时为 `false`。

- `File.open(path, mode)` 的模式为 `Read`、`Truncate` 或 `Append`，默认 `Read`。`read(maxBytes)` 返回至多 `maxBytes` 个字节，空数组表示到达末尾。`write` 写完全部字节才返回。
- `File` 声明为 `move struct`（§5.4.3）：一个打开的文件只有一个持有者，借给别的函数用时直接传入。读取期间不能在同一次调用中把这个文件交给另一个形参或借给它改写。`File.close(move file)` 关闭它，并在最后一部分没有写成功时抛出错误；之后原名字不能再用。直接丢弃的文件也会关闭，但不报告错误，所以写过的文件应当显式关闭。关闭 `File.stdin()`、`File.stdout()`、`File.stderr()` 得到的文件不会关闭进程的标准流。
- `BufReader` 与 `BufWriter` 接管文件：`BufReader(move file)`。它们的 `close()` 关闭文件，可重复调用。
- `BufReader(file).readLine()` 在末尾返回 `null`，行尾的 `\n` 或 `\r\n` 不属于行内容。不是合法 UTF-8 的行抛出 `InvalidUtf8`。
- `io.lines(path)` 返回 `Iterator<string, io.IoError>`。首次推进迭代器时才打开文件。每次按 `readLine()` 的规则读一行，保留空行。文件末尾的换行不额外产生一行。打开或读取失败时，迭代抛出带路径的 `IoError`。读完或丢弃迭代器会关闭文件。需要全部行时用 `io.readLines(path)`。
- `BufWriter(file, capacity)` 的字节在 `flush()` 或 `close()` 之后才全部交给文件。写入失败后，后续操作抛出同一错误。没有 `flush` 或 `close` 就丢弃的缓冲不会写出。
- `copyFile` 在源打开之后才触碰目标，权限位随内容一起复制。源不可读，或源和目标是同一个文件时，目标不变；复制中途失败时，目标可能只写入了一部分。
- `stat` 返回 `FileStat`，其中时间以毫秒计，从 1970-01-01 起算；`mode` 为 12 个权限位。
- `print` 与 `io.writeStdout` 写入同一条 stdout，先后次序与调用次序一致。

### 15.2 网络

| 模块 | 主题 | 关键 API |
|--|--|--|
| `net` | TCP / UDP / TLS socket + DNS | `listen` `dial` `accept` `readInto` `readBytes` `writeBytes` `copy` `copyBidirectional` `setDeadline` `lastError` `lookup` `TlsClientContext` `TlsServerContext` `NetConn` `NetListener` |
| `http` | HTTP / HTTPS 客户端 + 服务端 + HTTP/2 | `request` `h2Request` `listen` `router` `routeHandler` `requestText` `responseText` `parseResponseText` |
| `ws` | WebSocket | `connect` `serve` `send` `recv` `recvTimeout` `close` `parseFrame` `parseUrl` `parseUpgradeRequest` `clientHandshakeRequest` |
| `url` | URL 解析、查询参数与百分号编码 | `Url` `QueryParams` `encode` `encodeForm` `decode` `decodeForm` `decodeLossy` `decodeFormLossy` |

> DNS 查询通过 `net.lookup(host)` 完成；没有独立的 `dns` 模块。

#### 15.2.1 TCP 数据路径

`net` 的 TCP API 明确区分三类数据路径：

- `read(conn)` / `write(conn, data)`：消息型路径，把 payload 暴露为 Xray `string`，适合协议解析、文本处理和需要检查内容的逻辑。
- `readInto(conn, bytes, maxlen?)` / `writeBytes(conn, bytes)`：可复用 `Array<u8>` buffer 路径，适合二进制协议热路径，避免为每个包创建临时字符串。
- `net.copy(src, dst)` / `copyBidirectional(a, b)`：流式 native 路径，payload 保持在可复用 C buffer 中，适合 proxy、relay、`net.copy(conn, conn)` echo 和其他不需要语言层查看每个字节的高吞吐场景。

设计原则：raw stream 不应为了“经过语言层”而创建临时字符串；只有业务逻辑需要看数据时才使用字符串 API。

TCP 等待操作使用协程友好的 netpoll 路径。`setReadDeadline(conn, deadline)`、`setWriteDeadline(conn, deadline)`、`setDeadline(conn, deadline)` 和 `setAcceptDeadline(listener, deadline)` 接受 `time.monotonic()` 毫秒 deadline；超时后操作按自身返回形态返回 `null` 或 `-1`，并通过 `lastError(handle)` / `lastErrno(handle)` 暴露诊断原因。同一连接同时最多有一个读和一个写，TLS 连接同时只有一个操作；多出的操作立即返回同样的失败形态，`lastError` 为 `Invalid`，不影响正在进行的操作。

`shutdownRead(conn)`、`shutdownWrite(conn)` 和 `shutdown(conn)` 暴露 TCP 半关闭语义。通用 proxy/relay 应优先使用 `copyBidirectional(a, b)`，它会在单向 EOF 后半关闭对端写侧，并返回两个方向的字节统计。

`dial` 和 `sendTo` 的时限从查询域名开始算，超时抛出 `NetError.Timeout`。查询域名的任务挂起等待，取消立即生效；同时进行的查询最多 64 个，其余排队。

TLS 客户端连接统一使用 `dial(host, port, DialOptions(timeoutMs, true, alpnProtocols))`；需要自定义 CA、客户端证书或 STARTTLS 时使用 `TlsClientContext`。`TlsServerContext` 接受按服务端优先级排列的 ALPN 列表，`negotiatedProtocol(conn)` 返回双方协商的协议或 `null`。ALPN 只配置协商能力，是否接受选中结果仍由 HTTP/2、WebSocket 等协议模块决定。TLS read/write/copy 与 plain TCP 共享同一套 deadline、错误诊断和 typed handle 生命周期语义。

WebSocket 握手以首个 `CRLFCRLF` 结束。16 KiB 的握手头上限包含该分隔符。`ws.connect` 和 `ws.serve` 将同一次读取中分隔符之后的字节留给 `WsConn.recv`。这些字节可以是半帧、完整帧或多帧，仍须经过掩码、帧格式和消息大小检查。

自行完成升级时，可通过 `WsConn` 的末参数 `initialBytes` 传入已经读到的帧字节。该参数是 `Array<u8>`，默认为空数组。连接按原顺序先处理这些字节，再按需读取传输流。构造后修改调用方的数组不会改变连接的读缓冲区。

### 15.3 数据格式

| 模块 | 主题 |
|--|--|
| `yaml` | YAML，见 §15.17 |
| `toml` | TOML，见 §15.16 |
| `xml` | XML，见 §15.18 |
| `csv` | CSV |
| `base64` | Base64 编/解 |
| `encoding` | hex / UTF-8 等通用编码（不含 Base64，base64 在自身模块） |

> JSON 编解码**不在**单独的 `json` 模块；通过 prelude `JSON` 命名空间的 `JSON.parse<T>(s)` / `JSON.parseObject(s)` / `JSON.value(v)` / `JSON.stringify(v)` 使用（无需 import；见 §14.11）。

### 15.4 加密与哈希

| 模块 | 关键 API |
|--|--|
| `crypto` | `md5` `sha1` `sha256` `sha512` `hmac` `encrypt` `decrypt` `randomBytes` `timingSafeEqual` `uuid` |

> stdlib **没有**独立的 `random` 模块；如需伪随机数请使用 `crypto` 模块的随机源或 `math` 模块的工具函数。

### 15.5 压缩

| 模块 | 关键 API |
|--|--|
| `compress` | `gzip` / `gunzip`、`deflate` / `inflate` 等 |

### 15.6 时间

| 模块 | 关键 API |
|--|--|
| `time` | `Duration` `DurationError` `Instant` `now()` `monotonic()` `micros()` `nanos()` `cpuNanos()` `localOffset(at)` `sleep(ms)` `sleepUntil(at)` `sleepMicros(us)` |
| `datetime` | `DateTime` 及 `now()` `utc()` `create()` `createUTC()` `fromTimestamp()` `parse()` 等工厂（详见 §14.13） |

`Duration` 无需导入，表示有符号的时长（字面量见 §1.6.3）。只读字段 `nanos: i64` 给出纳秒数。构造函数是私有的。数字乘单位即可得到时长，例如 `n * 1ms`。

时长可比较、排序、相加、相减和取负。时长实现 `Hashable`，纳秒数相同的时长散列值相同。乘 `i64` 或 `f64` 时两种顺序都可以，浮点倍乘舍入到最近的纳秒，正好一半取远离零的一侧，乘 NaN 引发 panic。时长除以 `i64` 得到向零取整的时长，除数为零引发 panic。超出时长范围的结果停在相应端点。两个时长相除得到 `f64`，例如 `1500ms / 1s` 是 `1.5`。

`toString()` 给出等值的字面量。零写成 `0s`，整小时或整分钟分别用 `h`、`min`，其余取绝对值至少为 1 的最大单位（从秒到纳秒），去掉小数末尾的零。`Duration.parse(text)` 接受字面量写法和可选的前导负号，不接受下划线。无效输入抛出 `time.DurationError.Text`，字段 `text` 保留原文。

`time.Instant.now()` 读取单调时钟。时刻可比较，读数不公开。时刻加减时长得到时刻，两个时刻相减得到时长。`start.elapsed()` 等于 `time.Instant.now() - start`。墙钟读数不能作为单调时刻使用。

以整数传入的超时、截止时间和时长没写单位时是毫秒，其他单位写进名字，如 `nanos`、`sleepMicros`。`now` 读墙钟，可能随系统校时跳变；测量时长和计算截止时间用 `monotonic`，`micros` 和 `nanos` 是同一时钟的更细读数。`localOffset(at)` 返回墙钟时刻 `at` 的本地偏移，`at + time.localOffset(at)` 即本地时间，东为正；宿主日历不能表示的时刻产生 `NumericRange`。

`sleep` 和 `sleepMicros` 保证至少挂起所给的时长，实际精度由平台计时器决定。零或负数立即返回。`sleepUntil(at)` 挂起到 `monotonic()` 达到 `at`，已经过去的时刻立即返回，因此每轮把周期加到上一个时刻上，周期不会漂移。

### 15.7 数学

| 模块 | 关键 API |
|--|--|
| `math` | 取整 `floor` `ceil` `round` `trunc`；比较 `min` `max` `clamp` `sign` `abs`；分类 `isNaN` `isInf` `isFinite`；`sqrt` `cbrt` `pow` `hypot` `fmod` `lerp`；指数与对数 `exp` `expm1` `log` `log2` `log10` `log1p`；三角与双曲函数；`degToRad` `radToDeg`；`random()` `randomInt(min, max)`；常量 `PI` `E` `TAU` `INF` `NAN` `EPSILON` `MAX_I64` `MIN_I64` `MAX_F64` 等 |

除 `randomInt` 外，各函数的参数与结果都是 `f64`。参数全部写成整数字面量时也按 `f64` 计算，例如 `math.sqrt(2)`。

- 取整函数不会失败。无穷大、NaN 和负零原样返回，`round` 在正中间时远离零取整。需要整数时写出转换 `math.floor(x) as i64`，超出整数范围时在转换处报 `E0422`。
- `min` 与 `max` 各取两个参数。任一参数是 NaN 时结果是 NaN，并且 `-0.0` 小于 `0.0`。
- `clamp(x, low, high)` 要求 `low <= high`，否则报 `E0445`。
- `lerp(a, b, t)` 在 `t` 为 0 和 1 时精确等于 `a` 和 `b`，并随 `t` 单调变化。

### 15.8 文本

| 模块 | 关键 API |
|--|--|
十进制文本解析由 exact scalar 静态命名空间提供：`i64.parse(s)` / `i64.tryParse(s)` 与 `f64.parse(s)` / `f64.tryParse(s)`。数值间转换使用显式 `as`。

### 15.9 日志与诊断

| 模块 | 关键 API |
|--|--|
| `log` | `debug` / `info` / `warn` / `error`、`enabled(level)`；上下文键 `log.level`（默认 `LogLevel.Info`）、`log.format`（默认 `LogFormat.Text`）、`log.sink`（默认 `log.Sink.stderr()`，另有 `Sink.stdout()` 与 `Sink.file(path)`）、`log.fields`（默认没有字段），用 `provide` 为一个块和其中启动的任务设定，见 §10.13；一条记录同步写成一行，带 UTC 时间，模块没有可改的全局设置；`Logger(fields)` 只绑定字段，其余取写记录处的设置；`Logger` 与 `Fields` 的 `with(fields)` 得到字段更多的新值。同名字段后写的生效，次序是 `log.fields`、`Logger`、这次调用 |
| `runtime` | `liveBytes()` `liveObjects()` `liveHandles()` `sharedBytes()` |
| `mem` | `Buffer(size, align = 0)` 拥有一段从零开始的字节，`resize(size)` 新增的部分同样为零，`size` 为负时 panic；`pageAlloc()` / `pageFree()`；`unsafe fn` 形式的 `copy()` / `move()` / `set()` / `compare()`，`count` 个字节的有效性由调用者保证；`volatileLoad()` / `volatileStore()` |
| `inbox` | 交给主线程的工作：`Inbox` 的 `onMessage` / `onLatest` / `onRequest` / `close` / `isClosed`，端点 `Sender<T>`、`Latest<T>` 与 `Requests<Q, R>`，回答 `AskResult<Q, R>`；规则见 §10.14 |
| `sync` | 协程域同步：`Mutex<T>` 的 `lock` / `tryLock` / `snapshot` / `exchange`，`RwLock<T>` 的 `read` / `write` / `tryRead` / `tryWrite` / `snapshot` / `exchange`，`Once` `Barrier` `Condvar` `CachePadded` 等，`fence(order: Ordering)` 是单独的内存屏障；需显式 `import sync`；锁的规则见 §10.9 |
| `sys` | OS / 线程底层接口：编译器定义的 `sys.Thread.spawn(body)`，以及 `ThreadLocal`、`OsMutex` `OsRwLock` `OsCondvar` `OsBarrier` `OsOnce`、`Dylib`、`threadYield()`、`pinToCpu()`、`onSignal()`；子进程和管道在 `os` 中；主机 CPU 拓扑统一使用 `os.cpuCount()`，协程友好延时统一使用 `time.sleep(ms)` |

### 15.10 并行

`parallel` 导出 `forEach`、`map`、`mapInto`、`reduce` 以及 `Plan`，用于结构化 CPU 并行工作；语言关键字表中没有 `parallel` 关键字，需显式导入模块。

每次调用是一个批次，返回前所有回调都已结束。回调同步执行，不能挂起、抛错或启动任务。回调的函数类型不能要求 `main` 或 `pinned`，即使只用一个执行单元也一样。批次本身是挂起点（§10.4），因此不能在要求从不挂起的函数、`parallel` 的回调和 `sys.Os*` 锁的回调里调用。

一个批次的各项按次序分成块。`parallel.Options(workers, chunkSize)` 的两项分开决定：`workers` 是最多用几个执行单元，0 表示用全部；`chunkSize` 是每块几项，必须为正，否则抛出 `ParallelError.NonPositiveChunkSize`。

- 省略 `chunkSize` 时，不超过 256 项的批次每项一块，更多项分成 256 块，`N % 256` 个靠前的块各多一项。指定 `chunkSize` 时，每块恰好这么多项，只有末块可以更少，块数没有上限。
- 分块只取决于项数和 `chunkSize`，与执行单元的个数、机器和负载无关。
- 一块由一个执行单元从头到尾依次执行，中间不插入别的块。空闲的执行单元继续领取尚未开始的块。
- `reduce` 从每块的第一项开始依次合并，再从 `initial` 开始按块的次序合并各块的结果。`initial` 只用一次。因此结果只随项数和 `chunkSize` 变化，浮点数的舍入也是如此。空区间返回 `initial`。

少数几项占去大部分时间时，减小 `chunkSize`。每项很短而项数很多时，默认的分块已经合适。

- 调用者有待处理的取消请求时，批次停止开始新的回调，等已经开始的回调结束，然后开始取消展开。停止的时机属于实现，与区间的长度无关。空批次也检查一次。所有回调都已完成的批次照常返回，不因为之后才到的请求改变结果。
- 回调里的 `Task.isCancelled()` 说的是等待批次的任务，与执行回调的线程无关。耗时长的回调可以据此提前结束。
- 批次被取消后，`mapInto` 的输出数组为空，`Plan` 可以继续使用。
- 只有一个线程执行批次时，它在回调之间把执行权让给其他任务和计时器，时机同 `Task.checkpoint()`。
- `defer` 屏蔽取消请求，清理代码里的批次总是执行完。

### 15.11 分布式

| 模块 | 主题 |
|--|--|
| `cluster` | 节点发现、健康检查、Topic 消息总线（见 stdlib/cluster/）|

### 15.12 测试

`@test` 注解 + 全局 `assert*` 函数即可，**不需要**额外的 `test` 模块（见 §12）。

### 15.13 已**不存在**的模块

文档中可能引用过、但当前 stdlib 中**确实没有**的模块（避免误导）：

`fs` · `process` · `dns` · `random` · `json`

这些功能或者归入其他模块（见上面各小节注），或者尚未实现。

> **完整索引**：见[附录 D](#d-stdlib-模块索引)。

### 15.14 路径域与文件系统定位

`Path` 是不可变的值，按执行宿主的规则解释。`Path(raw)` 和 `toString()` 保留原文，不整理、不检查文件是否存在。它实现 `Sendable`，可以交给任务；`==` 逐字比较原文，不先规范化，`hash` 与它一致。

| 方法 | 结果 |
|---|---|
| `join(...parts)` | 依次接上各段。某一段是完整绝对路径时取代它前面的部分；点段保留 |
| `parent()` | 去掉最后一个组件。根的 `parent()` 是根，单个组件的是 `.` |
| `name()`、`stem()`、`extension()` | 最后一个组件；去掉扩展名的部分；带点的扩展名，没有时为空串。开头的点不算扩展名，`archive.tar.gz` 的扩展名是 `.gz` |
| `normalize()` | 只按文本整理分隔符、`.` 和 `..` |
| `relativeTo(base)` | 从 `base` 到这个路径的相对写法。两边的根不同或关系不确定时为 null，不用绝对路径冒充 |
| `resolve()` | 相对当前目录的绝对写法。只处理文本，不要求目标存在，也不跟随链接 |
| `hasRoot()`、`isAbsolute()` | 有没有根；不依赖当前目录能否定位。Windows 的 `C:child` 和 `\child` 都不是绝对路径 |

`separator()` 返回写路径时用的分隔符，`isSeparator(c)` 判断读路径时遇到的分隔符，Windows 同时接受两种斜杠。`splitList` 与 `joinList` 读写 `PATH` 一类的搜索路径列表：Windows 用分号分隔，双引号括起的部分可以含分号，POSIX 用冒号分隔；`joinList` 在没有能原样读回的写法时返回 null。查询真实文件用 `io.realpath`；`io.readlink` 保留链接目标的文本。

`"std/path/posix"` 和 `"std/path/windows"` 提供 `PosixPath` 和 `WindowsPath`，规则固定，与宿主无关，方法与 `Path` 相同，另有固定的 `sep`、`delimiter` 常量。它们不能隐式传给 IO。它们没有当前目录，所以是 `resolve(base)`：`base` 必须是绝对路径，结果可空；Windows 上需要另一个盘的当前目录时为 null。普通 Windows 路径识别两种分隔符；verbatim 前缀只认反斜杠，device 前缀两种都认；这两类前缀的 `normalize` 保持原文。残缺的 UNC、share 或保留前缀不是绝对路径。

`"std/path/logical"` 的 `LogicalPath` 是与平台无关的相对组件序列，只能由 `LogicalPath.from(raw)` 得到。空串合法；根、空组件、`.`、`..`、反斜杠和 NUL 得到 null；冒号可以出现。`join(...parts)` 以空值为单位元。`toNative(root)` 把它接到宿主绝对路径 `root` 下，逐个检查宿主能否表示这些组件，不能时为 null，不改字符。Windows 拒绝 drive 和 ADS 注入、禁用字符、结尾的点或空格，以及保留设备名。它不检查文件是否存在，不证明符号链接、junction 或重命名之后仍在 `root` 内，不是沙箱。

### 15.15 URL

`Url` 是一个 URL 或相对引用的不可变值，按 RFC 3986 拆开，实现 `Sendable`、`Hashable` 和 `Stringable`，只能由 `Url.parse(text)` 得到。各部分在解析时已经存好，是 `const` 字段：

| 字段 | 内容 |
|---|---|
| `scheme` | 小写，不含冒号；相对引用没有，为空串 |
| `username`、`password` | 原文，没写时为 null。`http://@h/` 的 `username` 是空串 |
| `host` | 小写，IP 字面量保留方括号；没有主机部分时为空串 |
| `port` | `i64?`，没写或只写了冒号时为 null |
| `path` | 原文；有主机部分时至少是 `/` |
| `query`、`fragment` | 原文，不含 `?` 和 `#`；没有时为 null，与空串不同 |

`//` 之后才是主机部分，所以 `mailto:x@y`、`urn:a:b` 和相对引用的 `path` 就是 scheme 之后的全部文本。`toString()` 的文本读回后得到相等的 `Url`；`==` 等同于比较这份文本，`hash` 与它一致。端口写成十进制数，空的用户名、查询和片段都保留。

`withPath`、`withQuery`、`withFragment` 给出换了一个部分的新值，后两个传 null 表示去掉。会结束这个部分的字符和控制字符写成百分号转义，其余照原样，所以换上的文本不会漏进别的部分。`resolve(relative)` 按 RFC 3986 §5.2 把引用接到这个 URL 上，并去掉点段。`origin()` 是 scheme、主机和端口，没有主机部分时为空串。

`params()` 按表单编码读出 `query`，每次给出一份新的 `QueryParams`。`QueryParams` 保持顺序，允许重名和空名：`get`、`getAll`、`hasKey`、`set`、`add`、`delete`、`entries`、`len`，`toString()` 写回表单编码。`QueryParams.parse(text)` 读单独的查询文本，开头的一个 `?` 会跳过。

`Url.parse`、`resolve`、`params`、`QueryParams.parse`、`decode` 和 `decodeForm` 遇到错误抛 `UrlError`，带 UTF-8 字节偏移，从各自读的那段文本开头算起。`decodeLossy`、`decodeFormLossy` 不报错：不合法的转义保持原文，不是 UTF-8 的字节变成 U+FFFD。`encodeForm`、`decodeForm` 用 `+` 表示空格，`encode`、`decode` 不用。
### 15.16 TOML

`toml.parse(text, maxDepth: 128)` 按 TOML 1.0 读出一份文档，遇到第一处错误就抛 `TomlError.At { problem, line, column, message }`；行和列从 1 数，列按字符数。`toml.parseReport(text, maxDepth: 128)` 不抛错：`Report` 的 `value` 是已接受的语句，`diagnostics` 是全部错误，字段与 `TomlError.At` 相同。`maxDepth` 是表和数组最多嵌套几层，文档自己算第一层，超过 256 时按 256。

文档是一个 `toml.Value`，它的变体是 `Bool`、`Int`、`Float`、`String`、`DateTime`、`Array` 和 `Table`。路径从这个值开始指明其中一个值，字符串选表的键，整数选数组的元素：

| 方法 | 结果 |
|---|---|
| `read<T>(...path)` | 该处的值；没有或是别的类型时为 null，不做换算 |
| `require<T>(...path)` | 同上，但抛 `TomlPathError.NotFound` 或 `TypeMismatch`，带路径文本，如 `server."a b"[0]` |
| `hasPath(...path)` | 该处是否有值 |
| `write(path, value)` | 替换该处的值；表里没有的键加在末尾。前面各段必须存在 |
| `remove(...path)` | 去掉该处的值，返回原来有没有 |
| `keys()` | 表的键，按文档顺序；其余值为空数组 |

`T` 是 `bool`、`i64`、`f64`、`string`、`toml.DateTime`、`Array<u8>`（0 到 255 的整数数组）、`Array<toml.Value>` 或 `toml.Value`，写别的类型是编译错误。泛型函数写 `T: toml.Readable` 可以转交这个类型。按 `f64` 读时也接受 `f64` 能精确表示的整数，其他整数算类型不符；浮点数不会读成整数。`read` 和 `require` 不带路径时读这个值自己。`write` 和 `remove` 的接收者须是可写的位置，不影响共享同一份内容的其他值；空路径、越界的元素和缺少的中间段是 `NotFound`，中间段不是容器是 `TypeMismatch`。

`toml.value(x)` 从普通值得到 `toml.Value`：`bool`、除 `u64` 外的数、`string`、`toml.DateTime`、`toml.Value`，以及它们的 `Array` 和 `Map<string, …>`，对应的约束是 `toml.Writable`。`toml.stringify(value)` 把一个表写成文档，读回后得到同样的值，只是子表排在普通键之后；写不出这样的文档时抛 `TomlError`，行列都是 0。`toml.DateTime` 和 `toml.WrittenFloat` 保留文档里的写法。本模块不读写文件，写 `toml.parse(io.readFile(path))`。

### 15.17 YAML

`yaml.parse(text, maxDepth: 128)` 按 YAML 1.2 读出一份文档，遇到第一处错误就抛 `YamlError.At { problem, line, column, message }`；行和列从 1 数，列按字符数。没有文档的文本是 null，多于一份是错误，`yaml.parseAll(text, maxDepth: 128)` 读出流里的每一份。`yaml.parseReport(text, maxDepth: 128)` 不抛错：`Report` 的 `value` 是去掉错误后剩下的内容，`diagnostics` 是全部错误，字段与 `YamlError.At` 相同。

文档是一个 `yaml.Value`，它的变体是 `Null`、`Boolean`、`Integer`、`Float`、`String`、`Binary`、`Sequence`、`Mapping`、`Tagged` 和 `Alias`。普通标量按核心模式定类型，映射的键是字符串，重复的键取最后一个值。别名读成锚点的值，一份文档的别名合计最多增加一百万个节点。标签、`?` 键和作键的集合不支持，会报错，所以 `parse` 不产生 `Tagged` 和 `Alias`，这两个变体供 `stringify` 写出。`maxDepth` 是序列和映射最多嵌套几层，超过 256 时按 256。

`read`、`require`、`hasPath`、`write`、`remove` 和 `keys` 与 [§15.16](#1516-toml) 的相同，字符串选映射的键，整数选序列的元素，错误是 `YamlPathError`。`T` 是 `bool`、`i64`、`f64`、`string`、`Array<u8>`、`Array<yaml.Value>` 或 `yaml.Value`，对应的约束是 `yaml.Readable`。`Array<u8>` 读 `Binary`，也读 0 到 255 的整数序列。按 `f64` 读整数的规则与 TOML 相同。

`yaml.value(x)` 从普通值得到 `yaml.Value`：`bool`、除 `u64` 外的数、`string`、`Array<u8>`（得到 `Binary`）、`yaml.Value`，以及它们的 `Array` 和 `Map<string, …>`，对应的约束是 `yaml.Writable`。空值写 `yaml.Value.Null`。`yaml.stringify(value, indent: 2)` 写出一份文档；嵌套超过 256 层，映射的键与值个数不同或有重复的键，标签不是恰好带一个值，标签或锚点名不是一个词时，抛 `YamlError`，行列都是 0。本模块不读写文件，写 `yaml.parse(io.readFile(path))`。

### 15.18 XML

`xml.parse(text)` 按 XML 1.0 读出一份文档，返回根元素，遇到第一处错误就抛 `XmlError.At { problem, line, column, message }`；行和列从 1 数，列按字符数。`xml.parseReport(text)` 不抛错：`Report` 的 `value` 是去掉错误后剩下的根元素，没有根元素时是 null，`diagnostics` 是全部错误，字段与 `XmlError.At` 相同。两个函数的选项相同：

| 选项 | 默认 | 作用 |
|---|---|---|
| `preserveWhitespace` | `false` | 保留只有空白的文本 |
| `preserveComments` | `false` | 保留根元素里的注释 |
| `preserveCData` | `true` | CDATA 读成 `Node.CData`，否则读成 `Node.Text` |
| `validateEntities` | `true` | 不认识的实体是错误，否则照原样留在文本里 |
| `maxDepth` | `128` | 元素最多嵌套几层，超过 256 时按 256 |

换行一律读成 LF，属性值里直接写的换行和制表符读成空格。写成 `&#xD;` 这类引用的字符保持原样，也不算只有空白的文本。名字最多含一个冒号，前后各是一个名字。

处理指令和 DOCTYPE 只检查写法，不出现在结果里；DOCTYPE 里定义的实体不起作用。

文档由 `xml.Node` 组成，它的变体是 `Document`、`Element`、`Text`、`Comment`、`CData` 和 `ProcessingInstruction`。

| 方法 | 结果 |
|---|---|
| `tag()` | 元素名，不含前缀；其余节点是 null |
| `qualifiedName()` | 元素名，类型是 `xml.Name`，有 `prefix` 和 `local` 两个字段，`toString()` 是文档里的写法；其余节点是 null |
| `attr(name)` | 属性值，没有是 null。`name` 按文档里的写法，含前缀：`"id"` 不会找到 `a:id` |
| `attributes()` | 全部属性，按文档顺序。每个 `xml.Attribute` 有 `name` 和 `value` |
| `namespace(prefix)` | 这个元素用 `xmlns:prefix` 绑定的地址，空串对应 `xmlns`；元素自己没写是 null，不查外层 |
| `children()` | 元素或文档里的节点；其余节点为空数组 |
| `text()` | 这个节点和里面所有节点的文本与 CDATA，依次相连 |

`children()` 给出副本。遍历很大的文档时用 `match` 取 `Node.Element` 的 `children`，不复制。

`xml.Node.element(name, attributes: [], children: [])` 和 `xml.Node.document(children)` 创建节点，收下的是副本；名字按文档里的写法，如 `"svg:rect"`，`xml.Attribute(name, value)` 相同。其余节点直接写变体。

`xml.stringify(node, indent: 0, declaration: true, encoding: "UTF-8")` 写出一个节点。`indent` 大于 0 时每个节点占一行，含文本的元素内部不变。有声明时，节点必须是文档或元素；没有声明时可以单独写任何节点。`encoding` 只写进声明，不转换文本。写不出合法的 XML 时抛 `XmlError`，行列都是 0：名字不合法，同名属性，注释含 `--`，处理指令含 `?>`，XML 不允许的字符，嵌套超过 256 层，文档不是恰好有一个根元素或在根元素外有文本。本模块不读写文件，写 `xml.parse(io.readFile(path))`。

---

## 16. 运行时模型 (Runtime Model)

本节定义运行时语言合同。各后端及具体类型族的当前实现资格见 §17。

### 16.1 值表示

值的机器表示属于实现。标量、struct、tuple、enum、可空值和定长数组可以使用寄存器、展平槽或聚合存储，语言不规定统一的值头、标签宽度或对象大小。静态类型、整数宽度、有符号性、值语义与身份语义在各后端保持一致。

`string`、`Array`、`Map` 和 `Set` 的 backing 可以共享并通过写时复制保持逻辑值独立。共享的物理表示不授予共享可变状态。具体后端与类型族的当前实现资格见 §17。

### 16.2 跨任务的值与身份

跨任务边界保留可复制 Sendable 值的逻辑副本，Sendable class 和同步句柄保持同一身份。值的后续修改互不影响，共享可变身份只能经其同步操作访问。物理复制、写时复制和引用计数带由实现选择，并满足 §16.3.1。当前跨任务实现资格见 §17。

### 16.3 对象生命周期与回收

普通对象由引用计数管理。最后一份强引用释放后销毁对象，并释放其拥有的出边。借用不会延长到 owner 之外。

class 对象、闭包和被捕获的变量可以成环，编译器不拒绝这样的类型。环里的对象互相持有，所以不会释放，它们的字段也不会释放。没有 tracing GC，没有后台收集，任务结束时也不清理。

断开一条引用，环就按普通引用计数释放：把这条引用改成 `Weak<T>`（§16.3.2），把字段设为 `null`，从容器里取出，或提供一个关闭用的方法。文件、连接这类资源不依赖对象释放，用 `defer` 关闭。

#### 16.3.1 引用计数带与执行内永生值

对象的有符号计数区分本地带与共享带。本地带用正数表示引用数，共享带用负数的幅值表示引用数。共享带使用原子 retain/release，本地带使用仅由一个任务访问的快速路径。

计数另保留一个永生值段，由 §16.9.4 的模块常量与字面量发布使用。永生对象的 retain 和 release 立即返回。永生对象始终按非独占值处理，写入须先建立副本，派生副本使用普通计数。

其他任务可观察一个值之前，发布方提升其可达的本地对象，并在已共享子图处停止。提升完成后才能发布。共享值对象不可原地修改。独占拥有一个计数为 −1 的值对象时，可仅将该对象降为 +1 后修改，子对象保持原带。其余修改先建立本地 COW 副本。仍由共享父对象公开持有的子对象不因计数为 −1 自动取得独占修改资格。锁的写回调是例外：回调期间只有一个任务能到达锁里的值，计数为 −1 的值对象可以留在共享带内原地修改，放进去的值先完成提升。

身份对象、驻留缓存和弱引用遵循同一发布不变量。发布一个弱引用时，它指向的对象若仍只属于本任务，也一起提升，因为拿到弱引用的任务可以由它取得对象。共享对象可由任意线程释放。实现可以复制无身份的小值，或将整体独占移交的对象图保持本地，但可观察行为与语言合同一致。提升点见 §16.9.4，当前实现资格见 §17。

#### 16.3.2 弱引用：`Weak<T>`

`Weak<T>` 是 prelude 类，它指向一个对象，但不让这个对象继续存活。`T` 必须是 class（约束 `Class`，§9.2），不能是接口、struct 或可空类型。

| 成员 | 含义 |
|---|---|
| `Weak(target)` | 指向 `target` 的弱引用。它不算对 `target` 的引用。 |
| `upgrade() -> T?` | 对象还在时返回它，返回值是一份普通引用；对象已经释放时返回 `null`。 |

<!-- xr-source:example runtime-weak-reference -->
```xray @run
class Node {
    name: string
    children: Array<Node> = []
    parent: Weak<Node>? = null
    init(name: string) { this.name = name }
    add(child: Node) {
        child.parent = Weak(this)
        this.children.push(child)
    }
}

fn parentOf(node: Node) -> string {
    const parent = node.parent?.upgrade()
    return parent == null ? "none" : parent!.name
}

const leaf = Node("leaf")
fn build() {
    const root = Node("root")
    root.add(leaf)
    print(parentOf(leaf))
}
build()
print(parentOf(leaf))
```
```output
root
none
```
<!-- /xr-source -->

- 最后一份普通引用释放时，对象当场销毁，它的字段随之释放。此后 `upgrade()` 总是返回 `null`，不会指向后来用了同一块内存的对象。
- `Weak<T>` 是普通的值，可以放进变量、字段、容器和闭包，也可以是 `Weak<T>?`。复制后的两份指向同一个对象。
- `T` 是 Sendable 时 `Weak<T>` 也是，可以传给其他任务。一个任务调用 `upgrade()`、另一个任务同时释放最后一份引用时，`upgrade()` 或者返回对象并使它继续存活，或者返回 `null`。

### 16.4 协程调度

- **并行**：协程可能在多个 OS 线程上并行运行，并可能在两个挂起点之间换到另一个线程；§16.9 的边 12 保证迁移前后的顺序。
- **协作式**：只在挂起点切换，不强制抢占；不含挂起点的循环会一直占用当前线程，也不响应取消（§10.1、§10.4）。
- **让出**：运行时可以在任何挂起点让出，包括本可立即完成的 Channel、I/O 与计时器操作；一个任务连续执行大量这类操作时，会暂时让给其它任务。
- **阻塞调用**：在 hosted 目标上，调用会阻塞 OS 线程的外部 C 函数或阻塞式系统调用时，同一线程上排队的其它协程转到别的线程继续运行。阻塞调用本身不是挂起点，期间不响应取消。为阻塞调用另开的线程有上限：达到上限时其它任务排队等待，持续得不到线程时程序以 `E0704` 结束，并列出正在阻塞的调用。调用返回后，任务在原线程上继续运行。freestanding 目标不提供这项保证。
- **系统拒绝新线程**：系统可能限制进程、用户或容器的线程数。建不起线程时运行时不断重试，普通任务由已有的线程执行，所以没有阻塞的普通任务仍能完成。`go(pinned)` 的任务、网络等待和域名查询要有自己的线程才能继续，它们等到线程建起来为止；程序因此持续没有进展时以 `E0708` 结束，并列出等待线程的工作和正在阻塞的调用。嵌入运行时不结束宿主进程，只继续重试。
- **长计算**：多个 worker 时，一个不让出的计算长时间占住 worker 而其它任务在等待，运行时可以另开线程运行这些任务。这只缓解等待：长计算本身仍不让出、不响应取消，程序不得依赖这项行为。
- **公平性**：调度顺序不暴露用户级优先级；程序不得依赖任务的启动顺序或完成顺序。
- **栈**：只有可能挂起的函数保存跨挂起点的状态；不挂起的调用使用普通调用栈，深递归受其容量限制。hosted 目标上每个任务的普通调用至少有 8 MiB 栈；Linux 的主线程跟随系统栈限制，低于 8 MiB 时启动打印警告。栈溢出打印 `stack overflow` 诊断与调用栈，然后以失败状态结束程序；它不展开，不可捕获。freestanding 目标的栈由目标清单给出。

### 16.5 进程与环境

进程自身的信息、环境变量和子进程都在 `os` 模块中（需 `import os`），没有全局的 `process` 对象。完整类型及操作族的当前实现资格见 §17。

> **命名约定**：`os.*` 使用 xray 的 camelCase 名称（`os.args()` / `os.env(name)` / `os.cwd()` / `os.pid()`），不沿用 POSIX 或 Node.js 的名称。

- **主机文本**：参数和环境变量的值来自主机，不保证是 UTF-8。`os.args()`、`os.env(name)` 和 `os.environment()` 遇到无效文本时抛出 `Utf8Error`；`os.argsBytes()` 和 `os.envBytes(name)` 返回原始字节。`os.args()` 不包含程序名。
- **启动程序**：`os.run(program, args)` 等待程序结束并返回 `Output`；`os.start(program, args)` 立即返回 `Process`；`os.startDetached` 启动的程序在本程序结束后继续运行。参数按原样传给程序，不经过 shell。需要 shell 语法时使用 `os.runShell(command)`，外部输入不应拼进命令。
- **查找程序**：不含分隔符的程序名只在子进程得到的 `PATH` 里查找，并跳过不是绝对路径的项。`env` 给出 `PATH` 时就用它，否则用本程序的。当前目录里的程序要写成 `./name`。其他相对路径从本程序的当前目录算起，不受 `cwd` 影响。Windows 在没有扩展名的名字后面加 `.exe`。
- **失败**：程序无法启动时抛出 `ProcessError`。程序启动后以非零码结束不是错误，由 `ExitStatus` 表示。
- **输出**：`Output` 的 `stdout` 和 `stderr` 是字节，各自最多保留 `maxOutputBytes` 字节，并用 `stdoutTruncated` / `stderrTruncated` 报告是否截断；`text()` / `errorText()` 校验 UTF-8。
- **生命周期**：`os.start` 启动的子进程在本程序结束时一并停止。等待子进程和读写管道是挂起点，不占用 worker。

<!-- xr-source:example runtime-child-processes -->
```xray @check
import os
import path

const build = try! os.run("make", ["all"], cwd: path.Path("build"))
print(build.status().isSuccess())

const child = try! os.start("sleep", ["1"])
child.kill()
child.wait()
```
<!-- /xr-source -->

详见 `stdlib/os/`。

### 16.6 Panic 运行时

运行时只有一个 panic 致命出口。VM 与原生代码在故障点按 §8.2 打印诊断并结束进程。运行时不搜索处理器，不展开栈，也不执行尚未运行的清理。

### 16.7 值返回错误通道运行时

`throw <enum>` 交付业务错误值并返回错误状态。调用方按签名选择处理或向上传播。运行时状态只有 0（成功）、1（业务错误）和 2（取消）。取消由挂起点送达，不能由 `catch` 捕获。

### 16.8 绑定释放与临时值生命周期

所有离开作用域的路径先按 LIFO 执行该作用域的 `defer`，再按声明的逆序释放仍拥有值的局部绑定。已交出所有权的绑定不再释放原值。赋值在新值安装后释放被替换的旧值。

所有权可在拥有式存储、消费参数、返回、逃逸捕获、`go` 或发送处交出。编译器可在每条路径的最后一次拥有式使用处隐式移动，结果与显式 `move` 相同。只有部分路径交出时，其余路径仍在作用域退出时释放。不含可达身份的纯值在最后一次使用后可提前释放。class、同步句柄、Channel、Task、资源和函数值等可达身份保持上述可观察释放时机，未知泛型保守按含身份处理。

临时值在完整语句结束时释放，已经转移的除外。READ 和 `ref` 参数是借用，由原 owner 管理释放。消费参数在函数入口成为局部拥有式绑定，捕获随闭包环境存活，任务参数由任务拥有。最后一份强引用释放时进入普通 RC 销毁路径，环的边界见 §16.3。

`defer` 覆盖正常退出、返回、循环转移、错误传播、取消。取消在清理期间屏蔽；清理体可以挂起，生成器的清理体除外（§4.9）。本节释放优化的当前实现资格见 §17。语言没有用户定义的析构或 `Drop` 回调。标准库的资源句柄，以及用户以 C 释放函数包装的资源，由运行时在最后一个引用释放时关闭；这是运行时内部的类型析构，不运行 Xray 代码。句柄在引用环中时，于任务结束、回收域断环后关闭；在共享带上时，由最后释放它的任务在其线程上关闭。需要按顺序清理或取得关闭失败结果时，使用 `defer` 与显式 `close()`。资源句柄的当前实现资格见 §17。

### 16.9 并发内存模型

本节定义两个执行体对同一内存位置的访问何时是**有序的**。§10.9 的 `Ordering` 枚举只描述单个原子操作，不足以推导程序行为；能推导的是本节。

#### 16.9.1 基本定义

**执行体 (execution agent)**：协程与 OS 线程都是执行体。一个协程在其生命周期内可能被 work-stealing 调度器搬到不同的 worker 线程上，它仍然是同一个执行体（见边 12）。

**sequenced-before**：单个执行体内部的求值全序，由 §3.0 求值顺序给出。§3.0 不留未指定顺序，因此这个关系是全序而非偏序。

**synchronizes-with**：由 §16.9.2 的同步边表给出。**该表是穷举的**：表中没有的运行时行为不建立 synchronizes-with。

**happens-before**：(sequenced-before ∪ synchronizes-with) 的传递闭包。

**冲突访问**：两个执行体对同一内存位置的访问，其中至少一个是写。

**数据竞争 (data race)**：一对冲突访问，二者之间**不存在**任一方向的 happens-before，且二者**不都是**同一原子对象上的原子操作。

引用计数的更新本身就是内存访问：非原子 RC 上的并发 retain/release 是数据竞争，其后果是内存损坏而不仅仅是数值错误。RC 提升规则见 §16.9.4。

#### 16.9.2 同步边（穷举）

| # | 边 | 建立的关系 |
|--:|---|---|
| 1 | Channel send → recv | 第 k 次成功 `send(v)` **之前**发生的一切，happens-before 接收到 v 的那次 `recv` / `recvOr` / `tryRecv` / `for-in` 迭代**之后**发生的一切。有缓冲与无缓冲同规则 |
| 2 | Channel recv → 后续 send（容量边） | 容量为 N 的 channel 上，第 k 次 `recv` 完成 happens-before 第 (k + N) 次 `send` 完成。这条边是把 `Channel(N)` 当信号量/限流器使用的正确性基础 |
| 3 | Channel close | `close()` 之前发生的一切，happens-before 任何观测到 `Recv.Closed` 或 `isClosed() == true` 之后发生的一切 |
| 4 | `go` 启动 | `go expr` 处对实参、capture values 与 `move` 转移的求值，happens-before 协程体的第一条语句 |
| 5 | Task 完成 → 终态观察 | 任务体的最后一个动作，happens-before 等待者通过 `await t`、`awaitResult()` 或 `poll()` 成功观察到该终态后的操作；`poll()` 返回 `null` 不建立这条完成边，也不驱动子任务 |
| 6 | scope 退出 | scope 内全部子任务的完成，happens-before scope 块之后的语句。`Task.all` / `Task.first` / `Task.firstSuccess` 对它们实际观察到的每个终态建立第 5 条边；返回时仍在运行的余任务不建立边 |
| 7 | 模块 `const` 发布 | 顶层 `const` 的初始化与发布，happens-before 任何执行体对该绑定的首次读取 |
| 8 | Atomic release / acquire | `store(v, Release)` synchronizes-with 读到 v 的 `load(Acquire)`；RMW 构成 release sequence；`SeqCst` 操作另外参与一个单一全序。`AcquireRelease` 同时具备两侧 |
| 9 | 协程域锁 | `sync.Mutex` / `sync.RwLock`：一次 unlock synchronizes-with 后续成功的 lock |
| 10 | OS 线程域原语 | `sys.OsMutex` / `sys.OsRwLock` / `sys.OsCondvar` / `sys.OsBarrier`：同上；`sys.OsOnce` 的初始化 happens-before 所有观测到其已完成的调用 |
| 11 | `sys.Thread` | `spawn` 之前发生的一切 happens-before 线程体；线程体 happens-before `join` 返回之后 |
| 12 | 协程迁移 | 协程在 worker A 上挂起、在 worker B 上恢复：挂起前发生的一切 happens-before 恢复后发生的一切。这条边由运行时保证，用户代码看不见它，但**没有它，work-stealing 下的任何顺序推理都不成立** |
| 13 | `select` | 被选中的分支建立其对应 channel 操作的边（第 1 / 2 / 3 条） |

#### 16.9.3 非边（穷举地否定）

以下行为**不**建立 happens-before，不得用于同步：

- `Task.yieldNow()`：它是调度让出点，不是同步点。
- `Ordering.Relaxed` 的原子操作：保证该位置的访问不撕裂，不建立与其他位置的顺序关系。
- 对象回收 / RC 归零：回收点虽然精确（§16.8），但不建立跨执行体的顺序关系，因此不能用来承载同步语义。
- sysmon 心跳与任务的取消标记。
- 时间：`time.sleep` 与任何超时到期都不建立顺序关系。

#### 16.9.4 引用计数提升点

发布方在其他任务可观察之前完成可达本地对象的提升，已共享子图直接复用。共享可变身份在后续安装新值时也保持该不变量。计数带与独占修改规则见 §16.3.1。

| 提升点 | 发布边界 |
|--|--|
| `go` 实参与捕获 | 任务开始执行前 |
| Channel 发送，包括 `select` 发送分支 | 接收方可观察前 |
| Task / scope 结果 | 终态结果发布前 |
| 同步容器 | 新值对其他任务可见前；Mutex / RwLock 在释放锁之前 |
| 模块 `const` 与字面量 | 发布时把值语义部分标为本次执行内永生 |
| `provide` 提供给 ContextKey 的值 | 提供给任务前 |
| 继承到另一条 OS 线程的绑定（钉住任务、`sys.Thread` 及其子任务） | 子方启动前 |
| `Context` 快照链上的 key 与值 | 快照作为值发布时，随快照一起 |
| `sys.Thread` 体与 `CFn` 可达值 | 线程或外部回调可访问前 |

模块常量与字面量在发布时由同一次遍历完成提升与永生标记。标记沿值语义的拥有边传播，在 class 对象和同步句柄处停止，这些对象继续使用普通计数。模块 `var` 的发布不启用永生标记。每次执行登记自己的永生对象，执行结束时由该执行的模块状态统一释放并退还计费。执行中途的模块卸载与热重载不在此规则范围内。

这些规则不授予裸指针额外权限，§16.9.5 的安全边界继续适用。当前各发布入口的实现资格见 §17。

#### 16.9.5 数据竞争自由的保证与边界

**定理（安全子集的 DRF）**：不含 `unsafe` 块、且不使用下方"逃逸口"能力的程序，不存在数据竞争；其行为等价于某个顺序一致（sequentially consistent）的交错执行。这就是 SC-DRF：在安全子集里可以按"语句交错"来推理，不需要理解本节的 happens-before 细节。

**逃逸口（穷举）**：以下能力可以引入数据竞争。它们的后果是**实现定义的，可能包含内存损坏**，证明责任在使用者：

- `unsafe` 块内的一切原始内存访问，包括经 `unsafe fn` 和外部函数进行的访问
- `Array.mutPtr()` 产生的可写原始指针（指针作为**实参**跨协程边界时不经过值发布检查）
- `mem.volatileLoad` / `volatileStore` / `pageAlloc`
- `sys.Thread` 的线程体
- `CFn` C 回调体（可在任意线程被调用）

> 这是本语言"编译期消除数据竞争"这一说法的**准确形式**：它是一个带明确边界的定理，不是无条件断言。缩小逃逸口清单是语言演进的目标之一；每次缩小都必须同时给出该能力被纳入保证的机制。

#### 16.9.6 对编译器的约束

同步边不只是运行时承诺，它同时约束优化。当边的强度由运行期 `Ordering` 实参决定时，优化须按该操作可能承载的**最强**边处理，即 fail-closed 上界。

由此得到一条对所有 pass 的硬性规则：**别名不相交不构成重排许可**。两个内存操作即使已证明不相交，也不得跨越建立同步边或可挂起的操作移动。

---

## 17. 编译流水线 (Compilation Pipeline)

> 实现参考：`src/frontend/`、`src/hir/`、`src/xir/`、`src/lir/`、`src/vm/register/`、`src/runtime/native/`、`src/app/toolchain/`、`src/app/cli/xcmd_run.c`、`src/app/cli/xcmd_build.c`。

### 17.1 两条执行路径

```
源码 (.xr) -> lexer -> parser -> AST
   -> HIR：名字与类型
   -> XIR：检查与泛型特化
   -> LIR：执行用的值与控制流
        |-> 内存中的寄存器字节码 -> VM          （xray run、xray test）
        `-> C11 源码 -> C 编译器 -> 可执行文件  （xray build）
```

Xray 当前没有 JIT。`xray run` 和 `xray test` 在 VM 中执行程序；`xray build` 总是生成原生可执行文件。

两条路径在 LIR 之后才分开，LIR 之前的每一步都相同。

### 17.2 前端

- lexer：`src/frontend/lexer/xlex.c` / `xlex.h`，关键字表为 `xkeywords.def`；输入必须是合法 UTF-8。
- parser：`src/frontend/parser/xparse*.c`，手写递归下降与优先级表达式解析，输出 `AstNode` 模块树。
- 名字与类型：`src/hir/`，解析名字，推断表达式的类型。
- 检查与特化：`src/xir/`，检查类型、所有权、借用、挂起、线程和错误签名，再特化泛型。本章从 §17.6 起描述这一层。

### 17.3 字节码与 VM

`src/vm/register/` 把 LIR 翻译成带类型的寄存器字节码，执行前校验一次，再由 VM 执行。opcode 的唯一清单是 `src/vm/register/xrbc.h` 的 `XR_RBC_OPS`。

字节码只存在于进程的内存中。它没有文件格式，也没有命令写出或执行字节码文件。

### 17.4 LIR 与优化

LIR 位于 `src/lir/`，两条路径使用同一份 LIR，经过相同的优化：合并基本块，去掉不需要的引用计数，在连续的读写之间保持数组的存储，内联小函数，块内重复的表达式只算一次。具体做哪些由程序和合法性检查决定，不能把某项优化的存在理解为每个程序都保证发生。原生路径另有 C 编译器自己的优化。

### 17.5 原生可执行文件

`xray build file.xr` 由 `src/lir/xlir_c.c` 生成 C11，调用本机的 C 编译器（GCC、Clang 或 MSVC）并开启优化，再链接 Xray runtime。选项如下，`xray build --help` 给出同一份清单：

| 选项 | 作用 |
|---|---|
| `-o`、`--output FILE` | 输出文件的路径 |
| `-c`、`--c-only` | 只写出生成的 C 源码，不编译 |
| `-C`、`--cc CC` | 这一次构建使用的 C 编译器 |
| `-N`、`--native` | 生成原生产物，这是默认行为 |
| `-v`、`--verbose` | 列出哪些函数可能挂起及其原因，以及所用的 C 编译器 |
| `--overflow-checks MODE` | 整数溢出检查（§2.3.1） |

`xray build` 只为当前的系统和处理器生成可执行文件，没有选择其他目标、处理器型号或优化级别的选项。`xray toolchain` 探测可用的 C 编译器，并保存默认选择。

以下能力已在计划中，目前不可用：没有操作系统的 freestanding 目标；共享库和 C 头文件（§5.2.10）；按写明的要求检查生成代码形状（例如某个函数不分配内存、不动态分派）的命令。

原生路径不直接从 SSA 发射机器码，也不是 JIT；最终机器码由 C 编译器产生。

### 17.6 分阶段 XIR 合同

内部协议的现行版本只由下列实现常量定义；语言章节引用其责任，不复制递增编号。
所有声明族共享这些现行协议，不存在按章节选择的版本。旧版本拒绝，不保留兼容reader或适配。

| 协议 | 唯一版本定义 |
|---|---|
| 值边界 | `src/xir/xxir_value.h`：`XR_XIR_VALUE_ABI_VERSION` |
| Checked wire | `src/xir/xxir_checked.h`：`XR_XIR_CHECKED_SCHEMA` |
| Checked语义 | `src/xir/xxir_checked.h`：`XR_XIR_CHECKED_CONTRACT` |
| Construction C接口 | `src/xir/xxir_construction.h`：`XR_XIR_CONSTRUCTION_C_INTERFACE_VERSION` |

不可变 Construction 还拥有完整模块槽事实。`XrXirSlotFact` 保存实际 `slot` 序号、
UTF-8 `name` 字节及 `name_length`、值为0或1的 `exported`；不承诺名称以NUL结尾，名称内部不能含NUL。
`XrXirSlotFacts` 是完整稠密表的只读视图，零槽时也必须显式提供非NULL视图、NULL rows和零count。
单一 `xr_xir_compile_construction_new_v4` 接收原五字段 `XrXirConstructionSpec` 与该完整视图，
将每行及名称复制到接收方编译资源所有者；旧构造符号不提供别名。
`xr_xir_compile_construction_slots` 只借用当前所有者的视图，生命周期到该所有者释放为止；缺失所有者返回NULL。
共同检查必须将事实数量与实际Module槽数、稠密序号、槽所属模块及可变性对应起来；导出标志不能用于可变槽。
此检查先于无名义声明或Lowered的早退。原Module、Declarations、Slot及名义Spec布局不变。
真实Source从实际声明及隐式声明产生名称；库与历史映射保留原名称和标志，查询别名不能改写它们。
clone、物化、生命周期重定位、comptime、特化及lower保留完整事实，SourceFacts比较当前完整组件。
每个Construction在原名义行、物化行和comptime表之后编码必有的u32槽数，再逐行编码u32序号、
u32名称长度、精确名称字节及u32导出标志；递归来源同样编码。版本以本表中的实现常量为准，旧包拒绝。
这些槽名称和导出事实不授予跨模块读取、初始化、写入或运行时历史存储权限；公开状态读取仍由独立准入决定。

新编译主干唯一阶段顺序为 `Built → Checked → 特化与复验 → Lowered`。
本节先冻结非泛型标量子集；前述旧产品实现尚未迁移，本节不宣称 CLI 已切换。
普通泛型定义按约束检查，单态化位于 Checked；显式派生的新内容重新检查。
普通实例在不可变可执行 image 封存前完成，VM 只执行 Lowered。

首个内部子集接受 `unit`、`bool`、`i64`，标量复制保持值，`i64` 加法按二补码环绕，
相等及有符号小于比较产生 `bool`，条件分支只接受 `bool`，返回类型须与声明相同。此内部子集参数
只含 bool/i64；unit 可作结果和终结操作类型，不产生值 ID。
此子集没有托管值、借用、泛型或新源码拼写；未实现操作必须拒绝。内部直接调用另见下文。
CFG 的块完整划分指令，均从入口可达，并以一个终结操作结束；入口无前驱。
SSA 使用必须由同块较早定义或支配块定义提供；unit 指令不能作为值使用。
抽象 copy 只在 Built/Checked，物理 scalar-copy 只在 Lowered，不能仅改阶段标签。
阶段转换重新验证并复制所有元数据，成功产物不借用输入；失败不发布部分产物。
验证的结构、类型、支配关系和工作量有预算，未知阶段、操作和类型均拒绝。
精确内部字段由 `test_xir_stages` 等断言验证；这些断言不授予执行资格。

内部标量执行由 `test_xir_execution` 与 `test_xir_native` 验证：唯一目标是64位指针、小端字节序的值模型，
值边界使用本节所列现行 ABI。布局只取决于指针宽度与字节序，因此 x86_64、AArch64 等所有64位小端宿主执行同一份映像；
其他宿主没有 XIR 执行目标，`run`/`test`/`check`/调试器明确拒绝。布局查询同时包含类型、目标、用途与ABI；lowering保存唯一的
帧槽偏移和边界布局，VM/C后端不得另行决定。bool/i64的SSA及帧槽为8字节，
边界值为16字节（类型、零保留字段、i64载荷），bool载荷只准0/1，unit无帧槽。
参数必须精确匹配，错误清空结果；每条指令消耗一步，帧和步骤均受预算限制。
有符号算术须用无符号计算及受检除法避免宿主未定义行为，所有退出释放帧，标量结果独立存活。
Checked不可执行；未知目标/ABI拒绝。此内部子集不授予模块、调用或可恢复ABI资格。

内部可恢复调用由 `test_xir_calls` 与 `test_xir_call_native` 验证。直接CALL引用模块函数身份，
CALL参数通过函数自有操作数表传递，数量和类型须精确匹配声明；SUSPEND保存下一指令，THROW传递i64错误token。
这些是内部XIR操作，不引入源码关键字，也不授予模块、泛型或stdlib缓存资格。
VM与生成C均通过同一typed帧/结果协议交还trampoline，调用者不把待恢复的子调用留在C栈上。
帧地址稳定，深度、实际字节与恢复工作分别有预算；挂起token只可消费一次，重入驱动/销毁拒绝。
取消在回调交还控制后按子帧到父帧清理；清理不能再次挂起或重新争取完成权。
当前内部接口只允许单宿主线程独占驱动，不声称并发取消、分段池或完整image/instance已完成；托管string扩展见17.7。
闭合标量叶子可使用经明确验证的非挂起入口，但CALL/SUSPEND/THROW不能退回该入口。

### 17.7 内部托管值与结果交接

内部值与调用使用§17.6的现行 ABI，不保留旧边界别名。string 保存严格 UTF-8，
允许内嵌 NUL，不隐式归一化或替换；字节数、Unicode 标量数与字素数是不同概念。
复制保留原子引用，修改执行独占窗口内的写时复制；共享副本不因其他副本修改而改变。
所有分配属于显式、计费且可独立存活的域，字符串不依赖执行帧、实例或代码镜像寿命。
借用字节视图不能跨越所有者修改或释放。计数溢出拒绝，非法释放不因 Release 构建而忽略。

调用参数在准入时复制到帧，恢复回调和 return action 的值是借用。调用驱动器在子帧清理前
取得结果的拥有权；poll 返回借用结果，take 仅一次转移拥有权，未取走结果由调用销毁释放。
独立结果在调用、输入和镜像释放后仍有效。typed output 按显式 stdout/stderr 流和真实
bool/i64/string 类型以借用组调用实例配置的同步 provider；缺失或拒绝是运行时失败。
原始输出组只有一个值，不加空格或换行；print 输出组在参数从左到右求值后一次发布，
渲染时值间恰一个 ASCII 空格，末尾一个 LF，零参数也输出 LF。渲染器先完整验证、
预算检查和分配，再调用字节 sink 一次，失败不发布部分组。PRINT 和 native group 均准入
0–65536 个值，并受资源预算限制；未实现的源码类型与显示协议仍需单独验证。

以上仅冻结内部 C 边界；源码 string 声明、模块实例、泛型库发布和最终产品资格仍分别验收。
实际预算、并发、失败原子性及释放义务由 `test_xir_values` 与 `test_xir_value_allocations` 验证。
XIR准入string参数/结果、COPY→OWNED_RETAIN、CONCAT_STRING与OUTPUT；
lowering保存并复验全部拥有槽，VM与生成C在覆盖和退出时按此清理。字面量表由Program封存，源码生产仍待接入。


PRINT/OUTPUT 的写入被拒时终止执行。provider 重入取消优先于写入结果，已接受的字节不回滚。

### 17.8 不可变Program与模块实例

内部多模块闭包在Lowered后封存；Program拥有模块/函数身份、依赖、声明槽、字面量、
初始化顺序及代码环境租约，Instance拥有运行时状态和分配域。模块DAG依赖优先，
同批可初始化模块按UTF-8名称字节序选最小者；循环、重复依赖与闭包外模块拒绝。
每模块的私有无参unit initializer仅执行一次，入口为另一个无参i64函数。

const槽仅由所属initializer发布一次；库文件的var属于主线程域，读写它的函数须是`main fn`。
const Atomic<i64>持有每实例创建的同步身份对象，复制保留同一对象；首批SeqCst load和
fetchAdd遵循原子合同，fetchAdd返回旧值并按二进制补码环绕。它不采用string CoW。
初始化跨挂起保留单发布者；未发布读拒绝，失败清理逆序执行并保持失败粘滞。
实例销毁禁止新准入并完成活动调用清理；独立结果不保留无关模块状态。
恢复必须匹配执行epoch和wake，防止跨调用迟到恢复。首版仅准入单宿主线程独占驱动。
精确准入、预算与租约责任由 `test_xir_instances` 验证；这不授予源码或缓存格式资格。

内部 VM 接收把真实 Lowered Artifact 及其规范 Input/Final 转交给 Program，
不借内部 packet 重新解码或重新 Lower。外部 native 描述只携带
`XrXirProgramPacket` 的 bytes、length、identity，边界解码一次后进入同一拥有型接收核；
packet 不携带调用者提供的布局权限。接收核独立检查当前语义、body、声明、布局和接线，
成功才转交 Input、入口表及代码租约，失败保全调用者输入且不发表 Program。
准备期只借用调用者拥有的入口表和参数块；失败保留同一 Input、表与参数，可在不重置账本下重试，成功无回调提交时才一并清空拥有槽。VM失败清理按实际分配的固定数量遍历，不能采用末次回调改变的模块计数。
拥有型 Input、Artifact、入口表和非空参数块须分别位于原账本中的存活分配起点，不能将可读的内部区间当成可释放的拥有指针。拥有表及其参数在深读前检查物理范围，发布前再检查当前表、参数、数量及归属；零参数行的拥有指针须为空，多个拥有行不能重复转交同一参数块。失败不分配新的接收对象来修补畸形的物理输入，检查所用 work 仍计入原账本。
内部载体转交核验原账本拥有、规范 body 与布局对应，使后续绑定可安全读取；载体本身不授语义或执行权限。完整当前 Input/Final 语义核验由统一 receiver 在准备期和末次回调后承担，不能把载体构造时的重复核验或保存的 PASS 当作权限依据。物理 body/布局不对应时不转交；语义事实被篡改的物理载体仍必须在发表 Program 前拒绝并保全输入。
Program直接使用所转交规范Input拥有的不可变声明；不再深复制另一份声明，失败销毁Program时也不释放调用者仍拥有的Input声明。运行时类型arena仍独立拥有其类型，以支持逃逸值寿命。
内部 packet 先死亡、外部 packet/spec 随后死亡均不能使成功 Program 借用失效存储。
旧 Program ABI 及旧 Proof/getter 接口拒绝，不保留适配分支。

末次准备回调后的 Error 检查，若从完整当前 Input 证明所有操作只有空逃逸传递和
内部直接调用，则其最小解必须全空，包括无种子递归调用环；当前 Error 行及
throws/task_errors 公开投影须同时匹配。此检查不分配或释放，按真实读取收费，
拒绝联合伪造行与两个公开字段。即使其他函数有真实Error种子，完整无调用且无deferred cleanup的叶子函数仍须从当前Input独立证明Error行及两个公开投影全空；此局部检查不为其他函数授予权限。含真实错误种子、精确间接调用或一般泛型绑定的
完整当前 Error V 仍有独立责任；拥有型载体不代表一般 Final 证明、全部构造
Workspace 退役或完整故障/资源/安全资格已经完成。

### 17.9 新 XIR 源码准入边界

新 source owner 复用实际 parser 与模块 resolver/graph，直接检查声明和构造 Built，
只发布拥有数据的 Checked；不调用旧 analyzer、IR 或执行器。首批按声明族准入
bool/i64/string、只读参数的普通具名函数、直接调用、局部绑定、模块状态、string拼接、
print及默认SeqCst的Atomic<i64>构造/load/fetchAdd。未实施语法明确拒绝；不将未约束泛型
按实例猜测检查。每个函数体都检查，包括不可达函数。未标注返回类型的值返回推断尚不准入。

顶层函数提升，顶层执行语句及绑定初始化按源码顺序每实例执行一次；main只是普通函数。
各模块私有unit initializer与返回0的合成i64入口分开。库模块状态必须是const Sendable，
最初准入scalar/string/Atomic<i64>；后续类型按本章各节准入，Array见§17.26。根var属于实例。跨模块调用要求直接导入与export，
模块身份来自resolver，重复/私有/未解析声明与环拒绝。字符串AST已经解码，不重复解码。

CALL/PRINT用args[0]/args[1]表示函数自有操作数表的起点/数量；非空范围按指令顺序
完整分割该表，空范围必须为0/0，PRINT immediate为0。单组上限65536，每个值均检查
类型与支配关系。嵌套参数从左到右求值完成后才追加外层范围。Lowered保存并复验最大
出站参数数量，稳定帧为其分配typed value暂存区并计入物理字节预算。
泛型、完整stdlib、协程语法、foreign provider、parser完整
OOM恢复与输入预算、默认CLI及产品资格仍单独验收。接口由 `test_xir_source_admission` 与 `test_xir_source` 验证。

`io.writeStdout` 和 `io.writeStderr` 分别调用 `File.stdout()` 和 `File.stderr()` 的 `writeString`。两者都按字符串的字节长度写入，写入失败抛出 `io.IoError`。标准库子模块（如 `"std/path/posix"`）按普通导入规则检查，编译器不按输出函数名或源码路径选择操作。

### 17.10 自持有 Checked 产物边界

当前已实现的封闭声明、类型与操作子集使用唯一的目标无关 Checked 包。
头部绑定 schema 和语义合同版本、Checked 阶段、精确负载长度及 SHA-256 内容标识。
摘要不是认证。固定小端字段编码不包含宿主指针、物理布局、native 代码、运行时状态
或已验证标记。未知版本、非法长度、保留字段和尾随字节必须拒绝；不提供 Built、
Lowered 或旧格式读取器。

读取器在分配和遍历前限制字节数、累计计数、分配内存和工作量，自持有全部解码数据，
发布前执行现有完整 Checked 语义与布局复验。重算摘要不能绕过类型、CFG/支配关系、
可见性、import、初始化或槽权限。加载成功后输入存储可立即销毁；失败不发布产物，
释放全部部分构造。VM 与 native 消费者继续使用同一复验后的 Lowered 转换。
精确字段与预算由 `test_xir_checked` 验证。

该子集（含§17.11的标记约束模板）不代表完整成员约束/见证、效应、诊断来源序列化、包链接、native 缓存配对、
installer 发布或完整无源码标准库分发已经验收。

Program 在所有准备分配及释放回调结束后，将当前描述和拥有副本分别与独立检查的规范类型、声明、签名及物理布局比较；VM 拥有权交接还将实际执行 body 和绑定接线对应到同一输入。最终比较不分配或释放存储。摘要仅检查 packet 漂移，不授语义权限。失败不取得调用者 artifact 或代码租约，不发表 Program；此边界不认证任意 native 回调行为，也不替代一般 Final 独立验证与全部构造 Workspace 退役要求。

准备阶段从独立规范输入复制语义元数据，避免把被准备回调失效的调用者表作为拥有副本的来源。最终比较先拒绝所有非空表缺失的存储，再逐项遍历，包括模块表及函数表。恢复原调用者存储后，可在同一累计账本重试；拒绝不退还工作量或分配费用。

Program 的当前 body 对应检查在读取前，用同一累计账本的实际活分配范围核验规范 body 和 Lowered 投影的头、名称、签名、块、指令、操作数、压缩记录及默认记录；按所读类型检查对齐和完整范围，并拒绝记录计数越过容量。检查不分配，实际扫描仍计费。合法物理范围不证明字段对应、语义、历史分配代际或完整 Final；最后准备回调后的当前字段仍须独立比较，拒绝保全输入与空输出。

### 17.11 定义处检查与 Checked 泛型特化

普通类型参数准入域为可复制、可保存的值，不包括 unit、视图和 noncopyable 资源。
最初具体类型为 bool/i64/string/Atomic<i64>；后续数值、函数与Array类型按本章各节准入。函数可以声明 `<T, U:Sendable>`，
或使用该声明自身参数的 `where U:Sendable`；调用须显式给出全部类型实参。
参数名不重复，Sendable 是保留标记名。已准入标记的合取按集合处理，重复要求幂等。
条件方法的实施合同允许方法对外层及自身参数增加 Sendable/Error 要求，要求归方法所有，
不加强名义类型本身；定义处证明和调用处义务沿同一 Checked 路径处理。
默认类型参数、完整成员/见证约束及类型推断尚未准入；条件方法的执行资格须单独验证。

每个模板体（包括未使用模板）在定义处检查。复制、读传参、保存与返回由普通准入域
保证；Sendable 不授予成员、算术、显示或默认构造。无约束 T 不能调用要求 Sendable
的泛型，即使当前具体类型恰好全都 Sendable。泛型转发必须从声明本身证明约束。
复制保持 string 值语义、Atomic 身份语义；具体 retain/清理和布局在特化后确定。

Built/Checked 使用函数局部类型参数 ID，保存约束和独立调用类型实参表。
CALL 的类型实参范围与值实参范围分别规范化并复验；替换后的参数/结果须精确匹配，
正常可见性、模块和支配关系规则仍有效。Checked 包使用§17.6的现行 schema与语义合同（局部存储见§17.12，整数见§17.14），
旧schema或语义版本直接拒绝。解码后重新验证模板定义与转发证明。

特化只读取 Checked，不访问 AST。按声明身份与有序具体类型实参建立有界工作队列，
重复或递归实例复用同一条目；先完成实例闭包并复验，再进入唯一 Lowered 管线。
当前宿主函数 ID 接口保留所有普通定义为根；仅发射从这些根可达的泛型实例。
模板独占包没有普通根时不能直接成为可执行程序。实例数、累计参数/块/指令、内存
及工作量有预算，失败发布空结果并释放临时存储。Lowered 和不可变 Program 不保留
开放类型参数，不在执行期追加实例。实例调试名字不是 native 缓存身份凭证。

成员见证、符号回调效应、用户声明的泛型类型构造器、类型推断、诊断来源序列化与完整标准库包
链接/缓存配对仍待实现；本族未准入的效应/借用/callable 声明仍拒绝。精确接口由
`test_xir_generics` 与 `test_xir_source_generics` 验证，不得用本族通过代替普通泛型完整资格。

### 17.12 局部可变存储与结构化控制流

局部var必须有初始化值；它表示当前调用帧中的typed place，const与read参数仍是值。
读取取得独立值快照，赋值先完整求值再替换，不改变之前保存的string副本；Atomic复制仍保留身份。
place不能逃逸、返回或直接作为值实参。初始化支配每次访问，类型精确一致；泛型在定义处检查。
Built/Checked保留LOCAL_NEW/PLACE_READ/PLACE_WRITE，Lowered唯一选择标量或托管存储动作和帧偏移。
托管写入先retain后drop，帧所有退出路径负责清理；精确最后使用释放和不可复制资源析构尚未据此验收。

if/else与while条件必须bool；只执行选中分支，循环每次重新求条件。局部更新跨分支与回边保存，
块内名字不外泄；无标签break/continue指向最内层while。值函数每条存活路径必须返回；return、throw、break、continue 之后的语句不可达，不被降级，其中的闭包被拒绝。
本族接通具体i64加法/相等/小于与既有string加法；不授予无约束T任何运算见证。
块/指令/内存/深度/工作预算以及运行步数/取消合同继续有效。Checked wire schema与语义合同遵循§17.6，
旧语义版本拒绝；没有第二条兼容检查路径。精确接口由 `test_xir_locals` 与 `test_xir_local_native` 验证。

### 17.13 布尔短路与C风格for

新源码入口的!、&&、||严格要求bool；定义处检查右侧，即使运行时必然跳过也不放松约束。
左侧先且仅求值一次，&&在true时、||在false时才求右侧；!返回反值。统一降为已有CFG与typed place，
没有新增运行时或IR分支。可空收窄尚未据此接通。

for(init; condition; step)初始化一次，循环初始化绑定只在该循环内可见；省略条件为true。
正常迭代和continue先执行step再求条件，break/return跳过step；step看不到循环体内的绑定。
嵌套while/for的无标签出口指向最内层。即使step没有入边也检查其源码类型，丢弃其临时指令/块及
操作数、类型实参范围且不返还预算，最终CFG不保留不可达块；字面量仍按现有闭包表政策保留。
独立语句及step中的name++/name--只接受可变i64，使用同一环绕加法与赋值路径，
不能用作表达式。标签、for-in协议与其他数值族仍待接通。现有Checked语义已完整表达这些构造，包与ABI版本不变。

### 17.14 XIR i64算术与关系比较

新源码族按§2.3.1统一采用二补码环绕：+、-、*、一元负号与增减均按2^64取模；
取代早期内部checked-add子集。二元实参从左到右各求值一次，不因交换比较方向重排副作用。
==、!=、<、<=、>、>=按有符号值比较并返回规范bool，不能通过减法比较。
除法向零截断，非零余数与被除数同号；INT64_MIN/-1为INT64_MIN，INT64_MIN%-1为零。
除数为零产生独立DIVIDE_BY_ZERO fault，没有结果并逆序清理所有帧；初始化中失败保持粘滞，
已初始化实例的普通调用失败允许后续调用。生成C在宿主/和%之前检查特殊对，不执行有符号溢出。
一元负号降为零减操作数，其他运算经同一Checked→Lowered→共享标量运行时。
当前Checked包及值/调用/Program边界统一遵循§17.6，无旧reader或适配路径。
具体i64能力不能通过实例化补给普通泛型；其他数值族与显式checked/saturating库方法尚未接通。

### 17.15 XIR i64位运算

具体i64的&、|、^按64位二补码位型运算，~降为与-1异或。<<丢弃高位并补零；
>>为算术右移并补符号位。计数按64取模，包括负数：-1为63、-64为0，零有效计数保持原值。
宿主实现仅移位无符号位型；负数右移用补码变换明确补符号，不依赖C有符号右移。
操作数从左到右各求值一次，位运算拒绝bool/string/Atomic及未约束T。变量复合赋值先读左值，
再求右侧，计算后写回并返回新值；右侧即使修改同一变量也不能改变已读取的快照，失败不写回。
+=另准入string拼接及快照，其余复合运算要求i64；const/read、成员与索引目标暂不准入。
当前Checked包及执行边界遵循§17.6，无旧包或ABI适配。其他定宽整数与显式转换见§17.21，完整上下文推导仍未准入。

### 17.16 XIR拥有式函数值与间接调用

本族沿用§2.8的函数类型拼写，准入read参数（外围泛型参数遵循§17.17）、普通具名函数值、嵌套函数参数/返回、
局部可变存储、入口模块槽、条件选择及普通泛型身份传递。未准入的ref/move、捕获闭包、
借用来源、Sendable和显式效应承诺继续拒绝，不能从选中的函数体补充证明。
函数类型按有序参数type/mode、返回和承诺形成模块拥有的规范表；嵌套条目严格后向引用。
函数引用检查声明可见性和import权限，不允许取initializer；间接调用先捕获callee，
再从左到右求实参，验证callee的值角色、支配关系、完整签名及结果，不能枚举目标替代合同。

Built→Checked深复制描述；普通特化和复验后，唯一Lowered布局把函数值纳入明确的copy/drop、
局部place和PHI所有权。VM与生成native均使用相同可恢复CALL和结果协议。Program封存时拥有
全部签名、入口和必要代码。函数值只保活分配域及独立准入记录；记录保活Program代码租约，
但不强持有全部Instance槽、provider和执行帧，因而入口槽持有函数值不会构成Instance引用环。
停止/释放Instance先撤销准入；外逃值仍可读取、复制和合法释放，最后租约释放代码。
当前同一宿主线程的驱动器只接受原实例内调用；另一实例或Program即使数字ID相同也拒绝。
跨实例转交及并发准入仍待完整资格，不能据当前拒绝边界缩减总任务。

当前唯一包和执行边界使用§17.6的现行版本；
没有旧reader、boxed适配器或第二执行链。源码/包验证、VM/native独立预期、挂起/取消、
结果外逃、代码租约和逐处分配失败测试按机器合同验证；这不构成完整语言或产品资格。

### 17.17 函数签名中的外围泛型参数

普通read函数类型准入`fn(T)->T`及嵌套签名。自由参数序号在使用该类型的函数中解释；
所有使用在定义处按外围声明参数和约束检查，调用传入函数只依据其签名。
显式类型实参递归替换参数和结果签名；结构相等不产生Sendable，不读取未来实例的函数体。

Checked保存每个规范签名的准确自由参数范围，含嵌套签名贡献；验证器沿后向引用独立复算。
全局槽必须闭合。特化重新生成闭合规范类型表，并重映射参数、结果、指令、显式实参和槽，
随后复验。Lowered和不可变Program拒绝全部残留开放签名，包括未使用条目。
结构替换与匹配消耗工作量和元数据预算，最多允许128层活动结构替换。
Checked与Program、值和调用边界使用§17.6的现行版本，不接受先前版本。
捕获、其他mode、效应承诺、类型推断及成员见证继续按各自合同和门独立接通。

### 17.18 XIR 拥有式不可变捕获环境

函数值可以保存一组有序的按值捕获。FUNCTION_REF 的操作数范围是捕获值；目标函数的参数前缀逐项匹配捕获类型，剩余参数和返回匹配公开函数签名。显式泛型替换、值角色、支配、可见性和初始化限制全部在 Checked 验证，特化后复验；捕获不授予额外调用权限。

已闭合的按值叶 Function 捕获须验证其真实 Program producer、目标、声明类型及完整 captures，不能仅凭 NONE 广告或地址取得准入。运行期以原 FUNCTION_REF 捕获操作数的已拥有声明上界验证捕获前缀，并与封存执行节点的完整实参行逐字相符。无环境的具体叶函数不继承外层 closure 的无关环境列；symbolic 或有环境的 producer 保留完整关系并继续普通精确验证。其它 constructed 捕获、Function 跨 GO 的 Sendable、NO_SUSPEND、私有可见性及资源责任不因这一有限能力解除。

捕获环境在构造时取得每个值的逻辑副本，失败不发布部分函数值；复制函数值共享不可变环境。string 保持值语义，Atomic 保持同步身份，函数捕获保留原有执行准入。环境不得保存调用方帧指针。最后一个函数引用释放全部捕获及代码租约；嵌套环境清理不得随捕获深度递归消耗宿主栈，也不得为清理再次分配。

间接调用仍发布同一可恢复 CALL action，携带借用的函数值；唯一帧驱动器把环境前缀和显式实参复制到新帧。在新帧完成拥有前，调用方帧继续保活环境；挂起、抛出、取消和返回沿用统一清理。宿主函数调用入口同样保留捕获和实参，再释放前次结果。实例 stop/free 撤销执行准入，但外逃环境和值仍可读取、复制和释放。

该内部合同不把 var 变成按值捕获，也不授予 Sendable、noescape 或 no_suspend。普通 var 的共享 cell 及源码闭包生产入口须分别接通并验收；内部构造通过不代表源码闭包完成。唯一现行协议由§17.6列出的实现常量定义，旧版本拒绝。

### 17.19 XIR 共享捕获 cell

内部cell类型编码为`0x40000000 | 元素类型`；元素是非unit普通值类型或作用域内类型参数，不允许cell嵌套。它是实现能力，不是源码类型或Sendable证明；公开callable签名及模块槽不暴露cell，私有实现的捕获参数前缀可携带cell。Checked替换保留包装并复验元素，Lowered只接收闭合元素。局部绑定是其自身类型的根，不是cell：LOCAL_NEW声明根并接管初值，初值另有所有者时先COPY；PLACE_BORROW从根得到cell，供捕获、ref实参和模块槽使用。PLACE_READ产生拥有式逻辑副本，PLACE_WRITE先复制新值、再交换并drop旧值；失败不改变内容。

普通var捕获保留同一共享存储身份，所有别名看到相同更新；读取结果自身仍具有值语义。cell RC始终原子，但内容访问只获当前Instance单宿主线程准入，不授予跨worker或原子换值承诺。cell内函数与捕获的cell必须属于同一实例值域，不能经cell绕过函数能力的实例隔离。最后引用释放使用现有无分配工作链处理内容，不递归销毁环境。强环可以形成，由程序断开（§16.3）；不引入收集器。

当前唯一协议遵循§17.6，无旧版本读取或ABI适配。源码var不得以快照冒充共享cell。
### 17.20 定宽整数运行时基础

统一无分配整数核心显式接收8/16/32/64位和符号；有符号payload符号扩展，无符号payload零扩展，u64保留全部64位。非规范payload和非法宽度拒绝。算术、比较、显式转换及§3.3.2移位遵循§2.3.1；失败返回状态并将数值输出清零。当前i64的VM与native路径均使用该核心，旧入口已删除，现行调用ABI拒绝旧native条目。Checked与值/Program边界遵循§17.6。本节确认运行时基础；八种整数的XIR、显式cast、同符号运算提升和输出接入见§17.21，完整上下文推导与其他容器仍OPEN；Array子集见§17.26。

### 17.21 类型化定宽整数XIR

整数类型ID为i64=2、i8=5、i16=6、i32=7、u8=8、u16=9、u32=10、u64=11。唯一CONST_INT与算术/比较/移位INT操作族替代旧i64专用名称；CONVERT_NUMBER显式转换具体整数，所有指令继续检查类型、值角色和支配。算术两侧及结果类型相同；比较两侧同类型并返回bool；移位保留左类型，计数可为任意整数。无约束T不能通过特化获得算术资格。

常量和边界值保持规范payload；copy、phi、调用、模块槽、cell、callable签名和输出保留精确类型。存储宽度/对齐为1/2/4/8字节，frame仍为8字节，boxed/参数/结果仍16字节且8对齐。无符号输出按完整无符号十进制解释，u64全一位型为18446744073709551615。输出预算及一次发布不变。仅接受§17.6的现行协议，旧包与条目拒绝。源码已接通八种类型名称、具体整数as、已定型操作数的同符号宽化、原宽度一元运算/增减、共享cell、模块状态及print。nullable cast、bool/rune/float与无约束T转换拒绝。直接整数字面量与赋值/参数/返回宽化见§17.22；完整推断、浮点和其他容器仍OPEN；Array子集见§17.26。


### 17.22 整数上下文与无损宽化

声明注解、赋值目标、已声明返回类型、普通/间接调用参数（显式泛型替换后）给出唯一上下文。直接整数字面量包含括号和一次直接负号；无整数上下文时默认i64，有上下文时先检查数学值范围再产生该类型常量。因此u64最大值与i64最小值不经过宿主有符号溢出；负零可表示为无符号零。已有类型的表达式仅同符号向更宽整数转换，不隐式窄化、改符号或把无约束T当整数。转换显式进入CONVERT_NUMBER，仍由Checked复验。推断返回类型的闭包不从外部调用签名获得未经实现的推断权限。

二元算术/比较中的直接字面量由另一已定型操作数获得上下文；两侧均为直接字面量时采用外层整数上下文，否则默认i64。只由字面量组成的操作数同样取另一操作数的类型（§3.3.1），含有已定型值的子表达式不从外部取得类型。作用于这类操作数的一元运算可用外层数值上下文，已定型一元操作保留其操作数类型。移位左侧直接字面量可用外层上下文，但计数独立定型，不因左侧窄类型而拒绝256或负数；结果仍按§3.3.2处理。复合赋值的非移位RHS采用绑定类型；先读取左侧快照，再执行RHS，成功才写回。显式as的输入独立定型，`200 as i8`继续环绕，不变为越界字面量错误。唯一例外是超过i64正范围且仍可由u64表示的直接正字面量（包括括号）：它保留完整u64幅度作为转换源，再按目标宽度取模；负字面量不借此绕过i64下界检查。

有明确上下文的条件表达式分别检查并宽化分支，在各自前驱块产生转换，运行时只执行选中分支；无外部上下文时先分别定型两个分支；同符号整数取较宽类型，在对应前驱路径显式转换再由PHI合流。直接分支字面量仍独立默认i64，不从另一分支暗取窄类型。其他类型仍要求相同，本节不声称完成union或通用分支类型推断。普通/间接调用保持callee先于按序实参求值；仅无副作用的直接字面量允许延后产生IR以取得另一操作数类型。未调用函数和泛型定义体照常检查，不以实例化绕过约束。此批只扩展源码生产者，已有XIR操作语义、wire与ABI版本不变；浮点、完整推断和其他容器仍OPEN；Array子集见§17.26。


### 17.23 二进制浮点转换基础

CTFE 的整数位浮点核心显式接收IEEE binary32/binary64位型（binary32高32位必须为零），整数侧沿用位宽/符号与规范payload。整数到浮点、f64到f32采用round-to-nearest ties-to-even，溢出为带符号无穷，保留subnormal渐进下溢和负零；f32到f64精确。任意NaN位型统一为正canonical quiet NaN（f32为0x7fc00000，f64为0x7ff8000000000000）。同宽转换也规范化NaN。

浮点到整数先向零截断再检查目标完整范围；(-1,0)可转unsigned零。NaN、无穷或截断后越界返回RANGE；非法宽度/编码返回BAD_ARGUMENT，失败清零输出。比较返回less/equal/greater/unordered，任一NaN为unordered，正负零相等；负号翻转非NaN符号并规范化NaN。全部通过整数位运算实现，不分配、不执行宿主浮点运算/转换、不更改宿主舍入模式或异常标志，也不依赖旧scalar标签/生成元数据。

此处只确认共同转换/比较/负号基础；XIR类型、packet、layout及源码执行边界见17.24；浮点算术和typed output按§17.27准入，不能以辅助函数测试代替VM/native浮点贯穿。17.24修订唯一准入版本，完整浮点与跨平台资格仍OPEN。


### 17.24 XIR 浮点值与执行边界

运行 f64 接受全部 binary64 位型，含带符号、任意 payload 的 quiet/signaling NaN；运行 f32 高32位为零，NaN 仍只准正 canonical quiet NaN。
CONST_FLOAT 是独立 wire 编码边界：两精度的 NaN 常量仍必须正 canonical quiet，不能因 runtime f64 扩域接受非 canonical 包常量。
存储为4/8字节，SSA/frame 为8字节，boxed/参数/结果为16字节且对齐8。
CONST_FLOAT、NEG_FLOAT、六种浮点比较与唯一 CONVERT_NUMBER 经同一 Checked/Lowered 管线执行。
CONVERT_NUMBER 原子替换先前仅限整数的转换指令；浮点转整数先截断再检查完整范围，失败为 NUMERIC_RANGE，清理后结果为 unit。
NaN 的 EQ 为 false、NE 为 true，其余关系均为 false；正负零相等。数值范围和转换遵循17.23；现役硬件 F64 执行遵循 §2.3.2 的默认浮点环境前提，不保证保存自然产生的异常标志。
源码接受显式数值 cast、浮点负号/比较、f32 到 f64 隐式宽化及条件合流；整数/浮点混合必须显式 cast。
拷贝、槽、cell、闭包、泛型实例、参数/返回、Tuple/Array/Nullable/已准入名义存储与挂起保留合法值的精确位型；跨界仍核 exact 类型、arena、owner 和既有执行权限。浮点比较遇任一 NaN 为 unordered（EQ 为 false、NE 为 true、有序关系为 false）；整数 payload 搬运不能暗中 canonicalize。十进制字面量及精确整数上下文准入见§17.25；算术、浮点转换和负号的 NaN 符号和载荷不保证；位串、打印、哈希和原子比较观察统一 NaN，浮点输出见§17.27。内部 payload accessor 不得在没有 F64 类型事实时把整数位型当作 NaN 规范化。
唯一协议版本遵循§17.6，旧版本拒绝，无兼容路径。

### 17.25 精确十进制字面量

十进制浮点token的完整拼写由AST拥有；共享转换不截断输入，不使用strtod、locale或宿主浮点指令。按目标binary32/binary64精度一次ties-to-even舍入，溢出为带符号无穷，渐进下溢保留负零；所有指数位和分隔符仍验证。固定大整数保存有理数，1152有效数字及非零尾标志足以区分所有IEEE舍入中点；不把缓冲截断当作数学截断。
无唯一浮点上下文默认f64；注解、赋值、已声明返回和实例化后参数直接选f32/f64，括号及直接负号保留上下文。已成形f64不隐式窄化。直接整数处于浮点上下文时必须完整精确可表示；显式as允许舍入。泛型定义仍先按声明约束检查。格式化保留原始拼写，AST拷贝复制到目标owner。现有CONST_FLOAT、Checked复验与唯一Lowered执行不变，浮点算术/输出按§17.27准入。

### 17.26 XIR Array值与源码边界

`stdlib/types/array.xr`的`struct Array<T>`是此声明族的唯一源码权威。编译器、成员适配器和API清单消费同源结构化声明；当前32成员的26项操作准入及六个未准入方法见§14.7，不能把旧批次的20/23项记成当前清单。Source先查找准确public成员声明，再按准入native operation/recipe identity选择实现，query保留声明身份与CALL引用；不按名字另立执行表。索引读写使用相同操作，全局`len`独立按core intrinsic身份解析。词法、模块和import解析先于prelude，用户同名函数仍为普通函数。完整安全与性能资格须实际批次验证。

源码准入显式`Array<T>`、同类型元素字面量、有Array上下文的空字面量、普通赋值复制、参数、返回、局部及入口模块状态。空字面量没有元素上下文时拒绝。元素从左到右求值，使用既有上下文类型规则；嵌套Array与函数元素遵循统一构造类型池的可复制、可存储准入，unit、内部CELL、视图和未准入的不可复制资源不能成为普通元素。`Array<T>`泛型体在定义处按约束检查，在Checked上特化后复验；普通实例在Program封存前完成，不能按具体实参补造定义处未证明的能力。其他容器与用户struct/class声明族仍须分别准入。

Array复制保留独立逻辑值，无需显式`copy`或`move`。共享backing在写入前取得独立存储，独占且容量充足时可原地修改；紧凑元素存储使用唯一类型布局与copy/drop规则。const与READ参数不能成为可写接收者；把其可复制值保存到普通局部var后，可修改该副本。backing是否独占不授予写权限。已有多模块可见性与库模块可变状态限制继续生效。

§7.3 的死实参所有权转移当前覆盖元素为定宽标量或 String 的 Array 形参，以及无类型化错误的直接调用。被调函数对这样的形参有拥有式使用时，另有一个以该形参为消费参数的入口；直接调用一律经此入口传入实参的一份拥有副本，消费入口在入口块收下这份引用。实参在调用后死亡时，LIR 的所有者合并把这份副本与调用者自己的所有者合成同一引用，调用后仍被读取的实参保留副本。VM 与生成 C 执行同一份 LIR 事实。String 与 Map 形参、带类型化错误的调用和函数值调用仍按复制执行。

跨分配域写入不能把当前执行域的敏感身份植入外域可复制容器。既有有预算的准入遍历在同一次访问中汇总实值的 Cell、Function、Class 与 Task 身份，不增加未计费类型遍历或第二次实值遍历；Error 按实际 enum backing 的活动载荷检查。写入含这些身份时，Array SET/PUSH、独立 struct SET 和字段/索引路径上的全部外域可复制祖先先取得当前准入域拥有的新存储，包括独占且容量充足的 backing。Cell/Class 保持身份语义和原域权限，不以复制放宽准入。纯标量/String 聚合保留原可用的原地路径，纯 String 外域独占余量写入仍零分配。准备、复制、峰值和累计费用使用原账本；失败保持旧值与别名。独占 SET 重定位实际转移新槽所有权，先发表完整新值，再执行旧槽释放回调；清理不临时分配。本规则保护已覆盖的敏感写边，不证明 Task 跨域完整闭环、任意 Source 图可达性或所有循环已被处理。

已准入的可复制 struct/enum 可作为 Array 元素，元素及嵌套值字段按封存的唯一布局 inline 保存；只有 enum 活动载荷持有所有权，不以逐元素 boxed 指针替代聚合步幅。共享存储分离直接复制字段并保留叶子所有权；独占重定位转移已有所有权。读取在既有值边界物化独立拥有的结果，需要接收分配域时按该域计费；失败释放已完成字段和未发布父对象。零大小聚合仍有类型化 backing 与 i64 范围内的逻辑长度/容量，数据区零分配。最终释放使用预留遍历空间和迭代释放工作链，不依赖临时分配。此准入不授予额外可见性、构造、回调或写权限，也不表示嵌套字段/索引地点写回已准入。

GET及索引读返回独立拥有的元素，并保留索引求值前选定的接收者值。SET、索引写及PUSH先确定支持的根绑定，再按序求值实参，最后读取该绑定当前的Array；RHS重绑根后，写入针对新值。`a.push(a[0])`有效。越界严格要求`0 <= index < len`，否则产生E0430并保留有符号index与实际length；初始化期间的失败保持原有粘滞语义。set/push返回unit，索引赋值不产生值。失败不提交本次修改，但不撤销此前实参求值的副作用。len只借用接收者，以有界常数工作量读取长度，不分配或遍历元素；GET对嵌套函数元素的传递准入可能分配有界scratch。

返回的Array拥有所需TypeArena与backing寿命，可在原调用、Instance和Program宿主句柄释放后继续读取、复制和释放；纯Array不为类型元数据反向保留Program代码。同Program的纯Array可在Instance间按值传递；不同arena即使数字类型ID相同也拒绝。函数元素仍须通过真实存活的执行gate，Array包装不增加调用权限。新分离或增长存储计入当前接收Instance的物理分配域，已有存储仍由原域记账；准入、元素搬移及调用工作遵守累计预算。最终释放按实际owner归还物理存储，不按嵌套深度递归销毁。

源码查询快照独立拥有Array类型节点、成员签名、泛型声明owner、源码位置及内容身份，编译会话释放后仍有效；查询不重新解析、推断或执行。原生声明的查询来源不产生可执行initializer。失败的私有、别名或未准入成员查找不发布成功绑定；资源失败不发布Checked或快照。查询中的core len记录其稳定身份，未知源码来源保持未知。

源码调用观察额外拥有规范实参推导及转换完成后的直接调用显示签名：实际替换的参数向量、真实接收者前缀和结果类型。残留类型参数保留调用方声明owner及真实参数名；有序名称向量独立拥有，不从序号合成。附件校验声明参数数、接收者身份和类型表达式，深复制到接收快照，失败原子回滚且不重置原资源账本。签名查询结合这些观察、声明名称及参数模式，不重复推导。间接或尚未准入的原生调用观察保持未知。这些显示事实不构造可执行调用，也不授予Final或效果权威。

已准入的Array调用还保存实际实例化owner、检查及转换后的显式参数类型、结果和原生声明的optional/variadic标记；不为原生值操作虚构receiver参数。参数名来自受治理的原生声明，附件独立核对原生owner/member身份、名称、源码路径、内容指纹、位置及参数数，不能仅凭显示标签或同名用户类型绑定。查询消费者按真实variadic末参数选择活动参数，跨入口合并还核对声明来源；原生来源不虚构编辑器文档版本或跳转URI。

原生声明的开放Array<T> schema只属于拥有式查询类型池。成功Checked后，查询投影保留全部可执行类型ID前缀，并复用已有规范开放节点或追加独立查询节点；不把声明schema插入可执行类型池。Array recipe中的临时存储保留已检查receiver元素的声明类型界限，不作为新的用户类型推断变量。此边界不授予执行、构造、Final或效果权限。

assert 和测试断言的已检查调用观察保留INTRINSIC声明族，不伪装普通函数。附件接收这些已知签名前，核对治理的稳定ID、名称、参数数、Unit结果及泛型参数数、真实名称位置，以及唯一内建源码的memory模块身份和带域及长度边界的内容指纹。来源检查复用模块身份和指纹算法，资源失败保持附件未发布，不重置接收账本。查询事实不建立内建执行绑定，也不为memory来源虚构文件URI。

源码声明显示事实还独立拥有定义作用域中的真实有序泛型名称，包括方法和闭包的实际外层前缀；缺失名称保持明确不可用，不从类型参数序号合成名称。接收端校验名称向量、参数数与声明族，并深复制全部字符串，附件失败保持原快照和资源账本。只有带初始化器且没有显式类型注解的变量或常量声明可带推导绑定标记。只读类型提示使用该标记、Checked 类型及真实名称位置，按严格 UTF-16 的半开区间筛选，拥有完整未截断标签；它不重新推导，也不建立函数效果证明或宣告公开 inlay handler 的完整资格。

参数提示的语法输入独立拥有最终 AST 中可达的已完成调用及完整实参 token 范围，包含括号、显式访问标记和多行 token；恢复解析中丢弃的调用不发布。数值位置、真实变量选择、URI、版本和规范内容指纹在原账本上拥有，语法会话销毁后仍有效。只读查询核对同一账本和精确文档身份，再从已检查的调用目标、真实声明参数及模式构造完整名称标签；不从显示签名反向解析或重推导。原生参数可来自治理声明而无独立 token 位置，内建 memory 来源不虚构文件路径或编辑器 URI。显示结果拥有目标声明族、原生身份、模块身份、路径、内容指纹及真实名称范围，不能仅凭同名标签跨根合并。没有确定调用目标或真实参数事实时明确不可用；这不授予合法 MOVE 正向、一般 Final、完整效果或公开 inlay 过程资格。

多根参数提示必须比较真实目标来源，包括可用时的声明编辑器 URI、版本与严格 UTF-16 选择范围，以及规范模块身份、内容指纹、路径、声明族、原生身份和实际名称范围；不同根中的局部模块序号不构成身份。只有包含调用文档的根参加比较，任一来源冲突均原子拒绝，空结果仍参加一致性判断。跨账本根在访问其事实前拒绝。拥有型参数请求捕获 range、开放文本和参数名称配置，在线程工作开始前即可销毁所有生产者；配置关闭仍校验 UTF-16 坐标。结果只在原请求身份、版本和取消状态仍有效时发布，不写入语义 token 缓存。准备中的参数请求不替代公开 inlay 对类型和效果事实的完整要求。

类型提示另外拥有不依赖局部类型或声明序号的显示身份。编码观察已检查的 builtin、真实泛型 owner、复合类型节点、callable flags/modes、实参及字段类型，名义类型附规范模块身份、来源指纹、真实声明及编辑器版本；循环图以有限活动路径回边表示，不重推导。多根类型 JSON 在任何提示产生前核对完整请求文档内容和版本，再比较标签、位置和实际类型身份；空区域也不得放过文档版本冲突。准备中的同一绑定提示请求同时捕获类型与参数开关，在原账本内生成独立 JSON，并以有界稳定归并排序按位置和提示种类发布；任一步失败释放两域准备而不发布部分结果。公开 inlay 对完整效果证明的要求保持。



此子集的Windows源码VM、native、混合条目及Checked重载按独立预期验证两模块字符串程序，输出为`red\nblue\n2\ngreen\nblue\ngreen\n3\n`；实例隔离、结果寿命、初始化越界粘滞与分配失败物理释放另有断言。输出golden不替代OOM、retain、工作预算或全量sanitizer门。完整批次资格仍要求受影响目标重建、回归、合同和sanitizer门；本节不声明这些完整门或macOS已通过。

其余13个Array成员以及尚未接通的capacity、切片、ptr/mutPtr和iterator方法族仍须分别准入；不因已有recipe的冻结而自动完成。完整move、用户结构体族、跨Program结构导入、stdlib Checked/native包发布及旧链最终删除不由本节完成。源码Array for-in沿既有拥有式快照合同，不能视为iterator API资格。唯一现行协议仍由§17.6的实现常量定义，无旧reader或兼容接口；本节合同同步不宣称完整安全或全回归通过。

### 17.27 浮点四则与 typed 输出

ADD/SUB/MUL/DIV_FLOAT 在历史引入时编号70–73、OP_COUNT为74；现行opcode编号以唯一实现表为准。stage mask为7，两个输入及结果为同一具体f32/f64，其他字段为零。唯一Checked语义、schema及值/调用/Program版本由§17.6的实现常量定义；新增准入规则拒绝旧语义包，既有值与调用布局不变。普通泛型必须在定义处取得具体数值证明，特化与复验不授予额外权限。源码四则和复合赋值沿既有求值/提交顺序，f32/f64混合先精确宽化，typed整数与浮点混合、浮点余数和位运算拒绝。

现役 F64 的 LIR→C 直接生成 double 四则、比较和负号，寄存器 VM 执行同样的硬件运算；两端禁止 FMA 或重排，程序入口须为 nearest-even 且保留次正规数。执行器不主动改舍入/FTZ/DAZ 控制，不逐运算保存或恢复异常标志，也不逐运算规范化 NaN。有限结果、subnormal、负零和溢出无穷按原精度舍入；零除零、无穷除无穷、零乘无穷、异号无穷相加和 NaN 输入产生 NaN，但其符号和载荷未指定。有限非零数除零为带符号无穷，不是整数除零 fault。CTFE 在硬件浮点合同之外继续使用整数位内核，保留其 canonical NaN 黄金数据；这不恢复运行热路的软件运算。

PRINT/OUTPUT按§17.24接受合法运行f32/f64值，包括全部f64 NaN payload；所有NaN文本仍为`nan`，不会修改输入位型。有限非零数使用原精度最少有效数字往返十进制：同长度候选选最接近者，精确中点取末位偶数，不通过先宽化f32决定格式。最短系数无尾零；十进制指数k在[-4,16)时用普通形式，整数结果加`.0`；其他值用一位整数部分、小写`e`、显式指数正负号且无冗余指数零。特殊值固定`nan`、`inf`、`-inf`、`0.0`、`-0.0`。全部ASCII、固定整数空间、无堆分配；单值32字节缓冲包含终止符足够。宿主locale、舍入模式及异常标志不影响结果。

输出仍先完成所有参数求值，再验证预算、渲染整组并一次发布；失败不发布半组，沿用OUTPUT_ERROR和清理责任。上述合同不代表完整源码、默认产品、安全或跨平台资格已通过；这些必须由重建后的独立VM/native/包消费者/混合程序、所有权与物理释放、失败注入和批次门逐项证明。

### 17.28 Class 字段定义证明与 Unit 模块槽

普通 class 的 T 字段在真实声明 owner 下按既有可复制/保存前提检查，不增加 Scalar、Copyable 或 Sendable 条件。内联与 where 条件保留为同一条件表示；定义处符号字段留在 Checked，实例替换完整有序实参、复验来源后再 Lowered。闭合载体能力与泛型证明分开，未实现载体不伪装成约束失败。显式 final 根 class 的构造、private/const、must/may 和 no_suspend 规则继续适用。class 是身份复制边界，字段 GET 产生拥有式逻辑快照，整体 SET 为所有相同身份的引用可见。

Unit 模块声明有真实 owner、slot ordinal、known 类型、mutability 和发布位。Unit INIT/STORE 的唯一编码有零 value operand，两 args 都为零；LOAD 仍执行发布与权限检查，不产生 payload SSA/frame。RHS 效应、yield、throw 与清理执行一次，成功才发布；const initializer 一次规则、mutable root 规则、失败粘滞和逆序回收不变。推断的 `const x = Task.yieldNow()`、显式 `const x:()` 和默认 `var x:()`在本族准入，`const x:i64 = Task.yieldNow()`拒绝。Unit marker 的 Sendable 证明不顺带开放普通参数或泛型保存。

### 17.29 有限内联 class 字段与物理所有权

本族仅准入无循环的 inline struct/enum 字段图，叶子为现有数值/bool/string 和 Array<i64>/Array<string>。闭合字段图通过同一有界能力遍历；Source 完整收集字段后检查，真实临时 scratch 退款，work 累计扣减。普通 T 的合法语言域不缩减；未 reify 的泛型 inline 字段、nested Array、callable/Cell/Error、class 引用图、资源和视图仍是明确的未实现边界。

GET 的唯一四参数 runtime 接口显式接收实际 arena、work/scratch 和可选分配域。scalar/string/Array handle 纯读不分配，保留的 metadata 可在 Program/Instance 销毁后使用；inline 快照物化需要调用方 live domain，新字节记在该域，已有叶子仍向原 backing owner 退款，不授执行权限。SET 使用同一拥有式事务准备机制，完成所有可失败步骤后，在无可观察中间态的提交区释放旧字节并发布新值；失败保留字段、别名和旧快照。NEW 不发布部分 this。对象创建时预留释放帧，drop 对实际活动 enum payload 迭代释放、零新分配，退款至真实 owner。该无环子集不证明完整 L0/weak/L2 残余图回收。

唯一当前协议由§17.6实现常量定义；旧 value target、旧有效摘要 Checked 包及同 Program 的旧 embedded proof 必须由实际 seal/read 拒绝，不保留旧 GET、别名或第二 reader。独立 VM/native/packet/mixed 预期、真实旧缓存、逐 OOM、拥有结果寿命、物理释放和完整适用安全须分别验证；本节不声明完整语言、stdlib 同源配对发布、默认产品或跨平台资格通过。

### 17.30 无入口 Checked Library 与真实导入

编译期 Module 显式携带 PROGRAM/LIBRARY kind，不能从 entry 哨兵推断权限。Library 保留真实声明、初始化函数、imports 和定义处约束检查，从 inventory 起不分配用户 entry；它可以拥有式检查、复验、序列化和读入，但不得直接特化为可执行 Program、Lowered 或 seal。链接后的 PROGRAM 必须有真实合法 root/entry，普通实例化仍在 Checked 上完成并复验、在不可变 Program 封存前结束。每个 wire module（包括 provenance）编码实际 kind，未知 kind、Library 假 entry、Program 缺 entry 和旧格式全部拒绝；不保留第二 reader 或 fake entry。

编译器借用的 opaque catalog 独立拥有已检查库体，完整包摘要、真实 resolver authority、canonical/logical 身份和 source locator 必须匹配。表示在图节点发现时绑定一次，已存在 SOURCE 不能因导入被改成 CHECKED_LIBRARY；匹配的坏库不得回退 AST。未匹配导入继续普通 Source 解析。查询导出事实不授调用权限；私有调用仍按真实声明 owner 拒绝。最终首次 owned Checked 深复制全部所需事实，原 SourceResult/Session/graph/catalog 销毁后仍可复验并执行，不允许用重新解析库源码补能力。

唯一 remapper 先预留全部已使用的目标身份，再复制 body 并重定位 CALL；真实 initializer 可位于输入函数数组任意位置。临时映射按实际 scratch 预留，成功、OOM、work 耗尽或 copy 失败均释放退款；每元素累计 work，永久 body/name 按 metadata 收费。唯一 reader 的 header、摘要、payload 解码和普通复验共同消耗累计 work，连续读取或恶意有效摘要前缀失败也不得重置余额；owned metadata 按唯一发布表示收费，临时 scratch 退出退款。此 reader 合同不声明 Source 所有阶段预算已经统一。

Source 构建上下文的 metadata_bytes 是唯一真实剩余余额：SourceMemory 的完整 header/payload、保留的声明 manifest、Library/implementation 复验及 query 快照复制使用同一余额；成功拥有存储即扣减，不再以另一累计 allocated 计数相减。失败不得用无符号下溢恢复额度或继续越额分配。临时 Source arena 提前释放不返还累计 metadata 费用；已有 scratch 临时映射退款政策不变。最终 Built→Checked 检查仍采用独立阶段预算，整个 Source 多阶段累计预算尚未完成，不以此修复宣称统一。

首个库导入实现边界为同目录 file-backed script authority、单模块、零参数 Unit/i64 和 CONST_INT/ADD_INT/CALL/RETURN；尚未接线的表明确拒绝，不收窄语言的合法泛型、nominal、接口、默认参数或 export const。完整 canonical remap、声明/default helper 事实、公开 const 权限、包认证、stdlib 同源 Checked/native 配对及缓存命中/miss仍须同一管线实现和独立验证。有限导入闭环的 Source/packet/native/mixed、实例、逐 OOM、物理释放及真实旧身份拒绝，不代替完整语言、安全或产品资格。


### 17.31 参数默认值的Checked目的关系

参数默认值在原始Built/Checked的唯一拥有式DefaultTable中记录真实owner、完整形参序数和helper身份；不从名字、Source私有ID数组、query或导出顺序推断。所有记录和未调用默认体在声明作用域检查。helper零runtime参数、非export/entry/init/cleanup，持有owner同构的完整nominal-parent加method-own参数/约束和精确形参结果类型；作用域可引用声明方私有名称，不能继承构造/清理或body效应承诺。helper内部合法defer子函数仍遵守普通清理来源。

Built/Checked的CALL_DEFAULT和INVOKE_DEFAULT先检查caller对owner的完整约束、模块/成员及构造权限，再按owner/ordinal从表解析helper；普通CALL/INVOKE/FUNCTION_REF不能直接获得helper权限。存在局部错误处理时，默认计算使用INVOKE_DEFAULT及普通成功/错误continuation、结果/错误投影和拥有式清理；错误不得绕过catch，也不能因调用owner成功而被吞掉。CALL_DEFAULT的targets保存owner/ordinal，INVOKE_DEFAULT的args保存同一声明元数据、targets保存真实CFG边；元数据不是SSA操作数。两者均无runtime实参、immediate为0，保留完整泛型向量及精确形参结果类型。所有现有本地自由函数、static、READ、构造器及泛型默认族原子迁移，导入首族的有限接受域不降低本地语言合同。

特化使用现有Checked实例收集及逐指令Origin来源，将CALL_DEFAULT仅变为普通CALL、INVOKE_DEFAULT仅变为普通INVOKE，清除目的元数据并独立复验；错误边及投影身份保持不变。特化Checked/Lowered不保留第二实例默认表，唯一原表深拥有于provenance.source；按相同caller/instruction位置重算owner/ordinal/helper和完整参数向量，精确验证对应操作和CFG边，不接受同签名替代、角色标签或存在任意provenance的权限豁免。局部catch沿错误continuation推导，不能按普通CALL直接逃逸汇总。全显式调用的generic owner不为表存在强制实例化未使用helper。原始有defaults的闭合模块也走同一特化管线；Lowered拒绝残留目的操作，runtime没有另一默认值解释器。

表、wire、clone、来源和canonical remap统一计实际metadata/scratch/work并在失败不发布；只在Program封存前完成普通实例化。新格式包含每个module及嵌套来源的默认记录，旧格式拒绝。实际单一schema/semantic及runtime ABI由§17.6所述实现常量承担；新增编译期表或操作不机械增加公开runtime ABI，但同ABI旧mandatory proof仍须在真实消费者拒绝。完整能力只有新鲜VM/native独立预期、来源销毁后寿命、每个真实故障点/物理释放和批次资格通过才成立。

### 17.32 多输入 Checked Catalog 与库字符串

有限库导入沿§17.30的同一Catalog、reader和Source remapper扩展，不能建立第二链接或运行路径。唯一构造接口为xr_xir_compile_library_catalog_new(context,inputs,size_t count,output)，替换旧单输入签名；唯一资源视图为xr_xir_compile_library_catalog_resources(catalog,size_t *count)，删除旧单资源接口。构造要求output、非NULL inputs及count>0，失败保持output；没有库由SourceRequest的NULL catalog表示，不分配空拥有对象。视图要求非NULL count，先写0；NULL catalog返回NULL，成功借用真实连续只读数组至catalog_free。count=NULL返回NULL。Catalog独立拥有每个Checked artifact和全部身份字符串，不借输入包、输入结构或调用方文本；资源数组和artifact owner数组分别零初始化并按真实存储收费，任何部分前缀失败均完整销毁，全部成功后只发布一次。

每个input仍是独立无依赖的单模块SCRIPT Library和单leaf逻辑路径。真实authority、完整包SHA、既有canonical身份算法及声明身份必须一致；相同canonical无论内容相同或不同、authority或physical root相同或不同均BAD_STRUCTURE，不去重、不选择首尾、不另造(canonical,root)键。不同canonical可共享authority，实际resolver仍逐次验证精确authority，匹配坏库不回退AST。多个input不表示已实现Library间依赖、包认证、泛型或完整声明链接。

构造只建立一次实际remaining预算。count存储的乘法/加法溢出、metadata容量及count<=remaining.work先于任何input解引用；container、两个数组、真实文本、每input hash、read_remaining、shape和重复检测累计消费同一余额，不逐项重置或双扣reader拥有存储。每input访问和每重复候选比较至少收费1；实际所比较的字节另按字节收费，允许有界pairwise扫描但不得有无收费二次循环。临时scratch所有出口释放退款，累计work/metadata不退款。成功输出是全体原子发布，不存在部分Catalog。

有限Catalog准入STRING与现有i64形参、Unit/i64/STRING结果，在原CONST_INT/ADD_INT/CALL/CALL_DEFAULT/RETURN集合中仅增加既有CONST_STRING/CONCAT_STRING。Unit形参、构造类型、泛型、slots、implementation、provenance和依赖仍属于未接线域；本片不顺带准入INVOKE_DEFAULT或错误CFG，也不收窄语言的完整合法集合。所有定义、未使用literal、私有/default helper仍由普通Checked验证器检查；普通调用与默认目的权限保持§17.31。既有literal长度wire、STRING指令和runtime语义不变，没有新增proof权限事实或runtime载荷；保持唯一Checked21/53与Program25/Value15/Call19。若实现暴露真实语义或布局变更，须先重新分析并冻结，不能机械沿用该结论。

Source用唯一不发recipe的source_literal_append(ctx,node,bytes,length,&id)管理既有literal表；本地AST和已经拥有的enum文字保持原借用寿命，原source_string_literal仅append后发原CONST_STRING。非法长度、count、非空NULL及增长溢出先拒绝；合法append收费1，vector增长搬运按实际旧count收费，容量保持首次16/其后倍增；失败不发布count或ID。导入每个非空literal先按精确length在SourceMemory拥有并按length计copy work，再append；空literal为NULL/0，不分配payload，不使用strlen、终止符或内容去重。metadata经§17.30真实余额扣完整header/payload，不恢复allocated影子账本；Source提前释放不退累计metadata，Query无runtime literal表也不新增权限接口。

同一SourceLibraryMap记录literal_begin/count，按原库顺序追加无去重区间。CONST_STRING原ID须非负且先小于该库自己的count，再经溢出检查加入目标begin；最终merged表中的合法位置不能挽救原库越界ID。CONCAT_STRING仍使用SSA操作数，CALL_DEFAULT沿唯一function/default映射。原函数scratch map全部出口退款，next_function只在整库复制成功后提交，部分builder不得发布Checked；普通语义失败的query snapshot遵守既有complete合同，不能笼统要求全部snapshot为NULL。

资格须包含两个真实库各自literal0且字节不同、反转Catalog输入顺序后的固定结果、默认与显式STRING、私有helper拒绝、原OwnedChecked在所有producer销毁后执行、Source/独立packet VM/真实native/mixed、双Instance、Program销毁后按length读取拥有结果及最终physical0。低层空、UTF8与a\0b三字节literal须四消费者保真，源码parser的NUL拒绝保持原规则，不能当新源码语法。独立手工包与双层有效重hash攻击覆盖原ID越界但merged合法、unused坏UTF8、长度/计数溢出、身份/authority/摘要及重复canonical；逐新真实OOM、第二库失败释放首库、累计预算exact/minus1及scratch退款均验证。保留既有全部默认/来源/预算/故障测试。本有限增量不替代可变库状态隔离、stdlib配对cache命中/miss、完整产品安全或最终旧链删除。

### 17.33 有限 typed 值相等

`Equal` 和 `Comparable` 在定义处检查，内联约束和 `where` 条件取交集，完整保留接口的有序实参。`==`、`!=` 和 `expectEqual` 使用 §3.3.3 的值相等关系。`Checked` 特化时替换类型形参，不能等到特化后再检查泛型函数体。用户类型的运算符静态解析为普通函数调用，任何一端都不需要通过 C 回调用户代码。

在约束标记中，`Equal` 的掩码为 `4`，`Comparable` 的掩码为 `2048`。定义处须复验约束来源。内置的 `EQUAL` 操作阶段掩码为 `7`，接受两个同类型的 `VALUE`，结果为 `BOOL`。立即数只能是 `0`（相等）或 `1`（不等），其余闲置字段为零。只有相等判断成功后才对 `!=` 的结果取反。旧版包即使重新计算了摘要，也必须在分配主体之前拒绝。以下资源和失败规则适用于这项内置操作，完整语言域见 §9.2。Checked 格式与版本规定见 §17.6。

FLOAT保持IEEE NaN不等与正负零相等；STRING比较完整length/bytes；Array按length/索引
逐叶比较，相同指针或共享backing不能绕过NaN。比较用有预算显式DFS，无C递归或深度截断false。
唯一 typed helper 由 VM/native 共同消费，borrowed输入不copy/drop，只有OK才发布bool；
BAD_ARGUMENT/OOM/LIMIT保持output和输入owner，所有出口归还真实scratch/domain分配。
STRING字节、Array元素和扩容工作累计计费，超限不能当作不等。

Source/Owned query/clone、默认helper、Library、writer/reader、Checked特化与Lowered复验
携带同一约束身份。不得借旧Equatable、boxed值adapter、名字白名单或第二executor准入。
本族不增加公开Value/Program字段；当前Value16/Call21/Program26由§17.6与§17.34定义，仍须真实fresh布局/provider拒绝和生成C验证。
资格须含独立完整包与valid-rehash、无约束未调用定义、同名用户接口、NaN共享backing、
NUL/深度257、逐实际OOM与exact/minus1、producer销毁/双Instance/physical退款、VM/native/mixed
分别固定预期及中央默认/ASan。原完整断言/容器/CLI、stdlib配对发布与完整安全保持OPEN。

### 17.34 Typed output与显式配置初始化

唯一XrXirOutputStatus为OK=0、OOM=1、LIMIT=2、OUTPUT_ERROR=3、BAD_ARGUMENT=4、BAD_ABI=5；renderer、byte sink及group provider返回同一封闭状态。完整group准备失败不得调用sink；成功最多调用一次，按真实length保留embedded NUL、UTF8、空print换行及长字符串。IO已写出的bytes不承诺回滚。未知status归为BAD_ARGUMENT，不允许bool转换丢失资源失败。

PRINT 失败保留准确的 Call 状态。取消保持既有优先级。物理资源失败走致命出口。

当前 Call ABI 只由 §17.6 的实现常量定义。Provider/Sink 先检查该 ABI 与 reserved=0；无 callback 只接受 canonical 全零。CallConfig/InstanceConfig 先检查现行 abi_version 和 exact struct_size，再读取其余字段。唯一 xr_xir_call_config_init(config,size) 与 xr_xir_instance_config_init(config,size) 返回 CallStatus，失败保留全部 output bytes。CallConfig 的 TimeProvider 由宿主借出，context 必须活到全部接收 Call/Instance 退休；Task 子 Call 从真实 parent 或 root 继承同一 provider。实际 SDK 的目标探针核对布局，单个 Windows 布局不能授予其它 target 资格。旧 entry 在 callback 前拒绝，退休 embedding 符号保持链接拒绝；重编旧对象不构成历史二进制证据。

Checked22/57、Value16和Program26保持各自实际合同；输出接口迁移不授Source/Target/SDK权限，不证明完整安全、默认stdlib缓存或最终旧链删除。VM/native独立预期、每个真实分配失败、准确状态、旧对象拒绝、producer寿命及物理释放分别验证。

### 17.35 平坦 Tuple 解构与模块绑定初始化

平坦 `var` / `const` 模式接受名字或 `_`、精确有序 arity、Unit 与 `(x,)` singleton；RHS 一次求值，全部字段投影完成后再建立各个绑定，闭包捕获沿原引用/拥有合同。空模式只接受 Unit；全 discard 不产生绑定。字段类型和 Sendable/visibility/构造/执行资格沿真实类型与 Checked 定义处约束及特化复验，不能借 Tuple 扩大泛型 Unit 或被包装资源权限。嵌套/rest、数组/对象模式、spread、match 和叶注解在当前入口具体拒绝，继续承接原合法语言目标。

模块绑定没有整组操作。每个名字各用一条 SLOT_PLACE 指出槽位，再用 PLACE_INIT 写入初值：SLOT_PLACE 的 type 是槽位声明的类型，immediate 是槽位序号；PLACE_INIT 的 args0 是该位置，args1 是初值，type=Unit，Unit 绑定没有 args1。解构按名字在模式中的顺序逐个初始化，局部名字同样逐个使用 LOCAL_NEW。PLACE_INIT 只能出现在该槽位所属模块的实际 initializer 中，每个槽位恰好初始化一次；已初始化的可变绑定之后只用 PLACE_WRITE 写入，不可变绑定不能再写。PLACE_INIT 接管初值的所有权。

RHS 的求值、检查和字段投影都在第一条 PLACE_INIT 之前完成；初值需要独立副本时，复制紧接在该绑定自己的 PLACE_INIT 之前。两条 PLACE_INIT 之间不执行用户代码，因此程序看不到只初始化了一部分的解构。某个槽位初始化失败时，模块初始化随之失败并继续粘滞，已经初始化的槽位按所属 State 的清理规则释放。

现行 Checked 版本仍只由 §17.6 的实现常量定义；操作集合变化后，旧版本的包在 header 处拒绝且零分配。完整资格保留 Checked forged-shape、独立 VM/native/mixed 预期、全部真实 OOM/三轴、retain 饱和、取消、producer/Program/Instance 先 drop 与最终 physical0；平坦子片不代替完整产品默认门或完整安全。

### 17.36 Checked Library 普通泛型导入

本节冻结下一导入族，实施与资格尚未完成。沿§17.30–17.32的唯一Catalog、reader和Source remapper接入普通自由泛型函数及私有函数闭包。库自身为单模块、无依赖，TYPE binder只使用现有内建marker约束（无接口见证）；形参/结果为已准入i64/string/bool、Unit结果或该函数binder，操作仍为Catalog已准入集合。无约束参数、显式/推断/转发、所有未使用定义均由普通定义处检查；Sendable不授算术、成员或构造能力。调用方的合法新用户类型可经其接收Checked类型池实例化，不能因库自身没有nominal表而仅允许标量实参。RESULT binder、库自身constructed/nominal、slots、implementation、provenance和依赖仍待实际映射，不开放未接线表或新操作。

真实initializer、普通/私有function先保留目标ID，再用同一SourceLibraryMap重定位CALL、CALL_DEFAULT和literal。每函数Generic的constraints、arguments、parameter_kinds及计数在接收账本深拥有；binder BASE+p保持声明局部序数，指令type_arguments范围归其接收function。块/SSA属于函数局部。SourceContext.has_generics、SourceFunction.generic_owner和query声明的generic count/constraints/kinds对应接收身份；自由函数没有generic_parent，查询不免检查或授访问权限。全部生产者销毁后仍须使用原owned Checked完成特化/复验→Lowered→Program封存，不补AST或运行时实例化。复制计实际metadata/work，所有scratch出口退款、整库成功才发布。实际wire/Checked结构语义或runtime ABI未变不机械涨版本；若暴露真实变更须先冻结并补独立拒例。

准入验收须含private generic helper、两个库binder0/function0、反转输入顺序及改变接收ordinal、显式/推断/转发、新用户类型、未使用坏定义和private外部调用拒绝，销毁producer后的VM/独立packet/真native及双Instance与owned结果。保留原library/string/output门及全部新真实OOM、三轴exact/minus1、取消、物理释放和适用安全。此有限族不宣称完整库状态/依赖、native缓存配对、安装分发或全产品完成。

### 17.37 Checked 标准库出版与普通执行

标准库只提供一份 Checked XIR 语义输入，包含声明、泛型定义、私有实现闭包、模块初始化、效果和所有权事实。库模板是经过验证的输入，不是可执行 Program 授权。Catalog 在调用方累计资源账本下验证完整 Checked body、规范模块身份和依赖；字节摘要不能代替语义复验。Catalog 深拥有物理根，输入和 Source 生产者销毁后仍有效。缺失或畸形的 advertised 输入拒绝，不回退到 Source。

Checked producer 只进行 Source 检查与 Checked 编码，不依赖 CGen、native 编译、object 清单或 runtime SDK；构建 producer 可执行文件本身仍需要支持的宿主 C 工具链。嵌入的不可变 Checked 字节和独立组件 manifest 不包含机器码回调。CLI、LSP、VM、AOT 独立于 native 代码取得同一 Catalog 输入。VM 对可达实例特化、复验、Lower 后按普通不可变 Program seal 接收，不查找或替换标准库函数为 cached native entries，执行期不需要 C 编译器。AOT 将库与用户 XIR 共同交给普通 C backend 编译。

删除标准库 native registry、matching factory、cache lease、配对 build identity、object/C 镜像及缓存专用 seal API；不保留兼容 flag、空缓存或第二执行路径。普通 native 函数、双向 VM/native mixed、共同 Value/Call/Program/Instance、可恢复 ABI、CGen、必要平台 host 和独立验证的 runtime SDK 保留。SDK 的实际 target/profile/ABI 及生成 native 代码准入仍有各自拒绝边界。

Core 只安装 Checked 组件及精确 module/length/digest manifest。SDK 组件独立验证 target、ABI、Source 和 archive manifest；SDK-only 安装不要求标准库配对。组件及规范相对路径在出版前拒绝畸形输入；验证失败保全已有 manifest。真实 Core/SDK/full 安装、搬移、无源码 VM/AOT、用户新泛型类型及缺失/损坏组件需要独立测试。完整标准库交付与删除当前已支持族的缓存是不同完成责任。

标准流写入的测试分别核对 stdout 和 stderr。写入的内容包括 out\0 后接 U+4E2D 的七个字节、err! 四个字节和空输入。另行验证两 Instance、四种 provider 结果、导入 leaf 与用户 wrapper、同名用户声明、producer death、escaped Function/result 寿命和物理释放。只退役 cache match/lease/object-pair 断言。每个实际 preparation、bind/seal 分配故障，资源三轴 exact/minus1、不补账本的 retry、失败保全 take 和零分配 cleanup 仍由普通路径覆盖。W1–W4、可移植 C11、适用 provider/sanitizer 门及既有 generic/library/output 责任全部保留。

时钟和UTC偏移是time模块的四个`@native`私有声明；TIMER_AFTER_MS沿普通已验证操作导入，保留计时器悬挂效果。模块槽照常重定位，不引入本机回调缓存。bare `import time`先按精确authority及logical path选Catalog，源文件损坏或不存在不改变该闭包。源码私有var禁令与322 P1–P3完整退出要求不变。

Checked安装清单唯一采用schema2：每个components条目含role、path、module_identity、length、sha256。各条目的身份和相对路径唯一，旧schema1、空清单、非canonical身份、重复条目、缺文件及错误摘要拒绝；清单最后原子发布。多组件构造共享累计资源账本，临时数组与已接收产物在失败时释放，既有输出保全。

### 17.38 线程要求与效果摘要

函数对线程的要求只来自声明：`main fn` 只在主线程域运行，`pinned fn` 需要一条不变的线程，其余函数可以在任何线程运行。编译器不从函数体推导这项要求，也没有“未知”这一档。

线程检查只在程序树上做一次，每处只看眼前的代码：

- 调用函数或函数值时，周围代码的级别不能低于被调用者声明的级别。
- 把函数值存进变量、字段、元素或返回时，接收位置的函数类型须写出同样的要求；借给普通函数、并在调用期间使用的函数值按调用者的级别检查。
- 库文件的变量属于主线程域，读写它的函数须是 `main fn`。库文件的常量须满足 Sendable。
- 带 `@entry(main)` 的入口文件，其顶层语句在主线程域运行；没有这个标记时按普通代码检查。

`go`、`Thread.spawn`、生成器、`sendable fn` 与 `parallel` 回调的准入由声明和实际捕获决定：不能捕获外层 `var`，按值捕获的值须满足 Sendable。通过类型得到的函数值不影响这项判断。

函数类型的标志共用一个 u32：NO_SUSPEND=1、SENDABLE=2、MAIN=4、PINNED=8、REST=16、C_ABI=32。MAIN 与 PINNED 不同时出现，SENDABLE 不与二者并存，C_ABI 须带 NO_SUSPEND 且不带 REST。类型身份包含全部标志及嵌套签名。转换可以放弃 NO_SUSPEND 和 SENDABLE，不能凭空得到它们；REST 与 C_ABI 须相同；线程要求不在类型转换里比较，由上面的程序树检查负责。两支汇合时保留较严的线程要求和共有的承诺。显式写出的函数类型按字面成立，编译器不会依据实际目标把它改强。

每个函数有一份效果摘要：能否挂起、可能逃出的错误，以及清理代码是否可能启动任务。摘要由完整验证后的 Checked 指令沿直接调用、默认实参、生成器和已注册的清理传播；`go` 的子任务不是父函数的调用边，准备实参仍计入父函数。经函数值的调用按其类型声明的承诺处理。构造函数引用不执行函数体，但所标承诺须由目标函数真正满足；接口方法的实现同样须满足接口声明的承诺。

模块接口指纹包含导出声明的线程要求；私有函数怎样使用模块变量不影响它。求解与查询共享同一资源账本，失败不发布半份摘要，也不改写已有输出。

### 17.39 有界 CTFE 的标量局部存储与短路

编译期执行以完整复验的 Lowered 为输入；bool/integer 普通函数的整个可达直接调用闭包先准入，再执行。LOCAL_NEW、PLACE_READ 和 PLACE_WRITE 使用与 VM 相同的 scalar step 和目标帧偏移；写操作产生 Unit 并继续顺序执行，不是控制流终结。读/写按实际帧访问收费，原 steps、全栈 depth/frame bytes、output bytes 和编译作业累计账本保持；callee 不重置预算，失败不退款并保全规范 Unit 输出。

Source 的 &&/|| 在该局部存储上保留短路语义，经原 Checked→特化复验→Lowered CTFE 求值，再独立重放完整 Source 并检查普通常量 recipe。未执行的纯算术错误分支可以跳过；未执行分支中可达 I/O 仍使整个闭包不准入。根权限或 effect=NONE 不授予确定性。

本节不准入普通 var 生成的拥有型 Cell、owned/path 操作、聚合/字符串导出、未知函数值或 native/Instance 执行；它们需要各自实际类型、生命周期与费用接口及独立资格，不从栈内标量存储外推。

### 17.40 CTFE有界CFG回边与声明身份接收

leaf CTFE接受经过完整Lowered复验的标量CFG回边；PHI在共同scalar edge核中按前驱选择并行复制。整个执行共享原steps/watchdog和编译账本：回边不重置或退还费用，非终结循环在有限steps耗尽时拒绝并保全规范Unit输出。实际Phi前驱、target、offset和签名仍由完整复验检查，执行器不按block ordinal推断可终结性。

CTFE要求实际普通函数声明身份。结构合法但没有declarations/functions表的Lowered不能授予执行资格；leaf/direct-call入口分别拒绝为NOT_LEAF/NOT_SUPPORTED，并保留输出和已消费费用。Module initializer、nominal/cleanup owner、实际不支持的操作及可达I/O仍逐项拒绝，root或effect标志不授予确定性。leaf保持无CALL边界，有限调用使用独立全闭包接收入口。

### 17.41 CTFE的规范Unit返回与普通Source重放

没有值参数的普通Unit结果函数可进入CTFE的实际闭包准入；其Unit RETURN保留零type/reserved/payload，目标逻辑输出大小为零。Unit返回没有SSA存储槽，子调用返回不得向该槽写入；调用者的标量参数与已活跃值保持。Unit不作为普通值参数开放，入口仍按实际类型和完整Lowered身份复验。

Source的Unit comptime结果经同一有限CTFE管线接收，再独立重放为普通Unit表达式，保留站点匹配、覆盖和规范结果验证。空块或末尾为普通语句的块产生Unit，拥有型局部状态继续依赖实际值域接点；comptime块不授予从外围函数非局部return的许可。I/O、非终结循环及不可接收的实际操作仍分别按闭包准入或预算规则拒绝，失败输出和原编译账本保持。

### 17.42 有界CTFE的Rune值与普通Source常量

Rune与bool/integer共同进入实际标量参数、返回、局部存储和直接调用闭包准入。CONST_RUNE、INTEGER_TO_RUNE、RUNE_TO_INTEGER使用已有共同执行核；Rune相等比较验证两边完整Unicode标量后比较码点，不把Rune解释为整数类型或宿主字符。合法范围为0..0x10ffff，排除0xd800..0xdfff；非法Rune输入拒绝为BAD_ARGUMENT，整数转Rune越界拒绝为NUMERIC_RANGE，失败保留规范Unit输出。CONVERT_NUMBER仍只准入整数之间转换，不由Rune开放浮点。

导出大小由规范目标layout确定，Rune为4字节，output_bytes=3拒绝；不使用宿主载体sizeof或UTF-8长度决定预算。Source通过实际Checked/特化复验/Lowered计算后，在独立完整重放中写入普通CONST_RUNE recipe，保持完整站点、类型、规范值和覆盖验证。嵌套comptime和普通Rune调用不绕过闭包准入；原steps/depth/frame/output上限、同一累计编译账本、真实物理OOM和最后owner释放责任不变。本族不授予managed聚合、字符串、未知函数值或运行期fallback资格。

### 17.43 原编译账本上的私有Cell执行与Unit尾赋值

CTFE在整个实际调用闭包准入后，允许函数帧内由绑定借出的Cell<Unit/bool/integer/Rune>。普通var的LOCAL_NEW/PLACE_READ/PLACE_WRITE、延迟初始化的LOCAL_UNINIT和借出引用的PLACE_BORROW使用既有真实Value操作；类型元数据独立复制进编译TypeArena，值存储经原XrCompileResources支持的Domain分配。所有分配、复制、遍历与Domain work保持同一累计账本和真实物理FI；局部接收fuel只限制一次标量检查，不复制、重置或返还编译预算。无Cell操作的原标量入口不创建该Domain/arena。

实际owned offsets在正常返回、子帧返回、步数/预算/OOM/算术失败中全部释放。帧建立预付其清理offset扫描费用；清理不依赖剩余执行预算，也不分配。每次Cell访问验证同一私有Domain，参数仍限bool/integer/Rune，导出仍限规范Unit/bool/integer/Rune结果，不接收外部Cell、ref借用、模块状态或任意拥有值。类型、前驱/PHI、target、身份、签名、可达I/O、depth/steps/activation bytes及原输出上限继续全量复验，不从root/effect标志授予纯度，不调用Instance/native/fallback。

Unit块的最后赋值可带普通表达式的内部编号，但helper的Unit RETURN必须使用零编号，不构造Unit SSA槽或传递该编号。Source仍完整独立重放、核对站点与规范值并重新Checker接收；私有Cell执行只导出实际标量/Unit结果。本族不授予Cell/聚合/字符串导出、函数值、清理函数或挂起资格。

### 17.44 CTFE字符串拥有型导出与独立Source接收

String参数、结果及Cell<String>使用实际Value/TypeArena和原compiler Domain。外部字符串参数先按完整UTF-8字节复制为本编译账本上的独立快照；内部调用通过真实owned slot retain/copy/move，正常、子返回和所有失败释放全部slot。常量、拼接、拥有型局部复制、字符数len与相等比较使用既有Value语义，扫描/复制/比较span在执行前付原累计work，Domain分配/resize也接同ledger。不调用Instance/native/AST fallback，不因root或effect授纯度。

String输出大小是实际UTF-8字节数，不是宿主指针、carrier sizeof或字符数；空串在output_bytes=0可导出，超过调用者在17.61政策下选定的逻辑限额拒绝OUTPUT_LIMIT，失败输出保持Unit。发布前取得独立拥有引用，帧/Artifact/Source/ledger调用者死亡不使结果悬空；最后drop不分配、不退累计费用，仅退live。

Source每个原站点及重放站点分别持有真实结果；独立重放把完整字节复制到自己的普通literal/CONST_STRING recipe，再经完整Checker/query发布。内嵌NUL按长度保存，未知/重复/多余/类型错配站点仍拒绝。所有部分结果与第二次构造/费用/发布失败的结果均释放。目标/profile与原steps/depth/frame/output及编译三轴保持，未开放任意聚合/函数值/资源句柄导出。

### 17.45 有界CTFE的String比较和只读搜索

CTFE准入完整Lowered函数闭包中的String字节序比较（<、<=、>、>=）、contains、startsWith、endsWith、indexOf和lastIndexOf，调用既有Value操作确定语义，不引入native、Instance或AST求值路线。indexOf的start与两种索引结果都以Unicode标量计数，String长度也以标量计数；比较使用完整UTF-8字节序，嵌入NUL不截断。空模式、未找到的-1及start等于标量长度保持普通运行期规则；负start或超过标量长度返回NUMERIC_RANGE，Source给出value range violation诊断并保全输出。

可变扫描在调用Value操作前从原累计compiler ledger预付保守上界：字节比较跨度、每个候选字节的模式比较和循环责任、实际搜索算法需要的skip表初始化及模式访问、索引换算的UTF-8扫描均计入。所有加乘检查溢出；无法支付或溢出拒绝BUDGET，不开展无界宿主搜索。空模式与已判定的范围错误无需扫描。该预付不是新额度，不退款、不重置原128M work及64MiB allocated/8MiB live限制。

输入仍先复制到compiler Domain快照，异常、OOM、step或work拒绝释放全部帧拥有槽并保全调用者String。Source继续独立两次构造、普通常量recipe、完整Checker和查询发布；即使搜索条件使I/O分支不执行，实际可达闭包中的I/O仍拒绝。本族不授予任意聚合、函数值、资源或清理路径准入。

### 17.46 编译域内的不可变Tuple与独立常量接收

CTFE接收已经完整复验的类型池与普通函数闭包，迭代准入由Unit、bool、integer、Rune、String及这些类型组成的不可变Tuple。类型ID只在实际owner的描述池中有意义；循环描述、未闭合类型和含函数值/Cell/资源权限的字段拒绝，不从root或effect标志取得确定性。TUPLE_NEW按完整有序字段向量构造真实Value，Unit字段保留位置而无SSA槽；TUPLE_FIELD、内部Tuple参数/子返回、owned局部/并行PHI及私有Cell<Tuple>保持真实拥有引用和同compiler Domain。外部Tuple参数仍需有界跨arena接收接口，当前失败关闭拒绝。

类型描述DFS、摘要与所有实际元数据分配进入原ledger。嵌套接收费用按完整展开的类型形状预付，重复字段位置逐次计数，数据共享不退费；加乘溢出或无力支付拒绝BUDGET。构造参数向量按完整arity占真实activation字节，遍历scratch使用原剩余frame额度并计入resize新旧块同时存活的峰值。steps65536、depth128、frame65536、17.61规定的输出上限及原64MiB allocated/8MiB live/128M work保持，不重置或退款。

Tuple导出大小是按字段顺序递归相加的目标标量存储大小与String实际UTF-8字节，Unit贡献0；不计host指针、拥有头、type ID、carrier sizeof或填充。超原请求上限保全Unit输出。发布先取得独立拥有引用，类型arena、嵌套Tuple和String字段在Source/Artifact/ledger调用者死亡后仍有效；最后drop不分配，仅退live。

Source以实际类型结构跨owner匹配helper及重放结果，而非假定局部type ID相同。独立接收以迭代拥有帧保存字段引用，将每个字段写成普通常量和TUPLE_NEW recipe，并完整Checker/查询发布。NUL完整长度、Unit字段位置、闭合泛型和原站点/owner/expected覆盖保持；字段失败、OOM、预算、构造与发布失败均释放全部临时结果。当前准入不授予任意Array/struct/enum、Tuple相等、函数值或cleanup路径完整资格。

### 17.47 有界CTFE浮点位运算与目标常量

完整Lowered重验与整个直接调用闭包接收后，CTFE允许f32/f64参数、结果、普通局部、私有Cell与不可变Tuple字段。CONST_FLOAT、负号、加减乘除、比较及具体数值转换复用现有仅整数实现的IEEE位运算，不依赖宿主FPU、Instance、native或AST回退。次正规数、最近偶数舍入、规范NaN、无穷和有符号零沿用普通执行语义；浮点除零产生IEEE结果。浮点转整数越界、NaN和无穷返回NUMERIC_RANGE，失败保持Unit输出。

每条浮点操作在进入数值API前向原累计compiler ledger预付1024单位work。此保守固定上界覆盖64位格式的解码/打包、归一化、乘积进位扫描和长除法；这些循环只受固定格式位宽限制。预付不复制、重置或退还配额；未付清则先返回BUDGET。完整类型、身份、CFG、可达I/O及原steps/depth/frame/output/allocated/live/work上限继续生效。

f32和f64逻辑输出分别占四和八个目标字节，Tuple字段继续累加目标存储大小。f32输入必须没有高位且NaN编码规范；f64沿用普通Value接收规则。Source在独立重放中再次校验目标规范浮点payload，记录普通CONST_FLOAT配方并交完整Checker。外部Tuple、任意Array/struct/enum、函数值和cleanup路径资格仍未由此授予。

### 17.48 编译域内Nullable活跃分支与有界常量接收

完整Lowered重验和整个可达直接调用闭包接收后，Nullable可以包装已准入的基本值、String、不可变Tuple及合法嵌套Nullable。类型ID仍只属于实际不可变pool；迭代类型族接收拒绝环、非法element和带Cell/函数/资源权限的字段。NULLABLE_NONE/SOME、IS_SOME和UNWRAP调用真实Value操作，在原compiler Domain构造、观察或取得独立payload引用。内部参数/子返回、owned局部/并行PHI、Tuple字段和私有Cell<Nullable>保持完整拥有寿命。解包None返回独立NULL_UNWRAP状态，Source报告带位置的编译错误，失败保全Unit输出并释放所有帧。

逻辑导出从唯一TypeArena storage layout取得判别字节数，加上Some活跃payload的递归逻辑大小；None没有payload费用，不计算inactive存储、对齐填充、指针或owner头。当前canonical Nullable tag为一字节：None<i64>占一字节、Some<i8>占两字节，Some<i64>需九字节，按17.61规定的调用者逻辑输出上限检查。迭代导出scratch继续计入原frame额度及resize时新旧块峰值；目标标量大小、String UTF-8长度和Unit Tuple字段零字节规则不变。

完整有限类型形状在每次Value接收前预付原ledger，活跃分支不能借None免掉型别准入。Nullable相等仅接既有共同Value相等支持的Nullable链及基本/String叶；规范NaN、有符号零和完整NUL字节沿用同一个语义owner。固定数值work和活跃String扫描跨度在比较前支付原累计ledger，溢出或无力支付先返回BUDGET。没有另建语义解释器、配额、退款或Instance/native回退。

Source独立重放按真实跨owner类型结构匹配，持有真实分支和字段owner，迭代记录普通NULLABLE_NONE/SOME与payload常量/TUPLE_NEW配方，再交完整Checker和查询发布。原站点/owner/expected覆盖以及每个失败前缀释放保持。外部Nullable/其他复合参数仍需有界跨arena完整快照接收；当前明确拒绝。Array/struct/enum、函数值和cleanup完整资格不由本族授予，原所有预算与正式安全门继续生效。

### 17.49 有界编译Array、私有根修改与capacity接收

完整Lowered和整个实际直接调用闭包重验后，CTFE接真实ARRAY_NEW/REPEAT/GET/LEN、CAPACITY/WITH_CAPACITY/RESERVE、SET/PUSH及私有Array Cell的PLACE_READ/WRITE。类型族接收允许基本/String叶、纯Array链、接收跨度静态可界定的Tuple/Nullable元素及合法外层Tuple/Nullable包装。编译域内参数、子返回、Cell、owned局部与PHI仍用原Value/TypeArena/Domain，不运行Instance/native或AST fallback。root/effect不证明确定性。只有真实当前私有Cell根的同步place可修改；module根、外部Cell/ref和未接通的field/index投影继续拒绝。

类型形状只报告费用和可变接收跨度，不是Value/执行授权。所有元数据、向量、复制、扫描、扩容和清理预付都进入原累计ledger。Array浅层长度可在有界header观察后取得；普通接收跨度按长度乘完整静态元素形状的保守上界在调用Value之前支付，检查加乘溢出。Tuple/Nullable包装中的可变Array跨度用迭代拥有访问定位并提前付清，不依靠宿主递归。scratch计入剩余原frame额度，导出stack与Value接收scratch的同时峰值一并计算。未付清先BUDGET；原预算、步数、深度和失败不退款规则不变。

现有array_get会先接收整个Array。若某元素又包含自身需遍历可变Array内容的接收边界，如Array<Array<Tuple<...>>>或Array<Array<i8?>>，调用前无法借现有API有界取得内部长度。该具体族当前fail closed，需Value owner提供在每次访问前付费的浅层子观察/完整接收接口；不改成另一Value表示、不先无预算扫描、不将该接口缺口描述为整个Array目标完成。纯Array<Array<i8>>无需这种深接收，可以执行。任意Array相等、其他Array方法与完整路径仍未由本节授予。

Array逻辑导出递归累加活跃元素的目标标量、String字节、Nullable判别和Tuple字段大小；空数组零字节，不计capacity、指针、owner头或inactive存储。实际capacity仍是普通语言可观察值，独立Source重放以WITH_CAPACITY、私有Cell、逐元素PUSH和PLACE_READ配方精确保留它，不能把Array重新建成具有不同capacity的普通字面量。所有临时owner失败前缀均释放；导出类型、元素及账本在Source/Artifact/调用者死亡后仍有效，最后drop无分配且只退live。

真实COW修改保留旧快照。负长度/capacity返回NUMERIC_RANGE，索引越界返回追加的compiler-only BOUNDS状态；Source给带位置的编译错误。失败保全Unit输出及借用值。外部复合快照、有嵌套可变接收的元素、nominal/函数值/cleanup和正式共享/完整安全资格继续按原目标实施，不能从此有限开发资格推断完成。

### 17.50 原账本预付的共同Array/Nullable相等

在完整Lowered、实际类型族及整个可达调用闭包接收后，XR_EQUAL可比较已准入的Array/Nullable链与共同Value相等支持的基本/String叶。只由既有xr_xir_value_equal产生布尔结果；预付遍历不另写数值、String或容器相等规则。共享backing或地址相同不能证明自反性，NaN数组与自身仍不相等，正负零沿共同IEEE规则相等。capacity不参与内容相等，NUL保持完整String长度。Tuple/nominal或带执行/资源权限的比较族仍要求其真实owner支持，不能凭类型名字猜能力。

迭代拥有的成对预付遍历在每次header/型别/child访问前收费。浅层Array长度和Nullable活跃分支限定后续跨度；每次真实Array getter之前付清其完整接收跨度，String完整比较字节和各浮点叶的固定宽度费用在共同比较前支付原累计ledger。上界保守，溢出/无力支付先BUDGET，所有费用不重置、不退款。长度或None分支不需要未访问payload扫描；实际比较仍调用同一Value语义。没有unbounded host walker、Instance/native执行或AST回退。

预付stack使用原剩余frame限额，包括resize新旧块和getter接收scratch同时峰值；共同比较开始前释放该stack和所有临时引用，再独立约束共同Value scratch。任一物理OOM、work/step/frame失败都保全Unit输出、原借用值及累计收费，释放全部临时/帧owner。Nullable旧专用相等分支由此共同路径原子替换；Source仍两次构造、独立普通BOOL常量与完整Checker/query发布。原全部预算、安全门和更深变量接收的具体Value观察接口缺口继续生效，开发资格不等于完整P11。

### 17.51 私有Array索引路径的有界接收与写入

CTFE在完整Lowered及整个可达闭包准入后支持以真实私有Cell为根的INDEX_PLACE链。每个投影只保存类型和已计算索引；执行读写时重新解析当前根，不持有跨操作内部地址。索引链必须回到已准入、当前compiler Domain内的Cell；字段路径遵守17.53，私有Class对象根遵守17.60；模块根、外部Cell及投影Cell权限不会因此获得准入。完整类型族限制不变，尚无有界接收接口的更深变量Array仍明确拒绝。

路径计数与构造、每次类型/头观察、完整getter接收跨度、最终公共路径接收以及可能复制的每个祖先capacity字节，均在实际访问前预付原累计账本。push还预付叶Array可能增长的容量。溢出或无法预付先返回BUDGET。路径步骤本身占用原frame剩余额度；观察和最终Value操作的scratch只可使用扣除路径后的余额。所有临时观察owner在共同写入前释放，避免人为制造共享；唯一Value path read/write/push决定普通语义、COW及发布，不能另造CTFE写入算法。

嵌套set/push、PLACE_READ/WRITE及普通reserve读/构造/写回配方沿这条路径执行。现有普通Array方法配方可继续组合已准入操作，包括contains/indexOf、String join、clear/reverse/unshift/pop/shift/resize/fill/concat/entries；各自仍须通过实际opcode、类型和完整闭包检查。内部函数值回调遵守17.55，数值格式化遵守17.52。Source保留独立普通常量重放；路径结果导出仍按活跃逻辑字节与原output帽。

已有快照保持普通COW语义。任一物理OOM、越界或work/step/frame/output错误保全空输出并释放全部帧与临时owner，累计费用不退款。Source/Artifact及ledger调用者死亡后，最后拥有结果仍保留真实类型/Domain寿命，最终drop无分配。路径开发资格不替代完整P11、公共sanitizer、provider和其他原门。

### 17.52 共同标量文本与原账本的格式化费用

TO_STRING在完整Lowered及整个可达闭包准入后支持bool、整数、Rune和f32/f64。唯一`xr_xir_scalar_text`产生普通十进制整数、true/false、完整Rune UTF-8和最短往返浮点文本；CTFE不使用Instance输出或另一套转换器。浮点仍沿仅整数的共同IEEE格式化，正负零、subnormal、NaN/inf和指数记法不依赖宿主FPU或locale。NUL按长度传递。普通Array数值/bool/Rune join配方由相同TO_STRING接通；该准入不授予I/O、身份或外部状态权限。

每次格式化前先支付有界元数据观察，随后预付原累计账本的算法费用和原frame中的固定工作区。整数/bool/Rune使用256 work、512 frame字节；浮点零及非有限值使用1024 work、512 frame字节。有限非零浮点以正常数的无偏二进制指数、或subnormal最低可能指数的绝对值d，预付131072+(d+2)×2048 work和16384 frame字节，覆盖至多17位/每位9次减法、全部多字整数复制和正规化；费用判定只观察位宽/指数，不决定文本语义。共同decimal workspace的sizeof≤1024由编译断言保持，扩大它必须重新证明费用和frame上界。剩余frame不足或无法预付先失败；不得先进入格式化再检查预算。String构造的真实复制、分配和所有权继续计入原Domain/ledger。

逻辑输出仍按完整UTF-8字节数遵守原17.61规定的输出上限；内部较长文本可用于比较，不能把内部长度误当导出权限。独立Source重放普通String/Bool常量并经过完整Checker/query。物理OOM、work/step/frame/output拒绝保全空输出与借用参数，费用不退款，释放全部帧/临时owner。真正格式化得到的最后String在Source/Artifact/ledger调用者死亡后保持有效，最终drop无分配。声明绑定nominal与内部函数值分别遵守17.53/17.55；cleanup、foreign接收及正式完整安全资格仍按原P11责任推进。

### 17.53 声明绑定的结构体、活动枚举与私有字段路径

CTFE在唯一完整Lowered及整个可达闭包准入之后执行已关闭的普通struct/enum。类型族逐字段检查、拒绝循环及未准入native类型；内部Class身份与实际图接收遵守17.60；声明owner的lexical准入见17.54；它不代替函数体、效果或权限检查，也不代表class实例。STRUCT_NEW/GET、ENUM_NEW/TAG/GET使用唯一Value构造、接收和拥有slot；普通方法与泛型特化仍经过既有Source/Checker和闭包准入。枚举仅观察实际活动variant，不执行失活payload。

FIELD_PLACE与INDEX_PLACE可以组合，但根必须是本次compiler Domain内真实私有Cell。STRUCT_SET和普通字段/Array写入、push沿同一Value path实现。每次观察及完整接收前预付原累计ledger费用，可能复制的struct字段向量和Array祖先capacity一并预付。路径、显式遍历栈和同时存在的接收scratch共享剩余frame；观察owner在共同变更前释放，保留正常COW和单次发布。类型形状只用于计费，不是另一种Value表示或权限证明。

拥有结果按活动字段递归计算目标标量与String字节、Array元素、Nullable标签和enum真实storage标签字节；空struct为0，单variant空enum可为0，多variant空分支仍计实际标签。padding、capacity、拥有头和指针不计输出。拥有结果不得先调用不适用的独立nominal storage布局查询再按指针大小放行；唯一TypeArena storage及逻辑遍历决定导出，原17.61规定的输出上限不变。

Source从同一不可变输入图独立重建普通STRUCT_NEW/ENUM_NEW配方；跨池接收核完整声明顺序/identity、字段权限/名称、variant范围、native指纹和关闭字段类型，不能只比较局部type ID。元数据和字节比较在访问前计入原账本，最终完整Checker及query继续决定权限与发布。外部nominal/Class参数仍不准入，内部Class执行遵守17.60；缺少有界观察接口的struct动态child和更深Array接收仍明确拒绝，不能无预算预扫描。外部私有拥有结果的物化权限与Unit字段Source前置尚需完整资格，不据内部方法成功宣称覆盖。

物理OOM及work/step/frame/output拒绝保全空输出和借用输入，全部临时/帧owner释放，费用不退款。真正struct/enum结果在Source、Artifact和ledger调用者死亡后仍有效，最后drop不分配。该范围开发证据不替代函数值/cleanup、foreign接收、P12以及原全部共享/provider/正式安全门，完整P11目标保持开放。

### 17.54 编译期helper的真实lexical声明权限

普通成员内的comptime helper与普通嵌套函数沿相同规则继承真实lexical nominal owner，并使用既有MEMBER_HELPER身份。它不捕获运行期参数/局部状态，不授予调用者其他声明的权限，也不因helper名或结果类型伪造owner。嵌套comptime继续继承实际外层helper的声明上下文；开放类型相关的comptime仍按17.71明确拒绝。

Checked特化及完整Lowered接收之后，helper查找须匹配模块、唯一名称、零参数、关闭结果类型、真实nominal owner及member kind，并拒绝cleanup身份变化，不能假定所有helper都是无owner的顶层函数。观察与比较先付原累计work，任何错配失败保全已有结果和临时owner。

声明owner本身不是class值或效果授权。纯class静态普通函数可在完整闭包准入下计算；内部临时Class与身份操作须满足17.60，Class身份导出及I/O/native/外部状态仍不获准。私有字段构造/调用只在真实声明owner中合法，独立Source重放保留该普通Checker权限。已经得到私有拥有值不授予外部函数私有构造权限；此类结果的完整物化机制仍属原目标，未实现处须拒绝，不能借反射/内存写入或runtime fallback绕过。

### 17.55 内部真实Function值与有界间接调用

CTFE在每次完整Lowered、identity/target/profile复验后，将实际direct CALL和全部FUNCTION_REF目标一并纳入本次可达闭包；尚未执行的回调目标也不能隐藏I/O或其他未准入操作。FUNCTION_REF、FUNCTION_WEAKEN及CALL_INDIRECT使用既有Value Function工厂、不可变capture向量、owned slot和同一有界activation机器。普通函数返回函数、高阶参数、PHI、Tuple/Nullable内部持有，以及已有Array map/filter/reduce普通配方可以组合已准入操作；不调用Instance/native/宿主函数体或AST解释器。

每个实际Function带本次执行私有lease，按原资源owner登记。接收时先在活跃登记表匹配owner，再核原Artifact、真实producer指令/type、原FUNCTION_REF entry/capture及本次可达集合，不能先解引用任意binding.owner。弱化必须通过既有callable weakening规则；新lease独立保存原producer事实，不借悬空父lease。capture由共同Value持有，最后释放仅摘链和释放原资源，不分配。外部Function参数在读取payload或调用其准入回调之前拒绝；Function及任何含Function的结果不能导出或写成Source常量。

按值capture保持共同Value所有权。可变capture只接受本次新推导的真实Cell provenance中OWNED_CAPTURE角色，且必须处于当前compiler Domain、无借用、非投影、非module storage；Function capture仍拒绝scoped/ref和cleanup角色；内部调用参数与静态cleanup另遵守17.56。每次私有Cell/path写入之前，迭代观察输入的真实Function capture与Cell快照，拒绝通向目标Cell的回边，保全旧值；无环共享和替换并不因此禁止。该检查不制造另一种值表示，也不读取私有对象头。内部动态struct按17.66接收；内部Array<Function>按17.64逐实际capture接收。

类型/签名、登记表扫描、capture向量、Cell元素形状、完整getter/复制和最终共同Value接收均先付原累计work；显式观察栈和同时接收scratch占原剩余frame。所有调用共享原steps/depth/frame，仍为steps65536、depth128、frame65536、17.61规定的输出上限及work128M/allocated64MiB/live8MiB。OOM、耗尽、非法闭包或循环写入保全空输出/借用值并释放每个activation、capture和lease，累计费用不退款或重置。内部Function准入不授予外部权限；静态cleanup/ref调用遵守17.56，P12和正式共享/provider/安全资格仍须独立验证。

### 17.56 就地展开的cleanup与真实编译期Cell借用

完整Lowered/identity/target/profile复验后，direct CALL与全部FUNCTION_REF目标共同构成本次准入闭包；cleanup体是所在函数的一部分，未执行的cleanup也不能藏I/O。cleanup体没有自己的函数：编译器在每个离开其作用域的出口就地展开一份，同一出口上的多份按LIFO排列，每份由CLEANUP_ENTER与CLEANUP_EXIT界定，其间屏蔽取消。作用域结束、return、错误传播及循环continue/break沿同一规则展开；取消等待的操作另指向一棵只含清理的展开树。所有控制流边及并行PHI仍走共同scalar edge核，不另建表达式或Value解释器。

RETURN离开带cleanup的作用域时，先用共同Value保留实际返回快照，再执行该出口上展开的cleanup；cleanup改变私有Cell不能追溯改变已捕获的返回值。原拥有slot、COW和Value copy/drop决定寿命。最终结果按原目标逻辑大小导出；临时返回快照在失败或frame释放时也必须释放。预算/物理OOM等编译作业中止不发布部分结果，仍须在不分配、不退款的终态路径释放全部frame、快照、lease和loan。

内部Cell参数继续由本次新推导的真实provenance区分：Function capture只接受OWNED_CAPTURE；普通ref调用接受SCOPED_REF。cleanup体直接读写所在函数的绑定，没有自己的参数。callable的ref模式描述存储，不单独授予借用权限。实际Cell必须属于当前compiler Domain、非module storage；scoped projection另遵守17.57，拥有capture仍不得接projection。外部Cell参数仍在payload接收之前拒绝。

每个真实compiler activation使用私有身份、稳定frame及本次有限epoch构成既有CellAuthority。loan记录在进入前按全部Cell参数数量预留，计入原live frame；现有Cell loan prepare/commit/abort/release拥有唯一借用语义。只有直接活跃父authority可以重借；所有参数完成准备且后续发布费用可支付后才统一commit。任一失败逆序abort已准备前缀；正常或失败pop逆序release，精确恢复父loan。Cell读写及同步Array/字段路径使用既有authorized Value操作，不能凭type ID、持有引用或root标志绕过权限。借用期间不把scoped Cell伪装成拥有capture。

参数类型、元素形状、别名检查及所有可变接收先付原累计work；loan终态释放费用预付，scratch仍限原剩余frame。所有ref调用共享原steps/depth/frame及原128M/64MiB/8MiB、17.61规定的输出上限限额。缺省declarations继续明确拒绝，入口guard不能先解引用缺省表。scoped projection遵守17.57；Error cleanup遵守17.58，求值故障遵守17.59；外部有界接收及其他未准入族仍fail closed；内部ref/cleanup不授予P12、共享/provider或正式全安全资格。

### 17.57 有界scoped projection与当前根的真实借用

完整Lowered及整个direct/FUNCTION_REF/cleanup闭包准入后，PLACE_BORROW接既有Value工厂，为当前compiler Domain私有Cell的INDEX_PLACE/FIELD_PLACE链构造真实描述符。描述符拥有已求值selector和规范存储根，不缓存内部地址或叶快照。先完成receiver与全部实参求值，再由真实loan_prepare_path重验当前根、完整路径和父scope；所有准备成功且费用可支付后统一commit。借用期间通过既有authorized path read/write/push访问，空suffix表示当前借用scope本身；再投影扩展现有selector，只有真实父authority可以重借。既有provenance角色、别名拒绝、精确父loan恢复和静态cleanup规则继续适用，不授予外部Cell、module/object根或拥有capture权限。

只在闭包实际含PLACE_BORROW时，预扫描真实可达Cell创建点的Array/struct元素形状，元数据操作之前向原ledger支付最大形状的128倍。首次投影借用准备时，父authority仍可合法读取完整规范根；实际有界接收遍历的已付work与类型形状保存在该loan记录，临时根快照在借用准备之前释放。后继重借只从当前父loan继承费用上界；该数字不授予读取根或扩大scope的权限，真实Value loan仍独立复验。当前可准入动态根是元素接收跨度静态可界定的Array，其长度不能经严格后代loan改变；其他可准入根接收跨度静态可界定。尚无完整有界观察接口的更深变量族继续拒绝，不无预算探测私有头。

每次投影访问预付根接收work乘以4×(根形状+1)，覆盖公共path操作的前缀、suffix及完整接收。修改还先读真实Domain live统计，预付live_bytes×根形状×32，覆盖同一无环路径可能发生的祖先COW与保留；Array叶增长另按真实容量及元素storage付费。所有乘法先检溢出，费用不可支付时在Value访问/修改前BUDGET，累计账本从不退款或重置。观察快照在修改之前释放，保留既有COW副本；可变拥有结果可在Source/Artifact/ledger调用者死亡后继续持有，最后drop不分配。

临时selector、共同接收scratch和所有同时存活activation共享原frame；child分配后，参数接收和loan准备只能使用再扣除child字节的余额。Value的scratch不足可能沿既有LIMIT映射为BUDGET，显式frame检查仍返回FRAME_LIMIT；两者均保全空输出并释放已准备前缀，不能伪装为成功或放宽上限。所有step/depth/output与原128M/64MiB/8MiB及65536 frame不变。该族没有公共Value/Call/Instance/SourceContext或schema/opcode变更。Error cleanup遵守17.58，求值故障遵守17.59；普通Source ref lambda遵守17.65；foreign/deep-variable接收、P12及完整共享/provider/安全资格仍为独立剩余责任。

### 17.58 内部Error、显式错误continuation与有界cleanup

每次完整Lowered/identity/target/profile复验后，CTFE把INVOKE与direct CALL、FUNCTION_REF和cleanup目标共同纳入实际可达闭包。INVOKE_INDIRECT仍只调用本次真实Function lease已经验证的目标；未执行的错误分支或cleanup也不能隐藏I/O、挂起或其他未准入操作。ERROR_ERASE/IS/NARROW直接使用共同Value的真实enum视图、精确声明身份与既有权限规则，不制造另一Error包装、Value表示或解释器。Error可在准入族内作内部参数/返回、Cell、owned局部、PHI及Tuple/Nullable/enum持有值；外部Error参数及Error或含Error的拥有常量导出继续拒绝，不能借Error擦除扩大类型/声明或执行权限。

真实可达enum创建点的完整形状，与投影所需的Cell根形状共同决定128倍浅层metadata预付上界。opaque Error先付该原ledger费用，再经公开error_borrow取得实际enum视图；完整有界接收另按实际活动字段、String/Array跨度、Function capture及Cell付费。Tuple getter和Nullable unwrap返回Error时也先付实际opaque元数据上界。内部Error类型只标记变量接收，不为其他拥有族绕过原类型限制；内部Array<Error>按17.64接收；内部动态struct按17.66接收；其他缺有界观察的深变量族继续明确拒绝。私有Cell写入前，Error内的Function/Cell图仍沿既有观察路径检查目标Cell回边；合法无环持有与替换允许，环不能由Error隐藏。

成功INVOKE沿真实正常边进入专属INVOKE_RESULT或INVOKE_DISCARD，Unit正常边不伪造值槽。错误先保留真实concrete enum快照，再按LIFO执行该出口上展开的cleanup。跨普通CALL传播先结束child、逆序释放其loan、恢复真实父authority，再将保留错误交给父frame退出。对应INVOKE接收则沿专属INVOKE_ERROR边保留共同Error视图，原shared scalar edge负责真实predecessor与并行PHI；marker必须绑定实际callsite。当前frame的CLEANUP_ENTER_ERROR保持已求值错误快照，在离开相应scope后沿原错误continuation继续，不能因为cleanup改变Cell而追溯改变抛出的String/Array值。

cleanup内部可有完整处理的try/catch与调用，但其定义仍须满足真实Source/Checker的不逃逸throw和不挂起规则；不能把NO_THROW或root标志当确定性证明。预算/OOM等编译作业失败从不进入语言catch，仍保全空输出并在不分配、不退款的终态路径释放全部frame、pending error、返回快照、lease与loan。未捕获语言错误在适用cleanup完成后返回compiler-only UNCAUGHT_ERROR，Source在原comptime站点报告编译错误；无限cleanup仍受原step/work/frame/depth上限而不能抢先发布未捕获错误。

所有metadata、接收、retention、continuation与清理迁移费用计原累计128M work/64MiB allocated/8MiB live；steps65536、depth128、frame65536、17.61规定的输出上限不变，错误槽和同时存活child/receiving scratch计原frame。Error不授予外部输入快照、Error常量导出或宿主执行。求值故障遵守17.59；普通Source ref lambda遵守17.65；外部私有物化/Unit前置、有界foreign/deep-variable接收、P12及完整共享/provider/正式安全资格仍为独立责任。本族不改变公共Value/Call/Instance/SourceContext布局、schema或opcode。

### 17.59 编译期求值中的故障

编译器对完整的可达函数、清理体和分支执行准入检查，包括未执行的分支。求值中的除零、越界、空解包、断言失败、匹配失败和 `try!` 失败立即停止本次求值。求值器将首个故障转换为 `comptime` 表达式处的编译诊断。故障不触发用户 `defer`，也不调用结束进程的运行时入口。正常返回和业务错误仍按清理前沿执行清理。

编译器在所有失败路径上释放本次作业持有的帧、值、借用和计费，不发布部分常量或快照。不能在进程内安全求值的原生操作必须在求值前拒绝。

### 17.60 私有临时Class身份与有界实际字段图

在每次完整Lowered/identity/target/profile及整个可达闭包准入后，CLASS_NEW/GET/SET使用现有Class Value工厂与get/set，保持真实Checked声明、构造和字段权限。对象只由本次compiler Domain内可达工厂创建；没有Instance、宿主callback或第二Value表示。内部Class可经普通参数/返回、拥有局部、Cell、PHI、Tuple、Nullable、活动enum/Error和Function capture流动，仍须满足各族限制。外部真实Class输入、Class及包含Class身份的常量导出拒绝；身份句柄不是常量字节。

类型费用将Class句柄的固定header验证计32单元，不递归猜测可能递归的声明图。实际接收在原ledger上的显式拥有栈逐字段访问真实对象；只调用浅层公开class_get，先付根/字段metadata、实际Array接收span与同时存活scratch。它不读取私有对象头，也不先运行完整未付费receiver扫描。每次写入先观察完整当前receiver及输入图，拒绝通向实际目标Class的回边；句柄相同仅用于回边拒绝，真实Domain/arena、存储和借用仍由Value API认证。无环共享、别名可见字段修改和替换保留普通身份语义；不能把抛出的Class身份当不可变字段快照。

OBJECT_PLACE代表完整Class根，FIELD_PLACE才增加字段selector。经已求值selector的字段/Array路径先付接收与可能祖先复制，再使用真实帧authority prepare/commit短整对象loan，通过共同authorized path操作，所有终态allocation-free释放loan。路径不保存内部地址；若路径在首根之外跨另一Class身份，当前入口明确拒绝，须从实际子对象另建合法根。ref投影仍由唯一Cell projection工厂与真实父子loan管理。Class根的初始投影借用要求所有字段为可导出纯数据类型，或按17.63证明实际不可变包装中不存在活动子权限，拒绝窄loan期间不能观察的其他可变身份。scalar/String及受支持纯Array链可借用、重借用和cleanup写回；动态数据leaf的增长、替换和父借用接收上界遵守17.62，含活动子身份的Class根仍明确拒绝。

字段get返回真实拥有值；返回String快照不受随后Class字段替换影响，并在Source/Artifact/ledger调用者死亡后保持有效。普通返回、Error与panic的LIFO cleanup、真实父loan恢复和资源失败语义继续遵守17.56–17.59。完整物理FI包括构造、字段图接收、投影/cleanup、拥有String和回边拒绝的所有已观测分配点，失败后同一原owner重试，保持空输出及live归零。遍历栈/loan/路径与共同scratch计原frame；work耗尽后重试不能重置费用。

原128M work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth和17.61规定的最大逻辑输出；其他限额不变。本族不改Value/Call/Instance/SourceContext ABI、schema或opcode。内部Array<Class>按17.64执行；内部动态struct按17.66接收；缺少有界观察的foreign/deep-variable接收、私有外部Source物化、完整P12后继消费及共享/provider/正式安全资格仍有独立未完成项；私有Class通过不代表完整P11或生产发布。

### 17.61 版本化8MiB逻辑输出政策与原预算保全

compiler-private输出政策版本为2，XR_XIR_CTFE_MAX_OUTPUT_BYTES固定为8388608字节（8MiB）。leaf、有限调用与Source独立重放使用同一上限和唯一既有evaluator；不保留旧硬帽开关、第二入口、分片或截断。调用者仍可请求0、7、8等更小逻辑上限，实际结果超过请求返回OUTPUT_LIMIT。大于8388608的请求在任何求值/账本消费前BAD_ARGUMENT，保持规范空输出；等于硬帽的请求合法，但不保证能在其他原资源限制内生成同样大小的结果。

逻辑大小继续由真实目标活动值决定：整数/Float/Rune/bool按目标存储宽度，String按完整UTF-8字节，Tuple按有序字段总和，Nullable/enum按真实活动标签与payload，Array逐活动元素计数，Unit为零。指针、宿主carrier、对齐padding、容量、对象头和失活字段都不计输出。十项Fibonacci [0,1,1,2,3,5,8,13,21,34] 的Array<i8>为10字节，(21,21)的(i64,i64)为16字节；显式8字节请求仍拒绝两者，10/16精确请求成功而9/15拒绝。Nullable<i64>、(i64,bool)及带单个i64活动payload的双variant enum均为逻辑9字节，不因存储对齐变成16；旧9字节String与11字节布尔join在新政策下按真实完整值接收。

原同一compiler ledger的128000000 work、64MiB累计分配、8MiB live、65536 steps/frame及128 depth不变；更大的逻辑上限不能增加、克隆、重置或退款任何费用。输出遍历、接收、独立Source普通recipe、完整Checker/query和所有失败前缀继续计原owner，临时栈及共同scratch继续计剩余frame。结果可能在达到逻辑硬帽前先耗尽work/heap/frame，保留对应原资源拒绝；不能把这种拒绝改成成功或推定OUTPUT_LIMIT。资源失败不进入语言catch，失败后同owner重试仍受累计消耗约束。

结果保留真实TypeArena、Domain与嵌套拥有字段；完整向量在Source/Artifact/ledger调用者死亡后有效，最后drop无分配并归零live。Source从同一不可变图独立重建完整Array/Tuple/String等普通配方，保留真实容量、类型与字节长度；没有CTFE指针写入Checker。版本2不授予Class/Function/Error身份导出、foreign跨arena接收、私有构造权限或新副作用。完整闭包、target/profile/Checked摘要与已有准入表继续复验，不修改Value/Call/Instance ABI、schema或opcode。

政策版本2及硬帽属于compiler产物/未来持久CTFE缓存身份，不能只用公开签名或Checked函数摘要。任何持久结果键还必须包含完整私有依赖/准入/编译器与XIR身份、目标profile、授权、全部请求限制和原预算策略；较大预算成功不能变成较小预算的免费命中，失效失败不能由旧政策复用。当前evaluator与Source路径没有持久结果缓存；每次请求均完整验证、执行和计费，内部类型费用缓存只在单次执行内存活。该政策身份不宣称已实现缓存系统。局部Windows验证不等于完整P11、完整provider/sanitizer资格或生产发布。

### 17.62 纯数据Class根上的动态借用接收费用

在17.60的真实Class根、唯一Cell投影和原帧authority上，scoped ref可借用已准入的动态纯数据leaf，包括Array<静态Tuple/Nullable/enum>及含这些Array的Nullable/enum整体替换。整个Class根的每个字段须通过外部纯数据类型族检查或17.63的实际无活动子权限检查；Class/Function/Cell/Error字段或尚无有界接收的深动态Array/struct不能借此获准。COW数据副本不会在窄loan外修改该根的变量接收span；其他Class身份仍是独立权限边界。

借用记录只保存根类型形状和保守接收费用上界，不保存根Value、内部地址或新的访问证明。初借在实际完整根上计费；重借用继承真实直接父loan的上界与变量标记。在投影PLACE_WRITE/路径写入/Array push调用共同Value修改前，先按原ledger接收完整输入，并观察该次输入接收实际支付的work。静态复合Array单元素新增接收至多shape*32，其自身接收已付shape*16；整体替换已付完整新变量子树，外层固定metadata由原根形状覆盖。因此输入接收work的四倍是保守增量；原始标量Array的接收没有随长度增长的逐元素span。乘加溢出拒绝BUDGET。

写入前沿真实activation父链扫描所有live loan，逐帧/记录/owner比较先付费，仅对同一真实canonical owner单调增加接收上界；当前和全部父loan同时更新，子帧退出后再读、写或重借用不能恢复旧上界。随后先付扩大后的根接收费用，再执行唯一authorized Value写入。此数字仅决定后续收费，不授予访问或增加预算。失败写入可保留保守高估；费用与上界均不退款。原COW祖先复制、当前输入接收和共同Domain收费仍独立生效，资源失败不被语言catch。

普通返回、LIFO cleanup、caught Error/panic与reborrow保持17.56–17.59的真实父loan恢复。Class别名可见字段修改；先取得的Array或String数据快照保持COW/拥有语义。拥有结果在Source/Artifact/ledger调用者死亡后保持有效，最终drop无分配。完整FI逐实际物理分配点失败并在同一原有限job owner重试；不同故障场景可独立建job，不把整个故障矩阵累计到同一耗尽账本，也不分片每次求值。

原128M work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth及17.61的policy2输出保持。全部新增metadata遍历、真实输入接收与共同scratch仍计原资源。无新Value/Call/Instance/SourceContext布局、schema、opcode或替代evaluator；foreign接收、跨第二Class路径、含活动子身份的Class根、未准入深动态数据与完整共享/provider/正式安全仍保留独立原责任。

### 17.63 无活动子权限的Class字段借用

Class字段的声明类型含身份并不代表当前值存在子身份。初始投影在外部纯数据类型检查明确返回NOT_SUPPORTED时，先以真实Class getter付费读取当前字段，再复用唯一接收图遍历观察Tuple、Nullable和enum的实际活动字段。None或空variant可以证明该分支没有活动子权限；嵌套包装继续逐实际子值检查。静态纯数据子树仍走原完整接收；动态纯数据子树保留原接收与复制费用。活动Class、Cell、Function、Error及尚无有界接收的struct不能借此获准；Array另按17.64观察实际空分支。OOM、预算与其他失败立即传播，不能当作类型不支持后继续观察。

借用leaf本身必须为可导出的纯数据类型，防止通过该loan把原空分支改成含身份。真实整根loan阻止别名在窄借用期间重绑兄弟字段；实际无子权限证明不创建访问权限、Value哨兵或第二loan协议。重借用、cleanup、动态leaf增长和父上界传播继续使用17.56–17.62的唯一实现。遍历栈与委托接收的同时scratch计入原frame额度，全部分配和访问付同一原有限owner；其他预算不变。

### 17.64 内部动态元素Array的真实接收

唯一CTFE路径可在内部执行Array<Class>、Array<Function>、Array<Error>以及它们在已准入Tuple、Nullable、enum或嵌套Array中的组合。类型shape只预付固定header和inline表示，不能代表变量子图。原显式拥有栈先认证当前Array并观察长度，按全部元素shape预付静态复制/验证跨度，再逐实际动态元素继续原Class字段、Function capture、Cell和Error活动值遍历。每次委托观察前预付receiver和元素完整浅层验证跨度；外层遍历栈与物化scratch同时占用原frame，长度、乘法和栈增长溢出拒绝。内部动态struct另按17.66接收。

共同Value层的xr_xir_array_observe只在已验证Array的精确arena/Domain上同步观察一个元素。调用者必须在同一原work owner预付所选类型的全部浅层验证与inline物化费用；接口先付固定header观察，再通过原storage_unpack取得拥有快照，不扫描无关后代。它不授予调用、成员或loan权限，普通完整接收仍独立检查；xr_xir_array_get保持原完整receiver准入。这是原Value表示上的内部观察接口，不是foreign深接收、替代值表示或可信来源标记。

Array创建/重复填充以及SET/PUSH/整体写入先接收真实输入图再调用共同Value工厂或authorized写入。写入canonical Cell时沿原Cell回边检查拒绝Function或包装值捕获目标；Class根路径沿原目标Class检查拒绝回边。无环共享允许，Array副本保持COW，元素Class保持身份别名，拥有String返回在后续cleanup替换元素后仍是原快照。失败不发布部分结果、保留原值，费用不退款；完整FI须逐实际物理点失败并在同一有限job owner重试。

Class根数据loan的实际无子权限证明也可观察Array包装：空Array或实际无活动身份的子分支可通过，活动Class/Function/Cell/Error仍拒绝。leaf本身仍必须外部可导出的纯数据类型，真实整根loan防止窄借用期间兄弟重绑；此扩展不允许借用身份leaf或跨第二Class路径。外部含Class/Function/Error的Array参数与常量导出继续拒绝。

数据Cell根上的严格后代投影仍要求根类型通过外部纯数据准入。Array内部可执行含身份元素，并不能证明窄loan期间子身份不会经其他别名增长；因此此类根的缓存接收上界未闭合，初始loan准备在取得完整根快照之前拒绝。直接canonical Array Cell的整根ref不依赖该后代投影缓存，仍可执行；完整身份根投影的预算和权限是独立未完成项。

原128M work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth及policy2/8MiB逻辑输出保持，类型/实际图/物化和独立Source重放都付原owner。没有公共Value/Call/Instance/SourceContext布局、schema、opcode或另一evaluator变化。固定提交的局部正例与FI不等于完整P11、完整类型组合、provider或正式安全资格。

### 17.65 普通ref闭包与真实捕获前缀

普通函数表达式、箭头闭包和局部嵌套函数可声明ref参数，完整callable上下文也可为省略模式的参数提供ref或move模式。参数标注和上下文的模式、类型及数量必须一致；READ与REF以外的参数模式、默认值、模式解构和rest仍不因本族开放。调用仍要求真实可变place和显式ref实参，不能用普通值或不可变绑定冒充借用。

闭包体的物理参数行先放真实捕获前缀，再放callable参数后缀。REF后缀的存储为Cell<元素>；共同验证器、Cell来源推导、effects调用边和Instance均按capture_count+p定位同一真实formal。拥有Cell捕获保持OWNED_CAPTURE来源，REF后缀保持SCOPED_REF来源；函数签名不授予捕获、拥有或访问权限。把scoped借用保存到拥有闭包仍拒绝，错配的前缀、后缀或实际捕获仍拒绝。

Source查询显示参数的逻辑元素类型、可变绑定和真实源码范围，callable查询参数同样显示元素类型；只有实际写出的ref token产生REF marker，上下文推导不能伪造token。查询、完整Checked及packet接收独立拥有所需事实，Source文本和parser/session死亡后仍可使用；特化、Lowered和Program/Instance继续共同完整复验，不保留Source借用地址。

CTFE复用同一Lowered执行和既有Function/Cell/loan协议，可执行真实ref闭包的直接、返回后调用、重借用、Array及投影place、cleanup和已准入panic组合。捕获同一可变Cell又传作ref实参仍须通过真实loan排他检查，签名合法不能消除运行权限冲突。拥有返回值保留求值快照及独立Source重放；没有第二evaluator、宿主Instance执行或保存的CTFE指针。

原128M work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth及policy2/8MiB逻辑输出保持，失败保留空输出和原owner累计费用。完整物理FI、原owner重试、exact/minus-one、最后拥有者释放与正式安全资格仍分别提供实测证据。此族不改变公共Value/Call/Instance/SourceContext布局、schema或opcode，也不补授foreign/deep-variable接收、身份根投影、私有Source物化或完整P11资格。

### 17.66 内部动态struct的真实字段接收

唯一CTFE路径可在内部执行含Class、Function、Error及已准入Array、Tuple、Nullable、enum和嵌套struct的值。类型shape只描述固定浅层跨度，动态子图仍逐实际字段、活动分支、Function capture及Cell观察；struct不再误用enum借用视图。所有字段类型、完整nominal身份与构造/访问权限仍由共同Checker复验，字段观察不授予私有构造或读取权限。

共同Value接口xr_xir_struct_observe只观察已验证struct在精确arena/Domain上的一个字段。调用者在同一原work owner预付完整浅层receiver与所选字段的验证跨度，接口再付固定header观察费用，返回真实拥有快照而不接收无关后代。普通struct_get保留完整receiver接收。CTFE接收栈在观察前支付真实类型/字段费用，外层栈与所有同时存活scratch继续计原frame；此接口没有另一种值表示或可信来源标记。

构造、整体替换和已授权写入先接收实际输入图。struct包装不能隐藏通向目标Cell或Class的回边；无环替换仍合法。struct副本保持值语义和COW，内部Class保持身份别名；返回的String快照不受cleanup整体替换原struct影响，最后释放不分配。Class根的真实整根loan也可通过struct字段证明实际无活动子权限，活动身份仍拒绝；借用leaf必须可导出纯数据。含身份的数据Cell严格后代投影仍因独立预算/权限义务未闭合而拒绝，直接canonical Cell的整根ref保持独立准入。

外部含身份struct参数或常量导出、未具备有界观察的foreign/deep-variable接收以及私有值Source重放的合法声明owner/函数库存仍未获准。原128M work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth和policy2/8MiB逻辑输出保持；失败保全空输出、原owner费用及全部已准备前缀。无公共布局、ABI、schema、opcode或替代evaluator变化；完整FI、同owner重试、资源/寿命、共同/provider/正式安全仍需各自真实资格，不能由本族正例替代。

### 17.67 私有固定数据物化与精确调用边

独立 Source 接收允许已经求值的封闭 struct/enum 常量含有私有字段。接收者不能因此取得字段权限。Source 在当前真实 nominal 声明库存下创建私有、零参数的 MATERIALIZER 函数，只重建该固定常量；函数结果和每条指令只含已准入的封闭数据，函数体为单个基本块，只允许字面量、数据构造、局部 Array 容量重建及到其他已绑定物化函数的直接调用。禁止用户计算调用、外部输入、身份值、函数引用、默认参数绑定、实现绑定和物化调用环。

拥有的 construction 目录保存每条边的实际 caller、instruction、function、nominal 坐标，按 caller/instruction 严格排序。完整普通 Checker 复验全部函数库存、每条实际使用、声明归属、数据类型、调用图及普通模块导入；只有匹配精确目录的直接 CALL 可调用未导出的物化函数。MATERIALIZER 角色或结果类型本身不构成权限。直接 CTFE/VM 入口及公开 Instance 调用不允许选择物化函数，普通函数中的已绑定内部调用仍可执行。

Source 先完成普通函数库存，再迭代生成尾部物化函数，避免改变两次普通构造中的函数及 comptime occurrence 身份。生成声明的父级和作用域来自当前真实 Source/Checked nominal 声明；没有 AST 的 Checked 声明也必须有完整的接收库存。常量快照只在同步构造期间拥有，最终产物仅保存普通字面量 recipe。Checked 重读、特化及 Lowered 接收分别拥有并复验目录；库导入按真实 caller/callee/nominal 映射重定位精确边，不复制旧编号作为权限。

封闭泛型 nominal 缺少派生字段缓存时，Source 只用当前声明的字段类型和真实泛型实参，经普通类型替换补齐缓存；求值 ValueArena 不提供 Source 字段或权限。替换可能扩容类型池，接收者必须按稳定 ID 重新获取节点。物化数据类型必须保留完整声明字段分母。目录边数不等同于函数数，坐标按实际模块/函数体复验，不拿已消耗后的剩余函数预算当作输入编号上界。

派生字段可能在接收时引入类型节点，因此后续 comptime occurrence 的期望类型必须在两个同步存活的真实 Source 类型池之间完整匹配，不能跨 owner 比较本地 type ID。期望上下文的标志、实际语法、模块、声明及函数库存仍逐项复验；类型池借用在同步 Source 构造结束前终止，不进入发布的 Artifact 或查询快照。

库内 comptime 由同一不可变源码图独立构造普通 Program，经过完整 Built/Checked/特化/Lowered 路径后使用唯一 CTFE 求值器。库模板不改标为可执行产物。结果按实际语法 occurrence、模块、声明祖先、期望上下文和完整跨池结果类型接收，再由独立 Library Source 构造复验。所有临时 Program、目录、快照和失败前缀使用原 ledger，不重置预算。

物化目录最初增加于 Checked schema29/contract74；当前协议由17.6实现常量统一定义，construction C接口单一由xr_xir_compile_construction_new_v4接收XrXirConstructionSpec及完整槽事实视图；旧无版本、v2和v3构造符号退休，不保留别名，旧编译对象必须链接失败，不误绑定新签名。旧 wire 同样拒绝。Value/Call/Instance 布局和 opcode 不变，Source 私有构造库存增加物化请求。原 work128M、累计分配64MiB、live8MiB、steps/frame65536、depth128及 policy2/8MiB 逻辑输出保持。完整 FI、同 owner 重试、资源/寿命与共同/provider/正式安全必须分别取得实际证据；此机制不授予 foreign/identity-bearing 输出或完整 P11 资格。

### 17.68 有限递归数据与按原拥有者观察

普通Array、Tuple及Nullable描述符只能引用池内前序构造类型；只有另经完整普通验证的nominal字段可闭合递归图。Array/Nullable的原始前向自环不能伪装成合法递归nominal。

CTFE的关闭数据族可包含经Array等真实有限storage handle形成的递归类型描述，例如Node含Array<Node>；这不授权循环对象图。原账本拥有的迭代DFS在灰色回边逐帧收费，拒绝没有有限存储的inline循环及没有终端准入查询的纯Array闭环。遇到允许的类型回边后仍检查每个其余字段；Class、Function、Cell、Error不能因回边而成为外部常量字段。类型shape仅描述浅层费用并标记动态子图，不能充当递归深度或完整实际值费用的上界。私有materializer类型接收采用同一有限存储边界；materializer实际调用图仍须无环。

Array含拥有结构、结构含动态Array及有限递归数据均按实际活动值逐节点接收。Source只在同步观察中借用Value的真实Domain：调用者保持Value存活，预付完整浅层header校验，接口先收64 work，再检查精确TypeArena及原compiler ledger。失败保全空输出，成功不增加引用、不授予构造、字段、调用或loan权限，不得drop或保存该借用Domain。Array长度/容量和选定元素、struct选定字段使用原arena/Domain的既有观察操作；每个变量子节点另付原拥有者费用，不建立替代Domain后对整个外部子图作无界getter。独立普通Source重放、完整Checked重读、特化复验和Lowered保持。

真实Cell投影的不可变selector数量只在精确arena/Domain上观察，接口先收64 work，失败保全输出；调用者保持Cell存活并预付完整浅层canonical-root header费用。实际prefix加本次suffix共同计费，每个loan保存其真实descriptor的保守selector跨度。递归类型不能假装静态路径深度上界。变量数据写入之前，完整incoming admission的实收费保守扩展同一canonical owner的所有活跃父loan储备；不同loan可具有不同的真实selector跨度，不因跨度不同拒绝合法重借用，也不共享权限。COW旧快照和父loan恢复保持。

所有操作仍使用原128000000 work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth及policy2/8MiB逻辑输出。完整物理故障逐点覆盖实际分配分母；每个trial内失败与retry使用同一原拥有者。先独立测量完整操作需求，再按已消费前缀核剩余额度：足够则要求完整成功且费用一致，不足则要求BUDGET、空输出/live恢复和再次同owner拒绝，不为强求第二次成功复制账本、退款或调高额度。首末点、census和exact/minus-one不是完整FI资格。

本扩展不改变公共Value/Call/Instance/SourceContext布局、schema或opcode；没有新evaluator、宿主执行或持久缓存。外部关闭纯数据参数与foreign跨arena接收按17.70办理；活动身份字段常量导出仍拒绝，内部身份子图的data-Cell后代投影按17.69接收。完整资源、真实provider和正式安全门须绑定其实际输入取得证据，普通样本通过不构成整包或生产资格。

### 17.69 身份别名的有界接收储备与真实frame占用

内部Array/struct与Class根的后代ref可以包含实际Class、Function捕获及私有Cell。初始完整接收沿既有拥有型遍历观察真实可变Class/Cell句柄，按实际出现次数收集身份键。已准入carrier的相等性只标识同一对象，不授予字段、构造、调用或loan权限。登记表仅保留这些真实身份的拥有引用；不保存整个根Value快照、字段地址或隐含根访问。非活动Nullable/enum分支不制造身份，普通声明和所有实际可达函数仍独立准入。

本节的真实别名预算规则取代17.62–17.66对活动后代身份的初始投影拒绝限制；外部纯数据参数按17.70接收；外部身份实参、身份常量导出、模块状态和未知调用的拒绝继续生效。初始root接收费用与每个descriptor的真实selector跨度单独保存。实际路径使共同Value接收再次访问完整根时，先按其实际selector次数付费；类型图边数不能代替路径次数。子loan共享稳定的原始预算拥有记录，各descriptor与live接收费用仍独立检查。

每次Class、Cell或路径写入在共同Value变更之前完整接收incoming值，并收集它实际包含的身份及次数。先按目标canonical Class/Cell身份在所有真实活跃loan中查找已登记的出现次数；按该次数乘以incoming接收实收费的四倍，单调扩大相关接收储备。新的嵌套身份以同样出现次数加入原始登记表。只有该原始拥有记录维护身份表，父子loan不能重复登记同一拥有表。每次查找、扫描、复制、计数和扩容先付原账本work；算术溢出或无法支付立即拒绝，失败可留下保守储备但不退款或执行实际写入。

身份键持有实际lease，防止对象销毁后地址复用把新对象误当已登记别名；这些lease不改变Array的逻辑数据快照。临时incoming身份表只同步借用仍由调用者保持存活的输入，完成即释放。表扩容需要的旧加新存储及同时遍历scratch占同一剩余frame上限。所有活跃表字节与activation累计，正常返回、错误、panic及每个准备失败前缀均按原拥有者释放；最后drop不分配。稳定frame/loan地址与原始登记拥有者一起存活，不跨可增长向量保存元素指针。

写入仍运行原目标Cell/Class回边检查、真实prepare/commit/abort/release协议和完整Value接收；身份登记不替代权限、闭包、所有权或循环检查。新Class插入后的后续别名增长、同一Class在多个字段出现、真实捕获Cell、嵌套重借用、旧COW快照及错误/panic cleanup组合都由相同规则约束。完整步骤/深度/frame/output边界、同owner耗尽、物理故障逐点和最后拥有者寿命需要各自实际证据。

本机制保持128000000 work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth及policy2/8MiB输出。公共Value/Call/Instance/SourceContext布局、schema和opcode不变；唯一Lowered evaluator、共同数值核及独立Source重放保持。局部参考通过不授予完整FI、provider、正式安全或P11整包资格。

### 17.70 外部关闭数据实参的独立有界接收

leaf/calls CTFE入口可以接收已经拥有真实Value和不可变TypeArena的关闭纯数据实参：标量、String、Tuple、Nullable、Array及struct/enum。顶层Unit仍不是实参。整个声明类型族必须获准，不能凭当前不活动的分支夹带Class、Function、Cell、Error、Task、Atomic或其他身份/资源。所有可达函数、target、Checked身份和权限仍完整复验。本节取代前述各节对全部外部复合实参统一拒绝的临时限制，不扩张未获准值族。

接收者先按原compiler ledger支付64 work，只观察源carrier的真实固定header并同步借用它实际保活的TypeArena；这一步不扫描尚未付费的字段。随后完整检查关闭数据类型。不同池的本地type ID或nominal ordinal没有共同含义：接收按真实限定module/name、种类、泛型实参、所有字段的名称/权限标志/关闭类型、enum分支名称与范围、native身份及源码指纹逐项核对。暂存类型对的有界工作表在本次作业原ledger分配、查询和释放；递归类型引用不跳过剩余声明字段，也不把类型相等当构造或执行授权。普通特化匹配器要求共享nominal声明身份，不能把该前提移用于任意foreign池。

每个实际活动数据节点都复制到本次调用的真实compiler Domain和目标TypeArena。String按完整UTF-8字节复制；Array逐元素接收并保留capacity，不能把变量长度向量直接当固定frame字段数组。Nullable/enum仅复制当前活动载荷，同时保留完整类型准入；Tuple包含真实Unit字段。源Value在同步接收期间保持存活，返回metadata和字段借用不进入结果。源对象真实引用计数/寿命检查继续成立，临时保活的work和inline快照分配明确向当前接收者原ledger收费；源ledger即使已经耗尽也不被扣费或重置。最终快照不依赖源Domain、源Artifact或其调用者ledger引用存活。

执行前完成全部实参快照，再进入同一Lowered evaluator。类型复验与展开使用原compiler work/allocated/live额度；实际接收栈、固定bookkeeping、临时字段向量、扩容时新旧共存及Value观察scratch共同受原剩余frame约束。所有分配、扫描、复制、临时retain和实际节点访问先收费，失败保全空结果、原实参与全部可释放前缀，不退累计work/allocated。不同nominal或关闭类型不匹配返回BAD_ARGUMENT，未准入身份返回NOT_SUPPORTED；原预算、frame、step、output、OOM与Value限制的错误映射继续适用，不能通过语言catch或运行期fallback绕过。

这里是对既有拥有式数据的复制，不是从类型描述取得私有成员、构造、调用或loan权限。Source独立重放仍要求17.67的真实声明owner和精确materializer边；泛型源作用域中的闭合thunk按17.71办理。输出逻辑大小只计最终发布结果，输入接收仍支付原完整内存与work。保留128000000 work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth及policy2/8MiB输出；不改变Value/Call/Instance/SourceContext布局、schema、opcode或构造接口2，不新增evaluator、native执行或持久结果缓存。完整逐点FI、same-owner重试、所有边界/寿命、provider和正式安全资格仍须绑定实际固定输入取得；正常或首末点通过不能替代它们。

### 17.71 泛型lexical作用域中的关闭comptime thunk

外围函数或方法具有泛型参数，不再单凭这个事实拒绝comptime；外围已经发生普通泛型调用而拥有类型实参表，也不构成拒绝理由。thunk仍是无运行期实参的真实普通函数，经过完整Built检查、普通特化及复验、Lowered和同一个有界CTFE，再由独立Source owner重放完整检查。它只能引用已经关闭的类型和调用目标，例如在泛型函数中计算固定标量、拥有式Tuple/Array或显式关闭的普通泛型调用。

类型名继续沿实际外围lexical上下文解析，包括泛型参数对同名全局类型的遮蔽；不通过清空类型作用域把开放类型误解成另一声明。真实nominal owner和MEMBER_HELPER规则保持。thunk不继承外围运行期参数、局部变量或this；无权从类型描述、helper名称或关闭结果推导额外访问权限。封装后的真实指令类型和完整调用类型实参表逐项付原ledger work检查，含开放类型参数的条目在执行前拒绝；checker及完整可达闭包准入继续复验，不以该前置检查替代。

本节限定上下文无关的关闭thunk。依赖外围类型实参、在不同关闭T下产生Array<T>、T?或不同结果的Program表达式由17.78接回；一个语法站点的单一Value不能代表多个特化结果。普通泛型继续定义处按约束检查，不能在实例化时重解释AST、借宿主执行或保留运行期fallback。Library未来泛型实例及完整资格仍是未闭合责任，不得因这里的上下文无关正例宣称完成。

每次Source构造、关闭性扫描、CTFE及独立接收共同消费同一原compiler ledger；失败不退work/累计分配，输出和可释放前缀保持。原128000000 work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth、policy2/8MiB输出和原错误映射不变。共同Value的scratch LIMIT仍沿既有映射报告CTFE BUDGET；frame直接拒绝可报告FRAME_LIMIT。正常、预算边界和首末故障控制不替代完整逐分配FI、provider、正式安全或整包资格；公共布局、schema、opcode及构造接口2保持。

### 17.72 保留真实泛型定义的关闭实例结果

编译器内部的关闭实例结果所有者接收真实Checked产物、函数序号、显式target及原有限CTFE限制。该函数必须具有普通特化产生的INSTANCE证据、真实原定义与完整非空类型替换，并且没有运行期参数；非泛型函数和需要运行期实参的函数不能借此入口取得实例结果。每次工厂调用都独立写出并接收完整Checked字节，再由同一原compiler ledger执行普通Lowered与唯一CTFE；不接收调用者提供的结果、PASS提示或另一个预算owner，也不缓存结果。

所有者同时保留独立拥有的关闭Checked、Lowered、真实原泛型定义/替换以及拥有式Value；它们可以长于原Source、packet、输入Artifact与ledger调用者的寿命。借用视图发布前完整验证当前拥有的两份产物，并重新写出当前Checked字节，与Lowered实际来源packet逐字对应。相同签名或结果类型、另一合法替换、摘要或先前验证成功都不能代替当前输入对应。观察仅标识真实来源，不授予构造、成员、私有调用、loan或指令改写权限；调用者必须在整个借用期间保活且排除修改。

所有准备、复制、完整复验与观察先付同一原ledger费用，失败保全空输出、不退work或累计分配；最终释放不分配。原work/allocated/live、steps/frame/depth/output上限、错误映射、Value/SourceContext布局、schema、opcode与构造接口保持。本入口只完成关闭实例执行结果的拥有和对应边界；公共Program逐实例Source接回另见17.78，Library未来泛型实例仍待完整实现。完整逐分配故障、原owner重试、精确边界、正式安全与provider资格必须分别绑定实际固定输入，不由小门或此接口的存在推导。

### 17.73 真实关闭实例结果的独立 Source 提供函数

编译器内部的实例常量接收入口从实际文件、文本或overlay完整构造Program Source，再执行普通特化。请求以原定义和本次真实收集实例的一对序号选择目标；完整INSTANCE来源、定义对应、实际非空类型替换和零运行期实参仍由原检查与17.72工厂验证，不能按裸名字、跨池类型ID或调用者提供的Value选择结果。每个请求独立执行唯一CTFE，显式target及原steps/frame/output/depth限制不变。

接收者在另一份SourceContext中对同一仍保活、不可变的真实模块图重新构造普通定义，仅将已执行结果通过原常量配方写成新的无运行期实参函数。原泛型AST只在各次普通Source构造中检查，不按每个关闭实例重解释。新函数的声明祖先、模块和lexical nominal owner来自当前真实原定义；不从结果类型或名字伪造来源。原泛型定义及其要求调用保留，经完整普通Checker、根效果推导、查询发布、packet接收及后续特化重新建立证据；不删除原关闭证据再把私有witness边当普通公开调用。

实际关闭类型实参按自己的已验证类型树复制并驻留到当前Source池，保留原替换深度128和原ledger费用。共享子树使用本次接收拥有的映射；活动inline依赖拒绝。nominal身份必须对应当前真实声明，字段缓存由当前声明和实际替换重新推导；外来字段缓存不授权限。这样可接收仅在特化后出现的构造类型，不要求其本地ID已存在于原Source池。同一接收可为不同实际替换生成不同Array、Nullable、Tuple和nominal结果，String保留完整显式字节长度，Unit不产生虚构值槽。

函数外的私有拥有式结果继续使用17.67的真实声明owner、literal-only materializer与精确调用绑定，不把数据观察升级为一般私有构造权。结果函数保持私有，获得其序号不授予运行期外部入口权限。所有Source、特化、工厂、类型接收、配方和发布共用原有限compiler ledger；失败保全空输出、全部前缀可释放，不退work/累计分配，最终释放不分配。公开SourceContext/Value/Call/Instance布局、schema、opcode、构造接口和预算不变。

该入口建立普通Program Source中真实关闭实例的结果接收与提供函数，不把提供函数自动接回某个comptime语法站点。目前含comptime站点的输入、Library模板后续绑定和无当前Source声明节点的定义仍拒绝；公共Program逐实例comptime由17.78另行接回，不由本手工选择入口获得。这些限制不是完整C0/C1完成定义的缩减。完整物理FI、原owner重试、精确边界、当前完整矩阵、正式安全和provider证据必须分别取得，不能由定向正例推导。

### 17.74 同步批次中的独立有界执行

编译器内部批次只在一次同步调用的完整动态范围内共享同一不可变Lowered的整体验证。每个零运行期实参根仍逐一建立当前完整可达闭包、类型/Cell/指令准入、显式target与Checked身份，并使用原唯一执行核和独立steps/frame/output/depth限制。每根拥有自己的执行状态与值所有权；重复根也重新执行，不共享可变运行状态。所有根、共享准备和结果共用输入的原有限compiler ledger，不续额、不退累计费用。

拥有型实例批次先完整核验所有真实INSTANCE定义与非空替换，将实际Checked独立写入并接收一次、普通Lowered一次，再执行全部选择。全部结果成功后才发布批次拥有者；任一根失败释放已产生值并保全空输出。一次视图借用完整重写当前Checked、验证当前Lowered并逐字对应其实际来源packet，再检查全部定义/结果后原子发布全部视图。不能保留准备令牌、布尔PASS、旧摘要或跨调用验证提示；后续调用必须重新验证当前输入。借用要求拥有者保活且输入不可变。

17.73的Source实例接收使用此批次拥有者，共享独立接收产物，仍为每个真实替换分别执行和写出常量配方，完整普通Checker、权限和泛型witness证据保持。公开ABI、schema、opcode、预算和未完成comptime语法/Library边界不变。实际物理分配减少后须重测完整新分母，保留旧固定输入证据；首末故障点不等于完整FI，原门与时限不缩减。

### 17.75 真实泛型 comptime 调用的内部执行接点

Source对依赖词法类型实参的comptime表达式生成真实普通泛型helper，继承原定义的符号binder、约束、模块及名义owner，并在真实调用上显式记录有序类型实参。完全关闭的helper仍不携带无用binder。符号结果只进入普通Built检查；只有普通特化关闭后的真实类型、完整可达闭包和限额通过后才能进入唯一CTFE，不按实例重解释AST。

内部执行入口自动收集本次Program图中实际形成的泛型comptime调用，无调用者函数序号、外池类型ID、Value或PASS。每项保留当前原定义/原调用指令与关闭caller/callee/指令坐标，经17.74拥有批次独立接收和执行。视图完整复验当前产物及实际来源packet，再逐项核真实调用和全部有序替换，最后原子发布。Checked与Lowered的类型ID各属自己的池；类型关系按完整结构检查，不能直接比较外池ordinal。结果与原定义在AST、session及生产者死亡后仍保活，最终释放不分配。

这些结果是编译器内部的站点执行数据，不发布含未绑定comptime的Source程序。公共Program入口的完整常量接回见17.78；Library未来实例与无当前Source节点的站点没有由本执行入口获得权限。全部收费来自原有限ledger，原steps/frame/output/depth和work/allocated/live不变。完整语法接回、规范站点/结果绑定、独立packet、完整FI与正式安全仍须各自完成，不以此准备接点关闭C0/C1。

### 17.76 泛型编译期调用的规范站点与关闭结果绑定

共同construction拥有真实Source caller/指令/helper站点和按站点、有序关闭类型向量排序的结果绑定。词法helper保留调用者的完整binder、约束、模块及nominal owner；调用上的完整符号实参必须逐项对应。绑定仅引用同词法owner下的私有、无运行期参数、无泛型参数的普通literal provider。共同Checker验证实际调用、全部关闭实参及原约束、完整结构结果类型、provider纯字面量边界和helper完整引用库存；同结构的重复键拒绝。名称、相同签名、裸类型ordinal、旧身份或PASS不构成对应。

普通特化只对真实当前调用及完整关闭替换选择provider，缺键编译失败。INSTANCE对应检查独立重做同一选择，保留原泛型Source、普通requirement/private witness以及其他body/effect验证；不在verifier执行CTFE，不抹除关闭来源。投影INSTANCE和Lowered不携带未解决站点，递归来源仍完整拥有原表。表、每项实参、wire读写、clone、清理及失败前缀均使用接收方原有限ledger；最后释放不分配，不退款或重置预算。

由于共同输入布局与Module编码实际增加站点和绑定计数及其字段，Checked协议使用17.6所列实现常量；construction C接口只提供xr_xir_compile_construction_new_v4并要求完整槽事实视图，旧无版本、v2和v3构造符号退休，旧wire拒绝，不保留shim。每个Module在物化目录后编码site_count与各caller/instruction/helper，再编码binding_count与各site/argument_count/arguments/provider；递归来源同样编码。Value24、Call29、Program30、opcode及全部既有预算不变。历史字节保留为拒绝向量，当前固定向量由独立完整字段模型推导。

本节贯通共同规范绑定依赖，无AST typed literal接收核见17.77。公共Program逐实例常量接回见17.78。Library规范站点、完整键与未来实例接回按17.81执行，不得丢弃表而保留运行期helper调用。完整Library资格、全FI与正式安全仍须分别取得，不能将本机制或定向验证视为P11/C0/C1完成。

### 17.77 无AST的拥有式实例字面量接收

内部typed literal接收核只接收17.74的真实拥有式CTFE批次、准确结果数及同一原有限编译context。每次先完整复验当前Checked、Lowered及其实际来源packet，然后借用实际原泛型定义、完整有序关闭替换和拥有值。调用者不能提供Value、外国类型ordinal、AST节点、声明名或PASS。所有语法生产者可以已经销毁；批次在整个同步借用期间保持存活且不可变。

接收方复制可变函数/类型描述头，以真实Checked声明建立库存，复用同一普通常量recipe writer，生成私有、零运行期参数、非泛型provider。关闭实参按完整结构复制并intern到接收池；专化后才出现的新类型无需原本就有本地ID，完整有序向量由返回结果独立拥有。原泛型函数、约束、requirement/private witness、模块/nominal身份和全部原TEMPLATE根效应契约保留；新增literal函数生成普通契约，完整共同Checker重新验证所有body/effect和构造绑定。不会把关闭INSTANCE伪装成无来源Built，也不清空原TEMPLATE来绕过验证。

Array、Nullable、Tuple、struct/enum、标量、String和Unit继续使用原配方语义。私有字段值在其实际声明库存中解析唯一模块及nominal owner，通过17.67同一literal materializer及精确调用绑定接收；不伪造AST/query声明，不由结果类型授予一般私有访问。既有materializer绑定和comptime表完整复制。最终Checked拥有全部函数、类型、字符串、契约及构造信息，批次和生产者死亡后仍可独立packet写读、普通特化、Lowered和唯一CTFE。知道私有provider ordinal仍不授外部运行期入口权限。

整个操作、当前复验、类型接收、配方、契约和最终检查计入原work128000000、累计分配64MiB、live8MiB；不重置、退款或提高steps/frame65536、depth128、policy2/8MiB输出及替换深度128。任一失败不发布部分结果，所有前缀可回收，最后析构不分配。公开布局、schema30/contract75、construction C3和opcode保持。本内部核只负责literal接收；公共Program组合流程见17.78，Library未来实例收集与重定位另见17.81。完整FI、原owner重试、当前全矩阵、正式安全/provider及原C0/C1退出门仍各需真实固定输入证据。

### 17.78 公共Program的完整逐实例comptime接回

文件、文本和overlay的公共Program Source入口接受依赖实际外围类型实参的comptime。源定义始终按真实约束、词法模块/nominal owner及完整TEMPLATE检查；不按实例重解释AST，不隐式捕获外围运行期参数、局部或this。初始Source是未发布的准备输入。自身关闭的表达式仍由唯一Lowered CTFE执行，再在另一真实Source owner中按普通recipe重建；开放helper保留真实符号调用，跨这两个Source库存的预期类型以完整有序binder恒等替换核对，不能把开放类型误当作零实参关闭匹配。

随后普通特化收集当前真正出现的关闭caller/callee及原定义/指令坐标。每项按原独立执行限额进入同一拥有式CTFE批次，完整复验后由17.77接收私有literal provider及必要materializer。当前实参向量属于接收类型池，按完整有序结构去重，站点及键规范排序。没有实际关闭实例时不伪造执行或Value，仍保留所有符号站点。混合关闭/开放、多站点、方法、跨模块私有witness、实例化中新生类型和嵌套comptime遵守同一规则。

最终construction拥有全部站点/当前键/provider绑定，全部原泛型、约束、原函数body、requirement/private witness和TEMPLATE保留。普通共同Checker重新完整验证body/effect/构造和规范对应，成功后才发布Checked及独立query/syntax/dependency快照；query类型池先接收最终新增类型头，已有语义类型ID保持原前缀，显示schema可在其后继续产生。所有函数、类型、契约、向量及字符串独立拥有，生产者和packet字节死亡后仍能独立读写、普通特化、Lowered及运行。

普通特化只在真实站点和完整关闭键下选择provider；缺当前键编译失败，不留下运行期helper替代comptime。嵌套外层literal可消除内层运行期调用，但原Source仍保留完整站点和实际收集键。根局部CTFE失败报告真实批次选择位置，再对应原语法站点；不通过重执行猜失败位置。批次准备前的全局失败不伪造根编号。错误、预算或OOM不发布部分Source，失败/重试使用同一原ledger，所有前缀可清理，最终释放不分配。

原work128000000、累计分配64MiB、live8MiB、steps/frame65536、depth128、policy2/8MiB输出、替换深度128和显式支持target保持。公开布局、schema30/contract75、construction C3及opcode不变。本节实现公共Program接回；Library规范站点搬移和未来键接回另见17.81，完整类型证明与资格须独立闭合。不得丢表后执行helper，也不以本流程或定向门替代完整C0/C1、全FI、原限额、VM/native/mixed、正式安全/provider及生产资格。

### 17.79 拥有式泛型comptime缺键观察

内部待求值接点只接受真实Checked Program Source。普通specializer按实际调用和关闭替换寻找第一个尚无规范绑定的站点；已存在绑定仍选择原provider，全部原泛型、约束、词法owner、requirement/private witness及完整TEMPLATE保留。没有实际缺键时成功返回空owner，不伪造执行或Value。缺键观察仅为编译器元数据，不是关闭INSTANCE、Lowered、Program或可执行资格。

接收方独立拥有完整Source、必要新增关闭类型和完整有序实参；类型ID原前缀保持，新生描述符随完整共同Checker重新检查。每次查询重新完整验证当前Source及其逐字packet对应，再重复真实普通专化发现并核对站点和完整有序类型结构。原生产者、session和packet字节死亡后仍可查询；修改当前body、类型、名称或实参不能凭缓存PASS获得视图。实参必须关闭并满足原helper的完整约束，不按实例解释AST，不清空规范表或TEMPLATE，不把已有绑定重新求值。

所有准备、复制、复验和重试共用原有限compiler ledger；预算或OOM原子失败，最后释放不分配。17.78的缺键普通特化拒绝保持。本观察接点不执行helper；17.80另行提供真实helper求值及Source键接回。Library表重定位由17.81接续，完整P11资格仍须独立取得。原schema30/contract75、construction接口3、Value24/Call29/Program30、opcode和所有预算保持。

### 17.80 编译器专用求值与无AST的Source规范键闭合

内部待求值专化入口从17.79的真实拥有观察构造完整关闭图。它复用普通specializer、完整原Source及TEMPLATE，保留真实Program entry、全部module initializer、原泛型/约束/requirement/private witness及已有绑定。已有键始终选原literal provider；当前缺键仅在编译器专用EVALUATION来源角色中展开真实helper body。共同Checker逐指令证明替换、调用/效果/私有权限与完整实例可达性，并证明固定caller/instruction/callee确属真实站点、关闭有序实参及尚无绑定的实际调用。目的标记仅选择语法，不能代替任何证明。

该角色不进入普通Checked/Library运输、普通再特化、VM绑定/运行/Program或native C发射。它经原完整Lowered流程进入唯一CTFE；原调用、函数值、cleanup、数据和所有执行准入仍生效，只有固定缺键helper可以作为执行根。生产者死亡后的拥有式批次和普通literal writer独立接收真实结果，保留原定义、词法owner、完整约束与全部模板契约，不按实例解释AST、不接收调用方Value或虚假初始化函数。非根选择及当前根、目的、body、来源或packet篡改必须拒绝。

编译器私有packet采用独立XRCEV语法和版本1，普通XRCHK仍严格为schema30/contract75且拒绝EVALUATION。私有头仍为64字节，payload先存little-endian caller/instruction/callee三个u32，再按共同模块遍历存储完整关闭图、EVALUATION来源及完整Source；Source递归的来源至多为普通TEMPLATE，禁止关闭或EVALUATION来源链。长度为完整payload，SHA256覆盖头前32字节与全部payload。独立私有读取完成EOF、所有权、类型、约束、body、可达性及根证明后才发布；Lowered身份绑定整个私有packet，并逐次核对固定根前缀。私有格式不能通过改magic/头、移除前缀或改变来源种类获得普通运输或运行权限。

内部Source接回入口只接受真实Checked Program Source，以原ledger独立接收输入，反复收集实际缺键、构造编译器专用关闭图、按原限额执行唯一CTFE，再由普通无AST literal核接收provider。新键以共同规范顺序插入原construction，有序类型向量完整拥有，原所有站点和已有键/provider意义保持。完整共同Checker复验新增Source后才继续收集；无实际缺键、未实例化或已由外层literal消除的内层调用不制造求值。已有provider可与当前helper body不同，甚至helper当前会陷阱，仍不得清表或重新求值已有键。最终Source仍保留原泛型和TEMPLATE，按普通packet、严格INSTANCE特化、Lowered及VM/AOT管线继续。

任意准备、接收、执行、重定位或预算/OOM失败均不发布部分Source，不退款或重置原账本。真实根局部CTFE失败报告原站点及实际状态，不执行重试猜位置；全局失败不虚构根索引。原work128M、allocated64MiB、live8MiB、steps/frame65536、depth128、policy2/output8MiB以及Value24/Call29/Program30、153opcodes保持；最后释放不分配。此入口实现无AST的Program Source缺键求值与接回，Library表重定位/公开接回另见17.81，本入口不授予全FI、VM/native/mixed或正式安全资格。

### 17.81 Library规范表重定位与公开未来键接回

Library Source保留开放泛型comptime的真实helper、符号调用、原泛型/约束/private witness及TEMPLATE，并将规范站点封入最终construction与独立query快照。Library本身不变为可执行Program。已有关闭表达式仍在原有限ledger上从同一不可变图独立构造真实Program、执行唯一CTFE并接收关闭值；开放预期/结果类型按完整有序binder身份对应，不以零实参关闭匹配误判。未来关闭类型不依赖Library AST、query或原session存活。

普通Checked packet/Catalog接收先完整检查当前产物及全部construction。导入按真实选中module视图映射全部函数，包括仅由规范绑定引用、没有普通CALL入边的provider；映射caller/helper/provider、module/nominal/interface owner、类型头与完整有序类型实参、private witness及精确materializer边。原instruction坐标保持；类型经共同结构intern而非算术偏移。builtin-only且无类型池的Library也拥有规范表接收者。越出实际选择闭包的helper/provider/owner拒绝，不能凭空添加初始化依赖。

导入表和本地开放站点共同按caller/instruction排序，既有绑定以映射后站点和完整有序键重新规范排序；冲突拒绝，不覆盖已有provider。construction独立拥有全部数据，完整普通Checker先证明当前表、类型、约束、body/效果和词法权限后才发布。开放泛型私有member helper须由真实规范站点或结果绑定对应；关闭comptime thunk没有泛型站点，只以私有、零运行参数、非泛型且无额外entry承诺的函数接收，普通词法/调用/效果验证保持，其余准入仍须独立满足。无泛型表的完整Library同样处理，不以空指针代替空泛型库存。只有当前完整construction已证明的规范provider或精确绑定materializer，且满足私有、无运行期参数/泛型/导出或root承诺的关闭纯数据字面配方，才可命名已描述的opaque替换类型；真实EVALUATION根的原站点和有序结果键必须先接入construction，再完整核验provider声明；无站点、错误目的/站点、已有键和只复制结果类型不取得该证明。当前完整body限定为普通literal opcode与精确materializer调用，完整类型约束、CFG、来源/效果及每个字段/构造权限仍须分别通过。不能把该命名规则授给普通调用、字段观察/写入、身份数据或公开入口。关闭实参中的普通数值/Rune类型不因不属于旧直接函数签名子集而被当作未知类型；类型实参不授予字段、方法或执行权限。

公开Program入口以17.80的同一缺键管线接回本地及导入的实际键，不再保留另一套开放调用结果收集路径。已知键保留原provider意义，当前helper body即使不同也不得重算；未实例化或被外层literal消除的内层站点不制造求值。关闭表达式的独立Source接收仍必须完整核验符号库存和最终query类型前缀。新增关闭类型的命名和词法证明必须在结果声明接回时闭合，不能靠公开私有类型、伪造依赖、清TEMPLATE或放宽字段访问绕过。任何失败均不发布部分Program，真实根失败保留原坐标与CTFE状态；没有Library AST时不能伪造语法位置。

所有重定位、排序、完整复验、执行、失败和重试计入原同一ledger；不重置或提高work128M、allocated64MiB、live8MiB、steps/frame65536、depth128、policy2/output8MiB或替换深度128。普通schema30/contract75、construction C3、Value24/Call29/Program30、153opcodes及私有XRCEV revision1保持。最后析构不分配。功能、当前完整类型证明、完整FI、原C0/C1、VM/native/mixed与正式安全/provider须各有固定证据，不能由定向接回推导完整P11资格。


### 17.82 Source 失败诊断与编辑器发布

Source失败诊断的原始line/column始终为一基字节位置，原诊断结构及SourceContext/Final布局不为编辑器坐标改变。可选失败输出使用独立拥有型XrXirSourceFailure：空输出在真实已定位失败时接收规范模块路径，parser来源和可用的零基UTF-16标量；该参数原子切换为此类型，没有旧路径输出签名别名。路径转移及清理不补做分配或work，显式free释放接收拥有权。

模块图在实际parser callback期间复制首个真实消息、模块及原始位置，并在当次文本仍有效时按原ledger投影UTF-16。CRLF是一个编辑器换行，独立CR遵守既有编译器字节列与编辑器行规则；非法边界不夹取、半UTF8/半CRLF不作为位置。Source corpus随后纳入模块的parse错误同样保留真实来源，资源失败不得改报为语言错误或部分成功。

语言服务器（`xray lsp`，§12.6）的诊断来自与 `xray check` 相同的编译过程和相同的资源上限，不另有一套检查：

- 一次检查读取全部打开的文档，打开的文档代替它的文件；同一批文本为每个文件得出一份完整的诊断列表。
- 位置按 LSP 以零基行号和 UTF-16 单位给出；CRLF 是一个换行，独立的 CR 也结束一行。
- 打开的文档的列表带上被检查的版本。检查期间又有编辑时，这次检查作废，旧版本的结果不发布。
- 被导入而没有打开的文件有错误时，列表发布到这个文件的 URI，不带版本。错误消失或文档关闭后，空列表收回先前的内容。
- 因资源上限或读不到文件而没能完成的检查不表示没有错误，先前的列表保持不变。

### 17.50 已发布Source定义的历史接收

持续Source拥有者只向下一候选输入提供本拥有者已发布的真实Checked Program和实际注册绑定。历史输入使用独立于Catalog Library的内部模块表示；不重新解析或拼接旧Source，不修改Program的linkage，也不以查询名称构造函数、泛型或名义类型身份。接收复制并重定位完整Checked声明闭包，仍进入唯一Built→Checked→特化复验→Lowered管线。

词法作用域与模块出生身份独立：模块的`lexical_scope=0`表示独立作用域，非零值为同一作用域规范模块编号加一；引用必须在界内，不能指向自身或另一条引用。当前会话输入与准确接收的历史会话根共享词法作用域，普通导入模块继续独立。该关系只替代跨输入的模块私有可见性检查，不授予缺失依赖、私有成员、initializer调用或运行时存储权限。函数、名义类型、slot和初始化归属仍保留准确模块。

作用域关系由拥有式声明、Checked packet、特化来源匹配、效果快照和Program proof保留并核对；所有接收族共用当前权威协议版本，旧布局直接拒绝。普通历史函数、泛型与名义类型正控已通过检查并在VM返回42；这些无历史状态正控不证明旧slot/cell复用、历史初始化仅一次或REPL成对发布。相应运行时对应和完整故障/安全门仍须单独完成。

运行时接收须先把准备中的Source记录绑定到真实封装Program：普通编译器重新推导准确特化/Lowered证明，并核对已验证Program保存的证明摘要及目标。记录拥有接收时产生的模块、函数、slot和类型映射；Checked函数编号不直接作为特化后函数编号。随后同一Source拥有者保留首个实际运行域，只接受该域的后继Instance事务。Program相同不授权另一个运行域。

接收事务在运行域预算内拥有模块与slot路由，直接指向实际出生代；多代路由展平。仅实际出生模块已完成初始化时，接收代才继承其就绪状态并跳过旧initializer；不复制旧值或制造空initializer。读取须继续通过当前静态模块权限、实际出生槽发布状态和普通值准入，收到的槽不能再次发布。

实际Source接收映射与已封装Program证明共同确定准确存储类型根；只有这些根及其组成类型可接收已有类型身份。类型图检查核对这种真实对应，不以同名、相同外形或相同编号建立身份。接收类型池保留出生类型池，形成无环拥有链；共享或已使用的目标不能修改，失败不发布半成品。值及紧凑存储恢复保留对象的实际出生类型和类型池，不把旧句柄改标为当前类型。身份对应不授予Domain、模块发布、borrow、构造或调用权限。

Array的长度、容量、索引读取、reserve、索引写入与追加在接收身份核对后，使用实际数据拥有类型池中的元素类型和布局。只读ROOT_SLOT路径继续指向真实出生槽，并检查原发布状态。路径保存每条数据边的类型池，用准确身份核对静态container与实际container；紧凑叶的打包、解包、图扫描和释放均恢复真实对象头。已有Error抹除视图继续保留Error标签与实际enum拥有者，不能恢复成具体enum标签。接收类型池中新建的Array可以存入出生池的紧凑元素，共享子树的写入仍先复制，副本保持独立。上述类型坐标转换不改变对象头，也不代替Domain或借用权限。

函数深层准入回调使用实际函数对象的出生类型池，核验真实gate、Program、entry、完整声明上界及捕获角色；接收方上下文和原work账本不变，嵌套准入及失败返回均恢复接收方类型池。显式弱化先验证准确接收身份和完整签名上界。规范身份未改变时，新建的无producer印记carrier仍属于实际出生类型池，并保留真实出生gate、entry和捕获。上界改变时，只有普通编译器已证明对应的接收body才能创建接收carrier；不能按外形匹配或复制producer权限。

根执行流的间接调用从实际函数gate选择出生Program的entries、类型池、准入上下文和Cell角色，每个frame保留自己的元数据坐标。同一个Call继续使用原executor、帧栈、深度、resume、取消、cleanup和累计账本；实参准备失败及子frame退出恢复父元数据，不复制或重置work。VM调用实参、间接callee、RETURN及生成C的RETURN/THROW保留真实对象头，不能用接收方数字类型编号重建旧对象的值视图。worker跨Program调用仍要求独立封装的producer与invocation对应，缺失时拒绝，Sendable不能代替该证明。

宿主调用旧函数仅为当次执行选择出生代。后续Source存储接收从准确的已发布代开始，不把最近执行的旧Program当作Source发布身份。pending候选、foreign Instance与stopped拥有者仍拒绝；逃逸函数在Source、Instance及调用者Program引用释放后仍保留实际出生Program和拥有的捕获，最终drop释放这些lease。本语义不宣称完整闭包族、额外函数/泛型类型根、完整G2/G3、REPL成对协调或完整资源/安全资格。

Cell读取与写入使用实际出生存储；跨池写入的身份查找在原工作量账本内有界计费，实际存储操作仍检查原Domain和借用权限。普通旧Cell副作用在后继候选失败后保留；只撤销候选的新绑定和拥有存储。I64/String与Cell<i64>历史、嵌套Cell/Array身份和写回已验证；真实Source的旧Cell读写也覆盖VM、native及两个混合方向。Class/Array全部操作、完整闭包/调用族、其他历史类型根与完整G2/G3、P14协调及全部资源/安全门仍未完成。

公共Source REPL拥有者一次性拥有真实Compiler、其Catalog与同一个累计Instance。完整MEMORY输入必须匹配构造时的namespace，经一次解析的真实AST进入同一Source成对事务；正常返回才发布，编译与运行失败不发布新声明，旧普通写入和已扣费用保留。poll/wait/resume/cancel共用真实运行驱动，输出回调期间的mutation返回BUSY。结果、读值与诊断拥有其真实数据，整个REPL及Compiler销毁后仍有效。若实际候选清理继续报告LIMIT/OOM，观察事件报告CLEANUP_FAILED并停止拥有者，同时保留原终态结果，不重新授予额度。

公共拥有者通过原有REPL解析规则接入共同Source检查器。真实类型推导后的非Unit尾表达式生成普通不可变声明、实际slot及typed reader，来源仍是调用者未经改写的AST节点。Program默认入口继续返回i64；协调者通过普通specialization与lowering对应启动该真实reader，初始化只求值一次。共享格式器从实际拥有的返回值准备完整显示，在同一累计输出额度内成功写出后才成对发布；宿主显示失败中止候选并停止拥有者，旧普通副作用保留。后续输入的it选择准确的已发布声明及出生代，Unit与失败候选不替换它；None不显示但发布实际可选值。顶层it声明保留，局部可遮蔽；历史函数继续绑定定义时的旧结果。函数显示采用既有规范文本 `<fn>`。普通与交互历史不能混用。完整CLI资格、原38项、额外代际用例、既有profile/TLS/scheduler行为、完整FI/安全及SDK/provider退出门仍须独立完成。

公共REPL的rooted文本要求真实绝对路径及空namespace，由原Compiler的Catalog、manifest限制和累计ledger发现最近project或SCRIPT authority、lockfile及普通相对导入；无效近层配置不退回SCRIPT。调用者路径和字节只借至begin返回，原AST拥有者的描述不改写；authority的逻辑路径另传共同Source内核，模块图拥有已准入authority和路径副本。交互代的新模块声明身份以真实会话namespace、输入序号和原canonical身份作长度分界；resolver身份与物理I/O根保持原值，历史Checked名字保持出生值。相同文件再次输入及同名同形类型仍有不同声明出生身份；名称和范围观察不能授权历史存储。真实FILE入口在原Compiler累计ledger上解析相对路径、准入最近authority并读取普通文件快照，同一次AST事务拥有字节；begin返回后路径和文件可改变，缺失或非普通文件不退回MEMORY。输入完整性观察在相同ledger上运行真实lexer，开放分隔符和未终止字面量需要续行，其他语法错误留给原parser；pending、重入及资源失败保持观察输出不变。命令行目前没有接入该拥有者（§12.6）。历史Program的时钟/时区/计时器指令保原host语义与效果，不扩大普通库导入范围；yield与计时器只以真实epoch/wake恢复，Task subject观察不授予执行权限。原38项及其余完整退出门仍须迁移和验证。

结构体字段读取先由出生arena与序号经原精确接收表取得当前arena的本地类型，再执行原值准入。跨池查找计入当前work额度；不按形状授权、不重标记carrier、不把出生序号直接当接收池序号。无关的同形arena、缺失work及越界字段仍拒绝并保空输出。

可见REPL名字和类型显示事实在候选执行前由真实Source声明准备，只有成对发布后才替换公开观察；内部结果及函数值槽不进入用户声明计数，当前it另有明确标记。函数声明在根初始化中构造一次真实函数值并保存到普通不可变私有slot；读取经该slot的真实出生reader，不调用用户函数体。观察中的出生Source序号、名字及类型文字不能授予编译、构造或执行权限；没有已准入显示文字的类型以缺失观察表示，不能编造替代名字或因此拒绝合法输入。

.type接收一次解析的单个表达式，在共同Source检查器中求值并调用真实typeName逻辑，返回拥有的String。该临时候选只能中止，Source发布入口也拒绝发布它；旧普通副作用和累计费用保留，可见元数据与it不替换。赋值和Unit表达式同样按真实typeName语义处理，不拼接或渲染源码。CLI调用者已接入真实公共拥有者；原38项以及完整profile、生命周期、资源和安全资格仍须完成，公共观察与查询用例不替代这些退出门。


跨输入的可变Array push通过出生Program中的普通已检查操作函数修改其真实Cell；接收方只传已求值一次的精确元素值。这个函数在出生模块内通过SLOT_PLACE执行ARRAY_PUSH，不将该绑定的引用作为返回值泄出，不直接访问外模块slot，不复制另一个可变存储。普通只读Array访问调用真实出生reader，const写入仍拒绝。操作函数的序号和完整签名来自原Compiler拥有的语义记录及实际Checked接收表，并随其深拥有、收费及销毁；名称观察不授予权限。该接线不代表全部Array/结构路径/ref或额外可调用族已经完成。原REPL夹具迁到现行语法：类字段不写var、构造器写init；空结果由有准确Optional返回类型的匿名函数产生，独立保不显示、it存在及用户绑定为零的预期；无上下文null与旧字段修饰符继续拒绝。

公共C写入借用真实Value，通过最新已发布可变声明的普通出生writer执行。writer的准确Checked签名经特化与Lowered对应登记到同一Instance；名字只选择声明，实际参数类型、arena身份、出生权限和运行预算由普通Instance准入决定。不转换或重标记值，不隐式创建声明，不发布新输入或替换it；const、函数声明、缺失名字、错误类型及无关同形arena拒绝。pending与回调重入返回BUSY，写入共享原累计ledger并在返回前清理实际activation；失败清理停止拥有者。旧函数仍读取同一出生Cell，返回的拥有读值可在整个拥有者销毁后存活。原字典测试以显式类型声明为前置，保真实C写入/读取、覆盖数量不变及缺失输出为空；损坏真实Checked类型表或函数范围不能授权后续输入。

Class字段读取和即时贷款也保真实出生carrier：VM以当前已检查operand类型准入，值存储经原精确类型接收表回到真实owner arena，Class贷款、模块存储、worker和字段权限继续由原检查决定。历史Cell与Class的carrier序号不当作当前池序号，不重标记或按形状授予权限。

宿主产品共用本机Lowered目标和Instance默认配置；后者重置全部trace/provider上下文并安装真实系统时间provider，调用者随后显式设置输出与预算覆盖。Compiler保存已准入目标，REPL沿用同一值；目标/ABI观察与旧profile名字均不授予权限，真实Catalog、Checked、sealed Program与Instance仍决定准入。缺失目标或错误Value ABI在Compiler构造前拒绝且不扣资源，错误配置前缀保持输出不变。

公开交互调用总是选择显式拥有者，不按线程中最后创建的VM选择会话；多个拥有者各保Compiler账本、Domain、执行器、回调上下文及终态寿命。普通Array分配的同步根使用执行器内联的真实根Call，不创建子Task；go才在同一拥有者中建立真实子Task及FIFO。子Task的yield由共同执行器调度，根的真实对外yield才按观察到的epoch/wake恢复。一个拥有者销毁不改变另一个仍待执行的子Task；拥有读值和结果在两者销毁后仍有效。这些入口检查不代替完整worker/ref/Task、资源与安全资格。


### 17.51 公共 Task 的终态数据观察

公共拥有型 Task 可将已经完成的真实终态复制为独立拥有的 Result。观察成功返回 OK；调用者再读取 Result 的 RETURNED、THROWN、PANICKED、CANCELLED 或其他真实终态。终态自身的 LIMIT/OOM 不能与复制失败混淆：只有内核实际复制出的完整结果才可发布；复制或最后外壳分配失败保持空输出。读取和拷贝继续消耗原 Task Domain 与原 Compiler 的累计账本，不重置资源或访问已经死亡的 Compiler。

Pending 只返回 BAD_STATE，不分配结果外壳、不推进、等待、取消或取得 executor lease。重复观察与 alias 保同一真实终态；Task、Program、Compiler 和 Instance 可以在成功后释放，结果继续拥有准确类型、Error/Panic 与 UTF-8/NUL 字节。结果数据的拥有不授予 Task 执行、跨 Instance、Class 成员、借用或 callable 权限。Array 和名义成员的受信内核 getter 不能因存在而直接成为公共权限；完整访问与推进 lease 仍须实际 owner 的独立接收和验证。

### 17.52 公共 Source 的解析失败诊断

格式有效的宿主请求遇到源码语法错误时，file、text、AST 编译以及 REPL 输入和类型查询返回 INVALID。诊断接收实际解析器的首条消息、行列和失败模块路径；导入语法错误指向被导入文件，MEMORY 根没有物理路径时为 NULL。消息与路径由诊断拥有，调用者输入、AST、Compiler 或 REPL 销毁后仍有效。请求诊断与否不改变语法失败状态，拥有诊断消费者的解析不另向进程 stderr 打印错误。

坏宿主请求仍返回 BAD_ARGUMENT。解析或诊断接收中的真实 OOM/BUDGET/IO 保留资源失败，不映为语法错误。普通语法失败不发布 Program 或新 REPL 声明，且同一 Compiler/REPL 可继续接受合法输入；资源失败保持既有累计额度与粘滞状态。

### 17.53 公共 Source 的 NUL 字节拒绝

显式输入长度中的 NUL 和实际源文件中的 NUL 在解析前被拒绝，合法宿主请求返回 INVALID。诊断使用真实验证位置的一基行号和字节列、固定消息 `source text contains an embedded NUL` 以及拥有型失败文件路径；MEMORY 根路径为 NULL。导入错误指向该被导入文件。诊断可在源字节、路径、AST、Compiler 和 REPL 销毁后继续使用，同 owner 后续合法输入仍可成功。

NUL 验证具有独立的 SOURCE_INPUT 来源，不伪称 parser 回调。根文本、rooted overlay、真实文件和 AST/REPL 扫描继续使用各自原累计账本；诊断或路径接收失败保真实 OOM/BUDGET。不可表示的行列返回 BUDGET。失败不发布 Program、新声明或 authority，不回退 SCRIPT，不在清理时分配。run、check 和 check --syntax-only 报告实际失败位置；语法检查仍只检查被指定文件。

### 17.54 公共 Source 的拥有型 Program 接收

公共 Source/REPL 的 Program 构造消费真实 Lowered Input 与 Final 的共同拥有型接收者。内部转交只移动实际物理 owner，不保存语义验证结果、不授执行权限；外部 packet 只借用当前同步输入，由 reader 解码成同一种拥有型 Input。接收者在准备前和准备回调完成后独立验证当前语义、完整声明、body、layout 与实际描述符，成功才一起转交 Input、入口及参数表，失败保全调用者 owner 和空输出。Program 直接保活所接 Input 的规范声明，销毁和失败清理不申请新资源。

出生函数的 Source 对应关系通过真实特化映射及新 Lowered body/layout 与 Program 所拥有的 Input/Final 比对建立，不以 wire 摘要相同代替该接收证明。模块 lexical_scope、storage 和既有出生身份继续逐字段核验；函数、成员、ref、Task 的执行权限仍来自真实 Program/Instance/Call。

此接收布局使用 Program ABI33；Value24/Call29 和 Checked30/semantic76 不变。旧 Program32 及更早前缀拒绝，不保留借用 Proof/layout reader 或兼容别名。SDK 的 Packet/ProgramSpec 真实布局由独立声明模型和宿主 C11 核验；完整旧 SDK 向量继续保存为拒例。全部复制、深读、比对、失败与寿命继续使用原累计账本及既有首错状态。


共同Checked身份为wire32/semantic90：保留词法scope与module storage、CTFE稠密分母和materialization/site/binding，统一Map/Set/View、Generator/Iterator与全部十一条Channel操作。类型tag为Map9、Set10、Slice11、MutSlice12、Iterator13、Channel14；STRING_APPEND为153，Map/Set为154–175，View为176–183，Generator/Iterator为184–189，Channel为190–200。Value30/Call35/Program36绑定实际对象与借用回收、YIELDED及Channel等待/计时、拥有式Input和Generator接收协议；共同scalar仍为16字节，CallConfig含TimeProvider为168字节。SDK的SourceModule测量使用4600–4608，HashRequest使用4700–4708，独立自然布局模型共380字段。完整五方旧包在任何接收分配前拒绝，空及占用输出均保全；完整历史字节和独立字段模型保留，不能以生产writer输出更新golden。Final唯一拥有角色和捕获事实，不恢复已删除的第二清单。名义权限必须从当前canonical pool实例读取，声明序号不能替代泛型实参或pool身份。C11策略和SDK身份使用同一32/90边界；组合源码不自动取得各父输入的测试资格。

### 17.83 Iterator 与 Generator body 规范开发切片

Iterator使用唯一Type池中的元素描述符kind11。编号9/10属于固定Map/Set输入，不能表示Iterator；本独占输入在接收其治理实现前拒绝这两个编号。操作153–175保留给相同固定输入，缺少实现时没有任何准入stage；GENERATOR_YIELD为176。参数数组、result、flags及nominal字段均为空，parameter_span等于元素的真实span；元素可为Unit或已准入普通类型，内部Cell、未知类型及自身/前向边拒绝。同元素描述符不得重复。Checked沿现有kind/span/element字段编码，独立重读、克隆、定义上下文、普通泛型替换/推断、访问与Lowered验证仍检查真实元素。协议版本只由§17.6定义，本切片不增加公开Value/Call/Program字段或布局。

Source的Iterator<T>类型拼写绑定stdlib/types/iterator.xr及prelude唯一注册；共同生成器拥有完整声明、真实位置及源码指纹，不以同名用户声明或接收上下文制造原生权限。泛型元素没有额外Sendable要求；隐藏frame可能保存非Sendable环境，因此元素Sendable不构成Iterator的Sendable证明，Task<Iterator<T>>仍拒绝。

有真实yield的Iterator<T>函数按所属词法body标记Generator角色；不信任旧analyzer的is_generator，也不把嵌套函数的yield算入外层。角色保存在既有FunctionIdentity的独立GENERATOR位；NoSuspend义务只读取自己的位，不能把非零角色当作NoSuspend承诺。合成defer helper不继承外层Generator角色。规范GENERATOR_YIELD操作的指令类型为Unit，可选操作数必须匹配Iterator真实元素；Unit元素没有SSA载荷。声明结果仍为Iterator，generator body的正常RETURN完成类型为Unit，因此产值与EOS不同。当前可验证范围包括真实Source→Checked独立重读→特化/Lowered→VM及真实生成C的本机执行，含调度Task.yieldNow()与yield ()的区分。

Generator独立输入的认证拥有式Cell、nth消费及词法循环关闭以Checked89/Call34原子接收；当前五方组合使用wire32/semantic90及Value30/Call35/Program36，并保留当前独立元数据和共同Call/Instance布局约束；Iterator需求动作、四种内部等待和单消费者私有存储继续沿唯一协议。完整旧Value24/26 Domain前缀在访问新字段前拒绝；完整旧73/74/84/85/86/87/88包在头部拒绝且不分配。新Generator完整包从独立命名字段模型构造，正例与角色、元素、Unit载荷、ref参数及未知位拒例不得以product writer输出推导。generator入口必须具有封闭Iterator结果，产值经共同Call的拥有式YIELDED状态转移；正常完成返回Unit。取走产值恢复同一frame就绪，不分配wake；只有真实调度挂起产生wake。普通结果take、Task终态和resume都不能消费产值，取消须释放尚未取走的owner。

Source对真实generator声明的直接调用语法生成唯一GENERATOR_NEW177；普通CALL/FUNCTION_REF/GO操作仍不能执行body。创建在当前认证view下按封存Program的真实调用者/指令站点选择完整callee、结果和参数数；相同latent证书与独立provenance接收检查保留完整特化身份，创建不执行body，也不继承body的立即挂起/语言错误。每个Iterator在原Instance执行器和同一预算下拥有独立非移动Call frame；停驻producer不阻止普通root返回。最后一个外部owner释放只发布关闭信号，由共同FIFO执行器迭代取消并完成cleanup；Instance关闭先排空活动producer再退休代码，终态Iterator仅持有类型Arena和Domain存储。未启动producer的defer没有注册，关闭不得凭空执行。没有增加共同Call/Instance字段。

Source命名嵌套函数和匿名函数中的真实yield现在同样产生独立producer body；闭包值引用普通工厂，工厂仅以相同封存GENERATOR_NEW创建producer。闭包调用不执行producer body，命名闭包的自引用也指向工厂。拥有式常量String及Array逻辑快照可进入隐藏参数并跨挂起，普通泛型特化保留相同类型和capture对应关系；创建者修改原Array不改变已捕获的快照。词法函数清点为实际含yield的闭包独立保留工厂，不以旧analyzer标记授予角色。外部ref捕获仍精确拒绝；内部视图尚未接通。

可变捕获保留既定共享Cell身份，不能以值快照替代。GENERATOR_NEW沿真实操作数向producer参数传递拥有式来源；只有完整来源为OWNED且角色为OWNED_CAPTURE的Cell可进入隐藏frame。SCOPED、MODULE、UNKNOWN及混合来源均拒绝，未绑定的Cell参数也不能授予拥有式角色。Source直接ref参数与外部ref捕获继续拒绝；Program接收重新推导角色，真实Instance工厂从不可变权限表取resolver，frame准备再次检查Cell未借出且非模块存储。公开低层构造没有resolver时不能制造此权限。拥有式参数不建立跨挂起贷款，清理helper仍按原LEXICAL_CLEANUP协议借用父frame；代码退休前排空，逃逸产值保持自己的拥有权。

Source hasNext()/next()绑定完整治理声明的native身份8（6/7保留给固定Map/Set），分别生成ITERATOR_HAS_NEXT178/ITERATOR_NEXT179。两操作以Unit控制指令、一个真实Iterator操作数和独占正常/错误后继表示；正常值通过INVOKE_RESULT取得bool或元素，Unit没有SSA载荷。二者及nth的挂起效应来自到达接收者的producer：内建string.runes()游标原地扫描不可变UTF-8，不挂起；generator与来源不明的Iterator均MAY_SUSPEND。迭代器值经局部变量、别名与合流保留来源；经参数、存储位置、被捕获或以ref借出的变量取得时来源不明。工厂值携带producer的延迟Error事实，消费错误后继读取该事实，不能使创建立即throw。普通copy/local/参数传递保留身份，同一个Iterator在同一时间只能有一个已绑定消费者，self/重入/第二驱动准确拒绝且不扰动原等待。

消费者通过现有Call等待槽保留拥有式lease，wake同时认证executor、activation、世代及ticket。hasNext保留已产出的缓存值，重复查询不推进producer；next只转移一次缓存owner。缺少缓存时只由共同FIFO执行器推进独立producer，不在回调内递归执行后端；Task.yieldNow只让出调度，不交付值或EOS。producer完成全部cleanup后再交付终态。正常耗尽/关闭的hasNext为false，next以既定E0432报告；真实producer Error/panic保留供后续消费准确观察。消费者取消解绑并请求producer关闭，最后外部drop和Instance关闭仍由同一执行器排空。

宿主wake选择属于当前root operation，即使实际外部请求来自独立producer或Task。root取消成功立即撤销已选宿主票据；仍独立存活的Task等待在后续poll重选新票据，旧票据不能先于producer取消排空被再次接受。经过完整身份认证的自驱动是运行失败，沿原frame的结构化退出执行已登记cleanup；错误Domain/世代/身份仍按协议错误关闭。真实Source标准time.sleep、两级producer的Timer等待、正常/取消/stop/free/drop、伪票据、自驱动和循环第二消费者已有定向VM/native及两向mixed验证；这不代替完整外部事件、并发、FI和安全矩阵。

Source nth(index:i64)绑定相同治理声明并生成ITERATOR_NTH180，以Unit控制指令、Iterator与精确i64两个操作数及独占正常/错误后继表示。它丢弃当前位置起的index个产值，再转移一个产值；index为0等同next，负数在推进producer之前报告E0430，跳过期间耗尽报告E0432。每个被丢弃的owner立即释放，Unit仍是一个产值。消费全程保留同一消费者绑定，通过现有FIFO执行器逐项推进，不使用C递归；真实Timer仍按原请求等待。既有WaitRequest.after_ms仅在内部NTH等待中保存剩余丢弃数，每次递减使旧token失效；它不会成为宿主Timer时长。取消先解绑，再完成producer清理；错误与panic沿原后继传播，终态错误保持可重复观察。

Source对内建Iterator<T>的for-in只求值一次接收者，并通过相同hasNext/next规范操作逐次取得拥有式值；Unit绑定没有SSA载荷，循环变量保持只读且每次迭代闭包独立捕获该次值。进入循环前登记真实词法cleanup helper，continue保留登记，break、return、throw、panic和取消沿既有cleanup frontier关闭；Array快照和范围循环保留原路径，不登记Iterator helper。普通T泛型参数域不因Iterator<Unit>循环而扩大。

自定义值的for-in沿同一普通方法规则只调用一次iterator()，得到规范Iterator后复用上述词法循环。名义类型的READ方法与声明接口上的泛型见证保留可见性、完整参数/默认值、泛型证明、调用效果及真实Source引用；不是按方法名制造权限。ref receiver使用原可写路径和一次求值的选择器，普通factory返回后结束借用，不能从值副本恢复写权限；真正含yield的方法仍禁止保留外部ref参数。方法所属真实body的yield登记相同Generator角色；每个READ或静态生成器方法的公开身份是普通创建factory，原body成为私有Generator入口。直接调用、绑定方法值、静态方法值及声明接口见证均选择同一个公开factory；默认参数归属该factory，词法receiver与body局部仍归属原方法声明。factory只用GENERATOR_NEW创建停驻producer，不用普通CALL执行body。创建从不挂起；`@strict(suspend)`约束producer的函数体，`yield`本身不算挂起；参数义务仍保持其真实声明类型。已验证的自定义入口包括普通/生成器方法、逃逸绑定值、泛型方法值、显式调用、声明接口见证与见证值、静态方法默认参数、工厂真实等待/抛Error和ref factory。prelude Iterable治理、其余receiver/callable捕获与worker上下文的完整适配、标签/tuple等循环头及其余合法协议仍未完整接通，不把普通用户接口改称已准入的内建Iterable。

内部ITERATOR_CLOSE181是一个Iterator操作数、Unit结果、独占正常/错误后继的生命周期控制；它不新增Source close()方法。关闭跳过普通producer body，仅由共同FIFO执行器完成已经登记且不抛语言Error、不发生语言挂起的cleanup，再恢复消费者。内部WAIT_ITERATOR_CLOSE7沿既有Call等待槽认证全部身份，取消期间保留该join，不重复入队或提前解除。它没有语言Error或挂起效应；这不是允许用户defer调用hasNext/next、time.sleep、Task.yieldNow或抛Error，E0387/E0392义务保留。已终态关闭返回Unit，不重新抛出sticky body Error；执行失败和panic仍沿共同退出协议传播。

普通闭包factory返回Iterator或Task时，唯一Error CFG分别保存调用逃逸Error与返回值携带的延迟Error，沿相同封存actual边求固定点。已知空集合不被物理类型改写为未识别Error，真实不安全或未知集合仍拒绝GO。Task activation创建但不消费producer时，不因body的ROOT需求提前拒绝；冷丢弃不执行body或未登记的defer。实际推进必须同时检查producer及消费者执行角色，在hasNext/next缺少缓存及nth每次中间丢弃后再次推进之前拒绝非法worker body；缓存/终态交付及内部关闭不执行普通body。已准入worker producer在实际frame准备完成后复验全部输入，并从相同封存GENERATOR_NEW latent边选择完整上下文，写入现有producer frame的invocation字段；名义worker资格不能代替该证明，Cell仍须OWNED_CAPTURE、同Domain、未借出且非模块存储。当前静态消费来源ROOT精度尚未完整闭合，运行防线不授静态资格。

认证Instance的普通Call若将较精确callable实参交给同形状的较弱物理形参，须先通过既有weakening关系与完整值/gate准入；只在真实活动caller view下为尚未发布的callee frame建立独立拥有式carrier。原实参、声明与效果分类不改；承诺加强、参数/结果/模式变化、损坏值及外Instance/Arena仍拒绝。失败在frame发布前回收部分拥有者，OOM/LIMIT保留原状态；宿主start和没有认证view的低层Call仍要求精确物理类型。这是值表示转换，不以较强实参替代callee执行权限；固定/opaque来源及潜伏worker资格继续沿同一actual proof复验。

认证Instance的weakening若输入已持有私有Fn创建站点身份，必须先以当前Program/Effects owner、真实站点、目标、完整capture binding与原站点类型到当前carrier类型的单向弱化关系重新认证，再保留同一来源；没有来源的公开构造不能据此制造站点。输出carrier仍使用目的广告类型，原输入不变。来源只用于核对真实环境，固定UNKNOWN/ROOT及全部原SSA当前输入仍由同一封存方程与执行边复验，不能从来源地址恢复较强权限。关系读取与身份检查消耗实际Call及Domain工作预算，失败不发布carrier/输出，保原OOM/LIMIT和代码owner回收。

绑定struct/Class方法值保留真实接收者环境；Class捕获沿同一调用方程图保存当前完整ROOT/UNKNOWN/KNOWN关系，执行接收同时核对真实对象的模块发布状态，不能用物理local擦掉UNKNOWN或选择历史较小环境。局部、直接创建且身份未逃逸的函数载荷Cell，将初始化及全部写入的真实生产者合并到同一SSA关系，独立接收重新验证每条下降来源；别名或逃逸Cell不由此获得精确来源。原opaque函数承诺仍保留，显式未决返回类型不因返回值真实来源被加强。已验证子集包含绑定struct/Class接收者、返回接收者后绑定、PHI与参数传递，以及Cell重新绑定后的冷创建；完整消费ROOT、其余隐藏环境与借用规则仍需独立闭合。

这些是规范类型、body、工厂、hasNext/next/nth与内建Iterator循环关闭的开发输入，不授完整Generator或Channel资格。Program封装仍核对真实角色/自有body proof，普通Instance.start/Function拒绝直接generator body；低层驱动不替代认证工厂。当前子集已覆盖真实VM/native及双向混合producer/consumer、已启动清理、多activation和root更换；完整Iterable/自定义协议及循环头、其余隐藏环境/内部视图、完整等待竞争/取消/GC/代码lease、原全部FI/预算/安全和平台矩阵仍须实施与资格验证。没有增加Source close()方法。

此固定组合仅在Workspace保留producer与Class发现。Generator/Iterator来源、完整捕获列、Error绑定及运行期当前输入匹配共同消费唯一不可变Final的角色与捕获关系；旧coverage rank和构造结论均不授予权限。此前定向结果只对应原固定输入，此接收组合须重新定向验证，不授完整能力资格。

### 17.58 治理库配方的普通READ参数展开

已准入的整数、Float/Bool/Rune、String方法及Array的contains/indexOf/join/clear、get/set/push/reserve/withCapacity、pop/shift/unshift/reverse/resize/fill、entries和concat沿同一真实SourceCallSyntax、静态Tuple展开及有序参数worker接收READ实参。固定声明身份、接收者权限、签名与操作契约仍先核实；调用者池中的具体参数类型不被重解释成被调用者泛型参数。共用indirect和可变READ参数作用域只保留该类型归属，不生成间接调用或授予Function/借用权限。所有值仍沿原普通转换、类型/权限检查和配方进入XIR，不改写AST或制造语法替身。

接收者先求值，展开源各求值一次，普通字段保持静态顺序，零字段展开仍在原位置执行。普通Unit实参仍占一个逻辑参数，不能因零宽SSA而擦除。Tuple字段只提供READ值，不能满足ref参数；可写Array接收者仍经原真实place/权限检查。get、entries和concat在展开参数可能重绑根时保留原接收者快照；变更配方在参数完成后读取已绑定place的当前值，fill缺省end取该当前值的长度。concat的可变READ形参重复接收者的已实例化Array类型，共用展开器按实际宽度增长私有entry向量并计费复制，不先求值展开源、不预留最大参数数；全部实参快照完成后才构造候选结果。已有COW、UTF-8/NUL、nullable和调用者泛型类型语义不变。

全部观察、计划存储及转换消耗原Source账本，Checked/Lowered和CTFE闭包、类型/identity、steps/frame/output与原预算继续完整复验。普通Array回调可按17.55/17.56使用真实内部Function和cleanup；这不代表未准入的sort/迭代/指针成员、core intrinsic、普通Unit形参、完整库模板或P12已经完成。脚本根的运行期顺序验证不开放编译期外部状态或库私有var。

### 17.60 Array回调的有序上下文参数

map/filter/reduce/forEach/find/findIndex/every/some的普通READ实参及Tuple展开沿共同CALL参数计划，接收者先保留快照。map/filter/forEach保持已有单参数或元素加索引双参数规则，其它谓词保持元素单参数，reduce保持accumulator和元素双参数。回调头观察不执行捕获或函数体；map的结果由真实回调体决定，不制造泛型U或把Unit结果占位当成确定返回类型。reduce从initial的真实字段计划取得类型及有效自动读取层，callback值仍先于initial完成。

Tuple字面量各字段保有原语法、原owner与表达式计划；嵌套展开传递相应字段上下文并在原位置求值，原Tuple值来源保一次求值与真实投影。共同完成器按顺序消费同一计划，零字段展开不擦除副作用，普通Unit仍是逻辑参数。闭包参数上下文可以保持返回结果开放，最终转换仅填入实际结果，原参数模式、完整callable执行契约和效果/ROOT检查仍生效；无上下文或开放结果字段保真实ROOT合并证据。所有存储、观察、效果及转换向原账本计费，不预执行或用AST替身改变求值。

回调中的局部可变捕获仍按真实Cell/借用、cleanup及CTFE闭包权限处理；脚本运行期副作用例不授库var或编译期外部状态。上述参数路径不代表全部库模板、未准入Array成员、完整资源/性能/安全门、P12或322保护已经完成。

---

## 18. 错误码 (Error Codes)

> 唯一真值源：`src/shared/xerror_codes.h`，它只含编译器或运行时真正会报告的编号。用户可见格式为 `Exxxx`。编号可保留空洞，不得用头文件中不存在的名称补齐。

词法和语法错误大多没有编号，消息直接说明问题，例如 `expected expression`。

### 18.1 Parser

| 代码 | C 名称 | 含义 |
|--|--|--|
| `E0207` | `XR_ERR_SYN_INVALID_ASSIGN` | 非法赋值目标或形式，或把赋值当作值使用 |
| `E0208` | `XR_ERR_SYN_EFFECTLESS_STMT` | 表达式语句没有任何效果，结果被丢弃（见 §1.2.1） |
| `E0209` | `XR_ERR_SYN_TRY_FORM` | 需要 `try { ... }`、`try?` 或 `try!` |
| `E0210` | `XR_ERR_SYN_THROWS_TYPE` | `throws` 后面没有写错误类型；允许任意错误时写 `throws(Error)`（见 §5.2.1.1） |
| `E0211` | `XR_ERR_SYN_CLASS_MODIFIER` | 类或方法的修饰词不存在、位置不对，或不能这样组合 |
| `E0212` | `XR_ERR_SYN_OPERATOR_DECLARATION` | 运算符声明不允许这样写：只能声明 `==` 和 `<`，两个操作数都是声明它的类型，结果是 `bool`（见 §5.9） |

### 18.2 编译与静态分析

| 代码 | C 名称 | 含义 |
|--|--|--|
| `E0302` | `XR_ERR_CMP_REDEFINED_VAR` | 重复定义变量 |
| `E0304` | `XR_ERR_CMP_INVALID_BREAK` | 非法 `break` |
| `E0305` | `XR_ERR_CMP_INVALID_CONTINUE` | 非法 `continue` |
| `E0306` | `XR_ERR_CMP_INVALID_RETURN` | 非法 `return` |
| `E0322` | `XR_ERR_TYPE_NOT_INDEXABLE` | 静态类型不可下标 |
| `E0323` | `XR_ERR_TYPE_NOT_ITERABLE` | 静态类型不可迭代 |
| `E0324` | `XR_ERR_TYPE_INVALID_OPERAND` | 操作数类型非法 |
| `E0325` | `XR_ERR_MAP_LITERAL_DUPLICATE_KEY` | Map 字面量中静态可确定的两个显式键重复 |
| `E0326` | `XR_ERR_COLLECTION_LITERAL_TYPES` | 无上下文的集合字面量无法取得同一元素、键或值类型 |
| `E0327` | `XR_ERR_NAMED_ARGUMENT_BINDING` | 命名实参绑定错误：未知、重复、顺序、rest 或间接调用 |
| `E0328` | `XR_ERR_ANALYZE_UNION_AMBIGUOUS` | 数值字面量在同一数值族中命中多个 union 成员；为值标注一个成员类型（见 §2.6）|
| `E0329` | `XR_ERR_ANALYZE_UNION_CONVERSION` | union 之间隐式转换（含子集到超集）；用 `match` 重建（见 §2.6）|
| `E0330` | `XR_ERR_ANALYZE_LARGE_COPY` | 超过 128 字节的值会多出一份，却没有写明；写 `ref`、`move`、`copy` 或 struct 展开（见 §2.14.3）|

#### 错误签名诊断

freestanding 目标尚未实现，所以 `E0333` 目前只在写了 `@strict(alloc)` 的函数上发出。其余各条都已发出。

| 代码 | C 名称 | 触发条件 |
|--|--|--|
| `E0331` | `XR_ERR_ANALYZE_UNDECLARED_ERROR` | 逃逸错误不包含于所在函数声明的错误类型 |
| `E0332` | `XR_ERR_ANALYZE_ERROR_OVERRIDE` | 实现或覆写的错误类型不是被实现签名的子集 |
| `E0333` | `XR_ERR_ANALYZE_ERASED_THROWS` | freestanding 或 `@strict(alloc)` 中使用擦除错误类型 `throws(Error)` |
| `E0334` | `XR_ERR_ANALYZE_CATCH_TYPE_NAME` | catch 头部单个大写开头标识符，提示使用 `catch (e: T)` |
| `E0335` | `XR_ERR_ANALYZE_IMPORTED_TOP_LEVEL` | 被导入模块包含独立的表达式语句或控制流语句；移到入口文件，模块只保留声明及状态初始化 |
| `E0336` | `XR_ERR_ANALYZE_REDUNDANT_TRY` | `try?`、`try!` 或 `try` 语句没有业务错误来源（直接 throw、可抛调用、await、scope） |
| `E0337` | `XR_ERR_ANALYZE_CATCH_PANIC` | panic 不可捕获。请删除 `catch panic`，可恢复的失败应声明为业务错误 |

#### 线程要求诊断

| 代码 | C 名称 | 触发条件 |
|--|--|--|
| `E0338` | `XR_ERR_ANALYZE_THREAD` | 可能在其他线程上运行的代码调用 `main fn` 或 `pinned fn`、启动 `go(main)`、使用库模块的 `var`，或把这样的函数存进不带线程要求的函数类型；库文件写了 `@entry(main)`（见 §5.2.11）|
| `E0339` | `XR_ERR_ANALYZE_MUST_NOT_ALLOCATE` | 可能分配内存的函数放在了必须从不分配的位置：`@strict(alloc)` 函数本身、它的覆写，以及它会调用的回调参数。诊断列出到分配处为止的调用链（见 §5.2.11） |
| `E0340` | `XR_ERR_ANALYZE_DRAIN_HOLDS_SENDER` | 只有通道关闭才能结束的接收循环或调用开始时，当前函数还持有该通道的发送端（见 §10.5） |
| `E0341` | `XR_ERR_ANALYZE_LOOP_CAPTURE` | 可能在本轮之后使用的函数值使用了 C 风格 `for` 头里的变量，而这个变量每轮都会改变（见 §4.4） |

#### Analyzer

| 代码 | C 名称 | 含义 |
|--|--|--|
| `E0350` | `XR_ERR_ANALYZE` | 通用 analyzer 错误 |
| `E0351` | `XR_ERR_ANALYZE_UNDEFINED_VAR` | 名称未定义 |
| `E0352` | `XR_ERR_ANALYZE_TYPE_MISMATCH` | 类型不匹配 |
| `E0353` | `XR_ERR_ANALYZE_CONST_ASSIGN` | 静态检查发现常量赋值 |
| `E0354` | `XR_ERR_ANALYZE_NOT_CALLABLE` | 被调用值不可调用 |
| `E0355` | `XR_ERR_ANALYZE_WRONG_ARG_COUNT` | 实参数量错误 |
| `E0356` | `XR_ERR_ANALYZE_ARG_TYPE` | 实参类型错误 |
| `E0357` | `XR_ERR_ANALYZE_GENERIC_COUNT` | 泛型实参数量错误 |
| `E0358` | `XR_ERR_ANALYZE_GENERIC_CONSTRAINT` | 约束不满足；包括要求 `Copyable` 的地方得到了不可复制的值，以及 struct 或 enum 含有不可复制的部分却没有声明为 `move`（§5.4.3） |
| `E0359` | `XR_ERR_ANALYZE_SUPER_FIRST` | `super(...)` 不是首个构造动作 |
| `E0360` | `XR_ERR_ANALYZE_SUPER_THIS` | `super(...)` 前访问 `this` |
| `E0361` | `XR_ERR_ANALYZE_SUPER_REQUIRED` | 派生构造函数缺少 `super(...)` |
| `E0362` | `XR_ERR_ANALYZE_SUPER_INVALID` | 非派生类非法使用 `super` |
| `E0363` | `XR_ERR_ANALYZE_CLOSURE_CAPTURE` | 闭包、并行执行的函数、类型成员或导出函数使用了它不能使用的外层绑定（§5.2.8、§10.2） |
| `E0364` | `XR_ERR_ANALYZE_AWAIT_TYPE` | `await` 操作数类型非法 |
| `E0365` | `XR_ERR_ANALYZE_MISSING_TYPE` | 缺少可推断的类型或初始化器 |
| `E0366` | `XR_ERR_ANALYZE_INTRINSIC_NOT_A_VALUE` | 将 intrinsic 当作普通值使用 |
| `E0367` | `XR_ERR_ANALYZE_INTERFACE_NOT_IMPLEMENTED` | 未完整实现 interface |
| `E0368` | `XR_ERR_ANALYZE_TUPLE_FIELD_NAME` | tuple 字段名非法 |
| `E0369` | `XR_ERR_ANALYZE_TUPLE_FIELD_RANGE` | tuple 字段越界 |
| `E0370` | `XR_ERR_ANALYZE_THROW_NON_EXCEPTION` | `throw` 操作数不是允许的 enum 错误值 |
| `E0371` | `XR_ERR_ANALYZE_MATCH_NOT_EXHAUSTIVE` | `match` 不穷尽 |
| `E0372` | `XR_ERR_ANALYZE_USED_BEFORE_ASSIGN` | 赋值前使用，包括顶层语句经函数使用尚未赋值的绑定（§5.2.8） |
| `E0373` | `XR_ERR_ANALYZE_TUPLE_IMMUTABLE` | 修改不可变 tuple |
| `E0374` | `XR_ERR_ANALYZE_OVERRIDE_MISMATCH` | override 契约不匹配 |
| `E0375` | `XR_ERR_ANALYZE_HASHABLE_CONTRACT` | Map/Set 元素缺少 hash/equality 契约 |
| `E0376` | `XR_ERR_ANALYZE_CONDITION_TYPE` | 条件类型非法 |
| `E0377` | `XR_ERR_ANALYZE_VISIBILITY` | 可见性违规 |
| `E0378` | `XR_ERR_ANALYZE_CONST_FIELD` | 修改 const 字段 |
| `E0379` | `XR_ERR_ANALYZE_POSSIBLY_NULL` | 可能为 null 的值被不安全使用（触发规则见 §2.13 N-12）|
| `E0380` | `XR_ERR_ANALYZE_UNKNOWN_FIELD` | 访问或设置类型上不存在的字段 / 成员 |
| `E0381` | `XR_ERR_ANALYZE_MISSING_FIELD` | 聚合字面量缺少必填字段 |
| `E0382` | `XR_ERR_ANALYZE_BORROW_CONFLICT` | 借用冲突，包括 owner 失效、同次调用的 `ref` 路径重叠、只读实参所在的位置在调用返回前被改动、被调方或它所结束的生成器的清理访问借出的变量或字段、传入的函数可能访问被调方借出的字段、借用共享位置跨挂起，及引用迭代期间经其他路径访问容器；引用迭代的实现资格见 §17 |
| `E0383` | `XR_ERR_ANALYZE_BORROW_ESCAPE` | 借用逃逸出 owner 作用域，或借来的容器未写 `copy` 就被保存或交出、借来的不可复制的值被交出（新名字、返回、字段、容器、`move` 参数、逃逸闭包捕获、跨执行边界） |
| `E0384` | `XR_ERR_ANALYZE_BORROW_SOURCE` | 借用来源不是稳定且唯一可推断的 owner（临时 owner、多来源返回、借自局部值） |
| `E0385` | `XR_ERR_ANALYZE_MUST_NOT_SUSPEND` | 可能挂起的函数放在了必须从不挂起的位置：普通 `fn` 类型的位置、要求同步的回调参数、没有写 `suspend fn` 的接口方法或父类方法的实现、`@strict(suspend)` 函数。诊断列出到挂起原因为止的调用链 |
| `E0387` | `XR_ERR_ANALYZE_DEFER_MAY_THROW` | 错误可从 `defer` cleanup 块逃逸（见 §8.3.1） |
| `E0388` | `XR_ERR_ANALYZE_MONO_BUDGET` | 程序超出单态化实例预算（广度）；每个实例克隆一份完整声明。未实现——见 §9.4 |
| `E0389` | `XR_ERR_ANALYZE_MONO_DEPTH` | 单态化嵌套超出深度预算；多态递归（`f<T>` 请求 `f<Box<T>>`）没有有限特化，必然触发——见 §9.4 |
| `E0392` | `XR_ERR_ANALYZE_DEFER_SUSPEND` | 生成器的 defer 体可能挂起或创建任务；普通函数的 defer 体不受此限——见 §4.9 / §8.3 |
| `E0395` | `XR_ERR_ANALYZE_DEFER_CONTROL` | defer 体以 `return` 退出所在函数，或以 `break` / `continue` 跳出 cleanup 边界 |
| `E0396` | `XR_ERR_ANALYZE_BINDING_STATE` | 读取已移动或可能已移动的绑定 |
| `E0397` | `XR_ERR_ANALYZE_MOVE_CAPABILITY` | move 的能力或约束不满足；或已有的容器、类型参数的值留在原处又要放进另一处，没有写 `move` 或 `copy`；不可复制的值只能写 `move`，或用 `exchange` 换出 |
| `E0398` | `XR_ERR_ANALYZE_FUNCTION_ESCAPE` | 不逃逸函数参数或捕获它的闭包跨调用保存、返回或转交 |
| `E0399` | `XR_ERR_ANALYZE_UNION_TYPE_PARAMETER` | union 成员含类型参数；泛型代码改用具名 enum（见 §2.6）|

### 18.3 运行时

#### Null、算术与容器

| 代码 | C 名称 | 含义 |
|--|--|--|
| `E0413` | `XR_ERR_NULL_UNWRAP` | 强制解包 null |
| `E0420` | `XR_ERR_DIV_BY_ZERO` | 除零 |
| `E0421` | `XR_ERR_MOD_BY_ZERO` | 模零 |
| `E0422` | `XR_ERR_OVERFLOW` | 算术溢出或数值转换越界（含 NaN / 无穷大转整数） |
| `E0430` | `XR_ERR_INDEX_OUT_OF_BOUNDS` | 下标越界 |
| `E0431` | `XR_ERR_KEY_NOT_FOUND` | Map 键不存在 |
| `E0432` | `XR_ERR_ITERATOR_EXHAUSTED` | 耗尽后仍调用 `Iterator<T>` 的 `next()` / `nth()`，违反两步拉取协议——见 §5.3.5 |
| `E0433` | `XR_ERR_STRING_SLICE_RANGE` | `string.slice` 的 rune 半开区间非法；消息为 `string slice range is invalid` |
| `E0434` | `XR_ERR_MAP_LITERAL_DUPLICATE_KEY_RUNTIME` | Map 字面量构造时发现两个显式键重复；消息含两处源位置 |

#### match、defer 与断言

| 代码 | C 名称 | 含义 |
|--|--|--|
| `E0442` | `XR_ERR_MATCH_FAILURE` | 运行时 match 失败 |
| `E0445` | `XR_ERR_ASSERTION_FAILED` | 断言失败的 panic |
| `E0446` | `XR_ERR_TRY_ASSERT_FAILED` | `try!` 遇到错误时的 panic |

### 18.4 模块与 coroutine

| 代码 | C 名称 | 含义 |
|--|--|--|
| `E0501` | `XR_ERR_MOD_NOT_FOUND` | 模块不存在 |
| `E0502` | `XR_ERR_MOD_LOAD_FAILED` | 模块加载失败 |
| `E0503` | `XR_ERR_MOD_NO_EXPORT` | 名称未导出 |
| `E0504` | `XR_ERR_MOD_CIRCULAR` | 循环模块依赖 |
| `E0505` | `XR_ERR_MOD_UNINITIALIZED` | 运行时 panic：库模块中较早的初始化表达式经调用读到本模块尚未初始化的值（§11.6）；消息为 `module value read before its initializer ran` |
| `E0701` | `XR_ERR_CORO_DEADLOCK` | coroutine 死锁 |
| `E0704` | `XR_ERR_CORO_BLOCKING_EXHAUSTED` | 阻塞调用线程上限耗尽 |
| `E0705` | `XR_ERR_CORO_DISCARDED_ERROR` | `go` 语句丢弃了 `E` 不是 `Never` 的任务，业务错误没有观察者 |
| `E0706` | `XR_ERR_CORO_DROPPED_SEND` | 发送的结果没有被使用，没有送出的消息会无声消失 |
| `E0707` | `XR_ERR_CORO_SELECT_CLOSED` | `select` 的发送目标缺少 `closed` 分支 |
| `E0708` | `XR_ERR_CORO_THREAD_REFUSED` | 系统一直拒绝新建线程，而程序没有它就不能继续 |

### 18.5 语法引导

| 代码 | C 名称 | 被拒形式 / 含义 |
|--|--|--|
| `E0801` | `XR_ERR_SYN_RETURN_MULTI_REMOVED` | `return a, b` 无效；元组返回写作 `return (a, b)` |
| `E0802` | `XR_ERR_SYN_BINDING_CAPABILITY_REMOVED` | `owned` / `shared` 绑定语法无效；使用 `var` 或 `const`，所有权与共享由值能力和显式 copy/move 边界推断 |
| `E0804` | `XR_ERR_SYN_VOID_REMOVED` | `-> void` 无效；无返回值写作 `-> ()` 或省略 |

运行时 panic 在故障点结束进程。`throw <enum>` 按签名传播业务错误。传播规则见 §8 与 §16。

---

## 附录 A. EBNF 语法

> 规范源：`spec/source/grammar/language.ebnf`。正文与本附录使用同一组产生式。解析器实现须接受一致性测试；目标规则的存在不表示当前实现已经支持。

### A.1 词法层

<!-- xr-source:grammar 020-appendix-a-ebnf-grammar-01 -->
```ebnf
SourceFile ::= Statement*
Comment ::= '//' [^\n]*
         |  '/*' .* '*/'
Identifier ::= IdStart IdContinue*
IdStart    ::= 'a'..'z' | 'A'..'Z' | '_' | NonAsciiUtf8Byte
IdContinue ::= IdStart | '0'..'9'
// The source is first validated as UTF-8. The lexer accepts every non-ASCII UTF-8 byte in identifiers; it does not currently apply XID/NFC normalization.
IntLiteral   ::= DecimalInt | HexInt | BinInt | OctInt
DecimalInt   ::= DecimalDigit ('_'? DecimalDigit)*
HexInt       ::= '0x' HexDigit ('_'? HexDigit)*
BinInt       ::= '0b' ('0' | '1') ('_'? ('0' | '1'))*
OctInt       ::= '0o' ('0'..'7') ('_'? ('0'..'7'))*
FloatLiteral ::= DecimalInt '.' DecimalInt? Exponent?
              |  DecimalInt Exponent
              |  '.' DecimalInt Exponent?
Exponent     ::= ('e' | 'E') ('+' | '-')? DecimalDigit+
DurationLiteral ::= DecimalInt ('.' DecimalInt)? DurationUnit
DurationUnit    ::= 'ns' | 'us' | 'ms' | 's' | 'min' | 'h'
QuotedLiteral ::= StringLiteral | FixedByteLiteral
StringLiteral ::= StringPrefix (InlineQuoted | BlockQuoted)
FixedByteLiteral ::= FixedBytePrefix (InlineQuoted | BlockQuoted)
StringPrefix ::= '' | 'r'
FixedBytePrefix ::= 'b' | 'br' | 'c' | 'cr'
InlineQuoted ::= '"' InlinePayload* '"' | '""'
BlockQuoted ::= QuoteRun ImmediateLineEnding BlockBody BlockClose
QuoteRun ::= '"'{Q}                         // Q >= 3
BlockClose ::= LineStart Indent SameQuoteRun (LineEnding | EOF)
CharLiteral ::= "'" CharBody "'"
CharBody ::= UnicodeScalar | EscapeSeq | '\u{' HexDigit{1,6} '}'
RegexLiteral ::= 're' (InlineQuoted | BlockQuoted)
BoolLiteral ::= 'true' | 'false'
NullLiteral ::= 'null'
```
<!-- /xr-source -->

### A.2 类型

<!-- xr-source:grammar 020-appendix-a-ebnf-grammar-02 -->
```ebnf
Type ::= UnionType
UnionType ::= IntersectionType ('|' IntersectionType)*
IntersectionType ::= NullableType
NullableType ::= PrimaryType '?'?
PrimaryType ::= FFIPointerType | CFunctionType | NamedType | FunctionType | TupleType
FFIPointerType ::= ('Ptr' | 'MutPtr') '<' Type '>'
CFunctionType ::= 'CFn' '<' FunctionType '>'
NamedType   ::= QualifiedIdent TypeArgs?
FunctionType ::= 'suspend'? ('sendable' | ThreadModifier)? 'fn' '(' FunctionTypeParams? ')' ThrowsClause? ReturnType?
FunctionTypeParams ::= ParamType (',' ParamType)* ','?
                     | (ParamType ',')* '...' Type ','?
TupleType   ::= '(' Type (',' Type)+ ')'
QualifiedIdent ::= Identifier ('.' Identifier)*
TypeArgs    ::= '<' Type (',' Type)* '>'
TypeList    ::= Type (',' Type)*
```
<!-- /xr-source -->

### A.3 表达式

<!-- xr-source:grammar 020-appendix-a-ebnf-grammar-03 -->
```ebnf
Expression ::= TernaryExpr
TernaryExpr ::= NullCoalesceExpr ('?' Expression ':' Expression)?
NullCoalesceExpr ::= LogicOrExpr ('??' LogicOrExpr)*
LogicOrExpr ::= LogicAndExpr ('||' LogicAndExpr)*
LogicAndExpr ::= BitOrExpr ('&&' BitOrExpr)*
BitOrExpr   ::= BitXorExpr ('|' BitXorExpr)*
BitXorExpr  ::= BitAndExpr ('^' BitAndExpr)*
BitAndExpr  ::= EqualityExpr ('&' EqualityExpr)*
EqualityExpr ::= RelationalExpr (('==' | '!=') RelationalExpr)*
RelationalExpr ::= RangeExpr ((('<' | '<=' | '>' | '>=') RangeExpr) | (('as' | 'is') Type))*
RangeExpr   ::= ShiftExpr (('..' | '..=') ShiftExpr)?
ShiftExpr   ::= AdditiveExpr (('<<' | '>>') AdditiveExpr)*
AdditiveExpr ::= MultiplicativeExpr (('+' | '-') MultiplicativeExpr)*
MultiplicativeExpr ::= UnaryExpr (('*' | '/' | '%') UnaryExpr)*
// range binds looser than every arithmetic operator, tighter than comparison, and is non-associative (a..b..c is a syntax error). A safe cast is `x as T?`, where T? is nullable.
UnaryExpr ::= ('-' | '+' | '!' | '~') UnaryExpr
           |  TryExpr
           |  'copy' UnaryExpr
           |  'move' UnaryExpr
           |  'await' UnaryExpr
           |  GoExpr
           |  'unsafe' Block
           |  PostfixExpr
TryExpr   ::= 'try' ('?' | '!') TernaryExpr
GoExpr    ::= 'go' GoOptions? CallExpr
GoOptions ::= '(' GoOption (',' GoOption)* ')'
GoOption ::= 'name' ':' StringLiteral | 'main' | 'background' | 'pinned'
CallExpr  ::= Primary PostfixOp* '(' ArgList? ')'
PostfixExpr ::= Primary PostfixOp*
PostfixOp   ::= '(' ArgList? ')'              // call
             |  '.' Identifier                 // member
             |  '?.' Identifier                 // optional chain property
             |  '?.' Identifier '(' ArgList? ')'  // optional chain method
             |  '?[' Expression ']'            // optional chain index
             |  '[' Expression ']'             // index
             |  '[' Expression? ':' Expression? ']'  // slice
             |  '!'                            // force unwrap
Primary ::= IntLiteral | FloatLiteral | DurationLiteral
         |  QuotedLiteral | CharLiteral | RegexLiteral
         |  BoolLiteral | NullLiteral
         |  Identifier
         |  ArrayLit | MapLit | StructLit
         |  ArrowLambda
         |  FnExpression
         |  ComptimeExpr
         |  MatchExpr
         |  '(' Expression ')'
         |  '(' Expression (',' Expression)+ ')'  // tuple
ArrayLit ::= '[' (ArrayElem (',' ArrayElem)* ','?)? ']'
ArrayElem ::= '...' Expression | Expression
MapLit   ::= '{' (MapEntry (',' MapEntry)* ','?)? '}'
MapEntry ::= '...' Expression | Expression ':' Expression
StructLit ::= NamedType '{' (StructEntry (',' StructEntry)* ','?)? '}'
StructEntry ::= '...' Expression | Identifier ':' Expression
ArrowLambda ::= Identifier '=>' (Expression | Block)
              | '(' ArrowParams? ')' '=>' (Expression | Block)
ArrowParams ::= ArrowParam (',' ArrowParam)* ','?
ArrowParam  ::= Identifier (':' ParamType)?
FnExpression ::= 'fn' TypeParams? '(' ArrowParams? ')' ThrowsClause? ReturnType? Block
// Note: arrow lambdas cannot declare an explicit return type;
// use `fn(p: T) -> R { ... }` or annotate the binding (`var f: fn(T) -> R = ...`) instead.
ComptimeExpr ::= 'comptime' (Expression | Block)
MatchExpr ::= 'match' '(' Expression ')' '{' MatchArm (',' MatchArm)* ','? '}'
MatchArm  ::= Pattern ('if' '(' Expression ')')? '=>' (Expression | Block | Assignment)
// An Assignment is an arm only of a match whose value is not used.
ArgList ::= CallArg (',' CallArg)* ','?
CallArg ::= NamedCallArg | PositionalCallArg | '...' Expression | '_'
NamedCallArg ::= Identifier ':' ArgumentValue
PositionalCallArg ::= ArgumentValue
ArgumentValue ::= ('ref' | 'move')? Expression
```
<!-- /xr-source -->


函数类型返回 Unit 时省略 `ReturnType`，如 `fn()`、`fn() throws(E)`；类型位置不接受显式 `-> ()`（§2.8）。`extern "C"` 声明与 `CFn` 回调必须不抛错，不能携带抛错签名（§5.2.9）。

### A.4 模式

<!-- xr-source:grammar 020-appendix-a-ebnf-grammar-04 -->
```ebnf
Pattern ::= LiteralPattern
         |  RangePattern
         |  EnumPattern
         |  TypePattern
         |  WildcardPattern
         |  BindingPattern
         |  MultiPattern
         |  TuplePattern
         |  ArrayPattern
LiteralPattern  ::= IntLiteral | FloatLiteral | StringLiteral | CharLiteral | BoolLiteral | NullLiteral
RangePattern    ::= Expression ('..' | '..=') Expression
EnumPattern     ::= EnumVariantPath
                  | EnumVariantPath '{' EnumFieldPatternList? '}'
EnumVariantPath ::= QualifiedIdent
                  | QualifiedIdent TypeArgs '.' Identifier
EnumFieldPatternList ::= EnumFieldPattern (',' EnumFieldPattern)* ','?
EnumFieldPattern ::= Identifier | Identifier ':' Pattern
TypePattern     ::= 'is' Type Identifier?
WildcardPattern ::= '_'
BindingPattern  ::= Identifier
MultiPattern    ::= Pattern (',' Pattern)+
TuplePattern ::= '(' ')' | '(' Pattern ',' (Pattern (',' Pattern)* ','?)? ')'
ArrayPattern ::= '[' (ArrayPatternItem (',' ArrayPatternItem)* ','?)? ']'
ArrayPatternItem ::= Identifier | '_' | '..' Identifier?
```
<!-- /xr-source -->

### A.5 语句

<!-- xr-source:grammar 020-appendix-a-ebnf-grammar-05 -->
```ebnf
Statement ::= ExprStmt
           |  AssignStmt
           |  DiscardStmt
           |  IncDecStmt
           |  VarDecl
           |  ConstDecl
           |  FnDecl
           |  ExternBlock
           |  ClassDecl
           |  StructDecl
           |  InterfaceDecl
           |  EnumDecl
           |  TypeAliasDecl
           |  ImportDecl
           |  ExportDecl
           |  IfStmt
           |  WhileStmt
           |  ForStmt
           |  ForInStmt
           |  ForRefStmt
           |  ForInTupleStmt
           |  ForInPairStmt
           |  MatchStmt
           |  ScopeStmt
           |  SelectStmt
           |  ProvideStmt
           |  ReturnStmt
           |  BreakStmt
           |  ContinueStmt
           |  ThrowStmt
           |  TryStmt
           |  DeferStmt
           |  YieldStmt
           |  Block
           // Note: print/dump are calls inside ExprStmt; go is an expression (GoExpr)

// LineBreak is not a token: it is the outcome of deciding that a line ending
// terminates the statement here. That decision (previous token can end an
// expression + the new line's first token can begin one + not inside '(' / '[')
// is normative; see §1.2.1 for the full definition.
ExprStmt ::= Expression (';' | LineBreak)
AssignStmt ::= Assignment (';' | LineBreak)
DiscardStmt ::= '_' '=' Expression (';' | LineBreak)
IncDecStmt ::= Identifier ('++' | '--') (';' | LineBreak)
Block    ::= '{' Statement* '}'
IfStmt    ::= 'if' '(' Expression ')' Block ('else' 'if' '(' Expression ')' Block)* ('else' Block)?
LoopLabel ::= Identifier ':'
WhileStmt ::= LoopLabel? 'while' '(' Expression ')' Block
ForStmt ::= LoopLabel? 'for' '(' ForInit? ';' Expression? ';' ForStep? ')' Block
ForInStmt ::= LoopLabel? 'for' '(' Identifier 'in' Expression ')' Block
ForInPairStmt ::= LoopLabel? 'for' '(' Identifier ',' Identifier 'in' Expression ')' Block
ForRefStmt ::= LoopLabel? 'for' '(' 'ref' Identifier 'in' Expression ')' Block
             | LoopLabel? 'for' '(' Identifier ',' 'ref' Identifier 'in' Expression ')' Block
MatchStmt ::= 'match' '(' Expression ')' '{' MatchArm (',' MatchArm)* ','? '}'
ReturnStmt   ::= 'return' (Expression | '(' Expression (',' Expression)+ ')')?
BreakStmt    ::= 'break' Identifier?
ContinueStmt ::= 'continue' Identifier?
ThrowStmt ::= 'throw' Expression
TryStmt   ::= 'try' Block CatchClause+
CatchClause ::= 'catch' '(' CatchHeader ')' Block
CatchHeader ::= Identifier (':' Type)?
             |  EnumPattern (',' EnumPattern)*
DeferStmt ::= 'defer' Block

// print is a normal global function call, syntactically an ExprStmt.

// go is an expression returning Task<T, E>. It is not a separate statement category (it appears wrapped in ExprStmt).
ScopeStmt ::= 'scope' ('(' 'isolated' ')')? Block
SelectStmt ::= 'select' '{' SelectArm+ '}'
SelectArm ::= RecvArm | SendArm | ClosedArm | TimeoutArm | DefaultArm
RecvArm    ::= Identifier 'from' Expression '=>' Block
SendArm    ::= Expression 'to' Expression '=>' Block
ClosedArm  ::= 'closed' Expression '=>' Block
TimeoutArm ::= 'after' Expression '=>' Block
DefaultArm ::= '_' '=>' Block
YieldStmt ::= 'yield' Expression
ProvideStmt ::= 'provide' '(' ProvideEntry (',' ProvideEntry)* ','? ')' Block
             // provide is recognized at the start of a statement when '(' follows
             // and the matching ')' is followed by '{' on the same line.
ProvideEntry ::= KeyPath ':' Expression | '...' Expression
KeyPath ::= Identifier ('.' Identifier)?
```
<!-- /xr-source -->

### A.6 声明

<!-- xr-source:grammar 020-appendix-a-ebnf-grammar-06 -->
```ebnf
EntryMark ::= '@' 'entry' '(' 'main' ')'
           // On a line of its own, before the first import or declaration of the entry file.
Visibility ::= 'export'
VarDecl ::= 'var' Binding
ConstDecl ::= AttrList? Visibility? 'const' Binding
Binding ::= DeclarationPattern (':' Type)? ('=' Expression)?
         |  Identifier (':' Type)? '=' 'ref' Expression
DeclarationPattern ::= Identifier
                |  '[' DeclarationPattern (',' DeclarationPattern)* ','? ']'
                |  '(' DeclarationPattern (',' DeclarationPattern)+ ','? ')'
FnDecl ::= AttrList? Visibility? 'unsafe'? ThreadModifier? 'fn' Identifier TypeParams? '(' ParamList? ')' ThrowsClause? ReturnType? Block
           // The unsafe modifier is allowed on module-level declarations.
ThreadModifier ::= 'main' | 'pinned'
ExternBlock ::= 'extern' '"C"' '{' ExternFnDecl+ '}'
ExternFnDecl ::= Visibility? ThreadModifier? 'fn' Identifier '(' ParamList? ')' ReturnType? ';'?
ParamList ::= Param (',' Param)* ','?
Param     ::= Identifier ':' ParamType ('=' Expression)?
           |  '...' Identifier ':' Type
ParamType ::= 'escaping'? ParamMode? Type
// escaping is valid only for function-typed parameters; see the parameter rules.
ParamMode ::= 'ref' | 'move'
ThrowsClause ::= 'throws' ('(' Type ')')?
ReturnType ::= '->' Type | '->' '(' Type (',' Type)+ ')'
Modifier  ::= 'private' | 'protected' | 'override' | 'ref' | 'static' | 'const'
              // public visibility is the default
TypeParams ::= '<' TypeParam (',' TypeParam)* ','? '>'
TypeParam  ::= Identifier (':' Type ('&' Type)*)?         // constraints use ':', multiple use '&'
AliasTypeParams ::= '<' Identifier (',' Identifier)* ','? '>'
ClassDecl ::= AttrList? ('export' 'open'?)? 'class' Identifier TypeParams?
              ('extends' NamedType)?
              ('implements' NamedType (',' NamedType)*)?
              '{' ClassMember* '}'
ClassMember ::= FieldDecl | MethodDecl | UnsafeMethodDecl | SuspendMethodDecl | ThreadMethodDecl | InitDecl | StaticBlock | OperatorDecl
StaticBlock ::= 'static' Block
FieldDecl ::= Modifier* 'unsafe'? Identifier ':' Type ('=' Expression)?
MethodDecl ::= Modifier* MethodSignature Block
UnsafeMethodDecl ::= Modifier* 'unsafe' ThreadModifier? 'fn' MethodSignature Block
SuspendMethodDecl ::= Modifier* 'unsafe'? 'suspend' ThreadModifier? 'fn' MethodSignature Block
                      // Only a method that a subclass can override.
ThreadMethodDecl ::= Modifier* ThreadModifier 'fn' MethodSignature Block
MethodSignature ::= Identifier '(' ParamList? ')' ThrowsClause? ReturnType?
OperatorDecl ::= 'operator' ( ('==' | '<') '(' Identifier ':' NamedType ',' Identifier ':' NamedType ')' '->' 'bool'
                             | ('+' | '-' | '*' | '/' | '%') '(' Identifier ':' Type ',' Identifier ':' Type ')' '->' Type
                             | '-' '(' Identifier ':' NamedType ')' '->' Type )
                 WhereClause? Block
InitDecl ::= 'init' '(' ParamList? ')' ThrowsClause? Block
StructDecl ::= AttrList? Visibility? 'move'? 'packed'? 'struct' Identifier TypeParams?
               ('align' '(' IntegerLiteral ')')?
               ('implements' NamedType (',' NamedType)*)?
               '{' StructMember* '}'
StructMember ::= FieldDecl | MethodDecl | UnsafeMethodDecl | ThreadMethodDecl | InitDecl | StaticBlock | OperatorDecl
InterfaceDecl ::= Visibility? 'interface' Identifier TypeParams?
                  ('extends' NamedType (',' NamedType)*)?
                  '{' InterfaceMember* '}'
InterfaceMember ::= ('suspend'? ThreadModifier? 'fn')? Identifier TypeParams? '(' ParamList? ')' ThrowsClause? ReturnType? WhereClause?
EnumDecl       ::= AttrList? Visibility? 'move'? 'enum' Identifier TypeParams?
                   ('implements' NamedType (',' NamedType)*)?
                   '{' EnumVariant (',' EnumVariant)* ','? (EnumMethod | OperatorDecl)* '}'
EnumVariant    ::= Identifier
                 | Identifier '{' EnumFieldDecl (',' EnumFieldDecl)* ','? '}'
EnumFieldDecl  ::= Identifier ':' Type
EnumMethod     ::= 'ref'? ('unsafe' 'fn')? Identifier TypeParams? '(' ParamList? ')' ThrowsClause? ReturnType? Block
                 | 'static' ('unsafe' 'fn')? Identifier TypeParams? '(' ParamList? ')' ThrowsClause? ReturnType? Block
BackingValue   ::= IntLiteral | FloatLiteral | StringLiteral | BoolLiteral
TypeAliasDecl ::= Visibility? 'type' Identifier AliasTypeParams? '=' Type
ImportDecl ::= 'import' ImportMembers 'from' ImportModule
            |  'import' ImportModule ('as' Identifier)?
ExportDecl ::= 'export' '{' ExportSpec (',' ExportSpec)* ','? '}' 'from' StringLiteral
            |  'export' '*' 'from' StringLiteral
ExportSpec ::= Identifier ('as' Identifier)?
ImportMembers ::= '{' ImportMember (',' ImportMember)* ','? '}'
ImportMember  ::= Identifier ('as' Identifier)?
ImportModule  ::= StringLiteral | Identifier ('/' Identifier)?
AttrList ::= PublicAttribute*
PublicAttribute ::= '@test' ('(' ('skip' | 'timeout' ':' IntegerLiteral | 'panics' ':' StringLiteral) ')')?
                  | '@before_each' | '@after_each' | '@before_all' | '@after_all'
                  | '@deprecated' '(' StringLiteral ')'
                  | '@derive' '(' Identifier (',' Identifier)* ')'
```
<!-- /xr-source -->

> 本文法与正文中的优先级、结合性和消歧约束共同定义目标语法。冲突须修正规范或实现，不能以当前解析器自动裁决；有限测试也不构成全语法等价证明。

---

## 附录 B. 关键字索引

<!-- xr-source:keywords index -->
下表由当前词法声明生成。它记录实际保留集，不证明相关功能已实现。上下文词见 §1.5.8；`out` 是普通标识符。

| 关键字 | 节 |
|--|--|
| `as` | §3.8 |
| `await` | §10.3 |
| `bool` | §2.3.3 |
| `break` | §4.6 |
| `catch` | §8 |
| `class` | §5.3 |
| `comptime` | §3.2 |
| `const` | §5.1 |
| `continue` | §4.6 |
| `defer` | §4.9 |
| `else` | §4.2 |
| `enum` | §5.6 |
| `export` | §11 |
| `extends` | §5.3 |
| `f32` | §2.3.2 |
| `f64` | §2.3.2 |
| `false` | §1.6.4 |
| `fn` | §5.2 |
| `for` | §4.4 |
| `go` | §10.2 |
| `i16` | §2.3.1 |
| `i32` | §2.3.1 |
| `i64` | §2.3.1 |
| `i8` | §2.3.1 |
| `if` | §4.2 |
| `implements` | §5.5 |
| `import` | §11 |
| `in` | §4.4 |
| `interface` | §5.5 |
| `is` | §3.8 |
| `isize` | §2.3.1 |
| `match` | §3.13 / §4.5 |
| `new` | §3.14 |
| `null` | §1.6.4 |
| `operator` | §5.9 |
| `packed` | §5.2.9 |
| `private` | §5.3 |
| `protected` | §5.3 |
| `return` | §4.7 |
| `rune` | §2.3.5 |
| `scope` | §10.7 |
| `select` | §10.6 |
| `static` | §5.3 |
| `string` | §2.3.4 |
| `struct` | §5.4 |
| `super` | §5.3 |
| `this` | §5.3 |
| `throw` | §8 |
| `true` | §1.6.4 |
| `try` | §8 |
| `type` | §5.7 |
| `u16` | §2.3.1 |
| `u32` | §2.3.1 |
| `u64` | §2.3.1 |
| `u8` | §2.3.1 |
| `union` | §5.2.9 |
| `unsafe` | §3.2 / §5.2 |
| `usize` | §2.3.1 |
| `var` | §5.1 |
| `where` | §9.1 |
| `while` | §4.3 |
| `yield` | §3.16 |
<!-- /xr-source -->

---

## 附录 C. 操作符索引

完整操作符按用途见 [§1.7](#17-操作符与-token)。详细优先级见 [§3.1](#31-优先级与结合性)。

| 类别 | 操作符 |
|--|--|
| 算术 | `+` `-` `*` `/` `%` |
| 位运算 | `&` `\|` `^` `~` `<<` `>>` |
| 比较 | `==` `!=` `<` `<=` `>` `>=` |
| 逻辑 | `&&` `\|\|` `!` |
| 赋值 | `=` `+=` `-=` `*=` `/=` `%=` `&=` `\|=` `^=` `<<=` `>>=` |
| 语句 | `++` `--` |
| 值映射 | `=>` |
| 类型、范围与展开 | `?` `??` `?.` `?[` `!` `\|` `->` `...` `..` `..=` `is` `as` |

---

## 附录 D. 标准库模块索引

完整 26 个标准库模块（native、纯 Xray 或混合实现）见 [§15](#15-标准库概览-standard-library)。

| 模块 | 用途 |
|--|--|
| `base64` | Base64 编解码 |
| `cluster` | 分布式集群 |
| `compress` | 压缩（gzip/zlib/deflate） |
| `crypto` | 加密散列 |
| `csv` | CSV 解析/序列化 |
| `datetime` | 日期时间 |
| `encoding` | 字符编码转换 |
| `http` | HTTP/REST |
| `inbox` | 交给主线程的工作 |
| `io` | 文件 I/O |
| `log` | 结构化日志 |
| `math` | 数学函数 |
| `mem` | 裸内存与 managed Buffer |
| `net` | TCP/UDP/TLS |
| `os` | 操作系统 |
| `parallel` | 结构化 CPU 并行 |
| `path` | 路径操作 |
| `runtime` | 存活值、打开句柄与共享同步存储的计数 |
| `sync` | 协程同步原语 |
| `sys` | OS 线程与底层同步接口 |
| `time` | 时间/计时器/sleep |
| `toml` | TOML 解析 |
| `url` | URL 解析/构造 |
| `ws` | WebSocket |
| `xml` | XML 解析 |
| `yaml` | YAML 解析 |

---

## 附录 E. 与其他语言的差异速查

xray 在开发过程中借鉴了现有语言的许多优秀设计，但还是有显著差异。

### E.1 vs JavaScript / TypeScript

| 维度 | JS/TS | xray |
|--|--|--|
| 静态类型 | TS 可选 | **强制**；schema-less 数据显式使用 `JSON.Value` / `JSON.Object` |
| 数值 | 仅 `number`（双精度） | `i64` 与 `f64` 严格区分 |
| 条件 | truthy / falsy | 条件必须是 `bool`；nullable 存在性须显式比较 `value != null`，i64/string 不做 truthy 转换 |
| 相等比较 | `===` 强、`==` 弱（string↔number 自动转） | 仅 `==`/`!=`；值相等只做数值 i64↔f64 提升，不提供 `===`/`!==` |
| 闭包捕获 | 引用 | 引用（默认）；`go` 闭包严格受限 |
| 对象 | 动态字段 | `{key: value}` 为 Map；固定字段使用名义 struct，动态 JSON 使用 `JSON.Object` |
| import | ES Module | 自有 import 语法（含 stdlib 无引号形式） |
| 并发 | 异步/Promise | 协程 + Channel |

### E.2 vs Go

| 维度 | Go | xray |
|--|--|--|
| 类型系统 | 简单 + interface 隐式 | 较丰富 + 显式 `implements` |
| 错误处理 | 多返回值 + `err != nil` | 值返回错误通道（`throw` / `catch`）+ `T?` |
| 协程 | `go func() {}`（语句） | `go expr`（表达式，返回 `Task<T>`） |
| 等待结果 | 无直接等价（通过 channel/WaitGroup） | `await t`、`Task.all([...])`、`Task.first([...])` |
| Channel | 内置 `chan T`，`<-` 操作符 | `Sender<T>`、`Receiver<T>` 两端，方法 `send`/`recv`/`trySend`/`tryRecv` |
| select 分支 | `case x := <-ch:` / `case ch <- v:` / `default:` | `x from ch ->` / `v to ch ->` / `after ms ->` / `_ ->` |
| 内存管理 | 三色并发 tracing GC | 引用计数，无环收集器；环由程序断开：`Weak<T>`、清空字段或关闭用的方法（§16.3）。已发布 const 根与同步句柄使用 verified shared domain |
| 类与继承 | 无（仅 struct + interface） | class 支持继承 |
| 泛型 | 1.18+ 有 | 有；按具体类型或后端表示单态化 |

### E.3 vs Rust

| 维度 | Rust | xray |
|--|--|--|
| 内存安全 | borrow checker 全面 | 推断唯一性、`move` 与 `const`/同步能力约束跨执行边界；`Slice` 等借用视图受静态生命周期限制（见 §2.4.2） |
| 错误 | `Result<T, E>` | 值返回错误通道（`throw` / `catch`）|
| 类型推断 | Hindley-Milner 强 | 双向推断 |
| trait | 完整 | 类似 `interface`，少功能 |
| 性能 | 接近 C | 字节码 VM，或通过 C toolchain 的 native AOT |
| 编译期 | macro / const | `comptime` 受限求值子集 + optimizer 常量折叠 |

### E.4 vs Python

| 维度 | Python | xray |
|--|--|--|
| 类型 | 动态（可选 hint） | 静态 |
| GIL | 有 | 无（M:N 协程） |
| 字符串 | unicode str | utf-8 string |
| 缩进 | 强制 | 自由（用 `{}`） |
| 类 | 动态属性 | 静态字段 |
| 性能 | CPython 慢 | 字节码 VM；性能关键程序可用 `xray build` 编译成原生可执行文件 |

### E.5 vs Swift

| 维度 | Swift | xray |
|--|--|--|
| 可空 `?` | 有 | 有 |
| `!` 解包 | 有 | 有 |
| 错误处理 | `try?` 折叠为 nil，`try!` 失败终止程序 | 业务错误按签名传播，`try?` 返回 null，`try!` 失败触发致命 panic |
| struct vs class | 值/引用 | 值/引用 |
| 协议 | 有强 | `interface` 较弱 |
| 并发 | actor + async/await | 协程 + Channel + `go`/`await`/`scope` |

---

## 附录 F. 词汇表

| 术语 | 定义 |
|--|--|
| **AOT** | Ahead-of-Time 编译：LIR 生成 C，并由所选 C toolchain 在构建时产生 native binary |
| **AST** | Abstract Syntax Tree：源码解析后的中间表示 |
| **Arena** | 批量分配器：所有分配同时释放 |
| **Array<u8>** | 字节缓冲类型（见 §2.4.6） |
| **Slice<T>** | 借用视图：借用另一个值拥有的连续元素存储，自身不拥有数据，受借用生命周期约束（见 §2.4.2） |
| **borrow / 借用** | 在不取得所有权的前提下访问另一个值的存储；`Slice<T>`、`ref` 参数与 `Ptr<T>` / `MutPtr<T>` 都是借用，共用 `E0382` / `E0383` / `E0384` 三条规则 |
| **rune** | 单个 Unicode scalar value 的原始类型；不是数值类型，也不是 `u32` 别名（见 §2.3.5） |
| **Channel** | 类型化的协程通信管道（见 §10.5） |
| **closure** | 闭包：捕获外层变量的函数 |
| **coroutine** | 协程：用户态可暂停/恢复的执行流 |
| **defer** | 静态延迟清理：在跨越所属词法作用域的每条退出边上按 LIFO 执行（见 §4.9） |
| **enum** | 枚举类型（见 §5.6） |
| **GC** | Garbage Collection 的泛称；Xray 没有 tracing GC 或环收集器。对象死亡只由引用计数决定，因此回收点精确；引用环不被收集，由程序断开一条引用，例如改用 `Weak<T>`（§16.3） |
| **safepoint** | 调度器可检查抢占、取消或挂起状态的安全位置 |
| **goroutine** | xray 中称作协程 (coroutine)，由 `go CallExpr` 启动；内联逻辑写作被立即调用的 lambda |
| **hoisting** | 提升：声明在使用前被隐式定义 |
| **IC** | Inline Cache：内联缓存（属性访问/方法分派优化） |
| **interface** | 接口（见 §5.5） |
| **JIT** | Just-In-Time 编译；Xray 当前未实现 JIT |
| **lvalue / rvalue** | 左值（可赋值）/ 右值（仅值） |
| **monomorphization** | 单态化：泛型在构建期按具体类型/表示生成专门版本；函数泛型可按 I64 / F64 / PTR / BOOL 表示共享，class / struct 泛型按具体类型完整单态化 |
| **move** | 对推断为唯一且无存活 alias/loan 的根执行所有权转移（见 §7.3） |
| **nullable** | 可空类型 `T?`：值可以为 null |
| **pattern** | 模式：用于 `match` 与解构（见 §6） |
| **scope** | 作用域 |
| **同步共享能力** | 编译器授予 Channel/Atomic/Mutex 等受审计句柄的内部能力；不是公开存储修饰符 |
| **SSA** | Static Single Assignment：每个变量只赋值一次的 IR |
| **struct** | 值类型类（见 §5.4） |
| **TCO** | Tail-Call Optimization：尾调用优化 |
| **trait** | Rust 术语；xray 用 `interface` |
| **condition expression** | 控制流条件：必须是 `bool`，nullable 值须显式比较；见 §2.3.3 |
| **grapheme cluster** | 用户感知字符，可能由多个 Unicode scalar 组成；`len(string)` / rune 迭代按 Unicode scalar，不按 grapheme cluster |
| **union** | 联合类型 `A \| B` |
| **Unicode scalar value** | 合法 Unicode 码位，范围 `U+0000..U+10FFFF` 且不包含 surrogate 区间 `U+D800..U+DFFF` |
| **upvalue** | 闭包捕获的外层变量 |
| **VM** | Virtual Machine：xray 字节码虚拟机 |
| **write barrier** | 写屏障：GC 在指针更新时插入的钩子 |
