---
id: spec.4_statements
order: 005
---

<!-- xr-spec:cn -->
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
```xray @id=stmt-if @check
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
```xray @id=stmt-while @check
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
```xray @id=stmt-endless-loop @run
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
```xray @id=stmt-for-c @check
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
```xray @id=stmt-for-c-own-constant @run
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
```xray @id=stmt-for-c-kept-variable @error=E0341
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
```xray @id=stmt-for-in @check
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
```xray @id=stmt-for-pairs @check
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
```xray @id=stmt-match @check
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
```xray @id=stmt-break-continue @check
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
```xray @id=stmt-return @check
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
```xray @id=stmt-try @check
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
```xray @id=stmt-defer @check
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
```xray @id=stmt-print-dump @run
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
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 4. Statements

> Implementation reference: `src/frontend/parser/xparse_stmt.c`, `src/frontend/parser/xast_nodes_stmt.h`.

Xray statements are separated by `\n` or `;`; the trailing `;` is optional in most positions, only the three sections of a `for` loop (init / cond / step) require `;` separators.

### 4.1 Expression Statements and Blocks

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
foo()                  // expression statement; its result is discarded
x = 1                  // assignment statement; produces no value
x++                    // increment statement; produces no expression value
{                      // block
    var y = 2
    print(x + y)
}
```
<!-- /xr-source -->

`++` / `--` are pure statements or `for` step items, and can only be written as `name++` / `name--`. They are equivalent to `name = name + 1` / `name = name - 1` and produce no value; expression-position uses such as `var y = x++`, `f(x++)`, `a[i++]`, and `return x++` are compile errors.

`_ = expr` evaluates `expr` and discards the result, which is released as usual. It states that a result that must be used is ignored on purpose, such as a channel message that was not sent (§10.5). `_` is not a variable and cannot be read.

**Note**: a block is **not an expression** — it has no value. To get a value out of a block, use `match` or wrap it in an immediately-invoked function.

### 4.2 `if` / `else`

<!-- xr-source:grammar 005-4-statements-grammar-02 -->
```ebnf
IfStmt    ::= 'if' '(' Expression ')' Block ('else' 'if' '(' Expression ')' Block)* ('else' Block)?
ElseIfChain ::= ('else' 'if' '(' Expression ')' Block)+
ElseClause  ::= 'else' Block
```
<!-- /xr-source -->

<!-- xr-source:example stmt-if -->
```xray @id=stmt-if @check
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

**Constraints**:
- The condition **must** be parenthesized (unlike Go/Rust).
- The condition must be `bool`; every nullable `T?`, bare `i64`, `string`, collection, etc. is a compile error. Test presence explicitly with `value != null` (see §2.3.3).
- Branch bodies must be blocks `{...}`; **no** single-statement-without-braces form.
- `if` is not an expression; for an expression form use the ternary `? :` or `match`.

### 4.3 `while`

<!-- xr-source:grammar 005-4-statements-grammar-03 -->
```ebnf
LoopLabel ::= Identifier ':'
WhileStmt ::= LoopLabel? 'while' '(' Expression ')' Block
```
<!-- /xr-source -->

<!-- xr-source:example stmt-while -->
```xray @id=stmt-while @check
var i = 0
while (i < 10) {
    print(i)
    i++
}
```
<!-- /xr-source -->

There is no `do-while` form.

**Loops that only `break` leaves.** Only `break` leaves a `while` whose condition is `true` or a `for` without a condition. When no `break` in it names the loop, nothing behind the loop runs. A function with a result may therefore end with such a loop and needs no `return` that is never used.

<!-- xr-source:example stmt-endless-loop -->
```xray @id=stmt-endless-loop @run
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

### 4.4 `for` (C-style) and `for-in`

#### C-style `for`

<!-- xr-source:grammar 005-4-statements-grammar-04 -->
```ebnf
ForStmt ::= LoopLabel? 'for' '(' ForInit? ';' Expression? ';' ForStep? ')' Block
ForInit ::= VarDecl | Assignment | Expression
ForStep ::= Assignment | Expression | Identifier ('++' | '--')
```
<!-- /xr-source -->

<!-- xr-source:example stmt-for-c -->
```xray @id=stmt-for-c @check
for (var i = 0; i < 10; i++) {
    print(i)
}
for (var j = 100; j > 90; j--) {
    print(j)
}
```
<!-- /xr-source -->

- Variables declared in `ForInit` are scoped to the loop body.
- `i++` / `i--` in the step position must be the entire step; put multiple updates at the end of the loop body.
- All three sections may be omitted: `for (;;)` is an infinite loop.
- A `var` in `ForInit` is one variable for all turns, and the step changes it after each of them. A function value that may be used after its turn cannot use this variable and reports `E0341`; storing it, returning it, handing it to a task or an `escaping` parameter, and leaving it for the next turn in a variable from outside the loop all count. Write `const index = i` in the loop body and let the function value use `index`, or use `for-in`. A callback that ends within the turn can use the variable itself.

<!-- xr-source:example stmt-for-c-own-constant -->
```xray @id=stmt-for-c-own-constant @run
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
```xray @id=stmt-for-c-kept-variable @error=E0341
var jobs: Array<fn() -> i64> = []
for (var i = 0; i < 3; i++) { jobs.push(() => i) }    // error: E0341
```
<!-- /xr-source -->

#### Single-variable `for-in`

<!-- xr-source:grammar 005-4-statements-grammar-05 -->
```ebnf
ForInStmt ::= LoopLabel? 'for' '(' Identifier 'in' Expression ')' Block
```
<!-- /xr-source -->

The `for-in` iteration variable is a fresh immutable binding for each iteration; a closure captures the value of that iteration's binding when the closure is created.

The collection expression of a built-in `Array<T>` is evaluated once and iteration owns a snapshot of that logical value. Mutating or rebinding the original array in the loop does not change the sequence being traversed. A pair binding uses a zero-based `i64` index; `_` creates no referenceable binding. Class elements preserve object identity rather than deeply copying objects (§14.7). Binding type annotations are not accepted.

<!-- xr-source:example stmt-for-in -->
```xray @id=stmt-for-in @check
const n = 3
var count = 0
var someMap = {"a": 1, "b": 2}
var jsonObject: JSON.Object = {"name": "Alice"}

for (item in [1, 2, 3]) { print(item) }
for (i in 0..n) { print(i) }                  // range iteration (half-open)
for (ch in "hello") { print(ch) }             // string characters (by Unicode scalar)
for (key in someMap) { print(key) }           // single variable over Map → key
for (key in jsonObject) { print(key) }        // JSON.Object is a Map; single variable → key
for (_ in 0..n) { count++ }                   // discard with placeholder
```
<!-- /xr-source -->

<!-- xr-source:example stmt-for-in-enum -->
```xray @pending
enum Color { Red, Green, Blue }
enum Event { Opened { id: i64 }, Closed }

for (color in Color) { print(color.name) }    // unit-only enum; yields Color values
for (variant in Event.variants) {             // any concrete enum; yields EnumVariant<Event>
    print(variant.name)
}
```
<!-- /xr-source -->

#### Two-variable `for-in` destructuring

A direct pair binding receives the collection pair yield; an inner Tuple pattern destructures each yielded element itself. They are not interchangeable index syntax for arbitrary collections:

<!-- xr-source:grammar 005-4-statements-grammar-06 -->
```ebnf
ForInPairStmt ::= LoopLabel? 'for' '(' Identifier ',' Identifier 'in' Expression ')' Block
ForInTupleStmt ::= LoopLabel? 'for' '(' '(' Identifier ',' Identifier ')' 'in' Expression ')' Block
```
<!-- /xr-source -->

<!-- xr-source:example stmt-for-pairs -->
```xray @id=stmt-for-pairs @check
var someMap = {"a": 1, "b": 2}
var someArray = ["x", "y"]

// Form A: two bare identifiers (more common)
for (k, v in someMap) { print("${k}=${v}") }     // Map → (key, value)
for (i, e in someArray) { print("${i}: ${e}") }  // Array → (index, element)
for (i, c in "hello") { print("${i}:${c}") }     // string → (index, rune)

// Form B: tuple-parenthesized (pairs well with .entries())
for ((k, v) in someMap.entries()) { print("${k}-${v}") }
for ((i, e) in someArray.entries()) { print("${i}=${e}") }
```
<!-- /xr-source -->

The following mapping describes form A. Form B applies existing Tuple declaration destructuring to the single-variable yield: for example, `for ((k,v) in pairs)` over `Array<(string,i64)>` binds both fields of each element; it does not replace `k` with the Array index. Per-iteration scope, snapshot and ownership follow ordinary iteration and declaration destructuring. The admitted head has flat identifiers or `_`; this does not admit rest or nested loop patterns.

Iteration source / yield mapping:

| Collection type | Single-variable yield | Two-variable yield |
|---|---|---|
| `Array<T>` / `T[]` | element | (index, element) |
| `Map<K, V>` | key | (key, value) |
| `JSON.Object` / Map | key | (key, value) |
| `string` | `rune` | (index, rune) |
| `Range<T>` (`a..b`) | T | — |
| Concrete enum type `E` with unit-only variants | actual `E` values (declaration order) | — |
| Enum type `E` containing a payload variant | **compile error**; use `E.variants` | — |
| `EnumVariants<E>` | `EnumVariant<E>` descriptors (declaration order) | — |
| `EnumPayloads<E>` | `EnumPayloadField<E>` descriptors (declaration order) | — |
| Custom `Iterator<T>` | T | — |

Enum type domains and descriptor views are compiler-recognized static domains. They do not make enums conform to `Iterable`, and they do not implicitly construct arrays or iterator objects. `E` must have a compile-time-known concrete enum layout; `E.variants` on an unconstrained type parameter is rejected. See §5.6.5.

#### Custom iterators

Implement an `iterator()` method that returns an `Iterator<T>` protocol object (with `hasNext()` and `next()`) and the value becomes usable in `for-in`. See §5.3.5.

#### Reference Iteration

<!-- xr-source:grammar 005-4-statements-grammar-07 -->
```ebnf
ForRefStmt ::= LoopLabel? 'for' '(' 'ref' Identifier 'in' Expression ')' Block
             | LoopLabel? 'for' '(' Identifier ',' 'ref' Identifier 'in' Expression ')' Block
```
<!-- /xr-source -->

`for (ref x in xs)` and `for (i, ref x in xs)` iterate Array, fixed arrays and MutSlice with exclusive references to actual elements. `for (k, ref v in m)` iterates a Map with read-only keys and references to actual entry values. The loop exclusively borrows the entire container once and performs necessary COW detachment before iteration. Each iteration writes directly to its actual element.

The body cannot access the container through another path or change its length. Each iteration reference ends with that iteration, and `continue` starts the next iteration while the container loan remains until loop exit. `break`, return, errors, panic and cancellation end the loans being exited. Ordinary `for-in` continues to iterate snapshots. Current qualification of reference iteration and conflict checks is specified in §17.

### 4.5 `match` Statement

<!-- xr-source:grammar 005-4-statements-grammar-08 -->
```ebnf
MatchStmt ::= 'match' '(' Expression ')' '{' MatchArm (',' MatchArm)* ','? '}'
MatchArm  ::= Pattern ('if' '(' Expression ')')? '=>' (Expression | Block | Assignment)
// An Assignment is an arm only of a match whose value is not used.
```
<!-- /xr-source -->

**Key syntax**:
- The matched expression **must** be parenthesized: `match (x) {...}`.
- Commas between arms are required; a trailing comma is optional and the formatter supplies it. Arms use `=>`; an immediately following `{` always opens a block.
- Guard expressions following `if` must be parenthesized: `n if (n > 0)`.

<!-- xr-source:example stmt-match -->
```xray @id=stmt-match @check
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

`match` may serve as either a statement or an expression (see §3.13); when used as an expression, the arm body must be a single expression or end with one as the last expression of a block. As a statement, its arm body may also be an assignment, such as `1 => n = 2` (§3.4 A1).

For pattern details see [§6](#6-patterns).

### 4.6 `break` / `continue`

<!-- xr-source:example stmt-break-continue -->
```xray @id=stmt-break-continue @check
outer: for (i in 0..10) {
    for (j in 0..10) {
        if (j == 2) { continue }              // proceed to the innermost loop's next iteration
        if (j == 8) { break }                 // exit the innermost loop
        if (i * j == 12) { continue outer }   // proceed to the next iteration of the loop labeled outer
        if (i * j > 20) { break outer }       // exit the loop labeled outer
    }
}
```
<!-- /xr-source -->

**Constraints**:
- Must appear inside a `while` / `for`; otherwise the compile errors `E0304` / `E0305`.
- `break` / `continue` inside a `match` does **not** affect `match` itself; it exits the enclosing loop.
- Loop labels are written as `label: for (...)` or `label: while (...)` and may only annotate loops; `label:` before a non-loop statement is a compile error.
- `break label` / `continue label` must refer to an active enclosing loop label; unknown labels and duplicate labels in the active loop stack are compile errors.
- Unlabeled `continue` targets the innermost loop. Labeled `continue` targets the named loop: `while` rechecks its condition, C-style `for` runs its step before rechecking, and `for-in` advances to the next item.

### 4.7 `return`

<!-- xr-source:grammar 005-4-statements-grammar-09 -->
```ebnf
ReturnStmt   ::= 'return' (Expression | '(' Expression (',' Expression)+ ')')?
ReturnValue ::= Expression | '(' Expression (',' Expression)+ ')'
```
<!-- /xr-source -->

<!-- xr-source:example stmt-return -->
```xray @id=stmt-return @check
fn done() {
    return                 // implicitly returns () (Unit)
}

fn answer() -> i64 {
    return 42
}

fn pair(a: i64, b: i64) -> (i64, i64) {
    return (a, b)          // multi-value return must wrap a tuple in parens
}
```
<!-- /xr-source -->

> **Note**: multi-value returns must use the tuple form `return (a, b)`; the bare-comma form `return a, b` is the compile error `E0801`.

**Constraints**:
- Allowed only inside a function body (including closures); a top-level `return` is the compile error `E0306`.
- The returned value's type must be compatible with the function's declared return type.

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
```xray @id=stmt-try @check
import log

enum AppError { NotFound, Timeout { milliseconds: i64 } }

// Recoverable errors: enum values flow through the value-return channel,
// caught by catch (e)
try { throw AppError.NotFound } catch (e) {
    match (e) {
        AppError.NotFound => log.error("not found"),
        AppError.Timeout { milliseconds: ms } => log.error("timeout after ${ms}ms"),
    }
}

throw AppError.NotFound
```
<!-- /xr-source -->

**Semantics**:
- A `try` statement requires at least one `catch` clause.
- `catch (e)` catches recoverable errors propagated through the value-return channel (a user `throw <enum>`); use `match (e)` to destructure the error value.
- `catch (e: T)` filters by a concrete enum type, and `catch (Enum.Variant { … })` filters by variant patterns of one enum (see §8.1.2); an ordinary `catch` header is always parenthesized.
- `catch` handles business errors. A runtime panic terminates the process.
- `throw` propagates an enum value through the error channel. A call that can return an error needs only a predictable branch on success.
- There is no `finally`: use `defer` (§4.9) for deterministic cleanup.
- For full error semantics see [§8](#8-error-handling).

### 4.9 `defer`

<!-- xr-source:grammar 005-4-statements-grammar-11 -->
```ebnf
DeferStmt ::= 'defer' Block

// print is a normal global function call, syntactically an ExprStmt.

// go is an expression returning Task<T, E>. It is not a separate statement category (it appears wrapped in ExprStmt).
```
<!-- /xr-source -->

<!-- xr-source:example stmt-defer -->
```xray @id=stmt-defer @check
import io
import log
import { Path } from path

fn read_first(path: string) throws(Error) -> string? {
    var reader = io.BufReader(io.File.open(Path(path)))
    defer {                          // always runs before the function returns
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
    defer { print("late", n) }        // reads 2 at exit
    const saved = copy n
    defer { print("saved", saved) }   // explicit copy remains 1
    n = 2
}                                      // prints saved 1, then late 2

late_binding_and_copy()
```
```output
saved 1
late 2
```
<!-- /xr-source -->

**Semantics**:
- `defer` accepts only a block. A call expression, assignment, bare value, or any other non-block body is a syntax error.
- The body runs at block exit and reads the local bindings that exist then (late binding). Code that needs a registration-time value must first create an explicit copy with `copy value` or an ordinary value binding and read that copy from the block.
- A cleanup block reads the bindings of the exit, so every variable that it reads must hold a value on each exit path that runs it. After such a variable is moved, a path that leaves the block before it is assigned again reports `E0396`; business errors and cancellation count as such paths. Assigning it again before every exit is legal. Ordinary rebinding and mutation are always legal. `return` computes its value before the cleanup runs, so returning the variable is legal and the cleanup does not change the value already computed.
- A `defer` belongs to the nearest enclosing real block `{ ... }`. A function body is a block, so a top-level function-body `defer` still runs before the function exits.
- **LIFO**: multiple `defer` statements in the same block run in reverse declaration order.
- A `defer` runs on fallthrough, loop transfer, return, business-error propagation and cancellation unwinding. Panic runs no `defer` (§8.2.1).
- A `defer` inside a loop body runs at the end of each iteration, not at the end of the function.
- `defer` is Xray's only deterministic-cleanup mechanism (replacing other languages' `finally`): it is bound to lexical block exits, not to a single function tail.
- **No business error may escape a `defer` body**: the cleanup block's static error type must be `Never`, otherwise `E0387` is reported; business errors must be caught inside the `defer` body, or cleanup must use a non-throwing API. Business errors have no runtime fallback path. Full rules are in §8.3.1; the independent rules for panic during cleanup are in §8.2.5.
- A cleanup block must not return from the owning function or break/continue to a target outside the block (`E0395`).
- A cleanup block may suspend and may create tasks; new cancellation requests are masked while it runs (§10.4). The cleanup block of a generator function is the exception: it must not directly or transitively suspend or create a task (`E0392`).
- A cleanup block may contain local branches, loops, local `try` / `catch`, and nested `defer`; nested cleanup also runs LIFO.

### 4.10 Built-in Print Functions

`print` / `dump` are **built-in global functions** (not keywords; see §13.1), listed here for convenience:

<!-- xr-source:example stmt-print-dump -->
```xray @id=stmt-print-dump @run
const a = 1
const b = true

print("hello")                 // appends exactly one newline
print("a:", a, "b:", b)        // arguments separated by exactly one space
print()                        // writes just that newline
```
```output
hello
a: 1 b: true

```
<!-- /xr-source -->

<!-- xr-source:example stmt-dump -->
```xray @pending
dump([1, 2])                   // debug output, with type info and structure
```
<!-- /xr-source -->

**Behavior**:
- Accepts any type and any number of arguments (variadic); each argument is automatically converted via its `toString()` or built-in formatter.
- Arguments are evaluated left to right, exactly once each, before rendering begins.
- Multiple arguments are separated by exactly one space.
- Exactly one newline is appended; `print()` with no arguments writes that newline and nothing else.
- `print` writes to stdout. User code called during formatting can panic.
- On targets with an operating system, a write or flush failure in `print` or another output operation with no error result immediately terminates the process with exit code 74 in both the VM and native runtime. This includes an in-process embedding host. Even inside a `defer`, no further cleanup runs. Bytes already written remain written. A broken pipe produces no diagnostic. For other failures the runtime tries to report the operation, source location and system error code to stderr.
- To handle output failures, use `io.writeStdout` or `io.writeStderr`, which throw `io.IoError` on failure (§15.1.1). On targets that support processes, a host that must survive can run the program in a child process.
- `dump` is for debugging; output includes type tags and internal structure.
### 4.11 Worked Examples

Combining `if` / `match` / `for-in` control flow:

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
<!-- /xr-spec:en -->
