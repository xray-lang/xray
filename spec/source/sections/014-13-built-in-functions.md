---
id: spec.13_built_in_functions
order: 014
---

<!-- xr-spec:cn -->
---

## 13. 内置函数 (Built-in Functions)

> 实现参考：`src/ir/xi_lower_expr.c`、`src/vm/xvm_dispatch_*.inc.c`、`src/runtime/object/builtins/`、`src/frontend/analyzer/xanalyzer_builtins.c`。

不需要 `import` 即可使用的全局函数和内置构造/静态函数。下列表格中的 `value` 表示“任意运行时值”，只是文档占位符，不是源码中的类型名。

### 13.1 I/O 与调试

| 函数 | 签名 | 说明 |
|--|--|--|
| `print` | `(...values) -> ()` | 输出到 stdout，追加恰好一个换行；多参以恰好一个空格分隔；`print()` 只输出换行。一次调用是一个不可分割的组：所有参数先从左到右各求值一次，再全部渲染，最后一次性写出 |
| `dump` | `(value, indent?) -> ()` | 结构化调试输出 |
| `len` | `(value) -> i64` | 查询实现 `Lengthable` 的 string、容器、Range、Slice 等长度；`JSON.Value` 不实现 `Lengthable` |

### 13.2 类型转换

| 函数 | 签名 | 说明 |
|--|--|--|
| `x as T` | `numeric -> T` | 在 12 个 exact scalar 类型间做显式数值转换；`T` 必须是 `i8` / `i16` / `i32` / `i64` / `u8` / `u16` / `u32` / `u64` / `f32` / `f64` / `isize` / `usize` |
| `i64.parse(s)` | `(string) -> i64` | 严格解析十进制整数；失败抛异常 |
| `i64.tryParse(s)` | `(string) -> i64?` | 严格解析十进制整数；失败返回 `null` |
| `f64.parse(s)` | `(string) -> f64` | 严格解析十进制浮点数；失败抛异常 |
| `f64.tryParse(s)` | `(string) -> f64?` | 严格解析十进制浮点数；失败返回 `null` |
| `bool.parse(s)` | `(string) -> bool` | 严格解析布尔文本；失败抛异常 |
| `bool.tryParse(s)` | `(string) -> bool?` | 严格解析布尔文本；失败返回 `null` |
| `string(x)` | `(value) -> string` | 转为字符串；`rune` 转为单 scalar 字符串 |
| `rune(n)` | `(i64) -> rune` | 从 i64 构造 Unicode scalar；负数、surrogate 或越界值触发范围 panic E0422 |
| `chr(n)` | `(i64) -> string` | Unicode 码点转单 scalar 字符串 |
| `copy x` | `(position) -> logical copy` | 显式逻辑复制，源位置不变；普通值默认使用 COW，身份值复制引用，不可复制值拒绝。借用视图须按 §2.4 物化独立 owner `Array<T>`，不能复制借用权限 |

`i64.parse` / `i64.tryParse` / `f64.parse` / `f64.tryParse` 都解析整个字符串：允许首尾空白与前导符号，其余必须符合十进制文法；`f64` 额外接受小数部分和指数，整数与小数部分合计有一位数字即可（`.5` 与 `1.` 都能解析）。尾部残留、十六进制、`inf` / `nan` 以及越界整数都解析失败。`parse` 用 typed error channel 报错，`tryParse` 返回 `null`。数值之间的转换只能写成显式 `as`，文本解析不经过数值 cast。

`bool.parse` / `bool.tryParse` 同样解析整个字符串：允许首尾的空格、制表符、换行与回车，区分大小写，只接受 `true` 与 `false`；其余文本（包括 `TRUE`、`1` 和空串）解析失败。布尔文本没有数值范围，因此不产生 `OutOfRange`。语言不提供 `bool(x)` 真值转换：判断真假写显式比较（`n != 0`、`len(s) != 0`、`x != null`、`flag ?? false`），文本转布尔只经过这两个解析函数。

`f64` 文本解析复用字面量的同一精确整数转换核，以 nearest / ties-to-even 一次舍入到 binary64；渐进下溢保留负零，合法十进制幅度溢出产生带符号无穷。文法仍拒绝 `inf` / `nan` 拼写，不依赖 libc、locale 或宿主浮点舍入环境。运行时文本的首尾 ASCII 空白与无下划线文法分别验证，字面量的数字间下划线规则不授予文本解析。

当前 XIR 的 `i64.tryParse`、`f64.tryParse` 与 `bool.tryParse` 由各自受治理的静态声明准入；普通 Source、显式 comptime、VM 与生成 C11 共享同一精确转换和 Nullable Value 构造。语法无效构造拥有式 None，成功构造拥有式 Some；两者都可能分配。分配、retain 或有限 work 失败保持真实失败身份，不折叠成 `null`，失败不发布部分输出。声明在词法遮蔽检查后绑定；方法拼写不自行授予 native 权限。`i64.parse`／`f64.parse`／`bool.parse` 三行是目标表面，三者都要经 typed error channel 抛错，而该通道尚未接入 XIR，所以当前被拒绝；此项准入不代表其他数值转换或完整 JSON 已实现。

### 13.3 类型检查

| 函数 / 表达式 | 签名 | 说明 |
|---|---|---|
| `typeOf(x)` | `(value) -> Type` | 返回稳定 TypeId / `Type.xxx` 值 |
| `typeName(x)` | `(value) -> string` | 返回调试/日志用类型名字符串 |
| `typeName<T>()` | `() -> string` | 返回静态类型 `T` 的名称 |
| `x is T` | 表达式 | 运行时类型检查，分析器可做类型窄化 |

当前 XIR 值查询子集只准入未被词法或模块绑定遮蔽的 `typeName(value)`，实参是一个普通 READ 值并按普通语义求值一次。已准入标量、Atomic/PanicInfo 使用共享类型名；Unit 为 `()`，裸 null 与括号 null 为 `null`。Array/callable 顶层返回 `Array`/`function`，具体名义类型显示声明名与闭合类型参数，参数中的 Array 显示元素类型。Nullable present 返回 element 的家族或名义名，none 返回 `null`。结果字符串进入接收 owner；名称上限 256 字节、递归上限 32 层，超限报告预算失败，不截断。

普通泛型 Array<T>/callable<T> 的家族名在定义处可得；T 自身、含开放参数的名义类型及 T? 的完整查询、Error existential 的具体动态 enum 名、`typeName<T>()` 与完整反射仍未接通。这是当前实现准入边界，保留上述合法语言形式；后续须在 Checked 上保留查询、特化并复验，不回到 AST 补造能力。查询不授予可见性、构造或约束权限。

全局只读环境值不是函数：`process`（入口参数/文件/目录信息）、`__file__`、`__dir__`。它们由真实文件/项目入口初始化；纯 `eval` 场景中 `process` 可为 `null`。

<!-- xr-source:example builtin-typeOf-is -->
```xray @id=builtin-typeOf-is
var x = 42
print(typeOf(x) == Type.i64)    // true
print(typeName(x))              // "i64"
print(x is i64)                 // true
// typeOf(x) == "i64"           // compile error: use Type.i64 or typeName(x)
```
<!-- /xr-source -->

### 13.4 协程

协程启动和单任务等待是语法而不是全局函数：`go`、`await`。等待多个任务使用 `Task.all`、`Task.first`、`Task.firstSuccess`、`Task.timeout` 库函数，让出与取消检查使用 `Task.yieldNow()`、`Task.isCancelled()`（§10.3、§10.4、§10.10）。休眠使用 `time.sleep(ms)`。

### 13.5 断言（测试用）

| 函数 | 签名 | 说明 |
|---|---|---|
| `assert(cond, msg?)` | `(cond: bool, msg: string = "") -> ()` | false 产生 assertion panic |
| `assertEqual<T: Equal>(a, b, msg?)` | `(a: T, b: T, msg: string = "") -> ()` | 普通 TYPE 参数，在定义处证明 Equal 的同T比较 |
| `assertThrows(action, msg?)` | `(action: fn() -> R, msg: string = "") -> ()` | 仅期望 action 调用的 typed error |
| `assertPanics(action, msg?)` | `(action: fn() -> R, msg: string = "") -> ()` | 仅期望 action 调用的 panic |

`msg?` 只表示可以省略，不表示 `string?`；显式 null、可空字符串及非字符串均非法。
条件/action 表达式和消息按源序各求值一次，成功路径也求值消息；省略使用唯一默认参数机制。
条件断言失败时，`PanicInfo.message` 精确保存已求值的 `msg` 字节与长度；省略消息得到空字符串。
错误码、源码位置及显示前缀由诊断层单独呈现，不拼入该消息，不截断或按 C 字符串终止符读取。
`R` 是 builtin 从已检查 callable 签名取得的精确结果变量，不是普通源码泛型形参或 `any`。
Unit action 类型写 `fn()`，零 payload，不创建普通结果槽；其它结果须满足已准入的
可复制、可保存结果合同。正常返回先销毁结果恰好一次，再产生缺失期望的 assertion panic。
视图及不可复制结果须待各自返回合同准入，不放宽普通泛型 Unit 或存储规则。

保护域是恢复边界（§8.2.1），只包括 action 调用及清理，action/msg 表达式本身的失败不在域内。typed error/panic
不同；OOM、LIMIT、取消及 provider/ABI/准入失败不能使断言成功。未知 callable 效应保持未知，
不凭具体实例函数体补承诺；词法绑定优先于 builtin 名称。assertEqual 的完整能力及类型域
按定义处约束合同逐族准入，无约束 T 不在特化时获得深比较权限。普通相等与容器键等价保持
区别；含 NaN 的数组即使共享 backing 也遵守逐元素关系，memcmp 须有额外 bytewise 证明。
首个有限 Equal 域为 bool、八种定宽整数、f32/f64、string 和递归 Array<T: Equal>，
详见 §9.2/§17.33；普通 ==、!= 与本断言使用同一关系和证明。Equal 不授自反性或键等价，
也不是 Equatable 别名。a、b、msg 各按源序求值一次，成功也求值消息；仅正常比较得到 false
才触发 assertion panic，比较 OOM/LIMIT 保持资源通道。完整相等能力域与正式实现资格仍未完成。
本节是声明合同，不代表 §17 尚未准入的断言执行族已实现。

### 13.6 容器构造与静态函数

| 函数 | 说明 |
|--|--|
| `Array()` / `Array(n)` / `Array(n, value)` | 创建空数组、指定长度数组或填充值数组 |
| `Array.from(iterable)` | 从 string / Array / Set / Map 创建数组 |
| `Array.range(start, end)` | 创建闭区间整数数组 `[start, ..., end]` |
| `Array.withCapacity(n)` | 创建 length=0、capacity=n 的数组 |
| `Map()` | 创建空 Map |
| `Map.from(entries)` | 从 `[key, value]` pair 数组创建 Map |
| `Map.from(keys, values)` | 从键数组和值数组创建 Map |
| `Set()` / `Set(array)` | 创建空 Set 或从数组创建 Set |
| `Set.from(iterable)` | 从 string / Array / Set 创建 Set |
| `Set.range(start, end)` | 创建闭区间整数 Set |

BigInt 使用 `123n` 字面量或 `i64.toBigInt()`；JSON 使用 `JSON.parse<T>` / `JSON.parseObject` / `JSON.value` / `JSON.stringify`；DateTime 使用 `datetime` 模块工厂函数。
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 13. Built-in Functions

> Implementation reference: `src/ir/xi_lower_expr.c`, `src/vm/xvm_dispatch_*.inc.c`, `src/runtime/object/builtins/`, `src/frontend/analyzer/xanalyzer_builtins.c`.

These global functions and built-in constructor/static functions are usable without any `import`. In the tables below, `value` denotes "any runtime value"; it is a documentation placeholder rather than a writable source-language type.

### 13.1 I/O and Debugging

| Function | Signature | Description |
|--|--|--|
| `print` | `(...values) -> ()` | print to stdout, appending exactly one newline; arguments are separated by exactly one space; `print()` writes just the newline. One call is one indivisible group: every argument is evaluated left to right exactly once, then all of them are rendered, then the group is written in a single act |
| `dump` | `(value, indent?) -> ()` | structured debug output |
| `len` | `(value) -> i64` | length of strings, containers, Range, Slice, and other `Lengthable` values; `JSON.Value` is not `Lengthable` |

### 13.2 Type Conversion

| Function | Signature | Description |
|--|--|--|
| `x as T` | `numeric -> T` | explicit numeric conversion among the 12 exact scalar types; `T` is `i8` / `i16` / `i32` / `i64` / `u8` / `u16` / `u32` / `u64` / `f32` / `f64` / `isize` / `usize` |
| `i64.parse(s)` | `(string) -> i64` | strict decimal integer parse; throws on failure |
| `i64.tryParse(s)` | `(string) -> i64?` | strict decimal integer parse; returns `null` on failure |
| `f64.parse(s)` | `(string) -> f64` | strict decimal floating-point parse; throws on failure |
| `f64.tryParse(s)` | `(string) -> f64?` | strict decimal floating-point parse; returns `null` on failure |
| `bool.parse(s)` | `(string) -> bool` | strict boolean text parse; throws on failure |
| `bool.tryParse(s)` | `(string) -> bool?` | strict boolean text parse; returns `null` on failure |
| `string(x)` | `(value) -> string` | convert to string; `rune` converts to a one-scalar string |
| `rune(n)` | `(i64) -> rune` | construct a Unicode scalar from i64; negative, surrogate and out-of-range values trigger range panic E0422 |
| `chr(n)` | `(i64) -> string` | Unicode code point → one-scalar string |
| `copy x` | `(position) -> logical copy` | Explicit logical copy leaving the source position unchanged; ordinary values use COW by default, identity values copy references, and noncopyable values reject. Borrowed views require an independent owner `Array<T>` under §2.4, without copying borrow authority |

`i64.parse` / `i64.tryParse` / `f64.parse` / `f64.tryParse` consume the whole string. Surrounding whitespace and a leading sign are accepted; `f64` additionally accepts a fractional part and exponent, with at least one digit across the integer and fractional parts (`.5` and `1.` are valid). Trailing residue, hexadecimal input, `inf` / `nan`, and out-of-range integers fail. `parse` reports failure through the typed error channel; `tryParse` returns `null`. Numeric conversions use explicit `as`; text parsing is not a numeric cast.

`bool.parse` / `bool.tryParse` also consume the whole string: leading and trailing spaces, tabs, line breaks and carriage returns are accepted, the word is case-sensitive, and only `true` and `false` are admitted; every other text (including `TRUE`, `1` and the empty string) fails. Boolean text has no numeric range, so `OutOfRange` never arises. The language has no `bool(x)` truthiness conversion: test truth with an explicit comparison (`n != 0`, `len(s) != 0`, `x != null`, `flag ?? false`), and turn text into a bool only through these two parsers.

`f64` text parsing uses the same exact integer conversion kernel as decimal literals, rounding once to binary64 with nearest / ties-to-even. Gradual underflow preserves negative zero; a syntactically valid decimal magnitude that overflows produces signed infinity. The grammar still rejects `inf` / `nan` spellings, independently of libc, locale, or the host floating-point rounding environment. Surrounding ASCII whitespace and the runtime text grammar without underscores are checked separately; literal digit separators do not extend the text grammar.

Current XIR admits `i64.tryParse`, `f64.tryParse` and `bool.tryParse` through their governed static declarations. Ordinary Source, explicit comptime, VM, and generated C11 share the exact conversion and Nullable Value constructor. Invalid syntax constructs owned None; valid syntax constructs owned Some. Both may allocate. Allocation, retain, or finite-work failure keeps its actual failure identity rather than becoming `null`, and publishes no partial output. Lexical shadowing is checked before declaration binding; a method spelling grants no native authority. The `i64.parse` / `f64.parse` / `bool.parse` rows are target surface: all three report through the typed error channel, which XIR does not admit yet, so the current tree rejects them. This admission does not imply support for other numeric conversions or complete JSON.

### 13.3 Type Checking

| Function / expression | Signature | Description |
|---|---|---|
| `typeOf(x)` | `(value) -> Type` | returns a stable TypeId / `Type.xxx` value |
| `typeName(x)` | `(value) -> string` | returns the debug/logging type-name string |
| `typeName<T>()` | `() -> string` | returns the name of static type `T` |
| `x is T` | expression | runtime type check; the analyzer may narrow types |

The current XIR value-query subset admits `typeName(value)` only when no lexical or module binding shadows the builtin. One ordinary READ argument is evaluated once under normal semantics. Admitted scalars and Atomic/PanicInfo use shared type names; Unit is `()`, while bare or grouped null is `null`. Top-level Array/callable values report `Array`/`function`; concrete nominal values report their declaration name and closed type arguments, with Array arguments showing their element type. A present Nullable reports the element's family or nominal name; none reports `null`. Name bytes belong to the receiving owner. The 256-byte name and 32-level recursion limits report budget failure without truncation.

Generic Array<T>/callable<T> family names are available at the definition. Queries of T itself, nominal types with open arguments and T?, concrete dynamic enum names through Error existentials, `typeName<T>()` and full reflection remain unimplemented. This admission boundary preserves those legal language forms. Their later implementation must retain the query in Checked, specialize and recheck it without revisiting AST to invent capabilities. The query grants no visibility, construction or constraint authority.

The global read-only environment values are not functions: `process` (entry arguments/file/directory), `__file__`, and `__dir__`. They are initialized for a real file/project entry; `process` may be `null` in a pure `eval` context.

<!-- xr-source:example builtin-typeOf-is -->
```xray @id=builtin-typeOf-is
var x = 42
print(typeOf(x) == Type.i64)    // true
print(typeName(x))              // "i64"
print(x is i64)                 // true
// typeOf(x) == "i64"           // compile error: use Type.i64 or typeName(x)
```
<!-- /xr-source -->

### 13.4 Coroutines

Coroutine launch and single-task waiting are syntax, not global functions: `go`, `await`. Waiting on several tasks uses the library functions `Task.all`, `Task.first`, `Task.firstSuccess` and `Task.timeout`; yielding and cancellation checks use `Task.yieldNow()` and `Task.isCancelled()` (§10.3, §10.4, §10.10). For sleeping, use `time.sleep(ms)`.

### 13.5 Assertions (for testing)

| Function | Signature | Description |
|---|---|---|
| `assert(cond, msg?)` | `(cond: bool, msg: string = "") -> ()` | false produces an assertion panic |
| `assertEqual<T: Equal>(a, b, msg?)` | `(a: T, b: T, msg: string = "") -> ()` | ordinary TYPE parameter with definition-site Equal proof for same-T comparison |
| `assertThrows(action, msg?)` | `(action: fn() -> R, msg: string = "") -> ()` | expects only the action call's typed error |
| `assertPanics(action, msg?)` | `(action: fn() -> R, msg: string = "") -> ()` | expects only the action call's panic |

`msg?` denotes omission, not `string?`; explicit null, nullable strings and other types are invalid.
The condition/action and message expressions are each evaluated once in source order, including
success. Omission uses the single parameter-default mechanism. `R` is the builtin's exact result
variable from the checked callable signature, not an ordinary source generic parameter or `any`.
A Unit action has type `fn()` with zero payload and no ordinary result slot. Other results require
the admitted copyable, storable result contract. A normal result is destroyed exactly once before
the missing expected failure produces an assertion panic. View and noncopyable results require
their own return contracts; ordinary generic Unit and storage rules are not relaxed.

When a condition assertion fails, `PanicInfo.message` preserves the exact bytes and length of the
evaluated `msg`; an omitted message is the empty string. Diagnostics render the error code,
source location and display prefix separately, without adding them to the message, truncating
its bytes or treating a C string terminator as its boundary.

The protected region is a recovery boundary (§8.2.1) and covers only the action call and cleanup, not
evaluation of action/message expressions. Typed errors and panics differ; OOM, LIMIT, cancellation and provider/ABI/admission
failures cannot satisfy an expectation. Unknown callable effects remain unknown, rather than being
inferred from a concrete instance's body. Lexical bindings precede builtin names. The complete
assertEqual capability/type domain is admitted by definition-site constraints, not by granting an
unconstrained T deep comparison authority during specialization. Ordinary equality differs from
container key equivalence. Arrays containing NaN preserve element-wise equality even with shared
backing; memcmp needs an additional bytewise proof. The first finite Equal domain is bool,
the eight fixed-width integers, f32/f64, string and recursive Array<T: Equal>; see §9.2/§17.33.
Ordinary ==, != and this assertion use the same relation and proof. Equal promises neither
reflexivity nor key equivalence, and is not an Equatable alias. Evaluate a, b and msg once in
source order, including success; only a successful false comparison triggers an assertion panic,
while comparison OOM/LIMIT retains its resource channel. The complete domain and implementation
qualification remain open; this section does not claim that the assertion execution family
missing from §17 has been implemented.

### 13.6 Container Constructors and Static Functions

| Function | Description |
|--|--|
| `Array()` / `Array(n)` / `Array(n, value)` | create an empty array, an array of given length, or a value-filled array |
| `Array.from(iterable)` | create an array from a string / Array / Set / Map |
| `Array.range(start, end)` | inclusive integer array `[start, ..., end]` |
| `Array.withCapacity(n)` | array with `length=0` and `capacity=n` |
| `Map()` | empty Map |
| `Map.from(entries)` | Map from `[key, value]` pair array |
| `Map.from(keys, values)` | Map from key array and value array |
| `Set()` / `Set(array)` | empty Set or Set from an array |
| `Set.from(iterable)` | Set from a string / Array / Set |
| `Set.range(start, end)` | inclusive integer Set |

BigInt uses the `123n` literal or `i64.toBigInt()`; JSON uses `JSON.parse<T>` / `JSON.parseObject` / `JSON.value` / `JSON.stringify`; DateTime uses factory functions in the `datetime` module.
<!-- /xr-spec:en -->
