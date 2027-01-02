---
id: spec.6_patterns
order: 007
---

<!-- xr-spec:cn -->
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
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 6. Patterns

> Implementation reference: `src/frontend/parser/xparse_match.c`, `src/xir/xxir_source_pattern.inc.c` (type checks), `src/xir/xxir_source_pattern_coverage.inc.c` (exhaustiveness).

Patterns appear in `match` expressions/statements, in `var` / `const` destructuring, and in parenthesized `catch` headers (enum variant patterns only, see §8.1.2).

### 6.1 Literal Patterns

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

- Matching uses the same semantics as `==`.
- The `null` pattern matches only `null` itself.

### 6.2 Range Patterns `a..b` / `a..=b`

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

- `a..b` is the half-open interval `[a, b)`; `a..=b` is the inclusive interval `[a, b]`.
- Integer-only.

### 6.3 Enum Patterns

#### 6.3.1 Simple variants (no payload)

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

- Must be fully qualified as `EnumName.Variant`.

#### 6.3.2 ADT variant (with payload) destructuring

The scrutinee is evaluated once. Pattern bindings are immutable values scoped to the arm's guard and body; a pattern cannot bind the same name twice. Ordinary copy and ownership rules apply, with no authority to write back into the scrutinee. Payload lifetime remains valid across suspension and escaping closures. Generic variant patterns take omitted type arguments from the scrutinee's static type without supplying missing definition-site constraints.

ADT variant patterns select payload fields by name. Omitted fields are ignored, and `{}` tests only the tag of a payload variant:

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
    // `{ reason }` binds the same name; `message: msg` picks another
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

    // List only fields that are observed
    match (event) {
        NetEvent.Error { code } if (code >= 500) => { throw NetErr.ServerFault { code: code } },
        _                                        => print("ignored"),
    }

    // Nested destructuring
    match (msg) {
        Option.Some { value: NetEvent.DataReceived { bytes } } => print(len(bytes)),
        Option.None                                           => print("skipped"),
        _                                                     => print("skipped"),
    }
}
```
<!-- /xr-source -->

#### 6.3.3 Exhaustiveness check

When `match` is performed on an ADT enum, the compiler runs **exhaustiveness analysis**:

- The check passes when unguarded patterns cover every payload value of every variant (including an unguarded `_` catch-all). Naming a variant while restricting its fields with refutable patterns does not cover that entire variant.
- If a variant is missed, compilation fails with `E0371 XR_ERR_ANALYZE_MATCH_NOT_EXHAUSTIVE`, listing the missing values (written as in §6.10).

<!-- xr-source:example 007-6-patterns-example-005 -->
```xray @error=E0371
enum NetEvent {
    Connected,
    Disconnected { reason: string },
    DataReceived { bytes: Array<u8> },
    Error { code: i64, message: string },
}

fn describe(event: NetEvent) -> string {
    return match (event) {      // error: missing variants DataReceived and Error; add `_ => ...` as catch-all
        NetEvent.Connected                     => "ok",
        NetEvent.Disconnected { reason: r }    => "down: ${r}",
    }
}
```
<!-- /xr-source -->

> Both simple enums (no payload) and ADT enums **require** exhaustiveness; an unguarded `_` catch-all covers every remaining value; guarded arms do not count as unconditional coverage. `bool`, unions and tuples of these types must be covered as well; open types such as `i64` and `string` need not be (see §6.10).

### 6.4 Type Patterns `is T`

<!-- xr-source:example 007-6-patterns-example-006 -->
```xray @check
struct User { name: string }

fn describe(value: i64 | string | User | bool) -> string {
    return match (value) {
        is i64 n => "i64: ${n}",       // bind the narrowed value
        is string => "a string",
        is User u => "user: ${u.name}",
        _ => "unknown",
    }
}
```
<!-- /xr-source -->

- Tests the dynamic type; optionally binds a narrowed variable.

### 6.5 Guard Conditions `if`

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

- The guard must be `bool`; nullable values require an explicit comparison (see §2.3.3), identical to `if` / `while` condition rules.
- On guard failure, matching falls through to the next arm.

### 6.6 Multi-value Patterns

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

- Alternatives are tried in source order; the first success skips the remaining alternatives of that arm.
- Every alternative must bind the same names with exactly the same static types. Bindings are immutable and belong to the common arm scope.
- After joining the successful bindings, the arm guard runs once. A false guard advances to the next arm without retrying the remaining alternatives of the current arm.
- Unguarded alternatives contribute coverage together; a guarded arm contributes no unconditional coverage.

### 6.7 Wildcard `_`

- Matches any value without binding.
- Typically used as the trailing default arm.
- Usable in destructuring to skip positions: `var [_, b, _] = arr`.

### 6.8 Variable-binding Patterns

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

- A bare `Identifier` always matches and binds the value.

### 6.9 Destructuring Patterns

Array and tuple bindings follow §5.1.3. Anonymous-object destructuring, object patterns and struct destructuring are not syntax. Named payload-field patterns of ADT variants remain governed by §6.3 and are unaffected by removing structural objects.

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

Array patterns match length: exactly the element count without `..rest`, and at least that count with a rest. Non-rest entries are bindings or wildcards; use guards for value tests. Maps provide no field pattern. Use nominal structs and ordinary field access for fixed fields. This change does not introduce or-pattern `|`.

### 6.10 Exhaustiveness and Match Failure

The values of a **closed type** can all be listed. The closed types are:

- enums, including ADT enums with payloads;
- `bool`;
- unions, whatever their members are, because `is T` covers a whole member;
- tuples whose elements are all closed types, also nested, such as `((Req, bool), Code)`.

Integers, floats, `rune`, `string`, arrays, structs, classes, nullable types and type parameters are not closed types, and neither is a tuple that contains one of them.

When the scrutinee is a closed type, every possible value needs an arm without a guard, or compilation fails with `E0371`:

- an unguarded `_` or a name covers every value at its position, and a guarded arm covers none;
- a literal, a range or another refutable pattern in a payload covers only the values that it matches;
- a union needs an `is T` arm for each member, or a `_`, also inside a tuple.

`E0371` points at the `match` keyword and lists up to three missing values in declaration order, with the members of a union in canonical order, followed by ` and more` when there are others. A variant without any arm is written `Enum.Variant`, and a payload that is covered in part shows the fields that are still open, such as `Ev.Fail { retry: false }`. A `bool` is written `true` or `false`, a tuple `(a, b)`, a union member `is T`, and a position that takes any value `_`.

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

Without the last arm, two combinations have none:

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

A union inside a tuple is checked by its members too:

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

Other types are not checked, and a value without an arm at runtime causes a fatal panic with code `E0442` (see §18.x). For them, always provide a `_` fallback.
<!-- /xr-spec:en -->
