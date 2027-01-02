---
id: spec.2_type_system
order: 003
---

<!-- xr-spec:cn -->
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
```xray @id=types-explicit-conditions @check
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
```xray @id=types-array @check
var a: Array<i64> = [1, 2, 3]
var b = a                        // b 是逻辑副本
b[0] = 9                         // a[0] 仍为 1
var c: Array<string> = []         // 显式空数组
```
<!-- /xr-source -->

`T` 必须在编译期确定，且可复制、可保存；借用视图和不可复制资源不能作为普通 Array 元素。空 `[]` 需要类型上下文，无上下文时是编译错误：`Empty array '[]' requires a type annotation`。非 nullable Array 必须显式初始化，不从未初始化存储推定为空数组。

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
```xray @id=types-slice @run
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
```xray @id=types-returned-view @run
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
```xray @id=types-map @check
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
```xray @id=types-set @check
var s: Set<i64> = Set([1, 2, 3])
var empty = Set<i64>()
```
<!-- /xr-source -->

#### 2.4.5 `Sender<T>` / `Receiver<T>`

协程间通信的发送端和接收端见 §10.5。端点使用稳定 `const` 绑定；其同步内部可变能力来自受审计 registry（见 §10.5）。

<!-- xr-source:example types-channel -->
```xray @id=types-channel @check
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
```xray @id=types-json-object @check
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
```xray @id=types-range @run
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
```xray @id=types-nullable @error=E0352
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
```xray @id=types-union-basic @check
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
- `match (v) { is A => …, is B => … }` 按变体分派；缺少成员时按 Task334 的穷尽规则报错。窄化后的绑定类型就是该成员类型。

具名 enum 保留显式构造；自动包装规则不扩展到具名 enum。

### 2.7 元组类型

xray 的元组**是头等公民**——可以作为任意值出现、作为字段保存、嵌套。

<!-- xr-source:example types-tuple -->
```xray @id=types-tuple @check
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
```xray @id=types-alias @check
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
```xray @id=types-nonescaping-parameters @check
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
```xray @id=types-nullable-callback @run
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
```xray @id=types-inference @check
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
```xray @id=types-cast @pending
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
```xray @id=narrowing-extract-binding @check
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
```xray @id=narrowing-short-circuit @check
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
```xray @id=narrowing-early-return @check
fn nameLen(s: string?) -> i64 {
    if (s == null) { return 0 }
    return len(s)                 // 此处 s 已收窄为 string
}
```
<!-- /xr-source -->

**N-9（合流）** 合流点的类型是各前驱路径类型的并集；不可达前驱贡献 `Never` 并被并集吸收。

**N-10（循环）** 循环头的类型是入口边与所有回边的并集。回边上若存在对该绑定的赋值，则该回边贡献被赋值表达式的类型；若一条回边回到循环头时**没有**经过任何赋值，则绑定的值未变，该回边不向并集贡献任何类型。因此循环体内对该绑定的赋值会使下一轮迭代的条件收窄按合流后的类型重新计算，而循环前建立的收窄在循环体不写该绑定时保持有效：

<!-- xr-source:example narrowing-loop -->
```xray @id=narrowing-loop @check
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
```xray @id=narrowing-invalidation @check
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

初始化与消费状态是控制流事实，权限来自绑定和声明，借用保护具体 place 及必要路径；这些证明不能互相代替。缺少真实所需证明必须拒绝，但 Array backing 是否唯一不是普通赋值、保存副本、返回或修改的语言准入条件。非 nullable Array 仍须显式初始化（§5.1.1）。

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
```xray @id=types-lent-container @error=E0383
fn sorted(xs: Array<i64>) -> Array<i64> {
    var result = xs             // error: xs 是借来的，写 copy xs
    result.sort()
    return result
}

print(sorted([2, 1]))
```
<!-- /xr-source -->

<!-- xr-source:example types-lent-container-kept -->
```xray @id=types-lent-container-kept @run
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
```xray @id=types-large-value @error=E0330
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
```xray @id=types-large-value-kept @run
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
```xray @id=types-field-lent-to-callback @error=E0382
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

字段仍须满足普通存储、初始化和可复制性要求。视图不能进入普通用户聚合；不可复制字段或载荷要求所属 struct / enum 也不可复制，其声明族另行准入。含非 nullable Array 的字段不能无条件零初始化，默认构造须满足 §5 的字段规则。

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
```xray @id=types-map-set-usage @run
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
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 2. Type System

> Type-syntax and built-in identity anchors: `src/frontend/parser/xparse_type.c` and `stdlib/prelude/builtin_symbols.def`. This chapter defines language contracts; existing runtime or analyzer representations do not determine value-semantic legality. See §17 for current new XIR implementation qualification.

### 2.1 Overview

Xray is statically typed; every expression has a determined type at compile time. Core features of the type system:

1. **Type inference**: variable declarations rarely require type annotations; the analyzer infers from the initializer / context.
2. **Distinct Optional layers**: `T?` denotes the language item `Optional<T>`; every layer keeps its own presence tag without decomposing into a union with null.
3. **Union types**: `A | B | ...` (up to 6 members).
4. **Monomorphized generics**: generic definitions are specialized at build time while keeping nominal type identity.
5. **Nominal types and dynamic data**: class, struct and interface compatibility follows nominal identity, with explicit interface implementation. Structs provide fixed fields and unlabeled tuples may provide multiple returns. Maps provide dynamic keys; JSON.Value is the schema-less recursive exchange domain. Existing JSON scalar widening and explicit JSON.value composite encoding remain.
6. **Minimal type identity**: `typeOf`, `typeName`, `is`, and `as`; there is no default runtime `Reflect` module.

### 2.2 Type Categories

| Category | Examples |
|--|--|
| Primitive | `i64`, `f64`, `bool`, `string`, `rune`, `()` (Unit, no return value) |
| Sized integers | `i8`, `i16`, `i32`, `i64`, `u8`..`u64` |
| Sized floats | `f32`, `f64` |
| Containers | `Array<T>`, `Map<K,V>`, `Set<T>`, `Sender<T>` / `Receiver<T>`; `Array<u8>` is the contiguous-byte specialization of `Array` |
| Fixed layout | `[T; N]` |
| Borrowed view | `Slice<T>` / `MutSlice<T>` (shared read-only / exclusive writable; no element ownership, see §2.4.2) |
| Special prelude types/namespaces | `JSON` (including `JSON.Value` / `JSON.Object`), `Range`, `Regex`, `Atomic<T>`, `Path`, `Thread<T>`, and the `Os*` synchronization types |
| Module-exported types | `DateTime`, `Logger`, `NetConn`, `NetListener`, `Plan`, `Mutex<T>`, and others; these require explicit imports from their defining modules |
| Error-handling prelude | `TestFailure` (see §12), `TaskFailure<E>` / `TaskFailures<E>` (see §10.7) |
| Nullable | `T?` |
| Union | `A \| B \| ...` |
| Tuple | `(T1, T2, ...)` |
| Function | `fn(T1, T2) -> R` / `fn(T1, T2) throws(E) -> R` |
| FFI / C ABI | `Ptr<T>`, `MutPtr<T>`, `CFn<fn(T) -> R>`, `usize`, `isize` |
| Class / Struct / Interface | user-defined (nominal) |
| Enum | user-defined (incl. ADT enum, see §5.6) |
| Type alias | `type Name = SomeType`, `type Name<T> = SomeType` |

The built-in registry is an implementation projection, not the new XIR declaration-family admission list. `TaskResult<T, E>` is registered through native19 with the four terminal variants below. The complete registry projections of `Never` and `Task<T, E>` from §2.2.2 remain pending; the existing Task arguments in the table do not override those language rules. The `MutSlice` contract in §2.4.2 is not yet represented in this registry. Full view registration and admission remain implementation work for that declaration family; describing the type does not count as current implementation coverage.

Predeclared type names whose ordinary declarations live in a standard-library module, such as `Path` and `OsMutex`, require no import in type position and bind to the actual exported class in that module. Lexically visible user declarations still take precedence. Construction, fields, methods, and module values retain their module-access requirements; for example, import `path` and construct through `path.Path(...)`. Using `Path` only in a signature or container type neither imports nor initializes the `path` module. A registry entry does not establish complete implementation of that declaration family on the current execution carrier; see §17 for implementation scope.

<!-- xr-builtin-registry:begin -->

#### 2.2.1 Built-in symbol registry

This table lists names available without an import. It is generated from `stdlib/prelude/builtin_symbols.def`, `stdlib/prelude/test_failure.xr` and `stdlib/prelude/task_failures.xr`. Any other capitalized name comes from an import or a user declaration.

**Built-in types**

| Symbol | Construction |
|--|--|
| `Array<T>` | prelude |
| `Atomic<T>` | prelude |
| `CFn<T>` | resolver built-in |
| `Context` | prelude |
| `ContextKey<T>` | prelude |
| `CoroLocal<T>` | resolver built-in |
| `EnumPayloadField<T>` | resolver built-in |
| `EnumPayloads<T>` | resolver built-in |
| `EnumVariant<T>` | resolver built-in |
| `EnumVariants<T>` | resolver built-in |
| `Iterator<T, E>` | prelude |
| `JSON.Decodable` | resolver built-in |
| `JSON.Encodable` | resolver built-in |
| `JSON.EncodeError` | resolver built-in |
| `JSON.Object` | resolver built-in |
| `JSON.ParseError` | resolver built-in |
| `JSON.Path` | resolver built-in |
| `JSON.UnknownFields` | resolver built-in |
| `JSON.Value` | resolver built-in |
| `JSON.WithRest<T>` | resolver built-in |
| `Map<K, V>` | prelude |
| `MutPtr<T>` | resolver built-in |
| `OsBarrier` | prelude |
| `OsCondvar` | prelude |
| `OsMutex` | prelude |
| `OsOnce` | prelude |
| `OsRwLock` | prelude |
| `Path` | prelude |
| `Ptr<T>` | resolver built-in |
| `Range<T>` | prelude |
| `Receiver<T>` | resolver built-in |
| `Sender<T>` | resolver built-in |
| `Set<T>` | prelude |
| `Slice<T>` | prelude |
| `Task<T, E>` | resolver built-in |
| `TaskFailure<E>` | prelude |
| `Thread<T>` | prelude |
| `Weak<T>` | prelude |

**Built-in enums**

| Symbol | Variants |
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

**Built-in constraint interfaces**

| Symbol |
|--|
| `Callable<T>` |
| `Closeable` |
| `Error` |
| `Hashable` |
| `Indexable<K, V>` |
| `Iterable<T>` |
| `Lengthable` |
| `Stringable` |

**Built-in constraint predicates**

| Symbol |
|--|
| `AtomicBoolean` |
| `AtomicNumber` |
| `AtomicValue` |
| `Class` |
| `Comparable` |
| `Copyable` |
| `Equal` |
| `Integer` |

**Deliberately absent names**

| Symbol | Diagnostic hint |
|--|--|
| `Self` | Xray has no 'Self' type; write the declaring type's own name, e.g. combine(other: Token) -> Token |
| `Box` | 'Box' is not a built-in type; indirect recursive data through a class node or a container slot such as Array<T> |

<!-- xr-builtin-registry:end -->

`Equal` and `Comparable` are built-in constraint predicates. `Comparable` implies `Equal`. The operand type and its conditions determine which comparisons are available. See §3.3.3, §5.9 and §9.2.

#### 2.2.2 `Never`, Error Types, and Task

`Never` is the uninhabited bottom type and the public name of the unreachable type used by flow narrowing. It differs from `()`: Unit has one value, while `Never` has none. `Never` satisfies the error-type constraint; `throws(Never)` is equivalent to omitting `throws`, and `Never | E` is equivalent to `E`. Unreachable paths contribute no reachable value to a type join.

The `E` in `throws(E)` must be an error enum, a generic parameter constrained by `Error`, erased `Error`, `Never`, or a union of these error types; a generic parameter may participate in a union such as `E | IoErr`. The clause always names its type; `throws(Error)` permits every error. Error types cross module boundaries in function signatures; callers do not infer them again from callee bodies.

`go f(...)` has type `Task<T, E>`, with result type `T` and error type `E` from the signature of `f`. The second argument defaults to `Never`, so `Task<T>` means `Task<T, Never>`. Task results must still be copyable and Sendable. `await task` propagates only `E`; when the awaited task ends in cancellation, the waiter itself enters cancellation unwinding (§10.3). Cancellation unwinding is never part of any function's error signature. `TaskResult<T, E>` has three outcomes: `Success(T)`, `Error(E)`, and `Cancelled`. An unfinished `poll()` returns `null` in `TaskResult<T, E>?` (§10.3). The generated registry above reflects existing implementation registrations and does not override this language type contract.

### 2.3 Primitive Types

#### 2.3.1 Integer Types

| Type | Range | Default role |
|--|--|--|
| `i8` | `[-128, 127]` | — |
| `i16` | `[-32768, 32767]` | — |
| `i32` | `[-2³¹, 2³¹-1]` | — |
| `i64` | `[-2⁶³, 2⁶³-1]` | default integer type |
| `u8`..`u64` | unsigned counterparts | — |

- An integer literal without a unique numeric context defaults to `i64`; in a unique integer context it directly acquires that type and must fit its range (`var x: i8 = 200` is rejected at compile time). In a unique floating context it directly acquires that floating type, but its integer value must be exactly representable.
- Arithmetic uses two's-complement wrap-around semantics (no debug/release distinction). Operations on the same integer type keep that type and wrap at its width (`u8 + u8 -> u8`); different widths with the same signedness use the unique wider type. There is no implicit promotion across signedness, between fixed-width integers and `isize`/`usize`, or between integers and floats; shift results keep the left operand's type.
- Values with static type `u8`..`u64` are interpreted as unsigned by `print`, `string(x)`, template strings, string concatenation, and ordering comparisons; for example, a static `u64` bit pattern of `0xffff_ffff_ffff_ffff` formats as `18446744073709551615` and compares greater than `0`.
- Integer division truncates toward zero; a nonzero remainder has the dividend's sign. A zero divisor faults. For every signed integer type, `MIN / -1` wraps to that type's `MIN`, and `MIN % -1` is zero.
- Every fixed-width integer type has four families of explicit methods whose argument has the receiver's type: `wrapping*` explicitly performs the default two's-complement wrap; `checked*` returns `null` on overflow; `saturating*` clamps to the boundary of that type; `overflowing*` returns the wrapped value and whether it overflowed. See §14.1 for the signatures.
- **Overflow checks** are a build setting. The default is `off`, and the semantics above never change. `--overflow-checks=off|report|panic` applies to `xray run`, `xray build` and `xray test`, and takes precedence over the top-level `overflow-checks` key of `xray.toml`. `report` writes one line to standard error the first time each source position overflows, with the position, the operation, its operands and the result actually used; it changes no computed result, standard output or exit status. `panic` ends the program with `E0422` at the first overflow and reports the same text. Standard library code follows the same setting.
- The checks cover operators written in the source and their compound assignments: a result of `+`, `-`, `*`, negation or `MIN / -1` outside the result type; an integer `as` to a narrower type that cannot hold the value; and a `<<` or `>>` count that is negative or not smaller than the width of the left operand. Bits shifted out by `<<`, an `as` to the same or a greater width, and the explicit overflow methods are not checked. An overflow in a module-level constant initializer is reported when that module initializes.
- An already-typed expression cannot be implicitly narrowed, change signedness, or cross a target-dependent width at assignment. Such conversions require an explicit `as`. Explicit integer conversion reduces modulo the target width and interprets the resulting two's-complement bit pattern as the target type.
- Machine representation is implementation-defined. Exact integer static types preserve width and signedness. Current qualification of dynamic containers and type families is specified in §17.

#### 2.3.2 Floating-Point Types

| Type | Standard |
|--|--|
| `f32` | IEEE-754 single precision |
| `f64` | IEEE-754 double precision; default floating type |

Literals default to `f64`.

Floating `+ - * /` rounds each operation at the common operand precision,
nearest with ties to even; a mixed f32/f64 pair first widens f32 exactly to
f64. Subnormals use gradual underflow and overflow produces signed infinity.
Division by zero follows IEEE rules rather than raising an integer division
fault. The sign and payload of an arithmetic NaN result are unspecified; bit-string,
printing, hashing and atomic-comparison observations normalize NaNs. Operations
are not implicitly fused or reassociated. Programs run in the default floating
environment: round-to-nearest, ties-to-even with gradual underflow. An embedding
entry must establish that precondition. Executors do not actively change rounding
or FTZ/DAZ controls; naturally raised sticky exception flags need not be preserved.
Nondefault rounding or flushing modes are outside the admitted execution precondition. Floating remainder and bitwise
operations reject; already typed integer/float mixing still requires an explicit cast.

Runtime `f64` values admit every binary64 payload, including signed, payload-bearing quiet and signaling NaNs. Copying, storage, parameters, returns and admitted containers preserve exact bits. This carrier rule neither makes NaN ordinarily equal nor changes runtime `f32`: its high 32 bits remain zero and its only NaN is the positive canonical quiet NaN. CONST_FLOAT wire encoding still requires canonical NaN. Arithmetic, floating conversions and negation do not promise NaN sign or payload. Only the observable boundaries above normalize to positive canonical quiet NaN; internal copying, parameters, returns and spills do not canonicalize each value. §17.24/§17.27 govern the common VM/native/typed-output boundary. No raw-bit literal or reflection bypass is introduced.

#### 2.3.3 `bool`

`true` / `false`, a standalone type. **No implicit conversion** to/from numeric types (cannot write `var x: i64 = true` or `var b: bool = 1`).

**Condition expression rules** (`if` / `while` / `for` conditions / ternary `?:` / `match` guards):

| Condition type | Allowed | Meaning |
|---|---|---|
| `bool` | yes | direct boolean test |
| `T?` with `T != bool` | compile error | write `value != null` to test presence explicitly |
| `bool?` | compile error | tri-state ambiguity; write `flag == true` / `flag != null` / `flag ?? false` |
| `i64` / `f64` / `string` / `rune` / collections / objects | compile error | use explicit comparisons such as `n != 0`, `len(s) != 0` |

Operands of `&&` / `||` / `!` must be `bool`; do not place `T?` directly into `&&` / `||`.

<!-- xr-source:example types-explicit-conditions -->
```xray @id=types-explicit-conditions @check
struct User { name: string }

fn show(user: User?, flag: bool?, s: string) {
    var ok = true
    if (ok) { }

    if (user != null) {      // explicit presence check
        print(user.name)     // user is narrowed to User in this branch
    }

    if (flag == true) { }    // OK
    if (flag != null) { }    // OK
    // compile error: a bare bool? is not a condition

    if (len(s) != 0) { }     // OK
    // compile error
}
```
<!-- /xr-source -->

#### 2.3.4 `string`

Immutable strings that always contain valid UTF-8. `len(s)` returns the Unicode scalar count in O(1), and `len(s.bytes())` returns the UTF-8 byte count in O(1). Default iteration yields `rune`; integer indexing and the slice operator do not apply to strings. See §14.5 for explicit access.

Strings preserve logical value copies across tasks under the Sendable and publication rules of §16.2 and §16.3.1. Current implementation qualification is specified in §17.

#### 2.3.5 `rune`

`rune` represents one Unicode scalar value (valid range `U+0000..U+10FFFF`, excluding the surrogate range `U+D800..U+DFFF`). It is an independent primitive type, **not** a numeric type and **not** an alias of `u32`.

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

- A rune literal must contain exactly one Unicode scalar; empty literals, multi-scalar literals, and surrogate literals are compile errors.
- `rune` does not participate in arithmetic, bitwise operations, or narrow-integer assignment: `'a' + 1` and `var n: u32 = 'a'` are rejected by the analyzer.
- Explicit conversions: `i64(c)` returns the scalar code point; `rune(n)` accepts one i64 and validates scalar legality; `string(c)` / `c.toString()` returns an owned one-scalar string, preserving U+0000 as one NUL byte.
- `rune(n)` evaluates its argument once. Negative, above-0x10FFFF or surrogate values trigger range panic E0422, which terminates the process. The conversion adds no ordinary Error effect or suspension. Failure publishes no result and leaves the destination place unchanged; completed argument effects are not rolled back. Invalid literals reject at compilation.
- The rune default is U+0000. Compare code points numerically after explicit `i64(c)` or `c.toUInt32()` conversion; direct rune relational operators are not defined.
- Common methods are listed in §14.4.1.

#### 2.3.6 Unit `()` (no return value)

Xray uses the **0-tuple `()`** to represent "no return value" (the Unit type):

<!-- xr-source:example 003-2-type-system-example-003 -->
```xray @check
fn log(msg: string) -> () { print(msg) }   // explicit Unit return
fn ping() { print("pong") }                  // omitted return type = ()
var r: () = log("hi")                        // allowed; r is a Unit value
```
<!-- /xr-source -->

- A function omitting its return type is equivalent to `-> ()`.
- `void` is not a type name: `fn f() -> void` is rejected (`E0804`); use `-> ()` or omit the return type to indicate no return value.

#### 2.3.7 FFI Scalars and C ABI Boundary Types

Xray's C FFI uses explicit boundary types so ordinary xray objects are not implicitly interpreted as C data.

**Status: Partly implemented.** The compiler still refuses `usize`, `isize`, and `Ptr<T>` and `MutPtr<T>` for any `T` other than `u8`. Foreign functions accept only `i64` so far, so none of the types below can be passed to C yet (§5.2.9).

| Type | C ABI meaning | Notes |
|--|--|--|
| `usize` | `size_t` | width comes from the compilation target; it must not be substituted with the host's `u64` |
| `isize` | `ptrdiff_t` / platform signed width | width comes from the compilation target; it must not be substituted with the host's `i64` |
| `Ptr<T>` | `const void *` boundary value | read-only raw pointer; `T` gives the xray-side dereference/index width |
| `MutPtr<T>` | `void *` boundary value | mutable raw pointer; assignable where `Ptr<T>` is expected |
| `CFn<fn(A, B) -> R>` | C ABI function pointer | passes an xray function as a C callback argument to an `extern "C"` function |

Raw pointer values may be stored, passed, compared, and offset with `offset(i)` using element-width scaling in safe code; actually reading or writing foreign memory must be inside `unsafe { }`:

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

`Ptr<T>` is read-only; writes require `MutPtr<T>`. `unsafe` does not bypass that type rule. Raw pointer access performs no null or bounds checks, so the caller must guarantee address validity, lifetime, alignment, and aliasing correctness. A function that reads or writes memory by address is declared `unsafe fn` (§5.2), which puts that responsibility at the call, as in `unsafe { mem.copy(dst, src, count) }`.

`usize` / `isize` use one target-ABI scalar descriptor across FFI calls, pointer reads and writes, extern-layout fields, and generated C. The VM, AOT backend, and layout introspection must use the compilation target's width and alignment; cross-compilation never derives language semantics from the build host's `sizeof(size_t)`.

`CFn<fn(...) -> ...>` is not an ordinary xray closure type. Its value can only be a module-level, noncapturing xray function with an exact signature match; capturing closures, anonymous functions, and extern functions themselves cannot be used as `CFn` arguments.

### 2.4 Composite Types

#### 2.4.1 `Array<T>`

`Array<T>` is an ordered, growable value type. Assignment, saving a parameter, and returning a value preserve distinct logical copies. Implementations may share element storage, but mutation or append through one writable binding must not change other logical copies. Copying follows value-semantic components and copies only references at class or synchronized identity boundaries; it neither copies nor freezes the referenced objects. See §14.7 for methods and §2.14 for ownership.

<!-- xr-source:example types-array -->
```xray @id=types-array @check
var a: Array<i64> = [1, 2, 3]
var b = a                        // b is a logical copy
b[0] = 9                         // a[0] is still 1
var c: Array<string> = []         // explicit empty array
```
<!-- /xr-source -->

`T` must be determined at compile time and must be copyable and storable. Borrowed views and noncopyable resources cannot be ordinary Array elements. An empty `[]` requires a type context; without one it is a compile error: `Empty array '[]' requires a type annotation`. A non-nullable Array requires explicit initialization; uninitialized storage is not an empty array.

Reading an element produces a logical copy of type `T`. Writes are checked against `T`, using only assignment conversions already allowed for that type. `Array<T>` is invariant: an element conversion does not permit an implicit conversion of the whole array, such as `Array<i8>` to `Array<i64>`. `Array<rune>` preserves `rune` identity for both reads and writes.

The container itself requires only the capabilities needed for storage; it does not require every `T` to support comparison, sorting, hashing, or string conversion. Conditional method requirements must be explicit in the corresponding declaration. Members incidentally present on a concrete instance cannot supply missing constraints at an ordinary generic definition.

This section defines the language contract, not implementation admission for every Array method, aggregate element, or borrowed view in the new XIR source entry. See §17 for current implementation qualification. Unadmitted declaration families must be rejected explicitly.

#### 2.4.1.1 Fixed Arrays `[T; N]`

`[T; N]` is a fixed-layout array type for `N` elements of type `T`. `N` is part of the type and must evaluate during analysis to a positive compile-time integer expression. The current expression subset includes integer literals, `const` integer identifiers, grouping, unary `-`/`~`, integer arithmetic/bitwise operators, and closed integers produced by explicit `comptime`. The current backend encoding limit is 65535 elements.

The fixed-array language contract permits inline struct fields, local variables and recursively composed element types.

Current implementation qualification of complete type and operation families is specified in §17.

A target-typed array literal that initializes `[T; N]` must have the exact length; repeat initialization `[value; N]` uses the same positive compile-time integer expression rule and must also match the target length. A normal array literal without context still infers dynamic `Array<T>`; `[value; N]` without context infers `[T; N]`.

Fixed arrays support `len(array)`, indexed reads, indexed writes to writable places, and `ref` parameters. Borrowed views distinguish shared `Slice<T>` from exclusive `MutSlice<T>` as specified in §2.4.2.

Current implementation qualification of complete type and operation families is specified in §17.

`[T; N]` has different semantics from `Array<T>`:

- `[T; N]`: fixed length, value semantics, fixed layout; suited for inline struct fields, local small buffers, and FFI/freestanding data.
- `Array<T>`: a growable value type with dynamic length; element storage may be shared on the heap and detached when needed.
- `Slice<T>` / `MutSlice<T>`: shared / exclusive borrowed views over contiguous storage; they do not own elements (see §2.4.2).

The old `[N]T` syntax is not part of the Xray language.

#### 2.4.2 `Slice<T>` / `MutSlice<T>`

`Slice<T>` is a shared read-only borrow; `MutSlice<T>` is an exclusive writable borrow. They describe contiguous element storage owned by another value and do not own the elements. A borrow remains attached to a proven owner and access permission. These are view contracts, not a claim that the new XIR source entry already admits the view declaration family; see §17 for implementation qualification and validation.

##### Construction and access

Slicing uses an explicit target view type. `array[start:end]` and `fixedArray[start:end]` may form shared views. Forming a `MutSlice<T>` additionally requires an exclusively writable owner place and completion of any necessary COW detachment before publishing the view. The string byte view `str.bytes()` is a `Slice<u8>` and cannot mutate the string.

`len(view)` reads the length and `view[i]` reads an element. Only `MutSlice<T>` permits `view[i] = value`, which updates the owner's logical value. Apart from the methods of byte views that read and write integers (§14.6.1), views have no member methods, and no `.length`. A view derived from a `const` owner is read-only; type positions reject `const T`: read-only views use `Slice<T>` and writable views use `MutSlice<T>`.

An owner must be a named local place, parameter, or receiver field path with a proven lifetime, or a place reached from one through fields, indexes, or `!`; a temporary cannot be borrowed. Nested projections protect their root and the necessary access path. Two indexes or keys do not prove that two elements differ, so while one element is borrowed the other elements of the same array cannot be modified either.

When the path passes through a class object, the borrow starts at the object nearest to the array and retains that object while it is live. The binding, element, or field that the object was read from may change afterwards. Conflicts are decided at compile time: an access of the current function to the borrowed field through any path that may reach the same object is rejected (`E0382`), while accesses to different fields never conflict. Called code is judged by types: when a value that it receives, a module variable that it uses or an object that a function value holds has a type that can lead to an object of the class with that field, the call counts as a possible change. An `open` class may be extended in another file and therefore always counts; a field that never changes after publication and a field that a lock guards never conflict. The program does not compare objects at run time.

Assignment of a `MutSlice<T>` transfers its borrow; ordinary calls temporarily reborrow it. Conversion from `MutSlice<T>` to `Slice<T>` is a shared reborrow. The original writable view cannot write while the derived read-only view is live. Subslices obey the same borrow permissions.

<!-- xr-source:example types-slice -->
```xray @id=types-slice @run
fn main() {
    var arr: Array<i64> = [10, 20, 30, 40]
    var view: Slice<i64> = arr[1:3]
    print(view[0])                         // 20; last use of view
    var writable: MutSlice<i64> = arr[1:3]
    writable[1] = 31                       // last use of writable
    print(arr[2])                          // 31
    var owned: Array<i64> = copy arr[1:3] // materialize an owned copy
    arr.push(50)                           // no live borrow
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

##### Borrow rules

Let view `v` borrow owner `o`. Borrow liveness ends at last use, not at the end of the lexical block:

1. While a `Slice<T>` is live, `o` must not be mutated, including element writes. The possibility that a write preserves a physical address does not permit it.
2. While a `MutSlice<T>` is live, `o` must not be read, written, or copied through the owner or another path. Only the exclusive view and its valid reborrows may access that storage.
3. Rebinding, destruction, consumption, or other invalidation of a live borrow is rejected (`E0382`). Operation effects must account for COW detachment and relocation; Array element replacement is not unconditionally address-stable.
4. Views are allowed only in locals, parameters, returns, and tuple / Optional wrappers. Wrappers inherit every borrow restriction. Views cannot enter ordinary collections, user aggregates, module storage, or execution boundaries such as `go`, and `as` cannot erase these restrictions (`E0383`).
5. A variable captured by an ordinary closure through a shared cell can produce a view; no closure that changes the variable may run while the view is live (`E0382`). A closure capturing a view may be called immediately. Passing it as a parameter requires an explicit, frozen borrowing-call contract that prevents saving or returning it and guarantees completion before the call ends. Inference from the callee body cannot replace that public contract; a closure literal in argument position does not by itself prove no escape.
6. A borrow whose root is in the current frame may survive suspension only while the owner remains alive and access permissions hold; frame address stability is not such a proof. When the root is not in the current frame (a class field, a module variable, a variable captured by a shared cell, or an element or field reached through one), the borrow may not stay live across a call or `await` that may suspend, and such a place may not be passed by `ref` or as a view to a function that may suspend. Generators initially must not save borrowed parameters.

Current implementation qualification of complete type and operation families is specified in §17.

##### Across functions: return-source contracts

The initial return-source rule uses the signature alone. Parameters come first: view parameters and `ref` parameters are candidates; exactly one is the source, and more than one is rejected (`E0384`). With no parameter candidate, the receiver is the source: a read receiver may be the source of a `Slice`, and a `ref` receiver of a `Slice` or a `MutSlice`; with no receiver either, the signature is rejected (`E0384`). The body is never consulted, even if it always returns one particular parameter, and neither body inference nor a static-storage exception supplies a cross-module source contract. Returning a view of a local value is also invalid.

<!-- xr-source:example types-returned-view -->
```xray @id=types-returned-view @run
class Log {
    lines: Array<i64> = [4, 5, 6]
    recent() -> Slice<i64> { return this.lines[1:] }   // borrows from the receiver
}

fn head(xs: Slice<i64>, count: i64) -> Slice<i64> { return xs[0:count] }   // borrows from xs
fn grown(xs: ref Array<i64>) -> Slice<i64> {                                // borrows from xs
    xs.push(9)
    return xs[1:]
}

fn main() {
    var values = [1, 2, 3]
    const log = Log()
    print(head(log.recent(), 1)[0])
    const view = grown(ref values)
    print(view[0], len(view))      // last use of view
    values.push(10)                // values may change from here on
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

Each returned view inside a tuple / Optional attaches to that unique candidate and is checked separately for write permission. A writable result cannot originate from a read-only candidate. Returning two `MutSlice` values additionally requires an explicit non-overlapping construction contract; ordinary user functions cannot establish it merely from index arithmetic.

Current implementation qualification of complete type and operation families is specified in §17.

##### Materializing an owned copy

`copy view` materializes borrowed data as an `Array<T>` whose elements follow the logical-copy and identity-boundary rules in §2.14. Class elements still reference the same objects. The result no longer borrows the original owner. `copy` is a prefix expression, not a function call. A range projection of a stable Array position can materialize directly. Materialization owns the result before ending its temporary loan and is not a prerequisite for ordinary Array assignment.

`ref` parameters and `Ptr<T>` / `MutPtr<T>` must also satisfy source, permission, lifetime, and non-escape requirements. The relevant diagnostics are `E0382` (live-borrow conflict), `E0383` (borrow escape), and `E0384` (unstable or non-unique source). `unsafe` relaxes none of them.

#### 2.4.3 `Map<K, V>`

An insertion-ordered hash dictionary. A literal is `{key: value}`; every key is an expression, and a bare identifier reads its binding. Quote string keys. Empty `{}` requires a `Map<K, V>` or `JSON.Object` context. A statement-leading brace and a brace directly after `=>` begin blocks (§3.10).

<!-- xr-source:example types-map -->
```xray @id=types-map @check
var m: Map<string, i64> = {"a": 1, "b": 2}
var m2 = {"a": 1, "b": 2}
var empty: Map<string, i64> = {}
m["c"] = 3
var v = m["a"]
var maybe = m.get("missing")
```
<!-- /xr-source -->

Without an expected type, all keys must have one type K and all values one type V; inference does not silently create a union. Two explicit entries must not have equivalent keys. A statically determined duplicate is E0325; other duplicates panic with E0434 during construction. Map spreads overwrite in written order; duplicate checking applies only between explicit entries (§3.10).

| Form | Type |
|---|---|
| `{"a": 1}` | `Map<string, i64>` |
| `{}` (with context) | The expected Map type |
| `[1, 2]` | `Array<i64>` |
| `Set([1, 2])` | `Set<i64>` |
| `Point{x: 1, y: 2}` | Nominal struct `Point` |

Keys obey the existing `Hashable` capability and key equivalence (§9.2). These rules do not change numeric conversions or explicit user-type implementations. Evaluate entries in written order, each key before its value, once each.

#### 2.4.4 `Set<T>`

A deduplicating collection, constructed with `Set([...])`. Write `Set<T>()` for an empty set, or `Set()` with an expected type. Elements use the existing key equivalence. `#[]` is not language syntax.

<!-- xr-source:example types-set -->
```xray @id=types-set @check
var s: Set<i64> = Set([1, 2, 3])
var empty = Set<i64>()
```
<!-- /xr-source -->

#### 2.4.5 `Sender<T>` / `Receiver<T>`

Directional endpoints for inter-coroutine communication (§10.5). A named endpoint uses a stable `const` binding; its synchronized interior-mutation capability comes from the audited registry (see §10.5).

<!-- xr-source:example types-channel -->
```xray @id=types-channel @check
const (tx, rx) = Channel<i64>(10)
```
<!-- /xr-source -->

#### 2.4.6 `Array<u8>`

Typed byte buffer. Semantically equivalent to `Array<u8>`, but stored as contiguous memory.

<!-- xr-source:example 003-2-type-system-example-010 -->
```xray @check
var buf = Array<u8>(1024)
var init = Array<u8>([72, 101, 108, 108, 111])
```
<!-- /xr-source -->

#### 2.4.7 Fixed-Field Data and the JSON Value Domain

Declare fixed fields in a nominal `struct` or `class`; an unlabeled tuple also serves multiple returns. The language has no anonymous structural objects, object-shape types, structural identity, or width constraints. `type X = {...}` and `T: { field: Type }` are not type syntax. Interfaces require explicit `implements`.

`JSON.Object` is a transparent alias of `Map<string, JSON.Value>` and uses the same `{key: value}` literal. `JSON` is a prelude namespace. Use structs as fixed-field typed JSON decoding targets. `JSON.value` / `JSON.stringify` still require `JSON.Encodable`; arbitrary values are not implicitly encoded.

<!-- xr-source:example types-json-object -->
```xray @id=types-json-object @check
struct User {
    name: string
    age: i64
}
var user = User{name: "Alice", age: 30}
var data: JSON.Object = {"name": "Alice", "age": 30}
data["traceId"] = "req-1"
```
<!-- /xr-source -->

| Type | Identity and fields | Purpose |
|---|---|---|
| `struct` | Nominal identity, declared fields, value semantics, methods | Fixed fields, mathematical data, FFI aggregates |
| `class` | Nominal identity, declared fields, reference semantics, inheritance | Identity, encapsulation, reference relationships |
| tuple | Unlabeled, positional access | Small multiple returns |
| `Map` / `JSON.Object` | Runtime keys and Map APIs; no field access | Dynamic data and JSON objects |

A bare Map key reads a variable; `{name: value}` is not named-field construction. Maps have no `.name` field access. For fixed fields, write `User{name: value, age: 30}`. For named call arguments, write `request(url: value)` (§5.2.2).

#### 2.4.9 `Range<T>`

`Range<T>` represents an integer interval and is produced by `a..b` or `a..=b`. `T` is one of the eight fixed-width integers, and the two ends decide it (§3.9):

- `a..b` is the half-open interval `[a, b)` and excludes `b`.
- `a..=b` is the inclusive interval `[a, b]` and includes `b`.

<!-- xr-source:example types-range -->
```xray @id=types-range @run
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

Ranges work with `for-in`, range patterns in `match`, and collection queries. See §3.9 for expression semantics and §14.12 for members.

#### 2.4.10 `DateTime` / `Regex`

`Regex` is a prelude type. `DateTime` is not a prelude name; bring it into scope with `import { DateTime } from datetime` (or another explicit import). See §14 for the member index.

### 2.5 Nullable Types

`T?` denotes the language item `Optional<T>`, with an absent state and a present state carrying an exact T. None / Some(T) name these semantic states; the concrete source spelling for explicit construction and matching remains undecided. This section introduces no `Some(...)` / `None` builtin name or call syntax.

`T??` keeps two layers, `Optional<Optional<T>>`, and does not normalize to `T?`. Outer None, outer Some(inner None), and outer Some(inner Some(value)) are distinct states; generic substitution preserves every layer. `T | null` rewrites to `T?` only at the syntax boundary, and `A | B | null` rewrites to `(A | B)?`; null is not a union member. An existing Optional member is neither decomposed nor flattened.

Assignments and ordinary calls try exact type matching first; an exact match adds no wrapper. A single T→T? widening is permitted only when the source type is exactly the target Optional's element type T. When T is itself Optional, this adds only one outer layer and preserves its inner state. A bare `null` constructs the outermost None under an exact Optional expected type; the nesting depth does not select an inner state. A context-free `null` does not invent an Optional type.

`x == null` / `x != null` inspect only the outer presence tag of the Optional operand in that operation, without requiring Equal for its element. `x!` unwraps one layer and produces a null-unwrap panic for outer None; `x ?? d` handles only the outer layer and evaluates d only when that layer is absent. Optional access adds one Optional layer around its result without flattening an already Optional result. Narrowing subjects and propagation remain governed by §2.13; nested read provenance and explicit claims for the same binding follow the rules below.

#### Reading and Explicit Consumption of Nested Optional

A binding keeps its declared storage type D. For the same binding permitted by §2.13 N-1, flow facts record a consecutive outer Some prefix p. A normal read consumes those p layers, produces its exact read type R, and records q=p layers that explicit operations in this expression may still claim. Each step obtains an owned exact payload; inner None is never treated as outer None.

`!` first claims a layer from q: when q>0 it decreases q and returns the value already read, without another unwrap or reverse wrapping to an intermediate declared type. At q=0 it actually unwraps one layer only if the current value is Optional; None produces the existing null-unwrap panic, while a non-Optional value remains unchanged. `??` also first claims q: at q>0 it never evaluates the default and keeps result type R; only at q=0 does it inspect the current outer layer and handle absence. An external expected conversion follows its own exact conversion contract and cannot fabricate a narrowing claim by wrapping.

| Declared D / known p | Normal read R | After first `!` | After second `!` |
|---|---|---|---|
| i64?? / 0 | i64?? | i64? | i64 |
| i64?? / 1 | i64? | i64? | i64 |
| i64?? / 2 | i64 | i64 | i64 |
| i64??? / 2 | i64? | i64? | i64? |

With outer Some proven, Some(None) therefore remains inner None after `x!`, and `x!!` panics. In the last row only the third `!` actually consumes the third layer. Grouping forwards the same read plan; `(x!)!` continues the child's decreased q without restoring it. A separate `x!` starts its own normal read and q. Assignment to a new binding, argument passing, return/call results, arithmetic, construction, conversion, and phi do not transfer the original binding's q. A receiving binding may establish only its own declaration/flow facts. A factory result obtains no binding fact: `factory()!!` evaluates the factory once and then consumes layers in order.

A null test always observes the outer layer of this read's R. The first test proves D's first layer; inside its Some branch a second test proves the next layer. Evidence identifies the binding, D, tested layer, and binding mutation generation rather than one non-null Boolean. After ref/assignment changes the generation, earlier Some evidence cannot be resurrected in a short-circuit true branch; it must be checked against the current generation. The right side of a short-circuit condition is checked under left-side facts. A join keeps only the common consecutive prefix min; assignment/ref/closure/loop invalidation continues to follow N-11. Fields, indexing, and calls gain no simple-binding fact, and a None direction does not promote the tested layer to Some. Read type, queries, and emission share the same checked plan; they must not infer facts from the last IR opcode, infer the operand again, or evaluate it again.

For an unclaimed Optional<E>, `??` first selects exact E when no expected type is present. A null default keeps E if E is already Optional, and selects Optional<E> only when E is not Optional. An exact expected Optional<E> permits the existing single wrapper conversion: the Some branch keeps/wraps E once and the absent branch constructs the expected outer None. For example, Some(None):i64?? with context-free `x ?? null` yields None:i64?, while exact expected i64?? yields Some(None). When q>0, the default is checked against the corresponding claimed declaration layer's contract and the result remains R; no intermediate D layer is restored.

Laziness controls runtime evaluation only. Even an unreachable default must undergo full type, visibility, construction-authority, generic-constraint, and effect checking in the same Built→Checked→specialization/reverification pipeline. Neither an early narrowed return nor a discarded marker may hide an invalid body. Default side effects occur only on the required absent branch. This rule adds no concrete Some/None spelling, leaves the original N-4 table/examples unchanged, and makes no claim that this Source slice is execution-qualified.

This is the language contract. See §17 for execution qualification and unfinished Source/VM/native declaration families; implementation records identify the actual tests and remaining gates.

<!-- xr-source:example types-nullable -->
```xray @id=types-nullable @error=E0352
var x: i64? = null      // OK
var y: i64? = 42        // OK
var z: i64 = null       // error: null is not i64
```
<!-- /xr-source -->

`JSON.Value` includes JSON null in its own domain, but `JSON.Value?` is a distinct outer Optional and is legal. It distinguishes outer absence from a present JSON-null payload. `JSON.Value | null` rewrites to that outer Optional at the syntax boundary and is not rejected because the JSON domain already contains null. Parse failures use typed error enums propagated through the `throw`/`catch` value-return channel. When failure must be stored or returned as ordinary data, use a domain ADT or a struct with an explicit status field. Do not introduce a global `Result<T,E>`.

**Nullable primitives are first-class**: `i64?` / `f64?` / `bool?` are ordinary `T?` types and arise naturally from generics and containers (e.g. `Map<string, bool>.get(k) -> bool?`, or `fn find<T>(...) -> T?` at `T = bool`). They carry `null` in the tagged representation, so a `null` value renders as `"null"` in `print` / `string()` / string concatenation (never as the raw payload `0`), identically in the VM and AOT.

> `bool?` is tri-state (`true` / `false` / `null`). It is legal but **cannot be used directly as a condition** (a bare `if (b)` where `b: bool?` is a compile error; see §5 / task 128); write `b == true` / `b != null` / `b ?? false`.

#### Unwrapping

<!-- xr-source:example 003-2-type-system-example-014 -->
```xray @check
struct Address { city: string }
struct User { address: Address }

fn unwrap(x: i64?, user: User?) {
    // 1. null coalescing
    var v = x ?? 0

    // 2. optional chaining (whole-chain short-circuit, nullable result)
    var city = user?.address.city

    // 3. force unwrap
    var w: i64 = x!           // panics NullError at runtime when x is null

    // 4. flow-sensitive narrowing (full rules in §2.13)
    if (x != null) {
        print(x + 1)          // x is narrowed to i64 in this branch
    }
}
```
<!-- /xr-source -->

<!-- xr-source:example 003-2-type-system-example-014-is -->
```xray @pending
fn show(x: i64?) {
    if (x is i64) {
        print(x + 1)          // `is` narrows x to i64 as well
    }
}
```
<!-- /xr-source -->

### 2.6 Union Types

<!-- xr-source:example types-union-basic -->
```xray @id=types-union-basic @check
var v: i64 | string = 42
v = "hello"             // OK
```
<!-- /xr-source -->

An anonymous union `A | B` is a compiler-synthesized enum: the type itself has no name, each member is a one-field variant, and the representation is the same tagged sum type a named enum uses.

**Type identity and display**
- Members are ordered canonically by type identity, independent of the order they were written. The same member set is the same type in every module and matches the precompiled standard library. Diagnostics, `typeName`, the IDE and the reference render it as `A | B`, listing members in canonical order.
- `T | T` normalizes to `T`; `T | null` normalizes to `T?`, and `A | B | null` normalizes to `(A | B)?`. `null` is not a member, and an existing Optional member is neither decomposed nor flattened.

**Members**
- There is no member-count limit. One numeric family may contribute several members: `i16 | i32` and `f32 | f64` are legal, and the tag distinguishes them.
- A member may be any value type; storability follows the ordinary value rules, so a borrowed view cannot be a member. A member must not carry a type parameter: writing `T | U` in a generic function, generic field, or generic signature is a compile error, and generic code must use a named enum instead (E0399).
- Members that are subtypes of each other are rejected, including a Class and an interface it implements; the error asks you to declare the parent type instead (E0352). An Optional used as a member stays one distinct member: `i64? | string` keeps `Optional<i64>` and `string`; it neither decomposes into `i64 | string | null` nor normalizes to `(i64 | string)?`.

Implementation status (not a language rule): scalar, `string`, Class identity, struct, tuple, enum, `Array`, `Map`, `Set` and Optional members run on both the register VM and native code. Callable, Cell, Atomic, Task, Channel, iterator, pointer and fixed-array members are still rejected with E0352. A non-Class union cannot be stored in a module-level variable yet.

Working with a union value requires `match` or `is`-based narrowing:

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

**Auto-wrap** happens only where the target type is a union (variable declaration, assignment, argument, return value, field initialization). The rule is deterministic and independent of the order the members were written:

- The value's static type is **exactly** one member → it is wrapped as that member.
- A numeric literal has no fixed type: an integer literal types into the integer-family members, and is selected when exactly one integer-family member exists; when the union has no integer member, the ordinary literal rule types it into the sole float-family member. A float literal likewise considers only float-family members. More than one candidate in the family is reported as ambiguous (E0328).
- Anything else is a type mismatch (E0352): there is no implicit numeric conversion and no subclass upcast.

<!-- xr-source:example 003-2-type-system-example-017 -->
```xray @check
var a: i64 | f64 = 1        // integer literal selects i64 within the integer family
var b: i64 | f64 = 1.0      // float literal selects f64 within the float family
var c: i32 | string = 7       // sole integer-family member: i32
var d: f32 | string = 1.5     // sole float-family member: f32
```
<!-- /xr-source -->

**No implicit conversion exists between unions**, not even a subset widening to a superset (E0329); rebuild the value with `match`, one arm per member. A union also does not convert implicitly to one of its members; narrow it first. There is no `as` form for unions yet.

**Narrowing and matching**
- `v is T` is variant discrimination (a tag comparison) when `T` is a member of `v`; when `T` is not a member it is a compile error.
- `match (v) { is A => …, is B => … }` dispatches by variant; a missing member is rejected by the exhaustiveness rules of Task334. The narrowed binding has exactly the member's type.

Named enums keep explicit construction; auto-wrap is not extended to named enums.

### 2.7 Tuple Types

Xray's tuples are **first-class** — they may appear as any value, be stored as fields, and nest.

<!-- xr-source:example types-tuple -->
```xray @id=types-tuple @check
// Literals
var t = (1, 2, 3)                 // type inferred as (i64, i64, i64)
var h = (10, "hi", true)          // heterogeneous tuple
var single = (99,)                // single-element tuple: note trailing comma

// Type annotation
var p: (i64, string) = (7, "ok")

// Zero-based fields accept compile-time integer expressions
var first = t[0]                   // 1
const FIRST = 0
var mid   = t[FIRST + 1]                   // 2
var nest  = ((1, 2), (3, 4))
var a     = nest[0][0]              // 1
var b     = nest[1][1]              // 4

// Function return and destructuring
fn divmod(a: i64, b: i64) -> (i64, i64) { return (a / b, a % b) }
var (q, r) = divmod(17, 5)        // tuple destructure

// Generic
fn pair<A, B>(a: move A, b: move B) -> (A, B) { return (move a, move b) }
var p2 = pair(1, "x")             // (i64, string)
```
<!-- /xr-source -->

**Notes**:

- A **single-element tuple** must use a trailing comma `(x,)` — `(x)` without a comma is a grouping parenthesis (a plain expression).
- `t[I]` reads the zero-based field with its declared type. The index must be a compile-time integer and may use integer literals, known integer `const` bindings and integer arithmetic. A closed integer produced by explicit `comptime` also qualifies, either directly as `t[comptime chooseSlot()]` or by name as `const i = comptime chooseSlot()` followed by `t[i]`. A generic function body must determine the field index when its definition is checked. Negative, out-of-bounds and runtime indices are compile errors, including for homogeneous tuples.
- Tuples are **immutable**: `t[0] = v` is a compile error. To modify, build a new tuple.

**Ownership and evaluation contract (frozen 2026-10-05; complete new XIR implementation pending)**: evaluate fields once each, left to right, and preserve their ordered type vector. `()` remains Unit; `(x,)` differs from `x`. Copying, saving parameters, returning, and projecting a field obtain independently owned values according to each field's contract. Copying stops at class and Atomic synchronization identities. Physical sharing does not permit field mutation. Destructuring evaluates its RHS once and prepares every field result before publishing the complete set of bindings; preparation failure releases partial results and publishes no new binding. Arguments and returns use the same Checked type, permission, layout, and value admission; untyped multiple returns or fabricated nominal declarations do not represent tuples.

See §5.1.3/§17.35 for admitted flat destructuring and binding initialization; admitted nested tuple values do not admit nested patterns. A zero-payload Unit field does not widen ordinary Unit formal or generic-argument domains.

A tuple satisfies `Sendable`, `Equal` or `Comparable` when each member satisfies the corresponding constraint (§9.2). Wrapping a view or noncopyable field inherits its borrowing, copying, and escape restrictions without granting ordinary-generic or cross-execution permissions. The first owned implementation must support currently admitted storable fields, strings, arrays, Atomic handles, and nested tuples. Unsupported view/resource combinations reject explicitly and remain obligations of §2.4/§2.14. The current parser represents at most 255 type fields: 256 requires an explicit bounded rejection, never truncation or acceptance of a different type. This temporary implementation bound is not a permanent language restriction.

#### Worked Examples

<!-- xr-source:example 003-2-type-system-example-019 -->
```xray @run
fn main() {
    var pair = (1, "hello")
    print(pair[0])   // prints 1
    print(pair[1])   // prints hello
    var (a, b) = pair    // destructuring
    print(a)        // prints 1
    print(b)        // prints hello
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

### 2.8 Type Aliases

<!-- xr-source:example types-alias -->
```xray @id=types-alias @check
type Result = i64 | string
type Mapper = fn(i64) -> i64
struct Point { x: f64; y: f64 }
type Position = Point
type Pair<T> = (T, T)
type Mapper2<T, U> = fn(T) -> U
```
<!-- /xr-source -->

Aliases are **purely syntactic** equivalences; they do not introduce new types,
runtime metadata, or AOT branches. A generic alias is substituted at its use
site:

<!-- xr-source:example 003-2-type-system-example-021 -->
```xray @check
type Pair<T> = (T, T)
type Mapper2<T, U> = fn(T) -> U

var p: Pair<i64> = (1, 2)                 // equivalent to (i64, i64)
var f: Mapper2<i64, string> = (n) => string(n)
```
<!-- /xr-source -->

Generic alias parameters are a name list only (`<T, U>`); constraints are not
part of type-alias syntax. Put constraints on the generic function, class /
struct / enum / interface that uses the alias. Aliases may be forward
referenced, but cyclic aliases, including recursive tuple aliases, are compile
errors.

**Function-type syntax.** A function type is led by `fn`, written
`fn(T1, T2) -> R`; parameters may carry a `ref` / `move` mode (e.g.
`fn(ref i64) -> i64`). When the return is `unit` the arrow segment is omitted,
written `fn(T)` / `fn()` — an explicit `-> ()` is **not** allowed in type
position. This is a deliberate asymmetry with the declaration position, where
both `fn f() -> ()` and `fn f()` are valid (§5.2); a type appears in dense
inline positions (parameters, generic arguments, container elements) and keeps
a single spelling. A bare `(` in type position is only a tuple or a grouping,
matching the expression side and §2.7 — a comma makes a tuple, `(T)` groups — so
a nullable function type is written directly as `(fn() -> i64)?`. `CFn<...>`
uses the same `fn` spelling (`CFn<fn(A, B) -> R>`, see §3.12).

An ordinary Xray `sendable fn` value can cross Task boundaries. Its captures must be immutable and Sendable, and it cannot be a `main fn` or a `pinned fn`. Write `suspend sendable fn` when a call of it can suspend, and `escaping suspend sendable fn` for a connection handler that a server keeps. Foreign C function pointers retain the synchronous invocation requirements of §3.12.

**Suspension in function types**

A function type is synchronous unless it says otherwise: calling a value of type `fn(T1, T2) throws(E) -> R` never suspends. Write `suspend fn(T1, T2) throws(E) -> R` when a call can suspend. `suspend` stands after `escaping` and before `sendable`, `main`, `pinned` and `fn`. It is a contextual keyword, recognized only before the `fn` of a function type or of a method declaration (§5.2.11), without crossing an ungrouped statement line boundary. It is an ordinary name elsewhere. It belongs to the identity of the function type, independently of `throws(E)`, and survives aliases, nullable types and nesting.

- A `fn` value may stand where a `suspend fn` is wanted, but not the reverse (`E0352`). When a function reference or a function literal stands where a `fn` is wanted, the compiler checks that it never suspends. Otherwise it reports `E0385` and lists the calls from that function to the cause.
- Fields, elements, results, `escaping` parameters, type arguments, module variables, local variables with a written type, and the parameters of interface methods and of functions without a body go by the type that is written. A module variable without a written type, a member of a tuple, an element of an array or Map literal and a local variable that a `ref` refers to are synchronous `fn` values. Any other local variable without a written type follows the functions that it holds.
- A non-escaping parameter of a function, method or function literal whose type is itself a function type without `sendable` never carries `suspend` (`E0374`). The body decides: a function that calls the parameter suspends when its argument does; a function that puts it where a `fn` is wanted needs an argument that never suspends, and a call that breaks this is reported there as `E0385`; a function that does not use it asks for nothing. The result is part of the function summary and of the module interface. A `suspend` that comes from an alias has no effect on such a parameter.
- When a function reference is used as a value, its own function parameters go by the second rule: they are synchronous unless the type of the place says `suspend fn`.
- A `CFn` never suspends.

A function type may also carry the contextual prefix `pinned` or `main`, as in `pinned fn() -> T` and `main fn()`, for the thread that the function value asks for; §5.2.11 has the rules. At most one of them is written, after `suspend`. A `pinned` function value converts only to a `pinned` or `main` function type, and a `main` function value only to a `main` one. A `CFn` callback cannot ask for a thread.

**Function parameter invocation lifetime**

Function-typed parameters are non-escaping by default, and so are nullable ones, `callback: (fn(...))?`. Parameters inside function types follow the same rule. A parameter retained across its invocation is written `callback: escaping fn(...)`, or `callback: (escaping fn(...))?` when it may be null. `escaping` precedes the qualified function type, and only where the parameter is that function itself. A function in a variable, a field, an element, a result, a `ref` parameter or a rest parameter can always be kept, and `escaping` in these places is an error. Where no function type follows, it is an ordinary name.

- A non-escaping parameter can be called, forwarded to another non-escaping parameter, bound to a local constant or variable, selected by a conditional expression, and captured by a non-escaping local closure. A nullable one can also be compared with `null`, narrowed and unwrapped. Aliases, conditional values, unwrapped functions and capturing closures preserve its restriction.
- Non-escaping values cannot enter fields, arrays, Map, Set, aggregates or module storage, leave through a return, be captured by an escaping closure, reach an `escaping` parameter, or be written into a `ref` referent. Local binding and assignment preserve the restriction.
- Non-escaping values cannot be ordinary generic `T` values, or arguments or captures of `go`, Task or generators. Structured joining preserves this boundary. Monomorphization preserves the storable contract of an original `T` parameter.
- Function types in fields, ordinary local storage, collections and results retain their escaping rules. Values in the variable referred to by `ref fn(...)` retain their existing storable rules.
- The suspension summary of a function comes from its body: whether it suspends by itself, and which non-escaping function parameters it calls. Each call substitutes its own arguments. Recursive forwarding retains parameter dependencies. Whether a function allocates has a summary of the same form. The promises of `@strict(suspend)` and `@strict(alloc)` (§5.2.11) must hold for every argument that the signature allows.
- A non-escaping closure may capture loans such as Slice and `ref`. A closure retaining a loan cannot escape, and violations report `E0383`. Borrow origin, lifetime and exclusive-access checks continue to apply.
- Overrides, interface implementations and function-type matching require exact equality of each function parameter's `escaping` flag.
- A non-escaping parameter crossing its invocation reports `E0398` at the offending use with the parameter name, destination and a suggested `escaping fn(...)` or `(escaping fn(...))?` declaration. `throws` remains declared in the signature and is not inferred from callback arguments.

<!-- xr-source:example types-nonescaping-parameters -->
```xray @id=types-nonescaping-parameters @check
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
```xray @id=types-nullable-callback @run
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

A final READ rest is written `fn(...T) -> R`, or `fn(P, ...T) -> R` with a fixed prefix. Rest is an authentic callable type fact: the physical Array in the body does not make it equal or implicitly adaptable to `fn(Array<T>) -> R` or a fixed-arity type. Function values, generic substitution, nested types, formatting and cold-library reception retain the fact. Errors, the thread and `suspend` are still matched by their own rules; this does not introduce a C varargs ABI.

#### 2.8.1 Function Error Types and Closures

A throwing function type places `throws(E)` between its parameters and result, as in `fn(string) throws(ParseErr) -> i64`; a Unit-returning type is `fn(string) throws(ParseErr)`. Omitting the clause guarantees no business error. The error clause is part of type identity for function-value assignment, overload resolution, and interface matching. Panic is not an error type.

When parameters, parameter modes, and results meet their existing matching rules, error types are covariant by subset: a non-throwing function can be assigned to any throwing function type, and `throws(A)` can be assigned to `throws(A | B)` or `throws(Error)`. Reverse assignments reject. This adds no general parameter/result variance and performs no implicit error-payload conversion.

A fn lambda with explicit `throws(E)` first checks its body against that clause, then matches an expected type by error subset; the expected type cannot widen its explicit declaration. A closure without an explicit clause uses its expected function type, or infers its errors locally from its own body when there is no expected type. An arrow lambda cannot write the clause. An outer `try` region does not extend into a nested closure body. An `E: Error` generic parameter is inferred from call arguments: a non-throwing argument can infer `E = Never`. A call propagates the complete instantiated error bound. For example, `throws(E | IoErr)` can still raise `IoErr` when `E = Never`.

<!-- xr-source:example 003-2-type-system-example-023 -->
```xray @check
fn map<T, U, E: Error>(xs: Array<T>, f: fn(T) throws(E) -> U) throws(E) -> Array<U> {
    var out: Array<U> = []
    for (x in xs) { out.push(f(x)) }
    return out
}
```
<!-- /xr-source -->

### 2.9 Type Inference

See §7.4 for details. In summary:

<!-- xr-source:example types-inference -->
```xray @id=types-inference @check
var x = 1               // x: i64
var y = 1.5             // y: f64
var z = "hello"         // z: string
var a = [1, 2, 3]       // a: Array<i64>
var m = {"a": 1}    // m: Map<string, i64>
struct Named { name: string }
var p = Named{name: "A"} // p: Named
var f = (x: i64) => x   // f: fn(i64) -> i64 — explicit parameter, inferred return
```
<!-- /xr-source -->

### 2.10 Type Compatibility and Conversion

#### 2.10.1 Implicit Conversion

| From | To | Allowed and condition |
|--|--|--|
| `T` | `T` | ✅ identity |
| `i8 → i16 → i32 → i64` | a wider type on the chain | ✅ lossless widening |
| `u8 → u16 → u32 → u64` | a wider type on the chain | ✅ lossless widening |
| `f32` | `f64` | ✅ lossless widening |
| Integer literal | a unique integer / floating context | ✅ direct typing; the integer target represents it, or the floating target represents it exactly |
| Typed integer | another signedness, a narrower type, or fixed-width ↔ `isize`/`usize` | ❌ explicit `as` required |
| Typed integer | any floating type | ❌ explicit `as` required |
| Typed f64 | any integer type or `f64 → f32` | ❌ explicit `as` required |
| `T` | `T?` | ✅ |
| `i64` / `f64` / `string` / `bool` / `null` | `JSON.Value` | ✅ zero-materialization JSON scalar widening |
| composite type | `JSON.Value` | ❌ `JSON.value(value)` required, and the type must satisfy `JSON.Encodable` |
| `Map<string, JSON.Value>` | `JSON.Object` | ✅ pure-alias identity |
| `null` | `T?` | ✅ |
| Subtype | Supertype (class) | ✅ |

Fixed-field types convert by nominal identity. Matching field sets grant neither an implicit conversion nor an interface implementation. Typed JSON boundaries use structs and explicit `JSON.parse<T>` / `JSON.decodeObject<T>`; schema-less data uses `JSON.Object`.

#### 2.10.2 Explicit `as`

<!-- xr-source:example types-cast -->
```xray @id=types-cast @pending
fn cast(x: JSON.Value) {
    var n = x as i64        // throws TypeError on failure
    var m = x as i64?       // returns null on failure (safe cast)
}
```
<!-- /xr-source -->

Applies to:
- Between number types, and from a number, a `bool` or a `rune` to `string`: `expr as T`.
- Runtime checks from `JSON.Value` to scalar types: `expr as T?`; composite typed decoding uses `JSON.decode<T>` / `JSON.decodeObject<T>`.

`as` does not take a union to a member; see §2.10.3. A value of a parent class does not convert to its child.

Numeric `as` is independent of the host C compiler, optimization level, and VM/AOT backend: integer-to-integer conversion reduces modulo the target width and interprets the same bit pattern with the target signedness; integer-to-f64 and `f64 → f32` use IEEE-754 round-to-nearest, ties-to-even, overflow produces signed infinity, and NaN sign/payload are unspecified until the observable boundaries of §2.3.2; f64-to-integer truncates toward zero and panics with `E0422`, with message `numeric conversion is out of range`, for NaN, infinity, or a value outside the target range.

An integer as operand is typed independently of the target. A direct positive literal (parentheses allowed) above the i64 maximum and at most the u64 maximum retains its u64 source magnitude before reducing to the target width. `18446744073709551615 as i8` is -1; `200 as i8` still wraps explicitly rather than first range-checking the literal as i8.

`expr as T?` is for a `JSON.Value` only; it is not a numeric checked-cast form. Numeric conversions use `expr as T` and follow the deterministic rules above.

#### 2.10.3 `is` Check

<!-- xr-source:example 003-2-type-system-example-026 -->
```xray @check
struct User { name: string }

fn show(v: User | string) {
    if (v is User) {
        print(v.name)       // the compiler narrows v to User in this branch
    }
}
```
<!-- /xr-source -->

Acts only as a type guard; does not change the value.

### 2.11 typeOf / typeName / Type Enum

<!-- xr-source:example 003-2-type-system-example-027 -->
```xray @pending
var value = 42
var kind = typeOf(value)     // returns a Type enum value (represented as i64)
var name = typeName(value)   // returns the type name as a string
```
<!-- /xr-source -->

`Type` enum members:

`Type.i64`, `Type.f64`, `Type.string`, `Type.bool`, `Type.null`,
`Type.Array`, `Type.Map`, `Type.Set`, `Type.Channel`,
`Type.function`, `Type.class`, `Type.struct`, `Type.enum`, `Type.module`, ...

Use `typeName(value)` to obtain the concrete debug name of a value's type.

### 2.12 Metadata and Type Identity Boundary

Xray keeps only the minimal type identity layer by default:

- `typeOf(x)` returns a stable `Type` / `TypeId` for branches, `match`, and analyzer narrowing.
- `typeName(x)` returns a debug/logging type-name string and is a cold-path capability.
- See §13.3 for the current XIR closed-value subset, the Unit/null distinction and unimplemented generic/Error/static-query forms; debug names grant no additional type capability.
- Nominal type checks use `x is T`; do not compare type-name strings.
- Field, method, and constructor enumeration is not a default runtime capability. Structured metadata for serialization, inspect, RPC schema, and similar use cases is generated explicitly by `@derive(...)` or compile-time tooling.

Runtime type queries use `typeOf(value)`, `typeName(value)`, and `TypeId`. Reflection metadata is not exposed as a traversable or callable object graph.

### 2.13 Flow-Sensitive Type Narrowing

> Implementation reference: `src/hir/xhir_tree_infer_flow.inc.c` (facts and control-flow propagation), `src/xir/xxir_source_flow.inc.c` (reads with the narrowed type).

**Narrowing** tightens the **static type** of a binding at a specific control-flow position to a subtype of its declared type. Narrowed types feed member lookup, overload resolution, `match` exhaustiveness, and **code generation**, so narrowing is **semantics**, not a diagnostic optimization: for the same program the VM and AOT backends must compute identical narrowing results.

Rules `N-1` … `N-13` in this section are normative. Each has a conformance case under `tests/compile_errors/narrowing/` or `tests/regression/16_narrowing/`.

#### 2.13.1 Narrowable Subjects

**N-1** Only **simple bindings** narrow, named by a bare identifier: local `var` / `const` bindings, parameters, and a top-level `const` of the current module. A top-level `var` never narrows, because any called function can assign it. A `const` imported from another module never narrows; extract a local binding (N-3) when one is needed.

**N-2** The following positions **never narrow**, even after a null check or an `is` check: field access `p.f`, `this.f`, index `a[i]`, tuple component `t[0]`, call results `f()`, and any other non-identifier expression. A check on such a position determines the type of the check expression itself only; it does not affect later accesses spelled the same way.

> Rationale: only a simple binding has all of its write sites statically enumerable; a top-level `const` has none after its initialization. Fields and elements can change through an alias, another coroutine, or a method call; narrowing them would require place equivalence plus alias invalidation analysis, whose cost and uncertainty exceed the benefit.

**N-3** To get flow sensitivity for a non-narrowable position, extract a local binding first:

<!-- xr-source:example narrowing-extract-binding -->
```xray @id=narrowing-extract-binding @check
class Address { city: string
    init(city: string) { this.city = city } }
class User { address: Address?
    init(address: Address?) { this.address = address } }

fn show(u: User) {
    var addr = u.address          // extract into a simple binding
    if (addr != null) {
        print(addr.city)          // OK: addr is narrowed to Address
    }
}
```
<!-- /xr-source -->

#### 2.13.2 Facts and Operators

**N-4** A condition expression produces **facts** in two directions: a true fact and a false fact. The table below is the complete list; forms not listed produce no facts in either direction. `x` is a narrowable subject (N-1); `e` is any condition expression.

| Condition form | True branch | False branch |
|--|--|--|
| `x: bool` | no type-narrowing fact | no type-narrowing fact |
| `!e` | false fact of `e` | true fact of `e` |
| `(e)` | true fact of `e` | false fact of `e` |
| `x == null` / `null == x` | keep only `null` | remove `null` |
| `x != null` / `null != x` | remove `null` | keep only `null` |
| `x is T` | intersect with `T` | remove the part intersecting `T` |
| `typeOf(x) == Type.K` | keep members of kind `K` | remove members of kind `K` |
| `typeOf(x) != Type.K` | remove members of kind `K` | keep members of kind `K` |
| `e1 && e2` | true facts of `e1` then `e2` | no fact |
| `e1 \|\| e2` | no fact | false facts of `e1` then `e2` |

**N-5 (short-circuit inheritance)** In `e1 && e2`, `e2` is analyzed under the true fact of `e1`; in `e1 || e2`, `e2` is analyzed under the false fact of `e1`. Because `T?` cannot be used directly as a condition (§2.5), this rule makes the two forms below the standard way to work with nullable values:

<!-- xr-source:example narrowing-short-circuit -->
```xray @id=narrowing-short-circuit @check
fn check(a: string?) -> bool {
    if (a != null && len(a) > 0) { return true }     // e2 analyzed with a: string
    if (a == null || len(a) == 0) { return false }   // e2 analyzed with a: string
    return true
}
```
<!-- /xr-source -->

**N-6 (intersection semantics)** True direction of `x is T`: when the declared type is a union, keep the members that intersect `T` (none → `Never`); otherwise the result is `T` when the two intersect and `Never` when they do not. The false direction symmetrically removes the intersecting part. `x is T` treats primitive types, named types, and generic instances alike.

#### 2.13.3 Propagation

**N-7** Facts take effect in: the then / else body of `if`, both arms of a conditional expression `c ? a : b`, the loop-body entry and the code after `while` / `for` (false fact), the right operand of `&&` / `||`, and the code following `assert(c)`.

**N-8 (early exit)** When a branch necessarily terminates (`return` / `throw` / `break` / `continue`), the code after it inherits the opposite-direction fact:

<!-- xr-source:example narrowing-early-return -->
```xray @id=narrowing-early-return @check
fn nameLen(s: string?) -> i64 {
    if (s == null) { return 0 }
    return len(s)                 // s is narrowed to string here
}
```
<!-- /xr-source -->

**N-9 (join)** The type at a join point is the union of the types on all predecessor paths; unreachable predecessors contribute `Never` and are absorbed by the union.

**N-10 (loops)** The type at a loop header is the union of the entry edge and every back edge. A back edge that assigns the binding contributes the assigned expression's type; a back edge that reaches the header **without** an assignment leaves the value unchanged and contributes nothing to the union. An assignment inside the loop body therefore makes the next iteration re-derive the condition narrowing from the joined type, while a narrowing established before the loop survives a body that never writes the binding:

<!-- xr-source:example narrowing-loop -->
```xray @id=narrowing-loop @check
fn drain(first: string?) {
    var cur = first
    while (cur != null) {         // cur is string at loop-body entry
        print(cur)
        cur = null                // back edge contributes null; header re-joins
    }
}
```
<!-- /xr-source -->

#### 2.13.4 Invalidation

**N-11** Narrowing is invalidated by:

1. **assignment** / compound assignment / `++` / `--`: the static type resets to the static type of the assigned expression;
2. the binding itself being passed as a `ref` argument: resets to the declared type. `ref x!`, `ref x.f`, and `ref x[i]` lend only a part of `x` and leave its narrowing in place;
3. after successful consumption of `x`: the binding becomes unusable (§2.14.5);
4. being **assigned inside any closure body**: the binding does not narrow anywhere in the body of the function that declares it, because when the closure runs is unknowable. The rule does not depend on where the closure appears — one written after the narrowing site suppresses it just the same. The diagnostic names this cause; the fix is a fresh binding that is never written. Inside a closure that **captures** the binding, it depends on who can write it while the closure runs (a `defer` block belongs to the function it stands in):
   - a function body **other than** the declaring function and this closure assigns it: the binding does not narrow, because any call may run that body;
   - the declaring function itself assigns it: narrowing is unaffected, because that function waits at its call until the closure returns. When either of the two is a generator the binding does not narrow, because a generator stops at each `yield` and lets the other one go on;
   - only this closure assigns it: the binding narrows, but only up to the next operation that may run a function of the program, because that operation may enter this closure once more. These operations are a call (methods of built-in types and the `Set` constructor included; built-in functions that run no function of the program, such as `print`, `len` and `assert`, and constructors of the other built-in types excepted), `await`, `yield`, `select`, a task `scope`, a struct literal that runs initial values of fields, `for-in` over an iterator or a receiver, a Map literal and reading or writing a Map whose keys have a user-defined type, and leaving a block whose `defer` blocks contain such an operation;
5. apart from the captured bindings of item 4, an ordinary function call does **not** invalidate narrowing — N-1 / N-2 guarantee that no other narrowable subject can be written by a callee.

**N-11.1 (function-body boundary)** Every function body — named function, method, or closure — owns its flow graph: facts from the enclosing body do **not** enter a closure body, and facts inside a closure do not escape it. Re-check inside the closure when narrowing is needed there.

**N-11.2 (`defer` bodies)** A `defer` body runs when its scope ends, so it keeps only the facts that are known where it is registered and still hold then: a `const` binding, and a parameter that nothing in the function writes, stay narrowed; a `var` does not. Facts inside the body do not escape it.

<!-- xr-source:example narrowing-invalidation -->
```xray @id=narrowing-invalidation @check
fn f(input: string?) {
    var a = input
    if (a != null) {
        print(len(a))             // OK
        a = null                  // assignment invalidates the narrowing
        print(a ?? "")            // must be unwrapped again
    }
}
```
<!-- /xr-source -->

#### 2.13.5 Narrowing and Null Diagnostics

**N-12** When the static type of a receiver can still be `null` (including a type that is always `null`), member access, indexing, calls, arithmetic, `len()`, and iteration all report `E0379` (`XR_ERR_ANALYZE_POSSIBLY_NULL`); see §18.2. Three exceptions: `==` / `!=`, which is how narrowing starts; `&&` / `||`, whose operands are checked as conditions; and **string concatenation** — when either side of `+` is a `string`, a null operand renders as `"null"` per §2.5.

**N-13** There are exactly three unwrapping forms, each independent of N-4:

- `x!`: takes the exact element type and value from one outer Optional layer; outer absence produces a null-unwrap panic, which is **not** undefined behavior. It does not recursively unwrap an Optional element;
- `x ?? d`: inspects only the outer layer, taking its payload when present and evaluating d only when absent. Its result is checked under the expected context and ordinary type rules without flattening an Optional payload;
- `x?.f`: optional chaining with **whole-chain short-circuit**; the optional access adds one Optional layer around its result and preserves any Optional already in that result (§3.6).
### 2.14 Values, Identity, and Borrows

This section defines language contracts determined by declared types, parameter modes, and intraprocedural dataflow. Layout, reference counting, and COW are implementation mechanisms and must not change source legality. Built→Checked checks these rules; specialization operates on Checked and is rechecked before Lowered selects concrete copy, detachment, and release operations. See §17 for implementation qualification of complete declaration families. Freezing a specification is not completion of its implementation.

#### 2.14.1 Logical values and identity boundaries

Array / Map / Set / string, copyable structs, enums, tuples, and anonymous records copy by value. A copy is a distinct logical value. Implementations may share immutable storage or use COW, but mutation of value-semantic components through one copy must not change another. An Array returned by a call obeys the same contract; callers need not inspect the callee body to prove storage uniqueness.

`copy x` makes its value where it is evaluated: every Array / Map / Set in the result has storage of its own, however deep it lies. Its time and memory grow with the data, and the first write afterwards copies nothing. Strings never change and may still be shared, and class instances, channels and other values with an identity stay the same ones. A snapshot taken with `=` is the opposite: taking it does not depend on the amount of data, and the two values part at the first write.

Class instances and synchronized objects have identity. A copied reference still names the same object; recursive aggregate copying stops at that boundary. Copying an Array of class elements therefore does not copy the class objects. Object-state mutation may be visible through other references, while replacing an Array element affects only that array's logical value.

`const` fixes the binding and its value-semantic components, not the entire reachable graph. `const xs = [Counter()]` prevents replacing or appending array elements through `xs` but does not freeze Counter's identity state. When the path of a write or a `ref` goes through an object, whether it may change is decided from that object's field on, so `xs[0].log.push(x)` is allowed. Object methods and synchronized APIs retain their own contracts. Sharing across execution boundaries depends on the complete type's Sendable property; neither `const` nor atomic reference counting proves it.

#### 2.14.2 Initialization, permissions, and borrow facts

At each program point the following must be proved separately:

| Fact | Required condition |
|--|--|
| Initialization and consumption state | A read requires complete initialization; operations needing ownership cannot use a consumed or possibly consumed value |
| Place permission | A write requires a writable destination; READ parameters and the value-semantic components of `const` cannot be written directly |
| Value and declaration contract | Type, copy or consumption capability, parameter mode, storage, and return permissions satisfy the declaration |
| Active borrows | Access does not conflict with a live shared or exclusive borrow, whose source and lifetime remain valid |

Initialization and consumption are control-flow facts, permissions come from bindings and declarations, and borrows protect specific places and necessary paths. These proofs cannot substitute for each other. Missing a required proof is an error, but uniqueness of an Array backing store is not a language admission condition for ordinary assignment, saving a copy, returning, or mutation. Non-nullable Arrays still require explicit initialization (§5.1.1).

#### 2.14.3 Ordinary copies and storage sharing

A binding that owns a value gives logical copies without a word, except that a type declared `move` has no copies at all (§5.4.3): `var b = a`, returning an Array of the function itself, and storing it in another permitted container or aggregate. They do not create a language-level alias to the source array's mutable storage, do not permanently mark its binding `ESCAPED`, and do not require other copies to die before the source can be mutated. Backing-store uniqueness may only optimize away detachment or copying.

<!-- xr-source:example 003-2-type-system-example-033 -->
```xray @run
var a = [1, 2, 3]
var b = a
const snapshot = a
b[0] = 9
a.push(a[0])                 // evaluate arguments before exclusive receiver access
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

When a conditional expression, `match` or `??` supplies a value to keep, each possible result is checked at its own source and with its own type. The rules for borrows, unique values and large copies apply to each arm even when the result is a union.

**Keeping a borrowed container takes a word.** What a function reads through an ordinary or `ref` parameter, a receiver or a `ref` name belongs to somebody else, and so do its fields, elements, loop variables, pattern bindings, view elements and the result of `map.get(key)`. When such a value has an Array / Map / Set / `JSON.Value` in it (also inside a struct, an enum, a tuple or a nullable value, and also as the value of a type parameter), giving it a new name, returning it, storing it in a variable, a field, an element or a new value, handing it to a task, a thread or a `provide`, and using it in an escaping function value (a closure, or a method taken as a value) must say what is meant, or report `E0383`:

| Form | Meaning |
|--|--|
| `const name = ref x` | Use it in place, without a copy (§5.1.4) |
| `copy x` | A value of its own |
| a parameter declared `move` | The caller gives its value away, and the function owns it (§5.2.4) |

Numbers, bool, string, function values, class references and aggregates of only these that take no more than 128 bytes can be kept directly. An object owns its fields: reading `store.items` gives a snapshot without a word. The caller owns what a function, a method or a computed property returns. The `..rest` of an array pattern is a new array, and only its elements are borrowed.

<!-- xr-source:example types-lent-container -->
```xray @id=types-lent-container @error=E0383
fn sorted(xs: Array<i64>) -> Array<i64> {
    var result = xs             // error: xs is borrowed; write copy xs
    result.sort()
    return result
}

print(sorted([2, 1]))
```
<!-- /xr-source -->

<!-- xr-source:example types-lent-container-kept -->
```xray @id=types-lent-container-kept @run
class Store {
    items: Array<i64>
    init(items: move Array<i64>) { this.items = items }   // takes the caller's array over
}

fn sorted(xs: Array<i64>) -> Array<i64> {
    var result = copy xs        // a value of its own
    result.sort()
    return result
}

fn total(rows: Array<Array<i64>>) -> i64 {
    var sum = 0
    for (row in rows) {
        const cells = ref row   // used in place, not copied
        for (cell in cells) { sum += cell }
    }
    return sum
}

fn main() {
    const xs = [2, 1]
    const same = xs             // main owns xs, so no word is needed
    print(sorted(xs), same, total([xs, [3]]), Store(copy xs).items)
}

main()
```
```output
[1, 2] [2, 1] 6 [2, 1]
```
<!-- /xr-source -->

**A large value is kept with a word.** Each copy moves all the bytes that the value itself takes, so a value of more than **128 bytes** never gets a second one without a word. When a name, a field, an element, a pattern binding or `map.get(key)` has such a value already, giving it another name, storing it in a variable, a field, an element or a new value, taking it apart, and handing it to a `move` parameter, a task, `provide` or `yield` say what is meant. A borrowed one cannot simply be returned or used by an escaping closure either. Anything else is `E0330`:

| Form | Meaning |
|--|--|
| `const name = ref x` | use it in place, without a copy (§5.1.4) |
| `move x` | give the variable of this function away |
| `copy x` | get a value of its own |
| `Grid{...x}` | get one field by field, possibly with some fields changed. Container fields are snapshots |

Reading a field or an element, changing the value in place, passing it to an ordinary or a `ref` parameter, returning a variable of the function itself, and using a literal or the result of a constructor or a call directly are not limited by this rule. A borrowed value that also has a container is still `E0383`, as above.

The bytes are counted with this table. It is a rule of the language, the same on every target, and says nothing about how the compiler lays a value out:

| Type | Size in bytes |
|--|--|
| `bool`, `i8`, `u8` | 1 |
| `i16`, `u16` | 2 |
| `i32`, `u32`, `f32`, `rune` | 4 |
| `i64`, `u64`, `isize`, `usize`, `f64` | 8 |
| `[T; n]` | `n` times `T` |
| struct, tuple | the sum of all fields, private ones included, without the gaps that alignment leaves. A struct with `align(n)` is rounded up to a multiple of `n` |
| enum, union, `T?` | the largest case plus 1 |
| any other type, such as string, a container, a class, an interface, a function value, a channel or a task | 8, without what it refers to |

<!-- xr-source:example types-large-value -->
```xray @id=types-large-value @error=E0330
struct Grid { cells: [i64; 17] }

fn main() {
    var a = Grid{cells: [1; 17]}
    const b = a                 // error: 136 bytes; write ref a, move a or copy a
    a.cells[0] = 5
    print(b.cells[0])
}

main()
```
<!-- /xr-source -->

<!-- xr-source:example types-large-value-kept -->
```xray @id=types-large-value-kept @run
struct Grid { cells: [i64; 17] }

fn sum(grid: Grid) -> i64 {    // an ordinary parameter only borrows
    var total = 0
    for (i in 0..len(grid.cells)) { total += grid.cells[i] }
    return total
}

fn main() {
    var a = Grid{cells: [1; 17]}
    const view = ref a          // used in place
    print(sum(view), view.cells[3])
    const b = copy a            // a second one
    a.cells[0] = 5
    const c = Grid{...a}        // a second one as well
    const d = move a            // a is gone from here on
    print(b.cells[0], c.cells[0], sum(d))
}

main()
```
```output
17 1
1 5 21
```
<!-- /xr-source -->

A copy must acquire independently releasable result ownership; failure must not publish a partially initialized result. Self-assignment and reading an element before replacing or appending it must preserve this responsibility, without double release or access to freed storage caused by physical sharing. Evaluation follows §3.0 E2/E5. Copy or automatic-move optimizations must not change the established order of errors, destruction, or external side effects.

#### 2.14.4 Place borrows and captures

A `ref` parameter, and a `var` name declared with `ref` (§5.1.4), is an exclusive writable place borrow; a `const` name declared with `ref` is a shared read-only one. E2 evaluates the receiver and all arguments before establishing the `ref` borrow and entering the callee. Conflicting access through another path is forbidden while it is live. The same rules hold for a container that a reading parameter borrows, from the evaluation of that argument on. When a call lends a module-level `var`, a variable that a closure captures, or part of one, neither the callee nor any function it calls, creates, dispatches to or iterates, nor any function value it receives and may invoke, may read or write that binding by name; a call whose executed code cannot be fully determined is rejected as well. A generator that is given up at a `yield` runs its registered cleanups (§3.16.3). A function counts as running them wherever it ends an Iterator: by writing over it, at the end of a scope, or by removing it from a container. What is written through a `ref` parameter is in its place before the old contents end. So if the function does not use the parameter afterwards, the cleanups of the old contents may use that same place. Assignment still follows E5: location subexpressions, index, right-hand side, then storage. COW implementation does not change that order.

While a class field is lent, a function may run a function value that it received, or pass it to a function that runs it. Such a function asks something of the function that it is given: to leave this field of this class alone. The compiler derives this from the body, and it is part of the public contract of the function. Each call checks the function that it passes, and rejects one that may access the field and one that is not known (`E0382`). Objects of one class are not told apart, and a default argument counts as not known. Only a call that names the callee can check this, so a function that asks for it cannot be a function value, implement a method of an interface, or override a method that does not ask for the same. While a module variable is lent, no received function value may run. Rule 6 of §2.4.2 applies as well, which is why `each` below is marked `@strict(suspend)`.

<!-- xr-source:example types-field-lent-to-callback -->
```xray @id=types-field-lent-to-callback @error=E0382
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

Every `ref` argument and `ref` receiver in one call must be pairwise non-overlapping. Same-root paths diverging into different struct or class fields at the same level are disjoint. Equal paths and prefix paths overlap. An index never proves disjointness, even between different constants: same-root paths that differ only at indices overlap, so array exchange uses `swap(i, j)`; paths that split into different fields after an index are disjoint, such as `items[0].a` and `items[1].b`. Different roots that reach the same field of one class are rejected as overlapping, because nothing proves at compile time that the objects differ; different fields are disjoint. Other different roots are disjoint. A value that a reading parameter of the same call borrows where it is may not overlap a `ref` argument either, as in `f(box, ref box)` or `JSON.set(root, path, root)`; store what is read in a `const` first.

`for (ref …)` exclusively borrows its container for the entire loop. The body cannot access the container through another path or change its length. Ordinary `for-in` preserves snapshot semantics. Overlap and conflicting access use `E0382`. Qualification of reference iteration is specified in §17.

Shared `Slice` and exclusive `MutSlice` borrows follow §2.4.2. Class-field borrows additionally retain the object, and their conflicts are decided at compile time. Sharing a backing store cannot remove these rules. Conversely, ordinary Array logical copies do not become borrows merely because they share backing storage.

Ordinary closures capture outer `var` bindings through shared cells; `const` and ordinary READ parameters of copyable non-view types are captured by value, and an escaping closure cannot use a borrowed container or a large borrowed value (§2.14.3). Shared-cell identity must not be disguised as a temporary non-escaping loan; its storage and release responsibilities remain explicit. A variable captured through a shared cell can be lent, but while the borrow is live no closure that uses it may run and nothing may suspend (§2.4.2). View captures and borrowing callbacks require the explicit contracts in §2.4.2, not guesses from a callee body or argument syntax.

#### 2.14.5 Consumption and unadmitted surfaces

A consuming parameter transfers ownership and final destruction responsibility for copyable types, including Array, as well as noncopyable resources. A method cannot take over its receiver (§5.4). The declaration determines ownership acquisition, independently of the concrete ABI. A container that exists already is handed to a consuming parameter with `move` or `copy` (§5.2.4), while a copyable value without one is passed as it is and stays usable; `move x` guarantees transfer without copying and invalidates the source binding until reinitialization. Consuming it again in a loop without reinitialization on every relevant path must be rejected. READ and `ref` parameters are borrows and cannot themselves be consumed. A rejected operation must not incorrectly mark a valid source as consumed.

Standalone `move x` accepts only an initialized local variable, local constant or consuming parameter binding of the current function; the top-level statements can also move the bindings of the entry file (§5.2.8). Fields, indexes, call results, bindings of library modules and READ/ref parameters are not valid sources, and an active borrow prevents transfer. All nontrivial values may be explicitly moved; trivial scalars are also allowed, with an optional no-benefit diagnostic. `copy array` uses prefix-expression syntax, and ordinary Array copying retains a logical copy. The general type-position `const T` form is removed and creates no type identity or conversion. See §17 for current declaration-family qualification: these language rules do not admit unfinished consumption, view or resource entry points.

The compiler may move implicitly at the last owning use on every path. Implicit movement and explicit `move` have the same observable result. Binding and temporary release timing is specified in §16.8, with current qualification in §17.

#### 2.14.6 Struct-field copying and initialization

A copyable struct copies fields according to their declared types. Array / Map / Set and other container fields preserve logical copies, string retains immutable value semantics, and class or synchronized fields copy identity references only. A struct must not be rejected merely because it contains an Array, another owned container, or a class reference. Nor may a struct with class fields be described as a wholly independent reachable graph.

Fields still satisfy ordinary storage, initialization, and copyability requirements. Views cannot enter ordinary user aggregates. A noncopyable field or payload requires its containing struct / enum to be noncopyable, with that declaration family admitted separately. A non-nullable Array field cannot be unconditionally zero-initialized; default construction must obey §5's field rules.

### 2.15 Worked Examples

Self-contained programs that run as-is and pass `xray check` (comments show the real output).

Arrays:

<!-- xr-source:example 003-2-type-system-example-034 -->
```xray @run
fn main() {
    var nums = [1, 2, 3]
    nums.push(4)
    print(nums)          // prints [1, 2, 3, 4]
    print(len(nums))     // prints 4
    var doubled = nums.map(fn(x: i64) -> i64 { return x * 2 })
    print(doubled)       // prints [2, 4, 6, 8]
    var evens = nums.filter(fn(x: i64) -> bool { return x % 2 == 0 })
    print(evens)         // prints [2, 4]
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

Maps and Sets:

<!-- xr-source:example types-map-set-usage -->
```xray @id=types-map-set-usage @run
fn main() {
    var scores = {"alice": 95, "bob": 88}
    scores.set("carol", 77)
    print(scores.get("alice") ?? 0)   // prints 95
    print(len(scores))                 // prints 3

    var seen = Set<i64>()
    seen.add(1)
    seen.add(2)
    seen.add(2)
    print(len(seen))          // prints 2
    print(seen.contains(1))   // prints true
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



Nullable types with `??`:

<!-- xr-source:example 003-2-type-system-example-036 -->
```xray @run
fn main() {
    var name: string? = null
    print(name ?? "anonymous")   // prints anonymous
    var city: string? = "NYC"
    print(city ?? "unknown")     // prints NYC
}

main()
```
```output
anonymous
NYC
```
<!-- /xr-source -->
<!-- /xr-spec:en -->
