---
id: spec.1_lexical_structure
order: 002
---

<!-- xr-spec:cn -->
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

<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 1. Lexical Structure

> Implementation reference: `src/frontend/lexer/xlex.h` (token enum), `src/frontend/lexer/xkeywords.def` (general keyword declarations), `src/shared/xr_exact_scalar_registry.def` (exact scalar keyword declarations), and `src/frontend/lexer/xlex.c` (scanner implementation).

### 1.1 Character Encoding

Xray source files **must** be valid UTF-8. Before producing the first token, the scanner strictly validates the entire input. Strings, comments, and identifiers may all contain non-ASCII characters (see §1.4 for identifier rules).

A UTF-8 BOM (`EF BB BF`) is optional; the scanner skips a leading BOM.

### 1.2 Line Endings and Whitespace

Line numbers advance on `\n`. Windows `\r\n` works because `\r` is skipped as horizontal whitespace. A standalone `\r` is also skipped, but it does **not** advance the line counter or end a statement, and therefore should not be used as a source line break.

**Whitespace**: space (`U+0020`), horizontal tab (`U+0009`), and line terminators. Whitespace separates tokens and carries no semantics.

**The one whitespace-sensitive rule**: whether `<` opens a generic argument list depends on whether whitespace **precedes** it. `f<T>(x)` is a call with explicit type arguments; `f < T` is a comparison. Splitting consecutive `>` does **not** depend on whitespace: `Array<Array<i64>>` and `Array<Array<i64> >` are exactly equivalent, decided by grammatical position rather than spacing.

#### 1.2.1 Statement Boundaries

Xray does not require a trailing `;`: **a line ending terminates a statement**. When a line ending is reached while an expression is still open, the compiler decides whether the next line continues it or starts a new statement.

A line ending **terminates** the current expression if and only if all of the following hold:

1. The last consumed token can **end** an expression (identifier, literal, `)`, `]`, `}`, postfix `!`, `++`, `--`, `?`, a scalar type name); and
2. The first token of the new line can **begin** an expression; and
3. The parser is not inside `(` or `[` — no statement can begin inside a bracket group, so line endings are transparent there.

Conditions 1 and 2 are only ever both true for tokens that carry **both a prefix and an infix role**: `!` (logical not / force unwrap), `-` (negate / subtract), `++`, `--`, `(`, `[`. Hence:

<!-- xr-source:example 002-1-lexical-structure-example-001 -->
```xray @error=E0208
const a = true
const b = false
var x = a
!b            // error: another statement, which has no effect; NOT var x = a!
```
<!-- /xr-source -->

When a line begins with a token that has **no prefix role** (`.`, `?`, `:`, `&&`, `||`, `+`, `*`, `/`, `as`, `is`, …) there is no ambiguity and continuation works as usual:

<!-- xr-source:example 002-1-lexical-structure-example-002 -->
```xray @check
fn check(n: i64) -> bool { return n > 0 }

var ok = check(1)
    && check(2)      // continuation

var total = 10 +
            20       // operator parked at end of line; continuation

var quotient = total
    / 2              // division has only an infix role; continuation
```
<!-- /xr-source -->

To continue a line with `-`, move the operator to the end of the previous line or wrap the whole expression in `( )`:

<!-- xr-source:example 002-1-lexical-structure-example-003 -->
```xray @check
var total = 10
var used = 3
var d = (total
    - used)          // line endings are transparent inside a bracket group
```
<!-- /xr-source -->

> The value of an expression statement is discarded, so **an expression statement with no effect is an error** (`E0208`). This pairs with the boundary rule above: a continuation line that was correctly split off does not become a silent no-op — it is reported immediately, with the rewrite suggested. The planned interactive prompt (REPL, §12.6) is exempt, since it prints the value of a trailing bare expression and that value is therefore observed.

### 1.3 Comments

Xray supports two kinds of comments: line comments do not nest; block comments nest:

<!-- xr-source:example 002-1-lexical-structure-example-004 -->
```xray @check
// line comment, from // to end-of-line
/* block comment,
   may span lines;
   supports /* nested */ layers to any reasonable depth */
```
<!-- /xr-source -->

Comments may appear wherever whitespace is allowed. Formatters and language servers may read comment trivia; trivia does not participate in parsing.

Doc comments (no syntactic difference from ordinary comments): conventionally `///` or `/** */` for tooling. The compiler does not currently enforce this convention.

### 1.4 Identifiers

<!-- xr-source:grammar 002-1-lexical-structure-grammar-01 -->
```ebnf
Identifier ::= IdStart IdContinue*
IdStart    ::= 'a'..'z' | 'A'..'Z' | '_' | NonAsciiUtf8Byte
IdContinue ::= IdStart | '0'..'9'
// The source is first validated as UTF-8. The lexer accepts every non-ASCII UTF-8 byte in identifiers; it does not currently apply XID/NFC normalization.
```
<!-- /xr-source -->

The input is first strictly validated as UTF-8. An identifier may use the letters of any script, so `中文` and `café` are valid identifiers. The scanner applies no Unicode XID classification and no NFC normalization; visually equivalent but differently encoded names remain distinct.

The following characters can stand only in a string, a rune literal or a comment. They are easily taken for the punctuation of the language, or cannot be seen at all, so anywhere else they are an error. The message names the ASCII text to write when there is exactly one:

| Range | Content |
|---|---|
| U+FF01–U+FF64, U+FFE0–U+FFEE | full-width ASCII (`，`, `（`, `；`, `＋`, also full-width digits and letters), half-width CJK punctuation, full-width currency and other signs |
| U+3000–U+3004, U+3008–U+3020 | CJK punctuation: `、`, `。`, `《》`, `【】`, the ideographic space and others; `々`, `〆` and `〇` are letters and stay allowed |
| U+2000–U+206F | curly quotation marks, dashes, the ellipsis, spaces of other widths, zero-width characters, marks of writing direction |
| U+2190–U+22FF, U+00D7, U+00F7 | arrows and mathematical signs such as `→`, `≤`, `≠`, `×`, `÷` |
| U+FE10–U+FE19, U+FE30–U+FE6F | vertical and small forms of CJK punctuation |
| U+0080–U+00A0, U+00AD, U+FEFF, U+FFF9–U+FFFD | control characters, the no-break space, the soft hyphen, a byte order mark that does not start the file, the replacement character |

**Reservation rule**: identifiers cannot collide with reserved keywords (see §1.5); they **may** collide with **context-sensitive keywords** (such as `from`, `to`, `ref`, `move`, `isolated`, `after`).

The character `_` is a **dedicated wildcard token**, not an ordinary identifier:

- In `match` patterns it represents a **wildcard** (see §6.7).
- In `for-in`, it can ignore the key or the value: `for (_, v in m) { ... }`.
- In destructuring binding it can ignore positions: `var (a, _) = (1, 2)`.
- It **cannot** appear as `var _ = expr`, as a function-parameter name, or as a referenced variable; the compiler reports "expected variable name".
- Multi-underscore names (such as `__tmp`) are ordinary identifiers.

### 1.5 Keywords

<!-- xr-source:keywords count -->
The current lexer reserves **62 keywords**. Appendix B is generated from the lexical declarations; a target classification change does not imply implementation.
<!-- /xr-source -->

#### 1.5.1 Declarations and Control Flow

<!-- xr-source:keywords group-1 -->
| Keyword | Purpose |
|--|--|
| `break` | loop control |
| `comptime` | expression prefix that forces compile-time evaluation |
| `const` | immutable field/binding modifier |
| `continue` | loop control |
| `else` | conditional branches |
| `fn` | function declaration |
| `for` | loops (C-style + for-in) |
| `if` | conditional branches |
| `in` | loops (C-style + for-in) |
| `match` | pattern matching |
| `return` | function return |
| `var` | mutable variable declaration |
| `while` | loop |
| `yield` | generator value-yield statement |
<!-- /xr-source -->


#### 1.5.2 Object Orientation and Types

<!-- xr-source:keywords group-2 -->
| Keyword | Purpose |
|--|--|
| `as` | runtime type check / cast |
| `class` | class / struct declaration |
| `enum` | enum declaration |
| `extends` | class inheritance |
| `implements` | interface declaration / implementation |
| `interface` | interface declaration / implementation |
| `is` | runtime type check / cast |
| `new` | reserved; construct objects with `T(...)` (see §3.14) |
| `operator` | declare `==` or `<` in a type |
| `packed` | FFI layout declarations |
| `private` | class/member modifiers; public visibility is the default and has no `public` keyword |
| `protected` | class/member modifiers; public visibility is the default and has no `public` keyword |
| `static` | class/member modifiers; public visibility is the default and has no `public` keyword |
| `struct` | class / struct declaration |
| `super` | self / parent reference |
| `this` | self / parent reference |
| `type` | type alias |
| `union` | FFI layout declarations |
| `where` | Type and generic rules |
<!-- /xr-source -->


`abstract` and `override` are not keywords and may be used as identifiers in ordinary expression positions. `override` is a contextual modifier on class instance methods and is required for actual overrides. Interfaces express abstract contracts.

#### 1.5.3 Error Handling

<!-- xr-source:keywords group-3 -->
| Keyword | Purpose |
|--|--|
| `catch` | Error handling |
| `defer` | Error handling |
| `throw` | Error handling |
| `try` | Error handling |
<!-- /xr-source -->


`throws` is contextual in signatures (§1.5.8), not globally reserved.

#### 1.5.4 Module System

<!-- xr-source:keywords group-4 -->
| Keyword | Purpose |
|--|--|
| `export` | Module imports and exports |
| `import` | Module imports and exports |
<!-- /xr-source -->


#### 1.5.5 Coroutines and Concurrency

<!-- xr-source:keywords group-5 -->
| Keyword | Purpose |
|--|--|
| `await` | Concurrency and low-level operations |
| `go` | Concurrency and low-level operations |
| `scope` | Concurrency and low-level operations |
| `select` | Concurrency and low-level operations |
| `unsafe` | Concurrency and low-level operations |
<!-- /xr-source -->


`parallel` is an explicitly imported standard-library module name, not a lexical keyword.

#### 1.5.6 Type Names (reserved)

<!-- xr-source:keywords group-6 -->
| Keyword | Purpose |
|--|--|
| `bool` | Built-in scalar type |
| `f32` | Built-in scalar type |
| `f64` | Built-in scalar type |
| `i16` | Built-in scalar type |
| `i32` | Built-in scalar type |
| `i64` | Built-in scalar type |
| `i8` | Built-in scalar type |
| `isize` | Built-in scalar type |
| `rune` | Built-in scalar type |
| `string` | Built-in scalar type |
| `u16` | Built-in scalar type |
| `u32` | Built-in scalar type |
| `u64` | Built-in scalar type |
| `u8` | Built-in scalar type |
| `usize` | Built-in scalar type |
<!-- /xr-source -->


`Never` is a predefined uninhabited bottom-type name, not a lexical keyword; it can appear in `throws(Never)` (§2.2.2).

Writing `unknown` in a type annotation is rejected by the parser; it is not a lexical keyword, and remains usable as an ordinary identifier in expression position.

> **Note**: the following names are **not** lexer keywords; `stdlib/prelude/builtin_symbols.def` introduces them automatically:
> `Array` · `Atomic` · `JSON` · `Map` · `OsBarrier` · `OsCondvar` · `OsMutex` · `OsOnce` · `OsRwLock` · `TestFailure` · `Path` · `Range` · `Receiver` · `Sender` · `Set` · `Slice` · `Thread`.
> `Channel` is the prelude constructor for an endpoint pair.
> `Array<u8>` is an `Array` specialization, not a separate name. Module-owned types such as `DateTime` and `Logger` require explicit imports from their modules.
> These names **cannot be redeclared**: `class Array {}`, `enum TaskResult {}` and `interface Stringable {}` are all compile errors.
> The reserved set is every entry in that registry -- types, enums and constraint interfaces -- not only the prelude types listed above.
> The standard library's own declarations of them are the **definitions** of those names and are exempt.

#### 1.5.7 Literal Keywords

<!-- xr-source:keywords group-7 -->
| Keyword | Purpose |
|--|--|
| `false` | Literal |
| `null` | Literal |
| `true` | Literal |
<!-- /xr-source -->


#### 1.5.8 Context-sensitive Keywords

<!-- xr-source:keywords contextual -->
| Keyword | Purpose |
|--|--|
| `init` | class/struct initializer member declaration; ordinary identifier elsewhere |
| `from` | `select` receive arm (`x from ch`); also in named import / re-export (`import { x } from "module"`) |
| `to` | `select` send arm (`value to ch`) |
| `ref` | parameter mode and call-site authorization (`fn f(p: ref T)` / `f(ref p)`) |
| `move` | ownership transfer (`move x`) |
| `isolated` | `scope(isolated)` option (§10.7) |
| `after` | `select` timeout arm (`after 1000 => ...`) |
| `panic` | Reserved word. Runtime panics cannot be caught (§8.2) |
| `throws` | after the parameter list of a function, method, initializer, fn lambda, or function type; declares its error type |
| `escaping` | Before `fn` or `suspend fn` in a parameter type, allowing the function value to outlive the invocation |
| `copy` | Explicit copy expression on a place (§2.14) |
| `main` | Prefix of a function declaration or type that runs only on the main thread (§5.2.11), the `go(main)` option (§10.2), and `@entry(main)` in the entry file |
| `open` | Permits inheritance from other files in `export open class` (§5.3). An ordinary name elsewhere |
| `override` | Explicit override marker on an instance method |
| `pinned` | Prefix of a function declaration or type that needs the thread to stay the same (§5.2.11), and the `go(pinned)` option (§10.2) |
| `suspend` | Prefix of a function type, an interface method or an overridable method whose calls can suspend (§2.8, §5.2.11); also the argument of `@strict(suspend)` |
| `provide` | `provide (k: v) { ... }` at the start of a statement provides `ContextKey` values (§10.13) |
<!-- /xr-source -->

These are not in the lexer keyword table; the parser recognizes them by position. They **may** be used as ordinary identifiers:


### 1.6 Literals

#### 1.6.1 Integer Literals

<!-- xr-source:grammar 002-1-lexical-structure-grammar-02 -->
```ebnf
IntLiteral   ::= DecimalInt | HexInt | BinInt | OctInt
DecimalInt   ::= DecimalDigit ('_'? DecimalDigit)*
HexInt       ::= '0x' HexDigit ('_'? HexDigit)*
OctInt       ::= '0o' ('0'..'7') ('_'? ('0'..'7'))*
BinInt       ::= '0b' ('0' | '1') ('_'? ('0' | '1'))*
```
<!-- /xr-source -->

- Digit separators `_` exist purely for readability and may appear anywhere between digits.
- An integer literal without a unique numeric context defaults to `i64`.
- Range: the default `i64` context covers `[-(2^63), 2^63 - 1]`; overflow is detected at compile time.
- When an integer literal appears directly in a unique numeric context (variable initialization, assignment, argument, return value, collection element, or another already-typed numeric operand), it acquires the target type directly instead of first becoming `i64` and then being converted. An integer target must represent the value; a floating target must represent it exactly. Otherwise compilation fails and an explicit `as` is required to express truncation, sign change, or rounding intent.

<!-- xr-source:example 002-1-lexical-structure-example-005 -->
```xray @check
var decimal = 42
var hex = 0xFF
var binary = 0b1010
var octal = 0o77
var million = 1_000_000      // one million
```
<!-- /xr-source -->

#### 1.6.2 Floating-Point Literals

<!-- xr-source:grammar 002-1-lexical-structure-grammar-03 -->
```ebnf
FloatLiteral ::= DecimalInt '.' DecimalInt? Exponent?
              |  DecimalInt Exponent
              |  '.' DecimalInt Exponent?
Exponent     ::= ('e' | 'E') ('+' | '-')? DecimalDigit+
```
<!-- /xr-source -->

Without a unique floating context the literal type is `f64` (IEEE-754 double precision); a unique `f32`/`f64` context directly selects rounding precision. Complete spelling and rounding follow §17.25. The lexical target includes leading/trailing-dot forms; the current XIR source subset does not yet admit them, and converter support does not qualify the full lexical grammar.

<!-- xr-source:example 002-1-lexical-structure-example-006 -->
```xray @check
var ratio = 3.14
var large = 1.0e10
var small = 2.5E-3
```
<!-- /xr-source -->

<!-- xr-source:example 002-1-lexical-structure-example-006-leading-dot -->
```xray @pending
var half = .5             // equivalent to 0.5
```
<!-- /xr-source -->

#### 1.6.3 Duration Literals

<!-- xr-source:grammar 002-1-lexical-structure-grammar-04 -->
```ebnf
DurationLiteral ::= DecimalInt ('.' DecimalInt)? DurationUnit
DurationUnit    ::= 'ns' | 'us' | 'ms' | 's' | 'min' | 'h'
```
<!-- /xr-source -->

A decimal number and its immediately following unit form one token. The units denote nanoseconds, microseconds, milliseconds, seconds, minutes and hours, respectively. Underscores may occur only between digits. A fractional part is allowed, as in `1.50s` and `0.00000000005min`. Exponents and other bases are invalid. Combine units with an explicit operator, as in `1h + 30min`.

The type is always `Duration` (§15.6). The result must be an exact whole number of nanoseconds in the signed range from `-9223372036854775808ns` to `9223372036854775807ns`. Overflow or a need for rounding causes a compile error. Constants and parameter defaults accept duration literals. Patterns exclude them.

#### 1.6.4 Boolean and Null Literals

<!-- xr-source:example 002-1-lexical-structure-example-008 -->
```xray @check
var yes = true
var no = false
var nothing: string? = null
```
<!-- /xr-source -->

- `true` / `false`: type `bool`.
- `null`: type `null` (semantically the zero value of every nullable type `T?`).

#### 1.6.5 String Literals

Xray quoted literals use double quotes only; single quotes are reserved for `rune`, and backtick strings do not exist. The literal prefix, escape mode, and delimiter form are orthogonal dimensions; the unified rules follow below.

##### Inline escaped strings (Q = 1)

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

- An inline literal cannot cross a physical line; use an escape or block form for line breaks.
- Literals containing interpolation produce `TK_TEMPLATE_STRING` internally; literals without interpolation produce `TK_LITERAL_STRING`.
- `${...}` is scanned in expression mode: braces are matched by depth, and nested strings / raw strings / rune literals are skipped as a unit, so same-quote nesting is legal, for example `"${m["k"]}"` and `"${"a}b"}"`.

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

Interpolation expressions may themselves contain nested interpolation; `}` characters inside nested strings do not close the outer `${...}`.

##### Inline raw strings (`r` prefix, Q = 1)

<!-- xr-source:grammar 002-1-lexical-structure-grammar-06 -->
```ebnf
InlineRawString ::= 'r' '"' RawChar* '"'
RawChar ::= any character except double quote (including `\`, which is not processed)
```
<!-- /xr-source -->

- **No** escape processing (`\n`, `\t`, etc. are kept as-is).
- `${...}` interpolation is still supported.
- The identifier `r` standing alone is still a regular identifier (`TK_NAME`); it is recognized as a raw-string prefix only when immediately followed by a double quote.
- Raw strings use `r"..."`; single-quoted strings continue to use the ordinary escape rules.

<!-- xr-source:example 002-1-lexical-structure-example-010 -->
```xray @check
var USER = "ada"
var file = r"C:\path\to\file"       // literal contains three backslashes
var home = r"C:\Users\${USER}"      // backslash is not escaped, but ${USER} still interpolates
```
<!-- /xr-source -->

##### Unified prefixes and variable quote delimiters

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

- No prefix / `r` produces a valid UTF-8 `string`; no prefix processes escapes, while `r` preserves backslashes literally.
- Decoded string payloads carry explicit byte lengths in the AST and subsequent value boundaries. A storage terminator is not a content boundary; copying, equality, signatures and formatting must not truncate at embedded NUL. Structural field names and C literals retain their separate no-NUL restrictions.
- `b/br` produces `[u8; L]`; `c/cr` produces `[u8; L+1]` with an appended NUL. `b/c` processes escapes, while `br/cr` preserves raw bytes.
- `${...}` interpolates only in the no-prefix / `r` family. It is always ordinary payload bytes in `b/br/c/cr`.
- The only prefixes are no prefix, `r`, `b`, `br`, `c`, and `cr`; `rb/rc` are not aliases. A prefix must immediately precede the quote run.
- `c/cr` rejects every interior NUL after escape decoding, newline normalization, and margin removal.

<!-- xr-source:example 002-1-lexical-structure-example-011 -->
```xray @check
var name = "Ada"
var greeting = "Hello, ${name}!"
var path = r"C:\path\${name}"       // backslashes unchanged; interpolation remains
var magic = b"\x89PNG"              // [u8; 4], escapes processed
var bin = br"${HOME}\bin"           // raw bytes; `${HOME}` is not interpolated
var symbol = c"puts"                // [u8; 5]; the last element is an appended NUL
var assets = cr"C:\assets"          // raw C bytes plus an appended NUL
```
<!-- /xr-source -->

One quote is the inline delimiter. Two consecutive quotes represent only an empty payload in the selected prefix family and never open a block:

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

Three or more consecutive quotes form a block delimiter. The opener must be followed immediately by LF or CRLF. The closer must start on its own line and may contain only “margin + exactly the opener's quote count + line ending or EOF”. No trailing whitespace, comment, comma, semicolon, or bracket is allowed on the closer line; subsequent tokens start on the next line.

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

The structural newline after the opener and before the closer is not part of the value. CRLF inside the body normalizes to LF. Spaces/tabs before the closer define the margin; every non-empty body line must begin with that exact byte prefix, which is removed from the payload. Tabs and spaces are not compared by visual columns.

Only a complete standalone quote-only line matching the closer shape ends the block; ordinary quote runs within body lines are content. If the body needs a line that conflicts with the current closer, the author or formatter increases `Q`. The formatter preserves the prefix and inline/block form but selects the smallest safe `Q >= 3`.

Interpolation expressions are scanned in expression mode with balanced braces; nested quoted literals and rune literals are skipped as units, so same-quote nesting is legal. The fixed-byte family never enters interpolation scanning.

#### 1.6.6 `rune` Literals

<!-- xr-source:grammar 002-1-lexical-structure-grammar-08 -->
```ebnf
CharLiteral ::= "'" CharBody "'"
CharBody ::= UnicodeScalar | EscapeSeq | '\u{' HexDigit{1,6} '}'
```
<!-- /xr-source -->

- `'a'` has type `rune` and represents one Unicode scalar value.
- The valid range is `U+0000..U+10FFFF`, excluding surrogates `U+D800..U+DFFF`.
- A literal must contain exactly one scalar; `''`, `'ab'`, `'🇨🇳'`, and `'é'` are compile errors.
- Escapes such as `'\n'`, `'\t'`, `'\r'`, `'\0'`, `'\''`, `'\\'`, and `'\u{1F600}'` are supported.
- Char literals do not support `${...}` interpolation.

<!-- xr-source:example 002-1-lexical-structure-example-014 -->
```xray @check
var a: rune = 'a'
var zh: rune = '中'
var smile: rune = '\u{1F600}'
```
<!-- /xr-source -->

##### String interpolation

String templates use ordinary double quotes with `${...}` interpolation.

#### 1.6.7 Regex Literals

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

- `re` immediately followed by a double quote starts a regex literal; elsewhere `re` is an ordinary identifier.
- The body is valid UTF-8 and preserves backslashes under raw rules, without string escape processing or `${...}` interpolation. Inline / block fences, physical line endings and indentation stripping follow the raw quoted forms in §1.6.5.
- Flags appear inside the pattern: `(?i)` ignores case, `(?m)` enables multiline matching, and `(?s)` lets a dot match a newline. Literals have no suffix flags; `g` is not a regex flag. Use `findAll` / `replaceAll` for global matching and `find` / `replace` for the first match.
- A literal is parsed and compiled at compile time, and its value is a `Regex`; an invalid pattern is a compile error at the place of the mistake inside the literal. A pattern that is known only at runtime is written `Regex(text)`, see §14.14.
- `/` has only the operator roles of division and `/=` compound assignment; comments continue to use `//` and `/* ... */`.

### 1.7 Operators and Tokens

Full token table (by category):

#### 1.7.1 Punctuation

| Token | Use |
|--|--|
| `(` `)` | grouping, calls, parameter lists |
| `{` `}` | blocks, Maps and type-prefixed struct literals |
| `[` `]` | array literals, indexing |
| `,` | separator |
| `.` | member access |
| `:` | type annotation, map kv, ternary |
| `;` | for-loop separator (optional elsewhere) |
| `?` | nullable type, ternary |
| `@` | attribute marker (`@test`) |

#### 1.7.2 Arithmetic

`+` `-` `*` `/` `%`

#### 1.7.3 Bitwise

`&` `|` `^` `~` `<<` `>>`

#### 1.7.4 Comparison

`==` `!=` `<` `<=` `>` `>=`

- `==` `!=`: value equality; numeric operands must have the same type or require only same-signed integer widening / `f32 → f64`. An integer literal may directly acquire the other operand's numeric type.
- `<` etc.: supported by numbers and strings; not supported by other types.

#### 1.7.5 Logical

`&&` `||` `!`

Short-circuit evaluation.

#### 1.7.6 Assignment

`=` `+=` `-=` `*=` `/=` `%=` `&=` `|=` `^=` `<<=` `>>=`

#### 1.7.7 Increment / Decrement

`++` `--`

Only the **statement-level postfix** form `x++` / `x--` is supported; prefix `++x` / `--x` and expression-position `x++` / `x--` are compile errors. See §4.1.

#### 1.7.8 Type-related

| Token | Use |
|--|--|
| `?` | nullable type (`T?`), ternary, optional-chain prefix |
| `?.` | optional chain property/method (`obj?.prop`, `obj?.method()`) |
| `?[` | optional chain index (`arr?[0]`) |
| `??` | null coalescing (`a ?? b`) |
| `!` | force unwrap (postfix, `expr!`) / logical not (prefix) |
| `\|` | union type (`i64 \| string`) / bitwise or |
| `->` | Type arrow: return types of functions, methods and fn lambdas; function types use `fn(T) -> R` and omit the arrow for unit (`fn(T)`) |
| `=>` | Value arrow: arrow lambdas and `match` / `select` arms; recognized as one token by longest match |
| `...` | rest / spread |
| `..` | half-open range (`0..10`) |
| `..=` | inclusive range (`0..=10`) |
| `is` | runtime type check |
| `as` | type cast |

`!` ambiguity is resolved at parse time by **line**, not by whitespace: after an expression on the same line it is force-unwrap; in prefix position (including at the start of a line) it is logical not. Whitespace plays no part — `a !b` and `a! b` are both "two statements on one line" and both require a separating `;`. For the cross-line rule see §1.2.1.

#### 1.7.9 Collection Literal Boundaries

Arrays use `[` and `]`. Maps use ordinary `{` and `}` without a prefix token. Sets use ordinary named construction. Statement braces and braces after a value arrow begin blocks; Map expression contexts follow §3.10.

<!-- xr-source:example 002-1-lexical-structure-example-016 -->
```xray @check
var empty_map: Map<string, i64> = {}
var primes = Set([2, 3, 5, 7])
```
<!-- /xr-source -->

#### 1.7.10 Patterns

| Token | Use |
|--|--|
| `_` | `match` wildcard |

#### 1.7.11 Operator Precedence

The full precedence table is in [§3.1](#31-precedence-and-associativity).

<!-- /xr-spec:en -->
