---
id: spec.13_built_in_functions
order: 014
---

<!-- xr-spec:cn -->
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
```xray @id=builtin-typeOf-is @pending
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
```xray @id=builtin-exchange @run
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
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 13. Built-in Functions

> Implementation reference: `src/hir/xhir_tree_infer_builtin.inc.c` (signatures), `src/xir/xcore_declarations.xr` (assertions), `stdlib/prelude/` (functions written in Xray), `src/runtime/native/` (runtime operations).

These global functions and built-in constructor/static functions are usable without any `import`. In the tables below, `value` denotes "any runtime value"; it is a documentation placeholder rather than a writable source-language type.

### 13.1 I/O and Debugging

| Function | Signature | Description |
|--|--|--|
| `print` | `(...values) -> ()` | print to stdout, appending exactly one newline; arguments are separated by exactly one space; `print()` writes just the newline. One call is one indivisible group: every argument is evaluated left to right exactly once, then all of them are rendered, then the group is written in a single act |
| `dump` | `(value, indent?) -> ()` | structured debug output |
| `len` | `(value) -> i64` | length of strings, containers, Range, Slice, and other `Lengthable` values; `JSON.Value` is not `Lengthable` |

For structs and classes implementing `Stringable`, `print` uses the same `toString()` as string interpolation. Conversions run in order after argument evaluation and never evaluate an argument twice.

### 13.2 Type Conversion

| Function | Signature | Description |
|--|--|--|
| `x as T` | `numeric -> T` | explicit numeric conversion among the 12 exact scalar types; `T` is `i8` / `i16` / `i32` / `i64` / `u8` / `u16` / `u32` / `u64` / `f32` / `f64` / `isize` / `usize` |
| `i64.parse(s)` | `(string) throws(NumberParseError) -> i64` | strict decimal integer parse; throws `NumberParseError` on failure |
| `i64.tryParse(s)` | `(string) -> i64?` | strict decimal integer parse; returns `null` on failure |
| `f64.parse(s)` | `(string) throws(NumberParseError) -> f64` | strict decimal floating-point parse; throws `NumberParseError` on failure |
| `f64.tryParse(s)` | `(string) -> f64?` | strict decimal floating-point parse; returns `null` on failure |
| `bool.parse(s)` | `(string) throws(NumberParseError) -> bool` | strict boolean text parse; throws `NumberParseError` on failure |
| `bool.tryParse(s)` | `(string) -> bool?` | strict boolean text parse; returns `null` on failure |
| `string(x)` | `(value) -> string` | convert to string; `rune` converts to a one-scalar string |
| `rune(n)` | `(i64) -> rune` | construct a Unicode scalar from i64; negative, surrogate and out-of-range values trigger range panic E0422 |
| `copy x` | `(position) -> logical copy` | Explicit logical copy leaving the source position unchanged; ordinary values use COW by default, identity values copy references, and noncopyable values reject. Borrowed views require an independent owner `Array<T>` under §2.4, without copying borrow authority |

`i64.parse` / `i64.tryParse` / `f64.parse` / `f64.tryParse` consume the whole string. Surrounding whitespace and a leading sign are accepted; `f64` additionally accepts a fractional part and exponent, with at least one digit across the integer and fractional parts (`.5` and `1.` are valid). Trailing residue, hexadecimal input, `inf` / `nan`, and out-of-range integers fail. `parse` throws `NumberParseError`: `InvalidSyntax` when the text does not match the grammar, and `OutOfRange` when integer text matches it but does not fit `i64`; `f64.parse` throws only `InvalidSyntax`. `tryParse` returns `null` in both cases. Numeric conversions use explicit `as`; text parsing is not a numeric cast.

`bool.parse` / `bool.tryParse` also consume the whole string: leading and trailing spaces, tabs, line breaks and carriage returns are accepted, the word is case-sensitive, and only `true` and `false` are admitted; every other text (including `TRUE`, `1` and the empty string) fails. Boolean text has no numeric range, so `OutOfRange` never arises. The language has no `bool(x)` truthiness conversion: test truth with an explicit comparison (`n != 0`, `len(s) != 0`, `x != null`, `flag ?? false`), and turn text into a bool only through these two parsers.

`f64` text parsing uses the same exact integer conversion kernel as decimal literals, rounding once to binary64 with nearest / ties-to-even. Gradual underflow preserves negative zero; a syntactically valid decimal magnitude that overflows produces signed infinity. The grammar still rejects `inf` / `nan` spellings, independently of libc, locale, or the host floating-point rounding environment. Surrounding ASCII whitespace and the runtime text grammar without underscores are checked separately; literal digit separators do not extend the text grammar.

Current XIR admits `i64.tryParse`, `f64.tryParse` and `bool.tryParse` through their governed static declarations. Ordinary Source, explicit comptime, VM, and generated C11 share the exact conversion and Nullable Value constructor. Invalid syntax constructs owned None; valid syntax constructs owned Some. Both may allocate. Allocation, retain, or finite-work failure keeps its actual failure identity rather than becoming `null`, and publishes no partial output. Lexical shadowing is checked before declaration binding; a method spelling grants no native authority. `i64.parse`, `f64.parse` and `bool.parse` are throwing functions over the matching `tryParse`; a caller handles or declares the error as for any call. This admission does not imply support for other numeric conversions or complete JSON.

### 13.3 Type Checking

| Function / expression | Signature | Description |
|---|---|---|
| `typeOf(x)` | `(value) -> Type` | returns a stable TypeId / `Type.xxx` value |
| `typeName(x)` | `(value) -> string` | returns the debug/logging type-name string |
| `typeName<T>()` | `() -> string` | returns the name of static type `T` |
| `x is T` | expression | runtime type check; the analyzer may narrow types |

The current XIR value-query subset admits `typeName(value)` only when no lexical or module binding shadows the builtin. One ordinary READ argument is evaluated once under normal semantics. Admitted scalars and Atomic use shared type names; Unit is `()`, while bare or grouped null is `null`. Top-level Array/callable values report `Array`/`function`; concrete nominal values report their declaration name and closed type arguments, with Array arguments showing their element type. A present Nullable reports the element's family or nominal name; none reports `null`. Name bytes belong to the receiving owner. The 256-byte name and 32-level recursion limits report budget failure without truncation.

Generic Array<T>/callable<T> family names are available at the definition. Queries of T itself, nominal types with open arguments and T?, concrete dynamic enum names through Error existentials, `typeName<T>()` and full reflection remain unimplemented. This admission boundary preserves those legal language forms. Their later implementation must retain the query in Checked, specialize and recheck it without revisiting AST to invent capabilities. The query grants no visibility, construction or constraint authority.

The global read-only environment values are not functions: `__file__` and `__dir__`. They are initialized for a real file/project entry. Use `os.args()` for program arguments (§16.5).

<!-- xr-source:example builtin-typeOf-is -->
```xray @id=builtin-typeOf-is @pending
var x = 42
print(typeOf(x) == Type.i64)    // true
print(typeName(x))              // "i64"
print(x is i64)                 // true
// typeOf(x) == "i64"           // compile error: use Type.i64 or typeName(x)
```
<!-- /xr-source -->

### 13.4 Coroutines

Coroutine launch and single-task waiting are syntax, not global functions: `go`, `await`. Waiting on several tasks uses the library functions `Task.all`, `Task.first`, `Task.firstSuccess` and `Task.timeout`; yielding and cancellation checks use `Task.yieldNow()`, `Task.checkpoint()` and `Task.isCancelled()` (§10.3, §10.4, §10.10). For sleeping, use `time.sleep(ms)`.

### 13.5 Program invariants

| Function | Signature | Behaviour |
|---|---|---|
| `assert(cond, msg?)` | `(cond: bool, msg: string = "") -> ()` | A false condition causes a fatal panic (`E0445`) |

Evaluate the condition and message once in source order, including the message on success. Explicit null, nullable strings and non-string values are invalid. Diagnostics use the evaluated message bytes and length, preserving embedded zero bytes. The diagnostic layer supplies the code, location and prefix. See §12.3 for test expectations.

### 13.6 Container Constructors and Static Functions

| Function | Description |
|--|--|
| `Array()` / `Array(n)` / `Array(n, value)` | create an empty array, an array of the given length whose elements take the default value of their type (§5.1.1), or a value-filled array |
| `Array.from(iterable)` | create an array from a string / Array / Set / Map |
| `Array.range(start, end)` | inclusive integer array `[start, ..., end]` |
| `Array.withCapacity(n)` | array with `length=0` and `capacity=n` |
| `Map()` | empty Map |
| `Map.from(entries)` | Map from `[key, value]` pair array |
| `Map.from(keys, values)` | Map from key array and value array |
| `Set()` / `Set(array)` | empty Set or Set from an array |
| `Set.from(iterable)` | Set from a string / Array / Set |
| `Set.range(start, end)` | inclusive integer Set |

JSON uses `JSON.parse<T>` / `JSON.parseObject` / `JSON.value` / `JSON.stringify`; DateTime uses factory functions in the `datetime` module.

### 13.7 Taking the old value out

| Function | Signature | Description |
|---|---|---|
| `exchange(ref place, next)` | `<T>(place: ref T, next: move T) -> T` | puts `next` in `place` and returns the value that was there |

`place` is anything that a `ref` parameter accepts (§5.2.4): a `var`, a field, an element or a borrowed name. It has a valid value at every moment, and the old value belongs to the caller. `move` takes only a whole variable (`E0397`); use `exchange` for the value of a field or an element. It does not synchronize threads. A declaration of the program with the name `exchange` wins.

<!-- xr-source:example builtin-exchange -->
```xray @id=builtin-exchange @run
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
<!-- /xr-spec:en -->
