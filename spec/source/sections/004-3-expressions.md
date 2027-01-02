---
id: spec.3_expressions
order: 004
---

<!-- xr-spec:cn -->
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
```xray @id=eval-order-lent-argument @error=E0382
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
```xray @id=eval-order-rules @run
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
```xray @id=expr-null-coalesce @check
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
```xray @id=expr-optional-chain @check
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
```xray @id=force-unwrap-place @run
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
```xray @id=expr-range @check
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
```xray @id=expr-spread-collections @check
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
```xray @id=expr-array-lit @check
var a = [1, 2, 3]
var emptyArray: Array<i64> = []
var mixed: Array<i64 | string> = [1, "hello"]
```
<!-- /xr-source -->

<!-- xr-source:example expr-map-lit -->
```xray @id=expr-map-lit @check
const KEY = "name"
var m = {KEY: 1, "age": 2}
var empty: Map<string, i64> = {}
var defaults = {"timeout": 30, "retries": 3}
var config = {...defaults, "retries": 5}
```
<!-- /xr-source -->

<!-- xr-source:example expr-set-lit -->
```xray @id=expr-set-lit @check
var s = Set([1, 2, 3])
var emptySet = Set<i64>()
```
<!-- /xr-source -->

<!-- xr-source:example expr-struct-lit -->
```xray @id=expr-struct-lit @check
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
```xray @id=expr-index-access @check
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
```xray @id=array-read-borrows-its-array @error=E0382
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
```xray @id=array-write-current-binding @run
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
```xray @id=array-write-current-binding-bounds @check
var a: Array<string> = ["old0", "old1"]
fn shrink() -> string { print("rhs"); a = ["new"]; return "stored" }
a[1] = shrink()             // 输出 rhs 后 E0430 panic；改绑为 ["new"] 不回滚
```
<!-- /xr-source -->

<!-- xr-source:example array-read-parameter-mutation-rejected -->
```xray @id=array-read-parameter-mutation-rejected @error=E0353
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
```xray @id=expr-slice @check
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
```xray @id=expr-lambda-forms @check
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
```xray @id=expr-match @fragment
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
```xray @id=expr-new @check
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
```xray @id=expr-literal-constructor-relation @check
struct Point { x: i64; y: i64 }
var a = [1, 2, 3]              // 等价 Array<i64>() + push
var m: Map<string, i64> = {}    // 空 Map 需要类型上下文
var p = Point{x: 1, y: 2}      // struct literal
```
<!-- /xr-source -->

### 3.15 字符串插值

详见 §1.6.5。简要：

<!-- xr-source:example expr-string-interpolation -->
```xray @id=expr-string-interpolation @check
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
```xray @id=expr-yield @check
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
```xray @id=generator-abandoned-order @run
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
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 3. Expressions

> Implementation reference: `src/frontend/parser/xparse_expr.c`, AST node types in `src/frontend/parser/xast_types.h` such as `AST_BINARY_*` / `AST_UNARY_*` / `AST_TERNARY` / `AST_*`.

### 3.0 Evaluation Order

> Implementation reference: `src/hir/xhir_tree_expression.inc.c`, `src/xir/xxir_source_expression.inc.c`. This section defines where the sequenced-before relation of the §16.9 memory model comes from. Precedence (§3.1) fixes only the **structure** of an expression; this section fixes **when** its parts are evaluated. They are independent rules.

xray's evaluation order is **fully determined**: the language has no unspecified and no undefined evaluation order, and the VM and AOT backends must produce exactly the same sequence of side effects.

This is a requirement rather than a conservative preference. Differential testing uses "the same program is byte-identical on both backends" as its correctness criterion; the moment an order is declared unspecified, a backend divergence at that point stops being a defect and the criterion itself stops working. The `tests/diff/cases/semantics/evaluation_order/` gate enforces the agreement.

**E1 (general rule)**: expressions are evaluated **left to right, depth first**. A subexpression is fully evaluated, side effects included, before its parent expression uses its value.

**E2 (calls)**: `callee(a1, …, an)` evaluates the callee expression (the receiver for a method call) → `a1` → … → `an`, and then enters the call. Default arguments are evaluated at the call site in declaration order, after all explicit arguments.

Numbers, strings, function values and class references are taken when their turn comes. A read-only parameter borrows containers, unique values and values containing either in place. A type parameter is borrowed too unless a constraint such as `Integer`, `AtomicValue` or `Class` guarantees a direct read. `Copyable` still admits containers.

The borrow lasts from evaluation of the argument or read-only receiver until the call returns. No later argument, callee or code it runs may change that place in the meantime (`E0382`). Passing a `ref` parameter on to another `ref` parameter lends the original place for writing. Finish reading a unique value before giving it away or changing it. For a copyable value, a `const` can hold a copy made before the change. The place of a `ref` argument is found when its turn comes, and its borrow starts after every argument has been evaluated and before the callee is entered (§2.14.4).

Other operations that only read containers borrow them in the same way until their result is there: the operands of a comparison, the source of an index or of a `copy` range, and the source of a spread `...`. A value stored in a variable, a field or a new container is a value of its own, which later changes do not affect.

**E3 (binary operators)**: the left operand is fully evaluated, side effects included, before evaluation of the right operand begins. The short-circuit operators (E4) are the only exception.

**E4 (short-circuit points)**: `&&`, `||`, `??`, `?:`, `?.` and `?[` are **all** of the language's short-circuit points. No other operand is ever conditionally skipped.

**E5 (assignment)**: `place = rhs` evaluates the place's location subexpressions (receiver, or array expression → index expression) → `rhs` → the store. Place before value, as in C# and Java, and unlike Rust. An assignment is a statement and gives no value (§3.4).

**Receivers that read a container and receivers that change one**: `a[index]`, `a.get(index)` and the other reading methods borrow `a` as E2 says, so neither index nor the other arguments nor a callback may change `a`. A `ref` method or index assignment instead binds the root place once, without reading the container or establishing exclusive access yet. After every argument, or index and RHS, has been evaluated, exclusive access is established to the binding's **current value**. If an argument or the RHS rebinds the same root, mutation applies to the new value and bounds use its new length. So the `f` of `a[i] = f()` and of `a.push(f())` may change `a`, and `a.push(a[0])` is valid, because the element is taken before the change.

<!-- xr-source:example eval-order-lent-argument -->
```xray @id=eval-order-lent-argument @error=E0382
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
    print(total(before, grow(ref list)))    // fine: it reads before
    print(total(list, grow(ref list)))      // error: total still borrows list
}

main()
```
<!-- /xr-source -->

**E6 (compound assignment)**: `place op= rhs` is equivalent to `place = place op rhs`, **except that each subexpression of the place is evaluated exactly once**. The order is: place subexpressions → read the place → `rhs` → compute → write the place back. `x++` / `x--` are equivalent to `x += 1` / `x -= 1` and follow the same rule. The target of a compound assignment is a variable, a member or an element (see §3.4); `++` / `--` take only a variable.

**E7 (literals)**: Array, Set and tuple elements are evaluated in source order; Map and object literals are evaluated entry by entry in source order, key before value within an entry; a spread `...` is evaluated in sequence at the position where it appears.

**E8 (string interpolation)**: interpolated fragments are evaluated left to right in source order.

**E9 (match)**: the scrutinee is evaluated before any arm, exactly once. Arms are tried in source order; an `if` guard is evaluated only once its pattern has matched.

**E10 (slices and ranges)**: `a[lo:hi]` evaluates a → lo → hi; `lo..hi` and `lo..=hi` evaluate lo → hi.

**E11 (statements)**: statements are evaluated in source order. A `defer` establishes a static cleanup edge where it appears, while its outer bindings are read when cleanup executes; see §4.9 for timing.

<!-- xr-source:example eval-order-rules -->
```xray @id=eval-order-rules @run
fn t(tag: string, v: i64) -> i64 { print(tag); return v }
fn add(a: i64, b: i64) -> i64 { return a + b }
fn pick(tag: string) -> fn(i64, i64) -> i64 { print(tag); return add }

class Counter {
    hits: i64 = 0
}

fn mk(tag: string) -> Counter { print(tag); return Counter() }

// E2: the callee is evaluated before the arguments
var sum = pick("callee")(t("arg1", 1), t("arg2", 2))   // callee, arg1, arg2

// E5: place subexpressions are evaluated before the right-hand side
var arr = [0, 0, 0]
arr[t("index", 0)] = t("value", 5)                     // index, value

// E6: a complex receiver is evaluated exactly once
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

### 3.1 Precedence and Associativity

Full precedence table (highest → lowest; operators at the same level share associativity):

| Level | Operators | Assoc. | Description |
|--|--|--|--|
| 17 | `(...)` `[...]` `.x` `?.x` `?[...]` `f()` `e!` | left | postfix: grouping, index, member, optional chain, call, force unwrap |
| 16 | prefix `-` `+` `!` `~` `move` `await` `go` `unsafe` `comptime` | right | unary prefix + coroutine/FFI/compile-time boundary operators |
| 15 | `as` `is` | left | type cast / check (`as T?` is the safe form via a nullable target type, not a separate `as?` operator) |
| 14 | `*` `/` `%` | left | multiplication / division / modulo |
| 13 | `+` `-` | left | addition / subtraction |
| 12 | `<<` `>>` | left | shifts |
| 11 | `..` `..=` | none | range: endpoints are arithmetic, so `0..n+1` is `0..(n+1)`; non-associative, `a..b..c` is a syntax error |
| 10 | `<` `<=` `>` `>=` | left | relational |
| 9 | `==` `!=` | left | equality |
| 8 | `&` | left | bitwise AND |
| 7 | `^` | left | bitwise XOR |
| 6 | `\|` | left | bitwise OR (also union types) |
| 5 | `&&` | left | logical AND (short-circuit) |
| 4 | `\|\|` | left | logical OR (short-circuit) |
| 3 | `??` | left | null coalescing |
| 2 | `? :` | right | ternary |
| 0 | `,` (only in `match` multi-value arms, argument lists, etc.) | — | not a real operator |


### 3.2 Unary Expressions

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

| Operator | Applicable types | Result type | Notes |
|--|--|--|--|
| `-x` | numeric | same | negation; preserves f64 NaN |
| `+x` | numeric | same | identity, almost never useful |
| `!x` | `bool` | `bool` | logical not; **rejects non-bool** (unlike JS) |
| `~x` | integer | same | bitwise complement |
`++` / `--` are **not expressions**: expression-position uses such as `var y = x++`, `f(x++)`, `a[i++]`, and `return x++` are compile errors. Statement-level increment/decrement is specified in §4.1.

#### `unsafe { }`

`unsafe { ... }` is an explicit FFI/raw-pointer boundary expression. Inside the block, xray permits calls to `extern "C"` functions and to `unsafe fn` functions (§5.2), reads/writes through `Ptr<T>` / `MutPtr<T>` foreign memory, and `deref()` calls that dereference raw pointers.

<!-- xr-source:example 004-3-expressions-example-002 -->
```xray @fragment
unsafe extern "C" {
    fn malloc(n: usize) -> MutPtr<u8>
    fn free(p: MutPtr<u8>)
}

var p = unsafe { malloc(1) }      // the final expression is the block result
unsafe {
    p[0] = 7                      // MutPtr writes must be inside unsafe
    print(p.deref())              // dereference must be inside unsafe
    free(p)                       // extern calls must be inside unsafe
}
```
<!-- /xr-source -->

`unsafe` does not change the expression's result type; in a multi-statement block, the trailing expression statement yields the block value, otherwise the result is `()`. `unsafe` also does not disable ordinary type checking: `Ptr<T>` is still read-only, and writes require `MutPtr<T>`; null pointers, bounds, lifetimes, and alignment remain the caller's responsibility.

The permission covers only code written directly in the block. A closure or a `defer { }` inside the block has a body of its own, which needs its own `unsafe { }` for these operations; so does the body of an `unsafe fn`.

#### `comptime expr` / `comptime { ... }`

`comptime` requires a closed expression or block to evaluate during compilation. Ordinary Source constructs authentic XIR through complete Built/Checked, specialization reverification and Lowered, then enters the sole bounded CTFE service. Independent ordinary Source replays and completely checks the result. Failure is a positioned compile error, with no runtime, AST-evaluator or host-execution fallback. Ordinary runtime call legality does not depend on CTFE admission.

Admitted ordinary and higher-order calls, finite recursion and loops use the same numeric/CFG kernel. The complete reachable closure includes actual Function and cleanup targets; unexecuted reachable bodies still require admission, and the promises of a function type grant no determinism. Compiler-private locals, temporary allocation, authentic refs and cleanup retain the same ownership, loan and resource checks. External mutable module state, clock/entropy/environment, file/network/process I/O, scheduling/synchronization, unknown extern and arbitrary native calls are unadmitted.

Exportable results are admitted scalars, String, Unit, Tuple, Nullable, Array and closed struct/enum data; finite recursive nominal data follows17.68. Internal Class/Function/Cell values may participate under their specific rules, but their identities or external resource handles cannot become constant results. Private-field constant replay uses authentic declaration bindings from17.67 without granting private construction authority to consumers. Type-description and derivation services do not thereby become arbitrary CTFE values or field permissions.

A known local integer such as `const k = 1` can be used directly in `pair[k]`. The expression `comptime k` establishes a separate evaluation scope, which currently cannot read an enclosing local binding. Evaluation runs no module initializer. It can read a module `const` of an integer type, bool or rune whose initial value is known at compile time. Every other module `const` and every module `var` is currently rejected. Put the required local declarations inside the same `comptime { ... }` block to require evaluation of the calculation.

<!-- xr-source:example 004-3-expressions-example-003 -->
```xray @check
fn fact(n:i64)->i64 { return n==0 ? 1 : n*fact(n-1) }
export fn run()->i64 { return comptime fact(6) }
```
<!-- /xr-source -->

Ordinary block locals, assignments, conditions and loops retain ordinary Source checking. A trailing expression statement produces the block value; an empty block or a block ending in an ordinary statement produces Unit. Return cannot jump from a comptime block into its enclosing function or substitute for its trailing expression. A block does not implicitly capture enclosing runtime locals or parameters. Comptime in a generic source scope captures no enclosing runtime values. Enclosing type parameters retain their lexical meaning. Program expressions depending on them undergo ordinary generic checking, actual specialization and the sole Lowered CTFE for each closed instance, then bind private literal providers through complete canonical keys (17.78). Already closed thunks follow17.71. Future Library instances still require complete relocation; neither one Value per syntax site nor runtime fallback represents actual instance results.

<!-- xr-source:example 004-3-expressions-example-004 -->
```xray @check
fn noop() {}
export fn run()->i64 { return comptime { comptime noop(); 42 } }
```
<!-- /xr-source -->

Steps, whole-stack depth/frame, temporary heap, logical output and type/field traversal all charge the original compiler job; returns and failures reset no cumulative quota. Infinite loops, excessive recursion and huge output deterministically refuse while preserving an empty result; the wall-clock watchdog records a separate environment failure. Admission, target/profile, complete budgets, output policy2, failure cleanup and independent replay follow the CTFE execution provisions in section17.

### 3.3 Binary Expressions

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

#### 3.3.1 Arithmetic Operators

The table lists built-in operations. User types can declare binary `+`, `-`, `*`, `/`, `%` and unary `-` under §5.9. The compiler selects the operator by exact operand types without implicit widening. Evaluation takes the left operand first. Evaluating the right operand preserves the value already read on the left.

For a numeric literal without its own type, the operator, parameter position and exact type of the other operand determine the possible numeric types. A decimal literal considers only floating types. A single available type wins. With multiple candidates, an integer literal takes `i64` and a decimal literal takes `f64`. A missing default among multiple candidates is an error. A typed variable must match exactly. Use an explicit `as` conversion when needed.

Compound assignment `a += b` uses the result of `a + b`, which must have exactly the type of `a`. The target is located once and its value is read before evaluating `b`. The same rules apply to `-=`, `*=`, `/=` and `%=`.

| Operator | same-kind integers | same-kind floats | losslessly widenable numeric | integer×f64 | string / other |
|--|--|--|--|--|--|
| `+` | original integer type | original floating type | unique wider type | ❌ (explicit `as` required) | `string + string` concatenates; other ❌ |
| `-` | original integer type | original floating type | unique wider type | ❌ (explicit `as` required) | ❌ |
| `*` | original integer type | original floating type | unique wider type | ❌ (explicit `as` required) | ❌ |
| `/` | original integer type (truncating) | original floating type | unique wider type | ❌ (explicit `as` required) | ❌ |
| `%` | original integer type | ❌ | unique wider integer type | ❌ | ❌ |

“Losslessly widenable” means only a same-signed integer chain or `f32 → f64`. A direct numeric literal may acquire the unique context of the other already-typed operand; two already-typed operands never use C-style usual arithmetic conversions.

An operand made of literals only has no type of its own. Such an operand is built from numeric literals through parentheses, unary `-` and `~`, arithmetic and bitwise operations, the left operand of a shift, or a conditional whose two arms are both of this kind. When the other operand has a type of its own, every literal in it takes that type and the whole operand is computed in that type; neither the form of the other operand nor the type expected outside the operation changes this. With `a` of type `i32`, for example, `a * (1 + 2)` and `-a * (1 + 2)` are both computed in `i32`. Only when both operands are made of literals do they use the outer numeric context, and the default type without one. Conditions and shift counts inside are typed on their own, and evaluation still runs from left to right.

**Special semantics**:
- `i64 / 0` → throws `XR_ERR_DIV_BY_ZERO` (E0420) at runtime.
- `i64 % 0` → throws `XR_ERR_MOD_BY_ZERO` (E0421) at runtime.
- Division whose result type is `f64`/`f32` follows IEEE-754: `1.0 / 0.0` produces `+inf`, `-1.0 / 0.0` produces `-inf`, and `0.0 / 0.0` produces `NaN`; use `math.isNaN(x)` to test for NaN.
- `%` accepts integer operands only; modulo of an f64 (e.g. `5.0 % 2.0`) is the compile error `E0324`.
- Integer overflow: see §2.3.1.
- `string + string` concatenation takes O(n) time. See §14.15 for repeated appends and joining existing parts.
- `rune` is an independent Unicode scalar type and does not participate in arithmetic; use `i64(c)` explicitly when the code point is needed.

#### 3.3.2 Bitwise Operators

`&` `|` `^` `~` `<<` `>>`

- Apply only to integer types.
- Shift counts for every fixed-width integer are taken modulo 64, including negative counts. The result keeps the left operand's type: narrow left shifts truncate to that width; right shifts by an effective count at least that width produce zero or -1 for signed negative values. For example, a u8 value of 1 shifted left by 8 is 0, and shifted left by 64 is 1.
- `>>` is an **arithmetic right shift** (preserves the sign bit). For unsigned shifts, use the corresponding exact type (`u8`, `u16`, `u32`, or `u64`).
- `bool` does not participate in bitwise operations (use `&&` `||`).
- `rune` does not participate in bitwise operations; use `i64(c)` explicitly when the code point is needed.

#### 3.3.3 Comparison Operators

| Operator | Semantics |
|--|--|
| `==` | Value equality. Numeric operands must have the same type or a unique lossless common type. Mixing integers and floats or integers of different signedness requires an explicit conversion. Strings compare by content. A user type can declare `operator ==` or derive `Eq` (§5.9). |
| `!=` | inverse of `==` |
| `<` `<=` `>` `>=` | Numbers, strings and types satisfying `Comparable` support ordering (§9.2). |

**Difference vs. JS / C**: xray's `==` does not perform string↔number conversion, integer↔f64 promotion, or implicit signedness changes.

For a user type, both operands must have exactly the same type, including its arguments. Evaluate the left operand first and then the right, each once. Keep the original left value even when the arguments change places or the right operand changes the variable read on the left. `a != b` negates `a == b`, and `a > b` computes `b < a`. For a hand-written `<`, `a <= b` means `!(b < a)` and `a >= b` means `!(a < b)`.

`==` and `expectEqual` use IEEE equality for floating-point values. NaN is unequal to every value and signed zeros compare equal. All four ordering comparisons involving NaN are false. Collection lookup and sorting have separate rules for NaN (§9.2, §14.7).

Tuples compare member by member. Equality requires every pair to compare equal. The first unequal pair determines the order, and no later pair is compared. If that pair is unordered, `<`, `>`, `<=` and `>=` are all `false`. When all members compare equal, `<=` and `>=` are `true`. Derived comparisons follow the same rule (§5.9).

When both operands are tuple literals, evaluate every member of the left operand from left to right, then every member of the right operand in the same order, before comparing. The comparison borrows the members without constructing tuples or copying arrays. Noncopyable members can be compared this way.

#### 3.3.4 Logical Operators

`&&` `||`:

- Both operands **must** be `bool` (checked at compile time).
- Short-circuit evaluation: `false && X` does not evaluate `X`; `true || X` does not evaluate `X`.
- Result type is `bool` (unlike JS, which returns one of the operands).
- **Narrowing inheritance (§2.13 N-5)**: in `e1 && e2`, `e2` is analyzed under the true fact of `e1`; in `e1 || e2`, `e2` is analyzed under the false fact of `e1`. Since `T?` cannot be used directly as a condition, `a != null && a.f` and `a == null || a.f` are the standard forms for nullable values.

#### 3.3.5 Null Coalescing `??`

<!-- xr-source:example expr-null-coalesce -->
```xray @id=expr-null-coalesce @check
var nullable_expr: i64? = null
var default_value = 5
var v = nullable_expr ?? default_value
```
<!-- /xr-source -->

- Returns `default_value` when `nullable_expr` is `null`; otherwise returns `nullable_expr` itself.
- **Short-circuit**: `default_value` is evaluated only when the left side is null.
- Type inference: if `nullable_expr: T?` and `default_value: T`, the result type is `T` (non-null).
- Applies only to nullable types; using `??` on a non-null `T` is a compile warning/error.

### 3.4 Assignment and Compound Assignment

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

**Semantics**:
- **A1 (an assignment is a statement)** An assignment or compound assignment stores once and gives no value; parentheses do not make it an expression. It may stand by itself, be the initializer or the step of a `for`, or be the body of a `match` arm when the value of that `match` is not used. Every other position is a compile error (`E0207`): the chain `a = b = c`, the initial value `var n = (a += 3)`, `return (a = b)`, the condition `if (ok = true)`, the argument `f((n = 1))`, the returned expression of a closure `(x) => n = x`, and an arm that has to give the value of its `match`. Two names take one value in two statements: `b = make()`, then `a = b`.
- **A2 (order of the store)** An Array assignment saves a logical copy. All fallible ownership acquisition precedes the store commit; the replaced value is released afterwards. Failure does not undo earlier right-hand side effects.
- `x op= y` is equivalent to `x = x op y`, but each subexpression of `x` is evaluated exactly once (important: `obj.f += 1` does not call `f`'s getter twice, and `mk().f += 1` calls `mk()` once). For the full ordering see §3.0 E6.
- **An element as the target of a compound assignment**: `a[i] op= v` and `m[k] op= v` evaluate the container expression and the index once each, then read the element, then evaluate `v`. An index out of range or a missing key panics at the read, before `v` is evaluated; `m[k] += 1` does not create a missing key. The write is that of `a[i] = r`: it applies to the binding's **current value** and checks the bounds again. The result must have exactly the element type, without implicit narrowing; a nullable element must first be known not to be null. The same rule covers the elements of an `Array`, a `Map`, a fixed array and a `MutSlice`. Tuple elements are immutable (`E0373`), and neither an element of a read-only `Slice` nor a byte of a string can be the target.
- Cannot assign to a `const` (compile error `E0353`).
- Flat Tuple destructuring assignment is a statement, for example `(a, b) = (b, a)`. Every non-`_` target must be an initialized, writable, distinct identifier; no new name is declared. Evaluate the RHS once; it must have the exact Tuple arity and each stored field must have exactly its target binding type. Project all fields before any target write, then store through ordinary assignment in source target order. `_` receives and discards its field without creating a binding. Ordinary value ownership and release rules apply; no additional runtime transaction rollback is promised across the stores.
- This assignment subset rejects Array, object, rest, nested and member/index targets. Ordinary single-target member/index assignment is unchanged. Keep the trailing comma for a singleton target, for example `(a,) = (1,)`.


**Special cases**:
- An ordinary read parameter permits reading a value and saving a copyable one; one with a container in it is saved with `copy` (§2.14.3). It does not permit modifying that value through the parameter. A class reference may still invoke methods that change the referenced identity. `ref` grants exclusive writable access to a place; a declared `move` parameter transfers ownership of a noncopyable resource.
- Array/Map elements: `a[i] = v` calls the built-in setter; user types cannot define indexing.

### 3.5 Ternary `? :`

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

- **Right-associative**: `a ? b : c ? d : e` = `a ? b : (c ? d : e)`.
- The condition must be `bool`. The condition is evaluated once and only the selected branch executes; both branches are statically checked, including branches skipped by a constant condition.
- The two branches share a unified type (taken as the common supertype or a union). Without outer context, same-signedness integer branches are typed independently and then use the wider type, converting only on the selected path. Direct branch literals independently default to i64.
- **Narrowing (§2.13 N-7)**: the true fact of the condition applies to the then arm and the false fact to the else arm, exactly as in `if` — `a != null ? len(a) : 0` is legal.

### 3.6 Null Coalescing `??` and Optional Chaining `?.` / `?[`

See §3.3.5 (`??`) and below (`?.` / `?[`).

#### Optional chaining `?.` / `?[`

<!-- xr-source:grammar 004-3-expressions-grammar-05 -->
```ebnf
OptionalChain ::= Primary ('?.' Identifier | '?.' '(' ArgList? ')' | '?[' Expression ']')+
```
<!-- /xr-source -->

<!-- xr-source:example expr-optional-chain -->
```xray @id=expr-optional-chain @check
struct Address { street: string }
struct User { address: Address }

fn read(user: User?, arr: Array<i64>?, callback: (fn(i64) -> i64)?) {
    var address = user?.address     // optional property access
    var item = arr?[0]              // optional index
    var value = callback?.(1)       // optional function call
    var road = user?.address.street // whole-chain short-circuit: null when user is null
}
```
<!-- /xr-source -->

**Semantics**:
- If the LHS of `?.` or `?[` is `null`, the **entire postfix chain** short-circuits to `null`; every later `.` / `[` / `(` in the chain is skipped.
- `?.` is for property access, method calls, and function calls: `obj?.prop`, `obj?.method()`, `func?.(args)`.
- `?[` is for index access: `arr?[0]`. Symmetric with regular indexing `arr[0]` — just add `?` before `[`.
- `func?.(args)` does not evaluate its arguments when the function value is `null`; it returns `null` directly.
- **Whole-chain short-circuit**: `a?.b.c.d` means "`null` when `a` is `null`, otherwise evaluate `a.b.c.d`". Every `?.` is a short-circuit point; a `.` after a short-circuit point needs no `?` and does **not** raise `E0379`, because it is evaluated only when the prefix is non-null.
- When a link itself yields a nullable value (`b: T?` in `a?.b`), continuing with `.` on that value still requires `?.`: the short-circuit covers a null LHS of `?.`, not a null result on its RHS.
- Result type: the type of the whole chain plus `?` (already-nullable types remain unchanged). §2.13 N-13.

### 3.7 Force Unwrap `!`

> Full error-handling semantics are in §8. This section only lists the expression syntax and brief semantics.

#### Force unwrap `expr!`

<!-- xr-source:example 004-3-expressions-example-008 -->
```xray @check
var nullable_int: i64? = 42
var v: i64 = nullable_int!      // panics with E0413 when null
```
<!-- /xr-source -->

Legal only when `expr` is known to be a nullable type (`T?`) at compile time; using `!` on a non-null `T` is a compile error.

When `expr` is a place, `expr!` is a place too: the value inside the nullable one. It can be changed there and lent as a `ref` argument. The check for `null` happens when the place is changed, after indices and the other arguments are evaluated, like the bounds check of an index. A narrowed name needs no `!`:

<!-- xr-source:example force-unwrap-place -->
```xray @id=force-unwrap-place @run
fn extend(target: ref Array<i64>) { target.push(3) }

fn edit() {
    var items: Array<i64>? = [1]
    items!.push(2)              // appends in place
    extend(ref items!)          // lends the array, not the nullable binding
    if (items != null) {
        items[0] = 9            // no `!` after narrowing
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

#### `is` runtime type check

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
        // v is narrowed to User in this branch
        print(v.name)
    }
}
```
<!-- /xr-source -->

- Result type: `bool`.
- **Type guard**: when `v` is a simple binding, the analyzer narrows it to its intersection with `T` in the true branch and removes that intersection in the false branch, per §2.13 N-4 / N-6.
- Applies to unions, nullable values, class hierarchies, and runtime category checks on `JSON.Value`.
- **Fixed-width numeric types**: a dynamically erased value keeps only its i64 or f64 family, not its width, so `v is i32` asks whether the value is exactly representable in `i32` — the only form the erased value can answer. `is i64` / `is f64` hold for the whole family. `v as T?` uses the same predicate and yields `null` when it does not hold.

#### `as` type cast

<!-- xr-source:grammar 004-3-expressions-grammar-07 -->
```ebnf
AsExpr ::= UnaryExpr 'as' Type
        |  UnaryExpr 'as' Type '?'
```
<!-- /xr-source -->

<!-- xr-source:example 004-3-expressions-example-010 -->
```xray @pending
fn cast(v: JSON.Value) {
    var n = v as i64           // throws TypeError on failure
    var m = v as i64?          // returns null on failure (the "as nullable" safe form)
}
```
<!-- /xr-source -->

| Form | Failure behavior | Use case |
|--|--|--|
| `expr as T` | a float outside the range of the integer panics with `E0422`; no other conversion fails | between number types, and from a number, a `bool` or a `rune` to `string` |
| `expr as T?` | returns `null` | reads a `JSON.Value` as a number, a `bool` or a `string` |

**Supported conversions**:
- Between numeric types: integer-to-integer reduces modulo the target width and is interpreted with the target signedness; integer-to-f64 and `f64 → f32` use IEEE-754 round-to-nearest, ties-to-even; f64-to-integer truncates toward zero and panics with `E0422` for NaN, infinity, or an out-of-range value. Numeric conversion uses only `expr as T`, never the nullable form.
- `JSON.Value →` scalar type, only as `expr as T?` (runtime category check); use `JSON.decode<T>` for composites.

Any other conversion is the compile error `E0352`. To take a member out of a union, write an `is` check or a `match`: they narrow the type in the branch where it holds. A value of a parent class does not convert to its child.

### 3.9 Range `..` / `..=` and Spread `...`

#### Range `a..b` / `a..=b`

<!-- xr-source:grammar 004-3-expressions-grammar-08 -->
```ebnf
RangeExpr   ::= ShiftExpr (('..' | '..=') ShiftExpr)?
```
<!-- /xr-source -->

<!-- xr-source:example expr-range -->
```xray @id=expr-range @check
var halfOpen = 0..10   // left-closed right-open (includes 0, excludes 10)
var closed = 0..=10    // closed interval (includes both 0 and 10)
var r = 1..100
var n = 10
for (i in 0..n) { print(i) }
for (i in 0..=n) { print(i) }
for (i in 0..n+1) { print(i) }   // endpoint binds first: 0..(n+1)
```
<!-- /xr-source -->

- **The type is `Range<T>`, and the ends decide `T`**, which is one of the eight fixed-width integers:
  - Two ends of the same type give that type. When one end consists of literals only, it takes the type of the other: with a `u8` named `n`, `0..n` is a `Range<u8>`.
  - Two signed ends, or two unsigned ones, of different widths give the wider type.
  - When both ends consist of literals only, the range is the `Range<T>` that its place asks for, and otherwise a `Range<i64>`.
  - Where the place asks for a `Range<T>`, each end is checked against `T` by itself and can widen like any other integer.
  - A signed end with an unsigned one, or an end that is a floating-point number, is refused with `E0324`; convert one of them with `as`.
- A range that exists does not change its type: a `Range<i32>` is no `Range<i64>`.
- The variable of a `for-in`, `start`, `end`, the argument of `contains` and the elements of `toArray()` have the type `T`; `len(range)` and `count()` are `i64`.
- `range[i]` is the value number `i` from the start and has the type `T`. `i` is an `i64` with `0 <= i < len(range)`, and any other index panics (`E0430`).
- **Precedence (see §3.1)**: `..` / `..=` bind looser than every arithmetic operator (`* / % + - << >>`), so endpoints group first — `0..n+1` is `0..(n+1)` and `1..2*3` is `1..(2*3)`; they bind tighter than comparison and logical operators, so `0..n == 0..m` is `(0..n) == (0..m)`.
- **Non-associative**: ranges do not chain; `a..b..c` is a syntax error. Parenthesize an endpoint if a nested range is intended.
- `a..b` is the half-open interval `[a, b)`: `a` is included, `b` is not.
- `a..=b` is the inclusive interval `[a, b]`: both endpoints are included. The end can be the largest number of `T`, and no iteration steps past it: `0..=255` as a `Range<u8>` has exactly 256 numbers.
- `for-in`, `Range.contains`, `len(range)`, `Range.toArray()`, and range patterns in `match` all use the corresponding endpoint semantics.
- Primary uses: `for-in` loops, range checks in pattern matching.

#### Spread `...`

Allowed in the following positions only:
- **Rest parameter declaration of a function or method**: `fn f(...args: i64)`, or `f(...args: i64)` for a method
- **Function call spread**: `f(...args)` accepts a Tuple with statically known arity. An authentic rest call also permits one final `Array<T>` spread, as below.
- For static Tuple call spread, evaluate and retain each source tuple once in written order, then place its fields at the declaration's logical parameter positions. This is not runtime varargs. The original call declaration checks expanded total arity, ordinary generic inference, contextual conversions and trailing defaults; defaults execute after every explicit argument. An empty tuple/Unit spread contributes zero arguments while retaining evaluation effects. Expanded fields are ordinary READ values: they cannot replace `ref` arguments or acquire borrowing permission from a storage representation. Separately written `ref` arguments still require authentic named places, and the call's borrow starts after every argument has completed. Suspension and errors follow ordinary call rules without reevaluating retained spreads or rolling back prior effects.
- A dynamic Array spread fills only an authentic rest tail, never fixed parameters, an ordinary trailing Array parameter or a fixed-arity call. Permit at most one, as the final argument, after any ordinary rest arguments. Its source must be the exact `Array<T>`, without Slice, MutSlice or a whole `Array<U>` conversion. The source is borrowed from its evaluation until the rest array is complete (§3.0 E2). Static Tuple fields use positional conversions, rest elements use T, and only a complete owned Array is published. Ordinary allocation, suspension, errors and failed cleanup apply without reevaluation or rollback of completed effects.
- Native Array methods with value operands follow the same spread and conversion rules. Evaluate the receiver before its arguments. A query borrows the receiver from its evaluation on, and the arguments may not change it (§3.0 E2). A mutation first binds an authentic writable place, then uses that root's current value after the arguments complete, so the arguments may rebind it. Spread grants no additional write permission, and each `concat` operand still requires the same exact `Array<T>`.
- **Tuple literal spread**: `(head, ...tail)`; the spread source must be a tuple whose arity is statically known.
- Evaluate a tuple spread once at its written position and append its statically ordered fields. Ordinary entries and expanded fields use the existing contextual type checks and conversions at their result positions. Nested tuple literal spreads may consume the corresponding outer positional context; runtime values never determine arity. Spreading `()` contributes zero fields while retaining its evaluation effects; an ordinary `()` entry still contributes one Unit field. The expanded total arity must exactly match an expected tuple; zero fields produce Unit, while one field remains a unary tuple. Ordinary value copying, class/synchronization identity, suspension, errors and failed cleanup apply without publishing a partial result or rolling back prior effects. An unconstrained generic cannot assume it is a tuple from a later instantiation.
- **Array literal spread**: `[...a, x, ...b]`; the spread source must be an array. The result is a new array built by runtime concatenation (O(n)).
- Array spread uses the exact element-type contract of ordinary `Array<T>` concatenation. Under an expected `Array<T>`, a spread source must be that same `Array<T>`; ordinary elements use the existing `T` context, without an implicit conversion of a whole `Array<U>`. Without an expected type, existing literal inference determines `T`. Evaluate every ordinary element and spread source once at its written position, then construct the result. An ordinary element is a value of its own, which later rebinding or mutation does not affect. A spread source is borrowed until the result is complete, and later elements may not change it (`E0382`, §3.0 E2). Suspension, errors and failed cleanup use ordinary call and ownership rules; failure publishes no partial result and does not roll back completed effects. Inputs and the result can be modified independently, nested values copy by value, and class/synchronization identities copy references only. Source array capacity is not preserved by contract.
- **Map spread**: `{...base, "x": 1}` overwrites in written order. **Struct spread**: `T{...src, field: value}` checks a fixed nominal target and gives explicit fields priority. See §3.10.

<!-- xr-source:example expr-spread-collections -->
```xray @id=expr-spread-collections @check
var a = [1, 2]
var b = [3, 4]
var nums = [...a, 99, ...b]            // [1, 2, 99, 3, 4]

var base = {"x": 1, "y": 2}
var point = {...base, "y": 20, "z": 3}   // { x: 1, y: 20, z: 3 }
```
<!-- /xr-source -->

### 3.10 Literal Construction

An expression-leading `{` begins a Map literal. A statement-leading brace or a brace immediately after `=>` begins a block; return a Map directly with `x => ({"key": x})`. A struct literal requires its type-name prefix, and field names are not evaluated as variables. Hash-prefixed Map/Set literals, anonymous structural objects, and field shorthand are not syntax.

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
```xray @id=expr-array-lit @check
var a = [1, 2, 3]
var emptyArray: Array<i64> = []
var mixed: Array<i64 | string> = [1, "hello"]
```
<!-- /xr-source -->

<!-- xr-source:example expr-map-lit -->
```xray @id=expr-map-lit @check
const KEY = "name"
var m = {KEY: 1, "age": 2}
var empty: Map<string, i64> = {}
var defaults = {"timeout": 30, "retries": 3}
var config = {...defaults, "retries": 5}
```
<!-- /xr-source -->

<!-- xr-source:example expr-set-lit -->
```xray @id=expr-set-lit @check
var s = Set([1, 2, 3])
var emptySet = Set<i64>()
```
<!-- /xr-source -->

<!-- xr-source:example expr-struct-lit -->
```xray @id=expr-struct-lit @check
struct Point { x: i64; y: i64 }
var p = Point{x: 1, y: 2}
var moved = Point{...p, x: 10}
```
<!-- /xr-source -->

#### Keys, Context, and Duplicates

- Every Map key is an expression. Evaluate each key before its value, and all entries and spread sources once in written order. A bare identifier reads its binding. An undefined bare key receives a note suggesting a quoted string key such as `"name"`.
- Empty Arrays, Maps, and Set construction without type arguments require an expected type. Without context, Array elements need one type, and Map keys and values each need one type; inference does not silently form unions. Existing contextual conversions apply, including scalar widening into JSON.Value in a JSON.Object literal.
- Two explicit keys equivalent under existing key equivalence are duplicates. Syntactic compile-time keys include string, integer, rune and bool literals, payload-free enum variants, explicit `comptime` expressions, and names holding compile-time constants of the key type under §5.1.2, including integer arithmetic and constant string concatenation. Duplicates in these classes report `E0325: duplicate key "name" in Map literal`, at the later key, with `the key first appears here` at the first key.
- Other duplicates panic with E0434 during construction. The message includes the key and both explicit-entry positions, for example `duplicate key "name" in Map literal (entries at app.xr:3:12 and 3:24)`. Reuse the insertion probe's hit result without another lookup; the constructor owns provenance storage and failure cleanup.
- Map spreads overwrite in written order. Overwriting between a spread and an explicit entry is allowed. Two explicit entries must remain distinct even when a spread separates them.

#### Struct Spread

In `T{...src, field: value}`, every source must be a struct whose fields all occur in T with identical names and types. Reject classes, Maps, tuples, and sources with extra fields. Each target field comes from an explicit field or one unique source. Explicit fields override all sources regardless of position. Multiple sources for a field without an explicit override are errors. A field with neither an explicit value nor a source follows the existing declaration-default and nullable-field omission rules in §5.4; a required field still lacking a value is an error. Evaluate every source and explicit expression once in written order.

Spreading a noncopyable struct transfers ownership to the new struct. Even if every field is an integer, `Token{...a}` cannot duplicate a `move struct Token` (`E0397`). An owner can write `Token{...move a}` and can no longer use `a` afterwards.

This is field-by-field construction of a named target, not structural identity, width subtyping, implicit interface implementation, or struct destructuring. Existing struct field-omission rules remain unchanged.

#### Heterogeneous Literal Diagnostics

If a context-free literal cannot obtain one type, report one E0326 at the first value differing from the first value's type, with a note at the first value. For example, `Map literal values have different types: string and i64`, followed by `the first value is string; without a declared Map type, every value must be string`.

Offer repairs in order and only when applicable: a struct declaration and literal when every key is a string literal spelling a legal identifier (capitalize the binding name, or use Record without a binding); JSON.Object when all values enter JSON.Value; an explicit Map<K, A | B> when the types form a legal union. Omit inapplicable notes. Incompatible keys use `Map literal keys have different types: ...` with only a declared Map<K, V> repair. Arrays use `Array literal elements have different types: ...`, suggesting a tuple for a fixed element count and an explicit Array<A | B> only for a legal union.

Array<u8> and Channel construction follow §2.4.6 and §10.5.

### 3.11 Calls / Member Access / Indexing / Slicing

#### Function call

<!-- xr-source:grammar 004-3-expressions-grammar-10 -->
```ebnf
CallExpr  ::= Primary PostfixOp* '(' ArgList? ')'
ArgList ::= CallArg (',' CallArg)* ','?
CallArg ::= NamedCallArg | PositionalCallArg | '...' Expression | '_'
```
<!-- /xr-source -->

A call may use `f(a, name: value)`. Positional arguments precede named arguments. Names come from the directly called named function, method, or constructor declaration. Unknown names, duplicate bindings (including a parameter already supplied positionally), and positional arguments after named arguments are E0327. Rest arguments are positional only. Function values have no parameter names, including const aliases of named functions.

Evaluate the receiver or callee first, every explicit argument once in written order, and omitted defaults afterwards in declaration order. Binding does not reorder evaluation. Expected types and generic inference use the mapped formal position. Place `ref` / `move` before the value, as in `swap(left: ref a, right: ref b)`; existing place, lifetime and mode permissions remain. Parameter names are exported API and retain their declaration spelling across modules.

Static tuple spread and a real rest parameter's final Array spread follow §3.9. Spreading grants no named rest form and does not relax the final-position rule for dynamic Array spread. Missing required parameters remain errors; only declared defaults permit omission.

#### Member access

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

- Field access: compile-time check that the type has the field.
- Method call: resolved to invoke (with IC cache optimization).
- Module member: `module.export_name`.
- Enum member: `Color.Red`.

#### Index access

<!-- xr-source:grammar 004-3-expressions-grammar-12 -->
```ebnf
IndexAccess ::= Primary '[' Expression ']'
```
<!-- /xr-source -->

<!-- xr-source:example expr-index-access -->
```xray @id=expr-index-access @check
fn read(text: string, i: i64) {
    var arr = [1, 2, 3]
    var map = {"key": 1}
    var first = arr[0]
    arr[0] = 10
    var value = map["key"]
    var bytes: Slice<u8> = text.bytes()
    var byte = bytes[i]     // explicit byte-view index
}
```
<!-- /xr-source -->

- An `Array<T>` index has type `i64`, with valid range `0 <= i < len(array)`. Reading produces a logical copy of T. Writing requires a writable place and checks/converts the right-hand value against T. Negative indices and indices equal to the length enter the `E0430` panic channel, not a business throw.
- Index assignment follows E5: evaluate the root place and index once, then finish the right-hand side. Only then establish exclusive access, check bounds against the binding's current array, detach shared storage and commit. If the RHS rebinds the root, the new array is written; the old length cannot cause an early rejection. A raw element address cannot survive right-hand evaluation. Failure preserves the pre-commit array and other logical copies; earlier RHS effects, including rebinding, remain. A read borrows the array from the evaluation of the receiver until the element is taken (§3.0 E2).
- `Map` indexing: key type; missing key → `E0431`.
- Integer indexing a `string` is a compile error; use `runes().nth(i)` or `bytes()[i]` to select the unit explicitly.
- User types: cannot define indexing; element access is provided through methods.

<!-- xr-source:example array-read-borrows-its-array -->
```xray @id=array-read-borrows-its-array @error=E0382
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
```xray @id=array-write-current-binding @run
var a: Array<string> = ["old"]
fn index() -> i64 { print("index"); return 1 }
fn replacement() -> string {
    print("rhs")
    a = ["new0", "new1"]
    return "stored"
}
a[index()] = replacement()
print(a[1])                 // Prints index, rhs, then stored; no old-length rejection
```
```output
index
rhs
stored
```
<!-- /xr-source -->

<!-- xr-source:example array-write-current-binding-bounds -->
```xray @id=array-write-current-binding-bounds @check
var a: Array<string> = ["old0", "old1"]
fn shrink() -> string { print("rhs"); a = ["new"]; return "stored" }
a[1] = shrink()             // Prints rhs, then E0430 panic; rebinding to ["new"] remains
```
<!-- /xr-source -->

<!-- xr-source:example array-read-parameter-mutation-rejected -->
```xray @id=array-read-parameter-mutation-rejected @error=E0353
fn invalid(values: Array<string>) {
    values.push("x")       // error: a read parameter is not a writable receiver
}
```
<!-- /xr-source -->

#### Slice

<!-- xr-source:grammar 004-3-expressions-grammar-13 -->
```ebnf
Slice ::= Primary '[' Expression? ':' Expression? ']'
```
<!-- /xr-source -->

<!-- xr-source:example expr-slice -->
```xray @id=expr-slice @check
var arr = [10, 20, 30, 40, 50]
var middle: Slice<i64> = arr[1:4]  // elements [1, 4)
var head: Slice<i64> = arr[:3]     // first 3
var tail: Slice<i64> = arr[2:]     // from index 2 to the end
var whole: Slice<i64> = arr[:]     // full-length view (not a copy)
```
<!-- /xr-source -->

- Half-open interval `[start, end)`.
- Array slicing supports negative indices: a negative index is converted using `len(array) + index` and then clamped to the valid range. Omitted start is 0 and omitted end is the source length; both endpoints clamp to `[0, len]`, and start greater than end produces an empty result. An ordinary borrow selects the source position, evaluates start and end once in order, then borrows that position's current value. A `copy` range borrows the source from its evaluation on and then evaluates the bounds in the same order; the bounds may not change the source (`E0382`, §3.0 E2). This normalization is specific to Array and does not extend the existing subrange behavior of borrowed views.
- Strings do not support the slice operator; use strict rune-ordinal `s.slice(start, end)`.
- A slice targeting `Slice<T>` is a **shared read-only borrowed view**; no elements are copied. Neither writing through it nor mutating its owner is allowed while it is live. A writable view requires the explicitly admitted exclusive `MutSlice<T>` borrow in §2.4.2; a `Slice<T>` never silently gains write permission. Every form, including `arr[:]`, is a view rather than a logical copy. Use `copy arr[1:4]` when you need independent data.
- A slice expression is a borrow: while the view is live the owner is constrained by the borrow rules in §2.4.2, and the view itself must not escape the owner's scope. See §2.4.2 for the full rules.

### 3.12 Anonymous Functions and Lambdas

Xray has only two anonymous-function concepts: **arrow lambdas** and **fn lambdas**. A single unannotated read parameter may omit parentheses, so `x => expr` and `(x) => expr` are two parenthesizations of one concept, not two function kinds. Both compile to the same `AST_FUNCTION_EXPR` node; they differ in the signature information that source code may carry.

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
```xray @id=expr-lambda-forms @check
// ── Arrow lambda: each parameter may be annotated or inferred independently ──
var doubled = [1, 2, 3].map(x => x * 2)
var add: fn(i64, i64) -> i64 = (x: i64, y) => x + y

// Expression bodies return implicitly
var calculate = (x: i64) => x * 2

// ── fn lambda: explicit return type, generics, or a full parameter contract ──
var inc = fn(x: i64) -> i64 {
    var y = x + 1
    return y
}
```
<!-- /xr-source -->

<!-- xr-source:example expr-lambda-ref -->
```xray @check
// ref only grants a writable loan
var doubleInPlace = (x: ref i64) => { x = x * 2 }
```
<!-- /xr-source -->

<!-- xr-source:example expr-lambda-generic -->
```xray @pending
var identity = fn<T>(x: move T) -> T { return x }     // generic fn lambda
```
<!-- /xr-source -->

**Selection rule**:

| Concept | Syntax | Capability and selection rule |
|---------|--------|-------------------------------|
| Arrow lambda | `x => expr` / `(x: T, y) => expr` / `(x: ref T) => { ... }` | Parameters may be annotated independently; the return type is always inferred; expression bodies return implicitly and block bodies explicitly |
| fn lambda | `fn(x: T) -> R { ... }` / `fn<T>(...) { ... }` | Use for an explicit return type, generics, or a full declaration-style signature |

**Key rules**:
- `->` introduces only a type. `=>` introduces an expression or block and associates to the right: `x => y => x + y` returns a lambda. Its body extends to the end of the containing expression. A `{` immediately after `=>` always opens a block; parenthesize a literal expression to return it. A type arrow in value position or value arrow in type position is rejected at that arrow with a replacement hint.
- Arrow parameter annotations are independent, so `(x: i64, y) => ...` is valid. Each unannotated parameter is inferred from binding types, callee signatures, container element types, and body constraints. Failed inference raises `E0365`; annotate that parameter or its binding, provide call-site context, or use a fully explicit `fn` signature.
- Parameter modes use the shared postfix annotation syntax: `x: ref T` and `x: move T`. `(ref x) => ...`, default parameters, and rest parameters are not arrow syntax; defaults and rest parameters belong to the declarations of named functions and methods.
- An arrow lambda has no return-type position. Both `(x: T): R => ...` and `(x: T) => R { ... }` are errors; an explicit return type requires `fn(x: T) -> R { ... }`.
- `=> expr` implicitly returns the expression value. `=> { ... }` supports multiple statements; value returns require `return value`, normal fallthrough returns `()`, and a final expression has no special implicit-return semantics.
- `ref` means that the caller supplies a writable loan; it does not mean automatic writeback. `(x: ref i64) => x * 2` only reads and returns a product, leaving the caller unchanged. `(x: ref i64) => { x = x * 2 }` mutates the caller in place and returns `()`. To mutate and return, assign in a block and then write `return x`.
- Tooling may emit a non-mandatory hint when an anonymous-function parameter is explicitly written as `ref` and complete effect analysis proves it is never mutated. The hint is suppressed when an expected callable contract requires `ref`, the mode was inferred, or effect analysis is incomplete; it never changes type checking or runtime semantics.
- Captures follow §7.4. `go` arguments and captures must satisfy Sendable, and closures cannot capture outer `var` bindings. Copyable values preserve logical copies and identity types retain identity. Loan and synchronization rules continue to apply, with current qualification in §17.

### 3.13 `match` Expression

<!-- xr-source:grammar 004-3-expressions-grammar-15 -->
```ebnf
MatchExpr ::= 'match' '(' Expression ')' '{' MatchArm (',' MatchArm)* ','? '}'
MatchArm  ::= Pattern ('if' '(' Expression ')')? '=>' (Expression | Block | Assignment)
// An Assignment is an arm only of a match whose value is not used.
```
<!-- /xr-source -->

<!-- xr-source:example expr-match -->
```xray @id=expr-match @fragment
var result = match (x) {
    1 => "one",
    2, 3, 4 => "few",                 // multi-value
    10..20 => "teen",                 // range
    n if (n > 100) => "big",          // guard
    Color.Red => "red",               // enum
    is User => "a user",              // type pattern
    _ => "default",                    // wildcard
}
```
<!-- /xr-source -->

**Semantics**:
- The parentheses around the scrutinee belong to `match` itself, as with `if (...)` and `while (...)`. They hold one expression, so a tuple keeps its own: `match ((a, b))`.
- Matches top-down, taking the first successful arm.
- All arm expressions must yield the same type (or a union). When the value of the `match` is not used, its arms give no value, and an arm body may also be an assignment (§3.4 A1).
- **Exhaustiveness**: when the scrutinee is an enum, a `bool`, a union, or a tuple whose elements are all closed types, the arms must cover every value, or compilation fails with `E0371`. Other types are not checked, and a value without an arm at runtime causes a fatal panic (`E0442`). See §6.10.
- Once unguarded patterns cover all possible values, no further arm is allowed. The sole exception is a final unguarded `_` on its own after explicit variant patterns alone cover a named enum. This arm still undergoes name resolution, type, ownership and effect checks. If variants are added later, values unmatched by earlier arms reach this arm.
- For pattern details see [§6](#6-patterns).

### 3.14 Construction expressions

<!-- xr-source:grammar 004-3-expressions-grammar-16 -->
```ebnf
ConstructExpr ::= Identifier TypeArgs? '(' ArgList? ')'
```
<!-- /xr-source -->

Construction has the same form as a function call: `TypeName(args)`. `new` is reserved and does not form an expression.

<!-- xr-source:example expr-new -->
```xray @id=expr-new @check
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

**Used for**:
- Class and struct instantiation (`TypeName(args)`).
- Constructing built-in container types (`Array` / `Map` / `Set` / `Channel` / `Array<u8>`, etc.; also `TypeName(args)`).
- Disambiguation is by symbol kind in the analyzer: type names construct, function names call (naming convention: types capitalized, functions lowercase).

**Relation to literals**:
<!-- xr-source:example expr-literal-constructor-relation -->
```xray @id=expr-literal-constructor-relation @check
struct Point { x: i64; y: i64 }
var a = [1, 2, 3]              // equivalent to Array<i64>() + push
var m: Map<string, i64> = {}    // an empty Map requires a type context
var p = Point{x: 1, y: 2}      // struct literal
```
<!-- /xr-source -->

### 3.15 String Interpolation

See §1.6.5. In brief:

<!-- xr-source:example expr-string-interpolation -->
```xray @id=expr-string-interpolation @check
struct User { age: i64 }

var name = "Ada"
var user = User{age: 36}
var greeting = "Hello, ${name}! Age: ${user.age + 1}"
```
<!-- /xr-source -->

- `${...}` accepts any expression (calls, object access, arithmetic).
- Embedded string literals inside `${...}` may use the same quote as the outer template; the lexer matches expression braces by depth and skips nested strings / raw strings / rune literals.
- The expression type must support interpolation's text conversion. In a simple `const` initializer, a template with established constant values and built-in conversions produces its complete string during compilation (§5.1.2).

### 3.16 `yield` Statement

<!-- xr-source:example expr-yield -->
```xray @id=expr-yield @check
fn countTo(n: i64) -> Iterator<i64> {
    for (i in 1..=n) {
        yield i             // the generator produces a value and suspends
    }
}
```
<!-- /xr-source -->

`yield expr` is only valid inside a generator function declared to return `Iterator<T>`. Calling a generator function does not immediately execute its body; it returns a lazy `Iterator<T>` (protocol in §5.3.5). `for-in` pulls through `hasNext()` / `next()`, and each `yield expr` produces one `T` before suspending until the next pull.

An `Iterator` keeps the values that the body uses until it ends itself: it has its own value of each parameter and of each `const` that the body uses, and shares each `var` that the body uses with the function around it. What the names outside do with their values later does not concern it. Three limits follow:

- A value that cannot be copied, one of a `move struct` or of a type parameter without the `Copyable` constraint, goes to a generator through a `move` parameter; a borrowed parameter, `this` and a capture report `E0383`.
- If the function around it gives a `var` away with `move`, a generator cannot use that variable and reports `E0382`.
- The next turn changes a variable that the head of `for (init; cond; step)` declares, so a generator cannot use it and reports `E0341`.

Cooperative CPU yielding uses `Task.yieldNow()` (see §10.10); bare `yield` is not an expression.

#### 3.16.1 Production and scheduling suspension

yield expr delivers one owned element and parks the producer; yield () delivers a real Unit element rather than EOS. Task.yieldNow() produces no element and returns the current task to the scheduler queue. Neither keeps a suspended call on the host C stack.

hasNext() may advance the producer to a yield, terminal outcome or actual external wait. Repeated hasNext() preserves a cache without advancing again. next() transfers one element owner and reports E0432 on exhaustion (§5.3.5). Whether consumption can suspend follows the producer that reaches it. Creating a lazy Iterator neither executes production nor immediately inherits its throw.

#### 3.16.2 Generator waits and one consumer

A producer owns an independent frame driven by its original Instance executor. Actual I/O or Timer waits suspend the current consumption; temporary absence of an element never means EOS. One Iterator admits one driver at a time. Reentry, self-driving, second drivers and cancellation arbitration authenticate the actual owner, activation, generation and one-shot wake; backends are never recursively driven.

See §17.39 for implemented Source types, operations, borrowed-environment and platform limits. This grants no implementation claim for unadmitted await/select/Channel or parallel platform paths.

#### 3.16.3 Early abandonment and registered cleanup

Early exit or dropping an Iterator never resumes the producer's ordinary remaining body, but must close it and run every registered, unfinished cleanup exactly once. Consumer cancellation and producer failure use the same exit driver. Final external drop only publishes a close request; the original executor drains it iteratively. Instance close drains before code retirement, and drop callbacks never recursively execute a backend.

Other Iterators that an abandoned producer lets go of while it closes, whether a `for` drives them or a variable holds them, close after all of its cleanups have finished, in the order in which it let go of them. Each is followed by those that it lets go of itself, before the next one. Their cleanups read the Context values in force where the Iterator was let go of. When a producer itself reaches the exit of a loop, the Iterator that the loop drives still closes there.

<!-- xr-source:example generator-abandoned-order -->
```xray @id=generator-abandoned-order @run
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

Generators allow defer with ordinary registration, exit order and the prohibition on asynchronous cleanup. An unstarted producer has registered nothing, so close must not invent defer execution. Physical memory release does not prove language cleanup. Iterator adds no Source close() method; lifecycle and cancellation drive internal close.
<!-- /xr-spec:en -->
